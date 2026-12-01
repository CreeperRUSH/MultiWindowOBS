// SPDX-License-Identifier: GPL-2.0-or-later
// Test double only. Never installed. Official declarations, no upstream code.
#include <winrt-capture.h>
#include <winrt-dispatch.h>
#include "sdk-function.hpp"
namespace {
// Forward real WGC for lock-contract regression; default remains init failure.
bool forward_capture() { static const bool enabled=GetEnvironmentVariableW(L"AMWC_TEST_WGC_FORWARD",nullptr,0)>0; return enabled; }
HMODULE original() { static HMODULE module=LoadLibraryW(L"amwc_winrt_real.dll"); return module; }
}
#define FORWARD(name) AMWC_SDK_FUNCTION(original(),name)
extern "C" {
EXPORT void winrt_initialize() { if(auto fn=FORWARD(winrt_initialize)) fn(); }
EXPORT void winrt_uninitialize() { if(auto fn=FORWARD(winrt_uninitialize)) fn(); }
EXPORT winrt_disaptcher *winrt_dispatcher_init() { auto fn=FORWARD(winrt_dispatcher_init); return fn?fn():nullptr; }
EXPORT void winrt_dispatcher_free(winrt_disaptcher *p) { if(auto fn=FORWARD(winrt_dispatcher_free)) fn(p); }
EXPORT void winrt_capture_thread_start() { if(auto fn=FORWARD(winrt_capture_thread_start)) fn(); }
EXPORT void winrt_capture_thread_stop() { if(auto fn=FORWARD(winrt_capture_thread_stop)) fn(); }
EXPORT BOOL winrt_capture_supported() { return TRUE; }
EXPORT BOOL winrt_capture_cursor_toggle_supported() { return TRUE; }
EXPORT winrt_capture *winrt_capture_init_window(BOOL cursor,HWND window,BOOL client,BOOL sdr) {
    blog(cursor?LOG_ERROR:LOG_INFO,cursor?"[amwc-test] CURSOR_ENABLED_UNEXPECTED":"[amwc-test] CURSOR_DISABLED_OK");
    if(forward_capture()) { auto fn=FORWARD(winrt_capture_init_window); return fn?fn(cursor,window,client,sdr):nullptr; }
    blog(LOG_INFO,"[amwc-test] injected WGC initialization failure"); return nullptr;
}
EXPORT void winrt_capture_free(winrt_capture *capture) {
    if(gs_get_context()) blog(LOG_ERROR,"[amwc-test] CLOSE_CONTEXT_VIOLATION: caller holds graphics context during WGC shutdown");
    else blog(LOG_INFO,"[amwc-test] CLOSE_CONTEXT_OK");
    if(forward_capture()) if(auto fn=FORWARD(winrt_capture_free)) fn(capture);
}
EXPORT BOOL winrt_capture_active(const winrt_capture *c) { auto fn=FORWARD(winrt_capture_active); return forward_capture() && fn?fn(c):FALSE; }
EXPORT BOOL winrt_capture_show_cursor(winrt_capture *c,BOOL visible) {
    blog(LOG_ERROR,"[amwc-test] CURSOR_PROPERTY_UNEXPECTED");
    if(gs_get_context()) blog(LOG_ERROR,"[amwc-test] CURSOR_CONTEXT_VIOLATION: caller holds graphics context during WGC cursor setter");
    else { static bool reported=false; if(!reported) { reported=true; blog(LOG_INFO,"[amwc-test] CURSOR_CONTEXT_OK"); } }
    auto fn=FORWARD(winrt_capture_show_cursor); return forward_capture() && fn?fn(c,visible):TRUE; }
#ifndef AMWC_TEST_MISSING_WIDTH
EXPORT uint32_t winrt_capture_width(const winrt_capture *c) { auto fn=FORWARD(winrt_capture_width); return forward_capture() && fn?fn(c):0; }
#endif
EXPORT uint32_t winrt_capture_height(const winrt_capture *c) { auto fn=FORWARD(winrt_capture_height); return forward_capture() && fn?fn(c):0; }
EXPORT enum gs_color_space winrt_capture_get_color_space(const winrt_capture *c) { auto fn=FORWARD(winrt_capture_get_color_space); return forward_capture() && fn?fn(c):GS_CS_SRGB; }
EXPORT void winrt_capture_render(winrt_capture *c) { if(forward_capture()) if(auto fn=FORWARD(winrt_capture_render)) fn(c); }
}
