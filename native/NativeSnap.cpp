// Native Snap, part of Win10 Native Patch.
// Half-screen arithmetic and eligibility approach adapted from RectangleWin:
// Copyright 2022 Ahmet Alp Balkan, Apache-2.0. See vendor/rectanglewin-reference.
// RectangleWin's eligibility filter cites Microsoft PowerToys, MIT licensed.
// The state machine, frame compensation and verification below are new.
#include "Patch.h"
#include "SnapLayout.h"
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WINVER 0x0A00
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <timeapi.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <shellscalingapi.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <deque>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {
constexpr const wchar_t* kClass = patch::SnapWindowClass;
constexpr wchar_t kTestClass[] = L"Win10NativePatch.NativeSnap.Test.v1";
enum class Action { Left, Right, Up, Down };
struct State { DWORD pid{};HANDLE marker{}; RECT last{}, beforeMaximize{}, work{}; int side{}, row{}; bool cell{}, maximized{}; };
struct Bounds { RECT outer{}, frame{}, work{}, monitor{}; HMONITOR display{}; };
struct Target {HWND window{};DWORD pid{};FILETIME created{};HANDLE marker{};};
// assist: the gesture came while Snap Assist was open, and is meant for the
// window just snapped.
struct Request {Target target;Action action;bool assist{};};
std::deque<Request> requests;
bool stopping=false;
std::map<HWND,HANDLE> targetMarkers;
std::atomic<ULONG_PTR> markerSerial{1};
std::map<HWND, State> states;
HWND mainWindow{};
bool arranging = false;
bool reloadingKeys=false;
struct Binding {int id;DWORD modifiers,key;Action action;};
std::vector<Binding> activeBindings;
HANDLE settingsEvent{};
patch::Config activeConfig;
SIZE testMinimum{};
bool testNoFrame=false;
std::wstring lastError;
using IsWindowArrangedFn = BOOL(WINAPI*)(HWND);
IsWindowArrangedFn isWindowArranged{};
template<class T> T Procedure(const char* name) {
    FARPROC address=GetProcAddress(GetModuleHandle(L"user32.dll"),name);
    T result{};static_assert(sizeof(result)==sizeof(address));
    std::memcpy(&result,&address,sizeof(result));return result;
}

long Width(const RECT& r) { return r.right - r.left; }
long Height(const RECT& r) { return r.bottom - r.top; }
bool Near(const RECT& a, const RECT& b, int e = 3) {
    return abs(a.left-b.left)<=e && abs(a.top-b.top)<=e &&
           abs(a.right-b.right)<=e && abs(a.bottom-b.bottom)<=e;
}
RECT Half(const RECT& w, bool right) {
    // Share one split coordinate: odd-sized work areas never leave a gap.
    long middle = w.left + Width(w)/2;
    return right ? RECT{middle,w.top,w.right,w.bottom} : RECT{w.left,w.top,middle,w.bottom};
}
RECT Quarter(const RECT& w, bool right, bool bottom) {
    RECT r=Half(w,right);long middle=w.top+Height(w)/2;
    if(bottom)r.top=middle;else r.bottom=middle;return r;
}
RECT Center(const RECT& work, SIZE size) {
    long width = std::clamp(size.cx, 1L, Width(work));
    long height = std::clamp(size.cy, 1L, Height(work));
    long left = work.left + (Width(work)-width)/2;
    long top = work.top + (Height(work)-height)/2;
    return RECT{left,top,left+width,top+height};
}
// The invisible resize border around the visible DWM frame, per side.
RECT Margin(const Bounds& b) {
    return {b.frame.left-b.outer.left,b.frame.top-b.outer.top,b.outer.right-b.frame.right,b.outer.bottom-b.frame.bottom};
}
RECT Outer(const RECT& frame,const RECT& margin) {
    return {frame.left-margin.left,frame.top-margin.top,frame.right+margin.right,frame.bottom+margin.bottom};
}
RECT Inner(const RECT& outer,const RECT& margin) {
    return {outer.left+margin.left,outer.top+margin.top,outer.right-margin.right,outer.bottom-margin.bottom};
}
// The widest invisible border on the display: a window that is scaled for
// another DPI still has its border stretched to the display's.
LONG BorderLimit(HWND h,HMONITOR display) {
    UINT dpi=std::max(96u,GetDpiForWindow(h)),x{},y{};
    if(SUCCEEDED(GetDpiForMonitor(display,MDT_EFFECTIVE_DPI,&x,&y)))dpi=std::max(dpi,x);
    return GetSystemMetricsForDpi(SM_CXSIZEFRAME,dpi)+GetSystemMetricsForDpi(SM_CXPADDEDBORDER,dpi);
}
bool ReadBounds(HWND h, Bounds& b) {
    b.display=MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if (!b.display || !GetMonitorInfo(b.display,&info) || !GetWindowRect(h,&b.outer)) return false;
    b.work=info.rcWork; b.monitor=info.rcMonitor; b.frame=b.outer;
    RECT frame{};
    if (SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&frame,sizeof(frame))) &&
        Width(frame)>0 && Height(frame)>0) b.frame=frame;
    // DWM's frame trails the window rectangle while the window moves, so a
    // border read then is off by a step: it is put right, and the frame is
    // taken from the window rectangle, which is current.
    b.frame=Inner(b.outer,snap::BorderMargin(Margin(b),BorderLimit(h,b.display),IsZoomed(h)!=FALSE));
    return Width(b.work)>0 && Height(b.work)>0;
}
// How long a snap waits for a busy window (a folder still filling, an app
// laying out its last move) before it gives up on it. One that Windows
// already counts as hung returns at once.
constexpr UINT kPatience=1000;
bool Responsive(HWND h) {
    DWORD_PTR result{};
    return SendMessageTimeout(h,WM_NULL,0,0,SMTO_ABORTIFHUNG|SMTO_BLOCK,kPatience,&result)!=0;
}
bool Cloaked(HWND h) {
    BOOL cloaked{};
    return SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked;
}
// A visible top-level window that the user can resize and that can take a
// place in the layout: no dialogs, tool windows, shell surfaces or owned popups.
bool Arrangeable(HWND h) {
    if (!h || !IsWindow(h) || !IsWindowVisible(h) || IsIconic(h) ||
        GetAncestor(h,GA_ROOT)!=h || h==GetDesktopWindow() || h==GetShellWindow()) return false;
    const LONG_PTR style=GetWindowLongPtr(h,GWL_STYLE), ex=GetWindowLongPtr(h,GWL_EXSTYLE);
    if (!(style&WS_THICKFRAME) || (style&WS_CHILD) || (ex&WS_EX_TOOLWINDOW)) return false;
    HWND owner=GetWindow(h,GW_OWNER);
    if (owner && IsWindowVisible(owner)) return false;
    wchar_t name[256]{};
    GetClassName(h,name,256);
    const wchar_t* excluded[]={L"#32770",L"SysListView32",L"WorkerW",L"Progman",
        L"Shell_TrayWnd",L"Shell_SecondaryTrayWnd",L"MultitaskingViewFrame"};
    for (const auto c:excluded) if (!_wcsicmp(c,name)) return false;
    return !Cloaked(h);
}
bool Eligible(HWND h, bool test = false) {
    if (!Arrangeable(h)) return false;
    const LONG_PTR style=GetWindowLongPtr(h,GWL_STYLE), ex=GetWindowLongPtr(h,GWL_EXSTYLE);
    if ((style&WS_DISABLED) || (!test && (ex&WS_EX_NOACTIVATE))) return false;
    Bounds b;
    if (!ReadBounds(h,b)) return false;
    // Borderless/fullscreen surfaces belong to their application, particularly games.
    if (!(style&WS_CAPTION) && Near(b.frame,b.monitor,2)) return false;
    return Responsive(h);
}
// The smallest window rectangle the window takes. Like Windows, the question
// carries the system's own limits: a window without limits of its own leaves
// them as they are. Without an answer in time the system's limit stands.
SIZE Minimum(HWND h,UINT wait=kPatience) {
    const UINT dpi=std::max(96u,GetDpiForWindow(h));
    auto metric=[dpi](int index){return static_cast<LONG>(GetSystemMetricsForDpi(index,dpi));};
    const SIZE system{metric(SM_CXMINTRACK),metric(SM_CYMINTRACK)};
    MINMAXINFO info{};
    info.ptMaxSize={metric(SM_CXMAXIMIZED),metric(SM_CYMAXIMIZED)};
    info.ptMinTrackSize={system.cx,system.cy};
    info.ptMaxTrackSize={metric(SM_CXMAXTRACK),metric(SM_CYMAXTRACK)};
    DWORD_PTR result{};
    if (!SendMessageTimeout(h,WM_GETMINMAXINFO,0,reinterpret_cast<LPARAM>(&info),
                            SMTO_ABORTIFHUNG|SMTO_BLOCK,wait,&result)) return system;
    return {std::max(1L,info.ptMinTrackSize.x),std::max(1L,info.ptMinTrackSize.y)};
}
// Waits for the next message or 2 ms. While an action runs, FastTimer holds
// the 1 ms system timer period, so Windows' replies are seen at once instead
// of on the default 15.6 ms tick.
// Waits briefly for input or posted work; the 1 ms timer period of FastTimer
// makes the short waits real.
void Idle(DWORD ms=2){MsgWaitForMultipleObjects(0,nullptr,FALSE,ms,QS_ALLINPUT);}
struct FastTimer {
    FastTimer(){timeBeginPeriod(1);}
    ~FastTimer(){timeEndPeriod(1);}
    FastTimer(const FastTimer&)=delete;FastTimer& operator=(const FastTimer&)=delete;
};
void Pump() {
    MSG message;
    while (PeekMessage(&message,nullptr,0,0,PM_REMOVE)) {
        if (message.message==WM_QUIT) {PostQuitMessage(static_cast<int>(message.wParam));break;}
        TranslateMessage(&message); DispatchMessage(&message);
    }
}
const wchar_t* TargetProperty(){
    static const std::wstring name=[] {
        FILETIME created{},exit{},kernel{},user{};GetProcessTimes(GetCurrentProcess(),&created,&exit,&kernel,&user);
        ULARGE_INTEGER value{};value.LowPart=created.dwLowDateTime;value.HighPart=created.dwHighDateTime;
        return L"Win10NativePatch.SnapTarget."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(value.QuadPart);
    }();return name.c_str();
}
bool ReadTarget(HWND window,Target& target){
    DWORD pid{};if(!GetWindowThreadProcessId(window,&pid))return false;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);if(!process)return false;
    FILETIME created{},exit{},kernel{},user{};bool ok=GetProcessTimes(process,&created,&exit,&kernel,&user)!=FALSE;CloseHandle(process);
    if(ok)target={window,pid,created,GetPropW(window,TargetProperty())};return ok;
}
bool CaptureTarget(HWND window,Target& target){
    if(!ReadTarget(window,target))return false;
    if(!target.marker){
        target.marker=reinterpret_cast<HANDLE>(markerSerial.fetch_add(1));
        if(!SetPropW(window,TargetProperty(),target.marker))return false;
        targetMarkers[window]=target.marker;
    }
    for(auto i=targetMarkers.begin();i!=targetMarkers.end();)if(!IsWindow(i->first)||GetPropW(i->first,TargetProperty())!=i->second)i=targetMarkers.erase(i);else ++i;
    return true;
}
bool SameTarget(const Target& target){Target now;return ReadTarget(target.window,now)&&now.pid==target.pid&&now.marker==target.marker&&target.marker&&CompareFileTime(&now.created,&target.created)==0;}
void ClearTargetMarkers(){for(auto [window,marker]:targetMarkers)if(GetPropW(window,TargetProperty())==marker)RemovePropW(window,TargetProperty());targetMarkers.clear();}
bool ModifiersReleased(){
    for(int key:{VK_SHIFT,VK_CONTROL,VK_MENU,VK_LWIN,VK_RWIN,VK_F13,VK_F14,VK_F15,VK_F16})if(GetAsyncKeyState(key)&0x8000)return false;
    return true;
}
bool InputReady(const Target& target){return !stopping&&SameTarget(target)&&GetForegroundWindow()==target.window;}
bool SnapAssist(HWND h){
    wchar_t name[64]{};
    return h&&GetClassName(h,name,64)&&snap::SnapAssistClass(name);
}
void PressEscape(){
    INPUT keys[2]{};for(auto& k:keys){k.type=INPUT_KEYBOARD;k.ki.wVk=VK_ESCAPE;}
    keys[1].ki.dwFlags=KEYEVENTF_KEYUP;SendInput(2,keys,sizeof(INPUT));
}
// The last window a gesture snapped, for a gesture that meets Snap Assist,
// and the window a gesture is snapping now: Apply pumps messages, so the next
// gesture can arrive while Snap Assist opens beside a snap still in progress.
HWND lastSnapped{};
ULONGLONG lastSnappedAt{};
HWND snapping{};
constexpr UINT_PTR kAssistTimer=1;
ULONGLONG assistDeadline{},nextEscape{},assistClosedAt{};
// Closes Snap Assist so the gesture reaches the window it was meant for. Esc
// waits for the gesture's modifiers: Ctrl+Esc would open Start.
bool CloseAssistFor(const Target& target){
    ULONGLONG deadline=GetTickCount64()+1500;
    while(!ModifiersReleased()){if(stopping||GetTickCount64()>deadline)return false;Pump();Idle(10);}
    // Snap Assist opens in two steps (a staging window, then the picker): an
    // Esc that lands in the first is lost, so it is repeated until the picker
    // has stayed closed for a moment.
    deadline=GetTickCount64()+1200;ULONGLONG nextEsc=0,closedAt=0;
    while(!stopping&&GetTickCount64()<deadline){
        const ULONGLONG now=GetTickCount64();
        if(SnapAssist(GetForegroundWindow())){
            closedAt=0;
            if(now>=nextEsc){PressEscape();nextEsc=now+150;}
        }else if(!closedAt)closedAt=now;
        else if(now-closedAt>=200)break;
        Pump();Idle(5);
    }
    if(GetForegroundWindow()!=target.window){
        // Joining the current foreground thread's input for the call is the
        // documented way for a background process to hand the focus back.
        HWND current=GetForegroundWindow();
        const DWORD self=GetCurrentThreadId(),other=current?GetWindowThreadProcessId(current,nullptr):0;
        const bool joined=other&&other!=self&&AttachThreadInput(self,other,TRUE);
        SetForegroundWindow(target.window);
        if(joined)AttachThreadInput(self,other,FALSE);
        const ULONGLONG until=GetTickCount64()+300;
        while(GetForegroundWindow()!=target.window&&GetTickCount64()<until){Pump();Idle(5);}
    }
    return InputReady(target);
}
bool WaitForRelease(const Target& target){
    ULONGLONG deadline=GetTickCount64()+1500;
    do{Pump();if(!InputReady(target))return false;if(ModifiersReleased())return true;Idle(10);}while(GetTickCount64()<deadline);
    return false;
}
bool OnRequestedSide(const Bounds& b,int side){
    return side<0?abs(b.frame.left-b.work.left)<=3&&b.frame.right<b.work.right-3:
                  abs(b.frame.right-b.work.right)<=3&&b.frame.left>b.work.left+3;
}
// Waits until a window's frame has held still for 50 ms, at most 600 ms.
void Steady(HWND h){
    RECT last{};GetWindowRect(h,&last);ULONGLONG still=GetTickCount64();
    const ULONGLONG deadline=still+600;
    while(GetTickCount64()<deadline){
        Pump();Idle();RECT now{};
        if(!GetWindowRect(h,&now))return;
        if(!EqualRect(&now,&last)){last=now;still=GetTickCount64();}
        else if(GetTickCount64()-still>=50)return;
    }
}
// ignored: set when Windows left the window exactly as it was. Windows does
// that for some windows that sit flush on a side without its arranged state;
// repeating the command does not change its mind.
bool NativeSide(const Target& target,int side,bool* ignored=nullptr){
    if(ignored)*ignored=false;
    if(!isWindowArranged)return false;
    for(int attempt=0;attempt<3;++attempt){
        Bounds b;if(!SameTarget(target)||!ReadBounds(target.window,b))return false;
        // Reposition an arranged window directly. Win+Arrow would restore it
        // through its floating position before selecting the opposite side.
        if(isWindowArranged(target.window))return true;
        if(!InputReady(target)||!ModifiersReleased())return false;
        WORD arrow=side<0?VK_LEFT:VK_RIGHT;
        INPUT input[4]{};for(auto& i:input)i.type=INPUT_KEYBOARD;
        input[0].ki.wVk=VK_LWIN;input[1].ki.wVk=arrow;input[1].ki.dwFlags=KEYEVENTF_EXTENDEDKEY;
        input[2].ki.wVk=arrow;input[2].ki.dwFlags=KEYEVENTF_EXTENDEDKEY|KEYEVENTF_KEYUP;
        input[3].ki.wVk=VK_LWIN;input[3].ki.dwFlags=KEYEVENTF_KEYUP;
        UINT sent=SendInput(4,input,sizeof(INPUT));
        if(sent!=4){
            if(sent){
                INPUT release[2]{};for(auto& i:release)i.type=INPUT_KEYBOARD;UINT count=0;
                if(sent==2){release[count].ki.wVk=arrow;release[count++].ki.dwFlags=KEYEVENTF_EXTENDEDKEY|KEYEVENTF_KEYUP;}
                release[count].ki.wVk=VK_LWIN;release[count++].ki.dwFlags=KEYEVENTF_KEYUP;SendInput(count,release,sizeof(INPUT));
            }
            lastError=L"Windows did not accept the native snap command. The target may require administrator access.";return false;
        }
        RECT last=b.frame;bool beforeArranged=isWindowArranged(target.window)!=FALSE,beforeMaximized=IsZoomed(target.window)!=FALSE;unsigned stable=0;
        bool anyChange=false;
        ULONGLONG deadline=GetTickCount64()+550;
        do{
            Pump();Bounds now;if(!SameTarget(target)||!ReadBounds(target.window,now))return false;
            bool currentArranged=isWindowArranged(target.window)!=FALSE,currentMaximized=IsZoomed(target.window)!=FALSE;
            // Windows marks the window arranged at the start of its snap
            // animation and sets its last frame at the end: a frame placed
            // before then is overwritten (the first snap of a window, which
            // animates from floating, did not hold).
            if(currentArranged&&OnRequestedSide(now,side)){Steady(target.window);return true;}
            bool changed=!Near(now.frame,b.frame,0)||currentArranged!=beforeArranged||currentMaximized!=beforeMaximized;
            anyChange=anyChange||changed;
            stable=changed&&Near(now.frame,last,0)?stable+1:0;last=now.frame;
            if(stable>=3&&!currentArranged&&!currentMaximized)break;
            Idle();
        }while(GetTickCount64()<deadline);
        // No change from a window that was too busy to act on the command is
        // not a refusal: once it answers, it has taken it.
        if(!anyChange&&Responsive(target.window)){
            Pump();Bounds now;if(!SameTarget(target)||!ReadBounds(target.window,now))return false;
            if(isWindowArranged(target.window)&&OnRequestedSide(now,side))return true;
            anyChange=!Near(now.frame,b.frame,0);
        }
        if(!anyChange&&!beforeArranged&&!beforeMaximized){if(ignored)*ignored=true;return false;}
    }
    Bounds b;return SameTarget(target)&&ReadBounds(target.window,b)&&isWindowArranged(target.window)&&
        OnRequestedSide(b,side);
}
// A window that sits in the layout of a work area (see snap::Tiles).
struct Tile {HWND window{};Bounds bounds;bool arranged{};};
int ToleranceFor(HWND h){return snap::Tolerance(GetDpiForWindow(h));}
// Where each window last came to rest after a drag or a snap: a drag that is
// reported late began there. placed: this receiver put it there, with
// `margin` as its invisible border and `outer` as its window rectangle (empty
// until it was seen there). An app can turn its border off and on while it
// runs (a window region, its own frame), and Windows then reports none for
// that time (the owner's desk, 16 Dec 2026): the same window rectangle shows
// a frame 7 px off.
struct Rested {RECT frame{},outer{},margin{},next{};bool placed{};int fixes{};};
std::map<HWND,Rested> rested;
void Learn(Rested& r,const Bounds& b){if(Near(b.frame,r.frame,2)){r.outer=b.outer;r.margin=Margin(b);}}
void Rest(HWND h,const RECT& frame,bool placed=false){
    for(auto i=rested.begin();i!=rested.end();)if(!IsWindow(i->first))i=rested.erase(i);else ++i;
    Rested& r=rested[h]=Rested{frame};r.placed=placed;
    if(Bounds b;placed&&ReadBounds(h,b))Learn(r,b);
}
// Whether a window hides what lies under it, for the layout: a visible,
// uncloaked top-level window. Not the desktop, the taskbar, this receiver's
// own windows, nor overlays (game, recording): those let clicks or the focus
// through, or draw with transparency.
bool Covers(HWND h){
    if(!IsWindowVisible(h)||IsIconic(h)||Cloaked(h))return false;
    if(Arrangeable(h))return true;
    const LONG_PTR ex=GetWindowLongPtr(h,GWL_EXSTYLE);
    if(ex&(WS_EX_TRANSPARENT|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW))return false;
    BYTE alpha{};DWORD flags{};
    if((ex&WS_EX_LAYERED)&&(!GetLayeredWindowAttributes(h,nullptr,&alpha,&flags)||!(flags&LWA_ALPHA)||alpha<255))return false;
    DWORD pid{};GetWindowThreadProcessId(h,&pid);
    if(pid==GetCurrentProcessId())return false;
    wchar_t name[64]{};GetClassName(h,name,64);
    for(const auto c:{L"Progman",L"WorkerW",L"Shell_TrayWnd",L"Shell_SecondaryTrayWnd"})if(!_wcsicmp(c,name))return false;
    return true;
}
// The other windows that sit in the layout of this display's work area,
// topmost first. Nothing behind a window that covers the work area counts (a
// maximized window, a borderless fullscreen app). seen: for a snap, only what
// the user can see counts, so a window hidden entirely behind the ones in
// front of it does not decide where the snap goes. A divider drag takes those
// along too, or a window stacked behind another would keep its old width.
std::vector<Tile> LayoutTiles(HWND self,const Bounds& on,int tolerance,bool seen){
    struct Scan{HWND self;const Bounds* on;int tolerance;bool seen;HRGN covered,probe;std::vector<Tile> found;}
        scan{self,&on,tolerance,seen,CreateRectRgn(0,0,0,0),CreateRectRgn(0,0,0,0),{}};
    if(scan.covered&&scan.probe)EnumWindows([](HWND h,LPARAM value)->BOOL{
        auto& s=*reinterpret_cast<Scan*>(value);
        if(h==s.self||!Covers(h))return TRUE;
        Bounds b;
        if(!ReadBounds(h,b)||MonitorFromWindow(h,MONITOR_DEFAULTTONULL)!=s.on->display)return TRUE;
        if(const auto r=rested.find(h);r!=rested.end()&&r->second.placed&&EqualRect(&r->second.outer,&b.outer))b.frame=Inner(b.outer,r->second.margin);
        // Seen: some of the frame, a tolerance in from its edges, lies outside
        // everything in front of it.
        RECT inside=b.frame;InflateRect(&inside,-s.tolerance,-s.tolerance);
        bool shows=!s.seen;
        if(!shows&&!IsRectEmpty(&inside)){SetRectRgn(s.probe,inside.left,inside.top,inside.right,inside.bottom);shows=CombineRgn(s.probe,s.probe,s.covered,RGN_DIFF)!=NULLREGION;}
        if(shows&&Arrangeable(h)&&EqualRect(&b.work,&s.on->work)&&!IsZoomed(h))s.found.push_back({h,b,isWindowArranged&&isWindowArranged(h)});
        if(HRGN frame=CreateRectRgnIndirect(&b.frame)){CombineRgn(s.covered,s.seen?s.covered:frame,frame,RGN_OR);DeleteObject(frame);}
        SetRectRgn(s.probe,s.on->work.left,s.on->work.top,s.on->work.right,s.on->work.bottom);
        return CombineRgn(s.probe,s.probe,s.covered,RGN_DIFF)!=NULLREGION; // Nothing more can be seen.
    },reinterpret_cast<LPARAM>(&scan));
    if(scan.covered)DeleteObject(scan.covered);
    if(scan.probe)DeleteObject(scan.probe);
    std::vector<RECT> frames;std::vector<bool> arranged;
    for(const auto& t:scan.found){frames.push_back(t.bounds.frame);arranged.push_back(t.arranged);}
    std::vector<Tile> tiles;
    for(const auto i:snap::Tiles(frames,arranged,on.work,tolerance))tiles.push_back(scan.found[i]);
    return tiles;
}
std::vector<RECT> Frames(const std::vector<Tile>& tiles){
    std::vector<RECT> frames;
    for(const auto& t:tiles)frames.push_back(t.bounds.frame);
    return frames;
}
// Windows 10's own divider, drawn for the shared edges Windows does not draw
// itself (lab pictures of Windows' bar between two snapped halves, 10 Dec
// 2026): a translucent dark strip when the pointer rests on the edge, an
// opaque black bar with a grip from the press on, the gap the dragged window
// leaves darkened, and on release the neighbour jumps to the new edge under a
// grey dim that clears a moment later. All of them are click-through layered
// windows, created hidden at start so the first drag does not wait for them.
struct Overlay {HWND window{};RECT at{};BYTE alpha{};};
Overlay bars[2],gaps[2],hover,dims[4];
POINT grip{};
constexpr BYTE kHoverAlpha=64,kGapAlpha=64,kDimAlpha=102; // 25%, 25% and 40% black.
constexpr UINT_PTR kHoverTimer=2,kDimTimer=3,kSettleTimer=4;
LONG DividerThickness(HWND h){return MulDiv(16,static_cast<int>(GetDpiForWindow(h)),96);}
// The bar paints itself: black, with Windows' grip (two thin light strokes
// along the line) where the pointer holds it.
LRESULT CALLBACK DividerProc(HWND h,UINT message,WPARAM w,LPARAM l){
    if(message==WM_PAINT){
        PAINTSTRUCT paint{};HDC dc=BeginPaint(h,&paint);
        RECT r{};GetClientRect(h,&r);FillRect(dc,&r,static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
        RECT screen{};GetWindowRect(h,&screen);
        const bool column=Height(screen)>Width(screen);
        const int dpi=static_cast<int>(GetDpiForWindow(h));
        const LONG length=MulDiv(16,dpi,96),gap=MulDiv(3,dpi,96);
        // Only the bar the pointer holds carries the grip.
        RECT reach=screen;InflateRect(&reach,length,length);
        if(!PtInRect(&reach,grip)){EndPaint(h,&paint);return 0;}
        const LONG along=column?std::clamp(grip.y-screen.top,length/2,Height(screen)-length/2):std::clamp(grip.x-screen.left,length/2,Width(screen)-length/2);
        // Windows' strokes sit 6 and 9 px into its 16 px bar. Across a column
        // it draws them with ClearType fringes (lab pixels: 0,0,102 | 182,255,182
        // | 102,0,0); a row's strokes run along the subpixels, so plain white.
        const LONG first=(column?Width(r):Height(r))/2-(gap+1)/2;
        for(const LONG offset:{first,first+gap}){
            if(column)for(const auto& [dx,colour]:{std::pair{-1,RGB(0,0,102)},std::pair{0,RGB(182,255,182)},std::pair{1,RGB(102,0,0)}}){
                HBRUSH brush=CreateSolidBrush(colour);const RECT stroke{offset+dx,along-length/2,offset+dx+1,along+length/2};
                FillRect(dc,&stroke,brush);DeleteObject(brush);
            }
            else{const RECT stroke{along-length/2,offset,along+length/2,offset+1};FillRect(dc,&stroke,static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));}
        }
        EndPaint(h,&paint);return 0;
    }
    return DefWindowProc(h,message,w,l);
}
void CreateOverlay(Overlay& o,const wchar_t* type,BYTE alpha,HINSTANCE instance){
    o.window=CreateWindowEx(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_TRANSPARENT|WS_EX_LAYERED,type,L"",
        WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
    o.alpha=alpha;
    if(o.window)SetLayeredWindowAttributes(o.window,0,alpha,LWA_ALPHA);
}
// Moves an overlay only when its place changed; an empty RECT hides it.
void Place(Overlay& o,const RECT& r){
    if(!o.window||EqualRect(&o.at,&r))return;
    o.at=r;
    if(IsRectEmpty(&r))ShowWindow(o.window,SW_HIDE);
    else SetWindowPos(o.window,HWND_TOPMOST,r.left,r.top,Width(r),Height(r),SWP_NOACTIVATE|SWP_SHOWWINDOW|SWP_NOOWNERZORDER);
}
void CreateOverlays(HINSTANCE instance){
    WNDCLASS bar{};bar.hInstance=instance;bar.lpfnWndProc=DividerProc;bar.lpszClassName=snap::DividerClass;bar.hCursor=LoadCursor(nullptr,IDC_ARROW);
    WNDCLASS dim=bar;dim.lpfnWndProc=DefWindowProc;dim.lpszClassName=snap::DimClass;dim.hbrBackground=static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    if(RegisterClass(&bar))for(auto& o:bars)CreateOverlay(o,snap::DividerClass,255,instance);
    if(!RegisterClass(&dim))return;
    for(auto& o:gaps)CreateOverlay(o,snap::DimClass,kGapAlpha,instance);
    CreateOverlay(hover,snap::DimClass,kHoverAlpha,instance);
    for(auto& o:dims)CreateOverlay(o,snap::DimClass,kDimAlpha,instance);
}
void DestroyOverlays(){
    for(Overlay* o:{&bars[0],&bars[1],&gaps[0],&gaps[1],&hover,&dims[0],&dims[1],&dims[2],&dims[3]})if(o->window){DestroyWindow(o->window);*o={};}
}
void Fade(Overlay& o,BYTE alpha){if(o.window&&o.alpha!=alpha){o.alpha=alpha;SetLayeredWindowAttributes(o.window,0,alpha,LWA_ALPHA);}}
void HideBars(){for(int index:{0,1}){Place(bars[index],RECT{});Place(gaps[index],RECT{});}}
// A divider drag in progress: the tiles that follow the dragged window's
// inner edges (see snap::Linked). As Windows does for two snapped windows,
// a black bar marks the new edge while the drag runs and the neighbours take
// their place when Windows ends the sizing loop. A slow window (Explorer with
// many items) can still be catching up with the pointer then, so after the
// release the neighbours keep following until the dragged frame holds still.
// margin: the dragged window's invisible border, so each step reads its
// window rectangle, which moves with the drag, not the DWM frame, which
// trails it by a step. edges: the dragged frame's edges the press grabbed.
// Windows itself resizes two arranged full-height windows that share the
// column line, and draws its own bar for them.
bool NativePair(bool arranged,const Bounds& b,const Tile& t,const snap::Link& link,int tolerance){
    return arranged&&t.arranged&&!link.edge[1]&&!link.edge[3]&&
        snap::Locate(b.frame,b.work,{},tolerance).row==0&&snap::Locate(t.bounds.frame,b.work,{},tolerance).row==0;
}
std::string RectJson(const RECT& r);
// Drag diary: every divider drag as a few lines in
// %LOCALAPPDATA%\Win10NativePatch\snap-drags.log (kept under 512 KB), so a
// drag that went wrong on a real desk can be read back. Written once per drag.
constexpr UINT_PTR kLateTimer=5;
std::string diary;
std::vector<HWND> lateWindows;
ULONGLONG diaryStart{};
std::string Hex(HWND h){char text[24]{};snprintf(text,sizeof(text),"%llx",static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(h)));return text;}
std::string Since(){return "+"+std::to_string(GetTickCount64()-diaryStart);}
RECT FrameNow(HWND h){RECT r{};DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&r,sizeof(r));return r;}
std::string ClassOf(HWND h){char name[64]{};GetClassNameA(h,name,sizeof(name));return name;}
void Note(const std::string& line){if(diary.size()<64*1024)diary+=line+"\n";}
void FlushDiary(){
    if(diary.empty())return;
    wchar_t local[MAX_PATH]{};
    if(const DWORD length=GetEnvironmentVariableW(L"LOCALAPPDATA",local,MAX_PATH);length&&length<MAX_PATH-40){
        const std::wstring dir=std::wstring(local)+L"\\Win10NativePatch";CreateDirectoryW(dir.c_str(),nullptr);
        const std::wstring path=dir+L"\\snap-drags.log";
        WIN32_FILE_ATTRIBUTE_DATA info{};
        const bool full=GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info)&&(info.nFileSizeHigh||info.nFileSizeLow>512*1024);
        HANDLE file=CreateFileW(path.c_str(),full?GENERIC_WRITE:FILE_APPEND_DATA,FILE_SHARE_READ,nullptr,full?CREATE_ALWAYS:OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
        if(file!=INVALID_HANDLE_VALUE){DWORD written{};WriteFile(file,diary.data(),static_cast<DWORD>(diary.size()),&written,nullptr);CloseHandle(file);}
    }
    diary.clear();
}
// A snap that did not land leaves one line too.
void NoteFailedSnap(HWND h,int action,ULONGLONG started){
    std::string why;for(const wchar_t c:lastError)why+=c<128?static_cast<char>(c):'?';
    Bounds b;ReadBounds(h,b);
    Note("snap failed "+Hex(h)+" "+ClassOf(h)+" action="+std::to_string(action)+" after="+std::to_string(GetTickCount64()-started)+" frame="+RectJson(b.frame)+
        " arranged="+std::to_string(isWindowArranged&&isWindowArranged(h))+" "+why);
    FlushDiary();
}
// A second look a second after the drag ended: whether anything moved the
// windows afterwards.
void LateTick(){
    if(mainWindow)KillTimer(mainWindow,kLateTimer);
    std::string line="late "+Since();
    for(HWND h:lateWindows)line+=" "+Hex(h)+"="+(IsWindow(h)?RectJson(FrameNow(h)):std::string("gone"));
    lateWindows.clear();Note(line);FlushDiary();
}
// sentAt, sends: when the neighbour was last sent to `placed`, and how often.
struct Follower {HWND window{};snap::Link link;RECT frame{},placed{};SIZE minimum{};bool native{};ULONGLONG sentAt{};int sends{};};
// last: the dragged frame, read as the edge drag it is; seen: as it really is.
// held: the frame last sent to put the dragged window where the neighbours
// let it go. border: Windows shows a sizing cursor, so `edges` are grabbed.
struct Drag {HWND window{};Bounds bounds;std::vector<Follower> followers;HWINEVENTHOOK moves{};LONG thickness{};RECT last{},seen{},margin{},held{};
    unsigned edges{};bool border{},sizing{},released{};ULONGLONG stillSince{},releasedAt{},heldAt{};int holds{};
    // A drag that Regrab started: where the button went down, and from the
    // release on the place of the top edge.
    std::optional<POINT> press;std::optional<LONG> aim;};
std::optional<Drag> drag;
// Windows still on their way to a place when their drag ended early because
// the next one began: that place is where the next drag finds them.
struct Pending {HWND window{};RECT frame{};ULONGLONG until{};};
std::vector<Pending> pending;
bool At(HWND h,const RECT& frame){Bounds b;return ReadBounds(h,b)&&Near(b.frame,frame,2);}
HWINEVENTHOOK resizeEvents{};
ULONGLONG dimStart{};
void EndDrag(){
    HideBars();
    if(mainWindow)KillTimer(mainWindow,kSettleTimer);
    if(drag&&drag->sizing){
        std::string line="end "+Since()+" "+Hex(drag->window)+"="+RectJson(FrameNow(drag->window));
        lateWindows={drag->window};
        for(const auto& f:drag->followers){line+=" "+Hex(f.window)+"="+RectJson(FrameNow(f.window));lateWindows.push_back(f.window);}
        Note(line);
        if(mainWindow)SetTimer(mainWindow,kLateTimer,1000,nullptr);
    }else if(drag)diary.clear();
    if(drag&&drag->moves)UnhookWinEvent(drag->moves);
    if(drag&&drag->released){
        const ULONGLONG until=GetTickCount64()+1500;
        for(const auto& f:drag->followers)if(f.sends&&!At(f.window,f.placed))pending.push_back({f.window,f.placed,until});
        if(drag->holds&&!At(drag->window,drag->held))pending.push_back({drag->window,drag->held,until});
        Rest(drag->window,drag->holds?drag->held:drag->last,true);
        for(const auto& f:drag->followers)Rest(f.window,f.placed,true);
    }
    drag.reset();
}
// Reads the dragged frame and keeps the last one that was an edge drag.
// Returns false once the drag turned out to be a move: a title-bar drag
// moves all four edges (Windows unsnaps the window) and nothing follows.
// After the first edge step, a frame that looks like a move is only skipped:
// a long drag must not lose its neighbours to one odd frame. A grabbed border
// moves its own edges only, whatever the window does with the others (some
// jump back to where the window floated): those count as still in place, and
// the release puts them back.
bool ReadDrag(Drag& d){
    RECT outer{};
    if(IsZoomed(d.window))return false;
    if(!GetWindowRect(d.window,&outer))return d.sizing;
    const RECT f=Inner(outer,d.margin);
    const snap::Motion motion=snap::Classify(d.bounds.frame,f);
    if(motion==snap::Motion::Still&&!d.sizing)return true; // Back at its start is a step like any other.
    const bool jumped=motion==snap::Motion::Move&&d.border&&snap::Sheared(d.bounds.frame,f,d.edges);
    if(!EqualRect(&f,&d.seen)){d.stillSince=GetTickCount64();Note((jumped?"jump ":motion==snap::Motion::Move?"odd ":"step ")+Since()+" "+RectJson(f));}
    d.seen=f;
    if(motion==snap::Motion::Move&&!jumped)return d.sizing;
    d.last=d.border?snap::Project(d.bounds.frame,f,d.edges):f;d.sizing=true;
    if(d.aim)d.last.top=*d.aim;
    return true;
}
// The dragged frame where the neighbours let it go: like Windows' own divider,
// a shared edge stops where a neighbour reaches its minimum size.
RECT Held(const Drag& d){
    RECT r=d.last;
    for(const auto& f:d.followers)if(!f.native)r=snap::Limit(d.bounds.frame,r,f.frame,f.link,f.minimum);
    return r;
}
// The bars, the darkened gap and the grip at the dragged window's edges now.
void DrawDrag(const Drag& d){
    snap::Bars shown;
    unsigned edges=d.edges;
    for(LONG RECT::* const member:{&RECT::left,&RECT::top,&RECT::right,&RECT::bottom})
        if(d.last.*member!=d.bounds.frame.*member)edges|=snap::EdgeBit(member);
    const RECT at=Held(d);
    for(const auto& follower:d.followers)if(!follower.native)snap::AddBars(shown,at,follower.frame,follower.link,d.thickness,edges);
    GetCursorPos(&grip);
    for(int index:{0,1}){
        Place(bars[index],shown.line[index]);Place(gaps[index],shown.gap[index]);
        // The grip follows the pointer along the bar.
        if(bars[index].window&&!IsRectEmpty(&shown.line[index]))InvalidateRect(bars[index].window,nullptr,FALSE);
    }
}
// Puts a neighbour against the dragged frame's new edge. Windows' own joint
// resize may already have placed a native partner. A place already sent is
// only sent again when the window has not taken it after a while: a busy one
// can drop or rework a request.
constexpr ULONGLONG kResend=350;
constexpr int kSends=4;
// A window that was closed, minimized or maximized since has left the drag.
bool Left(HWND h){return !IsWindow(h)||!IsWindowVisible(h)||IsIconic(h)||IsZoomed(h);}
void PlaceFollower(Follower& f,const RECT& dragged){
    if(Left(f.window))return;
    const RECT target=snap::Follow(f.frame,f.link,dragged,f.minimum);
    const ULONGLONG now=GetTickCount64();
    const bool same=EqualRect(&target,&f.placed)&&f.sends;
    if(same&&(now-f.sentAt<kResend||f.sends>=kSends))return;
    Bounds b;
    if(!ReadBounds(f.window,b))return;
    if(Near(b.frame,target,2)){f.placed=target;return;}
    const RECT out=Outer(target,Margin(b)); // The border as it is now: the one at the press can be gone.
    SetWindowPos(f.window,nullptr,out.left,out.top,Width(out),Height(out),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
    f.sends=same?f.sends+1:1;f.sentAt=now;
    f.placed=target;Note("place "+Since()+" "+Hex(f.window)+" "+RectJson(target)+(f.sends>1?" again":""));
}
// After the release: the neighbours follow each step of a window still
// catching up, and the dragged window goes where the neighbours let it: back
// to where a neighbour stopped at its minimum, and with its other edges where
// they were, so the two always meet.
void Catch(Drag& d,bool natives){
    const RECT at=Held(d);
    for(auto& follower:d.followers)if(natives||!follower.native)PlaceFollower(follower,at);
    if(Near(at,d.seen,1))return;
    const ULONGLONG now=GetTickCount64();
    const bool same=EqualRect(&at,&d.held)&&d.holds;
    if(same&&(now-d.heldAt<kResend||d.holds>=kSends))return;
    const RECT out=Outer(at,d.margin);
    SetWindowPos(d.window,nullptr,out.left,out.top,Width(out),Height(out),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
    d.holds=same?d.holds+1:1;d.heldAt=now;
    d.held=at;Note("hold "+Since()+" "+RectJson(at));
}
// Whether the drag has come to rest: the dragged window and every neighbour
// are where they were sent. A neighbour that will not get as small as it was
// asked to (an app that enforces a minimum it does not report) has shown its
// real minimum, and the line goes back to it.
bool Landed(Drag& d){
    bool landed=Near(Held(d),d.seen,2);
    const ULONGLONG now=GetTickCount64();
    for(auto& f:d.followers){
        if(Left(f.window)||At(f.window,f.placed)||(f.native&&f.sends>=kSends))continue;
        landed=false;
        Bounds b;
        if(f.native||f.sends<kSends||now-f.sentAt<kResend||!ReadBounds(f.window,b))continue;
        const SIZE real{std::max(f.minimum.cx,Width(b.frame)),std::max(f.minimum.cy,Height(b.frame))};
        const bool wider=(f.link.edge[0]||f.link.edge[2])&&real.cx>Width(f.placed)+2,taller=(f.link.edge[1]||f.link.edge[3])&&real.cy>Height(f.placed)+2;
        if(!wider&&!taller)continue;
        if(wider)f.minimum.cx=real.cx;
        if(taller)f.minimum.cy=real.cy;
        f.sends=0;Note("minimum "+Since()+" "+Hex(f.window)+" "+std::to_string(f.minimum.cx)+","+std::to_string(f.minimum.cy));
    }
    return landed;
}
void TrackDrag(Drag& d){
    if(!ReadDrag(d)){EndDrag();return;}
    if(d.released)Catch(d,false);
    else DrawDrag(d);
}
void CALLBACK DragMoved(HWINEVENTHOOK,DWORD,HWND h,LONG object,LONG child,DWORD,DWORD){
    if(drag&&h==drag->window&&object==OBJID_WINDOW&&child==CHILDID_SELF)TrackDrag(*drag);
}
// Where the pointer rested with no button down, newest first, each with the
// time it got there: the hover timer looks every 50 ms. Windows' own history
// does not know every device's moves (none in Windows Sandbox).
std::vector<snap::Step> rests;
void WatchPointer(){
    POINT p{};
    if((GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON))&0x8000||!GetCursorPos(&p))return;
    if(!rests.empty()&&rests[0].at.x==p.x&&rests[0].at.y==p.y)return;
    rests.insert(rests.begin(),{p,GetTickCount()});
    if(rests.size()>8)rests.pop_back();
}
// Where the pointer has been in the last moments, newest first. The press is
// reported late (a busy window, a busy PC), and a quick hand has moved on by
// then; `at` gets the place at `when`, the time of the report, and `pressed`
// the place where the button went down (see snap::PressPoint).
std::vector<POINT> PointerPath(DWORD when,POINT& at,POINT& pressed){
    std::vector<POINT> path;
    GetCursorPos(&at);path.push_back(at);
    MOUSEMOVEPOINT from{},trail[64]{};from.x=at.x&0xFFFF;from.y=at.y&0xFFFF;
    const int count=GetMouseMovePointsEx(sizeof(from),&from,trail,64,GMMP_USE_DISPLAY_POINTS);
    std::vector<snap::Step> before;
    for(int i=0;i<count;++i){
        // Positions left of or above the primary display come as 16-bit values.
        const POINT p{static_cast<short>(trail[i].x&0xFFFF),static_cast<short>(trail[i].y&0xFFFF)};
        path.push_back(p);
        if(when-trail[i].time>=0x80000000u)continue;
        if(before.empty())at=p;
        before.push_back({p,trail[i].time});
        // The first one this old is where the pointer rested since.
        if(when-trail[i].time>700)break;
    }
    if(before.empty()){
        before.push_back({at,when});
        for(const auto& r:rests){
            if(when-r.time>=0x80000000u)continue;
            path.push_back(r.at);before.push_back(r);
            if(when-r.time>700)break;
        }
    }
    pressed=snap::PressPoint(before,when,{GetSystemMetrics(SM_CXDRAG),GetSystemMetrics(SM_CYDRAG)});
    return path;
}
// The edges the cursor Windows shows can size; 0 for any other cursor. The
// cursor is Windows' own answer to what the press grabbed: asking the window
// again (WM_NCHITTEST) is off by a pixel at the border, and by as much as the
// pointer has moved since.
unsigned CursorEdges(){
    static const std::pair<HCURSOR,unsigned> shapes[]={
        {LoadCursor(nullptr,IDC_SIZENS),snap::TopEdge|snap::BottomEdge},{LoadCursor(nullptr,IDC_SIZEWE),snap::LeftEdge|snap::RightEdge},
        {LoadCursor(nullptr,IDC_SIZENWSE),15u},{LoadCursor(nullptr,IDC_SIZENESW),15u}};
    CURSORINFO cursor{sizeof(cursor)};
    if(GetCursorInfo(&cursor)&&(cursor.flags&CURSOR_SHOWING))for(const auto& [shape,edges]:shapes)if(shape==cursor.hCursor)return edges;
    return 0;
}
bool ButtonDown(){return (GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON)?VK_RBUTTON:VK_LBUTTON)&0x8000)!=0;}
// A press on the caption just under a shared row line. Windows' own divider
// resizes anywhere on its 16 px band, half of which is the lower window's
// caption here. Once the pointer moves up or down from there, the move is
// cancelled and Windows sizes the top edge instead; a click, a double click
// and a drag to the side stay with the caption.
constexpr UINT_PTR kRegrabTimer=6;
struct Regrab {HWND window{};POINT press{};Bounds start;ULONGLONG at{};bool asked{};};
Regrab regrab;
bool InMoveSize(HWND h){GUITHREADINFO info{sizeof(info)};return GetGUIThreadInfo(GetWindowThreadProcessId(h,nullptr),&info)&&(info.flags&GUI_INMOVESIZE);}
void RegrabTick(){
    auto done=[]{KillTimer(mainWindow,kRegrabTimer);regrab={};};
    const ULONGLONG now=GetTickCount64();
    if(!IsWindow(regrab.window)){done();return;}
    if(regrab.asked){
        // Windows takes over with the sizing loop and ends it at the release.
        // One that began just after the release would wait for a click: end it.
        if(ButtonDown()){regrab.at=now;return;}
        if(now-regrab.at<250)return;
        if(InMoveSize(regrab.window)){PostMessage(regrab.window,WM_CANCELMODE,0,0);Note("regrab ended after release");}
        done();return;
    }
    POINT p{};GetCursorPos(&p);
    const LONG across=std::abs(p.x-regrab.press.x),down=std::abs(p.y-regrab.press.y);
    if(!ButtonDown()||(drag&&drag->window==regrab.window&&drag->sizing)||(across>=3&&across>down)){done();return;}
    if(down<3)return;
    const Regrab r=regrab;
    DWORD_PTR ignored{};SendMessageTimeout(r.window,WM_CANCELMODE,0,0,SMTO_ABORTIFHUNG,100,&ignored);
    if(!ButtonDown()){done();return;}
    if(!At(r.window,r.start.frame))SetWindowPos(r.window,nullptr,r.start.outer.left,r.start.outer.top,Width(r.start.outer),Height(r.start.outer),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
    PostMessage(r.window,WM_SYSCOMMAND,SC_SIZE|WMSZ_TOP,MAKELPARAM(r.press.x,r.press.y));
    regrab.asked=true;regrab.at=now;
}
// The edge of a window in the layout is being dragged: find the tiles on its
// inner lines and track its frame until the drag ends. when: the time of
// Windows' report.
void BeginDrag(HWND window,DWORD when){
    EndDrag();
    Place(hover,RECT{});
    Bounds b;POINT pointer{},pressed{};
    const std::vector<POINT> path=PointerPath(when,pointer,pressed);
    if(arranging||!Arrangeable(window)||IsZoomed(window)||!ReadBounds(window,b))return;
    const int tolerance=ToleranceFor(window);
    std::vector<Tile> tiles=LayoutTiles(window,b,tolerance,false);
    const ULONGLONG now=GetTickCount64();
    pending.erase(std::remove_if(pending.begin(),pending.end(),[now](const Pending& p){return now>p.until;}),pending.end());
    for(const auto& p:pending)for(auto& t:tiles)if(t.window==p.window){const RECT margin=Margin(t.bounds);t.bounds.frame=p.frame;t.bounds.outer=Outer(p.frame,margin);}
    const bool arranged=isWindowArranged&&isWindowArranged(window);
    Drag d;d.window=window;d.margin=Margin(b);d.thickness=DividerThickness(window);
    const LONG reach=d.thickness/2;
    const RECT seen=b.frame;
    const bool regrabbed=regrab.asked&&regrab.window==window;
    if(regrabbed){b=regrab.start;d.press=regrab.press;}
    else{
        const auto rest=rested.find(window);
        b.frame=snap::Rejoin(b.frame,Frames(tiles),path,reach,tolerance,rest==rested.end()?nullptr:&rest->second.frame);
    }
    b.outer=Outer(b.frame,d.margin);
    if(!arranged&&!snap::Locate(b.frame,b.work,Frames(tiles),tolerance).cell)return;
    d.bounds=b;d.last=d.seen=b.frame;
    // What the press grabbed: the edge that has already left its line, or the
    // edges at the pointer that the cursor can size.
    const unsigned cursor=regrabbed?snap::TopEdge|snap::BottomEdge:CursorEdges();
    if(regrabbed)d.edges=snap::TopEdge;
    else for(LONG RECT::* const edge:{&RECT::left,&RECT::top,&RECT::right,&RECT::bottom})if(seen.*edge!=b.frame.*edge)d.edges|=snap::EdgeBit(edge);
    if(!d.edges)d.edges=snap::EdgesAt(b.frame,pointer,reach)&(cursor?cursor:15u);
    d.border=cursor&&d.edges;
    if(!cursor&&window!=regrab.window&&mainWindow&&snap::GrabsRowLine(b.frame,pressed,Frames(tiles),reach,tolerance)){
        regrab={window,pressed,b,now,false};SetTimer(mainWindow,kRegrabTimer,10,nullptr);
    }
    for(const auto& t:tiles){
        const snap::Link link=snap::Linked(b.frame,t.bounds.frame,b.work,tolerance);
        if(!link.Any())continue;
        const bool native=NativePair(arranged,b,t,link,tolerance);
        const RECT margin=Margin(t.bounds);
        // The bar stops at the neighbour's minimum size, so it is asked at the
        // press (one message; Windows keeps native partners apart itself).
        SIZE minimum{1,1};
        if(!native){const SIZE outer=Minimum(t.window,150);minimum={std::max(1L,outer.cx-margin.left-margin.right),std::max(1L,outer.cy-margin.top-margin.bottom)};}
        const RECT frame=snap::Flush(t.bounds.frame,b.work,tolerance);
        d.followers.push_back({t.window,link,frame,frame,minimum,native});
    }
    if(d.followers.empty())return;
    // Bars need every step of the drag; Windows draws its own for native
    // partners, so those drags only need the release. The window's own thread
    // only: a process-wide hook on explorer.exe would also wake for the
    // taskbar, the desktop and every child.
    if(std::any_of(d.followers.begin(),d.followers.end(),[](const Follower& f){return !f.native;})){
        DWORD pid{};const DWORD thread=GetWindowThreadProcessId(window,&pid);
        d.moves=SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE,EVENT_OBJECT_LOCATIONCHANGE,nullptr,DragMoved,pid,thread,WINEVENT_OUTOFCONTEXT);
        if(!d.moves)return;
    }
    if(!diary.empty())LateTick(); // The last drag's second look comes early.
    diaryStart=GetTickCount64();
    std::string line="press "+Hex(window)+" "+RectJson(b.frame)+" arranged="+std::to_string(arranged)+" seen="+RectJson(seen)+
        " border="+std::to_string(d.border)+" edges="+std::to_string(d.edges)+" pointer="+std::to_string(pointer.x)+","+std::to_string(pointer.y)+(d.press?" regrab="+std::to_string(d.press->y):"");
    for(const auto& f:d.followers){
        std::string members;
        for(LONG RECT::* m:f.link.edge)members+=m==&RECT::left?'l':m==&RECT::top?'t':m==&RECT::right?'r':m==&RECT::bottom?'b':'-';
        line+="\n  follow "+Hex(f.window)+" "+RectJson(f.frame)+" link="+members+" min="+std::to_string(f.minimum.cx)+","+std::to_string(f.minimum.cy)+(f.native?" native":"");
    }
    Note(line);
    drag=std::move(d);
    // Windows shows its bar at the press, before anything moves.
    DrawDrag(*drag);
}
// The grey dim over the neighbours that just jumped to the new edge.
void ShowDims(const Drag& d){
    std::size_t used=0;
    for(const auto& follower:d.followers){
        if(follower.native||used==std::size(dims)||EqualRect(&follower.placed,&follower.frame))continue;
        Fade(dims[used],kDimAlpha);Place(dims[used++],follower.placed);
    }
    for(;used<std::size(dims);++used)Place(dims[used],RECT{});
    dimStart=GetTickCount64();
    if(mainWindow)SetTimer(mainWindow,kDimTimer,15,nullptr);
}
// The furthest a hand gets between a press and the start of the sizing loop
// that Regrab asks for; more than that is another movement.
constexpr LONG kRegrabSlip=96;
// Windows ended the sizing loop: the bar goes, the neighbours jump to the
// new edge, and they keep following while the window still catches up.
void FinishDrag(HWND window,DWORD when){
    if(!drag||drag->window!=window)return;
    HideBars();
    if(!ReadDrag(*drag)||!drag->sizing){EndDrag();return;}
    if(drag->press){
        // Windows sized from where the pointer was when its loop started, a
        // little on from the press: the edge makes up for that now.
        POINT at{},ignored{};PointerPath(when,at,ignored);
        const RECT& start=drag->bounds.frame;
        const LONG lowest=start.bottom-(Minimum(window,150).cy-drag->margin.top-drag->margin.bottom);
        const LONG top=std::min(start.top+at.y-drag->press->y,lowest);
        if(std::abs(top-drag->last.top)<=kRegrabSlip){drag->aim=top;drag->last.top=top;}
    }
    Note("release "+Since()+" "+RectJson(drag->last));
    Catch(*drag,true);
    ShowDims(*drag);
    drag->released=true;drag->releasedAt=drag->stillSince=GetTickCount64();
    if(mainWindow)SetTimer(mainWindow,kSettleTimer,30,nullptr);
}
// After the release: once the dragged frame has held still for a moment and
// every window is in its place (or after 5 s at most), the drag is over.
void SettleTick(ULONGLONG still=200){
    if(!drag||!drag->released){if(mainWindow)KillTimer(mainWindow,kSettleTimer);return;}
    const ULONGLONG now=GetTickCount64();
    const bool there=ReadDrag(*drag)&&!Left(drag->window);
    // Windows sizes its own partners along; one that it left behind is placed
    // once the dragged window rests.
    if(there)Catch(*drag,now-drag->stillSince>=std::min(still,100ull));
    if((now-drag->stillSince>=still&&(!there||Landed(*drag)))||now-drag->releasedAt>=5000)EndDrag();
}
// A snapped window is held where it landed for a moment: Windows can still
// set the frame of its own snap after the receiver placed it, and an app can
// size itself once more. Only a frame that moved its inner edge, with its
// sides on the work area and its height unchanged, is put back (twice at
// most); anything else is the user's or the app's own doing and is left.
constexpr UINT_PTR kHoldTimer=7;
struct Hold {HWND window{};RECT frame{},work{};ULONGLONG until{};int fixes{};};
std::vector<Hold> holds;
void Drop(HWND h){holds.erase(std::remove_if(holds.begin(),holds.end(),[h](const Hold& x){return x.window==h;}),holds.end());}
void HoldAt(HWND h,const Bounds& b){
    Drop(h);
    if(IsZoomed(h)||!mainWindow)return;
    holds.push_back({h,b.frame,b.work,GetTickCount64()+1200,0});
    SetTimer(mainWindow,kHoldTimer,25,nullptr);
}
// Puts a window this receiver placed back where it was when only its border
// changed (see Rested): the same window rectangle, another margin, read twice.
// Nobody moved it then. Four times at most for each place.
void WatchBorders(){
    if(drag||arranging||ButtonDown())return;
    for(auto& [h,r]:rested){
        Bounds b;
        if(!r.placed||r.fixes>=4||Left(h)||!ReadBounds(h,b))continue;
        if(IsRectEmpty(&r.outer)){Learn(r,b);continue;}
        const RECT margin=Margin(b);
        if(!EqualRect(&b.outer,&r.outer)||EqualRect(&margin,&r.margin)){r.next=r.margin;continue;}
        if(!EqualRect(&margin,&r.next)){r.next=margin;continue;}
        const RECT frame=Inner(r.outer,r.margin),out=Outer(frame,margin);
        SetWindowPos(h,nullptr,out.left,out.top,Width(out),Height(out),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
        r.outer=out;r.margin=margin;++r.fixes;
        Note("border "+Hex(h)+" "+ClassOf(h)+" was="+RectJson(b.frame)+" to="+RectJson(frame)+" margin="+RectJson(margin));FlushDiary();
    }
}
void HoldTick(){
    WatchBorders();
    const ULONGLONG now=GetTickCount64();
    const bool pressed=ButtonDown();
    for(auto i=holds.begin();i!=holds.end();){
        Bounds b;
        if(now>i->until||pressed||!IsWindow(i->window)||IsIconic(i->window)||IsZoomed(i->window)||InMoveSize(i->window)||
           (drag&&drag->window==i->window)||!ReadBounds(i->window,b)||!EqualRect(&b.work,&i->work)){i=holds.erase(i);continue;}
        const RECT& f=b.frame;const RECT& held=i->frame;
        const bool moved=!Near(f,held,0);
        auto close=[](LONG x,LONG y){return std::abs(x-y)<=3;};
        const bool sameSides=close(f.top,held.top)&&close(f.bottom,held.bottom)&&
            (close(held.left,b.work.left)?close(f.left,held.left):close(f.right,held.right));
        if(moved&&sameSides&&i->fixes<2){
            const RECT out=Outer(held,Margin(b));
            SetWindowPos(i->window,nullptr,out.left,out.top,Width(out),Height(out),SWP_NOZORDER|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS);
            ++i->fixes;Note("relock +"+std::to_string(now-(i->until-1200))+" "+Hex(i->window)+" was="+RectJson(f)+" to="+RectJson(held));FlushDiary();
        }else if(moved&&!sameSides){i=holds.erase(i);continue;}
        ++i;
    }
    if(holds.empty()&&mainWindow)KillTimer(mainWindow,kHoldTimer);
}
// A snap right after a drag keeps the drag's split and lets its windows land
// first: a neighbour still on its way would give the snap its old column.
void LandDrag(){
    ULONGLONG until=GetTickCount64()+3*kPatience;
    auto wait=[&]{Pump();Idle();return !stopping&&GetTickCount64()<until;};
    // A busy window ends its sizing loop, and takes its last step, only after
    // the button is up.
    while(drag&&!drag->released&&InMoveSize(drag->window)&&!ButtonDown()&&wait());
    // The loop can be over before Windows' word of it arrives.
    if(drag&&!drag->released&&!InMoveSize(drag->window))FinishDrag(drag->window,GetTickCount());
    until=GetTickCount64()+kPatience;
    while(drag&&drag->released&&wait())SettleTick(60);
    EndDrag();
    while(!stopping&&GetTickCount64()<until&&std::any_of(pending.begin(),pending.end(),[](const Pending& p){return !Left(p.window)&&!At(p.window,p.frame);})){Pump();Idle();}
    pending.clear();
}
// The dim: 40% grey for 120 ms, then gone over 100 ms.
void DimTick(){
    const ULONGLONG age=GetTickCount64()-dimStart;
    const BYTE alpha=age<120?kDimAlpha:age>=220?0:static_cast<BYTE>(kDimAlpha*(220-age)/100);
    for(auto& dim:dims){if(alpha)Fade(dim,alpha);else Place(dim,RECT{});}
    if(!alpha&&mainWindow)KillTimer(mainWindow,kDimTimer);
}
// Windows' hover strip: when the pointer rests on a shared edge that Windows
// does not draw itself (it shows the resize cursor there), a translucent dark
// strip marks the edge after 150 ms. Checked every 50 ms; the layout costs a
// message to each window, so it is read only once the resize cursor has
// rested for 100 ms with no button down (not on every pause of a moving
// pointer, nor right after a release, when a gesture may follow).
struct Hover {POINT at{};ULONGLONG since{};RECT strip{};bool read{};};
Hover hovering;
void HoverTick(){
    WatchPointer();
    static unsigned tick=0;
    if(++tick%5==0)WatchBorders(); // Four times a second.
    if(drag||arranging){Place(hover,RECT{});return;}
    CURSORINFO cursor{sizeof(cursor)};
    static const HCURSOR acrossCursor=LoadCursor(nullptr,IDC_SIZEWE),downCursor=LoadCursor(nullptr,IDC_SIZENS);
    if(!GetCursorInfo(&cursor)||!(cursor.flags&CURSOR_SHOWING)||(cursor.hCursor!=acrossCursor&&cursor.hCursor!=downCursor)||
       (GetAsyncKeyState(VK_LBUTTON)|GetAsyncKeyState(VK_RBUTTON))&0x8000){
        hovering={};Place(hover,RECT{});return;
    }
    const ULONGLONG now=GetTickCount64();
    if(cursor.ptScreenPos.x!=hovering.at.x||cursor.ptScreenPos.y!=hovering.at.y||!hovering.since){
        hovering={cursor.ptScreenPos,now,{},false};Place(hover,RECT{});return;
    }
    if(!hovering.read){
        if(now-hovering.since<100)return;
        hovering.read=true;
        HWND window=GetAncestor(WindowFromPoint(cursor.ptScreenPos),GA_ROOT);Bounds b;
        if(!window||!Arrangeable(window)||IsZoomed(window)||!ReadBounds(window,b))return;
        const int tolerance=ToleranceFor(window);const LONG thickness=DividerThickness(window);
        const unsigned edges=snap::EdgesAt(b.frame,cursor.ptScreenPos,thickness)&(cursor.hCursor==acrossCursor?snap::LeftEdge|snap::RightEdge:snap::TopEdge|snap::BottomEdge);
        if(!edges)return;
        const std::vector<Tile> tiles=LayoutTiles(window,b,tolerance,false);
        const bool arranged=isWindowArranged&&isWindowArranged(window);
        if(!arranged&&!snap::Locate(b.frame,b.work,Frames(tiles),tolerance).cell)return;
        snap::Bars strip;
        for(const auto& t:tiles){
            const snap::Link link=snap::Linked(b.frame,t.bounds.frame,b.work,tolerance);
            if(link.Any()&&!NativePair(arranged,b,t,link,tolerance))snap::AddBars(strip,b.frame,t.bounds.frame,link,thickness,edges);
        }
        hovering.strip=IsRectEmpty(&strip.line[1])?strip.line[0]:strip.line[1];
    }
    if(now-hovering.since>=150)Place(hover,hovering.strip);
}
void CALLBACK ResizeEvent(HWINEVENTHOOK,DWORD event,HWND h,LONG object,LONG child,DWORD,DWORD when){
    if(object!=OBJID_WINDOW||child!=CHILDID_SELF||stopping)return;
    if(event==EVENT_SYSTEM_MOVESIZESTART)BeginDrag(h,when);
    else if(event==EVENT_SYSTEM_MOVESIZEEND){
        FinishDrag(h,when);
        if(Bounds b;!drag&&ReadBounds(h,b))Rest(h,b.frame);
    }
}
// Waits up to half a second for the window to reach a state.
template<class Done> bool WaitFor(HWND h,Done done) {
    ULONGLONG deadline=GetTickCount64()+500;
    do {
        Pump();
        if (!IsWindow(h)) return false;
        if (done()) return true;
        Idle();
    } while (GetTickCount64()<deadline);
    return false;
}
bool WaitState(HWND h, bool maximized) {
    return WaitFor(h,[&]{return !!IsZoomed(h)==maximized && (maximized || !isWindowArranged || !isWindowArranged(h));});
}
bool Restore(HWND h) {
    if (IsZoomed(h) || (isWindowArranged && isWindowArranged(h))) {
        ShowWindowAsync(h,SW_RESTORE);
        if (!WaitState(h,false)) return false;
    }
    return true;
}
bool MoveFrame(HWND h, RECT wanted, Bounds& actual,bool keepArranged=false) {
    if ((!keepArranged&&!Restore(h)) || !ReadBounds(h,actual)) return false;
    const SIZE minimum=Minimum(h);
    long extraX=Width(actual.outer)-Width(actual.frame), extraY=Height(actual.outer)-Height(actual.frame);
    if (Width(wanted)+extraX<minimum.cx || Height(wanted)+extraY<minimum.cy) {
        long width=std::max(Width(wanted),minimum.cx-extraX);
        long height=std::max(Height(wanted),minimum.cy-extraY);
        if (width>Width(actual.work) || height>Height(actual.work)) {
            lastError=L"This window's minimum size is larger than the available desktop."; return false;
        }
        bool right=wanted.right==actual.work.right;
        bool left=wanted.left==actual.work.left;
        bool top=wanted.top==actual.work.top;
        bool bottom=wanted.bottom==actual.work.bottom;
        wanted=Center(actual.work,SIZE{width,height});
        if (right) {wanted.right=actual.work.right; wanted.left=wanted.right-width;}
        else if (left) {wanted.left=actual.work.left; wanted.right=wanted.left+width;}
        if (top) {wanted.top=actual.work.top; wanted.bottom=wanted.top+height;}
        else if (bottom) {wanted.bottom=actual.work.bottom; wanted.top=wanted.bottom-height;}
    }
    // Match the visible DWM frame, including custom title bars and invisible resize margins.
    for (int attempt=0;attempt<3;attempt++) {
        if (!ReadBounds(h,actual)) return false;
        const RECT out=Outer(wanted,Margin(actual));
        if (!SetWindowPos(h,nullptr,out.left,out.top,Width(out),Height(out),
            SWP_NOZORDER|SWP_NOACTIVATE|SWP_ASYNCWINDOWPOS|SWP_NOOWNERZORDER)) return false;
        // A busy window takes the last request as late as it answers.
        // Exact, or within 2 px once the frame has held still for 40 ms (an
        // app that sizes itself in steps, such as a console, cannot land
        // exactly).
        ULONGLONG deadline=GetTickCount64()+(attempt<2?220:kPatience),still=GetTickCount64();RECT last=actual.frame;
        do {
            Pump();
            if (!ReadBounds(h,actual)) return false;
            if (Near(actual.frame,wanted,0)) return true;
            if (!EqualRect(&actual.frame,&last)) {last=actual.frame;still=GetTickCount64();}
            else if (Near(actual.frame,wanted,2)&&GetTickCount64()-still>=40) return true;
            Idle();
        } while (GetTickCount64()<deadline);
    }
    lastError=L"The application did not accept the requested window position.";
    return false;
}
// Snap diary: what a side snap saw and chose, beside the drag diary, so a
// snap that lands in the wrong place on a real desk can be read back. Every
// window on the work area is listed, with whether the layout counted it.
void NoteSnap(HWND h,Action action,const RECT& work,const std::vector<RECT>& tiles,bool decided,const RECT& destination){
    if(drag)return; // Never mixed into a drag's record.
    if(!diary.empty())LateTick();
    diaryStart=GetTickCount64();
    const char* names[]={"left","right","up","down"};
    std::string line="snap "+std::string(names[static_cast<int>(action)])+" "+Hex(h)+" work="+RectJson(work)+
        " column="+(decided?"tiles":"half")+" to="+RectJson(destination);
    struct Scan{HWND self;HMONITOR monitor;std::string* line;const std::vector<RECT>* tiles;int count;}scan{h,MonitorFromWindow(h,MONITOR_DEFAULTTONEAREST),&line,&tiles,0};
    EnumWindows([](HWND w,LPARAM value)->BOOL{
        auto& s=*reinterpret_cast<Scan*>(value);
        if(w==s.self||!IsWindowVisible(w)||IsIconic(w)||Cloaked(w)||MonitorFromWindow(w,MONITOR_DEFAULTTONULL)!=s.monitor)return TRUE;
        if(++s.count>16)return FALSE;
        const RECT f=FrameNow(w);
        if(f.right-f.left<=0||f.bottom-f.top<=0)return TRUE;
        const bool counted=std::any_of(s.tiles->begin(),s.tiles->end(),[&](const RECT& t){return EqualRect(&t,&f)!=FALSE;});
        *s.line+="\n  window "+Hex(w)+" "+ClassOf(w)+" "+RectJson(f)+(IsZoomed(w)?" maximized":"")+(Arrangeable(w)?"":" not-arrangeable")+
            (isWindowArranged&&isWindowArranged(w)?" arranged":"")+(counted?" tile":"");
        return TRUE;
    },reinterpret_cast<LPARAM>(&scan));
    Note(line);FlushDiary();
}
// besideTile: set when a side snap ended next to a tile (see WM_TIMER).
bool Apply(HWND h, Action action, bool test=false,const Target* captured=nullptr,bool* besideTile=nullptr) {
    lastError.clear();
    Target target;
    if(!test){
        if(captured)target=*captured;else if(!CaptureTarget(h,target))return false;
        if(!WaitForRelease(target)){lastError=L"The snap command was cancelled because focus changed or its modifiers stayed pressed.";return false;}
    }
    if (!Eligible(h,test)) {lastError=L"The selected window cannot be arranged safely."; return false;}
    Bounds b;
    if (!ReadBounds(h,b)) return false;
    DWORD pid{}; GetWindowThreadProcessId(h,&pid);
    // The layout as the other windows on this work area draw it now. The
    // isolated self-test runs on an empty layout.
    const int tolerance=ToleranceFor(h);
    bool vertical=action==Action::Up||action==Action::Down;
    // Up and Down on a maximized window never look at the layout. The layout
    // is read before Windows' own snap starts: read after it, the final move
    // could land while Windows still settled a window coming from maximized
    // (lab run 10 Dec 2026: two of three maximized-to-left snaps stayed on
    // Windows' half).
    const bool skipLayout=test||(IsZoomed(h)&&vertical);
    const std::vector<RECT> tiles=skipLayout?std::vector<RECT>{}:Frames(LayoutTiles(h,b,tolerance,true));
    // A maximized window hid the layout until now (see snap::Column).
    const bool covering=IsZoomed(h)!=FALSE;
    snap::Fit fit=snap::Locate(b.frame,b.work,tiles,tolerance);
    // Up and Down keep the column a window sits in; a window that only
    // remembers its side gets that side's column from the layout.
    const bool ownColumn=vertical&&fit.cell;
    auto found=states.find(h);
    // A maximized window's frame can settle after the state was saved (an
    // app that adjusts its caption once maximized): on the same work area it
    // is still the same maximized window.
    const bool sameFrame=found!=states.end()&&(Near(found->second.last,b.frame)||
        (found->second.maximized&&IsZoomed(h)&&EqualRect(&found->second.work,&b.work)));
    if (found!=states.end() && (found->second.pid!=pid || (!test&&found->second.marker!=target.marker) ||
        found->second.maximized!=!!IsZoomed(h) || !sameFrame)) {
        states.erase(found); found=states.end();
    }
    if (found!=states.end() && !fit.cell) fit={found->second.side,found->second.row,found->second.cell};
    bool restoreCorner=found!=states.end()&&found->second.maximized&&found->second.cell&&IsZoomed(h)&&action==Action::Down;
    RECT beforeMaximize=restoreCorner?found->second.beforeMaximize:RECT{};
    if (vertical&&IsZoomed(h)&&!restoreCorner) {
        if(action==Action::Up)return true;
        // Down on a maximized window that no corner owns restores it, as
        // Win+Down does: back to where it floated before.
        if(!test&&!InputReady(target))return false;
        states.erase(h);
        if(!ShowWindowAsync(h,SW_RESTORE)||!WaitFor(h,[h]{return !IsZoomed(h);})){lastError=L"The application did not accept restoring.";return false;}
        return true;
    }
    // Up maximizes a window that is not in the layout; Down leaves it be.
    if (vertical && !fit.cell && !restoreCorner && action==Action::Down) return true;
    // Up and Down stay in the window's column: a side, or the middle column
    // it sits in (side 0). Left and Right take that side's full height.
    int targetSide=vertical?fit.side:(action==Action::Left?-1:1);
    int targetRow=restoreCorner?-1:vertical?(action==Action::Up?-1:1):0;
    bool maximize=action==Action::Up&&(fit.row<0||!fit.cell)&&!IsZoomed(h);
    if (maximize) {
        if(!test&&!InputReady(target))return false;
        beforeMaximize=b.frame;
        if (!ShowWindowAsync(h,SW_MAXIMIZE)||!WaitState(h,true)||!ReadBounds(h,b)) {
            lastError=L"The application did not accept maximization.";return false;
        }
    } else {
        // Windows arranges windows on a side only; a middle column is placed
        // as it is, without Windows' arranged state.
        const bool middle=!targetSide;
        const RECT column=b.frame;
        // When Windows ignores its own command for this window, it is placed
        // the way a middle column is: where it belongs, without the arranged
        // state, rather than not at all.
        bool native=!test&&!middle;
        if(native){
            bool ignored=false;
            if(!NativeSide(target,targetSide,&ignored)){
                if(!ignored||!InputReady(target))return false;
                native=false;
            }
        }
        if(!test&&!ReadBounds(h,b))return false;
        RECT destination=beforeMaximize;
        bool decided=true;
        if(!restoreCorner){
            decided=ownColumn||middle||snap::Column(b.work,targetSide>0,tiles,tolerance,!covering).has_value();
            destination=snap::Place(b.work,targetSide,targetRow,tiles,tolerance,ownColumn||middle?&column:nullptr,!covering);
        }
        const bool landed=MoveFrame(h,destination,b,native)&&(!native||isWindowArranged(h));
        // Noted once the window is there: before, the note would hold it on
        // Windows' half.
        if(!test&&!restoreCorner)NoteSnap(h,action,b.work,tiles,decided,destination);
        if(!landed)return false;
        // Beside a window Windows did not arrange, Windows still sees free
        // space there and offers Snap Assist for it; that offer is closed.
        if(besideTile&&!vertical)*besideTile=snap::Meets(b.frame,targetSide>0?0:2,tiles,tolerance);
    }
    State& s=states[h];s.pid=pid;s.marker=target.marker;s.side=targetSide;s.row=targetRow;s.cell=!maximize||fit.cell;
    s.maximized=maximize;s.beforeMaximize=maximize?beforeMaximize:RECT{};s.last=b.frame;s.work=b.work;
    for (auto i=states.begin();i!=states.end();) {
        if (!IsWindow(i->first)) i=states.erase(i); else ++i;
    }
    return true;
}
std::string RectJson(const RECT& r) {
    return "["+std::to_string(r.left)+","+std::to_string(r.top)+","+
           std::to_string(r.right)+","+std::to_string(r.bottom)+"]";
}
bool WriteUtf8(const std::wstring& file, const std::string& text) {
    HANDLE output=CreateFile(file.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (output==INVALID_HANDLE_VALUE) return false;
    DWORD written{}; bool ok=WriteFile(output,text.data(),static_cast<DWORD>(text.size()),&written,nullptr)&&written==text.size();
    CloseHandle(output); return ok;
}
void Output(const std::string& text) {
    HANDLE out=GetStdHandle(STD_OUTPUT_HANDLE); DWORD n;
    if (out && out!=INVALID_HANDLE_VALUE) WriteFile(out,text.data(),static_cast<DWORD>(text.size()),&n,nullptr);
}
std::vector<Binding> RequestedBindings(const patch::Config& config,bool privateActive) {
    std::vector<Binding> result;constexpr Action actions[]={Action::Left,Action::Up,Action::Right,Action::Down};
    if(privateActive)for(int i=0;i<4;i++)result.push_back({101+i,patch::GestureModifiers,patch::GestureKeys[i],actions[i]});
    if(config.flags&patch::KeyboardShortcuts)for(int i=0;i<4;i++)result.push_back({201+i,config.keyboardModifiers,config.keyboardKeys[i],actions[i]});
    return result;
}
bool RegisterSet(HWND h,const std::vector<Binding>& keys) {
    size_t i=0;for(;i<keys.size();i++)if(!RegisterHotKey(h,keys[i].id,keys[i].modifiers|MOD_NOREPEAT,keys[i].key))break;
    if(i==keys.size())return true;
    while(i)UnregisterHotKey(h,keys[--i].id);return false;
}
void PublishInputs(HWND h) {
    DWORD inputs=0;
    for(const auto& b:activeBindings) {
        if(b.id>=201)inputs|=patch::KeyboardShortcuts;
        else if(activeConfig.flags&patch::TouchpadGestures)inputs|=patch::TouchpadGestures;
    }
    SetPropW(h,L"Win10NativePatch.ActiveInputs.v2",reinterpret_cast<HANDLE>(static_cast<ULONG_PTR>(inputs)));
}
bool RegisterKeys(HWND h,bool silent=false) {
    if(reloadingKeys)return false;
    struct ReloadGuard{ReloadGuard(){reloadingKeys=true;}~ReloadGuard(){reloadingKeys=false;}} guard;
    auto config=patch::LoadConfig();auto status=patch::ReadGestureStatus();auto wanted=RequestedBindings(config,status.privateBindingsActive);
    auto before=activeBindings;for(const auto& b:before)UnregisterHotKey(h,b.id);
    if(!RegisterSet(h,wanted)) {
        bool recovered=RegisterSet(h,before);activeBindings=recovered?before:std::vector<Binding>{};
        PublishInputs(h);
        lastError=recovered?L"A snapping shortcut is already in use. The previous working shortcuts were kept. Choose another combination in Options.":L"A snapping shortcut is already in use, and the previous shortcuts could not be restored. Review the conflicting shortcut utility in Options.";
        if(!silent)MessageBoxW(h,lastError.c_str(),L"Native Snap",MB_ICONERROR|MB_OK);
        return false;
    }
    activeBindings=std::move(wanted);activeConfig=config;PublishInputs(h);return true;
}
void UnregisterKeys(HWND h) {
    RemovePropW(h,L"Win10NativePatch.ActiveInputs.v2");
    for(const auto& b:activeBindings)UnregisterHotKey(h,b.id);activeBindings.clear();
}
void RemoveIdleStartup() {
    // Only remove our exact native command; never touch the v1 migration route
    // or a startup entry whose command was subsequently changed by the user.
    HKEY key{};if(RegOpenKeyExW(HKEY_CURRENT_USER,L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",0,KEY_QUERY_VALUE|KEY_SET_VALUE,&key)!=ERROR_SUCCESS)return;
    wchar_t command[32768];DWORD type{},size=sizeof(command);
    std::wstring expected=L"\""+patch::SiblingPath(L"NativeSnap.exe")+L"\"";
    if(RegQueryValueExW(key,L"Win10NativePatch.NativeSnap.v2",nullptr,&type,reinterpret_cast<BYTE*>(command),&size)==ERROR_SUCCESS&&type==REG_SZ&&size>=sizeof(wchar_t)&&command[size/sizeof(wchar_t)-1]==0&&!_wcsicmp(command,expected.c_str()))RegDeleteValueW(key,L"Win10NativePatch.NativeSnap.v2");
    RegCloseKey(key);
}
LRESULT CALLBACK WindowProc(HWND h, UINT message, WPARAM w, LPARAM l) {
    if(message==patch::SettingsChangedMessage()) {
        if(arranging||reloadingKeys)return 2; // Busy, retry without changing the request.
        bool ok=RegisterKeys(h,true);
        if(ok&&activeBindings.empty()&&!(activeConfig.flags&patch::KeyboardShortcuts)){RemoveIdleStartup();PostMessageW(h,patch::SnapStopMessage(),0,0);}
        return ok?1:0;
    }
    if(message==patch::SnapStopMessage()){DestroyWindow(h);return 0;}
    switch(message) {
    case WM_HOTKEY:
        {
            auto binding=std::find_if(activeBindings.begin(),activeBindings.end(),[&](const Binding& b){return b.id==static_cast<int>(w);});
            if(binding==activeBindings.end())return 0;Action action=binding->action;
            if(binding->id<201&&!(activeConfig.flags&patch::TouchpadGestures))return 0;
            HWND foreground=GetForegroundWindow();
            // A gesture right after a side snap meets Snap Assist: it is for
            // the window that was just snapped.
            const bool assistOpen=SnapAssist(foreground);
            const HWND owner=arranging&&IsWindow(snapping)?snapping:
                IsWindow(lastSnapped)&&GetTickCount64()-lastSnappedAt<15000?lastSnapped:nullptr;
            const bool assist=assistOpen&&owner;
            if(assist)foreground=owner;
            Target target;if(CaptureTarget(foreground,target)){requests.push_back({target,action,assist});PostMessageW(h,WM_APP+1,0,0);}else MessageBeep(MB_ICONWARNING);
        }
        return 0;
    case WM_APP+1:
        if(!arranging&&!requests.empty()){
            Request next=requests.front();requests.pop_front();
            arranging=true;
            const ULONGLONG started=GetTickCount64();
            if(!(next.assist?CloseAssistFor(next.target):InputReady(next.target))){
                lastError=L"The window was no longer in front.";NoteFailedSnap(next.target.window,static_cast<int>(next.action),started);MessageBeep(MB_ICONWARNING);
            }else{
                FastTimer fast;bool besideTile=false;snapping=next.target.window;Drop(next.target.window);
                LandDrag();
                if(!Apply(next.target.window,next.action,false,&next.target,&besideTile)){NoteFailedSnap(next.target.window,static_cast<int>(next.action),started);MessageBeep(MB_ICONWARNING);}
                else{
                    lastSnapped=next.target.window;lastSnappedAt=GetTickCount64();
                    if(Bounds b;ReadBounds(lastSnapped,b)){Rest(lastSnapped,b.frame,true);HoldAt(lastSnapped,b);}
                    if(besideTile){assistDeadline=lastSnappedAt+2000;nextEscape=assistClosedAt=0;SetTimer(h,kAssistTimer,25,nullptr);}
                }
            }
            arranging=false;snapping=nullptr;
            if(!requests.empty())PostMessageW(h,WM_APP+1,0,0);
        }
        return 0;
    case WM_TIMER:
        // Snap Assist opens a few hundred milliseconds after a side snap, in
        // two steps (a staging window, then the picker); Esc in the first can
        // be lost, so it is repeated until the picker is gone or time is up.
        if(w==kAssistTimer){
            // Once the picker has stayed closed for a moment the timer ends,
            // so a Task View the user opens on purpose right after is left alone.
            const ULONGLONG now=GetTickCount64();const bool open=SnapAssist(GetForegroundWindow());
            if(open)assistClosedAt=0;else if(nextEscape&&!assistClosedAt)assistClosedAt=now;
            if(now>assistDeadline||(assistClosedAt&&now-assistClosedAt>=350)){KillTimer(h,kAssistTimer);return 0;}
            if(open&&ModifiersReleased()&&now>=nextEscape){PressEscape();nextEscape=now+150;}
        }
        else if(w==kHoverTimer)HoverTick();
        else if(w==kDimTimer)DimTick();
        else if(w==kSettleTimer)SettleTick();
        else if(w==kLateTimer)LateTick();
        else if(w==kHoldTimer)HoldTick();
        else if(w==kRegrabTimer)RegrabTick();
        return 0;
    case WM_CLOSE: return 0; // Not a stop request; see patch::SnapStopMessage.
    case WM_DESTROY: stopping=true;requests.clear();EndDrag();
        for(UINT_PTR timer:{kAssistTimer,kHoverTimer,kDimTimer,kLateTimer,kRegrabTimer,kHoldTimer})KillTimer(h,timer);
        FlushDiary();
        DestroyOverlays();
        UnregisterKeys(h);PostQuitMessage(0);return 0;
    case WM_DISPLAYCHANGE: states.clear();EndDrag();rested.clear();return 0;
    }
    return DefWindowProc(h,message,w,l);
}
LRESULT CALLBACK TestProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m==WM_NCCALCSIZE && testNoFrame) return 0;
    if (m==WM_GETMINMAXINFO && GetWindowLongPtr(h,GWLP_USERDATA)) {
        auto info=reinterpret_cast<MINMAXINFO*>(l);
        info->ptMinTrackSize={testMinimum.cx,testMinimum.cy};return 0;
    }
    return DefWindowProc(h,m,w,l);
}
bool ParseAction(const std::wstring& text, Action& action) {
    if (text==L"left") action=Action::Left;
    else if(text==L"right") action=Action::Right;
    else if(text==L"up") action=Action::Up;
    else if(text==L"down") action=Action::Down;
    else return false;
    return true;
}
int SelfTest(HINSTANCE instance, const std::wstring& path) {
    HWND originalForeground=GetForegroundWindow();
    std::vector<std::pair<std::string,bool>> checks;
    auto check=[&](const std::string& name,bool success){checks.emplace_back(name,success);};
    RECT synthetic{-1921,-100,0,981};
    RECT left=Half(synthetic,false), right=Half(synthetic,true);
    check("negative_odd_half_partition",left.left==-1921 && left.right==right.left && right.right==0 && Width(left)+Width(right)==1921);
    RECT centered=Center(synthetic,SIZE{801,501});
    check("negative_odd_center",Width(centered)==801 && Height(centered)==501 && centered.left==-1361 && centered.top==190);
    WNDCLASS wc{};wc.hInstance=instance;wc.lpfnWndProc=TestProc;wc.lpszClassName=kTestClass;
    wc.hCursor=LoadCursor(nullptr,IDC_ARROW);wc.hbrBackground=reinterpret_cast<HBRUSH>(COLOR_WINDOW+1);
    bool registeredClass=RegisterClass(&wc)!=0;
    HWND h=registeredClass?CreateWindowEx(WS_EX_NOACTIVATE,kTestClass,L"Native Snap isolated verification",
        WS_OVERLAPPEDWINDOW,100,100,800,550,nullptr,nullptr,instance,nullptr):nullptr;
    check("isolated_test_window_created",h!=nullptr);
    int monitorCount=0;
    EnumDisplayMonitors(nullptr,nullptr,[](HMONITOR,HDC,LPRECT,LPARAM data)->BOOL{++*reinterpret_cast<int*>(data);return TRUE;},reinterpret_cast<LPARAM>(&monitorCount));
    Bounds before{},after{};
    if(h) {
        ShowWindow(h,SW_SHOWNOACTIVATE);UpdateWindow(h);Pump();ReadBounds(h,before);
        // Every destination is seeded without saved state, as if another window
        // manager had placed it there. Exercise all four actions from each one.
        struct Tile {const char* name;int side,row;};
        const Tile tiles[]={{"left_half",-1,0},{"right_half",1,0},
            {"top_left",-1,-1},{"bottom_left",-1,1},
            {"top_right",1,-1},{"bottom_right",1,1}};
        const Action actions[]={Action::Left,Action::Right,Action::Up,Action::Down};
        const char* actionNames[]={"left","right","up","down"};
        for(const auto& tile:tiles)for(size_t i=0;i<4;i++) {
            states.erase(h);Bounds seeded;
            RECT source=tile.row?Quarter(before.work,tile.side>0,tile.row>0):Half(before.work,tile.side>0);
            bool seededOk=MoveFrame(h,source,seeded);states.erase(h);
            bool vertical=actions[i]==Action::Up||actions[i]==Action::Down;
            int targetSide=vertical?tile.side:(actions[i]==Action::Left?-1:1);
            int targetRow=vertical?(actions[i]==Action::Up?-1:1):0;
            RECT expected=targetRow?Quarter(before.work,targetSide>0,targetRow>0):Half(before.work,targetSide>0);
            bool expectMaximized=tile.row<0&&actions[i]==Action::Up;
            check(std::string("transition_")+tile.name+"_"+actionNames[i],
                seededOk&&Apply(h,actions[i],true)&&!IsIconic(h)&&ReadBounds(h,after)&&
                (expectMaximized?!!IsZoomed(h):!IsZoomed(h)&&Near(after.frame,expected,2)));
        }
        states.erase(h);Bounds floating;
        bool floatingOk=MoveFrame(h,before.frame,floating);states.erase(h);
        RECT first=floating.frame;
        check("floating_up_maximizes",floatingOk&&Apply(h,Action::Up,true)&&!IsIconic(h)&&IsZoomed(h));
        check("floating_repeated_up_stays_maximized",Apply(h,Action::Up,true)&&!IsIconic(h)&&IsZoomed(h));
        check("floating_maximized_down_restores_floating_frame",Apply(h,Action::Down,true)&&!IsIconic(h)&&!IsZoomed(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        // Reset independently so a failed Up test cannot mask Down behavior.
        states.erase(h);floatingOk=MoveFrame(h,before.frame,floating);states.erase(h);first=floating.frame;
        check("floating_down_leaves_window_unchanged",floatingOk&&Apply(h,Action::Down,true)&&!IsIconic(h)&&!IsZoomed(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("floating_repeated_down_leaves_window_unchanged",Apply(h,Action::Down,true)&&!IsIconic(h)&&!IsZoomed(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("saved_corner_right_selects_right_half",Apply(h,Action::Left,true)&&Apply(h,Action::Down,true)&&Apply(h,Action::Right,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,true),2));
        check("saved_corner_left_selects_left_half",Apply(h,Action::Up,true)&&Apply(h,Action::Left,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,false),2));
        // Invalidate saved tile state through an external move of this window.
        SetWindowPos(h,nullptr,before.work.left+60,before.work.top+70,700,480,SWP_NOACTIVATE|SWP_NOZORDER);Pump();ReadBounds(h,after);first=after.frame;
        check("manual_move_invalidates_saved_side_for_up",Apply(h,Action::Up,true)&&!IsIconic(h)&&IsZoomed(h)&&
            Apply(h,Action::Down,true)&&!IsZoomed(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("manual_move_invalidates_saved_side_for_down",Apply(h,Action::Down,true)&&!IsIconic(h)&&!IsZoomed(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("floating_right_selects_right_half",Apply(h,Action::Right,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,true),2));
        SetWindowLongPtr(h,GWLP_USERDATA,1);
        testMinimum={Width(before.work)*6/10,Height(before.work)*8/10};
        check("application_minimum_keeps_bottom_and_right_edges",Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Width(after.outer)>=testMinimum.cx&&Height(after.outer)>=testMinimum.cy&&abs(after.frame.bottom-after.work.bottom)<=2&&abs(after.frame.right-after.work.right)<=2);
        first=after.frame;
        check("minimum_size_repeated_down_is_stable",Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("minimum_size_horizontal_resets_to_left_half",Apply(h,Action::Left,true)&&ReadBounds(h,after)&&Width(after.outer)>=testMinimum.cx&&abs(after.frame.left-after.work.left)<=2&&abs(after.frame.top-after.work.top)<=2&&abs(after.frame.bottom-after.work.bottom)<=2);
        check("minimum_size_keeps_bottom_and_left_edges",Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Width(after.outer)>=testMinimum.cx&&Height(after.outer)>=testMinimum.cy&&abs(after.frame.bottom-after.work.bottom)<=2&&abs(after.frame.left-after.work.left)<=2);
        SetWindowLongPtr(h,GWLP_USERDATA,0);
        LONG_PTR style=GetWindowLongPtr(h,GWL_STYLE);
        SetWindowLongPtr(h,GWL_STYLE,style&~WS_THICKFRAME);
        check("nonresizable_window_is_rejected",!Eligible(h,true));
        SetWindowLongPtr(h,GWL_STYLE,WS_POPUP|WS_VISIBLE);
        SetWindowPos(h,nullptr,after.monitor.left,after.monitor.top,Width(after.monitor),Height(after.monitor),SWP_NOACTIVATE|SWP_NOZORDER|SWP_FRAMECHANGED);
        check("borderless_fullscreen_is_rejected",!Eligible(h,true));
        SetWindowLongPtr(h,GWL_STYLE,(style&~WS_CAPTION)|WS_THICKFRAME);
        testNoFrame=true;
        SetWindowPos(h,nullptr,before.work.left+50,before.work.top+50,700,500,SWP_NOACTIVATE|SWP_NOZORDER|SWP_FRAMECHANGED);states.erase(h);
        check("frameless_resizable_window_is_frame_aware",Apply(h,Action::Left,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,false),2));
        check("left_down_is_bottom_left",Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,false,true),2));
        first=after.frame;
        check("left_down_down_stays_visible_bottom_left",Apply(h,Action::Down,true)&&!IsIconic(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("left_down_left_selects_left_half",Apply(h,Action::Left,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,false),2));
        check("left_corner_up_is_top_left",Apply(h,Action::Up,true)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,false,false),2));
        check("left_up_up_maximizes",Apply(h,Action::Up,true)&&IsZoomed(h)&&!IsIconic(h));
        check("left_up_up_up_stays_maximized",Apply(h,Action::Up,true)&&IsZoomed(h)&&!IsIconic(h));
        check("left_maximized_down_restores_top_corner",Apply(h,Action::Down,true)&&!IsZoomed(h)&&!IsIconic(h)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,false,false),2));
        check("left_corner_right_selects_right_half",Apply(h,Action::Right,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,true),2));
        check("right_up_is_top_right",Apply(h,Action::Up,true)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,true,false),2));
        check("right_up_up_maximizes",Apply(h,Action::Up,true)&&IsZoomed(h)&&!IsIconic(h));
        check("right_up_up_up_stays_maximized",Apply(h,Action::Up,true)&&IsZoomed(h)&&!IsIconic(h));
        check("right_maximized_down_restores_top_corner",Apply(h,Action::Down,true)&&!IsZoomed(h)&&!IsIconic(h)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,true,false),2));
        check("right_up_right_selects_right_half",Apply(h,Action::Right,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,true),2));
        check("right_corner_down_is_bottom_right",Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,true,true),2));
        first=after.frame;
        check("right_down_down_stays_visible",Apply(h,Action::Down,true)&&!IsIconic(h)&&ReadBounds(h,after)&&Near(first,after.frame,0));
        check("right_corner_left_selects_left_half",Apply(h,Action::Left,true)&&ReadBounds(h,after)&&Near(after.frame,Half(after.work,false),2));
        states.erase(h);Bounds externalCorner;
        MoveFrame(h,Quarter(after.work,false,true),externalCorner);states.erase(h);
        check("external_bottom_left_repeat_down_is_stable",Apply(h,Action::Down,true)&&!IsIconic(h)&&ReadBounds(h,after)&&Near(after.frame,Quarter(after.work,false,true),2));
        SetWindowLongPtr(h,GWLP_USERDATA,1);testMinimum={Width(before.work)*6/10,Height(before.work)*8/10};
        check("oversized_corner_minimum_keeps_bottom_and_right_edges",Apply(h,Action::Right,true)&&Apply(h,Action::Down,true)&&ReadBounds(h,after)&&Width(after.outer)>=testMinimum.cx&&Height(after.outer)>=testMinimum.cy&&abs(after.frame.bottom-after.work.bottom)<=2&&abs(after.frame.right-after.work.right)<=2);
        SetWindowLongPtr(h,GWLP_USERDATA,0);
        DestroyWindow(h);states.clear();
        testNoFrame=false;
    }
    check("foreground_window_untouched",GetForegroundWindow()==originalForeground||!IsWindow(originalForeground));
    if(registeredClass)UnregisterClass(kTestClass,instance);
    bool success=std::all_of(checks.begin(),checks.end(),[](const auto& c){return c.second;});
    std::ostringstream json;
    json<<"{\n  \"success\": "<<(success?"true":"false")<<",\n  \"monitorCount\": "<<monitorCount
        <<",\n  \"physicalGesturesTested\": false,\n  \"workArea\": "<<RectJson(before.work)<<",\n  \"checks\": [\n";
    for(size_t i=0;i<checks.size();i++)json<<"    {\"name\": \""<<checks[i].first<<"\", \"passed\": "<<(checks[i].second?"true":"false")<<"}"<<(i+1<checks.size()?",":"")<<"\n";
    json<<"  ]\n}\n";
    return WriteUtf8(path,json.str())?(success?0:1):2;
}
}

int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,PWSTR,int) {
    auto setDpi=Procedure<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>("SetProcessDpiAwarenessContext");
    if(setDpi)setDpi(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);else SetProcessDPIAware();
    isWindowArranged=Procedure<IsWindowArrangedFn>("IsWindowArranged");
    int argc{};LPWSTR* argv=CommandLineToArgvW(GetCommandLine(),&argc);
    std::vector<std::wstring> args;
    if(argv){for(int i=1;i<argc;i++)args.emplace_back(argv[i]);LocalFree(argv);}
    if(!args.empty()) {
        if(args[0]==L"--config-self-test"&&args.size()==2)return patch::RunConfigSelfTests(args[1]);
        if(args[0]==L"--probe-gestures"&&args.size()==2)return patch::RunGestureProbe(args[1]);
        if(args[0]==L"--stop") {
            HWND h=FindWindow(kClass,nullptr);if(!h)return 0;
            DWORD pid{};GetWindowThreadProcessId(h,&pid);
            HANDLE process=OpenProcess(SYNCHRONIZE,FALSE,pid);
            // The plain close is for a receiver from version 0.1.0, which knows no stop request.
            const bool requested=PostMessage(h,patch::SnapStopMessage(),0,0)!=FALSE,closed=PostMessage(h,WM_CLOSE,0,0)!=FALSE;
            if(!requested&&!closed){if(process)CloseHandle(process);return 1;}
            if(!process)return 1;
            bool stopped=WaitForSingleObject(process,3000)==WAIT_OBJECT_0;CloseHandle(process);return stopped?0:1;
        }
        if(args[0]==L"--check-hotkeys") {bool ok=RegisterKeys(nullptr,true);UnregisterKeys(nullptr);Output(ok?"{\"available\":true}\n":"{\"available\":false}\n");return ok?0:1;}
        if(args[0]==L"--self-test"&&args.size()==2)return SelfTest(instance,args[1]);
        if(args[0]==L"--probe"&&args.size()==2) {
            wchar_t* end{};auto value=wcstoull(args[1].c_str(),&end,0);Bounds b;HWND h=reinterpret_cast<HWND>(static_cast<uintptr_t>(value));
            if(!end||*end||!value||!ReadBounds(h,b))return 2;
            Output("{\"hwnd\":"+std::to_string(value)+",\"eligible\":"+(Eligible(h)?"true":"false")+",\"maximized\":"+(IsZoomed(h)?"true":"false")+",\"outer\":"+RectJson(b.outer)+",\"visibleFrame\":"+RectJson(b.frame)+",\"workArea\":"+RectJson(b.work)+"}\n");return 0;
        }
        if(args[0]==L"--apply"&&args.size()==3) {
            Action action;wchar_t* end{};auto value=wcstoull(args[2].c_str(),&end,0);
            if(!ParseAction(args[1],action)||!end||*end||!value)return 2;
            FastTimer fast;const ULONGLONG started=GetTickCount64();
            bool ok=Apply(reinterpret_cast<HWND>(static_cast<uintptr_t>(value)),action);
            if(!ok)NoteFailedSnap(reinterpret_cast<HWND>(static_cast<uintptr_t>(value)),static_cast<int>(action),started);
            ClearTargetMarkers();Output(ok?"{\"success\":true}\n":"{\"success\":false}\n");return ok?0:1;
        }
        return 2;
    }
    HANDLE mutex=CreateMutex(nullptr,FALSE,L"Local\\Win10NativePatch.NativeSnap.v2");
    if(!mutex)return 2;
    if(GetLastError()==ERROR_ALREADY_EXISTS){CloseHandle(mutex);return 0;}
    WNDCLASS wc{};wc.hInstance=instance;wc.lpfnWndProc=WindowProc;wc.lpszClassName=kClass;
    wc.hIcon=LoadIcon(instance,MAKEINTRESOURCE(101));
    if(!RegisterClass(&wc)){CloseHandle(mutex);return 2;}
    CreateOverlays(instance);
    mainWindow=CreateWindowEx(WS_EX_TOOLWINDOW,kClass,L"Native Snap",WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
    if(!mainWindow){CloseHandle(mutex);return 2;}
    SetTimer(mainWindow,kHoverTimer,50,nullptr);
    if(!RegisterKeys(mainWindow)){DestroyWindow(mainWindow);CloseHandle(mutex);return 1;}
    if(activeBindings.empty()){RemoveIdleStartup();DestroyWindow(mainWindow);CloseHandle(mutex);return 0;}
    resizeEvents=SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART,EVENT_SYSTEM_MOVESIZEEND,nullptr,ResizeEvent,0,0,WINEVENT_OUTOFCONTEXT);
    settingsEvent=CreateEventW(nullptr,FALSE,FALSE,L"Local\\Win10NativePatch.SettingsChanged.v2");
    MSG message{};bool running=true;
    while(running){DWORD wait=MsgWaitForMultipleObjects(settingsEvent?1:0,settingsEvent?&settingsEvent:nullptr,FALSE,INFINITE,QS_ALLINPUT);
        if(settingsEvent&&wait==WAIT_OBJECT_0){SendMessageW(mainWindow,patch::SettingsChangedMessage(),0,0);continue;}
        while(PeekMessageW(&message,nullptr,0,0,PM_REMOVE)){if(message.message==WM_QUIT){running=false;break;}TranslateMessage(&message);DispatchMessageW(&message);}}
    if(resizeEvents)UnhookWinEvent(resizeEvents);
    ClearTargetMarkers();
    if(settingsEvent)CloseHandle(settingsEvent);CloseHandle(mutex);return 0;
}
