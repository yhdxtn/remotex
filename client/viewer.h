#pragma once
#include <QImage>
#include <QWidget>
#include <QSet>
#include <QTimer>
#include <QMutex>
#include <QElapsedTimer>
#include "gamestream.h"
#include <atomic>
#include <functional>
#include <thread>
class QToolButton;
class QLabel;

class Viewer final : public QWidget {
public:
    explicit Viewer(QWidget *owner);
    ~Viewer() override;
    void begin(QByteArray pin,StreamQuality quality,int downlinkKbps,std::shared_ptr<PendingGameStreamIdentity> identity={},
               int hostWidth=0,int hostHeight=0,int hostHz=0);
    StreamProfile requestedStream() const {return requested;}
    void stop();
    void present(QImage frame,quint64 queuedAtUs=0);
    int presentedFrames() const {return painted.load(std::memory_order_relaxed);}
    void setRemoteLocked(bool locked);
    void setSecureDesktop(bool enabled);
    void showTools(bool enabled);
    void showClipboardNotice(const QString &message);
    std::function<void()> openFiles;
    std::function<void(QString)> finished;
    std::function<void(QString)> progress;
    std::function<void(QSize)> firstFrame;
    std::atomic<int> frames{0}, samples{0}, peak{0}, queued{0}, played{0};
    std::atomic<int> converted{0};
    std::atomic<int> pairingMs{}, infoMs{}, listMs{}, launchMs{}, rtspMs{};
    int refreshed=0;
    quint64 drawingUs=0;
    std::atomic<bool> connected{false};
    QImage currentFrame() const {return shown;}
protected:
#ifdef Q_OS_WIN
    bool nativeEvent(const QByteArray &, void *, qintptr *) override;
#endif
    bool event(QEvent *event) override;
    void paintEvent(QPaintEvent *) override;
    void closeEvent(QCloseEvent *) override;
    void hideEvent(QHideEvent *) override;
    void keyPressEvent(QKeyEvent *) override;
    void keyReleaseEvent(QKeyEvent *) override;
    void focusOutEvent(QFocusEvent *) override;
    void mousePressEvent(QMouseEvent *) override;
    void mouseReleaseEvent(QMouseEvent *) override;
    void mouseMoveEvent(QMouseEvent *) override;
    void wheelEvent(QWheelEvent *) override;
private:
    void key(QKeyEvent *,bool);
    void button(QMouseEvent *,bool);
    void releaseInput();
    void setGameMouse(bool enable);
    void gameMouseUnavailable();
    void syncPointer();
    void releasePointer();
    void moveAbsolute(QPointF position,bool pan=false);
    void toggleActualPixels();
    bool overVideo(QPointF position,const QRect &video) const;
    QRect videoPixels() const;
    bool actualPixels=false;
    QPoint panOrigin;
    QTimer panTimer;
    bool gameMouse=false;
    QPoint previousCursor;
    bool inputReady() const;
    void refreshFrame();
    void samplePerformance();
    void checkStream();
    void resetDesktop();
    void updateStreamTitle();
    void updateHud();
    void showNotice(const QString &title, const QString &details);
    QRectF viewport() const;
    QSet<int> heldKeys,heldButtons;
    QImage pending,shown;
    quint64 pendingQueuedUs=0,shownQueuedUs=0,desktopChangedUs=0;
    bool awaitingPaint=false;
    std::atomic<int> painted{0};
    QMutex mutex;
    StreamProfile requested{};
    int estimatedKbps=0;
    QLabel *clipboardNotice=nullptr;
    QTimer performanceTimer,frameTimer;
    PresentationRate presentation;
    quint64 nextPaintUs=0,repaintUs=0;
    int repaintCount=0;
    QLabel *hud=nullptr;
    struct HudSample {
        quint64 startUs=0,frameTimeUs=0;
        quint32 videoBytes=0;
        int decoded=0,painted=0,timedFrames=0;
    } sample;
    QTimer watchdog;
    int recoveryDecoded=-1;
    quint32 recoveryBytes=0;
    QElapsedTimer lastIdrRequest;
    QToolButton *files=nullptr;
    QWidget *noticePanel=nullptr;
    QLabel *noticeTitle=nullptr,*noticeDetails=nullptr;
    QElapsedTimer lastFrame;
    bool remoteLocked=false, recovering=false, stalled=false, audioAvailable=true;
    bool secureDesktop=false, seenFrame=false;
    std::thread worker;
    std::atomic<bool> stopping{false}, starting{false};
};

