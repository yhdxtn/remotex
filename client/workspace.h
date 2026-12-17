#pragma once
#include <QApplication>
#include <QPainter>
#include <QPushButton>
#include <QLabel>
#include <QVBoxLayout>
#include <QFontDatabase>

namespace ui {
inline QString style() {
    return QStringLiteral(R"(
    QWidget {font-family:'Microsoft YaHei UI';font-size:14px;color:#192b46;}
    QWidget#workspace, QWidget#list, QStackedWidget, QTableWidget {background:white;}
    QWidget#rail {background:#f1f5fc;border-right:1px solid #e4eaf5;}
    QWidget#list {border-right:1px solid #e4eaf5;}
    QWidget#summary {background:#f0f6ff;border:1px solid #e0ebfc;border-radius:14px;}
    QWidget#incoming {background:#fff7e9;border-bottom:1px solid #f0dfbf;}
    QWidget#connectionPanel {background:#edf4ff;border-bottom:1px solid #cddffb;}
    QLabel {background:transparent;border:none;}
    QLabel#brand {font-family:'Segoe UI';font-size:23px;font-weight:700;color:#1757c6;}
    QLabel#heading {font-size:21px;font-weight:700;}
    QLabel#section {font-weight:600;font-size:15px;}
    QLabel#hint {font-size:13px;color:#61728b;}
    QLabel#number {font-family:'Segoe UI';color:#134bb0;font-size:32px;font-weight:600;}
    QLabel#good {color:#06734f;background:#e0f7ec;border-radius:10px;padding:4px 10px;font-size:12px;}
    QLabel#status {padding:8px 18px;border-top:1px solid #e6edf7;font-size:13px;color:#405a7d;}
    QLineEdit {background:white;border:1px solid #d4dfef;border-radius:8px;padding:8px 11px;selection-background-color:#1965e8;}
    QLineEdit:focus {border:1px solid #1e6af6;}
    QPushButton {background:#fff;color:#23446e;border:1px solid #d9e3f1;border-radius:8px;padding:9px 13px;}
    QPushButton:hover {color:#1758cc;background:#edf4ff;border-color:#a5c6fb;}
    QPushButton:pressed {background:#dae9ff;}
    QPushButton#primary {color:white;font-weight:600;background:#1763e4;border:1px solid #1763e4;}
    QPushButton#primary:hover {background:#094fc8;}
    QPushButton#primary:pressed {background:#1144ac;}
    QPushButton#danger {color:white;font-weight:600;background:#bf382c;border:none;}
    QPushButton#plain,QPushButton#nav {background:transparent;border:none;text-align:left;padding:11px 12px;}
    QPushButton#plain {color:#145ecb;text-align:center;padding:7px;}
    QPushButton#nav:hover,QPushButton#plain:hover {background:#e7eefb;}
    QPushButton#nav:checked {background:#dae9ff;color:#1057cf;font-weight:600;}
    QPushButton:disabled,QPushButton#primary:disabled {background:#eff3fa;color:#8495ad;border-color:#eff3fa;}
    QTableWidget {border:none;outline:0;selection-background-color:#e6f0ff;selection-color:#124ba6;}
    QTableWidget::item:selected {background:#e6f0ff;color:#124ba6;}
    QTableWidget::item {padding:5px;border:none;}
    QTableWidget::item:hover {background:#f2f7ff;}
    QHeaderView::section {background:#f2f6fd;padding:6px;border:none;font-size:12px;color:#506481;}
    QToolTip {background:#183153;color:white;padding:6px;}
    )");
}

inline QIcon glyph(ushort character, const QColor &color=QColor("#2864bf"), int size=20) {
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
