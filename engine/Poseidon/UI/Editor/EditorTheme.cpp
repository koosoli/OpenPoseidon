// The mission editor screen's 2D toolkit - see EditorTheme.hpp.
// Ported from the VBS1 Remastered fork (GPL-3.0-or-later): Game/Vbs1/UiTheme.cpp, Game/Vbs1/UiShapes.cpp.
#include <Poseidon/UI/Editor/EditorTheme.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Draw/Font.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <utility>

namespace Poseidon::EditorTheme
{
namespace
{
// the dialogs' UI rect (fractions of the window) while a FullScreenUi is held
int s_fullDepth = 0;
float s_uiL = 0, s_uiT = 0, s_uiR = 1, s_uiB = 1;

void UiRect(float& l, float& t, float& r, float& b)
{
    if (s_fullDepth > 0)
    {
        l = s_uiL, t = s_uiT, r = s_uiR, b = s_uiB;
        return;
    }
    AspectSettings as;
    GEngine->GetAspectSettings(as);
    l = as.uiTopLeftX, t = as.uiTopLeftY, r = as.uiBottomRightX, b = as.uiBottomRightY;
}

PackedColor WithAlpha(PackedColor c, float k)
{
    k = k < 0 ? 0 : (k > 1 ? 1 : k);
    return PackedColor(c.R8(), c.G8(), c.B8(), int(c.A8() * k + 0.5f));
}

MipInfo WhiteMip()
{
    Texture* white = GLOB_SCENE->Preloaded(TextureWhite);
    return GLOB_ENGINE->TextBank()->UseMipmap(white, 0, 0);
}

// quads between two radii around a centre, one segment per ~6 px of the circumference
struct Fan
{
    MipInfo mip;
    float cx, cy;
    int n;
    float c[2048], s[2048];
    Fan(float cx_, float cy_, float r) : cx(cx_), cy(cy_)
    {
        mip = WhiteMip();
        n = std::clamp(int(2.0f * H_PI * r / 6.0f), 48, 2047);
        for (int i = 0; i <= n; i++)
        {
            const float a = 2.0f * H_PI * i / n;
            c[i] = cosf(a);
            s[i] = sinf(a);
        }
    }
    void Band(float r0, float r1, PackedColor c0, PackedColor c1, bool dashed = false) const
    {
        if (r1 <= r0 || (c0.A8() == 0 && c1.A8() == 0))
            return;
        r0 = std::max(r0, 0.0f);
        for (int i = 0; i < n; i++)
        {
            if (dashed && ((i * 16 / n) & 1))
                continue;
            Vertex2DPixel v[4];
            const float x0 = c[i], y0 = s[i], x1 = c[i + 1], y1 = s[i + 1];
            // clockwise on the screen (y down): the other winding is culled
            v[0].x = cx + x0 * r0, v[0].y = cy + y0 * r0, v[0].color = c0;
            v[1].x = cx + x0 * r1, v[1].y = cy + y0 * r1, v[1].color = c1;
            v[2].x = cx + x1 * r1, v[2].y = cy + y1 * r1, v[2].color = c1;
            v[3].x = cx + x1 * r0, v[3].y = cy + y1 * r0, v[3].color = c0;
            for (Vertex2DPixel& p : v)
                p.u = p.v = 0.5f;
            GLOB_ENGINE->DrawPoly(mip, v, 4);
        }
    }
};

Ref<Font> s_titleFont, s_bodyFont;
} // namespace

FullScreenUi::FullScreenUi()
{
    if (!GEngine)
        return;
    AspectSettings as;
    GEngine->GetAspectSettings(as);
    m_saved[0] = as.uiTopLeftX;
    m_saved[1] = as.uiTopLeftY;
    m_saved[2] = as.uiBottomRightX;
    m_saved[3] = as.uiBottomRightY;
    if (s_fullDepth == 0)
    {
        s_uiL = as.uiTopLeftX;
        s_uiT = as.uiTopLeftY;
        s_uiR = as.uiBottomRightX;
        s_uiB = as.uiBottomRightY;
    }
    s_fullDepth++;
    as.uiTopLeftX = 0;
    as.uiTopLeftY = 0;
    as.uiBottomRightX = 1;
    as.uiBottomRightY = 1;
    GEngine->SetAspectSettings(as);
    m_active = true;
}

FullScreenUi::~FullScreenUi()
{
    if (!m_active || !GEngine)
        return;
    AspectSettings as;
    GEngine->GetAspectSettings(as);
    as.uiTopLeftX = m_saved[0];
    as.uiTopLeftY = m_saved[1];
    as.uiBottomRightX = m_saved[2];
    as.uiBottomRightY = m_saved[3];
    GEngine->SetAspectSettings(as);
    s_fullDepth--;
}

DialogUi::DialogUi()
{
    if (!GEngine || s_fullDepth == 0)
        return;
    AspectSettings as;
    GEngine->GetAspectSettings(as);
    m_saved[0] = as.uiTopLeftX;
    m_saved[1] = as.uiTopLeftY;
    m_saved[2] = as.uiBottomRightX;
    m_saved[3] = as.uiBottomRightY;
    m_depth = s_fullDepth;
    as.uiTopLeftX = s_uiL;
    as.uiTopLeftY = s_uiT;
    as.uiBottomRightX = s_uiR;
    as.uiBottomRightY = s_uiB;
    GEngine->SetAspectSettings(as);
    s_fullDepth = 0;
    m_active = true;
}

DialogUi::~DialogUi()
{
    if (!m_active || !GEngine)
        return;
    AspectSettings as;
    GEngine->GetAspectSettings(as);
    as.uiTopLeftX = m_saved[0];
    as.uiTopLeftY = m_saved[1];
    as.uiBottomRightX = m_saved[2];
    as.uiBottomRightY = m_saved[3];
    GEngine->SetAspectSettings(as);
    s_fullDepth = m_depth;
}

// the input layer reports the cursor in the dialogs' UI space (-1..1 across the 4:3 box)
float CursorX()
{
    const float u = 0.5f + InputSubsystem::Instance().GetCursorX() * 0.5f;
    return s_fullDepth > 0 ? s_uiL + u * (s_uiR - s_uiL) : u;
}
float CursorY()
{
    const float v = 0.5f + InputSubsystem::Instance().GetCursorY() * 0.5f;
    return s_fullDepth > 0 ? s_uiT + v * (s_uiB - s_uiT) : v;
}

float FullToUiX(float x)
{
    float l, t, r, b;
    UiRect(l, t, r, b);
    return (x - l) / (r - l);
}
float FullToUiY(float y)
{
    float l, t, r, b;
    UiRect(l, t, r, b);
    return (y - t) / (b - t);
}
float FullToUiW(float w)
{
    float l, t, r, b;
    UiRect(l, t, r, b);
    return w / (r - l);
}
float FullToUiH(float h)
{
    float l, t, r, b;
    UiRect(l, t, r, b);
    return h / (b - t);
}

void Fill(float x, float y, float w, float h, PackedColor c)
{
    if (c.A8() == 0 || w <= 0 || h <= 0 || !GLOB_ENGINE || !GLOB_SCENE)
        return;
    const float W = (float)GLOB_ENGINE->Width2D(), H = (float)GLOB_ENGINE->Height2D();
    GLOB_ENGINE->Draw2D(WhiteMip(), c, Rect2DPixel(x * W, y * H, w * W, h * H));
}
void Text(Font* f, float size, float x, float y, PackedColor c, const char* t)
{
    if (f && t && *t && c.A8() && GLOB_ENGINE)
        GLOB_ENGINE->DrawText(Point2DFloat(x, y), size, f, c, t);
}
float TextW(Font* f, float size, const char* t)
{
    return (f && t && GLOB_ENGINE) ? GLOB_ENGINE->GetTextWidth(size, f, t) : 0;
}
Font* TitleFont()
{
    if (!s_titleFont && GLOB_ENGINE)
        s_titleFont = GLOB_ENGINE->LoadFont(GetFontID("cwrTitleB128"));
    return s_titleFont;
}
Font* BodyFont()
{
    if (!s_bodyFont && GLOB_ENGINE)
        s_bodyFont = GLOB_ENGINE->LoadFont(GetFontID("cwrBodyB48"));
    return s_bodyFont;
}
void PlayClick()
{
    // the fork plays its own interface sound here (its data, not shipped)
}

void AaRing(float cx, float cy, float r, float width, PackedColor c, bool dashed)
{
    if (!GLOB_ENGINE || !GLOB_SCENE || r <= 0)
        return;
    Fan f(cx, cy, r);
    const float h = std::max(width, 1.0f) * 0.5f;
    const PackedColor z = WithAlpha(c, 0);
    // a one-pixel ramp each side of the line's core
    f.Band(r - h - 0.75f, r - h + 0.25f, z, c, dashed);
    if (h > 0.25f)
        f.Band(r - h + 0.25f, r + h - 0.25f, c, c, dashed);
    f.Band(r + h - 0.25f, r + h + 0.75f, c, z, dashed);
}

void AaDisc(float cx, float cy, float r, PackedColor c)
{
    if (!GLOB_ENGINE || !GLOB_SCENE || r <= 0)
        return;
    Fan f(cx, cy, r);
    f.Band(0.0f, r - 0.5f, c, c);
    f.Band(r - 0.5f, r + 0.5f, c, WithAlpha(c, 0));
}

void AaLine(float x0, float y0, float x1, float y1, float width, PackedColor c)
{
    if (!GLOB_ENGINE || !GLOB_SCENE)
        return;
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f)
        return;
    const float nx = -dy / len, ny = dx / len, ax = dx / len, ay = dy / len;
    const float h = std::max(width, 1.0f) * 0.5f;
    const MipInfo mip = WhiteMip();
    const PackedColor z = WithAlpha(c, 0);
    // three strips across: feather, core, feather
    const float off[4] = {-h - 0.75f, -h + 0.25f, h - 0.25f, h + 0.75f};
    const PackedColor col[4] = {z, c, c, z};
    const float e0 = -0.5f, e1 = len + 0.5f;
    for (int k = 0; k < 3; k++)
    {
        if (off[k + 1] <= off[k])
            continue;
        Vertex2DPixel v[4];
        const float sa[4] = {e0, e1, e1, e0};
        const float sb[4] = {off[k], off[k], off[k + 1], off[k + 1]};
        const PackedColor sc[4] = {col[k], col[k], col[k + 1], col[k + 1]};
        for (int i = 0; i < 4; i++)
        {
            v[i].x = x0 + ax * sa[i] + nx * sb[i];
            v[i].y = y0 + ay * sa[i] + ny * sb[i];
            v[i].u = v[i].v = 0.5f;
            v[i].color = sc[i];
        }
        const float cross = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
        if (cross < 0)
            std::swap(v[1], v[3]);
        GLOB_ENGINE->DrawPoly(mip, v, 4);
    }
}

void FillConvex(const float* x, const float* y, int n, PackedColor c)
{
    if (!GLOB_ENGINE || !GLOB_SCENE || n < 3 || c.A8() == 0)
        return;
    const MipInfo mip = WhiteMip();
    for (int i = 1; i + 1 < n; i++)
    {
        Vertex2DPixel v[3];
        const int idx[3] = {0, i, i + 1};
        for (int k = 0; k < 3; k++)
        {
            v[k].x = x[idx[k]];
            v[k].y = y[idx[k]];
            v[k].u = v[k].v = 0.5f;
            v[k].color = c;
        }
        const float cross = (v[1].x - v[0].x) * (v[2].y - v[0].y) - (v[1].y - v[0].y) * (v[2].x - v[0].x);
        if (fabsf(cross) < 1e-6f)
            continue;
        if (cross < 0)
            std::swap(v[1], v[2]);
        GLOB_ENGINE->DrawPoly(mip, v, 3);
    }
}

void DashedLine(float x0, float y0, float x1, float y1, float w, float dash, float gap, PackedColor c)
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f)
        return;
    const float ux = dx / len, uy = dy / len;
    for (float s = 0; s < len; s += dash + gap)
    {
        const float e = std::min(s + dash, len);
        AaLine(x0 + ux * s, y0 + uy * s, x0 + ux * e, y0 + uy * e, w, c);
    }
}
} // namespace Poseidon::EditorTheme
