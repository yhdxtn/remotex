#pragma once
#include <QByteArray>
#include <QString>
#include <QUrl>
class QWidget;
void showTransfers(QWidget *parent, const QUrl &origin, const QString &session,
                   const QString &deviceId, const QByteArray &credential);

