#include "fileshare.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QRegularExpression>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <sys/stat.h>
#endif

namespace {
constexpr int pageSize=120;

QJsonObject error(const QString &message) {return {{"error",message}};}

bool validName(const QString &name) {
    static const QRegularExpression invalid(R"([\x00-\x1F<>:"/\\|?*])");
    static const QRegularExpression reserved(
        R"(^(CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[0-9¹²³]|LPT[0-9¹²³])$)",
        QRegularExpression::CaseInsensitiveOption);
    return !name.isEmpty() && name.size()<=255 && !name.endsWith('.') && !name.endsWith(' ')
        && !name.startsWith(".remotex-part-",Qt::CaseInsensitive)
        && !invalid.match(name).hasMatch() && !reserved.match(name.section('.',0,0).trimmed()).hasMatch();
}

bool isOrdinary(const QString &path) {
#ifdef Q_OS_WIN
    const auto native=QDir::toNativeSeparators(path);
    const auto attrs=GetFileAttributesW(reinterpret_cast<const wchar_t*>(native.utf16()));
    return attrs!=INVALID_FILE_ATTRIBUTES && !(attrs & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DEVICE));
#else
    struct stat info{};
    return lstat(QFile::encodeName(path).constData(),&info)==0 &&
           (S_ISDIR(info.st_mode) || (S_ISREG(info.st_mode) && info.st_nlink==1));
#endif
}

QString candidate(const QString &name,int number,bool directory) {
    if (!number) return name;
    const int dot=name.lastIndexOf('.');
    const QString suffix=(!directory && dot>0 && name.size()-dot<=24)?name.mid(dot):QString();
    const QString index=QString(" (%1)").arg(number);
    return name.left(qMin(name.size()-suffix.size(),255-index.size()-suffix.size()))+index+suffix;
}

qint64 stamp(const QFileInfo &info) {return info.lastModified().toMSecsSinceEpoch();}
}

bool FileShare::setRoot(const QString &folder) {
    QFileInfo info(folder);
    const auto canonical=info.canonicalFilePath();
    if (canonical.isEmpty() || !info.isDir() || !isOrdinary(info.absoluteFilePath()) || !isOrdinary(canonical)) return false;
    reset();
    root=canonical;
    return true;
}

void FileShare::reset() {
    source.close();
    partial.reset();
    destination.clear();
}

QString FileShare::resolve(const QString &relative) const {
    if (root.isEmpty() || relative.size()>2000 || !isOrdinary(root)) return {};
    auto path=root;
    if (relative.isEmpty()) return path;
    for (const auto &component:relative.split('/')) {
        if (!validName(component)) return {};
        path=QDir(path).filePath(component);
        if (!isOrdinary(path)) return {};
    }
    return path;
}

QFuture<QJsonObject> FileShare::listAsync(const QJsonObject &request) const {
    // Only carry values to the worker. Source and destination files stay on the session thread.
    return QtFuture::makeReadyVoidFuture().then(QtFuture::Launch::Async,[base=root,request]{
        FileShare snapshot;
        snapshot.root=base;
        const auto path=snapshot.resolve(request.value("path").toString());
        if (path.isEmpty()) return error("路径已失效或不在共享范围内");
        return snapshot.list(path,request.value("page").toInt(0));
    });
}

QJsonObject FileShare::list(const QString &folder,int start) const {
    if (!QFileInfo(folder).isDir() || !QFileInfo(folder).isReadable() || start<0) return error("无法读取此目录");
    const auto entries=QDir(folder).entryInfoList(QDir::AllEntries|QDir::NoDotAndDotDot,
                                                QDir::DirsFirst|QDir::Name|QDir::IgnoreCase);
    QJsonArray page;
    int index=start;
    for (; index<entries.size() && page.size()<pageSize; ++index) {
        const auto &entry=entries.at(index);
        if (!validName(entry.fileName()) || !isOrdinary(entry.absoluteFilePath()) || (!entry.isDir() && !entry.isFile())) continue;
        page.append(QJsonObject{{"name",entry.fileName()}, {"dir",entry.isDir()},
                                {"size",entry.isDir()?0:entry.size()}, {"time",stamp(entry)}});
    }
    return {{"root",QDir::toNativeSeparators(root)}, {"entries",page}, {"next",index<entries.size()?index:-1}};
}

QJsonObject FileShare::beginRead(const QString &path) {
    const QFileInfo info(path);
    if (!info.isFile()) return error("源文件已移动或无法读取");
    reset();
    source.setFileName(path);
    if (!source.open(QIODevice::ReadOnly)) return error("无法打开源文件");
    size=source.size();
    modified=stamp(info);
    return {{"size",size}};
}

QJsonObject FileShare::readBlock(qint64 offset) {
    const QFileInfo info(source.fileName());
    if (!source.isOpen() || !isOrdinary(source.fileName()) || !info.isFile() ||
        source.size()!=size || stamp(info)!=modified || offset<0 || offset>size || (source.pos()!=offset && !source.seek(offset))) {
        return error("源文件已变化或无法读取");
    }
    const auto length=qMin(blockSize,size-offset);
    const auto bytes=source.read(length);
    if (bytes.size()!=length) return error("读取文件块失败");
    return {{"data",QString::fromLatin1(bytes.toBase64())},
            {"hash",QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())}};
}

QJsonObject FileShare::makeDirectory(const QString &folder,const QString &name) {
    if (!QFileInfo(folder).isDir() || !validName(name)) return error("目标文件夹名称或位置无效");
    const QDir parent(folder);
    for (int i=0;i<1000;++i) {
        const auto actual=candidate(name,i,true);
        if (parent.mkdir(actual)) return {{"name",actual}};
        if (!QFileInfo::exists(parent.filePath(actual))) break;
    }
    return error("无法创建文件夹，请检查目标权限");
}

QJsonObject FileShare::beginWrite(const QString &folder,const QString &name,qint64 bytes) {
    if (!QFileInfo(folder).isDir() || !validName(name) || bytes<0) return error("目标文件名称、大小或位置无效");
    reset();
    partial=std::make_unique<QTemporaryFile>(QDir(folder).filePath(".remotex-part-XXXXXX"));
    if (!partial->open()) {
        partial.reset();
        return error("无法写入目标目录");
    }
    destination=QDir(folder).filePath(name);
    size=bytes;
    return {};
}

QJsonObject FileShare::writeBlock(const QJsonObject &request) {
    const auto offset=request.value("offset").toInteger(-1);
    const auto encoded=request.value("data").toString().toLatin1();
    if (!partial || offset!=partial->pos() || offset>=size || encoded.size()>4*((blockSize+2)/3))
        return error("文件块序号无效");
    const auto decoded=QByteArray::fromBase64Encoding(encoded,QByteArray::AbortOnBase64DecodingErrors);
    const auto length=qMin(blockSize,size-offset);
    if (!decoded || decoded.decoded.size()!=length ||
        QCryptographicHash::hash(decoded.decoded,QCryptographicHash::Sha256).toHex()!=request.value("hash").toString().toLatin1())
        return error("文件块校验失败");
    if (partial->write(decoded.decoded)!=length) return error("写入失败，请检查磁盘空间和权限");
    return {};
}

QJsonObject FileShare::finishWrite() {
    if (!partial || partial->pos()!=size || !partial->flush()) return error("文件未传完或无法写入磁盘");
    const QFileInfo target(destination);
    for (int i=0;i<1000;++i) {
        const auto actual=candidate(target.fileName(),i,false);
        const auto path=target.dir().filePath(actual);
        if (QFileInfo::exists(path)) continue;
        if (!partial->rename(path)) {
            if (QFileInfo::exists(path)) continue;
            break;
        }
        partial->setAutoRemove(false);
        reset();
        return {{"name",actual}};
    }
    return error("无法在目标目录保存文件");
}

QJsonObject FileShare::execute(const QJsonObject &request) {
    const auto op=request.value("op").toString();
    if (op=="get") return readBlock(request.value("offset").toInteger(-1));
    if (op=="put") return writeBlock(request);
    if (op=="commit") return finishWrite();
    if (op=="close") {reset();return {};}
    const auto path=resolve(request.value("path").toString());
    if (path.isEmpty()) return error("路径已失效或不在共享范围内");
    if (op=="list") return list(path,request.value("page").toInt(0));
    if (op=="read") return beginRead(path);
    const auto name=request.value("name").toString();
    if (op=="mkdir") return makeDirectory(path,name);
    if (op=="write") return beginWrite(path,name,request.value("size").toInteger(-1));
    return error("不支持的文件操作");
}
