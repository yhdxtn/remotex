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
#ifdef Q_OS_LINUX
    static const QHash<ushort,ushort> symbols{
        {0xE72B,0x2190},{0xE713,0x2699},{0xE77B,0x263A},{0xE72E,0x26BF},{0xE7F4,0x25A3},
        {0xE81C,0x25F7},{0xE8D7,0x270E},{0xE8AC,0x21AA},{0xE8C8,0x2398},{0xE72C,0x21BB},
        {0xE721,0x2315},{0xE8A5,0x25A6},{0xE8B7,0x21C4}
    };
    character=symbols.value(character,0x2022);
    QFont font("DejaVu Sans");
#else
    QFont font("Segoe MDL2 Assets");
#endif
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
