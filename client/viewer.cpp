#include "viewer.h"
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
#include <libswscale/swscale.h>
}

namespace {
// Common C supports a single active stream in a process.
Viewer *active=nullptr;
AVCodecContext *decoder=nullptr;
AVFrame *frame=nullptr;
SwsContext *converter=nullptr;
OpusMSDecoder *audio=nullptr;
SDL_AudioDeviceID output=0;

void clearVideo() {
    avcodec_free_context(&decoder);
    av_frame_free(&frame);
    sws_freeContext(converter);
    converter=nullptr;
}
int initVideo(int format,int,int,int,void*,int) {
    if (format!=VIDEO_FORMAT_H264) return -1;
    auto *codec=avcodec_find_decoder(AV_CODEC_ID_H264);
    decoder=avcodec_alloc_context3(codec);
    frame=av_frame_alloc();
    if (!decoder || !codec || !frame) {clearVideo();return -1;}
    decoder->thread_count=2;
    decoder->thread_type=FF_THREAD_SLICE;
    decoder->flags|=AV_CODEC_FLAG_LOW_DELAY;
    if (avcodec_open2(decoder,codec,nullptr)<0) {clearVideo();return -1;}
    return 0;
}
int decode(PDECODE_UNIT unit) {
    auto *packet=av_packet_alloc();
    if (!packet || av_new_packet(packet,unit->fullLength)<0) {
        av_packet_free(&packet);
        return DR_NEED_IDR;
    }
    int pos=0;
    for (auto *part=unit->bufferList;part;part=part->next) {
        if (part->length<0 || part->length>packet->size-pos) {av_packet_free(&packet);return DR_NEED_IDR;}
        memcpy(packet->data+pos,part->data,part->length);
        pos+=part->length;
    }
    int result=pos==packet->size?avcodec_send_packet(decoder,packet):-1;
    av_packet_free(&packet);
    if (result<0) return DR_NEED_IDR;
    while (avcodec_receive_frame(decoder,frame)==0) {
        const auto w=frame->width,h=frame->height;
        converter=sws_getCachedContext(converter,w,h,AVPixelFormat(frame->format),w,h,
                                       AV_PIX_FMT_BGRA,SWS_BILINEAR,nullptr,nullptr,nullptr);
        QImage image(w,h,QImage::Format_RGB32);
        if (!converter || image.isNull()) return DR_NEED_IDR;
        uint8_t *planes[4]={image.bits()};
        int strides[4]={int(image.bytesPerLine())};
        if (sws_scale(converter,frame->data,frame->linesize,0,h,planes,strides)==h)
            active->present(std::move(image));
    }
    return DR_OK;
}
void clearAudio() {
    if (output) SDL_CloseAudioDevice(output);
    output=0;
    if (audio) opus_multistream_decoder_destroy(audio);
    audio=nullptr;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
}
int initAudio(int,POPUS_MULTISTREAM_CONFIGURATION cfg,void*,int) {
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
        if (bytes<19200 && SDL_QueueAudio(output,pcm.data(),count*4)==0) active->queued+=count;
    }
}
void terminated(int error) {
    QMetaObject::invokeMethod(active,[v=active,error]{
        if(v->finished) v->finished(QString("串流已断开（%1）").arg(error));
    },Qt::QueuedConnection);
}
}

Viewer::Viewer(QWidget *owner):QWidget(owner,Qt::Window) {
    resize(1100,650);
    setWindowTitle("RemoteX · 正在配对");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    connect(&refresh,&QTimer::timeout,this,[this]{
        QMutexLocker lock(&mutex);
        if (pending.isNull()) return;
        shown=std::move(pending);
        update();
    });
    refresh.start(16);
}
Viewer::~Viewer(){stop();}
void Viewer::begin(QByteArray pin) {
    if (active) return;
    active=this;
    show();
    worker=std::thread([this,pin] {
        try {
            auto launch=launchDesktop(pin);
            if (stopping) return;
            SERVER_INFORMATION server{};
            LiInitializeServerInformation(&server);
            server.address="127.0.0.2";
            server.serverInfoAppVersion=launch.version.constData();
            server.serverInfoGfeVersion=launch.gfe.constData();
            server.serverCodecModeSupport=launch.codecs;
            server.rtspSessionUrl=launch.url.constData();
            DECODER_RENDERER_CALLBACKS video{};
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
            int result=LiStartConnection(&server,&launch.stream,&callbacks,&video,&sound,this,0,this,0);
            starting=false;
            if (result) throw std::runtime_error("GameStream "+std::to_string(result));
            connected=true;
            QMetaObject::invokeMethod(this,[this,audible=output!=0]{
                setWindowTitle(audible?"RemoteX · 远程桌面 · F11 全屏":"RemoteX · 远程桌面 · 音频输出不可用");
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
    releaseInput();
    if (starting) LiInterruptConnection();
    if (worker.joinable()) worker.join();
    if (connected.exchange(false)) LiStopConnection();
    if (active==this) active=nullptr;
    hide();
}
void Viewer::present(QImage image) {
    QMutexLocker lock(&mutex);
    pending=std::move(image);
    ++frames;
}
QRect Viewer::viewport() const {
    auto s=shown.size().scaled(size(),Qt::KeepAspectRatio);
    return QRect(QPoint((width()-s.width())/2,(height()-s.height())/2),s);
}
void Viewer::paintEvent(QPaintEvent*) {
    QPainter painter(this);
    painter.fillRect(rect(),Qt::black);
    if (shown.isNull()) {
        painter.setPen(Qt::white);
        painter.drawText(rect(),Qt::AlignCenter,"正在建立加密桌面连接…");
    } else painter.drawImage(viewport(),shown);
}
void Viewer::closeEvent(QCloseEvent *event) {
    event->accept();
    if (finished) finished("已结束远程桌面");
}
void Viewer::releaseInput() {
    if (!connected) return;
    for (int vk:heldKeys) LiSendKeyboardEvent(vk,KEY_ACTION_UP,0);
    for (int b:heldButtons) LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE,b);
    heldKeys.clear();
    heldButtons.clear();
}
void Viewer::focusOutEvent(QFocusEvent*) { releaseInput(); }
void Viewer::key(QKeyEvent *e,bool down) {
    if (e->isAutoRepeat()) return;
    if (e->key()==Qt::Key_F11) {
        if (down) isFullScreen()?showNormal():showFullScreen();
        return;
    }
    if (!connected || !e->nativeVirtualKey()) return;
    int vk=e->nativeVirtualKey();
    if (down) heldKeys.insert(vk); else heldKeys.remove(vk);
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
    if (!connected || shown.isNull()) return;
    auto view=viewport();
    if (view.width()<2 || view.height()<2) return;
    auto p=e->position().toPoint()-view.topLeft();
    LiSendMousePositionEvent(qBound(0,p.x(),view.width()-1),qBound(0,p.y(),view.height()-1),view.width(),view.height());
}
void Viewer::button(QMouseEvent *e,bool down) {
    if (!connected || shown.isNull()) return;
    int b=e->button()==Qt::LeftButton?BUTTON_LEFT:e->button()==Qt::RightButton?BUTTON_RIGHT:e->button()==Qt::MiddleButton?BUTTON_MIDDLE:0;
    if (!b || (down&&!viewport().contains(e->position().toPoint()))) return;
    mouseMoveEvent(e);
    if (down) heldButtons.insert(b); else heldButtons.remove(b);
    LiSendMouseButtonEvent(down?BUTTON_ACTION_PRESS:BUTTON_ACTION_RELEASE,b);
}
void Viewer::mousePressEvent(QMouseEvent *e){button(e,true);}
void Viewer::mouseReleaseEvent(QMouseEvent *e){button(e,false);}
void Viewer::wheelEvent(QWheelEvent *e){if (connected) LiSendHighResScrollEvent(e->angleDelta().y());}

