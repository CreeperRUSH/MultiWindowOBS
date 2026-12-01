// SPDX-License-Identifier: GPL-2.0-or-later
// Real OBS sources/tracker, synthetic WGC adapter. No sound, network or user OBS.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <obs-module.h>
#include <util/profiler.h>
#include "lifecycle-stub.hpp"
#include "sdk-function.hpp"
#include <filesystem>
#include <functional>
#include <memory>
#include <fstream>
#include <cstring>
#include <atomic>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
// Explicit opt-in, only the isolated test process. Never dump the user's OBS.
static void failure_evidence() {
    wchar_t directory[32768]{},executable[32768]{};
    if(!GetEnvironmentVariableW(L"AMWC_TEST_FAILURE_DUMPS",directory,32768)) return;
    GetModuleFileNameW(nullptr,executable,32768);
    const auto tool=std::filesystem::path(executable).parent_path()/L"amwc-hang-dump.exe";
    const auto output=std::filesystem::path(directory)/(L"assertion-"+std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64()));
    auto command=L"\""+tool.wstring()+L"\" "+std::to_wstring(GetCurrentProcessId())+L" \""+output.wstring()+L"\"";
    STARTUPINFOW startup{}; startup.cb=sizeof(startup); PROCESS_INFORMATION child{};
    if(CreateProcessW(tool.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&child)) {
        const auto waited=WaitForSingleObject(child.hProcess,15000); DWORD code=STILL_ACTIVE; GetExitCodeProcess(child.hProcess,&code);
        std::cerr<<"FAILURE_EVIDENCE wait="<<waited<<" exit="<<code<<" path="<<output.u8string()<<"\n";
        CloseHandle(child.hThread); CloseHandle(child.hProcess);
    } else std::cerr<<"FAILURE_EVIDENCE create error="<<GetLastError()<<"\n";
}
static void require(bool ok,const char *message) {
    if(!ok) { std::cerr<<"ASSERTION at_ms="<<GetTickCount64()<<" "<<message<<"\n"; failure_evidence(); throw std::runtime_error(message); }
}
static void pump() { MSG msg{}; while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); } }
static bool wait_for(const std::function<bool()> &condition,unsigned timeout=6000) {
    const auto end=GetTickCount64()+timeout;
    do { pump(); if(condition()) return true; Sleep(15); } while(GetTickCount64()<end);
    return false;
}
static void settle(unsigned ms) { const auto until=GetTickCount64()+ms; while(GetTickCount64()<until) { pump(); Sleep(10); } }
static void drain() {
    for(unsigned i=0;i<3;++i) for(auto type:{OBS_TASK_DESTROY,OBS_TASK_GRAPHICS}) {
        std::atomic<bool> done=false;
        obs_queue_task(type,[](void *p){static_cast<std::atomic<bool>*>(p)->store(true);},&done,false);
        // These test windows are in this process: keep their UI pumping while
        // Tracker's GetWindowText and the source destroy queue complete.
        while(!done.load()) { pump(); Sleep(10); }
    }
}
static bool drawn(obs_source_t *parent,HWND hwnd,bool wgc_only=false,bool *compatibility_cached=nullptr,bool verbose=false) {
    struct Query { obs_source_t *parent; HWND hwnd; bool wgc_only,verbose,found=false,ready=false,cached=false; } query{parent,hwnd,wgc_only,verbose};
    obs_queue_task(OBS_TASK_GRAPHICS,[](void *opaque) {
        auto &q=*static_cast<Query*>(opaque);
        obs_source_enum_active_sources(q.parent,[](obs_source_t*,obs_source_t *s,void *data) {
            if(auto scene=obs_scene_from_source(s)) obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *data)->bool {
                auto &q=*static_cast<Query*>(data); auto child=obs_sceneitem_get_source(item); auto settings=obs_source_get_settings(child);
                const auto hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd"))); obs_data_release(settings);
                if(hwnd==q.hwnd) {
                    q.found=true;
                    calldata_t status{}; proc_handler_call(obs_source_get_proc_handler(child),"get_capture_status",&status);
                    q.cached=calldata_bool(&status,"compatibility_cached");
                    q.ready=obs_sceneitem_visible(item) && obs_source_get_width(child) && obs_source_get_height(child) &&
                        (!q.wgc_only || !calldata_bool(&status,"compatibility"));
                    if(q.verbose) std::cerr<<"WINDOW_STATE hwnd="<<hwnd<<" item_visible="<<obs_sceneitem_visible(item)
                        <<" size="<<obs_source_get_width(child)<<"x"<<obs_source_get_height(child)
                        <<" age_ms="<<calldata_int(&status,"geometry_age_ms")<<" enabled="<<calldata_bool(&status,"drawing_enabled")
                        <<" invalidated="<<calldata_bool(&status,"invalidated")<<" compatibility="<<calldata_bool(&status,"compatibility")
                        <<" native_size="<<calldata_int(&status,"backend_width")<<"x"<<calldata_int(&status,"backend_height")
                        <<" reason="<<calldata_string(&status,"status")<<"\n";
                    calldata_free(&status);
                }
                return true;
            },data);
        },&q);
    },&query,true);
    if(verbose) std::cerr<<"WINDOW_STATE at_ms="<<GetTickCount64()<<" hwnd="<<hwnd<<" item_found="<<query.found
        <<" visible="<<IsWindowVisible(hwnd)<<" iconic="<<IsIconic(hwnd)<<" avg_frame_ms="<<double(obs_get_average_frame_time_ns())/1e6<<" lagged="<<obs_get_lagged_frames()<<"\n";
    if(compatibility_cached) *compatibility_cached=query.cached; return query.ready;
}
// A separate native fixture process is required: product tracking intentionally
// excludes OBS's own windows. Only this control window accepts test commands.
static std::vector<HWND> fixture_windows;
static LRESULT CALLBACK fixture_control(HWND h,UINT message,WPARAM wp,LPARAM lp) {
    if(message==WM_APP+1) {
        auto w=CreateWindowExW(0,L"AMWC.Lifecycle.Window",L"Same lifecycle title",WS_OVERLAPPEDWINDOW,
            100+int(wp),100+int(wp),400,300,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(w) { fixture_windows.push_back(w); ShowWindow(w,SW_SHOWNOACTIVATE); }
        return reinterpret_cast<LRESULT>(w);
    }
    if(message==WM_APP+2) {
        auto w=reinterpret_cast<HWND>(wp); DWORD pid=0; GetWindowThreadProcessId(w,&pid);
        return pid==GetCurrentProcessId() && DestroyWindow(w);
    }
    if(message==WM_CLOSE || message==WM_TIMER) {
        for(auto w:fixture_windows) if(IsWindow(w)) DestroyWindow(w);
        DestroyWindow(h); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h,message,wp,lp);
}
static int fixture_main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{}; wc.lpfnWndProc=DefWindowProcW; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"AMWC.Lifecycle.Window";
    if(!RegisterClassW(&wc)) return 20;
    wc.lpfnWndProc=fixture_control; wc.lpszClassName=L"AMWC.Lifecycle.Control";
    if(!RegisterClassW(&wc)) return 21;
    auto control=CreateWindowExW(0,wc.lpszClassName,std::to_wstring(GetCurrentProcessId()).c_str(),0,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,nullptr);
    if(!control) return 22; SetTimer(control,1,180000,nullptr);
    MSG msg{}; while(GetMessageW(&msg,nullptr,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); } return 0;
}
struct Fixture {
    PROCESS_INFORMATION process{}; HWND control{};
    ~Fixture() {
        if(control) { DWORD_PTR result{}; SendMessageTimeoutW(control,WM_CLOSE,0,0,SMTO_ABORTIFHUNG,2000,&result); }
        if(process.hProcess) { WaitForSingleObject(process.hProcess,3000); CloseHandle(process.hProcess); }
        if(process.hThread) CloseHandle(process.hThread);
    }
};
struct SessionProfileCounts { uint64_t opened=0,closed=0; };
static bool inspect_profiles(void *opaque,profiler_snapshot_entry_t *entry) {
    auto &counts=*static_cast<SessionProfileCounts*>(opaque);
    const auto name=profiler_snapshot_entry_name(entry);
    if(std::strcmp(name,"amwc_capture_open")==0) counts.opened+=profiler_snapshot_entry_overall_count(entry);
    if(std::strcmp(name,"amwc_capture_close")==0) counts.closed+=profiler_snapshot_entry_overall_count(entry);
    profiler_snapshot_enumerate_children(entry,inspect_profiles,opaque); return true;
}
int main(int argc,char **argv) {
    if(argc==2 && std::string(argv[1])=="--fixture") return fixture_main();
    std::cout<<std::unitbuf;
    base_set_log_handler([](int,const char *format,va_list args,void*) {
        char buffer[8192]{}; vsnprintf(buffer,sizeof(buffer),format,args);
        std::cout<<"["<<GetTickCount64()<<"] "<<buffer<<"\n";
    },nullptr);
    const bool delay_only=argc==4 && std::string(argv[3])=="--geometry-delay-only";
    const bool burst_only=argc==4 && std::string(argv[3])=="--recovery-burst-only";
    const bool properties_only=argc==4 && std::string(argv[3])=="--properties-only";
    const bool handoff_only=argc==4 && std::string(argv[3])=="--render-handoff-only";
    const bool idle_only=argc==4 && std::string(argv[3])=="--layout-idle-only";
    if(argc!=3 && !delay_only && !burst_only && !properties_only && !idle_only && !handoff_only) { std::cerr<<"Usage: capture-lifecycle <isolated OBS root> <synthetic test plugin DLL> [--geometry-delay-only|--recovery-burst-only|--properties-only|--layout-idle-only|--render-handoff-only]\n"; return 2; }
    const auto runtime=std::filesystem::absolute(argv[1]),plugin=std::filesystem::absolute(argv[2]);
    SetDllDirectoryW((runtime/L"bin/64bit").c_str()); SetCurrentDirectoryW((runtime/L"bin/64bit").c_str());
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    Fixture fixture; wchar_t executable[32768]{}; GetModuleFileNameW(nullptr,executable,32768);
    auto command=L"\""+std::wstring(executable)+L"\" --fixture"; STARTUPINFOW startup{}; startup.cb=sizeof(startup);
    if(!CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&fixture.process)) return 3;
    if(!wait_for([&]{fixture.control=FindWindowExW(HWND_MESSAGE,nullptr,L"AMWC.Lifecycle.Control",std::to_wstring(fixture.process.dwProcessId).c_str());return fixture.control!=nullptr;})) return 3;
    std::vector<HWND> windows;
    auto window=[&](int offset) {
        DWORD_PTR result{};
        const auto start=GetTickCount64(); SetLastError(ERROR_SUCCESS);
        const auto sent=SendMessageTimeoutW(fixture.control,WM_APP+1,WPARAM(offset),0,SMTO_ABORTIFHUNG,2000,&result);
        const auto error=GetLastError();
        if(!sent) std::cerr<<"FIXTURE_CREATE_FAILURE error="<<error<<" elapsed_ms="<<GetTickCount64()-start
                          <<" process_wait="<<WaitForSingleObject(fixture.process.hProcess,0)<<" control="<<fixture.control<<"\n";
        require(sent!=0,"fixture create command");
        auto h=reinterpret_cast<HWND>(result); require(h!=nullptr,"create fixture window"); windows.push_back(h); return h;
    };
    auto close_window=[&](HWND hwnd) {
        DWORD_PTR result{}; require(SendMessageTimeoutW(fixture.control,WM_APP+2,reinterpret_cast<WPARAM>(hwnd),0,SMTO_ABORTIFHUNG,2000,&result)!=0,"fixture destroy command");
        return result!=0;
    };
    const auto main=window(0),aux=window(30);
    MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); GetMonitorInfoW(MonitorFromWindow(main,MONITOR_DEFAULTTONULL),&mi);
    DISPLAY_DEVICEW display{}; display.cb=sizeof(display); EnumDisplayDevicesW(mi.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME);
    char monitor[2048]{}; WideCharToMultiByte(CP_UTF8,0,display.DeviceID,-1,monitor,2048,nullptr,nullptr);
    FILETIME created{},exit{},kernel{},user{}; GetProcessTimes(fixture.process.hProcess,&created,&exit,&kernel,&user);
    const auto token=[&](HWND h) { return std::to_string(reinterpret_cast<uintptr_t>(h))+":"+std::to_string(fixture.process.dwProcessId)+":"+std::to_string((uint64_t(created.dwHighDateTime)<<32)|created.dwLowDateTime); };
    const auto module_config=(plugin.parent_path()/"diagnostic-test-config").u8string();
    std::unique_ptr<profiler_name_store_t,decltype(&profiler_name_store_free)> profile_names(profiler_name_store_create(),profiler_name_store_free);
    if(burst_only) profiler_start();
    if(!obs_startup("en-US",module_config.c_str(),profile_names.get())) return 4;
    obs_video_info vi{}; vi.graphics_module="libobs-d3d11"; vi.fps_num=30; vi.fps_den=1; vi.base_width=1280; vi.base_height=720; vi.output_width=1280; vi.output_height=720;
    vi.output_format=VIDEO_FORMAT_RGBA; vi.colorspace=VIDEO_CS_709; vi.range=VIDEO_RANGE_FULL; vi.scale_type=OBS_SCALE_BILINEAR;
    if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 5; }
    obs_source_t *source=nullptr; auto settings=obs_data_create(); int result=0;
    decltype(&amwc_test_capture_stats) get_stats=nullptr;
    try {
        obs_module_t *module=nullptr;
        require(obs_open_module(&module,plugin.generic_u8string().c_str(),runtime.generic_u8string().c_str())==MODULE_SUCCESS && obs_init_module(module),"load synthetic plugin");
        auto handle=GetModuleHandleW(plugin.c_str());
        get_stats=AMWC_SDK_FUNCTION(handle,amwc_test_capture_stats);
        const auto fail_capture=AMWC_SDK_FUNCTION(handle,amwc_test_fail_capture);
        const auto empty_frames=AMWC_SDK_FUNCTION(handle,amwc_test_empty_frames);
        const auto reject_open=AMWC_SDK_FUNCTION(handle,amwc_test_reject_open);
        require(empty_frames && reject_open,"test-only initialization and delayed-image controls");
        const auto freeze_size=AMWC_SDK_FUNCTION(handle,amwc_test_freeze_size); require(freeze_size!=nullptr,"test-only frozen geometry export");
        require(fail_capture!=nullptr,"test-only failure injection export");
        require(get_stats!=nullptr,"test-only stats export");
        auto stats=[&] { CaptureStats s{}; get_stats(&s); return s; };
        obs_data_set_string(settings,"target_runtime",token(main).c_str()); obs_data_set_string(settings,"monitor",monitor); obs_data_set_bool(settings,"audio_enabled",false);
        obs_data_set_bool(settings,"capture_cursor",true);
        obs_data_set_int(settings,"diagnostic_interval",1); obs_data_set_int(settings,"diagnostic_duration",0);
        source=obs_source_create_private("application_multiwindow_capture","lifecycle",settings); require(source!=nullptr,"create source"); obs_set_output_source(0,source);
        const bool initial=wait_for([&]{return drawn(source,main) && drawn(source,aux);});
        if(!initial) { drawn(source,main,false,nullptr,true); drawn(source,aux,false,nullptr,true); }
        require(initial,"initial windows");
        auto baseline=stats(); require(baseline.opened==2 && baseline.live==2,"two exact sessions");
        require(stats().cursor_calls==0,"WGC sessions must keep cursor disabled");
        std::cout<<"PASS WGC sessions keep cursor disabled; no runtime cursor property calls\n";
        {
            const auto queries=AMWC_SDK_FUNCTION(handle,amwc_test_property_stats);
            require(queries!=nullptr,"test-only property query counters");
            PropertyQueryStats before{},after{}; queries(&before);
            auto props=obs_source_properties(source); queries(&after);
            std::cout<<"PROPERTY_OPEN enumerations="<<after.enumerations-before.enumerations
                     <<" geometry_queries="<<after.geometry_queries-before.geometry_queries<<"\n";
            const auto enumerations=after.enumerations-before.enumerations;
            auto property=obs_properties_get(props,"target_runtime");
            obs_data_set_string(settings,"target_runtime",token(aux).c_str()); queries(&before);
            obs_property_modified(property,settings); queries(&after);
            const bool metadata=*obs_data_get_string(settings,"path") && *obs_data_get_string(settings,"window_class");
            std::cout<<"PROPERTY_SELECT enumerations="<<after.enumerations-before.enumerations
                     <<" geometry_queries="<<after.geometry_queries-before.geometry_queries<<"\n";
            const bool direct=after.enumerations==before.enumerations && after.geometry_queries==before.geometry_queries;
            queries(&before);
            obs_data_set_string(settings,"target_runtime",""); obs_property_modified(property,settings);
            obs_data_set_string(settings,"target_runtime","invalid-window-token"); obs_property_modified(property,settings);
            queries(&after); const bool invalid=after.enumerations==before.enumerations && after.geometry_queries==before.geometry_queries;
            obs_data_set_string(settings,"target_runtime",token(main).c_str()); obs_property_modified(property,settings);
            obs_properties_destroy(props);
            require(enumerations==1,"opening properties enumerates the desktop only once");
            require(direct && metadata,"selection inspects only the exact token and updates metadata");
            require(invalid,"empty or invalid selection performs no window queries");
        }
        if(handoff_only) {
            const auto inject=AMWC_SDK_FUNCTION(handle,amwc_test_late_size);
            require(inject!=nullptr,"test-only late frame dimensions");
            struct Probe { obs_source_t *source; HWND hwnd; decltype(inject) inject; bool found=false,ready=false,compatibility=false; } probe{source,aux,inject};
            obs_queue_task(OBS_TASK_GRAPHICS,[](void *opaque) {
                auto &q=*static_cast<Probe*>(opaque); obs_enter_graphics();
                obs_source_enum_active_sources(q.source,[](obs_source_t*,obs_source_t *s,void *p) {
                    if(auto scene=obs_scene_from_source(s)) obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *data)->bool {
                        auto &q=*static_cast<Probe*>(data); auto child=obs_sceneitem_get_source(item); auto settings=obs_source_get_settings(child);
                        const auto hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd"))); obs_data_release(settings);
                        if(hwnd==q.hwnd) {
                            q.found=true; q.inject(reinterpret_cast<std::uintptr_t>(hwnd));
                            // One graphics task: no intervening tick can conceal a
                            // newly arrived size that the tick did not prepare.
                            for(unsigned i=0;i<3;++i) {
                                calldata_t frame{}; proc_handler_call(obs_source_get_proc_handler(child),"get_frame",&frame);
                                q.ready=(i==0 || q.ready) && calldata_bool(&frame,"ready"); calldata_free(&frame);
                            }
                            calldata_t state{}; proc_handler_call(obs_source_get_proc_handler(child),"get_capture_status",&state);
                            q.compatibility=calldata_bool(&state,"compatibility"); calldata_free(&state); q.inject(0);
                        }
                        return true;
                    },p);
                },&q); obs_leave_graphics();
            },&probe,true);
            std::cout<<"RENDER_HANDOFF found="<<probe.found<<" ready="<<probe.ready<<" compatibility="<<probe.compatibility<<"\n";
            require(probe.found && probe.ready && probe.compatibility,"late WGC dimensions must prepare fallback before drawing");
            require(wait_for([&]{return drawn(source,aux,true);}),"late size handoff returns to original WGC session");
            require(stats().opened==baseline.opened && stats().closed==baseline.closed,"late size handoff cannot reopen capture");
            obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
            require(wait_for([&]{return stats().live==0;}),"handoff regression releases all sessions");
        } else if(idle_only) {
            auto layouts=[&] {
                struct Query { obs_source_t *source; uint64_t batches=0; } q{source};
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){
                    auto &q=*static_cast<Query*>(p); calldata_t cd{};
                    proc_handler_call(obs_source_get_proc_handler(q.source),"get_video_state",&cd);
                    q.batches=uint64_t(calldata_int(&cd,"layout_batches")); calldata_free(&cd);
                },&q,true); return q.batches;
            };
            ShowWindow(aux,SW_HIDE); require(wait_for([&]{return !drawn(source,aux);}),"hide idle-layout fixture");
            const auto hidden_begin=layouts(); settle(900); const auto hidden=layouts()-hidden_begin;
            require(stats().opened==baseline.opened && stats().closed==baseline.closed,"hide grace retains the original sessions");
            ShowWindow(aux,SW_SHOWNOACTIVATE); require(wait_for([&]{return drawn(source,aux);}),"restore during grace reuses session");
            require(stats().opened==baseline.opened,"restore must not reopen capture");
            close_window(aux); require(wait_for([&]{return !drawn(source,aux);}),"destroy idle-layout fixture");
            settle(100); const auto retired_begin=layouts(); settle(900); const auto retired=layouts()-retired_begin;
            std::cout<<"LAYOUT_IDLE hidden_batches="<<hidden<<" retired_batches="<<retired<<" interval_ms=900\n";
            require(hidden<=5 && retired<=5,"retirement grace does not rerun full layout every frame");
            require(wait_for([&]{return stats().closed==baseline.closed+1;}),"retired child still closes after grace");
            obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
            require(wait_for([&]{return stats().live==0;}),"idle layout regression releases all sessions");
        } else if(properties_only) {
            obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
            require(wait_for([&]{return stats().live==0;}),"property regression releases all sessions");
        } else if(burst_only) {
            const auto inject=AMWC_SDK_FUNCTION(handle,amwc_test_recovery_burst);
            const auto burst_stats=AMWC_SDK_FUNCTION(handle,amwc_test_recovery_burst_stats);
            require(inject && burst_stats,"test-only recovery burst controls");
            for(unsigned i=0;i<6;++i) window(60+int(i)*8);
            require(wait_for([&]{return stats().live==8;},8000),"eight initial captures");
            const auto initial_stats=stats();
            struct Injection { decltype(inject) callback; uint32_t delay; } injection{inject,20};
            const auto set=[](void *p){auto &i=*static_cast<Injection*>(p);i.callback(i.delay);};
            obs_queue_task(OBS_TASK_GRAPHICS,set,&injection,true);
            RecoveryBurstStats burst{};
            const bool complete=wait_for([&]{burst_stats(&burst);return burst.closed==8;},15000);
            injection.delay=0; obs_queue_task(OBS_TASK_GRAPHICS,set,&injection,true);
            std::cout<<"RECOVERY_BURST injected_close_ms=20 closed="<<burst.closed
                     <<" max_closes_per_frame="<<burst.max_per_frame<<" max_frame_close_ms="<<burst.max_frame_ms<<"\n";
            require(complete,"all stopped sessions eventually retire");
            require(burst.max_per_frame<=1,"stopped sessions must not close in one graphics-frame burst");
            require(wait_for([&]{for(auto h:windows) if(!drawn(source,h,true)) return false;return true;},10000),"all captures recover after retirement");
            require(stats().opened==initial_stats.opened+8,"one replacement per failed session, without retry churn");
            obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
            require(wait_for([&]{return stats().live==0;}),"burst test releases every capture");
            const auto final=stats();require(final.opened==final.closed && !final.locked_close && !final.wrong_thread,"burst ownership and graphics context");
            std::cout<<"PASS recovery burst bounded, all windows resume, sessions released="<<final.closed<<"\n";
        } else {
        const auto pause_geometry=AMWC_SDK_FUNCTION(handle,amwc_test_pause_geometry);
        const auto geometry_stats=AMWC_SDK_FUNCTION(handle,amwc_test_geometry_stats);
        require(pause_geometry && geometry_stats,"test-only geometry delay exports");
        unsigned blank_samples=0; uint64_t first_blank_ms=0;
        {
            struct Pause {
                decltype(pause_geometry) toggle;
                explicit Pause(decltype(pause_geometry) f):toggle(f) { toggle(true); }
                ~Pause() { toggle(false); }
            } paused(pause_geometry);
            require(wait_for([&]{GeometryStats g{}; geometry_stats(&g); return g.waiting;},2500),"tracker must enter delayed DWM query");
            const auto start=GetTickCount64();
            while(GetTickCount64()-start<3200) {
                if(!drawn(source,main,true) || !drawn(source,aux,true)) {
                    if(!blank_samples) first_blank_ms=GetTickCount64()-start;
                    ++blank_samples;
                }
                settle(30);
            }
            const auto during=stats();
            std::cout<<"GEOMETRY_DELAY duration_ms="<<GetTickCount64()-start<<" blank_samples="<<blank_samples
                <<" first_blank_ms="<<first_blank_ms<<" opened_delta="<<during.opened-baseline.opened
                <<" closed_delta="<<during.closed-baseline.closed<<"\n";
            require(during.opened==baseline.opened && during.closed==baseline.closed,"geometry delay retired/reopened a valid capture");
            ShowWindow(aux,SW_HIDE);
            require(wait_for([&]{return !drawn(source,aux);},1000),"hide must suppress drawing even while DWM query is delayed");
            require(drawn(source,main,true),"hiding one window blanked the other during delay");
            ShowWindow(aux,SW_SHOWNOACTIVATE);
            require(wait_for([&]{return drawn(source,aux,true);},1000),"restore during delayed geometry lost retained image");
            require(stats().opened==baseline.opened && stats().closed==baseline.closed,"brief hide during delay recreated capture");
            std::cout<<"PASS hide/restore suppresses and resumes only the changed window during tracker delay\n";
        }
        require(!blank_samples,"geometry delay blanked an already valid image");
        require(wait_for([&]{return drawn(source,main,true) && drawn(source,aux,true);}),"geometry delay recovery");
        require(stats().opened==baseline.opened && stats().closed==baseline.closed,"geometry recovery recreated unchanged sessions");
        GeometryStats before_idle{},after_idle{}; geometry_stats(&before_idle); settle(1600); geometry_stats(&after_idle);
        std::cout<<"IDLE_GEOMETRY queries="<<after_idle.queries-before_idle.queries<<" duration_ms=1600\n";
        require(after_idle.queries-before_idle.queries<=16,"idle windows trigger redundant high-frequency DWM queries");
        std::cout<<"PASS delayed geometry retains visible images and sessions; idle DWM queries remain bounded\n";
        auto hide_cycle=[&](unsigned cycles) {
            for(unsigned n=0;n<cycles;++n) {
                ShowWindow(aux,SW_HIDE);
                const bool hidden=wait_for([&]{return !drawn(source,aux);},1000);
                if(!hidden) drawn(source,aux,false,nullptr,true);
                require(hidden,"hidden window must disappear immediately");
                settle(60); ShowWindow(aux,SW_SHOWNOACTIVATE);
                const bool resumed=wait_for([&]{return drawn(source,aux);},1000);
                if(!resumed) { std::cerr<<"HIDE_CYCLE iteration="<<n<<"\n"; drawn(source,aux,false,nullptr,true); }
                require(resumed,"hidden window must resume");
            }
        };
        hide_cycle(3);
        require(stats().opened==baseline.opened && stats().closed==baseline.closed,"baseline hide/show recreated captures");
        std::cout<<"PASS baseline hide/show before resize/stress\n";
        if(!delay_only) {
        // Editing display/scope retains verified HWND generations and sessions.
        // Previously every edit retired all WGC sessions and created duplicates
        // during the two-second release grace, even with the same draw set.
        for(unsigned repeat=0;repeat<4;++repeat) {
            obs_data_set_string(settings,"monitor",repeat%2?monitor:"");
            obs_data_set_int(settings,"scope",repeat%2); obs_data_set_bool(settings,"capture_cursor",(repeat%2)!=0); obs_source_update(source,settings);
            settle(180);
            require(wait_for([&]{return drawn(source,main) && drawn(source,aux);}),"display/scope edit recovery");
            const auto retained=stats();
            require(retained.opened==baseline.opened && retained.closed==baseline.closed,"display/scope edits recreated unchanged window sessions");
        }
        std::cout<<"PASS cursor/display/scope edits reuse unchanged HWND sessions without overlapping replacements\n";
        vi.base_width=512;
        require(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,"small output for capture culling");
        auto outside=window(700); settle(1300);
        require(!drawn(source,outside) && stats().opened==baseline.opened,"fully output-clipped window started an unnecessary capture");
        require(SetWindowPos(outside,nullptr,160,160,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)!=FALSE,"move clipped fixture into output");
        require(wait_for([&]{return drawn(source,outside);}),"window returning to output must start capture");
        require(stats().opened==baseline.opened+1,"returning window must start exactly one session");
        close_window(outside);
        std::cout<<"CLIP_RETIRE begin_ms="<<GetTickCount64()<<"\n";
        const bool clipping_retired=wait_for([&]{return stats().live==2;});
        if(!clipping_retired) std::cerr<<"CLIP_RETIRE end_ms="<<GetTickCount64()<<" live="<<stats().live
            <<" avg_frame_ms="<<double(obs_get_average_frame_time_ns())/1e6<<" lagged="<<obs_get_lagged_frames()<<"\n";
        require(clipping_retired,"clipping fixture retirement");
        vi.base_width=1280; require(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,"restore output after culling");
        require(wait_for([&]{return drawn(source,main) && drawn(source,aux);}),"original windows after clipping test");
        baseline=stats();
        std::cout<<"PASS fully output-clipped windows create no capture and resume on return\n";
        // A delayed OBS destruction queue must not bypass the actual resource
        // cap after the parent has dropped its own retired-source references.
        struct QueueGate {
            HANDLE resume=CreateEventW(nullptr,TRUE,FALSE,nullptr),entered=CreateEventW(nullptr,TRUE,FALSE,nullptr);
            ~QueueGate() { if(resume) CloseHandle(resume); if(entered) CloseHandle(entered); }
        };
        {
            auto pause=std::make_shared<QueueGate>(); require(pause->resume && pause->entered,"destruction gate events");
            struct Resume { std::shared_ptr<QueueGate> pause; ~Resume(){SetEvent(pause->resume);} } resume{pause};
            obs_queue_task(OBS_TASK_DESTROY,[](void *opaque) {
                std::unique_ptr<std::shared_ptr<QueueGate>> gate(static_cast<std::shared_ptr<QueueGate>*>(opaque));
                SetEvent((*gate)->entered); WaitForSingleObject((*gate)->resume,60000);
            },new std::shared_ptr<QueueGate>(pause),false);
            require(wait_for([&]{return WaitForSingleObject(pause->entered,0)==WAIT_OBJECT_0;}),"pause OBS destruction queue");
            std::vector<HWND> wave;
            for(unsigned round=0;round<3;++round) {
                wave.clear(); for(unsigned n=0;n<30;++n) wave.push_back(window(int(n%8)*10));
                settle(1600);
                std::cout<<"QUEUED_RELEASE round="<<round<<" live="<<stats().live<<" peak="<<stats().peak<<"\n";
                if(round<2) { for(auto hwnd:wave) close_window(hwnd); settle(3500); }
            }
            require(stats().peak<=64,"queued destruction bypassed the actual capture resource cap");
            require(drawn(source,main),"existing capture must remain usable at queued-release limit");
            SetEvent(pause->resume); drain();
            require(wait_for([&]{return stats().live==32;}),"pending captures did not resume after the destruction queue drained");
            for(auto hwnd:wave) close_window(hwnd);
            require(wait_for([&]{return stats().live==2;},8000),"queued-release fixture cleanup");
        }
        baseline=stats();
        std::cout<<"PASS actual capture cap includes objects queued for destruction; pending windows resume after drain\n";
        // A synchronous audio activation listener is allowed to query source
        // properties. Holding the plugin settings mutex while emitting it used
        // to deadlock the video thread. No samples or real audio capture here.
        obs_source_info audio{}; audio.id="wasapi_process_output_capture";
        audio.type=OBS_SOURCE_TYPE_INPUT; audio.output_flags=OBS_SOURCE_AUDIO;
        audio.get_name=[](void*){return "synthetic audio signals";};
        audio.create=[](obs_data_t*,obs_source_t *s)->void*{return s;}; audio.destroy=[](void*){};
        audio.get_properties=[](void*){auto p=obs_properties_create(); obs_properties_add_text(p,"window","Window",OBS_TEXT_DEFAULT); obs_properties_add_int(p,"priority","Priority",0,2,1); return p;};
        obs_register_source(&audio);
        struct Reentry {
            obs_source_t *source; std::atomic<unsigned> calls{0};
            static void signal(void *opaque,calldata_t*) {
                auto &test=*static_cast<Reentry*>(opaque);
                auto props=obs_source_properties(test.source);
                obs_properties_destroy(props); ++test.calls;
            }
            ~Reentry() {
                for(const char *name:{"audio_activate","audio_deactivate"})
                    signal_handler_disconnect(obs_source_get_signal_handler(source),name,signal,this);
            }
        };
        {
            Reentry reentry{source};
            for(const char *name:{"audio_activate","audio_deactivate"})
                signal_handler_connect(obs_source_get_signal_handler(source),name,Reentry::signal,&reentry);
            obs_data_set_int(settings,"audio_scope",1); obs_data_set_bool(settings,"audio_enabled",true); obs_source_update(source,settings);
            require(wait_for([&]{return reentry.calls>=1;}),"audio activation can reenter properties without deadlock");
            obs_data_set_bool(settings,"audio_enabled",false); obs_source_update(source,settings);
            require(wait_for([&]{return reentry.calls>=2;}),"audio deactivation can reenter properties without deadlock");
        }
        std::cout<<"PASS synchronous audio activation/deactivation signals reenter source properties without a settings-lock deadlock\n";

        auto properties=obs_source_properties(source);
        for(auto name:{"target_settings","video_settings","audio_settings","diagnostic_settings"})
            require(obs_property_get_type(obs_properties_get(properties,name))==OBS_PROPERTY_GROUP,"native property group missing");
        auto notice=obs_properties_get(properties,"window_notice");
        require(std::strcmp(obs_property_description(notice),"窗口状态")==0 &&
                obs_property_long_description(notice) && *obs_property_long_description(notice) &&
                obs_property_text_info_word_wrap(notice),"window status must be a wrapped body with a short form label");
        require(obs_property_button_clicked(obs_properties_get(properties,"refresh"),source),"grouped refresh callback must access root properties");
        require(!obs_property_visible(obs_properties_get(properties,"match_notice")),"hide rule explanation during direct selection");
        std::cout<<"PASS native grouped properties; short status label and wrapped body; refresh callback\n";
        auto start=obs_properties_get(properties,"diagnostic_start"),stop=obs_properties_get(properties,"diagnostic_stop");
        require(start && stop && obs_property_enabled(start) && !obs_property_enabled(stop),"diagnostics must default off");
        require(obs_property_button_clicked(start,source) && obs_property_enabled(stop),"explicit diagnostics start");
        require(!obs_property_enabled(obs_properties_get(properties,"diagnostic_interval")),"sampling interval must be fixed during collection");
        settle(150);
        const auto diagnostic_file=std::filesystem::u8path(obs_property_long_description(obs_properties_get(properties,"diagnostic_file")));
        require(std::filesystem::exists(diagnostic_file),"explicit diagnostic CSV missing");
        require(obs_property_button_clicked(stop,source) && !obs_property_enabled(stop),"explicit diagnostics stop");
        const auto bytes=std::filesystem::file_size(diagnostic_file); settle(1200);
        require(bytes>800 && std::filesystem::file_size(diagnostic_file)==bytes,"diagnostic file did not stop writing");
        for(unsigned repeat=0;repeat<6;++repeat) {
            require(obs_property_button_clicked(start,source),"diagnostic restart"); settle(30);
            require(obs_property_button_clicked(stop,source),"diagnostic repeated stop");
        }
        require(obs_property_button_clicked(start,source),"diagnostic start before saving");
        auto serialized=obs_save_source(source);
        require(serialized!=nullptr,"save active diagnostic source");
        auto saved=obs_data_get_obj(serialized,"settings"); obs_data_release(serialized);
        auto restored=obs_source_create_private("application_multiwindow_capture","diagnostic-settings-roundtrip",saved);
        obs_data_release(saved); require(restored!=nullptr,"restore saved diagnostic settings");
        auto restored_properties=obs_source_properties(restored);
        auto restored_settings=obs_source_get_settings(restored);
        const bool restored_off=obs_property_enabled(obs_properties_get(restored_properties,"diagnostic_start")) &&
            !obs_property_enabled(obs_properties_get(restored_properties,"diagnostic_stop")) &&
            obs_data_get_int(restored_settings,"diagnostic_interval")==1 && obs_data_get_int(restored_settings,"diagnostic_duration")==0;
        obs_data_release(restored_settings); obs_properties_destroy(restored_properties); obs_source_release(restored);
        require(obs_property_button_clicked(stop,source),"stop after saving active diagnostic source");
        obs_properties_destroy(properties); drain();
        require(restored_off,"saved diagnostic preferences must reload with collection off");
        std::cout<<"PASS diagnostic properties start/stop; active session saves preferences and reloads with collection off\n";
        RECT before{}; GetWindowRect(aux,&before); freeze_size(reinterpret_cast<std::uintptr_t>(aux));
        SetWindowPos(aux,nullptr,0,0,500,360,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        const auto mismatch_start=GetTickCount64();
        while(GetTickCount64()-mismatch_start<5500) {
            if(!drawn(source,aux)) {
                std::cerr<<"GEOMETRY_HANDOFF_EMPTY elapsed_ms="<<GetTickCount64()-mismatch_start<<" hwnd="<<aux<<"\n";
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *opaque) {
                    obs_enum_all_sources([](void *opaque,obs_source_t *child) {
                        if(std::strcmp(obs_source_get_id(child),"amwc_hwnd_video")) return true;
                        auto settings=obs_source_get_settings(child);
                        const auto handle=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd"))); obs_data_release(settings);
                        if(handle!=opaque) return true;
                        calldata_t state{}; proc_handler_call(obs_source_get_proc_handler(child),"get_capture_status",&state);
                        std::cerr<<"HANDOFF_STATE age_ms="<<calldata_int(&state,"geometry_age_ms")<<" enabled="<<calldata_bool(&state,"drawing_enabled")
                            <<" invalidated="<<calldata_bool(&state,"invalidated")<<" compatibility="<<calldata_bool(&state,"compatibility")
                            <<" cached="<<calldata_bool(&state,"compatibility_cached")<<" width="<<obs_source_get_width(child)<<" height="<<obs_source_get_height(child)
                            <<" status="<<calldata_string(&state,"status")<<"\n";
                        calldata_free(&state); return true;
                    },opaque);
                },aux,true);
                require(false,"frozen-size WGC to compatibility handoff must not hide the window");
            }
            settle(10);
        }
        require(stats().opened==baseline.opened && stats().closed==baseline.closed,"stalled resize must not close or recreate WGC");
        require(drawn(source,aux) && !drawn(source,aux,true),"stable mismatch must temporarily use HWND compatibility image");
        freeze_size(0); require(wait_for([&]{return drawn(source,aux,true);}),"stalled resize did not return to retained WGC");
        bool cached=false; drawn(source,aux,true,&cached);
        require(cached,"GDI recovery texture must survive a transient WGC recovery");
        require(wait_for([&]{return drawn(source,aux,true,&cached) && !cached;}),"idle GDI recovery texture was not released");
        std::cout<<"PASS temporary GDI resources survive WGC handoff and are released after stable recovery\n";
        SetWindowPos(aux,nullptr,0,0,before.right-before.left,before.bottom-before.top,SWP_NOMOVE|SWP_NOZORDER|SWP_NOACTIVATE);
        std::cout<<"PASS 5.5-second size mismatch temporarily uses compatibility; returns to retained WGC without Close/reopen\n";
        hide_cycle(12);
        require(stats().opened==baseline.opened && stats().closed==baseline.closed,"hide/show must reuse captures");
        std::cout<<"PASS 12 hide/show cycles reuse captures; filtered windows are detached immediately\n";
        ShowWindow(main,SW_MINIMIZE); require(wait_for([&]{return !drawn(source,main);},1000),"minimized main output");
        settle(100); ShowWindow(main,SW_RESTORE); require(wait_for([&]{return drawn(source,main);},1000),"main restore");
        RECT old{}; GetWindowRect(aux,&old); SetWindowPos(aux,nullptr,-30000,-30000,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        require(wait_for([&]{return !drawn(source,aux);},1000),"off-monitor window output"); settle(100);
        SetWindowPos(aux,nullptr,old.left,old.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        require(wait_for([&]{return drawn(source,aux);},1000),"monitor return");
        require(stats().opened==baseline.opened && stats().closed==baseline.closed,"minimize/monitor change recreated captures");
        std::cout<<"PASS minimize and monitor exclusion preserve sessions\n";
        const auto reset_window=window(60); require(wait_for([&]{return drawn(source,reset_window);}),"reset fixture setup");
        baseline=stats(); close_window(reset_window);
        // Do not wait out the normal grace: a failed rebuild must be removed
        // before another stop/rebuild, including when it no longer draws.
        for(auto size:{960u,1280u,1600u}) {
            vi.base_width=size;
            require(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,"consecutive video reset");
            require(stats().closed==baseline.closed+1,"video reset retains stopped capture");
            require(wait_for([&]{return drawn(source,main);}),"main image after reset");
        }
        std::cout<<"PASS destroyed window plus three consecutive resets; inactive capture released before next reset\n";
        const auto failing=window(60); require(wait_for([&]{return drawn(source,failing,true);}),"failure fixture must start in WGC");
        baseline=stats(); fail_capture(reinterpret_cast<std::uintptr_t>(failing)); settle(500);
        require(stats().closed==baseline.closed,"backend failure closed in the same tick");
        const bool retired=wait_for([&]{return stats().closed==baseline.closed+1;});
        const auto after_failure=stats();
        std::cout<<"FALLBACK_RETIREMENT hwnd="<<failing<<" baseline_opened="<<baseline.opened<<" baseline_closed="<<baseline.closed
                 <<" opened="<<after_failure.opened<<" closed="<<after_failure.closed<<" live="<<after_failure.live
                 <<" failure_observed="<<after_failure.failure_observed-baseline.failure_observed<<" failed_closed="<<after_failure.failed_closed-baseline.failed_closed
                 <<" drawn="<<drawn(source,failing)<<" wgc="<<drawn(source,failing,true)<<"\n";
        require(after_failure.failure_observed==baseline.failure_observed+1,"exactly one WGC session must observe the injected failure");
        require(retired && after_failure.failed_closed==baseline.failed_closed+1,"fallback WGC retirement");
        require(drawn(source,failing),"compatibility image missing after backend failure");
        fail_capture(0);
        require(wait_for([&]{return drawn(source,failing,true);}),"stopped WGC must recover after bounded cooldown");
        require(stats().opened==baseline.opened+1,"recovery creates exactly one replacement session");
        close_window(failing); settle(2200);
        std::cout<<"PASS backend failure uses compatibility, releases outside graphics lock and recovers WGC\n";
        const auto delayed=window(60); empty_frames(reinterpret_cast<std::uintptr_t>(delayed));
        require(wait_for([&]{return !drawn(source,delayed);}),"empty-frame control takes effect");
        settle(500); baseline=stats(); settle(2600);
        require(!drawn(source,delayed) && stats().closed==baseline.closed && stats().opened==baseline.opened,
            "active WGC without image must wait, without timeout fallback or reconstruction");
        empty_frames(0); require(wait_for([&]{return drawn(source,delayed,true);}),"late WGC image resumes retained session");
        close_window(delayed); settle(2200);
        reject_open(true); baseline=stats(); const auto rejected=window(60);
        require(wait_for([&]{return drawn(source,rejected);}),"initial WGC rejection uses eligible compatibility path");
        settle(3200);
        require(stats().open_attempts==baseline.open_attempts+1 && stats().opened==baseline.opened,
            "initialization failure must not retry every frame");
        reject_open(false);
        require(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,"explicit video reset retries rejected backend");
        require(wait_for([&]{return drawn(source,rejected,true);}),"video reset resumes preferred capture method");
        close_window(rejected); settle(2200);
        std::cout<<"PASS active empty frames, late first image, initial rejection and reset recovery\n";
        ShowWindow(aux,SW_HIDE); require(wait_for([&]{return !drawn(source,aux);},1000),"long hide");
        require(wait_for([&]{return stats().live==1;}),"hidden session bounded retention");
        ShowWindow(aux,SW_SHOWNOACTIVATE); require(wait_for([&]{return drawn(source,aux);}),"restore after eviction");
        baseline=stats();
        // Nearly expired hide grace must not cause immediate release on destruction.
        ShowWindow(aux,SW_HIDE); require(wait_for([&]{return !drawn(source,aux);}),"hide before destroy"); settle(1450);
        close_window(aux); require(wait_for([&]{return !drawn(source,aux);},1000),"destroyed window still drawn"); settle(650);
        require(stats().closed==baseline.closed,"destroy must reset the hide grace period");
        require(wait_for([&]{return stats().closed==baseline.closed+1;}),"destroyed session was not reclaimed");
        std::cout<<"PASS destroyed HWND invalidated immediately, released after renewed grace\n";
        // Repeated new windows/retirements may temporarily retain captures, but
        // must remain bounded while valid output continues.
        auto extra_begin=windows.size();
        for(int n=0;n<85;++n) { window(n%10); if(n%10==0) settle(80); }
        settle(500); require(stats().peak<=64,"retention resource cap");
        for(size_t n=extra_begin;n<windows.size();++n) if(IsWindow(windows[n])) close_window(windows[n]);
        const bool settled=wait_for([&]{return stats().live==1 && drawn(source,main);},8000);
        if(!settled) { const auto state=stats(); std::cerr<<"CHURN_STATE opened="<<state.opened<<" closed="<<state.closed<<" live="<<state.live
            <<" avg_frame_ms="<<double(obs_get_average_frame_time_ns())/1e6<<" lagged="<<obs_get_lagged_frames()<<"\n"; }
        require(settled,"window churn did not settle");
        std::cout<<"PASS 85-window churn; simultaneous captures <=64; returns to one live capture\n";
        obs_set_output_source(0,nullptr); settle(600); require(stats().live==1,"scene hide closed immediately");
        require(wait_for([&]{return stats().live==0;}),"inactive source retains capture indefinitely");
        obs_set_output_source(0,source); require(wait_for([&]{return drawn(source,main);}),"scene activation failed");
        baseline=stats(); close_window(main); settle(650);
        require(!drawn(source,main) && stats().closed==baseline.closed,"main close grace/output invalidation");
        require(wait_for([&]{return stats().live==0;}),"main close leaked session");
        std::cout<<"PASS source hide/activation and main destruction\n";
        auto replacement=window(0); obs_data_set_string(settings,"target_runtime",token(replacement).c_str()); obs_source_update(source,settings);
        require(wait_for([&]{return drawn(source,replacement);}),"target switch after main loss");
        properties=obs_source_properties(source);
        require(obs_property_button_clicked(obs_properties_get(properties,"diagnostic_start"),source),"start before source destruction");
        obs_properties_destroy(properties);
        obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
        require(wait_for([&]{return stats().live==0;}),"source deletion leaked session");
        const auto final=stats(); require(final.opened==final.closed && !final.locked_close && !final.wrong_thread && !final.cursor_calls && !final.locked_cursor,"capture ownership/thread/graphics-lock contract");
        std::cout<<"PASS all "<<final.opened<<" sessions freed, peak="<<final.peak<<", wrong_thread="<<final.wrong_thread<<", locked_close="<<final.locked_close<<", cursor_calls="<<final.cursor_calls<<", locked_cursor="<<final.locked_cursor<<"\n";
        std::cout<<"SYNTHETIC: no WGC image, system-service recovery, recording or audio claim\n";
        } else {
            obs_set_output_source(0,nullptr); obs_source_release(source); source=nullptr; drain();
            require(wait_for([&]{return stats().live==0;}),"delay regression source deletion leaked session");
            const auto final=stats();
            require(final.opened==final.closed && !final.wrong_thread && !final.locked_close,"delay regression ownership contract");
            std::cout<<"PASS geometry delay regression; opened="<<final.opened<<" closed="<<final.closed<<"\n";
        }
        }
    } catch(const std::exception &e) { std::cerr<<"FAIL "<<e.what()<<"\n"; result=10; }
    obs_set_output_source(0,nullptr); if(source) obs_source_release(source); obs_data_release(settings); drain(); obs_shutdown();
    if(burst_only) {
        auto snapshot=profile_snapshot_create(); SessionProfileCounts counts;
        profiler_snapshot_enumerate_roots(snapshot,inspect_profiles,&counts);
        const bool mapped=GetModuleHandleW(plugin.c_str())!=nullptr;
        std::cout<<"SESSION_PROFILER after_obs_shutdown=1 module_still_mapped="<<mapped<<" opens="<<counts.opened<<" closes="<<counts.closed<<"\n";
        if(!result && (counts.opened!=16 || counts.closed!=16)) result=11;
        profiler_print(snapshot); profile_snapshot_free(snapshot); profiler_stop(); profiler_free();
    }
    for(auto hwnd:windows) if(IsWindow(hwnd)) close_window(hwnd);
    return result;
}
