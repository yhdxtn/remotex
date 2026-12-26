#include "transfers.h"

#include <QCryptographicHash>
#include <QDialog>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include "platformroute.h"
#include <QNetworkReply>
#include <QProgressBar>
#include <QPointer>
#include <QPushButton>
#include <QSaveFile>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>
#include <memory>
#include <utility>

namespace {
constexpr qint64 chunkSize = 1 << 20;
constexpr qint64 maximumFileSize = 512 << 20;
using Finished = std::function<void(int, const QByteArray &, const QByteArray &)>;

class Transfers final : public QDialog {
public:
    Transfers(QWidget *parent, QUrl origin, const QString &session, QString deviceId, QByteArray credential)
        : QDialog(parent), taskUrl(std::move(origin)), localDevice(std::move(deviceId)),
          key(std::move(credential))
    {
        taskUrl.setPath("/api/connections/" + session + "/files");
        setWindowTitle("文件传输");
        resize(620,420);
        auto *layout = new QVBoxLayout(this);
        layout->addWidget(&files);
        auto *buttons = new QHBoxLayout;
        button(buttons,"刷新",[this]{ list(); });
        button(buttons,"发送文件",[this]{ upload(false); });
        button(buttons,"续传上传",[this]{ upload(true); });
        button(buttons,"保存文件",[this]{ download(); });
        button(buttons,"取消任务",[this]{ cancelTask(); });
        layout->addLayout(buttons);
        layout->addWidget(&bar);
        layout->addWidget(&status);
        list();
    }

private:
    const QHash<QString,QString> states{{"ready","可下载"},{"uploading","上传中"},{"cancelled","已取消"}};
    QUrl taskUrl;
    const QString localDevice;
    const QByteArray key;
    PlatformRoute platform;
    QNetworkAccessManager network;
    QListWidget files;
    QProgressBar bar;
    QLabel status;
    QElapsedTimer clock;
    QFile input;
    std::unique_ptr<QSaveFile> output;
    QJsonObject knownHashes;
    QString activeId, pendingCancellation;
    qint64 index = 0, length = 0, transmitted = 0;
    bool busy = false;
    QPointer<QNetworkReply> activeReply;

    void button(QHBoxLayout *row, const QString &text, std::function<void()> slot)
    {
        auto *control = new QPushButton(text);
        row->addWidget(control);
        connect(control,&QPushButton::clicked,this,std::move(slot));
    }

    QJsonObject selected() const
    {
        auto *current = files.currentItem();
        return current ? current->data(Qt::UserRole).toJsonObject() : QJsonObject();
    }

    void send(const QByteArray &method, const QString &suffix, const QByteArray &body,
              const QByteArray &hash, Finished done)
    {
        auto url = taskUrl;
        url.setPath(taskUrl.path() + suffix);
        QNetworkRequest request(url);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
        request.setTransferTimeout(15000);
        request.setRawHeader("Authorization","Bearer "+key);
        request.setHeader(QNetworkRequest::ContentTypeHeader,hash.isEmpty()?"application/json":"application/octet-stream");
        if (!hash.isEmpty())
            request.setRawHeader("X-Chunk-SHA256",hash);
        auto *reply = platform.select(request,network).sendCustomRequest(request,method,body);
        activeReply = reply;
        connect(reply,&QNetworkReply::finished,this,[this,reply,done=std::move(done)]{
            const auto code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto payload = reply->readAll();
            const auto hash = reply->rawHeader("X-Chunk-SHA256");
            activeReply.clear();
            reply->deleteLater();
            if (!pendingCancellation.isEmpty()) {
                auto id=std::exchange(pendingCancellation,QString());
                removeTask(id);
                return;
            }
            done(code,payload,hash);
        });
    }

    void list()
    {
        if (busy || activeReply)
            return;
        const auto before = selected().value("id").toString();
        send("GET",{}, {}, {}, [this,before](int code,const QByteArray &body,const QByteArray &){
            if (code != 200) {
                status.setText("无法读取文件列表。请确认连接授权仍然有效。");
                return;
            }
            files.clear();
            for (const auto &entry : QJsonDocument::fromJson(body).array()) {
                const auto f = entry.toObject();
                const auto id = f.value("id").toString();
                const auto direction = f.value("sender_id").toString()==localDevice ? "发出" : "收到";
                auto *item = new QListWidgetItem(QString("%1 · %2 · %3 字节 · %4").arg(
                    direction,f.value("name").toString(),
                    QString::number(f.value("total_bytes").toInteger()),states.value(f.value("state").toString())),&files);
                item->setData(Qt::UserRole,f);
                if (id == before)
                    files.setCurrentItem(item);
            }
        });
    }

    void progress(qint64 total)
    {
        bar.setValue(length ? qMin(100LL,100 * total / length) : 100);
        const qint64 milliseconds = qMax<qint64>(1,clock.elapsed());
        status.setText(QString("%1 / %2 字节 · %3 KiB/s").arg(total).arg(length)
                       .arg(1000 * transmitted / milliseconds / 1024));
    }

    void finish(const QString &message)
    {
        busy = false;
        input.close();
        output.reset();
        knownHashes = {};
        status.setText(message);
        list();
    }

    QString chunkPath() const
    {
        return "/" + activeId + "/chunks/" + QString::number(index);
    }

    void upload(bool resume)
    {
        if (busy || activeReply)
            return;
        const auto f = selected();
        if (resume && (f.value("state").toString()!="uploading" || f.value("sender_id").toString()!=localDevice)) {
            status.setText("请选择本机发出的未完成上传。");
            return;
        }
        const auto name = QFileDialog::getOpenFileName(this,resume?"选择原始文件":"选择要发送的文件");
        if (name.isEmpty())
            return;
        input.setFileName(name);
        if (!input.open(QIODevice::ReadOnly)) {
            status.setText("无法读取所选文件");
            return;
        }
        length = input.size();
        if (length < 0 || length > maximumFileSize ||
            (resume && length != f.value("total_bytes").toInteger())) {
            finish("文件超出大小限制或与原始大小不符");
            return;
        }
        busy = true;
        activeId.clear();
        transmitted = index = 0;
        clock.restart();
        if (resume) {
            activeId = f.value("id").toString();
            send("GET","/"+activeId,{}, {},[this](int code,const QByteArray &data,const QByteArray &){
                if (code != 200) {
                    finish("无法读取上传进度");
                    return;
                }
                knownHashes = QJsonDocument::fromJson(data).object().value("chunk_hashes").toObject();
                uploadNext();
            });
            return;
        }
        const auto body = QJsonDocument(QJsonObject{{"name",QFileInfo(name).fileName()},{"size",length}}).toJson(QJsonDocument::Compact);
        send("POST",{},body,{},[this](int code,const QByteArray &data,const QByteArray &){
            if (code != 201) {
                finish("无法创建文件任务，请检查授权状态和容量限制");
                return;
            }
            activeId = QJsonDocument::fromJson(data).object().value("id").toString();
            uploadNext();
        });
    }

    void uploadNext()
    {
        if (index * chunkSize >= length) {
            progress(length);
            finish("上传完成");
            return;
        }
        const auto size = qMin(chunkSize,length-index*chunkSize);
        auto data = input.read(size);
        if (data.size()!=size) {
            finish("源文件已经变化或读取失败");
            return;
        }
        const auto hash = QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex();
        const auto prior = knownHashes.value(QString::number(index)).toString().toLatin1();
        if (!prior.isEmpty()) {
            if (prior != hash) {
                finish("已上传的文件块与原始文件不一致");
                return;
            }
            ++index;
            progress(qMin(length,index * chunkSize));
            QTimer::singleShot(0,this,[this]{ if (busy && !activeReply) uploadNext(); });
            return;
        }
        send("PUT",chunkPath(),data,hash,[this,size](int code,const QByteArray &,const QByteArray &){
            if (code != 204) {
                finish("上传中断。可刷新后选择同一任务和原始文件续传。");
                return;
            }
            ++index;
            transmitted += size;
            progress(qMin(length,index * chunkSize));
            uploadNext();
        });
    }

    void download()
    {
        if (busy || activeReply)
            return;
        const auto f=selected();
        if (f.value("state").toString()!="ready") {
            status.setText("请选择可下载的文件");
            return;
        }
        const auto path=QFileDialog::getSaveFileName(this,"保存文件",QFileInfo(f.value("name").toString()).fileName());
        if (path.isEmpty())
            return;
        output=std::make_unique<QSaveFile>(path);
        if (!output->open(QIODevice::WriteOnly)) {
            finish("无法写入选定的保存位置");
            return;
        }
        busy=true;
        activeId=f.value("id").toString();
        length=f.value("total_bytes").toInteger();
        index=transmitted=0;
        clock.restart();
        downloadNext();
    }

    void downloadNext()
    {
        if (transmitted>=length) {
            progress(length);
            finish(output->commit()?"文件已保存":"无法保存文件");
            return;
        }
        send("GET",chunkPath(),{}, {},[this](int code,const QByteArray &data,const QByteArray &hash){
            const auto bytes=qMin(chunkSize,length-index*chunkSize);
            if (code!=200 || data.size()!=bytes ||
                QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex()!=hash ||
                output->write(data)!=bytes) {
                finish("下载失败。请核对连接授权、网络和磁盘空间后重试。");
                return;
            }
            ++index;
            transmitted+=bytes;
            progress(transmitted);
            downloadNext();
        });
    }

    void cancelTask()
    {
        const auto id=busy?activeId:selected().value("id").toString();
        if (id.isEmpty())
            return;
        if (QMessageBox::question(this,"取消文件传输","取消后，服务器将删除该任务的文件块。")!=QMessageBox::Yes)
            return;
        if (activeReply) {
            pendingCancellation=id;
            activeReply->abort();
            return;
        }
        removeTask(id);
    }

    void removeTask(const QString &id)
    {
        send("DELETE","/"+id,{}, {},[this](int code,const QByteArray &,const QByteArray &){
            finish(code==204?"文件任务已取消":"无法取消文件任务");
        });
    }
};
}

void showTransfers(QWidget *parent,const QUrl &origin,const QString &session,const QString &deviceId,const QByteArray &credential)
{
    Transfers dialog(parent,origin,session,deviceId,credential);
    dialog.exec();
}



