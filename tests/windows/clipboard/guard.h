#pragma once
#include <windows.h>
#include <cwchar>
#include <string>

inline constexpr wchar_t stationPrefix[] = L"RxClip_";
inline constexpr wchar_t testDesktop[] = L"ClipboardQA";

// Check before Qt starts and on each worker before it touches the clipboard.
inline bool rxIsolatedClipboardStation() {
    wchar_t expected[64] = {};
    DWORD size = GetEnvironmentVariableW(L"RX_TEST_WINDOW_STATION", expected, 64);
    constexpr size_t prefixLength = (sizeof(stationPrefix) / sizeof(wchar_t)) - 1;
    if (size != prefixLength + 32 || wcsncmp(expected, stationPrefix, prefixLength) != 0 ||
        wcsspn(expected + prefixLength, L"0123456789abcdef") != 32) {
        return false;
    }
    STARTUPINFOW startup{};
    GetStartupInfoW(&startup);
    const std::wstring destination = std::wstring(expected) + L"\\" + testDesktop;
    if (!startup.lpDesktop || destination != startup.lpDesktop) {
        return false;
    }
    HWINSTA station = GetProcessWindowStation();
    wchar_t name[128] = {};
    USEROBJECTFLAGS flags{};
    DWORD needed = 0;
    if (!station || !GetUserObjectInformationW(station, UOI_NAME, name, sizeof(name), &needed) ||
        wcscmp(expected, name) || !GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof(flags), &needed) ||
        (flags.dwFlags & WSF_VISIBLE)) {
        return false;
    }
    HDESK desktop = GetThreadDesktop(GetCurrentThreadId());
    return desktop && GetUserObjectInformationW(desktop, UOI_NAME, name, sizeof(name), &needed) &&
           wcscmp(name, testDesktop) == 0;
}
