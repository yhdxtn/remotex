#pragma once
#include <QByteArray>
#include <Limelight.h>
#include <memory>
#include <algorithm>

// The numeric values are persisted in viewer/quality.
enum class StreamQuality { Clear = 0, Smooth = 1, Competitive = 2 };
struct StreamProfile {
    int width, height, fps, bitrateKbps;
};
constexpr StreamProfile preferredProfile(StreamQuality quality) {
    switch (quality) {
    case StreamQuality::Smooth:      return {1280, 720, 60, 8000};
    case StreamQuality::Competitive: return {1920, 1080, 120, 28000};
    default:                         return {1920, 1080, 60, 18000};
    }
}

// Use the goodput measured from this host over the nominated, encrypted path.
// Leave room for variable frame sizes, control packets, audio and loss recovery.
constexpr StreamProfile streamProfile(StreamQuality quality, int downlinkKbps = 0) {
    auto profile = preferredProfile(quality);
    if (downlinkKbps <= 0) return profile; // Older peers do not send a probe.
    const int budget = std::clamp(downlinkKbps / 10 * 6, 700, profile.bitrateKbps);
    profile.bitrateKbps = budget;
    if (budget < 10500) profile.fps = 60;
    if (budget < 4500 && quality != StreamQuality::Clear) {
        profile.width = 1280;
        profile.height = 720;
    }
    if (budget < 1400 || (quality == StreamQuality::Clear && budget < 3600))
        profile.fps = 30;
    return profile;
}

struct Launch {
    QByteArray version,gfe,url;
    int codecs;
    STREAM_CONFIGURATION stream;
};
class PendingGameStreamIdentity;
std::shared_ptr<PendingGameStreamIdentity> prepareGameStreamIdentity();
Launch launchDesktop(const QByteArray &pin, StreamProfile profile, std::shared_ptr<PendingGameStreamIdentity> pending={});

