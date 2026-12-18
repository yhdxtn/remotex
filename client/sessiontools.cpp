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
#include <QMimeData>
#include <QPushButton>
#include <QStandardPaths>
#include <QUuid>
#include <QVBoxLayout>
#include <qt_windows.h>
#include <utility>

namespace {
constexpr qsizetype clipboardLimit=64*1024;
const char clipboardTag[]="application/x-remotex-clipboard";

bool interactiveDesktop() {
    HDESK desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
    if (!desktop) return false;
    wchar_t name[128]{};
    DWORD needed=0;
    const bool read=GetUserObjectInformationW(desktop,UOI_NAME,name,sizeof(name),&needed);
    CloseDesktop(desktop);
    return read && QString::fromWCharArray(name).compare("Default",Qt::CaseInsensitive)==0;
}

QJsonObject failure(const QString &message) {return {{"error",message}};}
}

SessionTools::SessionTools(QWidget *owner):QObject(owner) {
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
    clipboardMarker=QUuid::createUuid().toString(QUuid::WithoutBraces);
}

void SessionTools::stop() {
    channel=unlocked=false;
    clearOperations("远程连接已结束");
    shared.clearRoot();
}

void SessionTools::setChannel(bool open) {
    channel=open;
    if (!open) clearOperations("文件和剪贴板通道已关闭");
}

void SessionTools::setUnlocked(bool enabled) {
    unlocked=enabled;
    if (!enabled) clearOperations("Windows 已锁屏，解锁后可继续传输");
}

void SessionTools::clearOperations(const QString &reason) {
    ++generation;
    shared.reset();
    clipboardRetry.stop();
    pendingText.clear();
    if (lastRequest>0) lastReply={{"reply",lastRequest},{"result",failure(reason)}};
    deadline.stop();
    auto done=std::exchange(onReply,{});
    if (done) done(failure(reason));
    if (dialog) dialog->close();
}

void SessionTools::clipboardChanged() {
    if (!available() || applyingClipboard) return;
    if (clipboardRetry.isActive() && clipboardSequence==GetClipboardSequenceNumber()) return;
    queueClipboard({});
}

void SessionTools::queueClipboard(QString remoteText) {
    clipboardRetry.stop();
    pendingText=std::move(remoteText);
    clipboardSequence=GetClipboardSequenceNumber();
    clipboardAttempts=0;
    syncClipboard();
}

void SessionTools::syncClipboard() {
    if (!available() || !interactiveDesktop() || clipboardSequence!=GetClipboardSequenceNumber()) {
        pendingText.clear();
        return;
    }
    // Qt's Windows OLE backend sleeps on the GUI thread when another process
    // has the clipboard open. Retry asynchronously and prefer newer copies.
    const auto retry=[this]{
        // Retry briefly at paste speed, then back off for longer contention.
        if (++clipboardAttempts<=64) clipboardRetry.start(clipboardAttempts<=16 ? 40 : 250);
        else pendingText.clear();
    };
    if (!OpenClipboard(nullptr)) {
        retry();
        return;
    }
    CloseClipboard();
    if (clipboardSequence!=GetClipboardSequenceNumber()) {
        pendingText.clear();
        return;
    }
    if (!pendingText.isEmpty()) {
        auto *mime=new QMimeData;
        mime->setData(clipboardTag,clipboardMarker.toUtf8());
        mime->setText(pendingText);
        applyingClipboard=true;
        QApplication::clipboard()->setMimeData(mime);
        applyingClipboard=false;
        // Another application can take the clipboard between the preflight
        // and OleSetClipboard. An unchanged sequence means no data was set.
        if (clipboardSequence==GetClipboardSequenceNumber()) retry();
        else pendingText.clear();
        return;
    }
    const auto *mime=QApplication::clipboard()->mimeData();
    if (!mime || !mime->hasText() || mime->hasUrls() || mime->data(clipboardTag)==clipboardMarker.toUtf8()) return;
    const auto text=mime->text().toUtf8();
    if (!text.isEmpty() && text.size()<=clipboardLimit)
        send({{"clipboard",QString::fromLatin1(text.toBase64())}});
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
    if (message.contains("clipboard")) {
        const auto encoded=message.value("clipboard").toString().toLatin1();
        if (encoded.isEmpty() || encoded.size()>4*((clipboardLimit+2)/3)) return;
        const auto plain=QByteArray::fromBase64Encoding(encoded,QByteArray::AbortOnBase64DecodingErrors);
        if (!plain || plain.decoded.isEmpty() || plain.decoded.size()>clipboardLimit) return;
        const auto text=QString::fromUtf8(plain.decoded);
        if (!text.isEmpty()) queueClipboard(text);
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
