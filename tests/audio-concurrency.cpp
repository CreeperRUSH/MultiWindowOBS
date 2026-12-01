// SPDX-License-Identifier: GPL-2.0-or-later
// Deterministic public-SDK transport test. Synthetic samples, no speaker output,
// WASAPI capture, network or installed OBS. Exercises the product AudioRouter.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "audio/audio.hpp"
#include "core/callback-gate.hpp"
#include <obs-module.h>
#include <util/platform.h>
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <stdexcept>
#include <functional>
using namespace amwc;
static std::atomic<unsigned> created{0},destroyed{0},live{0},updates{0},property_updates{0},graphics_initializations{0},produced{0};
static std::atomic<int> stall_stage{0};
static std::atomic<bool> stall_entered{false},stall_release{false},stall_timeout{false};
static void require(bool value,const char *name) { if(!value) throw std::runtime_error(name); std::cout<<"PASS "<<name<<'\n'; }
template<class F> static bool wait_for(F f,unsigned ms=4000) {
    const auto end=GetTickCount64()+ms;
    do { if(f()) return true; Sleep(5); } while(GetTickCount64()<end); return false;
}
static void graphics(const std::function<void()> &work) {
    obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){(*static_cast<const std::function<void()>*>(p))();},const_cast<std::function<void()>*>(&work),true);
}
static void stall(int stage) {
    if(stall_stage.load()!=stage) return;
    stall_entered=true;
    if(!wait_for([]{return stall_release.load();},3000)) stall_timeout=true;
}
struct Capture {
    obs_source_t *source; std::atomic<bool> stop{false}; std::thread thread;
    explicit Capture(obs_source_t *s):source(s) {
        ++created; ++live; if(obs_in_task_thread(OBS_TASK_GRAPHICS)) ++graphics_initializations; stall(1);
        thread=std::thread([this] {
            float left[480],right[480]; for(unsigned i=0;i<480;++i) left[i]=right[i]=0.125f;
            while(!stop) {
                obs_source_audio packet{}; packet.data[0]=reinterpret_cast<uint8_t*>(left); packet.data[1]=reinterpret_cast<uint8_t*>(right);
                packet.frames=480; packet.samples_per_sec=48000; packet.speakers=SPEAKERS_STEREO; packet.format=AUDIO_FORMAT_FLOAT_PLANAR;
                packet.timestamp=os_gettime_ns()-10000000; obs_source_output_audio(source,&packet); ++produced; Sleep(10);
            }
        });
    }
    ~Capture() { stop=true; thread.join(); --live; ++destroyed; }
};
struct SyncEdits {
    std::atomic<bool> stop{false}; std::atomic<unsigned> calls{0}; std::thread thread;
    explicit SyncEdits(obs_source_t *parent):thread([this,parent] {
        while(!stop) { obs_source_set_sync_offset(parent,(++calls%2)?100000000:0); Sleep(1); }
    }) {}
    ~SyncEdits() { stop=true; thread.join(); }
};
struct Probe {
    std::atomic<unsigned> packets{0}; std::atomic<bool> block{false},entered{false},release{false},bad{false};
    static void capture(void *p,obs_source_t*,const audio_data *data,bool) {
        auto &s=*static_cast<Probe*>(p); ++s.packets;
        if(!data->frames || !data->timestamp || !data->data[0] || reinterpret_cast<float*>(data->data[0])[0]!=0.125f) s.bad=true;
        if(s.block.exchange(false)) {
            s.entered=true;
            if(!wait_for([&]{return s.release.load();},6000)) s.bad=true;
        }
    }
};
int main(int argc,char **argv) {
    if(argc!=2) { std::cerr<<"Usage: audio-concurrency <isolated OBS bin/64bit>\n"; return 2; }
    SetDllDirectoryA(argv[1]); SetCurrentDirectoryA(argv[1]);
    std::cout<<std::unitbuf;
    if(!obs_startup("en-US",nullptr,nullptr)) return 2;
    obs_audio_info ai{}; ai.samples_per_sec=48000; ai.speakers=SPEAKERS_STEREO;
    if(!obs_reset_audio(&ai)) { obs_shutdown(); return 2; }
    obs_video_info vi{}; vi.graphics_module="libobs-d3d11"; vi.fps_num=60; vi.fps_den=1;
    vi.base_width=vi.output_width=320; vi.base_height=vi.output_height=240;
    vi.output_format=VIDEO_FORMAT_RGBA; vi.colorspace=VIDEO_CS_709; vi.range=VIDEO_RANGE_FULL;
    if(obs_reset_video(&vi)!=OBS_VIDEO_SUCCESS) { obs_shutdown(); return 2; }
    obs_source_info parent_info{}; parent_info.id="amwc_concurrency_parent"; parent_info.type=OBS_SOURCE_TYPE_INPUT; parent_info.output_flags=OBS_SOURCE_AUDIO;
    parent_info.get_name=[](void*){return "concurrency parent";};
    parent_info.create=[](obs_data_t*,obs_source_t *s)->void*{return s;}; parent_info.destroy=[](void*){};
    obs_register_source(&parent_info);
    obs_source_info builtin{}; builtin.id=audio_source_id; builtin.type=OBS_SOURCE_TYPE_INPUT; builtin.output_flags=OBS_SOURCE_AUDIO;
    builtin.get_name=[](void*){return "synthetic builtin";}; builtin.create=[](obs_data_t*,obs_source_t *s)->void*{return new Capture(s);};
    builtin.destroy=[](void *p){delete static_cast<Capture*>(p);}; builtin.update=[](void*,obs_data_t*){++updates;};
    builtin.get_properties=[](void *instance) {
        if(obs_in_task_thread(OBS_TASK_GRAPHICS)) ++graphics_initializations; stall(2);
        auto p=obs_properties_create(); obs_properties_set_param(p,instance,nullptr);
        auto window=obs_properties_add_text(p,"window","Window",OBS_TEXT_DEFAULT);
        obs_property_set_modified_callback(window,[](obs_properties_t *props,obs_property_t*,obs_data_t*) {
            if(obs_properties_get_param(props)) ++property_updates; return true;
        });
        obs_properties_add_int(p,"priority","Priority",0,2,1); return p;
    };
    obs_register_source(&builtin); // deliberately no reroute_audio/get_hooked procedures
    auto parent=obs_source_create_private(parent_info.id,"test parent",nullptr);
    Probe probe; obs_source_add_audio_capture_callback(parent,Probe::capture,&probe);
    int result=0;
    try {
        CallbackGate gate;
        require(gate.enter(),"callback enters an open gate"); gate.close();
        require(!gate.enter() && !gate.idle(),"closed gate rejects new calls and retains in-flight call"); gate.leave(); require(gate.idle(),"gate becomes idle after final callback");
        auto router=std::make_unique<AudioRouter>(parent); router->configure({true,true});
        auto lease=std::make_shared<AudioLease>(ProcessInstance{1,1},"title:class:exe",MatchPriority::Title);
        auto drive=[&](const std::shared_ptr<AudioLease> &target) { graphics([&]{router->reconcile(target);}); };
        // Delay source construction and window-property enumeration separately.
        // The older synchronous implementation fails the very first 250ms bound.
        for(int stage:{1,2}) {
            stall_stage=stage; stall_entered=false; stall_release=false; stall_timeout=false;
            const auto start=GetTickCount64(); drive(lease);
            std::cout<<"METRIC audio-request-stage="<<stage<<" graphics_ms="<<GetTickCount64()-start<<'\n';
            require(GetTickCount64()-start<250,"audio initialization request does not block the graphics thread");
            require(wait_for([]{return stall_entered.load();}),"native startup delay entered on worker");
            const auto frames=obs_get_total_frames(); Sleep(250);
            for(unsigned n=0;n<5;++n) graphics([]{});
            require(obs_get_total_frames()>frames+5 && !stall_timeout,"graphics continues while native creation/properties are blocked");
            graphics([&]{router->clear();});
            require(probe.packets==0,"cancelled/unadopted capture never sends audio to parent");
            stall_release=true; stall_stage=0;
            obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
            require(wait_for([]{return live==0;}),"cancelled background source is released");
        }
        // Cancel through owner destruction, while a task still owns its state.
        {
            auto pending_router=std::make_unique<AudioRouter>(parent); pending_router->configure({true,true});
            stall_stage=2; stall_entered=false; stall_release=false;
            graphics([&]{pending_router->reconcile(lease);});
            require(wait_for([]{return stall_entered.load();}),"hold pending creation across router destruction");
            const auto start=GetTickCount64(); pending_router.reset();
            require(GetTickCount64()-start<250,"router destruction never waits for pending source construction");
            stall_release=true; stall_stage=0;
            obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
            require(wait_for([]{return live==0;}) && probe.packets==0,"late completion has no parent access or audio output");
        }
        require(wait_for([&]{drive(lease); return probe.packets>=5;}),"public capture callback forwards packets without native routing procedures");
        require(!probe.bad,"packet values and timestamps preserved");
        // A synchronous OBS deactivation subscriber may wait or reenter. Close
        // the transport gate before notifying it, so disabled audio cannot keep
        // arriving for the whole notification delay. Two native packets drain
        // any call admitted just before closure; later packets must be rejected.
        struct Notification {
            std::atomic<bool> entered{false},release{false},timed_out{false};
            static void signal(void *p,calldata_t*) {
                auto &self=*static_cast<Notification*>(p); self.entered=true;
                if(!wait_for([&]{return self.release.load();},3000)) self.timed_out=true;
            }
        } notification;
        auto signals=obs_source_get_signal_handler(parent);
        signal_handler_connect(signals,"audio_deactivate",Notification::signal,&notification);
        obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){static_cast<AudioRouter*>(p)->clear();},router.get(),false);
        const bool notified=wait_for([&]{return notification.entered.load();});
        const auto drain=produced.load();
        const bool drained=wait_for([&]{return produced>=drain+2;});
        const auto forwarded=probe.packets.load(),native=produced.load();
        const bool progressing=wait_for([&]{return produced>=native+5;});
        const auto leaked=probe.packets.load()-forwarded;
        notification.release=true;
        graphics([]{}); // join the queued clear before destroying callback state
        signal_handler_disconnect(signals,"audio_deactivate",Notification::signal,&notification);
        std::cout<<"METRIC deactivation_notification packets_after_gate="<<leaked<<'\n';
        require(notified && drained && progressing && !notification.timed_out,"native capture advances during blocked deactivation notification");
        require(leaked==0,"audio gate closes before synchronous deactivation notification");
        const auto resume_packets=probe.packets.load();
        require(wait_for([&]{drive(lease); return probe.packets>=resume_packets+5;}),"capture reconnects after delayed notification");
        // The public signal precedes OBS storing the final offset. A later
        // subscriber may block or edit its calldata; neither is a committed edit.
        const auto before_delayed_offset=created.load();
        Notification offset_notification;
        signal_handler_connect(signals,"audio_sync",Notification::signal,&offset_notification);
        std::thread offset_setter([&]{obs_source_set_sync_offset(parent,150000000);});
        const bool offset_waiting=wait_for([&]{return offset_notification.entered.load();});
        Sleep(300); drive(lease);
        const bool retained_old_input=created==before_delayed_offset && obs_source_audio_active(parent);
        const auto uncommitted=obs_source_get_sync_offset(parent);
        offset_notification.release=true; offset_setter.join();
        signal_handler_disconnect(signals,"audio_sync",Notification::signal,&offset_notification);
        require(offset_waiting && !offset_notification.timed_out && uncommitted==0,"offset setter is held before OBS commits its value");
        require(retained_old_input,"uncommitted sync notification cannot restart capture");
        require(wait_for([&]{drive(lease); return created==before_delayed_offset+1 && obs_source_audio_active(parent);}),
                "committed delayed offset reconnects exactly once");
        const auto before_rewritten_offset=created.load();
        auto preserve_offset=[](void*,calldata_t *data){calldata_set_int(data,"offset",150000000);};
        signal_handler_connect(signals,"audio_sync",preserve_offset,nullptr);
        obs_source_set_sync_offset(parent,200000000);
        signal_handler_disconnect(signals,"audio_sync",preserve_offset,nullptr);
        Sleep(300); drive(lease);
        require(obs_source_get_sync_offset(parent)==150000000 && created==before_rewritten_offset && obs_source_audio_active(parent),
                "another subscriber retaining the committed offset cannot trigger a reconnect");
        // OBS may keep appending contiguous packets after a 0 -> nonzero
        // offset edit. Reconnect through the same public lifecycle, off-thread;
        // rapid edits must coalesce and unchanged settings must do nothing.
        const auto before_sync=created.load();
        for(int64_t offset=100000000;offset<=300000000;offset+=50000000) {
            const auto signal_start=GetTickCount64();
            obs_source_set_sync_offset(parent,offset);
            require(GetTickCount64()-signal_start<100,"sync notification never creates or waits for capture");
            drive(lease); Sleep(20);
        }
        require(created==before_sync,"rapid sync edits keep one current domain until settled");
        require(wait_for([&]{drive(lease); return created==before_sync+1 && obs_source_audio_active(parent);}),
                "settled sync change reconnects exactly one audio domain");
        obs_source_set_sync_offset(parent,300000000); Sleep(300); drive(lease);
        require(created==before_sync+1,"writing the same sync offset does not reconnect");
        // Offset requests must use the existing deferred callback drain too.
        probe.entered=false; probe.release=false; probe.block=true;
        require(wait_for([&]{return probe.entered.load();}),"hold callback across sync reconnect");
        obs_source_set_sync_offset(parent,0); Sleep(300);
        const auto sync_start=GetTickCount64(); drive(lease);
        require(GetTickCount64()-sync_start<250,"sync reconnect does not wait on in-flight audio callback");
        drive(lease);
        require(created==before_sync+1,"sync reconnect cannot overlap retiring callback");
        probe.release=true;
        require(wait_for([&]{drive(lease); return created==before_sync+2 && obs_source_audio_active(parent);}),
                "returning offset to zero reconnects after old callback exits");
        probe.release=false; probe.entered=false;
        const auto captures_before_block=created.load();
        probe.block=true; require(wait_for([&]{return probe.entered.load();}),"hold a real in-flight libobs audio callback");
        const auto start=GetTickCount64();
        obs_queue_task(OBS_TASK_GRAPHICS,[](void *p){static_cast<AudioRouter*>(p)->clear();},router.get(),true);
        require(GetTickCount64()-start<250,"graphics-thread clear returns without waiting for blocked audio callback");
        auto replacement=std::make_shared<AudioLease>(ProcessInstance{2,2},"new:class:exe",MatchPriority::Title);
        drive(replacement); Sleep(100);
        require(created==captures_before_block,"replacement cannot overlap old in-flight domain");
        probe.release=true;
        require(wait_for([&]{drive(replacement); return created==captures_before_block+1 && probe.packets>=8;}),"new domain starts after callback removal drains");
        const auto before_disabled=created.load();
        graphics([&]{router->configure({false,true});});
        obs_source_set_sync_offset(parent,150000000); Sleep(300); drive(replacement);
        require(created==before_disabled && !obs_source_audio_active(parent),"sync edits cannot enable disabled audio");
        graphics([&]{router->configure({true,true});});
        require(wait_for([&]{drive(replacement); return created==before_disabled+1 && obs_source_audio_active(parent);}),
                "reenabling audio adopts the latest offset with one domain");
        const auto before=created.load();
        for(unsigned n=0;n<50;++n) {
            graphics([&]{router->clear();});
            require(wait_for([&]{drive(replacement); return created==before+n+1 && obs_source_audio_active(parent);}),"repeated teardown/reconnect completes");
        }
        require(graphics_initializations==0,"native construction and properties never ran on graphics thread");
        require(updates==0 && property_updates==0,"no live settings update, including property modified callbacks");
        probe.release=false; probe.entered=false; probe.block=true;
        require(wait_for([&]{return probe.entered.load();}),"hold callback during router destruction");
        {
            SyncEdits edits(parent);
            require(wait_for([&]{return edits.calls>=5;}),"concurrent sync notifications running before destruction");
            const auto destroy_start=GetTickCount64(); router.reset();
            require(GetTickCount64()-destroy_start<250,"router destruction transfers callback ownership without waiting");
            const auto sync_notified=edits.calls.load();
            require(wait_for([&]{return edits.calls>=sync_notified+5;}),"sync notifications remain safe after router disconnection");
        }
        probe.release=true;
        obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
        require(wait_for([]{return live==0;}),"all native children destroyed after deferred callback drain");
        require(created==destroyed && !probe.bad,"all captures released and data remained valid");
    } catch(const std::exception &e) { stall_release=true; stall_stage=0; probe.release=true; std::cerr<<"FAIL "<<e.what()<<'\n'; result=1; }
    obs_queue_task(OBS_TASK_DESTROY,[](void*){},nullptr,true);
    obs_source_remove_audio_capture_callback(parent,Probe::capture,&probe);
    obs_source_release(parent); obs_shutdown(); return result;
}
