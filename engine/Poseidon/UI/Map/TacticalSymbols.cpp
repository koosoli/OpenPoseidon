// Tactical map symbols - see TacticalSymbols.hpp. The classification and the symbol geometry are
// the VBS1 Remastered fork's (Game/Vbs1/TacticalSymbols.cpp, GPL-3.0-or-later); the primitives are ours.
#include <Poseidon/UI/Map/TacticalSymbols.hpp>
#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Scene/Scene.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

namespace Poseidon::TacticalSymbols
{
namespace
{
// -1 = follow the editor style (Extended: on, Classic: off, the stock icons); 0 / 1 = Ctrl+M
int s_enabled = -1;

PackedColor Mul(PackedColor c, float k)
{
    k = std::clamp(k, 0.0f, 1.0f);
    return PackedColor(c.R8(), c.G8(), c.B8(), int(c.A8() * k + 0.5f));
}
PackedColor WithAlpha(PackedColor c, int a)
{
    return PackedColor(c.R8(), c.G8(), c.B8(), std::clamp(a, 0, 255));
}
MipInfo WhiteMip()
{
    Texture* white = GLOB_SCENE->Preloaded(TextureWhite);
    return GLOB_ENGINE->TextBank()->UseMipmap(white, 0, 0);
}
bool CanDraw()
{
    return GLOB_ENGINE && GLOB_SCENE;
}
// a polygon, its winding made clockwise on the screen (the other one is culled)
void Poly(Vertex2DPixel* v, int n, const MipInfo& mip, const Rect2DPixel& clip)
{
    float area = 0;
    for (int i = 0; i < n; i++)
    {
        const int j = (i + 1) % n;
        area += v[i].x * v[j].y - v[j].x * v[i].y;
    }
    if (area < 0)
        std::reverse(v + 1, v + n);
    for (int i = 0; i < n; i++)
        v[i].u = v[i].v = 0.5f;
    GLOB_ENGINE->DrawPoly(mip, v, n, clip);
}
void Tri(float x0, float y0, float x1, float y1, float x2, float y2, PackedColor c, const MipInfo& mip,
         const Rect2DPixel& clip)
{
    Vertex2DPixel v[3];
    v[0].x = x0, v[0].y = y0;
    v[1].x = x1, v[1].y = y1;
    v[2].x = x2, v[2].y = y2;
    for (auto& p : v)
        p.color = c;
    Poly(v, 3, mip, clip);
}
// closed outline of a convex polygon: each edge a little past the corners
void Outline(const float* x, const float* y, int n, float w, PackedColor c, const Rect2DPixel& clip)
{
    for (int i = 0; i < n; i++)
    {
        const int j = (i + 1) % n;
        float dx = x[j] - x[i], dy = y[j] - y[i];
        const float len = sqrtf(dx * dx + dy * dy);
        if (len < 1e-3f)
            continue;
        dx *= 0.5f * w / len, dy *= 0.5f * w / len;
        Line(x[i] - dx, y[i] - dy, x[j] + dx, y[j] + dy, w, c, clip);
    }
}

std::string Lower(const char* s)
{
    std::string r = s ? s : "";
    for (char& ch : r)
        ch = (char)tolower((unsigned char)ch);
    return r;
}
bool Derives(const ParamClass* c, const char* base)
{
    for (int guard = 0; c && guard < 64; c = c->GetBase(), guard++)
        if (stricmp(c->GetName(), base) == 0)
            return true;
    return false;
}

Role ClassifyUncached(const char* name)
{
    const ParamEntry* cfg = Pars.FindEntry("CfgVehicles");
    const ParamEntry* e = cfg ? cfg->FindEntry(name) : nullptr;
    if (!e || !e->IsClass())
        return Role::Object;
    const ParamClass* c = e->GetClassInterface();
    const std::string n = Lower(name);
    auto has = [&](const char* s) { return n.find(s) != std::string::npos; };
    std::string weapons;
    if (const ParamEntry* w = e->FindEntry("weapons"); w && w->IsArray())
        for (int i = 0; i < w->GetSize(); i++)
            weapons += Lower(RStringB((*w)[i])) + " ";
    auto armed = [&](const char* s) { return weapons.find(s) != std::string::npos; };
    const int side = e->ReadValue("side", -1);

    if (Derives(c, "Man"))
    {
        if (Derives(c, "Animal") || has("cow") || has("goat") || has("sheep") || has("dog") || has("wolf") ||
            has("bird") || has("rabbit"))
            return Role::Animal;
        if (side == 3 || has("civil") || has("captive"))
            return Role::Civilian;
        if (has("medic"))
            return Role::Medic;
        if (has("miner") || has("engineer") || has("sapper"))
            return Role::Engineer;
        if (has("radio"))
            return Role::Signal;
        if (has("mortar"))
            return Role::Mortar;
        if (has("sniper") || armed("svd") || armed("m21"))
            return Role::Sniper;
        if (has("waa") || has("eaa") || has("gaa") || has("stinger") || has("strela") || armed("stinger") ||
            armed("strela"))
            return Role::AirDefence;
        if (has("law") || has("soldierwat") || has("soldiereat") || has("soldiergat") || armed("law") ||
            armed("carlgustav") || armed("rpg") || armed("at4"))
            return Role::AntiTank;
        if (has("officer"))
            return Role::HQ;
        if (has("recon") || has("saboteur") || has("spotter") || has("spop") || has("spec"))
            return Role::Recon;
        return Role::Infantry;
    }
    if (has("ambul") || has("medevac"))
        return Role::Medic;
    if (Derives(c, "Helicopter"))
        return Role::Helicopter;
    if (Derives(c, "Plane"))
        return Role::Plane;
    if (Derives(c, "Ship") || Derives(c, "Boat") || has("boat"))
        return Role::Boat;
    if (Derives(c, "StaticWeapon"))
    {
        if (has("mortar") || has("d30") || has("howitzer"))
            return Role::Mortar;
        if (has("tow") || has("spg") || has("metis"))
            return Role::AntiTank;
        if (has("zu23") || has("stinger") || has("igla") || has("strela") || has("aa"))
            return Role::AirDefence;
        return Role::StaticMG;
    }
    if (has("scud") || has("grad") || has("mlrs") || has("bm21"))
        return Role::Missile;
    if (has("m109") || has("2s1") || has("2s3") || has("howitzer"))
        return Role::Artillery;
    if (has("zsu") || has("shilka") || has("tunguska") || has("vulcan") || has("avenger"))
        return Role::AirDefence;
    if (Derives(c, "Tank"))
    {
        if (has("brdm"))
            return Role::ReconVeh;
        if (Derives(c, "APC") || has("bmp") || has("m113") || has("btr") || has("m2a") || has("bradley"))
            return Role::Mech;
        return Role::Armor;
    }
    if (Derives(c, "Car") || Derives(c, "Motorcycle"))
    {
        if (has("brdm") || has("bdrm"))
            return Role::ReconVeh;
        if (has("truck") || has("ural") || has("5t") || has("kamaz") || has("refuel") || has("reammo") ||
            has("repair") || has("fuel") || has("ammo"))
            return Role::Supply;
        return Role::Wheeled;
    }
    if (side == 7 || has("logic"))
        return Role::Logic;
    return Role::Object;
}
} // namespace

bool Enabled()
{
    return s_enabled < 0 ? EditorStyle::Extended() : s_enabled == 1;
}
void SetEnabled(bool on)
{
    s_enabled = on ? 1 : 0;
}

Role Classify(const char* className)
{
    static std::unordered_map<std::string, Role> s_cache;
    if (!className || !*className)
        return Role::Object;
    std::string key = Lower(className);
    auto it = s_cache.find(key);
    if (it != s_cache.end())
        return it->second;
    const Role r = ClassifyUncached(className);
    s_cache.emplace(std::move(key), r);
    return r;
}

Echelon EchelonFor(int units)
{
    if (units <= 1)
        return Echelon::None;
    if (units <= 4)
        return Echelon::Team;
    if (units <= 10)
        return Echelon::Squad;
    if (units <= 16)
        return Echelon::Section;
    return Echelon::Platoon;
}

PackedColor SideColor(int side)
{
    switch (side)
    {
        case 1: // TWest
            return PackedColor(110, 176, 236, 255);
        case 0: // TEast
            return PackedColor(236, 98, 82, 255);
        case 2: // TGuerrila
            return PackedColor(112, 200, 112, 255);
        case 3: // TCivilian
            return PackedColor(196, 160, 226, 255);
        default: // empty, logic
            return PackedColor(176, 176, 166, 255);
    }
}

// ------------------------------------------------------------------ primitives

void Line(float x0, float y0, float x1, float y1, float width, PackedColor c, const Rect2DPixel& clip)
{
    if (!CanDraw() || c.A8() == 0)
        return;
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-3f)
        return;
    // a core band and a one-pixel feather each side, so a thin line does not stair-step
    const float nx = -dy / len, ny = dx / len;
    const float h = std::max(width, 1.0f) * 0.5f;
    const MipInfo mip = WhiteMip();
    const PackedColor z = WithAlpha(c, 0);
    const float off[4] = {-h - 0.75f, -h + 0.25f, h - 0.25f, h + 0.75f};
    const PackedColor col[4] = {z, c, c, z};
    for (int k = 0; k < 3; k++)
    {
        if (off[k + 1] <= off[k])
            continue;
        Vertex2DPixel v[4];
        v[0].x = x0 + nx * off[k], v[0].y = y0 + ny * off[k], v[0].color = col[k];
        v[1].x = x1 + nx * off[k], v[1].y = y1 + ny * off[k], v[1].color = col[k];
        v[2].x = x1 + nx * off[k + 1], v[2].y = y1 + ny * off[k + 1], v[2].color = col[k + 1];
        v[3].x = x0 + nx * off[k + 1], v[3].y = y0 + ny * off[k + 1], v[3].color = col[k + 1];
        Poly(v, 4, mip, clip);
    }
}

void Disc(float cx, float cy, float r, PackedColor c, const Rect2DPixel& clip)
{
    if (!CanDraw() || c.A8() == 0 || r <= 0)
        return;
    const MipInfo mip = WhiteMip();
    const int seg = std::clamp(int(r * 1.5f) + 10, 12, 48);
    const PackedColor z = WithAlpha(c, 0);
    const float r0 = std::max(r - 0.5f, 0.0f), r1 = r + 0.75f;
    for (int i = 0; i < seg; i++)
    {
        const float a0 = 2.0f * H_PI * i / seg, a1 = 2.0f * H_PI * (i + 1) / seg;
        const float c0 = cosf(a0), s0 = sinf(a0), c1 = cosf(a1), s1 = sinf(a1);
        Tri(cx, cy, cx + r0 * c0, cy + r0 * s0, cx + r0 * c1, cy + r0 * s1, c, mip, clip);
        Vertex2DPixel v[4]; // feathered rim
        v[0].x = cx + r0 * c0, v[0].y = cy + r0 * s0, v[0].color = c;
        v[1].x = cx + r1 * c0, v[1].y = cy + r1 * s0, v[1].color = z;
        v[2].x = cx + r1 * c1, v[2].y = cy + r1 * s1, v[2].color = z;
        v[3].x = cx + r0 * c1, v[3].y = cy + r0 * s1, v[3].color = c;
        Poly(v, 4, mip, clip);
    }
}

void FillConvex(const float* x, const float* y, int n, PackedColor c, const Rect2DPixel& clip)
{
    if (!CanDraw() || c.A8() == 0)
        return;
    const MipInfo mip = WhiteMip();
    for (int i = 1; i + 1 < n; i++)
        Tri(x[0], y[0], x[i], y[i], x[i + 1], y[i + 1], c, mip, clip);
}

static void FillEllipse(float cx, float cy, float rx, float ry, PackedColor c, const Rect2DPixel& clip, int seg = 18)
{
    if (!CanDraw() || c.A8() == 0 || rx <= 0 || ry <= 0)
        return;
    const MipInfo mip = WhiteMip();
    float px = cx + rx, py = cy;
    for (int i = 1; i <= seg; i++)
    {
        const float a = 2.0f * H_PI * i / seg;
        const float x = cx + rx * cosf(a), y = cy + ry * sinf(a);
        Tri(cx, cy, px, py, x, y, c, mip, clip);
        px = x, py = y;
    }
}

void EllipseRing(float cx, float cy, float rx, float ry, float w, PackedColor c, const Rect2DPixel& clip, int seg)
{
    if (!CanDraw() || c.A8() == 0 || rx <= 0 || ry <= 0)
        return;
    seg = std::clamp(seg, 8, 96);
    float px = cx + rx, py = cy;
    for (int i = 1; i <= seg; i++)
    {
        const float a = 2.0f * H_PI * i / seg;
        const float x = cx + rx * cosf(a), y = cy + ry * sinf(a);
        Line(px, py, x, y, w, c, clip);
        px = x, py = y;
    }
}

void DashedLine(float x0, float y0, float x1, float y1, float w, float dash, float gap, PackedColor c,
                const Rect2DPixel& clip)
{
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = sqrtf(dx * dx + dy * dy);
    if (len < 0.5f)
        return;
    const float ux = dx / len, uy = dy / len;
    const float period = std::max(dash + gap, 2.0f);
    for (float t = 0; t < len; t += period)
    {
        const float t1 = std::min(t + dash, len);
        Line(x0 + ux * t, y0 + uy * t, x0 + ux * t1, y0 + uy * t1, w, c, clip);
    }
}

// ------------------------------------------------------------------ the symbol

float Draw(float cx, float cy, float h, Affil a, Role r, const Style& st, const Rect2DPixel& clip)
{
    if (!CanDraw() || h < 2)
        return 0;
    const float al = std::clamp(st.alpha, 0.0f, 1.0f);
    const PackedColor ink = Mul(PackedColor(18, 20, 22, 255), al);
    const PackedColor fill = Mul(st.fill, al);
    const PackedColor edge = st.selected ? Mul(PackedColor(255, 150, 30, 255), al) : ink;
    const float sw = std::max(1.4f, h * 0.085f) * (st.selected ? 1.6f : 1.0f); // frame stroke
    const float gw = std::max(1.2f, h * 0.075f);                                // glyph stroke

    // objects, animals, logic: no affiliation frame - a small token
    if (a == Affil::None || r == Role::Object || r == Role::Animal || r == Role::Logic)
    {
        const float s = h * 0.32f;
        if (r == Role::Animal)
        {
            FillEllipse(cx, cy, s * 0.9f, s * 0.6f, fill, clip);
            EllipseRing(cx, cy, s * 0.9f, s * 0.6f, gw, edge, clip, 16);
        }
        else if (r == Role::Logic)
        {
            const float x[4] = {cx, cx + s, cx, cx - s}, y[4] = {cy - s, cy, cy + s, cy};
            FillConvex(x, y, 4, fill, clip);
            Outline(x, y, 4, gw, edge, clip);
        }
        else
        {
            const float x[4] = {cx - s, cx + s, cx + s, cx - s}, y[4] = {cy - s, cy - s, cy + s, cy + s};
            FillConvex(x, y, 4, fill, clip);
            Outline(x, y, 4, gw, edge, clip);
        }
        return s;
    }

    // ---- the frame; (bx, by) = the glyph box's half extents, hw = frame half width
    float bx, by, hw, top, bottom;
    switch (a)
    {
        case Affil::Hostile:
        {
            const float d = h * 0.7f;
            const float x[4] = {cx, cx + d, cx, cx - d}, y[4] = {cy - d, cy, cy + d, cy};
            FillConvex(x, y, 4, fill, clip);
            Outline(x, y, 4, sw, edge, clip);
            bx = by = d * 0.5f;
            hw = d, top = cy - d, bottom = cy + d;
            break;
        }
        case Affil::Neutral:
        {
            const float s = h * 0.55f;
            const float x[4] = {cx - s, cx + s, cx + s, cx - s}, y[4] = {cy - s, cy - s, cy + s, cy + s};
            FillConvex(x, y, 4, fill, clip);
            Outline(x, y, 4, sw, edge, clip);
            bx = by = s;
            hw = s, top = cy - s, bottom = cy + s;
            break;
        }
        case Affil::Unknown:
        {
            // quatrefoil: four lobes round a core; outline under the fill
            const float o = h * 0.27f, rr = h * 0.3f;
            const float lx[5] = {cx - o, cx + o, cx, cx, cx}, ly[5] = {cy, cy, cy - o, cy + o, cy};
            for (int i = 0; i < 4; i++)
                Disc(lx[i], ly[i], rr + sw, edge, clip);
            for (int i = 0; i < 5; i++)
                Disc(lx[i], ly[i], rr, fill, clip);
            bx = by = h * 0.3f;
            hw = o + rr, top = cy - o - rr, bottom = cy + o + rr;
            break;
        }
        default: // friend
        {
            const float w2 = h * 0.75f, h2 = h * 0.5f;
            const float x[4] = {cx - w2, cx + w2, cx + w2, cx - w2}, y[4] = {cy - h2, cy - h2, cy + h2, cy + h2};
            FillConvex(x, y, 4, fill, clip);
            Outline(x, y, 4, sw, edge, clip);
            bx = w2, by = h2;
            hw = w2, top = cy - h2, bottom = cy + h2;
            break;
        }
    }

    // ---- the glyph
    const float L = cx - bx, R = cx + bx, T = cy - by, B = cy + by;
    auto X = [&]() {
        Line(L, T, R, B, gw, ink, clip);
        Line(L, B, R, T, gw, ink, clip);
    };
    auto Oval = [&]() { EllipseRing(cx, cy, bx * 0.6f, by * 0.45f, gw, ink, clip, 20); };
    auto Wheels = [&](float y) {
        const float rr = std::max(1.5f, by * 0.16f);
        EllipseRing(cx - bx * 0.4f, y, rr, rr, gw * 0.8f, ink, clip, 12);
        EllipseRing(cx + bx * 0.4f, y, rr, rr, gw * 0.8f, ink, clip, 12);
    };
    const float m = std::min(bx, by);
    switch (r)
    {
        case Role::Infantry:
        case Role::HQ:
            X();
            break;
        case Role::Recon:
            Line(L, B, R, T, gw, ink, clip);
            break;
        case Role::Sniper:
            Line(L, B, R, T, gw, ink, clip);
            EllipseRing(cx, cy, m * 0.32f, m * 0.32f, gw * 0.8f, ink, clip, 14);
            break;
        case Role::AntiTank:
            Line(L, B, cx, T, gw, ink, clip);
            Line(cx, T, R, B, gw, ink, clip);
            break;
        case Role::AirDefence:
        {
            // a dome on the bottom edge
            float px = cx - bx * 0.75f, py = B;
            for (int i = 1; i <= 10; i++)
            {
                const float t = H_PI * i / 10;
                const float x = cx - bx * 0.75f * cosf(t), y = B - by * 1.1f * sinf(t);
                Line(px, py, x, y, gw, ink, clip);
                px = x, py = y;
            }
            break;
        }
        case Role::Mortar:
            EllipseRing(cx, cy + by * 0.25f, m * 0.22f, m * 0.22f, gw * 0.9f, ink, clip, 14);
            Line(cx, cy + by * 0.25f - m * 0.22f, cx, T + by * 0.2f, gw, ink, clip);
            Line(cx, T + by * 0.15f, cx - m * 0.22f, T + by * 0.45f, gw, ink, clip);
            Line(cx, T + by * 0.15f, cx + m * 0.22f, T + by * 0.45f, gw, ink, clip);
            break;
        case Role::Artillery:
            Disc(cx, cy, m * 0.3f, ink, clip);
            break;
        case Role::Missile:
            Disc(cx, cy + by * 0.3f, m * 0.24f, ink, clip);
            Line(cx, cy + by * 0.2f, cx, T + by * 0.15f, gw * 1.3f, ink, clip);
            break;
        case Role::Armor:
            Oval();
            break;
        case Role::Mech:
            X();
            Oval();
            break;
        case Role::ReconVeh:
            Line(L, B, R, T, gw, ink, clip);
            Oval();
            break;
        case Role::Wheeled:
            Line(cx - bx * 0.6f, cy + by * 0.05f, cx + bx * 0.6f, cy + by * 0.05f, gw, ink, clip);
            Wheels(cy + by * 0.45f);
            break;
        case Role::Supply:
            Line(L, cy + by * 0.35f, R, cy + by * 0.35f, gw, ink, clip);
            Wheels(cy - by * 0.1f);
            break;
        case Role::Medic:
            Line(cx, T + by * 0.15f, cx, B - by * 0.15f, gw * 1.6f, ink, clip);
            Line(cx - m * 0.7f, cy, cx + m * 0.7f, cy, gw * 1.6f, ink, clip);
            break;
        case Role::Engineer:
        {
            const float y0 = cy - by * 0.3f, y1 = cy + by * 0.35f, x0 = cx - bx * 0.55f, x1 = cx + bx * 0.55f;
            Line(x0, y0, x1, y0, gw, ink, clip);
            Line(x0, y0, x0, y1, gw, ink, clip);
            Line(cx, y0, cx, y1, gw, ink, clip);
            Line(x1, y0, x1, y1, gw, ink, clip);
            break;
        }
        case Role::Signal:
            Line(L + bx * 0.1f, T + by * 0.2f, cx - bx * 0.15f, B - by * 0.2f, gw, ink, clip);
            Line(cx - bx * 0.15f, B - by * 0.2f, cx + bx * 0.15f, T + by * 0.2f, gw, ink, clip);
            Line(cx + bx * 0.15f, T + by * 0.2f, R - bx * 0.1f, B - by * 0.2f, gw, ink, clip);
            break;
        case Role::Helicopter:
        {
            const float x0[3] = {cx - bx * 0.7f, cx, cx - bx * 0.7f}, y0[3] = {cy - by * 0.5f, cy, cy + by * 0.5f};
            const float x1[3] = {cx + bx * 0.7f, cx + bx * 0.7f, cx}, y1[3] = {cy - by * 0.5f, cy + by * 0.5f, cy};
            FillConvex(x0, y0, 3, ink, clip);
            FillConvex(x1, y1, 3, ink, clip);
            break;
        }
        case Role::Plane:
            FillEllipse(cx - bx * 0.32f, cy, bx * 0.3f, by * 0.26f, ink, clip, 16);
            FillEllipse(cx + bx * 0.32f, cy, bx * 0.3f, by * 0.26f, ink, clip, 16);
            break;
        case Role::Boat:
            Line(cx - bx * 0.6f, cy, cx + bx * 0.6f, cy, gw, ink, clip);
            Line(cx - bx * 0.6f, cy, cx - bx * 0.35f, cy + by * 0.45f, gw, ink, clip);
            Line(cx + bx * 0.6f, cy, cx + bx * 0.35f, cy + by * 0.45f, gw, ink, clip);
            Line(cx - bx * 0.35f, cy + by * 0.45f, cx + bx * 0.35f, cy + by * 0.45f, gw, ink, clip);
            break;
        case Role::StaticMG:
            Line(cx, B - by * 0.1f, cx, T + by * 0.1f, gw, ink, clip);
            Line(cx, T + by * 0.1f, cx - m * 0.3f, T + by * 0.45f, gw, ink, clip);
            Line(cx, T + by * 0.1f, cx + m * 0.3f, T + by * 0.45f, gw, ink, clip);
            break;
        case Role::Civilian:
            Disc(cx, cy - by * 0.25f, m * 0.2f, ink, clip);
            Line(cx, cy - by * 0.05f, cx, B - by * 0.15f, gw * 1.2f, ink, clip);
            break;
        default:
            break;
    }

    // ---- headquarters staff: down from the frame's bottom-left corner
    if (st.hq || r == Role::HQ)
        Line(cx - hw, bottom - sw * 0.5f, cx - hw, bottom + h * 0.55f, sw, edge, clip);

    // ---- echelon above the frame (dark, on a light halo for the map)
    if (st.echelon != Echelon::None)
    {
        const float ey = top - h * 0.24f - sw;
        const float dr = std::max(1.6f, h * 0.075f);
        const PackedColor halo = Mul(PackedColor(240, 238, 228, 200), al);
        const int dots = st.echelon == Echelon::Squad     ? 1
                         : st.echelon == Echelon::Section ? 2
                         : st.echelon == Echelon::Platoon ? 3
                                                          : 0;
        if (dots > 0)
        {
            const float step = dr * 3.0f;
            const float x0 = cx - step * (dots - 1) * 0.5f;
            for (int i = 0; i < dots; i++)
                Disc(x0 + step * i, ey, dr + 1.5f, halo, clip);
            for (int i = 0; i < dots; i++)
                Disc(x0 + step * i, ey, dr, ink, clip);
        }
        else // team: a slashed ring
        {
            const float rr = dr * 1.8f;
            Disc(cx, ey, rr + 2.0f, halo, clip);
            EllipseRing(cx, ey, rr, rr, std::max(1.2f, gw * 0.8f), ink, clip, 14);
            Line(cx - rr * 1.2f, ey + rr * 1.2f, cx + rr * 1.2f, ey - rr * 1.2f, std::max(1.2f, gw * 0.8f), ink, clip);
        }
    }

    // ---- heading tick (the unit's azimuth)
    if (st.azimuth > -100.0f)
    {
        const float sx = sinf(st.azimuth), sy = -cosf(st.azimuth);
        const float r0 = std::max(hw, h * 0.5f) + sw, r1 = r0 + h * 0.4f;
        Line(cx + sx * r0, cy + sy * r0, cx + sx * r1, cy + sy * r1, std::max(1.2f, sw * 0.9f), edge, clip);
    }
    return hw;
}
} // namespace Poseidon::TacticalSymbols
