#pragma once
#include <QFile>
#include <QFuture>
#include <QJsonObject>
#include <QTemporaryFile>
#include <memory>

// Filesystem operations use the interactive RemoteX user's permissions.
class FileShare {
public:
    static constexpr qint64 blockSize=96*1024;
    bool setRoot(const QString &folder);
    QString rootPath() const {return root;}
    QJsonObject execute(const QJsonObject &request);
    QFuture<QJsonObject> listAsync(const QJsonObject &request) const;
    void reset();
    void clearRoot() { reset(); root.clear(); }
private:
    QString resolve(const QString &relative) const;
    QJsonObject list(const QString &folder,int start) const;
    QJsonObject beginRead(const QString &path);
    QJsonObject readBlock(qint64 offset);
    QJsonObject makeDirectory(const QString &folder,const QString &name);
    QJsonObject beginWrite(const QString &folder,const QString &name,qint64 size);
    QJsonObject writeBlock(const QJsonObject &request);
    QJsonObject finishWrite();
    QString root,destination;
    QFile source;
    std::unique_ptr<QTemporaryFile> partial;
    qint64 size=0,modified=0;
};
