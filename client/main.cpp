#include "credentials.h"
#include "transfers.h"
#include "desktop.h"
#include "platformroute.h"
#include <QRegularExpression>
#include "workspace.h"
#include <QButtonGroup>
#include <QDateTime>
#include <QSignalBlocker>
#include <QScrollBar>
#include <QTextDocument>
#include <QDialog>
#include <QDialogButtonBox>

#include <QApplication>
#include "textclipboard.h"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QFormLayout>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocalSocket>
#include <QLockFile>
#include <QStandardPaths>
#include <QLocalServer>
#include <QDir>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QPushButton>
#include <QPropertyAnimation>
#include <QSettings>
#include <QKeyEvent>
#include <QSslSocket>
#include <QStackedWidget>
#include <QSysInfo>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QCheckBox>
#include <QStyleHints>
#include <QProgressBar>
#include <functional>
#ifdef RX_PORTABLE
#include "portable.h"
#endif

#ifdef Q_OS_WIN
constexpr bool supportsTrustedHost = true;
#else
constexpr bool supportsTrustedHost = false;
#endif

class Window final : public QWidget {
public:
    Window()
    {
        setWindowTitle("RemoteX");
#ifdef RX_PORTABLE
        setWindowTitle("RemoteX · 便携版");
#endif
        setObjectName("workspace");
        setWindowIcon(ui::logo());
        setStyleSheet(ui::style());
        resize(1090,680);
        setMinimumSize(950,610);
        makeWorkspace();
        ui::installMotion(this);
        for (auto *slide : {&pageSlide, &contentSlide}) {
            slide->setDuration(210);
            slide->setPropertyName("pos");
            slide->setEasingCurve(QEasingCurve::OutCubic);
        }
        desktop.report=[this](QString text){status.setText(text);};
        desktop.progress=[this](QString phase){setConnectionPhase(phase);};
        desktop.connected=[this](QString mode,QSize size){
            const auto elapsed=connectStarted.isValid()?QString(" · %1 秒")
                .arg(connectStarted.elapsed()/1000.0,0,'f',1):QString();
            endProgress();
            status.setText(QString("已连接 · %1 · %2 × %3%4").arg(mode).arg(size.width()).arg(size.height()).arg(elapsed));
        };
        desktop.ended=[this](QString id,QString reason){
            endProgress();
            status.setText(reason);
            request("PATCH","/connections/"+id,deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
        };
        connect(&devices,&QTableWidget::cellDoubleClicked,this,[this]{requestConnection();});
        timer.setInterval(1700);
        connect(&timer, &QTimer::timeout, this, [this] { tick(); });
        changeRetry.setSingleShot(true);
        connect(&changeRetry,&QTimer::timeout,this,&Window::waitForChanges);
        connect(&progressTimer,&QTimer::timeout,this,[this]{renderConnectionPhase();});
        loadReceiver();
        timer.start();
        QTimer::singleShot(0, this, [this] {
            if (remember->isChecked() && !signing && access.isEmpty()) signIn(true);
            tick();
        });
    }

    void handoff(const QString &url) {
        auto m=QRegularExpression("^remotex://connect/([A-Za-z0-9_-]{43})$").match(url);
        if(!m.hasMatch())return;
        showNormal(); raise(); activateWindow();
        ticket=m.captured(1);
        if (access.isEmpty()) {
            showLogin();
            loginNotice("请登录与网页相同的账号以连接设备",false);
        } else tick();
    }
    ~Window() override {
        stopChangeWait();
        // Desktop is destroyed after the widgets referenced by its callback.
        desktop.sharing={};
        desktop.stop();
    }

private:
    using Completion = std::function<void(int, const QJsonDocument &)>;
    Desktop desktop{this};
    QString waiting,ticket;
    QString connectionPhase;
    bool accepting=false;
    PlatformRoute apiRoute,changeRoute;
    QNetworkAccessManager network;
    // A six-second change wait must not delay interactive approval or login.
    QNetworkAccessManager changeNetwork;
    QPointer<QNetworkReply> loginReply;
    QPointer<QNetworkReply> changeReply;
    QTimer changeRetry;
    int changeBackoff=2000;
    bool eventsPending=false;
#ifdef RX_PORTABLE
    QSettings settings{portable::config(),QSettings::IniFormat};
#else
    QSettings settings;
#endif
    QElapsedTimer lastRefresh, lastHeartbeat, connectStarted;
    QTimer timer,progressTimer;
    QUrl origin;
    // Child widgets that live by value must be destroyed before their parents.
    QStackedWidget content, pages, middle;
    QPropertyAnimation pageSlide, contentSlide;
    QLabel status, identity, loginFeedback;
    QLineEdit *server = nullptr, *email = nullptr, *password = nullptr, *search = nullptr;
    QCheckBox *remember = nullptr;
    QPushButton *loginButton = nullptr, *openLoginButton = nullptr, *loginBack = nullptr;
    QTableWidget devices, sessions;
    QJsonArray deviceData, sessionData;
    QByteArray access, refresh, deviceKey;
    QString deviceId, profile;
    int generation = 0;
    bool working = false, requesting=false;
    bool signing=false, paused=false, sharing=false, enrolling=false;
    bool queuedLogin=false;
    QString receiverPath, localCode, incomingId, incomingPeer;
    QLabel *localNumber=nullptr,*availability=nullptr,*heading=nullptr,*deviceInfo=nullptr,*detailCode=nullptr;
    QLabel *incomingText=nullptr,*listCount=nullptr,*emptyList=nullptr,*detailHint=nullptr;
    QWidget *incoming=nullptr,*accountTools=nullptr;
    QWidget *connectionPanel=nullptr,*statusPanel=nullptr;
    ui::Landscape *deviceScene=nullptr;
    QString displayedDevice;
    QPushButton *copyCode=nullptr,*copyId=nullptr;
    QLabel *connectionTitle=nullptr,*connectionDetail=nullptr;
    QPushButton *cancelConnection=nullptr;
    QButtonGroup *quality=nullptr;
    bool cancelRequested=false;
    QLineEdit *destination=nullptr;
    QPushButton *pauseButton=nullptr,*copyButton=nullptr,*connectButton=nullptr,*fileButton=nullptr;
    QPushButton *endButton=nullptr,*listButton=nullptr,*historyButton=nullptr,*codeButton=nullptr;
    QPushButton *trustButton=nullptr,*backButton=nullptr,*receiveAction=nullptr;
    QByteArray pendingReceiver;

    QPushButton *button(QBoxLayout *layout, QString text, std::function<void()> action,
                        const char *style="", ushort icon=0)
    {
        auto *item=new QPushButton(text);
        item->setObjectName(style);
        item->setCursor(Qt::PointingHandCursor);
        if(icon) {
            item->setIcon(ui::glyph(icon,item->objectName()=="primary" ? QColor(Qt::white) : QColor("#6255DF")));
            item->setIconSize(QSize(22,22));
        }
        connect(item,&QPushButton::clicked,this,std::move(action));
        layout->addWidget(item);
        return item;
    }

    void makeLogin()
    {
        auto *page = new QWidget;
        auto *outer=ui::column(page,24,12);
        outer->setSpacing(0);
        auto *header=new QHBoxLayout;
        loginBack=button(header,"返回",[this]{leaveLogin();},"plain",0xE72B);
        loginBack->setFixedWidth(126);
        loginFeedback.setTextFormat(Qt::PlainText);
        loginFeedback.setWordWrap(true);
        loginFeedback.setAlignment(Qt::AlignCenter);
        header->addStretch();
        header->addWidget(&loginFeedback);
        header->addStretch();
        button(header,"平台地址",[this]{
            server->setVisible(server->isHidden());
            if (server->isVisible()) server->setFocus();
        },"plain",0xE713)->setFixedWidth(126);
        outer->addLayout(header);
        outer->addStretch();
        auto *card=new QWidget;
        card->setObjectName("loginCard");
        card->setAttribute(Qt::WA_StyledBackground);
        card->setFixedWidth(434);
        outer->addWidget(card,0,Qt::AlignHCenter);
        outer->addStretch();
        auto *layout=ui::column(card,36,22);
        layout->setSpacing(9);
        auto *logo=ui::label({});
        logo->setPixmap(ui::mascot(88));
        layout->addWidget(logo,0,Qt::AlignCenter);
        layout->addWidget(ui::label("登录 RemoteX","heading"),0,Qt::AlignCenter);
        layout->addSpacing(5);
        server = new QLineEdit(settings.value("server", "https://remotex.astrogate.online").toString());
        server->setAccessibleName("平台地址");
        server->setPlaceholderText("https://remotex.astrogate.online");
        email = new QLineEdit(settings.value("email").toString());
        email->setPlaceholderText("数字账号或邮箱");
        email->setAccessibleName("账号或邮箱");
        email->setClearButtonEnabled(true);
        email->addAction(ui::glyph(0xE77B),QLineEdit::LeadingPosition);
        password = new QLineEdit;
        password->setEchoMode(QLineEdit::Password);
        password->setPlaceholderText("请输入密码");
        password->setAccessibleName("密码");
        password->addAction(ui::glyph(0xE72E),QLineEdit::LeadingPosition);
        remember = new QCheckBox("在这台电脑上保持登录");
        remember->setChecked(settings.value("remember", false).toBool());
        layout->addWidget(server);
        server->hide();
        layout->addWidget(ui::label("账号","section"));
        layout->addWidget(email);
        layout->addWidget(ui::label("密码","section"));
        layout->addWidget(password);
        layout->addWidget(remember);
        loginButton=button(layout,"登录",[this]{signIn(false);},"primary");
        loginButton->setMinimumHeight(46);
        loginFeedback.hide();
        connect(email,&QLineEdit::returnPressed,this,[this]{password->setFocus();});
        connect(password,&QLineEdit::returnPressed,this,[this]{signIn(false);});
        content.addWidget(page);
    }

    void makeRail(QHBoxLayout *body)
    {
        auto *rail=new QWidget;
        rail->setObjectName("rail");
        rail->setFixedWidth(188);
        auto *nav=ui::column(rail,16,14);
        nav->setSpacing(6);
        auto *brand=new QHBoxLayout;
        brand->setSpacing(9);
        auto *badge=ui::label({});
        badge->setPixmap(windowIcon().pixmap(40,40));
        brand->addWidget(badge);
        brand->addWidget(ui::label("RemoteX","brand"),1);
        nav->addLayout(brand);
        nav->addSpacing(22);
        identity.setTextFormat(Qt::PlainText);
        identity.setObjectName("section");
        identity.setContentsMargins(12,0,0,0);
        identity.setText("未登录");
        nav->addWidget(&identity);
        openLoginButton=button(nav,"登录",[this]{showLogin();},"primary",0xE77B);
        openLoginButton->setMinimumHeight(42);
        availability=ui::label("正在连接平台");
        availability->setContentsMargins(12,0,0,0);
        nav->addWidget(availability);
        nav->addSpacing(20);
        listButton=button(nav,"  远程桌面",[this]{home();},"nav",0xE7F4);
        historyButton=button(nav,"  连接记录",[this]{showSection(2);},"nav",0xE81C);
        auto *group=new QButtonGroup(this);
        for(auto *item:{listButton,historyButton}){item->setCheckable(true);group->addButton(item);}
        listButton->setChecked(true);
        button(nav,"  授权管理",[this]{showGrants();},"nav",0xE72E);
        nav->addStretch();
        accountTools=new QWidget;
        auto *account=ui::column(accountTools,0,0);
        account->setSpacing(6);
        button(account,"  修改密码",[this]{changePassword();},"nav",0xE8D7);
        button(account,"  退出登录",[this]{signOut();},"nav",0xE8AC);
        nav->addWidget(accountTools);
        accountTools->hide();
#ifdef RX_PORTABLE
        button(nav,"  网页唤起",[this]{toggleProtocol();},"nav",0xE71B);
        nav->addWidget(ui::label("   便携版    " RX_VERSION));
#elif defined(Q_OS_LINUX)
        nav->addWidget(ui::label("   Linux    " RX_VERSION));
#else
        nav->addWidget(ui::label("   Windows    " RX_VERSION));
#endif
        body->addWidget(rail);
    }

    void makeReceiver(QWidget *parent)
    {
        auto *layout=ui::column(parent,26,20);
        layout->setSpacing(10);
        layout->addWidget(ui::label("接收远程连接","heading"));
        auto *computer=ui::label(QSysInfo::machineHostName());
        computer->setWordWrap(true);
        layout->addWidget(computer);
        layout->addStretch(1);
        auto *scene=new ui::Landscape(ui::Landscape::Center);
        scene->setFixedHeight(171);
        layout->addWidget(scene);
        layout->addStretch(1);
        layout->addWidget(ui::label("本机设备码","section"),0,Qt::AlignCenter);
        localNumber=ui::label("正在获取…","number");
        localNumber->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(localNumber,0,Qt::AlignCenter);
        auto *actions=new QHBoxLayout;
        actions->addStretch();
        copyButton=button(actions,"复制设备码",[this]{copyLocal();},"primary",0xE8C8);
        pauseButton=button(actions,"暂停接收",[this]{toggleReceiver();});
        copyButton->setMinimumSize(140,42);
        pauseButton->setMinimumSize(132,42);
        actions->addStretch();
        layout->addLayout(actions);
        auto *hint=ui::label("发送设备码后，请核对首次连接请求。");
        hint->setAlignment(Qt::AlignCenter);
        hint->setWordWrap(true);
        layout->addWidget(hint);
        layout->addStretch(1);
        backButton=button(layout,"返回设备列表",[this]{home();},"plain",0xE72B);
        backButton->hide();
    }

    void makeList(QWidget *page)
    {
        auto *layout=ui::column(page,20,22);
        auto *actions=new QHBoxLayout;
        actions->addWidget(ui::label("设备列表","heading"),1);
        button(actions,"刷新",[this]{tick();},"plain",0xE72C);
        layout->addLayout(actions);
        search=new QLineEdit;
        search->setClearButtonEnabled(true);
        search->setPlaceholderText("搜索设备名称、设备码或 ID");
        search->addAction(ui::glyph(0xE721),QLineEdit::LeadingPosition);
        layout->addWidget(search);
        connect(search,&QLineEdit::textChanged,this,[this]{renderDevices();});
        auto *summary=new QHBoxLayout;
        summary->addWidget(ui::label("我的设备","section"),1);
        listCount=ui::label("同步中","count");
        summary->addWidget(listCount);
        layout->addLayout(summary);
        configure(devices,{"设备"});
        devices.horizontalHeader()->hide();
        devices.verticalHeader()->setDefaultSectionSize(68);
        devices.setItemDelegate(new ui::DeviceDelegate(&devices));
        devices.setMouseTracking(true);
        devices.setCursor(Qt::PointingHandCursor);
        connect(&devices,&QTableWidget::currentCellChanged,this,[this]{renderDetails();});
        emptyList=ui::label("正在同步设备…");
        emptyList->setAlignment(Qt::AlignCenter);
        layout->addWidget(emptyList);
        layout->addWidget(&devices,1);
        button(layout,"查看本机设备码",[this]{showSection(0);},"",0xE8A5);
    }

    void makeDetails()
    {
        auto *page=new QWidget;
        auto *layout=ui::column(page,24,18);
        layout->setSpacing(8);
        heading=ui::label("选择设备","heading");
        heading->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
        layout->addWidget(heading);
        deviceInfo=ui::label("");
        deviceInfo->setWordWrap(true);
        layout->addWidget(deviceInfo);
        deviceScene=new ui::Landscape(ui::Landscape::Right);
        deviceScene->setFixedHeight(126);
        auto *content=ui::column(deviceScene,17,12);
        content->setSpacing(3);
        content->addStretch();
        content->addWidget(ui::label("设备码","section"));
        detailCode=ui::label("","number");
        detailCode->setTextInteractionFlags(Qt::TextSelectableByMouse);
        content->addWidget(detailCode);
        content->addStretch();
        layout->addWidget(deviceScene);
        auto *copy=new QHBoxLayout;
        copyCode=button(copy,"复制设备码",[this]{copySelected("code");},"",0xE8C8);
        copyId=button(copy,"复制 ID",[this]{copySelected("id");});
        layout->addLayout(copy);
        layout->addStretch(1);
        quality=new QButtonGroup(this);
        auto *qualityRow=new QHBoxLayout;
        qualityRow->setSpacing(5);
        const QStringList profiles={"清晰 2K","流畅 60 帧","电竞 120 帧"};
        for (int id=0;id<profiles.size();++id) {
            auto *option=new QPushButton(profiles.at(id));
            option->setObjectName("quality");
            option->setCheckable(true);
            option->setCursor(Qt::PointingHandCursor);
            const auto profile=preferredProfile(static_cast<StreamQuality>(id));
            option->setToolTip(QString("%1 × %2 · 最高 %3 FPS · %4 Mbps\n按两端屏幕比例、刷新率和可用带宽调整\nF7 游戏鼠标   F8 性能   F11 全屏")
                .arg(profile.width).arg(profile.height).arg(profile.fps).arg(profile.bitrateKbps/1000));
            quality->addButton(option,id);
            qualityRow->addWidget(option,1);
        }
        const int previous=settings.value("viewer/smooth",false).toBool()?1:0;
        const int saved=settings.value("viewer/quality",previous).toInt();
        quality->button(quality->button(saved)?saved:0)->setChecked(true);
        connect(quality,&QButtonGroup::idClicked,this,[this](int id){settings.setValue("viewer/quality",id);});
        layout->addLayout(qualityRow);
        connectButton=button(layout,"连接桌面",[this]{requestConnection();},"primary",0xE7F4);
        connectButton->setMinimumHeight(46);
        receiveAction=button(layout,"暂停接收",[this]{toggleReceiver();});
        receiveAction->setMinimumHeight(46);
        detailHint=ui::label("");
        detailHint->setWordWrap(true);
        layout->addWidget(detailHint);
        trustButton=button(layout,"信任此设备控制本机",[this]{trustDevice();},"plain",0xE72E);
        layout->addStretch(2);
        layout->addWidget(ui::label("通过设备码连接","section"));
        auto *row=new QHBoxLayout;
        destination=new QLineEdit;
        destination->setAccessibleName("对方设备码");
        destination->setPlaceholderText("输入 9 位设备码");
        destination->setClearButtonEnabled(true);
        row->addWidget(destination,1);
        codeButton=button(row,"连接",[this]{connectByCode();},"primary");
        connect(destination,&QLineEdit::returnPressed,this,[this]{connectByCode();});
        layout->addLayout(row);
        codeButton->setMinimumWidth(80);
        pages.addWidget(page);
    }

    void makeWorkspace()
    {
        auto *layout=ui::column(this,0,0);
        layout->setSpacing(0);
        auto *bar=new QHBoxLayout;
        auto *banner=button(bar,"正在共享本机桌面、声音和键鼠   ·   点击停止共享",[this]{decide("ended");},"danger");
        banner->hide();
        desktop.sharing=[this,banner](bool on){sharing=on;banner->setVisible(on);updateActions();};
        layout->addLayout(bar);
        connectionPanel=new QWidget;
        connectionPanel->setObjectName("connectionPanel");
        auto *connection=new QHBoxLayout(connectionPanel);
        connection->setContentsMargins(16,4,8,4);
        connectionTitle=ui::label("正在连接","section");
        connection->setSpacing(14);
        connection->addWidget(connectionTitle);
        connectionDetail=ui::label("");
        connectionDetail->setWordWrap(true);
        connection->addWidget(connectionDetail,1);
        auto *progressBar=new QProgressBar;
        progressBar->setAccessibleName("连接进度");
        progressBar->setRange(0,0);
        progressBar->setTextVisible(false);
        progressBar->setFixedSize(96,6);
        connection->addWidget(progressBar);
        cancelConnection=button(connection,"取消连接",[this]{decide("ended");},"plain");
        connectionPanel->setMinimumHeight(46);
        connectionPanel->hide();
        incoming=new QWidget;
        incoming->setObjectName("incoming");
        auto *invite=new QHBoxLayout(incoming);
        invite->setContentsMargins(18,14,18,14);
        incomingText=ui::label("","section");
        incomingText->setWordWrap(true);
        invite->addWidget(incomingText,1);
        button(invite,"拒绝",[this]{respond("denied");});
        button(invite,"仅本次允许",[this]{respond("approved");},"primary");
        if (supportsTrustedHost) button(invite,"允许并信任",[this]{respond("approved",true);});
        layout->addWidget(incoming);
        incoming->hide();
        auto *workspace=new QWidget;
        auto *body=new QHBoxLayout(workspace);
        body->setContentsMargins(0,15,16,0);
        body->setSpacing(14);
        pages.setObjectName("details");
        makeRail(body);
        middle.setObjectName("list");
        auto *hostPage=new QWidget;
        makeReceiver(hostPage);
        middle.addWidget(hostPage);
        auto *list=new QWidget;
        makeList(list);
        middle.addWidget(list);
        auto *history=new QWidget;
        auto *log=ui::column(history,16,30);
        log->addWidget(ui::label("连接记录","heading"));
        configure(sessions,{"方向","设备","状态"});
        for(int i:{0,2})sessions.horizontalHeader()->setSectionResizeMode(i,QHeaderView::ResizeToContents);
        log->addWidget(&sessions);
        middle.addWidget(history);
        body->addWidget(&middle,11);
        makeDetails();
        body->addWidget(&pages,12);
        content.addWidget(workspace);
        makeLogin();
        layout->addWidget(&content,1);
        auto *footer=new QHBoxLayout;
        footer->setContentsMargins(16,5,16,5);
        footer->addWidget(connectionPanel);
        statusPanel=new QWidget;
        footer->addWidget(statusPanel);
        statusPanel->setMinimumHeight(46);
        auto *bottom=new QHBoxLayout(statusPanel);
        bottom->setContentsMargins(6,0,0,0);
        status.setWordWrap(true);
        status.setTextFormat(Qt::PlainText);
        status.setObjectName("status");
        bottom->addWidget(&status,1);
        fileButton=button(bottom,"文件传输",[this]{
            if (desktop.hasFileChannel()) desktop.showFiles(this);
            else if (!desktop.session().isEmpty()) showTransfers(this,origin,desktop.session(),deviceId,deviceKey);
        },"",0xE8B7);
        endButton=button(bottom,"结束连接",[this]{decide("ended");},"danger");
        layout->addLayout(footer);
        home();
        updateActions();
    }

    static void slideTo(QStackedWidget &stack, QPropertyAnimation &motion, int next) {
        const int previous=stack.currentIndex();
        if (previous==next) return;
        if (motion.state()==QAbstractAnimation::Running) {
            motion.stop();
            stack.currentWidget()->move(motion.endValue().toPoint());
        }
        stack.setCurrentIndex(next);
        if (!stack.isVisible() || !ui::motionEnabled(&stack)) return;
        auto *page=stack.currentWidget();
        const auto destination=stack.contentsRect().topLeft();
        motion.setTargetObject(page);
        motion.setStartValue(destination+QPoint(previous<next?12:-12,0));
        motion.setEndValue(destination);
        motion.start();
    }

    void showSection(int next) {
        slideTo(middle,pageSlide,next);
    }

    void showLogin() {
        if (!access.isEmpty()) return;
        slideTo(content,contentSlide,1);
        if (status.text()==loginFeedback.text()) status.clear();
        (email->text().isEmpty() ? email : password)->setFocus();
    }

    void keyPressEvent(QKeyEvent *event) override {
        if (event->key()==Qt::Key_Escape && content.currentIndex()==1) {
            leaveLogin();
            event->accept();
            return;
        }
        QWidget::keyPressEvent(event);
    }

    void leaveLogin() {
        if (content.currentIndex()!=1) return;
        queuedLogin=false;
        if (loginReply) {
            // Detach this attempt before abort() emits finished. Receiver enrollment
            // and heartbeats belong to the home page and continue independently.
            loginReply->disconnect(this);
            loginReply->abort();
            loginReply->deleteLater();
            loginReply.clear();
        }
        setLoginPending(false);
        password->clear();
        ticket.clear();
        server->setText(origin.toString());
        loginFeedback.clear();
        loginFeedback.hide();
        server->hide();
        slideTo(content,contentSlide,0);
        openLoginButton->setFocus();
    }

    void home(){
        listButton->setChecked(true);
        showSection(access.isEmpty()?0:1);
        pages.setVisible(!access.isEmpty());
        identity.setVisible(!access.isEmpty());
        openLoginButton->setVisible(access.isEmpty());
        slideTo(content,contentSlide,0);
        accountTools->setVisible(!access.isEmpty());
        backButton->setVisible(!access.isEmpty());
        listButton->setText(access.isEmpty()?"  远程桌面":"  设备列表");
    }

#ifdef RX_PORTABLE
    void toggleProtocol()
    {
        QSettings classes("HKEY_CURRENT_USER\\Software\\Classes",QSettings::NativeFormat);
        const bool enable=!portable::owned(classes);
        if(enable && (classes.childGroups().contains("remotex",Qt::CaseInsensitive) ||
            QSettings("HKEY_CLASSES_ROOT\\remotex",QSettings::NativeFormat).contains("shell/open/command/Default"))){
            status.setText("其他应用已关联网页链接，仍可在设备列表中连接。");
            return;
        }
        if(QMessageBox::question(this,"网页唤起",enable?
            "为当前 Windows 用户注册这份便携版？请在移动或删除前解除关联。":"解除这份便携版的网页关联？",
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes)
            status.setText(portable::updateProtocol(classes,enable)?(enable?"已开启网页唤起":"已解除网页唤起"):"关联设置失败");
    }
#endif

    void updateActions()
    {
        const bool active=!desktop.session().isEmpty();
        fileButton->setVisible(active && !connectStarted.isValid());
        endButton->setVisible(active && !sharing && !connectStarted.isValid());
        const int pollInterval=waiting.isEmpty()?1700:250;
        if (timer.interval()!=pollInterval) timer.setInterval(pollInterval);
        const bool ready=!paused && lastHeartbeat.isValid() && lastHeartbeat.elapsed()<35000;
        const auto requirement=receiverRequirement();
        availability->setText(!requirement.isEmpty()?requirement:paused?"已暂停接收":ready?"●  可以接收连接":"正在连接平台");
        pauseButton->setEnabled(requirement.isEmpty());
        receiveAction->setEnabled(requirement.isEmpty());
        const QString styleName=ready?"ready":"hint";
        if (availability->objectName()!=styleName) {
            availability->setObjectName(styleName);
            availability->style()->unpolish(availability);
            availability->style()->polish(availability);
        }
        localNumber->setText(localCode.isEmpty()?QString(paused?"接收已暂停":"正在获取…"):ui::formatted(localCode));
        pauseButton->setText(!requirement.isEmpty()?"仅控制端":paused?"恢复接收":"暂停接收");
        receiveAction->setText(pauseButton->text());
        copyButton->setEnabled(!localCode.isEmpty() && ready);
        loginButton->setEnabled(!signing && !sharing && !accepting);
        openLoginButton->setEnabled(loginButton->isEnabled());
        codeButton->setEnabled(!access.isEmpty() && !deviceId.isEmpty() && !active && waiting.isEmpty() && !requesting);
        for (auto *option:quality->buttons()) option->setEnabled(!active && waiting.isEmpty() && !requesting);
        renderDetails();
    }

    void setConnectionPhase(const QString &phase) {
        if (!connectStarted.isValid()) return;
        connectionPhase=phase;
        status.setText(phase);
        renderConnectionPhase();
    }

    void renderConnectionPhase() {
        if (connectStarted.isValid())
            connectionDetail->setText(QString("%1  ·  已用时 %2 秒").arg(connectionPhase).arg(connectStarted.elapsed()/1000));
    }

    void endProgress() {
        connectStarted.invalidate();
        connectionPanel->hide();
        statusPanel->show();
        progressTimer.stop();
        updateActions();
    }

    void copyLocal(){
        if(localCode.isEmpty())return;
        copyText(localCode,"已复制本机设备码");
    }

    void copyText(const QString &value,const QString &success){
        const auto result=TextClipboard::write(this,value);
        if (result==TextClipboard::Result::Done) status.setText(success);
        else if (result==TextClipboard::Result::Busy) status.setText("本机剪贴板被占用，请稍后重新复制");
        else status.setText("写入剪贴板失败，请重试");
    }

    void toggleReceiver(){
        paused=!paused;
        settings.setValue(receiverPath+"/paused",paused);
        lastHeartbeat.invalidate();
        incoming->hide();
        incomingId.clear();
        if(paused){
            stopChangeWait();
            if(sharing)desktop.stop();
            status.setText("已暂停接收远程请求");
            if(!deviceKey.isEmpty())request("POST","/devices/self/pause",deviceKey,{},[this](int code,const QJsonDocument &data){
                if(code!=204)message(code,data);
            });
        }else{
            status.setText("正在恢复接收…");
            tick();
        }
        updateActions();
    }

    static QString profileFor(const QUrl &url,const QString &account){
        return "profiles/"+QString::fromLatin1(QCryptographicHash::hash(url.toEncoded()+'\n'+account.toUtf8(),QCryptographicHash::Sha256).toHex());
    }

    static QString receiverRequirement(){
#ifdef Q_OS_LINUX
        if (qEnvironmentVariable("XDG_SESSION_TYPE")!="x11" || qEnvironmentVariableIsEmpty("XDG_SESSION_ID") ||
            !qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY"))
            return "接收连接需要本机 X11 桌面";
        if (!QFileInfo("/usr/bin/sunshine").isExecutable() &&
            !QFileInfo(QCoreApplication::applicationDirPath()+"/sunshine/sunshine").isExecutable())
            return "接收连接需要安装 Sunshine";
#endif
        return {};
    }

    void loadReceiver(){
        origin=QUrl(server->text().trimmed());
        origin.setPath({});
        receiverPath=profileFor(origin,"#receiver");
        paused=!receiverRequirement().isEmpty() || settings.value(receiverPath+"/paused",false).toBool();
        profile=settings.value(receiverPath+"/active",receiverPath).toString();
        if(profile==receiverPath && !email->text().isEmpty()){
            auto old=profileFor(origin,email->text().trimmed().toLower());
            if(settings.contains(old+"/device"))profile=old;
        }
        deviceKey=unprotectSecret(settings.value(profile+"/device").toByteArray());
        if(settings.contains(profile+"/device") && deviceKey.isEmpty()){
            paused=true;
            status.setText("无法解密本机凭证，请检查当前系统用户和凭据存储。");
        }
        updateActions();
    }

    static void configure(QTableWidget &table, const QStringList &columns)
    {
        table.setColumnCount(columns.size());
        table.setHorizontalHeaderLabels(columns);
        table.horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table.setSelectionBehavior(QAbstractItemView::SelectRows);
        table.setSelectionMode(QAbstractItemView::SingleSelection);
        table.setEditTriggers(QAbstractItemView::NoEditTriggers);
        table.setShowGrid(false);
        table.setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        table.setTextElideMode(Qt::ElideRight);
        table.verticalHeader()->hide();
    }

    QNetworkReply *request(const QByteArray &method, const QString &path, const QByteArray &credential,
                           const QJsonObject &body, Completion completed, const QUrl &endpoint={})
    {
        QUrl url = endpoint.isEmpty()?origin:endpoint;
        const auto parts = path.split('?');
        url.setPath("/api" + parts.first());
        if (parts.size() > 1)
            url.setQuery(parts.at(1));
        QNetworkRequest req(url);
        req.setTransferTimeout(8000);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        if (!credential.isEmpty())
            req.setRawHeader("Authorization", "Bearer " + credential);
        if(path=="/connections" && method=="POST")
            req.setRawHeader("X-RemoteX-Access",access);
        auto &manager=path=="/devices/self/changes" ? changeRoute.select(req,changeNetwork) : apiRoute.select(req,network);
        auto *reply = manager.sendCustomRequest(req, method, QJsonDocument(body).toJson(QJsonDocument::Compact));
        const int current = generation;
        QTimer::singleShot(12000, reply, [reply] {
            if (!reply->isFinished())
                reply->abort();
        });
        connect(reply, &QNetworkReply::finished, this, [this, reply, current, completed = std::move(completed)] {
            const auto document = reply->isReadable() ? QJsonDocument::fromJson(reply->readAll()) : QJsonDocument{};
            const int code = reply->error() == QNetworkReply::OperationCanceledError ? 0
                : reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            reply->deleteLater();
            if (current == generation)
                completed(code, document);
        });
        return reply;
    }

    void message(int code, const QJsonDocument &document, const QString &success = {})
    {
        if (code >= 200 && code < 300) {
            status.setText(success);
            return;
        }
        const auto key = document.object().value("error").toString();
        const QHash<QString,QString> errors{
            {"invalid_credentials","账号或密码错误"}, {"device_grant_required","目标设备尚未授权本机"},
            {"target_offline","设备码无效或对方未在线"}, {"request_already_open","已有等待中的请求或有效授权"},
            {"controller_login_required","请重新登录后再发起控制"},
            {"connections_paused","管理员已暂停新连接"},
            {"capacity_reached","平台并发已满，请稍后再试"},
            {"device_limit_or_account_disabled","设备绑定失败，请检查账号状态和设备数量"},
            {"transition_unavailable","该请求已失效，或这台设备无权执行此操作"},
            {"try_again_later","请求频率过高，请稍后重试"},
        };
        status.setText(code == 0 ? "平台连接失败，请检查地址、证书和网络"
                                 : errors.value(key, QString("请求失败（HTTP %1）").arg(code)));
    }

    void loginNotice(const QString &text, bool error = true)
    {
        loginFeedback.setStyleSheet(error
            ? "background:#fff0ec;color:#9c281c;padding:8px;border-radius:10px;"
            : "background:#e5f6f0;color:#11594d;padding:8px;border-radius:10px;");
        loginFeedback.setText(text);
        loginFeedback.show();
        if (error && content.currentIndex()!=1) status.setText(text);
    }

    void setLoginPending(bool pending)
    {
        signing = pending;
        for (auto *field : {server, email, password})
            field->setReadOnly(pending);
        remember->setEnabled(!pending);
        loginButton->setEnabled(!pending && !sharing && !accepting);
        openLoginButton->setEnabled(loginButton->isEnabled());
        openLoginButton->setText(pending ? "正在登录…" : "登录");
        loginButton->setText(pending ? "正在登录…" : "登录");
    }

    void signIn(bool automatic)
    {
        if (signing || !access.isEmpty() || sharing || accepting)
            return;
        QUrl endpoint(server->text().trimmed());
        if (!endpoint.isValid() || endpoint.scheme() != "https" || endpoint.host().isEmpty() ||
            !endpoint.userInfo().isEmpty() || endpoint.hasQuery() || endpoint.hasFragment() ||
            (!endpoint.path().isEmpty() && endpoint.path() != "/")) {
            loginNotice("请输入有效的 HTTPS 平台地址，例如 https://remotex.astrogate.online");
            server->show();
            server->setFocus();
            return;
        }
        const auto account = email->text().trimmed().toLower();
        if (account.isEmpty() || (!automatic && password->text().isEmpty())) {
            loginNotice(account.isEmpty() ? "请输入账号或邮箱" : "请输入密码");
            (account.isEmpty() ? email : password)->setFocus();
            return;
        }
        endpoint.setPath({});
        if(enrolling && !automatic){
            queuedLogin=true;
            setLoginPending(true);
            loginNotice("正在注册本机，随后自动登录…",false);
            return;
        }
        const auto loginProfile=profileFor(endpoint,account);
        auto saved = unprotectSecret(settings.value(loginProfile + "/refresh").toByteArray());
        if (automatic && saved.isEmpty())
            return;
        status.clear();
        setLoginPending(true);
        loginNotice(automatic ? "正在恢复登录会话…" : "正在验证账号和密码…", false);
        const QJsonObject body = automatic
          ? QJsonObject{{"refresh_token", QString::fromLatin1(saved)}}
          : QJsonObject{{"email", account}, {"password", password->text()}};
        loginReply=request("POST", automatic ? "/auth/refresh" : "/auth/login", {}, body,
                [this, automatic, loginProfile,endpoint](int code, const QJsonDocument &data) {
            loginReply.clear();
            setLoginPending(false);
            if (code == 401) {
                password->clear();
                if (automatic)
                    settings.remove(loginProfile + "/refresh");
                loginNotice(automatic ? "登录已过期，请重新输入密码。"
                    : "账号或密码错误，请核对后重试。");
                password->setFocus();
                return;
            }
            if (code != 200) {
                if (code == 429)
                    loginNotice("登录过于频繁，请稍后再试。");
                else if (!code)
                    loginNotice("无法连接平台，请检查网络、平台地址和 HTTPS 证书后重试。");
                else
                    loginNotice(QString("登录失败（HTTP %1），请检查平台地址或稍后重试。").arg(code));
                return;
            }
            if (data.object()["access_token"].toString().isEmpty() ||
                data.object()["refresh_token"].toString().isEmpty()) {
                loginNotice("平台未返回有效登录凭证，请核对平台地址。");
                return;
            }
            password->clear();
            loginFeedback.clear();
            loginFeedback.hide();
            server->hide();
            loginFeedback.setStyleSheet({});
            if(sharing || accepting){loginNotice("请先停止本机共享。");return;}
            ++generation;
            stopChangeWait();
            working=false;
            const auto oldOrigin=origin;
            const auto priorDevice=deviceKey;
            const bool claimGuest=profile==receiverPath && origin==endpoint && !priorDevice.isEmpty();
            origin=endpoint;
            receiverPath=profileFor(origin,"#receiver");
            paused=!receiverRequirement().isEmpty() || settings.value(receiverPath+"/paused",false).toBool();
            profile=loginProfile;
            applyTokens(data.object());
            settings.setValue("server", origin.toString());
            settings.setValue("remember", remember->isChecked());
            if (remember->isChecked())
                settings.setValue("email", email->text().trimmed().toLower());
            else
                settings.remove("email");
            deviceKey = unprotectSecret(settings.value(profile + "/device").toByteArray());
            pendingReceiver=claimGuest && deviceKey.isEmpty()?priorDevice:QByteArray{};
            if(!priorDevice.isEmpty() && deviceKey!=priorDevice && pendingReceiver.isEmpty())
                request("POST","/devices/self/pause",priorDevice,{},[](int,const QJsonDocument &){},oldOrigin);
            if(!deviceKey.isEmpty())settings.setValue(receiverPath+"/active",profile);
            deviceId.clear();
            localCode.clear();
            lastHeartbeat.invalidate();
            incomingId.clear();
            incoming->hide();
            sessionData={};
            home();
            updateActions();
            tick();
        },endpoint);
    }

    void setAccountLabel(const QString &account)
    {
        identity.setToolTip(Qt::convertFromPlainText(account));
        identity.setText(identity.fontMetrics().elidedText(account,Qt::ElideMiddle,140));
    }

    void applyTokens(const QJsonObject &data)
    {
        access = data.value("access_token").toString().toLatin1();
        refresh = data.value("refresh_token").toString().toLatin1();
        setAccountLabel(data.value("email").toString());
        lastRefresh.restart();
        if (remember->isChecked())
            settings.setValue(profile + "/refresh", protectSecret(refresh));
        else
            settings.remove(profile + "/refresh");
    }

    void clearSession()
    {
        if(!sharing)desktop.stop();
        requesting=false;
        accepting=false;
        ticket.clear();
        waiting.clear();
        endProgress();
        ++generation;
        stopChangeWait();
        working = false;
        settings.remove(profile + "/refresh");
        access.clear();
        refresh.clear();
        if(!remember->isChecked())email->clear();
        pendingReceiver.clear();
        if(deviceKey.isEmpty())loadReceiver();
        identity.setText("未登录");
        identity.setToolTip({});
        search->clear();
        destination->clear();
        deviceData = {};
        sessionData = {};
        renderDevices();
        renderSessions();
        home();
        updateActions();
        tick();
    }

    void signOut()
    {
        if (working){QTimer::singleShot(200,this,[this]{if(!access.isEmpty())signOut();});return;}
        working = true;
        request("POST", "/auth/logout", access, {}, [this](int code, const QJsonDocument &data) {
            clearSession();
            message(code, data, "已退出登录");
        });
    }

    void changePassword()
    {
        if (working){QTimer::singleShot(200,this,[this]{if(!access.isEmpty())changePassword();});return;}
        bool ok = false;
        const auto current = QInputDialog::getText(this,"修改密码","当前密码",QLineEdit::Password,{},&ok);
        if (!ok)
            return;
        const auto next = QInputDialog::getText(this,"修改密码","新密码（至少 12 字节）",QLineEdit::Password,{},&ok);
        if (!ok)
            return;
        working = true;
        request("POST","/auth/password",access,{{"current",current},{"new",next}},
                [this](int code,const QJsonDocument &data) {
            working = false;
            if (code == 204)
                clearSession();
            message(code,data,"密码已修改，请重新登录");
        });
    }

    bool canWaitForChanges() const {
        return !paused && !signing && !deviceKey.isEmpty() && !deviceId.isEmpty() && lastHeartbeat.isValid();
    }

    void stopChangeWait() {
        changeRetry.stop();
        changeBackoff=2000;
        eventsPending=false;
        if (auto *reply=changeReply.data()) {
            changeReply.clear();
            reply->disconnect(this);
            reply->abort();
            reply->deleteLater();
        }
    }

    // Keep a single, independent wait. Only the usual authenticated event
    // snapshot can start a connection. Periodic polling covers a lost wake-up.
    void waitForChanges() {
        if (!canWaitForChanges() || changeReply || changeRetry.isActive()) return;
        QElapsedTimer elapsed;
        elapsed.start();
        changeReply=request("GET","/devices/self/changes",deviceKey,{},[this,elapsed](int code,const QJsonDocument &data) {
            changeReply.clear();
            if (!canWaitForChanges()) return;
            const bool changed=code==200 && data.object().value("changed").toBool();
            if (!changed && code!=204) {
                // Back off on outages. Older servers may have no /changes route.
                changeRetry.start(code==404 || code==405 ? 300000 : changeBackoff);
                changeBackoff=qMin(60000,changeBackoff*2);
                return;
            }
            changeBackoff=2000;
            const int minimum=changed ? 250 : 6000;
            changeRetry.start(qMax(0,minimum-int(elapsed.elapsed())));
            if (!changed || requesting) return;
            if (working) {
                eventsPending=true;
                return;
            }
            working=true;
            pollEvents();
        });
    }

    void tick()
    {
        if (working || signing || (paused && access.isEmpty()) || origin.scheme()!="https" || origin.host().isEmpty() ||
            !origin.userInfo().isEmpty() || origin.hasQuery() || origin.hasFragment())
            return;
        working = true;
        if (!access.isEmpty() && lastRefresh.elapsed() > 8 * 60 * 1000) {
            request("POST","/auth/refresh",{},{{"refresh_token",QString::fromLatin1(refresh)}},
                    [this](int code,const QJsonDocument &data) {
                working = false;
                if (code == 200) {
                    applyTokens(data.object());
                    tick();
                } else {
                    if (code == 401)
                        clearSession();
                    message(code,data);
                }
            });
            return;
        }
        if (deviceKey.isEmpty()) {
            enrolling=true;
            updateActions();
            QJsonObject details{{"name",QSysInfo::machineHostName()},
                    {"os",QSysInfo::prettyProductName()},{"version",RX_VERSION}};
            if(!pendingReceiver.isEmpty())details.insert("receiver",QString::fromLatin1(pendingReceiver));
            request("POST",access.isEmpty()?"/receivers":"/devices",access,details,
                    [this](int code,const QJsonDocument &data) {
                working = false;
                enrolling=false;
                if (queuedLogin) {
                    QTimer::singleShot(0,this,[this]{
                        if (!queuedLogin) return;
                        queuedLogin=false;
                        setLoginPending(false);
                        signIn(false);
                    });
                }
                updateActions();
                if (code != 201) {
                    message(code,data);
                    return;
                }
                deviceKey = data.object().value("credential").toString().toLatin1();
                const auto sealed = protectSecret(deviceKey);
                if(sealed.isEmpty()){
                    status.setText("无法安全保存凭证，请解锁系统密钥环或检查用户权限。");
                    return;
                }
                if(!pendingReceiver.isEmpty()){
                    settings.beginGroup(receiverPath+"/trusted");
                    QMap<QString,QVariant> grants;
                    for(const auto &key:settings.allKeys())grants.insert(key,settings.value(key));
                    settings.endGroup();
                    for(auto it=grants.cbegin();it!=grants.cend();++it)settings.setValue(profile+"/trusted/"+it.key(),it.value());
                    settings.remove(receiverPath+"/device");
                    settings.remove(receiverPath+"/trusted");
                    pendingReceiver.clear();
                }
                settings.setValue(profile+"/device",sealed);
                settings.setValue(receiverPath+"/active",profile);
                settings.sync();
                if(settings.status()!=QSettings::NoError)status.setText("设备设置保存失败，请检查目录权限。");
                lastHeartbeat.invalidate();
                tick();
            });
            return;
        }
        if (deviceId.isEmpty() || !lastHeartbeat.isValid() || lastHeartbeat.elapsed() > 12000) {
            request("POST","/devices/self/heartbeat",deviceKey,{{"version",RX_VERSION},{"paused",paused}},[this,sentPaused=paused](int code,const QJsonDocument &data) {
                if(sentPaused!=paused){
                    working=false;
                    if(paused)request("POST","/devices/self/pause",deviceKey,{},[](int,const QJsonDocument &){});
                    else tick();
                    return;
                }
                if (code != 200) {
                    working = false;
                    lastHeartbeat.invalidate();
                    stopChangeWait();
                    updateActions();
                    if (code == 401) {
                        waiting.clear();
                        desktop.stop();
                        endProgress();
                        status.setText("设备已暂停或注销，恢复后将重试。注销设备请重新注册。");
                    } else {
                        message(code,data);
                    }
                    return;
                }
                deviceId = data.object().value("id").toString();
                localCode=data.object()["code"].toString();
                lastHeartbeat.restart();
                updateActions();
                waitForChanges();
                if (!waiting.isEmpty()) pollEvents();
                else sync();
            });
            return;
        }
        waitForChanges();
        if (!waiting.isEmpty()) pollEvents();
        else sync();
    }

    void sync()
    {
        if(access.isEmpty()){pollEvents();return;}
        request("GET","/devices?source="+deviceId,access,{},[this](int code,const QJsonDocument &data) {
            if (code != 200) {
                working = false;
                if (code == 401)
                    clearSession();
                message(code,data);
                return;
            }
            if(deviceData!=data.array()){
                deviceData = data.array();
                renderDevices();
            }
            if(!ticket.isEmpty()){
                const QString raw=ticket;
                ticket.clear();
                request("POST","/devices/self/launch",deviceKey,{{"ticket",raw}},[this](int code,const QJsonDocument &doc){
                    working=false;
                    if(code!=200){status.setText("网页连接请求已过期或本机未获授权，请重新选择设备");return;}
                    const auto target=doc.object()["target"].toString();
                    if(!target.isEmpty())requestConnection(target);
                });
                return;
            }
            pollEvents();
        });
    }

    void pollEvents(){
            eventsPending=false;
            request("GET","/devices/self/events",deviceKey,{},[this](int code,const QJsonDocument &data) {
                // A commit may have raced the snapshot already in flight.
                // Take one newer snapshot without refreshing the device list.
                if (code==200 && eventsPending && canWaitForChanges()) {
                    pollEvents();
                    return;
                }
                working = false;
                if (code == 200) {
                    if(sessionData!=data.array()){
                        sessionData = data.array();
                        renderSessions();
                    }
                    bool offered=false;
                    for (const auto &entry : sessionData) {
                        const auto record=entry.toObject();
                        const auto id=record.value("id").toString();
                        const auto state=record.value("state").toString();
                        if(state=="pending" && (incomingId.isEmpty() || incomingId==id) && record["target_id"].toString()==deviceId && !accepting && !paused && !signing && !offered &&
                           desktop.session().isEmpty() && waiting.isEmpty() && !requesting){
                            auto marker=record["trust_id"].toString();
                            auto source=record["source_id"].toString();
                            auto saved=unprotectSecret(settings.value(trustKey(source)).toByteArray());
                            if(supportsTrustedHost && !marker.isEmpty() && saved==marker.toUtf8()){
                                accepting=true;
                                request("PATCH","/connections/"+id,deviceKey,{{"state","approved"},{"trust_id",marker}},
                                    [this,id,source,marker](int rc,const QJsonDocument &doc){
                                        accepting=false;
                                        if(rc!=204){message(rc,doc);return;}
                                        if(paused || !desktop.session().isEmpty()||unprotectSecret(settings.value(trustKey(source)).toByteArray())!=marker.toUtf8()){
                                            request("PATCH","/connections/"+id,deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
                                            return;
                                        }
                                        showNormal();raise();
                                        desktop.start(origin.toString(),id,deviceKey,false);
                                        updateActions();
                                    });
                                return;
                            }
                            offered=true;
                            if(incomingId!=id){
                                incomingId=id;
                                incomingPeer=source;
                                auto description=QString("%1 · %2（%3）请求查看屏幕、听取声音、操作键鼠、同步文本剪贴板及使用共享目录。")
                                    .arg(record["source_account"].toString(),record["source_name"].toString(),ui::formatted(record["source_code"].toString()));
                                if (supportsTrustedHost) description+="\n信任后，这台设备再次连接将自动获准。";
                                incomingText->setText(description);
                                incoming->show();
                                QApplication::alert(this);
                            }
                        }
                        if (!desktop.session().isEmpty() && id==desktop.session() && state!="approved") {
                            desktop.stop();
                            endProgress();
                            status.setText(state=="expired"?"本次连接的授权已到期，可以重新连接。":"远程连接已结束。");
                        }
                        if (!waiting.isEmpty() && id==waiting && state!="pending") {
                            waiting.clear();
                            if (state=="approved" && !access.isEmpty())
                                desktop.start(origin.toString(),id,deviceKey,true,static_cast<StreamQuality>(quality->checkedId()));
                            else {
                                endProgress();
                                if (state=="denied") status.setText("被控端拒绝了连接请求。");
                                else if (state=="expired") status.setText("连接请求已超时，请重试。");
                                else if (state=="ended") status.setText("连接在画面建立前已结束，请重试。");
                                else status.setText("无法继续连接，请重新登录后重试。");
                            }
                        }
                    }
                    if(!offered){incoming->hide();incomingId.clear();}
                    updateActions();
                } else {
                    message(code,data);
                    if(code==401){waiting.clear();desktop.stop();lastHeartbeat.invalidate();stopChangeWait();endProgress();}
                }
            });
    }

    static QString selected(const QTableWidget &table)
    {
        auto *item = table.item(table.currentRow(),0);
        return item ? item->data(Qt::UserRole).toString() : QString();
    }

    static void addRow(QTableWidget &table,const QString &id,const QStringList &values,const QString &prior)
    {
        const int row = table.rowCount();
        table.insertRow(row);
        for (int i = 0; i < values.size(); ++i) {
            auto *item = new QTableWidgetItem(values.at(i));
            item->setData(Qt::UserRole,id);
            table.setItem(row,i,item);
        }
        if (id == prior)
            table.selectRow(row);
    }

    void renderDevices()
    {
        QSignalBlocker block(&devices);
        const auto prior=selected(devices);
        const int scroll=devices.verticalScrollBar()->value();
        const auto filter=search->text().trimmed();
        const auto digits=QString(filter).remove(QRegularExpression("[\\s-]"));
        int online=0, row=0, firstPeer=-1, retained=-1;
        for (const auto &entry:deviceData) {
            const auto d=entry.toObject();
            const auto id=d["id"].toString();
            const auto name=d["name"].toString();
            const auto code=d["code"].toString();
            const bool active=d["online"].toBool();
            const bool local=id==deviceId;
            if (active) ++online;
            if (!name.contains(filter,Qt::CaseInsensitive) && !id.contains(filter,Qt::CaseInsensitive) &&
                (digits.isEmpty() || !code.contains(digits))) continue;
            if (firstPeer<0 && active && !local) firstPeer=row;
            if (id==prior) retained=row;
            auto *item=devices.item(row,0);
            if (!item) {
                devices.insertRow(row);
                item=new QTableWidgetItem;
                devices.setItem(row,0,item);
            }
            // Heartbeats can change last_seen without changing a single visible field.
            if (item->data(ui::Id)!=id || item->text()!=name || item->data(ui::Code)!=code ||
                item->data(ui::Online).toBool()!=active || item->data(ui::Local).toBool()!=local) {
                item->setText(name);
                item->setData(ui::Id,id);
                item->setData(ui::Code,code);
                item->setData(ui::Online,active);
                item->setData(ui::Local,local);
                item->setData(Qt::AccessibleTextRole,QString("%1 %2 %3 %4").arg(name,code,local?"本机":"",active?"在线":"离线"));
                item->setToolTip(Qt::convertFromPlainText(name+"\n"+id));
            }
            ++row;
        }
        if (devices.rowCount()!=row) devices.setRowCount(row);
        const int choice=retained>=0?retained:qMax(0,firstPeer);
        if (row && (devices.currentRow()!=choice || !devices.item(choice,0)->isSelected())) devices.selectRow(choice);
        if (retained>=0) devices.verticalScrollBar()->setValue(scroll);
        listCount->setText(QString("%1 / %2 在线").arg(online).arg(deviceData.size()));
        emptyList->setText(filter.isEmpty()?"正在同步设备…":"没有找到匹配设备");
        emptyList->setVisible(!row);
        renderDetails();
    }

    QJsonObject selectedDevice() const{
        const auto id=selected(devices);
        for(const auto &entry:deviceData)if(entry.toObject()["id"].toString()==id)return entry.toObject();
        return {};
    }

    void copySelected(const QString &key){
        const auto value=selectedDevice()[key].toString();
        if(value.isEmpty()){status.setText("请先选择设备");return;}
        copyText(value,key=="code"?"已复制设备码":"已复制设备 ID");
    }

    void renderDetails(){
        const auto d=selectedDevice();
        const auto id=d["id"].toString();
        const bool self=!id.isEmpty() && id==deviceId;
        const auto name=d["name"].toString();
        if (displayedDevice!=id) {
            displayedDevice=id;
            if (!id.isEmpty()) deviceScene->greet();
        }
        heading->setText(id.isEmpty()?"选择设备":name);
        heading->setToolTip(Qt::convertFromPlainText(name));
        copyCode->setEnabled(!d["code"].toString().isEmpty());
        copyId->setEnabled(!id.isEmpty());
        deviceInfo->setText(id.isEmpty()?"":QString("%1   ·   %2   ·   v%3").arg(self?"本机":d["online"].toBool()?"在线":"离线",d["os"].toString(),d["version"].toString()));
        detailCode->setText(ui::formatted(d["code"].toString("—")));
        connectButton->setVisible(!self && !id.isEmpty());
        connectButton->setEnabled(codeButton->isEnabled() && !self && d["online"].toBool());
        trustButton->setVisible(supportsTrustedHost && !self && !id.isEmpty());
        receiveAction->setVisible(self);
        if(id.isEmpty())detailHint->setText("选择列表中的设备，或输入对方设备码。");
        else if(self)detailHint->setText("这是本机。输入对方的设备码即可发起连接。");
        else if(!d["online"].toBool())detailHint->setText("对方离线，请在对方电脑打开 RemoteX。");
        else detailHint->setText("首次连接需对方同意，信任后可直接连接。");
    }

    void renderSessions()
    {
        const auto prior = selected(sessions);
        const QSignalBlocker block(&sessions);
        const int scroll=sessions.verticalScrollBar()->value();
        QHash<QString,QString> names;
        for (const auto &device : deviceData) {
            const auto row=device.toObject();
            names.insert(row["id"].toString(),row["name"].toString());
        }
        sessions.setRowCount(0);
        const QHash<QString,QString> states{{"pending","待同意"},{"approved","已授权"},{"denied","已拒绝"},{"ended","已结束"},{"expired","已过期"}};
        for (const auto &entry : sessionData) {
            const auto s = entry.toObject();
            const bool inbound = s.value("target_id").toString() == deviceId;
            const auto peer = s.value(inbound ? "source_id" : "target_id").toString();
            auto name = inbound?s["source_name"].toString(peer):peer;
            if (names.contains(peer)) name=names.value(peer)+" · "+peer;
            addRow(sessions,s.value("id").toString(),{inbound?"收到":"发出",name,states.value(s.value("state").toString())},prior);
            sessions.item(sessions.rowCount()-1,1)->setToolTip(name+"\n"+QDateTime::fromString(s["created_at"].toString(),Qt::ISODate).toLocalTime().toString("yyyy-MM-dd HH:mm"));
        }
        sessions.verticalScrollBar()->setValue(scroll);
    }

    void connectByCode(){
        const auto code=destination->text().remove(QRegularExpression("[\\s-]"));
        if(!QRegularExpression("^[1-9][0-9]{8}$").match(code).hasMatch()){
            status.setText("请输入对方的 9 位设备码");destination->setFocus();return;
        }
        requestConnection({},code);
    }

    void requestConnection(QString target={},QString code={})
    {
        if(access.isEmpty()){showLogin();return;}
        if(code.isEmpty() && target.isEmpty())target=selected(devices);
        if(accepting || !incomingId.isEmpty()){status.setText("请先处理收到的连接请求");return;}
        if((target.isEmpty() && code.isEmpty()) || target==deviceId || (!code.isEmpty() && code==localCode)){
            status.setText("请选择另一台设备");return;
        }
        if(!desktop.session().isEmpty() || !waiting.isEmpty()){
            status.setText("请先结束当前会话");return;
        }
        if(requesting)return;
        if(code.isEmpty()){
            for(const auto &d:deviceData)if(d.toObject()["id"].toString()==target)code=d.toObject()["code"].toString();
        }
        requesting=true;
        cancelRequested=false;
        connectionTitle->setText(code.isEmpty()?QStringLiteral("正在连接"):"正在连接  "+ui::formatted(code));
        connectStarted.start();
        cancelConnection->setEnabled(true);
        statusPanel->hide();
        connectionPanel->show();
        progressTimer.start(1000);
        setConnectionPhase("正在发送连接请求…");
        updateActions();
        const QJsonObject body=code.isEmpty()?QJsonObject{{"target",target}}:QJsonObject{{"code",code}};
        request("POST","/connections",deviceKey,body,[this](int rc,const QJsonDocument &data){
            requesting=false;
            if(cancelRequested){
                if(rc==201)request("PATCH","/connections/"+data.object()["id"].toString(),deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
                endProgress();
                status.setText("已取消连接");
                return;
            }
            if(rc==201 && !data.object()["id"].toString().isEmpty()) {
                waiting=data.object()["id"].toString();
                destination->clear();
                setConnectionPhase("正在等待对方响应…");
            } else {
                endProgress();
                if(rc==201)status.setText("服务器未返回连接编号，请重试");
                else message(rc,data);
            }
            updateActions();
            tick();
        });
    }

    QString trustKey(const QString &peer) const{
        return profile+"/trusted/"+deviceId+"/"+peer;
    }
    void showGrants(){
        if(deviceId.isEmpty()){status.setText("请先恢复接收并等待设备上线");return;}
        request("GET","/devices/self/grants",deviceKey,{},[this](int code,const QJsonDocument &doc){
            if(code!=200){message(code,doc);return;}
            QStringList lines;
            for(const auto &item:doc.array()){
                const auto g=item.toObject();
                const auto peer=g["source_id"].toString();
                const auto marker=g["trust_id"].toString();
                const bool trusted=!marker.isEmpty()&&unprotectSecret(settings.value(trustKey(peer)).toByteArray())==marker.toUtf8();
                lines<<(trusted?"[可信] ":"[逐次同意] ")+g["name"].toString()+"  "+peer;
            }
            if(lines.isEmpty()){status.setText("本机暂未授权其他设备");return;}
            bool ok=false;
            auto line=QInputDialog::getItem(this,"本机授权","选择要撤销的授权，取消可保留全部授权",lines,0,false,&ok);
            if(ok && !line.isEmpty())revoke(line.right(36));
        });
    }
    void revoke(const QString &peer){
        settings.remove(trustKey(peer));
        request("DELETE","/devices/self/trust/"+peer,deviceKey,{},[this](int code,const QJsonDocument &doc){
            message(code,doc,"已撤销授权");
            tick();
        });
    }
    void trustDevice(){
        if(deviceId.isEmpty())return;
        QString peer=selected(devices);
        if(peer.isEmpty()||peer==deviceId){
            bool ok=false;
            peer=QInputDialog::getText(this,"信任设备","控制端设备 ID",QLineEdit::Normal,{},&ok).trimmed();
            if(!ok)return;
        }
        if(!QRegularExpression("^[a-f0-9-]{36}$").match(peer).hasMatch()||peer==deviceId){status.setText("请选择其他设备");return;}
        if(QMessageBox::question(this,"信任此控制端",
            "允许设备 "+peer+" 在本机开启接收时直接查看桌面、收听声音、操作键鼠、同步文本剪贴板及使用共享目录？退出账号后仍可接收。可随时暂停或撤销。",
            QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
        rememberTrust(peer);
    }
    void rememberTrust(const QString &peer){
        request("PUT","/devices/self/trust/"+peer,deviceKey,{},[this,peer](int code,const QJsonDocument &doc){
            if(code!=200){message(code,doc);return;}
            const auto marker=doc.object()["trust_id"].toString().toUtf8();
            const auto sealed=protectSecret(marker);
            if(marker.isEmpty()||sealed.isEmpty()){status.setText("未能安全保存信任，只允许逐次同意");return;}
            settings.setValue(trustKey(peer),sealed);
            settings.sync();
            status.setText(settings.status()==QSettings::NoError?"已信任此设备，后续连接无需再次确认":"无法保存信任设置");
            tick();
        });
    }
    void respond(const QString &state,bool trust=false){
        if(incomingId.isEmpty() || accepting || paused || signing || !desktop.session().isEmpty())return;
        const QString id=incomingId,peer=incomingPeer;
        incomingId.clear();
        incoming->hide();
        accepting=true;
        updateActions();
        request("PATCH","/connections/"+id,deviceKey,{{"state",state}},[this,id,peer,state,trust](int rc,const QJsonDocument &doc){
            accepting=false;
            if(rc==204 && state=="approved" && !paused){
                desktop.start(origin.toString(),id,deviceKey,false);
                if(trust)rememberTrust(peer);
            }else if(rc==204 && state=="approved"){
                request("PATCH","/connections/"+id,deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
            }else message(rc,doc,"已拒绝连接请求");
            updateActions();
            tick();
        });
    }

    void decide(const QString &state)
    {
        if (state=="ended" && requesting) {
            cancelRequested=true;
            cancelConnection->setEnabled(false);
            setConnectionPhase("正在取消连接…");
            return;
        }
        const auto id = state=="ended" ? (waiting.isEmpty()?desktop.session():waiting) : selected(sessions);
        if (id.isEmpty()) {
            status.setText("请选择一条连接请求");
            return;
        }
        if (state=="approved") {
            if (!desktop.session().isEmpty() || !waiting.isEmpty()) {
                status.setText("请先结束当前会话");
                return;
            }
            QString sender;
            for (auto value:sessionData) {
                auto item=value.toObject();
                if (item["id"].toString()==id && item["target_id"].toString()==deviceId && item["state"].toString()=="pending")
                    sender=item["source_id"].toString();
            }
            if (sender.isEmpty()) {status.setText("请选择收到的待审批请求");return;}
            if (QMessageBox::question(this,"共享本机桌面",
                    "允许设备 "+sender+" 查看屏幕、收听声音、控制键鼠、同步文本剪贴板及使用共享目录？授权最长 15 分钟。",
                    QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        }
        if(state=="ended"){waiting.clear();desktop.stop();endProgress();}
        request("PATCH","/connections/"+id,deviceKey,{{"state",state}},
                [this,id,state](int code,const QJsonDocument &data){
            if (state=="ended" && (code==204 || code==409)) status.setText("已结束远程连接");
            else message(code,data,"审批状态已更新");
            if (code==204 && state=="approved") desktop.start(origin.toString(),id,deviceKey,false);
            tick();
        });
    }
};

int main(int argc, char **argv)
{
    QApplication application(argc, argv);
    application.styleHints()->setColorScheme(Qt::ColorScheme::Light);
    QSslSocket::setActiveBackend("openssl");
    application.setOrganizationName("RemoteX");
    application.setApplicationName("RemoteX");
    if (application.arguments().contains("--self-test")) {
#ifdef RX_PORTABLE
        if(!portable::testSettings() || !QFileInfo::exists(application.applicationDirPath()+"/sunshine/sunshine.exe")
            || !QFileInfo::exists(application.applicationDirPath()+"/rxlink.exe"))return 4;
#endif
        if(ui::mascot(96).isNull())return 6;
        const QByteArray input = "RemoteX secure storage integration";
        const auto output=protectSecret(input);
        return output.isEmpty() || output==input || unprotectSecret(output)!=input || !QSslSocket::supportsSsl();
    }
    auto identity=QDir::homePath().toUtf8();
#ifdef RX_PORTABLE
    if(!portable::writable()){
        QMessageBox::critical(nullptr,"RemoteX","无法写入便携版 Data 目录，请完整解压到可写文件夹后重试。");
        return 5;
    }
    identity+='\n'+portable::config().toLower().toUtf8();
#endif
    const auto pipeName=QStringLiteral("RemoteX-")+QString::fromLatin1(QCryptographicHash::hash(identity,QCryptographicHash::Sha256).toHex().left(24));
    const auto url=application.arguments().value(1);
#ifdef Q_OS_LINUX
    // The lock prevents two simultaneous starts from unlinking a live local socket.
    const auto runtime=QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
    if(runtime.isEmpty()) return 2;
    QLockFile primaryLock(runtime+"/"+pipeName+".lock");
    const bool isPrimary=primaryLock.tryLock();
    if(isPrimary) QLocalServer::removeServer(pipeName);
#endif
    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    QLocalSocket prior;
    prior.connectToServer(pipeName);
    if(prior.waitForConnected(500)){
        prior.write(url.toUtf8().left(128)+"\n");
        prior.waitForBytesWritten(1500);
        prior.disconnectFromServer();
        return 0;
    }
#ifdef Q_OS_LINUX
    if(!isPrimary) return 2;
#endif
    Window window;
    QObject::connect(&server,&QLocalServer::newConnection,&window,[&]{
        while(auto *socket=server.nextPendingConnection()){
            socket->setReadBufferSize(150);
            QObject::connect(socket,&QLocalSocket::disconnected,socket,&QObject::deleteLater);
            auto receive=[&window,socket]{
                if(!socket->canReadLine())return;
                window.showNormal();window.raise();window.activateWindow();
                window.handoff(QString::fromUtf8(socket->readLine()).trimmed());
                socket->disconnectFromServer();
            };
            QObject::connect(socket,&QLocalSocket::readyRead,&window,receive);
            receive();
        }
    });
    if(!server.listen(pipeName))return 2;
    window.show();
    if(!url.isEmpty())window.handoff(url);
    return application.exec();
}




