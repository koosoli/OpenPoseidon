#pragma once
// The mission editor screen's 2D toolkit: a full-window UI space, the palette, filled rectangles,
// text in the body face and anti-aliased lines, discs and rings drawn as fans of thin quads.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later, as this project): Game/Vbs1/UiTheme.{hpp,cpp}
// and Game/Vbs1/UiShapes.{hpp,cpp}. The fork's interface sounds (its own data) are left out.
// See THIRD_PARTY_NOTICES.md.

#include <Poseidon/Graphics/Rendering/ColorsFloat.hpp>

namespace Poseidon
{
class Font;
}

namespace Poseidon::EditorTheme
{
//! The engine keeps the 2D UI inside an undistorted 4:3 box so dialogs never stretch. The editor
//! screen wants the whole window: hold a FullScreenUi while it draws and every Width2D / Draw2D /
//! DrawText call maps 0..1 onto the full window.
class FullScreenUi
{
  public:
    FullScreenUi();
    ~FullScreenUi();
    FullScreenUi(const FullScreenUi&) = delete;
    FullScreenUi& operator=(const FullScreenUi&) = delete;

  private:
    float m_saved[4];
    bool m_active = false;
};
//! The dialogs' own UI space back for the length of the scope, inside a FullScreenUi. Hold one while
//! a click creates a stock dialog, so whatever it lays out in its constructor sees its own space.
class DialogUi
{
  public:
    DialogUi();
    ~DialogUi();
    DialogUi(const DialogUi&) = delete;
    DialogUi& operator=(const DialogUi&) = delete;

  private:
    float m_saved[4];
    int m_depth = 0;
    bool m_active = false;
};
float CursorX(); //!< 0..1 across the current 2D space
float CursorY();
//! a full-window fraction in the (possibly 4:3-boxed) UI space of the dialogs
float FullToUiX(float x);
float FullToUiY(float y);
float FullToUiW(float w);
float FullToUiH(float h);

// coordinates 0..1 of the current 2D space; text sizes in screen heights
void Fill(float x, float y, float w, float h, PackedColor c);
void Text(Font* f, float size, float x, float y, PackedColor c, const char* t);
float TextW(Font* f, float size, const char* t);
Font* TitleFont();
Font* BodyFont();
void PlayClick();

// anti-aliased shapes, in PIXELS of the current 2D space
void AaRing(float cx, float cy, float r, float width, PackedColor c, bool dashed = false);
void AaDisc(float cx, float cy, float r, PackedColor c);
void AaLine(float x0, float y0, float x1, float y1, float width, PackedColor c);
//! a filled convex polygon (pixels), any winding
void FillConvex(const float* x, const float* y, int n, PackedColor c);
void DashedLine(float x0, float y0, float x1, float y1, float w, float dash, float gap, PackedColor c);

// palette
inline PackedColor Rgba(int r, int g, int b, float a)
{
    a = a < 0 ? 0 : (a > 1 ? 1 : a);
    return PackedColor(r, g, b, (int)(a * 255 + 0.5f));
}
inline PackedColor Ink(float a = 1)
{
    return Rgba(238, 236, 228, a);
}
inline PackedColor Sand(float a = 1)
{
    return Rgba(196, 176, 126, a);
}
inline PackedColor Orange(float a = 1)
{
    return Rgba(240, 140, 30, a);
}
inline PackedColor Panel(float a = 1)
{
    return Rgba(8, 10, 8, a);
}
} // namespace Poseidon::EditorTheme
