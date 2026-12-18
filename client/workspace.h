#pragma once
#include <QAbstractItemView>
#include <QApplication>
#include <QPainter>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QStyledItemDelegate>
#include <QVariantAnimation>

namespace ui {
QString style();
QPixmap mascot(int logicalHeight);
QIcon logo();
bool motionEnabled(const QWidget *widget);
void installMotion(QWidget *workspace);

class Landscape final : public QWidget {
public:
    enum Layout { Center, Right };
    explicit Landscape(Layout layout);
    void greet();
protected:
    void paintEvent(QPaintEvent *) override;
    void showEvent(QShowEvent *) override;
    void hideEvent(QHideEvent *) override;
private:
    QRect mascotRect() const;
    Layout placement;
    QVariantAnimation motion;
};

enum DeviceRole { Id = Qt::UserRole, Code, Online, Local };
class DeviceDelegate final : public QStyledItemDelegate {
public:
    explicit DeviceDelegate(QAbstractItemView *view);
    void paint(QPainter *, const QStyleOptionViewItem &, const QModelIndex &) const override;
private:
    QVariantAnimation slide;
    QRectF highlight;
};

inline QIcon glyph(ushort character, const QColor &color=QColor("#6255DF"), int size=20) {
    QPixmap pix(size*2,size*2);
    pix.fill(Qt::transparent);
    QPainter painter(&pix);
    painter.setRenderHint(QPainter::TextAntialiasing);
    QFont font("Segoe MDL2 Assets");
    font.setPixelSize(size*2-4);
    painter.setFont(font);
    painter.setPen(color);
    painter.drawText(pix.rect(),Qt::AlignCenter,QString(QChar(character)));
    painter.end();
    pix.setDevicePixelRatio(2);
    return QIcon(pix);
}

inline QLabel *label(QString text, const char *name="hint") {
    auto *item=new QLabel;
    item->setObjectName(name);
    item->setTextFormat(Qt::PlainText);
    item->setText(text);
    return item;
}

inline QString formatted(QString code) {
    if(code.size()!=9)return code;
    return code.left(3)+" "+code.mid(3,3)+" "+code.right(3);
}

inline QVBoxLayout *column(QWidget *parent, int horizontal, int vertical) {
    auto *layout=new QVBoxLayout(parent);
    layout->setContentsMargins(horizontal,vertical,horizontal,vertical);
    layout->setSpacing(13);
    return layout;
}
}
