// SPDX-License-Identifier: GPL-2.0-or-later
#include "windows-tracker.hpp"
#include "amwc-build.hpp"
#include "amwc-version.hpp"
#include "audio/audio.hpp"
#include <obs-module.h>
#include "video-backend.hpp"
#include "compatibility-capture.hpp"
#include "cursor-overlay.hpp"
#include "core/capture-policy.hpp"
#include "core/diagnostics.hpp"
#include "core/frame-geometry.hpp"
#include <graphics/vec4.h>
#include <sstream>
#include <memory>
#include <cstring>
#include <util/platform.h>
#include <util/bmem.h>
#include <util/profiler.h>
#include <fstream>
#include <filesystem>
#include <cstdio>
#include <charconv>

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_description(void) { return "Application multi-window capture " AMWC_BUILD_ID "; OBS SDK " AMWC_OBS_TAG; }
namespace {
using namespace amwc;
constexpr const char *child_id="amwc_hwnd_video", *source_id="application_multiwindow_capture";
// Immutable module capability cache; each child retains ownership until freed.
std::shared_ptr<VideoBackend> video_backend;
// OBS owns these names beyond module unload. Only rare session transitions
// enter its existing profiler; routine frames gain no extra profiling scope.
const char *open_profile=nullptr,*close_profile=nullptr;
struct SessionProfile {
    const char *name;
    explicit SessionProfile(const char *n):name(n) { if(name) profile_start(name); }
    ~SessionProfile() { if(name) profile_end(name); }
};
// Detailed timings are explicitly enabled per parent, shared by its children.
// Default-off path has no clock query, process query, allocation or log write.
// In-flight intervals are atomic, so explicit diagnostics can identify a call
// still in progress. A hang dump remains necessary for its internal stack.
struct MeasuredCall {
    Diagnostics *diagnostics;
    Diagnostics::Operation operation;
    uint64_t token=0,started=0;
    MeasuredCall(const std::shared_ptr<Diagnostics> &d,Diagnostics::Operation op):diagnostics(d.get()),operation(op) {
        if(d && (token=d->token()) && d->active(GetTickCount64())) { started=os_gettime_ns(); d->enter(token,operation,started); }
    }
    ~MeasuredCall() { if(started) { diagnostics->leave(token,operation); diagnostics->record(token,operation,os_gettime_ns()-started,GetTickCount64()); } }
};
// Output callbacks can take output locks. Keep them off the graphics/audio
// threads, and keep collecting output progress even if rendering is blocked.
// The Windows thread-pool timer exists only after an explicit diagnostics start.
// It owns no source, graphics resource or capture session. Each sample holds
// at most four output references while querying counters outside the list lock.
class OutputDiagnostics {
public:
    struct Snapshot {
        uint64_t time=0,renders=0;
        unsigned discovered=0,eligible=0,ready=0,compatible=0;
        uint64_t frame_ns=0; unsigned lagged=0,skipped=0;
        Diagnostics::Timings timings{};
        uint64_t tracker_ms=0,event_overflows=0;
        bool showing=false,active=false;
        uint32_t base_width=0,base_height=0,output_width=0,output_height=0,fps_num=0,fps_den=0,graphics_tid=0;
        uint64_t compositions=0,cache_hits=0,target_bytes=0;
        int output_format=0,colorspace=0,range=0;
    };
    explicit OutputDiagnostics(std::shared_ptr<Diagnostics> state):session(std::move(state)) {}
    ~OutputDiagnostics() { stop(); if(timer) CloseThreadpoolTimer(timer); }
    bool start(uint64_t interval,uint64_t duration) {
        std::lock_guard lock(control_mutex);
        if(session->active(GetTickCount64())) return true;
        stop_locked(); // drain the old timer before publishing a new session
        auto directory=obs_module_config_path("diagnostics");
        if(!directory) return false;
        const auto folder=std::filesystem::u8path(directory); bfree(directory);
        if(os_mkdirs(folder.u8string().c_str())<0) return false;
        static std::atomic<uint64_t> serial{0};
        const auto filename="session-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64())+"-"+std::to_string(++serial);
        prefix=(folder/filename).u8string(); part=0;
        { std::lock_guard path_lock(snapshot_mutex); path=prefix+"-0.csv"; }
        if(!open_part()) return false;
        { std::lock_guard snapshot_lock(snapshot_mutex); snapshot={}; last_logged=0; }
        if(!timer) timer=CreateThreadpoolTimer(sample,this,nullptr);
        if(!timer) { file.close(); return false; }
        blog(LOG_INFO,"[amwc-diagnostic] CSV: %s",path.c_str());
        session->start(GetTickCount64(),interval,duration);
        FILETIME due{}; SetThreadpoolTimer(timer,&due,DWORD(session->interval()),100); return true;
    }
    void stop() { std::lock_guard lock(control_mutex); stop_locked(); }
    void publish(Snapshot value) {
        // The graphics thread must never wait for diagnostic collection.
        std::unique_lock lock(snapshot_mutex,std::try_to_lock);
        if(lock.owns_lock()) snapshot=value;
    }
    // Property queries may reenter while stop is draining an output callback.
    // They must not acquire the control mutex held across that drain.
    std::string last_path() const { std::lock_guard lock(snapshot_mutex); return path; }
private:
    void stop_locked() {
        session->stop();
        if(timer) { SetThreadpoolTimer(timer,nullptr,0,0); WaitForThreadpoolTimerCallbacks(timer,TRUE); }
        if(file.is_open()) file.close();
    }
    static void header(std::ostream &file) {
        file<<"sample_utc,sample_ms,render_sample_ms,renders,discovered,eligible,ready,compatible,obs_frame_ms,obs_lagged,encoder_skipped,handles,tracker_sample_ms,tracker_event_overflows,base_width,base_height,output_width,output_height,fps_num,fps_den,graphics_tid,compositions,cache_hits,target_bytes,output_format,colorspace,range";
        for(const char *name:Diagnostics::names) file<<','<<name<<"_calls,"<<name<<"_total_ms,"<<name<<"_max_ms";
        for(const char *name:Diagnostics::names) file<<','<<name<<"_inflight_ms";
        for(unsigned i=0;i<4;++i) file<<",output"<<i<<"_type,output"<<i<<"_frames,output"<<i<<"_dropped,output"<<i<<"_bytes,output"<<i<<"_congestion,output"<<i<<"_reconnecting";
        file<<'\n';
    }
    bool open_part() {
        if(file.is_open()) file.close(); file.clear();
        file.open(std::filesystem::u8path(prefix+"-"+std::to_string(part)+".csv"),std::ios::out|std::ios::trunc);
        if(file) { header(file); file.flush(); } return bool(file);
    }
    static void CALLBACK sample(PTP_CALLBACK_INSTANCE,void *opaque,PTP_TIMER timer) {
        auto self=static_cast<OutputDiagnostics*>(opaque);
        if(self->sampling.test_and_set()) return;
        struct Unlock { std::atomic_flag &flag; ~Unlock(){flag.clear();} } unlock{self->sampling};
        self->session->expire(GetTickCount64());
        if(!self->session->deadline()) { self->session->stop(); SetThreadpoolTimer(timer,nullptr,0,0); self->file.close(); return; }
        Snapshot snap; { std::lock_guard lock(self->snapshot_mutex); snap=self->snapshot; }
        DWORD handles=0; GetProcessHandleCount(GetCurrentProcess(),&handles);
        std::ostringstream csv;
        SYSTEMTIME utc{}; GetSystemTime(&utc); char timestamp[32]{};
        std::snprintf(timestamp,sizeof(timestamp),"%04u-%02u-%02uT%02u:%02u:%02u.%03uZ",utc.wYear,utc.wMonth,utc.wDay,utc.wHour,utc.wMinute,utc.wSecond,utc.wMilliseconds);
        csv<<timestamp<<','<<GetTickCount64()<<','<<snap.time<<','<<snap.renders<<','<<snap.discovered<<','<<snap.eligible<<','<<snap.ready<<','<<snap.compatible
           <<','<<double(snap.frame_ns)/1e6<<','<<snap.lagged<<','<<snap.skipped<<','<<handles<<','<<snap.tracker_ms<<','<<snap.event_overflows
           <<','<<snap.base_width<<','<<snap.base_height<<','<<snap.output_width<<','<<snap.output_height<<','<<snap.fps_num<<','<<snap.fps_den<<','<<snap.graphics_tid
           <<','<<snap.compositions<<','<<snap.cache_hits<<','<<snap.target_bytes<<','<<snap.output_format<<','<<snap.colorspace<<','<<snap.range;
        for(const auto &t:snap.timings) csv<<','<<t.calls<<','<<double(t.total_ns)/1e6<<','<<double(t.max_ns)/1e6;
        for(const auto elapsed:self->session->inflight(os_gettime_ns())) csv<<','<<double(elapsed)/1e6;
        // Formatting and OBS log-handler IO belong to the sampler, not render.
        if(snap.time && snap.time!=self->last_logged) {
            self->last_logged=snap.time;
            blog(LOG_INFO,"[amwc-video] showing=%d active=%d discovered=%u eligible=%u ready=%u compatible=%u renders=%llu obs_frame_ms=%.2f obs_lagged=%u encoder_skipped=%u handles=%lu",
                 snap.showing,snap.active,snap.discovered,snap.eligible,snap.ready,snap.compatible,
                 (unsigned long long)snap.renders,double(snap.frame_ns)/1000000.0,snap.lagged,snap.skipped,handles);
            std::ostringstream detail;
            for(size_t n=0;n<snap.timings.size();++n) {
                const auto &t=snap.timings[n];
                detail<<' '<<Diagnostics::names[n]<<"="<<t.calls<<"/"<<double(t.total_ns)/1e6<<"/"<<double(t.max_ns)/1e6;
            }
            blog(LOG_INFO,"[amwc-timing] calls/total_ms/max_ms%s",detail.str().c_str());
        }
        struct Output { char type[64]{}; int frames=0,dropped=0; uint64_t bytes=0; float congestion=0; bool reconnecting=false; };
        struct Context { std::array<obs_output_t*,4> refs{}; unsigned count=0; } context;
        obs_enum_outputs([](void *opaque,obs_output_t *output) {
            auto &c=*static_cast<Context*>(opaque);
            if(obs_output_active(output)) if(auto ref=obs_output_get_ref(output)) c.refs[c.count++]=ref;
            return c.count<c.refs.size();
        },&context);
        std::array<Output,4> outputs{};
        // get_* may call output-module code. Never call it under OBS's global
        // output-list lock: a stopping output can wait for another enumerator.
        for(unsigned n=0;n<context.count;++n) {
            auto output=context.refs[n]; auto &row=outputs[n];
            strncpy_s(row.type,obs_output_get_id(output),_TRUNCATE);
            row.frames=obs_output_get_total_frames(output); row.dropped=obs_output_get_frames_dropped(output);
            row.bytes=obs_output_get_total_bytes(output); row.congestion=obs_output_get_congestion(output); row.reconnecting=obs_output_reconnecting(output);
            obs_output_release(output);
        }
        for(unsigned n=0;n<context.count;++n) {
            const auto &o=outputs[n]; csv<<",\"";
            for(const char *c=o.type;*c;++c) { if(*c=='"') csv<<'"'; csv<<*c; }
            csv<<"\","<<o.frames<<','<<o.dropped<<','<<o.bytes<<','<<o.congestion<<','<<o.reconnecting;
        }
        for(unsigned n=context.count;n<4;++n) csv<<",,,,,,";
        csv<<'\n'; const auto line=csv.str();
        constexpr size_t max_file_bytes=1024*1024;
        const auto position=self->file.tellp();
        if(position>=0 && uint64_t(position)+line.size()>max_file_bytes) {
            self->part=(self->part+1)%4;
            self->open_part(); // only this session's four generated filenames
        }
        self->file<<line; self->file.flush();
        if(!self->file) {
            blog(LOG_WARNING,"[amwc-diagnostic] CSV write failed; stopping detailed collection");
            self->session->stop(); SetThreadpoolTimer(timer,nullptr,0,0); self->file.close();
        }
    }
    std::shared_ptr<Diagnostics> session;
    PTP_TIMER timer=nullptr;
    std::atomic_flag sampling=ATOMIC_FLAG_INIT;
    mutable std::mutex snapshot_mutex;
    mutable std::mutex control_mutex;
    Snapshot snapshot;
    std::ofstream file;
    std::string path,prefix;
    unsigned part=0;
    uint64_t last_logged=0;
};
struct GraphicsScope {
    explicit GraphicsScope(const std::shared_ptr<Diagnostics> &d={}) { MeasuredCall timing{d,Diagnostics::GraphicsWait}; obs_enter_graphics(); }
    ~GraphicsScope() { obs_leave_graphics(); }
};
struct Child {
    obs_source_t *source{}; HWND hwnd{}; DWORD pid{}; HANDLE process{};
    std::shared_ptr<VideoBackend> api=video_backend; void *capture{};
    CompatibilityCapture compatibility;
    CapturePolicy policy; ReleaseDelay fallback_release, compatibility_idle;
    std::shared_ptr<CaptureWorkBudget> work;
    bool drawing_enabled=false, invalidated=false, geometry_compatibility=false;
    FrameGeometry geometry; Rect presented{},observed{}; uint64_t observed_ms=0;
    std::shared_ptr<std::atomic<bool>> lifetime;
    bool force_sdr=false;
    std::shared_ptr<Diagnostics> measurement;
    std::shared_ptr<std::atomic<size_t>> live_children;
    std::atomic<uint32_t> w{0},h{0};
    bool backend_active=false; uint32_t backend_width=0,backend_height=0;
    gs_color_space backend_space=GS_CS_SRGB;
    ULONGLONG next_retry=0; uint64_t compatibility_frame=0;
    // Literal states never allocate in the frame path. Null selects the GDI
    // detail assembled only when status is actually requested.
    const char *status="等待 WGC 图像";
    bool identity() {
        DWORD actual=0;
        if((lifetime && !lifetime->load()) || !process || WaitForSingleObject(process,0)!=WAIT_TIMEOUT || !IsWindow(hwnd) ||
           !GetWindowThreadProcessId(hwnd,&actual) || actual!=pid) invalidated=true;
        return !invalidated;
    }
    void clear_frame() { w=0; h=0; presented={}; geometry.clear(); }
    bool drawable() {
        // Geometry age is not window invalidation. Retain the last confirmed
        // placement/session while the tracker is delayed, like native OBS keeps
        // an active WGC texture. These USER state checks do not query DWM and
        // also suppress hide/minimize while the tracker is waiting on a query.
        return drawing_enabled && observed.valid() && identity() && IsWindowVisible(hwnd) && !IsIconic(hwnd);
    }
    // Image and geometry are inspected under OBS's graphics context, shared
    // with both the WGC renderer and the public GDI texture API.
    bool uses_compatibility() const { return policy.uses_compatibility() || geometry_compatibility; }
    void prepare_wgc_frame(bool active,uint32_t width,uint32_t height) {
        w=0; h=0; presented={};
        if(!drawable() || !active) return;
        // Tick and render belong to the same OBS frame. Use one timestamp so
        // a mapping cannot expire between preparing the fallback in tick and
        // committing scene visibility in render.
        const auto now=obs_get_video_frame_time()/1000000;
        geometry.observe(observed,now);
        if(auto image=geometry.match(width,height,now)) { presented=*image; w=width; h=height; }
    }
    // Both callers already own OBS's graphics context. A later consumer may
    // discover a size not seen by tick; never duplicate GDI work in that frame.
    void update_compatibility(uint64_t now) {
        const auto frame=obs_get_video_frame_time();
        if(frame==compatibility_frame || now<next_retry ||
           (geometry_compatibility && work && !work->temporary_fallback(now))) return;
        compatibility_frame=frame;
        MeasuredCall timing{measurement,Diagnostics::CompatibilityTick};
        const bool ready=compatibility.update(hwnd);
        if(geometry_compatibility && work) work->complete(now,GetTickCount64());
        status=nullptr;
        next_retry=ready || compatibility.geometry_pending()?0:now+1000;
    }
    void prepare_frame() {
        if(!uses_compatibility()) {
            const bool active=capture && api->active(capture);
            const auto width=active?api->width(capture):0,height=active?api->height(capture):0;
            prepare_wgc_frame(active,width,height);
            if(w || !active || !width || !height || !drawable()) return;
            // FrameArrived/new geometry can run between tick and composition.
            // Reuse the same exact-HWND fallback instead of losing one frame;
            // do not reopen WGC, stretch the image or perform a DWM query here.
            geometry_compatibility=true; compatibility_idle.cancel(); next_retry=0;
            update_compatibility(GetTickCount64());
        }
        w=0; h=0; presented={};
        if(drawable() && compatibility.ready()) { presented=compatibility.bounds(); w=uint32_t(presented.width); h=uint32_t(presented.height); }
    }
    void close_wgc() {
        clear_frame(); fallback_release.cancel();
        backend_active=false; backend_width=backend_height=0; backend_space=GS_CS_SRGB;
        if(capture) {
            // Like OBS window capture's tick/hide/destroy path, the backend
            // owns its graphics scope. Session Close must not inherit ours.
            MeasuredCall timing{measurement,Diagnostics::WgcClose};
            SessionProfile profile(close_profile);
            const auto started=GetTickCount64();
            auto closing=capture; capture=nullptr; api->close(closing);
            if(work) work->complete(started,GetTickCount64());
        }
    }
    void close() { close_wgc(); GraphicsScope graphics(measurement); compatibility.reset(); }
    ~Child() {
        close(); if(process) CloseHandle(process);
        // OBS may defer destruction long after the parent released its ref.
        // Return the slot only after the real capture/graphics resources close.
        if(live_children) live_children->fetch_sub(1,std::memory_order_relaxed);
    }
};
void child_status(void *opaque,calldata_t *cd) {
    auto c=static_cast<Child*>(opaque);
    calldata_set_int(cd,"geometry_age_ms",int64_t(GetTickCount64()-c->observed_ms));
    calldata_set_bool(cd,"drawing_enabled",c->drawing_enabled);
    calldata_set_bool(cd,"invalidated",c->invalidated || (c->lifetime && !c->lifetime->load()));
    calldata_set_bool(cd,"compatibility",c->uses_compatibility());
    calldata_set_bool(cd,"compatibility_cached",c->compatibility.allocated());
    std::string detail;
    const char *status=c->status;
    if(!status) {
        if(c->geometry_compatibility) detail="WGC 几何等待，暂用";
        detail+=c->compatibility.status();
        if(c->policy.recovery_exhausted()) detail+="；WGC 连续恢复次数已达上限，保持兼容捕获；切换采集方式可重试";
        status=detail.c_str();
    }
    calldata_set_string(cd,"status",!c->w && !c->uses_compatibility() && c->backend_active?
        "WGC 图像与窗口边界暂未同步":status);
    calldata_set_bool(cd,"backend_active",c->backend_active);
    calldata_set_int(cd,"backend_width",c->backend_width);
    calldata_set_int(cd,"backend_height",c->backend_height);
    calldata_set_int(cd,"color_space",c->uses_compatibility()?GS_CS_SRGB:c->backend_space);
}
void child_geometry(void *opaque,calldata_t *cd) {
    auto c=static_cast<Child*>(opaque);
    c->observed={calldata_int(cd,"x"),calldata_int(cd,"y"),calldata_int(cd,"w"),calldata_int(cd,"h")};
    c->observed_ms=uint64_t(calldata_int(cd,"observed_ms"));
    if(auto lease=static_cast<std::shared_ptr<std::atomic<bool>>*>(calldata_ptr(cd,"lifetime"))) c->lifetime=*lease;
    c->drawing_enabled=calldata_bool(cd,"enabled");
    c->invalidated=c->invalidated || calldata_bool(cd,"invalidate");
    if(!c->drawing_enabled || c->invalidated) c->clear_frame();
}
void child_measurement(void *opaque,calldata_t *cd) {
    // Own procedure, called synchronously on the graphics thread. Copy ownership;
    // never retain a pointer into the parent or the caller's calldata.
    auto shared=static_cast<std::shared_ptr<Diagnostics>*>(calldata_ptr(cd,"session"));
    auto c=static_cast<Child*>(opaque);
    if(auto work=static_cast<std::shared_ptr<CaptureWorkBudget>*>(calldata_ptr(cd,"work"))) c->work=*work;
    if(shared) c->measurement=*shared;
    auto count=static_cast<std::shared_ptr<std::atomic<size_t>>*>(calldata_ptr(cd,"live_children"));
    if(count && !c->live_children) {
        c->live_children=*count;
        c->live_children->fetch_add(1,std::memory_order_relaxed);
    }
}
// OBS has already stopped/rebuilt its shared WGC dispatcher at this point.
// A closed HWND can fail that rebuild, leaving an inactive object in upstream's
// capture list. Remove it before another video reset stops the list again:
// the reviewed backend's device-loss release assumes a non-null frame pool.
// Normal hide/close still uses ReleaseDelay; no private object fields are read.
void child_video_reset(void *opaque,calldata_t*) {
    auto c=static_cast<Child*>(opaque);
    if(c->capture && !c->api->active(c->capture)) c->close_wgc();
    if(!c->capture) { c->policy.reset(); c->geometry_compatibility=false; c->next_retry=0; }
}
void video_reset(void*,calldata_t*) {
    // Synchronous dispatch ensures reset callers cannot issue the next reset
    // before cleanup completes. No source-enumeration lock is held during Close.
    obs_queue_task(OBS_TASK_GRAPHICS,[](void*) {
        std::vector<obs_source_t*> children;
        obs_enum_all_sources([](void *opaque,obs_source_t *source) {
            if(std::strcmp(obs_source_get_id(source),child_id)==0)
                if(auto ref=obs_source_get_ref(source)) static_cast<std::vector<obs_source_t*>*>(opaque)->push_back(ref);
            return true;
        },&children);
        for(auto child:children) {
            calldata_t cd{};
            proc_handler_call(obs_source_get_proc_handler(child),"after_video_reset",&cd);
            calldata_free(&cd); obs_source_release(child);
        }
    },nullptr,true);
}
void child_frame(void *opaque,calldata_t *cd) {
    auto c=static_cast<Child*>(opaque);
    MeasuredCall timing{c->measurement,Diagnostics::Geometry};
    c->prepare_frame();
    calldata_set_bool(cd,"ready",c->w && c->h);
    calldata_set_int(cd,"x",c->presented.x); calldata_set_int(cd,"y",c->presented.y);
    calldata_set_int(cd,"w",c->presented.width); calldata_set_int(cd,"h",c->presented.height);
}
void *child_create(obs_data_t *settings,obs_source_t *source) {
    auto c=std::make_unique<Child>(); c->source=source;
    c->hwnd=reinterpret_cast<HWND>(static_cast<uintptr_t>(obs_data_get_int(settings,"hwnd")));
    c->pid=static_cast<DWORD>(obs_data_get_int(settings,"pid"));
    c->force_sdr=obs_data_get_bool(settings,"force_sdr");
    c->policy.begin(obs_data_get_int(settings,"capture_method")==1);
    c->process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,c->pid);
    FILETIME ct{},e{},k{},u{};
    if(!c->process || !GetProcessTimes(c->process,&ct,&e,&k,&u) ||
       ((uint64_t(ct.dwHighDateTime)<<32)|ct.dwLowDateTime)!=static_cast<uint64_t>(obs_data_get_int(settings,"created"))) return nullptr;
    proc_handler_add(obs_source_get_proc_handler(source),"void set_geometry(int x, int y, int w, int h, int observed_ms, ptr lifetime, bool enabled, bool invalidate)",child_geometry,c.get());
    proc_handler_add(obs_source_get_proc_handler(source),"void get_capture_status(out int geometry_age_ms, out bool drawing_enabled, out bool invalidated, out bool compatibility, out bool compatibility_cached, out string status, out bool backend_active, out int backend_width, out int backend_height, out int color_space)",child_status,c.get());
    proc_handler_add(obs_source_get_proc_handler(source),"void get_frame(out bool ready, out int x, out int y, out int w, out int h)",child_frame,c.get());
    proc_handler_add(obs_source_get_proc_handler(source),"void after_video_reset()",child_video_reset,c.get());
    proc_handler_add(obs_source_get_proc_handler(source),"void set_measurement(ptr session, ptr live_children, ptr work)",child_measurement,c.get());
    return c.release();
}
void child_destroy(void *opaque) {
    // Graphics task affinity is required; holding the graphics context for the
    // whole destructor is not. WGC and GDI resources have different owners.
    obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){ delete static_cast<Child*>(p); },opaque,false);
}
void child_tick(void *opaque,float) {
    auto c=static_cast<Child*>(opaque); DpiScope dpi;
    const auto now=GetTickCount64();
    // No Close here: this tick precedes OBS's Windows message pump. Closing a
    // just-hidden/destroyed window here raced CaptureService's OnWindowClosed.
    // The parent detaches drawing immediately and retains the child briefly.
    if(!c->drawable()) { c->clear_frame(); c->status="窗口暂停绘制"; return; }
    if(c->fallback_release.ready(now) && (!c->capture || !c->work || c->work->begin_close(now,obs_get_video_frame_time()))) c->close_wgc();
    if(!c->capture && c->policy.retry(now)) { c->geometry_compatibility=false; c->next_retry=0; }
    if(!c->policy.uses_compatibility()) {
        bool fallback=false;
        MeasuredCall timing{c->measurement,Diagnostics::WgcTick};
        if(!c->capture && c->api && c->api->available()) {
            if(c->work && !c->work->begin_open(now,obs_get_video_frame_time())) { c->status="等待采集初始化时隙"; return; }
            GraphicsScope graphics(c->measurement);
            if(gs_get_device_type()==GS_DEVICE_DIRECT3D_11) {
                MeasuredCall opening{c->measurement,Diagnostics::WgcOpen};
                SessionProfile profile(open_profile);
                c->capture=c->api->open(c->hwnd,false,c->force_sdr);
                if(c->work) c->work->complete(now,GetTickCount64());
            }
        }
        // WGC cursors stay disabled for the whole session. A single SDK cursor
        // image is composed by the parent; no synchronous session-property RPC.
        {
            GraphicsScope graphics(c->measurement);
            const bool active=c->capture && c->api->active(c->capture);
            c->backend_active=active;
            c->backend_width=active?c->api->width(c->capture):0;
            c->backend_height=active?c->api->height(c->capture):0;
            // Status procedures run without the graphics lock. Reuse a value
            // sampled beside the dimensions in the existing graphics scope.
            c->backend_space=active?c->api->color_space(c->capture):GS_CS_SRGB;
            const bool has_texture=active && c->backend_width && c->backend_height;
            c->prepare_wgc_frame(active,c->backend_width,c->backend_height);
            fallback=c->policy.observe(now,active);
            // As soon as the retained WGC texture can no longer be located,
            // prepare the existing HWND-only GDI route in this same tick.
            // Waiting for a second, later stability timer creates a transparent
            // gap after FrameGeometry's grace expires. Keep WGC alive and
            // return when a mappable frame arrives; never Close/reopen here.
            const bool temporary=active && has_texture && !c->w;
            // Resizing may alternate between a mappable WGC image and GDI.
            // Keep the previous GDI image briefly instead of destroying its
            // textures on every successful WGC frame. Only a valid, geometrically
            // mapped image can be reused; this never expands capture scope.
            if(temporary || fallback) c->compatibility_idle.cancel();
            else if(c->compatibility.allocated()) {
                if(!c->compatibility_idle.pending()) c->compatibility_idle.begin(now);
                if(c->compatibility_idle.ready(now)) { c->compatibility.reset(); c->compatibility_idle.cancel(); }
            }
            if(temporary!=c->geometry_compatibility) c->next_retry=0;
            c->geometry_compatibility=temporary;
        }
        if(fallback) {
            // GDI can start immediately; the old WGC object is no longer drawn.
            // Keep ownership until later ticks instead of closing in this one.
            c->fallback_release.begin(now);
        } else c->status=(c->w && c->h)?"WGC 图像可用":"等待 WGC 图像或几何同步";
    }
    if(c->uses_compatibility()) {
        GraphicsScope graphics(c->measurement);
        c->update_compatibility(now);
        c->prepare_frame();
    }
}
enum gs_color_space child_color_space(void *opaque,size_t count,const enum gs_color_space *preferred) {
    auto c=static_cast<Child*>(opaque);
    // GDI has no HDR signal. Let libobs perform any requested conversion;
    // WGC itself can render into each of OBS's supported working spaces.
    if(c->uses_compatibility() || !c->capture) return GS_CS_SRGB;
    const auto captured=c->api->color_space(c->capture);
    for(size_t i=0;i<count;++i) if(preferred[i]==captured) return captured;
    return count?preferred[count-1]:captured;
}
void child_render(void *opaque,gs_effect_t*) {
    auto c=static_cast<Child*>(opaque);
    if(!c->w || !c->h || !c->drawable()) return;
    if(c->uses_compatibility()) c->compatibility.render();
    else if(c->capture && c->api->active(c->capture) && c->api->width(c->capture)==c->w && c->api->height(c->capture)==c->h)
        { MeasuredCall drawing{c->measurement,Diagnostics::WgcDraw}; c->api->render(c->capture); }
}
constexpr size_t max_drawn_windows=32, max_held_windows=64;
struct Entry {
    obs_source_t *source{}; obs_sceneitem_t *item{}; WindowIdentity identity{}; ReleaseDelay idle;
    Rect sent_geometry{}; uint64_t sent_ms=0; bool geometry_sent=false,sent_enabled=false;
    std::shared_ptr<std::atomic<bool>> sent_lifetime;
    bool gate_known=false,invalidation_sent=false,presentation_valid=false;
    std::optional<Layout> presentation;
    size_t snapshot_index=~size_t(0);
};
struct RetiredSource { obs_source_t *source{}; ReleaseDelay release; };
void set_window_geometry(Entry &entry,const Window &w,bool enabled=true) {
    enabled=enabled && w.visible;
    const auto &r=entry.sent_geometry;
    if(entry.geometry_sent && entry.sent_enabled==enabled && entry.sent_ms==w.observed_ms &&
       entry.sent_lifetime==w.lifetime && r.x==w.rect.x && r.y==w.rect.y &&
       r.width==w.rect.width && r.height==w.rect.height) return;
    entry.geometry_sent=true; entry.sent_enabled=enabled; entry.sent_ms=w.observed_ms;
    entry.sent_geometry=w.rect; entry.sent_lifetime=w.lifetime;
    entry.gate_known=true;
    uint8_t fields[512]; calldata_t cd; calldata_init_fixed(&cd,fields,sizeof(fields));
    calldata_set_bool(&cd,"enabled",enabled);
    calldata_set_int(&cd,"x",w.rect.x); calldata_set_int(&cd,"y",w.rect.y);
    calldata_set_int(&cd,"w",w.rect.width); calldata_set_int(&cd,"h",w.rect.height);
    calldata_set_int(&cd,"observed_ms",int64_t(w.observed_ms));
    auto lifetime=w.lifetime; calldata_set_ptr(&cd,"lifetime",&lifetime);
    proc_handler_call(obs_source_get_proc_handler(entry.source),"set_geometry",&cd); calldata_free(&cd);
}

void set_window_gate(Entry &entry,bool enabled,bool invalidate=false) {
    entry.geometry_sent=false;
    if(entry.source && (!entry.gate_known || entry.sent_enabled!=enabled || (invalidate && !entry.invalidation_sent))) {
        uint8_t fields[128]; calldata_t cd; calldata_init_fixed(&cd,fields,sizeof(fields));
        calldata_set_bool(&cd,"enabled",enabled); calldata_set_bool(&cd,"invalidate",invalidate);
        proc_handler_call(obs_source_get_proc_handler(entry.source),"set_geometry",&cd); calldata_free(&cd);
        entry.gate_known=true; entry.sent_enabled=enabled; entry.invalidation_sent|=invalidate;
    }
}
void gate(Entry &entry,bool enabled,bool invalidate=false) {
    set_window_gate(entry,enabled,invalidate);
    if(!enabled && entry.item) { obs_sceneitem_remove(entry.item); entry.item=nullptr; entry.presentation_valid=false; }
}
struct Parent {
    obs_source_t *source; Tracker tracker;
    obs_scene_t *scene{}; gs_texrender_t *target{}; Rect display{};
    CursorTextures cursor_texture; std::shared_ptr<const CursorImage> cursor_image;
    // Direct native scene rendering for one consumer; a GPU cache only when
    // repeated draws justify it. All state belongs to OBS's graphics thread.
    CompositionPolicy composition_policy;
    std::shared_ptr<const Snapshot> layout_snapshot,frame_snapshot;
    uint32_t presentation_width=0,presentation_height=0;
    uint32_t layout_width=0,layout_height=0;
    bool layout_enabled=false,layout_pending=true;
    uint64_t layout_batches=0; size_t layout_live_children=0;
    bool target_valid=false;
    enum gs_color_space target_space=GS_CS_SRGB;
    uint32_t target_width=0,target_height=0;
    uint64_t compositions=0,cache_hits=0;
    ReleaseDelay target_idle;
    Rect viewport() const {
        // Output clipping cannot make off-output windows visible. Avoid starting
        // capture for pixels that OBS will discard, without changing the display
        // origin, physical scale, application audio or global video settings.
        auto region=display;
        region.width=std::min<int64_t>(region.width,width.load());
        region.height=std::min<int64_t>(region.height,height.load());
        return region;
    }
    uint64_t target_bytes() const { return target?uint64_t(target_width)*target_height*(gs_texrender_get_format(target)==GS_RGBA16F?8:4):0; }
    std::shared_ptr<CaptureWorkBudget> work=std::make_shared<CaptureWorkBudget>();
    std::unique_ptr<AudioRouter> audio;
    std::map<HWND,Entry> entries;
    std::vector<RetiredSource> retired;
    std::shared_ptr<std::atomic<size_t>> live_children=std::make_shared<std::atomic<size_t>>(0);
    std::atomic<uint32_t> width{1920},height{1080};
    std::mutex settings_mutex; Target config; std::string selection_token;
    std::string diagnostics="请选择主窗口；显示器默认自动选择";
    std::shared_ptr<Diagnostics> measurement=std::make_shared<Diagnostics>();
    OutputDiagnostics output_measurement{measurement};
    std::atomic<bool> status_requested{true};
    bool released_this_tick=false;
    std::shared_ptr<std::atomic<bool>> warning_pending=std::make_shared<std::atomic<bool>>(false);
    bool pending_clear=false, capture_cursor=false, force_compatibility=false, force_sdr=false;
    uint64_t preferred_diagnostic_interval=5000,preferred_diagnostic_duration=0;
    uint64_t render_count=0, last_status=0, last_warning=GetTickCount64();
    explicit Parent(obs_source_t *s):source(s) {
        diagnostics=std::string(AMWC_BUILD_ID)+"；"+video_backend->diagnostic()+"；请选择主窗口；显示器默认自动选择";
        scene=obs_scene_create_private("应用多窗口捕获：私有视频场景");
        if(!scene) throw std::runtime_error("private scene creation failed");
        if(!obs_source_add_active_child(source,obs_scene_get_source(scene))) { obs_scene_release(scene); scene=nullptr; throw std::runtime_error("private scene activation failed"); }
        try { audio=std::make_unique<AudioRouter>(source); }
        catch(...) { obs_source_remove_active_child(source,obs_scene_get_source(scene)); obs_scene_release(scene); scene=nullptr; throw; }
    }
    // All mutations below run on the graphics thread, except final destruction
    // after OBS has released the parent. Retired records own only child refs;
    // no callback borrows a Parent pointer and no helper thread calls WGC.
    void retire(Entry &entry,uint64_t now) {
        gate(entry,false,true);
        if(entry.source) {
            RetiredSource old; old.source=entry.source; old.release.begin(now);
            retired.push_back(old); entry.source=nullptr;
        }
    }
    void clear() { const auto now=GetTickCount64(); for(auto &[h,e]:entries) { (void)h; retire(e,now); } entries.clear(); }
    void reap(uint64_t now) {
        released_this_tick=false;
        // Bound recovery work per parent tick, never catch up a whole batch of
        // expired sessions at once. The existing 64-source cap still applies.
        for(auto it=retired.begin();it!=retired.end();++it) {
            if(it->release.ready(now)) { obs_source_release(it->source); retired.erase(it); released_this_tick=true; break; }
        }
    }
    ~Parent() {
        if(measurement->deadline()) blog(LOG_INFO,"[amwc-diagnostic] stopped: source destroyed");
        output_measurement.stop(); tracker.stop_tracking();
        audio.reset();
        if(scene) obs_source_remove_active_child(source,obs_scene_get_source(scene));
        // The parent/source can now die. The graphics task owns all remaining
        // video refs, never accesses the parent, and gates children on their own
        // thread before release. Final deletion cannot defer into future ticks.
        struct Cleanup {
            std::map<HWND,Entry> entries;
            std::vector<RetiredSource> retired;
            obs_scene_t *scene; gs_texrender_t *target; CursorTextures cursor_texture;
        };
        auto cleanup=new Cleanup{std::move(entries),std::move(retired),scene,target,cursor_texture};
        obs_queue_task(OBS_TASK_GRAPHICS,[](void *opaque) {
            std::unique_ptr<Cleanup> owned(static_cast<Cleanup*>(opaque));
            for(auto &[hwnd,entry]:owned->entries) { (void)hwnd; gate(entry,false,true); obs_source_release(entry.source); }
            for(auto &old:owned->retired) obs_source_release(old.source);
            if(owned->scene) obs_scene_release(owned->scene);
            { GraphicsScope graphics; gs_texrender_destroy(owned->target); owned->cursor_texture.reset(); }
        },cleanup,false);
    }
};
std::string token(const Window &w) { return std::to_string(reinterpret_cast<uintptr_t>(w.hwnd))+":"+std::to_string(w.process.pid)+":"+std::to_string(w.process.created); }
// Selection values are runtime identities, not search terms. Validate the one
// selected HWND instead of re-enumerating unrelated windows from a modified
// callback (OBS also invokes that callback while opening the properties page).
bool inspect_selection(const std::string &selected,Window &window) {
    const auto colon=selected.find(':');
    if(colon==std::string::npos) return false;
    uintptr_t handle=0;
    const auto parsed=std::from_chars(selected.data(),selected.data()+colon,handle);
    return parsed.ec==std::errc{} && parsed.ptr==selected.data()+colon &&
        inspect_identity(reinterpret_cast<HWND>(handle),window) && token(window)==selected;
}
void update(void *opaque,obs_data_t *settings) {
    auto p=static_cast<Parent*>(opaque); if(!p) return;
    std::unique_lock lock(p->settings_mutex); Target cfg=p->config;
    const bool by_rule=obs_data_get_int(settings,"target_mode")==1;
    std::string selected=obs_data_get_string(settings,"target_runtime");
    if(by_rule) {
        cfg.hwnd=nullptr; cfg.process={};
        cfg.path=wide(obs_data_get_string(settings,"path")); cfg.window_class=wide(obs_data_get_string(settings,"window_class")); cfg.title=wide(obs_data_get_string(settings,"title"));
    } else if((obs_data_has_user_value(settings,"target_runtime") && selected!=p->selection_token) || p->config.matching) {
        p->selection_token=selected; cfg.hwnd=nullptr; cfg.process={};
        cfg.path.clear(); cfg.window_class.clear(); cfg.title.clear();
        Window w;
        if(inspect_selection(selected,w)) {
            cfg.hwnd=w.hwnd; cfg.process=w.process; cfg.path=w.path; cfg.window_class=w.window_class; cfg.title=w.title;
        }
    } else if(!cfg.hwnd) {
        cfg.path=wide(obs_data_get_string(settings,"path")); cfg.window_class=wide(obs_data_get_string(settings,"window_class")); cfg.title=wide(obs_data_get_string(settings,"title"));
    }
    cfg.matching=by_rule;
    cfg.priority=static_cast<MatchPriority>(std::clamp<int64_t>(obs_data_get_int(settings,"match_priority"),0,2));
    cfg.descendants=obs_data_get_int(settings,"scope")==1;
    cfg.reconnect=obs_data_get_bool(settings,"reconnect"); cfg.monitor=wide(obs_data_get_string(settings,"monitor"));
    p->preferred_diagnostic_interval=uint64_t(std::clamp<int64_t>(obs_data_get_int(settings,"diagnostic_interval"),1,60))*1000;
    p->preferred_diagnostic_duration=uint64_t(std::clamp<int64_t>(obs_data_get_int(settings,"diagnostic_duration"),0,240))*60000;
    const bool identity_changed=!same_target_request(cfg,p->config);
    AudioControls ac;
    ac.enabled=obs_data_get_bool(settings,"audio_enabled");
    ac.include_tree=obs_data_get_int(settings,"audio_scope")==1;
    const bool cursor=obs_data_get_bool(settings,"capture_cursor");
    const bool force_compatibility=obs_data_get_int(settings,"capture_method")==1;
    const bool force_sdr=obs_data_get_bool(settings,"force_sdr");
    const bool layout_changed=force_sdr!=p->force_sdr || force_compatibility!=p->force_compatibility || identity_changed;
    p->capture_cursor=cursor; p->force_compatibility=force_compatibility; p->force_sdr=force_sdr;
    p->config=cfg; p->pending_clear=p->pending_clear || layout_changed; p->tracker.configure(cfg);
    obs_data_set_string(settings,"path",utf8(cfg.path).c_str()); obs_data_set_string(settings,"window_class",utf8(cfg.window_class).c_str()); obs_data_set_string(settings,"title",utf8(cfg.title).c_str());
    // VIDEO-source updates are serialized with tick by libobs (creation is
    // before publication). Audio state has that same owner. OBS emits synchronous
    // source/scene signals here; a subscriber may reopen this source's properties.
    // Never invoke that code while holding our UI/settings lock.
    lock.unlock();
    if(identity_changed) p->audio->clear();
    p->audio->configure(ac);
}
void save(void*,obs_data_t *settings) { obs_data_unset_user_value(settings,"target_runtime"); }
void video_state(void *opaque,calldata_t *cd);
void *create(obs_data_t *settings,obs_source_t *source) {
    try { auto p=std::make_unique<Parent>(source); update(p.get(),settings);
        proc_handler_add(obs_source_get_proc_handler(source),"void get_video_state(out int compositions, out int cache_hits, out int target_bytes, out int target_space, out int layout_batches)",video_state,p.get());
        return p.release(); }
    catch(const std::exception &e) { blog(LOG_ERROR,"[amwc] create failed: %s",e.what()); return nullptr; }
}
void destroy(void *opaque) { delete static_cast<Parent*>(opaque); }
struct Batch { Parent *parent; std::shared_ptr<const Snapshot> snapshot; bool enabled; bool force_compatibility=false,collect_status=false,force_sdr=false; size_t eligible=0,ready=0,limited=0,compatible=0,created=0,pending=0,hdr=0,clipped=0,stale=0; std::set<std::string> failures; };
// Reuse the same immutable-snapshot index in layout and rendering.
void index_snapshot(Parent *p,const std::shared_ptr<const Snapshot> &latest) {
    if(p->frame_snapshot!=latest) {
        for(auto &[hwnd,entry]:p->entries) { (void)hwnd; entry.snapshot_index=~size_t(0); }
        for(size_t i=0;i<latest->windows.size();++i) {
            const auto &w=latest->windows[i]; auto entry=p->entries.find(w.hwnd);
            if(entry!=p->entries.end() && entry->second.identity==WindowIdentity{reinterpret_cast<uintptr_t>(w.hwnd),w.process,w.generation})
                entry->second.snapshot_index=i;
        }
        p->frame_snapshot=latest; // owns the immutable lookup for every cached index
    }
}
void layout_batch(void *opaque,obs_scene_t*) {
    auto &b=*static_cast<Batch*>(opaque); auto p=b.parent;
    std::set<HWND> retained;
    p->display=b.snapshot->monitor;
    const auto viewport=p->viewport(); // Shared by every window in this batch.
    DpiScope dpi; const auto now=GetTickCount64();
    index_snapshot(p,b.snapshot);
    // Validate every retained identity, including hidden ones. A destroyed HWND
    // must start a fresh retirement grace period, not inherit an almost-expired
    // hide timer; a new generation must never reactivate the old capture.
    for(auto it=p->entries.begin();it!=p->entries.end();) {
        const auto &id=it->second.identity; DWORD pid=0;
        bool same=b.snapshot->identity_valid && IsWindow(it->first) &&
            GetWindowThreadProcessId(it->first,&pid) && pid==id.process.pid;
        if(same) same=it->second.snapshot_index<b.snapshot->windows.size();
        if(!same) { p->retire(it->second,now); it=p->entries.erase(it); }
        else ++it;
    }
    if(b.enabled && b.snapshot->identity_valid && b.snapshot->monitor_valid) {
        // EnumWindows order is top first. Scene position 0 is bottom.
        int order=0;
        for(auto it=b.snapshot->windows.rbegin();it!=b.snapshot->windows.rend();++it) {
            auto &w=*it; if(!w.visible || !w.lifetime || !w.lifetime->load()) continue;
            // Delayed geometry is diagnostic only: do not detach the item,
            // start the idle release timer, or reopen an otherwise valid HWND.
            if(now>=w.observed_ms && now-w.observed_ms>1500) ++b.stale;
            auto geometry=monitor_layout(w.rect,viewport,true); if(!geometry) { ++b.clipped; continue; }
            ++b.eligible; if(retained.size()>=max_drawn_windows) { ++b.limited; continue; }
            WindowIdentity identity{reinterpret_cast<uintptr_t>(w.hwnd),w.process,w.generation};
            auto found=p->entries.find(w.hwnd);
            if(found!=p->entries.end() && !(found->second.identity==identity)) {
                p->retire(found->second,now); p->entries.erase(found);
            }
            if(!p->entries.count(w.hwnd)) {
                if(p->live_children->load(std::memory_order_relaxed)>=max_held_windows) { ++b.limited; continue; }
                if(b.created) { ++b.pending; continue; }
                ++b.created;
            }
            auto &entry=p->entries[w.hwnd]; entry.idle.cancel();
            if(!entry.source) {
                auto s=obs_data_create(); obs_data_set_int(s,"hwnd",static_cast<int64_t>(reinterpret_cast<uintptr_t>(w.hwnd)));
                obs_data_set_int(s,"capture_method",b.force_compatibility?1:0);
                obs_data_set_bool(s,"force_sdr",b.force_sdr);
                obs_data_set_int(s,"pid",w.process.pid); obs_data_set_int(s,"created",static_cast<int64_t>(w.process.created));
                entry.source=obs_source_create_private(child_id,"应用窗口：精确 HWND",s); obs_data_release(s);
                if(!entry.source) { p->entries.erase(w.hwnd); continue; }
                entry.identity=identity; p->frame_snapshot.reset();
                calldata_t measurement{}; calldata_set_ptr(&measurement,"session",&p->measurement);
                calldata_set_ptr(&measurement,"live_children",&p->live_children);
                calldata_set_ptr(&measurement,"work",&p->work);
                proc_handler_call(obs_source_get_proc_handler(entry.source),"set_measurement",&measurement); calldata_free(&measurement);
            }
            if(!entry.item) {
                entry.item=obs_scene_add(p->scene,entry.source);
                if(!entry.item) { p->retire(entry,now); p->entries.erase(w.hwnd); continue; }
                entry.presentation_valid=false;
                // OBS initializes top-left/unit transforms. Its setters still
                // recalculate and emit signals for unchanged values; verify via
                // public getters so differing host defaults remain supported.
                if(obs_sceneitem_get_alignment(entry.item)!=(OBS_ALIGN_LEFT|OBS_ALIGN_TOP))
                    obs_sceneitem_set_alignment(entry.item,OBS_ALIGN_LEFT|OBS_ALIGN_TOP);
                vec2 scale{}; obs_sceneitem_get_scale(entry.item,&scale);
                if(scale.x!=1.0f || scale.y!=1.0f) {
                    const vec2 unit{1,1}; obs_sceneitem_set_scale(entry.item,&unit);
                }
            }
            retained.insert(w.hwnd);
            set_window_geometry(entry,w);
            // The setter detaches/reattaches and emits reorder even when unchanged.
            if(obs_sceneitem_get_order_position(entry.item)!=order) obs_sceneitem_set_order_position(entry.item,order);
            ++order;
            if(!b.collect_status) continue;
            const bool ready=obs_source_get_width(entry.source) && obs_source_get_height(entry.source);
            if(ready) ++b.ready;
            calldata_t state{};
            proc_handler_call(obs_source_get_proc_handler(entry.source),"get_capture_status",&state);
            if(calldata_bool(&state,"compatibility")) ++b.compatible;
            const auto space=calldata_int(&state,"color_space");
            if(ready && (space==GS_CS_709_EXTENDED || space==GS_CS_709_SCRGB)) ++b.hdr;
            const char *reason=calldata_string(&state,"status");
            if(!ready && reason && *reason && b.failures.size()<3) b.failures.insert(reason);
            calldata_free(&state);
        }
    }
    for(auto it=p->entries.begin();it!=p->entries.end();) {
        auto &entry=it->second;
        if(retained.count(it->first)) { ++it; continue; }
        gate(entry,false);
        if(!entry.idle.pending()) entry.idle.begin(now);
        if(!p->released_this_tick && entry.idle.ready(now)) {
            // It has already spent the grace period detached from the scene.
            gate(entry,false,true); obs_source_release(entry.source); it=p->entries.erase(it); p->released_this_tick=true;
        } else ++it;
    }
}
void tick(void *opaque,float) {
    auto p=static_cast<Parent*>(opaque);
    p->composition_policy.tick();
    p->target_valid=false;
    const auto now=GetTickCount64(); p->measurement->expire(now);
    if(p->target && !p->composition_policy.retain(now)) {
        GraphicsScope graphics(p->measurement); gs_texrender_destroy(p->target); p->target=nullptr;
        p->target_width=p->target_height=0;
    }
    if(obs_source_showing(p->source)) p->target_idle.cancel();
    else {
        if(!p->target_idle.pending()) p->target_idle.begin(now);
        if(p->target && p->target_idle.ready(now)) {
            GraphicsScope graphics(p->measurement); gs_texrender_destroy(p->target); p->target=nullptr;
            p->target_width=p->target_height=0;
        }
    }
    const bool sample=p->measurement->sample_due(now);
    bool reset=false,cursor=false,force_compatibility=false,force_sdr=false; { std::lock_guard lock(p->settings_mutex); reset=p->pending_clear; p->pending_clear=false; cursor=p->capture_cursor; force_compatibility=p->force_compatibility; force_sdr=p->force_sdr; }
    if(!cursor && p->cursor_texture.color) { GraphicsScope graphics; p->cursor_texture.reset(); p->cursor_image.reset(); }
    if(reset) p->clear();
    p->reap(GetTickCount64());
    obs_video_info video{};
    bool size_valid=obs_get_video_info(&video) && video.base_width>0 && video.base_height>0 && video.base_width<=8192 && video.base_height<=8192;
    p->work->tick(now,video.fps_num?uint64_t(video.fps_den)*1000/video.fps_num:0);
    if(size_valid) { p->width=video.base_width; p->height=video.base_height; } else { p->width=0; p->height=0; }
    // update and tick share the video thread. The immutable tracker snapshot is
    // independently synchronized; audio reconciliation may emit synchronous OBS
    // signals, so it must run outside settings_mutex.
    auto snap=p->tracker.snapshot_shared();
    { MeasuredCall audio_timing{p->measurement,Diagnostics::AudioReconcile}; p->audio->reconcile(snap->audio_lease); }
    const bool requested=p->status_requested.exchange(false);
    const bool collect_status=sample || reset || requested || !p->last_status || now-p->last_status>=5000;
    Batch batch{p,std::move(snap),obs_source_showing(p->source) && size_valid,force_compatibility,collect_status,force_sdr};
    p->tracker.enable_cursor(cursor && batch.enabled);
    // Tick and render share the graphics thread. Add/remove use OBS's own item
    // locks; do not hold a scene lock across source creation or window queries.
    // The visible transforms are still committed atomically in render.
    // An immutable snapshot is reused until a window/monitor update arrives.
    // Pending creation/retirement continues at OBS cadence; child identity and
    // visibility gates still run each frame, even if the worker is delayed.
    // A grace timer needs only a cheap readiness check, not a complete layout
    // on every video frame. Re-enter layout when retirement becomes due so its
    // current identity/show checks still precede releasing an idle child.
    const bool idle_due=std::any_of(p->entries.begin(),p->entries.end(),[&](auto &entry){return entry.second.idle.ready(now);});
    const bool slot_freed=p->live_children->load(std::memory_order_relaxed)<p->layout_live_children;
    if(reset || collect_status || p->layout_pending || idle_due || slot_freed || p->layout_snapshot!=batch.snapshot ||
       p->layout_enabled!=batch.enabled || p->layout_width!=p->width || p->layout_height!=p->height) {
        MeasuredCall timing{p->measurement,Diagnostics::Layout};
        layout_batch(&batch,p->scene); ++p->layout_batches;
        p->layout_snapshot=batch.snapshot; p->layout_enabled=batch.enabled;
        p->layout_width=p->width; p->layout_height=p->height;
        p->layout_pending=batch.created || batch.pending;
        // Queued OBS destruction can retain a slot after our ref is gone. Its
        // actual count drop wakes capacity-limited creation without busy layout.
        p->layout_live_children=p->live_children->load(std::memory_order_relaxed);
    }
    if(!collect_status) return;
    p->last_status=now;
    std::ostringstream text;
    text<<AMWC_BUILD_ID<<"；"<<video_backend->diagnostic()<<"；"<<batch.snapshot->status<<"；发现 "<<batch.snapshot->windows.size()<<"，符合条件 "<<batch.eligible<<"，有图像 "<<batch.ready;
    text<<"；HDR 输入 "<<batch.hdr<<"；兼容捕获（SDR） "<<batch.compatible<<"；WGC "<<(force_sdr?"强制 SDR":"自动 SDR/HDR");
    for(const auto &reason:batch.failures) text<<"；"<<reason;
    text<<"；鼠标光标"<<(cursor?"开启（鼠标所在合格窗口）":"关闭");
    if(!size_valid) text<<"；OBS 基础尺寸超出本版本 1–8192 像素边界，停止视频输出";
    if(batch.limited) text<<"；达到绘制/暂存上限（32/64），暂缺窗口 "<<batch.limited;
    if(batch.clipped) text<<"；位于输出范围之外 "<<batch.clipped;
    if(batch.stale) text<<"；后台窗口信息延迟，沿用最近有效布局 "<<batch.stale;
    if(batch.pending) text<<"；等待创建 "<<batch.pending;
    text<<"；视频子源（含待销毁） "<<p->live_children->load(std::memory_order_relaxed);
    if(batch.eligible>batch.ready) text<<"；部分窗口等待图像或捕获不可用";
    { std::lock_guard lock(p->settings_mutex); text<<"；"<<p->audio->status(); p->diagnostics=text.str(); }
    // At most one pending warning per source. OBS owns and drains the task;
    // a slow log handler must not stall rendering or create an unbounded queue.
    if(!batch.failures.empty() && now-p->last_warning>=60000 && !p->warning_pending->exchange(true)) {
        p->last_warning=now;
        struct Warning { std::shared_ptr<std::atomic<bool>> pending; unsigned eligible,ready,compatible; std::string reason; };
        auto warning=new Warning{p->warning_pending,unsigned(batch.eligible),unsigned(batch.ready),unsigned(batch.compatible),*batch.failures.begin()};
        obs_queue_task(OBS_TASK_DESTROY,[](void *opaque) {
            std::unique_ptr<Warning> w(static_cast<Warning*>(opaque));
            blog(LOG_WARNING,"[amwc] video waiting/unavailable: eligible=%u ready=%u compatible=%u; %s",w->eligible,w->ready,w->compatible,w->reason.c_str());
            w->pending->store(false);
        },warning,false);
    }
    if(sample) {
        const auto timings=p->measurement->take();
        p->output_measurement.publish({now,p->render_count,unsigned(batch.snapshot->windows.size()),unsigned(batch.eligible),unsigned(batch.ready),unsigned(batch.compatible),obs_get_average_frame_time_ns(),obs_get_lagged_frames(),video_output_get_skipped_frames(obs_get_video()),timings,batch.snapshot->published_ms,batch.snapshot->event_overflows,obs_source_showing(p->source),obs_source_active(p->source),video.base_width,video.base_height,video.output_width,video.output_height,video.fps_num,video.fps_den,GetCurrentThreadId(),p->compositions,p->cache_hits,p->target_bytes(),int(video.output_format),int(video.colorspace),int(video.range)});
    }
}
// Called under the graphics context after all source ticks, regardless of the
// parent/child tick order. Only OBS scene transforms are updated here; capture
// initialization/destruction stays in tick/destroy callbacks.
struct Presentation {
    struct Frame { Entry *entry{}; std::optional<Layout> layout; };
    std::array<Frame,max_drawn_windows> frames{}; size_t count=0;
};
void present_frames(void *opaque,obs_scene_t*) {
    auto &batch=*static_cast<Presentation*>(opaque);
    for(size_t n=0;n<batch.count;++n) {
        const auto &frame=batch.frames[n]; const auto &layout=frame.layout;
        auto &entry=*frame.entry; auto item=entry.item;
        entry.presentation=layout; entry.presentation_valid=true;
        obs_sceneitem_set_visible(item,layout.has_value());
        if(!layout) continue;
        vec2 pos{float(layout->x),float(layout->y)},previous{};
        obs_sceneitem_get_pos(item,&previous);
        if(pos.x!=previous.x || pos.y!=previous.y) obs_sceneitem_set_pos(item,&pos);
        // OBS relative scene coordinates can change the effective scale when
        // the user changes the global base canvas. Retain physical pixels.
        vec2 scale{}; obs_sceneitem_get_scale(item,&scale);
        if(scale.x!=1.0f || scale.y!=1.0f) {
            const vec2 unit{1,1}; obs_sceneitem_set_scale(item,&unit);
        }
        obs_sceneitem_crop crop{};
        crop.left=int(layout->crop_left); crop.top=int(layout->crop_top);
        crop.right=int(layout->crop_right); crop.bottom=int(layout->crop_bottom);
        obs_sceneitem_crop previous_crop{}; obs_sceneitem_get_crop(item,&previous_crop);
        if(crop.left!=previous_crop.left || crop.top!=previous_crop.top || crop.right!=previous_crop.right || crop.bottom!=previous_crop.bottom)
            obs_sceneitem_set_crop(item,&crop);
    }
}
enum gs_color_space parent_color_space(void *opaque,size_t count,const enum gs_color_space *preferred) {
    // Match native scene semantics; libobs performs tone mapping for SDR
    // consumers and PQ/HLG conversion at output. No separate color pipeline.
    auto p=static_cast<Parent*>(opaque);
    return obs_source_get_color_space(obs_scene_get_source(p->scene),count,preferred);
}
void video_state(void *opaque,calldata_t *cd) {
    auto p=static_cast<Parent*>(opaque); // own procedure, graphics-thread caller
    calldata_set_int(cd,"compositions",p->compositions); calldata_set_int(cd,"cache_hits",p->cache_hits);
    calldata_set_int(cd,"target_bytes",p->target_bytes()); calldata_set_int(cd,"target_space",p->target_space);
    calldata_set_int(cd,"layout_batches",p->layout_batches);
}
bool same_presentation(const std::optional<Layout> &a,const std::optional<Layout> &b) {
    if(a.has_value()!=b.has_value()) return false;
    return !a || (a->x==b->x && a->y==b->y && a->crop_left==b->crop_left && a->crop_top==b->crop_top &&
        a->crop_right==b->crop_right && a->crop_bottom==b->crop_bottom);
}
void compose(Parent *p) {
    Presentation batch;
    const bool canvas_changed=p->presentation_width!=p->width || p->presentation_height!=p->height;
    p->presentation_width=p->width; p->presentation_height=p->height;
    // A slow native capture call can occur after the parent tick. Read the
    // newest immutable geometry before composing. A delayed publication
    // keeps its last verified placement; it cannot expire a capture session.
    const auto latest=p->tracker.snapshot_shared();
    index_snapshot(p,latest);
    const bool same_display=latest->monitor_valid && latest->monitor.x==p->display.x && latest->monitor.y==p->display.y &&
        latest->monitor.width==p->display.width && latest->monitor.height==p->display.height;
    const auto cursor=p->capture_cursor?p->tracker.cursor_snapshot():CursorSnapshot{};
    std::optional<Rect> cursor_clip;
    const auto viewport=p->viewport();
    for(auto &[hwnd,entry]:p->entries) {
        (void)hwnd;
        if(!entry.item) continue;
        if(entry.snapshot_index<latest->windows.size())
            set_window_geometry(entry,latest->windows[entry.snapshot_index],latest->identity_valid && same_display);
        else set_window_gate(entry,false);
        // Own fixed-size procedure: reuse stack storage instead of allocating
        // five result fields per window on every rendered frame.
        uint8_t fields[256]; calldata_t cd; calldata_init_fixed(&cd,fields,sizeof(fields));
        proc_handler_call(obs_source_get_proc_handler(entry.source),"get_frame",&cd);
        Rect image{calldata_int(&cd,"x"),calldata_int(&cd,"y"),calldata_int(&cd,"w"),calldata_int(&cd,"h")};
        auto layout=calldata_bool(&cd,"ready")?monitor_layout(image,viewport,true):std::optional<Layout>{};
        calldata_free(&cd);
        if(hwnd==cursor.window && layout && cursor.position.x>=layout->visible.x && cursor.position.y>=layout->visible.y &&
           cursor.position.x<layout->visible.x+layout->visible.width && cursor.position.y<layout->visible.y+layout->visible.height)
            cursor_clip=layout->visible;
        if((canvas_changed || !entry.presentation_valid || !same_presentation(entry.presentation,layout)) && batch.count<batch.frames.size())
            batch.frames[batch.count++]={&entry,layout};
    }
    if(batch.count) { MeasuredCall scene_timing{p->measurement,Diagnostics::SceneUpdate}; obs_scene_atomic_update(p->scene,present_frames,&batch); }
    gs_blend_state_push(); gs_enable_blending(true);
    obs_source_video_render(obs_scene_get_source(p->scene));
    if(cursor_clip) { MeasuredCall cursor_timing{p->measurement,Diagnostics::CursorDraw};
        render_cursor_image(p->cursor_texture,p->cursor_image,cursor,*cursor_clip,p->display); }
    gs_blend_state_pop();
    ++p->compositions;
}
void render(void *opaque,gs_effect_t*) {
    auto p=static_cast<Parent*>(opaque); auto w=p->width.load(),h=p->height.load(); if(!w || !h) return;
    MeasuredCall timing{p->measurement,Diagnostics::Render};
    // Every child and cursor is already clipped in source-local pixels by
    // OBS scene items. The source size follows OBS's base canvas, so a second
    // full-canvas render target is unnecessary for the usual single draw.
    if(!p->composition_policy.use_cache(GetTickCount64())) {
        compose(p); ++p->render_count; return;
    }
    const auto space=gs_get_color_space();
    const auto format=gs_get_format_from_space(space);
    if(p->target && gs_texrender_get_format(p->target)!=format) {
        gs_texrender_destroy(p->target); p->target=nullptr; p->target_valid=false;
        p->target_width=p->target_height=0;
    }
    if(!p->target) p->target=gs_texrender_create(format,GS_ZS_NONE);
    if(!p->target) return;
    if(!p->target_valid || p->target_space!=space || p->target_width!=w || p->target_height!=h) {
        p->target_valid=false;
        gs_texrender_reset(p->target);
        if(!gs_texrender_begin_with_color_space(p->target,w,h,space)) return;
        vec4 clear{}; gs_clear(GS_CLEAR_COLOR,&clear,0,0);
        gs_ortho(0,static_cast<float>(w),0,static_cast<float>(h),-100,100);
        compose(p);
        gs_texrender_end(p->target);
        p->target_space=space; p->target_width=w; p->target_height=h; p->target_valid=true;
    } else ++p->cache_hits;
    ++p->render_count;
    const bool previous=gs_framebuffer_srgb_enabled(); gs_enable_framebuffer_srgb(true);
    gs_blend_state_push(); gs_blend_function(GS_BLEND_ONE,GS_BLEND_INVSRCALPHA);
    auto texture=gs_texrender_get_texture(p->target); auto effect=obs_get_base_effect(OBS_EFFECT_DEFAULT);
    gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect,"image"),texture);
    while(gs_effect_loop(effect,"Draw")) gs_draw_sprite(texture,0,0,0);
    gs_blend_state_pop(); gs_enable_framebuffer_srgb(previous);
}
void enumerate(void *opaque,obs_source_enum_proc_t callback,void *param) {
    auto p=static_cast<Parent*>(opaque); if(p->scene) callback(p->source,obs_scene_get_source(p->scene),param);
    if(p->audio) callback(p->source,p->audio->scene_source(),param);
}
// OBS renders INFO descriptions as form labels when a long description is
// present. Keep labels short; the body is the wrapped right-hand content.
obs_property_t *info_text(obs_properties_t *props,const char *name,const char *label,const char *body) {
    auto property=obs_properties_add_text(props,name,label,OBS_TEXT_INFO);
    obs_property_set_long_description(property,body);
    obs_property_text_set_info_word_wrap(property,true);
    return property;
}
void diagnostic_properties(obs_properties_t *props,Parent *p) {
    const bool active=p && p->measurement->active(GetTickCount64());
    obs_property_set_enabled(obs_properties_get(props,"diagnostic_start"),p && !active);
    obs_property_set_enabled(obs_properties_get(props,"diagnostic_stop"),active);
    for(auto key:{"diagnostic_interval","diagnostic_duration"}) obs_property_set_enabled(obs_properties_get(props,key),!active);
    obs_property_set_long_description(obs_properties_get(props,"diagnostic_status"),active?
        "详细诊断正在收集；可随时点击停止。CSV 路径见下方，同名前缀最多循环保留四个文件。":
        "日常模式：详细诊断关闭。先选择采样间隔和自动停止时长（0 表示手动停止），再点击开始。每次最多循环保留 4 MiB。");
    const auto path=p?p->output_measurement.last_path():std::string{};
    obs_property_set_long_description(obs_properties_get(props,"diagnostic_file"),path.empty()?"尚未创建详细诊断文件":path.c_str());
}
bool diagnostic_button(obs_properties_t *props,obs_property_t *property,void *opaque) {
    if(auto p=static_cast<Parent*>(opaque)) {
        if(std::strcmp(obs_property_name(property),"diagnostic_start")==0) {
            uint64_t interval,duration;
            { std::lock_guard lock(p->settings_mutex); interval=p->preferred_diagnostic_interval; duration=p->preferred_diagnostic_duration; }
            if(!p->output_measurement.start(interval,duration)) {
                blog(LOG_WARNING,"[amwc-diagnostic] could not create diagnostic file/timer (Win32=%lu)",GetLastError());
            }
        } else { p->output_measurement.stop(); }
        p->status_requested=true;
    }
    diagnostic_properties(props,static_cast<Parent*>(opaque)); return true;
}
bool refresh(obs_properties_t *props,obs_property_t*,void *opaque) {
    auto windows=obs_properties_get(props,"target_runtime"); obs_property_list_clear(windows);
    obs_property_list_add_string(windows,"请选择主窗口","");
    for(auto &w:enumerate_windows()) if(w.visible) {
        auto label=utf8(w.title.empty()?L"（无标题）":w.title)+" [PID "+std::to_string(w.process.pid)+", HWND "+std::to_string(reinterpret_cast<uintptr_t>(w.hwnd))+"]";
        obs_property_list_add_string(windows,label.c_str(),token(w).c_str());
    }
    auto monitors=obs_properties_get(props,"monitor"); obs_property_list_clear(monitors);
    obs_property_list_add_string(monitors,"自动：主窗口所在显示器","");
    for(auto &m:enumerate_monitors()) {
        auto label=utf8(m.device)+" ("+std::to_string(m.rect.x)+","+std::to_string(m.rect.y)+") "+std::to_string(m.rect.width)+"x"+std::to_string(m.rect.height);
        obs_property_list_add_string(monitors,label.c_str(),utf8(m.key).c_str());
    }
    if(auto p=static_cast<Parent*>(opaque)) {
        p->status_requested=true;
        auto settings=obs_source_get_settings(p->source);
        const std::string selected_monitor=obs_data_get_string(settings,"monitor");
        obs_data_release(settings);
        std::string diagnostics;
        { std::lock_guard lock(p->settings_mutex); diagnostics=p->diagnostics; }
        // OBS selects the first combo entry if the saved value is absent.
        // Preserve a disconnected explicit display instead of switching to Auto.
        bool listed=selected_monitor.empty();
        for(size_t i=0;i<obs_property_list_item_count(monitors);++i)
            listed=listed || selected_monitor==obs_property_list_item_string(monitors,i);
        if(!listed) {
            const auto index=obs_property_list_add_string(monitors,"指定显示器不可用（保留选择）",selected_monitor.c_str());
            obs_property_list_item_disable(monitors,index,true);
        }
        auto snapshot=p->tracker.snapshot_shared();
        auto notice=obs_properties_get(props,"window_notice");
        obs_property_set_long_description(notice,snapshot->status.c_str());
        obs_property_text_set_info_type(notice,snapshot->status_warning?OBS_TEXT_INFO_WARNING:OBS_TEXT_INFO_NORMAL);
        obs_property_set_long_description(obs_properties_get(props,"status"),diagnostics.c_str());
    }
    diagnostic_properties(props,static_cast<Parent*>(opaque));
    return true;
}
bool target_properties_changed(obs_properties_t *props,obs_property_t *property,obs_data_t *settings) {
    const bool matching=obs_data_get_int(settings,"target_mode")==1;
    if(property && std::strcmp(obs_property_name(property),"target_runtime")==0 && !matching) {
        const std::string selected=obs_data_get_string(settings,"target_runtime");
        Window w;
        if(inspect_selection(selected,w)) {
            obs_data_set_string(settings,"path",utf8(w.path).c_str()); obs_data_set_string(settings,"window_class",utf8(w.window_class).c_str());
            obs_data_set_string(settings,"title",utf8(w.title).c_str());
        }
    }
    obs_property_set_visible(obs_properties_get(props,"target_runtime"),!matching);
    for(const auto *key:{"path","window_class","title","match_notice"}) obs_property_set_visible(obs_properties_get(props,key),matching);
    obs_property_set_enabled(obs_properties_get(props,"window_class"),obs_data_get_int(settings,"match_priority")!=2);
    return true;
}
obs_properties_t *properties(void *opaque) {
    auto props=obs_properties_create();
    const auto group=[&](const char *name,const char *label) {
        auto content=obs_properties_create();
        obs_properties_add_group(props,name,label,OBS_GROUP_NORMAL,content);
        return content;
    };
    auto target=group("target_settings","应用与主窗口");
    auto mode=obs_properties_add_list(target,"target_mode","获取方式",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(mode,"选择现有窗口",0); obs_property_list_add_int(mode,"按规则匹配（可等待应用启动）",1);
    auto window=obs_properties_add_list(target,"target_runtime","主窗口",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_STRING);
    auto path=obs_properties_add_text(target,"path","可执行文件",OBS_TEXT_DEFAULT);
    obs_property_set_long_description(path,"必填：程序文件名或完整路径。");
    obs_properties_add_text(target,"title","窗口标题",OBS_TEXT_DEFAULT);
    obs_properties_add_text(target,"window_class","窗口类名",OBS_TEXT_DEFAULT);
    auto priority=obs_properties_add_list(target,"match_priority","匹配优先级",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(priority,"精确标题（并满足已填写的类名）",0);
    obs_property_list_add_int(priority,"标题优先，否则同类名",1);
    obs_property_list_add_int(priority,"标题优先，否则同可执行文件",2);
    for(auto property:{mode,window,priority}) obs_property_set_modified_callback(property,target_properties_changed);
    info_text(target,"match_notice","匹配规则","可执行文件始终限制候选范围；多个同优先级候选不自动选择。匹配后固定窗口与进程实例，标题变化不切换。");
    auto scope=obs_properties_add_list(target,"scope","视频应用范围",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(scope,"同进程实例",0); obs_property_list_add_int(scope,"此进程及可验证的后代进程",1);
    obs_properties_add_bool(target,"reconnect","主窗口失效后自动重连");
    obs_properties_add_button2(target,"refresh","刷新窗口、显示器和状态",refresh,opaque);

    auto video=group("video_settings","视频");
    obs_properties_add_list(video,"monitor","显示器",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_STRING);
    info_text(video,"window_notice","窗口状态","请选择主窗口；显示器默认自动选择。");
    obs_properties_add_bool(video,"capture_cursor","采集鼠标光标");
    auto method=obs_properties_add_list(video,"capture_method","捕获方式",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(method,"自动：WGC，失败时兼容捕获",0);
    obs_property_list_add_int(method,"兼容捕获：所有符合条件的窗口",1);
    auto sdr=obs_properties_add_bool(video,"force_sdr","WGC 强制 SDR");
    obs_property_set_long_description(sdr,"默认自动保留 HDR；兼容捕获始终为 SDR。");

    auto audio=group("audio_settings","音频");
    obs_properties_add_bool(audio,"audio_enabled","采集应用音频");
    auto audio_scope=obs_properties_add_list(audio,"audio_scope","音频范围",OBS_COMBO_TYPE_LIST,OBS_COMBO_FORMAT_INT);
    obs_property_list_add_int(audio_scope,"仅所选进程：后端不支持，保持静音",0);
    obs_property_list_add_int(audio_scope,"确认采集所选进程及其全部子进程",1);
    info_text(audio,"audio_notice","音频说明","使用 OBS 内置应用音频源，按主窗口标题、类名和程序名匹配，采集匹配进程及全部子进程；同名实例可能串采，不按显示器过滤。音量、静音在 OBS 混音器控制；音轨、监听和偏移在高级音频属性设置。");

    auto diagnostic=group("diagnostic_settings","状态与诊断");
    info_text(diagnostic,"status","当前状态","等待状态更新");
    obs_properties_add_int(diagnostic,"diagnostic_interval","采样间隔（秒）",1,60,1);
    auto duration=obs_properties_add_int(diagnostic,"diagnostic_duration","停止时长（分钟）",0,240,1);
    obs_property_set_long_description(duration,"0 表示手动停止，收集过程中可以随时停止。");
    info_text(diagnostic,"diagnostic_status","诊断状态","日常模式");
    info_text(diagnostic,"diagnostic_file","文件位置","尚未创建详细诊断文件");
    obs_properties_add_button2(diagnostic,"diagnostic_start","开始详细诊断",diagnostic_button,opaque);
    obs_properties_add_button2(diagnostic,"diagnostic_stop","停止详细诊断",diagnostic_button,opaque);
    refresh(props,nullptr,opaque);
    auto p=static_cast<Parent*>(opaque); auto settings=p?obs_source_get_settings(p->source):obs_data_create();
    target_properties_changed(props,nullptr,settings); obs_data_release(settings); return props;
}
}
bool obs_module_load(void) {
    static_assert(LIBOBS_API_VER==sdk_version,"Use the reviewed OBS development SDK");
    // OBS and the OS loader own public SDK/import compatibility. Do not add a
    // same-major or whole-binary whitelist on top of their loading rules.
    if(auto names=obs_get_profiler_name_store()) {
        open_profile=profile_store_name(names,"amwc_capture_open");
        close_profile=profile_store_name(names,"amwc_capture_close");
    }
    try { video_backend=std::make_shared<VideoBackend>(); }
    catch(const std::exception &e) { blog(LOG_ERROR,"[amwc] capability initialization failed: %s",e.what()); return false; }
    blog(video_backend->available()?LOG_INFO:LOG_WARNING,"[amwc] %s",video_backend->diagnostic().c_str());
    obs_source_info child{}; child.id=child_id; child.type=OBS_SOURCE_TYPE_INPUT;
    child.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_CUSTOM_DRAW|OBS_SOURCE_CAP_DISABLED|OBS_SOURCE_SRGB;
    child.get_name=[](void*){return "AMWC private HWND video";}; child.create=child_create; child.destroy=child_destroy;
    child.video_tick=child_tick; child.video_render=child_render; child.video_get_color_space=child_color_space;
    child.get_width=[](void *p)->uint32_t{return static_cast<Child*>(p)->w.load();};
    child.get_height=[](void *p)->uint32_t{return static_cast<Child*>(p)->h.load();}; obs_register_source(&child);
    blog(LOG_INFO,"[amwc] version " AMWC_BUILD_ID "; SDK " AMWC_OBS_TAG ", runtime %s; application audio uses standard OBS source input and mixer",obs_get_version_string());
    obs_source_info info{}; info.id=source_id; info.type=OBS_SOURCE_TYPE_INPUT;
    info.output_flags=OBS_SOURCE_VIDEO|OBS_SOURCE_AUDIO|OBS_SOURCE_CUSTOM_DRAW|OBS_SOURCE_DO_NOT_DUPLICATE|OBS_SOURCE_SRGB;
    info.get_name=[](void*){return "应用多窗口捕获";}; info.create=create; info.destroy=destroy; info.update=update; info.save=save;
    info.video_tick=tick; info.video_render=render; info.video_get_color_space=parent_color_space; info.get_properties=properties;
    info.get_width=[](void *p)->uint32_t{return static_cast<Parent*>(p)->width.load();};
    info.get_height=[](void *p)->uint32_t{return static_cast<Parent*>(p)->height.load();};
    info.enum_active_sources=enumerate; info.enum_all_sources=enumerate;
    info.get_defaults=[](obs_data_t *s){obs_data_set_default_int(s,"target_mode",0);obs_data_set_default_int(s,"match_priority",0);obs_data_set_default_string(s,"monitor","");obs_data_set_default_bool(s,"capture_cursor",false);obs_data_set_default_int(s,"capture_method",0);obs_data_set_default_bool(s,"force_sdr",false);obs_data_set_default_int(s,"scope",0);
        obs_data_set_default_bool(s,"audio_enabled",true); obs_data_set_default_int(s,"diagnostic_interval",5); obs_data_set_default_int(s,"diagnostic_duration",0);obs_data_set_default_int(s,"audio_scope",0);};
    obs_register_source(&info);
    signal_handler_connect(obs_get_signal_handler(),"video_reset",video_reset,nullptr);
    return true;
}

void obs_module_unload(void) {
    signal_handler_disconnect(obs_get_signal_handler(),"video_reset",video_reset,nullptr);
    video_backend.reset();
}
