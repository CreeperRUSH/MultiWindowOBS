// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <vector>

namespace amwc {
// Desktop physical pixels; half-open bounds. int64 avoids subtraction overflow.
struct Rect {
    std::int64_t x, y, width, height;
    bool valid() const { return width > 0 && height > 0 && width <= 32768 && height <= 32768 &&
        x >= INT32_MIN && y >= INT32_MIN && x <= INT32_MAX && y <= INT32_MAX; }
};
inline std::optional<Rect> intersect(Rect a, Rect b)
{
    if (!a.valid() || !b.valid()) return {};
    const auto x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    const auto r = std::min(a.x + a.width, b.x + b.width);
    const auto d = std::min(a.y + a.height, b.y + b.height);
    if (r <= x || d <= y) return {};
    return Rect{x, y, r-x, d-y};
}
struct Layout {
    Rect visible;
    std::int64_t x, y;
    std::int64_t crop_left, crop_top, crop_right, crop_bottom;
};
// The selected monitor is the only geometry reference. No main-window/canvas
// rectangle or availability is accepted here; application identity is separate.
// Before clipping: (image.x-display.x, image.y-display.y), scale remains 1:1.
// x/y below are the position of the cropped image, for OBS scene-item placement.
// The caller refreshes the monitor rectangle and its major-monitor comparison.
inline std::optional<Layout> monitor_layout(Rect image, Rect display, bool same_monitor)
{
    if (!same_monitor) return {};
    auto v = intersect(image, display);
    if (!v) return {};
    return Layout{*v, v->x-display.x, v->y-display.y, v->x-image.x, v->y-image.y,
                  image.x+image.width-v->x-v->width,
                  image.y+image.height-v->y-v->height};
}
struct ProcessInstance {
    std::uint32_t pid = 0;
    std::uint64_t created = 0;
    bool operator==(const ProcessInstance &b) const { return pid == b.pid && created == b.created; }
    bool valid() const { return pid != 0 && created != 0; }
};
struct WindowIdentity {
    std::uintptr_t hwnd = 0;
    ProcessInstance process;
    std::uint64_t generation = 0;
    bool operator==(const WindowIdentity &b) const {
        return hwnd == b.hwnd && process == b.process && generation == b.generation;
    }
};
struct ProcessEdge { ProcessInstance child, parent; };
// Edges must already have been verified using creation times, not only parent PID.
inline bool descendant(ProcessInstance child, ProcessInstance root, const std::vector<ProcessEdge> &edges)
{
    if (!child.valid() || !root.valid()) return false;
    for (std::size_t n = 0; n <= edges.size(); ++n) {
        if (child == root) return true;
        auto edge = std::find_if(edges.begin(), edges.end(), [&](const auto &e) { return e.child == child; });
        if (edge == edges.end() || !edge->parent.valid() || edge->parent.created > child.created) return false;
        child = edge->parent;
    }
    return false; // cycle/corrupt relationship: fail closed
}
struct AudioDomain { ProcessInstance root; bool includes_descendants; };
inline bool covers(AudioDomain domain, ProcessInstance process, const std::vector<ProcessEdge> &edges)
{
    if (!domain.root.valid() || !process.valid()) return false;
    return domain.root == process || (domain.includes_descendants && descendant(process, domain.root, edges));
}
inline std::vector<AudioDomain> deduplicate(std::vector<AudioDomain> requested, const std::vector<ProcessEdge> &edges)
{
    std::vector<AudioDomain> result;
    for (auto domain : requested) {
        if (!domain.root.valid()) throw std::invalid_argument("unverified audio identity");
        // A larger tree requested explicitly may subsume a previously requested unit.
        const auto contains = [&](AudioDomain a, AudioDomain b) {
            return covers(a, b.root, edges) && (a.includes_descendants || !b.includes_descendants);
        };
        if (std::any_of(result.begin(), result.end(), [&](auto a) { return contains(a, domain); })) continue;
        result.erase(std::remove_if(result.begin(), result.end(), [&](auto a) { return contains(domain, a); }), result.end());
        result.push_back(domain);
    }
    return result;
}
}

