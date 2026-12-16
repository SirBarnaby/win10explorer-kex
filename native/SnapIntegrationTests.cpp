#include <windows.h>
#include <dwmapi.h>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iterator>
#include <initializer_list>
#include <fstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include "SnapLayout.h"

namespace {
HWND windows[2]{};
bool externalFrames=false;
using Arranged=BOOL(WINAPI*)(HWND);
Arranged arranged{};
RECT work{};
HWND initialForeground{};
// Each line also goes to `live` at once: a run that is cut off still tells.
struct Trace:std::vector<std::string> {
    std::ofstream live;ULONGLONG started=GetTickCount64();
    void Live(const std::string& line){if(live)live<<GetTickCount64()-started<<' '<<line<<std::endl;}
    void push_back(std::string line){Live(line);std::vector<std::string>::push_back(std::move(line));}
} trace;
std::atomic<bool> sizing=false;
std::atomic<LONG> releasedBoundary{};
struct MotionSample { RECT frame; ULONGLONG ms; };
struct MotionRun { std::string name; ULONGLONG ms; unsigned middle; };
bool measuring=false;
ULONGLONG motionStart{};
std::vector<MotionSample> motionSamples;
std::vector<MotionRun> motionRuns;
RECT Frame(HWND h);
std::string Rect(const RECT& r);
void CALLBACK ExternalEvent(HWINEVENTHOOK,DWORD event,HWND window,LONG object,LONG,DWORD,DWORD){
    if(window!=windows[0]&&window!=windows[1])return;
    if(event==EVENT_SYSTEM_MOVESIZESTART)sizing=true;
    else if(event==EVENT_SYSTEM_MOVESIZEEND)sizing=false;
    else if(event==EVENT_OBJECT_LOCATIONCHANGE&&object==OBJID_WINDOW&&measuring&&window==windows[0])
        motionSamples.push_back({Frame(window),GetTickCount64()-motionStart});
}
bool HeaderVisible(HWND frame){
    bool visible=false;
    EnumChildWindows(frame,[](HWND child,LPARAM value)->BOOL{
        wchar_t name[128]{};GetClassNameW(child,name,128);
        if(!wcsncmp(name,L"Win10NativePatch.ExplorerTabs.v2",32)&&IsWindowVisible(child))
            *reinterpret_cast<bool*>(value)=true;
        return TRUE;
    },reinterpret_cast<LPARAM>(&visible));
    return visible&&GetPropW(frame,L"Win10NativePatch.TabsActive.v2");
}
void Pump(unsigned ms){
    ULONGLONG until=GetTickCount64()+ms;
    do{MSG m;while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){TranslateMessage(&m);DispatchMessageW(&m);}Sleep(10);}while(GetTickCount64()<until);
}
std::atomic<int> pressedPart{},lastCommand{}; // What Windows acted on, for the fixture's own windows.
std::atomic<DWORD> busyMs{}; // How long the fixture's own windows take to lay out a new size.
LRESULT CALLBACK WindowProc(HWND h,UINT m,WPARAM w,LPARAM l){
    if(m==WM_NCLBUTTONDOWN)pressedPart=static_cast<int>(w);if(m==WM_SYSCOMMAND)lastCommand=static_cast<int>(w);
    if(m==WM_SIZE&&busyMs)Sleep(busyMs);
    if(m==WM_ENTERSIZEMOVE)sizing=true;if(m==WM_EXITSIZEMOVE)sizing=false;
    LRESULT result=DefWindowProcW(h,m,w,l);
    if(measuring&&h==windows[0]&&m==WM_WINDOWPOSCHANGED)motionSamples.push_back({Frame(h),GetTickCount64()-motionStart});
    return result;
}
RECT Frame(HWND h){RECT r{};if(FAILED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r))))GetWindowRect(h,&r);return r;}
bool Near(long a,long b){return abs(a-b)<=3;}
// Waits for a state instead of a fixed time: returns as soon as `condition`
// holds, or false once `ms` has passed. The old fixed wait is the bound.
template<class Condition> bool WaitUntil(Condition condition,unsigned ms){
    const ULONGLONG until=GetTickCount64()+ms;
    for(;;){if(condition())return true;if(GetTickCount64()>=until)return false;Pump(10);}
}
bool SnapAssistShown(){
    wchar_t name[64]{};GetClassNameW(GetForegroundWindow(),name,64);
    return snap::SnapAssistClass(name);
}
bool DismissSnapAssist(){
    // Windows 10 Snap Assist offers windows for the other half after a snap.
    // A user dismisses it before acting on another window; so does the fixture.
    if(!SnapAssistShown())return false;
    INPUT esc[2]{};for(auto& i:esc){i.type=INPUT_KEYBOARD;i.ki.wVk=VK_ESCAPE;}esc[1].ki.dwFlags=KEYEVENTF_KEYUP;
    SendInput(2,esc,sizeof(INPUT));WaitUntil([]{return !SnapAssistShown();},600);Pump(50);trace.push_back("snap assist dismissed");return true;
}
// Snap Assist opens a few hundred milliseconds after a side snap. Meeting it
// here, rather than during the next command, keeps that command's focus from
// being taken mid-way (15 Nov 2026: "--apply right" cancelled by it).
void SettleSnapAssist(unsigned ms=700){if(WaitUntil(SnapAssistShown,ms))DismissSnapAssist();}
// Windows lets a process take the foreground only in some states. Joining the
// current foreground thread's input for the call is the documented way in.
bool TakeForeground(HWND h){
    HWND current=GetForegroundWindow();const DWORD self=GetCurrentThreadId(),other=current?GetWindowThreadProcessId(current,nullptr):0;
    const bool joined=other&&other!=self&&AttachThreadInput(self,other,TRUE);
    BringWindowToTop(h);SetForegroundWindow(h);
    if(joined)AttachThreadInput(self,other,FALSE);
    return WaitUntil([h]{return GetForegroundWindow()==h;},500);
}
bool ClickToFront(HWND h){
    SetWindowPos(h,HWND_TOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    RECT r=Frame(h);BOOL cursor=SetCursorPos((r.left+r.right)/2,(r.top+r.bottom)/2);DWORD cursorError=GetLastError();
    INPUT click[2]{};for(auto& i:click)i.type=INPUT_MOUSE;
    click[0].mi.dwFlags=MOUSEEVENTF_LEFTDOWN;click[1].mi.dwFlags=MOUSEEVENTF_LEFTUP;
    UINT sent=SendInput(2,click,sizeof(INPUT));DWORD inputError=GetLastError();
    POINT point{};GetCursorPos(&point);HWND hit=WindowFromPoint(point);wchar_t hitClass[100]{};GetClassNameW(hit,hitClass,100);
    std::string type;for(auto ch:hitClass){if(!ch)break;type+=ch<128?static_cast<char>(ch):'?';}
    trace.push_back("click sent="+std::to_string(sent)+" error="+std::to_string(inputError)+" cursor="+std::to_string(cursor)+" cursorError="+std::to_string(cursorError)+" x="+std::to_string(point.x)+" y="+std::to_string(point.y)+" hit="+std::to_string(reinterpret_cast<ULONG_PTR>(hit))+" class="+type);
    bool focused=sent==2&&WaitUntil([h]{return GetForegroundWindow()==h;},500);
    SetWindowPos(h,HWND_NOTOPMOST,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
    return focused;
}
// Puts `h` in front for the next command. Up to three attempts, each recorded
// in the trace; the product checks that follow are unchanged.
bool Focus(HWND h){
    for(int attempt=1;attempt<=3;++attempt){
        DismissSnapAssist();
        BOOL cloaked{};DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked));
        trace.push_back("visible="+std::to_string(IsWindowVisible(h))+" enabled="+std::to_string(IsWindowEnabled(h))+" cloaked="+std::to_string(cloaked)+" style="+std::to_string(GetWindowLongPtrW(h,GWL_STYLE))+" ex="+std::to_string(GetWindowLongPtrW(h,GWL_EXSTYLE)));
        if(TakeForeground(h)||ClickToFront(h)){if(attempt>1)trace.push_back("focus attempt="+std::to_string(attempt));return true;}
        wchar_t name[64]{};GetClassNameW(GetForegroundWindow(),name,64);std::string fg;for(wchar_t c:name){if(!c)break;fg+=c<128?static_cast<char>(c):'?';}
        trace.push_back("focus attempt="+std::to_string(attempt)+" failed fg="+fg);
    }
    return false;
}
// After a command that may move `h`: returns once its frame has changed and
// then held still for 150 ms, or after `ms` when nothing moves (a check that
// expects no movement waits the full bound, as before).
void WaitSettled(HWND h,RECT before,BOOL zoomedBefore,unsigned ms){
    const ULONGLONG start=GetTickCount64();
    if(!WaitUntil([&]{RECT now=Frame(h);return !EqualRect(&now,&before)||IsZoomed(h)!=zoomedBefore;},ms))return;
    RECT last=Frame(h);ULONGLONG still=GetTickCount64();
    while(GetTickCount64()-start<ms+600){Pump(10);RECT now=Frame(h);if(!EqualRect(&now,&last)){last=now;still=GetTickCount64();}else if(GetTickCount64()-still>=150)break;}
}
bool NativeSide(HWND h,WORD key){
    bool focused=Focus(h);
    trace.push_back("focus="+std::to_string(focused)+" foreground="+std::to_string(reinterpret_cast<ULONG_PTR>(GetForegroundWindow()))+" wanted="+std::to_string(reinterpret_cast<ULONG_PTR>(h)));
    if(!focused)return false;
    INPUT in[4]{};for(auto& i:in)i.type=INPUT_KEYBOARD;
    in[0].ki.wVk=VK_LWIN;in[1].ki.wVk=key;in[2].ki.wVk=key;in[2].ki.dwFlags=KEYEVENTF_KEYUP;in[3].ki.wVk=VK_LWIN;in[3].ki.dwFlags=KEYEVENTF_KEYUP;
    RECT before=Frame(h);const BOOL zoomed=IsZoomed(h);
    UINT sent=SendInput(4,in,sizeof(INPUT));DWORD error=GetLastError();
    WaitSettled(h,before,zoomed,1000);SettleSnapAssist();
    trace.push_back("sent="+std::to_string(sent)+" error="+std::to_string(error)+" arranged="+std::to_string(arranged(h))+" zoomed="+std::to_string(IsZoomed(h)));
    return sent==4&&arranged&&arranged(h);
}
bool Place(HWND h,RECT wanted){
    RECT outer{};GetWindowRect(h,&outer);RECT frame=Frame(h);
    return SetWindowPos(h,nullptr,wanted.left-(frame.left-outer.left),wanted.top-(frame.top-outer.top),
        wanted.right-wanted.left+(outer.right-outer.left)-(frame.right-frame.left),
        wanted.bottom-wanted.top+(outer.bottom-outer.top)-(frame.bottom-frame.top),SWP_NOACTIVATE|SWP_NOZORDER)!=FALSE;
}
bool Mouse(DWORD flags){INPUT in{};in.type=INPUT_MOUSE;in.mi.dwFlags=flags;return SendInput(1,&in,sizeof(in))==1;}
bool MovePointer(long x,long y){
    INPUT input{};input.type=INPUT_MOUSE;
    LONG width=GetSystemMetrics(SM_CXVIRTUALSCREEN)-1,height=GetSystemMetrics(SM_CYVIRTUALSCREEN)-1;
    if(width<=0||height<=0)return false;
    input.mi.dx=static_cast<LONG>((static_cast<long long>(x-GetSystemMetrics(SM_XVIRTUALSCREEN))*65535+width/2)/width);
    input.mi.dy=static_cast<LONG>((static_cast<long long>(y-GetSystemMetrics(SM_YVIRTUALSCREEN))*65535+height/2)/height);
    input.mi.dwFlags=MOUSEEVENTF_MOVE|MOUSEEVENTF_ABSOLUTE|MOUSEEVENTF_VIRTUALDESK|MOUSEEVENTF_MOVE_NOCOALESCE;
    return SendInput(1,&input,sizeof(input))==1;
}
bool SendGestureKeys(WORD arrow);
bool DragDivider(long from,long to,WORD immediate=0){
    if(!Focus(windows[0]))return false;
    const long y=work.top+(work.bottom-work.top)/2;
    SetCursorPos(work.left+80,y);Pump(200);
    RECT startLeft=Frame(windows[0]),startRight=Frame(windows[1]);
    trace.push_back("divider requestedFrom="+std::to_string(from)+" currentLeft="+std::to_string(startLeft.right)+" currentRight="+std::to_string(startRight.left)+" target="+std::to_string(to));
    from=startLeft.right-1;
    sizing=false;
    bool delivered=false;std::atomic<bool> done=false;
    std::thread input([&]{
        MovePointer(from,y);Sleep(900);
        HWND hit=WindowFromPoint(POINT{from,y});wchar_t type[128]{};GetClassNameW(hit,type,128);std::string name;for(wchar_t c:type){if(!c)break;name+=c<128?static_cast<char>(c):'?';}
        DWORD_PTR part{};SendMessageTimeoutW(hit,WM_NCHITTEST,0,MAKELPARAM(from,y),SMTO_ABORTIFHUNG,150,&part);
        trace.push_back("divider hit="+std::to_string(reinterpret_cast<ULONG_PTR>(hit))+" class="+name+" part="+std::to_string(part));
        bool down=Mouse(MOUSEEVENTF_LEFTDOWN);
        ULONGLONG ready=GetTickCount64()+1200;while(!sizing&&GetTickCount64()<ready)Sleep(5);
        Sleep(60);GUITHREADINFO gui{sizeof(gui)};GetGUIThreadInfo(0,&gui);trace.push_back("divider capture="+std::to_string(reinterpret_cast<ULONG_PTR>(gui.hwndCapture))+" sizing="+std::to_string(sizing.load()));
        for(int step=1;step<=20;++step){MovePointer(from+(to-from)*step/20,y);Sleep(20);}
        ULONGLONG settled=GetTickCount64()+500;while(abs(Frame(windows[0]).right-to)>3&&GetTickCount64()<settled)Sleep(10);
        bool up=Mouse(MOUSEEVENTF_LEFTUP);
        // The completed resize is where Windows ends the sizing loop, not the
        // frame at the button-up instant (a window may still be applying the
        // last pointer move). A gesture cannot interleave with a live drag.
        ULONGLONG ended=GetTickCount64()+1500;while(sizing&&GetTickCount64()<ended)Sleep(5);
        releasedBoundary=Frame(windows[0]).right;
        if(immediate)SendGestureKeys(immediate);
        delivered=down&&up;done=true;
    });
    // The input thread's own steps are bounded (about 4.3 s at most); wait for
    // it to finish instead of a fixed 4.4 s, then let the frames settle.
    WaitUntil([&]{return done.load();},6000);input.join();Pump(300);
    // Judged by where the two end up; a busy guest only takes longer.
    WaitUntil([&]{const long line=Frame(windows[0]).right;return Near(line,to)&&Near(Frame(windows[1]).left,line);},immediate?0:4000);Pump(immediate?0:300);
    trace.push_back("divider afterLeft="+std::to_string(Frame(windows[0]).right)+" afterRight="+std::to_string(Frame(windows[1]).left));return delivered;
}
bool PairAt(long boundary){RECT a=Frame(windows[0]),b=Frame(windows[1]);return Near(a.left,work.left)&&Near(a.right,boundary)&&Near(b.left,boundary)&&Near(b.right,work.right)&&Near(a.top,work.top)&&Near(b.top,work.top)&&Near(a.bottom,work.bottom)&&Near(b.bottom,work.bottom);}
bool SharedResize(long before,long requested){
    RECT a=Frame(windows[0]),b=Frame(windows[1]);long movement=a.right-before,wanted=requested-before;
    return arranged(windows[0])&&arranged(windows[1])&&PairAt(a.right)&&
        ((wanted<0&&movement<0)||(wanted>0&&movement>0))&&abs(movement)>=abs(wanted)/2&&b.left!=before;
}
bool Product(HWND h,const wchar_t* action){
    if(!Focus(h))return false;
    wchar_t module[32768]{};GetModuleFileNameW(nullptr,module,32768);std::wstring program=module;program=program.substr(0,program.find_last_of(L"\\"))+L"\\NativeSnap.exe";
    std::wstring command=L"\""+program+L"\" --apply "+action+L" "+std::to_wstring(reinterpret_cast<ULONG_PTR>(h));
    STARTUPINFOW startup{sizeof(startup)};PROCESS_INFORMATION process{};
    if(!CreateProcessW(program.c_str(),command.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process))return false;
    CloseHandle(process.hThread);const ULONGLONG started=GetTickCount64(),deadline=started+10000;
    while(WaitForSingleObject(process.hProcess,0)==WAIT_TIMEOUT&&GetTickCount64()<deadline)Pump(10);
    DWORD status=2;GetExitCodeProcess(process.hProcess,&status);if(status==STILL_ACTIVE)TerminateProcess(process.hProcess,3);
    CloseHandle(process.hProcess);
    HWND fg=GetForegroundWindow();wchar_t fgClass[64]{};GetClassNameW(fg,fgClass,64);std::string fgName;for(wchar_t c:fgClass){if(!c)break;fgName+=c<128?static_cast<char>(c):'?';}
    RECT f=Frame(h);
    trace.push_back("product status="+std::to_string(status)+" arranged="+std::to_string(arranged(h))+" frame="+Rect(f)+" fg="+fgName+(GetTickCount64()-started>2000?" slow="+std::to_string(GetTickCount64()-started):""));
    if(status==0)SettleSnapAssist();
    return status==0;
}
bool SendGestureKeys(WORD arrow){
    INPUT keys[8]{};for(auto& i:keys)i.type=INPUT_KEYBOARD;
    WORD sequence[]={VK_CONTROL,VK_MENU,VK_LWIN,arrow,arrow,VK_LWIN,VK_MENU,VK_CONTROL};
    for(int i=0;i<8;++i){keys[i].ki.wVk=sequence[i];keys[i].ki.dwFlags=(i>=4?KEYEVENTF_KEYUP:0)|((i==3||i==4)?KEYEVENTF_EXTENDEDKEY:0);}
    return SendInput(8,keys,sizeof(INPUT))==8;
}
bool Gesture(HWND h,WORD arrow){
    if(!Focus(h))return false;
    RECT before=Frame(h);const BOOL zoomed=IsZoomed(h);
    bool sent=SendGestureKeys(arrow);WaitSettled(h,before,zoomed,1100);SettleSnapAssist(400);
    trace.push_back("gesture arrow="+std::to_string(arrow)+" before="+Rect(before)+" after="+Rect(Frame(h))+" zoomed="+std::to_string(IsZoomed(h))+" arranged="+std::to_string(arranged(h)));
    return sent;
}
MotionRun MeasureGesture(const char* name,WORD arrow,RECT destination){
    bool focused=Focus(windows[0]);motionSamples.clear();motionStart=GetTickCount64();measuring=true;
    bool sent=focused&&SendGestureKeys(arrow),finished=false;
    while(sent&&GetTickCount64()-motionStart<2000){
        Pump(1);RECT current=Frame(windows[0]);
        if(externalFrames)motionSamples.push_back({current,GetTickCount64()-motionStart});
        if(Near(current.left,destination.left)&&Near(current.top,destination.top)&&Near(current.right,destination.right)&&Near(current.bottom,destination.bottom)){finished=true;break;}
    }
    ULONGLONG elapsed=GetTickCount64()-motionStart;measuring=false;
    unsigned middle=0;for(const auto& sample:motionSamples)if(sample.frame.left>work.left+3&&sample.frame.right<work.right-3)++middle;
    RECT finalFrame=Frame(windows[0]);
    trace.push_back(std::string(name)+" final="+std::to_string(finalFrame.left)+","+std::to_string(finalFrame.top)+","+std::to_string(finalFrame.right)+","+std::to_string(finalFrame.bottom)+" foreground="+std::to_string(reinterpret_cast<ULONG_PTR>(GetForegroundWindow()))+" arranged="+std::to_string(arranged(windows[0])));
    MotionRun run{name,finished?elapsed:2000,middle};motionRuns.push_back(run);Pump(150);SettleSnapAssist(500);return run;
}
std::string Rect(const RECT& r){return "["+std::to_string(r.left)+","+std::to_string(r.top)+","+std::to_string(r.right)+","+std::to_string(r.bottom)+"]";}
// Puts `h` back to floating (Windows forgets its arranged state), then at
// `wanted`, as an app that opens there by itself would be.
bool Unsnapped(HWND h,RECT wanted){
    ShowWindow(h,SW_RESTORE);Pump(150);
    if(arranged(h)){ShowWindow(h,SW_RESTORE);Pump(150);}
    const bool placed=Place(h,wanted);Pump(200);
    trace.push_back("unsnapped frame="+Rect(Frame(h))+" arranged="+std::to_string(arranged(h)));
    return placed&&!arranged(h);
}
bool Same(const RECT& a,const RECT& b){return Near(a.left,b.left)&&Near(a.top,b.top)&&Near(a.right,b.right)&&Near(a.bottom,b.bottom);}
// The first visible receiver overlay of `type` (containing `at`, when given).
bool Overlay(const wchar_t* type,RECT* found=nullptr,const POINT* at=nullptr){
    for(HWND w=FindWindowExW(nullptr,nullptr,type,nullptr);w;w=FindWindowExW(nullptr,w,type,nullptr)){
        RECT r{};
        if(!IsWindowVisible(w)||!GetWindowRect(w,&r)||(at&&!PtInRect(&r,*at)))continue;
        if(found)*found=r;
        return true;
    }
    return false;
}
bool DividerBarShown(){return Overlay(snap::DividerClass);}
// What a row drag showed: Windows' look is a dark strip on hover, a 16 px
// black bar centred on the dragged edge (at 96 DPI) and a dim on release.
struct RowDrag {bool delivered{},hover{},bar{},centred{},dim{};};
// Drags the top edge of `h` from its frame's top line to `to` in `steps`
// pointer moves `pause` ms apart, as a user would.
RowDrag DragTopEdge(HWND h,long to,int steps=20,DWORD pause=20){
    RowDrag seen;
    if(!Focus(h))return seen;
    RECT start=Frame(h);const long x=(start.left+start.right)/2,from=start.top;
    sizing=false;std::atomic<bool> done=false;
    auto sampleBar=[&]{
        RECT bar{};
        if(!Overlay(snap::DividerClass,&bar))return;
        seen.bar=true;
        const long edge=Frame(h).top;
        if(bar.bottom-bar.top==MulDiv(16,static_cast<int>(GetDpiForWindow(h)),96)&&std::abs((bar.top+bar.bottom)/2-edge)<=2)seen.centred=true;
    };
    std::thread input([&]{
        MovePointer(x,from);Sleep(600);
        const POINT at{x,from};seen.hover=Overlay(snap::DimClass,nullptr,&at);
        HWND hit=WindowFromPoint(at);DWORD_PTR part{};
        SendMessageTimeoutW(hit,WM_NCHITTEST,0,MAKELPARAM(x,from),SMTO_ABORTIFHUNG,150,&part);
        trace.push_back("top edge hit="+std::to_string(reinterpret_cast<ULONG_PTR>(hit))+" part="+std::to_string(part)+" hover="+std::to_string(seen.hover));
        bool down=Mouse(MOUSEEVENTF_LEFTDOWN);
        ULONGLONG ready=GetTickCount64()+1200;while(!sizing&&GetTickCount64()<ready)Sleep(5);
        GUITHREADINFO gui{sizeof(gui)};GetGUIThreadInfo(0,&gui);
        trace.push_back("top edge sizing="+std::to_string(sizing.load())+" capture="+std::to_string(reinterpret_cast<ULONG_PTR>(gui.hwndCapture))+" moving="+std::to_string((gui.flags&GUI_INMOVESIZE)!=0));
        for(int step=1;step<=steps;++step){MovePointer(x,from+(to-from)*step/steps);Sleep(pause);sampleBar();}
        Sleep(150);sampleBar();
        bool up=Mouse(MOUSEEVENTF_LEFTUP);
        ULONGLONG dimUntil=GetTickCount64()+400;
        while(GetTickCount64()<dimUntil&&!seen.dim){seen.dim=Overlay(snap::DimClass);Sleep(5);}
        ULONGLONG ended=GetTickCount64()+1500;while(sizing&&GetTickCount64()<ended)Sleep(5);
        seen.delivered=down&&up;done=true;
    });
    WaitUntil([&]{return done.load();},6000+steps*pause);input.join();Pump(400);
    trace.push_back("top edge after="+Rect(Frame(h))+" bar="+std::to_string(seen.bar)+" centred="+std::to_string(seen.centred)+
        " dim="+std::to_string(seen.dim)+" barAfter="+std::to_string(DividerBarShown()));
    return seen;
}
// After a long row drag, the window above must end on the dragged top edge
// once the receiver has settled (a slow window can trail the pointer by
// seconds: Explorer in the lab takes about 7 s for a 60-step drag).
bool RowsMeet(){
    WaitUntil([]{return Near(Frame(windows[0]).bottom,Frame(windows[1]).top);},9000);
    trace.push_back("rows top="+Rect(Frame(windows[0]))+" bottom="+Rect(Frame(windows[1])));
    return Near(Frame(windows[0]).bottom,Frame(windows[1]).top)&&Near(Frame(windows[0]).left,Frame(windows[1]).left);
}
// Divider study: pictures and frame timelines of Windows' own column bar and
// of the receiver's bars, so the receiver's look can be matched to Windows'.
// Files go to `dir`: BMP crops and full screens, and divider-study.json.
struct Study {
    std::wstring dir;std::string json;unsigned pictures{};
    void Note(const std::string& entry){json+=(json.empty()?"":",")+entry;}
    // Saves the screen rectangle `r` as a 24-bit BMP named `name`.
    void Picture(const std::string& name,RECT r){
        RECT screen{GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),0,0};
        screen.right=screen.left+GetSystemMetrics(SM_CXVIRTUALSCREEN);screen.bottom=screen.top+GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if(!IntersectRect(&r,&r,&screen))return;
        const int w=r.right-r.left,h=r.bottom-r.top,stride=(w*3+3)&~3;
        HDC source=GetDC(nullptr),memory=CreateCompatibleDC(source);
        BITMAPINFO info{};info.bmiHeader={sizeof(BITMAPINFOHEADER),w,h,1,24,BI_RGB};
        void* bits{};HBITMAP bitmap=CreateDIBSection(source,&info,DIB_RGB_COLORS,&bits,nullptr,0);
        if(bitmap&&bits){
            HGDIOBJ old=SelectObject(memory,bitmap);
            BitBlt(memory,0,0,w,h,source,r.left,r.top,SRCCOPY|CAPTUREBLT);
            SelectObject(memory,old);GdiFlush();
            BITMAPFILEHEADER file{0x4D42,static_cast<DWORD>(sizeof(BITMAPFILEHEADER)+sizeof(BITMAPINFOHEADER)+stride*h),0,0,sizeof(BITMAPFILEHEADER)+sizeof(BITMAPINFOHEADER)};
            std::ofstream out(std::filesystem::path(dir+L"\\"+std::wstring(name.begin(),name.end())+L".bmp"),std::ios::binary);
            out.write(reinterpret_cast<const char*>(&file),sizeof(file));
            out.write(reinterpret_cast<const char*>(&info.bmiHeader),sizeof(BITMAPINFOHEADER));
            out.write(static_cast<const char*>(bits),static_cast<std::streamsize>(stride)*h);
            ++pictures;
        }
        if(bitmap)DeleteObject(bitmap);
        DeleteDC(memory);ReleaseDC(nullptr,source);
    }
};
// Every visible receiver bar, as JSON.
std::string Bars(){
    std::string list;HWND bar=nullptr;
    while((bar=FindWindowExW(nullptr,bar,snap::DividerClass,nullptr))!=nullptr){
        if(!IsWindowVisible(bar))continue;
        RECT r{};GetWindowRect(bar,&r);list+=(list.empty()?"":",")+Rect(r);
    }
    return "["+list+"]";
}
std::string Sample(ULONGLONG start,const char* phase){
    return "{\"ms\":"+std::to_string(GetTickCount64()-start)+",\"phase\":\""+phase+"\",\"a\":"+Rect(Frame(windows[0]))+",\"b\":"+Rect(Frame(windows[1]))+
        ",\"bars\":"+Bars()+",\"sizing\":"+(sizing?"true":"false")+"}";
}
// Presses at `from`, moves to `to` in `steps`, releases. Pictures of `crop`
// at hover, press, during the drag and on a timeline after release; every
// step is sampled. Runs the input on its own thread, as DragDivider does.
void StudyDrag(Study& study,const std::string& name,POINT from,POINT to,int steps,DWORD stepMs,RECT crop,bool pictures){
    sizing=false;std::atomic<bool> done=false;
    std::thread input([&]{
        const ULONGLONG start=GetTickCount64();
        MovePointer(from.x,from.y);
        for(DWORD at:{0u,150u,400u,800u}){while(GetTickCount64()-start<at)Sleep(2);if(pictures)study.Picture(name+"-hover-"+std::to_string(at),crop);}
        study.Note(Sample(start,"hover"));
        Mouse(MOUSEEVENTF_LEFTDOWN);
        ULONGLONG ready=GetTickCount64()+1200;while(!sizing&&GetTickCount64()<ready)Sleep(5);
        if(pictures){Sleep(30);study.Picture(name+"-press",crop);}
        study.Note(Sample(start,"press"));
        for(int step=1;step<=steps;++step){
            MovePointer(from.x+(to.x-from.x)*step/steps,from.y+(to.y-from.y)*step/steps);Sleep(stepMs);
            study.Note(Sample(start,"drag"));
            if(pictures&&(step==steps/4||step==steps/2||step==steps))study.Picture(name+"-drag-"+std::to_string(step),crop);
        }
        Sleep(300);study.Note(Sample(start,"hold"));
        if(pictures){study.Picture(name+"-hold",crop);
            RECT whole{GetSystemMetrics(SM_XVIRTUALSCREEN),GetSystemMetrics(SM_YVIRTUALSCREEN),0,0};
            whole.right=whole.left+GetSystemMetrics(SM_CXVIRTUALSCREEN);whole.bottom=whole.top+GetSystemMetrics(SM_CYVIRTUALSCREEN);
            study.Picture(name+"-hold-full",whole);}
        Mouse(MOUSEEVENTF_LEFTUP);
        const ULONGLONG released=GetTickCount64();
        for(DWORD at:{0u,16u,33u,66u,100u,150u,250u,400u,700u}){
            while(GetTickCount64()-released<at)Sleep(1);
            if(pictures)study.Picture(name+"-release-"+std::to_string(at),crop);
            study.Note(Sample(start,"release"));
        }
        // A slow window (Explorer) may still be working through the drag:
        // Windows ends its sizing loop only once the window has caught up.
        ULONGLONG ended=GetTickCount64()+5000;while(sizing&&GetTickCount64()<ended)Sleep(5);
        study.Note("{\"loopEndedMs\":"+std::to_string(GetTickCount64()-released)+"}");
        for(DWORD after:{0u,100u,300u,800u}){Sleep(after);study.Note(Sample(start,"settled"));}
        if(pictures)study.Picture(name+"-settled",crop);
        done=true;
    });
    WaitUntil([&]{return done.load();},25000);input.join();Pump(300);
}
// Arranges the pair as `left`/`right` halves with Windows' own command, or
// stacks it in the right column with the product.
// The top window snaps up beside the bottom window where that one still is,
// so after a drag moved the row line it takes a second round to meet at half.
// Reliability sweep of the row line between two stacked windows, as hands
// grab it: on the line and a few pixels under it (the lower window's caption,
// where Windows' own 16 px divider band still resizes), with either window in
// front, up and down. After every drag the outer edges must not have moved,
// the windows must meet, and the line must have followed the pointer.
struct Sweep {int total{},outer{},meet{},follow{};};
bool Stacked(){
    const RECT a=Frame(windows[0]),b=Frame(windows[1]);
    return Near(a.top,work.top)&&Near(b.bottom,work.bottom)&&Near(a.bottom,b.top)&&Near(a.left,b.left)&&Near(a.right,work.right)&&Near(b.right,work.right);
}
bool StudyStack();
// The smallest height a window takes, asked the way Windows asks.
long MinimumHeight(HWND h){
    MINMAXINFO info{};info.ptMinTrackSize={GetSystemMetrics(SM_CXMINTRACK),GetSystemMetrics(SM_CYMINTRACK)};info.ptMaxTrackSize={GetSystemMetrics(SM_CXMAXTRACK),GetSystemMetrics(SM_CYMAXTRACK)};
    DWORD_PTR answer{};SendMessageTimeoutW(h,WM_GETMINMAXINFO,0,reinterpret_cast<LPARAM>(&info),SMTO_ABORTIFHUNG,1000,&answer);
    RECT outer{};GetWindowRect(h,&outer);const RECT f=Frame(h);
    return info.ptMinTrackSize.y-(f.top-outer.top)-(outer.bottom-f.bottom);
}
// Where a row line dragged to `y` belongs: neither window under its minimum.
long RowLine(long y){return std::clamp(y,work.top+MinimumHeight(windows[0]),work.bottom-MinimumHeight(windows[1]));}
// floatTop: how far down the windows floated before they were stacked. Windows
// keeps that place for a snapped window, and a jump back to it only shows when
// it is far from the snapped one.
Sweep RowGrabSweep(long floatTop,long distance){
    Sweep sweep;
    auto stack=[&]{
        for(int i=0;i<2;++i)Unsnapped(windows[i],RECT{work.right-900-i*60,work.top+floatTop+i*40,work.right-200-i*60,work.top+floatTop+450+i*40});
        return StudyStack();
    };
    stack();
    for(int front=0;front<2;++front)for(const long offset:{0L,2L,4L,6L,8L})for(const long direction:{-1L,1L}){
        ++sweep.total;
        if(!Stacked()&&!stack()){trace.push_back("sweep: stack failed");continue;}
        const RECT bottom=Frame(windows[1]);
        const long x=(bottom.left+bottom.right)/2,line=bottom.top,wanted=RowLine(line+direction*distance);
        if(!Focus(windows[front])){trace.push_back("sweep: focus failed");continue;}
        std::atomic<bool> done=false;LRESULT part{};HWND hit{};
        long strayTop=0,strayBottom=0; // The outer edges' furthest from home, at any step.
        auto watch=[&]{strayTop=std::max(strayTop,std::abs(Frame(windows[0]).top-work.top));strayBottom=std::max(strayBottom,std::abs(Frame(windows[1]).bottom-work.bottom));};
        std::thread input([&]{
            MovePointer(x,line+offset);Sleep(250);
            hit=WindowFromPoint(POINT{x,line+offset});DWORD_PTR answer{};
            SendMessageTimeoutW(GetAncestor(hit,GA_ROOT),WM_NCHITTEST,0,MAKELPARAM(x,line+offset),SMTO_ABORTIFHUNG,150,&answer);part=static_cast<LRESULT>(answer);
            Mouse(MOUSEEVENTF_LEFTDOWN);Sleep(60);
            for(int step=1;step<=12;++step){MovePointer(x,line+offset+direction*distance*step/12);Sleep(16);watch();}
            Sleep(120);watch();Mouse(MOUSEEVENTF_LEFTUP);
            for(int look=0;look<20;++look){Sleep(15);watch();}
            done=true;
        });
        WaitUntil([&]{return done.load();},8000);input.join();
        WaitUntil([]{return Stacked();},6000);Pump(300);
        const RECT a=Frame(windows[0]),b=Frame(windows[1]);
        const bool outer=Near(a.top,work.top)&&Near(b.bottom,work.bottom),meet=Near(a.bottom,b.top)&&Near(a.left,b.left),
                   follow=std::abs(b.top-wanted)<=12;
        sweep.outer+=outer;sweep.meet+=meet;sweep.follow+=follow;
        trace.push_back("sweep float="+std::to_string(floatTop)+" front="+std::to_string(front)+" offset="+std::to_string(offset)+" dir="+std::to_string(direction)+
            " hit="+std::to_string(GetAncestor(hit,GA_ROOT)==windows[0]?0:GetAncestor(hit,GA_ROOT)==windows[1]?1:-1)+" part="+std::to_string(part)+" pressed="+std::to_string(pressedPart.load())+" command="+std::to_string(lastCommand.load())+
            " top="+Rect(a)+" bottom="+Rect(b)+" wanted="+std::to_string(wanted)+" stray="+std::to_string(strayTop)+","+std::to_string(strayBottom)+
            " arranged="+std::to_string(arranged(windows[0]))+std::to_string(arranged(windows[1]))+(outer&&meet&&follow?" ok":" FAIL"));
    }
    return sweep;
}
// Snapping sweep: the stack and the halves, rebuilt from each other several
// times with the product's own commands; every arrangement must land.
std::pair<int,int> SnapSweep(){
    int total=0,good=0;
    for(int round=0;round<5;++round){
        ++total;
        const bool stack=Product(windows[0],L"right")&&Product(windows[0],L"up")&&Product(windows[1],L"right")&&Product(windows[1],L"down")&&Stacked();
        good+=stack;
        ++total;
        // The halves take over the column line the stack used.
        const long middle=Frame(windows[1]).left;
        const bool halves=Product(windows[0],L"left")&&Product(windows[1],L"right")&&
            Same(Frame(windows[0]),RECT{work.left,work.top,middle,work.bottom})&&Same(Frame(windows[1]),RECT{middle,work.top,work.right,work.bottom});
        good+=halves;
        if(!stack||!halves)trace.push_back("snap sweep round="+std::to_string(round)+" stack="+std::to_string(stack)+" halves="+std::to_string(halves)+
            " a="+Rect(Frame(windows[0]))+" b="+Rect(Frame(windows[1])));
    }
    return {good,total};
}
// One row drag through `path` (line positions, then release), with both
// frames watched at every step. ok: the outer edges stayed, the windows meet,
// and the line is where the pointer left it (or at a window's minimum).
struct DragStyle {DWORD hold=60,step=16,rest=250;bool settle=true;};
bool ProbeDrag(const std::string& name,int grab,long offset,const std::vector<long>& path,const DragStyle& style={}){
    const RECT a0=Frame(windows[0]),b0=Frame(windows[1]);
    const long x=(b0.left+b0.right)/2,from=(grab?b0.top:a0.bottom)+offset;
    if(style.settle&&!Focus(windows[grab])){trace.push_back("probe "+name+": focus failed FAIL");return false;}
    std::atomic<bool> done=false;std::string steps;RECT last[2]{a0,b0};
    auto watch=[&]{const RECT a=Frame(windows[0]),b=Frame(windows[1]);if(!EqualRect(&a,&last[0])||!EqualRect(&b,&last[1])){last[0]=a;last[1]=b;steps+=" "+std::to_string(a.top)+"-"+std::to_string(a.bottom)+"/"+std::to_string(b.top)+"-"+std::to_string(b.bottom);}};
    std::thread input([&]{
        MovePointer(x,from);Sleep(style.rest);
        // A press that something else takes is told from one that is lost.
        const HWND under=GetAncestor(WindowFromPoint(POINT{x,from}),GA_ROOT);
        if(under!=windows[0]&&under!=windows[1]){wchar_t type[64]{};GetClassNameW(under,type,64);steps+=" under=";for(wchar_t c:type){if(!c)break;steps+=c<128?static_cast<char>(c):'?';}}
        Mouse(MOUSEEVENTF_LEFTDOWN);if(style.hold)Sleep(style.hold);
        long y=from;
        for(const long to:path){const long start=y;for(int step=1;step<=12;++step){y=start+(to-start)*step/12;MovePointer(x,y);Sleep(style.step);watch();}Sleep(60);watch();}
        Mouse(MOUSEEVENTF_LEFTUP);
        for(int look=0;look<40;++look){Sleep(10);watch();}
        done=true;
    });
    WaitUntil([&]{return done.load();},15000);input.join();
    const long wanted=RowLine(path.back()-offset);
    auto landed=[&]{const RECT a=Frame(windows[0]),b=Frame(windows[1]);return Stacked()&&std::abs(a.bottom-wanted)<=12&&std::abs(b.top-wanted)<=12;};
    WaitUntil(landed,4000);Pump(300);
    const bool ok=landed();
    trace.push_back("probe "+name+" grab="+std::to_string(grab)+" off="+std::to_string(offset)+" pressed="+std::to_string(pressedPart.load())+" command="+std::to_string(lastCommand.load())+" from="+Rect(a0)+Rect(b0)+" to="+Rect(Frame(windows[0]))+Rect(Frame(windows[1]))+
        " wanted="+std::to_string(wanted)+" arranged="+std::to_string(arranged(windows[0]))+std::to_string(arranged(windows[1]))+(ok?" ok":" FAIL")+" steps:"+steps);
    return ok;
}
struct Tally {int good{},total{};bool All()const{return total&&good==total;}std::string Text()const{return std::to_string(good)+"/"+std::to_string(total);}};
// The drags a hand makes that a steady sweep does not: to the screen's edges
// and back, quick ones right after each other, after Windows' own corners, and
// from windows that were maximized or tall. stacks: every set-up of a stack.
struct RowDrags {Tally edge,quick,other,caption,stacks;};
// A fresh stack from floating windows at `top`, `tall` high.
bool FreshStack(Tally& stacks,long top=200,long tall=450){
    for(int i=0;i<2;++i)Unsnapped(windows[i],RECT{work.right-900-i*60,work.top+top+i*30,work.right-200-i*60,work.top+top+tall+i*30});
    const bool ok=StudyStack();++stacks.total;stacks.good+=ok;
    if(!ok)trace.push_back("stack set-up FAIL "+Rect(Frame(windows[0]))+Rect(Frame(windows[1])));
    return ok;
}
bool Keys(std::initializer_list<WORD> keys){
    std::vector<INPUT> in;for(WORD k:keys){INPUT i{};i.type=INPUT_KEYBOARD;i.ki.wVk=k;in.push_back(i);}
    for(auto k=std::rbegin(keys);k!=std::rend(keys);++k){INPUT i{};i.type=INPUT_KEYBOARD;i.ki.wVk=*k;i.ki.dwFlags=KEYEVENTF_KEYUP;in.push_back(i);}
    const bool sent=SendInput(static_cast<UINT>(in.size()),in.data(),sizeof(INPUT))==in.size();Pump(700);return sent;
}
// Windows' own corners by keyboard.
void NativeCorner(HWND h,WORD row){if(Focus(h)){Keys({VK_LWIN,VK_RIGHT});DismissSnapAssist();Focus(h);Keys({VK_LWIN,row});DismissSnapAssist();}}
bool SizingCursor(){CURSORINFO c{sizeof(c)};return GetCursorInfo(&c)&&c.hCursor==LoadCursorW(nullptr,IDC_SIZENS);}
// A press on the first caption pixel under the line (where Windows stops
// showing the sizing cursor) stays a caption press for a click and for a drag
// to the side, and nothing keeps sizing.
bool CaptionKept(bool sideways){
    const RECT top=Frame(windows[0]),before=Frame(windows[1]);long x=(before.left+before.right)/2,y=before.top+4;
    if(!Focus(windows[1]))return false;
    // From the middle on, the first 40 px of free caption: in a narrow folder
    // window a tab sits in the middle, and a drag of that moves the tab.
    auto caption=[&](long at){
        const POINT p{at,before.top+14};DWORD_PTR part{};
        return SendMessageTimeoutW(WindowFromPoint(p),WM_NCHITTEST,0,MAKELPARAM(p.x,p.y),SMTO_ABORTIFHUNG,150,&part)&&part==HTCAPTION;};
    while(x<before.right-200&&!(caption(x-20)&&caption(x)&&caption(x+20)))x+=10;
    MovePointer(x,y);Pump(250);
    while(y<before.top+14&&SizingCursor()){MovePointer(x,++y);Pump(80);}
    trace.push_back("caption starts "+std::to_string(y-before.top)+" under the line, "+std::to_string(x-before.left)+" across, free="+std::to_string(caption(x)));
    // From a second thread: a caption press holds this one, which owns the
    // plain windows, until the button is up.
    std::atomic<bool> done=false;
    std::thread input([&]{
        Mouse(MOUSEEVENTF_LEFTDOWN);Sleep(60);
        if(sideways)for(int step=1;step<=12;++step){MovePointer(x-step*25,y+step/4);Sleep(16);}
        Mouse(MOUSEEVENTF_LEFTUP);done=true;
    });
    WaitUntil([&]{return done.load();},6000);input.join();Pump(500);
    const RECT released=Frame(windows[1]);
    MovePointer(x-120,y+150);Pump(300);
    const RECT after=Frame(windows[1]),topAfter=Frame(windows[0]);
    // To the side, Windows takes the window loose at its floating size.
    const bool ok=EqualRect(&released,&after)&&EqualRect(&top,&topAfter)&&(sideways?!arranged(windows[1]):EqualRect(&before,&after)!=0);
    trace.push_back(std::string("caption ")+(sideways?"sideways":"click")+" before="+Rect(before)+" released="+Rect(released)+" after="+Rect(after)+" top="+Rect(topAfter)+(ok?" ok":" FAIL"));
    return ok;
}
RowDrags DriveRows(const std::string& tag){
    RowDrags all;
    const long height=work.bottom-work.top,mid=work.top+height/2,up=mid-height/10,down=mid+height/10;
    const long first=work.top+1,last=work.bottom-1;
    auto drag=[](Tally& t,const std::string& name,int grab,long offset,const std::vector<long>& path,const DragStyle& style={}){++t.total;t.good+=ProbeDrag(name,grab,offset,path,style);};
    for(int grab=0;grab<2;++grab){
        const std::string g=tag+(grab?" B":" T");
        for(const long to:{last,first}){
            const std::string e=to==last?" bottom":" top";
            FreshStack(all.stacks);drag(all.edge,"to"+e+g,grab,1,{to});drag(all.edge,"then mid"+g,grab,1,{mid});drag(all.edge,"then up"+g,grab,1,{up});
            FreshStack(all.stacks);drag(all.edge,"to"+e+" and back"+g,grab,1,{to,up});drag(all.edge,"then down"+g,grab,1,{down});
        }
        FreshStack(all.stacks);drag(all.quick,"quick"+g,grab,1,{up},{0,3,30});drag(all.quick,"quick back"+g,grab,1,{down},{0,3,0,false});drag(all.quick,"quick third"+g,grab,1,{mid},{0,1,0,false});
        for(int i=0;i<2;++i)Unsnapped(windows[i],RECT{work.right-900,work.top+200,work.right-200,work.top+650});
        NativeCorner(windows[0],VK_UP);NativeCorner(windows[1],VK_DOWN);
        drag(all.other,"native corners"+g,grab,1,{up});drag(all.other,"native corners again"+g,grab,1,{down});
        for(HWND h:windows){ShowWindow(h,SW_SHOWMAXIMIZED);Pump(300);}
        ++all.stacks.total;if(StudyStack())++all.stacks.good;else trace.push_back("stack set-up from maximized FAIL "+Rect(Frame(windows[0]))+Rect(Frame(windows[1])));
        drag(all.other,"from maximized"+g,grab,1,{up});
        FreshStack(all.stacks,20,700);drag(all.other,"tall"+g,grab,1,{up});drag(all.other,"tall again"+g,grab,1,{down});
        for(const bool sideways:{false,true}){FreshStack(all.stacks);++all.caption.total;all.caption.good+=CaptionKept(sideways);}
    }
    trace.push_back("row drags"+tag+" far="+all.edge.Text()+" quick="+all.quick.Text()+" other="+all.other.Text()+" caption="+all.caption.Text()+" stacks="+all.stacks.Text());
    return all;
}
bool StudyStack(){
    for(int round=0;round<2;++round){
        if(!(Product(windows[0],L"right")&&Product(windows[0],L"up")&&Product(windows[1],L"right")&&Product(windows[1],L"down")))return false;
        if(Near(Frame(windows[0]).bottom,Frame(windows[1]).top))return true;
    }
    return false;
}
void DividerStudy(const std::wstring& dir){
    CreateDirectoryW(dir.c_str(),nullptr);
    Study study{dir};
    const long height=work.bottom-work.top;
    // Windows' own bar between two arranged halves. The pair starts from
    // floating, so an earlier stack cannot pass for halves.
    const long width=work.right-work.left;
    auto halves=[&]{
        const RECT a=Frame(windows[0]),b=Frame(windows[1]);
        return arranged(windows[0])&&arranged(windows[1])&&Near(a.left,work.left)&&Near(b.right,work.right)&&Near(a.right,b.left)&&
            Near(a.top,work.top)&&Near(b.top,work.top)&&Near(a.bottom,work.bottom)&&Near(b.bottom,work.bottom);
    };
    bool paired=false;
    for(int attempt=0;attempt<2&&!paired;++attempt){
        Unsnapped(windows[0],RECT{work.left+60,work.top+60,work.left+width/2,work.top+height/2});
        Unsnapped(windows[1],RECT{work.left+width/2,work.top+120,work.right-60,work.top+height/2+60});
        paired=NativeSide(windows[0],VK_LEFT)&&NativeSide(windows[1],VK_RIGHT)&&halves();
    }
    if(paired&&Focus(windows[0])){
        const long x=Frame(windows[0]).right,y=work.top+height/2;
        study.Note("{\"study\":\"native-column\",\"a\":"+Rect(Frame(windows[0]))+",\"b\":"+Rect(Frame(windows[1]))+"}");
        StudyDrag(study,"native-column",POINT{x-1,y},POINT{x-width/6,y},30,16,RECT{x-width/6-160,y-120,x+160,y+120},true);
    }else study.Note("{\"study\":\"native-column\",\"error\":\"pair not arranged\",\"a\":"+Rect(Frame(windows[0]))+",\"b\":"+Rect(Frame(windows[1]))+"}");
    // The receiver's row bar between a top and a bottom window.
    if(StudyStack()&&Focus(windows[1])){
        const RECT bottom=Frame(windows[1]);const long x=(bottom.left+bottom.right)/2,y=bottom.top;
        study.Note("{\"study\":\"receiver-row\",\"line\":"+std::to_string(y)+"}");
        StudyDrag(study,"receiver-row",POINT{x,y},POINT{x,y-height/6},30,16,RECT{x-160,y-height/6-120,x+160,y+120},true);
        // Long drags, slow then fast: the bar must stay on the edge at every step.
        if(StudyStack()&&Focus(windows[1])){
            const RECT b2=Frame(windows[1]);
            study.Note("{\"study\":\"receiver-row-far-slow\",\"line\":"+std::to_string(b2.top)+"}");
            StudyDrag(study,"far-slow",POINT{x,b2.top},POINT{x,work.top+height/8},60,8,RECT{},false);
        }
        if(StudyStack()&&Focus(windows[1])){
            const RECT b3=Frame(windows[1]);
            study.Note("{\"study\":\"receiver-row-far-fast\",\"line\":"+std::to_string(b3.top)+"}");
            StudyDrag(study,"far-fast",POINT{x,b3.top},POINT{x,work.bottom-height/8},6,5,RECT{},false);
        }
    }else study.Note("{\"study\":\"receiver-row\",\"error\":\"stack failed\"}");
    std::ofstream(std::filesystem::path(dir+L"\\divider-study.json"))<<"{\"work\":"<<Rect(work)<<",\"pictures\":"<<study.pictures<<",\"samples\":["<<study.json<<"]}\n";
    trace.push_back("divider study pictures="+std::to_string(study.pictures));
}
}
int wmain(int argc,wchar_t** argv){
    // argv: output [explorerFrameA explorerFrameB [--stock]]. --stock accepts
    // Explorer frames without the tab header, to isolate stock Explorer behavior.
    const bool stock=argc==5&&!_wcsicmp(argv[4],L"--stock");
    if(argc!=2&&argc!=4&&!stock)return 2;
    wchar_t user[256]{};DWORD count=256;
    if(!GetUserNameW(user,&count)||_wcsicmp(user,L"WDAGUtilityAccount"))return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    arranged=reinterpret_cast<Arranged>(GetProcAddress(GetModuleHandleW(L"user32.dll"),"IsWindowArranged"));
    WNDCLASSW c{};c.hInstance=GetModuleHandleW(nullptr);c.lpfnWndProc=WindowProc;c.lpszClassName=L"Win10NativePatch.SnapIntegration";c.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);c.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if(!RegisterClassW(&c)||!arranged)return 2;
    MONITORINFO info{sizeof(info)};GetMonitorInfoW(MonitorFromPoint(POINT{0,0},MONITOR_DEFAULTTOPRIMARY),&info);work=info.rcWork;
    externalFrames=argc>=4;trace.live.open(std::filesystem::path(std::wstring(argv[1])+L".trace"));
    WINDOWPLACEMENT originalPlacement[2]{{sizeof(WINDOWPLACEMENT)},{sizeof(WINDOWPLACEMENT)}};
    HWND originalFrames[2]{};
    if(externalFrames){
        for(int i=0;i<2;++i){
            windows[i]=reinterpret_cast<HWND>(wcstoull(argv[i+2],nullptr,10));
            wchar_t name[64]{};GetClassNameW(windows[i],name,64);
            if(wcscmp(name,L"CabinetWClass")||(!stock&&!HeaderVisible(windows[i]))||
               !GetWindowPlacement(windows[i],&originalPlacement[i]))return 2;
            originalFrames[i]=windows[i];
        }
        if(windows[0]==windows[1])return 2;
    }else for(int i=0;i<2;++i)windows[i]=CreateWindowExW(0,c.lpszClassName,i?L"Native Snap Test - Right":L"Native Snap Test - Left",WS_OVERLAPPEDWINDOW|WS_VISIBLE,work.left+80+i*200,work.top+80+i*70,650,400,nullptr,nullptr,c.hInstance,nullptr);
    HWINEVENTHOOK moveEvents{},locationEvents{};
    if(externalFrames){
        moveEvents=SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART,EVENT_SYSTEM_MOVESIZEEND,nullptr,ExternalEvent,0,0,WINEVENT_OUTOFCONTEXT);
        locationEvents=SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,ExternalEvent,0,0,WINEVENT_OUTOFCONTEXT);
        if(!moveEvents||!locationEvents){if(moveEvents)UnhookWinEvent(moveEvents);if(locationEvents)UnhookWinEvent(locationEvents);return 2;}
    }
    for(HWND h:windows){ShowWindow(h,SW_SHOWNOACTIVATE);ShowWindow(h,SW_SHOWNORMAL);UpdateWindow(h);}
    Pump(300);
    initialForeground=GetForegroundWindow();
    std::vector<std::pair<std::string,bool>> checks;
    auto check=[&](const char* n,bool p){checks.emplace_back(n,p);trace.Live(std::string(p?"pass ":"CHECK FAIL ")+n);};
    ULONGLONG started=GetTickCount64();
    bool productStart=Product(windows[0],L"left")&&Product(windows[1],L"right");
    ULONGLONG productStartMs=GetTickCount64()-started;
    check("product_enters_native_snap_from_floating",productStart&&arranged(windows[0])&&arranged(windows[1]));
    check("product_initial_sides_are_complementary",PairAt(snap::Tile(work,false,0).right));
    // Each 150 ms motion budget is judged on the median of three runs, all of
    // them recorded in motionRuns: one slow guest frame no longer fails it, a
    // slow product still does. "No restored middle" must hold on every run.
    auto restoreFloating=[&]{for(int i=0;i<2;++i){ShowWindow(windows[i],SW_RESTORE);SetWindowPos(windows[i],nullptr,work.left+80+i*200,work.top+80+i*70,650,400,SWP_NOACTIVATE|SWP_NOZORDER);}Pump(300);};
    auto median=[](std::vector<ULONGLONG> values){std::sort(values.begin(),values.end());return values[values.size()/2];};
    const RECT tileLeft=snap::Tile(work,false,0),tileRight=snap::Tile(work,true,0);
    std::vector<ULONGLONG> floatingMs,rightMs,leftMs,maximizedMs;unsigned rightMiddle=0,leftMiddle=0,maximizedMiddle=0;
    for(int run=0;run<3;++run){restoreFloating();floatingMs.push_back(MeasureGesture("floating_to_left",VK_LEFT,tileLeft).ms);}
    check("floating_snap_completes_within_150_ms",median(floatingMs)<150);
    for(int run=0;run<3;++run){
        auto right=MeasureGesture("left_to_right",VK_RIGHT,tileRight);rightMs.push_back(right.ms);rightMiddle+=right.middle;
        auto left=MeasureGesture("right_to_left",VK_LEFT,tileLeft);leftMs.push_back(left.ms);leftMiddle+=left.middle;
    }
    check("left_to_right_has_no_restored_middle",rightMiddle==0);
    check("left_to_right_completes_within_150_ms",median(rightMs)<150);
    check("right_to_left_has_no_restored_middle",leftMiddle==0);
    check("right_to_left_completes_within_150_ms",median(leftMs)<150);
    for(int run=0;run<3;++run){
        ShowWindow(windows[0],SW_MAXIMIZE);Pump(300);
        auto maximized=MeasureGesture("maximized_to_left",VK_LEFT,tileLeft);maximizedMs.push_back(maximized.ms);maximizedMiddle+=maximized.middle;
    }
    check("maximized_snap_has_no_restored_middle",maximizedMiddle==0);
    check("maximized_snap_completes_within_150_ms",median(maximizedMs)<150);
    for(int i=0;i<2;++i){ShowWindow(windows[i],SW_RESTORE);SetWindowPos(windows[i],nullptr,work.left+80+i*200,work.top+80+i*70,650,400,SWP_NOACTIVATE|SWP_NOZORDER);}Pump(300);
    bool native=NativeSide(windows[0],VK_LEFT)&&NativeSide(windows[1],VK_RIGHT);
    check("native_route_arranges_both_windows",native);
    long half=work.left+(work.right-work.left)/2,forty=work.left+(work.right-work.left)*4/10,sixty=work.left+(work.right-work.left)*6/10;
    check("native_pair_starts_complementary",PairAt(half));
    for(int i=0;i<2;++i){RECT o{},client{};GetWindowRect(windows[i],&o);GetClientRect(windows[i],&client);
        trace.push_back("native"+std::to_string(i)+" outer="+Rect(o)+" frame="+Rect(Frame(windows[i]))+" client="+Rect(client));}
    bool firstDrag=native&&DragDivider(Frame(windows[0]).right-1,forty);
    RECT nativeLeft=Frame(windows[0]),nativeRight=Frame(windows[1]);
    check("windows_shared_divider_resizes_both",firstDrag&&SharedResize(half,forty));
    bool positioned=Place(windows[0],RECT{work.left,work.top,half,work.bottom})&&Place(windows[1],RECT{half,work.top,work.right,work.bottom});Pump(500);
    for(int i=0;i<2;++i){RECT o{},client{};GetWindowRect(windows[i],&o);GetClientRect(windows[i],&client);
        trace.push_back("placed"+std::to_string(i)+" outer="+Rect(o)+" frame="+Rect(Frame(windows[i]))+" client="+Rect(client));}
    check("setwindowpos_preserves_arranged_state",positioned&&arranged(windows[0])&&arranged(windows[1]));
    check("adjusted_pair_has_complementary_frames",PairAt(half));
    bool secondDrag=DragDivider(half-1,sixty);
    check("adjusted_pair_keeps_windows_shared_divider",secondDrag&&SharedResize(half,sixty));
    bool product=Product(windows[0],L"left")&&Product(windows[1],L"right");
    check("product_keeps_native_arrangement",product&&arranged(windows[0])&&arranged(windows[1]));
    bool swapped=Product(windows[0],L"right")&&Product(windows[1],L"left");
    std::swap(windows[0],windows[1]);
    check("opposite_side_switches_preserve_native_pair",swapped&&arranged(windows[0])&&arranged(windows[1])&&PairAt(Frame(windows[0]).right));
    long productBoundary=Frame(windows[0]).right;
    // The boundary may already be 40%; always request real movement.
    const long productTarget=Near(productBoundary,forty)?sixty:forty;
    check("product_pair_keeps_shared_divider",DragDivider(productBoundary-1,productTarget)&&SharedResize(productBoundary,productTarget));
    const LONG rememberedBoundary=Frame(windows[0]).right;
    check("new_command_reuses_remembered_boundary",Product(windows[0],L"down")&&Near(Frame(windows[0]).right,rememberedBoundary)&&Near(Frame(windows[0]).bottom,work.bottom));
    check("corner_round_trip_retains_native_arrangement",Product(windows[0],L"left")&&arranged(windows[0])&&Near(Frame(windows[0]).right,rememberedBoundary));
    check("complementary_side_reuses_same_boundary",Product(windows[1],L"right")&&Near(Frame(windows[1]).left,rememberedBoundary));
    check("receiver_up_selects_top_corner",Gesture(windows[0],VK_UP)&&Near(Frame(windows[0]).bottom,work.top+(work.bottom-work.top)/2));
    check("receiver_second_up_maximizes",Gesture(windows[0],VK_UP)&&IsZoomed(windows[0]));
    check("receiver_repeated_up_stays_maximized",Gesture(windows[0],VK_UP)&&IsZoomed(windows[0]));
    check("receiver_down_restores_pre_maximize_corner",Gesture(windows[0],VK_DOWN)&&!IsZoomed(windows[0])&&Near(Frame(windows[0]).right,rememberedBoundary)&&Near(Frame(windows[0]).bottom,work.top+(work.bottom-work.top)/2));
    check("receiver_down_selects_bottom_without_minimizing",Gesture(windows[0],VK_DOWN)&&Gesture(windows[0],VK_DOWN)&&!IsIconic(windows[0])&&Near(Frame(windows[0]).bottom,work.bottom));
    RECT aBefore=Frame(windows[0]),bBefore=Frame(windows[1]);
    bool focus=Focus(windows[0]);INPUT hold[5]{};for(auto& i:hold)i.type=INPUT_KEYBOARD;
    WORD holdKeys[]={VK_CONTROL,VK_MENU,VK_LWIN,VK_RIGHT,VK_RIGHT};for(int i=0;i<5;++i){hold[i].ki.wVk=holdKeys[i];if(i>=3)hold[i].ki.dwFlags=KEYEVENTF_EXTENDEDKEY;if(i==4)hold[i].ki.dwFlags|=KEYEVENTF_KEYUP;}
    bool held=SendInput(5,hold,sizeof(INPUT))==5;Pump(100);bool changedFocus=Focus(windows[1]);
    INPUT release[3]{};WORD releaseKeys[]={VK_LWIN,VK_MENU,VK_CONTROL};for(int i=0;i<3;++i){release[i].type=INPUT_KEYBOARD;release[i].ki.wVk=releaseKeys[i];release[i].ki.dwFlags=KEYEVENTF_KEYUP;}
    SendInput(3,release,sizeof(INPUT));Pump(1700);RECT aAfter=Frame(windows[0]),bAfter=Frame(windows[1]);
    check("focus_change_cancels_held_modifier_command",focus&&held&&changedFocus&&EqualRect(&aBefore,&aAfter)&&EqualRect(&bBefore,&bAfter));
    bool paired=Product(windows[0],L"left")&&Product(windows[1],L"right");
    bool immediate=paired&&DragDivider(Frame(windows[0]).right-1,sixty,VK_DOWN);
    // Judged by where the corner ends up; a busy guest only takes longer.
    const LONG completedBoundary=sixty;const ULONGLONG cornerStart=GetTickCount64();
    const bool cornered=WaitUntil([&]{const RECT f=Frame(windows[0]);return Near(f.right,completedBoundary)&&Near(f.bottom,work.bottom)&&Near(f.top,work.top+(work.bottom-work.top)/2);},3000);
    trace.push_back("immediate corner="+Rect(Frame(windows[0]))+" boundary="+std::to_string(completedBoundary)+" at release="+std::to_string(releasedBoundary.load())+" after="+std::to_string(GetTickCount64()-cornerStart));
    check("immediate_corner_uses_completed_user_resize",immediate&&cornered);
    if(!externalFrames){
        // Layouts that Windows did not arrange: apps that opened in place,
        // three columns, rows, and Snap Assist after a side snap.
        const long width=work.right-work.left,height=work.bottom-work.top,third=work.left+width/3,twoThirds=work.left+width*2/3;
        const long middleY=work.top+height/2;
        HWND extra=CreateWindowExW(0,c.lpszClassName,L"Native Snap Test - Third",WS_OVERLAPPEDWINDOW|WS_VISIBLE,work.left+400,work.top+200,600,400,nullptr,nullptr,c.hInstance,nullptr);
        ShowWindow(extra,SW_SHOWNORMAL);Pump(300);
        bool opened=Unsnapped(windows[0],RECT{work.left,work.top,forty,work.bottom});
        check("right_fills_beside_window_that_opened_on_the_left",opened&&Product(windows[1],L"right")&&arranged(windows[1])&&
            Same(Frame(windows[1]),RECT{Frame(windows[0]).right,work.top,work.right,work.bottom}));
        // A window on the right third, then a new window snapped left: it
        // takes the two thirds up to that window, whether the new window
        // floats or is maximized, and whether Windows arranged the right one
        // or not (owner, 12 Dec 2026:
        // it went to the left third and left the middle third empty).
        {
            const RECT twoThirdsLeft{work.left,work.top,twoThirds,work.bottom};
            ShowWindow(extra,SW_MINIMIZE);Pump(200);
            Unsnapped(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            const bool gestured=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
            RECT moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);Pump(400);DismissSnapAssist();
            trace.push_back("left beside right third frame="+Rect(Frame(windows[0])));
            check("left_fills_up_to_window_on_right_third",gestured&&Same(Frame(windows[0]),twoThirdsLeft));
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            ShowWindow(windows[0],SW_MAXIMIZE);Pump(300);
            check("maximized_left_beside_right_third",Product(windows[0],L"left")&&!IsZoomed(windows[0])&&Same(Frame(windows[0]),twoThirdsLeft));
            const bool sided=NativeSide(windows[1],VK_RIGHT)&&Place(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            Pump(300);trace.push_back("arranged right third="+std::to_string(arranged(windows[1]))+" frame="+Rect(Frame(windows[1])));
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            const bool swiped=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
            moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);Pump(400);DismissSnapAssist();
            check("left_fills_up_to_arranged_right_third",sided&&swiped&&Same(Frame(windows[0]),twoThirdsLeft));
            // The owner's desk: a floating window just inside the top left
            // corner ended near the left third, and that set the column.
            Unsnapped(extra,RECT{work.left+7,work.top,third-25,work.top+height*37/100});
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            const bool swipedPast=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
            moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);Pump(400);DismissSnapAssist();
            trace.push_back("left past corner window frame="+Rect(Frame(windows[0])));
            check("left_fills_past_a_floating_corner_window",swipedPast&&Same(Frame(windows[0]),twoThirdsLeft));
            // A window left on the left third, the middle third empty.
            Unsnapped(extra,RECT{work.left,work.top,third,work.bottom});
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            check("left_fills_past_a_window_on_the_left_third",Product(windows[0],L"left")&&Same(Frame(windows[0]),twoThirdsLeft));
            check("up_keeps_the_filled_column",Product(windows[0],L"up")&&!IsZoomed(windows[0])&&Same(Frame(windows[0]),RECT{work.left,work.top,twoThirds,middleY}));
            Unsnapped(extra,RECT{work.left+400,work.top+200,work.left+1000,work.top+600});
        }
        // Owner, 16 Dec 2026. A window's first side snap (Windows animates it
        // from floating) must hold where the receiver put it, and a second
        // window snapped to the other side must meet it exactly. A window
        // hidden behind a fullscreen or maximized app must not decide the
        // column: with nothing else on screen, a left snap takes the half.
        {
            ShowWindow(extra,SW_MINIMIZE);Pump(200);
            Unsnapped(windows[1],RECT{work.left+500,work.top+120,work.left+1100,work.top+520});
            Unsnapped(windows[0],RECT{work.left+200,work.top+100,work.left+800,work.top+500});
            const RECT leftHalf=snap::Tile(work,false,0),rightHalf=snap::Tile(work,true,0);
            const bool first=Focus(windows[1])&&SendGestureKeys(VK_RIGHT);
            RECT moving=Frame(windows[1]);WaitSettled(windows[1],moving,FALSE,1500);DismissSnapAssist();
            const RECT landed=Frame(windows[1]);Pump(1500);const RECT later=Frame(windows[1]);
            trace.push_back("first right snap landed="+Rect(landed)+" later="+Rect(later)+" arranged="+std::to_string(arranged(windows[1])));
            check("first_right_snap_holds_where_it_landed",first&&Same(landed,rightHalf)&&EqualRect(&landed,&later));
            const bool second=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
            moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);DismissSnapAssist();Pump(1500);
            const RECT l=Frame(windows[0]),r=Frame(windows[1]);
            trace.push_back("pair after left snap left="+Rect(l)+" right="+Rect(r));
            check("left_snap_meets_first_right_snap_exactly",second&&l.right==r.left&&l.left==work.left&&r.right==work.right&&
                l.top==r.top&&l.bottom==r.bottom&&Near(l.top,work.top)&&Near(l.bottom,work.bottom));
            // A borderless fullscreen app in front of a window on the right third.
            Unsnapped(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            HMONITOR monitor=MonitorFromWindow(windows[1],MONITOR_DEFAULTTONEAREST);MONITORINFO screen{sizeof(screen)};GetMonitorInfoW(monitor,&screen);
            HWND cover=CreateWindowExW(0,c.lpszClassName,L"Native Snap Test - Fullscreen",WS_POPUP|WS_VISIBLE,screen.rcMonitor.left,screen.rcMonitor.top,
                screen.rcMonitor.right-screen.rcMonitor.left,screen.rcMonitor.bottom-screen.rcMonitor.top,nullptr,nullptr,c.hInstance,nullptr);
            Pump(300);
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            const bool behindFullscreen=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
            moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);Pump(400);DismissSnapAssist();
            trace.push_back("left with right third behind fullscreen="+Rect(Frame(windows[0])));
            check("window_hidden_behind_fullscreen_app_does_not_decide",behindFullscreen&&Same(Frame(windows[0]),leftHalf));
            DestroyWindow(cover);Pump(200);
            // The same behind a maximized window.
            ShowWindow(extra,SW_RESTORE);Pump(200);ShowWindow(extra,SW_MAXIMIZE);Pump(300);
            Unsnapped(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            if(IsWindow(extra)){SetWindowPos(extra,HWND_TOP,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);Pump(200);}
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            check("window_hidden_behind_maximized_app_does_not_decide",Product(windows[0],L"left")&&Same(Frame(windows[0]),leftHalf));
            ShowWindow(extra,SW_MINIMIZE);Pump(200);
            // The maximized window itself is snapped: the third it hid does not
            // set its width on that side, and is met from the other side.
            Unsnapped(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});ShowWindow(windows[0],SW_MAXIMIZE);Pump(300);
            check("maximized_right_over_hidden_third_takes_half",Product(windows[0],L"right")&&Same(Frame(windows[0]),rightHalf));
            // A see-through overlay over the whole screen hides nothing.
            HWND overlay=CreateWindowExW(WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOPMOST,c.lpszClassName,L"Native Snap Test - Overlay",WS_POPUP|WS_VISIBLE|WS_DISABLED,screen.rcMonitor.left,screen.rcMonitor.top,
                screen.rcMonitor.right-screen.rcMonitor.left,screen.rcMonitor.bottom-screen.rcMonitor.top,nullptr,nullptr,c.hInstance,nullptr);
            SetLayeredWindowAttributes(overlay,0,1,LWA_ALPHA);Pump(200);
            Unsnapped(windows[1],RECT{twoThirds,work.top,work.right,work.bottom});
            Unsnapped(windows[0],RECT{work.left+300,work.top+150,work.left+1000,work.top+650});
            check("overlay_does_not_hide_the_layout",Product(windows[0],L"left")&&Same(Frame(windows[0]),RECT{work.left,work.top,twoThirds,work.bottom}));
            DestroyWindow(overlay);Pump(200);
            // An app that has its invisible border turned off while it is
            // snapped, and on again later (the owner's desk, 16 Dec 2026: the
            // window ended 7 px off, and so did the next one snapped to it).
            // Once right after the snap, once seconds later.
            for(const unsigned delay:{150u,2500u}){
                Unsnapped(windows[1],RECT{work.left+500,work.top+120,work.left+1100,work.top+520});
                Unsnapped(windows[0],RECT{work.left+200,work.top+100,work.left+800,work.top+500});
                SetWindowRgn(windows[1],CreateRectRgn(0,0,8192,8192),TRUE);Pump(100);
                RECT whole{};GetWindowRect(windows[1],&whole);const RECT bare=Frame(windows[1]);
                const bool off=EqualRect(&whole,&bare)!=FALSE;
                const bool right=Focus(windows[1])&&SendGestureKeys(VK_RIGHT);
                moving=bare;WaitSettled(windows[1],moving,FALSE,1500);DismissSnapAssist();Pump(delay);
                const RECT without=Frame(windows[1]);SetWindowRgn(windows[1],nullptr,TRUE);Pump(50);
                const RECT back=Frame(windows[1]);Pump(1000);const RECT mended=Frame(windows[1]);
                const bool left=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
                moving=Frame(windows[0]);WaitSettled(windows[0],moving,FALSE,1500);DismissSnapAssist();Pump(300);
                const RECT a=Frame(windows[0]),b=Frame(windows[1]);
                trace.push_back("border off="+std::to_string(off)+" snapped="+Rect(without)+" border back="+Rect(back)+" mended="+Rect(mended)+" pair="+Rect(a)+Rect(b));
                check(delay<1000?"snap_survives_border_coming_back_at_once":"snap_survives_border_coming_back_later",
                    off&&right&&left&&EqualRect(&mended,&rightHalf)&&a.right==b.left&&a.left==work.left&&b.right==work.right);
            }
            // A window stacked behind another follows the divider with it.
            ShowWindow(extra,SW_RESTORE);Pump(200);
            NativeSide(extra,VK_LEFT);Place(extra,leftHalf);Pump(200);
            const bool set=Product(windows[0],L"left")&&Product(windows[1],L"right");
            const long line=work.left+width*45/100;
            const bool dragged=set&&DragDivider(Frame(windows[0]).right-1,line);Pump(900);
            const RECT front=Frame(windows[0]),behind=Frame(extra),beside=Frame(windows[1]);
            trace.push_back("stack front="+Rect(front)+" behind="+Rect(behind)+" beside="+Rect(beside));
            check("window_stacked_behind_follows_the_divider",dragged&&Near(front.right,line)&&behind.right==front.right&&beside.left==front.right);
            Unsnapped(extra,RECT{work.left+400,work.top+200,work.left+1000,work.top+600});
        }
        // The gesture path: Snap Assist would offer the "free" left side.
        Unsnapped(windows[1],RECT{work.left+300,work.top+120,work.left+900,work.top+520});
        bool gestured=Focus(windows[1])&&SendGestureKeys(VK_RIGHT);
        WaitUntil([]{return SnapAssistShown();},900);Pump(900);
        const bool assistLeft=SnapAssistShown();
        trace.push_back("assist beside unsnapped="+std::to_string(assistLeft)+" frame="+Rect(Frame(windows[1])));
        check("snap_assist_closes_beside_window_that_opened_on_the_left",gestured&&!assistLeft&&Near(Frame(windows[1]).left,Frame(windows[0]).right));
        DismissSnapAssist();
        // Up right after a side snap: Snap Assist is open for the free side.
        Unsnapped(windows[1],RECT{work.left+300,work.top+120,work.left+900,work.top+520});
        Unsnapped(windows[0],RECT{work.left+200,work.top+100,work.left+800,work.top+500});
        bool sided=Focus(windows[0])&&SendGestureKeys(VK_LEFT);
        const bool assistOpened=WaitUntil([]{return SnapAssistShown();},1200);
        bool upSent=SendGestureKeys(VK_UP);
        // The side snap's own last step can still come after beforeUp was read:
        // wait for the corner, not for the first change.
        WaitUntil([&]{return Near(Frame(windows[0]).bottom,middleY);},2500);Pump(300);
        trace.push_back("up through assist opened="+std::to_string(assistOpened)+" frame="+Rect(Frame(windows[0])));
        check("up_right_after_side_snap_selects_top_corner",sided&&upSent&&!IsZoomed(windows[0])&&
            Near(Frame(windows[0]).left,work.left)&&Near(Frame(windows[0]).top,work.top)&&Near(Frame(windows[0]).bottom,middleY));
        DismissSnapAssist();
        // Three columns.
        Unsnapped(windows[0],RECT{work.left,work.top,third,work.bottom});
        Unsnapped(windows[1],RECT{third,work.top,twoThirds,work.bottom});
        check("right_fills_after_two_columns",Product(extra,L"right")&&Same(Frame(extra),RECT{twoThirds,work.top,work.right,work.bottom}));
        Unsnapped(extra,RECT{twoThirds,work.top,work.right,work.bottom});
        check("middle_column_up_splits_in_place",Product(windows[1],L"up")&&!IsZoomed(windows[1])&&Same(Frame(windows[1]),RECT{third,work.top,twoThirds,middleY}));
        check("middle_column_down_takes_bottom",Product(windows[1],L"down")&&Same(Frame(windows[1]),RECT{third,middleY,twoThirds,work.bottom}));
        check("right_takes_last_of_three_columns",Product(windows[0],L"right")&&Same(Frame(windows[0]),RECT{twoThirds,work.top,work.right,work.bottom}));
        // Rows: two windows stacked on the right, then the row line is dragged.
        Unsnapped(extra,RECT{work.left+100,work.top+100,work.left+700,work.top+500});
        bool stacked=Product(windows[0],L"right")&&Product(windows[0],L"up")&&Product(windows[1],L"right")&&Product(windows[1],L"down");
        RECT top=Frame(windows[0]),bottom=Frame(windows[1]);
        trace.push_back("stack top="+Rect(top)+" bottom="+Rect(bottom));
        check("stacked_pair_shares_row_line",stacked&&Near(top.bottom,bottom.top)&&Near(top.left,bottom.left));
        const long row=bottom.top-height/8;
        const RowDrag drag=stacked?DragTopEdge(windows[1],row):RowDrag{};
        check("row_line_drag_shows_black_bar",drag.delivered&&drag.bar&&!DividerBarShown());
        check("row_bar_is_16px_and_centred_on_edge",drag.delivered&&drag.centred);
        check("row_line_hover_shows_strip",drag.delivered&&drag.hover);
        check("row_line_release_dims_window_above",drag.delivered&&drag.dim);
        check("row_line_drag_moves_window_above_on_release",drag.delivered&&Near(Frame(windows[1]).top,row)&&RowsMeet());
        DestroyWindow(extra);Pump(200);
    }
    // The study writes beside the results file; it checks nothing itself.
    {
        std::wstring dir=argv[1];const auto slash=dir.find_last_of(L"\\/");dir=(slash==std::wstring::npos?std::wstring(L"."):dir.substr(0,slash))+(externalFrames?L"\\divider-study-explorer":L"\\divider-study");
        DividerStudy(dir);
    }
    // Long row drags, slow and fast, in both runs: Explorer is the slow case.
    {
        const long height=work.bottom-work.top;
        const RowDrag slow=StudyStack()?DragTopEdge(windows[1],work.top+height/8,60,8):RowDrag{};
        check("long_slow_row_drag_keeps_window_above_on_edge",slow.delivered&&RowsMeet());
        const RowDrag fast=StudyStack()?DragTopEdge(windows[1],work.bottom-height/8,6,5):RowDrag{};
        check("long_fast_row_drag_keeps_window_above_on_edge",fast.delivered&&RowsMeet());
    }
    // Reliability sweeps, both runs.
    {
        const long height=work.bottom-work.top;
        const Sweep grab=RowGrabSweep(80,height/10),low=RowGrabSweep(height/4,height/4);
        trace.push_back("row grab sweep low total="+std::to_string(low.total)+" outer="+std::to_string(low.outer)+" meet="+std::to_string(low.meet)+" follow="+std::to_string(low.follow));
        check("low_floating_row_grab_sweep_outer_edges_stay",low.total==20&&low.outer==low.total);
        check("low_floating_row_grab_sweep_windows_meet",low.total==20&&low.meet==low.total);
        check("low_floating_row_grab_sweep_line_follows_pointer",low.total==20&&low.follow==low.total);
        trace.push_back("row grab sweep total="+std::to_string(grab.total)+" outer="+std::to_string(grab.outer)+" meet="+std::to_string(grab.meet)+" follow="+std::to_string(grab.follow));
        check("row_grab_sweep_outer_edges_stay",grab.total==20&&grab.outer==grab.total);
        check("row_grab_sweep_windows_meet",grab.total==20&&grab.meet==grab.total);
        check("row_grab_sweep_line_follows_pointer",grab.total==20&&grab.follow==grab.total);
        const RowDrags rows=DriveRows("");
        check("far_row_drags_keep_both_windows_on_the_line",rows.edge.All());
        check("quick_row_drags_keep_both_windows_on_the_line",rows.quick.All());
        check("row_drags_from_every_start_keep_both_windows_on_the_line",rows.other.All());
        check("caption_under_the_line_stays_a_caption",rows.caption.All());
        check("every_stack_set_up_lands",rows.stacks.All());
        // Windows that need a while for every new size, like a full folder.
        if(!externalFrames){
            Tally slow;
            for(const DWORD ms:{60u,150u})for(int side=0;side<2;++side){
                FreshStack(slow);busyMs=ms;
                const std::string g=" busy "+std::to_string(ms)+(side?" B":" T");
                for(const auto& [name,to,style]:{std::tuple<const char*,long,DragStyle>{"steady",work.top+height*2/5,{}},{"quick",work.top+height*3/5,{0,3,30}},{"long",work.top+height/4,{0,6,30}}}){++slow.total;slow.good+=ProbeDrag(name+g,side,1,{to},style);}
                busyMs=0;
            }
            trace.push_back("busy row drags "+slow.Text());
            check("busy_windows_stay_on_the_dragged_line",slow.All());
        }
        const auto [good,total]=SnapSweep();
        trace.push_back("snap sweep "+std::to_string(good)+"/"+std::to_string(total));
        check("snap_sweep_every_arrangement_lands",good==total);
    }
    // The receiver's drag diary, beside the results.
    {
        wchar_t local[MAX_PATH]{};GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);
        std::wstring dir=argv[1];const auto slash=dir.find_last_of(L"\\/");dir=slash==std::wstring::npos?std::wstring(L"."):dir.substr(0,slash);
        Sleep(1200);
        CopyFileW((std::wstring(local)+L"\\Win10NativePatch\\snap-drags.log").c_str(),(dir+(externalFrames?L"\\snap-drags-explorer.log":L"\\snap-drags.log")).c_str(),FALSE);
    }
    if(externalFrames&&!stock)check("real_explorer_headers_survive_snap_and_divider_changes",HeaderVisible(windows[0])&&HeaderVisible(windows[1]));
    RECT afterLeft=Frame(windows[0]),afterRight=Frame(windows[1]);
    bool success=std::all_of(checks.begin(),checks.end(),[](auto& p){return p.second;});
    BOOL arrangingEnabled=FALSE;SystemParametersInfoW(SPI_GETWINARRANGING,0,&arrangingEnabled,0);
    std::ofstream out(argv[1]);out<<"{\"success\":"<<(success?"true":"false")<<",\"initialProductPairMs\":"<<productStartMs<<",\"winArranging\":"<<arrangingEnabled<<",\"initialForeground\":"<<reinterpret_cast<ULONG_PTR>(initialForeground)<<",\"trace\":[";
    for(size_t i=0;i<trace.size();++i)out<<(i?",":"")<<'"'<<trace[i]<<'"';
    out<<"],\"motionRuns\":[";for(size_t i=0;i<motionRuns.size();++i){if(i)out<<',';const auto& r=motionRuns[i];out<<"{\"name\":\""<<r.name<<"\",\"ms\":"<<r.ms<<",\"restoredMiddleSamples\":"<<r.middle<<'}';}
    out<<"],\"externalExplorerFrames\":"<<(externalFrames?"true":"false")
       <<",\"motionObservation\":\""<<(externalFrames?"WinEvents plus periodic10ms samples":"owned WindowProc events")<<"\""
       <<",\"work\":"<<Rect(work)<<",\"nativeDragFrames\":["<<Rect(nativeLeft)<<","<<Rect(nativeRight)<<"],\"adjustedDragFrames\":["<<Rect(afterLeft)<<","<<Rect(afterRight)<<"],\"checks\":[";
    for(size_t i=0;i<checks.size();++i)out<<(i?",":"")<<"{\"name\":\""<<checks[i].first<<"\",\"passed\":"<<(checks[i].second?"true":"false")<<"}";
    out<<"]}\n";
    if(moveEvents)UnhookWinEvent(moveEvents);if(locationEvents)UnhookWinEvent(locationEvents);
    if(externalFrames){for(int i=0;i<2;++i)if(IsWindow(originalFrames[i]))SetWindowPlacement(originalFrames[i],&originalPlacement[i]);}
    else for(HWND h:windows)if(h)DestroyWindow(h);
    return !out?2:success?0:1;
}
