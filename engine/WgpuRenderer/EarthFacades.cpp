// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
// EARTH-FACADES: SmartImposter PR 12's facade kit (src/city.rs, commit 1a6861b: `B::wall`, `B::strip`, `B::cap`,
// `volume` with its Curtain / Ribbon / Punched / Balcony / Garage facades, shop fronts, parapets and roof plant)
// rewritten in C++ for real building outlines. See EarthFacades.hpp.
#include "EarthFacades.hpp"
#include "EngineWgpu.hpp"
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <unordered_map>

namespace Poseidon::EarthFacades
{
namespace
{
using Mesh = EarthBuildingStream::Mesh;
using Vertex = EarthBuildingStream::Vertex;

// the kit's Palette colours (EarthBuildingStream::Palette 11..17)
enum Tone : int
{
    GlassDark = 11,
    GlassBlue = 12,
    FrameLight = 13,
    FrameDark = 14,
    Slab = 15,
    Equip = 16,
    Spandrel = 17,
};

struct Rng
{
    uint64_t s;
    explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 0x632BE59BD9B4E019ull) {}
    double f()
    {
        s ^= s >> 12;
        s ^= s << 25;
        s ^= s >> 27;
        return double((s * 0x2545F4914F6CDD1Dull) >> 11) / 9007199254740992.0;
    }
    double range(double a, double b) { return a + (b - a) * f(); }
};

// SmartImposter's facades (city.rs `Fac`)
enum class Kind
{
    Curtain, // floor-to-ceiling glass, mullion fins every `col` m standing `fin` out, a band at every floor
    Ribbon,  // horizontal bands: a glass ribbon `win` of the storey, recessed, spandrels between
    Punched, // a solid wall with recessed windows w x h every `col` m (small balconies under some)
    Balcony, // glass walls set back `depth` behind the slab edges, solid parapets or rails at every floor
    Garage,  // open parking decks
};
struct Fac
{
    Kind kind;
    double col = 3, fin = 0, win = .5, w = 1.2, h = 1.4, depth = 1.6;
    bool solid = false, balconies = false;
};

// The kit's builder (city.rs `B`): faces into the mesh's facade vertices, each with its own normal, wound so the
// stream's convention holds (cross(p1 - p0, p2 - p0) is the outside: the depth prepass culls back faces).
struct K
{
    Mesh& m;
    float u(int tone) const { return EarthBuildingStream::PaletteU(tone); }
    // `uv`: the corners' texture coordinates, with `material` (a window wall); else the Palette tone's colour
    void face(const std::array<std::array<double, 3>, 4>& q, std::array<double, 3> out, int tone, int corners = 4,
              const std::array<std::array<float, 2>, 4>* uv = nullptr, uint32_t material = EarthBuildingStream::Facade)
    {
        auto c = q;
        std::array<std::array<float, 2>, 4> t{};
        if (uv)
            t = *uv;
        auto cross = [&](const std::array<double, 3>& a, const std::array<double, 3>& b, const std::array<double, 3>& d) {
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2], vx = d[0] - a[0], vy = d[1] - a[1], vz = d[2] - a[2];
            return std::array<double, 3>{uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
        };
        auto n = cross(c[0], c[1], c[2]);
        if (n[0] * out[0] + n[1] * out[1] + n[2] * out[2] < 0)
        {
            std::reverse(c.begin(), c.begin() + corners);
            std::reverse(t.begin(), t.begin() + corners);
            n = {-n[0], -n[1], -n[2]};
        }
        const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (l < 1e-9)
            return;
        const uint32_t base = uint32_t(m.kitVertices.size());
        for (int k = 0; k < corners; ++k)
        {
            Vertex v{float(c[k][0]), float(c[k][1]), float(c[k][2]), float(n[0] / l), float(n[1] / l), float(n[2] / l), u(tone)};
            v.material = material;
            v.tu = t[k][0];
            v.tv = t[k][1];
            m.kitVertices.push_back(v);
        }
        for (int k = 1; k + 1 < corners; ++k)
            m.kitIndices.insert(m.kitIndices.end(), {base, base + uint32_t(k), base + uint32_t(k + 1)});
    }
    static P2 outward(P2 a, P2 b)
    {
        const double dx = b.x - a.x, dz = b.z - a.z, l = std::max(std::hypot(dx, dz), 1e-9);
        return {dz / l, -dx / l}; // a counter-clockwise outline's outside (EarthBuildingStream's flat walls the same)
    }
    // a wall of window cells on a -> b from y0 to y1: `cols` columns along it, `rows` storeys up (city.rs gives its glass
    // walls cell coordinates the same way, for its shader's windows; here they index a window-cell texture)
    void cells(P2 a, P2 b, double y0, double y1, int cols, int rows, uint32_t material, int tone)
    {
        const P2 o = outward(a, b);
        const std::array<std::array<float, 2>, 4> uv{{{0, float(rows)}, {float(cols), float(rows)}, {float(cols), 0}, {0, 0}}};
        face({{{a.x, y0, a.z}, {b.x, y0, b.z}, {b.x, y1, b.z}, {a.x, y1, a.z}}}, {o.x, 0, o.z}, tone, 4, &uv, material);
    }
    // a vertical quad on a -> b from y0 to y1, `out` metres along the outside (city.rs `wall`)
    void wall(P2 a, P2 b, double y0, double y1, double out, int tone)
    {
        if (y1 - y0 < 1e-3)
            return;
        const P2 o = outward(a, b);
        a = {a.x + o.x * out, a.z + o.z * out};
        b = {b.x + o.x * out, b.z + o.z * out};
        face({{{a.x, y0, a.z}, {b.x, y0, b.z}, {b.x, y1, b.z}, {a.x, y1, a.z}}}, {o.x, 0, o.z}, tone);
    }
    // a bar along a -> b on the outside, from out0 to out1, y0..y1: its front, top, bottom and ends (city.rs `strip`)
    // (`ends`: the two end faces too -- fins; a band along a wall shows its front, top and underside only)
    void strip(P2 a, P2 b, double y0, double y1, double out0, double out1, int tone, bool ends = false)
    {
        const P2 o = outward(a, b);
        const P2 a0{a.x + o.x * out0, a.z + o.z * out0}, b0{b.x + o.x * out0, b.z + o.z * out0};
        const P2 a1{a.x + o.x * out1, a.z + o.z * out1}, b1{b.x + o.x * out1, b.z + o.z * out1};
        const double dx = b.x - a.x, dz = b.z - a.z, l = std::max(std::hypot(dx, dz), 1e-9);
        face({{{a1.x, y0, a1.z}, {b1.x, y0, b1.z}, {b1.x, y1, b1.z}, {a1.x, y1, a1.z}}}, {o.x, 0, o.z}, tone);
        face({{{a0.x, y1, a0.z}, {a1.x, y1, a1.z}, {b1.x, y1, b1.z}, {b0.x, y1, b0.z}}}, {0, 1, 0}, tone);
        face({{{a0.x, y0, a0.z}, {b0.x, y0, b0.z}, {b1.x, y0, b1.z}, {a1.x, y0, a1.z}}}, {0, -1, 0}, tone);
        if (!ends)
            return;
        face({{{a0.x, y0, a0.z}, {a1.x, y0, a1.z}, {a1.x, y1, a1.z}, {a0.x, y1, a0.z}}}, {-dx / l, 0, -dz / l}, tone);
        face({{{b1.x, y0, b1.z}, {b0.x, y0, b0.z}, {b0.x, y1, b0.z}, {b1.x, y1, b1.z}}}, {dx / l, 0, dz / l}, tone);
    }
    // an upright box (roof plant)
    void box(double x0, double z0, double x1, double z1, double y0, double y1, int tone)
    {
        const P2 c[4] = {{x0, z0}, {x1, z0}, {x1, z1}, {x0, z1}};
        for (int k = 0; k < 4; ++k)
            wall(c[k], c[(k + 1) % 4], y0, y1, 0, tone);
        face({{{x0, y1, z0}, {x1, y1, z0}, {x1, y1, z1}, {x0, y1, z1}}}, {0, 1, 0}, tone);
    }
};

double Area(const std::vector<P2>& p)
{
    double a = 0;
    for (size_t i = 0; i < p.size(); ++i)
        a += p[i].x * p[(i + 1) % p.size()].z - p[(i + 1) % p.size()].x * p[i].z;
    return a * .5;
}
bool Convex(const std::vector<P2>& p)
{
    for (size_t i = 0; i < p.size(); ++i)
    {
        const P2 a = p[i], b = p[(i + 1) % p.size()], c = p[(i + 2) % p.size()];
        if ((b.x - a.x) * (c.z - a.z) - (b.z - a.z) * (c.x - a.x) < -1e-6)
            return false;
    }
    return true;
}
bool Inside(const std::vector<P2>& p, P2 q)
{
    bool in = false;
    for (size_t i = 0, j = p.size() - 1; i < p.size(); j = i++)
        if ((p[i].z > q.z) != (p[j].z > q.z) &&
            q.x < (p[j].x - p[i].x) * (q.z - p[i].z) / (p[j].z - p[i].z) + p[i].x)
            in = !in;
    return in;
}
// a convex counter-clockwise outline moved `d` inwards (city.rs `inset`): each edge's line, intersected with the next
std::vector<P2> Inset(const std::vector<P2>& p, double d)
{
    const size_t n = p.size();
    std::vector<P2> out(n);
    for (size_t k = 0; k < n; ++k)
    {
        const P2 a = p[(k + n - 1) % n], b = p[k], c = p[(k + 1) % n];
        const P2 o1 = K::outward(a, b), o2 = K::outward(b, c);
        // the two moved lines through b - o1 d and b - o2 d: along the bisector
        const double bx = o1.x + o2.x, bz = o1.z + o2.z, dot = 1 + o1.x * o2.x + o1.z * o2.z;
        out[k] = dot > 1e-3 ? P2{b.x - bx * d / dot, b.z - bz * d / dot} : P2{b.x - o1.x * d, b.z - o1.z * d};
    }
    return out;
}

bool Is(const std::string& tag, std::initializer_list<const char*> names)
{
    for (const char* n : names)
        if (tag == n)
            return true;
    return false;
}
} // namespace

bool Enabled()
{
    static const bool on = [] {
        const char* v = std::getenv("WGR_EARTH_FACADES");
        return v && std::strcmp(v, "1") == 0;
    }();
    return on;
}

bool SiBuildings()
{
    const char* v = std::getenv("WGR_EARTH_SI_BUILDINGS");
    if (!v || !*v)
        return true; // default ON (2026-11-30: +0.0..0.7 ms GPU over the plain kit, lit windows at night); =0 off
    return v[0] != '0';
}

float NearMetres()
{
    const char* v = std::getenv("WGR_EARTH_FACADES_NEAR");
    if (!v || !*v)
        return 1000.0f;
    const double d = std::atof(v);
    return d >= 0 && d < 3000 ? float(d) : 1000.0f;
}

void Build(Mesh& mesh, const std::vector<P2>& poly, float bottom, float ground, float wallTop, bool flat,
           const std::string& tag, double levels, uint64_t variant, int wallTone)
{
    const size_t n = poly.size();
    if (n < 3 || wallTop - ground < 2.4f)
        return;
    K b{mesh};
    Rng rng(variant);
    const double height = wallTop - ground;
    const bool convex = Convex(poly) && n <= 12;
    // the facade by the building's tag, height and levels (SmartImposter picks by archetype; here by what OSM says)
    Fac fac{Kind::Punched};
    double fh = 3.0;           // storey height
    double lobby = 0;          // a shop front's height on the ground floor (0: none)
    int glass = GlassDark, frame = FrameLight;
    const bool office = Is(tag, {"office", "commercial", "government", "bank"});
    const bool shop = Is(tag, {"retail", "supermarket", "shop", "kiosk", "mall"});
    const bool works = Is(tag, {"industrial", "warehouse", "manufacture", "hangar", "factory", "service", "storage_tank"});
    const bool flats = Is(tag, {"apartments", "residential", "hotel", "dormitory", "flats"});
    if (Is(tag, {"garage", "garages", "parking", "carport", "multistorey"}))
    {
        fac = {Kind::Garage};
        fh = 3.0;
    }
    else if (office || height > 45)
    {
        if (height > 28 || rng.f() < .35)
            fac = {Kind::Curtain, rng.range(1.4, 2.0), rng.f() < .6 ? rng.range(.15, .35) : 0.0};
        else
            fac = {Kind::Ribbon, rng.range(3.0, 4.5), 0, rng.range(.45, .62)};
        fh = 3.6;
        glass = rng.f() < .5 ? GlassBlue : GlassDark;
        frame = FrameDark;
        lobby = 4.5;
    }
    else if (shop || works)
    {
        fac = {Kind::Ribbon, rng.range(4.0, 6.0), 0, works ? .3 : .42};
        fh = works ? std::max(4.0, height / std::max(1.0, std::round(height / 6.0))) : 4.0;
        frame = FrameDark;
        lobby = shop ? 4.0 : 0;
    }
    else if ((flats || (tag == "yes" && height > 12)) && height > 28 && convex)
    {
        fac = {Kind::Balcony};
        fac.depth = rng.range(1.4, 2.0);
        fac.solid = rng.f() < .5;
        fh = 3.1;
    }
    else
    {
        // houses and walk-ups: punched windows, small balconies on some blocks of flats
        const bool house = height <= 9;
        fac = {Kind::Punched, house ? rng.range(2.6, 3.4) : rng.range(2.4, 3.0)};
        fac.w = house ? rng.range(1.0, 1.3) : rng.range(1.2, 1.6);
        fac.h = house ? rng.range(1.2, 1.45) : rng.range(1.4, 1.7);
        fac.balconies = !house && (flats || tag == "yes") && height >= 9 && rng.f() < .55;
        fh = house ? 2.9 : 3.0;
        lobby = !house && height >= 12 && (tag == "yes" || flats || tag == "commercial") && rng.f() < .35 ? 4.0 : 0;
        frame = rng.f() < .7 ? FrameLight : FrameDark;
    }
    if (std::isfinite(levels) && levels >= 1 && levels < 200)
        fh = std::clamp(height / levels, 2.6, 6.0); // OSM's own storeys
    if (lobby > 0 && height < lobby + 2 * fh)
        lobby = 0;

    // the plinth under the ground floor (the extrusion goes a metre into the ground)
    for (size_t k = 0; k < n; ++k)
        b.wall(poly[k], poly[(k + 1) % n], bottom, ground, 0, wallTone);
    double ys = ground;
    if (lobby > 0)
    {
        // shop fronts: glass set back under a canopy band (city.rs `volume`, `lobby`)
        for (size_t k = 0; k < n; ++k)
        {
            const P2 a = poly[k], c = poly[(k + 1) % n];
            b.wall(a, c, ground, ground + lobby - .6, -.4, glass);
            b.wall(a, c, ground + lobby - .6, ground + lobby, 0, wallTone);
            if (std::hypot(c.x - a.x, c.z - a.z) > 3)
                b.strip(a, c, ground + lobby - .35, ground + lobby - .15, 0, 1.6, frame); // canopy
            // the recess's sides at the corners
            const P2 o = K::outward(a, c);
            b.face({{{a.x, ground, a.z}, {a.x - o.x * .4, ground, a.z - o.z * .4},
                     {a.x - o.x * .4, ground + lobby - .6, a.z - o.z * .4}, {a.x, ground + lobby - .6, a.z}}},
                   {c.x - a.x, 0, c.z - a.z}, wallTone);
            b.face({{{c.x, ground, c.z}, {c.x - o.x * .4, ground, c.z - o.z * .4},
                     {c.x - o.x * .4, ground + lobby - .6, c.z - o.z * .4}, {c.x, ground + lobby - .6, c.z}}},
                   {a.x - c.x, 0, a.z - c.z}, wallTone);
        }
        ys = ground + lobby;
    }
    const int floors = std::max(1, int(std::round((wallTop - ys) / fh)));
    fh = (wallTop - ys) / floors;
    switch (fac.kind)
    {
    case Kind::Curtain:
        for (size_t k = 0; k < n; ++k)
        {
            const P2 a = poly[k], c = poly[(k + 1) % n];
            const double len = std::hypot(c.x - a.x, c.z - a.z);
            b.wall(a, c, ys, wallTop, 0, glass);
            if (fac.fin > 0 && len > 2)
            {
                const int cols = std::clamp(int(std::round(len / fac.col)), 1, 60);
                const P2 d{(c.x - a.x) / len, (c.z - a.z) / len};
                for (int j = 1; j < cols; ++j)
                {
                    const P2 p{a.x + d.x * len * j / cols, a.z + d.z * len * j / cols};
                    b.strip({p.x - d.x * .06, p.z - d.z * .06}, {p.x + d.x * .06, p.z + d.z * .06}, ys, wallTop, 0, fac.fin, frame, true);
                }
            }
            for (int f = 0; f <= floors; ++f)
            {
                const double y = ys + f * fh;
                b.strip(a, c, y - .12, y + .12, 0, .08 + fac.fin * .3, frame);
            }
        }
        break;
    case Kind::Ribbon:
        for (size_t k = 0; k < n; ++k)
        {
            const P2 a = poly[k], c = poly[(k + 1) % n];
            const P2 o = K::outward(a, c);
            for (int f = 0; f < floors; ++f)
            {
                const double y = ys + f * fh;
                const double w0 = y + fh * (1 - fac.win) * .55, w1 = y + fh - fh * (1 - fac.win) * .45;
                b.wall(a, c, y, w0, 0, office ? Spandrel : wallTone);
                b.wall(a, c, w1, y + fh, 0, office ? Spandrel : wallTone);
                b.wall(a, c, w0, w1, -.25, glass);
                // reveals: the ribbon's sill and head
                b.face({{{a.x - o.x * .25, w0, a.z - o.z * .25}, {c.x - o.x * .25, w0, c.z - o.z * .25}, {c.x, w0, c.z}, {a.x, w0, a.z}}},
                       {0, 1, 0}, office ? Spandrel : wallTone);
                b.face({{{a.x, w1, a.z}, {c.x, w1, c.z}, {c.x - o.x * .25, w1, c.z - o.z * .25}, {a.x - o.x * .25, w1, a.z - o.z * .25}}},
                       {0, -1, 0}, office ? Spandrel : wallTone);
            }
        }
        break;
    case Kind::Punched:
    {
        // the windows are a window-cell texture on one quad a wall (SmartImposter recesses each window between two
        // piers with four reveals; on real outlines, thousands of buildings, that cost 2-3.5 ms of GPU): its colour by
        // the wall's tone, its window size by house or flats
        const uint32_t windows = EarthBuildingStream::FacadeWindows0 + uint32_t(std::clamp(wallTone, 0, 3)) +
                                 (height <= 9 ? 0u : 4u);
        for (size_t k = 0; k < n; ++k)
        {
            const P2 a = poly[k], c = poly[(k + 1) % n];
            const double len = std::hypot(c.x - a.x, c.z - a.z);
            if (len < fac.col * .8)
            {
                b.wall(a, c, ys, wallTop, 0, wallTone); // too short for a window
                continue;
            }
            const int cols = std::clamp(int(std::floor(len / fac.col)), 1, 200);
            b.cells(a, c, ys, wallTop, cols, floors, windows, wallTone);
            if (!fac.balconies)
                continue;
            // small balconies under every other window above the ground floor: a slab and a solid rail
            const P2 d{(c.x - a.x) / len, (c.z - a.z) / len};
            const double step = len / cols, ww = step * .55;
            for (int f = 1; f < floors; ++f)
            {
                const double y = ys + f * fh;
                for (int j = 0; j < cols; j += 2)
                {
                    const double mid = (j + .5) * step;
                    const P2 a0{a.x + d.x * (mid - ww * .5 - .35), a.z + d.z * (mid - ww * .5 - .35)};
                    const P2 a1{a.x + d.x * (mid + ww * .5 + .35), a.z + d.z * (mid + ww * .5 + .35)};
                    b.strip(a0, a1, y - .02, y + .14, 0, 1.0, Slab);
                    b.wall(a0, a1, y + .14, y + 1.05, .98, frame);
                }
            }
        }
        break;
    }
    case Kind::Balcony:
    {
        const std::vector<P2> core = Inset(poly, fac.depth);
        for (size_t k = 0; k < n; ++k)
            b.wall(core[k], core[(k + 1) % n], ys, wallTop, 0, glass);
        const int plate = fac.solid && wallTone != 0 ? wallTone : Slab;
        for (int f = 0; f < floors; ++f)
        {
            const double y = ys + f * fh;
            for (size_t k = 0; k < n; ++k)
            {
                const P2 a = poly[k], c = poly[(k + 1) % n];
                b.wall(a, c, y - .3, y, 0, plate);
                // the slab's soffit and top between the edge and the glass
                const P2 ca = core[k], cc = core[(k + 1) % n];
                b.face({{{a.x, y, a.z}, {ca.x, y, ca.z}, {cc.x, y, cc.z}, {c.x, y, c.z}}}, {0, 1, 0}, plate);
                b.face({{{a.x, y - .3, a.z}, {ca.x, y - .3, ca.z}, {cc.x, y - .3, cc.z}, {c.x, y - .3, c.z}}}, {0, -1, 0}, Slab);
                if (f == 0)
                    continue;
                if (fac.solid)
                {
                    b.wall(a, c, y, y + 1.1, 0, plate);
                    b.strip(a, c, y + 1.1, y + 1.18, -.2, 0, plate);
                }
                else
                {
                    b.wall(a, c, y, y + 1.05, -.05, glass);
                    b.strip(a, c, y + 1.02, y + 1.1, -.1, 0, frame);
                }
            }
        }
        break;
    }
    case Kind::Garage:
        for (size_t k = 0; k < n; ++k)
        {
            const P2 a = poly[k], c = poly[(k + 1) % n];
            for (int f = 0; f < floors; ++f)
            {
                const double y = ys + f * fh;
                b.wall(a, c, y, y + 1.1, 0, wallTone);
                b.wall(a, c, y + 1.1, y + fh, -2.0, Spandrel);
            }
            const double len = std::hypot(c.x - a.x, c.z - a.z);
            const P2 d{(c.x - a.x) / std::max(len, 1e-9), (c.z - a.z) / std::max(len, 1e-9)};
            const int cols = std::clamp(int(std::round(len / 8.5)), 1, 40);
            for (int j = 0; j <= cols; ++j)
            {
                const P2 p{a.x + d.x * len * j / cols, a.z + d.z * len * j / cols};
                b.strip({p.x - d.x * .3, p.z - d.z * .3}, {p.x + d.x * .3, p.z + d.z * .3}, ys, wallTop, -.6, 0, wallTone, true);
            }
        }
        break;
    }
    if (!flat)
        return;
    // a parapet round the flat roof (city.rs: the roof's `volume` tail), and roof plant inside it
    const int parapet = fac.kind == Kind::Curtain ? frame : wallTone;
    for (size_t k = 0; k < n; ++k)
        b.strip(poly[k], poly[(k + 1) % n], wallTop, wallTop + (height > 9 ? 1.0 : .5), -.25, 0, parapet);
    // EARTH-SI-BUILDINGS: a tower's crown (city.rs office towers: "crown: mechanical floors behind fins, on some a mast"):
    // the outline moved in, a few metres of glass between fins, a cap, and on some a mast. Decided at launch (a launch
    // A/Bs the shading by SiBuildings, not the geometry).
    static const bool siGeometry = SiBuildings();
    if (siGeometry && height >= 55 && convex && (fac.kind == Kind::Curtain || fac.kind == Kind::Balcony || office) &&
        std::abs(Area(poly)) >= 450)
    {
        const std::vector<P2> crown = Inset(poly, 3.0);
        if (std::abs(Area(crown)) >= 150 && Convex(crown))
        {
            const double top = wallTop + rng.range(4.5, 8.0);
            const int crownGlass = rng.f() < .5 ? GlassBlue : GlassDark;
            for (size_t k = 0; k < n; ++k)
            {
                const P2 a = crown[k], c = crown[(k + 1) % n];
                b.wall(a, c, wallTop, top, 0, crownGlass);
                const double len = std::hypot(c.x - a.x, c.z - a.z);
                const int fins = std::clamp(int(std::round(len / 2.4)), 1, 40);
                const P2 d{(c.x - a.x) / std::max(len, 1e-9), (c.z - a.z) / std::max(len, 1e-9)};
                for (int j = 0; j <= fins; ++j)
                {
                    const P2 p{a.x + d.x * len * j / fins, a.z + d.z * len * j / fins};
                    b.strip({p.x - d.x * .15, p.z - d.z * .15}, {p.x + d.x * .15, p.z + d.z * .15}, wallTop, top, 0, .5,
                            FrameLight, true);
                }
            }
            for (size_t k = 1; k + 1 < n; ++k) // the cap: a fan
                b.face({{{crown[0].x, top, crown[0].z}, {crown[k].x, top, crown[k].z}, {crown[k + 1].x, top, crown[k + 1].z}, {0, 0, 0}}},
                       {0, 1, 0}, Equip, 3);
            if (height >= 90 && rng.f() < .4)
            {
                double cx = 0, cz = 0;
                for (const auto& q : crown)
                    cx += q.x, cz += q.z;
                cx /= double(n);
                cz /= double(n);
                b.box(cx - .6, cz - .6, cx + .6, cz + .6, top, top + rng.range(18.0, 35.0), FrameLight);
            }
            return;
        }
    }
    double x0 = 1e30, z0 = 1e30, x1 = -1e30, z1 = -1e30;
    for (const auto& p : poly)
        x0 = std::min(x0, p.x), z0 = std::min(z0, p.z), x1 = std::max(x1, p.x), z1 = std::max(z1, p.z);
    if (height < 7 || x1 - x0 < 10 || z1 - z0 < 10 || std::abs(Area(poly)) < 150)
        return;
    const int boxes = fac.kind == Kind::Curtain ? 3 + int(rng.f() * 5) : 1 + int(rng.f() * 3);
    for (int i = 0; i < boxes; ++i)
    {
        const double sx = rng.range(1.5, std::max(1.6, (x1 - x0) * .25)), sz = rng.range(1.5, std::max(1.6, (z1 - z0) * .25));
        const double cx = rng.range(x0 + 3 + sx * .5, x1 - 3 - sx * .5), cz = rng.range(z0 + 3 + sz * .5, z1 - 3 - sz * .5);
        const double h = rng.range(1.2, 3.2);
        const P2 corners[4] = {{cx - sx * .5, cz - sz * .5}, {cx + sx * .5, cz - sz * .5}, {cx + sx * .5, cz + sz * .5}, {cx - sx * .5, cz + sz * .5}};
        if (!std::all_of(std::begin(corners), std::end(corners), [&](P2 c) { return Inside(poly, c); }))
            continue;
        b.box(cx - sx * .5, cz - sz * .5, cx + sx * .5, cz + sz * .5, wallTop, wallTop + h, Equip);
    }
}

namespace
{
WgrMeshVertex ToDraw(const Vertex& v, uint32_t textured)
{
    if (v.material >= EarthBuildingStream::FacadeWindows0)
        textured |= 1u << v.material; // (the window walls always take their cell coordinates)
    WgrMeshVertex w{};
    w.pos = {v.x, v.y, v.z};
    w.normal = {v.nx, v.ny, v.nz};
    const uint32_t m = std::min<uint32_t>(v.material, EarthBuildingStream::MaterialCount - 1);
    w.uv = ((textured >> m) & 1u) ? WgrVec2{v.tu, v.tv} : WgrVec2{v.u, .5f};
    EarthBuildingStream::FacadeVertex(w, v); // WW-FACADES: the extrusion walls' facade data (none on the kit's own faces)
    return w;
}
// triangles [first, end) of `indices` over `vertices` into per-material parts (faces never share vertices across
// materials: a triangle's material is its first vertex's)
void Append(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices, uint32_t first, uint32_t end,
            uint32_t textured, std::array<std::vector<WgrMeshVertex>, EarthBuildingStream::MaterialCount>& parts,
            std::array<std::vector<uint32_t>, EarthBuildingStream::MaterialCount>& partIndices, std::unordered_map<uint32_t, uint32_t>& remap)
{
    for (uint32_t t = first; t + 3 <= end && t + 3 <= indices.size(); t += 3)
    {
        const uint32_t m = std::min<uint32_t>(vertices[indices[t]].material, EarthBuildingStream::MaterialCount - 1);
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t i = indices[t + k];
            auto it = remap.find(i); // (a vertex belongs to one face, so to one material)
            if (it == remap.end())
            {
                it = remap.emplace(i, uint32_t(parts[m].size())).first;
                parts[m].push_back(ToDraw(vertices[i], textured));
            }
            partIndices[m].push_back(it->second);
        }
    }
}
} // namespace

void SplitChunks(Mesh& mesh, uint32_t textured)
{
    mesh.chunks.clear();
    std::map<std::pair<int, int>, size_t> at;
    std::vector<std::vector<size_t>> members;
    for (size_t r = 0; r < mesh.records.size(); ++r)
    {
        const auto& rec = mesh.records[r];
        const std::pair<int, int> key{int(std::floor(rec.x / ChunkMetres)), int(std::floor(rec.z / ChunkMetres))};
        auto it = at.find(key);
        if (it == at.end())
        {
            it = at.emplace(key, mesh.chunks.size()).first;
            mesh.chunks.emplace_back();
            mesh.chunks.back().cx = key.first;
            mesh.chunks.back().cz = key.second;
            mesh.chunks.back().x0 = mesh.chunks.back().z0 = 1e30f;
            mesh.chunks.back().x1 = mesh.chunks.back().z1 = -1e30f;
            members.emplace_back();
        }
        members[it->second].push_back(r);
    }
    for (size_t c = 0; c < mesh.chunks.size(); ++c)
    {
        auto& chunk = mesh.chunks[c];
        std::unordered_map<uint32_t, uint32_t> baseRemap, kitRemap;
        for (size_t r : members[c])
        {
            const auto& rec = mesh.records[r];
            chunk.x0 = std::min(chunk.x0, rec.x);
            chunk.z0 = std::min(chunk.z0, rec.z);
            chunk.x1 = std::max(chunk.x1, rec.x);
            chunk.z1 = std::max(chunk.z1, rec.z);
            Append(mesh.vertices, mesh.indices, rec.first, rec.end, textured, chunk.base, chunk.baseIndices, baseRemap);
            if (rec.kitEnd > rec.kitFirst)
            {
                chunk.kit = true;
                Append(mesh.kitVertices, mesh.kitIndices, rec.kitFirst, rec.kitEnd, textured, chunk.kitParts, chunk.kitPartIndices,
                       kitRemap);
            }
        }
        if (!chunk.kit)
            continue;
        // the facade version draws the extrusion of any building that has none (the triangle budget ran out)
        std::unordered_map<uint32_t, uint32_t> fillRemap;
        for (size_t r : members[c])
        {
            const auto& rec = mesh.records[r];
            if (rec.kitEnd <= rec.kitFirst)
                Append(mesh.vertices, mesh.indices, rec.first, rec.end, textured, chunk.kitParts, chunk.kitPartIndices, fillRemap);
        }
    }
    mesh.partsMask = textured;
    mesh.chunksReady = true;
}

Chunks::~Chunks()
{
    Clear();
    if (_renderer)
        for (auto& q : _orphans)
            if (q->done && q->mesh)
                wgr_mesh_destroy(WGR_OWNED(_renderer), q->mesh);
    if (_renderer)
        for (WgrTexture t : _windows)
            if (t)
                wgr_texture_destroy(WGR_OWNED(_renderer), t);
}

WgrTexture Chunks::WindowTexture(uint32_t material)
{
    const uint32_t k = material - EarthBuildingStream::FacadeWindows0;
    if (k >= _windows.size())
        return 0;
    if (_windows[k])
        return _windows[k];
    // one window cell, 32 x 32 (a column by a storey): the wall in its tone, a window of glass in a light frame
    // with a sill; houses smaller windows, flats larger
    constexpr int N = 32;
    const auto& wall = EarthBuildingStream::Palette[k % 4];
    const bool flats = k >= 4;
    const int x0 = flats ? 8 : 10, x1 = flats ? 24 : 22, y0 = flats ? 7 : 9, y1 = flats ? 23 : 21;
    std::vector<uint8_t> rgba(N * N * 4);
    EngineWgpu::AcquireProducerWindow("Earth facade windows"); // (once per texture, the first time it is drawn)
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x)
        {
            uint8_t* p = &rgba[(y * N + x) * 4];
            int r = wall[0], g = wall[1], b = wall[2];
            const bool inWindow = x >= x0 && x < x1 && y >= y0 && y < y1;
            const bool frameEdge = inWindow && (x == x0 || x == x1 - 1 || y == y0 || y == y1 - 1);
            if (frameEdge)
                r = 214, g = 211, b = 204;
            else if (inWindow)
            {
                // glass: dark, a little sky in its upper part, a mullion down the middle of the flats' windows
                const float sky = float(y1 - y) / float(y1 - y0);
                r = int(34 + 22 * sky), g = int(42 + 26 * sky), b = int(52 + 34 * sky);
                if (flats && x == (x0 + x1) / 2)
                    r = 200, g = 198, b = 192;
            }
            else if (y == y1 || y == y1 + 1)
            {
                if (x >= x0 - 1 && x <= x1)
                    r = 228, g = 226, b = 220; // the sill
            }
            else if (y == y0 - 1 && x >= x0 && x < x1)
                r = r * 3 / 4, g = g * 3 / 4, b = b * 3 / 4; // the lintel's shadow
            p[0] = uint8_t(r), p[1] = uint8_t(g), p[2] = uint8_t(b), p[3] = 255;
        }
    _windows[k] = wgr_texture_create(WGR_OWNED(_renderer), N, N, WGR_TEXTURE_RGBA8, 1, WGR_TEXTURE_GEN_MIPS, rgba.data(), uint32_t(rgba.size()));
    return _windows[k];
}

void Chunks::Destroy(std::vector<Gpu>& set, bool now)
{
    std::vector<WgrMesh> meshes;
    for (auto& g : set)
        for (size_t m = 0; m < EarthBuildingStream::MaterialCount; ++m)
        {
            for (auto& part : g.base[m])
                if (part.first)
                    meshes.push_back(part.first);
            for (auto& part : g.facade[m])
                if (part.first)
                    meshes.push_back(part.first);
        }
    set.clear();
    if (now)
    {
        for (WgrMesh mesh : meshes)
            wgr_mesh_destroy(WGR_OWNED(_renderer), mesh);
    }
    else
        EarthQueued::Destroy(_engine, std::move(meshes));
}

void Chunks::Clear()
{
    if (!_renderer)
        return;
    if (_splitting.valid())
        _splitting.wait();
    _splitting = {};
    Destroy(_live, true); // (Clear runs inside the producer window: relocation, shutdown)
    Destroy(_pending, true);
    for (auto& q : _queued)
        _orphans.push_back(q.mesh);
    _queued.clear();
    for (auto& q : _orphans)
        if (q->done && q->mesh)
            wgr_mesh_destroy(WGR_OWNED(_renderer), q->mesh);
    std::erase_if(_orphans, [](const auto& q) { return q->done.load(); });
    _source.reset();
    _cursor = _offset = 0;
}

void Chunks::TakeUnsplit(std::unique_ptr<EarthBuildingStream::Mesh> mesh, uint32_t textured)
{
    if (_splitting.valid())
        _splitting.wait(); // (a newer set replaces it below)
    _splitting = std::async(std::launch::async, [textured, m = std::move(mesh)]() mutable {
        SplitChunks(*m, textured);
        return std::move(m);
    });
}

void Chunks::Take(std::unique_ptr<EarthBuildingStream::Mesh> mesh)
{
    Destroy(_pending);
    for (auto& q : _queued)
        _orphans.push_back(q.mesh);
    _queued.clear();
    _source = std::move(mesh);
    _pendingRevision = _source->revision;
    _pending.assign(_source->chunks.size(), Gpu{});
    for (size_t c = 0; c < _source->chunks.size(); ++c)
    {
        const auto& s = _source->chunks[c];
        _pending[c].kit = s.kit;
        _pending[c].cx = s.cx;
        _pending[c].cz = s.cz;
        _pending[c].x0 = s.x0;
        _pending[c].z0 = s.z0;
        _pending[c].x1 = s.x1;
        _pending[c].z1 = s.z1;
    }
    _cursor = _offset = 0;
    _uploadFrames = 0;
    _uploadMaxMs = _uploadMs = 0;
    _uploadStart = std::chrono::steady_clock::now();
}

void Chunks::Update(float cameraX, float cameraZ)
{
    constexpr size_t Mc = EarthBuildingStream::MaterialCount;
    if (_splitting.valid() && _splitting.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
        Take(_splitting.get());
    // replaced sets' meshes, once the render thread has made them
    {
        std::vector<WgrMesh> free;
        std::erase_if(_orphans, [&](const std::shared_ptr<EarthQueued::Mesh>& q) {
            if (!q->done)
                return false;
            if (q->mesh)
                free.push_back(q->mesh);
            return true;
        });
        EarthQueued::Destroy(_engine, std::move(free));
    }
    if (_source)
    {
        // a few meshes a frame queued for the render thread (made at its drain: no producer-window wait here), then
        // the rest on the next frames; the set replaces the live one once every mesh is made
        const auto t0 = std::chrono::steady_clock::now();
        const size_t total = _pending.size() * 2 * Mc;
        std::vector<uint32_t> local;
        size_t queuedNow = 0;
        while (_cursor < total && queuedNow < MeshesPerFrame)
        {
            const size_t c = _cursor / (2 * Mc), part = _cursor % (2 * Mc), m = part % Mc;
            const bool facade = part >= Mc;
            auto& src = _source->chunks[c];
            auto& verts = facade ? src.kitParts[m] : src.base[m];
            auto& idx = facade ? src.kitPartIndices[m] : src.baseIndices[m];
            if (_offset >= idx.size())
            {
                std::vector<WgrMeshVertex>().swap(verts);
                std::vector<uint32_t>().swap(idx);
                ++_cursor;
                _offset = 0;
                continue;
            }
            // the next run of triangles and the vertices they use (faces add their vertices in order, so a run of
            // triangles uses a run of vertices)
            const size_t end = std::min(idx.size(), _offset + MeshIndices);
            uint32_t lo = 0xFFFFFFFFu, hi = 0;
            for (size_t i = _offset; i < end; ++i)
                lo = std::min(lo, idx[i]), hi = std::max(hi, idx[i]);
            local.resize(end - _offset);
            for (size_t i = _offset; i < end; ++i)
                local[i - _offset] = idx[i] - lo;
            _queued.push_back({c, uint32_t(m), facade,
                               EarthQueued::Create(_engine, std::vector<WgrMeshVertex>(verts.begin() + lo, verts.begin() + hi + 1),
                                                   local)});
            ++queuedNow;
            _offset = end;
        }
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++_uploadFrames;
        _uploadMs += ms;
        _uploadMaxMs = std::max(_uploadMaxMs, ms);
        if (_cursor >= total && std::all_of(_queued.begin(), _queued.end(), [](const Queued& q) { return q.mesh->done.load(); }))
        {
            for (auto& q : _queued)
                if (q.mesh->mesh)
                    (q.facade ? _pending[q.chunk].facade[q.material] : _pending[q.chunk].base[q.material])
                        .push_back({q.mesh->mesh, q.mesh->count});
            _queued.clear();
            // complete: it replaces the live set. EARTH-FLICKER (EarthBuildingStream::Hold): a chunk keeps the version
            // it drew in the old set -- reset to far, every chunk between NearMetres and NearMetres + HysteresisMetres
            // dropped its facades at each swap (every patch rebuild, in flight)
            std::map<std::pair<int, int>, bool> wasNear;
            if (EarthBuildingStream::Hold() && _pendingRevision == _liveRevision)
                for (const auto& g : _live)
                    wasNear[{g.cx, g.cz}] = g.nearNow;
            Destroy(_live);
            _live.swap(_pending);
            _liveRevision = _pendingRevision;
            LOG_INFO(Graphics,
                     "Earth facades: {} buildings, {} with facades ({} facade triangles), {} chunks made on the render thread "
                     "over {} frames (main thread max {:.2f} ms a frame, {:.1f} ms in all, {:.0f} ms after it arrived)",
                     _source->records.size(), _source->facades, _source->kitIndices.size() / 3, _live.size(), _uploadFrames,
                     _uploadMaxMs, _uploadMs,
                     std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - _uploadStart).count());
            _source.reset();
            for (auto& g : _live)
            {
                const auto it = wasNear.find({g.cx, g.cz});
                g.nearNow = it != wasNear.end() && it->second;
            }
        }
    }
    // each chunk's version: its facades inside NearMetres, back to the extrusion past NearMetres + HysteresisMetres
    const float nearIn = NearMetres(), nearOut = nearIn + HysteresisMetres;
    size_t draws = 0, nears = 0;
    for (auto& g : _live)
    {
        const float dx = std::max({g.x0 - cameraX, 0.0f, cameraX - g.x1}), dz = std::max({g.z0 - cameraZ, 0.0f, cameraZ - g.z1});
        const float d = std::hypot(dx, dz);
        g.nearNow = g.kit && nearIn > 0 && (g.nearNow ? d < nearOut : d < nearIn);
        nears += g.nearNow;
        for (size_t m = 0; m < Mc; ++m)
            draws += (g.nearNow ? g.facade[m] : g.base[m]).size();
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= _statsAt && !_live.empty())
    {
        _statsAt = now + std::chrono::seconds(10);
        LOG_INFO(Graphics, "Earth facades: {} of {} chunks near (facades within {:.0f} m), {} draws", nears, _live.size(), nearIn, draws);
    }
    _drawsLast = draws;
    _nearLast = nears;
}

void Chunks::Draw(const std::function<void(WgrMesh, uint32_t, uint32_t)>& submit) const
{
    for (const auto& g : _live)
        for (size_t m = 0; m < EarthBuildingStream::MaterialCount; ++m)
            for (const auto& part : g.nearNow ? g.facade[m] : g.base[m])
                submit(part.first, part.second, uint32_t(m));
}
} // namespace Poseidon::EarthFacades
