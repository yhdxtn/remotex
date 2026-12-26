#include "textclipboard.h"
#include <QScopeGuard>
#include <QWidget>
#include <qt_windows.h>
#include <algorithm>
#include <cstring>

namespace TextClipboard {
// Delayed rendering and EmptyClipboard can synchronously message the owner.
// Check it before taking the exclusive lock, especially on redirected desktops.
static bool ownerReady() {
    const auto owner=GetClipboardOwner();
    return !owner || SendMessageTimeoutW(owner,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK|SMTO_ERRORONEXIT,80,nullptr);
}

Result write(QWidget *owner,const QString &text,std::optional<quint32> expected,quint32 *written) {
    if (!owner || text.isEmpty() || text.contains(QChar::Null) || text.toUtf8().size()>limit)
        return Result::Skipped;
    const auto window=reinterpret_cast<HWND>(owner->winId());
    if (!window) return Result::Failed;

    // Prepare immediate Unicode text before opening the clipboard. Other apps
    // can paste it without calling back into Qt or waiting for the peer.
    QString native=text;
    native.replace("\r\n","\n").replace("\n","\r\n");
    const auto bytes=(native.size()+1)*sizeof(char16_t);
    HGLOBAL block=GlobalAlloc(GMEM_MOVEABLE,bytes);
    if (!block) return Result::Failed;
    auto release=qScopeGuard([&]{if (block) GlobalFree(block);});
    auto destination=GlobalLock(block);
    if (!destination) return Result::Failed;
    std::memcpy(destination,native.utf16(),bytes);
    GlobalUnlock(block);

    {
        if (!ownerReady() || !OpenClipboard(window)) return Result::Busy;
        auto close=qScopeGuard([]{CloseClipboard();});
        if (expected && *expected!=GetClipboardSequenceNumber()) return Result::Skipped;
        if (!EmptyClipboard() || !SetClipboardData(CF_UNICODETEXT,block)) return Result::Failed;
        block=nullptr; // Windows now owns the memory.
    }
    // CloseClipboard may publish synthesized formats and advance the sequence.
    // Do not claim a newer write by another application as our own.
    const auto sequence=GetClipboardSequenceNumber();
    if (written && GetClipboardOwner()==window) *written=sequence;
    return Result::Done;
}

Result read(quint32 expected,QByteArray &utf8,quint32 *rendered) {
    static const UINT excluded=RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static const UINT fileGroup=RegisterClipboardFormatW(L"FileGroupDescriptorW");
    static const UINT uri=RegisterClipboardFormatW(L"UniformResourceLocatorW");
    utf8.clear();
    if (expected!=GetClipboardSequenceNumber()) return Result::Skipped;
    if (!ownerReady()) return Result::Busy;
    QString text;
    {
        // nullptr can reopen a clipboard held with nullptr by another thread in
        // this process. Use a distinct read-only handle for each worker.
        const auto reader=CreateWindowExW(0,L"STATIC",L"",0,0,0,0,0,HWND_MESSAGE,nullptr,nullptr,nullptr);
        if (!reader) return Result::Failed;
        auto destroy=qScopeGuard([reader]{DestroyWindow(reader);});
        if (!OpenClipboard(reader)) return Result::Busy;
        auto close=qScopeGuard([]{CloseClipboard();});
        if (expected!=GetClipboardSequenceNumber() || !IsClipboardFormatAvailable(CF_UNICODETEXT) ||
            IsClipboardFormatAvailable(CF_HDROP) || IsClipboardFormatAvailable(fileGroup) ||
            IsClipboardFormatAvailable(uri) || IsClipboardFormatAvailable(excluded)) return Result::Skipped;
        const auto block=GetClipboardData(CF_UNICODETEXT);
        if (!block) return Result::Failed;
        // The buffer belongs to another application. Bound both the terminator
        // search and the copy, allowing for expansion of LF into CRLF.
        const auto count=std::min<SIZE_T>(GlobalSize(block)/sizeof(wchar_t),2*limit+1);
        const auto data=static_cast<const wchar_t *>(GlobalLock(block));
        if (!data) return Result::Failed;
        auto unlock=qScopeGuard([block]{GlobalUnlock(block);});
        const auto length=wcsnlen_s(data,count);
        if (!length || length==count) return Result::Skipped;
        text=QString::fromWCharArray(data,length);
        if (rendered) *rendered=GetClipboardSequenceNumber();
    }
    auto encoded=text.replace("\r\n","\n").toUtf8();
    if (encoded.size()>limit) return Result::Skipped;
    utf8=std::move(encoded);
    return Result::Done;
}
}
