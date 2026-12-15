#pragma once
#include <QObject>
#include <QProcess>
#include <QPointer>
#include "viewer.h"

class Desktop final : public QObject {
public:
    explicit Desktop(QWidget *parent);
    ~Desktop() override;
    void start(QString origin,QString id,QByteArray credential,bool viewer);
    void stop();
    QString session() const {return id;}
    std::function<void(QString)> report;
    std::function<void(bool)> sharing;
    std::function<void(QString,QString)> ended;
    Viewer *screen() const {return window;}
private:
    void finish(QString reason);
    void ready();
    QWidget *owner;
    QProcess link;
    QPointer<Viewer> window;
    QString id;
    bool viewing=false;
    QByteArray output;
};

