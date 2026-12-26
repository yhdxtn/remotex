#include "workspace.h"
#include <QButtonGroup>
#include <QEvent>
#include <QPainterPath>
#include <QPointer>
#include <QScrollBar>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif
#include <QPixmapCache>
#include <QStyle>

namespace ui {
QString style() {
    auto css=QStringLiteral(R"(
    QWidget {font-family:'Microsoft YaHei UI'; font-size:14px; color:#233353;}
    QWidget#workspace, QWidget#rail {background:#F3F4FE;}
    QWidget#list, QWidget#details, QWidget#loginCard {background:#fff; border:1px solid #E2E4F3; border-bottom:3px solid #E2E4F3; border-radius:20px;}
    QWidget#incoming {background:#FFF3D9; border-bottom:1px solid #FFDBAC;}
    QWidget#connectionPanel {background:#E9E7FF; border-radius:14px;}
    QWidget#connectionPanel QProgressBar {background:#D3CEFD; border:none; border-radius:3px;}
    QWidget#connectionPanel QProgressBar::chunk {background:#6553DC; border-radius:3px; width:26px;}
    QLabel {background:transparent; border:none;}
    QLabel#brand {font-family:'Segoe UI'; font-size:24px; font-weight:800; color:#393071;}
    QLabel#heading {font-size:22px; font-weight:700; color:#252746;}
    QLabel#section {font-weight:600; font-size:15px;}
    QLabel#hint, QLabel#status {font-size:13px; color:#687392;}
    QLabel#number {font-family:'Segoe UI'; color:#4535B1; font-size:32px; font-weight:700;}
    QLabel#ready {font-size:13px; color:#087963;}
    QLabel#count {font-size:12px; font-weight:600; color:#087963; background:#E0F8F0; border-radius:11px; padding:4px 10px;}
    QLineEdit {background:#F8F9FE; border:1px solid #DFE2F0; border-radius:11px; padding:9px 12px; selection-background-color:#6553DC;}
    QLineEdit:hover {border-color:#BBB5F5;}
    QLineEdit:focus {background:white; border-color:#7566EB;}
    QCheckBox {spacing:8px; color:#505C7B; font-size:13px;}
    QPushButton {background:#fff; color:#424E72; border:1px solid #DEE0F0; border-bottom-width:2px; border-radius:11px; padding:8px 12px;}
    QPushButton:hover {color:#5040BD; background:#F5F3FF; border-color:#C6BDFB;}
    QPushButton:focus {border-color:#8875EC;}
    QPushButton:pressed {background:#E6E2FF;}
    QPushButton#primary {color:white; font-weight:600; background:#6255DF; border:1px solid #6255DF; border-bottom:3px solid #4A3DBC; border-radius:12px;}
    QPushButton#primary:hover {background:#7564F1; border-color:#6255DF;}
    QPushButton#primary:pressed {background:#5143C6; border-color:#5143C6; padding-top:10px; padding-bottom:6px;}
    QPushButton#danger {color:white; font-weight:600; background:#C83852; border:none;}
    QPushButton#danger:hover {background:#B22641;}
    QPushButton#plain, QPushButton#nav {background:transparent; border:none; text-align:left; padding:11px 12px;}
    QPushButton#nav {color:#515D7C;}
    QPushButton#plain {color:#5447C4; text-align:center; padding:7px; font-size:13px;}
    QPushButton#nav:hover, QPushButton#plain:hover, QPushButton#nav:focus, QPushButton#plain:focus {background:#EAE8FF;}
    QPushButton#nav:checked {background:#E2DEFF; color:#4734BC; font-weight:600;}
    QPushButton#quality {font-size:13px; font-weight:600; padding:6px 9px; border-radius:10px;}
    QPushButton#quality:checked {background:#EEEAFE; color:#493BB8; border-color:#B8B0F7;}
    QPushButton#quality:checked:disabled {background:#F0EFF9; color:#64618B; border-color:#DEDBF0;}
    QPushButton:disabled, QPushButton#primary:disabled {background:#F1F2F9; color:#8F97B1; border-color:#EAEBF5;}
    QPushButton#quality[glide="true"], QPushButton#quality[glide="true"]:checked,
    QPushButton#quality[glide="true"]:checked:disabled {background:transparent; border:1px solid transparent; padding:7px 5px;}
    QPushButton#quality[glide="true"]:checked {color:#493BB8;}
    QPushButton#quality[glide="true"]:focus {border-color:#A395EF;}
    QPushButton#nav[glide="true"]:checked {background:transparent;}
    QTableWidget {background:white; border:none; outline:0; selection-background-color:#EEEAFE; selection-color:#493BB8;}
    QTableWidget::item:selected {background:#EEEAFE; color:#493BB8;}
    QTableWidget::item {padding:5px; border:none;}
    QTableWidget::item:hover {background:#F6F6FD;}
    QHeaderView::section {background:#F6F6FD; padding:8px; border:none; font-size:12px; color:#586488;}
    QScrollBar:vertical {width:9px; background:transparent;}
    QScrollBar::handle:vertical {background:#D9DBEF; border-radius:4px; min-height:30px;}
    QScrollBar::handle:vertical:hover {background:#B7B2DD;}
    QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical {height:0;}
    QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical {background:transparent;}
    QToolTip {background:#28274C; color:white; padding:6px;}
    )");
#ifdef Q_OS_LINUX
    css.replace("Microsoft YaHei UI","Noto Sans CJK SC").replace("Segoe UI","DejaVu Sans");
#endif
    return css;
}

bool motionEnabled(const QWidget *widget) {
#ifdef Q_OS_WIN
    BOOL animate=TRUE;
    if (SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION,0,&animate,0)) return animate;
#endif
    return widget->style()->styleHint(QStyle::SH_Widget_Animation_Duration,nullptr,widget)>0;
}

namespace {
// Retarget from the last painted value, including a release halfway through a press.
void glide(QVariantAnimation &motion, const QVariant &from, const QVariant &to, int duration) {
    motion.stop();
    motion.setDuration(duration);
    motion.setStartValue(from);
    motion.setEndValue(to);
    motion.start();
}

// A single highlight moves underneath the native buttons. Hit tests, focus,
// shortcuts and the checked state always belong to the actual controls.
class SelectionTrack final : public QWidget {
public:
    explicit SelectionTrack(QButtonGroup *buttons)
        : QWidget(buttons->checkedButton()->parentWidget()), group(buttons),
          quality(buttons->checkedButton()->objectName()=="quality") {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        lower();
        for (auto *button:buttons->buttons()) {
            button->setProperty("glide",true);
            if (button->testAttribute(Qt::WA_WState_Polished)) {
                button->style()->unpolish(button);
                button->style()->polish(button);
            }
            button->installEventFilter(this);
        }
        slide.setEasingCurve(QEasingCurve::OutCubic);
        connect(&slide,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            highlight=value.toRectF();
            update();
        });
        connect(buttons,&QButtonGroup::buttonToggled,this,[this](QAbstractButton *,bool checked){
            if (checked) sync(true);
        });
    }
protected:
    bool eventFilter(QObject *,QEvent *event) override {
        switch(event->type()) {
        case QEvent::Show:
        case QEvent::Move:
        case QEvent::Resize:
        case QEvent::EnabledChange:
            sync(false);
            break;
        case QEvent::Hide:
            slide.stop();
            break;
        default: break;
        }
        return false;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        if (quality) {
            p.setBrush(QColor("#EFEEFA"));
            p.drawRoundedRect(rect(),11,11);
            p.setBrush(QColor(67,51,168,22));
            p.drawRoundedRect(highlight.translated(0,1),9,9);
            p.setPen(QPen(QColor("#D9D3FA"),1));
            p.setBrush(Qt::white);
        } else {
            p.setBrush(QColor("#E2DEFF"));
        }
        p.drawRoundedRect(highlight,10,10);
    }
private:
    void sync(bool animate) {
        if (!group || !group->checkedButton()) return;
        QRect bounds;
        for (auto *button:group->buttons()) bounds|=button->geometry();
        setGeometry(bounds);
        QRectF target=group->checkedButton()->geometry().translated(-bounds.topLeft());
        if (quality) target.adjust(2,2,-2,-2);
        if (animate && !highlight.isEmpty() && isVisible() && motionEnabled(this)) {
            glide(slide,highlight,target,195);
        } else {
            slide.stop();
            highlight=target;
            update();
        }
    }
    QPointer<QButtonGroup> group;
    const bool quality;
    QVariantAnimation slide;
    QRectF highlight;
};

// Local tint only. Avoid grabbing or applying graphics effects to a whole page.
class ButtonFeedback final : public QWidget {
public:
    explicit ButtonFeedback(QPushButton *button) : QWidget(button) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
        button->installEventFilter(this);
        fade.setEasingCurve(QEasingCurve::OutCubic);
        connect(&fade,&QVariantAnimation::valueChanged,this,[this](const QVariant &value){
            alpha=value.toInt();
            update();
        });
        connect(&fade,&QVariantAnimation::finished,this,[this]{if (!alpha) hide();});
        connect(button,&QPushButton::pressed,this,[this]{tint(27);});
        connect(button,&QPushButton::released,this,[this]{tint(parentWidget()->underMouse()?9:0);});
    }
protected:
    bool eventFilter(QObject *,QEvent *event) override {
        switch(event->type()) {
        case QEvent::Enter: tint(9); break;
        case QEvent::Leave: tint(0); break;
        case QEvent::Resize: setGeometry(parentWidget()->rect()); break;
        case QEvent::EnabledChange:
        case QEvent::Hide:
            fade.stop();
            alpha=0;
            hide();
            break;
        default: break;
        }
        return false;
    }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor(63,47,164,alpha));
        p.drawRoundedRect(rect(),11,11);
    }
private:
    void tint(int target) {
        if (!isEnabled() || !parentWidget()->isVisible() || !motionEnabled(this)) {
            fade.stop();
            alpha=0;
            hide();
            return;
        }
        if (target && isHidden()) show();
        glide(fade,alpha,target,target>alpha?75:145);
    }
    QVariantAnimation fade;
    int alpha=0;
};
}

void installMotion(QWidget *workspace) {
    for (auto *group:workspace->findChildren<QButtonGroup*>()) {
        auto *checked=group->checkedButton();
        if (checked && (checked->objectName()=="nav" || checked->objectName()=="quality"))
            new SelectionTrack(group);
    }
    for (auto *button:workspace->findChildren<QPushButton*>()) new ButtonFeedback(button);
}

QPixmap mascot(int logicalHeight) {
    const auto key=QStringLiteral("remotex/panda/%1").arg(logicalHeight);
    QPixmap pix;
    if (!QPixmapCache::find(key,&pix)) {
        const QPixmap source(":/assets/panda.png");
        pix=source.scaledToHeight(2*logicalHeight,Qt::SmoothTransformation);
        pix.setDevicePixelRatio(2);
        QPixmapCache::insert(key,pix);
    }
    return pix;
}

// Draw the same tiny terminal on the app badge and in the device list.
static void terminal(QPainter &p, QPoint origin, QColor shell, bool awake) {
    p.save();
    p.translate(origin);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(shell,3,Qt::SolidLine,Qt::RoundCap));
    p.drawLine(20,29,20,34);
    p.drawLine(13,35,27,35);
    p.setPen(Qt::NoPen);
    p.setBrush(shell);
    p.drawRoundedRect(QRectF(1,3,38,28),7,7);
    p.setBrush(QColor("#FFFEFC"));
    p.drawRoundedRect(QRectF(4,6,32,21),4,4);
    p.setPen(QPen(QColor("#393663"),2.5,Qt::SolidLine,Qt::RoundCap));
    for(int x:{13,27}) {
        if (awake) p.drawLine(x,14,x,16);
        else p.drawLine(x-1,16,x+1,16);
    }
    if (awake) {
        p.setPen(QPen(QColor("#393663"),1.8,Qt::SolidLine,Qt::RoundCap));
        p.drawArc(QRectF(17,15,6,5),200*16,140*16);
        p.setPen(Qt::NoPen);
        p.setBrush(QColor("#FFBBA8"));
        for (int x:{11,29}) p.drawEllipse(QPointF(x,20),2.6,1.5);
    }
    p.restore();
}

QIcon logo() {
    QPixmap pix(80,80);
    pix.fill(Qt::transparent);
    pix.setDevicePixelRatio(2);
    QPainter painter(&pix);
    terminal(painter,{},QColor("#6255DF"),true);
    return QIcon(pix);
}

Landscape::Landscape(Layout layout) : placement(layout) {
    setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
    motion.setDuration(315);
    motion.setStartValue(0.0);
    motion.setKeyValueAt(0.16,4.8);
    motion.setKeyValueAt(0.31,6.8);
    motion.setKeyValueAt(0.42,7.0);
    motion.setKeyValueAt(0.54,6.0);
    motion.setKeyValueAt(0.76,0.0);
    motion.setKeyValueAt(0.84,-0.7);
    motion.setEndValue(0.0);
    connect(&motion,&QVariantAnimation::valueChanged,this,[this]{
        update(mascotRect().adjusted(-5,-12,5,8));
    });
}

void Landscape::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    greet();
}

void Landscape::hideEvent(QHideEvent *event) {
    motion.stop();
    motion.setCurrentTime(motion.duration());
    QWidget::hideEvent(event);
}

void Landscape::greet() {
    if (!isVisible() || !motionEnabled(this)) return;
    const auto lift=motion.currentValue();
    motion.stop();
    motion.setStartValue(lift);
    motion.start();
}

QRect Landscape::mascotRect() const {
    const bool centered=placement==Center;
    const int size=centered?146:(width()<350?89:108);
    const int imageWidth=qRound(mascot(size).deviceIndependentSize().width());
    const int x=centered?(width()-imageWidth)/2:width()-imageWidth-10;
    return {x,height()-size-7,imageWidth,size};
}

void Landscape::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QPainterPath path;
    path.addRoundedRect(rect(),17,17);
    p.setClipPath(path);
    const bool centered=placement==Center;
    const int w=width(), h=height();
    QLinearGradient sky(0,0,w,h);
    sky.setColorAt(0,centered?QColor("#DCEBFF"):QColor("#F3F1FF"));
    sky.setColorAt(1,QColor("#E3DEFF"));
    p.fillRect(rect(),sky);
    p.setPen(Qt::NoPen);
    p.setBrush(QColor(255,255,255,200));
    auto cloud=[&p](QPoint center) {
        p.drawRoundedRect(QRect(center.x()-27,center.y(),54,13),7,7);
        p.drawEllipse(center-QPoint(5,0),13,13);
        p.drawEllipse(center+QPoint(10,2),9,9);
    };
    if(centered) cloud({w/7,h/3});
    cloud({w-39,h/5});
    p.setBrush(QColor("#CDC6FA"));
    p.drawEllipse(QRect(w*2/5,h*3/4,w,h));
    p.setBrush(QColor("#BBECDC"));
    p.drawEllipse(QRect(centered?-w/3:0,centered?h*4/5:h-11,w,h));
    const auto bounds=mascotRect();
    const auto lift=motion.currentValue().toReal();
    const auto panda=mascot(bounds.height());
    p.setBrush(QColor(73,49,149,34-qRound(lift)));
    p.drawEllipse(QRectF(bounds.left()+5+lift,h-13,bounds.width()-15-2*lift,11));
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.translate(bounds.center().x(),bounds.bottom()-lift);
    p.rotate(-0.25*lift);
    p.drawPixmap(bounds.topLeft()-QPoint(bounds.center().x(),bounds.bottom()),panda);
}

DeviceDelegate::DeviceDelegate(QAbstractItemView *view) : QStyledItemDelegate(view) {
    slide.setEasingCurve(QEasingCurve::OutCubic);
    connect(&slide,&QVariantAnimation::valueChanged,this,[this,view](const QVariant &value){
        const auto previous=highlight;
        highlight=value.toRectF();
        view->viewport()->update(previous.united(highlight).toAlignedRect());
    });
    auto reset=[this,view]{
        if (slide.state()==QAbstractAnimation::Running) {
            slide.stop();
            view->viewport()->update();
        }
    };
    connect(view->verticalScrollBar(),&QScrollBar::valueChanged,this,reset);
    connect(view->horizontalScrollBar(),&QScrollBar::valueChanged,this,reset);
    connect(view->model(),&QAbstractItemModel::modelReset,this,reset);
    connect(view->selectionModel(),&QItemSelectionModel::currentChanged,this,
            [this,view,reset](const QModelIndex &now,const QModelIndex &prior){
        if (!prior.isValid() || !now.isValid() || view->signalsBlocked() || !view->isVisible() || !motionEnabled(view)) {
            reset();
            return;
        }
        const QRectF start=slide.state()==QAbstractAnimation::Running?highlight:view->visualRect(prior);
        const QRectF target=view->visualRect(now);
        const auto viewport=view->viewport()->rect();
        if (!start.intersects(viewport) || !target.intersects(viewport) ||
            qAbs(start.top()-target.top())>3*target.height()) {
            reset();
            return;
        }
        glide(slide,start,target,170);
    });
}

void DeviceDelegate::paint(QPainter *p, const QStyleOptionViewItem &option, const QModelIndex &index) const {
    p->save();
    p->setRenderHint(QPainter::Antialiasing);
    const bool online=index.data(Online).toBool();
    const bool local=index.data(Local).toBool();
    const bool selected=option.state.testFlag(QStyle::State_Selected);
    p->fillRect(option.rect,Qt::white);
    const auto row=option.rect.adjusted(1,3,-4,-3);
    p->setPen(Qt::NoPen);
    if (!selected && option.state.testFlag(QStyle::State_MouseOver)) {
        p->setBrush(QColor("#F6F7FD"));
        p->drawRoundedRect(row,13,13);
    }
    const bool moving=slide.state()==QAbstractAnimation::Running;
    if (moving?highlight.intersects(option.rect):selected) {
        // A moving pill can straddle two rows. Only paint the current row's slice.
        p->setClipRect(option.rect,Qt::IntersectClip);
        p->setBrush(QColor("#EEEBFF"));
        p->setPen(QPen(QColor("#D7D1FE"),1));
        p->drawRoundedRect(moving?highlight.adjusted(1,3,-4,-3):QRectF(row),13,13);
    }
    const QColor shell=online?QColor(local?"#1BAC99":"#7666E9"):QColor("#AEB5CA");
    const int mid=row.center().y();
    terminal(*p,{row.left()+12,mid-19},shell,online);
    auto font=option.font;
    font.setBold(true);
    font.setPixelSize(14);
    p->setFont(font);
    p->setPen(QColor(selected?"#4333A8":"#293450"));
    const QRect title(row.left()+64,mid-21,qMax(0,row.width()-131),22);
    p->drawText(title,Qt::AlignVCenter,p->fontMetrics().elidedText(index.data().toString(),Qt::ElideRight,title.width()));
    font.setBold(false);
    font.setPixelSize(12);
    p->setFont(font);
    p->setPen(QColor("#697596"));
    const QString subtitle=(local?QStringLiteral("本机  ·  "):QString())+formatted(index.data(Code).toString());
    p->drawText(title.translated(0,21),Qt::AlignVCenter,subtitle);
    p->setPen(Qt::NoPen);
    p->setBrush(QColor(online?"#23B495":"#BBC0D1"));
    p->drawEllipse(QPoint(row.right()-47,mid+1),4,4);
    p->setPen(QColor(online?"#097966":"#757F9B"));
    p->drawText(QRect(row.right()-37,mid-10,34,20),Qt::AlignVCenter,online?"在线":"离线");
    p->restore();
}
}
