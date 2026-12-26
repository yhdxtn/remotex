#include "guard.h"
#include "textclipboard.h"
#include <QApplication>
#include <QWidget>
#include <QScopeGuard>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>

using TextClipboard::Result;
using namespace std::chrono_literals;

namespace {
unsigned assertions = 0;
unsigned completed = 0;

struct CheckFailed {};

void check(bool passed, const char *label) {
    ++assertions;
    if (!passed) {
        std::printf("FAIL %s assertion=%u copies=%u\n", label, assertions, completed);
        throw CheckFailed{};
    }
}

quint32 put(QWidget &owner, const QString &text, std::optional<quint32> expected = {}) {
    quint32 sequence = 0;
    check(TextClipboard::write(&owner, text, expected, &sequence) == Result::Done, "write_done");
    check(sequence == GetClipboardSequenceNumber(), "write_sequence");
    return sequence;
}

void expectRead(quint32 sequence, const QByteArray &expected) {
    QByteArray utf8;
    check(TextClipboard::read(sequence, utf8) == Result::Done, "read_done");
    check(utf8 == expected, "read_utf8");
}

void expectNative(const QString &expected) {
    check(OpenClipboard(nullptr), "native_open");
    auto close = qScopeGuard([] { CloseClipboard(); });
    HANDLE block = GetClipboardData(CF_UNICODETEXT);
    const auto bytes = static_cast<SIZE_T>(expected.size() + 1) * sizeof(char16_t);
    check(block && GlobalSize(block) >= bytes, "native_unicode_size");
    const void *data = GlobalLock(block);
    check(data != nullptr, "native_lock");
    auto unlock = qScopeGuard([block] { GlobalUnlock(block); });
    check(std::memcmp(data, expected.utf16(), bytes) == 0, "native_crlf_terminator");
}

void unicodeAndSequences(QWidget &owner) {
    const auto source = QString::fromUtf8("中한🌐 e\u0301\r\n東京\nالعربية\n");
    const auto first = put(owner, source);
    expectNative(QString::fromUtf8("中한🌐 e\u0301\r\n東京\r\nالعربية\r\n"));
    expectRead(first, QByteArray("中한🌐 e\u0301\n東京\nالعربية\n"));
    const auto latest = put(owner, QStringLiteral("newer"), first);
    check(first != latest, "copy_advances_sequence");
    check(TextClipboard::write(&owner, QStringLiteral("obsolete"), first) == Result::Skipped, "stale_write_rejected");
    check(GetClipboardSequenceNumber() == latest, "stale_write_preserves_sequence");
    QByteArray stale("previous");
    check(TextClipboard::read(first, stale) == Result::Skipped && stale.isEmpty(), "stale_read_rejected");
    expectRead(latest, "newer");
    expectRead(put(owner, QStringLiteral("fresh"), latest), "fresh");
    std::puts("PASS unicode_native_crlf_utf8_lf stale_and_fresh_sequences");
}

void nativeEditCopyPaste(QWidget &owner) {
    check(rxIsolatedClipboardStation(), "native_edit_isolation");
    const auto parent = reinterpret_cast<HWND>(owner.winId());
    constexpr DWORD style = WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL;
    constexpr wchar_t original[] = L"来自原生控件\r\n第二行";
    const auto instance = GetModuleHandleW(nullptr);
    HWND source = CreateWindowExW(0, L"EDIT", original, style, 0, 0, 360, 80, parent, nullptr, instance, nullptr);
    HWND target = CreateWindowExW(0, L"EDIT", L"", style, 0, 90, 360, 80, parent, nullptr, instance, nullptr);
    auto cleanup = qScopeGuard([&] {
        if (target) DestroyWindow(target);
        if (source) DestroyWindow(source);
    });
    check(source && target, "native_edit_create");

    const auto previous = GetClipboardSequenceNumber();
    SendMessageW(source, EM_SETSEL, 0, -1);
    SendMessageW(source, WM_COPY, 0, 0);
    check(previous != GetClipboardSequenceNumber(), "native_edit_copy");
    SendMessageW(target, WM_PASTE, 0, 0);
    wchar_t pasted[128]{};
    check(GetWindowTextW(target, pasted, 128) > 0 && wcscmp(pasted, original) == 0, "native_edit_paste");
    expectRead(GetClipboardSequenceNumber(), QByteArray("来自原生控件\n第二行"));

    put(owner, QString::fromUtf8("来自 RemoteX\n剪贴板回传"), GetClipboardSequenceNumber());
    SendMessageW(source, EM_SETSEL, 0, -1);
    SendMessageW(source, WM_PASTE, 0, 0);
    check(GetWindowTextW(source, pasted, 128) > 0 && wcscmp(pasted, L"来自 RemoteX\r\n剪贴板回传") == 0,
          "remotex_to_native_edit");
    std::puts("PASS native_edit_copy_paste edit_to_remotex remotex_to_edit");
}

void rapidCopies(QWidget &owner) {
    quint32 previous = GetClipboardSequenceNumber();
    for (unsigned i = 0; i < 1000; ++i) {
        const QString text = QString::fromUtf8("测试🌐\n") + QString::number(i);
        const auto sequence = put(owner, text, previous);
        check(previous != sequence, "rapid_sequence_advanced");
        expectRead(sequence, text.toUtf8());
        previous = sequence;
        ++completed;
    }
    std::printf("PASS rapid_copies=%u\n", completed);
}

// Win32 events keep the QA binary compatible with the portable VC runtime.
struct ClipboardGate {
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    bool acquired = false;

    ~ClipboardGate() {
        if (release) CloseHandle(release);
        if (ready) CloseHandle(ready);
    }
    void notify(bool ok) {
        acquired = ok;
        SetEvent(ready);
    }
    void finish(std::thread &worker) {
        if (worker.joinable()) {
            SetEvent(release);
            worker.join();
        }
    }
    bool waitReady() {
        return WaitForSingleObject(ready, 5000) == WAIT_OBJECT_0 && acquired;
    }
};

void contention(QWidget &owner) {
    const quint32 previous = put(owner, QStringLiteral("preserved"));
    ClipboardGate gate;
    check(gate.ready && gate.release, "contention_events");
    bool closed = false;
    std::thread competitor([&] {
        const bool opened = rxIsolatedClipboardStation() && OpenClipboard(nullptr);
        gate.notify(opened);
        if (!opened) return;
        WaitForSingleObject(gate.release, 5000);
        closed = CloseClipboard() != 0;
    });
    auto join = qScopeGuard([&] { gate.finish(competitor); });
    check(gate.waitReady(), "open_from_isolated_second_thread");
    QByteArray result("previous");
    const auto read = TextClipboard::read(previous, result);
    const auto write = TextClipboard::write(&owner, QStringLiteral("busy"), previous);
    gate.finish(competitor);
    if (!closed || read != Result::Busy || write != Result::Busy) {
        std::printf("contention closed=%d read=%d write=%d seqdiff=%lu\n", closed,
                    int(read), int(write), GetClipboardSequenceNumber() - previous);
    }
    check(closed, "competing_thread_closed");
    check(read == Result::Busy && result.isEmpty(), "busy_read");
    check(write == Result::Busy, "busy_write");
    check(GetClipboardSequenceNumber() == previous, "busy_preserves_sequence");
    expectRead(previous, "preserved");
    expectRead(put(owner, QStringLiteral("released"), previous), "released");
    std::puts("PASS busy_read busy_write recovered_after_close");
}

// Feed data from an independent Win32 producer to exercise the read-side limit.
void rawText(QWidget &owner, const QString &value) {
    const auto bytes = static_cast<SIZE_T>(value.size() + 1) * sizeof(char16_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    check(memory != nullptr, "raw_allocation");
    auto freeBlock = qScopeGuard([&] { if (memory) GlobalFree(memory); });
    void *dest = GlobalLock(memory);
    check(dest != nullptr, "raw_lock");
    std::memcpy(dest, value.utf16(), bytes);
    GlobalUnlock(memory);
    check(OpenClipboard(reinterpret_cast<HWND>(owner.winId())), "raw_open");
    auto close = qScopeGuard([] { CloseClipboard(); });
    check(EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory), "raw_publish");
    memory = nullptr;
}

void bounds(QWidget &owner) {
    const QString exact(TextClipboard::limit, QChar('\n'));
    const auto previous = put(owner, exact);
    expectRead(previous, exact.toUtf8());
    const QString tooLong(TextClipboard::limit / 3 + 1, QChar(0x4e2d));
    const QString embeddedNull = QStringLiteral("start") + QChar::Null + QStringLiteral("end");
    check(TextClipboard::write(&owner, tooLong) == Result::Skipped, "write_over_utf8_limit");
    check(TextClipboard::write(&owner, embeddedNull) == Result::Skipped, "write_embedded_nul");
    check(TextClipboard::write(&owner, QString()) == Result::Skipped, "write_empty");
    check(GetClipboardSequenceNumber() == previous, "invalid_input_preserves_sequence");
    expectRead(previous, exact.toUtf8());
    for (const auto &invalid : {tooLong, QString()}) {
        rawText(owner, invalid);
        QByteArray data("previous");
        check(TextClipboard::read(GetClipboardSequenceNumber(), data) == Result::Skipped && data.isEmpty(),
              "read_oversized_or_empty");
    }
    std::puts("PASS limit_exact write_over_limit embedded_nul empty read_over_limit");
}

std::atomic<unsigned> renderRequests{};

LRESULT CALLBACK delayedProc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_RENDERFORMAT) {
        ++renderRequests;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, w, l);
}

void delayedOwner(QWidget &owner) {
    // Release the QWidget owner on its own thread before the worker takes over.
    // Otherwise WM_DESTROYCLIPBOARD can synchronously wait for the blocked GUI thread.
    check(OpenClipboard(nullptr), "release_qt_owner_open");
    const bool cleared = EmptyClipboard() != 0;
    check(CloseClipboard() && cleared, "release_qt_owner");
    ClipboardGate gate;
    check(gate.ready && gate.release, "delayed_events");
    std::thread competitor([&] {
        if (!rxIsolatedClipboardStation()) {
            gate.notify(false);
            return;
        }
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = delayedProc;
        cls.lpszClassName = L"RxIsolatedDelayedClipboard";
        if (!RegisterClassW(&cls)) {
            gate.notify(false);
            return;
        }
        auto cleanup = qScopeGuard([&] { UnregisterClassW(cls.lpszClassName, cls.hInstance); });
        HWND win = CreateWindowExW(0, cls.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                   nullptr, cls.hInstance, nullptr);
        if (!win) {
            gate.notify(false);
            return;
        }
        auto destroy = qScopeGuard([&] { DestroyWindow(win); });
        if (!OpenClipboard(win)) {
            gate.notify(false);
            return;
        }
        const bool emptied = EmptyClipboard();
        if (emptied) SetClipboardData(CF_UNICODETEXT, nullptr);
        const bool published = emptied && IsClipboardFormatAvailable(CF_UNICODETEXT);
        const bool closed = CloseClipboard() != 0;
        gate.notify(published && closed);
        if (!published || !closed) return;
        // No message dispatch during this interval. A regression must still unblock.
        WaitForSingleObject(gate.release, 2500);
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        if (OpenClipboard(win)) {
            EmptyClipboard();
            CloseClipboard();
        }
    });
    auto join = qScopeGuard([&] { gate.finish(competitor); });
    check(gate.waitReady(), "delayed_owner_ready");
    QByteArray data("previous");
    const auto start = std::chrono::steady_clock::now();
    const auto result = TextClipboard::read(GetClipboardSequenceNumber(), data);
    const auto elapsed = std::chrono::steady_clock::now() - start;
    gate.finish(competitor);
    check(elapsed < 1500ms, "unresponsive_owner_bounded");
    check(renderRequests.load() == 0, "unresponsive_owner_no_render_request");
    check(result == Result::Busy && data.isEmpty(), "unresponsive_owner_guard");
    expectRead(put(owner, QStringLiteral("recovered")), "recovered");
    std::puts("PASS delayed_owner_bounded render_requests=0 recovered");
}
} // namespace

int main(int argc, char **argv) {
    if (!rxIsolatedClipboardStation()) {
        std::puts("FAIL isolated_station_before_qt");
        return 125;
    }
    const bool delayed = argc == 2 && !std::strcmp(argv[1], "--delayed");
    if (argc != 1 && !delayed) return 2;
    try {
        QApplication app(argc, argv);
        check(rxIsolatedClipboardStation(), "isolated_station_after_qt");
        QWidget owner;
        check(owner.winId() != 0 && rxIsolatedClipboardStation(), "isolated_owner_window");
        unicodeAndSequences(owner);
        nativeEditCopyPaste(owner);
        rapidCopies(owner);
        contention(owner);
        bounds(owner);
        if (delayed) delayedOwner(owner);
        std::printf("PASS assertions=%u copies=%u delayed=%d\n", assertions, completed, delayed);
        return 0;
    } catch (const CheckFailed &) {
        return 1;
    }
}
