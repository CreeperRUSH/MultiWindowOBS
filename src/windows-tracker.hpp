// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "core/rules.hpp"
#include "core/window-match.hpp"
#include "audio/binding.hpp"
#include "cursor-image.hpp"
#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace amwc {
std::string utf8(const std::wstring &s);
std::wstring wide(const std::string &s);
struct DpiScope {
    DPI_AWARENESS_CONTEXT previous=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() { if(previous) SetThreadDpiAwarenessContext(previous); }
};
struct Window {
    HWND hwnd{}; ProcessInstance process{}; std::uint64_t generation{};
    Rect rect{}; HMONITOR monitor{}; bool visible{}; uint64_t observed_ms=0;
    std::shared_ptr<std::atomic<bool>> lifetime;
    std::wstring title, window_class, path;
};
struct Monitor { HMONITOR handle{}; Rect rect{}; std::wstring device, key; };
std::vector<Window> enumerate_windows(const std::set<DWORD> *processes=nullptr);
std::vector<Monitor> enumerate_monitors();
bool inspect(HWND hwnd, Window &window);
// Identity/selection metadata only; no geometry or DWM calls.
bool inspect_identity(HWND hwnd, Window &window);
struct Target {
    HWND hwnd{}; ProcessInstance process{}; bool descendants=false, reconnect=false;
    std::wstring path, window_class, title, monitor;
    bool matching=false; MatchPriority priority=MatchPriority::Title;
};
inline bool same_target_request(const Target &a,const Target &b) {
    return a.hwnd==b.hwnd && a.process==b.process && a.matching==b.matching && a.priority==b.priority &&
           a.path==b.path && a.window_class==b.window_class && a.title==b.title;
}
struct Snapshot {
    std::vector<Window> windows;
    std::shared_ptr<AudioLease> audio_lease;
    Rect monitor{}; bool identity_valid=false, monitor_valid=false, status_warning=true;
    Target target;
    uint64_t published_ms=0, event_overflows=0;
    std::string status="请选择主窗口；显示器默认自动选择";
};
class Tracker {
public:
    Tracker(); ~Tracker();
    void configure(Target target);
    void stop_tracking();
    void enable_cursor(bool enabled);
    CursorSnapshot cursor_snapshot();
    Snapshot snapshot();
    std::shared_ptr<const Snapshot> snapshot_shared();
private:
    void run();
    static void CALLBACK event(HWINEVENTHOOK,DWORD,HWND,LONG,LONG,DWORD,DWORD);
    std::mutex mutex;
    Target desired;
    std::atomic<bool> cursor_enabled{false};
    CursorSnapshot cursor;
    std::uint64_t revision=0;
    std::shared_ptr<const Snapshot> published=std::make_shared<Snapshot>();
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    HANDLE wake=CreateEventW(nullptr,FALSE,FALSE,nullptr);
    std::thread worker;
    // Event callbacks and these sets belong exclusively to the tracking thread.
    std::map<HWND,bool> changed; // value: title/create metadata must be refreshed
    std::set<HWND> destroyed, tracked_windows;
    std::map<HWND,std::shared_ptr<std::atomic<bool>>> lifetimes;
    bool reorder=false, overflow=false;
    uint64_t event_overflows=0;
    HWND audio_main{};
    std::shared_ptr<AudioLease> live_audio;
    static thread_local Tracker *receiver;
};
}


