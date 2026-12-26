#include "sessiontools.h"
#include "workspace.h"
#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QCryptographicHash>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <utility>

namespace {
struct ClipboardRead {
    TextClipboard::Result result=TextClipboard::Result::Skipped;
    quint32 sequence;
    QByteArray text;
};

#ifdef Q_OS_WIN
quint32 clipboardVersion() { return GetClipboardSequenceNumber(); }

bool interactiveDesktop() {
    HDESK desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[128]{};
    DWORD needed=0;
    const bool read=GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name),&needed);
    CloseDesktop(desktop);
    return read && QString::fromWCharArray(name).compare("Default",Qt::CaseInsensitive)==0;
}

#else
quint32 clipboardVersion() { return TextClipboard::sequence(); }
bool interactiveDesktop() { return TextClipboard::interactive(); }
#endif

QJsonObject failure(const QString &message) {return {{"error",message}};}
}

SessionTools::SessionTools(QWidget *owner):QObject(owner),clipboardOwner(owner) {
#ifdef Q_OS_LINUX
    // Install the version counter before observing QClipboard notifications.
    TextClipboard::sequence();
#endif
    clipboardWatch.setInterval(1000);
    connect(&clipboardWatch,&QTimer::timeout,this,&SessionTools::checkClipboardHolder);
    connect(QApplication::clipboard(),&QClipboard::dataChanged,this,&SessionTools::clipboardChanged);
    clipboardRetry.setSingleShot(true);
    connect(&clipboardRetry,&QTimer::timeout,this,&SessionTools::syncClipboard);
    deadline.setSingleShot(true);
    connect(&deadline,&QTimer::timeout,this,[this]{
        if (!onReply) return;
        if (available() && retries++<2) {
            send(requestBody);
            deadline.start(8000);
        } else {
            auto done=std::exchange(onReply,{});
            done(failure("传输响应超时，请重试"));
        }
    });
}

void SessionTools::start(bool viewer) {
    stop();
    controller=viewer;
    serial=lastRequest=0;
}

void SessionTools::stop() {
    channel=unlocked=false;
    clearOperations("远程连接已结束");
    shared.clearRoot();
}

void SessionTools::setChannel(bool open) {
    channel=open;
    if (!open) clearOperations("文件和剪贴板通道已关闭");
    else watchClipboard();
}

void SessionTools::setUnlocked(bool enabled) {
    unlocked=enabled;
    if (!enabled) clearOperations("系统已锁屏，解锁后可继续传输");
    else watchClipboard();
}

void SessionTools::clearOperations(const QString &reason) {
    ++generation;
    shared.reset();
    clipboardWatch.stop();
    lastHolder=0;
    ++clipboardRevision;
    localBusy=peerBusy=waitingForClipboard=false;
    recentCopy.invalidate();
    recentDigest.clear();
    clipboardRetry.stop();
    pendingText.clear();
    if (lastRequest>0) lastReply={{"reply",lastRequest},{"result",failure(reason)}};
    deadline.stop();
    auto done=std::exchange(onReply,{});
    if (done) done(failure(reason));
    if (dialog) dialog->close();
}

void SessionTools::watchClipboard() {
    if (!available() || clipboardWatch.isActive()) return;
    // Start at the current copy. Never export clipboard history on connect or unlock.
    clipboardSequence=clipboardVersion();
    clipboardWatch.start();
}

void SessionTools::checkClipboardHolder() {
#ifdef Q_OS_WIN
    // A blocked copy produces no change notification. Only share a busy bit,
    // never process details, clipboard formats or previous clipboard contents.
    const bool active=interactiveDesktop();
    auto holder=active ? reinterpret_cast<quintptr>(GetOpenClipboardWindow()) : 0;
    // OpenClipboard(nullptr) has no associated window. Check it only after a
    // failed operation, including when the retry budget was exhausted.
    if (active && !holder && waitingForClipboard) {
        if (OpenClipboard(reinterpret_cast<HWND>(clipboardOwner->winId()))) {
            CloseClipboard();
            waitingForClipboard=false;
        } else holder=1;
    }
    const auto sequence=clipboardVersion();
    const bool busy=holder && holder==lastHolder && sequence==lastHolderSequence;
    lastHolder=holder;
    lastHolderSequence=sequence;
#else
    // The Linux session has no equivalent of a Win32 exclusive clipboard lock.
    const bool busy=waitingForClipboard && clipboardRetry.isActive();
#endif
    if (busy==localBusy) return;
    localBusy=busy;
    if (!controller) send({{"clipboard_busy",busy}});
    else if (clipboardStatusChanged) clipboardStatusChanged();
}

QString SessionTools::clipboardNotice() const {
    if (!available() || (!localBusy && !peerBusy)) return {};
    if (localBusy && peerBusy) return "两端剪贴板都被占用，请结束重复的远控连接后重新复制";
    return localBusy ? "本机剪贴板被占用，释放后请重新复制" : "远端剪贴板被占用，释放后请重新复制";
}

void SessionTools::clipboardChanged() {
    if (!available() || clipboardSequence==clipboardVersion()) return;
    queueClipboard({});
}

void SessionTools::queueClipboard(QString remoteText) {
    ++clipboardRevision;
    pendingText=std::move(remoteText);
    clipboardSequence=clipboardVersion();
    clipboardAttempts=0;
    // Coalesce notifications and leave the Windows clipboard callback first.
    clipboardRetry.start(0);
}

void SessionTools::syncClipboard() {
    if (!available() || !interactiveDesktop() || clipboardSequence!=clipboardVersion()) {
        pendingText.clear();
        return;
    }
    if (!pendingText.isEmpty()) {
        quint32 sequence=clipboardSequence;
        const auto result=TextClipboard::write(clipboardOwner,pendingText,clipboardSequence,&sequence);
        finishClipboard(result,sequence,pendingText.toUtf8());
        return;
    }
#ifdef Q_OS_LINUX
    // Qt X11 selection transfers must be serviced on the GUI thread.
    ClipboardRead copy;
    copy.sequence=clipboardSequence;
    const auto revision=clipboardRevision;
    copy.result=TextClipboard::read(copy.sequence,copy.text,&copy.sequence);
    if (revision==clipboardRevision) finishClipboard(copy.result,copy.sequence,copy.text);
#else
    // GetClipboardData may wait for the source application to render text.
    // Do not block video, input, or the UI while it resolves the request.
    QtFuture::makeReadyVoidFuture().then(QtFuture::Launch::Async,[sequence=clipboardSequence]{
        ClipboardRead copy;
        copy.sequence=sequence;
        if (interactiveDesktop()) copy.result=TextClipboard::read(sequence,copy.text,&copy.sequence);
        return copy;
    }).then(this,[this,revision=clipboardRevision](const ClipboardRead &copy){
        if (revision==clipboardRevision) finishClipboard(copy.result,copy.sequence,copy.text);
    });
#endif
}

void SessionTools::finishClipboard(TextClipboard::Result result,quint32 sequence,const QByteArray &text) {
    waitingForClipboard=result==TextClipboard::Result::Busy;
    if (waitingForClipboard && ++clipboardAttempts<=64) {
        clipboardRetry.start(clipboardAttempts<=16 ? 40 : 250);
        return;
    }
    const bool inbound=!pendingText.isEmpty();
    pendingText.clear();
    if (result!=TextClipboard::Result::Done || sequence!=clipboardVersion() ||
        !available() || !interactiveDesktop()) return;
    clipboardSequence=sequence;
    // A second remote client may rewrite this same text under a fresh sequence.
    const auto digest=QCryptographicHash::hash(text,QCryptographicHash::Sha256);
    recentSequence=sequence;
    if (!inbound && recentCopy.isValid() && recentCopy.elapsed()<2000 && digest==recentDigest) return;
    recentDigest=digest;
    recentCopy.restart();
    if (!inbound) send({{"clipboard",QString::fromLatin1(text.toBase64())}});
}

QString SessionTools::prepareShare() {
    if (!shared.rootPath().isEmpty()) return shared.rootPath();
    const auto downloads=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    if (downloads.isEmpty()) return {};
    const auto folder=QDir(downloads).filePath("RemoteX Files");
    if (!QDir().mkpath(folder) || QFileInfo(folder).isSymLink()) return {};
    shared.setRoot(folder);
    return shared.rootPath();
}

bool SessionTools::changeShare(const QString &directory) {
    if (!shared.setRoot(directory)) return false;
    ++generation;
    if (lastRequest>0) {
        // Repeated requests must never replay a directory listing from the old share.
        const bool pending=lastReply.isEmpty();
        lastReply={{"reply",lastRequest},{"result",failure("共享目录已更改，请刷新")}};
        if (pending) send(lastReply);
    }
    return true;
}

void SessionTools::receive(const QJsonObject &message) {
    if (!available() || !interactiveDesktop()) return;
    if (controller && message.value("clipboard_busy").isBool()) {
        peerBusy=message.value("clipboard_busy").toBool();
        if (clipboardStatusChanged) clipboardStatusChanged();
        return;
    }
    if (message.contains("clipboard")) {
        constexpr auto limit=TextClipboard::limit;
        const auto encoded=message.value("clipboard").toString().toLatin1();
        if (encoded.isEmpty() || encoded.size()>4*((limit+2)/3)) return;
        const auto plain=QByteArray::fromBase64Encoding(encoded,QByteArray::AbortOnBase64DecodingErrors);
        if (!plain || plain.decoded.isEmpty() || plain.decoded.size()>limit) return;
        if (!plain.decoded.isValidUtf8() || plain.decoded.contains(char(0))) return;
        const auto text=QString::fromUtf8(plain.decoded).replace("\r\n","\n");
        if (recentCopy.isValid() && recentCopy.elapsed()<2000 && recentSequence==clipboardVersion() &&
            QCryptographicHash::hash(text.toUtf8(),QCryptographicHash::Sha256)==recentDigest) {
            // A -> B -> A while the clipboard is busy must cancel the old B retry.
            if (!pendingText.isEmpty()) {
                clipboardRetry.stop();
                pendingText.clear();
            }
            return;
        }
        queueClipboard(text);
        return;
    }
    if (controller) {
        if (onReply && message.value("reply").toInt(-1)==serial) {
            deadline.stop();
            auto done=std::exchange(onReply,{});
            done(message.value("result").toObject());
        }
        return;
    }
    const int id=message.value("id").toInt();
    if (id<=0 || id<lastRequest) return;
    if (id==lastRequest && lastReply.isEmpty()) return;
    if (id!=lastRequest) {
        lastRequest=id;
        lastReply={};
        const auto request=message.value("request").toObject();
        QJsonObject result;
        if (prepareShare().isEmpty()) {
            result=failure("被控端尚未设置可用的共享目录");
        } else if (request.value("op")=="list") {
            if (!listing.isRunning()) {
                listing=shared.listAsync(request);
                listing.then(this,[this,id,run=generation](QJsonObject entries){
                    // Drop late directory contents after cancellation, lock or a change of share.
                    if (run!=generation || id!=lastRequest || !available() || !interactiveDesktop()) return;
                    lastReply={{"reply",id},{"result",entries}};
                    send(lastReply);
                });
                return;
            }
            result=failure("目录仍在读取中，请稍后刷新");
        } else result=shared.execute(request);
        lastReply={{"reply",id},{"result",result}};
    }
    send(lastReply);
}

void SessionTools::request(QJsonObject message,Reply reply) {
    if (!controller || !available() || onReply) {
        reply(failure("文件通道暂不可用"));
        return;
    }
    onReply=std::move(reply);
    retries=0;
    requestBody={{"id",++serial},{"request",message}};
    deadline.start(8000);
    send(requestBody);
}

void SessionTools::cancelRequest() {
    deadline.stop();
    onReply={};
    if (controller && available()) send({{"id",++serial},{"request",QJsonObject{{"op","close"}}}});
}

void SessionTools::show(QWidget *parent) {
    if (!available()) return;
    if (dialog) {dialog->show();dialog->raise();dialog->activateWindow();return;}
    if (controller) dialog=makeFileBrowser(parent,this,QDir::homePath());
    else {showShareSettings(parent);return;}
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->show();
}

void SessionTools::showShareSettings(QWidget *parent) {
    auto *window=new QDialog(parent);
    dialog=window;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle("RemoteX · 文件共享");
    window->setWindowIcon(ui::logo());
    window->setStyleSheet(ui::style());
    window->setMinimumWidth(420);
    auto *layout=ui::column(window,22,20);
    auto *header=new QHBoxLayout;
    auto *mascot=new QLabel;
    mascot->setPixmap(ui::mascot(48));
    header->addWidget(mascot);
    header->addWidget(ui::label("共享文件夹","heading"),1);
    layout->addLayout(header);
    layout->addWidget(ui::label("仅本次连接共享此文件夹。对方可以浏览、上传和下载。"));
    auto *path=ui::label(QDir::toNativeSeparators(prepareShare()),"section");
    path->setWordWrap(true);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(path);
    auto *actions=new QHBoxLayout;
    auto *choose=new QPushButton("更改共享目录…");
    auto *open=new QPushButton("打开目录");
    open->setObjectName("primary");
    actions->addWidget(choose);
    actions->addWidget(open);
    layout->addLayout(actions);
    connect(choose,&QPushButton::clicked,window,[this,path,window]{
        const QPointer<QDialog> owner=window;
        const auto run=generation;
        const auto directory=QFileDialog::getExistingDirectory(window,"选择远程可访问的文件夹",prepareShare());
        if (owner && run==generation && available() && interactiveDesktop() &&
            !directory.isEmpty() && changeShare(directory)) {
            path->setText(QDir::toNativeSeparators(shared.rootPath()));
        }
    });
    connect(open,&QPushButton::clicked,window,[this]{QDesktopServices::openUrl(QUrl::fromLocalFile(prepareShare()));});
    window->show();
}
