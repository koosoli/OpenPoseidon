#pragma once

#include <string>

struct SDL_Window;

namespace Poseidon::Dev
{
// Whether the desktop (OS) pointer should be on screen. The game itself never uses it while it
// holds the mouse: menus, the map and gameplay all draw the engine's own cursor sprite from
// relative motion. Only the open dev panel, or something that released the grab (a Conquest
// screen, --no-mouse-grab), wants the OS arrow.
inline bool DesktopCursorWanted(bool devPanelVisible, bool mouseGrabbed)
{
    return devPanelVisible || !mouseGrabbed;
}

// One line describing the desktop cursor as SDL and (on Windows) the OS see it, for the log:
// SDL's visible flag, relative mode, mouse / keyboard focus, GetCursorInfo's CURSOR_SHOWING and
// the Win32 ShowCursor display count. Read-only (the ShowCursor count is probed and put back).
std::string DescribeDesktopCursor(SDL_Window* window);
} // namespace Poseidon::Dev
