// SPDX-License-Identifier: GPL-2.0-or-later
#include "windows-tracker.hpp"
#include <dwmapi.h>
#include <tlhelp32.h>
#include <algorithm>
#include <stdexcept>

namespace amwc {
std::string utf8(const std::wstring &s) {
    int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);
    std::string out(n,'\0'); if(n) WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n,nullptr,nullptr); return out;
}
std::wstring wide(const std::string &s) {
    int n=MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0);
    std::wstring out(n,L'\0'); if(n) MultiByteToWideChar(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n); return out;
}
// Per-reconciliation cache, never a persistent PID cache. Retain each process
// handle for the batch and check that instance is still alive on every reuse;
// a recycled PID cannot borrow the cached creation time or executable path.
class ProcessChecks {
    struct Check { HANDLE handle{}; ProcessInstance identity{}; std::wstring path; bool path_read=false; };
    std::map<DWORD,Check> entries;
public:
    ProcessChecks()=default;
    ProcessChecks(const ProcessChecks&)=delete;
    ProcessChecks& operator=(const ProcessChecks&)=delete;
    ~ProcessChecks() { for(auto &[pid,c]:entries) { (void)pid; if(c.handle) CloseHandle(c.handle); } }
    ProcessInstance instance(DWORD pid,std::wstring *path=nullptr) {
        if(path) path->clear();
        if(!pid) return {};
        auto [it,added]=entries.try_emplace(pid); auto &c=it->second;
        if(added) {
            c.handle=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION|SYNCHRONIZE,FALSE,pid);
            FILETIME creation{},exit{},kernel{},user{};
            if(c.handle && GetProcessTimes(c.handle,&creation,&exit,&kernel,&user))
                c.identity={pid,(std::uint64_t(creation.dwHighDateTime)<<32)|creation.dwLowDateTime};
        }
        if(!c.identity.valid() || WaitForSingleObject(c.handle,0)!=WAIT_TIMEOUT) return {};
        if(path) {
            if(!c.path_read) {
                wchar_t buffer[32768]; DWORD size=32768;
                if(QueryFullProcessImageNameW(c.handle,0,buffer,&size)) c.path.assign(buffer,size);
                c.path_read=true;
            }
            *path=c.path;
        }
        return c.identity;
    }
};
// Queries which may wait on DWM run only on the tracker/property thread.
static void refresh_geometry(HWND hwnd,Window &w) {
    w.visible=false;
    // Hidden/minimized windows retain their identity for restoration and audio,
    // but their pixels and desktop bounds cannot be used for current drawing.
    if(!IsWindowVisible(hwnd) || IsIconic(hwnd)) { w.observed_ms=GetTickCount64(); return; }
    RECT r{}; if(FAILED(DwmGetWindowAttribute(hwnd,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r)))) return;
    w.rect={r.left,r.top,r.right-r.left,r.bottom-r.top};
    DWORD cloaked=0;
    bool known=SUCCEEDED(DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&cloaked,sizeof(cloaked)));
    w.monitor=MonitorFromWindow(hwnd,MONITOR_DEFAULTTONULL);
    w.visible=known && !cloaked && IsWindowVisible(hwnd) && !IsIconic(hwnd) && w.rect.valid();
    // Stamp completed observations, not the start of a potentially slow query.
    w.observed_ms=GetTickCount64();
}
static bool inspect(HWND hwnd,Window &w,ProcessChecks &checks,const Window *known=nullptr,bool title_changed=true,bool query_geometry=true) {
    if(!IsWindow(hwnd) || (GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_CHILD)) return false;
    DWORD pid=0; if(!GetWindowThreadProcessId(hwnd,&pid) || pid==GetCurrentProcessId()) return false;
    w.hwnd=hwnd; w.process=checks.instance(pid,known?nullptr:&w.path); if(!w.process.valid()) return false;
    const bool reuse=known && known->hwnd==hwnd && known->process==w.process && known->lifetime && known->lifetime->load();
    // Geometry events cannot change a verified window class or process image.
    // Keep metadata only for this live generation; full reconciliation still
    // refreshes everything, and NAMECHANGE explicitly refreshes the title.
    if(reuse) { w.path=known->path; w.window_class=known->window_class; w.title=known->title; }
    else {
        if(known) checks.instance(pid,&w.path);
        wchar_t cls[256]{}; GetClassNameW(hwnd,cls,256); w.window_class=cls;
    }
    if(!reuse || title_changed) { wchar_t title[1024]{}; GetWindowTextW(hwnd,title,1024); w.title=title; }
    if(query_geometry) refresh_geometry(hwnd,w);
    DWORD again=0; GetWindowThreadProcessId(hwnd,&again);
    return again==pid && IsWindow(hwnd) && checks.instance(pid)==w.process && (!reuse || known->lifetime->load());
}
bool inspect(HWND hwnd,Window &w) { ProcessChecks checks; return inspect(hwnd,w,checks); }
bool inspect_identity(HWND hwnd,Window &w) { ProcessChecks checks; return inspect(hwnd,w,checks,nullptr,true,false); }
static std::vector<Window> enumerate_windows(const std::set<DWORD> *processes,ProcessChecks &checks,const std::wstring *executable=nullptr) {
    DpiScope dpi; std::vector<Window> out;
    std::wstring requested=executable?*executable:std::wstring{};
    std::replace(requested.begin(),requested.end(),L'/',L'\\');
    const bool filename=requested.find_first_of(L"/\\:")==std::wstring::npos;
    struct Enumeration {
        const std::set<DWORD> *processes; std::vector<Window> &windows; ProcessChecks &checks;
        const std::wstring &requested; bool filename;
    } enumeration{processes,out,checks,requested,filename};
    EnumWindows([](HWND h,LPARAM opaque)->BOOL {
        auto &e=*reinterpret_cast<Enumeration*>(opaque);
        DWORD pid=0; GetWindowThreadProcessId(h,&pid);
        // Selection lists intentionally enumerate all applications. Once bound,
        // reject unrelated PIDs before opening processes or asking DWM for data.
        if(e.processes && !e.processes->count(pid)) return TRUE;
        // Rule search requires an executable match under every priority. Reject
        // unrelated processes before querying titles/classes/DWM; the path and
        // process instance are shared only within this enumeration. Selection
        // lists and already-bound descendant discovery retain their full scope.
        if(!e.requested.empty()) {
            if(!pid || pid==GetCurrentProcessId()) return TRUE;
            std::wstring path;
            if(!e.checks.instance(pid,&path).valid() || path.empty()) return TRUE;
            const auto name=e.filename?path.substr(path.find_last_of(L"/\\")+1):path;
            if(CompareStringOrdinal(name.c_str(),-1,e.requested.c_str(),-1,TRUE)!=CSTR_EQUAL) return TRUE;
        }
        Window w; if(inspect(h,w,e.checks)) e.windows.push_back(std::move(w));
        return TRUE;
    },reinterpret_cast<LPARAM>(&enumeration));
    return out;
}
std::vector<Window> enumerate_windows(const std::set<DWORD> *processes) {
    ProcessChecks checks; return enumerate_windows(processes,checks);
}
std::vector<Monitor> enumerate_monitors() {
    DpiScope dpi; std::vector<Monitor> out;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR h,HDC,LPRECT,LPARAM opaque)->BOOL {
        MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); if(GetMonitorInfoW(h,&mi)) {
            DISPLAY_DEVICEW display{}; display.cb=sizeof(display);
            std::wstring key; if(EnumDisplayDevicesW(mi.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME)) key=display.DeviceID;
            if(key.empty()) return TRUE; // No verifiable display identity: do not guess.
            auto r=mi.rcMonitor; reinterpret_cast<std::vector<Monitor>*>(opaque)->push_back({h,{r.left,r.top,r.right-r.left,r.bottom-r.top},mi.szDevice,key});
        } return TRUE;
    },reinterpret_cast<LPARAM>(&out)); return out;
}
static std::vector<ProcessEdge> process_edges(ProcessInstance root,ProcessChecks &checks) {
    std::vector<ProcessEdge> result;
    HANDLE snap=CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS,0); if(snap==INVALID_HANDLE_VALUE) return result;
    std::map<DWORD,std::vector<DWORD>> children;
    PROCESSENTRY32W e{}; e.dwSize=sizeof(e);
    if(Process32FirstW(snap,&e)) do {
        children[e.th32ParentProcessID].push_back(e.th32ProcessID);
    } while(Process32NextW(snap,&e));
    CloseHandle(snap);
    // Query only descendants reachable from the selected process instance.
    // Each parent is already verified; no repeated OpenProcess for every
    // unrelated system process or for the same parent of many children.
    std::vector<ProcessInstance> pending{root}; std::set<DWORD> visited{root.pid};
    for(size_t i=0;i<pending.size();++i) {
        const auto parent=pending[i];
        for(auto pid:children[parent.pid]) if(visited.insert(pid).second) {
            const auto child=checks.instance(pid);
            if(child.valid() && parent.created<=child.created) {
                result.push_back({child,parent}); pending.push_back(child);
            }
        }
    }
    return result;
}
thread_local Tracker *Tracker::receiver=nullptr;
Tracker::Tracker() {
    if(!stop || !wake) { if(stop) CloseHandle(stop); if(wake) CloseHandle(wake); throw std::runtime_error("CreateEvent failed"); }
    try { worker=std::thread(&Tracker::run,this); } catch(...) { CloseHandle(stop); CloseHandle(wake); throw; }
}
void Tracker::stop_tracking() { SetEvent(stop); if(worker.joinable()) worker.join(); }
Tracker::~Tracker() { stop_tracking(); CloseHandle(stop); CloseHandle(wake); }
void Tracker::enable_cursor(bool enabled) { if(cursor_enabled.exchange(enabled)!=enabled) SetEvent(wake); }
void Tracker::configure(Target target) {
    std::lock_guard lock(mutex);
    const bool same=same_target_request(desired,target);
    if(same && desired.descendants==target.descendants && desired.reconnect==target.reconnect && desired.monitor==target.monitor) return;
    if(!same && published->audio_lease) published->audio_lease->valid=false;
    auto pending=same?std::make_shared<Snapshot>(*published):std::make_shared<Snapshot>();
    // Stop drawing the old display immediately, but keep verified identities
    // until reconciliation. A display/scope edit is not a destroyed HWND and
    // must not churn all capture sessions or restart application audio.
    pending->monitor_valid=false;
    for(auto &window:pending->windows) window.visible=false;
    pending->status="正在更新窗口范围"; published=std::move(pending);
    desired=std::move(target); ++revision; SetEvent(wake);
}
std::shared_ptr<const Snapshot> Tracker::snapshot_shared() { std::lock_guard lock(mutex); return published; }
Snapshot Tracker::snapshot() { return *snapshot_shared(); }
CursorSnapshot Tracker::cursor_snapshot() { std::lock_guard lock(mutex); return cursor; }
void CALLBACK Tracker::event(HWINEVENTHOOK,DWORD ev,HWND hwnd,LONG object,LONG child,DWORD,DWORD) {
    auto self=receiver; if(!self) return;
    bool system=ev==EVENT_SYSTEM_FOREGROUND || ev==EVENT_SYSTEM_MINIMIZESTART || ev==EVENT_SYSTEM_MINIMIZEEND;
    if(!system && (object!=OBJID_WINDOW || child!=CHILDID_SELF)) return;
    if(!hwnd) return;
    // Hooks are scoped to verified application PIDs. Controls still generate
    // OBJID_WINDOW events; ignore them without filling the bounded queues.
    if(ev==EVENT_OBJECT_DESTROY) {
        const auto lifetime=self->lifetimes.find(hwnd);
        if(lifetime!=self->lifetimes.end()) *lifetime->second=false;
        if(!self->tracked_windows.count(hwnd) && !self->changed.count(hwnd) && hwnd!=self->audio_main) return;
    } else if(GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_CHILD) return;
    switch(ev) {
    case EVENT_OBJECT_DESTROY:
        if(hwnd==self->audio_main && self->live_audio) self->live_audio->valid=false;
        if(self->destroyed.size()<4096) self->destroyed.insert(hwnd);
        else self->overflow=true;
        [[fallthrough]];
    case EVENT_OBJECT_CREATE: case EVENT_OBJECT_SHOW: case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_REORDER: case EVENT_SYSTEM_FOREGROUND:
        self->reorder=true; [[fallthrough]];
    case EVENT_OBJECT_LOCATIONCHANGE: case EVENT_OBJECT_NAMECHANGE:
    case EVENT_SYSTEM_MINIMIZESTART: case EVENT_SYSTEM_MINIMIZEEND:
    case EVENT_OBJECT_CLOAKED: case EVENT_OBJECT_UNCLOAKED:
        if(hwnd) {
            if(self->changed.size()<4096) self->changed[hwnd]|=ev==EVENT_OBJECT_NAMECHANGE || ev==EVENT_OBJECT_CREATE;
            else self->overflow=true;
        }
        break;
    default: break;
    }
}
void Tracker::run() {
    DpiScope dpi; receiver=this;
    // Subscribe only to verified application PIDs, before enumerating their
    // windows. A one-second process-tree check discovers new descendants;
    // unrelated applications never enter our WinEvent queue.
    const DWORD ranges[][2]={{EVENT_SYSTEM_FOREGROUND,EVENT_SYSTEM_FOREGROUND},
        {EVENT_SYSTEM_MINIMIZESTART,EVENT_SYSTEM_MINIMIZEEND},
        {EVENT_OBJECT_CREATE,EVENT_OBJECT_REORDER},
        {EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_NAMECHANGE},
        {EVENT_OBJECT_CLOAKED,EVENT_OBJECT_UNCLOAKED}};
    std::map<DWORD,std::vector<HWINEVENTHOOK>> hooks;
    auto update_hooks=[&](const std::set<DWORD> &processes) {
        for(auto it=hooks.begin();it!=hooks.end();) {
            if(!processes.count(it->first) || it->second.size()!=std::size(ranges)) {
                for(auto h:it->second) UnhookWinEvent(h);
                it=hooks.erase(it);
            } else ++it;
        }
        bool complete=true;
        for(auto pid:processes) {
            if(!hooks.count(pid)) {
                auto &installed=hooks[pid];
                for(const auto &range:ranges)
                    if(auto h=SetWinEventHook(range[0],range[1],nullptr,event,pid,0,WINEVENT_OUTOFCONTEXT|WINEVENT_SKIPOWNPROCESS)) installed.push_back(h);
            }
            complete=complete && hooks[pid].size()==std::size(ranges);
        }
        return complete;
    };
    std::map<HWND,Window> records; std::uint64_t seen=~std::uint64_t(0), generation=0;
    Target target, previous_request; ULONGLONG last=0,next_reconcile=0; bool dead=false, bound_once=false;
    std::set<DWORD> processes; bool hooks_complete=true;
    std::string match_status;
    std::vector<ProcessEdge> edges;
    std::vector<Monitor> monitors;
    HCURSOR cursor_handle=nullptr; uint64_t cursor_read_ms=0;
    bool cursor_eligible=false; HMONITOR cursor_monitor=nullptr; Rect cursor_display{};
    std::shared_ptr<const CursorImage> cursor_image;
    const HANDLE signals[]={stop,wake};
    auto invalidate_all=[&] { for(auto &[hwnd,lease]:lifetimes) { (void)hwnd; *lease=false; } lifetimes.clear(); };
    while(WaitForSingleObject(stop,0)==WAIT_TIMEOUT) {
        // A busy application's event queue must not starve configure, publish
        // or stop. Yield to reconciliation during continuous drag/event storms.
        MSG msg; const auto pump_start=GetTickCount64();
        for(unsigned n=0;n<128 && WaitForSingleObject(stop,0)==WAIT_TIMEOUT && GetTickCount64()-pump_start<4;++n) {
            if(!PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)) break;
            TranslateMessage(&msg); DispatchMessageW(&msg);
        }
        if(WaitForSingleObject(stop,0)!=WAIT_TIMEOUT) break;
        bool reset=false,identity_changed=false;
        { std::lock_guard lock(mutex); if(seen!=revision) {
            seen=revision;
            const bool same=same_target_request(desired,previous_request);
            if(!same) {
                identity_changed=true; dead=false;
                if(live_audio) live_audio->valid=false;
                live_audio.reset(); audio_main=nullptr;
                target=desired; bound_once=target.hwnd!=nullptr; match_status.clear();
            } else {
                // Preserve a uniquely reconnected runtime instance when only
                // monitor, reconnection or video scope settings change.
                target.descendants=desired.descendants; target.reconnect=desired.reconnect;
                target.monitor=desired.monitor;
                target.path=desired.path; target.window_class=desired.window_class; target.title=desired.title;
            }
            previous_request=desired; reset=true;
        } }
        if(reset) {
            last=0;
            if(identity_changed) {
                update_hooks({}); processes.clear();
                invalidate_all(); records.clear(); tracked_windows.clear(); changed.clear(); destroyed.clear();
            }
        }
        // Message availability is not a refresh deadline. Under a continuous
        // event stream MsgWait returns immediately; coalesce updates to 20 Hz
        // instead of rebuilding snapshots as fast as the queue can wake us.
        const auto now=GetTickCount64();
        if(!reset && now<next_reconcile) { WaitForMultipleObjects(2,signals,FALSE,DWORD(next_reconcile-now)); continue; }
        next_reconcile=now+50;
        // Take the batch before calling window APIs. A reentrant event must go
        // into the next batch, never be erased when this reconciliation ends.
        auto batch_changed=std::move(changed); auto batch_destroyed=std::move(destroyed);
        changed.clear(); destroyed.clear();
        const bool lost_events=overflow; overflow=false;
        if(lost_events) { invalidate_all(); records.clear(); ++event_overflows; } // renew all generations
        bool full=lost_events || reset || GetTickCount64()-last>=1000;
        bool dirty=full || reorder || !batch_changed.empty() || !batch_destroyed.empty();
        reorder=false;
        if(live_audio && !live_audio->valid.load()) dead=true;
        for(auto hwnd:batch_destroyed) { records.erase(hwnd); if(hwnd==target.hwnd) dead=true; }
        if(dirty) {
            ProcessChecks checks;
            if(full) last=GetTickCount64();
            if(!target.hwnd || dead || !(checks.instance(target.process.pid)==target.process) || !IsWindow(target.hwnd)) {
                invalidate_all(); records.clear(); if(target.hwnd) dead=true; target.hwnd=nullptr;
                if((target.reconnect || (target.matching && !bound_once)) && full) {
                    if(!match_rule_valid(target.priority,!target.path.empty(),!target.window_class.empty(),!target.title.empty())) {
                        match_status="匹配条件不完整：填写可执行文件及该策略所需的标题或类名";
                    } else {
                        auto candidates=enumerate_windows(nullptr,checks,&target.path); WindowMatchChoice choice;
                        // Keep the final executable/identity check: HWND may
                        // have been reused between the prefilter and inspect.
                        auto executable=target.path; std::replace(executable.begin(),executable.end(),L'/',L'\\');
                        for(std::size_t i=0;i<candidates.size();++i) {
                            const auto &w=candidates[i]; if(!w.visible) continue;
                            const auto exe=target.path.find_first_of(L"/\\:")==std::wstring::npos?w.path.substr(w.path.find_last_of(L"/\\")+1):w.path;
                            auto equal=[](const std::wstring &a,const std::wstring &b) {
                                return CompareStringOrdinal(a.c_str(),-1,b.c_str(),-1,TRUE)==CSTR_EQUAL;
                            };
                            choice.consider(i,window_match_rank(target.priority,!target.window_class.empty(),!target.title.empty(),
                                {!w.path.empty() && equal(exe,executable),equal(w.window_class,target.window_class),equal(w.title,target.title)}));
                        }
                        if(choice.unique()) {
                            target.hwnd=candidates[choice.index].hwnd; target.process=candidates[choice.index].process;
                            dead=false; bound_once=true; match_status.clear();
                        } else match_status=choice.count?"主窗口匹配有歧义：同优先级 "+std::to_string(choice.count)+" 个窗口，请细化条件或直接选择":"等待符合规则的主窗口";
                    }
                } else if(!target.reconnect && bound_once) match_status="主窗口已失效；自动重连关闭";
            }
            DWORD main_pid=0; std::wstring live_path;
            // Audio identity must not depend on DWM geometry, visibility or capture success.
            bool valid=target.hwnd && !dead && IsWindow(target.hwnd) &&
                GetWindowThreadProcessId(target.hwnd,&main_pid) && main_pid==target.process.pid &&
                checks.instance(main_pid)==target.process;
            if(full || !valid || !processes.count(main_pid)) {
                processes.clear();
                if(valid) {
                    if(target.descendants) edges=process_edges(target.process,checks); else edges.clear();
                    processes.insert(target.process.pid);
                    for(const auto &edge:edges) processes.insert(edge.child.pid);
                    monitors=enumerate_monitors();
                    tracked_windows.insert(target.hwnd);
                } else { edges.clear(); monitors.clear(); }
                hooks_complete=update_hooks(processes);
            }
            auto belongs=[&](const Window &w) { return w.process==target.process || (target.descendants && descendant(w.process,target.process,edges)); };
            auto add=[&](Window w) {
                if(!valid || !belongs(w)) {
                    auto old=lifetimes.find(w.hwnd); if(old!=lifetimes.end()) { *old->second=false; lifetimes.erase(old); }
                    records.erase(w.hwnd); return;
                }
                auto it=records.find(w.hwnd);
                const bool same=it!=records.end() && it->second.process==w.process && it->second.lifetime && it->second.lifetime->load();
                w.generation=same?it->second.generation:++generation;
                if(!same && it!=records.end() && it->second.lifetime) *it->second.lifetime=false;
                w.lifetime=same?it->second.lifetime:std::make_shared<std::atomic<bool>>(true);
                lifetimes[w.hwnd]=w.lifetime;
                records[w.hwnd]=std::move(w);
            };
            if(!valid) records.clear();
            else if(full) {
                std::set<HWND> alive;
                for(auto &w:enumerate_windows(&processes,checks)) { alive.insert(w.hwnd); add(std::move(w)); }
                for(auto it=records.begin();it!=records.end();) { if(!alive.count(it->first)) it=records.erase(it); else ++it; }
            } else {
                for(auto [h,title_changed]:batch_changed) {
                    const auto previous=records.find(h); Window w;
                    if(inspect(h,w,checks,previous==records.end()?nullptr:&previous->second,title_changed)) add(std::move(w));
                    else records.erase(h);
                }
            }
            // Only changed windows need fresh geometry in an event batch.
            // The one-second full reconciliation repairs missed notifications.
            for(auto it=lifetimes.begin();it!=lifetimes.end();) {
                if(!records.count(it->first)) { *it->second=false; it=lifetimes.erase(it); } else ++it;
            }
            tracked_windows.clear();
            for(const auto &[hwnd,window]:records) { (void)window; tracked_windows.insert(hwnd); }
            if(!valid || (live_audio && (!(live_audio->root==target.process) || audio_main!=target.hwnd))) {
                if(live_audio) live_audio->valid=false;
                live_audio.reset(); audio_main=nullptr;
            }
            if(valid && !live_audio && !(checks.instance(main_pid,&live_path)==target.process)) valid=false;
            if(valid && !live_audio) {
                wchar_t title[1025]{},cls[256]{};
                GetWindowTextW(target.hwnd,title,1025); GetClassNameW(target.hwnd,cls,256);
                const auto exe=live_path.substr(live_path.find_last_of(L"/\\")+1);
                live_audio=std::make_shared<AudioLease>(target.process,
                    audio_window_key(utf8(title),utf8(cls),utf8(exe)),target.priority);
                audio_main=target.hwnd;
            }
            Snapshot next; next.target=target; next.identity_valid=valid;
            next.audio_lease=live_audio;
            HMONITOR selected=nullptr;
            const bool automatic=target.monitor.empty();
            // An unconfigured new source follows its explicitly bound main
            // window. A missing explicit display never falls back elsewhere.
            const auto main=records.find(target.hwnd);
            const auto automatic_monitor=automatic && valid && main!=records.end() && main->second.visible
                ?main->second.monitor:nullptr;
            std::string monitor_name;
            for(const auto &m:monitors) if(automatic?m.handle==automatic_monitor:m.key==target.monitor) {
                MONITORINFOEXW info{}; info.cbSize=sizeof(info);
                if(GetMonitorInfoW(m.handle,&info) && m.device==info.szDevice) {
                    selected=m.handle; monitor_name=utf8(m.device); const auto &r=info.rcMonitor;
                    next.monitor={r.left,r.top,r.right-r.left,r.bottom-r.top}; next.monitor_valid=true;
                }
            }
            // The desktop Z chain orders only our records; unrelated windows are never captured.
            unsigned limit=0, visible=0, elsewhere=0, offscreen=0;
            for(HWND h=records.empty()?nullptr:GetTopWindow(nullptr);h && limit++<16384;h=GetWindow(h,GW_HWNDNEXT)) {
                auto it=records.find(h); if(it==records.end()) continue;
                Window w=it->second;
                if(w.visible) {
                    if(!w.monitor) ++offscreen;
                    else if(w.monitor!=selected) ++elsewhere;
                }
                w.visible=w.visible && next.monitor_valid && w.monitor==selected;
                if(w.visible) ++visible;
                next.windows.push_back(std::move(w));
            }
            cursor_eligible=visible!=0; cursor_monitor=selected; cursor_display=next.monitor;
            next.status_warning=!valid || !next.monitor_valid || !visible || !hooks_complete;
            if(!valid) next.status=match_status.empty()?"目标失效或未选择；不会替换主窗口":match_status;
            else if(!next.monitor_valid) next.status=automatic?
                "主窗口当前没有可用的显示器（隐藏、最小化、被系统隐藏或屏幕之外）":
                "指定显示器未连接或不可用；请重新选择";
            else if(visible) next.status="窗口跟踪正常";
            else if(elsewhere) next.status="所选应用范围在该显示器上没有可见窗口；"+std::to_string(elsewhere)+
                " 个可见窗口位于其他显示器。请移动窗口或切换显示器";
            else if(offscreen) next.status="所选应用范围在该显示器上没有可见窗口；可见窗口位于所有显示器之外";
            else if(next.windows.empty()) next.status="所选应用范围没有可跟踪的顶层窗口";
            else next.status="所选应用范围当前没有可见窗口（隐藏、最小化或被系统隐藏）";
            if(!hooks_complete) next.status+="；部分事件监听失败（每秒全量核对）";
            if(next.monitor_valid) next.status+=(automatic?"；自动显示器 ":"；指定显示器 ")+monitor_name+
                " ("+std::to_string(next.monitor.x)+","+std::to_string(next.monitor.y)+") "+
                std::to_string(next.monitor.width)+"x"+std::to_string(next.monitor.height);
            next.published_ms=GetTickCount64(); next.event_overflows=event_overflows;
            auto ready=std::make_shared<const Snapshot>(std::move(next));
            { std::lock_guard lock(mutex); if(seen==revision) published.swap(ready); }
            // Destroy the previous snapshot outside the publication lock.
        }
        CursorSnapshot next_cursor;
        // No 20 Hz polling when the selected display has no drawable windows.
        // Window/configuration events and the full reconciliation restore this
        // gate; continue publishing an empty cursor while it is closed.
        if(cursor_enabled.load() && cursor_eligible) {
            CURSORINFO current{}; current.cbSize=sizeof(current);
            if(GetCursorInfo(&current) && (current.flags&CURSOR_SHOWING)) {
                const auto point=current.ptScreenPos;
                const bool on_display=point.x>=cursor_display.x && point.y>=cursor_display.y &&
                    point.x<cursor_display.x+cursor_display.width && point.y<cursor_display.y+cursor_display.height;
                const bool inside=on_display && std::any_of(records.begin(),records.end(),[&](const auto &entry) {
                    const auto &w=entry.second; const auto &r=w.rect;
                    return w.visible && w.monitor==cursor_monitor && point.x>=r.x && point.y>=r.y && point.x<r.x+r.width && point.y<r.y+r.height;
                });
                if(inside) {
                    const auto window=GetAncestor(WindowFromPoint(point),GA_ROOT);
                    const auto found=records.find(window);
                    if(found!=records.end() && found->second.visible && found->second.monitor==cursor_monitor) {
                        if(current.hCursor!=cursor_handle || now-cursor_read_ms>=1000) {
                            auto next_image=read_cursor_image(current.hCursor);
                            if(!cursor_image || !next_image || cursor_image->width!=next_image->width || cursor_image->height!=next_image->height ||
                               cursor_image->hot_x!=next_image->hot_x || cursor_image->hot_y!=next_image->hot_y ||
                               cursor_image->monochrome!=next_image->monochrome || cursor_image->pixels!=next_image->pixels || cursor_image->inversion!=next_image->inversion)
                                cursor_image=std::move(next_image);
                            cursor_handle=current.hCursor; cursor_read_ms=now;
                        }
                        next_cursor={window,point,now,cursor_image};
                    }
                }
            }
        }
        { std::lock_guard lock(mutex); cursor=std::move(next_cursor); }
        // Idle tracking sleeps until the next full reconciliation. Window
        // events, configuration and cursor enable wake it immediately; only
        // active cursor sampling needs the 50ms cadence. Keep reentrant events
        // pending for the next coalesced batch instead of losing them in sleep.
        const auto finished=GetTickCount64();
        const auto full_due=last+1000;
        uint64_t delay=finished<full_due?full_due-finished:0;
        if(cursor_enabled.load() && cursor_eligible) delay=std::min<uint64_t>(delay,50);
        if(reorder || overflow || !changed.empty() || !destroyed.empty())
            delay=std::min(delay,finished<next_reconcile?next_reconcile-finished:0);
        MsgWaitForMultipleObjects(2,signals,FALSE,DWORD(delay),QS_ALLINPUT);
    }
    if(live_audio) live_audio->valid=false;
    for(auto &[pid,installed]:hooks) { (void)pid; for(auto hook:installed) UnhookWinEvent(hook); }
    invalidate_all();
    receiver=nullptr;
}
}



