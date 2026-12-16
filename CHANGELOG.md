# Patch notes

## Unreleased

**Faster**

- A tab switches when you press it, not when you let go, as in web browsers.
- Switching back to a tab shows its folder the instant you click: a picture of the view as you left it covers the window, then fades into the live view once Explorer has listed the folder. The picture never takes your clicks or keys; it goes as soon as you act.
- Pointing at a tab lists its folder in the background, so the folder is often already in the file cache when you click.
- Moving and resizing a folder window is smoother. Moving it no longer redoes the tab layout at every step, each resize step lays the tabs out once instead of twice, and the switch between title bar and row waits until you let go of the edge instead of reflowing the Ribbon during the drag. The add-on's input and paint hooks now ignore the many messages they have no use for.

**Fixed**

- Touchpad snapping: a window's first snap holds. Windows can finish its own snap animation after the window was placed and push it back to Windows' own width, so a window snapped to the other side next did not meet it; the window is now put back where it landed, and a second snap meets it to the pixel.
- Touchpad snapping: windows you cannot see no longer decide where a snap goes. A window hidden behind a fullscreen app, a maximized window or other windows used to set the column (a left snap could stop at a third); now, with nothing visible on the other side, a snap takes the usual half. See-through overlays do not count as covering the screen.
- Touchpad snapping: with nothing else in view, a snap takes exactly half. It used to reuse the place of the last divider drag on that display, long after those windows were gone.
- Touchpad snapping: a snapped window no longer ends a few pixels off its place, and the next one with it, when its app turns its invisible window border off and on again. The window is put back as soon as the border changes.
- Touchpad snapping: dragging a divider also lines up the outer edges of the windows that follow, when they were a few pixels off the edge of the screen.
- Tabs are back in the title bar after the December 2026 Windows 10 update (KB5134642), which replaced `uxtheme.dll`. The add-on and setup now accept both the September and the December versions of that file.
- Selecting a file that brings a Ribbon group into the title bar (such as **Application Tools** for an .exe) no longer moves the tabs under the title bar and shifts the whole window down in a narrow window. Whether tabs sit in the title bar or under it now depends only on the window's width; when a group takes space, the tabs in the title bar narrow instead.
- Touchpad snapping: a snap fills the space beside a snapped window whose edge you dragged, even when it is the only window on the screen, instead of leaving a gap or overlapping it. Corners keep a dragged height too.
- Touchpad snapping: swiping up on a window that is not snapped maximizes it; swiping down on a maximized window puts it back.
- Touchpad snapping: the bar between a top and a bottom window now resizes both, as the bar between a left and a right window does. Dragging the bar between columns moves every snapped window on it, corners included, so the grid stays straight. Moving a snapped window by its title bar still unsnaps it alone.
- Touchpad snapping is quicker: while it waits for Windows to place a window, it checks every 1 to 2 ms instead of every 15 ms.
- Touchpad snapping: windows Windows did not snap count as part of the layout when they sit on a side of the screen. An app that opens on the left half (or a little less) no longer leaves an empty strip when you snap another window right; the new window goes right up against it, and Windows' window picker no longer opens for a half that is already filled.
- Touchpad snapping: three columns or three rows. Snapping right next to two columns fills the third, Up and Down split a window in the middle column in place, and when every slot is taken a snap takes the slot on that side.
- Touchpad snapping: Up or Down right after a side snap works the first time. Windows' window picker used to take the swipe; now the swipe closes it and moves the window that was just snapped.
- Touchpad snapping: the bar between a top and a bottom window (and between windows Windows did not snap) looks and moves like Windows' own: a faint dark strip when you rest the pointer on the edge, a black bar with a grip while you drag, the space left behind darkened, and on release the other window jumps to the new edge under a short grey flash.
- Touchpad snapping: dragging the line between two windows stops where the other window reaches its smallest size, as Windows' own divider does, so a long drag no longer leaves the windows overlapping (a folder window cannot get shorter than its Ribbon and address bar). The grip on the bar now matches Windows' exactly.
- Touchpad snapping: grabbing the line between a top and a bottom window resizes both, as anywhere on Windows' own divider. A drag up or down from a few pixels under the line used to catch the lower window's title bar, so Windows moved that window off its place (it came loose and got shorter) instead of resizing. A click there, and a drag to the side, still belong to the title bar.
- Touchpad snapping: two windows that share a line meet after every drag of it. The window's border was sometimes measured while the window was moving and came out wrong, which left the other window too short, too long or off its edge; it is now measured so that motion cannot change it. An edge that jumps away during a drag goes back to its place on release.
- Touchpad snapping: quick drags right after each other, and long drags to the edge of the screen and back, keep both windows on the line. A busy window is asked again until it has taken its place, and the line never goes past a window's real smallest size.
- Touchpad snapping: snapping left beside a window on the right third takes the two thirds up to that window. When another window still sat at the left (a small one in the corner was enough), the new window took that window's width and left the middle of the screen empty. The same holds for snapping right.
- Touchpad snapping: a snap waits for a busy window (up to a second) instead of giving up on it.
- Touchpad snapping: a swipe right after you let go of a divider uses the new divider place. It could still use the old one while the other window was catching up.

## 0.1.1 (15 November 2026)

[ExplorerMvpSetup.exe](https://github.com/SirBarnaby/win10explorer-kex/releases/download/v0.1.1/ExplorerMvpSetup.exe)

**Fixed**

- Tabs could stop appearing in new folder windows until the next sign-in. When setup or Options was run from a terminal, a script or a remote tool, Windows ended the hidden starter together with that program. In that case setup now has the Windows desktop start it, so it keeps running.
- If the starter is ended anyway, for example from Task Manager, it comes back within about a second. A second, idle copy watches it; it uses no CPU while it waits. After three quick failures in a row it stops trying until you sign in again or apply settings in Options or setup.
- The starter and the snap receiver no longer quit when another program sends them a plain close message. They stop only when setup, Options or sign-out asks them to.
- The starter checks folder windows again when Explorer restarts, or when Explorer starts after it.

**Changed**

- Touchpad snapping is an optional extra and is off on a new install. Turn it on with **Touchpad snap gestures** in Options, or tick it in setup. An update keeps the choice you already made, and all your other settings.
- While snapping is off, its receiver does not run and has no startup entry.

**Known issue**

- To go back to 0.1.0 while touchpad snapping is on, uninstall first. The older setup cannot stop the newer snap receiver.

## 0.1.0 (12 November 2026)

First public release: [ExplorerMvpSetup.exe](https://github.com/SirBarnaby/win10explorer-kex/releases/download/v0.1.0/ExplorerMvpSetup.exe). Compared with the earlier internal build:

**Faster**

- The tab you click is highlighted at once: a median of 5.5 ms, down from 220 ms.
- The folder view is back in place in a median of 179 ms after a switch, down from 1.2 s. Explorer's own folder loading is unchanged.
- Quick presses are no longer lost; the last one wins. Close, new tab and reopen during a switch are queued.
- Moving a window no longer repaints the tab strip.
- The tab session is saved once, 1.5 s after the last change, instead of on every change.

**New**

- Up to 500 tabs per window, up from 64. Tabs shrink to 76 px, then the strip scrolls with the wheel, the touchpad or its arrows, and keeps the selected tab in view.
- Tabs slide when they open, close or move. Dragging a tab along the strip moves it live and the others slide aside.
- **Animate tabs** in Options → Tabs turns the motion off. Windows' "Show animations in Windows" does too.
- Tab text in the title bar follows the window's own title colour: high contrast, DWMBlurGlass colours, dark and accent-coloured title bars.
- Setup is one file, 2.2 MB, and checks its own contents before installing.

**Lighter**

- The hidden starter wakes only when a top-level window opens or closes, not for every menu or tooltip. Idle, it uses no measurable CPU and about 3.5 MB of memory.

**Known limits**

- Dragging a tab out to its own window can occasionally drop it back on its own strip. Drag it out again.
- After a graphics driver reset the strip may stay empty until the pointer moves over it.
- Setup keeps earlier version folders, about 2 MB each, until you uninstall.
- The setup file is not code-signed, so SmartScreen warns the first time.
