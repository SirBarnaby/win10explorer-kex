#pragma once
#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

namespace snap {
inline constexpr std::uint32_t DefaultShare=5000;
RECT Tile(const RECT& work,bool right,int row,std::uint32_t leftShare=DefaultShare);
std::optional<std::uint32_t> SharedSplit(const RECT& left,const RECT& right,const RECT& work);
// Where a visible frame sits on a work area: side -1/1 for the left/right
// column (0 when it touches neither edge alone), row -1/1 for a top/bottom
// cell and 0 for the full height. Sizes need not be halves or quarters, so a
// snapped window keeps its cell after its inner edge was dragged.
struct Cell {int side{},row{};};
Cell Classify(const RECT& frame,const RECT& work,int tolerance=3);
// The live snap grid of one work area, read from the windows already snapped
// there. A boundary stays empty until a snapped window defines it.
struct Grid {
    std::optional<LONG> column;   // Shared edge of the left and right columns.
    std::optional<LONG> row[2];   // Top/bottom edge in the left [0] and right [1] column.
    // Adds one snapped frame. Earlier observations win, so callers go from
    // the top of the z-order down.
    void Observe(const RECT& frame,const RECT& work);
};
// A tile that fills the space the grid leaves; missing boundaries fall back
// to the saved share and the middle of the work area.
RECT Tile(const RECT& work,bool right,int row,const Grid& grid,std::uint32_t leftShare=DefaultShare);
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
