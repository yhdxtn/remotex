#pragma once
#include <QByteArray>
QByteArray protectSecret(const QByteArray &secret);
QByteArray unprotectSecret(const QByteArray &sealed);

