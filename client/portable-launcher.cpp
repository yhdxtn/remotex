// Static bootstrap for a tidy portable directory. No shell or PATH lookup.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <string>

int WINAPI wWinMain(HINSTANCE,HINSTANCE,PWSTR args,int) {
    wchar_t file[32768];
    const DWORD n=GetModuleFileNameW(nullptr,file,32768);
    if(!n||n>=32768)return 1;
    const std::wstring path(file,n);
    const auto dir=path.substr(0,path.find_last_of(L'\\'))+L"\\App\\bin";
    const auto exe=dir+L"\\RemoteX.exe";
    std::wstring cmd=L"\""+exe+L"\"";
    const bool test=std::wstring(args)==L"--self-test";
    if(test)cmd+=L" --self-test";
    STARTUPINFOW start{};
    start.cb=sizeof(start);
    PROCESS_INFORMATION child{};
    if(!CreateProcessW(exe.c_str(),cmd.data(),nullptr,nullptr,FALSE,0,nullptr,dir.c_str(),&start,&child)){
        if(!test)MessageBoxW(nullptr,L"请完整解压 RemoteX 便携包，再从解压目录启动。",L"RemoteX",MB_ICONERROR);
        return 2;
    }
    CloseHandle(child.hThread);
    DWORD code=0;
    if(test){
        if(WaitForSingleObject(child.hProcess,30000)!=WAIT_OBJECT_0 || !GetExitCodeProcess(child.hProcess,&code))code=3;
    }
    CloseHandle(child.hProcess);
    return static_cast<int>(code);
}
