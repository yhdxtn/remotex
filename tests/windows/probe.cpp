#include <QApplication>
#include <QFile>
#include <QTextStream>
#include <QSslConfiguration>
#include <QDialogButtonBox>
#include <QScreen>
#include <QPainter>
#include <QMouseEvent>
#include <QDateTime>
#include <QDir>
#include <QMessageBox>
#include <QTimer>
#include <QNetworkProxy>
#include <QSettings>
#include <QPushButton>
#include <QTableWidget>
#include <QLabel>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QPointer>
#include <QElapsedTimer>
#include <QCheckBox>
#include <QStackedWidget>
#include <QClipboard>
#include <QHeaderView>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QNetworkReply>
#include <QSslSocket>
#include <QInputDialog>
#include <QCryptographicHash>
#include <QKeyEvent>
#include "desktop.h"
#include <cmath>
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#define main rx_main
#define private public
#include "main.cpp"
#undef private
#undef main

void record(QString text) {
    QFile file("probe.log");
    file.open(QIODevice::Append);
    file.write(QTime::currentTime().toString("HH:mm:ss.zzz ").toUtf8()+text.toUtf8()+"\n");
}
class Pattern : public QWidget {
public:
    int mouse=0,keys=0;
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);
        p.fillRect(rect(),QColor(20,120,210));
        p.fillRect(0,0,width()/2,height()/2,QColor(230,40,80));
        p.fillRect(width()/2,height()/2,width()/2,height()/2,QColor(35,195,65));
        p.setPen(Qt::white);
        p.setFont(QFont("Segoe UI",25));
        p.drawText(rect(),Qt::AlignCenter,"RemoteX  ·  Windows test  "+QTime::currentTime().toString("hh:mm:ss.zzz")+
                   QString("\n Mouse %1   Keyboard %2").arg(mouse).arg(keys));
    }
    void mousePressEvent(QMouseEvent*e) override{
        if(e->button()==Qt::LeftButton){
            ++mouse;record(QString("mouse received %1 %2").arg(e->position().x()).arg(e->position().y()));
        }
    }
    void keyPressEvent(QKeyEvent*e)override{
        if(e->key()==Qt::Key_F15){++keys; record("F15 received");}
    }
};
int main(int argc,char**argv){
    QApplication app(argc,argv);
    QSslSocket::setActiveBackend("openssl");
    app.setOrganizationName("RemoteX-Lab");
    app.setApplicationName("TwoWindowsProbe");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,QDir::currentPath());
    QFile cfg("probe.json");
    if (!cfg.open(QIODevice::ReadOnly))return 2;
    auto data=QJsonDocument::fromJson(cfg.readAll()).object();
    const bool host=data["host"].toBool();
    const bool guest=host && data["guest"].toBool();
    if(!data["email"].toString().endsWith("@example.test") || data["peer"].toString().isEmpty()
       || (!guest && data["credential"].toString().isEmpty())) return 3;
    const auto origin=QString("https://remotex.astrogate.online");
    QString email=data["email"].toString();
    const auto profile="profiles/"+QString::fromLatin1(QCryptographicHash::hash(origin.toUtf8()+'\n'+email.toUtf8(),QCryptographicHash::Sha256).toHex());
#ifdef RX_PORTABLE
    if(!portable::writable())return 7;
    QSettings settings(portable::config(),QSettings::IniFormat);
#else
    QSettings settings;
#endif
    if(!guest)settings.setValue(profile+"/device",protectSecret(data["credential"].toString().toLatin1()));
    settings.setValue("remember",false);
    Window w;
    w.show();
    w.server->setText(origin);
    if(!guest){
        w.email->setText(email);
        w.password->setText(data["password"].toString());
        w.loginButton->click();
    }
    auto peer=data["peer"].toString();
    QString previous;
    bool passed=false;
    bool clicked=false,started=false,pressed=false,announced=false,firstFrame=false;
    QTimer tick;
    QElapsedTimer clock,live;
    clock.start();
    Pattern pattern;
    SDL_AudioDeviceID tone=0;
    QObject::connect(&tick,&QTimer::timeout,&app,[&]{
        if(previous!=w.status.text()){previous=w.status.text();record(previous);}
        if(clock.elapsed()>85000){record("timeout");app.exit(5);return;}
        if (!w.desktop.session().isEmpty()) started=true;
        if (started && w.desktop.session().isEmpty()){record("closed");app.exit((host?(pattern.mouse && pattern.keys && tone):passed)?0:4);return;}
        if(host && (started || (guest && announced))){
            if(!pattern.isVisible()){
                pattern.setWindowFlag(Qt::WindowStaysOnTopHint);
                pattern.showFullScreen();
                pattern.raise();
                pattern.activateWindow();
            }
            pattern.update();
            if(started && !tone && w.status.text().contains("·")){
                SDL_SetMainReady();
                SDL_InitSubSystem(SDL_INIT_AUDIO);
                SDL_AudioSpec spec{};spec.channels=2;spec.freq=48000;spec.format=AUDIO_S16SYS;spec.samples=1024;
                tone=SDL_OpenAudioDevice(nullptr,0,&spec,nullptr,0);
                if(tone)SDL_PauseAudioDevice(tone,0);
                record(QString("tone device %1").arg(tone));
            }
            if(tone && SDL_GetQueuedAudioSize(tone)<48000){
                short pcm[24000];
                for(int i=0;i<12000;i++)pcm[i*2]=pcm[i*2+1]=int(1900*sin(2*3.14159265*664*i/48000));
                SDL_QueueAudio(tone,pcm,sizeof pcm);
            }
        }
        if(auto *screen=w.desktop.screen()){
            if(!live.isValid()) live.start();
            if(live.elapsed()>12000){record("ending");w.decide("ended");return;}
            auto image=screen->currentFrame();
            if(!image.isNull()){
                if(!firstFrame){
                    firstFrame=true;
                    if(!w.connectionPanel->isHidden()){record("connection progress remained visible after first frame");app.exit(8);return;}
                    record("first frame displayed; connection progress cleared");
                }
                auto c=image.pixelColor(image.width()/4,image.height()/4);
                auto d=image.pixelColor(image.width()*3/4,image.height()*3/4);
                if(!pressed&&screen->connected&&c.red()>170&&c.green()<95&&d.green()>130&&d.red()<90){
                    pressed=true;
                    record("test pattern matched");
                    QPointF pt(screen->width()/2,screen->height()/2);
                    for(auto type:{QEvent::MouseMove,QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
                        QMouseEvent e(type,pt,pt,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                        QApplication::sendEvent(screen,&e);
                    }
                    for(auto type:{QEvent::KeyPress,QEvent::KeyRelease}){
                        QKeyEvent e(type,Qt::Key_F15,Qt::NoModifier,0,0x7e,0);
                        QApplication::sendEvent(screen,&e);
                    }
                }
                if(live.elapsed()%1000<200){
                    const QString summary=QString("%1x%2 frames=%3 audio=%4 peak=%5 SDL_consumed=%6").arg(image.width()).arg(image.height()).arg(screen->frames.load()).arg(screen->samples.load()).arg(screen->peak.load()).arg(screen->played.load());
                    record(summary);
                    if(pressed && image.size()==QSize(1920,1080) && screen->frames>30 && screen->peak>200 && screen->played>48000)passed=true;
                }
            }
        }
        if(clicked||w.deviceId.isEmpty()||w.working)return;
        if(guest && !announced){
            if(!w.access.isEmpty() || w.localCode.size()!=9){app.exit(7);return;}
            record("signed-out receiver "+w.deviceId+" "+w.localCode);
            announced=true;
        }
        if(host&&data["reuse"].toBool()){
            clicked=true;
            record("use saved host trust; no host interaction");
            return;
        }
        if(host&&!guest&&data["trusted"].toBool()){
            clicked=true;
            record("trust only designated test device once, no per-session approval");
            w.rememberTrust(peer);
            return;
        }
        if(!host){
            if(clock.elapsed()<5500)return;
            if(!data["code"].toString().isEmpty()){
                record("connect by receiver code from signed-in client");
                w.destination->setText(data["code"].toString());
                w.codeButton->click();
                if(w.connectionPanel->isHidden()){record("connection progress missing");app.exit(8);return;}
                record("connection progress visible on click");
                clicked=true;
                return;
            }
            for(int i=0;i<w.devices.rowCount();++i)if(w.devices.item(i,0)->data(Qt::UserRole).toString()==peer){
                w.devices.selectRow(i);clicked=true;
                if(data["launch"].toBool()){
                    record("request single-use web handoff");
                    w.request("POST","/devices/"+peer+"/launch",w.access,{},[&](int code,const QJsonDocument &doc){
                        if(code!=201){record("ticket unavailable");app.exit(6);return;}
                        w.handoff("remotex://connect/"+doc.object()["ticket"].toString());
                    });
                    break;
                }
                record("click viewer");
                for(auto *b:w.findChildren<QPushButton*>())if(b->text()=="连接桌面")b->click();
                if(w.connectionPanel->isHidden()){record("connection progress missing");app.exit(8);return;}
                record("connection progress visible on click");
                break;
            }
        }else{
            for(int i=0;i<w.sessionData.size();i++){
                auto row=w.sessionData.at(i).toObject();
                if(row["source_id"].toString()!=peer||row["state"].toString()!="pending")continue;
                if(row["id"].toString()!=w.incomingId || w.incomingPeer!=peer)continue;
                if(guest && row["source_account"].toString()!=email)continue;
                const auto choice=data["trusted"].toBool()?"允许并信任":"仅本次允许";
                for(auto *button:w.incoming->findChildren<QPushButton*>()){
                    if(button->text()!=choice || !button->isVisible())continue;
                    clicked=true;
                    record(QString("matched test requester, clicked ")+choice);
                    button->click();
                    break;
                }
                break;
            }
        }
    });
    tick.start(180);
    int rc=app.exec();
    if(tone)SDL_CloseAudioDevice(tone);
    return rc;
}
