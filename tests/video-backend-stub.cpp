// SPDX-License-Identifier: GPL-2.0-or-later
// Deterministic lifecycle double, not a capture implementation or shipping DLL.
#include "windows-tracker.hpp"
#include "video-backend.hpp"
#define AMWC_LIFECYCLE_STUB
#include "lifecycle-stub.hpp"
#include <obs-module.h>
#include <dwmapi.h>
#include <atomic>
namespace {
std::atomic<uint32_t> opened{},closed{},live{},peak{},wrong_thread{},locked_close{},cursor_calls{},locked_cursor{};
std::atomic<std::uintptr_t> failed_window{},frozen_window{};
std::atomic<uint32_t> failure_observed{},failed_closed{},open_attempts{};
std::atomic<std::uintptr_t> empty_window{},late_size_window{};
std::atomic<bool> reject_open{};
std::atomic<uint32_t> burst_delay{},burst_limit{},burst_closed{},burst_peak{};
std::atomic<uint64_t> burst_ms{};
uint64_t burst_frame=0,frame_started=0;
uint32_t frame_closed=0;
struct Capture { HWND hwnd; RECT last{},insets{}; bool failed=false; uint32_t serial=0; };
void thread_check() { if(!obs_in_task_thread(OBS_TASK_GRAPHICS)) ++wrong_thread; }
RECT bounds(void *opaque) {
    if(!opaque) return {};
    auto c=static_cast<Capture*>(opaque);
    if(reinterpret_cast<std::uintptr_t>(c->hwnd)==empty_window.load()) return {};
    if(reinterpret_cast<std::uintptr_t>(c->hwnd)!=frozen_window.load()) {
        amwc::DpiScope dpi; RECT rect{};
        // The real backend returns cached texture dimensions; it does not ask
        // DWM on every width/height read. Fixed-DPI fixture decorations have
        // constant insets. Use USER's rectangle plus the initial insets here,
        // avoiding artificial DWM RPC waits in the synthetic graphics thread.
        if(GetWindowRect(c->hwnd,&rect)) c->last={rect.left+c->insets.left,rect.top+c->insets.top,
            rect.right-c->insets.right,rect.bottom-c->insets.bottom};
    }
    auto r=c->last;
    if(reinterpret_cast<std::uintptr_t>(c->hwnd)==late_size_window.load()) { r.right+=37; r.bottom+=19; }
    return r;
}
}
extern "C" __declspec(dllexport) void amwc_test_capture_stats(CaptureStats *s) {
    *s={opened.load(),closed.load(),live.load(),peak.load(),wrong_thread.load(),locked_close.load(),cursor_calls.load(),locked_cursor.load(),failure_observed.load(),failed_closed.load(),open_attempts.load()};
}
extern "C" __declspec(dllexport) void amwc_test_fail_capture(std::uintptr_t hwnd) { failed_window=hwnd; }
extern "C" __declspec(dllexport) void amwc_test_freeze_size(std::uintptr_t hwnd) { frozen_window=hwnd; }
extern "C" __declspec(dllexport) void amwc_test_empty_frames(std::uintptr_t hwnd) { empty_window=hwnd; }
extern "C" __declspec(dllexport) void amwc_test_reject_open(bool reject) { reject_open=reject; }
// Test control is dispatched to the graphics thread; readers use atomics.
extern "C" __declspec(dllexport) void amwc_test_recovery_burst(uint32_t delay_ms) {
    burst_frame=frame_started=0; frame_closed=0; burst_closed=burst_peak=0; burst_ms=0;
    burst_limit=opened.load(); burst_delay=delay_ms;
}
extern "C" __declspec(dllexport) void amwc_test_recovery_burst_stats(RecoveryBurstStats *s) {
    *s={burst_closed.load(),burst_peak.load(),burst_ms.load()};
}
extern "C" __declspec(dllexport) void amwc_test_late_size(std::uintptr_t hwnd) { late_size_window=hwnd; }
namespace amwc {
struct VideoBackend::Impl {};
VideoBackend::VideoBackend():impl(std::make_unique<Impl>()) {}
VideoBackend::~VideoBackend()=default;
bool VideoBackend::available() const { return true; }
std::string VideoBackend::diagnostic() const { return "SYNTHETIC lifecycle test; no WGC or video proof"; }
void *VideoBackend::open(HWND hwnd,bool cursor,bool) {
    if(cursor) ++cursor_calls;
    thread_check(); ++open_attempts; if(reject_open.load()) return nullptr;
    ++opened; const auto count=++live; if(count>peak) peak=count;
    blog(LOG_INFO,"[lifecycle-stub] open hwnd=%p opened=%u live=%u",hwnd,opened.load(),live.load());
    auto capture=new Capture{hwnd}; capture->serial=opened.load(); RECT rect{};
    if(GetWindowRect(hwnd,&rect) && SUCCEEDED(DwmGetWindowAttribute(hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&capture->last,sizeof(capture->last)))) {
        const auto &frame=capture->last;
        capture->insets={frame.left-rect.left,frame.top-rect.top,rect.right-frame.right,rect.bottom-frame.bottom};
    }
    return capture;
}
void VideoBackend::close(void *opaque) const {
    if(!opaque) return; thread_check(); if(gs_get_context()) ++locked_close;
    const auto c=static_cast<Capture*>(opaque); const auto hwnd=c->hwnd;
    if(c->failed && burst_delay.load() && c->serial<=burst_limit.load()) {
        const auto frame=obs_get_video_frame_time();
        if(frame!=burst_frame) { burst_frame=frame; frame_closed=0; frame_started=GetTickCount64(); }
        Sleep(burst_delay.load()); // Deliberate isolated test fault, never product code.
        ++burst_closed; ++frame_closed;
        burst_peak=std::max(burst_peak.load(),frame_closed);
        burst_ms=std::max(burst_ms.load(),uint64_t(GetTickCount64()-frame_started));
    }
    if(c->failed) ++failed_closed;
    delete static_cast<Capture*>(opaque); ++closed; --live;
    blog(LOG_INFO,"[lifecycle-stub] close hwnd=%p closed=%u live=%u",hwnd,closed.load(),live.load());
}
bool VideoBackend::active(void *opaque) const {
    if(!opaque) return false;
    auto c=static_cast<Capture*>(opaque);
    if(c->failed || reinterpret_cast<std::uintptr_t>(c->hwnd)==failed_window.load() ||
       (burst_delay.load() && c->serial<=burst_limit.load())) {
        if(!c->failed) {
            c->failed=true; ++failure_observed;
            blog(LOG_INFO,"[lifecycle-stub] failure observed hwnd=%p at_ms=%llu",c->hwnd,GetTickCount64());
        }
        return false;
    }
    return IsWindow(c->hwnd)!=FALSE;
}
uint32_t VideoBackend::width(void *opaque) const { auto r=bounds(opaque); return uint32_t(r.right-r.left); }
uint32_t VideoBackend::height(void *opaque) const { auto r=bounds(opaque); return uint32_t(r.bottom-r.top); }
enum gs_color_space VideoBackend::color_space(void*) const {
    if(!gs_get_context()) ++wrong_thread; // Backend getters must stay in their graphics scope.
    return GS_CS_SRGB;
}
void VideoBackend::render(void*) const {} // The synthetic suite makes no pixel claims.
}
