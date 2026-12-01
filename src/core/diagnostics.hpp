// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <limits>
namespace amwc {
// UI only changes atomic session settings. Counters have one owner: the OBS graphics
// thread, including child destruction tasks. Nothing here logs or allocates.
class Diagnostics {
public:
    static constexpr uint64_t duration_ms=0, interval_ms=5000;
    enum Operation { WgcTick, CompatibilityTick, WgcClose, Layout, Render,
        WgcOpen, CursorDraw, WgcDraw, Geometry, GraphicsWait, AudioReconcile, SceneUpdate, Count };
    static constexpr std::array<const char*,Count> names={"wgc_tick","compatibility_tick","wgc_close","layout","render",
        "wgc_open","cursor_draw","wgc_draw","geometry","graphics_wait","audio_reconcile","scene_update"};
    struct Timing { uint64_t calls=0, total_ns=0, max_ns=0; };
    using Timings=std::array<Timing,Count>;
    bool start(uint64_t now,uint64_t interval=interval_ms,uint64_t duration=duration_ms) {
        if(active(now)) return false; // repeated property refresh cannot extend it
        period.store(std::clamp<uint64_t>(interval,1000,60000),std::memory_order_relaxed);
        sequence.fetch_add(1,std::memory_order_relaxed);
        until.store(duration?now+duration:std::numeric_limits<uint64_t>::max(),std::memory_order_release); return true;
    }
    void stop() { until.store(0,std::memory_order_relaxed); }
    uint64_t deadline() const { return until.load(std::memory_order_acquire); }
    uint64_t token() const { return deadline()?sequence.load(std::memory_order_relaxed):0; }
    uint64_t interval() const { return period.load(std::memory_order_relaxed); }
    bool active(uint64_t now) const { const auto end=deadline(); return end && now<end; }
    // Also used when a source is inactive. A later tick cannot revive an expired session.
    void expire(uint64_t now) {
        auto end=deadline();
        if(end && now>=end) until.compare_exchange_strong(end,0,std::memory_order_relaxed);
    }
    void record(uint64_t token,Operation operation,uint64_t elapsed_ns,uint64_t now) {
        if(!token || token!=this->token() || !active(now)) return;
        sync(token);
        auto &s=timings[operation]; ++s.calls; s.total_ns+=elapsed_ns; s.max_ns=std::max(s.max_ns,elapsed_ns);
    }
    bool sample_due(uint64_t now) {
        expire(now); const auto end=deadline();
        if(!end) return false;
        sync(token());
        if(sampled && now>=sampled && now-sampled<interval()) return false;
        sampled=now; return true;
    }
    Timings take() { auto result=timings; timings={}; return result; }
    void enter(uint64_t session,Operation op,uint64_t now_ns) {
        started[op].store(now_ns,std::memory_order_relaxed);
        owners[op].store(session,std::memory_order_release);
    }
    void leave(uint64_t session,Operation op) { owners[op].compare_exchange_strong(session,0); }
    std::array<uint64_t,Count> inflight(uint64_t now_ns) const {
        std::array<uint64_t,Count> result{}; const auto session=token();
        if(!session) return result;
        for(size_t i=0;i<Count;++i) {
            const auto owner=owners[i].load(std::memory_order_acquire);
            const auto start=started[i].load(std::memory_order_relaxed);
            if(owner==session && owners[i].load(std::memory_order_acquire)==owner && now_ns>=start) result[i]=now_ns-start;
        }
        return result;
    }
private:
    void sync(uint64_t token) { if(token!=generation) { generation=token; sampled=0; timings={}; } }
    std::atomic<uint64_t> until{0},sequence{0},period{interval_ms};
    uint64_t generation=0,sampled=0;
    Timings timings{};
    std::array<std::atomic<uint64_t>,Count> started{},owners{};
};
}
