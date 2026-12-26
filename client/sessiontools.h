#pragma once
#include "fileshare.h"
#include "textclipboard.h"
#include <QElapsedTimer>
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
    std::function<void()> clipboardStatusChanged;
    QString clipboardNotice() const;
private:
    friend class ToolsProbe;
    void watchClipboard();
    void checkClipboardHolder();
    void clipboardChanged();
    void queueClipboard(QString remoteText);
    void syncClipboard();
    void finishClipboard(TextClipboard::Result result,quint32 sequence,const QByteArray &text);
    void clearOperations(const QString &reason);
    QString prepareShare();
    bool changeShare(const QString &directory);
    void showShareSettings(QWidget *parent);
    bool controller=false,channel=false,unlocked=false;
    QTimer deadline;
    int serial=0,lastRequest=0,retries=0;
    QJsonObject requestBody,lastReply;
    QFuture<QJsonObject> listing;
    quint64 generation=0;
    Reply onReply;
    FileShare shared;
    QWidget *clipboardOwner;
    QString pendingText;
    quint64 clipboardRevision=0;
    quint32 recentSequence=0;
    QByteArray recentDigest;
    QElapsedTimer recentCopy;
    QTimer clipboardRetry,clipboardWatch;
    quintptr lastHolder=0;
    bool localBusy=false,peerBusy=false,waitingForClipboard=false;
    quint32 lastHolderSequence=0,clipboardSequence=0;
    int clipboardAttempts=0;
    QPointer<QDialog> dialog;
};

QDialog *makeFileBrowser(QWidget *parent,SessionTools *tools,const QString &localRoot);
