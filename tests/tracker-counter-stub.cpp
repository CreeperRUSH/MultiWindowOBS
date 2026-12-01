// SPDX-License-Identifier: GPL-2.0-or-later
// Count actual SDK work in the test executable only; product has no hooks.
#include "windows-tracker.hpp"
#include <atomic>
#include <dwmapi.h>
namespace {
std::atomic<uint64_t> waits{},opens{},geometry{},z_queries{},cursor_reads{},paths{},titles{},classes{};
HRESULT WINAPI counted_geometry(HWND window,DWORD attribute,PVOID value,DWORD size) {
    ++geometry; return DwmGetWindowAttribute(window,attribute,value,size);
}
BOOL WINAPI counted_path(HANDLE process,DWORD flags,LPWSTR path,PDWORD size) {
    ++paths; return QueryFullProcessImageNameW(process,flags,path,size);
}
int WINAPI counted_title(HWND window,LPWSTR title,int count) { ++titles; return GetWindowTextW(window,title,count); }
int WINAPI counted_class(HWND window,LPWSTR name,int count) { ++classes; return GetClassNameW(window,name,count); }
HWND WINAPI counted_top(HWND parent) { ++z_queries; return GetTopWindow(parent); }
BOOL WINAPI counted_cursor(PCURSORINFO value) { ++cursor_reads; return GetCursorInfo(value); }
DWORD WINAPI counted_wait(DWORD count,const HANDLE *handles,BOOL all,DWORD timeout,DWORD mask) {
    ++waits; return MsgWaitForMultipleObjects(count,handles,all,timeout,mask);
}
HANDLE WINAPI counted_open(DWORD access,BOOL inherit,DWORD pid) {
    ++opens; return OpenProcess(access,inherit,pid);
}
}
uint64_t tracker_wait_count() { return waits.load(); }
uint64_t tracker_process_checks() { return opens.load(); }
uint64_t tracker_geometry_queries() { return geometry.load(); }
uint64_t tracker_z_queries() { return z_queries.load(); }
uint64_t tracker_cursor_reads() { return cursor_reads.load(); }
uint64_t tracker_path_queries() { return paths.load(); }
uint64_t tracker_title_queries() { return titles.load(); }
uint64_t tracker_class_queries() { return classes.load(); }
#define QueryFullProcessImageNameW counted_path
#define GetWindowTextW counted_title
#define GetClassNameW counted_class
#define DwmGetWindowAttribute counted_geometry
#define GetTopWindow counted_top
#define GetCursorInfo counted_cursor
#define MsgWaitForMultipleObjects counted_wait
#define OpenProcess counted_open
#include "../src/windows-tracker.cpp"
#undef OpenProcess
#undef MsgWaitForMultipleObjects
#undef GetCursorInfo
#undef GetTopWindow
#undef DwmGetWindowAttribute

#undef QueryFullProcessImageNameW
#undef GetWindowTextW
#undef GetClassNameW
