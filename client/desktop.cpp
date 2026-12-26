#include "desktop.h"
#include <QGuiApplication>
#include <QScreen>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTimer>

Desktop::Desktop(QWidget *parent):QObject(parent),owner(parent),tools(parent) {
    tools.clipboardStatusChanged=[this]{
        if (window) window->showClipboardNotice(tools.clipboardNotice());
    };
    tools.send=[this](QJsonObject message){
        if(!id.isEmpty()) link.write(QJsonDocument(message).toJson(QJsonDocument::Compact)+'\n');
    };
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
void Desktop::start(QString origin,QString session,QByteArray credential,bool viewer,StreamQuality streamQuality) {
    if (!id.isEmpty() || session.isEmpty()) return;
    id=session;
    viewing=viewer;
    tools.start(viewing);
    quality=streamQuality;
    if (sharing) sharing(!viewer);
    output.clear();
    if (viewing && progress) progress("正在协商安全连接…");
    QJsonObject config{{"origin",origin},{"session",id},{"credential",QString::fromLatin1(credential)},
                       {"viewer",viewer},{"progress",viewer},{"aux",true}};
    if (!viewer) {
        if (const auto screen=QGuiApplication::primaryScreen()) {
            const QSize pixels=screen->size()*screen->devicePixelRatio();
            config.insert("host_width",pixels.width());
            config.insert("host_height",pixels.height());
            config.insert("host_hz",qRound(screen->refreshRate()));
        }
    }
#ifdef Q_OS_WIN
    const auto executable=QStringLiteral("/rxlink.exe");
#else
    const auto executable=QStringLiteral("/rxlink");
#endif
    link.start(QCoreApplication::applicationDirPath()+executable,QStringList{});
    link.write(QJsonDocument(config).toJson(QJsonDocument::Compact)+"\n");
}
void Desktop::ready() {
    output+=link.readAllStandardOutput();
    while (!id.isEmpty()) {
        const auto end=output.indexOf('\n');
        if (end<0) return;
        const auto line=output.left(end);
        output.remove(0,end+1);
        handleLine(line);
    }
}
void Desktop::handleLine(const QByteArray &line) {
    const auto message=QJsonDocument::fromJson(line).object();
    const auto error=message.value("error").toString();
    if (!error.isEmpty()) {finish(QString("安全桌面连接失败 · %1").arg(error));return;}
    if (message.contains("tools")) {
        tools.setChannel(message.value("tools").toBool());
        if (window) window->showTools(tools.available());
        return;
    }
    if (message.contains("aux")) {tools.receive(message.value("aux").toObject());return;}
    const auto stage=message.value("stage").toString();
    if (!stage.isEmpty()) {
        // rxlink has checked the approved session before it starts gathering candidates.
        if (viewing && stage=="gather" && !identity && !window)
            identity=prepareGameStreamIdentity();
        static const QHash<QString,QString> phases{
            {"gather","正在准备网络地址…"},{"peer","正在交换连接信息…"},
            {"route","正在尝试直连，必要时使用中继…"},{"secure","正在建立加密通道…"},
            {"host","正在等待对方准备桌面…"}
        };
        if (stage=="locked" || stage=="secure_desktop" || stage=="unlocked") {
            tools.setUnlocked(stage=="unlocked");
            if (window) window->showTools(tools.available());
        }
        if (window && stage=="locked") window->setRemoteLocked(true);
        if (window && stage=="secure_desktop") window->setSecureDesktop(true);
        if (window && stage=="unlocked") {
            window->setSecureDesktop(false);
            window->setRemoteLocked(false);
        }
        if (viewing && progress && phases.contains(stage)) progress(phases.value(stage));
        return;
    }
    const auto pin=message.value("pin").toString().toLatin1();
    if (pin.size()!=4 || message.value("viewer").toBool()!=viewing) {finish("会话协商失败");return;}
    const auto path=message.value("path").toObject();
    const auto mode=path.value("Relayed").toBool()?"TURN":"P2P";
    if (viewing) {
        if (window) return;
        if (progress) progress(QString("%1 · 正在安全配对…").arg(mode));
        window=new Viewer(owner);
        window->showClipboardNotice(tools.clipboardNotice());
        window->openFiles=[this]{showFiles(window);};
        window->showTools(tools.available());
        window->progress=[this](QString phase){if(progress)progress(phase);};
        window->firstFrame=[this,mode](QSize size){if(connected)connected(mode,size);};
        window->finished=[this,session=id](QString reason){
            QTimer::singleShot(0,this,[this,session,reason]{if(session==id)finish(reason);});
        };
        const auto kbps=message.value("downlink_kbps").toInt();
        const bool noSample=message.value("probe_incomplete").toBool();
        window->begin(pin,quality,noSample ? -1 : kbps,std::move(identity),
                      message.value("host_width").toInt(),message.value("host_height").toInt(),
                      message.value("host_hz").toInt());
    } else report(QString("%1 · 已授权共享本机桌面及键鼠，点击结束可断开").arg(mode));
}
void Desktop::showFiles(QWidget *parent) {
    if (!id.isEmpty()) tools.show(parent);
}
void Desktop::finish(QString reason) {
    if (id.isEmpty()) return;
    QString prior=id;
    stop();
    if (ended) ended(prior,reason);
}
void Desktop::stop() {
    id.clear();
    identity.reset();
    tools.stop();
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

