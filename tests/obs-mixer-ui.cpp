// SPDX-License-Identifier: GPL-2.0-or-later
// Read-only Windows SDK UI Automation check of our isolated OBS main window.
// No mouse/keyboard input, screen capture, frontend linkage or target injection.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <wrl/client.h>
#include <iostream>
#include <string>
using Microsoft::WRL::ComPtr;
static std::wstring name(IUIAutomationElement *e) { BSTR b{};e->get_CurrentName(&b);std::wstring s=b?b:L"";SysFreeString(b);return s; }
static std::wstring cls(IUIAutomationElement *e) { BSTR b{};e->get_CurrentClassName(&b);std::wstring s=b?b:L"";SysFreeString(b);return s; }
static std::string utf8(const std::wstring &s) { if(s.empty())return {};int n=WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),nullptr,0,nullptr,nullptr);std::string out(n,0);WideCharToMultiByte(CP_UTF8,0,s.data(),static_cast<int>(s.size()),out.data(),n,nullptr,nullptr);return out; }
int wmain(int argc,wchar_t **argv) {
    if(argc!=3) return 2; const DWORD pid=wcstoul(argv[1],nullptr,10); const std::wstring wanted=argv[2];
    struct Window { DWORD pid;HWND hwnd{};LONG area{}; } window{pid};
    EnumWindows([](HWND h,LPARAM p)->BOOL {auto &w=*reinterpret_cast<Window*>(p);DWORD id{};GetWindowThreadProcessId(h,&id);RECT r{};GetWindowRect(h,&r);auto area=(r.right-r.left)*(r.bottom-r.top);if(id==w.pid && IsWindowVisible(h) && !GetWindow(h,GW_OWNER) && area>w.area){w.hwnd=h;w.area=area;}return TRUE;},reinterpret_cast<LPARAM>(&window));
    if(!window.hwnd) return 3;
    if(FAILED(CoInitializeEx(nullptr,COINIT_MULTITHREADED))) return 4;
    int result=5;
    {
        ComPtr<IUIAutomation> ui; ComPtr<IUIAutomationElement> root; ComPtr<IUIAutomationCondition> all; ComPtr<IUIAutomationElementArray> elements; ComPtr<IUIAutomationTreeWalker> walker;
        if(SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&ui))) && SUCCEEDED(ui->ElementFromHandle(window.hwnd,&root)) && SUCCEEDED(ui->CreateTrueCondition(&all)) && SUCCEEDED(root->FindAll(TreeScope_Subtree,all.Get(),&elements)) && SUCCEEDED(ui->get_ControlViewWalker(&walker))) {
            int count{};elements->get_Length(&count); bool mixer=false;
            std::cout<<"UI elements="<<count<<" target="<<utf8(wanted)<<"\n";
            for(int i=0;i<count;++i) {
                ComPtr<IUIAutomationElement> e;elements->GetElement(i,&e);if(!e)continue;
                auto label=name(e.Get());CONTROLTYPEID type{};e->get_CurrentControlType(&type);
                if(label.find(wanted)==std::wstring::npos)continue;
                std::cout<<"MATCH "<<utf8(label)<<" class="<<utf8(cls(e.Get()))<<" type="<<type<<"\n";
                for(unsigned depth=0;depth<9 && e;++depth) {
                    auto c=cls(e.Get()),n=name(e.Get());
                    std::cout<<"ANCESTOR "<<utf8(c)<<" | "<<utf8(n)<<"\n";
                    if(c.find(L"AudioMixer")!=std::wstring::npos || c.find(L"VolumeControl")!=std::wstring::npos || c.find(L"VolControl")!=std::wstring::npos || n==L"Audio Mixer" || n==L"音频混音器" || n==L"混音器") mixer=true;
                    ComPtr<IUIAutomationElement> next;walker->GetParentElement(e.Get(),&next);e=next;
                }
            }
            result=mixer?0:6;
            std::cout<<(mixer?"PASS":"UNVERIFIED")<<" standard mixer row in real OBS accessibility tree\n";
        }
    }
    CoUninitialize();return result;
}
