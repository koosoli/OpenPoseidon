// Pixel-space drawing primitives of the editor's windows - see EditorHud.hpp.
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): UI/InGame/SoldierHud.cpp (drawing part).
#include <Poseidon/UI/Editor/EditorHud.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Draw/Font.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/UI/Editor/EditorStrings.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/World/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace Poseidon::EditorHud
{
namespace
{
Frame s_frame;
Ref<Font> s_font[3];
// the faces' glyphs sit small in their line; the mono most of all
const float kFontScale[3] = {1.08f, 1.10f, 1.28f};
MipInfo WhiteMip()
{
    Texture* white = GLOB_SCENE->Preloaded(TextureWhite);
    return GLOB_ENGINE->TextBank()->UseMipmap(white, 0, 0);
}
} // namespace

PackedColor Col(int r, int g, int b, float a)
{
    return EditorTheme::Rgba(r, g, b, a);
}

PackedColor Fade(PackedColor c, float k)
{
    k = k < 0 ? 0 : (k > 1 ? 1 : k);
    return PackedColor(c.R8(), c.G8(), c.B8(), int(c.A8() * k + 0.5f));
}

PackedColor DamageColor(float d, float a)
{
    if (d < 0.1f)
        return CGreen(a);
    if (d < 0.4f)
        return CYellow(a);
    if (d < 0.7f)
        return CAmber(a);
    return CRed(a);
}

const Frame& F()
{
    return s_frame;
}

void BeginFrame()
{
    s_frame.W = (float)GEngine->Width2D();
    s_frame.H = (float)GEngine->Height2D();
    // one concept pixel; never so small that the mono labels break up
    s_frame.u = std::max(s_frame.H / 900.0f, 0.72f);
}

Font* GetFont(FontKind k)
{
    static const char* names[3] = {"cwrTitleB128", "cwrBodyB48", "cwrMono"};
    if (!s_font[k] && GEngine)
        s_font[k] = GEngine->LoadFont(GetFontID(names[k]));
    return s_font[k];
}

float CapHeight(FontKind k, float size)
{
    (void)k;
    return 0.7f * size;
}

void TextMid(FontKind k, float size, float x, float yc, PackedColor c, const char* t, int align, bool shadow)
{
    // the capitals centred on yc, the line on a whole pixel
    Text(k, size, x, floorf(yc - 0.5f * size + 0.5f), c, t, align, shadow);
}

float TextW(FontKind k, float size, const char* t)
{
    if (!t || !*t || s_frame.H <= 0)
        return 0;
    size *= kFontScale[k];
    return GEngine->GetTextWidth(size / s_frame.H, GetFont(k), t) * s_frame.W;
}

void Text(FontKind k, float size, float x, float y, PackedColor c, const char* t, int align, bool shadow)
{
    if (!t || !*t || c.A8() == 0 || s_frame.H <= 0)
        return;
    Font* f = GetFont(k);
    if (align >= 0)
    {
        const float w = TextW(k, size, t);
        x -= align == 0 ? 0.5f * w : w;
    }
    size *= kFontScale[k];
    const float W = s_frame.W, H = s_frame.H;
    if (shadow)
    {
        const float o = std::max(1.0f, floorf(s_frame.u * 0.8f + 0.5f)); // whole pixels
        GEngine->DrawText(Point2DFloat((x + o) / W, (y + o) / H), size / H, f, PackedColor(0, 0, 0, c.A8() * 3 / 5), t);
    }
    GEngine->DrawText(Point2DFloat(x / W, y / H), size / H, f, c, t);
}

RString Fit(FontKind k, float size, const char* t, float maxW)
{
    if (!t)
        return "";
    if (TextW(k, size, t) <= maxW)
        return t;
    char buf[256];
    int n = (int)std::min(strlen(t), sizeof(buf) - 4);
    while (n > 0)
    {
        // never cut inside a UTF-8 sequence
        while (n > 0 && ((unsigned char)t[n] & 0xC0) == 0x80)
            n--;
        memcpy(buf, t, n);
        strcpy(buf + n, "..");
        if (TextW(k, size, buf) <= maxW)
            return buf;
        n--;
    }
    return "";
}

void Rect(float x, float y, float w, float h, PackedColor c)
{
    if (w <= 0 || h <= 0 || c.A8() == 0)
        return;
    GEngine->Draw2D(WhiteMip(), c, Rect2DPixel(x, y, w, h));
}

void Outline(float x, float y, float w, float h, PackedColor c, float t)
{
    Rect(x, y, w, t, c);
    Rect(x, y + h - t, w, t, c);
    Rect(x, y + t, t, h - 2 * t, c);
    Rect(x + w - t, y + t, t, h - 2 * t, c);
}

void Panel(float x, float y, float w, float h, float fillA, float borderA)
{
    x = floorf(x + 0.5f);
    y = floorf(y + 0.5f);
    w = floorf(w + 0.5f);
    h = floorf(h + 0.5f);
    Rect(x, y, w, h, CPanel(fillA));
    if (borderA > 0)
        Outline(x, y, w, h, CBorder(borderA), 1.0f);
}

void Poly(const float* xy, int n, PackedColor c)
{
    if (n < 3 || c.A8() == 0)
        return;
    const MipInfo mip = WhiteMip();
    // a fan of triangles, each wound clockwise on the screen (the other winding is culled)
    for (int i = 1; i + 1 < n; i++)
    {
        Vertex2DPixel v[3];
        const int idx[3] = {0, i, i + 1};
        for (int k = 0; k < 3; k++)
        {
            v[k].x = xy[idx[k] * 2];
            v[k].y = xy[idx[k] * 2 + 1];
            v[k].u = v[k].v = 0.5f;
            v[k].color = c;
        }
        const float cross = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
        if (cross < 0)
            std::swap(v[1], v[2]);
        GEngine->DrawPoly(mip, v, 3);
    }
}

float KeyCap(float x, float y, float h, const char* key, bool filled)
{
    const float u = s_frame.u;
    const float ts = h * 0.62f;
    const float tw = TextW(FBody, ts, key);
    const float w = std::max(h, tw + 12 * u);
    if (filled)
        Rect(x, y, w, h, CSand());
    else
        Outline(x, y, w, h, CSand(0.9f), 1.0f);
    TextMid(FBody, ts, x + 0.5f * w, y + 0.5f * h, filled ? CDark() : CSand(), key, 0, false);
    return w;
}

RString L(const char* id)
{
    return RString(EditorStrings::Get(id).c_str());
}
} // namespace Poseidon::EditorHud
