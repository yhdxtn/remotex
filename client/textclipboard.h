#pragma once

#include <QByteArray>
#include <QString>
#include <optional>

class QWidget;

namespace TextClipboard {
inline constexpr qsizetype limit=64*1024;
#ifdef Q_OS_LINUX
quint32 sequence();
bool interactive();
#endif
enum class Result { Done, Busy, Skipped, Failed };

// A pending transfer must never replace a newer copy made by the user.
Result write(QWidget *owner,const QString &text,std::optional<quint32> expected={},quint32 *written=nullptr);
Result read(quint32 expected,QByteArray &utf8,quint32 *rendered=nullptr);
}
