// SPDX-License-Identifier: GPL-2.0-or-later
#include "video-backend.hpp"
#include "core/compatibility.hpp"
#include "sdk-function.hpp"
#include <obs-module.h>
#include <winrt-capture.h> // Pinned OBS official source declaration, not inferred exports.
#include <windows.graphics.capture.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <atomic>
namespace amwc {
static_assert(LIBOBS_API_VER==sdk_version,"Use the reviewed OBS development SDK");
namespace {
std::wstring module_path(HMODULE module) {
    std::wstring path(32768,L'\0');
    DWORD size=GetModuleFileNameW(module,path.data(),static_cast<DWORD>(path.size()));
    if(!size || size>=path.size()) return {};
    path.resize(size); return path;
}
}
struct VideoBackend::Impl {
    HMODULE module{};
    std::string reason;
    std::atomic<int> supported{-1};
    // One non-capturing SDK item keeps the Windows capture runtime alive between
    // sessions. On tested Windows 26200.9711, releasing the last item each time
    // grows ALPC handles; holding this one item removes that growth, even after
    // its original window closes. It owns no frame pool, texture, event handler,
    // or capture session. Never use it to capture or rematch a later target.
    // Module lifetime is intentional and bounded; per-window sessions still close.
    winrt::Windows::Graphics::Capture::GraphicsCaptureItem runtime_item{nullptr};
    std::atomic<HRESULT> runtime_error{S_OK};
    bool retain_runtime(HWND hwnd) {
        if(runtime_item) return true;
        try {
            using winrt::Windows::Graphics::Capture::GraphicsCaptureItem;
            auto factory=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
            winrt::check_hresult(factory->CreateForWindow(hwnd,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(runtime_item)));
            if(!runtime_item) winrt::throw_hresult(E_POINTER);
            runtime_error=S_OK;
            return true;
        } catch(...) {
            const HRESULT error=winrt::to_hresult();
            if(runtime_error.exchange(error)!=error)
                blog(LOG_WARNING,"[amwc] Windows SDK capture runtime initialization failed (0x%08lX)",static_cast<unsigned long>(error));
            return false;
        }
    }
    decltype(&winrt_capture_supported) supports_capture{};
    decltype(&winrt_capture_cursor_toggle_supported) supports_cursor{};
    decltype(&winrt_capture_init_window) init{};
    decltype(&winrt_capture_free) free{};
    decltype(&winrt_capture_active) active{};
    decltype(&winrt_capture_render) render{};
    decltype(&winrt_capture_get_color_space) color_space{};
    decltype(&winrt_capture_width) width{};
    decltype(&winrt_capture_height) height{};
    bool loaded=false;
    ~Impl() {
        // GraphicsCaptureItem is an SDK-defined Agile/Both object with no
        // callbacks into this DLL. Release before dropping our OBS module ref.
        runtime_item=nullptr;
        if(module) FreeLibrary(module);
    }
};
VideoBackend::VideoBackend():impl(std::make_unique<Impl>()) {
    auto &p=*impl;
    const auto incompatibility = incompatible_capture_reason(obs_get_version_string(), incompatible_capture_versions);
    if (!incompatibility.empty()) {
        p.reason="OBS 窗口捕获接口已知不兼容："+std::string(incompatibility)+"；停用 WGC，尝试公共 API 兼容捕获";
        return;
    }
    auto obs_path=module_path(GetModuleHandleW(L"obs.dll"));
    auto slash=obs_path.find_last_of(L"/\\");
    if(obs_path.empty() || slash==std::wstring::npos) { p.reason="无法定位已加载的 OBS SDK 运行库"; return; }
    auto path=obs_path.substr(0,slash+1)+L"libobs-winrt.dll";
    if(GetFileAttributesW(path.c_str())==INVALID_FILE_ATTRIBUTES) {
        p.reason="OBS 窗口捕获组件缺失或无法访问"; return;
    }
    p.module=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if(!p.module || _wcsicmp(module_path(p.module).c_str(),path.c_str())!=0) {
        p.reason="OBS 窗口捕获组件加载路径不一致或加载失败"; return;
    }
    // Both each name and its function type come from the same official symbol.
    p.supports_capture=AMWC_SDK_FUNCTION(p.module,winrt_capture_supported);
    p.supports_cursor=AMWC_SDK_FUNCTION(p.module,winrt_capture_cursor_toggle_supported);
    p.init=AMWC_SDK_FUNCTION(p.module,winrt_capture_init_window);
    p.free=AMWC_SDK_FUNCTION(p.module,winrt_capture_free);
    p.active=AMWC_SDK_FUNCTION(p.module,winrt_capture_active);
    p.render=AMWC_SDK_FUNCTION(p.module,winrt_capture_render);
    p.color_space=AMWC_SDK_FUNCTION(p.module,winrt_capture_get_color_space);
    p.width=AMWC_SDK_FUNCTION(p.module,winrt_capture_width);
    p.height=AMWC_SDK_FUNCTION(p.module,winrt_capture_height);
    // Resolve the complete required set before calling any capture function.
    // Export presence is not a runtime signature or behavior check.
    std::string missing;
    const auto require=[&](bool found,const char *name) {
        if(!found) { if(!missing.empty()) missing+=", "; missing+=name; }
    };
    require(p.supports_capture!=nullptr,"winrt_capture_supported");
    require(p.supports_cursor!=nullptr,"winrt_capture_cursor_toggle_supported");
    require(p.init!=nullptr,"winrt_capture_init_window");
    require(p.free!=nullptr,"winrt_capture_free");
    require(p.active!=nullptr,"winrt_capture_active");
    require(p.render!=nullptr,"winrt_capture_render");
    require(p.color_space!=nullptr,"winrt_capture_get_color_space");
    require(p.width!=nullptr,"winrt_capture_width");
    require(p.height!=nullptr,"winrt_capture_height");
    if(!missing.empty()) {
        p.reason="OBS 窗口捕获组件缺少必需接口："+missing+"；停用 WGC，尝试公共 API 兼容捕获";
        return;
    }
    p.loaded=true;
    p.reason="视频组件接口已找到（精确 HWND；D3D11，支持 SDR/HDR）";
}
VideoBackend::~VideoBackend()=default;
bool VideoBackend::available() const { return impl->loaded && impl->supported.load()!=0; }
std::string VideoBackend::diagnostic() const {
    if(FAILED(impl->runtime_error.load())) return "WGC 初始化失败；已提供公共 API 兼容捕获";
    return impl->supported.load()==0?"WGC 或其光标能力不可用；尝试公共 API 兼容捕获":impl->reason;
}
void *VideoBackend::open(HWND hwnd,bool cursor,bool force_sdr) {
    auto &p=*impl;
    if(!available()) return nullptr;
    if(p.supported.load()<0) p.supported=(p.supports_capture() && p.supports_cursor())?1:0;
    return available() && p.retain_runtime(hwnd)?p.init(cursor?TRUE:FALSE,hwnd,FALSE,force_sdr?TRUE:FALSE):nullptr;
}
void VideoBackend::close(void *capture) const { if(capture) impl->free(static_cast<winrt_capture*>(capture)); }
bool VideoBackend::active(void *capture) const { return capture && impl->active(static_cast<winrt_capture*>(capture)); }
std::uint32_t VideoBackend::width(void *capture) const { return capture?impl->width(static_cast<winrt_capture*>(capture)):0; }
std::uint32_t VideoBackend::height(void *capture) const { return capture?impl->height(static_cast<winrt_capture*>(capture)):0; }
enum gs_color_space VideoBackend::color_space(void *capture) const { return capture?impl->color_space(static_cast<winrt_capture*>(capture)):GS_CS_SRGB; }
void VideoBackend::render(void *capture) const { if(capture) impl->render(static_cast<winrt_capture*>(capture)); }
}
