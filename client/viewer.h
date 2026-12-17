#pragma once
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

class Viewer final : public QWidget {
public:
    explicit Viewer(QWidget *owner);
    ~Viewer() override;
    void begin(QByteArray pin,StreamQuality quality);
    void stop();
    void present(QImage frame);
    void setRemoteLocked(bool locked);
    void setSecureDesktop(bool enabled);
    void showTools(bool enabled);
    std::function<void()> openFiles;
    std::function<void(QString)> finished;
    std::function<void(QString)> progress;
    std::function<void(QSize)> firstFrame;
    std::atomic<int> frames{0}, samples{0}, peak{0}, queued{0}, played{0};
    std::atomic<bool> connected{false};
    QImage currentFrame() const {return shown;}
protected:
    void paintEvent(QPaintEvent *) override;
    void closeEvent(QCloseEvent *) override;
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
    bool inputReady() const;
    void refreshFrame();
    void updateStreamTitle();
    QString notice() const;
    QRect viewport() const;
    QSet<int> heldKeys,heldButtons;
    QImage pending,shown;
    QMutex mutex;
    QTimer refresh;
    QToolButton *files=nullptr;
    QElapsedTimer lastFrame,lastRecovery;
    bool remoteLocked=false, recovering=false, stalled=false, audioAvailable=true;
    bool secureDesktop=false, seenFrame=false;
    std::thread worker;
    std::atomic<bool> stopping{false}, starting{false};
};

