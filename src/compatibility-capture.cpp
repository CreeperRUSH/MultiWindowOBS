// SPDX-License-Identifier: GPL-2.0-or-later
#include "compatibility-capture.hpp"
#include <obs-module.h>
namespace amwc {
namespace {
struct DpiContext {
    DPI_AWARENESS_CONTEXT previous=SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiContext() { if(previous) SetThreadDpiAwarenessContext(previous); }
};
bool client_bounds(HWND window,Rect &result) {
    RECT rect{}; POINT origin{};
    if(!GetClientRect(window,&rect) || !ClientToScreen(window,&origin)) return false;
    result={origin.x,origin.y,rect.right-rect.left,rect.bottom-rect.top};
    return result.valid() && result.width<=8192 && result.height<=8192;
}
struct WindowDC {
    HWND window; HDC dc;
    explicit WindowDC(HWND w):window(w),dc(GetDC(w)) {}
    ~WindowDC() { if(dc) ReleaseDC(window,dc); }
};
struct TextureDC {
    gs_texture_t *texture; HDC dc;
    explicit TextureDC(gs_texture_t *t):texture(t),dc(static_cast<HDC>(gs_texture_get_dc(t))) {}
    ~TextureDC() { if(dc) gs_texture_release_dc(texture); }
};

}
void CompatibilityCapture::reset() {
    valid=false; image={}; geometry.clear();
    if(region) DeleteObject(region); region=nullptr;
    if(texture) gs_texture_destroy(texture); texture=nullptr;
    if(transfer) gs_texture_destroy(transfer); transfer=nullptr;
}
bool CompatibilityCapture::fail(Failure reason,DWORD code) {
    failure=reason; error=code;
    const auto now=GetTickCount64();
    // A slow copy does not invalidate the previous texture. Its desktop
    // mapping, not the age of its pixels, must still be verifiable from recent
    // observations. All non-geometry failures clear it immediately.
    if(reason==Failure::Geometry && valid) {
        if(auto rect=geometry.match(uint32_t(image.width),uint32_t(image.height),now)) { image=*rect; return false; }
    }
    valid=false; image={}; return false;
}
const char *CompatibilityCapture::status() const {
    switch(failure) {
    case Failure::None: return "兼容捕获正常（SDR 客户区）";
    case Failure::Window: return "兼容捕获：窗口不可用";
    case Failure::Protection: return "兼容捕获：禁止捕获或无法确认捕获权限";
    case Failure::Alpha: return "兼容捕获：无法保留此窗口的透明度";
    case Failure::Region: return "兼容捕获：非矩形窗口区域不可用";
    case Failure::Geometry: return "兼容捕获：客户区几何无效或尺寸正在同步";
    case Failure::Unsupported: return "兼容捕获：当前图形设备不支持 GDI 纹理";
    case Failure::Texture: return "兼容捕获：纹理创建失败";
    case Failure::DC: return "兼容捕获：无法取得窗口或纹理 DC";
    case Failure::Copy: return "兼容捕获：窗口图像复制失败";
    }
    return "兼容捕获失败";
}
bool CompatibilityCapture::update(HWND window) {
    DpiContext dpi;
    // NULL means the desktop to GetDC. Never let it reach that API.
    if(!window || !IsWindow(window) || !IsWindowVisible(window) || IsIconic(window)) return fail(Failure::Window);
    // The compatibility route must not bypass an owner's capture exclusion.
    unsigned owners=0;
    for(HWND h=window;h;h=GetWindow(h,GW_OWNER)) {
        DWORD affinity=0;
        if(++owners>32 || !GetWindowDisplayAffinity(h,&affinity) || affinity!=WDA_NONE)
            return fail(Failure::Protection,GetLastError());
    }
    // GDI does not supply per-pixel alpha. Uniformly opaque layered windows are
    // usable; other layered windows still enter this path and report its limit.
    if(GetWindowLongPtrW(window,GWL_EXSTYLE)&WS_EX_LAYERED) {
        COLORREF key{}; BYTE alpha{}; DWORD flags{};
        if(!GetLayeredWindowAttributes(window,&key,&alpha,&flags) || (flags&LWA_COLORKEY) || !(flags&LWA_ALPHA) || alpha!=255)
            return fail(Failure::Alpha);
    }
    if(!region) region=CreateRectRgn(0,0,0,0);
    if(!region) return fail(Failure::Region,GetLastError());
    const int region_kind=GetWindowRgn(window,region);
    // Most windows have no explicit region. Do not query the reusable HRGN's
    // old bounds in that case; custom/complex shapes still fail closed.
    if(region_kind!=ERROR) {
        RECT region_rect{},window_rect{};
        if(region_kind!=SIMPLEREGION || GetRgnBox(region,&region_rect)==ERROR || !GetWindowRect(window,&window_rect) ||
           region_rect.left!=0 || region_rect.top!=0 || region_rect.right!=window_rect.right-window_rect.left || region_rect.bottom!=window_rect.bottom-window_rect.top)
            return fail(Failure::Region);
    }
    Rect before{};
    if(!client_bounds(window,before)) return fail(Failure::Geometry);
    geometry.observe(before,GetTickCount64());
    if(!gs_gdi_texture_available()) return fail(Failure::Unsupported);
    const auto width=uint32_t(before.width),height=uint32_t(before.height);
    if(!transfer || gs_texture_get_width(transfer)!=width || gs_texture_get_height(transfer)!=height) {
        auto next_transfer=gs_texture_create_gdi(width,height);
        if(!next_transfer) return fail(Failure::Texture);
        if(transfer) gs_texture_destroy(transfer);
        transfer=next_transfer;
    }
    {
        WindowDC source(window); if(!source.dc) return fail(Failure::DC,GetLastError());
        TextureDC destination(transfer);
        if(!destination.dc) { reset(); return fail(Failure::DC); }
        SetLastError(ERROR_SUCCESS);
        // SRCCOPY intentionally excludes CAPTUREBLT's other layered windows.
        if(!BitBlt(destination.dc,0,0,int(width),int(height),source.dc,0,0,SRCCOPY))
            return fail(Failure::Copy,GetLastError());
    }
    Rect after{};
    if(!client_bounds(window,after)) return fail(Failure::Geometry);
    geometry.observe(after,GetTickCount64());
    if(before.width!=after.width || before.height!=after.height) return fail(Failure::Geometry);
    if(!texture || gs_texture_get_width(texture)!=width || gs_texture_get_height(texture)!=height) {
        auto next_texture=gs_texture_create(width,height,GS_BGRA,1,nullptr,0);
        if(!next_texture) return fail(Failure::Texture);
        if(texture) gs_texture_destroy(texture);
        texture=next_texture;
    }
    // A regular OBS texture supports the normal sRGB sampling path. No readback.
    gs_copy_texture(texture,transfer);
    image=after; valid=true; failure=Failure::None; error=0; return true;
}
void CompatibilityCapture::render() const {
    if(!valid || !texture) return;
    auto effect=obs_get_base_effect(OBS_EFFECT_OPAQUE);
    const bool previous=gs_framebuffer_srgb_enabled();
    gs_enable_framebuffer_srgb(true);
    gs_blend_state_push();
    gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect,"image"),texture);
    while(gs_effect_loop(effect,"Draw")) gs_draw_sprite(texture,0,0,0);
    gs_blend_state_pop(); gs_enable_framebuffer_srgb(previous);
}
}
