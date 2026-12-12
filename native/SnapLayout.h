#pragma once
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include <cstddef>
#include <cwchar>

namespace snap {
inline constexpr std::uint32_t DefaultShare=5000;
RECT Tile(const RECT& work,bool right,int row,std::uint32_t leftShare=DefaultShare);
std::optional<std::uint32_t> SharedSplit(const RECT& left,const RECT& right,const RECT& work);
// The layout around a window, read from the other windows on its work area.
// A tile is a window that sits in the layout, whether Windows arranged it or
// it was opened or moved there: an app that starts on the left half counts
// as much as one Windows snapped there. `tolerance` absorbs the few pixels an
// app's own placement can be off (see Tolerance).
int Tolerance(unsigned dpi);
// The tile shape alone: inside the work area, flush with a side and with the
// top or bottom (a half or a cell) or at least three quarters as tall, neither
// tiny nor the whole work area.
bool Docked(const RECT& frame,const RECT& work,int tolerance);
// Which candidates are tiles, topmost first: arranged ones, docked ones, and
// ones that fit between them (the middle of three columns or rows).
std::vector<std::size_t> Tiles(const std::vector<RECT>& frames,const std::vector<bool>& arranged,const RECT& work,int tolerance);
// Where a window sits among the tiles. side: -1/1 flush with the left/right
// edge, 0 neither (a middle column). row: -1 top, 0 full height, 1 bottom,
// 2 neither (a middle row). cell: false for a floating window.
struct Fit {int side{},row{};bool cell{};};
Fit Locate(const RECT& frame,const RECT& work,const std::vector<RECT>& tiles,int tolerance);
// The column boundary for a full-height snap to the left or right: the slot
// of the tile already on that side when a neighbour meets it, otherwise the
// end of the tiles that run edge to edge from the other side (filling the
// free space next to them), otherwise that lone slot. Empty when no tile
// decides it.
std::optional<LONG> Column(const RECT& work,bool right,const std::vector<RECT>& tiles,int tolerance);
// The frame for a snap. side -1/1 snaps to that side (its column from
// Column, else the saved share), or keeps `column` when it is given (a window
// already in that side's column); side 0 keeps `column`'s left and right (a
// middle column). row -1/1 takes the top/bottom slot of that column by the
// same rule, falling back to the middle.
RECT Place(const RECT& work,int side,int row,const std::vector<RECT>& tiles,int tolerance,
           std::uint32_t leftShare=DefaultShare,const RECT* column=nullptr);
// Divider drags. While the user drags an edge of a tile, the tiles that share
// one of its inner edges follow it when the button is released. A column line (the
// vertical bar) moves every frame on it, in both columns; a row line (the
// bar between a top and a bottom window) moves the frames of that column only.
// For each edge of the neighbour (left, top, right, bottom) the link names
// the dragged frame's edge it follows, or nullptr.
struct Link {
    LONG RECT::* edge[4]{};
    bool Any() const {return edge[0]||edge[1]||edge[2]||edge[3];}
};
Link Linked(const RECT& dragged,const RECT& other,const RECT& work,int tolerance=3);
// The neighbour's frame for the dragged frame's current position. Linked edges
// stop where the neighbour would get smaller than `minimum` (visible frame).
RECT Follow(const RECT& other,const Link& link,const RECT& dragged,SIZE minimum);
// The dragged frame held where the neighbour reaches minimum, as Windows' own
// divider stops: a linked edge goes no further than Follow lets the neighbour
// shrink, nor back past where it started (start).
RECT Limit(const RECT& start,const RECT& dragged,const RECT& other,const Link& link,SIZE minimum);
// What a frame change during Windows' move/size loop is: nothing yet, an
// edge drag (on each axis one edge stays within `tolerance` of where it
// started) or a move (both edges of an axis shifted). Some windows nudge an
// opposite edge by a pixel while they lay out a resize; that is still an
// edge drag.
enum class Motion {Still,Edge,Move};
Motion Classify(const RECT& start,const RECT& now,int tolerance=2);
// Windows' own divider, as Windows 10 draws it between two snapped halves
// (lab pictures, 10 Dec 2026): a bar `thickness` wide centred on the dragged
// edge, [0] on the column line, [1] on the row line; and the gap the dragged
// window leaves before the neighbour follows, which Windows darkens. Only the
// edges in `edges` (Edge bits of the dragged frame) get a bar. An empty RECT
// is nothing shown.
enum Edge : unsigned {LeftEdge=1,TopEdge=2,RightEdge=4,BottomEdge=8};
unsigned EdgeBit(LONG RECT::* edge);
struct Bars {RECT line[2]{},gap[2]{};};
void AddBars(Bars& bars,const RECT& dragged,const RECT& other,const Link& link,LONG thickness,unsigned edges);
// The edges of `frame` within `reach` of `point`: the edges a press there
// grabs.
unsigned EdgesAt(const RECT& frame,POINT point,LONG reach);
// The invisible resize border around a window's visible frame, per side, from
// a reading that may have been taken while the window moved: DWM's frame then
// trails the window rectangle, and the moving side reads too wide or too
// narrow by a step. Left, right and bottom are the same width, so the width
// two of them agree on is the border; the top has none unless the window is
// maximized. `limit` is the widest real border at the window's DPI.
RECT BorderMargin(const RECT& read,LONG limit,bool maximized=false);
// The frame the dragged window had at the press, when it was read late and
// its edge had already left the line it shares with a tile: the edge goes
// back to a tile's line that the pointer was on (`path`, its last positions),
// or that it was on when the window last rested (`rest`, when known) with its
// other edges where they are now. At most one edge changes.
RECT Rejoin(const RECT& frame,const std::vector<RECT>& tiles,const std::vector<POINT>& path,LONG reach,int tolerance,const RECT* rest=nullptr);
// Whether `now` is a resize by `edges` in which the opposite edge jumped too:
// the other axis is where it was, and the size changed (a move keeps it).
bool Sheared(const RECT& start,const RECT& now,unsigned edges,int tolerance=2);
// `start` with only the grabbed `edges` taken from `now`.
RECT Project(const RECT& start,const RECT& now,unsigned edges);
// Where the button went down, from the pointer's last positions (newest
// first, the first being the one at the report, `when`). Windows reports a
// caption drag only once the pointer has left the drag rectangle around the
// press (`slack` px each way), so the press is the place it rested longest
// among those whose later positions all stayed within that rectangle.
struct Step {POINT at;DWORD time;};
POINT PressPoint(const std::vector<Step>& trail,DWORD when,SIZE slack);
// Whether `point` lies on the caption just under a shared row line: within
// `reach` below the frame's top, where another frame's bottom meets it.
// Windows' own divider is a 16 px band that resizes anywhere on it; under a
// row line half of that band is the lower window's caption.
bool GrabsRowLine(const RECT& frame,POINT point,const std::vector<RECT>& others,LONG reach,int tolerance);
// Does a tile's opposite edge meet this edge of the frame? edge: 0 left,
// 1 top, 2 right, 3 bottom.
bool Meets(const RECT& frame,int edge,const std::vector<RECT>& tiles,int tolerance);
// The window class of the black bar NativeSnap shows on a dragged edge.
inline constexpr wchar_t DividerClass[]=L"Win10NativePatch.NativeSnap.Divider.v1";
// The translucent overlays: hover strip, darkened gap and release dim.
inline constexpr wchar_t DimClass[]=L"Win10NativePatch.NativeSnap.Dim.v1";
// Windows 10 Snap Assist: the window picker that opens beside a side snap.
inline bool SnapAssistClass(const wchar_t* name){
    return name&&(!wcscmp(name,L"MultitaskingViewFrame")||!wcscmp(name,L"ForegroundStaging"));
}
std::wstring DisplayIdentity(HMONITOR monitor);
class Preferences {
public:
    explicit Preferences(std::wstring key=L"Software\\Win10NativePatch\\SnapLayout\\v1"):key_(std::move(key)){}
    std::uint32_t Load(const std::wstring& display) const;
    bool Save(const std::wstring& display,std::uint32_t leftShare) const;
private:
    std::wstring key_;
};
}
