// SPDX-License-Identifier: GPL-2.0-or-later
// Silent isolated test of the reused backend, using public SDK resource queries.
#include "video-backend.hpp"
#include <obs.h>
#include <d3d11.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <psapi.h>
#include <processsnapshot.h>
#include <iostream>
#include <string>
#include <string_view>
#include <stdexcept>
struct Resources { DWORD handles{},threads{}; unsigned alpc{}; SIZE_T private_bytes{}; };
static Resources resources() {
    Resources r; PROCESS_MEMORY_COUNTERS_EX memory{}; memory.cb=sizeof(memory);
    if(!GetProcessHandleCount(GetCurrentProcess(),&r.handles) || !GetProcessMemoryInfo(GetCurrentProcess(),reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory),sizeof(memory))) throw std::runtime_error("process resource query");
    r.private_bytes=memory.PrivateUsage;
    struct Snapshot { HPSS value{}; HPSSWALK walk{}; ~Snapshot(){if(walk) PssWalkMarkerFree(walk); if(value) PssFreeSnapshot(GetCurrentProcess(),value);} } snapshot;
    auto flags=static_cast<PSS_CAPTURE_FLAGS>(PSS_CAPTURE_HANDLES|PSS_CAPTURE_HANDLE_NAME_INFORMATION|PSS_CAPTURE_THREADS);
    if(PssCaptureSnapshot(GetCurrentProcess(),flags,0,&snapshot.value)!=ERROR_SUCCESS) throw std::runtime_error("PSS snapshot");
    PSS_THREAD_INFORMATION threads{};
    if(PssQuerySnapshot(snapshot.value,PSS_QUERY_THREAD_INFORMATION,&threads,sizeof(threads))!=ERROR_SUCCESS || PssWalkMarkerCreate(nullptr,&snapshot.walk)!=ERROR_SUCCESS) throw std::runtime_error("PSS query");
    r.threads=threads.ThreadsCaptured;
    PSS_HANDLE_ENTRY entry{}; DWORD status{};
    while((status=PssWalkSnapshot(snapshot.value,PSS_WALK_HANDLES,snapshot.walk,&entry,sizeof(entry)))==ERROR_SUCCESS) {
        if(!entry.TypeName) continue;
        auto type=std::wstring_view(entry.TypeName,entry.TypeNameLength/sizeof(wchar_t));
        while(!type.empty() && type.back()==0) type.remove_suffix(1);
        if(type==L"ALPC Port") ++r.alpc;
    }
    if(status!=ERROR_NO_MORE_ITEMS) throw std::runtime_error("PSS walk");
    return r;
}
static void report(const char *phase,const Resources &r) {
    std::cout<<"RESOURCES "<<phase<<" handles="<<r.handles<<" ALPC="<<r.alpc<<" threads="<<r.threads<<" privateBytes="<<r.private_bytes<<"\n";
}
struct Work { amwc::VideoBackend *api; HWND hwnd; void *capture=nullptr; bool ready=false; bool gpu_valid=false; uint64_t gpu_local=0,gpu_shared=0; };
static void gpu_usage(void *opaque) {
    auto &w=*static_cast<Work*>(opaque); obs_enter_graphics();
    auto device=static_cast<ID3D11Device*>(gs_get_device_obj());
    Microsoft::WRL::ComPtr<IDXGIDevice> dxgi;
    Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter3;
    DXGI_QUERY_VIDEO_MEMORY_INFO local{},shared{};
    w.gpu_valid=device && SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&dxgi))) && SUCCEEDED(dxgi->GetAdapter(&adapter)) && SUCCEEDED(adapter.As(&adapter3)) &&
        SUCCEEDED(adapter3->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&local)) && SUCCEEDED(adapter3->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,&shared));
    if(w.gpu_valid) {w.gpu_local=local.CurrentUsage; w.gpu_shared=shared.CurrentUsage;}
    obs_leave_graphics();
}
int main(int argc,char **argv) {
    if(argc<3 || argc>4) return 2;
    const unsigned cycles=argc==4?std::stoul(argv[3]):25;
    if(cycles<10 || cycles>1000) return 2;
    std::cout<<std::unitbuf;
    const std::string root=argv[1];
    SetDllDirectoryA((root+"/bin/64bit").c_str()); SetCurrentDirectoryA((root+"/bin/64bit").c_str());
    DWORD pid=static_cast<DWORD>(std::stoul(argv[2]));
    struct Selection { DWORD pid; HWND hwnd{}; } select{pid};
    EnumWindows([](HWND h,LPARAM data)->BOOL { auto &s=*reinterpret_cast<Selection*>(data); DWORD p{}; GetWindowThreadProcessId(h,&p); if(p==s.pid && IsWindowVisible(h) && !GetWindow(h,GW_OWNER)) { s.hwnd=h; return FALSE; } return TRUE; },reinterpret_cast<LPARAM>(&select));
    if(!select.hwnd || !obs_startup("en-US",nullptr,nullptr)) return 3;
    obs_video_info v{}; v.graphics_module="libobs-d3d11"; v.fps_num=30; v.fps_den=1;
    v.base_width=1920; v.base_height=1080; v.output_width=1920; v.output_height=1080;
    v.output_format=VIDEO_FORMAT_RGBA; v.colorspace=VIDEO_CS_709; v.range=VIDEO_RANGE_FULL;
    if(obs_reset_video(&v)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 4; }
    int result=0;
    try {
        amwc::VideoBackend api; Work work{&api,select.hwnd};
        Resources baseline{},last{}; uint64_t base_local{},base_shared{}; bool base_gpu=false;
        resources(); // Warm up the SDK measurement before the capture baseline.
        for(unsigned i=0;i<cycles;++i) {
            obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){auto &w=*static_cast<Work*>(p); obs_enter_graphics(); w.capture=w.api->open(w.hwnd); obs_leave_graphics();},&work,true);
            for(unsigned n=0;n<100;++n) {
                obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){auto &w=*static_cast<Work*>(p); w.ready=w.capture && w.api->active(w.capture) && w.api->width(w.capture) && w.api->height(w.capture);},&work,true);
                if(work.ready) break; Sleep(50);
            }
            obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){auto &w=*static_cast<Work*>(p); w.api->close(w.capture); w.capture=nullptr;},&work,true);
            if(!work.ready) {result=5; break;}
            Sleep(200); DWORD handles{}; GetProcessHandleCount(GetCurrentProcess(),&handles);
            if(i==4) {
                baseline=resources(); report("warmed",baseline);
                obs_queue_task(OBS_TASK_GRAPHICS,gpu_usage,&work,true); base_gpu=work.gpu_valid; base_local=work.gpu_local; base_shared=work.gpu_shared;
            }
            std::cout<<"BACKEND_CYCLE "<<i+1<<" handles="<<handles<<"\n";
        }
        if(!result) {
            Sleep(3000); last=resources(); report("settled",last);
            obs_queue_task(OBS_TASK_GRAPHICS,gpu_usage,&work,true);
            std::cout<<"BACKEND_DELTA "<<static_cast<long>(last.handles)-static_cast<long>(baseline.handles)<<" ALPC_DELTA "<<static_cast<long>(last.alpc)-static_cast<long>(baseline.alpc)<<"\n";
            std::cout<<"GPU valid="<<(base_gpu && work.gpu_valid)<<" localBefore="<<base_local<<" localAfter="<<work.gpu_local<<" sharedBefore="<<base_shared<<" sharedAfter="<<work.gpu_shared<<"\n";
            constexpr uint64_t memory_slack=64ull*1024*1024;
            if(last.handles>baseline.handles+4 || last.alpc>baseline.alpc || last.threads>baseline.threads+4 || last.private_bytes>baseline.private_bytes+memory_slack ||
               (base_gpu && work.gpu_valid && (work.gpu_local>base_local+memory_slack || work.gpu_shared>base_shared+memory_slack))) result=6;
        }
    } catch(const std::exception &error) {std::cerr<<"RESOURCE_QUERY_ERROR "<<error.what()<<"\n";result=7;}
    obs_shutdown(); std::cout<<(result?"FAIL ":"PASS ")<<"backend capture lifecycle; AUDIO NOT INITIALIZED\n"; return result;
}
