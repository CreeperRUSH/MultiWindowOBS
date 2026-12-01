// SPDX-License-Identifier: GPL-2.0-or-later
// Development-only, out-of-process evidence capture. Never loaded by OBS.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <limits>

namespace {
namespace fs = std::filesystem;
struct Handle {
    HANDLE value{};
    explicit Handle(HANDLE h) : value(h) {}
    ~Handle() { if(value && value!=INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&)=delete;
    Handle& operator=(const Handle&)=delete;
    explicit operator bool() const { return value && value!=INVALID_HANDLE_VALUE; }
};
[[noreturn]] void win_error(const char *operation) {
    const auto code=GetLastError();
    throw std::runtime_error(std::string(operation)+": Windows error "+std::to_string(code));
}
void require(bool ok,const char *message) { if(!ok) throw std::runtime_error(message); }
std::string utc_now() {
    SYSTEMTIME t{}; GetSystemTime(&t);
    char text[64]{};
    sprintf_s(text,"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    return text;
}
DWORD parse_pid(const wchar_t *text) {
    std::wstring value(text);
    require(!value.empty() && value.find_first_not_of(L"0123456789")==std::wstring::npos,"PID must be a positive decimal integer");
    const auto number=std::stoull(value);
    require(number>0 && number<=std::numeric_limits<DWORD>::max(),"PID outside supported range");
    return static_cast<DWORD>(number);
}
void inspect_dump(const fs::path &path,std::ostream &report) {
    Handle file(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr));
    if(!file) win_error("Open dump for verification");
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(file.value,&size)) win_error("Get dump size");
    Handle mapping(CreateFileMappingW(file.value,nullptr,PAGE_READONLY,0,0,nullptr));
    if(!mapping) win_error("Map dump");
    struct View {
        void *p{};
        ~View() { if(p) UnmapViewOfFile(p); }
    } view{MapViewOfFile(mapping.value,FILE_MAP_READ,0,0,0)};
    if(!view.p) win_error("Read dump");
    MINIDUMP_DIRECTORY *directory=nullptr;
    void *stream=nullptr; ULONG bytes=0;
    require(MiniDumpReadDumpStream(view.p,ThreadListStream,&directory,&stream,&bytes)!=FALSE,"Dump lacks thread list");
    const auto threads=static_cast<MINIDUMP_THREAD_LIST*>(stream);
    require(bytes>=sizeof(ULONG) && threads->NumberOfThreads>0,"Dump has no threads");
    const ULONG thread_count=threads->NumberOfThreads;
    ULONG stacks=0,contexts=0;
    for(ULONG i=0;i<thread_count;++i) {
        stacks+=threads->Threads[i].Stack.Memory.DataSize>0?1u:0u;
        contexts+=threads->Threads[i].ThreadContext.DataSize>0?1u:0u;
    }
    require(stacks>0 && contexts>0,"Dump lacks thread stacks or CPU contexts");
    require(MiniDumpReadDumpStream(view.p,ModuleListStream,&directory,&stream,&bytes)!=FALSE,"Dump lacks modules");
    const ULONG modules=static_cast<MINIDUMP_MODULE_LIST*>(stream)->NumberOfModules;
    require(modules>0,"Dump has no modules");
    require(MiniDumpReadDumpStream(view.p,ThreadInfoListStream,&directory,&stream,&bytes)!=FALSE,"Dump lacks thread timing information");
    report<<"bytes="<<size.QuadPart<<" threads="<<thread_count<<" stacks="<<stacks
          <<" contexts="<<contexts<<" modules="<<modules<<" structural_check=passed\n";
    require(stacks==thread_count && contexts==thread_count,"Some thread stacks/contexts are missing; keep dump but evidence is partial");
}
void collect(DWORD pid,const fs::path &directory) {
    require(pid!=GetCurrentProcessId(),"Use a separate process; self-dumping is not supported");
    // Keep one process handle across samples: a reused PID cannot switch targets.
    Handle process(OpenProcess(PROCESS_QUERY_INFORMATION|PROCESS_VM_READ|PROCESS_DUP_HANDLE|SYNCHRONIZE,FALSE,pid));
    if(!process) win_error("Open target process (no automatic elevation)");
    require(WaitForSingleObject(process.value,0)==WAIT_TIMEOUT,"Target has already exited");
    FILETIME created{},exited{},kernel{},user{};
    if(!GetProcessTimes(process.value,&created,&exited,&kernel,&user)) win_error("Read process identity");
    const auto output=fs::absolute(directory);
    require(fs::create_directory(output),"Output directory must be new and its parent must exist");
    std::ofstream report(output/"capture.txt");
    require(bool(report),"Cannot create capture report");
    report<<"pid="<<pid<<" process_created_filetime="<<((static_cast<unsigned long long>(created.dwHighDateTime)<<32)|created.dwLowDateTime)<<"\n"
          <<"Full process memory is NOT requested. Stacks, handles and indirect memory can still contain private data.\n"
          <<"This is evidence collection, not a diagnosis. A successful dump does not prove a deadlock.\n";
    report.flush();
    constexpr auto flags=static_cast<MINIDUMP_TYPE>(MiniDumpWithHandleData|MiniDumpWithUnloadedModules|
        MiniDumpWithIndirectlyReferencedMemory|MiniDumpWithProcessThreadData|MiniDumpWithFullMemoryInfo|MiniDumpWithThreadInfo);
    for(unsigned sample=1;sample<=2;++sample) {
        if(sample>1) require(WaitForSingleObject(process.value,2000)==WAIT_TIMEOUT,"Target exited between samples; first dump retained");
        const auto path=output/(L"snapshot-"+std::to_wstring(sample)+L".dmp");
        report<<"sample="<<sample<<" begin_utc="<<utc_now()<<"\n"; report.flush();
        std::wcout<<L"Saving "<<path<<std::endl;
        {
            Handle file(CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr));
            if(!file) win_error("Create dump");
            // SDK declaration and DbgHelp import library; no DLL export scraping,
            // injection, remote thread, debugging attachment or process termination.
            if(!MiniDumpWriteDump(process.value,pid,file.value,flags,nullptr,nullptr,nullptr)) win_error("MiniDumpWriteDump");
        }
        inspect_dump(path,report);
        report<<"sample="<<sample<<" end_utc="<<utc_now()<<"\n"; report.flush();
    }
    report<<"capture_complete=true\n"; report.close();
    require(bool(report),"Could not finish capture report");
    std::cout<<"PASS: two verified thread dumps saved; target was not terminated.\n";
}
int test_child(const wchar_t *ready_name,const wchar_t *stop_name) {
    Handle ready(OpenEventW(EVENT_MODIFY_STATE,FALSE,ready_name));
    Handle stop(OpenEventW(SYNCHRONIZE,FALSE,stop_name));
    if(!ready || !stop) return 4;
    SetThreadDescription(GetCurrentThread(),L"AMWC diagnostic blocked fixture");
    if(!SetEvent(ready.value)) return 5;
    return WaitForSingleObject(stop.value,30000)==WAIT_OBJECT_0?0:6;
}
void self_test(const fs::path &parent) {
    const auto suffix=std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    const auto ready_name=L"Local\\AMWC.Dump.Ready."+suffix, stop_name=L"Local\\AMWC.Dump.Stop."+suffix;
    Handle ready(CreateEventW(nullptr,TRUE,FALSE,ready_name.c_str()));
    Handle stop(CreateEventW(nullptr,TRUE,FALSE,stop_name.c_str()));
    if(!ready || !stop) win_error("Create fixture events");
    wchar_t executable[32768]{};
    const DWORD length=GetModuleFileNameW(nullptr,executable,32768);
    require(length>0 && length<32768,"Cannot locate diagnostic executable");
    std::wstring command=L"\""+std::wstring(executable)+L"\" --test-child "+ready_name+L" "+stop_name;
    STARTUPINFOW startup{}; startup.cb=sizeof(startup); PROCESS_INFORMATION pi{};
    if(!CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&pi)) win_error("Start blocked fixture");
    Handle process(pi.hProcess),thread(pi.hThread);
    try {
        require(WaitForSingleObject(ready.value,5000)==WAIT_OBJECT_0,"Fixture did not become ready");
        require(fs::is_directory(parent),"Self-test parent directory does not exist");
        collect(pi.dwProcessId,parent/(L"dump-self-test-"+suffix));
        require(WaitForSingleObject(process.value,0)==WAIT_TIMEOUT,"Dump collection terminated the fixture");
        SetEvent(stop.value);
        require(WaitForSingleObject(process.value,5000)==WAIT_OBJECT_0,"Fixture did not resume and exit");
        DWORD exit_code=1; GetExitCodeProcess(process.value,&exit_code);
        require(exit_code==0,"Fixture exited with failure");
        std::cout<<"PASS: blocked thread captured twice and resumed after collection.\n";
    } catch(...) { SetEvent(stop.value); WaitForSingleObject(process.value,5000); throw; }
}
}
int wmain(int argc,wchar_t **argv) {
    try {
        if(argc==4 && std::wstring(argv[1])==L"--test-child") return test_child(argv[2],argv[3]);
        if(argc==3 && std::wstring(argv[1])==L"--self-test") { self_test(argv[2]); return 0; }
        if(argc!=3) {
            std::cerr<<"Usage: amwc-hang-dump <PID> <NEW output directory>\n"
                       "       amwc-hang-dump --self-test <existing parent directory>\n"
                       "Run while frozen, before closing OBS. Dumps stay local and may contain private data.\n";
            return 2;
        }
        collect(parse_pid(argv[1]),argv[2]); return 0;
    } catch(const std::exception &e) { std::cerr<<"FAIL: "<<e.what()<<"\n"; return 1; }
}
