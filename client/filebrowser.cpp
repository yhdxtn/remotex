#include "sessiontools.h"
#include "workspace.h"
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QListWidget>
#include <QProgressBar>
#include <QPushButton>
#include <QSplitter>
#include <QSignalBlocker>
#include <QLineEdit>
#include <QStyle>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <deque>
#include <utility>

namespace {
QString child(const QString &parent,const QString &name) {return parent.isEmpty()?name:parent+'/'+name;}
QString up(const QString &path) {const auto slash=path.lastIndexOf('/');return slash<0?QString():path.left(slash);}

QString amount(qint64 bytes) {
    if (bytes<1024) return QString("%1 B").arg(bytes);
    if (bytes<1024*1024) return QString("%1 KiB").arg(bytes/1024.0,0,'f',1);
    if (bytes<1024LL*1024*1024) return QString("%1 MiB").arg(bytes/(1024.0*1024),0,'f',1);
    return QString("%1 GiB").arg(bytes/(1024.0*1024*1024),0,'f',1);
}

QPushButton *button(QBoxLayout *layout,const QString &label,const char *name="") {
    auto *control=new QPushButton(label);
    control->setObjectName(name);
    control->setCursor(Qt::PointingHandCursor);
    control->setAutoDefault(false);
    layout->addWidget(control);
    return control;
}

// Draw once per dialog. Looking up a Windows shell icon for every entry stalls large listings.
QIcon entryIcon(bool directory) {
    QPixmap image(40,40);
    image.fill(Qt::transparent);
    image.setDevicePixelRatio(2);
    QPainter painter(&image);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setPen(Qt::NoPen);
    if (directory) {
        painter.setBrush(QColor("#ED9347"));
        painter.drawRoundedRect(QRectF(1,3,8,6),2,2);
        painter.drawRoundedRect(QRectF(1,5,18,12),2.5,2.5);
        painter.setBrush(QColor("#FFF6DB"));
        painter.drawRoundedRect(QRectF(3,6.5,14,8),1.5,1.5);
        painter.setBrush(QColor("#FFBC68"));
        painter.drawRoundedRect(QRectF(1,8,18,9),2.5,2.5);
    } else {
        painter.setBrush(QColor("#DFDEFF"));
        painter.drawRoundedRect(QRectF(3,1,14,18),3,3);
        painter.setBrush(QColor("#938AE9"));
        painter.drawRoundedRect(QRectF(6,7,8,1.8),0.9,0.9);
        painter.drawRoundedRect(QRectF(6,11,5,1.8),0.9,0.9);
    }
    return QIcon(image);
}

class FileBrowser final : public QDialog {
public:
    FileBrowser(QWidget *parent,SessionTools *endpoint,const QString &localRoot):QDialog(parent),tools(endpoint) {
        setWindowTitle("RemoteX · 文件传输");
        setWindowIcon(ui::logo());
        resize(1080,690);
        setMinimumSize(790,470);
        setStyleSheet(ui::style()+QStringLiteral(R"(
            QDialog {background:#F5F6FD;}
            QWidget#sheet {background:white; border:1px solid #E2E4F3; border-bottom-width:3px; border-radius:18px;}
            QLabel#computer {font-size:18px; font-weight:700;}
            QLabel#selection {font-size:12px; color:#687392;}
            QLineEdit#path {font-size:13px; padding:6px 10px; color:#424E72; background:#F5F6FD; border-color:#F0F1FA;}
            QPushButton#navigation {padding:6px 9px; border:none; border-radius:9px; font-size:13px;}
            QPushButton#navigation:hover, QPushButton#navigation:focus {background:#EFECFF; color:#5040BD;}
            QPushButton#navigation:disabled {background:transparent;}
            QPushButton#primary {padding:7px 13px;}
            QPushButton#primary:pressed {padding-top:9px; padding-bottom:5px;}
            QPushButton#primary:disabled {background:#EDEBFF; border-color:#E2DEFF; color:#746BA5;}
            QPushButton#primary[receive="true"] {background:#117F70; border-color:#117F70; border-bottom-color:#0D665B;}
            QPushButton#primary[receive="true"]:hover {background:#11917F;}
            QPushButton#primary[receive="true"]:pressed {background:#0D665B;}
            QPushButton#primary[receive="true"]:disabled {background:#E0F8F0; border-color:#C8EDE3; color:#487D73;}
            QTreeWidget,QListWidget {background:white; border:none; outline:0; font-size:13px;}
            QTreeWidget::item {padding:5px 4px; border:none;}
            QTreeWidget::item:hover {background:#F6F6FD;}
            QTreeWidget::item:selected {background:#EDEBFF; color:#493BB8;}
            QTreeWidget#remoteFiles::item:selected {background:#DCF8EF; color:#0E6053;}
            QHeaderView::section {padding:7px 4px; background:white; border-bottom:1px solid #E7E9F4;}
            QSplitter::handle {background:transparent;}
            QProgressBar {border:none; border-radius:4px; background:#EDEBFF;}
            QProgressBar::chunk {background:#6255DF; border-radius:4px;}
            QProgressBar[receive="true"]::chunk {background:#23B495;}
            QListWidget::item {padding:4px 0px; color:#556182;}
            QListWidget::item:selected {background:#EFECFF; color:#493BB8;}
        )"));
        auto *layout=ui::column(this,16,14);
        layout->setSpacing(12);
        auto *panes=new QSplitter(Qt::Horizontal);
        panes->addWidget(makePane(local,false));
        panes->addWidget(makePane(remote,true));
        panes->setChildrenCollapsible(false);
        panes->setHandleWidth(12);
        panes->setSizes({500,500});
        layout->addWidget(panes,1);

        auto *summary=new QWidget;
        summary->setObjectName("sheet");
        auto *activity=ui::column(summary,16,12);
        activity->setSpacing(7);
        auto *actions=new QHBoxLayout;
        actions->setSpacing(12);
        auto *mascot=new QLabel;
        mascot->setPixmap(ui::mascot(44));
        actions->addWidget(mascot);
        actions->addWidget(ui::label("传输记录","section"));
        status=ui::label("选中文件或文件夹，发送到另一侧的当前目录。");
        status->setWordWrap(true);
        actions->addWidget(status,1);
        cancel=button(actions,"取消传输");
        activity->addLayout(actions);
        progress=new QProgressBar;
        progress->setRange(0,100);
        progress->setValue(0);
        progress->setFixedHeight(8);
        progress->setTextVisible(false);
        progress->hide();
        progress->setAccessibleName("文件传输进度");
        activity->addWidget(progress);
        log=new QListWidget;
        log->setAccessibleName("传输记录");
        log->setUniformItemSizes(true);
        log->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        log->setFixedHeight(60);
        log->hide();
        activity->addWidget(log);
        layout->addWidget(summary);
        connect(upload,&QPushButton::clicked,this,[this]{transfer(true);});
        connect(download,&QPushButton::clicked,this,[this]{transfer(false);});
        connect(cancel,&QPushButton::clicked,this,[this]{stop("已取消传输");});
        filesystem.setRoot(localRoot);
        browse(local,false,{});
        browse(remote,true,{});
    }
protected:
    void done(int result) override {
        working=false;
        ++operation;
        if (tools) tools->cancelRequest();
        QDialog::done(result);
    }
private:
    struct Pane {
        QWidget *panel=nullptr;
        QTreeWidget *list=nullptr;
        QLineEdit *path=nullptr;
        QLabel *selection=nullptr;
        QPushButton *more=nullptr,*up=nullptr,*home=nullptr;
        QString folder,root;
        bool loading=false;
        int next=-1;
    } local,remote;
    struct Item {
        QString from,into,name;
        bool directory;
    } current;

    QPointer<SessionTools> tools;
    FileShare filesystem;
    const QIcon folderIcon=entryIcon(true),documentIcon=entryIcon(false);
    QProgressBar *progress;
    QLabel *status;
    QListWidget *log;
    QPushButton *upload,*download,*cancel;
    bool working=false,sending=false;
    qint64 total=0,offset=0,lastUpdate=0;
    int completed=0;
    int operation=0;
    QElapsedTimer timer;
    std::deque<Item> queue;

    QWidget *makePane(Pane &pane,bool other) {
        pane.panel=new QWidget;
        pane.panel->setObjectName("sheet");
        auto *layout=ui::column(pane.panel,14,12);
        layout->setSpacing(6);
        auto *header=new QHBoxLayout;
        header->setSpacing(9);
        auto *badge=new QLabel;
        badge->setPixmap(ui::logo().pixmap(QSize(32,32)));
        header->addWidget(badge);
        header->addWidget(ui::label(other?"远端电脑":"本地电脑","computer"));
        header->addStretch();
        if (other) {
            download=button(header,"← 保存到本地","primary");
            download->setProperty("receive",true);
        } else {
            upload=button(header,"发送到远端 →","primary");
        }
        layout->addLayout(header);
        auto *navigation=new QHBoxLayout;
        navigation->setSpacing(2);
        pane.home=button(navigation,"根目录","navigation");
        pane.up=button(navigation,"上一级","navigation");
        auto *refresh=button(navigation,"刷新","navigation");
        refresh->setIcon(ui::glyph(0xE72C,other?QColor("#117F70"):QColor("#6255DF"),16));
        navigation->addStretch();
        if (!other) {
            auto *choose=button(navigation,"打开本地目录…","navigation");
            connect(choose,&QPushButton::clicked,this,[this,&pane]{
                const auto folder=QFileDialog::getExistingDirectory(this,"打开本地目录",pane.root);
                if (folder.isEmpty()) return;
                if (!filesystem.setRoot(folder)) {
                    status->setText("无法打开本地目录，请选择可访问的文件夹。");
                    return;
                }
                pane.root.clear();
                pane.folder.clear();
                pane.path->clear();
                pane.list->clear();
                pane.next=-1;
                browse(pane,false,{});
            });
        }
        layout->addLayout(navigation);
        pane.path=new QLineEdit;
        pane.path->setObjectName("path");
        pane.path->setAccessibleName(other?"远端路径":"本地路径");
        pane.path->setReadOnly(true);
        layout->addWidget(pane.path);
        pane.list=new QTreeWidget;
        pane.list->setObjectName(other?"remoteFiles":"localFiles");
        pane.list->setAccessibleName(other?"远端文件列表":"本地文件列表");
        pane.list->setHeaderLabels({"名称","大小","修改时间"});
        pane.list->setRootIsDecorated(false);
        pane.list->setUniformRowHeights(true);
        pane.list->setIconSize(QSize(20,20));
        pane.list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        pane.list->setSelectionMode(QAbstractItemView::ExtendedSelection);
        auto *columns=pane.list->header();
        columns->setStretchLastSection(false);
        columns->setSectionResizeMode(0,QHeaderView::Stretch);
        // Fixed initial widths avoid measuring every row after each page or resize.
        columns->resizeSection(1,84);
        columns->resizeSection(2,132);
        layout->addWidget(pane.list,1);
        auto *footer=new QHBoxLayout;
        pane.selection=ui::label("","selection");
        footer->addWidget(pane.selection,1);
        pane.more=button(footer,"加载更多","plain");
        pane.more->hide();
        layout->addLayout(footer);
        connect(pane.home,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,{});});
        connect(pane.up,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,up(pane.folder));});
        connect(refresh,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,pane.folder);});
        connect(pane.more,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,pane.folder,pane.next);});
        connect(pane.list,&QTreeWidget::itemDoubleClicked,this,[this,&pane,other](QTreeWidgetItem *item){
            if (item->data(0,Qt::UserRole).toBool()) browse(pane,other,child(pane.folder,item->text(0)));
        });
        connect(pane.list,&QTreeWidget::itemSelectionChanged,this,[this]{buttons();});
        return pane.panel;
    }

    void buttons() {
        const bool ready=!working && !local.loading && !remote.loading && !local.root.isEmpty() && !remote.root.isEmpty();
        for (auto *pane:{&local,&remote}) {
            const auto selected=pane->list->selectedItems().size();
            const int rows=pane->list->topLevelItemCount();
            pane->panel->setEnabled(!working && !pane->loading);
            pane->home->setEnabled(!pane->folder.isEmpty());
            pane->up->setEnabled(!pane->folder.isEmpty());
            pane->more->setVisible(pane->next>=0);
            QString text=pane->next>=0?QString("已加载 %1 项").arg(rows):QString("共 %1 项").arg(rows);
            if (selected) text+=QString("   ·   已选 %1 项").arg(selected);
            if (!rows) text=pane->root.isEmpty()?"目录不可用":"此目录为空";
            pane->selection->setText(pane->loading?QString("正在读取目录…"):text);
            (pane==&local?upload:download)->setEnabled(ready && selected>0);
        }
        cancel->setEnabled(working);
    }

    void call(bool other,QJsonObject request,SessionTools::Reply done) {
        if (other) {
            // Replies can arrive after the window is closed or the session ends.
            const QPointer<FileBrowser> self(this);
            tools->request(request,[self,done=std::move(done)](QJsonObject result){if (self) done(result);});
        } else if (request.value("op")=="list") {
            filesystem.listAsync(request).then(this,[this,run=operation,done=std::move(done)](QJsonObject result){
                if (run==operation) done(result);
            });
        } else done(filesystem.execute(request));
    }

    void browse(Pane &pane,bool other,const QString &path,int page=0) {
        if (working || pane.loading || page<0) return;
        pane.loading=true;
        buttons();
        call(other,{{"op","list"},{"path",path},{"page",page}},[this,&pane,path,page](QJsonObject result){
            pane.loading=false;
            const auto error=result.value("error").toString();
            if (!error.isEmpty()) {status->setText(error);buttons();return;}
            pane.root=result.value("root").toString();
            pane.folder=path;
            const auto location=path.isEmpty()?pane.root:QDir::toNativeSeparators(child(pane.root,path));
            pane.path->setText(location);
            pane.path->setToolTip(Qt::convertFromPlainText(location));
            const auto entries=result.value("entries").toArray();
            QList<QTreeWidgetItem*> rows;
            rows.reserve(entries.size());
            for (const auto &value:entries) {
                const auto entry=value.toObject();
                const auto isDirectory=entry.value("dir").toBool();
                auto *row=new QTreeWidgetItem(QStringList{
                    entry.value("name").toString(),isDirectory?QString():amount(entry.value("size").toInteger()),
                    QDateTime::fromMSecsSinceEpoch(entry.value("time").toInteger()).toString("yyyy-MM-dd HH:mm")});
                row->setIcon(0,isDirectory?folderIcon:documentIcon);
                row->setData(0,Qt::UserRole,isDirectory);
                row->setToolTip(0,Qt::convertFromPlainText(row->text(0)));
                rows.append(row);
            }
            const QSignalBlocker signalsBlocked(pane.list);
            if (!page) pane.list->clear();
            pane.list->addTopLevelItems(rows);
            pane.next=result.value("next").toInt(-1);
            buttons();
        });
    }

    void transfer(bool toRemote) {
        auto &from=toRemote?local:remote;
        const auto &into=toRemote?remote:local;
        queue.clear();
        for (auto *row:from.list->selectedItems()) {
            const auto name=row->text(0);
            queue.push_back({child(from.folder,name),into.folder,name,row->data(0,Qt::UserRole).toBool()});
        }
        if (queue.empty()) return;
        sending=toRemote;
        progress->setProperty("receive",!sending);
        progress->style()->unpolish(progress);
        progress->style()->polish(progress);
        progress->setValue(0);
        progress->show();
        working=true;
        completed=0;
        buttons();
        next();
    }

    void appendLog(const QString &message) {
        log->show();
        log->addItem(message);
        log->scrollToBottom();
    }

    bool checked(const QJsonObject &result) {
        if (!working) return false;
        const auto error=result.value("error").toString();
        if (error.isEmpty()) return true;
        appendLog(current.name+" · "+error);
        stop(error);
        return false;
    }

    void stop(const QString &message) {
        working=false;
        ++operation;
        queue.clear();
        filesystem.reset();
        tools->cancelRequest();
        status->setText(message);
        buttons();
        if (tools->available()) {
            auto &target=sending?remote:local;
            browse(target,sending,target.folder);
        }
    }

    void next() {
        if (!working) return;
        if (queue.empty()) {
            progress->setValue(100);
            stop(QString("已传输 %1 个文件").arg(completed));
            return;
        }
        current=std::move(queue.front());
        queue.pop_front();
        if (current.directory) {
            status->setText("正在读取文件夹 · "+current.name);
            call(sending,{{"op","mkdir"},{"path",current.into},{"name",current.name}},[this](QJsonObject result){
                if (checked(result)) directory(child(current.into,result.value("name").toString()),0);
            });
        } else call(!sending,{{"op","read"},{"path",current.from}},[this](QJsonObject result){
            if (!checked(result)) return;
            total=result.value("size").toInteger();
            offset=0;
            lastUpdate=0;
            timer.restart();
            call(sending,{{"op","write"},{"path",current.into},{"name",current.name},{"size",total}},[this](QJsonObject response){
                if (checked(response)) block();
            });
        });
    }

    void directory(const QString &destination,int page) {
        call(!sending,{{"op","list"},{"path",current.from},{"page",page}},[this,destination](QJsonObject result){
            if (!checked(result)) return;
            for (const auto &value:result.value("entries").toArray()) {
                const auto entry=value.toObject();
                const auto name=entry.value("name").toString();
                queue.push_back({child(current.from,name),destination,name,entry.value("dir").toBool()});
            }
            const auto more=result.value("next").toInt(-1);
            QTimer::singleShot(0,this,[this,destination,more,run=operation]{
                if (!working || run!=operation) return;
                if (more>=0) directory(destination,more); else next();
            });
        });
    }

    void block() {
        const auto elapsed=timer.elapsed();
        if (offset==0 || offset==total || elapsed-lastUpdate>=80) {
            lastUpdate=elapsed;
            const int percent=total?int(100.0*offset/total):100;
            progress->setValue(percent);
            const auto speed=qint64(1000.0*offset/qMax<qint64>(elapsed,1));
            const auto name=status->fontMetrics().elidedText(current.name,Qt::ElideMiddle,qMax(110,status->width()/2));
            status->setText(QString("%1  ·  %2%  ·  %3 / %4  ·  %5/s")
                .arg(name).arg(percent).arg(amount(offset),amount(total),amount(speed)));
        }
        if (offset==total) {
            call(sending,{{"op","commit"}},[this](QJsonObject result){
                if (!checked(result)) return;
                ++completed;
                appendLog(QString("%1 %2 · %3").arg(sending?"→":"←",result.value("name").toString(),amount(total)));
                call(!sending,{{"op","close"}},[this](QJsonObject closed){if (checked(closed)) next();});
            });
            return;
        }
        call(!sending,{{"op","get"},{"offset",offset}},[this](QJsonObject data){
            if (!checked(data)) return;
            data.insert("op","put");
            data.insert("offset",offset);
            call(sending,data,[this](QJsonObject result){
                if (!checked(result)) return;
                offset+=qMin(FileShare::blockSize,total-offset);
                block();
            });
        });
    }
};
}

QDialog *makeFileBrowser(QWidget *parent,SessionTools *tools,const QString &localRoot) {
    return new FileBrowser(parent,tools,localRoot);
}
