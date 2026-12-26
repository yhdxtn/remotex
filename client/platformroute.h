#pragma once

#include <QElapsedTimer>
#include <QHostInfo>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>

// Keep the system resolver off the hot path of an existing login. Only the
// default deployment has a bootstrap address. Never change the TLS identity,
// forward a credential to another origin or retry a state-changing request.
class PlatformRoute final : public QObject {
public:
    QNetworkAccessManager &select(QNetworkRequest &request,QNetworkAccessManager &normal) {
        auto url=request.url();
        if (url.scheme()!="https" || url.host()!=host || url.port(443)!=443 || !url.userInfo().isEmpty())
            return normal;
        if (!resolving && (!lookup.isValid() || lookup.elapsed()>=60000)) {
            resolving=true;
            QHostInfo::lookupHost(host,this,[this](const QHostInfo &info) {
                resolving=false;
                lookup.restart();
                for (const auto &entry:info.addresses()) {
                    if (entry.protocol()==QAbstractSocket::IPv4Protocol) {
                        address=entry.toString();
                        return;
                    }
                }
            });
        }
        if (backoff.isValid() && backoff.elapsed()<15000) return normal;
        if (!direct) {
            direct=new QNetworkAccessManager(this);
            connect(direct,&QNetworkAccessManager::finished,this,[this](QNetworkReply *reply){
                if (!reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).isValid() &&
                    reply->error()!=QNetworkReply::OperationCanceledError)
                    backoff.restart();
            });
        }
        // Isolate the HTTPS connection pool from any user-configured numeric
        // origin. HTTP/1.1 lets us set the correct virtual host explicitly.
        url.setHost(address);
        request.setUrl(url);
        request.setPeerVerifyName(host);
        request.setRawHeader("Host",host.toLatin1());
        request.setAttribute(QNetworkRequest::Http2AllowedAttribute,false);
        return *direct;
    }
private:
    const QString host=QStringLiteral("remotex.astrogate.online");
    QString address=QStringLiteral("1.14.93.149");
    bool resolving=false;
    QElapsedTimer lookup,backoff;
    QNetworkAccessManager *direct=nullptr;
};
