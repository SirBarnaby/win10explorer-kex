#pragma once
#include <windows.h>
#include "HeaderLayout.h"
namespace header {
inline constexpr wchar_t RowProperty[]=L"Win10NativePatch.HeaderRowPixels.v1";
bool Attach(HWND frame);
// transient: called from inside a size/position change; keeps the current
// caption/row mode and defers any mode switch to the queued settled pass.
// The caption/row mode follows the window's width only. While the width stays
// the same, a caption that narrows (a contextual ribbon group such as
// "Application Tools" appearing) keeps the caption as long as holdWidth still
// fits, and a row stays a row; Explorer's contents then never jump on a
// selection change. holdWidth 0 means minimumWidth.
bool Allocate(HWND frame,HWND ownedSurface,int minimumWidth,Allocation& allocation,bool transient=false,int holdWidth=0);
// Invalidates input/paint/accessibility immediately, before the coalesced reflow.
void Invalidate(HWND frame);
bool IsCurrent(HWND frame,const Allocation& allocation);
void Detach(HWND frame,bool restore=true);
UINT ChangedMessage();
}
