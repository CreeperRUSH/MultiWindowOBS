// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <graphics/graphics.h>
#include <memory>
#include <string>
namespace amwc {
// Only this adapter's implementation includes the pinned private OBS header.
// All capture operations run on OBS's graphics thread. OBS owns its dispatcher.
// One non-capturing Windows SDK item has adapter/module lifetime; real capture
// sessions remain independently owned by each child and are closed on deletion.
class VideoBackend {
public:
    VideoBackend();
    ~VideoBackend();
    VideoBackend(const VideoBackend&)=delete;
    VideoBackend& operator=(const VideoBackend&)=delete;
    bool available() const;
    std::string diagnostic() const;
    void *open(HWND hwnd,bool cursor=false,bool force_sdr=false);
    void close(void *capture) const;
    bool active(void *capture) const;
    std::uint32_t width(void *capture) const;
    std::uint32_t height(void *capture) const;
    enum gs_color_space color_space(void *capture) const;
    void render(void *capture) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
}
