#include "viewer.h"
#include "workspace.h"
#include <QGridLayout>
#include <QPaintEvent>
#include <QToolButton>
#include <QThread>
#include <QToolTip>
#include <QGuiApplication>
#include <QScreen>
#include <QCursor>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include "gamestream.h"
#include <QCloseEvent>
#include <QPainter>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QCoreApplication>
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <system_error>
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#if __has_include(<opus/opus_multistream.h>)
#include <opus/opus_multistream.h>
#else
#include <opus_multistream.h>
#endif
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/buffer.h>
#include <libswscale/swscale.h>
}

namespace {
// Common C supports a single active stream in a process.
Viewer *active=nullptr;
AVCodecContext *decoder=nullptr;
AVFrame *frame=nullptr;
AVPacket *packet=nullptr;
quint64 lastConversionUs=0;
quint64 frameIntervalUs=0;
SwsContext *converter=nullptr;
int matrix=0;
bool fullRange=false;
std::atomic<bool> chroma444{false};
// The converter, the one-frame mailbox and the GUI can each own an image.
std::array<QImage,3> videoBuffers;
OpusMSDecoder *audio=nullptr;
SDL_AudioDeviceID output=0;
Uint32 audioQueueLimit=0;

int convertFrame(AVFrame *picture,int colorspace,quint64 queuedUs) {
    const auto w=picture->width,h=picture->height;
    const auto previous=converter;
    converter=sws_getCachedContext(converter,w,h,AVPixelFormat(picture->format),w,h,
                                   AV_PIX_FMT_BGRA,SWS_BILINEAR,nullptr,nullptr,nullptr);
    if (!converter) return DR_NEED_IDR;
    // libswscale defaults to BT.601. Prefer the actual H.264 VUI, falling
    // back to the negotiated colour space when the encoder omits it.
    const bool bt709=picture->colorspace==AVCOL_SPC_BT709 ||
        (picture->colorspace==AVCOL_SPC_UNSPECIFIED && colorspace==COLORSPACE_REC_709);
    const int colorMatrix=bt709 ? SWS_CS_ITU709 : SWS_CS_ITU601;
    const bool full=picture->color_range==AVCOL_RANGE_JPEG;
    if (converter!=previous || matrix!=colorMatrix || fullRange!=full) {
        const int *coefficients=sws_getCoefficients(colorMatrix);
        if (sws_setColorspaceDetails(converter,coefficients,full,coefficients,1,0,1<<16,1<<16)<0)
            return DR_NEED_IDR;
        matrix=colorMatrix;
        fullRange=full;
    }
    chroma444.store(picture->format==AV_PIX_FMT_YUV444P || picture->format==AV_PIX_FMT_YUVJ444P,
                    std::memory_order_relaxed);
    // currentFrame() can still have external readers. Never write to a shared buffer.
    const auto available=std::find_if(videoBuffers.begin(),videoBuffers.end(),[](const QImage &buffer){
        return buffer.isNull() || buffer.isDetached();
    });
    auto &image=available==videoBuffers.end()?videoBuffers.front():*available;
    if (image.size()!=QSize(w,h) || !image.isDetached()) image=QImage(w,h,QImage::Format_RGB32);
    if (image.isNull()) return DR_NEED_IDR;
    uint8_t *planes[4]={image.bits()};
    int strides[4]={int(image.bytesPerLine())};
    if (sws_scale(converter,picture->data,picture->linesize,0,h,planes,strides)!=h) return DR_NEED_IDR;
    active->present(image,queuedUs);
    return DR_OK;
}

// Common C calls submitDecodeUnit serially on VideoDec. Do not hold that
// thread in sws_scale at high frame rates. Keep one replaceable YUV frame
// and one in conversion, transferring references rather than copying planes.
class ConversionWorker {
public:
    void start() {
        waiting=av_frame_alloc();
        current=av_frame_alloc();
        closing=ready=false;
        failed=false;
        if (!waiting || !current) return; // The inline path remains available.
        try {
            thread=std::thread(&ConversionWorker::run,this);
            paceHz=0;
        } catch (const std::system_error &) {
            // Thread creation is optional on resource-constrained machines.
        }
    }
    void stop() {
        // Moonlight calls cleanup after joining VideoDec. Join our last
        // consumer before releasing swscale and the shared image pool.
        if (thread.joinable()) {
            {
                std::lock_guard lock(mutex);
                closing=true;
            }
            wake.notify_one();
            thread.join();
        }
        paceHz=-1;
        av_frame_free(&waiting);
        av_frame_free(&current);
    }
    int submit(AVFrame *picture,int colorspace,quint64 queuedUs) {
        if (!thread.joinable()) return convertFrame(picture,colorspace,queuedUs);
        if (failed.exchange(false)) return DR_NEED_IDR;
        bool notify;
        {
            std::lock_guard lock(mutex);
            notify=!ready;
            if (ready) av_frame_unref(waiting);
            av_frame_move_ref(waiting,picture);
            waitingColor=colorspace;
            waitingUs=queuedUs;
            ready=true;
        }
        if (notify) wake.notify_one();
        return DR_OK;
    }
    // Negative means inline conversion, zero means no local rate limit.
    std::atomic<int> paceHz{-1};
private:
    void run() {
        using Clock=std::chrono::steady_clock;
        auto due=Clock::now();
        for (;;) {
            std::unique_lock lock(mutex);
            wake.wait(lock,[this]{return closing || ready;});
            if (closing) return;
            // When the display or GUI limits presentation, wait *before*
            // picking the newest picture. No RGB work on superseded frames.
            const int hz=paceHz.load(std::memory_order_relaxed);
            if (hz>0) {
                if (wake.wait_until(lock,due,[this]{return closing;})) return;
                const auto period=std::chrono::microseconds(1'000'000/hz);
                const auto now=Clock::now();
                due=(now-due<period ? due : now)+period;
            } else due=Clock::now();
            std::swap(current,waiting);
            const auto color=waitingColor;
            const auto queuedUs=waitingUs;
            ready=false;
            lock.unlock();
            if (convertFrame(current,color,queuedUs)!=DR_OK) failed=true;
            av_frame_unref(current);
        }
    }
    AVFrame *waiting=nullptr,*current=nullptr;
    int waitingColor=0;
    quint64 waitingUs=0;
    bool ready=false,closing=false;
    std::atomic<bool> failed{false};
    std::mutex mutex;
    std::condition_variable wake;
    std::thread thread;
};
ConversionWorker conversion;

void clearVideo() {
    conversion.stop();
    avcodec_free_context(&decoder);
    av_frame_free(&frame);
    av_packet_free(&packet);
    lastConversionUs=0;
    sws_freeContext(converter);
    converter=nullptr;
    matrix=0;
    videoBuffers={};
}
int initVideo(int format,int width,int height,int fps,void*,int slices) {
    frameIntervalUs=1'000'000/std::max(1,fps);
    if (format!=VIDEO_FORMAT_H264 && format!=VIDEO_FORMAT_H264_HIGH8_444) return -1;
    auto *codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    decoder=avcodec_alloc_context3(codec);
    frame=av_frame_alloc();
    packet=av_packet_alloc();
    if (!decoder || !codec || !frame || !packet) {clearVideo();return -1;}
    decoder->thread_count=slices;
    decoder->thread_type=FF_THREAD_SLICE;
    decoder->width=width;
    decoder->height=height;
    decoder->flags|=AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(decoder,codec,nullptr)<0) {clearVideo();return -1;}
    if (fps>=60 && QThread::idealThreadCount()>=4) conversion.start();
    return 0;
}
int decode(PDECODE_UNIT unit) {
    if (unit->fullLength<=0) return DR_NEED_IDR;
    // Reuse FFmpeg's padded allocation only after the decoder releases its reference.
    if (packet->buf && !av_buffer_is_writable(packet->buf)) av_packet_unref(packet);
    if (unit->fullLength>packet->size) {
        if (av_grow_packet(packet,unit->fullLength-packet->size)<0) return DR_NEED_IDR;
    } else av_shrink_packet(packet,unit->fullLength);
    int pos=0;
    for (auto *part=unit->bufferList;part;part=part->next) {
        if (part->length<0 || part->length>packet->size-pos) return DR_NEED_IDR;
        memcpy(packet->data+pos,part->data,part->length);
        pos+=part->length;
    }
    if (pos!=packet->size || avcodec_send_packet(decoder,packet)<0) return DR_NEED_IDR;
    int result;
    while ((result=avcodec_receive_frame(decoder,frame))==0) {
        active->frames.fetch_add(1,std::memory_order_relaxed);
        // Decode every H.264 reference. When newer units are already waiting, skip
        // the expensive RGB pass for stale pictures, but avoid starving the GUI.
        const auto now=LiGetMicroseconds();
        if (unit->frameType!=FRAME_TYPE_IDR && lastConversionUs && now-lastConversionUs<frameIntervalUs && LiGetPendingVideoFrames()>0)
            continue;
        lastConversionUs=now;
        if (conversion.submit(frame,unit->colorspace,unit->enqueueTimeUs)!=DR_OK) return DR_NEED_IDR;
    }
    return result==AVERROR(EAGAIN)?DR_OK:DR_NEED_IDR;
}
void clearAudio() {
    if (output) SDL_CloseAudioDevice(output);
    output=0;
    if (audio) opus_multistream_decoder_destroy(audio);
    audio=nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}
int initAudio(int,POPUS_MULTISTREAM_CONFIGURATION cfg,void*,int queueMs) {
    int error=0;
    if (cfg->channelCount!=2) return -1;
    audio=opus_multistream_decoder_create(cfg->sampleRate,2,cfg->streams,cfg->coupledStreams,cfg->mapping,&error);
    if (!audio) return -1;
    SDL_SetMainReady();
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)==0) {
        SDL_AudioSpec spec{};
        spec.freq=cfg->sampleRate;
        spec.channels=2;
        spec.format=AUDIO_S16SYS;
        spec.samples=512;
        audioQueueLimit=spec.freq*spec.channels*sizeof(opus_int16)*queueMs/1000;
        output=SDL_OpenAudioDevice(nullptr,0,&spec,nullptr,0);
        if (output) SDL_PauseAudioDevice(output,0);
    }
    return 0;
}
void play(char *data,int size) {
    std::array<opus_int16,11520> pcm;
    const int count=opus_multistream_decode(audio,reinterpret_cast<unsigned char*>(data),size,pcm.data(),5760,0);
    if (count<=0) return;
    active->samples+=count;
    int level=0;
    for (int i=0;i<count*2;++i) level=std::max(level,std::abs(int(pcm[i])));
    active->peak=std::max(level,active->peak.load());
    if (output) {
        const auto bytes=SDL_GetQueuedAudioSize(output);
        active->played=active->queued.load()-int(bytes/4);
        if (bytes<audioQueueLimit && SDL_QueueAudio(output,pcm.data(),count*4)==0) active->queued+=count;
    }
}
void terminated(int error) {
    QMetaObject::invokeMethod(active,[v=active,error]{
        v->hide(); // Release local capture before the transport finishes shutting down.
        if(v->finished) v->finished(QString("串流已断开（%1）").arg(error));
    },Qt::QueuedConnection);
}
}

Viewer::Viewer(QWidget *owner):QWidget(owner,Qt::Window) {
    resize(1100,650);
    setWindowTitle("RemoteX · 正在配对");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setAttribute(Qt::WA_OpaquePaintEvent);
    auto *overlay=new QGridLayout(this);
    overlay->setContentsMargins(14,10,14,10);
    noticePanel=new QWidget;
    noticePanel->setObjectName("viewerNotice");
    noticePanel->setStyleSheet(R"(
        QWidget#viewerNotice {background:white; border:1px solid #DFDFF5; border-bottom:4px solid #DAD9F5; border-radius:22px;}
        QLabel {background:transparent; color:#57617F; font-family:'Microsoft YaHei UI'; font-size:14px;}
        QLabel#viewerTitle {color:#233353; font-size:21px; font-weight:700;}
    )");
    auto *layout=ui::column(noticePanel,28,24);
    layout->setSpacing(9);
    auto *mascot=new QLabel;
    mascot->setPixmap(ui::mascot(106));
    layout->addWidget(mascot,0,Qt::AlignHCenter);
    noticeTitle=ui::label("","viewerTitle");
    noticeDetails=ui::label("");
    for (auto *label:{noticeTitle,noticeDetails}) {
        label->setAlignment(Qt::AlignCenter);
        layout->addWidget(label);
    }
    overlay->addWidget(noticePanel,0,0,Qt::AlignCenter);
    showNotice("正在安全配对","正在验证两台设备的身份…");
    files=new QToolButton;
    files->setText("文件传输");
    files->setAccessibleName(files->text());
    files->setIcon(ui::glyph(0xE8B7,QColor("#FFCA78"),18));
    files->setIconSize(QSize(18,18));
    files->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    files->setCursor(Qt::PointingHandCursor);
    files->setToolTip("打开文件传输窗口");
    files->setFocusPolicy(Qt::NoFocus);
    files->setStyleSheet(R"(
        QToolButton {background:#292845; color:white; border:1px solid #656284; border-radius:14px; padding:4px 9px; font-size:13px;}
        QToolButton:hover {background:#6255DF; border-color:#9489FF;}
        QToolButton:pressed {background:#493DB9;}
    )");
    overlay->addWidget(files,0,0,Qt::AlignTop|Qt::AlignRight);
    connect(files,&QToolButton::clicked,this,[this]{if (openFiles) openFiles();});
    files->hide();
    hud=new QLabel;
    hud->setObjectName("performanceHud");
    hud->setAccessibleName("串流性能");
    hud->setAttribute(Qt::WA_TransparentForMouseEvents);
    hud->setStyleSheet(R"(
        QLabel {color:#F5F6FD; background:rgba(20,25,45,215); border-radius:12px;
                padding:7px 12px; font-family:'Microsoft YaHei UI'; font-size:13px; font-weight:600;}
    )");
    overlay->addWidget(hud,0,0,Qt::AlignTop|Qt::AlignLeft);
    hud->hide();
    clipboardNotice=new QLabel;
    clipboardNotice->setObjectName("clipboardNotice");
    clipboardNotice->setAttribute(Qt::WA_TransparentForMouseEvents);
    clipboardNotice->setStyleSheet(hud->styleSheet());
    overlay->addWidget(clipboardNotice,0,0,Qt::AlignBottom|Qt::AlignHCenter);
    clipboardNotice->hide();
    performanceTimer.setInterval(1000);
    connect(&performanceTimer,&QTimer::timeout,this,&Viewer::samplePerformance);
    frameTimer.setSingleShot(true);
    frameTimer.setTimerType(Qt::PreciseTimer);
    connect(&frameTimer,&QTimer::timeout,this,&Viewer::refreshFrame);
    panTimer.setInterval(16);
    panTimer.setTimerType(Qt::PreciseTimer);
    connect(&panTimer,&QTimer::timeout,this,[this]{
        moveAbsolute(mapFromGlobal(QCursor::pos()),true);
    });
    watchdog.setSingleShot(true);
    connect(&watchdog,&QTimer::timeout,this,&Viewer::checkStream);
}
void Viewer::showTools(bool enabled) {
    files->setVisible(enabled);
    if (!enabled) clipboardNotice->hide();
    syncPointer();
}
void Viewer::showClipboardNotice(const QString &message) {
    clipboardNotice->setText(message);
    clipboardNotice->setVisible(!message.isEmpty());
}
Viewer::~Viewer(){stop();}
void Viewer::begin(QByteArray pin,StreamQuality quality,int downlinkKbps,std::shared_ptr<PendingGameStreamIdentity> identity,
                   int hostWidth,int hostHeight,int hostHz) {
    if (active) return;
    active=this;
    estimatedKbps=downlinkKbps;
    auto *display=parentWidget() ? parentWidget()->screen() : screen();
    const auto ratio=display->devicePixelRatio();
    const auto pixels=display->size()*ratio;
    requested=streamProfile(quality,downlinkKbps,{hostWidth,hostHeight,hostHz},
                            {pixels.width(),pixels.height(),qRound(display->refreshRate())});
    // Start at 1:1 physical pixels when the work area allows it. Leave space
    // for the native title bar. User resize and fullscreen continue to fit.
    QSize initial(int(std::ceil(requested.width/ratio)),int(std::ceil(requested.height/ratio)));
    const auto available=display->availableGeometry().size()-QSize(24,56);
    if (available.isValid() && (initial.width()>available.width() || initial.height()>available.height()))
        initial.scale(available,Qt::KeepAspectRatio);
    resize(initial);
    presentation.reset(requested.fps);
    show();
    worker=std::thread([this,pin,quality,profile=requested,identity=std::move(identity)]() mutable {
        try {
            auto launch=launchDesktop(pin,profile,std::move(identity));
            pairingMs=launch.pairingMs;
            infoMs=launch.infoMs;
            listMs=launch.listMs;
            launchMs=launch.launchMs;
            if (stopping) return;
            QMetaObject::invokeMethod(this,[this]{
                if (!seenFrame && !remoteLocked && !recovering && !stopping)
                    showNotice("正在启动串流","等待远端发送第一帧画面…");
                if (progress && !stopping) progress(QString("正在启动串流 · %1p / %2 FPS · 等待第一帧…")
                        .arg(requested.height).arg(requested.fps));
            });
            SERVER_INFORMATION server{};
            LiInitializeServerInformation(&server);
            server.address="127.0.0.2";
            server.serverInfoAppVersion=launch.version.constData();
            server.serverInfoGfeVersion=launch.gfe.constData();
            server.serverCodecModeSupport=launch.codecs;
            server.rtspSessionUrl=launch.url.constData();
            const int slices=profile.fps>=60 && QThread::idealThreadCount()>=4?4:2;
            const int audioQueueMs=quality==StreamQuality::Competitive?30:50;
            DECODER_RENDERER_CALLBACKS video{};
            video.capabilities=CAPABILITY_SLICES_PER_FRAME(slices);
            video.setup=initVideo;
            video.submitDecodeUnit=decode;
            video.cleanup=clearVideo;
            AUDIO_RENDERER_CALLBACKS sound{};
            sound.init=initAudio;
            sound.decodeAndPlaySample=play;
            sound.cleanup=clearAudio;
            CONNECTION_LISTENER_CALLBACKS callbacks{};
            callbacks.connectionTerminated=terminated;
            starting=true;
            QElapsedTimer timer;
            timer.start();
            int result=LiStartConnection(&server,&launch.stream,&callbacks,&video,&sound,this,slices,this,audioQueueMs);
            rtspMs=int(timer.elapsed());
            starting=false;
            if (result) throw std::runtime_error("GameStream "+std::to_string(result));
            connected=true;
            QMetaObject::invokeMethod(this,[this,audible=output!=0]{
                if (stopping) return;
                audioAvailable=audible;
                performanceTimer.start();
                if (!shown.isNull()) {
                    updateStreamTitle();
                    syncPointer();
                }
                if (recovering && !watchdog.isActive()) checkStream();
                else if (!remoteLocked && !watchdog.isActive()) {
                    if (!lastFrame.isValid()) lastFrame.start();
                    watchdog.start(250);
                }
            });
        } catch (const std::exception &e) {
            QMetaObject::invokeMethod(this,[this,message=QString::fromUtf8(e.what())]{
                if (!stopping && finished) finished(message);
            });
        }
    });
}
void Viewer::stop() {
    if (stopping.exchange(true)) return;
    watchdog.stop();
    performanceTimer.stop();
    frameTimer.stop();
    releaseInput();
    if (starting) LiInterruptConnection();
    if (worker.joinable()) worker.join();
    if (connected.exchange(false)) LiStopConnection();
    if (active==this) active=nullptr;
    hide();
}
void Viewer::present(QImage image,quint64 queuedAtUs) {
    if (stopping || image.isNull()) return;
    converted.fetch_add(1,std::memory_order_relaxed);
    // Wake the GUI only on the empty-to-full transition. If it is busy, replace
    // the waiting image instead of adding stale frames or events to its queue.
    bool notify;
    {
        QMutexLocker lock(&mutex);
        // A conversion started before a secure desktop transition must
        // never repopulate the new desktop after resetDesktop cleared it.
        if (queuedAtUs && queuedAtUs<=desktopChangedUs) return;
        notify=pending.isNull();
        pending.swap(image);
        pendingQueuedUs=queuedAtUs;
    }
    if (notify) QMetaObject::invokeMethod(this,&Viewer::refreshFrame,Qt::QueuedConnection);
}
void Viewer::setRemoteLocked(bool locked) {
    if (remoteLocked==locked) return;
    remoteLocked=locked;
    resetDesktop();
}

void Viewer::setSecureDesktop(bool enabled) {
    if (secureDesktop==enabled) return;
    secureDesktop=enabled;
    resetDesktop();
}

void Viewer::resetDesktop() {
    releaseInput();
    watchdog.stop();
    frameTimer.stop();
    nextPaintUs=repaintUs=0;
    repaintCount=0;
    sample={};
    {
        QMutexLocker lock(&mutex);
        desktopChangedUs=LiGetMicroseconds();
        pending=QImage();
    }
    shown=QImage();
    awaitingPaint=false;
    lastFrame.invalidate();
    recoveryDecoded=-1;
    lastIdrRequest.invalidate();
    stalled=false;
    recovering=!remoteLocked;
    if (remoteLocked) showNotice("对方电脑已锁屏","对方解锁 Windows 后，画面会自动恢复。");
    else if (secureDesktop) showNotice("正在加载 Windows 登录界面","正在同步安全桌面…");
    else showNotice("正在恢复桌面","等待远端发送新画面…");
    updateStreamTitle();
    if (recovering) checkStream();
}

void Viewer::updateStreamTitle() {
    if (remoteLocked) setWindowTitle("RemoteX · 对方电脑已锁屏");
    else if (secureDesktop && shown.isNull()) setWindowTitle("RemoteX · 正在加载 Windows 登录界面");
    else if (shown.isNull()) setWindowTitle("RemoteX · 等待画面");
    else {
        QString title=secureDesktop?"RemoteX · Windows 登录界面":"RemoteX";
        title+=QString(" · %1 × %2").arg(shown.width()).arg(shown.height());
        if (!audioAvailable) title+=" · 音频输出不可用";
        if (!secureDesktop) title+=gameMouse?" · F7 释放鼠标":" · F7 游戏鼠标";
        title+=actualPixels?" · F8 性能 · F9 适应窗口":" · F8 性能 · F9 原始像素";
        setWindowTitle(title+" · F11 全屏");
    }
}

void Viewer::samplePerformance() {
    if (!connected || stopping || remoteLocked) return;
    const int limit=refreshLimit(requested.fps,qRound(screen()->refreshRate()));
    presentation.observe(limit,repaintCount,repaintUs);
    if (conversion.paceHz>=0) conversion.paceHz=presentation.fps()<requested.fps?presentation.fps():0;
    repaintCount=0;
    repaintUs=0;
    if (!hud->isHidden()) updateHud();
}

void Viewer::updateHud() {
    if (!connected || stopping) {
        hud->setText("等待串流数据…");
        return;
    }
    RTP_VIDEO_STATS video{};
    LiGetRTPVideoStats(&video);
    const auto now=LiGetMicroseconds();
    const int decoded=frames.load(std::memory_order_relaxed);
    const int displayed=presentedFrames();
    if (sample.startUs && now>sample.startUs) {
        const double elapsedUs=double(now-sample.startUs);
        const quint32 received=video.byteCountReceived-sample.videoBytes; // RTP counter wraps
        uint32_t rtt=0,variance=0;
        const auto network=LiGetEstimatedRttInfo(&rtt,&variance)?QString::number(rtt)+" ms":QStringLiteral("—");
        const auto latency=sample.timedFrames?QString::number(sample.frameTimeUs/(sample.timedFrames*1000.0),'f',1)+" ms":QStringLiteral("—");
        QString target=QString("请求 %1 × %2 / %3 FPS · %4 Mbps").arg(requested.width).arg(requested.height)
            .arg(requested.fps).arg(requested.bitrateKbps/1000.0,0,'f',1);
        if (estimatedKbps>0) target+=QString("    连接时下行约 %1 Mbps").arg(estimatedKbps/1000.0,0,'f',1);
        hud->setText(QString("绘制 %1 FPS    解码 %2 FPS    入队到绘制 %3\nRTT %4    视频接收 %5 Mbps    绘制上限 %6 FPS    %7\n%8")
            .arg(qRound((displayed-sample.painted)*1e6/elapsedUs))
            .arg(qRound((decoded-sample.decoded)*1e6/elapsedUs))
            .arg(latency,network).arg(received*8.0/elapsedUs,0,'f',1).arg(presentation.fps())
            .arg(chroma444.load(std::memory_order_relaxed) ? "4:4:4" : "4:2:0").arg(target));
    } else hud->setText("正在采集性能数据…");
    sample={now,0,video.byteCountReceived,decoded,displayed,0};
}

void Viewer::refreshFrame() {
    // Only pace a constrained display. While the timer is pending the decoder
    // replaces the mailbox contents, so even a final static frame is presented.
    const auto now=LiGetMicroseconds();
    const int fps=presentation.fps();
    const bool paced=conversion.paceHz<0 && fps>0 && fps<requested.fps && !recovering && !stalled;
    if (paced && now<nextPaintUs) {
        frameTimer.start(int((nextPaintUs-now+999)/1000));
        return;
    }
    QImage next;
    {
        QMutexLocker lock(&mutex);
        next.swap(pending);
        shownQueuedUs=pendingQueuedUs;
    }
    if (stopping || remoteLocked || next.isNull()) return;
    if (paced) {
        const quint64 interval=1'000'000/fps;
        nextPaintUs=(now-nextPaintUs<interval ? nextPaintUs : now)+interval;
    } else nextPaintUs=0;
    const bool changed=shown.size()!=next.size() || !noticePanel->isHidden();
    shown=std::move(next);
    ++refreshed;
    awaitingPaint=true;
    lastFrame.restart();
    recovering=stalled=false;
    if (changed) {
        noticePanel->hide();
        updateStreamTitle();
        syncPointer();
    }
    if (changed || recoveryDecoded!=-1) {
        recoveryDecoded=-1;
        watchdog.start(250);
    }
    if (!seenFrame) {
        seenFrame=true;
        if (firstFrame) firstFrame(shown.size());
    }
    const auto dirty=changed?rect():viewport().toAlignedRect().intersected(rect());
    // refreshFrame already runs on the GUI thread and coalesces queued frames.
    // Deliver the current frame before a second round of low-priority updates.
    if (isActiveWindow() && !isMinimized()) {
        const auto started=LiGetMicroseconds();
        repaint(dirty);
        repaintUs+=LiGetMicroseconds()-started;
        ++repaintCount;
    } else update(dirty);
}

void Viewer::checkStream() {
    if (stopping || remoteLocked || !connected) return;
    const auto idle=lastFrame.isValid()?lastFrame.elapsed():3000;
    if (idle>=3000 && !recovering && !stalled) {
        releaseInput();
        stalled=true;
        showNotice("正在恢复画面","画面暂时中断，正在重试…");
    }
    // Built-in Moonlight loss recovery runs first. Check the video path, not
    // just the paint clock, before requesting another complete reference.
    if (idle<250) {
        watchdog.start(250);
        return;
    }
    RTP_VIDEO_STATS video{};
    LiGetRTPVideoStats(&video);
    const int decoded=frames.load(std::memory_order_relaxed);
    const bool baseline=recoveryDecoded<0;
    const bool incoming=video.byteCountReceived!=recoveryBytes;
    const bool advancing=!baseline && decoded!=recoveryDecoded;
    recoveryDecoded=decoded;
    recoveryBytes=video.byteCountReceived;
    const bool desktopSwitch=recovering && !lastFrame.isValid();
    if (desktopSwitch) lastFrame.start();
    const bool missingReference=(!baseline && incoming && idle>=500);
    const bool silent=idle>=1000 && !incoming;
    if (!advancing && (desktopSwitch || missingReference || silent) &&
        (!lastIdrRequest.isValid() || lastIdrRequest.elapsed()>=1500)) {
        LiRequestIdrFrame();
        lastIdrRequest.start();
    }
    watchdog.start(idle>=3000 ? 500 : 250);
}

bool Viewer::inputReady() const {
    return connected && !stopping && isVisible() && !shown.isNull() && !remoteLocked && !stalled && !recovering;
}

void Viewer::showNotice(const QString &title, const QString &details) {
    noticeTitle->setText(title);
    noticeDetails->setText(details);
    noticePanel->show();
    update();
}
// Painting, hit testing and Moonlight's absolute coordinates all use this
// one integer physical rectangle, including a negative origin when panned.
QRect Viewer::videoPixels() const {
    if (shown.isNull()) return {};
    const auto ratio=devicePixelRatioF();
    const auto pixels=size()*ratio;
    auto target=shown.size();
    if (!actualPixels) {
        // Rounding the initial widget size up to logical pixels must not
        // accidentally rescale the stream by a pixel at fractional DPI.
        const auto extra=pixels-target;
        if (extra.width()<0 || extra.height()<0 || std::min(extra.width(),extra.height())>=ratio)
            target.scale(pixels,Qt::KeepAspectRatio);
    }
    const auto offset=[](int spare,int scroll) {
        return spare<0 ? -qBound(0,scroll,-spare) : spare/2;
    };
    return {QPoint(offset(pixels.width()-target.width(),panOrigin.x()),
                   offset(pixels.height()-target.height(),panOrigin.y())),target};
}
QRectF Viewer::viewport() const {
    const auto video=videoPixels();
    const auto ratio=devicePixelRatioF();
    return QRectF(QPointF(video.topLeft())/ratio,QSizeF(video.size())/ratio);
}
void Viewer::paintEvent(QPaintEvent *event) {
    const auto paintStarted=LiGetMicroseconds();
    QPainter painter(this);
    if (shown.isNull()) {
        painter.fillRect(event->rect(),QColor("#F3F4FE"));
        return;
    }
    const auto video=videoPixels();
    const auto ratio=devicePixelRatioF();
    const QRectF target(QPointF(video.topLeft())/ratio,QSizeF(video.size())/ratio);
    if (!target.contains(event->rect())) {
        // At fractional DPI the aligned dirty rectangle can overhang the
        // picture by a fraction of a pixel. Clear just the letterbox strips,
        // not another full 8 MiB surface on every 1080p frame.
        const auto inner=target.adjusted(1,1,-1,-1).toAlignedRect();
        const auto bars=event->region().subtracted(QRegion(inner));
        for (const auto &bar:bars) painter.fillRect(bar,Qt::black);
    }
    painter.save();
    painter.scale(1.0/ratio,1.0/ratio);
    if (video.size()==shown.size()) {
        painter.drawImage(video.topLeft(),shown);
    } else {
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        painter.drawImage(video,shown);
    }
    painter.restore();
    // Exposes, resizes and overlay updates can repaint the same image repeatedly.
    if (awaitingPaint && event->region().intersects(target.toAlignedRect())) {
        awaitingPaint=false;
        painted.fetch_add(1,std::memory_order_relaxed);
        drawingUs+=LiGetMicroseconds()-paintStarted;
        if (!hud->isHidden() && shownQueuedUs && shownQueuedUs>=sample.startUs) {
            sample.frameTimeUs+=LiGetMicroseconds()-shownQueuedUs;
            ++sample.timedFrames;
        }
    }
    if (stalled) painter.fillRect(event->rect(),QColor(23,26,53,145));
}
void Viewer::closeEvent(QCloseEvent *event) {
    releaseInput();
    event->accept();
    if (finished) finished("已结束远程桌面");
}
void Viewer::hideEvent(QHideEvent *event) {
    releaseInput();
    QWidget::hideEvent(event);
}

#ifdef Q_OS_WIN
namespace {
bool clipGameCursor(HWND window) {
    RECT bounds{};
    if (!window || GetForegroundWindow()!=window || IsIconic(window) || !IsWindowVisible(window) ||
        !GetClientRect(window,&bounds) || bounds.right<3 || bounds.bottom<3) return false;
    POINT centre{bounds.right/2,bounds.bottom/2};
    if (!ClientToScreen(window,&centre)) return false;
    RECT clip{centre.x-1,centre.y-1,centre.x+2,centre.y+2};
    return ClipCursor(&clip)!=FALSE;
}
void unregisterGameMouse() {
    RAWINPUTDEVICE mouse{1,2,RIDEV_REMOVE,nullptr};
    RegisterRawInputDevices(&mouse,1,sizeof mouse);
}
}
#endif

void Viewer::gameMouseUnavailable() {
    releaseInput();
    if (isActiveWindow() && isVisible())
        QToolTip::showText(mapToGlobal(rect().center()),"游戏鼠标不可用，继续使用桌面鼠标",this);
}

void Viewer::setGameMouse(bool enable) {
    if (enable==gameMouse) return;
#ifdef Q_OS_WIN
    const auto window=reinterpret_cast<HWND>(internalWinId());
#endif
    if (enable) {
        if (secureDesktop || !inputReady() || !isActiveWindow()) return;
#ifdef Q_OS_WIN
        if (!window || GetForegroundWindow()!=window) return;
        // Foreground mouse only. Qt still carries buttons and wheels.
        RAWINPUTDEVICE mouse{1,2,0,window};
        POINT cursor{};
        if (!GetCursorPos(&cursor) || !RegisterRawInputDevices(&mouse,1,sizeof mouse)) {
            gameMouseUnavailable();
            return;
        }
        if (!clipGameCursor(window)) {
            unregisterGameMouse();
            gameMouseUnavailable();
            return;
        }
        previousCursor=QPoint(cursor.x,cursor.y);
#else
        // X11 permits pointer warping. Keep the ordinary absolute mouse on
        // backends where recentering cannot be guaranteed (e.g. Wayland).
        if (QGuiApplication::platformName()!="xcb") {
            gameMouseUnavailable();
            return;
        }
        previousCursor=QCursor::pos();
        grabMouse();
        if (mouseGrabber()!=this) {
            gameMouseUnavailable();
            return;
        }
        QCursor::setPos(mapToGlobal(rect().center()));
#endif
        panTimer.stop();
        gameMouse=true;
        setCursor(Qt::BlankCursor);
        QToolTip::showText(mapToGlobal(QPoint(24,48)),"游戏鼠标已开启，按 F7 释放",this,{},1500);
    } else {
        gameMouse=false;
#ifdef Q_OS_WIN
        ClipCursor(nullptr);
        unregisterGameMouse();
        if (window && GetForegroundWindow()==window) SetCursorPos(previousCursor.x(),previousCursor.y());
#else
        if (mouseGrabber()==this) releaseMouse();
        if (isActiveWindow()) QCursor::setPos(previousCursor);
#endif
        unsetCursor();
        QToolTip::hideText();
    }
    if (!stopping) updateStreamTitle();
}

#ifdef Q_OS_WIN
bool Viewer::nativeEvent(const QByteArray &type,void *message,qintptr *result) {
    const auto *msg=static_cast<MSG*>(message);
    if (gameMouse && msg->message==WM_INPUT && GET_RAWINPUT_CODE_WPARAM(msg->wParam)==RIM_INPUT &&
        inputReady() && !secureDesktop && GetForegroundWindow()==msg->hwnd) {
        RAWINPUT input{};
        UINT bytes=sizeof input;
        const auto length=GetRawInputData(reinterpret_cast<HRAWINPUT>(msg->lParam),RID_INPUT,
                                          &input,&bytes,sizeof(RAWINPUTHEADER));
        if (length==UINT(-1)) gameMouseUnavailable();
        else if (input.header.dwType==RIM_TYPEMOUSE) {
            const auto &mouse=input.data.mouse;
            if (mouse.usFlags&MOUSE_MOVE_ABSOLUTE) gameMouseUnavailable();
            else if (mouse.lLastX || mouse.lLastY)
                LiSendMouseMoveEvent(short(std::clamp(mouse.lLastX,-32768L,32767L)),
                                     short(std::clamp(mouse.lLastY,-32768L,32767L)));
        }
    } else if (msg->message==WM_KILLFOCUS || (msg->message==WM_ACTIVATEAPP && !msg->wParam) ||
               (msg->message==WM_ACTIVATE && LOWORD(msg->wParam)==WA_INACTIVE)) {
        releaseInput();
    } else if (gameMouse && (msg->message==WM_WINDOWPOSCHANGED || msg->message==WM_DISPLAYCHANGE)) {
        // ClipCursor uses screen coordinates. F11, DPI changes and moves shift the centre.
        if (!clipGameCursor(msg->hwnd)) releaseInput();
    }
    // Pass WM_INPUT on so the window procedure can clean up the raw input handle.
    return QWidget::nativeEvent(type,message,result);
}
#else
namespace {
// Qt delivers X keysyms in nativeVirtualKey() on xcb. Map printable keys
// via Qt's unshifted letter names and distinguish right modifiers by keysym.
int windowsKey(const QKeyEvent &event) {
    const int key=event.key();
    const auto symbol=event.nativeVirtualKey();
    const bool keypad=event.modifiers().testFlag(Qt::KeypadModifier);
    if (key>=Qt::Key_A && key<=Qt::Key_Z) return key;
    if (key>=Qt::Key_0 && key<=Qt::Key_9) return keypad ? 0x60+key-Qt::Key_0 : key;
    if (key>=Qt::Key_F1 && key<=Qt::Key_F24) return 0x70+key-Qt::Key_F1;
    switch (key) {
    case Qt::Key_Backspace: return 0x08;
    case Qt::Key_Tab: case Qt::Key_Backtab: return 0x09;
    case Qt::Key_Enter: case Qt::Key_Return: return 0x0D;
    case Qt::Key_Pause: return 0x13;
    case Qt::Key_CapsLock: return 0x14;
    case Qt::Key_Escape: return 0x1B;
    case Qt::Key_Space: return 0x20;
    case Qt::Key_PageUp: return 0x21;
    case Qt::Key_PageDown: return 0x22;
    case Qt::Key_End: return 0x23;
    case Qt::Key_Home: return 0x24;
    case Qt::Key_Left: return 0x25;
    case Qt::Key_Up: return 0x26;
    case Qt::Key_Right: return 0x27;
    case Qt::Key_Down: return 0x28;
    case Qt::Key_Print: case Qt::Key_SysReq: return 0x2C;
    case Qt::Key_Insert: return 0x2D;
    case Qt::Key_Delete: return 0x2E;
    case Qt::Key_Meta: return symbol==0xFFEC || symbol==0xFFE8 ? 0x5C : 0x5B;
    case Qt::Key_Super_L: return 0x5B;
    case Qt::Key_Super_R: return 0x5C;
    case Qt::Key_Menu: return 0x5D;
    case Qt::Key_NumLock: return 0x90;
    case Qt::Key_ScrollLock: return 0x91;
    case Qt::Key_Shift: return symbol==0xFFE2 ? 0xA1 : 0xA0;
    case Qt::Key_Control: return symbol==0xFFE4 ? 0xA3 : 0xA2;
    case Qt::Key_Alt: return symbol==0xFFEA ? 0xA5 : 0xA4;
    case Qt::Key_AltGr: return 0xA5;
    case Qt::Key_ParenRight: return '0';
    case Qt::Key_Exclam: return '1';
    case Qt::Key_At: return '2';
    case Qt::Key_NumberSign: return '3';
    case Qt::Key_Dollar: return '4';
    case Qt::Key_Percent: return '5';
    case Qt::Key_AsciiCircum: return '6';
    case Qt::Key_Ampersand: return '7';
    case Qt::Key_Asterisk: return keypad ? 0x6A : '8';
    case Qt::Key_ParenLeft: return '9';
    case Qt::Key_Colon: case Qt::Key_Semicolon: return 0xBA;
    case Qt::Key_Plus: case Qt::Key_Equal: return keypad ? 0x6B : 0xBB;
    case Qt::Key_Less: case Qt::Key_Comma: return keypad ? 0x6E : 0xBC;
    case Qt::Key_Underscore: case Qt::Key_Minus: return keypad ? 0x6D : 0xBD;
    case Qt::Key_Greater: case Qt::Key_Period: return keypad ? 0x6E : 0xBE;
    case Qt::Key_Question: case Qt::Key_Slash: return keypad ? 0x6F : 0xBF;
    case Qt::Key_QuoteLeft: case Qt::Key_AsciiTilde: return 0xC0;
    case Qt::Key_BraceLeft: case Qt::Key_BracketLeft: return 0xDB;
    case Qt::Key_Bar: case Qt::Key_Backslash: return 0xDC;
    case Qt::Key_BraceRight: case Qt::Key_BracketRight: return 0xDD;
    case Qt::Key_QuoteDbl: case Qt::Key_Apostrophe: return 0xDE;
    default: return 0;
    }
}
}
#endif

void Viewer::releaseInput() {
    setGameMouse(false);
    releasePointer();
    if (connected) {
        for (int vk:heldKeys) LiSendKeyboardEvent(vk,KEY_ACTION_UP,0);
        for (int b:heldButtons) LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE,b);
    }
    heldKeys.clear();
    heldButtons.clear();
}
void Viewer::focusOutEvent(QFocusEvent*) { releaseInput(); }
bool Viewer::event(QEvent *event) {
    // QWidget normally consumes Tab to traverse its child controls.
    if (event->type()==QEvent::KeyPress || event->type()==QEvent::KeyRelease) {
        auto *press=static_cast<QKeyEvent *>(event);
        if (press->key()==Qt::Key_Tab || press->key()==Qt::Key_Backtab) {
            key(press,event->type()==QEvent::KeyPress);
            return true;
        }
    }
    const bool handled=QWidget::event(event);
    switch (event->type()) {
    case QEvent::Leave:
        if (!gameMouse) releasePointer();
        break;
    case QEvent::WindowDeactivate:
        releaseInput();
        break;
    case QEvent::Enter:
    case QEvent::FocusIn:
    case QEvent::WindowActivate:
    case QEvent::Resize:
    case QEvent::DevicePixelRatioChange:
        syncPointer();
        break;
    default: break;
    }
    return handled;
}
void Viewer::key(QKeyEvent *e,bool down) {
    if (e->isAutoRepeat()) return;
    if (e->key()==Qt::Key_F7) {
        if (down) {
            if (gameMouse) {
                releaseInput();
                syncPointer();
            }
            else setGameMouse(true);
        }
        return;
    }
    if (e->key()==Qt::Key_F8) {
        if (!down) return;
        if (!hud->isHidden()) {
            hud->hide();
        } else {
            sample={};
            updateHud();
            hud->show();
        }
        return;
    }
    if (e->key()==Qt::Key_F9) {
        if (down && inputReady()) toggleActualPixels();
        return;
    }
    if (e->key()==Qt::Key_F11) {
        if (down) isFullScreen()?showNormal():showFullScreen();
        return;
    }
    if (!inputReady()) return;
#ifdef Q_OS_WIN
    const int vk=e->nativeVirtualKey();
#else
    const int vk=windowsKey(*e);
#endif
    if (!vk) return;
    if (down) heldKeys.insert(vk);
    else if (!heldKeys.remove(vk)) return;
    auto mods=e->modifiers();
    int mask=(mods.testFlag(Qt::ShiftModifier)?MODIFIER_SHIFT:0)
            |(mods.testFlag(Qt::ControlModifier)?MODIFIER_CTRL:0)
            |(mods.testFlag(Qt::AltModifier)?MODIFIER_ALT:0)
            |(mods.testFlag(Qt::MetaModifier)?MODIFIER_META:0);
    if (e->key()==Qt::Key_Enter) mask|=MODIFIER_EXTENDED;
    LiSendKeyboardEvent(vk,down?KEY_ACTION_DOWN:KEY_ACTION_UP,mask);
}
void Viewer::keyPressEvent(QKeyEvent *e){key(e,true);}
void Viewer::keyReleaseEvent(QKeyEvent *e){key(e,false);}

bool Viewer::overVideo(QPointF pos,const QRect &video) const {
    return pos.x()>=0 && pos.x()<width() && pos.y()>=0 && pos.y()<height() &&
           video.contains((pos*devicePixelRatioF()).toPoint()) &&
           (!files->isVisible() || !QRectF(files->geometry()).contains(pos));
}
void Viewer::toggleActualPixels() {
    panTimer.stop();
    if (!actualPixels) {
        // Preserve the point under the pointer when changing magnification.
        const auto video=videoPixels();
        const auto pos=mapFromGlobal(QCursor::pos());
        const auto anchor=!gameMouse && overVideo(pos,video) ? (pos*devicePixelRatioF()) : video.center();
        const auto relative=anchor-video.topLeft();
        panOrigin=QPoint(qRound(relative.x()*double(shown.width())/std::max(1,video.width())),
                         qRound(relative.y()*double(shown.height())/std::max(1,video.height())))-anchor;
    }
    actualPixels=!actualPixels;
    updateStreamTitle();
    update();
    if (!gameMouse) syncPointer();
    const auto video=videoPixels().size(),area=size()*devicePixelRatioF();
    const bool cropped=video.width()>area.width() || video.height()>area.height();
    QToolTip::showText(mapToGlobal(QPoint(24,48)),!actualPixels?"适应窗口":
                       cropped?"原始像素 1:1，移动鼠标到边缘平移":"原始像素 1:1",this,{},1500);
}
void Viewer::releasePointer() {
    panTimer.stop();
    if (testAttribute(Qt::WA_SetCursor)) unsetCursor();
}
void Viewer::syncPointer() {
    if (gameMouse) return;
    if (!inputReady() || !underMouse() || !isActiveWindow() || !hasFocus() || isMinimized()) {
        releasePointer();
        return;
    }
    moveAbsolute(mapFromGlobal(QCursor::pos()));
}
void Viewer::moveAbsolute(QPointF pos,bool pan) {
    if (gameMouse) return;
    const bool focused=isActiveWindow() && hasFocus() && !isMinimized();
    if (!inputReady() || (pan && (!focused || !underMouse()))) {
        releasePointer();
        return;
    }
    auto video=videoPixels();
    const bool inside=overVideo(pos,video);
    const bool wasHidden=testAttribute(Qt::WA_SetCursor);
    // Sunshine draws the host cursor into the video. Like Moonlight Qt, hide
    // only the duplicate inside the video, without a process-wide override.
    if (!inside || !focused) releasePointer();
    else if (!secureDesktop) {
        if (!wasHidden) setCursor(Qt::BlankCursor);
    } else if (wasHidden) unsetCursor();
    const auto ratio=devicePixelRatioF();
    const auto pointer=(pos*ratio).toPoint();
    // Clamp once on leaving the picture and continue dragging until release.
    // A toolbar above the picture must not steer the remote mouse.
    const bool leaving=wasHidden && !video.contains(pointer);
    if ((!inside && !leaving && heldButtons.isEmpty()) || video.width()<2 || video.height()<2) return;
    if (actualPixels && focused && inside) {
        const QSize area=size()*ratio;
        // Keep the cropped image still except near an edge. Timer ticks also
        // move the host pointer, so a drag stays aligned while scrolling.
        const auto step=[](int p,int view,int image,int origin) {
            const int edge=std::min(24,view/4);
            const int delta=std::min(0,p-edge)+std::max(0,p+edge+1-view);
            return qBound(0,-origin+delta,std::max(0,image-view));
        };
        const QPoint next(step(pointer.x(),area.width(),video.width(),video.x()),
                          step(pointer.y(),area.height(),video.height(),video.y()));
        const QPoint current(std::max(0,-video.x()),std::max(0,-video.y()));
        if (next==current) panTimer.stop();
        else if (pan) {
            panOrigin=next;
            video=videoPixels();
            update();
        } else if (!panTimer.isActive()) panTimer.start();
    }
    const auto p=pointer-video.topLeft();
    LiSendMousePositionEvent(qBound(0,p.x(),video.width()-1),qBound(0,p.y(),video.height()-1),
                             video.width(),video.height());
}
void Viewer::mouseMoveEvent(QMouseEvent *e) {
    if (!inputReady()) return;
    if (gameMouse) {
#ifndef Q_OS_WIN
        const auto centre=mapToGlobal(rect().center());
        // Query the latest position so earlier queued X motion events cannot
        // apply the same movement twice after warping to the centre.
        const auto delta=QCursor::pos()-centre;
        if (!delta.isNull() && isActiveWindow()) {
            LiSendMouseMoveEvent(short(qBound(-32768,delta.x(),32767)),short(qBound(-32768,delta.y(),32767)));
            QCursor::setPos(centre);
        }
#endif
        return;
    }
    if (!isActiveWindow() && e->buttons()==Qt::NoButton && heldButtons.isEmpty()) {
        releasePointer();
        return;
    }
    moveAbsolute(e->position());
}
void Viewer::button(QMouseEvent *e,bool down) {
    if (!inputReady()) return;
    int b=e->button()==Qt::LeftButton?BUTTON_LEFT:e->button()==Qt::RightButton?BUTTON_RIGHT:e->button()==Qt::MiddleButton?BUTTON_MIDDLE:0;
    if (!b || (down && !gameMouse && !overVideo(e->position(),videoPixels()))) return;
    mouseMoveEvent(e);
    if (down) heldButtons.insert(b);
    else if (!heldButtons.remove(b)) return;
    LiSendMouseButtonEvent(down?BUTTON_ACTION_PRESS:BUTTON_ACTION_RELEASE,b);
}
void Viewer::mousePressEvent(QMouseEvent *e){button(e,true);}
void Viewer::mouseReleaseEvent(QMouseEvent *e){button(e,false);}
void Viewer::wheelEvent(QWheelEvent *e) {
    if (inputReady() && (gameMouse || overVideo(e->position(),videoPixels())))
        LiSendHighResScrollEvent(e->angleDelta().y());
}

