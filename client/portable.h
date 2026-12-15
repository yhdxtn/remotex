#pragma once
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QSettings>
#include <QSysInfo>
#include <QTemporaryFile>
#include <QTemporaryDir>

namespace portable {
inline QString root() {
    return QDir::cleanPath(QCoreApplication::applicationDirPath()+"/../..");
}
inline QString config() {
    const auto key=QSysInfo::machineUniqueId()+'\n'+QSysInfo::machineHostName().toUtf8()+'\n'+QDir::homePath().toUtf8();
    const auto suffix=QString::fromLatin1(QCryptographicHash::hash(key,QCryptographicHash::Sha256).toHex().left(24));
    return root()+"/Data/RemoteX-"+suffix+".ini";
}
inline bool writable() {
    const auto data=QFileInfo(config()).absolutePath();
    if(!QDir().mkpath(data))return false;
    QTemporaryFile test(data+"/.rx-XXXXXX");
    return test.open();
}
inline QString command() {
    return "\""+QDir::toNativeSeparators(QCoreApplication::applicationFilePath())+"\" \"%1\"";
}
inline bool owned(QSettings &classes) {
    return classes.value("remotex/RemoteXPortable").toString()=="1"
        && classes.value("remotex/shell/open/command/Default").toString().compare(command(),Qt::CaseInsensitive)==0;
}
inline bool updateProtocol(QSettings &classes,bool enable) {
    if(enable) {
        if(classes.childGroups().contains("remotex",Qt::CaseInsensitive))return false;
        classes.setValue("remotex/Default","URL:RemoteX Portable");
        classes.setValue("remotex/RemoteXPortable","1");
        classes.setValue("remotex/URL Protocol",QString(""));
        classes.setValue("remotex/shell/open/command/Default",command());
    }else{
        if(!owned(classes))return false;
        classes.remove("remotex");
    }
    classes.sync();
    return classes.status()==QSettings::NoError && owned(classes)==enable;
}
inline bool testSettings() {
    QTemporaryDir temp;
    if(!temp.isValid())return false;
    QSettings store(temp.filePath("protocol.ini"),QSettings::IniFormat);
    if(!updateProtocol(store,true)||!updateProtocol(store,false))return false;
    store.setValue("remotex/shell/open/command/Default","other application");
    return !updateProtocol(store,true)&&!updateProtocol(store,false);
}
}
