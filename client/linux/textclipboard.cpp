#include "../textclipboard.h"
#include <QClipboard>
#include <QGuiApplication>
#include <QMimeData>
#include <QScopeGuard>
#include <systemd/sd-bus.h>

namespace TextClipboard {
quint32 sequence() {
    static quint32 revision=1;
    static const auto registration=QObject::connect(QGuiApplication::clipboard(),&QClipboard::dataChanged,
                                                    [] { ++revision; });
    return revision;
}

bool interactive() {
    sd_bus *bus=nullptr;
    if (sd_bus_default_system(&bus)<0) return false;
    auto close=qScopeGuard([bus]{sd_bus_unref(bus);});
    constexpr auto iface="org.freedesktop.login1.Session";
    constexpr auto path="/org/freedesktop/login1/session/auto";
    auto property=[&](const char *name, int &value) {
        return sd_bus_get_property_trivial(bus,"org.freedesktop.login1",path,iface,name,
                                           nullptr,'b',&value)>=0;
    };
    int active=0,locked=1;
    return property("Active",active) && active && property("LockedHint",locked) && !locked;
}

Result write(QWidget *,const QString &text,std::optional<quint32> expected,quint32 *written) {
    if (text.isEmpty() || text.contains(QChar::Null) || text.toUtf8().size()>limit ||
        (expected && *expected!=sequence())) return Result::Skipped;
    auto *clipboard=QGuiApplication::clipboard();
    clipboard->setText(text);
    if (!clipboard->ownsClipboard()) return Result::Busy;
    if (written) *written=sequence();
    return Result::Done;
}

Result read(quint32 expected,QByteArray &utf8,quint32 *rendered) {
    utf8.clear();
    auto *clipboard=QGuiApplication::clipboard();
    if (expected!=sequence() || clipboard->ownsClipboard()) return Result::Skipped;
    const auto *mime=clipboard->mimeData();
    if (!mime || !mime->hasText() || mime->hasUrls() || mime->hasFormat("x-kde-passwordManagerHint") ||
        mime->hasFormat("application/x-keepassxc")) return Result::Skipped;
    auto data=mime->text().replace("\r\n","\n").toUtf8();
    if (expected!=sequence() || data.isEmpty() || data.size()>limit || data.contains(char(0))) return Result::Skipped;
    if (rendered) *rendered=expected;
    utf8=std::move(data);
    return Result::Done;
}
}
