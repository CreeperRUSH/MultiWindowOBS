// SPDX-License-Identifier: GPL-2.0-or-later
#include "audio.hpp"
#include "core/callback-gate.hpp"
#include <windows.h>
#include <util/windows/window-helpers.h>
#include <sstream>
#include <utility>
namespace amwc {
// The built-in source owns WASAPI, conversion and its clock. This bridge only
// forwards its already converted packet to the ordinary parent source input.
// It never mixes samples or changes timestamps. No mutable win-wasapi reroute
// pointer is used; libobs serializes capture callback removal with invocation.
struct AudioForwarding {
    CallbackGate gate;
    obs_weak_source_t *parent;
    const std::shared_ptr<AudioLease> lease;
    std::atomic<uint64_t> last_packet_ms{0};
    std::atomic<bool> detached{false}, connected{false};
    AudioForwarding(obs_source_t *p,std::shared_ptr<AudioLease> l):parent(obs_source_get_weak_source(p)),lease(std::move(l)) {}
    ~AudioForwarding() { obs_weak_source_release(parent); }
    static void capture(void *opaque,obs_source_t*,const audio_data *packet,bool) {
        auto &self=*static_cast<AudioForwarding*>(opaque);
        if(!self.gate.enter()) return;
        struct Leave { CallbackGate &gate; ~Leave(){gate.leave();} } leave{self.gate};
        if(!self.connected.load() || !self.lease->valid.load()) return;
        auto destination=obs_weak_source_get_source(self.parent);
        if(!destination) return;
        obs_audio_info info{};
        if(obs_get_audio_info(&info)) {
            obs_source_audio audio{};
            for(size_t i=0;i<MAX_AV_PLANES;++i) audio.data[i]=packet->data[i];
            audio.frames=packet->frames; audio.timestamp=packet->timestamp;
            audio.format=AUDIO_FORMAT_FLOAT_PLANAR;
            audio.samples_per_sec=info.samples_per_sec; audio.speakers=info.speakers;
            // The private child is deliberately muted/zero-track. Its capture
            // callback contains the original samples; only the parent controls
            // volume, mute, filters, monitoring, track assignment and offset.
            obs_source_output_audio(destination,&audio);
            self.last_packet_ms=GetTickCount64();
        }
        obs_source_release(destination);
    }
};
namespace {
int priority(MatchPriority p) {
    switch(p) {
    case MatchPriority::Class: return WINDOW_PRIORITY_CLASS;
    case MatchPriority::Executable: return WINDOW_PRIORITY_EXE;
    default: return WINDOW_PRIORITY_TITLE;
    }
}
// All potentially waiting callback removal and native destruction use OBS's
// existing destruction queue. The task owns its references, never a Router.
void release_child(obs_source_t *child,std::shared_ptr<AudioForwarding> state) {
    state->gate.close();
    struct Cleanup { obs_source_t *child; std::shared_ptr<AudioForwarding> state; };
    auto cleanup=new Cleanup{child,std::move(state)};
    obs_queue_task(OBS_TASK_DESTROY,[](void *opaque) {
        std::unique_ptr<Cleanup> owned(static_cast<Cleanup*>(opaque));
        obs_source_remove_audio_capture_callback(owned->child,AudioForwarding::capture,owned->state.get());
        obs_source_release(owned->child);
        owned->state->detached=true;
    },cleanup,false);
}
}
// One immutable request at a time. The worker publishes once with release/acquire;
// the video thread only adopts completed work. Cancellation does not wait for COM
// or window enumeration and cannot connect stale work to a new target.
struct AudioCreation {
    std::shared_ptr<AudioForwarding> state;
    std::atomic<bool> cancelled{false},done{false};
    obs_source_t *child{};
    bool adopted=false;
    const uint64_t started=GetTickCount64();
    std::string error;
    explicit AudioCreation(std::shared_ptr<AudioForwarding> s):state(std::move(s)) {}
    ~AudioCreation() {
        if(child) release_child(child,state);
        else if(!adopted) state->detached=true;
    }
    static void run(void *opaque) {
        std::unique_ptr<std::shared_ptr<AudioCreation>> owner(static_cast<std::shared_ptr<AudioCreation>*>(opaque));
        auto &job=**owner;
        // OBS's destruction queue is not documented to initialize COM for us.
        const HRESULT com=CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        struct ComScope { HRESULT hr; ~ComScope(){if(SUCCEEDED(hr)) CoUninitialize();} } com_scope{com};
        try {
            if(job.cancelled.load() || !job.state->lease->valid.load()) { job.done=true; return; }
            if(FAILED(com) && com!=RPC_E_CHANGED_MODE) job.error="内置应用音频初始化失败：COM 不可用";
            else if(!(obs_get_source_output_flags(audio_source_id)&OBS_SOURCE_AUDIO))
                job.error="内置应用音频源不可用：请检查 win-wasapi 模块和 Windows 支持条件";
            else {
                // obs_source_properties(instance) applies its settings and may
                // invoke native modified callbacks (WASAPI OnWindowChanged).
                // Query the type with null instance data before it starts, so
                // contract validation cannot rewrite live capture strings.
                auto props=obs_get_source_properties(audio_source_id);
                const bool fields=props && obs_properties_get(props,"window") && obs_properties_get(props,"priority");
                if(props) obs_properties_destroy(props);
                if(!fields) job.error="内置应用音频源接口不兼容：需要 window/priority 设置";
                else if(!job.cancelled.load() && job.state->lease->valid.load()) {
                    auto settings=obs_data_create();
                    obs_data_set_string(settings,"window",job.state->lease->window.c_str());
                    obs_data_set_int(settings,"priority",priority(job.state->lease->priority));
                    auto candidate=obs_source_create_private(audio_source_id,"应用多窗口捕获：内置应用音频",settings);
                    obs_data_release(settings); job.child=candidate;
                    if(!candidate) job.error="内置应用音频源创建失败";
                    else {
                        obs_source_set_muted(candidate,true); obs_source_set_audio_mixers(candidate,0);
                        obs_source_set_audio_active(candidate,false);
                        if(!job.cancelled.load())
                            obs_source_add_audio_capture_callback(candidate,AudioForwarding::capture,job.state.get());
                    }
                }
            }
        } catch(...) { job.error="内置应用音频初始化异常；视频继续运行"; }
        job.done.store(true,std::memory_order_release);
    }
};
// OBS owns offset application and buffering. A public audio_sync notification
// only records a request; restarting the existing native input after edits settle
// makes its next packet establish the parent's timing again. Never rewrite PCM,
// timestamps or the user's offset, and never reconnect from the signal callback.
struct AudioSyncChange {
    std::atomic<uint64_t> changed_ms{0};
    static void changed(void *opaque,calldata_t*) {
        static_cast<AudioSyncChange*>(opaque)->changed_ms=GetTickCount64();
    }
};
AudioRouter::AudioRouter(obs_source_t *p):parent(p),sync(std::make_unique<AudioSyncChange>()),
    applied_sync_offset(obs_source_get_sync_offset(p)) {
    scene=obs_scene_create_private("应用多窗口捕获：私有音频场景");
    if(!scene) throw std::runtime_error("audio scene creation failed");
    if(!obs_source_add_active_child(parent,scene_source())) {
        obs_scene_release(scene); scene=nullptr;
        throw std::runtime_error("audio scene activation failed");
    }
    // Newly created private scenes and native process inputs start with monitoring off.
    obs_source_set_audio_active(parent,false);
    signal_handler_connect(obs_source_get_signal_handler(parent),"audio_sync",AudioSyncChange::changed,sync.get());
}
AudioRouter::~AudioRouter() {
    // Public disconnection serializes with notification; it precedes state free.
    signal_handler_disconnect(obs_source_get_signal_handler(parent),"audio_sync",AudioSyncChange::changed,sync.get());
    clear();
    obs_source_remove_active_child(parent,scene_source());
    obs_scene_release(scene);
}
void AudioRouter::clear() {
    // OBS emits audio_deactivate synchronously. Revoke admission before any
    // subscriber can block/reenter; disabling the UI indicator alone does not
    // stop packets. Already admitted calls drain via deferred callback removal.
    if(pending) { pending->cancelled=true; pending->state->gate.close(); }
    if(forwarding) forwarding->gate.close();
    obs_source_set_audio_active(parent,false);
    if(pending) {
        retiring=pending->state; pending.reset();
    }
    if(child) {
        if(item) obs_sceneitem_remove(item);
        retiring=std::move(forwarding);
        release_child(child,retiring);
    }
    child=nullptr; item=nullptr; current.reset();
    creation_failures=0; next_retry=0; attempt_lease.reset();
}
void AudioRouter::configure(AudioControls c) {
    controls=c;
    if(!controls.enabled || !controls.include_tree) clear();
}
void AudioRouter::reconcile(std::shared_ptr<AudioLease> lease) {
    if(!controls.enabled) { clear(); reason="应用音频已关闭"; return; }
    if(!controls.include_tree) { clear(); reason="音频静音：尚未确认进程树范围；内置源不支持仅此进程"; return; }
    if(!lease || !lease->valid.load()) { clear(); reason="音频静音：主窗口不可用"; return; }
    if((current && current!=lease) || (pending && pending->state->lease!=lease)) clear();
    // audio_sync is emitted before OBS commits its value, and later listeners
    // may edit the calldata. Use the public getter's actual value, including
    // after a delayed setter returns; the notification is only a debounce hint.
    const auto offset=obs_source_get_sync_offset(parent);
    if(offset!=applied_sync_offset) {
        const auto changed=sync->changed_ms.load(),now=GetTickCount64();
        if(now<changed || now-changed<250) return;
        if(child) {
            clear(); sync_reconnect_wait=true; sync_resume_after=0;
        }
        applied_sync_offset=offset;
    }
    if(child) return; // title, geometry, monitor and window count do not restart audio
    if(retiring) {
        if(!retiring->detached.load() || !retiring->gate.idle()) {
            reason="等待上一音频来源的初始化或回调退出；视频继续运行"; return;
        }
        // An immediate reopen can still look like one continuous stream to
        // OBS timestamp smoothing. Let the retired input settle first, after
        // its final callback returns. This is a reconnect delay, not an audio
        // clock: packets and the user's offset remain entirely unchanged.
        if(sync_reconnect_wait && !sync_resume_after) sync_resume_after=GetTickCount64()+500;
        retiring.reset();
    }
    if(sync_reconnect_wait) {
        if(GetTickCount64()<sync_resume_after) { reason="正在应用同步偏移：音频短暂静音后自动重连"; return; }
        sync_reconnect_wait=false; sync_resume_after=0;
    }
    if(!pending) {
        if(attempt_lease.lock()!=lease) { creation_failures=0; next_retry=0; attempt_lease=lease; }
        if(creation_failures>=5 || GetTickCount64()<next_retry) return;
        next_retry=GetTickCount64()+3000;
        pending=std::make_shared<AudioCreation>(std::make_shared<AudioForwarding>(parent,lease));
        obs_queue_task(OBS_TASK_DESTROY,AudioCreation::run,new std::shared_ptr<AudioCreation>(pending),false);
        reason="正在后台建立应用音频来源；视频继续运行";
        return;
    }
    if(!pending->done.load(std::memory_order_acquire)) return;
    auto completed=std::move(pending);
    if(!completed->error.empty() || !completed->child) {
        reason=completed->error.empty()?"应用音频初始化已取消":completed->error;
        ++creation_failures; retiring=completed->state; return;
    }
    auto next_item=obs_scene_add(scene,completed->child);
    if(!next_item) {
        ++creation_failures; retiring=completed->state;
        reason="内置应用音频场景连接失败"; return;
    }
    child=std::exchange(completed->child,nullptr); completed->adopted=true;
    forwarding=completed->state; item=next_item; current=std::move(lease); creation_failures=0;
    forwarding->connected=true;
    obs_source_set_audio_active(parent,true);
    reason="OBS 原生窗口匹配；实际范围为匹配进程及其全部子进程，同名实例可能重新匹配";
}
std::string AudioRouter::status() const {
    std::ostringstream out; out<<reason<<"；音频单元 "<<(child?1:0);
    if(pending) out<<"；后台初始化等待 "<<(GetTickCount64()-pending->started)/1000<<" 秒";
    if(child) {
        const auto last=forwarding->last_packet_ms.load();
        out<<(last && GetTickCount64()-last<5000?"；近期已收到应用音频数据":"；等待应用音频数据（无播放不代表故障，初始化错误见 OBS 日志）");
    }
    if(creation_failures>=5) out<<"；连续创建失败五次，重新勾选采集可重试";
    out<<"；音量、静音、音轨、监听和偏移使用 OBS 混音器及高级音频属性；修改偏移后自动重连，短暂静音";
    return out.str();
}
}
