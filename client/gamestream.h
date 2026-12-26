#pragma once
#include "streamprofile.h"
#include <QByteArray>
#include <Limelight.h>
#include <memory>

struct Launch {
    QByteArray version,gfe,url;
    int codecs;
    int pairingMs{},infoMs{},listMs{},launchMs{};
    STREAM_CONFIGURATION stream;
};
class PendingGameStreamIdentity;
std::shared_ptr<PendingGameStreamIdentity> prepareGameStreamIdentity();
Launch launchDesktop(const QByteArray &pin, StreamProfile profile, std::shared_ptr<PendingGameStreamIdentity> pending={});

