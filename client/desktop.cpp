#include "desktop.h"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

Desktop::Desktop(QWidget *parent):QObject(parent),owner(parent) {
    connect(&link,&QProcess::readyReadStandardOutput,this,[this]{ready();});
    connect(&link,&QProcess::finished,this,[this]{
        auto detail=QString::fromUtf8(link.readAllStandardError()).trimmed().right(380);
        detail=detail.section('\n',-1);
        if (detail=="context canceled" || detail.startsWith("Application error 0x0")) detail.clear();
        finish(detail.isEmpty()?"远程连接已关闭":detail);
    });
    connect(&link,&QProcess::errorOccurred,this,[this](QProcess::ProcessError error){
        if (error==QProcess::FailedToStart) finish("无法启动 RemoteX 网络组件");
    });
}
Desktop::~Desktop(){stop();}
void Desktop::start(QString origin,QString session,QByteArray credential,bool viewer) {
    if (!id.isEmpty() || session.isEmpty()) return;
    id=session;
    viewing=viewer;
    if (sharing) sharing(!viewer);
    output.clear();
    report("正在协商安全连接…");
    link.start(QCoreApplication::applicationDirPath()+"/rxlink.exe",QStringList{});
    link.write(QJsonDocument(QJsonObject{{"origin",origin},{"session",id},
        {"credential",QString::fromLatin1(credential)},{"viewer",viewer}}).toJson(QJsonDocument::Compact)+"\n");
}
void Desktop::ready() {
    output+=link.readAllStandardOutput();
    if (id.isEmpty() || !output.contains('\n')) return;
    auto message=QJsonDocument::fromJson(output).object();
    output.clear();
    const auto pin=message.value("pin").toString().toLatin1();
    if (pin.size()!=4 || message.value("viewer").toBool()!=viewing) {finish("会话协商失败");return;}
    const auto path=message.value("path").toObject();
    const auto mode=path.value("Relayed").toBool()?"TURN":"P2P";
    report(QString(viewing?"%1 · 正在启动桌面串流":"%1 · 已授权共享本机桌面及键鼠，点击结束可断开").arg(mode));
    if (viewing) {
        window=new Viewer(owner);
        window->finished=[this,session=id](QString reason){
            QTimer::singleShot(0,this,[this,session,reason]{if(session==id)finish(reason);});
        };
        window->begin(pin);
    }
}
void Desktop::finish(QString reason) {
    if (id.isEmpty()) return;
    QString prior=id;
    stop();
    if (ended) ended(prior,reason);
}
void Desktop::stop() {
    id.clear();
    if (sharing) sharing(false);
    if (link.state()!=QProcess::NotRunning) {
        link.closeWriteChannel();
        if (!link.waitForFinished(1800)) {link.kill();link.waitForFinished(1500);}
    }
    if (window) {
        window->finished={};
        window->stop();
        window->deleteLater();
        window=nullptr;
    }
}

