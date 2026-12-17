#include "sessiontools.h"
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
    shared.reset();
    lastReply={};
    deadline.stop();
    auto done=std::exchange(onReply,{});
    if (done) done(failure(reason));
    if (dialog) dialog->close();
}

void SessionTools::clipboardChanged() {
    if (!available() || applyingClipboard || !interactiveDesktop()) return;
    const auto *mime=QApplication::clipboard()->mimeData();
    if (!mime || !mime->hasText() || mime->hasUrls() || mime->data(clipboardTag)==clipboardMarker.toUtf8()) return;
    const auto text=mime->text().toUtf8();
    if (!text.isEmpty() && text.size()<=clipboardLimit)
        send({{"clipboard",QString::fromLatin1(text.toBase64())}});
}

QString SessionTools::prepareShare() {
    if (!shared.rootPath().isEmpty()) return shared.rootPath();
    if (chosenFolder.isEmpty()) {
        const auto downloads=QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
        if (downloads.isEmpty()) return {};
        const auto folder=QDir(downloads).filePath("RemoteX Files");
        if (!QDir().mkpath(folder) || QFileInfo(folder).isSymLink()) return {};
        shared.setRoot(folder);
    } else shared.setRoot(chosenFolder);
    return shared.rootPath();
}

void SessionTools::receive(const QJsonObject &message) {
    if (!available() || !interactiveDesktop()) return;
    if (message.contains("clipboard")) {
        const auto encoded=message.value("clipboard").toString().toLatin1();
        if (encoded.isEmpty() || encoded.size()>4*((clipboardLimit+2)/3)) return;
        const auto plain=QByteArray::fromBase64Encoding(encoded,QByteArray::AbortOnBase64DecodingErrors);
        if (!plain || plain.decoded.size()>clipboardLimit) return;
        auto *mime=new QMimeData;
        mime->setData(clipboardTag,clipboardMarker.toUtf8());
        mime->setText(QString::fromUtf8(plain.decoded));
        applyingClipboard=true;
        QApplication::clipboard()->setMimeData(mime);
        applyingClipboard=false;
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
        const auto result=prepareShare().isEmpty()?failure("被控端尚未设置可用的共享目录"):
            shared.execute(message.value("request").toObject());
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
    auto *layout=new QVBoxLayout(window);
    auto *path=new QLabel(QDir::toNativeSeparators(prepareShare()));
    path->setTextFormat(Qt::PlainText);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *info=new QLabel("当前控制端可以浏览此目录，并发送或接收其中的文件。");
    layout->addWidget(info);
    layout->addWidget(path);
    auto *actions=new QHBoxLayout;
    auto *choose=new QPushButton("更改共享目录…");
    auto *open=new QPushButton("打开目录");
    actions->addWidget(choose);
    actions->addWidget(open);
    layout->addLayout(actions);
    connect(choose,&QPushButton::clicked,window,[this,path,window]{
        const auto directory=QFileDialog::getExistingDirectory(window,"选择远程可访问的文件夹",prepareShare());
        if (!directory.isEmpty() && shared.setRoot(directory)) {
            chosenFolder=directory;
            path->setText(QDir::toNativeSeparators(shared.rootPath()));
        }
    });
    connect(open,&QPushButton::clicked,window,[this]{QDesktopServices::openUrl(QUrl::fromLocalFile(prepareShare()));});
    window->show();
}
