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

class Window final : public QWidget {
public:
    Window()
    {
        setWindowTitle("RemoteX");
        resize(860, 570);
        auto *layout = new QVBoxLayout(this);
        auto *title = new QLabel("RemoteX");
        title->setStyleSheet("font-size: 26px; font-weight: 700; color: #17675f; padding: 9px;");
        layout->addWidget(title);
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
        timer.setInterval(4000);
        connect(&timer, &QTimer::timeout, this, [this] { tick(); });
        if (remember->isChecked())
            QTimer::singleShot(0, this, [this] { signIn(true); });
    }

    ~Window() override {desktop.stop();}

private:
    using Completion = std::function<void(int, const QJsonDocument &)>;
    Desktop desktop{this};
    QString waiting;
    QNetworkAccessManager network;
    QSettings settings;
    QElapsedTimer lastRefresh, lastHeartbeat;
    QTimer timer;
    QUrl origin;
    QStackedWidget pages;
    QLabel status, identity;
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
        auto *layout = new QFormLayout(page);
        layout->setContentsMargins(38, 35, 38, 35);
        server = new QLineEdit(settings.value("server", "https://remotex.astrogate.online").toString());
        server->setPlaceholderText("https://remotex.astrogate.online");
        email = new QLineEdit(settings.value("email").toString());
        password = new QLineEdit;
        password->setEchoMode(QLineEdit::Password);
        remember = new QCheckBox("在此 Windows 账号下保存登录会话");
        remember->setChecked(settings.value("remember", false).toBool());
        loginButton = new QPushButton("登录");
        layout->addRow("平台地址", server);
        layout->addRow("邮箱", email);
        layout->addRow("密码", password);
        layout->addRow(remember);
        layout->addRow(loginButton);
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
        configure(devices, {"设备", "状态", "系统", "版本"});
        layout->addWidget(&devices, 2);
        auto *deviceActions = new QHBoxLayout;
        addButton(deviceActions,"连接桌面",[this] { requestConnection(); });
        addButton(deviceActions,"添加授权",[this] { grant(true); });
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
        connect(reply, &QNetworkReply::finished, this, [this, reply, current, completed = std::move(completed)] {
            const auto document = QJsonDocument::fromJson(reply->readAll());
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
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
            {"invalid_credentials","邮箱或密码错误"}, {"device_grant_required","目标设备尚未授权本机"},
            {"target_offline","目标设备离线"}, {"request_already_open","已有等待中的请求或有效授权"},
            {"transition_unavailable","该请求已失效，或这台设备无权执行此操作"},
            {"try_again_later","请求频率过高，请稍后重试"},
        };
        status.setText(code == 0 ? "平台连接失败，请检查地址、证书和网络"
                                 : errors.value(key, QString("请求失败（HTTP %1）").arg(code)));
    }

    void signIn(bool automatic)
    {
        if (working)
            return;
        origin = QUrl(server->text().trimmed());
        if (!origin.isValid() || origin.scheme() != "https" || origin.host().isEmpty() ||
            !origin.userInfo().isEmpty() || origin.hasQuery() || origin.hasFragment() ||
            (!origin.path().isEmpty() && origin.path() != "/")) {
            status.setText("请输入平台的 HTTPS 地址");
            return;
        }
        const auto account = email->text().trimmed().toLower();
        origin.setPath({});
        const auto identityBytes = origin.toEncoded() + '\n' + account.toUtf8();
        profile = "profiles/" + QString::fromLatin1(QCryptographicHash::hash(identityBytes, QCryptographicHash::Sha256).toHex());
        auto saved = unprotectSecret(settings.value(profile + "/refresh").toByteArray());
        if (automatic && saved.isEmpty())
            return;
        working = true;
        loginButton->setEnabled(false);
        const QJsonObject body = automatic
          ? QJsonObject{{"refresh_token", QString::fromLatin1(saved)}}
          : QJsonObject{{"email", account}, {"password", password->text()}};
        password->clear();
        request("POST", automatic ? "/auth/refresh" : "/auth/login", {}, body,
                [this, automatic](int code, const QJsonDocument &data) {
            working = false;
            loginButton->setEnabled(true);
            if (code != 200) {
                if (automatic && code == 401)
                    settings.remove(profile + "/refresh");
                message(code, data);
                return;
            }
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
                    {"os",QSysInfo::prettyProductName()},{"version","0.2.0"}},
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
                        timer.stop();
                        status.setText("设备凭证已被撤销，请联系管理员");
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
            request("GET","/devices/self/events",deviceKey,{},[this](int code,const QJsonDocument &data) {
                working = false;
                if (code == 200) {
                    sessionData = data.array();
                    renderSessions();
                    for (const auto &entry : sessionData) {
                        const auto record=entry.toObject();
                        const auto id=record.value("id").toString();
                        const auto state=record.value("state").toString();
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
            addRow(devices,id,{id == deviceId ? name+"（本机）" : name,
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

    void requestConnection()
    {
        const auto target = selected(devices);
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

    void grant(bool allow)
    {
        if (deviceId.isEmpty())
            return;
        bool ok = false;
        const auto code = QInputDialog::getText(this,allow?"添加设备授权":"撤销设备授权","来源设备 ID",
                                                 QLineEdit::Normal,{},&ok).trimmed();
        if (!ok || !QRegularExpression("^[a-f0-9-]{36}$").match(code).hasMatch())
            return;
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
    QSslSocket::setActiveBackend("openssl");
    QApplication application(argc, argv);
    application.setOrganizationName("RemoteX");
    application.setApplicationName("RemoteX");
    if (application.arguments().contains("--self-test")) {
        const QByteArray input = "RemoteX DPAPI integration";
        const auto output=protectSecret(input);
        return output.isEmpty() || output==input || unprotectSecret(output)!=input || !QSslSocket::supportsSsl();
    }
    Window window;
    window.show();
    return application.exec();
}




