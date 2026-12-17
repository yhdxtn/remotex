#include "sessiontools.h"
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
#include <QStyle>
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

QPushButton *button(QLayout *layout,const QString &label) {
    auto *control=new QPushButton(label);
    layout->addWidget(control);
    return control;
}

class FileBrowser final : public QDialog {
public:
    FileBrowser(QWidget *parent,SessionTools *endpoint,const QString &localRoot):QDialog(parent),tools(endpoint) {
        setWindowTitle("RemoteX · 文件传输");
        resize(1040,660);
        setMinimumSize(790,470);
        setStyleSheet(R"(
            QDialog {background:#f4f6fb;color:#14243c;}
            QLabel[heading="true"] {font-size:17px;font-weight:650;color:#14243c;}
            QLabel[path="true"] {background:#e9eef8;border-radius:6px;padding:7px;color:#29456e;}
            QPushButton {padding:6px 12px;border:1px solid #ccd6e8;border-radius:6px;background:#fff;color:#244064;}
            QPushButton[primary="true"] {background:#1763e4;color:white;border-color:#1763e4;}
            QPushButton:disabled {background:#e8edf5;color:#7e8da3;border-color:#d8e0ed;}
            QTreeWidget,QListWidget {background:white;border:1px solid #d3ddeb;border-radius:5px;color:#14243c;}
            QHeaderView::section {background:#f4f7fb;padding:5px;border:0;border-bottom:1px solid #dae2ee;}
            QProgressBar {border:1px solid #d3ddeb;border-radius:4px;background:#e8eef9;text-align:center;}
            QProgressBar::chunk {background:#4b8af3;}
        )");
        auto *layout=new QVBoxLayout(this);
        layout->setContentsMargins(16,14,16,14);
        auto *panes=new QSplitter(Qt::Horizontal);
        panes->addWidget(makePane(local,false));
        panes->addWidget(makePane(remote,true));
        panes->setChildrenCollapsible(false);
        layout->addWidget(panes,1);
        auto *actions=new QHBoxLayout;
        upload=button(actions,"发送到远端 →");
        download=button(actions,"← 保存到本地");
        upload->setProperty("primary",true);
        download->setProperty("primary",true);
        actions->addStretch();
        cancel=button(actions,"取消传输");
        layout->addLayout(actions);
        progress=new QProgressBar;
        progress->setRange(0,100);
        progress->setValue(0);
        layout->addWidget(progress);
        status=new QLabel;
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        layout->addWidget(status);
        log=new QListWidget;
        log->setMaximumHeight(100);
        layout->addWidget(log);
        connect(upload,&QPushButton::clicked,this,[this]{transfer(true);});
        connect(download,&QPushButton::clicked,this,[this]{transfer(false);});
        connect(cancel,&QPushButton::clicked,this,[this]{stop("已取消传输");});
        filesystem.setRoot(localRoot);
        browse(local,false,{});
        browse(remote,true,{});
    }
protected:
    void done(int result) override {
        if (tools) tools->cancelRequest();
        QDialog::done(result);
    }
private:
    struct Pane {
        QWidget *panel=nullptr;
        QTreeWidget *list=nullptr;
        QLabel *path=nullptr;
        QPushButton *more=nullptr;
        QString folder,root;
        int next=-1;
    } local,remote;
    struct Item {
        QString from,into,name;
        bool directory;
    } current;

    QPointer<SessionTools> tools;
    FileShare filesystem;
    QProgressBar *progress;
    QLabel *status;
    QListWidget *log;
    QPushButton *upload,*download,*cancel;
    bool working=false,sending=false,remoteLoading=false;
    qint64 total=0,offset=0;
    int completed=0;
    QElapsedTimer timer;
    std::deque<Item> queue;

    QWidget *makePane(Pane &pane,bool other) {
        pane.panel=new QWidget;
        auto *layout=new QVBoxLayout(pane.panel);
        layout->setContentsMargins(0,0,0,0);
        auto *heading=new QLabel(other?"远端电脑":"本地电脑");
        heading->setProperty("heading",true);
        layout->addWidget(heading);
        auto *navigation=new QHBoxLayout;
        auto *home=button(navigation,"根目录");
        auto *parent=button(navigation,"上一级");
        auto *refresh=button(navigation,"刷新");
        if (!other) {
            auto *choose=button(navigation,"打开本地目录…");
            connect(choose,&QPushButton::clicked,this,[this,&pane]{
                const auto folder=QFileDialog::getExistingDirectory(this,"打开本地目录",pane.root);
                if (!folder.isEmpty() && filesystem.setRoot(folder)) browse(pane,false,{});
            });
        }
        navigation->addStretch();
        layout->addLayout(navigation);
        pane.path=new QLabel;
        pane.path->setProperty("path",true);
        pane.path->setTextFormat(Qt::PlainText);
        pane.path->setTextInteractionFlags(Qt::TextSelectableByMouse);
        pane.path->setWordWrap(true);
        layout->addWidget(pane.path);
        pane.list=new QTreeWidget;
        pane.list->setObjectName(other?"remoteFiles":"localFiles");
        pane.list->setHeaderLabels({"名称","大小","修改时间"});
        pane.list->setRootIsDecorated(false);
        pane.list->setUniformRowHeights(true);
        pane.list->setAlternatingRowColors(true);
        pane.list->setSelectionMode(QAbstractItemView::ExtendedSelection);
        pane.list->header()->setSectionResizeMode(0,QHeaderView::Stretch);
        pane.list->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
        pane.list->header()->setSectionResizeMode(2,QHeaderView::ResizeToContents);
        layout->addWidget(pane.list,1);
        pane.more=button(layout,"加载更多");
        pane.more->hide();
        connect(home,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,{});});
        connect(parent,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,up(pane.folder));});
        connect(refresh,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,pane.folder);});
        connect(pane.more,&QPushButton::clicked,this,[this,&pane,other]{browse(pane,other,pane.folder,pane.next);});
        connect(pane.list,&QTreeWidget::itemDoubleClicked,this,[this,&pane,other](QTreeWidgetItem *item){
            if (item->data(0,Qt::UserRole).toBool()) browse(pane,other,child(pane.folder,item->text(0)));
        });
        connect(pane.list,&QTreeWidget::itemSelectionChanged,this,[this]{buttons();});
        return pane.panel;
    }

    void buttons() {
        local.panel->setEnabled(!working);
        remote.panel->setEnabled(!working && !remoteLoading);
        upload->setEnabled(!working && !remoteLoading && !remote.root.isEmpty() && !local.list->selectedItems().isEmpty());
        download->setEnabled(!working && !remoteLoading && !local.root.isEmpty() && !remote.list->selectedItems().isEmpty());
        cancel->setEnabled(working);
    }

    void call(bool other,QJsonObject request,SessionTools::Reply done) {
        if (other) {
            // Replies can arrive after the window is closed or the session ends.
            const QPointer<FileBrowser> self(this);
            tools->request(request,[self,done=std::move(done)](QJsonObject result){if (self) done(result);});
        } else done(filesystem.execute(request));
    }

    void browse(Pane &pane,bool other,const QString &path,int page=0) {
        if (working || (other && remoteLoading)) return;
        if (other) remoteLoading=true;
        buttons();
        call(other,{{"op","list"},{"path",path},{"page",page}},[this,&pane,other,path,page](QJsonObject result){
            if (other) remoteLoading=false;
            const auto error=result.value("error").toString();
            if (!error.isEmpty()) {status->setText(error);buttons();return;}
            pane.root=result.value("root").toString();
            pane.folder=path;
            pane.path->setText(path.isEmpty()?pane.root:QDir::toNativeSeparators(child(pane.root,path)));
            if (!page) pane.list->clear();
            for (const auto &value:result.value("entries").toArray()) {
                const auto entry=value.toObject();
                const auto isDirectory=entry.value("dir").toBool();
                auto *row=new QTreeWidgetItem(pane.list,{
                    entry.value("name").toString(),isDirectory?QString():amount(entry.value("size").toInteger()),
                    QDateTime::fromMSecsSinceEpoch(entry.value("time").toInteger()).toString("yyyy-MM-dd HH:mm")});
                row->setIcon(0,style()->standardIcon(isDirectory?QStyle::SP_DirIcon:QStyle::SP_FileIcon));
                row->setData(0,Qt::UserRole,isDirectory);
            }
            pane.next=result.value("next").toInt(-1);
            pane.more->setVisible(pane.next>=0);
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
        working=true;
        completed=0;
        buttons();
        next();
    }

    bool checked(const QJsonObject &result) {
        if (!working) return false;
        const auto error=result.value("error").toString();
        if (error.isEmpty()) return true;
        log->addItem(current.name+" · "+error);
        stop(error);
        return false;
    }

    void stop(const QString &message) {
        working=false;
        queue.clear();
        filesystem.reset();
        tools->cancelRequest();
        status->setText(message);
        buttons();
        if (tools->available()) {
            browse(local,false,local.folder);
            browse(remote,true,remote.folder);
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
            call(sending,{{"op","mkdir"},{"path",current.into},{"name",current.name}},[this](QJsonObject result){
                if (checked(result)) directory(child(current.into,result.value("name").toString()),0);
            });
        } else call(!sending,{{"op","read"},{"path",current.from}},[this](QJsonObject result){
            if (!checked(result)) return;
            total=result.value("size").toInteger();
            offset=0;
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
            QTimer::singleShot(0,this,[this,destination,more]{
                if (!working) return;
                if (more>=0) directory(destination,more); else next();
            });
        });
    }

    void block() {
        progress->setValue(total?int(100.0*offset/total):100);
        const auto speed=qint64(1000.0*offset/qMax<qint64>(timer.elapsed(),1));
        status->setText(QString("%1 · %2 / %3 · %4/s").arg(current.name,amount(offset),amount(total),amount(speed)));
        if (offset==total) {
            call(sending,{{"op","commit"}},[this](QJsonObject result){
                if (!checked(result)) return;
                ++completed;
                log->addItem(QString("%1 %2 · %3").arg(sending?"→":"←",result.value("name").toString(),amount(total)));
                log->scrollToBottom();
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
