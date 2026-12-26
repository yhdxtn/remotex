#include "guard.h"
#include <bcrypt.h>
#include <cstdio>
#include <vector>

static int failure(const char* step) {
    const DWORD error = GetLastError();
    std::fprintf(stderr, "isoclip: %s failed (Win32 %lu)\n", step, error);
    return 125;
}

// The only handles explicitly inherited by the child are redirected standard I/O.
static int launch(const wchar_t* program, std::wstring command, std::wstring desktop) {
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.lpDesktop = desktop.data();
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               &sa, OPEN_EXISTING, 0, nullptr);
    if (input == INVALID_HANDLE_VALUE) return failure("NUL");
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, &sa, 0) || !SetHandleInformation(reader, HANDLE_FLAG_INHERIT, 0))
        return failure("output pipe");
    startup.StartupInfo.hStdInput = input;
    startup.StartupInfo.hStdOutput = writer;
    startup.StartupInfo.hStdError = writer;
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<unsigned char> buffer(bytes);
    startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(buffer.data());
    HANDLE inherited[] = {input, writer};
    if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes) ||
        !UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                   inherited, sizeof(inherited), nullptr, nullptr))
        return failure("handle list");
    PROCESS_INFORMATION proc{};
    BOOL launched = CreateProcessW(program, command.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr, nullptr,
                                   &startup.StartupInfo, &proc);
    const DWORD launchError = GetLastError();
    DeleteProcThreadAttributeList(startup.lpAttributeList);
    CloseHandle(input);
    CloseHandle(writer);
    if (!launched) {
        CloseHandle(reader);
        SetLastError(launchError);
        return failure("CreateProcessW");
    }
    CloseHandle(proc.hThread);
    char output[4096];
    DWORD count = 0;
    while (ReadFile(reader, output, sizeof(output), &count, nullptr) && count) {
        DWORD written = 0;
        WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), output, count, &written, nullptr);
    }
    CloseHandle(reader);
    DWORD status = 125;
    if (WaitForSingleObject(proc.hProcess, INFINITE) != WAIT_OBJECT_0 ||
        !GetExitCodeProcess(proc.hProcess, &status)) return failure("test completion");
    CloseHandle(proc.hProcess);
    return static_cast<int>(status);
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2 || argc > 3 || wcschr(argv[1], L'"') ||
        (argc == 3 && wcscmp(argv[2], L"--delayed"))) {
        std::fprintf(stderr, "usage: isoclip.exe <testclip.exe> [--delayed]\n");
        return 2;
    }
    BYTE random[16];
    if (BCryptGenRandom(nullptr, random, sizeof(random), BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0)
        return 125;
    std::wstring name = stationPrefix;
    for (BYTE value : random) {
        constexpr wchar_t hex[] = L"0123456789abcdef";
        name.push_back(hex[value >> 4]);
        name.push_back(hex[value & 15]);
    }
    // CWF_CREATE_ONLY rejects any existing station. No pre-existing desktop is opened.
    HWINSTA station = CreateWindowStationW(name.c_str(), CWF_CREATE_ONLY,
        WINSTA_CREATEDESKTOP | WINSTA_ACCESSCLIPBOARD | WINSTA_READATTRIBUTES |
        WINSTA_ACCESSGLOBALATOMS | WINSTA_ENUMDESKTOPS, nullptr);
    if (!station) return failure("CreateWindowStationW");
    USEROBJECTFLAGS flags{};
    DWORD needed = 0;
    if (!GetUserObjectInformationW(station, UOI_FLAGS, &flags, sizeof(flags), &needed))
        return failure("station flags");
    if (flags.dwFlags & WSF_VISIBLE) return 125;
    if (!SetProcessWindowStation(station)) return failure("SetProcessWindowStation");
    HDESK desk = CreateDesktopW(testDesktop, nullptr, nullptr, 0,
                               DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    if (!desk) return failure("CreateDesktopW");
    if (!SetThreadDesktop(desk)) return failure("SetThreadDesktop");
    if (!SetEnvironmentVariableW(L"RX_TEST_WINDOW_STATION", name.c_str()))
        return failure("station environment");
    // The launcher retains its station and desktop until all its tests finish.
    std::wstring command = std::wstring(L"\"") + argv[1] + L"\"";
    if (argc == 3) command += L" --delayed";
    return launch(argv[1], command, name + L"\\" + testDesktop);
}
