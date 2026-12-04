#include "ViewCover.h"
#include <algorithm>
#include <string>

namespace cover {
namespace {
HINSTANCE Module(){
    HMODULE module{};
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&Module),&module);
    return module;
}
// The view's rectangle in its frame's client coordinates.
bool ViewRect(HWND frame,HWND view,RECT& out){
    if(!frame||!view||IsIconic(frame)||!IsWindowVisible(view)||!GetWindowRect(view,&out))return false;
    MapWindowPoints(nullptr,frame,reinterpret_cast<POINT*>(&out),2);
    return out.right>out.left&&out.bottom>out.top;
}
// Registered once per module load; the name carries the instance so an old
// and a new copy of the DLL in one Explorer never share a window procedure.
const wchar_t* WindowClass(WNDPROC proc){
    static const std::wstring name=[proc]{
        const HINSTANCE instance=Module();
        std::wstring n=L"Win10NativePatch.ViewCover.v1."+std::to_wstring(reinterpret_cast<ULONG_PTR>(instance));
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc=proc;wc.hInstance=instance;wc.lpszClassName=n.c_str();
        RegisterClassExW(&wc);
        return n;
    }();
    return name.c_str();
}
}
void ViewCover::Capture(std::uint64_t tab,HWND frame,HWND view){
    RECT r{};
    // While the cover shows, the pixels under it are not the tab's view.
    if(!tab||Showing()||!ViewRect(frame,view,r))return;
    const SIZE size{r.right-r.left,r.bottom-r.top};
    const UINT dpi=GetDpiForWindow(view);
    HDC source=GetDC(frame);
    if(!source)return;
    // A tab left again at the same size reuses its bitmap: no new allocation
    // on the click that switches tabs.
    const auto old=pictures_.find(tab);
    const bool reuse=old!=pictures_.end()&&old->second.size.cx==size.cx&&old->second.size.cy==size.cy&&old->second.dpi==dpi;
    HDC memory=CreateCompatibleDC(source);
    HBITMAP bitmap=!memory?nullptr:reuse?old->second.bitmap:CreateCompatibleBitmap(source,size.cx,size.cy);
    bool copied=false;
    if(bitmap){
        HGDIOBJ previous=SelectObject(memory,bitmap);
        // The frame's surface holds the composed view, children included.
        copied=BitBlt(memory,0,0,size.cx,size.cy,source,r.left,r.top,SRCCOPY)!=FALSE;
        SelectObject(memory,previous);
    }
    if(memory)DeleteDC(memory);
    ReleaseDC(frame,source);
    if(reuse){
        if(copied)old->second.used=GetTickCount64();else Forget(tab);
        return;
    }
    if(!copied){if(bitmap)DeleteObject(bitmap);return;}
    Forget(tab);
    pictures_[tab]={bitmap,size,dpi,GetTickCount64()};
    Evict();
}
bool ViewCover::Show(std::uint64_t tab,HWND frame,HWND view,bool animate){
    Hide();
    animate_=animate;
    RECT r{};
    const auto found=pictures_.find(tab);
    if(found==pictures_.end()||!ViewRect(frame,view,r)||found->second.size.cx!=r.right-r.left||
       found->second.size.cy!=r.bottom-r.top||found->second.dpi!=GetDpiForWindow(view))return false;
    const wchar_t* name=WindowClass(Proc);
    // A layered child is composed by DWM above its siblings, so Explorer's
    // own repaints underneath cannot draw over it; it also fades cheaply.
    // Without layering the cover still shows, and is removed without a fade.
    for(const DWORD layered:{static_cast<DWORD>(WS_EX_LAYERED),DWORD{}}){
        window_=CreateWindowExW(layered|WS_EX_TRANSPARENT|WS_EX_NOACTIVATE,name,L"",WS_CHILD|WS_CLIPSIBLINGS,
                                0,0,0,0,frame,nullptr,Module(),this);
        layered_=layered!=0;
        if(window_)break;
    }
    if(!window_)return false;
    found->second.used=GetTickCount64();
    shownTab_=tab;
    if(layered_)SetLayeredWindowAttributes(window_,0,255,LWA_ALPHA);
    SetWindowPos(window_,HWND_TOP,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_SHOWWINDOW);
    RedrawWindow(window_,nullptr,nullptr,RDW_INVALIDATE|RDW_UPDATENOW);
    SetTimer(window_,SafetyTimer,SafetyMs,nullptr);
    return true;
}
void ViewCover::Reveal(){
    if(!Showing()||fading_)return;
    if(!layered_||!animate_){Hide();return;}
    fading_=true;fadeStart_=GetTickCount64();
    SetTimer(window_,FadeTimer,15,nullptr);
}
void ViewCover::Step(){
    const ULONGLONG elapsed=GetTickCount64()-fadeStart_;
    if(elapsed>=FadeMs){Hide();return;}
    // Ease out: most of the change happens early, as Windows' own fades do.
    const double remaining=1.0-static_cast<double>(elapsed)/FadeMs;
    SetLayeredWindowAttributes(window_,0,static_cast<BYTE>(255*remaining*remaining),LWA_ALPHA);
}
void ViewCover::Hide(){
    // Destroyed, not hidden: no layered child stays on the frame between
    // switches, so resizing and moving the window carry nothing extra.
    // WM_NCDESTROY clears the state, also when the frame destroys the cover.
    if(window_)DestroyWindow(window_);
}
void ViewCover::Forget(std::uint64_t tab){
    if(tab==shownTab_)Hide();
    const auto found=pictures_.find(tab);
    if(found==pictures_.end())return;
    DeleteObject(found->second.bitmap);
    pictures_.erase(found);
}
void ViewCover::Clear(){
    Hide();
    for(auto& [tab,picture]:pictures_)DeleteObject(picture.bitmap);
    pictures_.clear();
}
void ViewCover::Evict(){
    while(pictures_.size()>MaxPictures){
        auto oldest=pictures_.end();
        for(auto i=pictures_.begin();i!=pictures_.end();++i)
            if(i->first!=shownTab_&&(oldest==pictures_.end()||i->second.used<oldest->second.used))oldest=i;
        if(oldest==pictures_.end())return;
        DeleteObject(oldest->second.bitmap);
        pictures_.erase(oldest);
    }
}
void ViewCover::Paint(){
    PAINTSTRUCT paint{};
    HDC target=BeginPaint(window_,&paint);
    const auto found=pictures_.find(shownTab_);
    if(target&&found!=pictures_.end()){
        HDC memory=CreateCompatibleDC(target);
        if(memory){
            HGDIOBJ previous=SelectObject(memory,found->second.bitmap);
            BitBlt(target,0,0,found->second.size.cx,found->second.size.cy,memory,0,0,SRCCOPY);
            SelectObject(memory,previous);DeleteDC(memory);
        }
    }
    EndPaint(window_,&paint);
}
LRESULT CALLBACK ViewCover::Proc(HWND h,UINT m,WPARAM w,LPARAM l){
    if(m==WM_NCCREATE)SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
    auto* self=reinterpret_cast<ViewCover*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    switch(m){
    case WM_NCHITTEST: return HTTRANSPARENT;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: if(self&&self->window_==h){self->Paint();return 0;}break;
    case WM_TIMER:
        if(self&&self->window_==h){
            if(w==FadeTimer)self->Step();
            else if(w==SafetyTimer){KillTimer(h,SafetyTimer);self->Reveal();}
            return 0;
        }
        break;
    case WM_NCDESTROY: if(self&&self->window_==h){self->window_=nullptr;self->shownTab_=0;self->fading_=false;}break;
    default: break;
    }
    return DefWindowProcW(h,m,w,l);
}
}
