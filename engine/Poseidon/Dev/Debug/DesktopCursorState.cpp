#include <Poseidon/Dev/Debug/DesktopCursorState.hpp>

#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_video.h>

#include <cstdio>

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace Poseidon::Dev
{
std::string DescribeDesktopCursor(SDL_Window* window)
{
    char buf[256];
    const bool relative = window && SDL_GetWindowRelativeMouseMode(window);
    int len = std::snprintf(buf, sizeof(buf), "sdlVisible=%d relative=%d mouseFocus=%d keyFocus=%d",
                            SDL_CursorVisible() ? 1 : 0, relative ? 1 : 0,
                            window && SDL_GetMouseFocus() == window ? 1 : 0,
                            window && SDL_GetKeyboardFocus() == window ? 1 : 0);
#if defined(_WIN32)
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    const bool haveInfo = GetCursorInfo(&ci) != 0;
    // ShowCursor returns the display counter after its own change; probe and put it back.
    const int count = ShowCursor(TRUE) - 1;
    ShowCursor(FALSE);
    if (len > 0 && len < static_cast<int>(sizeof(buf)))
        std::snprintf(buf + len, sizeof(buf) - len, " win32Showing=%d win32Handle=%d showCount=%d",
                      haveInfo && (ci.flags & CURSOR_SHOWING) ? 1 : 0, haveInfo && ci.hCursor ? 1 : 0, count);
#endif
    return buf;
}
} // namespace Poseidon::Dev
