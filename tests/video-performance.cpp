// SPDX-License-Identifier: GPL-2.0-or-later
// Isolated measurement: configured OBS encoder -> counting output. No network,
// audio engine, PCM, recording muxer, or user OBS configuration is involved.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <psapi.h>
#include <obs-module.h>
#include "obs-test-module.hpp"
#include <util/platform.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>
#include <thread>
#include <memory>
#include <cstring>
#include <util/base.h>
struct Sink {
    obs_output_t *output;
    std::atomic<uint64_t> bytes{0}, packets{0}, last{0}, max_gap{0};
    std::atomic<bool> failed{false};
};
static Sink *sink=nullptr;
static obs_source_t *diagnostic_source=nullptr;
static std::atomic<bool> query_stop_requested{false};
static std::atomic<bool> query_requested{false},query_started{false},query_completed{false},query_failed{false};
static log_handler_t original_log=nullptr;
static void *original_log_param=nullptr;
static std::atomic<bool> log_requested{false},log_started{false},log_completed{false},log_failed{false};
static std::atomic<uint32_t> log_frames{0};
static void test_log(int level,const char *format,va_list args,void*) {
    if(std::strstr(format,"[amwc-video]") && log_requested.exchange(false)) {
        log_started=true; const auto before=obs_get_total_frames();
        const bool graphics=obs_in_task_thread(OBS_TASK_GRAPHICS);
        Sleep(1500); log_frames=obs_get_total_frames()-before;
        log_failed=graphics || log_frames<30; log_completed=true;
    }
    if(original_log) original_log(level,format,args,original_log_param);
}
static std::atomic<uint64_t> reorders{0},transforms{0};
static void count_reorder(void*,calldata_t*) { ++reorders; }
static void count_transform(void*,calldata_t*) { ++transforms; }
static void require(bool ok,const char *what) { if(!ok) throw std::runtime_error(what); }
static void load(const std::string &dll,const std::string &data) {
    obs_module_t *m{}; require(obs_open_module(&m,dll.c_str(),data.c_str())==MODULE_SUCCESS && obs_init_module(m),dll.c_str());
}
static void register_sink(const char *codec) {
    obs_output_info i{}; i.id="amwc_test_counter"; i.flags=OBS_OUTPUT_VIDEO|OBS_OUTPUT_ENCODED;
    i.get_name=[](void*){return "AMWC test packet counter";};
    i.create=[](obs_data_t*,obs_output_t *o)->void* { sink=new Sink{o}; return sink; };
    i.destroy=[](void *p){delete static_cast<Sink*>(p); sink=nullptr;};
    i.start=[](void *p) { auto o=static_cast<Sink*>(p)->output; return obs_output_can_begin_data_capture(o,0) && obs_output_initialize_encoders(o,0) && obs_output_begin_data_capture(o,0); };
    i.stop=[](void *p,uint64_t){obs_output_end_data_capture(static_cast<Sink*>(p)->output);};
    i.encoded_packet=[](void *p,encoder_packet *packet){
        auto s=static_cast<Sink*>(p);
        if(!packet) { s->failed=true; obs_output_signal_stop(s->output,OBS_OUTPUT_ENCODE_ERROR); return; }
        const auto now=os_gettime_ns(), last=s->last.exchange(now), gap=last?now-last:0;
        auto maximum=s->max_gap.load();
        while(gap>maximum && !s->max_gap.compare_exchange_weak(maximum,gap)) {}
        s->bytes.fetch_add(packet->size); ++s->packets;
    };
    i.get_total_bytes=[](void *p){
        if(query_requested.exchange(false)) {
            query_started=true;
            auto done=std::make_shared<std::atomic<bool>>(false);
            auto reference=obs_source_get_ref(diagnostic_source);
            std::thread([done,reference] {
                const auto deadline=GetTickCount64()+2000;
                while(!query_stop_requested && GetTickCount64()<deadline) Sleep(1);
                Sleep(50); // allow manual Stop to enter its callback drain
                auto props=obs_source_properties(reference); obs_properties_destroy(props);
                obs_enum_outputs([](void*,obs_output_t*){return true;},nullptr);
                obs_source_release(reference); done->store(true);
            }).detach();
            const auto end=GetTickCount64()+2000;
            while(!done->load() && GetTickCount64()<end) Sleep(1);
            query_failed=!done->load(); query_completed=true;
        }
        return static_cast<Sink*>(p)->bytes.load();
    };
    i.encoded_video_codecs=codec; obs_register_output(&i);
}
static unsigned visible_fixture_windows(DWORD pid) {
    struct Count { DWORD pid; unsigned windows=0; } state{pid};
    EnumWindows([](HWND window,LPARAM param)->BOOL {
        auto &count=*reinterpret_cast<Count*>(param); DWORD owner=0;
        GetWindowThreadProcessId(window,&owner);
        if(owner==count.pid && IsWindowVisible(window)) ++count.windows;
        return TRUE;
    },reinterpret_cast<LPARAM>(&state));
    return state.windows;
}
int main(int argc,char **argv) {
    std::cout<<std::unitbuf;
    if(argc!=12 && argc!=13) { std::cerr<<"Usage: video-performance <OBS root> <DLL|native-wgc> <fixture PID> <seconds 10..14400> <auto|compatibility> <CSV> <none|target|graphics> <diagnostics 0|1> <diagnostic interval 1..60 seconds> <fps override 0..240> <test config JSON> [failure hold seconds 0..30]\n"; return 2; }
    const auto failure_hold=argc==13?std::stoul(argv[12]):0; if(failure_hold>30) return 2;
    const auto fps=std::stoul(argv[10]); if(fps>240) return 2;
    auto config=std::unique_ptr<obs_data_t,decltype(&obs_data_release)>(obs_data_create_from_json_file(argv[11]),obs_data_release);
    if(!config) { std::cerr<<"Invalid test configuration JSON\n"; return 2; }
    std::string fixture_profile=obs_data_get_string(config.get(),"fixture_profile");
    if(fixture_profile.empty()) fixture_profile="stress";
    if(fixture_profile!="stress" && fixture_profile!="static-multi" && fixture_profile!="static-single") return 2;
    const bool single_fixture=fixture_profile=="static-single";
    const auto root=std::filesystem::absolute(argv[1]).generic_u8string();
    const bool native=std::string(argv[2])=="native-wgc";
    const auto plugin=native?std::string{}:std::filesystem::absolute(argv[2]).generic_u8string();
    const std::string stall=argv[7]; const bool detailed=std::string(argv[8])=="1";
    const auto diagnostic_interval=std::stoul(argv[9]); if(diagnostic_interval<1 || diagnostic_interval>60) return 2;
    if(stall!="none" && stall!="target" && stall!="graphics" && stall!="output-query" && stall!="diagnostic-log") return 2;
    if((stall=="output-query" || stall=="diagnostic-log") && (!detailed || native)) return 2;
    const auto csv_path=std::filesystem::absolute(argv[6]);
    const auto seconds=std::stoul(argv[4]); if(seconds<10 || seconds>14400) return 2;
    struct Selection { DWORD pid; HWND main{}; LONG area=0; } selection{static_cast<DWORD>(std::stoul(argv[3]))};
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    EnumWindows([](HWND h,LPARAM param)->BOOL {
        auto &s=*reinterpret_cast<Selection*>(param); DWORD pid=0; GetWindowThreadProcessId(h,&pid);
        RECT rect{};
        if(pid==s.pid && IsWindowVisible(h) && !GetWindow(h,GW_OWNER) && GetWindowRect(h,&rect)) {
            const LONG area=(rect.right-rect.left)*(rect.bottom-rect.top);
            if(area>s.area) { s.main=h; s.area=area; }
        }
        return TRUE;
    },reinterpret_cast<LPARAM>(&selection));
    if(!selection.main) return 3;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,selection.pid);
    FILETIME ct{},e{},k{},u{}; if(!process || !GetProcessTimes(process,&ct,&e,&k,&u)) { if(process) CloseHandle(process); return 3; } CloseHandle(process);
    if(single_fixture) {
        // Only the runner's native fixture understands this development command.
        // It closes its own auxiliary HWNDs; product windows are never changed.
        wchar_t fixture_class[64]{};
        if(!GetClassNameW(selection.main,fixture_class,64) || lstrcmpW(fixture_class,L"AMWC.CaptureFixture")!=0) {
            std::cerr<<"Fixture-only control rejected for another window class\n"; return 3;
        }
        if(!PostMessageW(selection.main,WM_COMMAND,111,0)) return 3;
        const auto until=GetTickCount64()+2000;
        while(visible_fixture_windows(selection.pid)!=1 && GetTickCount64()<until) Sleep(10);
        if(visible_fixture_windows(selection.pid)!=1) {
            std::cerr<<"Single-window fixture did not settle\n"; return 3;
        }
    }
    const auto fixture_count=visible_fixture_windows(selection.pid);
    obs_data_set_int(config.get(),"fixture_windows_at_start",fixture_count);
    std::cout<<"FIXTURE profile="<<fixture_profile<<" visible_windows="<<fixture_count<<'\n';
    MONITORINFOEXW monitor{}; monitor.cbSize=sizeof(monitor);
    if(!GetMonitorInfoW(MonitorFromWindow(selection.main,MONITOR_DEFAULTTONULL),&monitor)) return 3;
    DISPLAY_DEVICEW display{}; display.cb=sizeof(display);
    if(!EnumDisplayDevicesW(monitor.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME)) return 3;
    char device[1024]{}; if(!WideCharToMultiByte(CP_UTF8,0,display.DeviceID,-1,device,1024,nullptr,nullptr)) return 3;
    SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    const auto module_config=(csv_path.parent_path()/"module-config").u8string();
    base_get_log_handler(&original_log,&original_log_param); base_set_log_handler(test_log,nullptr);
    if(!obs_startup("en-US",module_config.c_str(),nullptr)) return 4;
    obs_video_info vi{}; vi.graphics_module="libobs-d3d11";
    const auto choose=[](const char *name,auto options) {
        for(const auto &entry:options) if(std::strcmp(name,entry.first)==0) return entry.second;
        throw std::runtime_error(std::string("Unsupported test video setting: ")+name);
    };
    try {
        auto v=std::unique_ptr<obs_data_t,decltype(&obs_data_release)>(obs_data_get_obj(config.get(),"video"),obs_data_release);
        require(bool(v),"video configuration");
        const auto number=[&](const char *key,uint32_t maximum) { auto n=obs_data_get_int(v.get(),key); require(n>0 && n<=maximum,key); return static_cast<uint32_t>(n); };
        vi.fps_num=fps?uint32_t(fps):number("fps_num",240000); vi.fps_den=fps?1:number("fps_den",10000);
        require(double(vi.fps_num)/vi.fps_den<=240,"test FPS limit");
        vi.base_width=number("base_width",8192); vi.base_height=number("base_height",8192);
        vi.output_width=number("output_width",8192); vi.output_height=number("output_height",8192);
        vi.gpu_conversion=obs_data_get_bool(v.get(),"gpu_conversion");
        vi.output_format=choose(obs_data_get_string(v.get(),"output_format"),std::initializer_list<std::pair<const char*,video_format>>{{"NV12",VIDEO_FORMAT_NV12},{"I420",VIDEO_FORMAT_I420},{"I444",VIDEO_FORMAT_I444},{"RGBA",VIDEO_FORMAT_RGBA},{"BGRA",VIDEO_FORMAT_BGRA},{"I010",VIDEO_FORMAT_I010},{"P010",VIDEO_FORMAT_P010},{"P216",VIDEO_FORMAT_P216},{"P416",VIDEO_FORMAT_P416}});
        vi.colorspace=choose(obs_data_get_string(v.get(),"colorspace"),std::initializer_list<std::pair<const char*,video_colorspace>>{{"601",VIDEO_CS_601},{"709",VIDEO_CS_709},{"sRGB",VIDEO_CS_SRGB},{"2100PQ",VIDEO_CS_2100_PQ},{"2100HLG",VIDEO_CS_2100_HLG}});
        vi.range=choose(obs_data_get_string(v.get(),"range"),std::initializer_list<std::pair<const char*,video_range_type>>{{"partial",VIDEO_RANGE_PARTIAL},{"full",VIDEO_RANGE_FULL}});
        vi.scale_type=choose(obs_data_get_string(v.get(),"scale_type"),std::initializer_list<std::pair<const char*,obs_scale_type>>{{"disable",OBS_SCALE_DISABLE},{"point",OBS_SCALE_POINT},{"bilinear",OBS_SCALE_BILINEAR},{"bicubic",OBS_SCALE_BICUBIC},{"lanczos",OBS_SCALE_LANCZOS},{"area",OBS_SCALE_AREA}});
        obs_data_set_int(v.get(),"fps_num",vi.fps_num); obs_data_set_int(v.get(),"fps_den",vi.fps_den);
        obs_data_set_obj(config.get(),"video",v.get());
    } catch(const std::exception &e) { std::cerr<<e.what()<<"\n"; obs_shutdown(); return 2; }
    if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 4; }
    auto levels=obs_data_get_obj(config.get(),"video");
    if(obs_data_has_user_value(levels,"sdr_white_level") || obs_data_has_user_value(levels,"hdr_nominal_peak_level")) {
        const auto white=obs_data_has_user_value(levels,"sdr_white_level")?float(obs_data_get_double(levels,"sdr_white_level")):obs_get_video_sdr_white_level();
        const auto peak=obs_data_has_user_value(levels,"hdr_nominal_peak_level")?float(obs_data_get_double(levels,"hdr_nominal_peak_level")):obs_get_video_hdr_nominal_peak_level();
        if(!(white>0 && peak>=white && peak<=10000)) {obs_data_release(levels);obs_shutdown();return 2;}
        obs_set_video_levels(white,peak);
    }
    obs_data_set_double(levels,"sdr_white_level",obs_get_video_sdr_white_level());
    obs_data_set_double(levels,"hdr_nominal_peak_level",obs_get_video_hdr_nominal_peak_level());
    obs_data_set_obj(config.get(),"video",levels); obs_data_release(levels);
    obs_source_t *source=nullptr; obs_encoder_t *encoder=nullptr; obs_output_t *output=nullptr;
    std::vector<obs_source_t*> scenes;
    struct StallEvents { HANDLE began{},ended{}; ~StallEvents(){ if(began) CloseHandle(began); if(ended) CloseHandle(ended); } } events;
    std::atomic<bool> graphics_began=false,graphics_ended=false;
    obs_data_t *settings=obs_data_create(); int result=0; wchar_t old_title[1024]{}; bool renamed=false;
    try {
        if(native) {
            amwc::test::load_builtin(root, "win-capture");
            GetWindowTextW(selection.main,old_title,1024); const auto title="AMWC performance "+std::to_string(selection.pid);
            SetWindowTextA(selection.main,title.c_str()); renamed=true;
            auto props=obs_get_source_properties("window_capture"); auto list=obs_properties_get(props,"window"); std::string match;
            for(size_t i=0;i<obs_property_list_item_count(list);++i) if(std::string(obs_property_list_item_name(list,i)).find(title)!=std::string::npos) match=obs_property_list_item_string(list,i);
            obs_properties_destroy(props); require(!match.empty(),"native window selection");
            obs_data_set_string(settings,"window",match.c_str()); obs_data_set_int(settings,"method",2); obs_data_set_int(settings,"priority",0);
            obs_data_set_bool(settings,"client_area",false); obs_data_set_bool(settings,"cursor",false); obs_data_set_bool(settings,"capture_audio",false); obs_data_set_bool(settings,"force_sdr",obs_data_get_bool(config.get(),"force_sdr"));
            source=obs_source_create_private("window_capture","native single-window reference",settings);
        } else {
            load(plugin,csv_path.parent_path().u8string());
            const auto token=std::to_string(reinterpret_cast<uintptr_t>(selection.main))+":"+std::to_string(selection.pid)+":"+std::to_string((uint64_t(ct.dwHighDateTime)<<32)|ct.dwLowDateTime);
            obs_data_set_string(settings,"target_runtime",token.c_str()); obs_data_set_string(settings,"monitor",device);
            obs_data_set_bool(settings,"audio_enabled",false); obs_data_set_bool(settings,"force_sdr",obs_data_get_bool(config.get(),"force_sdr"));
            obs_data_set_int(settings,"diagnostic_interval",diagnostic_interval); obs_data_set_int(settings,"diagnostic_duration",0);
            obs_data_set_int(settings,"capture_method",std::string(argv[5])=="compatibility"?1:0);
            source=obs_source_create_private("application_multiwindow_capture","performance application",settings);
        }
        require(source!=nullptr,"video source"); diagnostic_source=source; obs_set_output_source(0,source);
        if(detailed && !native) {
            auto props=obs_source_properties(source); auto button=obs_properties_get(props,"diagnostic_start");
            require(button && obs_property_button_clicked(button,source),"explicit diagnostic opt-in"); obs_properties_destroy(props);
        }
        auto ec=std::unique_ptr<obs_data_t,decltype(&obs_data_release)>(obs_data_get_obj(config.get(),"encoder"),obs_data_release);
        require(bool(ec),"encoder configuration");
        const std::string module=obs_data_get_string(ec.get(),"module");
        require(!module.empty() && module.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")==std::string::npos,"encoder module name");
        amwc::test::load_builtin(root, module);
        auto es=obs_data_get_obj(ec.get(),"settings");
        encoder=obs_video_encoder_create(obs_data_get_string(ec.get(),"id"),"performance-configured-encoder",es,nullptr); obs_data_release(es);
        require(encoder!=nullptr,"configured encoder"); obs_encoder_set_video(encoder,obs_get_video());
        register_sink(obs_encoder_get_codec(encoder));
        output=obs_output_create("amwc_test_counter","local packet measurement",nullptr,nullptr); require(output!=nullptr,"counting output");
        obs_output_set_video_encoder(output,encoder); require(obs_output_start(output),"configured encoder output start");
        auto effective=obs_encoder_get_settings(encoder);
        obs_data_set_obj(ec.get(),"effective_settings",effective); obs_data_release(effective);
        obs_data_set_obj(config.get(),"encoder",ec.get());
        require(obs_data_save_json(config.get(),(csv_path.parent_path()/"effective-config.json").u8string().c_str()),"save effective configuration");
        Sleep(5000); require(sink->packets.load()>0 && !sink->failed,"encoded packet delivery");
        obs_source_enum_active_sources(source,[](obs_source_t*,obs_source_t *child,void *p) {
            if(!obs_scene_from_source(child)) return;
            static_cast<std::vector<obs_source_t*>*>(p)->push_back(obs_source_get_ref(child));
            auto handler=obs_source_get_signal_handler(child);
            signal_handler_connect(handler,"reorder",count_reorder,nullptr);
            signal_handler_connect(handler,"item_transform",count_transform,nullptr);
        },&scenes);
        sink->max_gap=0;
        auto previous_reorders=reorders.load(), previous_transforms=transforms.load();
        if(stall=="target") {
            const auto prefix=L"Local\\AMWC.Stall."+std::to_wstring(selection.pid);
            events.began=CreateEventW(nullptr,TRUE,FALSE,(prefix+L".began").c_str());
            events.ended=CreateEventW(nullptr,TRUE,FALSE,(prefix+L".ended").c_str());
            require(events.began && events.ended,"fixture stall events");
        }
        const auto started=os_gettime_ns(); auto previous_time=started, previous_bytes=sink->bytes.load(), previous_packets=sink->packets.load();
        const auto frames=obs_get_total_frames(), lagged=obs_get_lagged_frames(), skipped=video_output_get_skipped_frames(obs_get_video());
        std::ofstream csv(csv_path); require(csv.good(),"CSV output");
        csv<<"utc_ms,uptime_ms,elapsed_s,encoded_packets,encoded_kbps,max_packet_gap_ms,obs_frame_ms,render_lagged,total_frames,handles,private_mb,scene_reorders,scene_transforms,encoder_skipped,stall_started,stall_finished\n";
        for(unsigned n=0;n<seconds;++n) {
            if(n==5 && stall=="diagnostic-log") log_requested=true;
            if(n==5 && stall=="output-query") query_requested=true;
            if(n==5 && stall=="target") require(PostMessageW(selection.main,WM_APP+2,8000,0)!=0,"fixture stall request");
            if(n==5 && stall=="graphics") {
                struct Block { std::atomic<bool> *began,*ended; };
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *p) {
                    auto b=static_cast<Block*>(p); *b->began=true; Sleep(1500); *b->ended=true; delete b;
                },new Block{&graphics_began,&graphics_ended},false);
            }
            Sleep(1000);
            if(single_fixture) require(visible_fixture_windows(selection.pid)==1,"fixed single-window fixture changed");
            if(stall=="output-query" && query_started && !query_stop_requested) {
                auto props=obs_source_properties(source);
                query_stop_requested=true;
                require(obs_property_button_clicked(obs_properties_get(props,"diagnostic_stop"),source),"manual diagnostic stop while output query is in flight");
                require(obs_property_button_clicked(obs_properties_get(props,"diagnostic_start"),source),"diagnostic restart after drain");
                obs_properties_destroy(props);
            }
            const auto now=os_gettime_ns(), bytes=sink->bytes.load(), packets=sink->packets.load();
            DWORD handles=0; GetProcessHandleCount(GetCurrentProcess(),&handles);
            PROCESS_MEMORY_COUNTERS_EX mem{}; mem.cb=sizeof(mem); GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&mem),sizeof(mem));
            FILETIME wall{}; GetSystemTimeAsFileTime(&wall);
            const auto utc_ms=((uint64_t(wall.dwHighDateTime)<<32)|wall.dwLowDateTime)/10000-11644473600000ULL;
            csv<<utc_ms<<','<<GetTickCount64()<<',';
            csv<<double(now-started)/1e9<<','<<packets-previous_packets<<','<<double(bytes-previous_bytes)*8e6/double(now-previous_time)<<','<<double(sink->max_gap.exchange(0))/1e6<<','<<double(obs_get_average_frame_time_ns())/1e6<<','<<obs_get_lagged_frames()-lagged<<','<<obs_get_total_frames()-frames<<','<<handles<<','<<double(mem.PrivateUsage)/1048576.0<<','<<reorders.load()-previous_reorders<<','<<transforms.load()-previous_transforms<<','<<video_output_get_skipped_frames(obs_get_video())-skipped<<','<<(stall=="target"?WaitForSingleObject(events.began,0)==WAIT_OBJECT_0:stall=="output-query"?query_started.load():stall=="diagnostic-log"?log_started.load():graphics_began.load())<<','<<(stall=="target"?WaitForSingleObject(events.ended,0)==WAIT_OBJECT_0:stall=="output-query"?query_completed.load():stall=="diagnostic-log"?log_completed.load():graphics_ended.load())<<'\n'; csv.flush();
            previous_reorders=reorders.load(); previous_transforms=transforms.load();
            require(!sink->failed && obs_output_active(output),"encoder/output stopped");
            require(packets>previous_packets || (stall=="graphics" && n>=5 && n<=7),"no encoded packets for one second");
            previous_time=now; previous_bytes=bytes; previous_packets=packets;
        }
        if(stall=="target") require(WaitForSingleObject(events.ended,0)==WAIT_OBJECT_0,"fixture did not finish requested UI stall");
        if(stall=="graphics") require(graphics_ended.load(),"graphics stall injection did not finish");
        if(stall=="diagnostic-log") {
            std::cout<<"METRIC diagnostic_log_block_ms=1500 video_frames_advanced="<<log_frames.load()<<'\n';
            require(log_completed && !log_failed,"slow diagnostic logger must not run on or block the graphics thread");
        }
        if(stall=="output-query") require(query_completed && !query_failed,"diagnostic query/stop/property reentry must not retain list or control locks");
        std::cout<<"MEASURED seconds="<<seconds<<" rendered="<<obs_get_total_frames()-frames<<" render_lagged="<<obs_get_lagged_frames()-lagged<<" packets="<<sink->packets.load()<<" bytes="<<sink->bytes.load()<<"\n";
    } catch(const std::exception &e) {
        std::cerr<<"FAIL "<<e.what()<<"\n"; result=10;
        // Explicit development opt-in: leave capture/render threads in their
        // original state briefly so the parent runner can collect two dumps.
        // The failure remains a failure; no OBS lock is held by this wait.
        if(failure_hold) {
            { std::ofstream marker(csv_path.parent_path()/"failure.txt"); marker<<e.what()<<'\n'; }
            Sleep(static_cast<DWORD>(failure_hold*1000));
        }
    }
    if(output) {
        obs_output_force_stop(output);
        const auto until=GetTickCount64()+5000; while(obs_output_active(output) && GetTickCount64()<until) Sleep(10);
        obs_output_release(output);
    }
    for(auto scene:scenes) {
        auto handler=obs_source_get_signal_handler(scene);
        signal_handler_disconnect(handler,"reorder",count_reorder,nullptr);
        signal_handler_disconnect(handler,"item_transform",count_transform,nullptr);
        obs_source_release(scene);
    }
    if(encoder) obs_encoder_release(encoder);
    obs_set_output_source(0,nullptr); if(source) obs_source_release(source); obs_data_release(settings);
    for(unsigned n=0;n<3;++n) { obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true); obs_queue_task(OBS_TASK_GRAPHICS,[](void*){},nullptr,true); }
    obs_shutdown(); base_set_log_handler(original_log,original_log_param); if(renamed) SetWindowTextW(selection.main,old_title);
    return result;
}
