#pragma once
#include <QObject>
#include <QProcess>
#include <QPointer>
#include "sessiontools.h"
#include "viewer.h"

class Desktop final : public QObject {
public:
    explicit Desktop(QWidget *parent);
    ~Desktop() override;
    void start(QString origin,QString id,QByteArray credential,bool viewer,StreamQuality quality=StreamQuality::Clear);
    void stop();
    void showFiles(QWidget *parent);
    bool hasFileChannel() const {return tools.negotiated();}
    QString session() const {return id;}
    std::function<void(QString)> report;
    std::function<void(QString)> progress;
    std::function<void(QString,QSize)> connected;
    std::function<void(bool)> sharing;
    std::function<void(QString,QString)> ended;
    Viewer *screen() const {return window;}
private:
    friend class ToolsProbe;
    void finish(QString reason);
    void ready();
    void handleLine(const QByteArray &line);
    QWidget *owner;
    QProcess link;
    SessionTools tools;
    QPointer<Viewer> window;
    std::shared_ptr<PendingGameStreamIdentity> identity;
    QString id;
    bool viewing=false;
    StreamQuality quality=StreamQuality::Clear;
    QByteArray output;
};

