#include <QApplication>
#include <QEventLoop>
#include <algorithm>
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
#include <QHostInfo>
#include <QSettings>
#include <QPushButton>
#include <QTableWidget>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMimeData>
#include <QNetworkAccessManager>
#include <QRegularExpression>
#include <QPointer>
#include <QElapsedTimer>
#include <QCheckBox>
#include <QStackedWidget>
#include <QClipboard>
#include <QScopeGuard>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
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
#include <QTemporaryDir>
#include <QTreeWidget>
#include "desktop.h"
#include "workspace.h"
#include <QScrollBar>
#include <QTextDocument>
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

#ifdef Q_OS_WIN
class ToolsProbe {
public:
    ToolsProbe(Desktop &desktop,bool host,QString nonce):tools(desktop.tools),host(host),nonce(std::move(nonce)) {
        clipboardOk=this->nonce.isEmpty();
    }
    ~ToolsProbe() {
        if (window) delete window;
        if (forward) tools.send=std::move(forward);
        if (!original || clipboardProtected || !OpenClipboard(nullptr)) return;
        QString current;
        const bool restore=readText(current) && isTestText(current);
        const auto sequence=GetClipboardSequenceNumber();
        CloseClipboard();
        if (restore && sequence==GetClipboardSequenceNumber()) {
            tools.stop();
            if (original->formats().isEmpty()) QApplication::clipboard()->clear();
            else QApplication::clipboard()->setMimeData(original.release());
        }
    }
    bool activateShare() {return tools.shared.setRoot(folder.path());}
    bool prepare() {
        if (!folder.isValid() || !QDir(folder.path()).mkdir("Upload")) return false;
        if (!nonce.isEmpty()) {
            originalSequence=GetClipboardSequenceNumber();
            snapshotClipboard();
            forward=tools.send;
            tools.send=[this](QJsonObject message){
                if (message.contains("clipboard")) {
                    const auto bytes=QByteArray::fromBase64(message.value("clipboard").toString().toLatin1());
                    const auto text=QString::fromUtf8(bytes).replace("\r\n","\n");
                    if (!isTestText(text)) protectClipboard();
                    if (clipboardProtected || text!=(host?inbound:outbound)) return;
                    // Only the actual RemoteX transport sees this marker. Another
                    // clipboard redirector mirroring the same PCs cannot pass the test.
                    message["clipboard"]=QString::fromLatin1((text+wireMarker).toUtf8().toBase64());
                    submitted=true;
                    record("Clipboard update submitted to transport");
                }
                forward(message);
            };
        }
        if (host) {
            return write("return.bin",data('R'));
        }
        return write("return.bin","original") && write("Upload/payload.bin",data('S')) && write("Upload/empty.txt",{});
    }
    void tick(QWidget *owner) {
        if (!nonce.isEmpty() && !original && !clipboardProtected && snapshotAttempts<3 &&
            snapshotDelay.elapsed()>1000) snapshotClipboard();
        if (!tools.available()) return;
        if (original && !clipboardProtected) probeClipboard(owner);
        if (host) {
            if (!filesOk && read("Upload (1)/payload.bin")==data('S') && QFileInfo::exists(folder.filePath("Upload (1)/empty.txt"))) {
                filesOk=true;
                record("Uploaded folder verified including empty file and conflict suffix");
            }
            return;
        }
        if (!window) {
            window=makeFileBrowser(owner,&tools,folder.path());
            window->show();
        }
        auto *local=window->findChild<QTreeWidget*>("localFiles");
        auto *remote=window->findChild<QTreeWidget*>("remoteFiles");
        if (!local || !remote) return;
        if (phase==0 && choose(local,"Upload") && click("发送到远端 →")) {
            phase=1;
            record("Upload started from local pane");
        }
        if (phase==1 && window->findChild<QListWidget*>()->count()>=2 &&
            choose(remote,"return.bin") && click("← 保存到本地")) {
            phase=2;
            record("Download started from remote pane");
        }
        if (phase==2 && !filesOk && read("return (1).bin")==data('R') && read("return.bin")=="original") {
            filesOk=true;
            record("Downloaded file checksum verified; original preserved");
        }
    }
    bool passed() const {return clipboardOk && (nonce.isEmpty() || submitted) && filesOk;}
    QString details() const {
        if (!window) return "file window closed";
        QStringList labels;
        for (auto *label:window->findChildren<QLabel*>()) labels.append(label->text());
        return QString("file phase %1 · %2").arg(phase).arg(labels.join(" | "));
    }
    static int localFileTest(QApplication &app) {
        QWidget shell;
        {
            QTemporaryDir first,second;
            QJsonObject reply;
            SessionTools authority(&shell);
            authority.start(false);
            authority.setChannel(true);
            authority.setUnlocked(true);
            authority.send=[&](QJsonObject message){reply=message;};
            const QJsonObject request{{"id",1},{"request",QJsonObject{{"op","list"}}}};
            if (!authority.changeShare(first.path())) return 12;
            authority.receive(request);
            if (!authority.changeShare(second.path())) return 13;
            if (reply["result"].toObject()["error"].toString().isEmpty()) return 14;
            const auto expected=reply;
            reply={};
            authority.receive(request);
            if (reply!=expected) return 15;
            authority.stop();
            if (!authority.shared.rootPath().isEmpty()) return 16;
        }
        Desktop receiver(&shell),sender(&shell);
        ToolsProbe host(receiver,true,{}),viewer(sender,false,{});
        receiver.tools.start(false);
        sender.tools.start(true);
        for (auto *desktop:{&receiver,&sender}) {
            desktop->tools.setChannel(true);
            desktop->tools.setUnlocked(true);
        }
        receiver.tools.send=[&](QJsonObject message){QTimer::singleShot(0,&shell,[&,message]{sender.tools.receive(message);});};
        sender.tools.send=[&](QJsonObject message){QTimer::singleShot(0,&shell,[&,message]{receiver.tools.receive(message);});};
        if (!host.prepare() || !host.activateShare() || !viewer.prepare()) return 9;
        QTimer tick;
        QObject::connect(&tick,&QTimer::timeout,&app,[&]{
            host.tick(&shell);
            viewer.tick(&shell);
            if (host.passed() && viewer.passed()) {
                if (app.arguments().contains("--snapshot") && viewer.window && !viewer.window->grab().save("files.png")) {
                    app.exit(11);
                    return;
                }
                app.exit(0);
            }
        });
        QTimer::singleShot(8000,&app,[&]{record(viewer.details());app.exit(10);});
        tick.start(100);
        return app.exec();
    }
private:
    bool isTestText(const QString &text) const {
        return text==outbound || text==inbound || text==outbound+wireMarker || text==inbound+wireMarker;
    }
    void protectClipboard() {
        if (!clipboardProtected) record("Clipboard changed outside probe; stopped clipboard test");
        clipboardProtected=true;
    }
    void snapshotClipboard() {
        snapshotDelay.restart();
        ++snapshotAttempts;
        if (snapshotAttempts==3) record("Last attempt to preserve clipboard before test");
        if (originalSequence!=GetClipboardSequenceNumber()) {
            protectClipboard();
            return;
        }
        // Qt's OLE backend can block when another process holds the clipboard.
        // Defer the snapshot to a later tick, and never accept a partial copy.
        if (!OpenClipboard(nullptr)) return;
        const int count=CountClipboardFormats();
        CloseClipboard();
        auto snapshot=std::make_unique<QMimeData>();
        if (count) {
            const auto *clipboard=QApplication::clipboard()->mimeData();
            if (!clipboard) return;
            const auto formats=clipboard->formats();
            if (formats.isEmpty()) return;
            for (const auto &type:formats) {
                if (GetOpenClipboardWindow() || originalSequence!=GetClipboardSequenceNumber()) return;
                const auto bytes=clipboard->data(type);
                if (bytes.isNull()) return;
                snapshot->setData(type,bytes);
            }
        }
        if (originalSequence==GetClipboardSequenceNumber()) original=std::move(snapshot);
    }
    // Keep each read, write and verification under one Windows clipboard lock.
    static bool readText(QString &text) {
        if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return true;
        const auto handle=static_cast<HGLOBAL>(GetClipboardData(CF_UNICODETEXT));
        if (!handle) return false;
        const auto count=std::min<SIZE_T>(GlobalSize(handle)/sizeof(wchar_t),65536);
        const auto *first=static_cast<const wchar_t*>(GlobalLock(handle));
        if (!first) return false;
        const auto *end=std::find(first,first+count,L'\0');
        if (end!=first+count) text=QString::fromWCharArray(first,end-first).replace("\r\n","\n");
        GlobalUnlock(handle);
        return true;
    }
    static bool copyAndVerify(const QString &text) {
        const auto native=QString(text).replace("\n","\r\n");
        const auto memory=GlobalAlloc(GMEM_MOVEABLE,(native.size()+1)*sizeof(wchar_t));
        if (!memory) return false;
        auto *buffer=static_cast<wchar_t*>(GlobalLock(memory));
        if (buffer) {
            const auto length=native.toWCharArray(buffer);
            buffer[length]=L'\0';
            GlobalUnlock(memory);
        }
        if (!buffer || !EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT,memory)) {
            GlobalFree(memory);
            return false;
        }
        QString actual;
        return readText(actual) && actual==text;
    }
    void probeClipboard(QWidget *owner) {
        if (clipboardOk && (!host || lastReceipt==GetClipboardSequenceNumber())) return;
        if (!OpenClipboard(reinterpret_cast<HWND>(owner->winId()))) {
            if (!reportedBusy) record("Windows clipboard busy before copy");
            reportedBusy=true;
            return;
        }
        const auto close=qScopeGuard([]{CloseClipboard();});
        QString text;
        if (!readText(text)) return;
        if (!isTestText(text) && GetClipboardSequenceNumber()!=originalSequence) {
            if (text.contains(nonce)) record("Clipboard text included test marker but text differed");
            protectClipboard();
            return;
        }
        if (host) {
            if (text!=outbound+wireMarker) return;
            // A repeated challenge needs a fresh reply even after local success.
            if (copyAndVerify(inbound)) {
                lastReceipt=GetClipboardSequenceNumber();
                clipboardOk=true;
                record("Unicode clipboard received and sent back");
            } else record("Local clipboard write failed");
            return;
        }
        if (copy.isValid() && submitted && text==inbound+wireMarker) {
            clipboardOk=true;
            record("Unicode clipboard round trip verified");
        } else if (!copy.isValid() || copy.elapsed()>3500) {
            if (copyAndVerify(outbound)) {
                copy.restart();
                record("Test text copied on controller");
            } else record("Local clipboard write failed");
        }
    }
    static QByteArray data(char seed) {
        QByteArray result(FileShare::blockSize*2+37,Qt::Uninitialized);
        for(qsizetype i=0;i<result.size();++i) result[i]=char((i*13+seed)%251);
        return result;
    }
    bool write(const QString &name,const QByteArray &bytes) {
        QFile file(folder.filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes)==bytes.size() && file.flush();
    }
    QByteArray read(const QString &name) const {
        QFile file(folder.filePath(name));
        return file.open(QIODevice::ReadOnly)?file.readAll():QByteArray();
    }
    static bool choose(QTreeWidget *tree,const QString &name) {
        for(int i=0;i<tree->topLevelItemCount();++i) if(auto *item=tree->topLevelItem(i);item->text(0)==name) {
            tree->setCurrentItem(item);
            return true;
        }
        return false;
    }
    bool click(const QString &text) {
        for(auto *button:window->findChildren<QPushButton*>()) if(button->isEnabled() && button->text()==text) {
            button->click();
            return true;
        }
        return false;
    }
    DWORD originalSequence=0,lastReceipt=0;
    SessionTools &tools;
    std::function<void(QJsonObject)> forward;
    bool host,clipboardOk=false,filesOk=false,reportedBusy=false,submitted=false;
    QString nonce;
    const QString wireMarker=QStringLiteral(" \u00b7 RemoteX");
    const QString outbound=QString("RemoteX 剪贴板验证 📋\n%1 controller").arg(nonce);
    const QString inbound=QString("RemoteX 剪贴板验证 📋\n%1 receiver").arg(nonce);
    QTemporaryDir folder;
    QPointer<QDialog> window;
    std::unique_ptr<QMimeData> original;
    bool clipboardProtected=false;
    QElapsedTimer copy,snapshotDelay;
    int phase=0,snapshotAttempts=0;
};

#endif

class Pattern : public QWidget {
public:
    Pattern() {
        animate.setTimerType(Qt::PreciseTimer);
        connect(&animate,&QTimer::timeout,this,[this]{update();});
    }
    int mouse=0,keys=0;
    QTimer animate;
    QElapsedTimer movement;
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        movement.start();
        animate.start(5);
        record(QString("Pattern display %1 Hz").arg(screen()->refreshRate()));
    }
    void paintEvent(QPaintEvent*)override{
        QPainter p(this);
        p.fillRect(rect(),QColor(20,120,210));
        p.fillRect(0,0,width()/2,height()/2,QColor(230,40,80));
        p.fillRect(width()/2,height()/2,width()/2,height()/2,QColor(35,195,65));
        // Keep the capture moving while preserving the two colour probes.
        const int offset=int(movement.elapsed()*2%144);
        for (int x=offset-144;x<width();x+=144) {
            p.fillRect(x,height()*3/5,74,height()/10,QColor(249,182,39));
            p.fillRect(width()-x,height()*4/5,26,height()/9,QColor(155,59,217));
        }
        p.fillRect(width()*2/5,height()/4,width()/5,height()/6,
                   mouse && (keys%2)?Qt::white:Qt::black);
        p.fillRect(20,20,480,66,Qt::white);
        p.setPen(QColor(21,30,52));
        QFont textFont("Microsoft YaHei UI");
        textFont.setPixelSize(13);
        p.setFont(textFont);
        p.drawText(30,44,QStringLiteral("远程桌面  连接质量  AaBb  0123456789   1080p"));
        p.drawText(30,68,QStringLiteral("文件  编辑  查看  帮助    RemoteX  1Il  0Oo"));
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
// Time the app-level path from sending input through capture, encoding, transport,
// decoding and the next matching Qt paint. Physical display scanout is excluded.
class InputRoundTrip final : public QObject {
public:
    void sent(const QImage &picture) {
        expectWhite=!white(picture);
        elapsed.start();
    }
    bool awaiting() {
        if (elapsed.isValid() && elapsed.elapsed()>=2000) {
            ++timeouts;
            elapsed.invalidate();
        }
        return elapsed.isValid();
    }
    bool received() const {return !times.empty();}
    void report() {
        const bool pending=awaiting();
        record(QString("Input timeouts=%1 pending=%2").arg(timeouts).arg(pending));
        if (times.empty()) {record("No input echo received");return;}
        std::sort(times.begin(),times.end());
        record(QString("Input to matching paint count=%1 median=%2 ms p95=%3 ms")
               .arg(times.size()).arg(times[(times.size()-1)/2]).arg(times[(times.size()*95-1)/100]));
    }
protected:
    bool eventFilter(QObject *object,QEvent *event) override {
        if (event->type()==QEvent::Paint && awaiting()) {
            const auto picture=static_cast<Viewer*>(object)->currentFrame();
            if (picture.isNull()) return false;
            if (white(picture)==expectWhite) {
                times.append(elapsed.nsecsElapsed()/1000000.0);
                elapsed.invalidate();
            }
        }
        return false;
    }
private:
    static bool white(const QImage &picture) {
        return picture.pixelColor(picture.width()/2,36*picture.height()/100).lightness()>200;
    }
    bool expectWhite=false;
    int timeouts=0;
    QElapsedTimer elapsed;
    QList<double> times;
};

// Exercise the production widgets without enrolling the test executable as a real receiver.
static int localUiTest(QApplication &app) {
#ifdef RX_PORTABLE
    if (QFileInfo::exists(portable::config())) return 10;
#endif
    Window w;
    w.timer.stop();
    w.working=true;
    w.remember->setChecked(false);
    w.show();
    auto inspect=[&](const QString &page) {
        QEventLoop settle;
        QTimer::singleShot(300,&settle,&QEventLoop::quit);
        settle.exec();
        record(QString("%1 %2x%3").arg(page).arg(w.width()).arg(w.height()));
        return !app.arguments().contains("--snapshot") || w.grab().save(page+".png");
    };
    w.localCode="872391406";
    w.deviceId="ui-test-local";
    w.lastHeartbeat.start();
    w.updateActions();
    if (!w.copyButton->isEnabled() || ui::mascot(96).isNull() || !inspect("home") ||
        w.email->isVisible() || !w.openLoginButton->isVisible()) return 11;
    const auto initialSize=w.size();
    w.openLoginButton->click();
    if (!inspect("login") || !w.email->isVisible() || w.email->window()!=&w || w.copyButton->isVisible() ||
        w.size()!=initialSize || w.openLoginButton->isVisible()) return 27;
    w.resize(950,610);
    w.server->show();
    w.loginButton->click();
    if (!w.loginFeedback.isVisible() || w.signing || !inspect("login-error") || w.size()!=QSize(950,610)) return 28;
    w.email->setText("test@example.test");
    w.password->setText("local-only");
    w.enrolling=true;
    w.loginButton->click();
    if (!w.signing || !w.queuedLogin || !w.loginBack->isEnabled()) return 35;
    w.loginBack->click();
    w.enrolling=false;
    if (w.signing || w.queuedLogin) return 36;
    if (!w.password->text().isEmpty() || !w.copyButton->isVisible() || w.loginFeedback.isVisible()) return 29;
    w.resize(initialSize);
    w.openLoginButton->click();
    w.server->setText("https://127.0.0.1:1");
    w.password->setText("local-only");
    w.loginButton->click();
    if (!w.signing || !w.loginReply) return 37;
    QKeyEvent escape(QEvent::KeyPress,Qt::Key_Escape,Qt::NoModifier);
    QApplication::sendEvent(w.email,&escape);
    app.processEvents();
    if (w.email->isVisible() || !w.openLoginButton->isVisible() || w.signing || w.loginReply ||
        w.loginFeedback.isVisible() || !w.password->text().isEmpty() || !w.access.isEmpty()) return 30;
    w.openLoginButton->click();
    record("Same-window login, validation, cancel queued and pending login, password clear and Escape verified");
    w.access="ui-test";
    w.setAccountLabel("demo@example.test");
    auto device=[](QString id,QString name,QString code,bool online){
        return QJsonObject{{"id",id},{"name",name},{"code",code},{"online",online},
                           {"os","Windows"},{"version",RX_VERSION}};
    };
    w.deviceData={device(w.deviceId,"旅行笔记本",w.localCode,true),
                  device("ui-test-work","工作室电脑","467812905",true),
                  device("ui-test-family","客厅电脑","260548179",false)};
    w.home();
    w.updateActions();
    w.renderDevices();
    if (w.quality->checkedId()!=0) return 19;
    w.quality->button(2)->setChecked(true);
    const auto selectedProfile=streamProfile(static_cast<StreamQuality>(w.quality->checkedId()));
    if (selectedProfile.fps!=120 || selectedProfile.width!=1920 || selectedProfile.height!=1080 || w.quality->button(0)->isChecked()) return 26;
    const auto narrow=streamProfile(StreamQuality::Competitive,3000);
    if (narrow.fps!=60 || narrow.height!=720 || narrow.bitrateKbps!=1800) return 31;
    const auto fast=streamProfile(StreamQuality::Competitive,65000);
    if (fast.fps!=120 || fast.height!=1080 || fast.bitrateKbps!=28000) return 32;
    const auto clear=streamProfile(StreamQuality::Clear,2000);
    if (clear.height!=1080 || clear.fps!=30 || clear.bitrateKbps!=1200) return 33;
    const auto smooth=streamProfile(StreamQuality::Smooth,65000);
    if (smooth.fps!=60 || smooth.height!=720 || smooth.bitrateKbps!=8000) return 34;
    if (!inspect("devices") || w.selected(w.devices)!="ui-test-work" || !w.connectButton->isEnabled()) return 12;
    w.quality->button(1)->setChecked(true);
    if (w.quality->checkedId()!=1 || w.quality->button(0)->isChecked()) return 20;
    w.resize(950,610);
    if (!inspect("compact") || w.width()>950 || w.height()>610) return 13;
    w.search->setText("260 548 179");
    if (w.devices.rowCount()!=1 || w.selected(w.devices)!="ui-test-family" || w.connectButton->isEnabled()) return 14;
    w.search->setText("none");
    if (w.devices.rowCount()!=0 || w.copyId->isEnabled()) return 15;
    w.search->clear();
    for (int i=0;i<40;++i) {
        const auto index=QString::number(i);
        w.deviceData.append(device("test-"+index,"Test "+index,QString::number(100000000+i),true));
    }
    w.renderDevices();
    w.devices.selectRow(21);
    app.processEvents();
    auto *bar=w.devices.verticalScrollBar();
    bar->setValue(340);
    QPersistentModelIndex selected(w.devices.currentIndex());
    const auto peer=w.selected(w.devices);
    auto changed=w.deviceData[21].toObject();
    changed["online"]=false;
    w.deviceData[21]=changed;
    w.renderDevices();
    app.processEvents();
    if (!selected.isValid() || w.selected(w.devices)!=peer || bar->value()!=340 || w.connectButton->isEnabled()) return 16;
    int changes=0;
    auto *model=w.devices.model();
    QObject guard;
    QObject::connect(model,&QAbstractItemModel::dataChanged,&guard,[&]{++changes;});
    QObject::connect(model,&QAbstractItemModel::rowsInserted,&guard,[&]{++changes;});
    QObject::connect(model,&QAbstractItemModel::rowsRemoved,&guard,[&]{++changes;});
    QObject::connect(model,&QAbstractItemModel::modelReset,&guard,[&]{++changes;});
    QElapsedTimer elapsed;
    elapsed.start();
    for (int i=0;i<100;++i) {
        changed["last_seen"]=i;
        w.deviceData[21]=changed;
        w.renderDevices();
    }
    record(QString("100 refreshes, 43 devices, %1 model updates in %2 ms").arg(changes).arg(elapsed.elapsed()));
    if (changes || !selected.isValid() || bar->value()!=340) return 21;
    w.devices.selectRow(1);
    w.connectionTitle->setText("正在连接  467 812 905");
    w.connectStarted.start();
    w.statusPanel->hide();
    w.connectionPanel->show();
    w.setConnectionPhase("正在建立加密连接…");
    if (!inspect("progress") || w.height()>610 || !w.cancelConnection->isVisible()) return 17;
    w.endProgress();
    if (!w.statusPanel->isVisible() || w.connectionPanel->isVisible()) return 18;
    record("Workspace layout, device filter, selection, scroll and status verified");
    Viewer screen(&w);
    screen.show();
    app.processEvents();
    if (app.arguments().contains("--snapshot") && !screen.grab().save("pairing.png")) return 22;
    int framesStarted=0;
    screen.firstFrame=[&](QSize){++framesStarted;};
    QImage frame(64,36,QImage::Format_RGB32);
    for (int i=0;i<100;++i) {
        frame.fill(qRgb(i,0,0));
        screen.present(frame);
    }
    app.processEvents();
    if (framesStarted!=1 || screen.currentFrame().pixelColor(0,0).red()!=99) return 23;
    screen.setRemoteLocked(true);
    screen.present(frame);
    app.processEvents();
    if (!screen.currentFrame().isNull()) return 24;
    screen.setRemoteLocked(false);
    screen.present(frame);
    app.processEvents();
    if (framesStarted!=1 || screen.currentFrame().isNull()) return 25;
    record("Latest frame displayed after burst, cleared on lock and recovered on unlock");
    return 0;
}

int main(int argc,char**argv){
    QApplication app(argc,argv);
    app.styleHints()->setColorScheme(Qt::ColorScheme::Light);
#ifdef Q_OS_WIN
    if (app.arguments().contains("--local-files")) return ToolsProbe::localFileTest(app);
#endif
    QSslSocket::setActiveBackend("openssl");
    app.setOrganizationName("RemoteX-Lab");
    app.setApplicationName("TwoWindowsProbe");
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,QDir::currentPath());
    if (app.arguments().contains("--local-ui")) return localUiTest(app);
    QFile cfg("probe.json");
    if (!cfg.open(QIODevice::ReadOnly))return 2;
    auto data=QJsonDocument::fromJson(cfg.readAll()).object();
    cfg.close();
    const bool host=data["host"].toBool();
#ifdef Q_OS_LINUX
    // Only the dedicated Windows lab receiver handles test approvals.
    if (host || !data["tools_probe"].toString().isEmpty()) return 3;
#endif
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
    const bool competitive=data["competitive"].toBool();
    if (competitive) w.quality->button(int(StreamQuality::Competitive))->setChecked(true);
#ifdef Q_OS_WIN
    const auto nonce=data["tools_probe"].toString();
    std::unique_ptr<ToolsProbe> tools;
    if (!nonce.isEmpty()) {
        tools=std::make_unique<ToolsProbe>(w.desktop,host,nonce);
        if (!tools->prepare()) return 9;
        if (host) {
            const auto sharing=w.desktop.sharing;
            w.desktop.sharing=[&,sharing](bool active){
                if (active && !tools->activateShare()) app.exit(9);
                sharing(active);
            };
        }
    }
    const auto toolsReady=[&]{return !tools || tools->passed();};
#else
    const auto toolsReady=[] {return true;};
#endif
    w.show();
    w.server->setText(origin);
    if(!guest){
        w.openLoginButton->click();
        if (!w.email->isVisible()) return 27;
        w.email->setText(email);
        w.password->setText(data["password"].toString());
        w.loginButton->click();
    }
    auto peer=data["peer"].toString();
    QString previous;
    bool passed=false;
    bool clicked=false,started=false,pressed=false,announced=false,firstFrame=false;
    QTimer tick;
    QElapsedTimer clock,live,frameClock,lastInput;
    InputRoundTrip roundTrip;
    const int durationMs=qBound(10000,data["duration_ms"].toInt(10000),45000);
    int lastInputPaint=0;
    int initialDecoded=0,initialPainted=0,initialConverted=0,initialRefreshed=0;
    quint64 initialDrawingUs=0;
    clock.start();
    Pattern pattern;
    SDL_AudioDeviceID tone=0;
    QObject::connect(&tick,&QTimer::timeout,&app,[&]{
        if(previous!=w.status.text()){previous=w.status.text();record(previous);}
        if(clock.elapsed()>120000){record("timeout");app.exit(5);return;}
        if (!w.desktop.session().isEmpty()) started=true;
        if (started && w.desktop.session().isEmpty()){
            record("closed");
            app.exit((host?(pattern.mouse && pattern.keys && tone):passed) && toolsReady()?0:4);
            return;
        }
#ifdef Q_OS_WIN
        if (tools) tools->tick(&w);
#endif
        if(host && (started || (guest && announced))){
            if(!pattern.isVisible()){
                pattern.setWindowFlag(Qt::WindowStaysOnTopHint);
                pattern.showFullScreen();
                pattern.raise();
                pattern.activateWindow();
            }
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
            if (firstFrame && frameClock.elapsed()>=durationMs &&
                (toolsReady() || frameClock.elapsed()>=25000)) {
                if (!toolsReady()) record("Session tools did not finish");
                if (auto *hint=screen->findChild<QLabel*>("clipboardNotice"); hint && hint->isVisible())
                    record("Windows clipboard busy notice visible");
                const auto seconds=frameClock.elapsed()/1000.0;
                const auto decoded=(screen->frames.load()-initialDecoded)/seconds;
                const auto painted=(screen->presentedFrames()-initialPainted)/seconds;
                record(QString("Motion %1 s decoded=%2 fps painted=%3 fps")
                       .arg(seconds,0,'f',2).arg(decoded,0,'f',1).arg(painted,0,'f',1));
                record(QString("Frame path converted=%1/s GUI=%2/s draw=%3 ms")
                       .arg((screen->converted.load()-initialConverted)/seconds,0,'f',1)
                       .arg((screen->refreshed-initialRefreshed)/seconds,0,'f',1)
                       .arg((screen->drawingUs-initialDrawingUs)/1000.0/std::max(1,screen->presentedFrames()-initialPainted),0,'f',2));
                record(QString("Stage ms pair=%1 info=%2 list=%3 launch=%4 rtsp=%5")
                    .arg(screen->pairingMs.load()).arg(screen->infoMs.load()).arg(screen->listMs.load())
                    .arg(screen->launchMs.load()).arg(screen->rtspMs.load()));
                RTP_VIDEO_STATS stats{};
                LiGetRTPVideoStats(&stats);
                record(QString("RTP video=%1 fec=%2 repaired=%3 failed=%4 reordered=%5 invalid=%6")
                    .arg(stats.packetCountVideo).arg(stats.packetCountFec).arg(stats.packetCountFecRecovered)
                    .arg(stats.packetCountFecFailed).arg(stats.packetCountOOS).arg(stats.packetCountInvalid));
                roundTrip.report();
                passed=passed && roundTrip.received();
                if (auto *hud=screen->findChild<QLabel*>("performanceHud"); hud && hud->isVisible())
                    record("Performance panel: "+hud->text().replace('\n'," "));
                record("ending");w.decide("ended");return;
            }
            auto image=screen->currentFrame();
            if(!image.isNull()){
                if(!firstFrame){
                    firstFrame=true;
                    frameClock.start();
                    initialDecoded=screen->frames.load();
                    initialConverted=screen->converted.load();
                    initialRefreshed=screen->refreshed;
                    initialDrawingUs=screen->drawingUs;
                    initialPainted=screen->presentedFrames();
                    screen->installEventFilter(&roundTrip);
                    const auto target=screen->requestedStream();
                    record(QString("Target=%1 fps display=%2 Hz request=%3x%4 %5 kbps").arg(target.fps)
                           .arg(screen->screen()->refreshRate()).arg(target.width).arg(target.height).arg(target.bitrateKbps));
                    if(!w.connectionPanel->isHidden()){record("connection progress remained visible after first frame");app.exit(8);return;}
                    record("first frame displayed; connection progress cleared");
                }
                auto c=image.pixelColor(image.width()/4,image.height()/4);
                auto d=image.pixelColor(image.width()*3/4,image.height()*3/4);
                const bool matched=screen->connected && c.red()>170 && c.green()<95 && d.green()>130 && d.red()<90;
                if (matched && data["text_sample"].toBool() && frameClock.elapsed()>5000) {
                    data.remove("text_sample");
                    image.copy(20,20,480,66).save("text-sample.png");
                }
                if(!pressed && matched){
                    pressed=true;
                    record("test pattern matched");
                    if (competitive) {
                        screen->raise();
                        screen->activateWindow();
                        QKeyEvent metrics(QEvent::KeyPress,Qt::Key_F8,Qt::NoModifier);
                        QApplication::sendEvent(screen,&metrics);
                        if (screen->isActiveWindow()) {
                            QKeyEvent capture(QEvent::KeyPress,Qt::Key_F7,Qt::NoModifier);
                            QApplication::sendEvent(screen,&capture);
                            const bool captured=screen->windowTitle().contains("释放鼠标");
                            QFocusEvent lost(QEvent::FocusOut);
                            QApplication::sendEvent(screen,&lost);
                            if (captured && screen->windowTitle().contains("游戏鼠标")) record("Game mouse enabled and released on focus loss");
                            else record("Game mouse capture unavailable");
                        }
                    }
                    QPointF pt(screen->width()/2,screen->height()/2);
                    for(auto type:{QEvent::MouseMove,QEvent::MouseButtonPress,QEvent::MouseButtonRelease}){
                        QMouseEvent e(type,pt,pt,Qt::LeftButton,Qt::LeftButton,Qt::NoModifier);
                        QApplication::sendEvent(screen,&e);
                    }
                }
                if (pressed && matched && !roundTrip.awaiting() && screen->presentedFrames()>lastInputPaint &&
                    (!lastInput.isValid() || (competitive && lastInput.elapsed()>=450))) {
                    lastInputPaint=screen->presentedFrames();
                    lastInput.start();
                    roundTrip.sent(image);
                    for(auto type:{QEvent::KeyPress,QEvent::KeyRelease}){
                        QKeyEvent e(type,Qt::Key_F15,Qt::NoModifier,0,0x7e,0);
                        QApplication::sendEvent(screen,&e);
                    }
                }
                if(live.elapsed()%1000<200){
                    const QString summary=QString("%1x%2 frames=%3 audio=%4 peak=%5 SDL_consumed=%6").arg(image.width()).arg(image.height()).arg(screen->frames.load()).arg(screen->samples.load()).arg(screen->peak.load()).arg(screen->played.load());
                    record(summary);
                    const auto target=screen->requestedStream();
                    if(pressed && image.size()==QSize(target.width,target.height) && screen->frames>30 &&
                       screen->peak>200 && screen->played>48000 && roundTrip.received()) passed=true;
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
