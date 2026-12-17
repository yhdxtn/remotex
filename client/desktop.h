#pragma once
#include <QObject>
#include <QProcess>
#include <QPointer>
#include "viewer.h"

class Desktop final : public QObject {
public:
    explicit Desktop(QWidget *parent);
    ~Desktop() override;
    void start(QString origin,QString id,QByteArray credential,bool viewer,StreamQuality quality=StreamQuality::Clear);
    void stop();
    QString session() const {return id;}
    std::function<void(QString)> report;
    std::function<void(QString)> progress;
    std::function<void(QString,QSize)> connected;
    std::function<void(bool)> sharing;
    std::function<void(QString,QString)> ended;
    Viewer *screen() const {return window;}
private:
    void finish(QString reason);
    void ready();
    void handleLine(const QByteArray &line);
    QWidget *owner;
    QProcess link;
    QPointer<Viewer> window;
    QString id;
    bool viewing=false;
    StreamQuality quality=StreamQuality::Clear;
    QByteArray output;
};

