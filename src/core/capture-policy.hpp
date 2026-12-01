// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <algorithm>
namespace amwc {
// Per-window lifetime policy; independent of class, title and application name.
// Give OBS's existing graphics dispatcher time to deliver queued Closed/frame
// events before a synchronous WGC Close. This is a grace period, NOT proof that
// Windows has drained every callback or a timeout on the Close call itself.
class ReleaseDelay {
public:
    static constexpr uint64_t grace_ms=2000;
    void begin(uint64_t now) { since=now; polls=0; started=true; }
    void cancel() { started=false; polls=0; }
    bool pending() const { return started; }
    bool ready(uint64_t now) {
        if(!started) return false;
        if(polls<2) ++polls;
        return polls>=2 && now>=since && now-since>=grace_ms;
    }
private:
    uint64_t since=0;
    unsigned polls=0;
    bool started=false;
};
// Per parent, graphics-thread owned. No frame queue, timer thread or sleep.
// Resume current images first after a missed OBS tick; never catch up expensive
// session creation/fallback work in a burst. A synchronous API itself still
// has no cancellable deadline, so a slow completed call backs off later work.
class CaptureWorkBudget {
public:
    void tick(uint64_t now,uint64_t frame_ms) {
        if(last_tick && now>=last_tick && now-last_tick>std::max<uint64_t>(100,frame_ms*3)) defer(now);
        last_tick=now;
    }
    bool begin_open(uint64_t now,uint64_t frame=0) {
        if(now<next_open || (frame && frame==last_operation_frame)) return false;
        next_open=now+100; last_operation_frame=frame; return true;
    }
    // Stopped-session Close is synchronous too. Share admission with Open so
    // many failed windows cannot all Close, then reopen, in the same OBS frame.
    bool begin_close(uint64_t now,uint64_t frame=0) { return begin_open(now,frame); }
    void complete(uint64_t start,uint64_t finish) { if(finish>=start && finish-start>=100) defer(finish); }
    bool temporary_fallback(uint64_t now) const { return now>=fallback_after; }
private:
    void defer(uint64_t now) { next_open=std::max(next_open,now+1000); fallback_after=std::max(fallback_after,now+1000); }
    uint64_t next_open=0,fallback_after=0,last_tick=0,last_operation_frame=0;
};
// Rendering is driven only by OBS ticks. A single consumer draws the native
// scene directly; duplicate consumers amortize composition through a GPU target.
// Hold the cache briefly across transition/preview churn, without retaining frames
// across ticks. No capture, frame-rate or encoder policy is changed.
class CompositionPolicy {
public:
    static constexpr uint64_t hold_ms=2000;
    void tick() { draws=0; }
    bool use_cache(uint64_t now) {
        if(draws<2) ++draws;
        if(draws>1) until=now+hold_ms;
        return retain(now);
    }
    bool retain(uint64_t now) const { return now<until; }
private:
    unsigned draws=0;
    uint64_t until=0;
};
// Native window capture waits while WGC is active, including before the first
// texture. Inactive established sessions may be recreated; initialization
// rejection is latched. Add a bounded cooldown to avoid multi-window retry storms.
class CapturePolicy {
public:
    static constexpr uint64_t recovery_ms=3000;
    static constexpr unsigned max_recoveries=3;
    void begin(bool force_compatibility) { forced=force_compatibility; reset(); }
    void reset() { compatibility=forced; was_active=recoverable=false; recoveries=0; retry_after=0; }
    bool observe(uint64_t now,bool active) {
        if(active) was_active=true;
        if(!active && !compatibility) {
            compatibility=true; recoverable=was_active; retry_after=now+recovery_ms;
        }
        return compatibility;
    }
    bool retry(uint64_t now) {
        if(forced || !compatibility || !recoverable || recoveries>=max_recoveries || now<retry_after) return false;
        ++recoveries; compatibility=was_active=recoverable=false; return true;
    }
    bool recovery_exhausted() const { return compatibility && recoverable && recoveries>=max_recoveries; }
    bool uses_compatibility() const { return compatibility; }
private:
    uint64_t retry_after=0;
    unsigned recoveries=0;
    bool forced=false,compatibility=false,was_active=false,recoverable=false;
};
}
