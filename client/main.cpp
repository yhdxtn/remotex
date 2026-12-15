#include "credentials.h"
#include "desktop.h"
#include <QRegularExpression>
#include "transfers.h"

#include <QApplication>
#include <QClipboard>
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
#include <QLocalServer>
#include <QDir>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPushButton>
#include <QSettings>
#include <QSslSocket>
#include <QStackedWidget>
#include <QSysInfo>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <QCheckBox>
#include <functional>
#ifdef RX_PORTABLE
#include "portable.h"
#endif

class Window final : public QWidget {
public:
    Window()
    {
        setWindowTitle("RemoteX");
        resize(1060, 660);
        auto *layout = new QVBoxLayout(this);
        auto *title = new QLabel("RemoteX");
        title->setStyleSheet("font-size: 26px; font-weight: 700; color: #17675f; padding: 9px;");
#ifdef RX_PORTABLE
        setWindowTitle("RemoteX · 便携版");
        title->setText("RemoteX  ·  便携版");
        auto *bar=new QHBoxLayout;
        bar->addWidget(title,1);
        addButton(bar,"网页唤起",[this]{
            QSettings classes("HKEY_CURRENT_USER\\Software\\Classes",QSettings::NativeFormat);
            const bool enable=!portable::owned(classes);
            if(enable && (classes.childGroups().contains("remotex",Qt::CaseInsensitive) ||
                    QSettings("HKEY_CLASSES_ROOT\\remotex",QSettings::NativeFormat).contains("shell/open/command/Default"))){
                QMessageBox::information(this,"网页唤起","已有应用关联 remotex 链接，便携版不会覆盖。可直接在设备列表中连接。");
                return;
            }
            if(QMessageBox::question(this,"网页唤起",enable?
                "允许网页打开这份便携版？将为当前 Windows 用户注册 remotex 链接。仅在可信的固定目录启用。移动或删除前，请再次点击此按钮解除关联。":
                "解除这份便携版的网页关联？仍可在设备列表连接。",
                QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes)return;
            status.setText(portable::updateProtocol(classes,enable)?
                (enable?"已开启网页唤起":"已解除网页唤起"):"关联设置失败，请检查权限或已有的关联");
        });
        layout->addLayout(bar);
#else
        layout->addWidget(title);
#endif
        auto *banner=new QPushButton("本机已授权共享桌面、声音和键鼠    ·    点击立即停止共享",this);
        banner->setStyleSheet("background:#a92b23;color:white;font-weight:bold;padding:10px;");
        banner->hide();
        layout->addWidget(banner);
        desktop.sharing=[banner](bool on){banner->setVisible(on);};
        connect(banner,&QPushButton::clicked,this,[this]{decide("ended");});
        layout->addWidget(&pages);
        layout->addWidget(&status);
        status.setWordWrap(true);
        makeLogin();
        makeWorkspace();
        desktop.report=[this](QString text){status.setText(text);};
        desktop.ended=[this](QString id,QString reason){
            status.setText(reason);
            request("PATCH","/connections/"+id,deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
        };
        connect(&devices,&QTableWidget::cellDoubleClicked,this,[this]{requestConnection();});
        timer.setInterval(2300);
        connect(&timer, &QTimer::timeout, this, [this] { tick(); });
        if (remember->isChecked())
            QTimer::singleShot(0, this, [this] { signIn(true); });
    }

    void handoff(const QString &url) {
        auto m=QRegularExpression("^remotex://connect/([A-Za-z0-9_-]{43})$").match(url);
        if(!m.hasMatch())return;
        showNormal(); raise(); activateWindow();
        ticket=m.captured(1);
        if(deviceId.isEmpty()) status.setText("请登录与网页相同的账号以连接设备");
        else tick();
    }
    ~Window() override {desktop.stop();}

private:
    using Completion = std::function<void(int, const QJsonDocument &)>;
    Desktop desktop{this};
    QString waiting,ticket;
    bool accepting=false;
    QNetworkAccessManager network;
#ifdef RX_PORTABLE
    QSettings settings{portable::config(),QSettings::IniFormat};
#else
    QSettings settings;
#endif
    QElapsedTimer lastRefresh, lastHeartbeat;
    QTimer timer;
    QUrl origin;
    QStackedWidget pages;
    QLabel status, identity, loginFeedback;
    QLineEdit *server = nullptr, *email = nullptr, *password = nullptr, *search = nullptr;
    QCheckBox *remember = nullptr;
    QPushButton *loginButton = nullptr;
    QTableWidget devices, sessions;
    QJsonArray deviceData, sessionData;
    QByteArray access, refresh, deviceKey;
    QString deviceId, profile;
    int generation = 0;
    bool working = false, requesting=false;

    void makeLogin()
    {
        auto *page = new QWidget;
        auto *box = new QVBoxLayout(page);
        auto *form = new QWidget(page);
        form->setMaximumWidth(520);
        auto *layout = new QFormLayout(form);
        layout->setRowWrapPolicy(QFormLayout::WrapAllRows);
        layout->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        layout->setVerticalSpacing(9);
        box->addWidget(form);
        box->addStretch();
        form->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        server = new QLineEdit(settings.value("server", "https://remotex.astrogate.online").toString());
        server->setPlaceholderText("https://remotex.astrogate.online");
        email = new QLineEdit(settings.value("email").toString());
        email->setPlaceholderText("数字账号直接输入数字，或填写注册邮箱");
        password = new QLineEdit;
        password->setEchoMode(QLineEdit::Password);
        remember = new QCheckBox("在此 Windows 账号下保存登录会话");
        remember->setChecked(settings.value("remember", false).toBool());
        loginButton = new QPushButton("登录");
        loginButton->setMinimumHeight(38);
        loginButton->setStyleSheet("QPushButton{background:#17675f;color:white;font-weight:600;border-radius:5px;}"
                                   "QPushButton:pressed{background:#0e4944;}QPushButton:disabled{background:#54716f;}");
        for (auto *field : {server, email, password})
            field->setMinimumHeight(32);
        loginFeedback.setTextFormat(Qt::PlainText);
        loginFeedback.setWordWrap(true);
        loginFeedback.setMinimumHeight(38);
        layout->addRow("平台地址", server);
        layout->addRow("账号或邮箱", email);
        layout->addRow("密码", password);
        layout->addRow(remember);
        layout->addRow(loginButton);
        layout->addRow(&loginFeedback);
        (email->text().isEmpty() ? email : password)->setFocus();
        connect(email, &QLineEdit::returnPressed, this, [this] { password->setFocus(); });
        connect(loginButton, &QPushButton::clicked, this, [this] { signIn(false); });
        connect(password, &QLineEdit::returnPressed, this, [this] { signIn(false); });
        pages.addWidget(page);
    }

    void makeWorkspace()
    {
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        auto *top = new QHBoxLayout;
        top->addWidget(&identity, 1);
        addButton(top, "复制本机 ID", [this] {
            QApplication::clipboard()->setText(deviceId);
            status.setText("已复制本机设备 ID");
        });
        addButton(top, "刷新", [this] { tick(); });
        addButton(top, "改密码", [this] { changePassword(); });
        addButton(top, "退出登录", [this] { signOut(); });
        layout->addLayout(top);
        search = new QLineEdit;
        search->setPlaceholderText("搜索设备");
        connect(search, &QLineEdit::textChanged, this, [this] { renderDevices(); });
        layout->addWidget(search);
        configure(devices, {"设备", "设备 ID", "状态", "系统", "版本"});
        devices.horizontalHeader()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
        layout->addWidget(&devices, 2);
        auto *deviceActions = new QHBoxLayout;
        addButton(deviceActions,"连接桌面",[this] { requestConnection(); });
        addButton(deviceActions,"复制设备 ID",[this] {
            auto id=selected(devices);
            if(!id.isEmpty()){QApplication::clipboard()->setText(id);status.setText("已复制设备 ID");}
        });
        addButton(deviceActions,"信任设备",[this] { trustDevice(); });
        addButton(deviceActions,"查看授权",[this] { showGrants(); });
        addButton(deviceActions,"逐次授权",[this] { grant(true); });
        addButton(deviceActions,"撤销授权",[this] { grant(false); });
        layout->addLayout(deviceActions);
        layout->addWidget(new QLabel("连接审批"));
        configure(sessions, {"方向", "设备", "状态"});
        layout->addWidget(&sessions, 1);
        auto *approval = new QHBoxLayout;
        addButton(approval,"同意",[this] { decide("approved"); });
        addButton(approval,"拒绝",[this] { decide("denied"); });
        addButton(approval,"结束",[this] { decide("ended"); });
        addButton(approval,"文件传输",[this] {
            const auto id = selected(sessions);
            for (const auto &value : sessionData) {
                const auto item = value.toObject();
                if (item.value("id").toString() == id && item.value("state").toString() == "approved") {
                    showTransfers(this,origin,id,deviceId,deviceKey);
                    return;
                }
            }
            status.setText("请选择已获目标设备同意的连接授权。");
        });
        layout->addLayout(approval);
        pages.addWidget(page);
    }

    void addButton(QHBoxLayout *layout, const QString &text, std::function<void()> action)
    {
        auto *button = new QPushButton(text);
        layout->addWidget(button);
        connect(button, &QPushButton::clicked, this, std::move(action));
    }

    static void configure(QTableWidget &table, const QStringList &columns)
    {
        table.setColumnCount(columns.size());
        table.setHorizontalHeaderLabels(columns);
        table.horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
        table.setSelectionBehavior(QAbstractItemView::SelectRows);
        table.setSelectionMode(QAbstractItemView::SingleSelection);
        table.setEditTriggers(QAbstractItemView::NoEditTriggers);
        table.setAlternatingRowColors(true);
        table.verticalHeader()->hide();
    }

    void request(const QByteArray &method, const QString &path, const QByteArray &credential,
                 const QJsonObject &body, Completion completed)
    {
        QUrl url = origin;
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
        auto *reply = network.sendCustomRequest(req, method, QJsonDocument(body).toJson(QJsonDocument::Compact));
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
            {"target_offline","目标设备离线"}, {"request_already_open","已有等待中的请求或有效授权"},
            {"transition_unavailable","该请求已失效，或这台设备无权执行此操作"},
            {"try_again_later","请求频率过高，请稍后重试"},
        };
        status.setText(code == 0 ? "平台连接失败，请检查地址、证书和网络"
                                 : errors.value(key, QString("请求失败（HTTP %1）").arg(code)));
    }

    void loginNotice(const QString &text, bool error = true)
    {
        loginFeedback.setStyleSheet(error
            ? "background:#fff0ec;color:#9c281c;padding:8px;border-radius:4px;"
            : "background:#e5f6f0;color:#11594d;padding:8px;border-radius:4px;");
        loginFeedback.setText(text);
    }

    void setLoginPending(bool pending)
    {
        working = pending;
        for (auto *field : {server, email, password})
            field->setReadOnly(pending);
        remember->setEnabled(!pending);
        loginButton->setEnabled(!pending);
        loginButton->setText(pending ? "正在登录…" : "登录");
    }

    void signIn(bool automatic)
    {
        if (working)
            return;
        origin = QUrl(server->text().trimmed());
        if (!origin.isValid() || origin.scheme() != "https" || origin.host().isEmpty() ||
            !origin.userInfo().isEmpty() || origin.hasQuery() || origin.hasFragment() ||
            (!origin.path().isEmpty() && origin.path() != "/")) {
            loginNotice("请输入有效的 HTTPS 平台地址，例如 https://remotex.astrogate.online");
            server->setFocus();
            return;
        }
        const auto account = email->text().trimmed().toLower();
        if (account.isEmpty() || (!automatic && password->text().isEmpty())) {
            loginNotice(account.isEmpty() ? "请输入账号或邮箱" : "请输入密码");
            (account.isEmpty() ? email : password)->setFocus();
            return;
        }
        origin.setPath({});
        const auto identityBytes = origin.toEncoded() + '\n' + account.toUtf8();
        profile = "profiles/" + QString::fromLatin1(QCryptographicHash::hash(identityBytes, QCryptographicHash::Sha256).toHex());
        auto saved = unprotectSecret(settings.value(profile + "/refresh").toByteArray());
        if (automatic && saved.isEmpty())
            return;
        status.clear();
        setLoginPending(true);
        loginNotice(automatic ? "正在恢复登录会话…" : "正在验证账号和密码…", false);
        const QJsonObject body = automatic
          ? QJsonObject{{"refresh_token", QString::fromLatin1(saved)}}
          : QJsonObject{{"email", account}, {"password", password->text()}};
        request("POST", automatic ? "/auth/refresh" : "/auth/login", {}, body,
                [this, automatic](int code, const QJsonDocument &data) {
            setLoginPending(false);
            if (code == 401) {
                password->clear();
                if (automatic)
                    settings.remove(profile + "/refresh");
                loginNotice(automatic ? "登录已过期，请重新输入密码。"
                    : "账号或密码错误。请使用当前账号，数字账号无需加邮箱后缀。改名后旧邮箱已失效。");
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
            loginFeedback.setStyleSheet({});
            applyTokens(data.object());
            settings.setValue("server", origin.toString());
            settings.setValue("remember", remember->isChecked());
            if (remember->isChecked())
                settings.setValue("email", email->text().trimmed().toLower());
            else
                settings.remove("email");
            deviceKey = unprotectSecret(settings.value(profile + "/device").toByteArray());
            pages.setCurrentIndex(1);
            timer.start();
            tick();
        });
    }

    void applyTokens(const QJsonObject &data)
    {
        access = data.value("access_token").toString().toLatin1();
        refresh = data.value("refresh_token").toString().toLatin1();
        identity.setText(data.value("email").toString());
        lastRefresh.restart();
        if (remember->isChecked())
            settings.setValue(profile + "/refresh", protectSecret(refresh));
        else
            settings.remove(profile + "/refresh");
    }

    void clearSession()
    {
        desktop.stop();
        requesting=false;
        accepting=false;
        ticket.clear();
        waiting.clear();
        ++generation;
        working = false;
        timer.stop();
        settings.remove(profile + "/refresh");
        access.clear();
        refresh.clear();
        deviceKey.clear();
        deviceId.clear();
        deviceData = {};
        sessionData = {};
        renderDevices();
        renderSessions();
        pages.setCurrentIndex(0);
    }

    void signOut()
    {
        if (working)
            return;
        working = true;
        request("POST", "/auth/logout", access, {}, [this](int code, const QJsonDocument &data) {
            clearSession();
            message(code, data, "已退出登录");
        });
    }

    void changePassword()
    {
        if (working)
            return;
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

    void tick()
    {
        if (working || access.isEmpty())
            return;
        working = true;
        if (lastRefresh.elapsed() > 8 * 60 * 1000) {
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
            request("POST","/devices",access,{{"name",QSysInfo::machineHostName()},
                    {"os",QSysInfo::prettyProductName()},{"version","0.3.1"}},
                    [this](int code,const QJsonDocument &data) {
                working = false;
                if (code != 201) {
                    message(code,data);
                    return;
                }
                deviceKey = data.object().value("credential").toString().toLatin1();
                const auto sealed = protectSecret(deviceKey);
                if (!sealed.isEmpty())
                    settings.setValue(profile + "/device", sealed);
                lastHeartbeat.invalidate();
                tick();
            });
            return;
        }
        if (deviceId.isEmpty() || !lastHeartbeat.isValid() || lastHeartbeat.elapsed() > 12000) {
            request("POST","/devices/self/heartbeat",deviceKey,{},[this](int code,const QJsonDocument &data) {
                if (code != 200) {
                    working = false;
                    if (code == 401) {
                        desktop.stop();
                        status.setText("设备已暂停或注销，恢复后将重试。注销设备请重新注册。");
                    } else {
                        message(code,data);
                    }
                    return;
                }
                deviceId = data.object().value("id").toString();
                lastHeartbeat.restart();
                sync();
            });
            return;
        }
        sync();
    }

    void sync()
    {
        request("GET","/devices?source="+deviceId,access,{},[this](int code,const QJsonDocument &data) {
            if (code != 200) {
                working = false;
                if (code == 401)
                    clearSession();
                message(code,data);
                return;
            }
            deviceData = data.array();
            renderDevices();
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
            request("GET","/devices/self/events",deviceKey,{},[this](int code,const QJsonDocument &data) {
                working = false;
                if (code == 200) {
                    sessionData = data.array();
                    renderSessions();
                    for (const auto &entry : sessionData) {
                        const auto record=entry.toObject();
                        const auto id=record.value("id").toString();
                        const auto state=record.value("state").toString();
                        if(state=="pending" && record["target_id"].toString()==deviceId && !accepting &&
                           desktop.session().isEmpty() && waiting.isEmpty() && !requesting){
                            auto marker=record["trust_id"].toString();
                            auto source=record["source_id"].toString();
                            auto saved=unprotectSecret(settings.value(trustKey(source)).toByteArray());
                            if(!marker.isEmpty() && saved==marker.toUtf8()){
                                accepting=true;
                                request("PATCH","/connections/"+id,deviceKey,{{"state","approved"},{"trust_id",marker}},
                                    [this,id,source,marker](int rc,const QJsonDocument &doc){
                                        accepting=false;
                                        if(rc!=204){message(rc,doc);return;}
                                        if(!desktop.session().isEmpty()||unprotectSecret(settings.value(trustKey(source)).toByteArray())!=marker.toUtf8()){
                                            request("PATCH","/connections/"+id,deviceKey,{{"state","ended"}},[](int,const QJsonDocument &){});
                                            return;
                                        }
                                        showNormal();raise();
                                        desktop.start(origin.toString(),id,deviceKey,false);
                                    });
                                return;
                            }
                        }
                        if (!desktop.session().isEmpty() && id==desktop.session() && state!="approved")
                            desktop.stop();
                        if (!waiting.isEmpty() && id==waiting && state!="pending") {
                            waiting.clear();
                            if (state=="approved") desktop.start(origin.toString(),id,deviceKey,true);
                            else status.setText("连接请求已拒绝或过期");
                        }
                    }
                } else {
                    message(code,data);
                }
            });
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
        const auto prior = selected(devices);
        devices.setRowCount(0);
        for (const auto &entry : deviceData) {
            const auto d = entry.toObject();
            const auto id = d.value("id").toString();
            const auto name = d.value("name").toString();
            if (!name.contains(search->text(),Qt::CaseInsensitive) && !id.contains(search->text()))
                continue;
            addRow(devices,id,{id == deviceId ? name+"（本机）" : name,id,
               d.value("online").toBool() ? "在线" : "离线",
               d.value("os").toString(),d.value("version").toString()},prior);
        }
    }

    void renderSessions()
    {
        const auto prior = selected(sessions);
        sessions.setRowCount(0);
        const QHash<QString,QString> states{{"pending","待同意"},{"approved","已授权"},{"denied","已拒绝"},{"ended","已结束"},{"expired","已过期"}};
        for (const auto &entry : sessionData) {
            const auto s = entry.toObject();
            const bool inbound = s.value("target_id").toString() == deviceId;
            const auto peer = s.value(inbound ? "source_id" : "target_id").toString();
            auto name = peer;
            for (const auto &device : deviceData)
                if (device.toObject().value("id").toString() == peer)
                    name = device.toObject().value("name").toString()+" · "+peer;
            addRow(sessions,s.value("id").toString(),{inbound?"收到":"发出",name,states.value(s.value("state").toString())},prior);
        }
    }

    void action(const QByteArray &method,const QString &path,const QByteArray &key,const QJsonObject &body,const QString &done)
    {
        if (working)
            return;
        working = true;
        request(method,path,key,body,[this,done](int code,const QJsonDocument &data) {
            working = false;
            message(code,data,done);
            tick();
        });
    }

    void requestConnection(QString target={})
    {
        if(target.isEmpty())target=selected(devices);
        if(accepting){status.setText("正在处理可信设备请求");return;}
        if (target.isEmpty() || target == deviceId) {
            status.setText("请选择另一台设备");
            return;
        }
        if (!desktop.session().isEmpty() || !waiting.isEmpty()) {
            status.setText("请先结束当前会话");
            return;
        }
        if (requesting) return;
        requesting=true;
        request("POST","/connections",deviceKey,{{"target",target}},[this](int code,const QJsonDocument &data){
            requesting=false;
            if (code==201) waiting=data.object().value("id").toString();
            message(code,data,"等待目标设备同意桌面、键鼠与音频共享…");
        });
    }

    QString trustKey(const QString &peer) const{
        return profile+"/trusted/"+deviceId+"/"+peer;
    }
    void showGrants(){
        if(deviceId.isEmpty())return;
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
        request("DELETE","/devices/"+deviceId+"/grants/"+peer,access,{},[this](int code,const QJsonDocument &doc){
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
            "允许设备 "+peer+" 在本机登录 RemoteX 期间直接查看桌面、收听声音、操作键鼠并交换文件？后续连接不再询问，可随时停止共享或撤销授权。",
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
    void grant(bool allow)
    {
        if (deviceId.isEmpty())
            return;
        bool ok = false;
        const auto code = QInputDialog::getText(this,allow?"添加设备授权":"撤销设备授权","来源设备 ID",
                                                 QLineEdit::Normal,{},&ok).trimmed();
        if (!ok || !QRegularExpression("^[a-f0-9-]{36}$").match(code).hasMatch())
            return;
        if(!allow){revoke(code);return;}
        action(allow?"PUT":"DELETE","/devices/"+deviceId+"/grants/"+code,access,{},
               allow?"已添加设备授权":"已撤销设备授权");
    }

    void decide(const QString &state)
    {
        const auto id = state=="ended" && !desktop.session().isEmpty() ? desktop.session() : selected(sessions);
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
                    "允许设备 "+sender+" 查看屏幕、收听声音、控制键鼠并交换文件？授权最长 15 分钟。",
                    QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        }
        if (state=="ended" && id==desktop.session()) desktop.stop();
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
    QSslSocket::setActiveBackend("openssl");
    application.setOrganizationName("RemoteX");
    application.setApplicationName("RemoteX");
    if (application.arguments().contains("--self-test")) {
#ifdef RX_PORTABLE
        if(!portable::testSettings() || !QFileInfo::exists(application.applicationDirPath()+"/sunshine/sunshine.exe")
            || !QFileInfo::exists(application.applicationDirPath()+"/rxlink.exe"))return 4;
#endif
        const QByteArray input = "RemoteX DPAPI integration";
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




