// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "rules.hpp"
#include <array>
namespace amwc {
// WGC exposes dimensions but no per-frame desktop origin. Prefer a recently
// observed rectangle of that size. If a fast resize skipped that rectangle,
// preserve the stationary edge observed for each changing axis, never stretch.
class FrameGeometry {
public:
    static constexpr uint64_t grace_ms=500;
    void observe(Rect rect,uint64_t now) {
        if(!rect.valid()) return;
        if(count) {
            auto &last=samples[(next+samples.size()-1)%samples.size()];
            observe_axis(horizontal,last.rect.x,last.rect.width,rect.x,rect.width,now);
            observe_axis(vertical,last.rect.y,last.rect.height,rect.y,rect.height,now);
            if(last.rect.width==rect.width && last.rect.height==rect.height) {
                if(last.rect.x==rect.x && last.rect.y==rect.y) { last.time=now; return; }
            }
        }
        samples[next]={rect,now}; next=(next+1)%samples.size();
        count=std::min(count+1,samples.size());
    }
    std::optional<Rect> match(uint32_t width,uint32_t height,uint64_t now) const {
        if(!count || !width || !height || width>32768 || height>32768) return {};
        for(size_t n=0;n<count;++n) {
            const auto &s=samples[(next+samples.size()-1-n)%samples.size()];
            if(recent(s.time,now) && s.rect.width==width && s.rect.height==height) return s.rect;
        }
        const auto &last=samples[(next+samples.size()-1)%samples.size()];
        if(!recent(last.time,now)) return {};
        auto x=origin(horizontal,last.rect.x,last.rect.width,width,now);
        auto y=origin(vertical,last.rect.y,last.rect.height,height,now);
        if(!x || !y) return {};
        Rect result{*x,*y,width,height};
        return result.valid()?std::optional<Rect>{result}:std::nullopt;
    }
    void clear() { next=count=0; horizontal={}; vertical={}; }
private:
    enum class Edge { Unknown, Near, Far };
    struct Axis { Edge anchor=Edge::Unknown; uint64_t changed=0; };
    struct Sample { Rect rect{}; uint64_t time=0; };
    static bool recent(uint64_t time,uint64_t now) { return now>=time && now-time<=grace_ms; }
    static void observe_axis(Axis &axis,int64_t old_pos,int64_t old_extent,int64_t pos,int64_t extent,uint64_t now) {
        if(extent==old_extent) return;
        axis.changed=now;
        axis.anchor=pos==old_pos?Edge::Near:pos+extent==old_pos+old_extent?Edge::Far:Edge::Unknown;
    }
    static std::optional<int64_t> origin(const Axis &axis,int64_t pos,int64_t extent,uint32_t pixels,uint64_t now) {
        if(extent==pixels) return pos;
        if(!recent(axis.changed,now) || axis.anchor==Edge::Unknown) return {};
        return axis.anchor==Edge::Near?pos:pos+extent-pixels;
    }
    std::array<Sample,64> samples{};
    size_t next=0,count=0;
    Axis horizontal{},vertical{};
};
}
