// SPDX-License-Identifier: GPL-2.0-or-later
// Silent diagnostic: isolate worker-thread resource lifetime from OBS/WGC.
#include "windows-tracker.hpp"
#include <dwmapi.h>
#include <objbase.h>
#include <iostream>
#include <string>
#include <thread>
#include <algorithm>
uint64_t tracker_wait_count();
uint64_t tracker_process_checks();
uint64_t tracker_geometry_queries();
uint64_t tracker_z_queries();
uint64_t tracker_cursor_reads();
uint64_t tracker_path_queries();
uint64_t tracker_title_queries();
uint64_t tracker_class_queries();
static int storm_child(const std::wstring &event_name,bool quiet=false,bool visible=false) {
    HANDLE stop=OpenEventW(SYNCHRONIZE,FALSE,event_name.c_str()); if(!stop) return 2;
    WNDCLASSW wc{}; wc.hInstance=GetModuleHandleW(nullptr); wc.lpfnWndProc=DefWindowProcW; wc.lpszClassName=L"AMWC.TrackerStorm";
    RegisterClassW(&wc); auto window=CreateWindowW(wc.lpszClassName,(event_name+(quiet?L".target":L"")).c_str(),WS_OVERLAPPEDWINDOW,30,30,300,200,nullptr,nullptr,wc.hInstance,nullptr);
    if(!window) { CloseHandle(stop); return 2; }
    std::vector<HWND> extra;
    if(visible) {
        ShowWindow(window,SW_SHOWNOACTIVATE);
        for(unsigned n=0;n<7;++n) {
            auto w=CreateWindowW(wc.lpszClassName,L"AMWC same-process fixture",WS_OVERLAPPEDWINDOW,
                60+int(n)*12,60+int(n)*12,200,150,nullptr,nullptr,wc.hInstance,nullptr);
            if(w) { extra.push_back(w); ShowWindow(w,SW_SHOWNOACTIVATE); }
        }
    }
    const auto end=GetTickCount64()+15000;
    while(WaitForSingleObject(stop,0)==WAIT_TIMEOUT && GetTickCount64()<end) {
        if(!quiet) for(unsigned n=0;n<100;++n) NotifyWinEvent(n%2?EVENT_OBJECT_LOCATIONCHANGE:EVENT_OBJECT_FOCUS,window,OBJID_WINDOW,CHILDID_SELF);
        MSG msg{}; while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
        Sleep(2);
    }
    for(auto w:extra) DestroyWindow(w);
    DestroyWindow(window); CloseHandle(stop); return 0;
}
static int storm(bool unrelated=false,bool revoke=false,bool idle=false,bool offdisplay_cursor=false,bool hidden_cursor=false,bool metadata=false) {
    const auto name=L"Local\\AMWC.TrackerStorm."+std::to_wstring(GetCurrentProcessId());
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,name.c_str()); if(!stop) return 2;
    wchar_t executable[32768]{}; GetModuleFileNameW(nullptr,executable,32768);
    auto command=L"\""+std::wstring(executable)+(hidden_cursor?L"\" --quiet-child ":idle?L"\" --visible-child ":L"\" --storm-child ")+name;
    STARTUPINFOW startup{}; startup.cb=sizeof(startup); PROCESS_INFORMATION process{};
    if(!CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)) { CloseHandle(stop); return 2; }
    PROCESS_INFORMATION quiet{};
    if(unrelated) {
        auto quiet_command=L"\""+std::wstring(executable)+L"\" --quiet-child "+name;
        if(!CreateProcessW(executable,quiet_command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&quiet)) {
            SetEvent(stop); WaitForSingleObject(process.hProcess,5000);
            CloseHandle(process.hThread); CloseHandle(process.hProcess); CloseHandle(stop); return 2;
        }
    }
    const auto title=name+((unrelated || idle)?L".target":L"");
    HWND hwnd=nullptr; for(unsigned i=0;i<300 && !hwnd;++i) { hwnd=FindWindowW(L"AMWC.TrackerStorm",title.c_str()); Sleep(10); }
    amwc::Window window; int result=1;
    if(hwnd && amwc::inspect(hwnd,window)) {
        const auto waits_before=tracker_wait_count(),opens_before=tracker_process_checks();
        const auto paths_before=tracker_path_queries(),titles_before=tracker_title_queries(),classes_before=tracker_class_queries(),geometry_before=tracker_geometry_queries();
        amwc::Tracker tracker; amwc::Target target; target.hwnd=hwnd; target.process=window.process;
        const auto cursor_before=tracker_cursor_reads();
        if(offdisplay_cursor) target.monitor=L"AMWC intentionally missing test display";
        if(offdisplay_cursor || hidden_cursor) tracker.enable_cursor(true);
        tracker.configure(target);
        uint64_t previous=0,maximum_age=0; unsigned publications=0; std::shared_ptr<const amwc::Snapshot> first;
        const auto end=GetTickCount64()+3000;
        while(GetTickCount64()<end) {
            auto snapshot=tracker.snapshot_shared();
            if(snapshot->identity_valid) {
                if(!first) first=snapshot;
                if(snapshot->published_ms!=previous) { ++publications; previous=snapshot->published_ms; }
                maximum_age=std::max<uint64_t>(maximum_age,GetTickCount64()-snapshot->published_ms);
            }
            Sleep(5);
        }
        const auto wait_count=tracker_wait_count()-waits_before,open_count=tracker_process_checks()-opens_before;
        bool idle_efficient=true;
        if(idle) {
            if(hidden_cursor) {
                const auto queries=tracker_geometry_queries()-geometry_before;
                std::cout<<"HIDDEN_GEOMETRY queries="<<queries<<"\n";
                idle_efficient=queries==0;
            }
            idle_efficient=idle_efficient && wait_count<=10 && open_count<=12 && tracker.snapshot_shared()->windows.size()>=(hidden_cursor?1u:8u);
            std::cout<<"IDLE_WORK waits="<<wait_count<<" process_opens="<<open_count<<" fixture_windows="<<tracker.snapshot_shared()->windows.size()<<"\n";
            if(offdisplay_cursor || hidden_cursor) {
                const auto reads=tracker_cursor_reads()-cursor_before;
                std::cout<<(hidden_cursor?"HIDDEN_CURSOR reads=":"OFFDISPLAY_CURSOR reads=")<<reads<<" waits="<<wait_count<<"\n";
                idle_efficient=idle_efficient && reads==0;
                target.monitor.clear();
                if(hidden_cursor) ShowWindow(hwnd,SW_SHOWNOACTIVATE);
            } else target.monitor=L"AMWC intentionally missing test display";
            const auto edit=GetTickCount64(); tracker.configure(target);
            while(tracker.snapshot_shared()->target.monitor!=target.monitor && GetTickCount64()-edit<500) Sleep(5);
            const bool updated=tracker.snapshot_shared()->target.monitor==target.monitor;
            std::cout<<"CONFIG_WAKE elapsed_ms="<<GetTickCount64()-edit<<" updated="<<updated<<"\n";
            idle_efficient=idle_efficient && updated;
            if(offdisplay_cursor || hidden_cursor) {
                const auto before_resume=tracker_cursor_reads();
                Sleep(550);
                const auto resumed=tracker_cursor_reads()-before_resume;
                std::cout<<"CURSOR_RESUME reads="<<resumed<<"\n";
                idle_efficient=idle_efficient && resumed>=3;
            }
        }
        if(metadata) {
            const auto paths=tracker_path_queries()-paths_before,titles=tracker_title_queries()-titles_before,classes=tracker_class_queries()-classes_before;
            std::cout<<"METADATA_STORM publications="<<publications<<" process_opens="<<open_count<<" paths="<<paths<<" titles="<<titles<<" classes="<<classes<<"\n";
            idle_efficient=idle_efficient && paths<=12 && titles<=20 && classes<=20 && open_count>=publications-1;
            const auto changed_title=title+L".renamed";
            SetWindowTextW(hwnd,changed_title.c_str());
            const auto changed_at=GetTickCount64(); bool changed=false;
            do {
                for(const auto &w:tracker.snapshot_shared()->windows) if(w.hwnd==hwnd) changed=w.title==changed_title;
                if(!changed) Sleep(5);
            } while(!changed && GetTickCount64()-changed_at<700);
            std::cout<<"TITLE_EVENT updated="<<changed<<" elapsed_ms="<<GetTickCount64()-changed_at<<"\n";
            idle_efficient=idle_efficient && changed;
        }
        bool revoked=!revoke;
        if(revoke) {
            std::shared_ptr<std::atomic<bool>> lease;
            if(first) for(const auto &w:first->windows) if(w.hwnd==hwnd) lease=w.lifetime;
            SetEvent(stop); WaitForSingleObject(process.hProcess,5000);
            for(unsigned n=0;n<100 && lease && lease->load();++n) Sleep(10);
            revoked=lease && !lease->load();
            std::cout<<"DESTROY old_snapshot_lifetime_revoked="<<revoked<<"\n";
        }
        const auto before=GetTickCount64(); tracker.stop_tracking(); const auto duration=GetTickCount64()-before;
        const bool immutable=first && first->identity_valid && first->target.hwnd==hwnd;
        std::cout<<(idle?"IDLE_VISIBLE publications=":unrelated?"UNRELATED_STORM publications=":"STORM publications=")<<publications<<" max_snapshot_age_ms="<<maximum_age<<" stop_ms="<<duration<<" retained_snapshot_valid="<<immutable<<"\n";
        result=((unrelated || idle)?(publications>=2 && publications<=6):(publications>=10 && publications<=70)) && maximum_age<1200 && duration<1000 && immutable && revoked && idle_efficient?0:1;
    }
    SetEvent(stop); WaitForSingleObject(process.hProcess,5000); CloseHandle(process.hThread); CloseHandle(process.hProcess);
    if(quiet.hProcess) { WaitForSingleObject(quiet.hProcess,5000); CloseHandle(quiet.hThread); CloseHandle(quiet.hProcess); }
    CloseHandle(stop); return result;
}
int main(int argc,char **argv) {
    if(argc==3 && std::string(argv[1])=="--storm-child") return storm_child(amwc::wide(argv[2]));
    if(argc==3 && std::string(argv[1])=="--quiet-child") return storm_child(amwc::wide(argv[2]),true);
    if(argc==3 && std::string(argv[1])=="--visible-child") return storm_child(amwc::wide(argv[2]),true,true);
    if(argc==2 && std::string(argv[1])=="idle-unconfigured") {
        const auto before=tracker_wait_count(); amwc::Tracker tracker; Sleep(3100);
        const auto count=tracker_wait_count()-before; const auto started=GetTickCount64(); tracker.stop_tracking();
        std::cout<<"IDLE_UNCONFIGURED waits="<<count<<" stop_ms="<<GetTickCount64()-started<<"\n";
        return count>=3 && count<=6 && GetTickCount64()-started<500?0:1;
    }
    if(argc==2 && std::string(argv[1])=="idle-unmatched") {
        const auto geometry=tracker_geometry_queries(),z=tracker_z_queries();
        amwc::Tracker tracker; amwc::Target target; target.matching=true; target.priority=amwc::MatchPriority::Executable;
        target.path=L"AMWC.NotRunning."+std::to_wstring(GetCurrentProcessId())+L".exe";
        tracker.configure(target); Sleep(3100); tracker.stop_tracking();
        const auto snapshot=tracker.snapshot_shared();
        const auto queries=tracker_geometry_queries()-geometry,walks=tracker_z_queries()-z;
        std::cout<<"IDLE_UNMATCHED geometry_queries="<<queries<<" z_walks="<<walks<<" identity="<<snapshot->identity_valid<<"\n";
        return !snapshot->identity_valid && snapshot->windows.empty() && snapshot->published_ms && queries==0 && walks==0?0:1;
    }
    if(argc==2 && std::string(argv[1])=="idle-offdisplay-cursor") return storm(false,false,true,true);
    if(argc==2 && std::string(argv[1])=="idle-hidden-cursor") return storm(false,false,true,false,true);
    if(argc==2 && std::string(argv[1])=="idle-visible") return storm(false,false,true);
    if(argc==2 && std::string(argv[1])=="storm") return storm();
    if(argc==2 && std::string(argv[1])=="metadata-storm") return storm(false,false,false,false,false,true);
    if(argc==2 && std::string(argv[1])=="revoke") return storm(false,true);
    if(argc==2 && std::string(argv[1])=="unrelated-storm") return storm(true);

    std::string mode=argc>1?argv[1]:"tracker";
    DWORD baseline=0,final_count=0;
    for(unsigned i=0;i<25;++i) {
        if(mode=="tracker") {
            amwc::Tracker tracker;
            for(unsigned n=0;n<100 && tracker.snapshot_shared()->published_ms==0;++n) Sleep(10);
        } else {
            std::thread worker([&]{
                bool com=mode=="com";
                HRESULT hr=com?CoInitializeEx(nullptr,COINIT_MULTITHREADED):E_FAIL;
                if(mode=="dwm") { DWORD cloak{}; DwmGetWindowAttribute(GetShellWindow(),DWMWA_CLOAKED,&cloak,sizeof(cloak)); }
                else if(mode=="monitor") amwc::enumerate_monitors();
                else amwc::enumerate_windows();
                if(SUCCEEDED(hr)) CoUninitialize();
            });
            worker.join();
        }
        GetProcessHandleCount(GetCurrentProcess(),&final_count);
        if(i==4) baseline=final_count;
        std::cout<<mode<<" iteration="<<i+1<<" handles="<<final_count<<"\n";
    }
    std::cout<<"DELTA "<<mode<<" "<<static_cast<long>(final_count)-static_cast<long>(baseline)<<"\n";
    return final_count>baseline+4?1:0;
}
