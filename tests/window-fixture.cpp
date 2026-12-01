// SPDX-License-Identifier: GPL-2.0-or-later
// Development fixture only; never loaded or launched by the product plugin.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <mmsystem.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <filesystem>

static constexpr wchar_t ClassName[]=L"AMWC.CaptureFixture";
static HWND main_window=nullptr;
static bool child_process=false, tone_enabled=false, smoke=false, ui_stress=false, video_only=false;
static bool audio_test=false, ui_metadata=false;
static double tone_hz=0;
static unsigned stress_step=0, window_serial=0;
static ULONGLONG next_stress=0;
static unsigned sequence=0, smoke_mask=0, smoke_duration=2500;
static DWORD started=0, flash_until=0;
static HANDLE parent_process=nullptr;
static std::vector<unsigned char> wave;
static HWAVEOUT test_output=nullptr;
static WAVEHDR test_buffer{};
static std::vector<HANDLE> children;
static std::vector<HWND> windows;
enum { AddSame=101, AddTool, AddDialog, AddPopup, AddChild, ToggleTone, SyncPulse, Rename, HideMain, MinimizeMain, CloseAux };
static void put16(std::size_t n,std::uint16_t v) { wave[n]=static_cast<unsigned char>(v); wave[n+1]=static_cast<unsigned char>(v>>8); }
static void put32(std::size_t n,std::uint32_t v) { for(unsigned i=0;i<4;++i) wave[n+i]=static_cast<unsigned char>(v>>(i*8)); }
// Test-only control event: deterministic shutdown of this fixture process.
static HANDLE stop_request=nullptr;
static void stop_audio() {
    PlaySoundW(nullptr,nullptr,0);
    if(test_output) {
        waveOutReset(test_output);
        waveOutUnprepareHeader(test_output,&test_buffer,sizeof(test_buffer));
        waveOutClose(test_output); test_output=nullptr;
    }
}
static bool test_flash() {
    MMTIME position{}; position.wType=TIME_SAMPLES;
    return test_output && waveOutGetPosition(test_output,&position,sizeof(position))==MMSYSERR_NOERROR &&
        position.wType==TIME_SAMPLES && position.u.sample%48000<4800;
}
static void make_wave()
{
    constexpr unsigned rate=48000, samples=rate;
    wave.resize(44+samples*2);
    std::memcpy(wave.data(),"RIFF",4); put32(4,static_cast<std::uint32_t>(wave.size()-8));
    std::memcpy(wave.data()+8,"WAVEfmt ",8); put32(16,16); put16(20,1); put16(22,1);
    put32(24,rate); put32(28,rate*2); put16(32,2); put16(34,16);
    std::memcpy(wave.data()+36,"data",4); put32(40,samples*2);
    const double hz=tone_hz>0?tone_hz:(child_process?880.0:440.0);
    for(unsigned i=0;i<samples;++i) {
        // One 100ms tone per second; envelope reduces clicks. No product audio logic.
        const double env=i<4800?std::min({1.0,i/240.0,(4800.0-i)/240.0}):0.0;
        const auto v=static_cast<std::int16_t>(6000*env*std::sin(6.283185307179586*hz*i/rate));
        put16(44+i*2,static_cast<std::uint16_t>(v));
    }
}
static HWND create_window(DWORD ex,DWORD style,HWND owner,int x,int y,int w,int h)
{
    HWND hwnd=CreateWindowExW(ex,ClassName,L"AMWC Same Title",style,x,y,w,h,owner,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(hwnd) { SetWindowLongPtrW(hwnd,GWLP_USERDATA,++window_serial); windows.push_back(hwnd); ShowWindow(hwnd,SW_SHOW); }
    return hwnd;
}
static void add_child()
{
    wchar_t exe[32768]; GetModuleFileNameW(nullptr,exe,32768);
    std::wstring cmd=L"\""+std::wstring(exe)+L"\" --child --parent "+std::to_wstring(GetCurrentProcessId());
    if(video_only) cmd+=L" --no-audio";
    if(audio_test) cmd+=L" --audio-test";
    if(smoke) cmd+=(smoke_duration==15000?L" --probe":(smoke_duration>60000?L" --stability":L" --smoke"));
    STARTUPINFOW si{}; si.cb=sizeof(si); PROCESS_INFORMATION pi{};
    if(CreateProcessW(exe,cmd.data(),nullptr,nullptr,FALSE,0,nullptr,nullptr,&si,&pi)) {
        CloseHandle(pi.hThread); children.push_back(pi.hProcess); smoke_mask|=16;
    } else MessageBoxW(main_window,L"CreateProcess failed",L"Fixture",MB_OK|MB_ICONERROR);
}
static void pulse()
{
    if(video_only) return;
    if(audio_test) {
        if(test_output) return;
        // Continuous test playback avoids reopening PlaySound each second,
        // which adds variable startup truncation/delay unrelated to capture.
        WAVEFORMATEX format{}; format.wFormatTag=WAVE_FORMAT_PCM; format.nChannels=1;
        format.nSamplesPerSec=48000; format.wBitsPerSample=16; format.nBlockAlign=2; format.nAvgBytesPerSec=96000;
        if(waveOutOpen(&test_output,WAVE_MAPPER,&format,0,0,CALLBACK_NULL)!=MMSYSERR_NOERROR) {
            test_output=nullptr; PostQuitMessage(15); return;
        }
        test_buffer={}; test_buffer.lpData=reinterpret_cast<LPSTR>(wave.data()+44);
        test_buffer.dwBufferLength=static_cast<DWORD>(wave.size()-44);
        test_buffer.dwFlags=WHDR_BEGINLOOP|WHDR_ENDLOOP; test_buffer.dwLoops=0xffffffffu;
        if(waveOutPrepareHeader(test_output,&test_buffer,sizeof(test_buffer))!=MMSYSERR_NOERROR ||
           waveOutWrite(test_output,&test_buffer,sizeof(test_buffer))!=MMSYSERR_NOERROR) { stop_audio(); PostQuitMessage(15); }
        return;
    }
    flash_until=GetTickCount()+100;
    PlaySoundW(nullptr,nullptr,0);
    PlaySoundW(reinterpret_cast<LPCWSTR>(wave.data()),nullptr,SND_MEMORY|SND_ASYNC|SND_NODEFAULT);
    InvalidateRect(main_window,nullptr,FALSE);
}
static void command(HWND hwnd,unsigned id)
{
    RECT r{}; GetWindowRect(main_window,&r);
    switch(id) {
    case AddSame: if(create_window(0,WS_OVERLAPPEDWINDOW,nullptr,r.left+150,r.top+80,300,200)) smoke_mask|=1; break;
    case AddTool: if(create_window(WS_EX_TOOLWINDOW,WS_OVERLAPPEDWINDOW,main_window,r.left+260,r.top+150,300,200)) smoke_mask|=2; break;
    case AddDialog: {
        auto h=create_window(WS_EX_DLGMODALFRAME,WS_POPUP|WS_CAPTION|WS_SYSMENU,main_window,r.left+80,r.top+100,360,240);
        if(h) smoke_mask|=4;
        break;
    }
    case AddPopup: {
        auto h=create_window(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,WS_POPUP|WS_BORDER,main_window,r.left+400,r.top+160,260,100);
        if(h) { SetWindowTextW(h,L""); SetTimer(h,2,700,nullptr); smoke_mask|=8; }
        break;
    }
    case AddChild: add_child(); break;
    case ToggleTone: if(video_only) break; tone_enabled=!tone_enabled; stop_audio(); if(tone_enabled) pulse(); break;
    case SyncPulse: if(!video_only) pulse(); break;
    case Rename: SetWindowTextW(hwnd,(L"AMWC Renamed "+std::to_wstring(++sequence)).c_str()); break;
    case HideMain: ShowWindow(main_window,SW_HIDE); SetTimer(main_window,3,3000,nullptr); break;
    case MinimizeMain: ShowWindow(main_window,SW_MINIMIZE); SetTimer(main_window,3,3000,nullptr); break;
    case CloseAux: for(auto h:windows) if(h!=main_window && IsWindow(h)) DestroyWindow(h); break;
    }
}
static LRESULT CALLBACK wndproc(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp)
{
    switch(msg) {
    case WM_SIZE: case WM_WINDOWPOSCHANGED: InvalidateRect(hwnd,nullptr,FALSE); break;
    case WM_COMMAND: command(hwnd,LOWORD(wp)); return 0;
    // Development-only controls; the integration harness addresses verified fixture HWNDs.
    case WM_APP+1:
        if(audio_test && wp>=100 && wp<=4000) { stop_audio(); tone_hz=static_cast<double>(wp); make_wave(); if(tone_enabled) pulse(); }
        return 0;
    case WM_APP+2:
        // Test-only target UI stall, requested by the isolated performance host.
        // Never used by the plugin. Events prove the stall actually occurred.
        if(wp>=100 && wp<=10000) {
            const auto prefix=L"Local\\AMWC.Stall."+std::to_wstring(GetCurrentProcessId());
            auto began=OpenEventW(EVENT_MODIFY_STATE,FALSE,(prefix+L".began").c_str());
            auto ended=OpenEventW(EVENT_MODIFY_STATE,FALSE,(prefix+L".ended").c_str());
            if(began && ended) { SetEvent(began); Sleep(DWORD(wp)); SetEvent(ended); }
            if(began) CloseHandle(began); if(ended) CloseHandle(ended);
        }
        return 0;
    case WM_KEYDOWN:
        if(ui_stress) return 0; // Automated stress must not consume user keystrokes.
        switch(wp) {
        case 'N': command(hwnd,AddSame); break;
        case 'T': command(hwnd,AddTool); break;
        case 'D': command(hwnd,AddDialog); break;
        case 'P': command(hwnd,AddPopup); break;
        case 'C': command(hwnd,AddChild); break;
        case 'A': command(hwnd,ToggleTone); break;
        case 'F': command(hwnd,SyncPulse); break;
        case 'R': command(hwnd,Rename); break;
        case 'H': command(hwnd,HideMain); break;
        case 'M': command(hwnd,MinimizeMain); break;
        case 'X': command(hwnd,CloseAux); break;
        }
        return 0;
    case WM_TIMER:
        if(stop_request && WaitForSingleObject(stop_request,0)==WAIT_OBJECT_0) { DestroyWindow(main_window); return 0; }
        if(wp==2) { KillTimer(hwnd,2); DestroyWindow(hwnd); return 0; }
        if(wp==3) { KillTimer(hwnd,3); ShowWindow(main_window,SW_RESTORE); return 0; }
        if(wp==4) { if(tone_enabled) pulse(); return 0; }
        if(parent_process && WaitForSingleObject(parent_process,0)==WAIT_OBJECT_0) DestroyWindow(main_window);
        if(ui_stress && !child_process && GetTickCount64()>=next_stress) {
            next_stress=GetTickCount64()+500; ++stress_step;
            auto index=stress_step%24;
            if(index==0) command(main_window,AddPopup);
            if(index==2) command(main_window,AddTool);
            if(index==4) { for(auto h:windows) if(h!=main_window && IsWindow(h) && GetWindow(h,GW_OWNER)==main_window) { DestroyWindow(h); break; } }
            HWND aux=nullptr; for(auto h:windows) if(h!=main_window && IsWindow(h) && !GetWindow(h,GW_OWNER)) { aux=h; break; }
            if(aux) {
                if(index==6) ShowWindow(aux,SW_HIDE);
                else if(index==8) ShowWindow(aux,SW_SHOWNA);
                else if(index>=10 && index<20) SetWindowPos(aux,nullptr,250+int(index)*5,180+int(index)*3,300+int(index)*3,240+int(index)*2,SWP_NOZORDER|SWP_NOACTIVATE);
            }
            if(index==22) SetWindowPos(main_window,nullptr,100+(stress_step%4)*10,100,0,0,SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE);
        }
        if(smoke && GetTickCount()-started>smoke_duration) { DestroyWindow(main_window); return 0; }
        InvalidateRect(hwnd,nullptr,FALSE); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(hwnd,&ps); RECT client{}; GetClientRect(hwnd,&client);
        const bool flash=audio_test?test_flash():static_cast<LONG>(flash_until-GetTickCount())>0;
        const unsigned serial=static_cast<unsigned>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
        const COLORREF tint=RGB(30+(serial*67)%170,40+(serial*97)%160,50+(serial*43)%150);
        HBRUSH brush=CreateSolidBrush(flash?RGB(255,255,255):tint);
        FillRect(dc,&client,brush); DeleteObject(brush);
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,flash?RGB(0,0,0):RGB(255,255,255));
        POINT origin{}; ClientToScreen(hwnd,&origin);
        std::wstring text=L"AMWC native test fixture\nPID: "+std::to_wstring(GetCurrentProcessId())+
            L"   HWND: "+std::to_wstring(reinterpret_cast<std::uintptr_t>(hwnd))+
            L"\nClient physical desktop: ("+std::to_wstring(origin.x)+L", "+std::to_wstring(origin.y)+L") "+
            std::to_wstring(client.right)+L" x "+std::to_wstring(client.bottom)+L"\nDPI: "+std::to_wstring(GetDpiForWindow(hwnd))+
            L"\nN same title | T tool | D owned dialog | P 700ms popup\nC child process | A tone on/off | F flash + beep\nR rename | H hide 3s | M minimize 3s | X close auxiliaries\n"+
            (child_process?L"Child: 880Hz":L"Root: 440Hz")+std::wstring(tone_enabled?L" (pulsing)":L" (off)");
        RECT tr=client; tr.left+=12; tr.top+=12; DrawTextW(dc,text.c_str(),-1,&tr,DT_LEFT|DT_TOP|DT_WORDBREAK);
        RECT marker{client.right-64,client.bottom-64,client.right-1,client.bottom-1};
        HBRUSH mark=CreateSolidBrush(tint); FillRect(dc,&marker,mark); DeleteObject(mark);
        // One physical pixel border and 50px markers expose cropping/scaling errors.
        HPEN pen=CreatePen(PS_SOLID,1,RGB(255,220,30)); auto oldpen=SelectObject(dc,pen);
        auto oldbrush=SelectObject(dc,GetStockObject(HOLLOW_BRUSH)); Rectangle(dc,0,0,client.right,client.bottom);
        for(int x=50;x<client.right;x+=50) { MoveToEx(dc,x,client.bottom-12,nullptr); LineTo(dc,x,client.bottom); }
        SelectObject(dc,oldbrush); SelectObject(dc,oldpen); DeleteObject(pen); EndPaint(hwnd,&ps); return 0;
    }
    case WM_DESTROY:
        if(hwnd==main_window) { stop_audio(); PostQuitMessage(0); }
        return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR,int)
{
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    int count=0; auto args=CommandLineToArgvW(GetCommandLineW(),&count);
    if(count==3 && std::wstring(args[1])==L"--stop") {
        auto name=L"Local\\AMWC.Fixture.Stop."+std::to_wstring(wcstoul(args[2],nullptr,10));
        auto event=OpenEventW(EVENT_MODIFY_STATE,FALSE,name.c_str());
        LocalFree(args);
        if(!event) return 20;
        bool ok=SetEvent(event)!=FALSE; CloseHandle(event); return ok?0:21;
    }
    std::filesystem::path monitor_output;
    bool metadata_ok=true;
    for(int i=1;i<count;++i) {
        if(std::wstring(args[i])==L"--no-audio") video_only=true;
        if(std::wstring(args[i])==L"--audio-test") audio_test=true;
        if(std::wstring(args[i])==L"--ui-metadata") ui_metadata=true;
        if(std::wstring(args[i])==L"--monitor-output" && i+1<count) monitor_output=args[++i];
        if(std::wstring(args[i])==L"--tone-hz" && i+1<count) tone_hz=std::clamp(wcstod(args[++i],nullptr),100.0,4000.0);
        if(std::wstring(args[i])==L"--child") child_process=true;
        if(std::wstring(args[i])==L"--smoke") smoke=true;
        if(std::wstring(args[i])==L"--probe") { smoke=true; smoke_duration=15000; }
        if(std::wstring(args[i])==L"--stability") { smoke=true; smoke_duration=900000; }
        if(std::wstring(args[i])==L"--ui-stress") { smoke=true; ui_stress=true; smoke_duration=900000; }
        if(std::wstring(args[i])==L"--integration") { smoke=true; smoke_duration=60000; }
        if(std::wstring(args[i])==L"--duration-seconds" && i+1<count) { smoke=true; smoke_duration=std::clamp<DWORD>(wcstoul(args[++i],nullptr,10),10,86400)*1000; }
        if(std::wstring(args[i])==L"--parent" && i+1<count) parent_process=OpenProcess(SYNCHRONIZE,FALSE,wcstoul(args[++i],nullptr,10));
    }
    LocalFree(args); video_only=video_only || (smoke && !audio_test); if(!video_only) make_wave();
    auto event_name=L"Local\\AMWC.Fixture.Stop."+std::to_wstring(GetCurrentProcessId());
    stop_request=CreateEventW(nullptr,TRUE,FALSE,event_name.c_str());
    if(!stop_request) return 13;
    WNDCLASSW wc{}; wc.lpfnWndProc=wndproc; wc.hInstance=instance; wc.lpszClassName=ClassName;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW); if(!RegisterClassW(&wc)) return 10;
    main_window=create_window(0,WS_OVERLAPPEDWINDOW,nullptr,child_process?600:100,child_process?450:100,1000,700);
    if(!main_window) return 11;
    HMENU menu=CreateMenu();
    const wchar_t *labels[]={L"Same (N)",L"Tool (T)",L"Dialog (D)",L"Popup (P)",L"Child (C)",L"Tone (A)",L"Flash (F)",L"Rename (R)",L"Hide (H)",L"Minimize (M)",L"Close aux (X)"};
    for(unsigned i=0;i<11;++i) AppendMenuW(menu,MF_STRING,AddSame+i,labels[i]);
    if(video_only) { EnableMenuItem(menu,ToggleTone,MF_BYCOMMAND|MF_GRAYED); EnableMenuItem(menu,SyncPulse,MF_BYCOMMAND|MF_GRAYED); }
    SetMenu(main_window,menu); ShowWindow(main_window,SW_SHOW); SetTimer(main_window,1,33,nullptr); SetTimer(main_window,4,1000,nullptr); started=GetTickCount();
    if(audio_test && !video_only) { tone_enabled=true; pulse(); }
    if(smoke && !child_process) { for(unsigned id=AddSame;id<=AddChild;++id) command(main_window,id); }
    if(ui_stress || ui_metadata) {
        SetWindowTextW(main_window,(L"AMWC UI Stability Root "+std::to_wstring(GetCurrentProcessId())).c_str());
        MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); GetMonitorInfoW(MonitorFromWindow(main_window,MONITOR_DEFAULTTONULL),&mi);
        DISPLAY_DEVICEW display{}; display.cb=sizeof(display); EnumDisplayDevicesW(mi.szDevice,0,&display,EDD_GET_DEVICE_INTERFACE_NAME);
        char monitor[2048]{}; WideCharToMultiByte(CP_UTF8,0,display.DeviceID,-1,monitor,2048,nullptr,nullptr);
        if(!monitor_output.empty()) {
            std::ofstream metadata(monitor_output); metadata<<monitor; metadata.close();
            if(!metadata) { metadata_ok=false; DestroyWindow(main_window); }
        }
    }
    MSG msg{}; while(GetMessageW(&msg,nullptr,0,0)>0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    stop_audio();
    bool children_ok=true;
    for(auto h:children) {
        const DWORD child_pid=GetProcessId(h);
        EnumWindows([](HWND w,LPARAM id)->BOOL { DWORD pid=0; GetWindowThreadProcessId(w,&pid); if(pid==static_cast<DWORD>(id)) PostMessageW(w,WM_CLOSE,0,0); return TRUE; },static_cast<LPARAM>(child_pid));
        if(WaitForSingleObject(h,5000)!=WAIT_OBJECT_0) children_ok=false;
        CloseHandle(h);
    }
    if(parent_process) CloseHandle(parent_process);
    if(stop_request) CloseHandle(stop_request);
    if(!metadata_ok) return 14;
    if(smoke && !child_process && (smoke_mask!=31 || !children_ok)) return 12;
    return static_cast<int>(msg.wParam);
}



