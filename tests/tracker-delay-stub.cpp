// SPDX-License-Identifier: GPL-2.0-or-later
// Compile the actual tracker with a bounded DWM delay ONLY in the test DLL.
// No injection switch, extra thread or test export is built into the product.
#include "windows-tracker.hpp"
#include <dwmapi.h>
#define AMWC_LIFECYCLE_STUB
#include "lifecycle-stub.hpp"
namespace {
std::atomic<bool> geometry_paused{},geometry_waiting{};
std::atomic<uint64_t> geometry_queries{};
thread_local PropertyQueryStats property_queries{};
BOOL WINAPI counted_enumeration(WNDENUMPROC callback,LPARAM param) {
    ++property_queries.enumerations; return EnumWindows(callback,param);
}
HRESULT WINAPI delayed_dwm_query(HWND hwnd,DWORD attribute,PVOID value,DWORD bytes) {
    ++geometry_queries; ++property_queries.geometry_queries;
    if(geometry_paused.load()) {
        geometry_waiting=true;
        const auto deadline=GetTickCount64()+10000;
        while(geometry_paused.load() && GetTickCount64()<deadline) Sleep(5);
        geometry_waiting=false;
    }
    return DwmGetWindowAttribute(hwnd,attribute,value,bytes);
}
}
extern "C" __declspec(dllexport) void amwc_test_pause_geometry(bool pause) { geometry_paused=pause; }
extern "C" __declspec(dllexport) void amwc_test_geometry_stats(GeometryStats *stats) {
    *stats={geometry_queries.load(),geometry_waiting.load()};
}
extern "C" __declspec(dllexport) void amwc_test_property_stats(PropertyQueryStats *stats) { *stats=property_queries; }
#define EnumWindows counted_enumeration
#define DwmGetWindowAttribute delayed_dwm_query
#include "../src/windows-tracker.cpp"
#undef DwmGetWindowAttribute

#undef EnumWindows
