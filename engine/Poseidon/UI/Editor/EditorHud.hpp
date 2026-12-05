#pragma once
// Pixel-space drawing primitives of the editor's windows (unit window, waypoint / trigger / group /
// marker / intel windows): the palette, three faces, text with a shadow, panels, outlines, polygons
// and key caps. Coordinates in pixels of the current 2D space; one concept pixel is F().u.
//
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): the drawing half of its soldier HUD
// (UI/InGame/SoldierHudInternal.hpp, UI/InGame/SoldierHud.cpp, namespace SoldierHud). The HUD itself
// is not part of this port. See THIRD_PARTY_NOTICES.md.

#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Graphics/Rendering/ColorsFloat.hpp>

namespace Poseidon
{
class Font;
}

namespace Poseidon::EditorHud
{
PackedColor Col(int r, int g, int b, float a = 1.0f);
inline PackedColor CPanel(float a = 0.6f)
{
    return Col(10, 12, 9, a);
}
inline PackedColor CBorder(float a = 0.28f)
{
    return Col(216, 201, 160, a);
}
inline PackedColor CSand(float a = 1.0f)
{
    return Col(216, 201, 160, a);
}
inline PackedColor CInk(float a = 1.0f)
{
    return Col(242, 236, 220, a);
}
inline PackedColor COrange(float a = 1.0f)
{
    return Col(232, 137, 47, a);
}
inline PackedColor CRed(float a = 1.0f)
{
    return Col(224, 83, 61, a);
}
inline PackedColor CGreen(float a = 1.0f)
{
    return Col(127, 191, 106, a);
}
inline PackedColor CBlue(float a = 1.0f)
{
    return Col(111, 179, 224, a);
}
inline PackedColor CYellow(float a = 1.0f)
{
    return Col(224, 193, 61, a);
}
inline PackedColor CAmber(float a = 1.0f)
{
    return Col(224, 161, 61, a);
}
inline PackedColor CDark(float a = 1.0f)
{
    return Col(11, 13, 10, a);
}
PackedColor DamageColor(float d, float a = 1.0f);
PackedColor Fade(PackedColor c, float k);

struct Frame
{
    float W = 0, H = 0; //!< window in px
    float u = 1;        //!< one concept pixel (H / 900)
};
const Frame& F();
void BeginFrame(); //!< measures (call inside a FullScreenUi)

enum FontKind
{
    FCond, //!< numbers, names (title face)
    FBody, //!< running text
    FMono  //!< small labels
};
Font* GetFont(FontKind k);
void Text(FontKind k, float size, float x, float y, PackedColor c, const char* t, int align = -1, bool shadow = true);
float TextW(FontKind k, float size, const char* t);
//! the capitals centred on yc
void TextMid(FontKind k, float size, float x, float yc, PackedColor c, const char* t, int align = -1,
             bool shadow = true);
float CapHeight(FontKind k, float size);
RString Fit(FontKind k, float size, const char* t, float maxW);
void Rect(float x, float y, float w, float h, PackedColor c);
void Panel(float x, float y, float w, float h, float fillA = 0.6f, float borderA = 0.28f);
void Outline(float x, float y, float w, float h, PackedColor c, float t = 1.0f);
//! a filled convex polygon, xy pairs
void Poly(const float* xy, int n, PackedColor c);
float KeyCap(float x, float y, float h, const char* key, bool filled);

//! a string of the editor (EditorStrings): the stringtable when it has the key, else English
RString L(const char* id);
} // namespace Poseidon::EditorHud
