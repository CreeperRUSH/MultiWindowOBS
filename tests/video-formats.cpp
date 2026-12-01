// SPDX-License-Identifier: GPL-2.0-or-later
// Isolated libobs format/capture test. Readback and raw frame files are test-only.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <obs-module.h>
#include <graphics/vec4.h>
#include <DirectXPackedVector.h>
#include <array>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <functional>
using DirectX::PackedVector::XMConvertHalfToFloat;
static unsigned checks=0;
static void check(bool ok,const char *message) { if(!ok) throw std::runtime_error(message); ++checks; std::cout<<"PASS "<<message<<'\n'; }
static void pump(unsigned milliseconds) {
    const auto until=GetTickCount64()+milliseconds;
    do { MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); } Sleep(5); } while(GetTickCount64()<until);
}
static bool wait_for(const std::function<bool()> &predicate) {
    const auto until=GetTickCount64()+6000;
    do { if(predicate()) return true; pump(30); } while(GetTickCount64()<until); return false;
}
static LRESULT CALLBACK paint(HWND w,UINT m,WPARAM wp,LPARAM lp) {
    if(m==WM_PAINT) { PAINTSTRUCT ps{}; auto dc=BeginPaint(w,&ps); RECT r{}; GetClientRect(w,&r);
        auto b=CreateSolidBrush(RGB(45,180,90)); FillRect(dc,&r,b); DeleteObject(b); EndPaint(w,&ps); return 0; }
    if(m==WM_DESTROY) {PostQuitMessage(0); return 0;}
    return DefWindowProcW(w,m,wp,lp);
}
static void register_pattern() {
    obs_source_info i{}; i.id="amwc_test_hdr_pattern"; i.type=OBS_SOURCE_TYPE_INPUT;
    i.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_CUSTOM_DRAW|OBS_SOURCE_SRGB;
    i.get_name=[](void*){return "Synthetic HDR pattern (test only)";};
    i.create=[](obs_data_t*,obs_source_t *s)->void* {return s;}; i.destroy=[](void*){};
    i.get_width=[](void*)->uint32_t{return 96;}; i.get_height=[](void*)->uint32_t{return 32;};
    i.video_get_color_space=[](void*,size_t,const gs_color_space*){return GS_CS_709_EXTENDED;};
    i.video_render=[](void*,gs_effect_t*) {
        // Known premultiplied, linear values; HDR white > 1. No custom shader.
        const std::array<vec4,3> colors={vec4{2,2,2,1},vec4{0.25f,0.125f,0.0625f,0.5f},vec4{0,0,0,0}};
        auto effect=obs_get_base_effect(OBS_EFFECT_SOLID);
        const bool srgb=gs_framebuffer_srgb_enabled(); gs_enable_framebuffer_srgb(true);
        gs_blend_state_push(); gs_enable_blending(false); gs_matrix_push();
        for(auto color:colors) { gs_effect_set_vec4(gs_effect_get_param_by_name(effect,"color"),&color);
            while(gs_effect_loop(effect,"Solid")) gs_draw_sprite(nullptr,0,32,32); gs_matrix_translate3f(32,0,0); }
        gs_matrix_pop(); gs_blend_state_pop(); gs_enable_framebuffer_srgb(srgb);
    };
    obs_register_source(&i);
}
struct State { uint64_t compositions=0,hits=0,bytes=0; };
static State state(obs_source_t *source) {
    calldata_t cd{}; proc_handler_call(obs_source_get_proc_handler(source),"get_video_state",&cd);
    State s{uint64_t(calldata_int(&cd,"compositions")),uint64_t(calldata_int(&cd,"cache_hits")),uint64_t(calldata_int(&cd,"target_bytes"))}; calldata_free(&cd); return s;
}
struct Capture { obs_source_t *source{}; bool ready=false,compatible=false; gs_color_space space=GS_CS_SRGB; };
static void capture_state(void *opaque) {
    auto &c=*static_cast<Capture*>(opaque);
    obs_source_enum_active_sources(c.source,[](obs_source_t*,obs_source_t *source,void *p) {
        if(auto scene=obs_scene_from_source(source)) obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *v) {
            auto &s=*static_cast<Capture*>(v); auto child=obs_sceneitem_get_source(item);
            if(std::string(obs_source_get_id(child))!="amwc_hwnd_video") return true;
            s.ready=obs_source_get_width(child)>0 && obs_source_get_height(child)>0;
            calldata_t cd{}; proc_handler_call(obs_source_get_proc_handler(child),"get_capture_status",&cd);
            s.compatible=calldata_bool(&cd,"compatibility"); s.space=gs_color_space(calldata_int(&cd,"color_space")); calldata_free(&cd); return true;
        },p);
    },&c);
}
struct Sample {
    obs_source_t *source{}; gs_color_space space=GS_CS_SRGB;
    std::array<std::array<float,4>,4> rgba{}; bool ok=false;
};
static void sample(Sample &s) {
    const auto format=gs_get_format_from_space(s.space);
    auto target=gs_texrender_create(format,GS_ZS_NONE);
    if(target && gs_texrender_begin_with_color_space(target,256,192,s.space)) {
        vec4 clear{}; gs_clear(GS_CLEAR_COLOR,&clear,0,0); gs_ortho(0,256,0,192,-100,100);
        obs_source_video_render(s.source); gs_texrender_end(target);
        auto staging=gs_stagesurface_create(256,192,format);
        if(staging) {
            gs_stage_texture(staging,gs_texrender_get_texture(target)); uint8_t *data{}; uint32_t stride{};
            if(gs_stagesurface_map(staging,&data,&stride)) {
                for(unsigned n=0;n<4;++n) {
                    const unsigned x=n<3?16+n*32:160,y=n<3?16:160;
                    for(unsigned k=0;k<4;++k) s.rgba[n][k]=format==GS_RGBA16F?XMConvertHalfToFloat(reinterpret_cast<const uint16_t*>(data+y*stride+x*8)[k]):float(data[y*stride+x*4+k])/255;
                }
                gs_stagesurface_unmap(staging); s.ok=true;
            }
            gs_stagesurface_destroy(staging);
        }
    }
    gs_texrender_destroy(target);
}
struct Format { const char *name; video_format format; video_colorspace color; video_range_type range; };
struct Raw {
    video_format format; std::filesystem::path path; std::atomic<unsigned> frames{0}; std::atomic<bool> arm{false},saved{false},failed{false};
};
static void raw_frame(void *opaque,video_data *frame) {
    auto &r=*static_cast<Raw*>(opaque); ++r.frames;
    if(!r.arm.exchange(false)) return;
    const bool planar=r.format==VIDEO_FORMAT_I420 || r.format==VIDEO_FORMAT_I444 || r.format==VIDEO_FORMAT_I010;
    const bool high=r.format==VIDEO_FORMAT_P010 || r.format==VIDEO_FORMAT_I010;
    const bool rgb=r.format==VIDEO_FORMAT_BGRA;
    const unsigned planes=rgb?1:planar?3:2;
    std::ofstream f(r.path,std::ios::binary);
    for(unsigned p=0;p<planes;++p) {
        const unsigned width=planar && p && r.format!=VIDEO_FORMAT_I444?320:640;
        const unsigned height=p && r.format!=VIDEO_FORMAT_I444?180:360;
        const unsigned bytes=width*(rgb?4:high?2:1);
        if(!frame->data[p] || frame->linesize[p]<bytes) { r.failed=true; break; }
        for(unsigned y=0;y<height;++y) f.write(reinterpret_cast<const char*>(frame->data[p]+y*frame->linesize[p]),bytes);
    }
    r.failed=r.failed || !f.good(); r.saved=true;
}
int main(int argc,char **argv) {
    if(argc==2 && std::string(argv[1])=="--fixture") {
        SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        WNDCLASSW wc{}; wc.lpfnWndProc=paint; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"AMWC.ColorFixture"; RegisterClassW(&wc);
        if(!CreateWindowExW(0,wc.lpszClassName,L"AMWC HDR/SDR fixture",WS_POPUP|WS_VISIBLE,100,100,256,200,nullptr,nullptr,wc.hInstance,nullptr)) return 3;
        MSG message{}; while(GetMessageW(&message,nullptr,0,0)>0) {TranslateMessage(&message);DispatchMessageW(&message);} return 0;
    }
    if(argc!=4) return 2;
    std::cout<<std::unitbuf;
    struct Fixture {
        PROCESS_INFORMATION process{}; HWND window{};
        ~Fixture() { if(window) PostMessageW(window,WM_CLOSE,0,0); if(process.hProcess) {WaitForSingleObject(process.hProcess,5000);CloseHandle(process.hProcess);} if(process.hThread)CloseHandle(process.hThread); }
    } fixture;
    wchar_t executable[32768]{}; GetModuleFileNameW(nullptr,executable,32768);
    std::wstring command=L"\""+std::wstring(executable)+L"\" --fixture";
    STARTUPINFOW startup{}; startup.cb=sizeof(startup);
    if(!CreateProcessW(executable,command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&fixture.process)) return 3;
    if(!wait_for([&]{
        EnumWindows([](HWND w,LPARAM p)->BOOL {auto &f=*reinterpret_cast<Fixture*>(p); DWORD pid{};GetWindowThreadProcessId(w,&pid);
            if(pid==f.process.dwProcessId && IsWindowVisible(w)) {f.window=w;return FALSE;} return TRUE;},reinterpret_cast<LPARAM>(&fixture));
        return fixture.window!=nullptr;
    })) return 3;
    const auto root=std::filesystem::absolute(argv[1]).generic_u8string(),dll=std::filesystem::absolute(argv[2]).generic_u8string();
    const auto output=std::filesystem::absolute(argv[3]); std::filesystem::create_directories(output);
    SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    auto window=fixture.window;
    if(!window || !obs_startup("en-US",nullptr,nullptr)) return 3;
    obs_source_t *source=nullptr,*pattern=nullptr; obs_scene_t *scene=nullptr; obs_sceneitem_t *patch=nullptr; Raw *connected=nullptr;
    int result=0;
    try {
        register_pattern(); obs_module_t *module{};
        check(obs_open_module(&module,dll.c_str(),output.u8string().c_str())==MODULE_SUCCESS && obs_init_module(module),"plugin loaded in isolated OBS");
        FILETIME ct{},exit{},kernel{},user{}; check(GetProcessTimes(fixture.process.hProcess,&ct,&exit,&kernel,&user)!=FALSE,"process identity");
        const auto token=std::to_string(reinterpret_cast<uintptr_t>(window))+":"+std::to_string(fixture.process.dwProcessId)+":"+std::to_string((uint64_t(ct.dwHighDateTime)<<32)|ct.dwLowDateTime);
        MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); const auto monitor=MonitorFromWindow(window,MONITOR_DEFAULTTONULL);
        check(GetMonitorInfoW(monitor,&mi)!=FALSE,"fixture monitor");
        DISPLAY_DEVICEW device{}; device.cb=sizeof(device); check(EnumDisplayDevicesW(mi.szDevice,0,&device,EDD_GET_DEVICE_INTERFACE_NAME)!=FALSE,"monitor identity");
        char display[1024]{}; WideCharToMultiByte(CP_UTF8,0,device.DeviceID,-1,display,1024,nullptr,nullptr);
        const std::array<Format,7> formats={Format{"NV12-709",VIDEO_FORMAT_NV12,VIDEO_CS_709,VIDEO_RANGE_PARTIAL},
            {"I420-601",VIDEO_FORMAT_I420,VIDEO_CS_601,VIDEO_RANGE_PARTIAL},{"I444-709-full",VIDEO_FORMAT_I444,VIDEO_CS_709,VIDEO_RANGE_FULL},
            {"BGRA-sRGB",VIDEO_FORMAT_BGRA,VIDEO_CS_SRGB,VIDEO_RANGE_FULL},{"I010-PQ",VIDEO_FORMAT_I010,VIDEO_CS_2100_PQ,VIDEO_RANGE_PARTIAL},
            {"P010-PQ",VIDEO_FORMAT_P010,VIDEO_CS_2100_PQ,VIDEO_RANGE_PARTIAL},{"P010-HLG",VIDEO_FORMAT_P010,VIDEO_CS_2100_HLG,VIDEO_RANGE_PARTIAL}};
        std::ofstream csv(output/"formats.csv"); csv<<"method,format,hdr_monitor,capture_space,hdr_white,alpha,compositions_for_40_draws,cache_hits,target_bytes,raw_frames\n";
        for(unsigned mode=0;mode<3;++mode) {
            for(const auto &format:formats) {
                obs_video_info vi{}; vi.graphics_module="libobs-d3d11"; vi.fps_num=60; vi.fps_den=1; vi.base_width=vi.output_width=640; vi.base_height=vi.output_height=360;
                vi.gpu_conversion=true; vi.output_format=format.format; vi.colorspace=format.color; vi.range=format.range;
                check(obs_reset_video(&vi)==OBS_VIDEO_SUCCESS,format.name);
                if(!source) {
                    auto settings=obs_data_create(); obs_data_set_string(settings,"target_runtime",token.c_str()); obs_data_set_string(settings,"monitor",display);
                    obs_data_set_bool(settings,"audio_enabled",false); obs_data_set_int(settings,"capture_method",mode==1?1:0); obs_data_set_bool(settings,"force_sdr",mode==2);
                    source=obs_source_create_private("application_multiwindow_capture","color test",settings); obs_data_release(settings); check(source!=nullptr,"source created");
                    obs_source_enum_active_sources(source,[](obs_source_t*,obs_source_t *child,void *p) {
                        if(auto s=obs_scene_from_source(child)) if(std::string(obs_source_get_name(child)).find("视频")!=std::string::npos) *static_cast<obs_scene_t**>(p)=obs_scene_get_ref(s);
                    },&scene); check(scene!=nullptr,"private video scene");
                    pattern=obs_source_create_private("amwc_test_hdr_pattern","known HDR/alpha values",nullptr); check(pattern!=nullptr,"HDR pattern");
                    patch=obs_scene_add(scene,pattern); check(patch!=nullptr,"pattern in native scene");
                    obs_set_output_source(0,source);
                }
                Raw raw{format.format,output/(std::to_string(mode)+"-"+format.name+".raw")};
                obs_add_raw_video_callback(nullptr,raw_frame,&raw); connected=&raw;
                struct Disconnect { Raw *raw; Raw **connected; ~Disconnect(){ if(*connected) {obs_remove_raw_video_callback(raw_frame,raw);*connected=nullptr;} } } disconnect{&raw,&connected};
                check(wait_for([&]{Capture c{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture_state,&c,true); return c.ready && c.compatible==(mode==1);}),"selected capture path has a real image");
                pump(2200); // Let a previous repeated-draw probe's GPU cache expire.
                State single; struct Single { obs_source_t *source; State *state; } single_work{source,&single};
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){auto &w=*static_cast<Single*>(p); *w.state=state(w.source);},&single_work,true);
                check(single.bytes==0,"single-consumer native scene needs no extra full-canvas target");
                struct Work { obs_source_t *source; obs_scene_t *scene; HMONITOR monitor; bool hdr=false; Sample output,reference,cached; State before,after; bool valid=false; } work{source,scene,monitor};
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){
                    auto &w=*static_cast<Work*>(p); obs_enter_graphics(); w.hdr=gs_is_monitor_hdr(w.monitor);
                    const auto space=obs_source_get_color_space(w.source,0,nullptr);
                    w.output.source=w.source; w.output.space=space; sample(w.output);
                    w.reference.source=obs_scene_get_source(w.scene); w.reference.space=space; sample(w.reference);
                    w.before=state(w.source);
                    auto target=gs_texrender_create(gs_get_format_from_space(space),GS_ZS_NONE);
                    if(target && gs_texrender_begin_with_color_space(target,640,360,space)) {
                        gs_ortho(0,640,0,360,-100,100);
                        for(unsigned n=0;n<40;++n) obs_source_video_render(w.source);
                        gs_texrender_end(target); w.valid=true;
                    }
                    gs_texrender_destroy(target); w.after=state(w.source);
                    w.cached.source=w.source; w.cached.space=space; sample(w.cached);
                    obs_leave_graphics();
                },&work,true);
                check(work.valid && work.output.ok && work.reference.ok,"GPU composition and reference readback");
                check(work.cached.ok,"cached GPU output readback");
                for(unsigned pixel=0;pixel<4;++pixel) for(unsigned channel=0;channel<4;++channel) {
                    check(std::abs(work.output.rgba[pixel][channel]-work.reference.rgba[pixel][channel])<0.009f,"direct output matches native scene color/alpha");
                    check(std::abs(work.cached.rgba[pixel][channel]-work.reference.rgba[pixel][channel])<0.009f,"cached output matches native scene color/alpha");
                }
                const bool hdr=format.color==VIDEO_CS_2100_PQ || format.color==VIDEO_CS_2100_HLG;
                const std::array<float,3> input={45.f/255,180.f/255,90.f/255};
                for(unsigned k=0;k<3;++k) {
                    const auto v=input[k]; const auto expected=hdr?(v<=0.04045f?v/12.92f:std::pow((v+0.055f)/1.055f,2.4f)):v;
                    check(std::abs(work.output.rgba[3][k]-expected)<0.012f,"real SDR window has correct brightness in output space");
                }
                if(hdr) check(work.output.rgba[0][0]>1.9f,"HDR highlight retained above SDR white");
                else check(work.output.rgba[0][0]<=1.0f,"OBS HDR-to-SDR tone mapping");
                check(std::abs(work.output.rgba[1][3]-0.5f)<0.01f && work.output.rgba[2][3]==0,"premultiplied alpha and transparent border");
                check(work.after.compositions-work.before.compositions<=1 && work.after.hits>=work.before.hits+39,"repeated consumers lazily create and reuse one GPU composition");
                check(work.after.bytes==uint64_t(640)*360*(hdr?8:4),"adaptive 8/16-bit target allocation");
                Capture c{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture_state,&c,true);
                if(mode==1 || mode==2 || !work.hdr) check(c.space==GS_CS_SRGB,"SDR capture is labelled SDR");
                else check(c.space==GS_CS_709_EXTENDED,"real HDR WGC color-space report");
                raw.arm=true; check(wait_for([&]{return raw.saved.load();}) && !raw.failed,"OBS converted output frame saved");
                obs_remove_raw_video_callback(raw_frame,&raw); connected=nullptr;
                csv<<mode<<','<<format.name<<','<<work.hdr<<','<<int(c.space)<<','<<work.output.rgba[0][0]<<','<<work.output.rgba[1][3]<<','<<work.after.compositions-work.before.compositions<<','<<work.after.hits-work.before.hits<<','<<work.after.bytes<<','<<raw.frames.load()<<'\n'; csv.flush();
            }
            obs_set_output_source(0,nullptr); pump(2500);
            State idle; struct Idle {obs_source_t *source; State *s;} idle_work{source,&idle};
            obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){auto &w=*static_cast<Idle*>(p); *w.s=state(w.source);},&idle_work,true);
            check(idle.bytes==0,"inactive source releases composition texture");
            if(patch) obs_sceneitem_remove(patch); patch=nullptr;
            obs_source_release(pattern); pattern=nullptr; obs_scene_release(scene); scene=nullptr; obs_source_release(source); source=nullptr;
            for(unsigned n=0;n<3;++n) {obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);obs_queue_task(OBS_TASK_GRAPHICS,[](void*){},nullptr,true);}
        }
    } catch(const std::exception &e) {std::cerr<<"FAIL "<<e.what()<<'\n';result=10;}
    // Raw callback is removed before any stack-owned Raw context leaves scope.
    // A failed assertion while connected is fatal to this isolated test host.
    if(connected) { obs_remove_raw_video_callback(raw_frame,connected); }
    obs_set_output_source(0,nullptr); if(patch)obs_sceneitem_remove(patch); if(pattern)obs_source_release(pattern); if(scene)obs_scene_release(scene); if(source)obs_source_release(source);
    for(unsigned n=0;n<3;++n) {obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);obs_queue_task(OBS_TASK_GRAPHICS,[](void*){},nullptr,true);}
    obs_shutdown(); std::cout<<(result?"FAIL ":"PASS ")<<checks<<" format/capture/resource checks; synthetic HDR pattern is not proof of HDR monitor capture\n"; return result;
}
