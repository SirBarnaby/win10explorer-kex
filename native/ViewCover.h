#pragma once
#include <windows.h>
#include <cstdint>
#include <unordered_map>

namespace cover {
// A picture of each tab's folder view, taken when the user leaves the tab. When
// the tab is chosen again its picture covers the view at once, and fades out
// when the real view has listed its items (or after a short safety limit).
// Switching then looks immediate even for folders that take a while to load.
// The cover never takes input: pointer messages pass through to the view.
class ViewCover {
public:
    ViewCover()=default;
    ViewCover(const ViewCover&)=delete;
    ViewCover& operator=(const ViewCover&)=delete;
    ~ViewCover(){Clear();}
    // Copies what `view` shows now (frame is its top-level window).
    void Capture(std::uint64_t tab,HWND frame,HWND view);
    // Covers `view` with the tab's picture; false when none fits its size.
    // With !animate (tab motion or Windows animations off) it never fades.
    bool Show(std::uint64_t tab,HWND frame,HWND view,bool animate);
    void Reveal();   // The real view is ready: fade the cover out.
    void Hide();     // Remove the cover at once (input, resize, failure).
    void Forget(std::uint64_t tab);
    void Clear();    // Destroys the cover window and every picture.
    bool Showing() const {return shownTab_!=0;}
private:
    struct Picture {HBITMAP bitmap{};SIZE size{};UINT dpi{};ULONGLONG used{};};
    static constexpr size_t MaxPictures=4;
    static constexpr UINT_PTR FadeTimer=1,SafetyTimer=2;
    static constexpr UINT FadeMs=140,SafetyMs=2000;
    static LRESULT CALLBACK Proc(HWND,UINT,WPARAM,LPARAM);
    void Paint();
    void Step();
    void Evict();
    std::unordered_map<std::uint64_t,Picture> pictures_;
    HWND window_{};
    std::uint64_t shownTab_{};
    ULONGLONG fadeStart_{};
    bool fading_{},layered_{},animate_{true};
};
}
