// SPDX-License-Identifier: GPL-2.0-or-later
// SDK-only test windows; pixel readback belongs to this test executable only.
#include "compatibility-capture.hpp"
#include <obs.h>
#include <graphics/vec4.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <array>
using amwc::CompatibilityCapture;
static unsigned checks=0;
static void check(bool value,const char *message) { if(!value) throw std::runtime_error(message); ++checks; std::cout<<"PASS "<<message<<"\n"; }
static LRESULT CALLBACK window_proc(HWND window,UINT message,WPARAM wp,LPARAM lp) {
    if(message==WM_PAINT) {
        PAINTSTRUCT paint{}; HDC dc=BeginPaint(window,&paint); RECT rect{}; GetClientRect(window,&rect);
        const auto brush=CreateSolidBrush(RGB(45,180,90)); FillRect(dc,&rect,brush); DeleteObject(brush); EndPaint(window,&paint); return 0;
    }
    return DefWindowProcW(window,message,wp,lp);
}
struct Work {
    CompatibilityCapture capture; HWND window{}; bool ready=false,draw=false;
    amwc::Rect bounds{}; std::array<uint8_t,4> pixel{};
};
static void sample(void *data) {
    auto &w=*static_cast<Work*>(data); obs_enter_graphics();
    w.ready=w.capture.update(w.window); w.bounds=w.capture.bounds();
    if(w.draw) {
        auto target=gs_texrender_create(GS_RGBA,GS_ZS_NONE);
        if(gs_texrender_begin(target,128,96)) {
            vec4 zero{}; gs_clear(GS_CLEAR_COLOR,&zero,0,0); gs_ortho(0,128,0,96,-100,100);
            w.capture.render(); gs_texrender_end(target);
            auto stage=gs_stagesurface_create(128,96,GS_RGBA); gs_stage_texture(stage,gs_texrender_get_texture(target));
            uint8_t *bytes{}; uint32_t stride{};
            if(gs_stagesurface_map(stage,&bytes,&stride)) { for(unsigned n=0;n<4;++n) w.pixel[n]=bytes[48*stride+64*4+n]; gs_stagesurface_unmap(stage); }
            gs_stagesurface_destroy(stage);
        }
        gs_texrender_destroy(target);
    }
    obs_leave_graphics();
}
static void reset(void *data) { obs_enter_graphics(); static_cast<Work*>(data)->capture.reset(); obs_leave_graphics(); }
static void pump(HWND window) { InvalidateRect(window,nullptr,FALSE); UpdateWindow(window); MSG message{}; while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)) { TranslateMessage(&message); DispatchMessageW(&message); } }
int main(int argc,char **argv) {
    if(argc<2 || argc>3) return 2;
    std::cout<<std::unitbuf;
    const std::string root=argv[1]; SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{}; wc.lpfnWndProc=window_proc; wc.hInstance=GetModuleHandleW(nullptr); wc.lpszClassName=L"AMWC.ApiCompatibilityTest"; RegisterClassW(&wc);
    HWND main=CreateWindowExW(0,wc.lpszClassName,L"AMWC API capture test",WS_OVERLAPPEDWINDOW|WS_VISIBLE,100,100,420,300,nullptr,nullptr,wc.hInstance,nullptr);
    if(!main || !obs_startup("en-US",nullptr,nullptr)) return 3;
    obs_video_info video{}; video.graphics_module="libobs-d3d11"; video.fps_num=30; video.fps_den=1;
    video.base_width=video.output_width=640; video.base_height=video.output_height=480;
    video.output_format=VIDEO_FORMAT_RGBA; video.colorspace=VIDEO_CS_709; video.range=VIDEO_RANGE_FULL;
    if(obs_reset_video(&video)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); DestroyWindow(main); return 4; }
    auto work=new Work; work->window=main; work->draw=true; int result=0;
    try {
        pump(main);
        obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(work->ready,"ordinary decorated window uses public compatibility API");
        std::cout<<"PIXEL "<<int(work->pixel[0])<<","<<int(work->pixel[1])<<","<<int(work->pixel[2])<<","<<int(work->pixel[3])<<"\n";
        check(abs(int(work->pixel[0])-45)<5 && abs(int(work->pixel[1])-180)<5 && abs(int(work->pixel[2])-90)<5 && work->pixel[3]==255,"actual RGB and opaque alpha");
        RECT rect{}; POINT origin{}; GetClientRect(main,&rect); ClientToScreen(main,&origin);
        check(work->bounds.x==origin.x && work->bounds.y==origin.y && work->bounds.width==rect.right && work->bounds.height==rect.bottom,"client physical rectangle, no titlebar offset");
        if(argc==3) {
            struct Select { DWORD pid; HWND window{}; } foreign{static_cast<DWORD>(std::stoul(argv[2]))};
            EnumWindows([](HWND h,LPARAM p)->BOOL { auto &s=*reinterpret_cast<Select*>(p); DWORD pid{}; GetWindowThreadProcessId(h,&pid); if(pid==s.pid && IsWindowVisible(h) && !GetWindow(h,GW_OWNER)) {s.window=h;return FALSE;}return TRUE;},reinterpret_cast<LPARAM>(&foreign));
            check(foreign.window!=nullptr,"independent-process occluder found");
            RECT saved{}; GetWindowRect(foreign.window,&saved);
            SetWindowPos(foreign.window,HWND_TOPMOST,100,100,420,300,SWP_NOACTIVATE); Sleep(200);
            obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
            const bool clean=work->ready && abs(int(work->pixel[0])-45)<5 && abs(int(work->pixel[1])-180)<5 && abs(int(work->pixel[2])-90)<5;
            SetWindowPos(foreign.window,HWND_NOTOPMOST,saved.left,saved.top,saved.right-saved.left,saved.bottom-saved.top,SWP_NOACTIVATE);
            check(clean,"foreign process covering window is not copied");
        }
        check(SetWindowDisplayAffinity(main,WDA_EXCLUDEFROMCAPTURE)!=FALSE,"fixture capture exclusion configured");
        obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready && work->pixel[3]==0,"capture exclusion blocks compatibility and clears output");
        SetWindowDisplayAffinity(main,WDA_NONE);
        SetWindowLongPtrW(main,GWL_EXSTYLE,GetWindowLongPtrW(main,GWL_EXSTYLE)|WS_EX_LAYERED);
        SetLayeredWindowAttributes(main,0,100,LWA_ALPHA);
        obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready && work->pixel[3]==0,"unsupported alpha reports failure without opaque residue");
        SetWindowLongPtrW(main,GWL_EXSTYLE,GetWindowLongPtrW(main,GWL_EXSTYLE)&~WS_EX_LAYERED);
        SetWindowRgn(main,CreateEllipticRgn(0,0,420,300),TRUE);
        obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready,"nonrectangular region is not expanded to a rectangle");
        SetWindowRgn(main,nullptr,TRUE); pump(main);
        ShowWindow(main,SW_HIDE); obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready && work->pixel[3]==0,"hidden window is transparent");
        ShowWindow(main,SW_SHOWNOACTIVATE); pump(main);
        work->window=nullptr; obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready && work->pixel[3]==0,"null HWND cannot capture desktop or retain pixels");
        work->window=main; work->draw=false;
        DWORD baseline_handles=0,baseline_gdi=0,baseline_user=0;
        for(unsigned i=0;i<520;++i) {
            obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
            if(!work->ready) throw std::runtime_error(work->capture.status());
            obs_queue_task(OBS_TASK_GRAPHICS,reset,work,true);
            if(i==19) { GetProcessHandleCount(GetCurrentProcess(),&baseline_handles); baseline_gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS); baseline_user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS); }
            if(i%100==99) std::cout<<"CYCLE "<<i+1<<"\n";
        }
        DWORD handles=0; GetProcessHandleCount(GetCurrentProcess(),&handles);
        const auto gdi=GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS),user=GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS);
        std::cout<<"RESOURCES handles="<<baseline_handles<<"->"<<handles<<" GDI="<<baseline_gdi<<"->"<<gdi<<" USER="<<baseline_user<<"->"<<user<<"\n";
        check(handles<=baseline_handles+4 && gdi<=baseline_gdi && user<=baseline_user,"500 capture create/free cycles without handle or GDI growth");
        work->draw=true; DestroyWindow(main); main=nullptr;
        obs_queue_task(OBS_TASK_GRAPHICS,sample,work,true);
        check(!work->ready && work->pixel[3]==0,"destroyed HWND cannot retain pixels");
    } catch(const std::exception &e) {std::cerr<<"FAIL "<<e.what()<<"\n"; result=10;}
    obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){obs_enter_graphics();delete static_cast<Work*>(p);obs_leave_graphics();},work,true);
    obs_shutdown(); if(main) DestroyWindow(main);
    std::cout<<(result?"FAIL ":"PASS ")<<checks<<" public API compatibility checks; audio uninitialized\n"; return result;
}
