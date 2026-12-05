// Vector interface icons of the mission editor screen - see EditorIcons.hpp.
#include <Poseidon/UI/Editor/EditorIcons.hpp>

#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/UI/Editor/EditorTheme.hpp>
#include <Poseidon/UI/Map/TacticalSymbols.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Poseidon::EditorIcons
{
namespace
{
using namespace EditorTheme;
namespace TS = TacticalSymbols;

void Box(float cx, float cy, float hw, float hh, PackedColor c)
{
    const float x[4] = {cx - hw, cx + hw, cx + hw, cx - hw}, y[4] = {cy - hh, cy - hh, cy + hh, cy + hh};
    FillConvex(x, y, 4, c);
}
void Frame(float cx, float cy, float hw, float hh, float w, PackedColor c)
{
    AaLine(cx - hw, cy - hh, cx + hw, cy - hh, w, c);
    AaLine(cx + hw, cy - hh, cx + hw, cy + hh, w, c);
    AaLine(cx + hw, cy + hh, cx - hw, cy + hh, w, c);
    AaLine(cx - hw, cy + hh, cx - hw, cy - hh, w, c);
}
void Ellipse(float cx, float cy, float rx, float ry, float w, PackedColor c)
{
    const int n = 20;
    for (int i = 0; i < n; i++)
    {
        const float a0 = 2 * H_PI * i / n, a1 = 2 * H_PI * (i + 1) / n;
        AaLine(cx + cosf(a0) * rx, cy + sinf(a0) * ry, cx + cosf(a1) * rx, cy + sinf(a1) * ry, w, c);
    }
}
// a curved arrow (undo: pointing left, redo: right)
void TurnArrow(float cx, float cy, float s, bool right, float w, PackedColor c)
{
    const float dir = right ? 1.0f : -1.0f;
    const int n = 10;
    float px = 0, py = 0;
    for (int i = 0; i <= n; i++)
    {
        // a half circle over the top, from the back to the front
        const float a = H_PI * (1.0f - (float)i / n);
        const float x = cx - dir * cosf(a) * s * 0.55f, y = cy + s * 0.2f - sinf(a) * s * 0.55f;
        if (i > 0)
            AaLine(px, py, x, y, w, c);
        px = x, py = y;
    }
    // the head at the front end, pointing down
    const float hx = cx + dir * s * 0.55f, hy = cy + s * 0.2f;
    const float xs[3] = {hx - s * 0.3f, hx + s * 0.3f, hx}, ys[3] = {hy - s * 0.05f, hy - s * 0.05f, hy + s * 0.4f};
    FillConvex(xs, ys, 3, c);
}
void Magnifier(float cx, float cy, float s, int sign, PackedColor c)
{
    const float w = std::max(1.5f, s * 0.12f);
    const float r = s * 0.36f, ox = cx - s * 0.1f, oy = cy - s * 0.1f;
    AaRing(ox, oy, r, w, c);
    AaLine(ox + r * 0.7f, oy + r * 0.7f, cx + s * 0.48f, cy + s * 0.48f, w * 1.4f, c);
    AaLine(ox - r * 0.5f, oy, ox + r * 0.5f, oy, w, c);
    if (sign > 0)
        AaLine(ox, oy - r * 0.5f, ox, oy + r * 0.5f, w, c);
}
void SideFlag(float cx, float cy, float s, int side, PackedColor tint)
{
    // the side's affiliation frame in its colour, as the map shows it
    PackedColor fill = TS::SideColor(side);
    fill = PackedColor(fill.R8(), fill.G8(), fill.B8(), tint.A8());
    const PackedColor ink(18, 20, 22, tint.A8());
    const float h = s * 0.5f;
    if (side == 0) // hostile: a diamond
    {
        const float xs[4] = {cx, cx + h, cx, cx - h}, ys[4] = {cy - h, cy, cy + h, cy};
        FillConvex(xs, ys, 4, fill);
    }
    else if (side == 3) // neutral: a square
        Box(cx, cy, h * 0.8f, h * 0.8f, fill);
    else if (side == 8) // empty: an open frame
        Frame(cx, cy, h, h * 0.66f, std::max(1.2f, s * 0.08f), tint);
    else
        Box(cx, cy, h, h * 0.66f, fill);
    if (side != 8)
        Frame(cx, cy, side == 0 ? 0 : (side == 3 ? h * 0.8f : h), side == 0 ? 0 : (side == 3 ? h * 0.8f : h * 0.66f),
              1.0f, ink);
}
void Category(const char* cat, float cx, float cy, float s, PackedColor c)
{
    const float w = std::max(1.4f, s * 0.1f);
    const PackedColor ink(18, 20, 22, c.A8());
    if (!strcmp(cat, "cat_infantry") || !strcmp(cat, "cat_support"))
    {
        Box(cx, cy, s * 0.5f, s * 0.34f, c);
        AaLine(cx - s * 0.5f, cy - s * 0.34f, cx + s * 0.5f, cy + s * 0.34f, w, ink);
        AaLine(cx - s * 0.5f, cy + s * 0.34f, cx + s * 0.5f, cy - s * 0.34f, w, ink);
        if (cat[4] == 's')
        {
            Box(cx, cy, s * 0.08f, s * 0.3f, ink);
            Box(cx, cy, s * 0.3f, s * 0.08f, ink);
        }
    }
    else if (!strcmp(cat, "cat_armor"))
    {
        Box(cx, cy, s * 0.5f, s * 0.34f, c);
        Ellipse(cx, cy, s * 0.32f, s * 0.17f, w, ink);
    }
    else if (!strcmp(cat, "cat_car") || !strcmp(cat, "cat_truck"))
    {
        Box(cx, cy, s * 0.5f, s * 0.34f, c);
        AaDisc(cx - s * 0.22f, cy + s * 0.12f, s * 0.08f, ink);
        AaDisc(cx + s * 0.22f, cy + s * 0.12f, s * 0.08f, ink);
        if (cat[4] == 't')
            AaLine(cx - s * 0.35f, cy - s * 0.12f, cx + s * 0.35f, cy - s * 0.12f, w, ink);
    }
    else if (!strcmp(cat, "cat_heli") || !strcmp(cat, "cat_air"))
    {
        // rotor bar over a body
        AaLine(cx - s * 0.5f, cy - s * 0.3f, cx + s * 0.5f, cy - s * 0.3f, w, c);
        AaLine(cx, cy - s * 0.3f, cx, cy - s * 0.12f, w, c);
        Ellipse(cx - s * 0.05f, cy + s * 0.05f, s * 0.24f, s * 0.15f, w, c);
        AaLine(cx + s * 0.18f, cy + s * 0.05f, cx + s * 0.5f, cy, w, c);
    }
    else if (!strcmp(cat, "cat_plane"))
    {
        const float xs[4] = {cx, cx + s * 0.5f, cx, cx - s * 0.5f},
                    ys[4] = {cy - s * 0.45f, cy + s * 0.1f, cy - s * 0.05f, cy + s * 0.1f};
        FillConvex(xs, ys, 4, c);
        AaLine(cx, cy - s * 0.45f, cx, cy + s * 0.45f, w, c);
        AaLine(cx - s * 0.2f, cy + s * 0.42f, cx + s * 0.2f, cy + s * 0.42f, w, c);
    }
    else if (!strcmp(cat, "cat_boat"))
    {
        const float xs[4] = {cx - s * 0.5f, cx + s * 0.5f, cx + s * 0.3f, cx - s * 0.3f},
                    ys[4] = {cy, cy, cy + s * 0.3f, cy + s * 0.3f};
        FillConvex(xs, ys, 4, c);
        AaLine(cx, cy, cx, cy - s * 0.45f, w, c);
    }
    else if (!strcmp(cat, "cat_static"))
    {
        // a tripod with a barrel
        AaLine(cx, cy - s * 0.05f, cx - s * 0.35f, cy + s * 0.4f, w, c);
        AaLine(cx, cy - s * 0.05f, cx + s * 0.35f, cy + s * 0.4f, w, c);
        AaLine(cx - s * 0.4f, cy - s * 0.15f, cx + s * 0.45f, cy - s * 0.35f, w * 1.4f, c);
    }
    else if (!strcmp(cat, "cat_logic"))
    {
        const float xs[4] = {cx, cx + s * 0.4f, cx, cx - s * 0.4f}, ys[4] = {cy - s * 0.4f, cy, cy + s * 0.4f, cy};
        FillConvex(xs, ys, 4, c);
    }
    else // cat_objects: a crate
    {
        Box(cx, cy, s * 0.4f, s * 0.4f, c);
        AaLine(cx - s * 0.4f, cy - s * 0.4f, cx + s * 0.4f, cy + s * 0.4f, w, ink);
        AaLine(cx - s * 0.4f, cy + s * 0.4f, cx + s * 0.4f, cy - s * 0.4f, w, ink);
    }
}
} // namespace

bool Draw(const char* name, float cx, float cy, float px, PackedColor c)
{
    if (!name || !*name || c.A8() == 0)
        return false;
    const float s = px;
    const float w = std::max(1.5f, s * 0.1f);
    if (!strncmp(name, "cat_", 4))
    {
        Category(name, cx, cy, s, c);
        return true;
    }
    if (!strcmp(name, "side_west"))
        return SideFlag(cx, cy, s, 1, c), true;
    if (!strcmp(name, "side_east"))
        return SideFlag(cx, cy, s, 0, c), true;
    if (!strcmp(name, "side_guer"))
        return SideFlag(cx, cy, s, 2, c), true;
    if (!strcmp(name, "side_civ"))
        return SideFlag(cx, cy, s, 3, c), true;
    if (!strcmp(name, "side_empty"))
        return SideFlag(cx, cy, s, 8, c), true;
    if (!strcmp(name, "act_undo") || !strcmp(name, "act_redo"))
        return TurnArrow(cx, cy, s, name[4] == 'r', w, c), true;
    if (!strcmp(name, "act_more"))
    {
        for (int k = -1; k <= 1; k++)
            AaDisc(cx + k * s * 0.3f, cy, s * 0.09f + 0.6f, c);
        return true;
    }
    if (!strcmp(name, "act_zoom_in"))
        return Magnifier(cx, cy, s, 1, c), true;
    if (!strcmp(name, "act_zoom_out"))
        return Magnifier(cx, cy, s, -1, c), true;
    if (!strcmp(name, "act_ruler"))
    {
        // a slanted rule with ticks
        const float x0 = cx - s * 0.45f, y0 = cy + s * 0.2f, x1 = cx + s * 0.45f, y1 = cy - s * 0.2f;
        AaLine(x0, y0, x1, y1, w * 1.6f, c);
        for (int k = 1; k < 5; k++)
        {
            const float t = k / 5.0f, x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t;
            const float l = (k & 1) ? s * 0.12f : s * 0.2f;
            AaLine(x, y, x - l * 0.4f, y - l, w * 0.8f, c);
        }
        return true;
    }
    if (!strncmp(name, "act_panel_", 10))
    {
        // a chevron pointing where the panel goes: left_open / right_close point left
        const bool left = !strcmp(name, "act_panel_left_open") || !strcmp(name, "act_panel_right_close");
        const float d = left ? -1.0f : 1.0f;
        AaLine(cx - d * s * 0.15f, cy - s * 0.3f, cx + d * s * 0.15f, cy, w * 1.2f, c);
        AaLine(cx + d * s * 0.15f, cy, cx - d * s * 0.15f, cy + s * 0.3f, w * 1.2f, c);
        return true;
    }
    return false;
}

const char* CategoryOf(const char* cls)
{
    switch (TS::Classify(cls))
    {
        case TS::Role::Armor:
        case TS::Role::Mech:
        case TS::Role::ReconVeh:
            return "cat_armor";
        case TS::Role::Wheeled:
            return "cat_car";
        case TS::Role::Supply:
            return "cat_truck";
        case TS::Role::Helicopter:
            return "cat_heli";
        case TS::Role::Plane:
            return "cat_plane";
        case TS::Role::Boat:
            return "cat_boat";
        case TS::Role::StaticMG:
        case TS::Role::Mortar:
        case TS::Role::Artillery:
        case TS::Role::Missile:
        case TS::Role::AirDefence:
            return "cat_static";
        case TS::Role::Logic:
            return "cat_logic";
        case TS::Role::Object:
            return "cat_objects";
        case TS::Role::Medic:
            return "cat_support";
        default:
            return "cat_infantry";
    }
}
} // namespace Poseidon::EditorIcons
