// Adapted from Moonlight Qt NvPairingManager, NvHTTP and IdentityManager.
// GPL-3.0. RemoteX uses ephemeral client keys and a fixed loopback bridge.
#include "gamestream.h"
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QThreadPool>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkProxy>
#include <QSslConfiguration>
#include <QSslKey>
#include <QEventLoop>
#include <QTimer>
#include <QUuid>
#include <QXmlStreamReader>
#include <QtEndian>
#include <openssl/pem.h>
#include <openssl/rand.h>
#include <openssl/rsa.h>
#include <future>
#include <memory>
#include <stdexcept>

namespace {
void require(bool value,const char *message) {
    if (!value) throw std::runtime_error(message);
}
QByteArray bytes(BIO *bio) {
    char *buffer=nullptr;
    auto length=BIO_get_mem_data(bio,&buffer);
    return QByteArray(buffer,length);
}
struct ClientIdentity {
    QByteArray cert,key;

    ClientIdentity() {
        std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> pk(EVP_RSA_gen(2048),EVP_PKEY_free);
        std::unique_ptr<X509,decltype(&X509_free)> x(X509_new(),X509_free);
        require(pk && x,"RSA initialization failed");
        auto *name=X509_get_subject_name(x.get());
        require(X509_set_version(x.get(),2) && ASN1_INTEGER_set(X509_get_serialNumber(x.get()),1)
            && X509_gmtime_adj(X509_getm_notBefore(x.get()),-120)
            && X509_gmtime_adj(X509_getm_notAfter(x.get()),3600)
            && X509_set_pubkey(x.get(),pk.get())
            && X509_NAME_add_entry_by_txt(name,"CN",MBSTRING_ASC,
                reinterpret_cast<const unsigned char*>("RemoteX"),-1,-1,0)
            && X509_set_issuer_name(x.get(),name)
            && X509_sign(x.get(),pk.get(),EVP_sha256())>0,"client certificate failed");
        std::unique_ptr<BIO,decltype(&BIO_free)> k(BIO_new(BIO_s_mem()),BIO_free),c(BIO_new(BIO_s_mem()),BIO_free);
        require(k && c && PEM_write_bio_PrivateKey(k.get(),pk.get(),nullptr,nullptr,0,nullptr,nullptr)
                && PEM_write_bio_X509(c.get(),x.get()),"PEM encoding failed");
        key=bytes(k.get());
        cert=bytes(c.get());
    }

    ~ClientIdentity() {
        OPENSSL_cleanse(key.data(),key.size());
    }
};
}

class PendingGameStreamIdentity {
public:
    std::future<std::unique_ptr<ClientIdentity>> result;
    QDeadlineTimer deadline{60000};
};

namespace {
std::unique_ptr<ClientIdentity> takeIdentity(const std::shared_ptr<PendingGameStreamIdentity> &pending) {
    if (!pending || !pending->result.valid() || pending->deadline.hasExpired())
        return std::make_unique<ClientIdentity>();
    return pending->result.get();
}

struct Client {
    std::unique_ptr<ClientIdentity> identity;
    QByteArray uid=QUuid::createUuid().toByteArray(QUuid::Id128).left(16);
    QSslCertificate pinned;
    // The stream worker is a native thread. Create its Qt event dispatcher
    // before any network request can arm a timer, including the first /pair.
    QEventLoop loop;
    QNetworkAccessManager http;

    explicit Client(const std::shared_ptr<PendingGameStreamIdentity> &pending):identity(takeIdentity(pending)) {
        http.setProxy(QNetworkProxy::NoProxy);
    }

    QNetworkReply *start(bool tls,QByteArray path,QByteArray query,const HTTP_REQUEST_DATA *data=nullptr) {
        QByteArray origin=tls?"https://127.0.0.2:47984":"http://127.0.0.2:47989";
        QNetworkRequest req(QUrl::fromEncoded(origin+path+"?"+query));
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute,QNetworkRequest::ManualRedirectPolicy);
        req.setAttribute(QNetworkRequest::Http2AllowedAttribute,false);
        if (tls) {
            require(!pinned.isNull(),"missing host certificate");
            auto ssl=QSslConfiguration::defaultConfiguration();
            ssl.setLocalCertificate(QSslCertificate(identity->cert));
            ssl.setPrivateKey(QSslKey(identity->key,QSsl::Rsa));
            ssl.setCaCertificates({pinned});
            req.setSslConfiguration(ssl);
        }
        if (data && data->contentType) req.setRawHeader("Content-Type",data->contentType);
        auto *reply=data && data->postBody
            ?http.post(req,QByteArray(reinterpret_cast<const char*>(data->postBody),data->postBodyLength))
            :http.get(req);
        QObject::connect(reply,&QNetworkReply::sslErrors,reply,[this,reply](const QList<QSslError> &list){
            if (reply->sslConfiguration().peerCertificate()!=pinned) return;
            for (const auto &e:list)
                if (e.error()!=QSslError::HostNameMismatch && e.error()!=QSslError::SelfSignedCertificate)
                    return;
            reply->ignoreSslErrors(list);
        });
        QObject::connect(reply,&QNetworkReply::encrypted,reply,[this,reply]{
            if (reply->sslConfiguration().peerCertificate()!=pinned) reply->abort();
        });
        QTimer::singleShot(20000,reply,&QNetworkReply::abort);
        return reply;
    }

    QByteArray finish(QNetworkReply *reply,bool tls) {
        const auto wake=QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);
        if (!reply->isFinished()) loop.exec();
        QObject::disconnect(wake);
        if (reply->error()!=QNetworkReply::NoError)
            throw std::runtime_error((reply->url().path()+" "+reply->errorString()).toStdString());
        require(!tls || reply->sslConfiguration().peerCertificate()==pinned,"Sunshine pin mismatch");
        return reply->readAll();
    }

    void pair(const QByteArray &pin) {
        PAIRING_CONFIG config{};
        config.clientCertPem=identity->cert.constData();
        config.clientKeyPem=identity->key.constData();
        config.uniqueId=uid.constData();
        config.pin=pin.constData();
        config.clientDeviceName="RemoteX";
        std::unique_ptr<PAIRING_CONTEXT,decltype(&LiFreePairingContext)> context(LiAllocatePairingContext(&config),LiFreePairingContext);
        require(context!=nullptr,"pair context failed");
        QByteArray body;
        for (;;) {
            PHTTP_REQUEST_DATA raw=nullptr;
            int step=LiNextPairingStep(context.get(),&raw,body.isEmpty()?nullptr:reinterpret_cast<const uint8_t*>(body.constData()),body.size());
            std::unique_ptr<HTTP_REQUEST_DATA,decltype(&LiFreeHttpRequestData)> request(raw,LiFreeHttpRequestData);
            if (step==LI_PS_OK) break;
            if (step!=LI_PS_SEND_REQ || !raw)
                throw std::runtime_error("pair step failed "+std::to_string(step));
            if (raw->unverifiedCertPem) pinned=QSslCertificate(QByteArray(raw->unverifiedCertPem));
            body=finish(start(raw->useHttps,raw->path,raw->query,raw),raw->useHttps);
        }
        require(!pinned.isNull(),"incomplete pairing");
    }

    QNetworkReply *get(QByteArray path,QByteArray params={}) {
        return start(true,path,"uniqueid="+uid+"&uuid="+QUuid::createUuid().toByteArray(QUuid::Id128)+params);
    }

    QByteArray checked(QNetworkReply *reply) {
        auto result=finish(reply,true);
        QXmlStreamReader xml(result);
        require(xml.readNextStartElement() && xml.attributes().value("status_code").toInt()==200,"GameStream request rejected");
        return result;
    }
};
QByteArray field(const QByteArray &body,QString name) {
    QXmlStreamReader xml(body);
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isStartElement() && xml.name()==name) return xml.readElementText().toUtf8();
    }
    return {};
}
int desktopId(const QByteArray &body) {
    QXmlStreamReader xml(body);
    while (!xml.atEnd()) {
        xml.readNext();
        if (!xml.isStartElement() || xml.name()!=u"App") continue;
        int id=0;
        QString title;
        while (xml.readNextStartElement()) {
            if (xml.name()==u"AppTitle") title=xml.readElementText();
            else if (xml.name()==u"ID") id=xml.readElementText().toInt();
            else xml.skipCurrentElement();
        }
        if (title=="Desktop" && id>0) return id;
    }
    throw std::runtime_error("Desktop unavailable");
}
}
std::shared_ptr<PendingGameStreamIdentity> prepareGameStreamIdentity() {
    // A packaged task, unlike std::async, never joins on destruction when the
    // user cancels a connection. The task owns no UI or network objects.
    std::packaged_task<std::unique_ptr<ClientIdentity>()> task([] {
        return std::make_unique<ClientIdentity>();
    });
    auto pending=std::make_shared<PendingGameStreamIdentity>();
    pending->result=task.get_future();
    if (!QThreadPool::globalInstance()->tryStart(std::move(task))) return {};
    return pending;
}

Launch launchDesktop(const QByteArray &pin, StreamProfile profile, std::shared_ptr<PendingGameStreamIdentity> pending) {
    QElapsedTimer step;
    step.start();
    Launch launch{};
    Client client(pending);
    client.pair(pin);
    launch.pairingMs=int(step.restart());
    // Some Sunshine builds serve these pinned HTTPS requests serially.
    // A second outstanding handshake can starve /serverinfo until timeout.
    auto info=client.checked(client.get("/serverinfo"));
    launch.infoMs=int(step.restart());
    auto app=desktopId(client.checked(client.get("/applist")));
    launch.listMs=int(step.restart());
    launch.version=field(info,"appversion");
    launch.gfe=field(info,"GfeVersion");
    launch.codecs=field(info,"ServerCodecModeSupport").toInt();
    auto &cfg=launch.stream;
    LiInitializeStreamConfiguration(&cfg);
    cfg.width=profile.width;
    cfg.height=profile.height;
    cfg.fps=profile.fps;
    cfg.bitrate=profile.bitrateKbps;
    // Moonlight subtracts the encryption header. Leave space for 16 bytes
    // of RTP framing within rxlink's 1100-byte datagram payload.
    // At least two FEC packets per frame are padded to packet size. On a
    // narrow link smaller packets keep that fixed overhead in check.
    cfg.packetSize=profile.bitrateKbps<4000 ? 576 : 1072;
    cfg.audioConfiguration=AUDIO_CONFIGURATION_STEREO;
    cfg.supportedVideoFormats=VIDEO_FORMAT_H264;
    // Sunshine advertises 4:4:4 only after probing its current encoder.
    // Preserve chroma edges on coloured text when the link has room.
    if (profile.prefer444 && (launch.codecs & SCM_H264_HIGH8_444))
        cfg.supportedVideoFormats|=VIDEO_FORMAT_H264_HIGH8_444;
    cfg.colorSpace=COLORSPACE_REC_709;
    cfg.colorRange=COLOR_RANGE_LIMITED;
    cfg.streamingRemotely=STREAM_CFG_REMOTE;
    cfg.encryptionFlags=ENCFLG_ALL;
    require(RAND_bytes(reinterpret_cast<unsigned char*>(cfg.remoteInputAesKey),16)==1
            && RAND_bytes(reinterpret_cast<unsigned char*>(cfg.remoteInputAesIv),4)==1,"key generation failed");
    auto keyId=qFromBigEndian<quint32>(cfg.remoteInputAesIv);
    const auto mode=QByteArray::number(cfg.width)+"x"+QByteArray::number(cfg.height)+"x"+QByteArray::number(cfg.fps);
    auto result=client.checked(client.get("/launch","&appid="+QByteArray::number(app)+
        "&mode="+mode+"&additionalStates=1&sops=0&rikey="+QByteArray(cfg.remoteInputAesKey,16).toHex()+
        "&rikeyid="+QByteArray::number(keyId)+"&localAudioPlayMode=1&surroundAudioInfo="+
        QByteArray::number(SURROUNDAUDIOINFO_FROM_AUDIO_CONFIGURATION(cfg.audioConfiguration))+
        "&remoteControllersBitmap=0&gcmap=0&gcpersist=0"+LiGetLaunchUrlQueryParameters()));
    launch.launchMs=int(step.elapsed());
    launch.url=field(result,"sessionUrl0");
    require(launch.url.startsWith("rtspenc://") && launch.url.endsWith(":48010"),"encrypted RTSP required");
    launch.url.replace("127.0.0.1","127.0.0.2");
    return launch;
}

