#include "../client/streamprofile.h"
#include <cassert>
#include <climits>

int main() {
    constexpr StreamDisplay fullHD{1920,1080,60};
    constexpr StreamDisplay quadHD{2560,1440,144};
    constexpr StreamDisplay wide{3440,1440,120};
    constexpr StreamDisplay portrait{1080,1920,60};
    constexpr StreamDisplay small{1366,768,60};

    const auto clear=streamProfile(StreamQuality::Clear,65000,quadHD,quadHD);
    assert(clear.width==2560 && clear.height==1440 && clear.fps==60);
    assert(clear.bitrateKbps==30000 && clear.prefer444);
    const auto sourceBound=streamProfile(StreamQuality::Clear,65000,small,quadHD);
    const auto displayBound=streamProfile(StreamQuality::Clear,65000,quadHD,small);
    assert(sourceBound.width==1366 && sourceBound.height==768);
    assert(displayBound.width<=1366 && displayBound.height==768);
    const auto vertical=streamProfile(StreamQuality::Clear,20000,portrait,portrait);
    assert(vertical.width==1080 && vertical.height==1920);
    const auto letterbox=streamProfile(StreamQuality::Clear,65000,wide,fullHD);
    assert(letterbox.width==1920 && std::abs(letterbox.height-804)<=2);

    const auto fast=streamProfile(StreamQuality::Competitive,65000,quadHD,quadHD);
    assert(fast.width==1920 && fast.height==1080 && fast.fps==120 && fast.bitrateKbps==28000);
    const auto limited=streamProfile(StreamQuality::Competitive,65000,fullHD,quadHD);
    assert(limited.fps==60 && limited.bitrateKbps<fast.bitrateKbps && !limited.prefer444);
    const auto narrow=streamProfile(StreamQuality::Competitive,3000);
    assert(narrow.height==720 && narrow.fps==60 && narrow.bitrateKbps==1800);
    const auto text=streamProfile(StreamQuality::Clear,2000);
    assert(text.height==1080 && text.fps==30 && text.bitrateKbps==1200 && !text.prefer444);
    const auto legacy=streamProfile(StreamQuality::Clear,0,{},quadHD);
    assert(legacy.width==1920 && legacy.height==1080 && legacy.bitrateKbps==18000 && !legacy.prefer444);
    const auto invalid=streamProfile(StreamQuality::Clear,INT_MAX,{INT_MIN,INT_MAX,0},quadHD);
    assert(invalid.width==1920 && invalid.height==1080);

    for (const auto source:{fullHD,quadHD,wide,portrait,small,StreamDisplay{1365,767,59}}) {
        for (const auto destination:{fullHD,quadHD,wide,portrait,small}) {
            for (const auto mode:{StreamQuality::Smooth,StreamQuality::Clear,StreamQuality::Competitive}) {
                const auto p=streamProfile(mode,65000,source,destination);
                assert(p.width>0 && p.height>0 && !(p.width%2) && !(p.height%2));
                assert(p.width<=source.width && p.width<=destination.width);
                assert(p.height<=source.height && p.height<=destination.height);
                assert(std::abs(p.width*source.height-p.height*source.width)<=2*std::max(source.width,source.height));
            }
        }
    }

    PresentationRate rate;
    rate.reset(120);
    rate.observe(120,80,800000);
    assert(rate.fps()==120);
    rate.observe(120,80,800000);
    assert(rate.fps()==60);
    for (int i=0;i<4;++i) rate.observe(120,60,120000);
    assert(rate.fps()==60);
    rate.observe(120,60,120000);
    assert(rate.fps()==120);
    for (int i=0;i<8;++i) rate.observe(120,1,60000);
    assert(rate.fps()==120);
    rate.observe(60,60,120000);
    assert(rate.fps()==60);
    rate.observe(120,60,120000);
    assert(rate.fps()==120);
}
