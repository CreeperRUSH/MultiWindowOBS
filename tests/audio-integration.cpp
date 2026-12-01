// SPDX-License-Identifier: GPL-2.0-or-later
// Development only: uniquely named fixtures -> plugin -> OBS scenes -> native
// OBS x264/PCM encoders and Matroska recording output. No desktop/mic sources.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <processsnapshot.h>
#include <map>
#include <obs-module.h>
#include "obs-test-module.hpp"
#include <util/windows/window-helpers.h>
#include <atomic>
#include <array>
#include <functional>
#include <filesystem>
#include <iostream>
#include <set>
#include <string>
#include <stdexcept>
#include <vector>
#include <utility>

// Opt-in test-host hold lets an external collector inspect a failed stop before
// Recorder unwinding force-stops the output and destroys the original evidence.
static unsigned failure_hold_ms=0;
static void require(bool ok,const char *message) {
    if(ok) return;
    if(failure_hold_ms) {
        std::cerr<<"AMWC_AUDIO_FAILURE_HOLD "<<message<<std::endl;
        Sleep(std::exchange(failure_hold_ms,0u));
    }
    throw std::runtime_error(message);
}
static bool wait_for(const std::function<bool()> &f,unsigned ms=10000) {
    const auto end=GetTickCount64()+ms;
    do { if(f()) return true; Sleep(40); } while(GetTickCount64()<end);
    return false;
}
static HWND fixture(DWORD wanted) {
    struct Find { DWORD pid; HWND root{}; LONG area{}; } f{wanted};
    EnumWindows([](HWND h,LPARAM arg)->BOOL {
        auto &s=*reinterpret_cast<Find*>(arg); DWORD pid{}; GetWindowThreadProcessId(h,&pid);
        wchar_t cls[64]{}; GetClassNameW(h,cls,64);
        if(pid!=s.pid || wcscmp(cls,L"AMWC.CaptureFixture") || GetWindow(h,GW_OWNER)) return TRUE;
        RECT r{}; GetWindowRect(h,&r); const auto area=(r.right-r.left)*(r.bottom-r.top);
        if(area>s.area) { s.root=h; s.area=area; } return TRUE;
    },reinterpret_cast<LPARAM>(&f));
    return f.root;
}
static std::vector<HWND> children_of(DWORD root) {
    std::set<DWORD> children;
    const auto snapshot=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0);
    if(snapshot!=INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{}; pe.dwSize=sizeof(pe);
        if(Process32FirstW(snapshot,&pe)) do { if(pe.th32ParentProcessID==root) children.insert(pe.th32ProcessID); } while(Process32NextW(snapshot,&pe));
        CloseHandle(snapshot);
    }
    std::vector<HWND> result;
    for(auto pid:children) { if(auto h=fixture(pid)) result.push_back(h); }
    return result;
}
struct Resources { DWORD handles{}; SIZE_T bytes{}; unsigned alpc{},threads{}; };
static Resources resources(const char *phase) {
    Resources r; GetProcessHandleCount(GetCurrentProcess(),&r.handles);
    PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb=sizeof(memory);
    GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory)); r.bytes=memory.PrivateUsage;
    HPSS snap{}; HPSSWALK walk{};
    const auto flags=static_cast<PSS_CAPTURE_FLAGS>(PSS_CAPTURE_HANDLES|PSS_CAPTURE_HANDLE_NAME_INFORMATION|PSS_CAPTURE_HANDLE_TYPE_SPECIFIC_INFORMATION);
    if(PssCaptureSnapshot(GetCurrentProcess(),flags,0,&snap)==ERROR_SUCCESS) {
        if(PssWalkMarkerCreate(nullptr,&walk)==ERROR_SUCCESS) {
            PSS_HANDLE_ENTRY entry{};
            while(PssWalkSnapshot(snap,PSS_WALK_HANDLES,walk,&entry,sizeof(entry))==ERROR_SUCCESS) {
                std::wstring name=entry.TypeName?std::wstring(entry.TypeName,entry.TypeNameLength/sizeof(wchar_t)):L"";
                while(!name.empty() && name.back()==0) name.pop_back();
                if(name==L"ALPC Port") ++r.alpc; if(name==L"Thread") ++r.threads;
            }
            PssWalkMarkerFree(walk);
        }
        PssFreeSnapshot(GetCurrentProcess(),snap);
    }
    std::cout<<"AUDIO_RESOURCES "<<phase<<" handles="<<r.handles<<" ALPC="<<r.alpc<<" threadHandles="<<r.threads<<" private="<<r.bytes<<"\n"; return r;
}
static std::string token(HWND h) {
    DWORD pid{}; GetWindowThreadProcessId(h,&pid);
    auto p=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid); FILETIME c{},e{},k{},u{};
    const bool valid=p && GetProcessTimes(p,&c,&e,&k,&u);
    if(p) CloseHandle(p); require(valid,"fixture identity");
    return std::to_string(reinterpret_cast<uintptr_t>(h))+":"+std::to_string(pid)+":"+std::to_string((uint64_t(c.dwHighDateTime)<<32)|c.dwLowDateTime);
}
static std::set<obs_source_t*> units(obs_source_t *parent) {
    std::set<obs_source_t*> result;
    obs_source_enum_full_tree(parent,[](obs_source_t*,obs_source_t *child,void *data) {
        if(std::string(obs_source_get_id(child))=="wasapi_process_output_capture") static_cast<std::set<obs_source_t*>*>(data)->insert(child);
    },&result);
    return result;
}
static bool hooked(obs_source_t *child) {
    calldata_t cd{};
    const bool called=proc_handler_call(obs_source_get_proc_handler(child),"get_hooked",&cd);
    const bool hooked=calldata_bool(&cd,"hooked"); calldata_free(&cd);
    return called && hooked;
}
static bool ready(obs_source_t *parent) {
    auto found=units(parent); return found.size()==1 && hooked(*found.begin());
}
static void load(const std::string &dll,const std::string &data) {
    obs_module_t *m{}; require(obs_open_module(&m,dll.c_str(),data.c_str())==MODULE_SUCCESS && obs_init_module(m),dll.c_str());
}
struct Recorder {
    obs_output_t *output{}; obs_encoder_t *video{}; std::array<obs_encoder_t*,6> audio{};
    std::atomic<bool> stopped{true}; std::atomic<int> code{0}; std::string directory;
    obs_source_t *reference{}; obs_data_t *reference_tracks{};
    explicit Recorder(std::string path,obs_source_t *comparison):directory(std::move(path)),reference(comparison) {
        reference_tracks=obs_data_create_from_json_file((directory+"/reference-tracks.json").c_str());
        if(!reference_tracks) reference_tracks=obs_data_create();
        auto settings=obs_data_create(); obs_data_set_string(settings,"preset","ultrafast"); obs_data_set_string(settings,"rate_control","CRF");
        obs_data_set_int(settings,"crf",25); obs_data_set_int(settings,"keyint_sec",1);
        video=obs_video_encoder_create("obs_x264","test-video",settings,nullptr); obs_data_release(settings);
        require(video!=nullptr,"OBS x264 encoder"); obs_encoder_set_video(video,obs_get_video());
        output=obs_output_create("ffmpeg_muxer","test-recording",nullptr,nullptr); require(output!=nullptr,"OBS Matroska output");
        obs_output_set_video_encoder(output,video);
        for(size_t i=0;i<audio.size();++i) {
            const auto name="test-track-"+std::to_string(i+1);
            audio[i]=obs_audio_encoder_create("ffmpeg_pcm_s16le",name.c_str(),nullptr,i,nullptr);
            require(audio[i]!=nullptr,"OBS PCM encoder"); obs_encoder_set_audio(audio[i],obs_get_audio()); obs_output_set_audio_encoder(output,audio[i],i);
        }
        signal_handler_connect(obs_output_get_signal_handler(output),"stop",[](void *p,calldata_t *cd) {
            auto r=static_cast<Recorder*>(p); r->code=static_cast<int>(calldata_int(cd,"code")); r->stopped=true;
        },this);
    }
    ~Recorder() {
        if(output) { if(obs_output_active(output)) { obs_output_force_stop(output); wait_for([&]{return stopped.load();},5000); } obs_output_release(output); }
        for(auto a:audio) if(a) obs_encoder_release(a);
        if(video) obs_encoder_release(video);
        obs_data_release(reference_tracks);
    }
    void record(const char *name,unsigned seconds=5) {
        // Test-only reference is isolated on track 6, never mixed with the
        // product. Disable it for the six-track routing and digital-silence
        // checks so those retain their original strict assertions.
        const std::set<std::string> comparisons={"01-root-and-unrelated","02-multiple-windows","03-late-child",
            "03b-hidden-child","05-half-volume","07-minimized","08-other-monitor","09-two-scene-references",
            "11-scene-switch","13-reactivated","15-monitor-and-output","16-sync-zero","17-sync-plus300"};
        const std::string label=name;
        const bool compare=reference && (label.rfind("levels-",0)==0 || label.rfind("sync-",0)==0 || comparisons.count(label));
        if(reference && obs_source_get_audio_mixers(reference)!=(compare?32u:0u)) {
            obs_source_set_audio_mixers(reference,compare?32u:0u); Sleep(500);
        }
        obs_data_set_int(reference_tracks,name,compare?6:0);
        require(obs_data_save_json(reference_tracks,(directory+"/reference-tracks.json").c_str()),"record reference track map");
        const auto filename=directory+"/"+name+".mkv";
        auto settings=obs_data_create(); obs_data_set_string(settings,"path",filename.c_str()); obs_data_set_bool(settings,"allow_overwrite",true);
        obs_output_update(output,settings); obs_data_release(settings); stopped=false; code=0;
        if(!obs_output_start(output)) { stopped=true; throw std::runtime_error(std::string("record start: ")+obs_output_get_last_error(output)); }
        Sleep(seconds*1000); obs_output_stop(output);
        require(wait_for([&]{return stopped.load();}),"recording stop timeout"); require(code==0,"recording output error");
        std::cout<<"RECORDED "<<name<<" seconds="<<seconds<<" bytes="<<obs_output_get_total_bytes(output)<<" frames="<<obs_output_get_total_frames(output)<<"\n";
    }
};
int main(int argc,char **argv) {
    std::cout<<std::unitbuf;
    if(argc<6 || argc>8) { std::cerr<<"audio-integration OBS-root plugin-dll root-fixture-PID unrelated-fixture-PID evidence-directory [mode [failure-hold-seconds]]\n"; return 2; }
    if(argc==8) {
        try {
            const std::string value=argv[7];
            if(value.empty() || value.find_first_not_of("0123456789")!=std::string::npos) return 2;
            const auto seconds=std::stoul(value); if(seconds>60) return 2;
            failure_hold_ms=static_cast<unsigned>(seconds)*1000;
        } catch(...) { return 2; }
    }
    const std::string mode=argc>=7?argv[6]:"full";
    if(!std::set<std::string>{"full","scope","matching","sync","native-sync","levels","drift"}.count(mode)) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::string base=argv[1], directory=argv[5];
    const bool scope_only=mode=="scope";
    const bool matching_only=mode=="matching";
    const bool levels_only=mode=="levels";
    const bool native_sync=mode=="native-sync";
    const bool sync_only=native_sync || (mode=="sync");
    const auto match_title="AMWC Audio Match "+std::to_string(GetCurrentProcessId());
    SetCurrentDirectoryA((base+"/bin/64bit").c_str()); SetDllDirectoryA((base+"/bin/64bit").c_str());
    HWND root=fixture(static_cast<DWORD>(std::stoul(argv[3]))), unrelated=fixture(static_cast<DWORD>(std::stoul(argv[4])));
    if(!root || !unrelated) return 3;
    // Native audio matching intentionally follows OBS, not immutable PID leases.
    // Scope/control tests use distinct titles; same-title ambiguity is a documented
    // native limitation, not an exact-instance guarantee of this suite.
    SetWindowTextA(root,(match_title+" root").c_str());
    SetWindowTextA(unrelated,(match_title+" unrelated").c_str());
    if(!obs_startup("en-US",nullptr,nullptr)) return 4;
    obs_scene_t *scene=nullptr,*second=nullptr,*both=nullptr; obs_source_t *source=nullptr,*native=nullptr,*reference=nullptr; obs_data_t *settings=nullptr; int result=0;
    try {
        obs_audio_info ai{}; ai.samples_per_sec=48000; ai.speakers=SPEAKERS_STEREO; require(obs_reset_audio(&ai),"audio engine");
        obs_video_info vi{}; vi.graphics_module="libobs-d3d11"; vi.fps_num=30; vi.fps_den=1;
        vi.base_width=1920; vi.base_height=1080; vi.output_width=640; vi.output_height=360; vi.output_format=VIDEO_FORMAT_NV12; vi.gpu_conversion=true;
        vi.colorspace=VIDEO_CS_709; vi.range=VIDEO_RANGE_PARTIAL; vi.scale_type=OBS_SCALE_BILINEAR;
        require(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,"video engine");
        amwc::test::load_builtin(base, "obs-ffmpeg");
        amwc::test::load_builtin(base, "obs-x264");
        load(argv[2],directory);
        amwc::test::load_builtin(base, "win-wasapi");
        obs_post_load_modules();
        settings=obs_data_create(); obs_data_set_string(settings,"target_runtime",token(root).c_str());
        if(matching_only) {
            SetWindowTextA(root,match_title.c_str()); obs_data_set_int(settings,"target_mode",1); obs_data_set_int(settings,"match_priority",2);
            obs_data_set_string(settings,"path","amwc-window-fixture.exe"); obs_data_set_string(settings,"title",match_title.c_str());
            obs_data_set_string(settings,"window_class","AMWC.CaptureFixture");
        }
        MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); GetMonitorInfoW(MonitorFromWindow(root,MONITOR_DEFAULTTONULL),&mi);
        DISPLAY_DEVICEW display{}; display.cb=sizeof(display); require(EnumDisplayDevicesW(mi.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME)!=FALSE,"fixture display");
        char device[2048]{}; WideCharToMultiByte(CP_UTF8,0,display.DeviceID,-1,device,2048,nullptr,nullptr); obs_data_set_string(settings,"monitor",device);
        obs_data_set_bool(settings,"audio_enabled",!native_sync); obs_data_set_int(settings,"audio_scope",1); obs_data_set_int(settings,"scope",1);
        source=obs_source_create("application_multiwindow_capture","one-plugin-source",settings,nullptr); require(source!=nullptr,"plugin source");
        obs_source_set_audio_mixers(source,1); obs_source_set_muted(source,false);
        require((obs_source_get_output_flags(source)&OBS_SOURCE_AUDIO)!=0,"standard audio source flag");
        scene=obs_scene_create_private("user-scene-A"); second=obs_scene_create_private("user-scene-B"); both=obs_scene_create_private("two-references");
        require(scene && second && both,"user scenes");
        auto item=obs_scene_add(scene,source); require(item!=nullptr,"single plugin scene item");
        obs_scene_add(second,source); obs_scene_add(both,obs_scene_get_source(scene)); obs_scene_add(both,obs_scene_get_source(second));
        const auto native_key=match_title+" root:AMWC.CaptureFixture:amwc-window-fixture.exe";
        auto native_capture=[&](const char *name,uint32_t mixers) {
            auto ns=obs_data_create(); obs_data_set_string(ns,"window",native_key.c_str()); obs_data_set_int(ns,"priority",WINDOW_PRIORITY_TITLE);
            auto capture=obs_source_create_private("wasapi_process_output_capture",name,ns); obs_data_release(ns);
            require(capture!=nullptr,"direct native comparison source");
            obs_source_set_audio_mixers(capture,mixers);
            require(obs_scene_add(scene,capture)!=nullptr,"direct native comparison item");
            require(obs_scene_add(second,capture)!=nullptr,"direct native scene-switch comparison item");
            return capture;
        };
        if(native_sync) native=native_capture("direct-native-controlled",1);
        if(levels_only || sync_only || mode=="full" || mode=="drift") reference=native_capture("simultaneous-zero-offset-reference",32);
        obs_set_output_source(0,obs_scene_get_source(scene));
        require(wait_for([&]{return native_sync?hooked(native):ready(source);}),"built-in application audio ready");
        const auto initial=native_sync?nullptr:*units(source).begin();
        if (initial) {
            require(obs_source_muted(initial) && obs_source_get_audio_mixers(initial) == 0,
                    "private application capture must have no audible mixer route");
            bool monitoring_off = true;
            obs_source_enum_full_tree(source, [](obs_source_t *, obs_source_t *child, void *data) {
                if (obs_source_get_monitoring_enabled(child))
                    *static_cast<bool *>(data) = false;
            }, &monitoring_off);
            require(monitoring_off, "private sources must start with monitoring disabled");
            std::cout << "PASS private monitoring off and single parent mixer route\n";
        }
        auto update=[&]{obs_source_update(source,settings); Sleep(1200);};
        auto same_unit=[&]{auto u=units(source); require(u.size()==1 && *u.begin()==initial,"unnecessary audio unit replacement/duplication");};
        require(obs_source_audio_active(native_sync?native:source),"visible mixer source eligibility");
        std::cout<<"PASS standard mixer source; one built-in process-tree unit; direct_native="<<native_sync<<"; monitoring default="<<obs_source_get_monitoring_enabled(native_sync?native:source)<<"\n";
        {
            if(reference) require(wait_for([&]{return hooked(reference);}),"simultaneous native reference ready");
            Recorder recording(directory,reference);
            auto record_minute = [&] {
                // Only the selected fixture should produce flashes and tone pulses.
                PostMessageW(root, WM_COMMAND, 111, 0);
                for (auto window : children_of(static_cast<DWORD>(std::stoul(argv[3]))))
                    PostMessageW(window, WM_COMMAND, 106, 0);
                Sleep(1200);
                recording.record("16-sync-zero", 60);
            };
            if (mode == "drift") {
                record_minute();
            } else if(levels_only) {
                // A separate native capture is TEST ONLY, isolated on track 6.
                // Comparing simultaneous levels avoids mistaking device/fixture
                // gain drift across several minutes for duplicate plugin mixing.
                Sleep(1200); recording.record("levels-01-baseline");
                ShowWindow(root,SW_MINIMIZE); Sleep(800); same_unit(); recording.record("levels-02-minimized"); ShowWindow(root,SW_RESTORE);
                RECT original{}; GetWindowRect(root,&original);
                struct Mon { HMONITOR selected,other; } mons{MonitorFromWindow(root,MONITOR_DEFAULTTONULL),nullptr};
                EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM p)->BOOL {auto &m=*reinterpret_cast<Mon*>(p);if(h!=m.selected)m.other=h;return TRUE;},reinterpret_cast<LPARAM>(&mons));
                require(mons.other!=nullptr,"second monitor for simultaneous level test");
                MONITORINFO other_monitor{}; other_monitor.cbSize=sizeof(other_monitor); GetMonitorInfoW(mons.other,&other_monitor);
                SetWindowPos(root,nullptr,other_monitor.rcMonitor.left+100,other_monitor.rcMonitor.top+100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
                Sleep(800); same_unit(); recording.record("levels-03-other-monitor");
                SetWindowPos(root,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
                obs_set_output_source(0,obs_scene_get_source(both)); Sleep(1000); same_unit(); recording.record("levels-04-two-references");
                obs_set_output_source(0,obs_scene_get_source(second)); Sleep(1000); same_unit(); recording.record("levels-05-scene-switch");
                obs_source_set_volume(source,0.5f); Sleep(1200); recording.record("levels-06-half");
                obs_source_set_muted(source,true); Sleep(1200); recording.record("levels-07-muted");
                std::cout<<"PASS simultaneous plugin/native reference recorded on separate tracks 1/6; analyze ratios\n";
            } else if(sync_only) {
                auto controlled=native_sync?native:source;
                Sleep(2000); recording.record("sync-01-zero",12);
                obs_source_set_sync_offset(controlled,300000000);
                require(obs_source_get_sync_offset(controlled)==300000000,"standard offset property stored");
                Sleep(1500); recording.record("sync-02-live300",12);
                if(native_sync) {
                    auto ns=obs_data_create(); obs_data_set_string(ns,"window",""); obs_data_set_int(ns,"priority",WINDOW_PRIORITY_EXE);
                    obs_source_update(native,ns); require(wait_for([&]{return !hooked(native);}),"native source disconnect");
                    Sleep(1200); obs_data_set_string(ns,"window",native_key.c_str()); obs_data_set_int(ns,"priority",WINDOW_PRIORITY_TITLE);
                    obs_source_update(native,ns); obs_data_release(ns); require(wait_for([&]{return hooked(native);}),"native source reconnect");
                } else {
                    obs_data_set_bool(settings,"audio_enabled",false); update(); require(units(source).empty(),"audio toggle off");
                    obs_data_set_bool(settings,"audio_enabled",true); update(); require(wait_for([&]{return ready(source);}),"audio toggle on");
                }
                Sleep(2000); recording.record("sync-03-restarted300",12);
                for(const auto &step:std::array<std::pair<const char*,int64_t>,3>{{
                    {"sync-04-live-zero",0},{"sync-05-live-minus100",-100000000},{"sync-06-live-plus150",150000000}}}) {
                    obs_source_set_sync_offset(controlled,step.second); Sleep(1500); recording.record(step.first,12);
                }
                std::cout<<"PASS sync observations recorded; inspect file offsets, not the stored setting\n";
            } else if(matching_only) {
                recording.record("match-01-root",4);
                auto saved=obs_save_source(source); obs_data_release(saved);
                obs_data_set_bool(settings,"capture_cursor",true); update(); same_unit(); recording.record("match-02-cursor",4);
                obs_data_set_bool(settings,"capture_cursor",false); update(); same_unit();
                SetWindowTextA(root,(match_title+" renamed").c_str()); SetWindowTextA(unrelated,match_title.c_str());
                Sleep(1500); update(); same_unit(); recording.record("match-03-renamed",4);
                obs_data_set_string(settings,"title",(match_title+" absent").c_str()); update();
                require(wait_for([&]{return units(source).empty();}),"ambiguous matching revokes old audio domain"); recording.record("match-04-ambiguous",4);
                obs_data_set_string(settings,"title",match_title.c_str()); update();
                require(wait_for([&]{return ready(source);}),"unique title rebinds independent audio instance"); recording.record("match-05-switched",4);
                obs_source_set_muted(source,true); Sleep(1200); recording.record("match-06-muted",4);
                obs_source_set_muted(source,false); obs_data_set_int(settings,"target_mode",0);
                obs_data_set_string(settings,"target_runtime","stale-selection"); obs_data_set_bool(settings,"reconnect",true); update();
                require(wait_for([&]{return units(source).empty();}),"stale direct selection cannot reuse prior audio rule"); recording.record("match-07-stale-selection",4);
                std::cout<<"PASS matching audio: cursor/save unchanged, title locked, ambiguity silent, explicit rule switch, mixer mute and stale selection recorded\n";
            } else if(scope_only) {
                PostMessageW(root,WM_COMMAND,106,0); Sleep(1500);
                recording.record("21-unrelated-only",6);
                ShowWindow(root,SW_MINIMIZE); Sleep(800); recording.record("22-unrelated-only-minimized",6); ShowWindow(root,SW_RESTORE);
                struct OtherMonitor { HMONITOR selected,other; } monitor{MonitorFromWindow(root,MONITOR_DEFAULTTONULL),nullptr};
                EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM p)->BOOL {auto &m=*reinterpret_cast<OtherMonitor*>(p);if(h!=m.selected)m.other=h;return TRUE;},reinterpret_cast<LPARAM>(&monitor));
                require(monitor.other!=nullptr,"second monitor for scope negative control");
                MONITORINFO mi2{}; mi2.cbSize=sizeof(mi2); GetMonitorInfoW(monitor.other,&mi2);
                SetWindowPos(root,nullptr,mi2.rcMonitor.left+100,mi2.rcMonitor.top+100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
                Sleep(800); recording.record("23-unrelated-only-cross-monitor",6);
                require(ready(source),"scope negative control kept capture active");
                obs_data_set_string(settings,"target_runtime",token(unrelated).c_str()); update(); require(wait_for([&]{return ready(source);}),"positive control identity"); recording.record("24-unrelated-positive-control",6);
                std::cout<<"PASS native matched-tree negative/positive controls recorded\n";
            } else {
            recording.record("01-root-and-unrelated",6);
            PostMessageW(root,WM_COMMAND,101,0); PostMessageW(root,WM_COMMAND,102,0); PostMessageW(root,WM_COMMAND,103,0); Sleep(800); same_unit();
            recording.record("02-multiple-windows");
            PostMessageW(root,WM_COMMAND,105,0); Sleep(2000); same_unit();
            recording.record("03-late-child");
            for(auto h:children_of(static_cast<DWORD>(std::stoul(argv[3])))) ShowWindow(h,SW_HIDE);
            Sleep(800); same_unit(); recording.record("03b-hidden-child");
            obs_source_set_muted(source,true); Sleep(1200); same_unit(); recording.record("04-muted");
            obs_source_set_muted(source,false); obs_source_set_volume(source,0.5f); Sleep(1200); recording.record("05-half-volume");
            obs_source_set_volume(source,1.0f); Sleep(1200);
            for(unsigned track=1;track<=6;++track) {
                obs_source_set_audio_mixers(source,1u<<(track-1));
                Sleep(1200); recording.record(("06-track-"+std::to_string(track)).c_str(),4);
            }
            obs_source_set_audio_mixers(source,1); Sleep(1200);
            ShowWindow(root,SW_MINIMIZE); Sleep(800); same_unit(); recording.record("07-minimized"); ShowWindow(root,SW_RESTORE);
            RECT original{}; GetWindowRect(root,&original);
            struct Mon { HMONITOR selected,other; } mons{MonitorFromWindow(root,MONITOR_DEFAULTTONULL),nullptr};
            EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM p)->BOOL {auto &m=*reinterpret_cast<Mon*>(p);if(h!=m.selected)m.other=h;return TRUE;},reinterpret_cast<LPARAM>(&mons));
            if(mons.other) { MONITORINFO m{};m.cbSize=sizeof(m);GetMonitorInfoW(mons.other,&m);SetWindowPos(root,nullptr,m.rcMonitor.left+100,m.rcMonitor.top+100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);Sleep(800);same_unit();recording.record("08-other-monitor");SetWindowPos(root,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE); }
            obs_set_output_source(0,obs_scene_get_source(both)); Sleep(1000); same_unit(); recording.record("09-two-scene-references");
            obs_source_set_muted(source,true); Sleep(1200); recording.record("10-two-references-muted");
            obs_source_set_muted(source,false); Sleep(1200); obs_set_output_source(0,obs_scene_get_source(second)); Sleep(800); recording.record("11-scene-switch");
            obs_set_output_source(0,obs_scene_get_source(scene)); obs_sceneitem_set_visible(item,false); Sleep(1200); recording.record("12-hidden-source");
            obs_sceneitem_set_visible(item,true); require(wait_for([&]{return ready(source);}),"reactivation"); recording.record("13-reactivated");
            const auto tracks = obs_source_get_audio_mixers(source);
            obs_source_set_monitoring_enabled(source, true);
            require(obs_source_get_monitoring_enabled(source), "monitoring must be enabled");
            obs_source_set_audio_mixers(source, 0);
            Sleep(1200); recording.record("14-monitor-only");
            obs_source_set_audio_mixers(source, tracks);
            Sleep(1200); recording.record("15-monitor-and-output");
            obs_source_set_monitoring_enabled(source, false); Sleep(1200);
            record_minute();
            obs_source_set_sync_offset(source,300000000); Sleep(1500); recording.record("17-sync-plus300",12);
            obs_source_set_sync_offset(source,0); Sleep(1500);
            obs_data_set_string(settings,"target_runtime",token(unrelated).c_str()); update(); require(wait_for([&]{return ready(source);}),"target switch binding"); recording.record("18-switched-instance");
            obs_data_set_string(settings,"target_runtime",token(root).c_str()); update(); require(wait_for([&]{return ready(source);}),"switch back");
            // Warm-up then repeatedly revoke/recreate only the audio domain.
            Resources baseline{}; resources("probe-warmup");
            for(unsigned cycle=1;cycle<=30;++cycle) {
                obs_data_set_bool(settings,"audio_enabled",false); update(); require(units(source).empty(),"disabled audio unit retained");
                obs_wait_for_destroy_queue(); Sleep(200);
                if(cycle==5) baseline=resources("warm-after-five");
                if(cycle==30) {
                    Sleep(3000); const auto final=resources("settled-after-thirty");
                    require(static_cast<int64_t>(final.handles)-baseline.handles<=8,"audio lifecycle handle growth");
                    require(final.alpc<=baseline.alpc+1,"audio lifecycle ALPC growth");
                    require(final.bytes<=baseline.bytes+64*1024*1024,"audio lifecycle memory growth");
                    require(final.threads<=baseline.threads+4,"audio lifecycle thread growth");
                    std::cout<<"PASS thirty audio domain create/delete cycles\n";
                }
                obs_data_set_bool(settings,"audio_enabled",true); update(); require(wait_for([&]{return ready(source);}),"audio domain recreation");
            }
            PostMessageW(root,WM_CLOSE,0,0); require(wait_for([&]{return units(source).empty();}),"closed root audio revoked"); recording.record("19-root-closed");
            obs_sceneitem_remove(item); obs_scene_release(second); second=nullptr; obs_scene_release(both); both=nullptr; obs_source_release(source); source=nullptr;
            obs_wait_for_destroy_queue(); recording.record("20-deleted");
            }
        }
        std::cout<<"PASS audio runtime scenarios recorded; file analysis required for delivery/control verdict\n";
    } catch(const std::exception &e) { std::cerr<<"FAIL "<<e.what()<<"\n"; result=10; }
    obs_set_output_source(0,nullptr);
    if(both) obs_scene_release(both); if(second) obs_scene_release(second); if(scene) obs_scene_release(scene);
    if(native) obs_source_release(native);
    if(reference) obs_source_release(reference);
    if(source) obs_source_release(source); if(settings) obs_data_release(settings);
    obs_wait_for_destroy_queue(); obs_shutdown(); return result;
}
