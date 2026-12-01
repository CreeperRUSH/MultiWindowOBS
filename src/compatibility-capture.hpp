// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <graphics/graphics.h>
#include "core/frame-geometry.hpp"
namespace amwc {
// Original API adapter: Windows SDK window DC -> public libobs GDI texture.
// Call update/render/reset/destruction with OBS's graphics context held.
class CompatibilityCapture {
public:
    ~CompatibilityCapture() { reset(); }
    CompatibilityCapture()=default;
    CompatibilityCapture(const CompatibilityCapture&)=delete;
    CompatibilityCapture& operator=(const CompatibilityCapture&)=delete;
    bool update(HWND window);
    void render() const;
    void reset();
    bool ready() const { return valid; }
    bool allocated() const { return texture || transfer; }
    bool geometry_pending() const { return failure==Failure::Geometry; }
    Rect bounds() const { return image; }
    const char *status() const;
    DWORD error_code() const { return error; }
private:
    enum class Failure { None, Window, Protection, Alpha, Region, Geometry, Unsupported, Texture, DC, Copy };
    bool fail(Failure reason,DWORD code=0);
    gs_texture_t *transfer{},*texture{};
    HRGN region{}; // Reused for per-frame shape validation; graphics-thread owned.
    Rect image{};
    FrameGeometry geometry;
    bool valid=false;
    Failure failure=Failure::None;
    DWORD error=0;
};
}
