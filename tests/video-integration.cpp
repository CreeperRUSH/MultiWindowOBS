// SPDX-License-Identifier: GPL-2.0-or-later
// Video-only integration harness. Never initializes or loads audio modules.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>
#include <psapi.h>
#include <processsnapshot.h>
#include <map>
#include <set>
#include <thread>
#include <atomic>
#include <algorithm>
#include <cmath>
#include <utility>
#include <obs-module.h>
#include "obs-test-module.hpp"
#include "cursor-placement.hpp"
#include <graphics/vec4.h>
#include <iostream>
#include <vector>
#include <string>
#include <stdexcept>
#include <functional>
#include <cstdint>
#include <fstream>
#include <filesystem>
static bool expect_compatibility=false;
static obs_source_t *geometry_source=nullptr;
static obs_source_t *window_source(obs_source_t *parent,HWND hwnd);
static bool uses_compatibility(HWND window) {
    auto source=geometry_source?window_source(geometry_source,window):nullptr;
    if(!source) return false;
    struct Query { obs_source_t *source; bool compatible=false; } query{source};
    const auto read=[](void *p) {
        auto q=static_cast<Query*>(p); calldata_t state{};
        proc_handler_call(obs_source_get_proc_handler(q->source),"get_capture_status",&state);
        q->compatible=calldata_bool(&state,"compatibility"); calldata_free(&state);
    };
    if(obs_in_task_thread(OBS_TASK_GRAPHICS)) read(&query); else obs_queue_task(OBS_TASK_GRAPHICS,read,&query,true);
    obs_source_release(source); return query.compatible;
}
static HRESULT image_bounds(HWND window,RECT *bounds) {
    if(!uses_compatibility(window)) return DwmGetWindowAttribute(window,DWMWA_EXTENDED_FRAME_BOUNDS,bounds,sizeof(*bounds));
    POINT origin{};
    if(!GetClientRect(window,bounds) || !ClientToScreen(window,&origin)) return E_FAIL;
    OffsetRect(bounds,origin.x,origin.y); return S_OK;
}
struct Row { HWND hwnd{}; vec2 position{},scale{}; obs_sceneitem_crop crop{}; uint32_t width{},height{}; };
struct State { std::vector<Row> rows; unsigned audio_sources=0; };
static void fail(const char *what) { throw std::runtime_error(what); }
// Development diagnostics only; counts handles in this test process, never
// snapshots another application or reads handle object names.
static void handle_types(const char *phase) {
    HPSS snapshot{}; HPSSWALK walk{};
    auto flags=static_cast<PSS_CAPTURE_FLAGS>(PSS_CAPTURE_HANDLES|PSS_CAPTURE_HANDLE_NAME_INFORMATION|PSS_CAPTURE_HANDLE_TYPE_SPECIFIC_INFORMATION);
    auto status=PssCaptureSnapshot(GetCurrentProcess(),flags,0,&snapshot);
    if(status!=ERROR_SUCCESS) { std::cout<<"HANDLE_TYPES unavailable="<<status<<"\n"; return; }
    std::map<std::wstring,unsigned> counts; std::map<DWORD,unsigned> processes;
    if(PssWalkMarkerCreate(nullptr,&walk)==ERROR_SUCCESS) {
        PSS_HANDLE_ENTRY entry{};
        while(PssWalkSnapshot(snapshot,PSS_WALK_HANDLES,walk,&entry,sizeof(entry))==ERROR_SUCCESS) {
            ++counts[entry.TypeName?std::wstring(entry.TypeName,entry.TypeNameLength/sizeof(wchar_t)):L"unknown"];
            if(entry.ObjectType==PSS_OBJECT_TYPE_PROCESS) ++processes[entry.TypeSpecificInformation.Process.ProcessId];
        }
        PssWalkMarkerFree(walk);
    }
    PssFreeSnapshot(GetCurrentProcess(),snapshot);
    std::cout<<"HANDLE_TYPES "<<phase;
    for(const auto &entry:counts) { std::cout<<" "; for(wchar_t ch:entry.first) if(ch) std::cout<<(ch<128?static_cast<char>(ch):'?'); std::cout<<"="<<entry.second; }
    for(const auto &entry:processes) std::cout<<" process["<<entry.first<<"]="<<entry.second;
    std::cout<<"\n";
}
static State state(obs_source_t *parent) {
    State result;
    obs_source_enum_active_sources(parent,[](obs_source_t*,obs_source_t *source,void *opaque) {
        auto scene=obs_scene_from_source(source); if(!scene) return;
        obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *data)->bool {
            auto child=obs_sceneitem_get_source(item);
            if(obs_source_get_output_flags(child)&OBS_SOURCE_AUDIO) { ++static_cast<State*>(data)->audio_sources; return true; }
            auto settings=obs_source_get_settings(child);
            Row row; row.hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd")));
            obs_data_release(settings); obs_sceneitem_get_pos(item,&row.position); obs_sceneitem_get_scale(item,&row.scale); obs_sceneitem_get_crop(item,&row.crop);
            row.width=obs_source_get_width(child); row.height=obs_source_get_height(child);
            static_cast<State*>(data)->rows.push_back(row); return true;
        },opaque);
    },&result); return result;
}
static void drain() { for(int i=0;i<3;++i) { obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true); obs_queue_task(OBS_TASK_GRAPHICS,[](void*){},nullptr,true); } }
static bool wait_for(const std::function<bool()> &predicate,unsigned timeout=5000) {
    auto start=GetTickCount64(); do { if(predicate()) return true; Sleep(50); } while(GetTickCount64()-start<timeout); return false;
}
static const Row *find(const State &s,HWND h) { for(auto &r:s.rows) if(r.hwnd==h) return &r; return nullptr; }
struct Capture { obs_source_t *source; size_t pixels=0; int x=-1,y=-1; uint8_t rgba[4]{}; const char *dump=nullptr; const int *match_rgb=nullptr; size_t matching_pixels=0;
    HWND child{}; RECT patch{}; const int *patch_rgb=nullptr; size_t patch_pixels=0,patch_foreign=0;
};
static obs_source_t *window_source(obs_source_t *parent,HWND hwnd) {
    struct Lookup { HWND hwnd; obs_source_t *source=nullptr; } lookup{hwnd};
    obs_source_enum_active_sources(parent,[](obs_source_t*,obs_source_t *source,void *data) {
        if(auto scene=obs_scene_from_source(source)) obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *opaque)->bool {
            auto &q=*static_cast<Lookup*>(opaque); auto src=obs_sceneitem_get_source(item); auto settings=obs_source_get_settings(src);
            const auto hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd"))); obs_data_release(settings);
            if(hwnd==q.hwnd && !q.source) q.source=obs_source_get_ref(src); return true;
        },data);
    },&lookup);
    return lookup.source;
}
static void capture(void *opaque) {
    auto &c=*static_cast<Capture*>(opaque); obs_enter_graphics();
    auto source=c.child?window_source(c.source,c.child):obs_source_get_ref(c.source);
    if(!source) { obs_leave_graphics(); return; }
    auto rt=gs_texrender_create(GS_RGBA,GS_ZS_NONE); auto w=obs_source_get_width(source),h=obs_source_get_height(source);
    if(gs_texrender_begin(rt,w,h)) {
        vec4 clear; vec4_zero(&clear); gs_clear(GS_CLEAR_COLOR,&clear,0,0); gs_ortho(0,float(w),0,float(h),-100,100);
        obs_source_video_render(source); gs_texrender_end(rt);
        auto stage=gs_stagesurface_create(w,h,GS_RGBA); gs_stage_texture(stage,gs_texrender_get_texture(rt));
        uint8_t *bytes=nullptr; uint32_t stride=0;
        if(gs_stagesurface_map(stage,&bytes,&stride)) {
            for(unsigned y=0;y<h;y+=4) for(unsigned x=0;x<w;x+=4) {
                const auto pixel=bytes+y*stride+x*4;
                if(pixel[3]) ++c.pixels;
                if(c.match_rgb && pixel[3]>250 && abs(int(pixel[0])-c.match_rgb[0])<8 &&
                   abs(int(pixel[1])-c.match_rgb[1])<8 && abs(int(pixel[2])-c.match_rgb[2])<8) ++c.matching_pixels;
            }
            if(c.x>=0 && c.y>=0 && unsigned(c.x)<w && unsigned(c.y)<h) for(int k=0;k<4;++k) c.rgba[k]=bytes[c.y*stride+c.x*4+k];
            if(c.patch_rgb) for(LONG y=c.patch.top;y<c.patch.bottom;++y) for(LONG x=c.patch.left;x<c.patch.right;++x) {
                if(x<0 || y<0 || unsigned(x)>=w || unsigned(y)>=h) continue;
                const auto pixel=bytes+y*stride+x*4; if(pixel[3]<250) continue; ++c.patch_pixels;
                if(abs(int(pixel[0])-c.patch_rgb[0])>8 || abs(int(pixel[1])-c.patch_rgb[1])>8 || abs(int(pixel[2])-c.patch_rgb[2])>8) ++c.patch_foreign;
            }
            if(c.dump) {
                std::ofstream file(c.dump,std::ios::binary);
                BITMAPFILEHEADER file_header{}; file_header.bfType=0x4D42; file_header.bfOffBits=sizeof(file_header)+sizeof(BITMAPINFOHEADER); file_header.bfSize=file_header.bfOffBits+w*h*4;
                BITMAPINFOHEADER header{}; header.biSize=sizeof(header); header.biWidth=w; header.biHeight=-int(h); header.biPlanes=1; header.biBitCount=32; header.biCompression=BI_RGB;
                file.write(reinterpret_cast<char*>(&file_header),sizeof(file_header)); file.write(reinterpret_cast<char*>(&header),sizeof(header));
                for(unsigned y=0;y<h;++y) for(unsigned x=0;x<w;++x) { auto p=bytes+y*stride+x*4; char bgra[]={char(p[2]),char(p[1]),char(p[0]),char(p[3])}; file.write(bgra,4); }
            }
            gs_stagesurface_unmap(stage);
        }
        gs_stagesurface_destroy(stage);
    }
    gs_texrender_destroy(rt); obs_source_release(source); obs_leave_graphics();
}
// Tests touch only fixture windows and restore the original mouse position.
static void cursor_regression(obs_source_t *source,HWND main,HWND auxiliary,RECT monitor,const std::string &evidence) {
    struct RestoreCursor {
        POINT point{}; bool valid=false,armed=false;
        RestoreCursor():valid(GetCursorPos(&point)!=FALSE) {}
        bool finish() {
            if(!valid || !armed) return true;
            armed=false;
            POINT actual{}; bool restored=false;
            for(unsigned attempt=0;attempt<amwc::test::cursor_attempts;++attempt) {
                SetCursorPos(point.x,point.y);
                if(GetCursorPos(&actual) && actual.x==point.x && actual.y==point.y) { restored=true; break; }
                Sleep(amwc::test::cursor_sample_ms);
            }
            if(!restored) std::cerr<<"CURSOR_RESTORE_FAILURE intended="<<point.x<<","<<point.y
                                  <<" actual="<<actual.x<<","<<actual.y<<"\n";
            return restored;
        }
        ~RestoreCursor() { finish(); }
    } restore;
    if(!restore.valid) fail("cannot save cursor position before test");
    struct RestoreTopmost {
        HWND main,auxiliary; bool main_top,aux_top;
        ~RestoreTopmost() { for(auto item:{std::pair<HWND,bool>{main,main_top},{auxiliary,aux_top}})
            SetWindowPos(item.first,item.second?HWND_TOPMOST:HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE); }
    } restore_topmost{main,auxiliary,(GetWindowLongPtrW(main,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0,(GetWindowLongPtrW(auxiliary,GWL_EXSTYLE)&WS_EX_TOPMOST)!=0};
    RECT client{};
    if(!GetClientRect(main,&client) || client.right<96 || client.bottom<96) fail("cursor fixture client geometry");
    POINT point{client.right-52,client.bottom-52};
    if(!ClientToScreen(main,&point)) fail("cursor fixture screen geometry");
    if(!SetWindowPos(main,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)) fail("raise main cursor fixture");
    auto report_cursor_context=[&] {
        auto name=[](HANDLE object) {
            wchar_t value[256]{}; DWORD needed=0;
            return object && GetUserObjectInformationW(object,UOI_NAME,value,sizeof(value),&needed)?std::wstring(value):L"unavailable";
        };
        auto desktop=OpenInputDesktop(0,FALSE,DESKTOP_READOBJECTS);
        const auto desktop_error=desktop?ERROR_SUCCESS:GetLastError();
        const auto station_name=name(GetProcessWindowStation());
        auto station=OpenWindowStationW(station_name.c_str(),FALSE,WINSTA_READATTRIBUTES|WINSTA_WRITEATTRIBUTES);
        const auto station_error=station?ERROR_SUCCESS:GetLastError();
        RECT clip{}; const auto clip_ok=GetClipCursor(&clip);
        std::wcerr<<L"CURSOR_CONTEXT station="<<station_name<<L" write_access="<<(station!=nullptr)<<L" error="<<station_error
                  <<L" thread_desktop="<<name(GetThreadDesktop(GetCurrentThreadId()))<<L" input_desktop="<<name(desktop)<<L" error="<<desktop_error<<L"\n";
        std::cerr<<"CURSOR_CLIP readable="<<clip_ok<<" rect="<<clip.left<<","<<clip.top<<","<<clip.right<<","<<clip.bottom<<"\n";
        if(desktop) CloseDesktop(desktop); if(station) CloseWindowStation(station);
    };
    CURSORINFO positioned{}; positioned.cbSize=sizeof(positioned); DWORD last_move_error=0,last_read_error=0;
    bool position_readable=false; HWND position_hit=nullptr;
    auto observe_cursor=[&] {
        SetLastError(ERROR_SUCCESS); positioned={}; positioned.cbSize=sizeof(positioned);
        position_readable=GetCursorInfo(&positioned)!=FALSE; last_read_error=position_readable?0:GetLastError();
        position_hit=position_readable?GetAncestor(WindowFromPoint(positioned.ptScreenPos),GA_ROOT):nullptr;
        return amwc::test::CursorObservation{position_readable,
            position_readable && positioned.ptScreenPos.x==point.x && positioned.ptScreenPos.y==point.y,
            position_hit==main,(positioned.flags&CURSOR_SHOWING)!=0};
    };
    restore.armed=true;
    const auto placement=amwc::test::place_cursor([&] {
        SetLastError(ERROR_SUCCESS); const bool moved=SetCursorPos(point.x,point.y)!=FALSE;
        last_move_error=moved?0:GetLastError();
        if(!moved) std::cerr<<"CURSOR_MOVE_RETRY error="<<last_move_error<<" intended="<<point.x<<","<<point.y<<"\n";
        return moved;
    },observe_cursor,[](unsigned ms){Sleep(ms);});
    std::cout<<"CURSOR_PLACEMENT ready="<<placement.ready<<" attempts="<<placement.attempts<<" failed_calls="<<placement.failed_calls
             <<" reads="<<placement.reads<<" move_error="<<last_move_error<<" read_error="<<last_read_error
             <<" intended="<<point.x<<","<<point.y<<" actual="<<positioned.ptScreenPos.x<<","<<positioned.ptScreenPos.y
             <<" actual_hit="<<position_hit<<" expected="<<main<<" flags="<<positioned.flags<<"\n";
    if(placement.failed_calls || !placement.ready) report_cursor_context();
    if(!placement.ready) fail("cursor placement did not settle at fixture (input setup, before pixel assertions)");
    auto sample=[&](HWND window,bool child,const char *dump=nullptr) {
        auto n=static_cast<unsigned>(GetWindowLongPtrW(window,GWLP_USERDATA));
        const int rgb[]={int(30+(n*67)%170),int(40+(n*97)%160),int(50+(n*43)%150)};
        RECT bounds=monitor; if(child && FAILED(image_bounds(window,&bounds))) fail("cursor child bounds");
        Capture pixels{source}; pixels.child=child?window:nullptr; pixels.patch_rgb=rgb; pixels.dump=dump;
        pixels.patch={point.x-bounds.left-4,point.y-bounds.top-4,point.x-bounds.left+36,point.y-bounds.top+36};
        obs_queue_task(OBS_TASK_GRAPHICS,capture,&pixels,true);
        return std::pair<size_t,size_t>{pixels.patch_pixels,pixels.patch_foreign};
    };
    auto report_cursor_failure=[&](const char *phase,HWND expected,bool child=false) {
        CURSORINFO actual{}; actual.cbSize=sizeof(actual); GetCursorInfo(&actual);
        const auto path=evidence+"/cursor-failure-"+phase+".bmp";
        const auto pixels=sample(expected,child,path.c_str());
        RECT bounds{}; image_bounds(expected,&bounds);
        std::cerr<<"CURSOR_PIXEL_FAILURE phase="<<phase<<" actual="<<actual.ptScreenPos.x<<","<<actual.ptScreenPos.y
                 <<" intended="<<point.x<<","<<point.y<<" flags="<<actual.flags<<" expected="<<expected
                 <<" actual_hit="<<GetAncestor(WindowFromPoint(actual.ptScreenPos),GA_ROOT)
                 <<" intended_hit="<<GetAncestor(WindowFromPoint(point),GA_ROOT)
                 <<" patch="<<pixels.first<<" foreign="<<pixels.second<<" compatibility="<<uses_compatibility(expected)
                 <<" bounds="<<bounds.left<<","<<bounds.top<<","<<bounds.right<<","<<bounds.bottom<<"\n";
    };
    if(!wait_for([&]{auto p=sample(main,false);return p.first==1600 && p.second==0;})) {
        report_cursor_failure("baseline",main); fail("cursor disabled baseline pixels");
    }
    // Saving removes the runtime selection token from source settings. A later
    // cursor-only update must keep the already verified main window identity.
    auto persisted=obs_save_source(source); obs_data_release(persisted);
    auto set_cursor=[&](bool enabled) { auto settings=obs_source_get_settings(source); obs_data_set_bool(settings,"capture_cursor",enabled); obs_source_update(source,settings); obs_data_release(settings); };
    set_cursor(true);
    CURSORINFO info{}; info.cbSize=sizeof(info);
    if(!wait_for([&]{return GetCursorInfo(&info) && (info.flags&CURSOR_SHOWING) && info.ptScreenPos.x==point.x && info.ptScreenPos.y==point.y && GetAncestor(WindowFromPoint(info.ptScreenPos),GA_ROOT)==main;},2000)) {
        std::cerr<<"CURSOR flags="<<info.flags<<" position="<<info.ptScreenPos.x<<","<<info.ptScreenPos.y<<" intended="<<point.x<<","<<point.y
                 <<" main="<<main<<" hit="<<GetAncestor(WindowFromPoint(point),GA_ROOT)<<" error="<<GetLastError()<<"\n";
        wchar_t window_class[128]{};const auto hit=GetAncestor(WindowFromPoint(point),GA_ROOT);GetClassNameW(hit,window_class,128);DWORD pid=0;GetWindowThreadProcessId(hit,&pid);
        std::wcerr<<L"CURSOR_HIT class="<<window_class<<L" pid="<<pid<<L"\n";
        fail("fixture cursor hit-test");
    }
    if(!wait_for([&]{auto p=sample(main,false);return p.first==1600 && p.second>=8;})) {
        report_cursor_failure("enabled-main",main);
        fail("enabled cursor absent from actual main pixels");
    }
    sample(main,false,(evidence+"/cursor-main.bmp").c_str());
    std::cout<<"PASS cursor toggle after save retains bound main; enabled cursor in rendered pixels\n";
    if(!SetWindowPos(auxiliary,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE)) fail("raise cursor fixture");
    if(!wait_for([&]{auto p=sample(auxiliary,false);return p.first==1600 && p.second>=8;})) {
        report_cursor_failure("auxiliary",auxiliary); fail("cursor did not follow overlapping auxiliary");
    }
    if(!wait_for([&]{auto p=sample(main,true);return p.first==1600 && p.second==0;})) {
        report_cursor_failure("covered-main",main,true); fail("cursor duplicated in covered main capture");
    }
    sample(auxiliary,false,(evidence+"/cursor-auxiliary.bmp").c_str());
    std::cout<<"PASS cursor follows upper window; covered main capture has no cursor\n";
    set_cursor(false);
    if(!wait_for([&]{auto p=sample(auxiliary,false);return p.first==1600 && p.second==0;})) {
        report_cursor_failure("disabled",auxiliary); fail("disabled cursor remains in output");
    }
    std::cout<<"PASS disabling cursor removes it from actual output pixels\n";
    if(!restore.finish()) fail("restore original cursor position");
}
// Sample actual child pixels on OBS's graphics thread while its HWND keeps
// changing. Waiting for geometry to settle would miss the reported regression.
struct MotionSample {
    obs_source_t *parent; HWND hwnd; bool visible=false;
    uint32_t width=0,height=0; vec2 position{}; bool native=false;
    size_t child_pixels=0,composed_pixels=0; bool item_visible=false,compatible=false,backend_active=false;
    uint32_t backend_width=0,backend_height=0; RECT bounds{}; std::string status;
};
static void motion_sample(void *opaque) {
    auto &sample=*static_cast<MotionSample*>(opaque);
    obs_enter_graphics();
    if(sample.native) {
        sample.width=obs_source_get_width(sample.parent); sample.height=obs_source_get_height(sample.parent);
        Capture pixels{sample.parent}; capture(&pixels); sample.visible=pixels.pixels>100;
        obs_leave_graphics(); return;
    }
    Capture parent_image{sample.parent}; capture(&parent_image);
    obs_source_t *child=nullptr;
    struct Lookup { MotionSample *sample; obs_source_t **child; } lookup{&sample,&child};
    obs_source_enum_active_sources(sample.parent,[](obs_source_t*,obs_source_t *source,void *data) {
        auto scene=obs_scene_from_source(source); if(!scene) return;
        obs_scene_enum_items(scene,[](obs_scene_t*,obs_sceneitem_t *item,void *data)->bool {
            auto &q=*static_cast<Lookup*>(data); auto src=obs_sceneitem_get_source(item);
            auto settings=obs_source_get_settings(src);
            auto hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd")));
            obs_data_release(settings);
            if(hwnd==q.sample->hwnd && !*q.child) {
                *q.child=obs_source_get_ref(src); obs_sceneitem_get_pos(item,&q.sample->position);
                q.sample->item_visible=obs_sceneitem_visible(item);
            }
            return true;
        },data);
    },&lookup);
    if(!child) { obs_leave_graphics(); return; }
    sample.width=obs_source_get_width(child); sample.height=obs_source_get_height(child);
    calldata_t status{}; proc_handler_call(obs_source_get_proc_handler(child),"get_capture_status",&status);
    sample.compatible=calldata_bool(&status,"compatibility"); sample.backend_active=calldata_bool(&status,"backend_active");
    sample.backend_width=static_cast<uint32_t>(calldata_int(&status,"backend_width"));
    sample.backend_height=static_cast<uint32_t>(calldata_int(&status,"backend_height"));
    sample.status=calldata_string(&status,"status"); calldata_free(&status);
    DwmGetWindowAttribute(sample.hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&sample.bounds,sizeof(sample.bounds));
    Capture image{child};
    if(sample.width && sample.height) capture(&image);
    const auto n=static_cast<unsigned>(GetWindowLongPtrW(sample.hwnd,GWLP_USERDATA));
    const int rgb[]={int(30+(n*67)%170),int(40+(n*97)%160),int(50+(n*43)%150)};
    Capture composed{sample.parent}; composed.match_rgb=rgb; capture(&composed);
    sample.child_pixels=image.pixels; sample.composed_pixels=composed.matching_pixels;
    sample.visible=image.pixels>100 && composed.matching_pixels>100;
    obs_source_release(child); obs_leave_graphics();
}
static void motion_regression(obs_source_t *source,HWND window,RECT display,const char *name,bool native=false,bool continuous=false) {
    RECT saved{}; GetWindowRect(window,&saved);
    bool failed=false;
    for(unsigned mode=0;mode<3;++mode) {
        const int base_x=display.left+180, base_y=display.top+140;
        SetWindowPos(window,HWND_TOP,base_x,base_y,620,420,SWP_NOACTIVATE);
        if(!wait_for([&]{MotionSample sample{source,window}; sample.native=native;obs_queue_task(OBS_TASK_GRAPHICS,motion_sample,&sample,true);return sample.visible;})) fail("motion warmup");
        Sleep(250);
        unsigned empty=0,consecutive=0,longest=0;
        std::set<std::pair<uint32_t,uint32_t>> sizes;
        std::set<std::pair<int,int>> positions;
        auto move_window=[&](int step) {
            const int half=continuous?100:20;
            const int phase=step%(half*2);
            const int delta=(phase<half?phase:half*2-phase)*(continuous?2:6);
            int x=base_x,y=base_y,w=620,h=420;
            if(mode==0) { x+=delta; y+=delta/2; }
            else { w+=delta; h+=delta/2; if(mode==2) { x-=delta; y-=delta/2; } }
            SetWindowPos(window,HWND_TOP,x,y,w,h,SWP_NOACTIVATE);
        };
        std::atomic<bool> stop=false;
        std::thread mover;
        if(continuous) mover=std::thread([&] {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            for(int step=0;!stop.load();++step) { move_window(step); Sleep(8); }
        });
        for(int step=0;step<90;++step) {
            if(!continuous) move_window(step);
            MotionSample sample{source,window}; sample.native=native; obs_queue_task(OBS_TASK_GRAPHICS,motion_sample,&sample,true);
            if(!sample.visible) {
                ++empty; longest=std::max(longest,++consecutive);
                std::cout<<"MOTION_EMPTY "<<name<<" mode="<<mode<<" step="<<step<<" hwnd="<<window
                         <<" prepared="<<sample.width<<"x"<<sample.height<<" backend="<<sample.backend_width<<"x"<<sample.backend_height
                         <<" desktop="<<sample.bounds.left<<","<<sample.bounds.top<<","<<sample.bounds.right-sample.bounds.left<<","<<sample.bounds.bottom-sample.bounds.top
                         <<" child_pixels="<<sample.child_pixels<<" composed_pixels="<<sample.composed_pixels<<" item_visible="<<sample.item_visible
                         <<" compatible="<<sample.compatible<<" active="<<sample.backend_active<<" status="<<sample.status<<"\n";
            }
            else { consecutive=0; sizes.emplace(sample.width,sample.height); positions.emplace(int(sample.position.x),int(sample.position.y)); }
            Sleep(8);
        }
        stop=true; if(mover.joinable()) mover.join();
        const char *label=mode==0?"move":mode==1?"resize-bottom-right":"resize-top-left";
        std::cout<<"MOTION "<<name<<" "<<label<<" samples=90 empty="<<empty<<" longestEmpty="<<longest
                 <<" distinctSizes="<<sizes.size()<<" distinctPositions="<<positions.size()<<"\n";
        if(empty || (mode==0?(!native && positions.size()<8):sizes.size()<8)) failed=true;
    }
    SetWindowPos(window,nullptr,saved.left,saved.top,saved.right-saved.left,saved.bottom-saved.top,SWP_NOZORDER|SWP_NOACTIVATE);
    if(!wait_for([&]{MotionSample sample{source,window}; sample.native=native;obs_queue_task(OBS_TASK_GRAPHICS,motion_sample,&sample,true);return sample.visible;})) fail("motion restore");
    if(failed) fail("moving/resizing window disappeared or stopped updating during motion");
    std::cout<<"PASS continuous motion pixels and live geometry: "<<name<<"\n";
}
int main(int argc,char **argv) {
    std::cout<<std::unitbuf;
    if(argc<6 || argc>10) { std::cerr<<"Usage: video-integration <OBS root> <plugin DLL|native-wgc> <fixture PID> <active cycles> <evidence directory> [replacement fixture PID] [--compatibility|--expect-compatibility] [--cursor-gate]\n"; return 2; }
    bool force_compatibility=false,cursor_gate=false; DWORD replacement_pid=0;
    for(int n=6;n<argc;++n) {
        if(std::string(argv[n])=="--compatibility") { force_compatibility=true; expect_compatibility=true; }
        else if(std::string(argv[n])=="--expect-compatibility") expect_compatibility=true;
        else if(std::string(argv[n])=="--cursor-gate") cursor_gate=true;
        else replacement_pid=static_cast<DWORD>(std::stoul(argv[n]));
    }
    const auto evidence_path=std::filesystem::absolute(argv[5]);
    std::filesystem::create_directories(evidence_path);
    const std::string evidence=evidence_path.u8string();
    const bool native=std::string(argv[2])=="native-wgc";
    const auto plugin_path=native?std::string{}:std::filesystem::absolute(argv[2]).u8string();
    const std::string failure_image=evidence+"/overlap-failure.bmp", auxiliary_image=evidence+"/occlusion-auxiliary-top.bmp", main_image=evidence+"/occlusion-main-top.bmp";
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const std::string root=std::filesystem::absolute(argv[1]).u8string(); SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    struct Selection { DWORD pid; HWND root{}; HWND auxiliary{}; LONG area=0; } choice{static_cast<DWORD>(std::stoul(argv[3]))};
    EnumWindows([](HWND h,LPARAM opaque)->BOOL {
        auto &s=*reinterpret_cast<Selection*>(opaque); DWORD pid=0; GetWindowThreadProcessId(h,&pid);
        if(pid!=s.pid || !IsWindowVisible(h)) return TRUE;
        RECT r{}; GetWindowRect(h,&r); LONG area=(r.right-r.left)*(r.bottom-r.top);
        if(!GetWindow(h,GW_OWNER)) { if(area>s.area) { s.auxiliary=s.root; s.root=h; s.area=area; } else s.auxiliary=h; }
        return TRUE;
    },reinterpret_cast<LPARAM>(&choice));
    if(!choice.root || !choice.auxiliary) return 3;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,choice.pid); FILETIME ct{},e{},k{},u{};
    if(!process || !GetProcessTimes(process,&ct,&e,&k,&u)) return 4; CloseHandle(process);
    uint64_t created=(uint64_t(ct.dwHighDateTime)<<32)|ct.dwLowDateTime;
    MONITORINFOEXW monitor{}; monitor.cbSize=sizeof(monitor); GetMonitorInfoW(MonitorFromWindow(choice.root,MONITOR_DEFAULTTONULL),&monitor);
    DISPLAY_DEVICEW display{}; display.cb=sizeof(display); if(!EnumDisplayDevicesW(monitor.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME)) return 4;
    char device[1024]; WideCharToMultiByte(CP_UTF8,0,display.DeviceID,-1,device,1024,nullptr,nullptr);
    if(!obs_startup("en-US",nullptr,nullptr)) return 5;
    // The fixed OBS Windows layout resolves ../../data/libobs from bin/64bit.
    obs_video_info vi{}; vi.graphics_module="libobs-d3d11"; vi.fps_num=30; vi.fps_den=1;
    vi.base_width=1920; vi.base_height=1080; vi.output_width=1920; vi.output_height=1080;
    vi.output_format=VIDEO_FORMAT_RGBA; vi.colorspace=VIDEO_CS_709; vi.range=VIDEO_RANGE_FULL; vi.scale_type=OBS_SCALE_BILINEAR;
    if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 6; }
    obs_source_t *source=nullptr; obs_data_t *settings=obs_data_create(); int exit_code=0; bool resource_failure=false;
    try {
        if(native) {
            amwc::test::load_builtin(root, "win-capture");
            wchar_t old_title[1024]{}; GetWindowTextW(choice.root,old_title,1024);
            const auto title="AMWC Native Motion "+std::to_string(choice.pid);
            SetWindowTextA(choice.root,title.c_str());
            auto properties=obs_get_source_properties("window_capture");
            auto list=obs_properties_get(properties,"window"); std::string selected;
            for(size_t i=0;i<obs_property_list_item_count(list);++i) {
                if(std::string(obs_property_list_item_name(list,i)).find(title)!=std::string::npos) selected=obs_property_list_item_string(list,i);
            }
            obs_properties_destroy(properties);
            if(selected.empty()) fail("unique native window property");
            obs_data_set_string(settings,"window",selected.c_str()); obs_data_set_int(settings,"method",2);
            obs_data_set_int(settings,"priority",0); obs_data_set_bool(settings,"client_area",false);
            obs_data_set_bool(settings,"cursor",false); obs_data_set_bool(settings,"force_sdr",true); obs_data_set_bool(settings,"capture_audio",false);
            source=obs_source_create_private("window_capture","native WGC control",settings); if(!source) fail("native window source create");
            obs_set_output_source(0,source);
            motion_regression(source,choice.root,monitor.rcMonitor,"native-WGC",true);
            motion_regression(source,choice.root,monitor.rcMonitor,"native-WGC-fast",true,true);
            SetWindowPos(choice.root,HWND_TOP,0,0,317,213,SWP_NOMOVE|SWP_NOACTIVATE); Sleep(4000);
            RECT bounds{}; DwmGetWindowAttribute(choice.root,DWMWA_EXTENDED_FRAME_BOUNDS,&bounds,sizeof(bounds));
            MotionSample small_sample{source,choice.root}; small_sample.native=true; obs_queue_task(OBS_TASK_GRAPHICS,motion_sample,&small_sample,true);
            std::cout<<"NATIVE_SMALL window="<<bounds.right-bounds.left<<"x"<<bounds.bottom-bounds.top<<" image="<<small_sample.width<<"x"<<small_sample.height<<" visible="<<small_sample.visible<<"\n";
            SetWindowTextW(choice.root,old_title);
            if(!small_sample.visible) fail("native small resize invisible");
        } else {
        obs_module_t *module=nullptr;
        if(obs_open_module(&module,plugin_path.c_str(),evidence.c_str())!=MODULE_SUCCESS || !obs_init_module(module)) fail("plugin load");
        std::string token=std::to_string(reinterpret_cast<uintptr_t>(choice.root))+":"+std::to_string(choice.pid)+":"+std::to_string(created);
        obs_data_set_string(settings,"target_runtime",token.c_str()); // new-source defaults deliberately omit monitor
        obs_data_set_int(settings,"capture_method",force_compatibility?1:0);
        obs_data_set_bool(settings,"audio_enabled",false); obs_data_set_int(settings,"audio_scope",0);
        source=obs_source_create_private("application_multiwindow_capture","integration",settings); if(!source) fail("source create");
        geometry_source=source;
        obs_set_output_source(0,source);
        if(!wait_for([&]{auto s=state(source); unsigned ready=0;for(auto &r:s.rows) if(r.width && r.height) ++ready;return ready>=4;})) fail("new source without an explicit monitor must capture its main display");
        auto has_picture=[&] { Capture pixels{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&pixels,true); return pixels.pixels>100; };
        if(!wait_for(has_picture)) fail("default monitor nontransparent pixels");
        std::cout<<"PASS new-source default monitor produces actual pixels\n";
        auto notice_matches=[&](const char *text,bool warning) {
            auto properties=obs_source_properties(source);
            auto notice=obs_properties_get(properties,"window_notice");
            const bool matches=notice && std::string(obs_property_long_description(notice)).find(text)!=std::string::npos &&
                obs_property_text_info_type(notice)==(warning?OBS_TEXT_INFO_WARNING:OBS_TEXT_INFO_NORMAL);
            obs_properties_destroy(properties); return matches;
        };
        if(!wait_for([&]{return notice_matches("窗口跟踪正常",false);})) fail("initial window notice");
        // A missing explicit display must never fall back to another screen or
        // leave the previous composition visible. Clearing it restores Auto.
        obs_data_set_string(settings,"monitor","AMWC-absent-display-negative-control"); obs_source_update(source,settings);
        if(!wait_for([&]{Capture pixels{source};obs_queue_task(OBS_TASK_GRAPHICS,capture,&pixels,true);return pixels.pixels==0;})) fail("missing explicit monitor did not clear output");
        if(!wait_for([&]{return notice_matches("指定显示器未连接或不可用",true);})) fail("missing display notice");
        auto missing_properties=obs_source_properties(source);
        auto monitor_options=obs_properties_get(missing_properties,"monitor"); bool missing_preserved=false;
        for(size_t i=0;i<obs_property_list_item_count(monitor_options);++i)
            if(std::string(obs_property_list_item_string(monitor_options,i))=="AMWC-absent-display-negative-control")
                missing_preserved=obs_property_list_item_disabled(monitor_options,i);
        obs_properties_destroy(missing_properties);
        if(!missing_preserved) fail("missing explicit display absent from properties: OBS would select Auto");
        std::cout<<"PASS missing explicit monitor remains transparent, warns and preserves unavailable selection\n";
        obs_data_set_string(settings,"monitor",""); obs_source_update(source,settings);
        if(!wait_for(has_picture)) fail("returning to automatic display did not restore pixels");
        std::cout<<"PASS returning to automatic monitor restores pixels\n";
        struct OtherMonitor { HMONITOR initial,other{}; } automatic_monitors{MonitorFromWindow(choice.root,MONITOR_DEFAULTTONULL)};
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM data)->BOOL {
            auto &m=*reinterpret_cast<OtherMonitor*>(data); if(h!=m.initial) m.other=h; return TRUE;
        },reinterpret_cast<LPARAM>(&automatic_monitors));
        if(automatic_monitors.other) {
            RECT original{}; GetWindowRect(choice.root,&original);
            MONITORINFOEXW bounds{}; bounds.cbSize=sizeof(bounds);
            if(!GetMonitorInfoW(automatic_monitors.other,&bounds)) fail("automatic monitor destination bounds");
            DISPLAY_DEVICEW other_display{}; other_display.cb=sizeof(other_display);
            if(!EnumDisplayDevicesW(bounds.szDevice,0,&other_display,EDD_GET_DEVICE_INTERFACE_NAME)) fail("empty monitor device identity");
            char other_device[1024]{};
            if(!WideCharToMultiByte(CP_UTF8,0,other_display.DeviceID,-1,other_device,1024,nullptr,nullptr)) fail("empty monitor device key");
            obs_data_set_string(settings,"monitor",other_device); obs_source_update(source,settings);
            if(!wait_for([&]{return notice_matches("个可见窗口位于其他显示器",true) && !has_picture();}))
                fail("valid display without application windows must warn and remain transparent");
            std::cout<<"PASS empty selected display warns about application windows on other displays\n";
            obs_data_set_string(settings,"monitor",""); obs_source_update(source,settings);
            if(!wait_for([&]{return notice_matches("窗口跟踪正常",false) && has_picture();})) fail("empty-display warning did not clear on recovery");
            std::cout<<"PASS recovered display clears the warning and restores pixels\n";
            if(!SetWindowPos(choice.root,nullptr,bounds.rcMonitor.left+80,bounds.rcMonitor.top+80,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)) fail("move automatic monitor fixture");
            auto main_on_other=[&] {
                auto current=state(source); auto main=find(current,choice.root); RECT image{};
                if(!main || !main->width || FAILED(image_bounds(choice.root,&image))) return false;
                return std::abs(main->position.x-float(image.left-bounds.rcMonitor.left))<=1 &&
                       std::abs(main->position.y-float(image.top-bounds.rcMonitor.top))<=1 && has_picture();
            };
            if(!wait_for(main_on_other)) fail("automatic monitor did not follow main window with physical-pixel origin");
            std::cout<<"PASS automatic display follows main window across monitors with correct origin\n";
            obs_data_set_string(settings,"monitor",device); obs_source_update(source,settings);
            if(!wait_for([&]{return !find(state(source),choice.root);})) fail("explicit display followed main onto another monitor");
            std::cout<<"PASS explicit display stays fixed when main window crosses monitors\n";
            obs_data_set_string(settings,"monitor",""); obs_source_update(source,settings);
            if(!wait_for(main_on_other)) fail("automatic display did not restore after fixed display");
            if(!SetWindowPos(choice.root,nullptr,original.left,original.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE)) fail("restore automatic monitor fixture");
            if(!wait_for([&]{return MonitorFromWindow(choice.root,MONITOR_DEFAULTTONULL)==automatic_monitors.initial && state(source).rows.size()>=4 && has_picture();})) fail("automatic monitor did not restore initial windows");
        } else std::cout<<"SKIP automatic cross-monitor test: second display unavailable\n";
        obs_data_set_string(settings,"monitor",device); obs_source_update(source,settings);
        if(!wait_for(has_picture)) fail("explicit monitor did not restore pixels");
        std::cout<<"PASS explicit display selection produces pixels\n";
        // Scene children are created incrementally after a display change.
        // Hide the fixture's actual windows, including those awaiting capture.
        struct FixtureWindows { DWORD pid; std::vector<HWND> visible; } fixture_windows{choice.pid};
        EnumWindows([](HWND h,LPARAM opaque)->BOOL {
            auto &fixture=*reinterpret_cast<FixtureWindows*>(opaque); DWORD pid=0; GetWindowThreadProcessId(h,&pid);
            if(pid==fixture.pid && IsWindowVisible(h)) fixture.visible.push_back(h);
            return TRUE;
        },reinterpret_cast<LPARAM>(&fixture_windows));
        if(fixture_windows.visible.size()<4) fail("hidden-window fixture setup");
        std::cout<<"HIDE_CONTROL fixture_windows="<<fixture_windows.visible.size()<<" scene_items="<<state(source).rows.size()<<"\n";
        for(auto window:fixture_windows.visible) ShowWindow(window,SW_HIDE);
        if(std::any_of(fixture_windows.visible.begin(),fixture_windows.visible.end(),[](HWND h){return IsWindowVisible(h)!=FALSE;}))
            fail("fixture windows not actually hidden");
        if(!wait_for([&]{return notice_matches("当前没有可见窗口（隐藏、最小化或被系统隐藏）",true) && !has_picture();})) {
            auto properties=obs_source_properties(source);
            std::cerr<<"HIDE_NOTICE "<<obs_property_long_description(obs_properties_get(properties,"window_notice"))<<"\n";
            obs_properties_destroy(properties);
            fail("hidden-window warning must distinguish visibility from display exclusion");
        }
        for(auto window:fixture_windows.visible) ShowWindow(window,SW_SHOWNOACTIVATE);
        if(!wait_for([&]{return notice_matches("窗口跟踪正常",false) && state(source).rows.size()>=fixture_windows.visible.size() && has_picture();}))
            fail("hidden-window warning did not clear after restore");
        std::cout<<"PASS all-hidden warning and restored normal status with actual pixels\n";
        obs_audio_info ai{};
        if(obs_get_audio_info(&ai) || state(source).audio_sources) fail("video harness unexpectedly initialized audio capture");
        std::cout<<"VIDEO-ONLY: audio engine uninitialized; capture sources=0\n";
        if(expect_compatibility) {
            auto child=window_source(source,choice.root); calldata_t status{};
            if(!child) fail("compatibility child missing");
            struct StatusQuery { obs_source_t *source; calldata_t *data; } query{child,&status};
            obs_queue_task(OBS_TASK_GRAPHICS,[](void *p) { auto q=static_cast<StatusQuery*>(p); proc_handler_call(obs_source_get_proc_handler(q->source),"get_capture_status",q->data); },&query,true);
            const bool compatible=calldata_bool(&status,"compatibility");
            calldata_free(&status); obs_source_release(child);
            if(!compatible) fail("expected compatibility backend was not selected");
            std::cout<<"PASS compatibility selected for ordinary main window; forced="<<force_compatibility<<"\n";
        }

        motion_regression(source,choice.auxiliary,monitor.rcMonitor,"auxiliary");
        motion_regression(source,choice.root,monitor.rcMonitor,"main");
        motion_regression(source,choice.auxiliary,monitor.rcMonitor,"auxiliary-fast",false,true);
        motion_regression(source,choice.root,monitor.rcMonitor,"main-fast",false,true);
        auto initial=state(source); std::cout<<"PASS initial windows="<<initial.rows.size()<<"\n";
        Capture image{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&image,true);
        if(image.pixels<100) fail("nontransparent video"); std::cout<<"PASS output sampled pixels="<<image.pixels<<"\n";
        auto aux=find(initial,choice.auxiliary); if(!aux) fail("auxiliary tracked"); auto original=*aux;
        RECT old{}; GetWindowRect(choice.root,&old);
        SetWindowPos(choice.root,nullptr,old.left+40,old.top+30,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        Sleep(200); auto moved=state(source); auto same=find(moved,choice.auxiliary);
        if(!same || same->position.x!=original.position.x || same->position.y!=original.position.y) fail("main movement shifted auxiliary");
        std::cout<<"PASS monitor origin independent of main window\n";
        PostMessageW(choice.root,WM_COMMAND,102,0);
        if(!wait_for([&]{return state(source).rows.size()>initial.rows.size();})) fail("new tool window discovery");
        std::cout<<"PASS new window discovery\n";
        ShowWindow(choice.root,SW_MINIMIZE);
        if(!wait_for([&]{auto s=state(source);return !find(s,choice.root) && find(s,choice.auxiliary);})) fail("minimized root independent geometry");
        ShowWindow(choice.root,SW_RESTORE);
        if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.root);return r && r->width;})) fail("root restore");
        std::cout<<"PASS minimize and restore\n";
        // Clip to the selected monitor without resizing the captured window.
        RECT aux_bounds{}; GetWindowRect(choice.auxiliary,&aux_bounds);
        SetWindowPos(choice.auxiliary,nullptr,monitor.rcMonitor.left-60,monitor.rcMonitor.top+160,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.auxiliary);return r && r->position.x==0 && r->width;})) fail("monitor left crop");
        std::cout<<"PASS monitor edge crop without scaling\n";
        HMONITOR other=nullptr; auto selected_monitor=MonitorFromWindow(choice.root,MONITOR_DEFAULTTONULL);
        struct Monitors { HMONITOR selected,other; } monitor_ids{selected_monitor,nullptr};
        EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM p)->BOOL {auto &m=*reinterpret_cast<Monitors*>(p);if(h!=m.selected)m.other=h;return TRUE;},reinterpret_cast<LPARAM>(&monitor_ids));
        other=monitor_ids.other;
        if(other) {
            MONITORINFO info{}; info.cbSize=sizeof(info); GetMonitorInfoW(other,&info);
            SetWindowPos(choice.auxiliary,nullptr,info.rcMonitor.left+100,info.rcMonitor.top+100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
            if(!wait_for([&]{auto s=state(source);return !find(s,choice.auxiliary);})) fail("other monitor exclusion");
            SetWindowPos(choice.auxiliary,nullptr,aux_bounds.left,aux_bounds.top,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
            if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.auxiliary);return r && r->width;})) fail("monitor return");
            std::cout<<"PASS cross-monitor exclusion and return\n";
        }
        // Only the developer fixture is moved/resized; product code never moves windows.
        PostMessageW(choice.root,WM_COMMAND,108,0);
        Sleep(150);
        if(!find(state(source),choice.root)) fail("title change lost identity");
        std::cout<<"PASS title change preserves exact HWND\n";
        for(int step=1;step<=5;++step) {
            SetWindowPos(choice.auxiliary,HWND_TOP,0,0,300+step*17,200+step*13,SWP_NOMOVE|SWP_NOACTIVATE);
            if(!wait_for([&]{
                RECT expected{}; if(FAILED(image_bounds(choice.auxiliary,&expected))) return false;
                auto s=state(source);auto r=find(s,choice.auxiliary);
                return r && r->width==uint32_t(expected.right-expected.left) && r->height==uint32_t(expected.bottom-expected.top) && r->scale.x==1 && r->scale.y==1;
            })) { RECT r{}; image_bounds(choice.auxiliary,&r); auto snapshot=state(source); auto row=find(snapshot,choice.auxiliary); std::cerr<<"Resize step="<<step<<" expected="<<r.right-r.left<<"x"<<r.bottom-r.top<<" actual="<<(row?row->width:0)<<"x"<<(row?row->height:0)<<" scale="<<(row?row->scale.x:0)<<","<<(row?row->scale.y:0)<<"\n"; if(auto child=window_source(source,choice.auxiliary)) {
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *data) {
                    calldata_t state{}; proc_handler_call(obs_source_get_proc_handler(static_cast<obs_source_t*>(data)),"get_capture_status",&state);
                    std::cerr<<"Backend active="<<calldata_bool(&state,"backend_active")<<" size="<<calldata_int(&state,"backend_width")<<"x"<<calldata_int(&state,"backend_height")<<" compatibility="<<calldata_bool(&state,"compatibility")<<" status="<<calldata_string(&state,"status")<<"\n"; calldata_free(&state);
                },child,true); obs_source_release(child);
            } fail("resize physical pixel dimensions"); }
        }
        std::cout<<"PASS five live resize steps retain 1:1 dimensions\n";
        SetWindowPos(choice.auxiliary,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        if(!wait_for([&]{
            auto s=state(source); std::vector<HWND> desktop;
            for(auto h=GetTopWindow(nullptr);h;h=GetWindow(h,GW_HWNDNEXT)) if(find(s,h)) desktop.push_back(h);
            if(desktop.size()!=s.rows.size()) return false;
            for(size_t i=0;i<s.rows.size();++i) if(s.rows[i].hwnd!=desktop[desktop.size()-1-i]) return false;
            return true;
        })) fail("relative desktop Z order");
        std::cout<<"PASS scene order matches desktop relative Z order\n";
        ShowWindow(choice.auxiliary,SW_HIDE);
        if(!wait_for([&]{return !find(state(source),choice.auxiliary);})) fail("hidden auxiliary retained");
        ShowWindow(choice.auxiliary,SW_SHOWNA);
        if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.auxiliary);return r && r->width;})) fail("shown auxiliary not restored");
        std::cout<<"PASS auxiliary hide and show\n";
        // Pixel-level occlusion proof using real same-title captured windows.
        for(auto &row:state(source).rows) if(row.hwnd!=choice.root && row.hwnd!=choice.auxiliary) ShowWindow(row.hwnd,SW_HIDE);
        RECT client{}; GetClientRect(choice.root,&client); POINT sample{client.right-24,client.bottom-24}; ClientToScreen(choice.root,&sample);
        SetWindowPos(choice.auxiliary,HWND_TOP,0,0,400,280,SWP_NOMOVE|SWP_NOACTIVATE);
        GetClientRect(choice.auxiliary,&client); POINT marker{client.right-24,client.bottom-24}; ClientToScreen(choice.auxiliary,&marker);
        RECT bounds{}; GetWindowRect(choice.auxiliary,&bounds);
        SetWindowPos(choice.auxiliary,HWND_TOP,bounds.left+sample.x-marker.x,bounds.top+sample.y-marker.y,0,0,SWP_NOSIZE|SWP_NOACTIVATE);
        Capture last_pixel{source}; int expected_rgb[3]{};
        auto matches=[&](HWND expected)->bool {
            auto n=static_cast<unsigned>(GetWindowLongPtrW(expected,GWLP_USERDATA));
            int rgb[]={int(30+(n*67)%170),int(40+(n*97)%160),int(50+(n*43)%150)};
            Capture pixel{source}; pixel.x=sample.x-monitor.rcMonitor.left; pixel.y=sample.y-monitor.rcMonitor.top;
            obs_queue_task(OBS_TASK_GRAPHICS,capture,&pixel,true);
            last_pixel=pixel; for(int i=0;i<3;++i) expected_rgb[i]=rgb[i];
            return pixel.rgba[3]>250 && abs(int(pixel.rgba[0])-rgb[0])<8 && abs(int(pixel.rgba[1])-rgb[1])<8 && abs(int(pixel.rgba[2])-rgb[2])<8;
        };
        if(!wait_for([&]{return matches(choice.auxiliary);},6000)) { std::cerr<<"PIXEL at "<<last_pixel.x<<","<<last_pixel.y<<" actual "<<int(last_pixel.rgba[0])<<","<<int(last_pixel.rgba[1])<<","<<int(last_pixel.rgba[2])<<","<<int(last_pixel.rgba[3])<<" expected "<<expected_rgb[0]<<","<<expected_rgb[1]<<","<<expected_rgb[2]<<"\n"; Capture dump{source}; dump.dump=failure_image.c_str(); obs_queue_task(OBS_TASK_GRAPHICS,capture,&dump,true);
        for(auto h:{choice.root,choice.auxiliary}) { RECT c{},b{}; GetClientRect(h,&c); POINT o{}; ClientToScreen(h,&o); DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&b,sizeof(b)); std::cerr<<"GEOMETRY client="<<o.x<<","<<o.y<<","<<c.right<<","<<c.bottom<<" frame="<<b.left<<","<<b.top<<","<<b.right-b.left<<","<<b.bottom-b.top<<"\n"; }
        for(const auto &row:state(source).rows) {
            std::cerr<<"OCCLUSION_ROW hwnd="<<row.hwnd<<" visible="<<IsWindowVisible(row.hwnd)
                     <<" size="<<row.width<<"x"<<row.height<<" pos="<<row.position.x<<","<<row.position.y<<"\n";
            if(auto child=window_source(source,row.hwnd)) {
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *data) {
                    calldata_t cd{}; proc_handler_call(obs_source_get_proc_handler(static_cast<obs_source_t*>(data)),"get_capture_status",&cd);
                    std::cerr<<"OCCLUSION_BACKEND age="<<calldata_int(&cd,"geometry_age_ms")<<" enabled="<<calldata_bool(&cd,"drawing_enabled")
                             <<" invalidated="<<calldata_bool(&cd,"invalidated")<<" active="<<calldata_bool(&cd,"backend_active")
                             <<" size="<<calldata_int(&cd,"backend_width")<<"x"<<calldata_int(&cd,"backend_height")
                             <<" compatibility="<<calldata_bool(&cd,"compatibility")<<" reason="<<calldata_string(&cd,"status")<<"\n";
                    calldata_free(&cd);
                },child,true); obs_source_release(child);
            }
        }
        const auto raw_image=evidence+"/occlusion-raw-auxiliary.bmp";
        Capture raw{source}; raw.child=choice.auxiliary; raw.dump=raw_image.c_str(); obs_queue_task(OBS_TASK_GRAPHICS,capture,&raw,true);
        fail("upper window did not occlude lower pixels"); }
        Capture proof{source}; proof.dump=auxiliary_image.c_str(); obs_queue_task(OBS_TASK_GRAPHICS,capture,&proof,true);
        SetWindowPos(choice.root,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        if(!wait_for([&]{return matches(choice.root);})) fail("raised main did not occlude auxiliary pixels");
        proof.dump=main_image.c_str(); obs_queue_task(OBS_TASK_GRAPHICS,capture,&proof,true);
        SetWindowPos(choice.auxiliary,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        if(!wait_for([&]{return matches(choice.auxiliary);})) fail("auxiliary reorder did not update pixels");
        ShowWindow(choice.auxiliary,SW_HIDE);
        if(!wait_for([&]{return matches(choice.root);})) fail("hidden upper did not reveal lower pixels");
        ShowWindow(choice.auxiliary,SW_SHOWNA);
        std::cout<<"PASS real capture occlusion pixels: auxiliary on top, main on top, reordered, hidden reveals lower\n";
        if(!wait_for([&]{auto s=state(source); auto a=find(s,choice.auxiliary);return a && a->width;})) fail("capture warmup before resource baseline");
        // Only the isolated test host changes global video settings. Product
        // code must preserve monitor-relative physical pixels across resets.
        for(const auto &size:std::vector<std::pair<uint32_t,uint32_t>>{{2560,1440},{1280,720},{1920,1080}}) {
            vi.base_width=size.first; vi.base_height=size.second;
            if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS) fail("global canvas reset");
            if(!wait_for([&]{
                Capture actual{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&actual,true);
                auto current=state(source); auto row=find(current,choice.auxiliary);
                RECT bounds{}; if(FAILED(image_bounds(choice.auxiliary,&bounds))) return false;
                return actual.pixels>100 && obs_source_get_width(source)==size.first && obs_source_get_height(source)==size.second &&
                    row && row->width && std::abs(row->scale.x-1.0f)<0.00001f && std::abs(row->scale.y-1.0f)<0.00001f &&
                    std::abs(row->position.x-float(std::max<LONG>(bounds.left-monitor.rcMonitor.left,0)))<1.0f &&
                    std::abs(row->position.y-float(std::max<LONG>(bounds.top-monitor.rcMonitor.top,0)))<1.0f;
            })) fail("canvas reset changed physical pixel scale or monitor-relative position");
            std::cout<<"PASS global canvas "<<size.first<<"x"<<size.second<<" preserves physical pixels and monitor-relative position\n";
        }
        if(cursor_gate) {
            // Optional local coordination only. No pixel assertion is skipped;
            // CI defaults to unattended execution on its dedicated desktop.
            const auto proceed=evidence_path/"cursor-continue";
            { std::ofstream ready(evidence_path/"cursor-ready"); if(!ready) fail("cursor gate marker"); ready<<"waiting\n"; }
            std::cout<<"CURSOR_WAITING_FOR_CONFIRMATION "<<proceed.u8string()<<"\n";
            const auto deadline=GetTickCount64()+120000;
            while(!std::filesystem::exists(proceed) && GetTickCount64()<deadline) Sleep(100);
            if(!std::filesystem::exists(proceed)) fail("cursor confirmation timed out");
        }
        cursor_regression(source,choice.root,choice.auxiliary,monitor.rcMonitor,evidence);
        if(cursor_gate) { std::ofstream done(evidence_path/"cursor-done"); done<<"restored\n"; }
        // Exercise public source configuration and save/load, beyond the pure tracker test.
        const auto match_title="AMWC Rule Video "+std::to_string(choice.pid);
        if(!SetWindowTextA(choice.root,match_title.c_str())) { std::cerr<<"RULE_RENAME_ERROR "<<GetLastError()<<"\n"; fail("fixture title change before rule match"); }
        auto current=obs_source_get_settings(source); auto rule=obs_data_create(); obs_data_apply(rule,current); obs_data_release(current); obs_data_set_int(rule,"target_mode",1); obs_data_set_int(rule,"match_priority",0);
        obs_data_set_string(rule,"title",match_title.c_str()); obs_data_set_bool(rule,"capture_cursor",true); obs_data_set_bool(rule,"reconnect",false);
        auto matched=obs_source_create_private("application_multiwindow_capture","rule-roundtrip",rule); obs_data_release(rule);
        if(!matched) fail("rule source creation"); obs_set_output_source(0,matched);
        if(!wait_for([&]{auto s=state(matched);auto r=find(s,choice.root);return r && r->width;})) {
            auto props=obs_source_properties(matched); auto data=obs_source_get_settings(matched);
            char actual[1024]{}; GetWindowTextA(choice.root,actual,sizeof(actual));
            std::cerr<<"RULE_FAILURE window="<<choice.root<<" exists="<<IsWindow(choice.root)<<" visible="<<IsWindowVisible(choice.root)
                     <<" actual_title="<<actual<<" wanted_title="<<obs_data_get_string(data,"title")
                     <<" path="<<obs_data_get_string(data,"path")<<" class="<<obs_data_get_string(data,"window_class")
                     <<" notice="<<obs_property_long_description(obs_properties_get(props,"window_notice"))
                     <<" status="<<obs_property_long_description(obs_properties_get(props,"status"))<<"\n";
            obs_data_release(data); obs_properties_destroy(props); obs_source_release(matched); fail("initial matching through source properties");
        }
        auto serialized=obs_save_source(matched); obs_set_output_source(0,nullptr); obs_source_release(matched); drain();
        matched=obs_load_source(serialized); obs_data_release(serialized); if(!matched) fail("reload rule source");
        obs_set_output_source(0,matched);
        if(!wait_for([&]{auto s=state(matched);auto r=find(s,choice.root);return r && r->width;})) {obs_source_release(matched);fail("saved rule initial binding without reconnection");}
        auto reloaded=obs_source_get_settings(matched);
        const bool retained=obs_data_get_int(reloaded,"target_mode")==1 && obs_data_get_bool(reloaded,"capture_cursor") && !obs_data_has_user_value(reloaded,"target_runtime");
        obs_data_release(reloaded); obs_set_output_source(0,source); obs_source_release(matched); drain(); if(!retained) fail("rule/cursor settings roundtrip");
        if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.root);return r && r->width;})) fail("original source after rule roundtrip");
        std::cout<<"PASS executable/title rule source save/load; no persisted raw identity; initial bind with reconnection off\n";
        obs_data_set_string(settings,"target_runtime",token.c_str()); obs_data_set_int(settings,"target_mode",0);
        Sleep(1500); drain();
        DWORD before_handles=0,after_handles=0; GetProcessHandleCount(GetCurrentProcess(),&before_handles);
        for(unsigned n=0;n<10;++n) {
            auto temporary=obs_source_create_private("application_multiwindow_capture","lifecycle",settings);
            if(!temporary) fail("repeated create"); obs_source_release(temporary); drain();
        }
        GetProcessHandleCount(GetCurrentProcess(),&after_handles);
        std::cout<<"LIFECYCLE inactive creates=10 handles before="<<before_handles<<" after="<<after_handles<<"\n";
        if(after_handles>before_handles+16) fail("handle growth after repeated deletion");
        const unsigned cycles=argc>=5?static_cast<unsigned>(std::stoul(argv[4])):0;
        DWORD cycle_baseline=0,cycle_final=0; size_t memory_baseline=0,memory_final=0;
        for(unsigned n=0;n<cycles;++n) {
            auto temporary=obs_source_create_private("application_multiwindow_capture","active-cycle",settings);
            if(!temporary) fail("active cycle create");
            obs_set_output_source(0,temporary);
            if(!wait_for([&]{auto s=state(temporary);auto r=find(s,choice.root);return r && r->width;})) { obs_source_release(temporary); fail("active cycle ready"); }
            Capture actual{temporary}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&actual,true);
            if(actual.pixels<100) { obs_source_release(temporary);fail("active cycle empty"); }
            obs_set_output_source(0,source); obs_source_release(temporary); drain();
            if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.root);return r && r->width;})) fail("reactivation after cycle");
            Sleep(150);
            PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb=sizeof(memory); GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory));
            DWORD handles=0; GetProcessHandleCount(GetCurrentProcess(),&handles);
            if(n==2) { cycle_baseline=handles;memory_baseline=memory.PrivateUsage; handle_types("warmed"); }
            cycle_final=handles; memory_final=memory.PrivateUsage;
            std::cout<<"ACTIVE_CYCLE "<<n+1<<" handles="<<handles<<" privateBytes="<<memory.PrivateUsage<<"\n";
        }
        if(cycles>3) {
            handle_types("after-active");
            Sleep(3000); drain();
            DWORD settled=0; GetProcessHandleCount(GetCurrentProcess(),&settled);
            std::cout<<"SETTLED_HANDLES "<<settled<<"\n";
            handle_types("settled");
            std::cout<<"ACTIVE_RESOURCE warmedHandles="<<cycle_baseline<<" finalHandles="<<cycle_final<<" warmedPrivate="<<memory_baseline<<" finalPrivate="<<memory_final<<"\n";
            if(cycle_final>cycle_baseline+32) { resource_failure=true; std::cerr<<"RESOURCE_FAILURE active capture cycle handle growth; continue functional checks\n"; }
        }
        // A separately created source must survive the first source's deletion.
        auto second=obs_source_create_private("application_multiwindow_capture","second",settings); if(!second) fail("second source");
        obs_set_output_source(0,second); obs_source_release(source); source=second; drain();
        if(!wait_for([&]{auto s=state(source);auto r=find(s,choice.root);return r && r->width;})) fail("second source independent capture");
        std::cout<<"PASS independent instance after deletion\n";
        PostMessageW(choice.root,WM_CLOSE,0,0);
        if(!wait_for([&]{return state(source).rows.empty();})) fail("root close invalidation");
        Capture empty{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&empty,true);
        if(empty.pixels!=0) fail("stale image after close");
        std::cout<<"PASS root close transparent\n";
        auto persisted=obs_save_source(source); auto saved=obs_data_get_obj(persisted,"settings");
        if(obs_data_has_user_value(saved,"target_runtime")) fail("persisted raw HWND selection");
        obs_data_release(saved); obs_data_release(persisted);
        std::cout<<"PASS persistent settings omit runtime identity\n";
        if(replacement_pid) {
            struct Replacement {DWORD pid; HWND root{}; LONG area=0;} replacement{replacement_pid};
            EnumWindows([](HWND h,LPARAM opaque)->BOOL {auto &r=*reinterpret_cast<Replacement*>(opaque);DWORD pid{};GetWindowThreadProcessId(h,&pid);RECT b{};
                if(pid==r.pid && IsWindowVisible(h) && !GetWindow(h,GW_OWNER) && GetWindowRect(h,&b)) {LONG a=(b.right-b.left)*(b.bottom-b.top);if(a>r.area){r.root=h;r.area=a;}} return TRUE;},reinterpret_cast<LPARAM>(&replacement));
            if(!replacement.root) fail("replacement fixture window");
            HANDLE process2=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,replacement.pid); FILETIME created2{},exit2{},kernel2{},user2{};
            bool valid=process2 && GetProcessTimes(process2,&created2,&exit2,&kernel2,&user2);if(process2) CloseHandle(process2);
            if(!valid) fail("replacement process instance");
            auto replacement_token=std::to_string(reinterpret_cast<uintptr_t>(replacement.root))+":"+std::to_string(replacement.pid)+":"+std::to_string((uint64_t(created2.dwHighDateTime)<<32)|created2.dwLowDateTime);
            obs_data_set_string(settings,"target_runtime",replacement_token.c_str());obs_source_update(source,settings);
            if(!wait_for([&]{auto s=state(source);auto r=find(s,replacement.root);return r && r->width;})) fail("capture after original target closed");
            auto fresh=state(source);for(auto &row:fresh.rows) {DWORD pid{};GetWindowThreadProcessId(row.hwnd,&pid);if(pid!=replacement.pid) fail("old instance after target switch");}
            Capture replacement_image{source}; obs_queue_task(OBS_TASK_GRAPHICS,capture,&replacement_image,true);
            if(replacement_image.pixels<100) fail("replacement target pixels");
            std::cout<<"PASS new process target after original window closed; old instance excluded\n";
        }
        // A stale selection must not inherit the previous application's saved
        // rule, even when automatic reconnection is enabled.
        obs_data_set_string(settings,"target_runtime","stale-selection"); obs_data_set_bool(settings,"reconnect",true);
        obs_source_update(source,settings);
        if(!wait_for([&]{return state(source).rows.empty();})) fail("stale selection retained previous video");
        Sleep(1300); auto cleared=obs_source_get_settings(source);
        bool no_previous_rule=std::string(obs_data_get_string(cleared,"path")).empty() && std::string(obs_data_get_string(cleared,"title")).empty(); obs_data_release(cleared);
        if(!no_previous_rule || !state(source).rows.empty()) fail("stale selection reused previous matching criteria");
        std::cout<<"PASS stale selection clears prior rule even with reconnection enabled\n";
        if(resource_failure) fail("active capture cycle handle growth (functional checks completed)");
        }
    } catch(const std::exception &error) { std::cerr<<"FAIL "<<error.what()<<"\n"; exit_code=10; }
    obs_set_output_source(0,nullptr); if(source) obs_source_release(source); obs_data_release(settings);
    drain(); obs_shutdown();
    std::cout<<"AUDIO TESTS NOT RUN\n"; return exit_code;
}






