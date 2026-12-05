// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// FRACTURE-002: how a concrete pillar is broken up before the first shot (owner, 2026-11-14: "baue
// einen Betonpfeiler exakt wie du ihn gesehen hast" -- the reference's pillars are solid concrete that
// comes apart in angular pieces of 10 to 40 cm around a cage of reinforcing bars).
//
// This header is the geometry and the rules, and nothing of the engine: plain floats and the standard
// library, so that the same code is built and checked on its own (tests/unit, and a desk harness).
//
// The pillar is a box (x and z across, y up, its foot at y = 0). It is cut into the Voronoi cells of
// points scattered through it -- close together under the surface, wide apart in the core -- so every
// piece is a convex block with flat faces, and two neighbours share one face exactly. A face is either
// part of the pillar's outside (`side` 0..5) or the break towards a neighbour.
//
// What holds a piece: the reinforcing bars run through the pieces under the surface ("tied": such a
// piece stays where it is until it is shot off), the lowest pieces stand on the ground, and every
// other piece needs something to stand on or to be wedged between two neighbours on opposite sides.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Poseidon::PillarFracture
{
struct P3
{
    float x = 0, y = 0, z = 0;
};
inline P3 operator+(P3 a, P3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline P3 operator-(P3 a, P3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline P3 operator*(P3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float Dot(P3 a, P3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline P3 Cross(P3 a, P3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Length(P3 a) { return std::sqrt(Dot(a, a)); }
inline P3 Normalized(P3 a)
{
    const float l = Length(a);
    return l > 1e-12f ? a * (1.0f / l) : P3{0, 1, 0};
}

inline float Hash(uint32_t seed, uint32_t salt)
{
    uint32_t h = seed * 0x9e3779b1u ^ (salt + 0x7f4a7c15u) * 0x85ebca6bu;
    h ^= h >> 15;
    h *= 0x2c1b3c6du;
    h ^= h >> 12;
    h *= 0x297a2d39u;
    h ^= h >> 15;
    return float(h & 0xffffffu) / float(0x1000000);
}

/// The pillar's outside: which face of the box.
enum Side : int
{
    SideMinusX = 0,
    SidePlusX = 1,
    SideMinusZ = 2,
    SidePlusZ = 3,
    SideBottom = 4,
    SideTop = 5
};

struct Face
{
    std::vector<P3> pts; // in order round the face
    P3 n;                // outward, unit
    float d = 0;         // n . p = d on the face
    int neighbour = -1;  // the cell beyond, or -1: the pillar's outside
    int side = -1;       // Side when neighbour < 0
};

struct Cell
{
    P3 seed;
    P3 centre; // of mass
    float volume = 0;
    P3 lo, hi;
    std::vector<Face> faces;
    std::vector<P3> corners;
    bool grounded = false; // stands on the ground
    bool tied = false;     // a reinforcing bar runs through it
    bool outside = false;  // has a face on the pillar's surface
};

struct Params
{
    float halfX = 0.55f, halfZ = 0.55f, height = 3.6f;
    /// the pieces under the surface: how far apart their middles are, and how deep that layer goes
    float coverSpacing = 0.2f, shell = 0.14f;
    /// the pieces of the core
    float coreSpacing = 0.36f;
    /// the cage: this far under the surface, this many upright bars along each side
    float barInset = 0.075f;
    int barsPerSide = 6;
    uint32_t seed = 1;
};

struct Pillar
{
    Params params;
    std::vector<Cell> cells;
    /// the upright bars, (x, z)
    std::vector<std::array<float, 2>> bars;
};

namespace Detail
{
/// Keeps the part of a convex polygon on the inside of the plane n . p <= d; the points where the
/// plane cuts it go into `cut`.
inline void ClipPolygon(const std::vector<P3>& in, P3 n, float d, std::vector<P3>& out, std::vector<P3>& cut)
{
    out.clear();
    const size_t count = in.size();
    for (size_t i = 0; i < count; ++i)
    {
        const P3 a = in[i], b = in[(i + 1) % count];
        const float da = Dot(n, a) - d, db = Dot(n, b) - d;
        if (da <= 0.0f) out.push_back(a);
        if ((da < 0.0f && db > 0.0f) || (da > 0.0f && db < 0.0f))
        {
            const P3 p = a + (b - a) * (da / (da - db));
            out.push_back(p);
            cut.push_back(p);
        }
        else if (da == 0.0f)
            cut.push_back(a);
    }
}

inline void OrderRound(std::vector<P3>& pts, P3 n)
{
    P3 mid;
    for (const P3& p : pts) mid = mid + p;
    mid = mid * (1.0f / float(pts.size()));
    const P3 u = Normalized(Cross(std::fabs(n.y) < 0.9f ? P3{0, 1, 0} : P3{1, 0, 0}, n));
    const P3 v = Cross(n, u);
    std::sort(pts.begin(), pts.end(), [&](const P3& a, const P3& b)
    {
        return std::atan2(Dot(a - mid, v), Dot(a - mid, u)) < std::atan2(Dot(b - mid, v), Dot(b - mid, u));
    });
}

inline void Dedupe(std::vector<P3>& pts, float eps)
{
    std::vector<P3> kept;
    for (const P3& p : pts)
    {
        bool have = false;
        for (const P3& k : kept)
            if (std::fabs(k.x - p.x) < eps && std::fabs(k.y - p.y) < eps && std::fabs(k.z - p.z) < eps)
            {
                have = true;
                break;
            }
        if (!have) kept.push_back(p);
    }
    pts.swap(kept);
}

/// Cuts the cell with the plane n . p <= d; the cut is a new face towards `neighbour`.
inline void ClipCell(std::vector<Face>& faces, P3 n, float d, int neighbour)
{
    bool any = false;
    for (const Face& f : faces)
        for (const P3& p : f.pts)
            if (Dot(n, p) - d > 1e-6f)
            {
                any = true;
                break;
            }
    if (!any) return;
    std::vector<Face> kept;
    std::vector<P3> cut, clipped;
    for (Face& f : faces)
    {
        ClipPolygon(f.pts, n, d, clipped, cut);
        Dedupe(clipped, 2e-5f);
        if (clipped.size() < 3) continue;
        f.pts = clipped;
        kept.push_back(std::move(f));
    }
    Dedupe(cut, 2e-5f);
    if (cut.size() >= 3)
    {
        OrderRound(cut, n);
        Face cap;
        cap.pts = cut;
        cap.n = n;
        cap.d = d;
        cap.neighbour = neighbour;
        kept.push_back(std::move(cap));
    }
    faces.swap(kept);
}

inline float PolygonArea(const std::vector<P3>& pts)
{
    P3 sum;
    for (size_t i = 1; i + 1 < pts.size(); ++i) sum = sum + Cross(pts[i] - pts[0], pts[i + 1] - pts[0]);
    return 0.5f * Length(sum);
}

/// Fills in a cell's corners, bounds, volume and centre of mass from its faces.
inline void Finish(Cell& cell)
{
    // slivers of faces are of no use to anyone
    cell.faces.erase(std::remove_if(cell.faces.begin(), cell.faces.end(),
                                    [](const Face& f) { return Detail::PolygonArea(f.pts) < 1e-6f; }),
                     cell.faces.end());
    for (const Face& f : cell.faces)
        for (const P3& q : f.pts) cell.corners.push_back(q);
    Detail::Dedupe(cell.corners, 1e-4f);
    P3 middle;
    for (const P3& q : cell.corners) middle = middle + q;
    if (!cell.corners.empty()) middle = middle * (1.0f / float(cell.corners.size()));
    cell.lo = cell.hi = cell.corners.empty() ? cell.seed : cell.corners[0];
    for (const P3& q : cell.corners)
    {
        cell.lo = {std::min(cell.lo.x, q.x), std::min(cell.lo.y, q.y), std::min(cell.lo.z, q.z)};
        cell.hi = {std::max(cell.hi.x, q.x), std::max(cell.hi.y, q.y), std::max(cell.hi.z, q.z)};
    }
    // volume and centre of mass: the pyramids from the middle to each face
    P3 weighted;
    float volume = 0.0f;
    for (const Face& f : cell.faces)
        for (size_t k = 1; k + 1 < f.pts.size(); ++k)
        {
            const P3 a = f.pts[0] - middle, b = f.pts[k] - middle, c = f.pts[k + 1] - middle;
            const float v = std::fabs(Dot(a, Cross(b, c))) / 6.0f;
            volume += v;
            weighted = weighted + (a + b + c) * (0.25f * v);
        }
    cell.volume = volume;
    cell.centre = volume > 1e-9f ? middle + weighted * (1.0f / volume) : middle;
}
} // namespace Detail

/// How deep a point lies under the pillar's nearest side (the top counts, the foot does not: the
/// pillar stands in the ground).
inline float Depth(const Params& p, P3 at)
{
    return std::min({p.halfX - std::fabs(at.x), p.halfZ - std::fabs(at.z), p.height - at.y});
}

inline Pillar Build(const Params& params)
{
    Pillar pillar;
    pillar.params = params;
    const Params& p = params;
    // the bars: a ring `barInset` under the surface
    {
        const int n = std::max(p.barsPerSide, 2);
        const float bx = p.halfX - p.barInset, bz = p.halfZ - p.barInset;
        for (int i = 0; i < n; ++i)
        {
            const float t = float(i) / float(n - 1) * 2.0f - 1.0f;
            pillar.bars.push_back({t * bx, -bz});
            pillar.bars.push_back({t * bx, bz});
            if (i > 0 && i + 1 < n)
            {
                pillar.bars.push_back({-bx, t * bz});
                pillar.bars.push_back({bx, t * bz});
            }
        }
    }
    // the middles of the pieces: darts thrown into the box, each kept if it is far enough from every
    // one before it -- and "far enough" is little under the surface and much in the core
    std::vector<P3> seeds;
    std::vector<float> reach;
    const int darts = 60000;
    for (int i = 0; i < darts; ++i)
    {
        const P3 c{(Hash(p.seed, uint32_t(i * 3 + 1)) * 2.0f - 1.0f) * p.halfX, Hash(p.seed, uint32_t(i * 3 + 2)) * p.height,
                   (Hash(p.seed, uint32_t(i * 3 + 3)) * 2.0f - 1.0f) * p.halfZ};
        const float depth = Depth(p, c);
        const float t = std::clamp((depth - p.shell * 0.6f) / (p.shell * 1.2f), 0.0f, 1.0f);
        // no two alike: each piece has its own size as well
        const float own = 0.8f + 0.45f * Hash(p.seed ^ 0x51ed270bu, uint32_t(i));
        const float need = (p.coverSpacing + (p.coreSpacing - p.coverSpacing) * t) * own;
        bool clear = true;
        for (size_t k = 0; k < seeds.size(); ++k)
        {
            const float gap = std::min(need, reach[k]);
            const P3 d = seeds[k] - c;
            if (Dot(d, d) < gap * gap)
            {
                clear = false;
                break;
            }
        }
        if (!clear) continue;
        seeds.push_back(c);
        reach.push_back(need);
    }
    const int count = int(seeds.size());
    pillar.cells.resize(size_t(count));
    for (int i = 0; i < count; ++i)
    {
        Cell& cell = pillar.cells[size_t(i)];
        cell.seed = seeds[size_t(i)];
        // the box
        const float x0 = -p.halfX, x1 = p.halfX, z0 = -p.halfZ, z1 = p.halfZ, y0 = 0.0f, y1 = p.height;
        const auto quad = [&](P3 a, P3 b, P3 c, P3 d, P3 n, float dist, int side)
        {
            Face f;
            f.pts = {a, b, c, d};
            f.n = n;
            f.d = dist;
            f.side = side;
            cell.faces.push_back(std::move(f));
        };
        quad({x0, y0, z0}, {x0, y0, z1}, {x0, y1, z1}, {x0, y1, z0}, {-1, 0, 0}, p.halfX, SideMinusX);
        quad({x1, y0, z0}, {x1, y1, z0}, {x1, y1, z1}, {x1, y0, z1}, {1, 0, 0}, p.halfX, SidePlusX);
        quad({x0, y0, z0}, {x0, y1, z0}, {x1, y1, z0}, {x1, y0, z0}, {0, 0, -1}, p.halfZ, SideMinusZ);
        quad({x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}, {0, 0, 1}, p.halfZ, SidePlusZ);
        quad({x0, y0, z0}, {x1, y0, z0}, {x1, y0, z1}, {x0, y0, z1}, {0, -1, 0}, 0.0f, SideBottom);
        quad({x0, y1, z0}, {x0, y1, z1}, {x1, y1, z1}, {x1, y1, z0}, {0, 1, 0}, p.height, SideTop);
        // nearest first: after a few cuts the far ones no longer touch the cell
        std::vector<std::pair<float, int>> others;
        for (int j = 0; j < count; ++j)
        {
            if (j == i) continue;
            const P3 d = seeds[size_t(j)] - cell.seed;
            others.push_back({Dot(d, d), j});
        }
        std::sort(others.begin(), others.end());
        for (const auto& [dist2, j] : others)
        {
            // a seed more than twice as far as the cell's farthest corner cannot cut it
            float far2 = 0.0f;
            for (const Face& f : cell.faces)
                for (const P3& q : f.pts) far2 = std::max(far2, Dot(q - cell.seed, q - cell.seed));
            if (dist2 > 4.0f * far2) break;
            const P3 n = Normalized(seeds[size_t(j)] - cell.seed);
            const P3 mid = (seeds[size_t(j)] + cell.seed) * 0.5f;
            Detail::ClipCell(cell.faces, n, Dot(n, mid), j);
        }
        Detail::Finish(cell);
        for (const Face& f : cell.faces)
            if (f.neighbour < 0)
            {
                if (f.side == SideBottom)
                    cell.grounded = true;
                else
                    cell.outside = true;
            }
        // a bar through it: the upright line (x, z) inside every face's plane somewhere along y
        for (const auto& bar : pillar.bars)
        {
            float lo = 0.0f, hi = p.height;
            for (const Face& f : cell.faces)
            {
                const float base = f.n.x * bar[0] + f.n.z * bar[1] - f.d;
                if (std::fabs(f.n.y) < 1e-6f)
                {
                    if (base > 0.0f) lo = hi + 1.0f;
                }
                else if (f.n.y > 0.0f)
                    hi = std::min(hi, -base / f.n.y);
                else
                    lo = std::max(lo, -base / f.n.y);
            }
            // a bar that only grazes a corner holds nothing
            if (hi - lo > 0.22f)
            {
                cell.tied = true;
                break;
            }
        }
    }
    return pillar;
}

/// Which of the pieces still in place (`held`) are held up. A piece that is not falls.
inline void Supported(const Pillar& pillar, const std::vector<uint8_t>& held, std::vector<uint8_t>& supported)
{
    const size_t count = pillar.cells.size();
    supported.assign(count, 0);
    for (size_t i = 0; i < count; ++i)
        if (held[i] && (pillar.cells[i].grounded || pillar.cells[i].tied)) supported[i] = 1;
    bool changed = true;
    while (changed)
    {
        changed = false;
        for (size_t i = 0; i < count; ++i)
        {
            if (!held[i] || supported[i]) continue;
            const Cell& cell = pillar.cells[i];
            bool stands = false;
            // the sides it is gripped from
            P3 grip[8];
            int grips = 0;
            for (const Face& f : cell.faces)
            {
                if (f.neighbour < 0 || !supported[size_t(f.neighbour)]) continue;
                if (f.n.y < -0.4f)
                {
                    stands = true; // it stands on that one
                    break;
                }
                if (f.n.y < 0.4f && grips < 8) grip[grips++] = Normalized({f.n.x, 0.0f, f.n.z});
            }
            if (!stands)
                for (int a = 0; a < grips && !stands; ++a)
                    for (int b = a + 1; b < grips; ++b)
                        if (Dot(grip[a], grip[b]) < -0.75f)
                        {
                            stands = true; // wedged between two
                            break;
                        }
            if (stands)
            {
                supported[i] = 1;
                changed = true;
            }
        }
    }
}

/// Where a ray enters one convex piece: false when it misses it within `maxT`. `normal` is the
/// outward normal of the face it enters through (against the ray when it starts inside).
inline bool RayConvex(const Cell& cell, P3 origin, P3 dir, float maxT, float& tHit, P3& normal)
{
    float enter = 0.0f, leave = maxT;
    P3 n = dir * -1.0f;
    for (const Face& f : cell.faces)
    {
        const float along = Dot(f.n, dir), off = Dot(f.n, origin) - f.d;
        if (std::fabs(along) < 1e-9f)
        {
            if (off > 0.0f) return false;
            continue;
        }
        const float t = -off / along;
        if (along < 0.0f)
        {
            if (t > enter)
            {
                enter = t;
                n = f.n;
            }
        }
        else
            leave = std::min(leave, t);
        if (enter > leave) return false;
    }
    if (enter >= maxT) return false;
    tHit = enter;
    normal = n;
    return true;
}

/// The first piece still in place that a ray strikes: its index (or -1), how far along, and the
/// face's outward normal there.
inline int RayCell(const Pillar& pillar, const std::vector<uint8_t>& held, P3 origin, P3 dir, float maxT, float& tHit,
                   P3& normal)
{
    int best = -1;
    float bestT = maxT;
    for (size_t i = 0; i < pillar.cells.size(); ++i)
    {
        if (!held[i]) continue;
        float t = 0.0f;
        P3 n;
        if (!RayConvex(pillar.cells[i], origin, dir, bestT, t, n)) continue;
        best = int(i);
        bestT = t;
        normal = n;
    }
    tHit = bestT;
    return best;
}

/// FRACTURE-003 (owner, 2026-11-14: a rifle must not knock out a block the size of a football -- small
/// arms take small pieces, heavy calibres big ones): one block cut again, into fragments about
/// `spacing` apart, at most `maxPieces` of them. A fragment's face is a break towards a sibling
/// (`neighbour` >= 0, an index into the result), a part of the pillar's outside (`neighbour` -1, with
/// its `side`), or a part of the block's own break towards the block beyond (`neighbour` = -2 - that
/// block's index). The fragments fill the block exactly.
inline std::vector<Cell> Subdivide(const Cell& block, float spacing, int maxPieces, uint32_t seed)
{
    std::vector<P3> seeds;
    const P3 size = block.hi - block.lo;
    for (int i = 0; i < 3000 && int(seeds.size()) < maxPieces; ++i)
    {
        const P3 c{block.lo.x + Hash(seed, uint32_t(i * 3 + 1)) * size.x, block.lo.y + Hash(seed, uint32_t(i * 3 + 2)) * size.y,
                   block.lo.z + Hash(seed, uint32_t(i * 3 + 3)) * size.z};
        bool inside = true;
        for (const Face& f : block.faces)
            if (Dot(f.n, c) - f.d > -0.012f)
            {
                inside = false;
                break;
            }
        if (!inside) continue;
        bool clear = true;
        for (const P3& other : seeds)
            if (Dot(other - c, other - c) < spacing * spacing)
            {
                clear = false;
                break;
            }
        if (clear) seeds.push_back(c);
    }
    std::vector<Cell> out;
    if (seeds.size() < 2)
    {
        // too small to cut: the block is its own only fragment
        Cell whole = block;
        for (Face& f : whole.faces)
            if (f.neighbour >= 0) f.neighbour = -2 - f.neighbour;
        out.push_back(std::move(whole));
        return out;
    }
    out.resize(seeds.size());
    for (size_t i = 0; i < seeds.size(); ++i)
    {
        Cell& cell = out[i];
        cell.seed = seeds[i];
        cell.faces = block.faces;
        for (Face& f : cell.faces)
            if (f.neighbour >= 0) f.neighbour = -2 - f.neighbour;
        for (size_t j = 0; j < seeds.size(); ++j)
        {
            if (j == i) continue;
            const P3 n = Normalized(seeds[j] - cell.seed);
            const P3 mid = (seeds[j] + cell.seed) * 0.5f;
            Detail::ClipCell(cell.faces, n, Dot(n, mid), int(j));
        }
        Detail::Finish(cell);
        cell.tied = block.tied;
        cell.grounded = block.grounded;
        for (const Face& f : cell.faces)
            if (f.neighbour == -1 && f.side != SideBottom) cell.outside = true;
    }
    return out;
}

// ---- what the concrete looks like -------------------------------------------------------------------
namespace Detail
{
inline float Lattice(int x, int y, uint32_t seed) { return Hash(seed, uint32_t(x) * 73856093u ^ uint32_t(y) * 19349663u); }
/// Smooth noise 0..1 that repeats every `period` cells.
inline float Noise(float x, float y, int period, uint32_t seed)
{
    const float fx = std::floor(x), fy = std::floor(y);
    const int x0 = ((int(fx) % period) + period) % period, y0 = ((int(fy) % period) + period) % period;
    const int x1 = (x0 + 1) % period, y1 = (y0 + 1) % period;
    float tx = x - fx, ty = y - fy;
    tx = tx * tx * (3.0f - 2.0f * tx);
    ty = ty * ty * (3.0f - 2.0f * ty);
    const float a = Lattice(x0, y0, seed), b = Lattice(x1, y0, seed), c = Lattice(x0, y1, seed), d = Lattice(x1, y1, seed);
    return (a + (b - a) * tx) * (1.0f - ty) + (c + (d - c) * tx) * ty;
}
/// Several octaves of it, 0..1. `x`, `y` in cells of the coarsest octave, which repeats every `period`.
inline float Cloud(float x, float y, int period, int octaves, uint32_t seed)
{
    float sum = 0.0f, weight = 0.0f, amp = 1.0f;
    for (int o = 0; o < octaves; ++o)
    {
        sum += amp * Noise(x, y, period, seed + uint32_t(o) * 101u);
        weight += amp;
        amp *= 0.5f;
        x *= 2.0f;
        y *= 2.0f;
        period *= 2;
    }
    return sum / weight;
}
inline void Put(std::vector<uint8_t>& px, size_t o, float r, float g, float b)
{
    px[o] = uint8_t(std::lround(255.0f * std::clamp(r, 0.0f, 1.0f)));
    px[o + 1] = uint8_t(std::lround(255.0f * std::clamp(g, 0.0f, 1.0f)));
    px[o + 2] = uint8_t(std::lround(255.0f * std::clamp(b, 0.0f, 1.0f)));
    px[o + 3] = 255;
}
} // namespace Detail

/// One side of the pillar, foot at the bottom row: cast concrete as the reference shows it -- grey,
/// cloudy with paler and darker patches, the joints of the formwork boards, streaks the rain has
/// run down from the top, pores, and dirt at the foot. RGBA, opaque, `width` x `height`.
inline void ConcreteFace(int width, int height, float sideMetres, float heightMetres, std::vector<uint8_t>& px)
{
    px.assign(size_t(width) * size_t(height) * 4, 255);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            const float u = (float(x) + 0.5f) / float(width), v = (float(y) + 0.5f) / float(height);
            const float mx = u * sideMetres, my = (1.0f - v) * heightMetres; // metres across, metres above the foot
            // the cast: large clouds, and a finer mottling over them
            const float cloud = Detail::Cloud(mx * 1.6f, my * 1.6f, 256, 5, 11u);
            const float mottle = Detail::Cloud(mx * 9.0f, my * 9.0f, 256, 4, 23u);
            float tone = 0.50f + 0.22f * (cloud - 0.5f) + 0.12f * (mottle - 0.5f);
            // pale patches where the cement skin has come off, ragged at the edge
            const float patch = Detail::Cloud(mx * 2.2f + 9.0f, my * 1.5f, 256, 5, 37u);
            tone += 0.13f * std::clamp((patch - 0.56f) / 0.1f, 0.0f, 1.0f);
            // the boards of the formwork: a joint every 0.9 m, and the faint grain of the boards along it
            const float board = std::fmod(my + 0.25f, 0.9f);
            if (board < 0.009f) tone -= 0.07f;
            tone += 0.03f * (Detail::Noise(mx * 3.0f, my * 70.0f, 512, 51u) - 0.5f);
            // streaks from the top: darker, narrow, fading on the way down
            const float streak = Detail::Noise(mx * 14.0f, 0.5f, 64, 61u);
            if (streak > 0.6f)
            {
                const float reach = 0.6f + 2.2f * Detail::Noise(mx * 14.0f, 7.5f, 64, 67u);
                const float down = heightMetres - my;
                if (down < reach) tone -= 0.13f * (streak - 0.6f) / 0.4f * (1.0f - down / reach);
            }
            // dirt and damp at the foot
            if (my < 0.6f) tone -= 0.16f * (1.0f - my / 0.6f) * (0.4f + Detail::Cloud(mx * 6.0f, my * 6.0f, 256, 3, 71u));
            // pores: small dark pits, a few larger blowholes
            const float pore = Detail::Lattice(x, y, 83u);
            if (pore > 0.9965f) tone -= 0.22f;
            const float hole = Detail::Lattice(x / 2, y / 2, 89u);
            if (hole > 0.9992f) tone -= 0.28f;
            // grain
            tone += 0.05f * (Detail::Lattice(x, y, 97u) - 0.5f);
            Detail::Put(px, size_t(y * width + x) * 4, tone * 1.0f, tone * 0.995f, tone * 0.97f);
        }
}

/// The break: what the inside of the concrete looks like -- paler than the weathered face, rough,
/// with the stones of the aggregate showing as darker and lighter spots. Tiles.
inline void ConcreteBreak(int size, std::vector<uint8_t>& px)
{
    px.assign(size_t(size) * size_t(size) * 4, 255);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            const float u = (float(x) + 0.5f) / float(size), v = (float(y) + 0.5f) / float(size);
            // (r25: at 0.46 the craters read as unlit holes; freshly broken concrete is paler than that)
            float tone = 0.56f + 0.16f * (Detail::Cloud(u * 4.0f, v * 4.0f, 4, 5, 131u) - 0.5f);
            // the aggregate: the cell of the nearest stone decides its shade
            const float cells = 36.0f;
            const float cx = u * cells, cy = v * cells;
            float nearest = 9.0f, shade = 0.5f;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                {
                    const int gx = int(std::floor(cx)) + i, gy = int(std::floor(cy)) + j;
                    const int wx = ((gx % int(cells)) + int(cells)) % int(cells), wy = ((gy % int(cells)) + int(cells)) % int(cells);
                    const float px0 = float(gx) + Detail::Lattice(wx, wy, 137u), py0 = float(gy) + Detail::Lattice(wx, wy, 139u);
                    const float d = (px0 - cx) * (px0 - cx) + (py0 - cy) * (py0 - cy);
                    if (d < nearest)
                    {
                        nearest = d;
                        shade = Detail::Lattice(wx, wy, 149u);
                    }
                }
            const float stone = std::sqrt(nearest);
            // not every cell has a stone, and no two stones are of a size
            const float girth = 0.16f + 0.26f * std::fmod(shade * 7.31f, 1.0f);
            if (shade > 0.45f && stone < girth) tone += (shade - 0.7f) * 0.5f;
            else if (stone > 0.5f) tone -= 0.07f; // the paste between the stones lies a little deeper
            tone += 0.13f * (Detail::Lattice(x, y, 151u) - 0.5f);
            // fresh concrete is a warm grey, not the blue-white the first version had
            Detail::Put(px, size_t(y * size + x) * 4, tone * 1.0f, tone * 0.975f, tone * 0.93f);
        }
}

// ---- FRACTURE-CALIBER (owner, 2026-11-25: the classes "aus dem echten Leben", by the real calibre in mm
// instead of the config's `hit`; a larger calibre takes small AND larger pieces, and from a certain calibre
// several small ones a round) -------------------------------------------------------------------------------
//
// What a round does to the pillar goes by its weapon class, and the class by the real cartridge: the ammo's
// class name is looked up in AmmoCalibres (the CWA names), else read from the name itself (`Bullet9x19`,
// `Bullet7_62x39`, `Bullet14_5`, `Bullet4x23` = four barrels of 23 mm), else -- a name that says nothing --
// the old rule by `hit` (WeaponByHit). POSEIDON_PILLAR_CALIBER_MM=0 in BreakablePillar.cpp goes back to the
// old rule for every round, and to the old way of breaking pieces out.
enum class Weapon : int
{
    Pistol = 0,     // 9 mm and the like: pistol cartridges (case under 30 mm), shotgun pellets
    Rifle = 1,      // 5.45 / 5.56 / 7.62 rifle rounds
    MachineGun = 2, // 7.62 machine-gun ammunition (PK, M60)
    HeavyMG = 3,    // 12.7 / 14.5 mm
    Cannon = 4,     // 20 - 30 mm automatic cannon
    Shell = 5,      // 40 mm and more: shells, rockets, grenades (the explosive ones act through their blast)
};
inline constexpr int WeaponCount = 6;
inline const char* WeaponName(Weapon w)
{
    static constexpr const char* names[WeaponCount] = {"pistol", "rifle", "machine gun", "heavy MG", "cannon", "shell"};
    const int i = int(w);
    return i >= 0 && i < WeaponCount ? names[i] : "?";
}

struct AmmoCalibre
{
    const char* name; // CfgAmmo class, compared without regard to case
    float mm;         // the real calibre
    Weapon weapon;
};
// The CWA ammunition (engine/Poseidon/Network/NetworkMsg.cpp's name table, docs/ballistics/README.md).
// W / E / G: the West, East and resistance versions of one round.
inline constexpr AmmoCalibre AmmoCalibres[] = {
    // rifles
    {"BulletSingle", 5.56f, Weapon::Rifle},     // M16, 5.56x45
    {"BulletBurst", 5.56f, Weapon::Rifle},
    {"BulletFullAuto", 5.56f, Weapon::Rifle},
    {"BulletSingleW", 5.56f, Weapon::Rifle},    // M16A2
    {"BulletBurstW", 5.56f, Weapon::Rifle},
    {"BulletFullAutoW", 5.56f, Weapon::Rifle},
    {"BulletSingleE", 5.45f, Weapon::Rifle},    // AK-74, 5.45x39
    {"BulletBurstE", 5.45f, Weapon::Rifle},
    {"BulletFullAutoE", 5.45f, Weapon::Rifle},
    {"BulletSingleG", 7.62f, Weapon::Rifle},    // AK-47 / vz. 58, 7.62x39
    {"BulletBurstG", 7.62f, Weapon::Rifle},
    {"BulletFullAutoG", 7.62f, Weapon::Rifle},
    {"BulletSniper", 7.62f, Weapon::Rifle},     // M21 / SVD, 7.62x51 / 7.62x54R
    // machine guns
    {"Bullet7_6", 7.62f, Weapon::MachineGun},   // PK, 7.62x54R
    {"Bullet7_6W", 7.62f, Weapon::MachineGun},  // M60, 7.62x51
    {"Bullet7_6E", 7.62f, Weapon::MachineGun},
    {"Bullet7_6G", 7.62f, Weapon::MachineGun},
    {"Bullet12_7", 12.7f, Weapon::HeavyMG},     // M2 / DShK / NSV
    {"Bullet12_7W", 12.7f, Weapon::HeavyMG},
    {"Bullet12_7E", 12.7f, Weapon::HeavyMG},
    {"Bullet12_7G", 12.7f, Weapon::HeavyMG},
    {"Bullet14_5", 14.5f, Weapon::HeavyMG},     // KPV
    // automatic cannon (CWA's Bullet4x20 is the four-barrelled 20 mm, Bullet4x23 the ZSU-23-4)
    {"Bullet4x20", 20.0f, Weapon::Cannon},
    {"Bullet4x23", 23.0f, Weapon::Cannon},
    {"Bullet30", 30.0f, Weapon::Cannon},        // 2A42 / GAU-8
    // shotgun (Kozlice, 12 gauge = 18.5 mm bore): the slug a soft lead rifle-class round, the shot pellets
    {"KozliceBall", 18.5f, Weapon::Rifle},
    {"KozliceShell", 18.5f, Weapon::Pistol},
    // shells, rockets, grenades
    {"Grenade", 40.0f, Weapon::Shell},
    {"Rocket57", 57.0f, Weapon::Shell},
    {"LAW", 66.0f, Weapon::Shell},
    {"Shell73", 73.0f, Weapon::Shell},
    {"Heat73", 73.0f, Weapon::Shell},
    {"RPG", 85.0f, Weapon::Shell},
    {"Shell105", 105.0f, Weapon::Shell},
    {"Heat105", 105.0f, Weapon::Shell},
    {"Shell120", 120.0f, Weapon::Shell},
    {"Heat120", 120.0f, Weapon::Shell},
    {"AT3", 125.0f, Weapon::Shell},
    {"Shell125", 125.0f, Weapon::Shell},
    {"Heat125", 125.0f, Weapon::Shell},
    {"Zuni", 127.0f, Weapon::Shell},
    {"Hellfire", 178.0f, Weapon::Shell},
};

/// The rule before FRACTURE-CALIBER, by the config's `hit` alone (pistols under 7, BulletSingle 9,
/// Bullet7_6 8, Bullet12_7 13; solid shot 60 and more).
inline Weapon WeaponByHit(float hit)
{
    if (!(hit >= 7.0f)) return Weapon::Pistol;
    if (hit < 9.5f) return Weapon::Rifle;
    if (hit < 12.0f) return Weapon::MachineGun;
    return hit < 60.0f ? Weapon::HeavyMG : Weapon::Shell;
}
/// The class of a calibre: `caseMm` the cartridge's case length when known (0 if not) -- a case under 30 mm
/// is a pistol's, whatever the bore (7.62x25 Tokarev, 9x19).
inline Weapon WeaponByMm(float mm, float caseMm = 0.0f)
{
    if (mm < 11.5f && caseMm > 0.0f && caseMm < 30.0f) return Weapon::Pistol;
    if (mm < 8.0f) return Weapon::Rifle;
    if (mm < 11.5f) return caseMm >= 30.0f ? Weapon::Rifle : Weapon::Pistol; // 9 mm / .45 without a case: a pistol
    if (mm < 16.0f) return Weapon::HeavyMG;
    if (mm < 36.0f) return Weapon::Cannon;
    return Weapon::Shell;
}

namespace Detail
{
inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? char(c - 'A' + 'a') : c; }
inline bool SameName(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b)
        if (Lower(*a) != Lower(*b)) return false;
    return *a == *b;
}
inline bool Contains(const char* text, const char* word)
{
    for (const char* t = text; *t; ++t)
    {
        const char *x = t, *w = word;
        while (*x && *w && Lower(*x) == Lower(*w)) ++x, ++w;
        if (!*w) return true;
    }
    return false;
}
inline bool Digit(char c) { return c >= '0' && c <= '9'; }
/// A number at `p` written as the config names do: `7_62`, `7.62`, `12_7`, `30`. Advances `p`.
inline float Number(const char*& p)
{
    float v = 0.0f;
    while (Digit(*p)) v = v * 10.0f + float(*p++ - '0');
    if ((*p == '_' || *p == '.') && Digit(p[1]))
    {
        ++p;
        float scale = 0.1f;
        while (Digit(*p))
        {
            v += scale * float(*p++ - '0');
            scale *= 0.1f;
        }
    }
    return v;
}
} // namespace Detail

struct Calibre
{
    float mm = 0.0f; // 0: not known (the class then came from `hit`)
    Weapon weapon = Weapon::Pistol;
    enum class From : int
    {
        Table,
        Name,
        Hit,
    } from = From::Hit;
};
inline const char* CalibreSource(Calibre::From f)
{
    return f == Calibre::From::Table ? "table" : f == Calibre::From::Name ? "name" : "hit";
}

/// The calibre a class name spells, if any: the first `AxB` (bore x case, or barrels x bore when A is under
/// 5: `4x23`) or the first bare number from 4 to 200 (`Bullet14_5`, `Shell100`).
inline bool CalibreFromName(const char* name, float& mm, Weapon& weapon)
{
    if (!name) return false;
    for (const char* p = name; *p; ++p)
    {
        if (!Detail::Digit(*p) || (p != name && Detail::Digit(p[-1]))) continue;
        const char* q = p;
        const float a = Detail::Number(q);
        if ((*q == 'x' || *q == 'X') && Detail::Digit(q[1]))
        {
            ++q;
            const float b = Detail::Number(q);
            if (a > 0.0f && a < 5.0f && b >= 4.0f && b <= 200.0f)
            {
                mm = b;
                weapon = WeaponByMm(b);
                return true;
            }
            if (a >= 4.0f && a <= 200.0f)
            {
                mm = a;
                weapon = WeaponByMm(a, b);
                return true;
            }
        }
        else if (a >= 4.0f && a <= 200.0f)
        {
            mm = a;
            weapon = WeaponByMm(a);
            return true;
        }
        p = q - 1;
    }
    // pistols whose ammo name carries no number
    static constexpr struct
    {
        const char* word;
        float mm;
    } pistols[] = {{"tokarev", 7.62f}, {"skorpion", 7.65f}, {"makarov", 9.0f}, {"beretta", 9.0f}, {"glock", 9.0f},
                   {"cz75", 9.0f},     {"uzi", 9.0f},       {"pistol", 9.0f}};
    for (const auto& w : pistols)
        if (Detail::Contains(name, w.word))
        {
            mm = w.mm;
            weapon = Weapon::Pistol;
            return true;
        }
    return false;
}

/// The calibre and class of a round: by its CfgAmmo class name, else by its `hit`.
inline Calibre CalibreOf(const char* ammo, float hit)
{
    Calibre c;
    if (ammo && *ammo)
    {
        for (const AmmoCalibre& a : AmmoCalibres)
            if (Detail::SameName(ammo, a.name))
            {
                c.mm = a.mm;
                c.weapon = a.weapon;
                c.from = Calibre::From::Table;
                return c;
            }
        if (CalibreFromName(ammo, c.mm, c.weapon))
        {
            c.from = Calibre::From::Name;
            return c;
        }
    }
    c.mm = 0.0f;
    c.weapon = WeaponByHit(hit);
    c.from = Calibre::From::Hit;
    return c;
}

/// What one round of a class breaks out of the pillar, without cutting the blocks any further than
/// Subdivide already does (a block's fragments are 8 - 14 cm, the blocks 20 - 50 cm):
struct Yield
{
    int smallMin = 0, smallMax = 0; // fragments of the struck block, nearest the strike first
    float moreChance = 0.0f;        // each fragment above smallMin comes with this chance
    float largeChance = 0.0f;       // a whole neighbouring block (one with a face outside) comes too
    bool wholeBlock = false;        // the struck block leaves whole (what is left of it, if it was cut)
    int neighbourSplinters = 0;     // and one fragment off each of up to this many neighbours
    bool carve = false;             // solid shot: everything within reach (BreakablePillar's Carve)
    bool landingDust = false;       // its pieces raise a puff of dust where they land (P6)
    float push = 1.0f;              // how hard the fragments are thrown out (BreakablePillar's KnockFragment)
};
inline constexpr float HeavyFromMm = 12.7f; // from here up a round counts as heavy (landing dust, P6)
inline constexpr Yield PistolYield{1, 1, 0.0f, 0.0f, false, 0, false, false, 0.6f};     // <= 9 mm: one small fragment
inline constexpr Yield RifleYield{1, 2, 0.3f, 0.0f, false, 0, false, false, 0.9f};      // 5.45 - 7.62: one, now and then two
inline constexpr Yield MachineGunYield{1, 2, 0.6f, 0.0f, false, 0, false, false, 1.2f}; // 7.62 MG: one, more often two
inline constexpr Yield HeavyMGYield{3, 5, 0.5f, 0.35f, false, 0, false, true, 1.4f};    // 12.7 - 14.5: 3-5, and a block
inline constexpr Yield CannonYield{0, 0, 0.0f, 0.0f, true, 4, false, true, 1.0f};       // 20 - 30: the block, splinters round it
inline constexpr Yield ShellYield{0, 0, 0.0f, 0.0f, false, 0, true, true, 1.0f};        // >= 40 mm solid shot
inline const Yield& YieldOf(Weapon w)
{
    switch (w)
    {
    case Weapon::Pistol: return PistolYield;
    case Weapon::Rifle: return RifleYield;
    case Weapon::MachineGun: return MachineGunYield;
    case Weapon::HeavyMG: return HeavyMGYield;
    case Weapon::Cannon: return CannonYield;
    default: return ShellYield;
    }
}
/// How many fragments of the struck block a round takes; `roll(n)` a number in [0, 1) for the n-th draw.
template <class Roll> int SmallCount(const Yield& y, Roll&& roll)
{
    int n = y.smallMin;
    while (n < y.smallMax && roll(n) < y.moreChance) ++n;
    return n;
}
} // namespace Poseidon::PillarFracture
