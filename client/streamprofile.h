#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// The numeric values are persisted in viewer/quality.
enum class StreamQuality { Clear = 0, Smooth = 1, Competitive = 2 };
struct StreamProfile {
    int width, height, fps, bitrateKbps;
    bool prefer444=false;
};
struct StreamDisplay {
    int width=0, height=0, hz=0;
    bool valid() const {
        return width>=320 && height>=240 && width<=32768 && height<=32768 &&
               width<=height*8 && height<=width*8;
    }
};
constexpr StreamProfile preferredProfile(StreamQuality quality) {
    switch (quality) {
    case StreamQuality::Smooth:      return {1920, 1080, 60, 12000};
    case StreamQuality::Competitive: return {1920, 1080, 120, 28000};
    default:                         return {2560, 1440, 60, 30000};
    }
}

// A remote or virtual display may not report a usable refresh rate.
constexpr int refreshLimit(int fps,int hz) {
    if (hz<24 || hz>1000) return fps;
    if (hz>=59 && hz<=61) hz=60;
    if (hz>=119 && hz<=121) hz=120;
    if (hz>=30 && hz<=33) hz=30;
    return std::min(fps,hz);
}

// The probe measures delivered application bytes over the selected encrypted
// path. Reserve capacity for bursty I-frames, FEC, audio and competing traffic.
inline StreamProfile streamProfile(StreamQuality quality,int downlinkKbps=0,
                                   StreamDisplay host={},StreamDisplay display={}) {
    auto profile=preferredProfile(quality);
    const bool clear=quality==StreamQuality::Clear;
    if (clear && (!host.valid() || !display.valid() || downlinkKbps<30000))
        profile={1920,1080,60,18000};
    // Zero is a legacy peer. A negotiated probe that never delivered a
    // usable sample must not start by flooding the link at 18-28 Mbps.
    const int budget=downlinkKbps>0 ? std::clamp(downlinkKbps/10*6,700,profile.bitrateKbps)
                                    : (downlinkKbps<0 ? 1800 : profile.bitrateKbps);
    // At 4-6 Mbps the encoder can still sustain 1080p60 with less detail.
    // Reduce bitrate before cadence. Reserve 120 Hz for high-refresh paths.
    if (budget<9000) profile.fps=60;
    if (budget<2100 && !clear) {
        profile.width=1280;
        profile.height=720;
    }
    if (budget<1300) profile.fps=30;
    profile.fps=refreshLimit(refreshLimit(profile.fps,host.hz),display.hz);

    // Preserve the source aspect ratio. An area limit also accommodates portrait
    // and ultra-wide desktops. The 4096 limit is for H.264 hardware encoders.
    if (!host.valid()) host={profile.width,profile.height};
    if (!display.valid()) display=host;
    const double pixels=double(profile.width)*profile.height;
    const double scale=std::min({1.0,4096.0/std::max(host.width,host.height),
        double(display.width)/host.width,double(display.height)/host.height,
        std::sqrt(pixels/(double(host.width)*host.height))});
    profile.width=int(std::round(host.width*scale)) & ~1;
    profile.height=int(std::round(host.height*scale)) & ~1;

    // Scale the useful maximum with the actual raster and cadence. Keep a
    // floor for control overhead, small screens and detailed static text.
    const int area=profile.width*profile.height;
    const int normal=clear ? 18000 : (quality==StreamQuality::Smooth ? 12000 : 28000);
    constexpr int basePixels=1920*1080;
    const double cadence=0.5+0.5*profile.fps/preferredProfile(quality).fps;
    const int useful=std::max(2000,int(normal*cadence*area/basePixels));
    profile.bitrateKbps=std::min(budget,useful);
    profile.prefer444=clear && downlinkKbps>0 && profile.bitrateKbps>=8000 &&
                      profile.bitrateKbps>=area/180;
    return profile;
}

// The negotiated stream remains live. Adapt the local draw budget to sustained
// GUI cost, never to low FPS on an idle desktop. One sample is about one second.
class PresentationRate {
public:
    int fps() const {return current;}
    void reset(int limit) {
        maximum=current=std::max(1,limit);
        overloaded=comfortable=0;
    }
    void observe(int limit,int count,std::uint64_t repaintUs) {
        if (maximum!=limit) reset(limit);
        if (count<5) {
            overloaded=comfortable=0;
            return;
        }
        const auto cost=repaintUs/count;
        const int lower=std::max(24,current/2);
        const int higher=std::min(maximum,current*2);
        overloaded=cost*current>=850000 ? overloaded+1 : 0;
        comfortable=cost*higher<650000 ? comfortable+1 : 0;
        if (overloaded>=2 && current>lower) {
            current=lower;
            overloaded=comfortable=0;
        } else if (comfortable>=5 && current<higher) {
            current=higher;
            overloaded=comfortable=0;
        }
    }
private:
    int maximum=0,current=0,overloaded=0,comfortable=0;
};
