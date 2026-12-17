#pragma once
#include <QByteArray>
#include <Limelight.h>
enum class StreamQuality { Clear, Smooth };
struct Launch {
    QByteArray version,gfe,url;
    int codecs;
    STREAM_CONFIGURATION stream;
};
Launch launchDesktop(const QByteArray &pin, StreamQuality quality);

