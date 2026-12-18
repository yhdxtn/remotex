#include "viewer.h"
#include "workspace.h"
#include <QGridLayout>
#include <QPaintEvent>
#include <QToolButton>
#include <QThread>
#include <QToolTip>
#include <qt_windows.h>
#include "gamestream.h"
#include <QCloseEvent>
#include <QPainter>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QCoreApplication>
#include <algorithm>
#include <array>
#include <stdexcept>
#define SDL_MAIN_HANDLED
#include <SDL2/SDL.h>
#include <opus_multistream.h>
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
// The decoder, the one-frame mailbox and the GUI can each own an image.
std::array<QImage,3> videoBuffers;
OpusMSDecoder *audio=nullptr;
SDL_AudioDeviceID output=0;
Uint32 audioQueueLimit=0;

void clearVideo() {
    avcodec_free_context(&decoder);
    av_frame_free(&frame);
    av_packet_free(&packet);
    lastConversionUs=0;
    sws_freeContext(converter);
    converter=nullptr;
    videoBuffers={};
}
int initVideo(int format,int,int,int fps,void*,int slices) {
    frameIntervalUs=1'000'000/std::max(1,fps);
    if (format!=VIDEO_FORMAT_H264) return -1;
    auto *codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    decoder=avcodec_alloc_context3(codec);
    frame=av_frame_alloc();
    packet=av_packet_alloc();
    if (!decoder || !codec || !frame || !packet) {clearVideo();return -1;}
    decoder->thread_count=slices;
    decoder->thread_type=FF_THREAD_SLICE;
    decoder->flags|=AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(decoder,codec,nullptr)<0) {clearVideo();return -1;}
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
        // Decode every H.264 reference. When newer units are already waiting, skip
        // the expensive RGB pass for stale pictures, but avoid starving the GUI.
        const auto now=LiGetMicroseconds();
        if (unit->frameType!=FRAME_TYPE_IDR && lastConversionUs && now-lastConversionUs<frameIntervalUs && LiGetPendingVideoFrames()>0) {
            active->frames.fetch_add(1,std::memory_order_relaxed);
            continue;
        }
        lastConversionUs=now;
        const auto w=frame->width,h=frame->height;
        converter=sws_getCachedContext(converter,w,h,AVPixelFormat(frame->format),w,h,
                                       AV_PIX_FMT_BGRA,SWS_BILINEAR,nullptr,nullptr,nullptr);
        // currentFrame() can still have external readers. Never write to a shared buffer.
        const auto available=std::find_if(videoBuffers.begin(),videoBuffers.end(),[](const QImage &buffer){
            return buffer.isNull() || buffer.isDetached();
        });
        auto &image=available==videoBuffers.end()?videoBuffers.front():*available;
        if (image.size()!=QSize(w,h) || !image.isDetached()) image=QImage(w,h,QImage::Format_RGB32);
        if (!converter || image.isNull()) return DR_NEED_IDR;
        uint8_t *planes[4]={image.bits()};
        int strides[4]={int(image.bytesPerLine())};
        if (sws_scale(converter,frame->data,frame->linesize,0,h,planes,strides)!=h) return DR_NEED_IDR;
        active->present(image,unit->enqueueTimeUs);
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
    clipboardNotice=new QLabel("本机剪贴板正被其他程序占用，释放后请重新复制");
    clipboardNotice->setObjectName("clipboardNotice");
    clipboardNotice->setAttribute(Qt::WA_TransparentForMouseEvents);
    clipboardNotice->setStyleSheet(hud->styleSheet());
    overlay->addWidget(clipboardNotice,0,0,Qt::AlignBottom|Qt::AlignHCenter);
    clipboardNotice->hide();
    clipboardWatch.setInterval(1000);
    // A blocked copy produces no QClipboard signal. Check for a sustained
    // lock without opening the clipboard or reading its contents.
    connect(&clipboardWatch,&QTimer::timeout,this,[this,previous=HWND{},sequence=DWORD{}]() mutable {
        const auto holder=GetOpenClipboardWindow();
        const auto current=GetClipboardSequenceNumber();
        clipboardNotice->setVisible(holder && holder==previous && current==sequence);
        previous=holder;
        sequence=current;
    });
    hudTimer.setInterval(1000);
    connect(&hudTimer,&QTimer::timeout,this,&Viewer::updateHud);
    watchdog.setSingleShot(true);
    connect(&watchdog,&QTimer::timeout,this,&Viewer::checkStream);
}
void Viewer::showTools(bool enabled) {
    files->setVisible(enabled);
    if (enabled) {
        if (!clipboardWatch.isActive()) clipboardWatch.start();
    } else {
        clipboardWatch.stop();
        clipboardNotice->hide();
    }
}
Viewer::~Viewer(){stop();}
void Viewer::begin(QByteArray pin,StreamQuality quality,int downlinkKbps,std::shared_ptr<PendingGameStreamIdentity> identity) {
    if (active) return;
    active=this;
    fastRecovery=quality==StreamQuality::Competitive;
    estimatedKbps=downlinkKbps;
    requested=streamProfile(quality,downlinkKbps);
    show();
    worker=std::thread([this,pin,quality,profile=requested,identity=std::move(identity)]() mutable {
        try {
            auto launch=launchDesktop(pin,profile,std::move(identity));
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
            int result=LiStartConnection(&server,&launch.stream,&callbacks,&video,&sound,this,slices,this,audioQueueMs);
            starting=false;
            if (result) throw std::runtime_error("GameStream "+std::to_string(result));
            connected=true;
            QMetaObject::invokeMethod(this,[this,audible=output!=0]{
                if (stopping) return;
                audioAvailable=audible;
                if (!shown.isNull()) updateStreamTitle();
                if (recovering && !watchdog.isActive()) checkStream();
                else if (!remoteLocked && !watchdog.isActive()) {
                    if (!lastFrame.isValid()) lastFrame.start();
                    watchdog.start(fastRecovery?250:3000);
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
    clipboardWatch.stop();
    hudTimer.stop();
    releaseInput();
    if (starting) LiInterruptConnection();
    if (worker.joinable()) worker.join();
    if (connected.exchange(false)) LiStopConnection();
    if (active==this) active=nullptr;
    hide();
}
void Viewer::present(QImage image,quint64 queuedAtUs) {
    if (stopping || image.isNull()) return;
    frames.fetch_add(1,std::memory_order_relaxed);
    converted.fetch_add(1,std::memory_order_relaxed);
    // Wake the GUI only on the empty-to-full transition. If it is busy, replace
    // the waiting image instead of adding stale frames or events to its queue.
    bool notify;
    {
        QMutexLocker lock(&mutex);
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
    {
        QMutexLocker lock(&mutex);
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
        setWindowTitle(title+" · F8 性能 · F11 全屏");
    }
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
        QString target=QString("目标 %1p / %2 FPS · %3 Mbps").arg(requested.height).arg(requested.fps)
            .arg(requested.bitrateKbps/1000.0,0,'f',1);
        if (estimatedKbps>0) target+=QString("    连接时下行约 %1 Mbps").arg(estimatedKbps/1000.0,0,'f',1);
        hud->setText(QString("绘制 %1 FPS    解码 %2 FPS    入队到绘制 %3\nRTT %4    视频接收 %5 Mbps\n%6")
            .arg(qRound((displayed-sample.painted)*1e6/elapsedUs))
            .arg(qRound((decoded-sample.decoded)*1e6/elapsedUs))
            .arg(latency,network).arg(received*8.0/elapsedUs,0,'f',1).arg(target));
    } else hud->setText("正在采集性能数据…");
    sample={now,0,video.byteCountReceived,decoded,displayed,0};
}

void Viewer::refreshFrame() {
    QImage next;
    {
        QMutexLocker lock(&mutex);
        next.swap(pending);
        shownQueuedUs=pendingQueuedUs;
    }
    if (stopping || remoteLocked || next.isNull()) return;
    const bool changed=shown.size()!=next.size() || !noticePanel->isHidden();
    shown=std::move(next);
    ++refreshed;
    awaitingPaint=true;
    lastFrame.restart();
    recovering=stalled=false;
    if (changed) {
        noticePanel->hide();
        updateStreamTitle();
    }
    if (changed || recoveryDecoded!=-1) {
        recoveryDecoded=-1;
        watchdog.start(fastRecovery?250:3000);
    }
    if (!seenFrame) {
        seenFrame=true;
        if (firstFrame) firstFrame(shown.size());
    }
    const auto dirty=changed?rect():viewport();
    // refreshFrame already runs on the GUI thread and coalesces queued frames.
    // Deliver the current frame before a second round of low-priority updates.
    if (isActiveWindow() && !isMinimized()) repaint(dirty);
    else update(dirty);
}

void Viewer::checkStream() {
    if (stopping || remoteLocked || !connected) return;
    const auto idle=lastFrame.isValid()?lastFrame.elapsed():3000;
    if (idle>=3000 && !recovering && !stalled) {
        releaseInput();
        stalled=true;
        showNotice("正在恢复画面","画面暂时中断，正在重试…");
    }
    // Moonlight already requests IDRs after loss. Only supplement it if RTP
    // keeps arriving while the decoder makes no progress across two samples.
    int nextCheck=idle<3000?3000-int(idle):5000;
    bool request=idle>=3000;
    if (fastRecovery && lastFrame.isValid()) {
        if (idle<250) {
            watchdog.start(250);
            return;
        }
        RTP_VIDEO_STATS video{};
        LiGetRTPVideoStats(&video);
        const int decoded=frames.load(std::memory_order_relaxed);
        const bool baseline=recoveryDecoded!=decoded;
        const bool receiving=video.byteCountReceived!=recoveryBytes;
        recoveryDecoded=decoded;
        recoveryBytes=video.byteCountReceived;
        if (baseline || receiving) {
            nextCheck=250;
            request=!baseline && idle>=500;
        }
    } else if (fastRecovery && recovering) {
        // A desktop switch needs an immediate keyframe, even before new RTP.
        lastFrame.start();
        nextCheck=250;
    }
    if (request && (!lastIdrRequest.isValid() || lastIdrRequest.elapsed()>=1000)) {
        LiRequestIdrFrame();
        lastIdrRequest.start();
    }
    watchdog.start(nextCheck);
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
QRect Viewer::viewport() const {
    auto s=shown.size().scaled(size(),Qt::KeepAspectRatio);
    return QRect(QPoint((width()-s.width())/2,(height()-s.height())/2),s);
}
void Viewer::paintEvent(QPaintEvent *event) {
    const auto paintStarted=LiGetMicroseconds();
    QPainter painter(this);
    if (shown.isNull()) {
        painter.fillRect(event->rect(),QColor("#F3F4FE"));
        return;
    }
    const auto target=viewport();
    if (!target.contains(event->rect())) painter.fillRect(event->rect(),Qt::black);
    if (target.size()*devicePixelRatioF()!=shown.size()) painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(target,shown);
    // Exposes, resizes and overlay updates can repaint the same image repeatedly.
    if (awaitingPaint && event->region().intersects(target)) {
        awaitingPaint=false;
        painted.fetch_add(1,std::memory_order_relaxed);
        drawingUs+=LiGetMicroseconds()-paintStarted;
        if (hudTimer.isActive() && shownQueuedUs && shownQueuedUs>=sample.startUs) {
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

void Viewer::gameMouseUnavailable() {
    releaseInput();
    if (isActiveWindow() && isVisible())
        QToolTip::showText(mapToGlobal(rect().center()),"游戏鼠标不可用，继续使用桌面鼠标",this);
}

void Viewer::setGameMouse(bool enable) {
    if (enable==gameMouse) return;
    const auto window=reinterpret_cast<HWND>(internalWinId());
    if (enable) {
        if (secureDesktop || !inputReady() || !window || GetForegroundWindow()!=window) return;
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
        gameMouse=true;
        setCursor(Qt::BlankCursor);
        QToolTip::showText(mapToGlobal(QPoint(24,48)),"游戏鼠标已开启，按 F7 释放",this,{},1500);
    } else {
        gameMouse=false;
        ClipCursor(nullptr);
        unregisterGameMouse();
        if (window && GetForegroundWindow()==window) SetCursorPos(previousCursor.x(),previousCursor.y());
        unsetCursor();
        QToolTip::hideText();
    }
    if (!stopping) updateStreamTitle();
}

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

void Viewer::releaseInput() {
    setGameMouse(false);
    if (connected) {
        for (int vk:heldKeys) LiSendKeyboardEvent(vk,KEY_ACTION_UP,0);
        for (int b:heldButtons) LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE,b);
    }
    heldKeys.clear();
    heldButtons.clear();
}
void Viewer::focusOutEvent(QFocusEvent*) { releaseInput(); }
void Viewer::key(QKeyEvent *e,bool down) {
    if (e->isAutoRepeat()) return;
    if (e->key()==Qt::Key_F7) {
        if (down) {
            if (gameMouse) releaseInput();
            else setGameMouse(true);
        }
        return;
    }
    if (e->key()==Qt::Key_F8) {
        if (!down) return;
        if (hudTimer.isActive()) {
            hudTimer.stop();
            hud->hide();
        } else {
            sample={};
            updateHud();
            hud->show();
            hudTimer.start();
        }
        return;
    }
    if (e->key()==Qt::Key_F11) {
        if (down) isFullScreen()?showNormal():showFullScreen();
        return;
    }
    if (!inputReady() || !e->nativeVirtualKey()) return;
    int vk=e->nativeVirtualKey();
    if (down) heldKeys.insert(vk);
    else if (!heldKeys.remove(vk)) return;
    auto mods=e->modifiers();
    int mask=(mods.testFlag(Qt::ShiftModifier)?MODIFIER_SHIFT:0)
            |(mods.testFlag(Qt::ControlModifier)?MODIFIER_CTRL:0)
            |(mods.testFlag(Qt::AltModifier)?MODIFIER_ALT:0)
            |(mods.testFlag(Qt::MetaModifier)?MODIFIER_META:0);
    LiSendKeyboardEvent(vk,down?KEY_ACTION_DOWN:KEY_ACTION_UP,mask);
}
void Viewer::keyPressEvent(QKeyEvent *e){key(e,true);}
void Viewer::keyReleaseEvent(QKeyEvent *e){key(e,false);}
void Viewer::mouseMoveEvent(QMouseEvent *e) {
    if (gameMouse || !inputReady()) return;
    auto view=viewport();
    if (view.width()<2 || view.height()<2) return;
    auto p=e->position().toPoint()-view.topLeft();
    LiSendMousePositionEvent(qBound(0,p.x(),view.width()-1),qBound(0,p.y(),view.height()-1),view.width(),view.height());
}
void Viewer::button(QMouseEvent *e,bool down) {
    if (!inputReady()) return;
    int b=e->button()==Qt::LeftButton?BUTTON_LEFT:e->button()==Qt::RightButton?BUTTON_RIGHT:e->button()==Qt::MiddleButton?BUTTON_MIDDLE:0;
    if (!b || (down&&!viewport().contains(e->position().toPoint()))) return;
    mouseMoveEvent(e);
    if (down) heldButtons.insert(b);
    else if (!heldButtons.remove(b)) return;
    LiSendMouseButtonEvent(down?BUTTON_ACTION_PRESS:BUTTON_ACTION_RELEASE,b);
}
void Viewer::mousePressEvent(QMouseEvent *e){button(e,true);}
void Viewer::mouseReleaseEvent(QMouseEvent *e){button(e,false);}
void Viewer::wheelEvent(QWheelEvent *e){if (inputReady()) LiSendHighResScrollEvent(e->angleDelta().y());}

