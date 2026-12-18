#pragma once
#include "fileshare.h"
#include <QPointer>
#include <QTimer>
#include <functional>

class QDialog;
class QWidget;

class SessionTools final : public QObject {
public:
    using Reply=std::function<void(QJsonObject)>;
    explicit SessionTools(QWidget *owner);
    void start(bool controller);
    void stop();
    void setChannel(bool open);
    void setUnlocked(bool unlocked);
    bool negotiated() const {return channel;}
    bool available() const {return channel && unlocked;}
    void receive(const QJsonObject &message);
    void request(QJsonObject message,Reply reply);
    void cancelRequest();
    void show(QWidget *parent);
    std::function<void(QJsonObject)> send;
private:
    friend class ToolsProbe;
    void clipboardChanged();
    void queueClipboard(QString remoteText);
    void syncClipboard();
    void clearOperations(const QString &reason);
    QString prepareShare();
    bool changeShare(const QString &directory);
    void showShareSettings(QWidget *parent);
    bool controller=false,channel=false,unlocked=false,applyingClipboard=false;
    QTimer deadline;
    int serial=0,lastRequest=0,retries=0;
    QJsonObject requestBody,lastReply;
    QFuture<QJsonObject> listing;
    quint64 generation=0;
    Reply onReply;
    FileShare shared;
    QString clipboardMarker, pendingText;
    QTimer clipboardRetry;
    quint32 clipboardSequence=0;
    int clipboardAttempts=0;
    QPointer<QDialog> dialog;
};

QDialog *makeFileBrowser(QWidget *parent,SessionTools *tools,const QString &localRoot);
