// SPDX-License-Identifier: GPL-2.0-or-later
// Native, silent rule/identity integration. Only renames/closes developer fixtures.
#include "windows-tracker.hpp"
#include <algorithm>
#include <functional>
#include <iostream>
#include <stdexcept>
using namespace amwc;
static void require(bool result,const char *name) {
    if(!result) throw std::runtime_error(name);
    std::cout<<"PASS "<<name<<"\n";
}
static bool wait_for(const std::function<bool()> &predicate) {
    const auto end=GetTickCount64()+7000;
    do { if(predicate()) return true; Sleep(30); } while(GetTickCount64()<end); return false;
}
struct RestoreTitle {
    HWND hwnd; std::wstring title;
    ~RestoreTitle() { if(IsWindow(hwnd)) SetWindowTextW(hwnd,title.c_str()); }
};
int main(int argc,char **argv) {
    if(argc!=3) { std::cerr<<"Usage: matching-integration <fixture PID> <independent fixture PID>\n"; return 2; }
    std::cout<<std::unitbuf; DpiScope dpi;
    try {
        const auto pid=static_cast<DWORD>(std::stoul(argv[1])),other_pid=static_cast<DWORD>(std::stoul(argv[2]));
        std::vector<Window> own,other;
        for(auto &w:enumerate_windows()) if(w.visible && w.window_class==L"AMWC.CaptureFixture" && !GetWindow(w.hwnd,GW_OWNER)) {
            if(w.process.pid==pid) own.push_back(w);
            if(w.process.pid==other_pid) other.push_back(w);
        }
        require(own.size()>=2 && !other.empty(),"two independent fixture processes");
        const auto largest_first=[](const Window &a,const Window &b) { return a.rect.width*a.rect.height>b.rect.width*b.rect.height; };
        std::sort(own.begin(),own.end(),largest_first); std::sort(other.begin(),other.end(),largest_first);
        const auto root=own[0],aux=own[1],independent=other[0];
        RestoreTitle restore{root.hwnd,root.title},restore_aux{aux.hwnd,aux.title},restore_other{independent.hwnd,independent.title};
        const auto key=L"AMWC Match "+std::to_wstring(GetCurrentProcessId());
        SetWindowTextW(root.hwnd,key.c_str()); SetWindowTextW(aux.hwnd,(key+L" aux").c_str());
        Target request; request.matching=true; request.path=root.path.substr(root.path.find_last_of(L"/\\")+1);
        request.window_class=root.window_class; request.title=key; request.priority=MatchPriority::Title;
        Tracker tracker; tracker.configure(request);
        auto bound=[&](HWND h){const auto s=tracker.snapshot();return s.identity_valid && s.target.hwnd==h;};
        require(wait_for([&]{return bound(root.hwnd);}),"initial rule match without automatic reconnection");
        auto lease=tracker.snapshot().audio_lease;
        SetWindowTextW(root.hwnd,(key+L" renamed").c_str()); SetWindowTextW(independent.hwnd,key.c_str());
        Sleep(1300);
        require(bound(root.hwnd) && tracker.snapshot().audio_lease==lease && lease->valid,"title change retains original instance and audio lease");
        tracker.configure(request); Sleep(150);
        require(tracker.snapshot().audio_lease==lease && lease->valid,"identical settings do not revoke or rebind");
        request.title=key+L" ambiguous"; request.priority=MatchPriority::Executable; tracker.configure(request);
        require(!lease->valid,"rule change immediately revokes old audio identity");
        require(wait_for([&]{auto s=tracker.snapshot();return !s.identity_valid && s.status.find("歧义")!=std::string::npos && !s.audio_lease;}),"same-executable ambiguity stays unbound and silent");
        request.title=key; tracker.configure(request);
        require(wait_for([&]{return bound(independent.hwnd);}),"exact title outranks executable fallback in another instance");
        request.priority=MatchPriority::Class; request.title=key+L" absent"; tracker.configure(request);
        require(wait_for([&]{return tracker.snapshot().status.find("歧义")!=std::string::npos;}),"same-class fallback rejects equal candidates");
        request.path=L"D:/Not-The-Fixture/amwc-window-fixture.exe"; request.title=key; tracker.configure(request);
        require(wait_for([&]{auto s=tracker.snapshot();return !s.identity_valid && s.status.find("等待")!=std::string::npos;}),"full path is a restriction, not a basename hint");
        request.path=root.path; std::replace(request.path.begin(),request.path.end(),L'\\',L'/');
        request.title=key+L" aux"; request.priority=MatchPriority::Title;
        // Case-insensitive ordinal title matching, as in the native preference.
        std::transform(request.title.begin(),request.title.end(),request.title.begin(),[](wchar_t c){return c>=L'a' && c<=L'z'?wchar_t(c-L'a'+L'A'):c;});
        tracker.configure(request);
        require(wait_for([&]{return bound(aux.hwnd);}),"full path with forward separators and title case folding");
        lease=tracker.snapshot().audio_lease; PostMessageW(aux.hwnd,WM_CLOSE,0,0);
        require(wait_for([&]{return !IsWindow(aux.hwnd) && !tracker.snapshot().identity_valid && !lease->valid;}),"destroyed main window invalidates its audio lease");
        SetWindowTextW(root.hwnd,request.title.c_str()); Sleep(1300);
        require(!tracker.snapshot().identity_valid,"disabled reconnection does not promote a later matching window");
        request.reconnect=true; tracker.configure(request);
        require(wait_for([&]{return bound(root.hwnd);}),"enabled reconnection acquires unique replacement");
        SetWindowTextW(independent.hwnd,request.title.c_str());
        request.title=key+L" duplicate"; request.priority=MatchPriority::Title;
        SetWindowTextW(root.hwnd,request.title.c_str()); SetWindowTextW(independent.hwnd,request.title.c_str());
        tracker.configure(request);
        require(wait_for([&]{auto s=tracker.snapshot();return !s.identity_valid && s.status.find("歧义")!=std::string::npos;}),"two exact-title independent instances are not tie-broken");
        request.path.clear(); tracker.configure(request);
        require(wait_for([&]{return tracker.snapshot().status.find("不完整")!=std::string::npos;}),"incomplete rule cannot capture an arbitrary application");
        tracker.stop_tracking();
        std::cout<<"NO AUDIO CAPTURE; identity leases only\n"; return 0;
    } catch(const std::exception &e) { std::cerr<<"FAIL "<<e.what()<<"\n"; return 1; }
}
