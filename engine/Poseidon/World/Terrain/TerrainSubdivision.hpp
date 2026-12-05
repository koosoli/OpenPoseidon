#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace Poseidon
{
// A float heightfield at this limit is 256 MiB, within Jimbo's single-allocation
// ceiling and wgpu's requested 2D texture limit. This caps refinement, not metres.
constexpr int MaxRefinedTerrainRange = 8192;

inline int BoundedTerrainSubdivision(int landRange, int requestedLog)
{
    if (landRange <= 0)
        return 0;
    int maxLog = 0;
    while (landRange <= MaxRefinedTerrainRange / 2)
    {
        landRange *= 2;
        ++maxLog;
    }
    return std::clamp(requestedLog, 0, maxLog);
}

// TERRAIN-HIRES (docs/handover/TERRAIN-HIRES.md): the retail subdivision leaves land cells that are below
// Subdivision.minY (the whole coast), flat, forest or water as PLANAR 50 m triangles -- the "huge polygons" on
// Everon's coast. With this on, those cells take the same C1 four-point subdivision as the rest (without the
// fractal noise), the waterline is clamped so no point changes side of sea level, and the refinement is at
// least 12.5 m on a 50 m land grid. It changes the PHYSICS heightfield (SurfaceY): units, vehicles, AI, roads
// and the renderer all stand on the same smooth ground; objects are re-seated by MakeObjectsTerrainRelative /
// Absolute around the subdivision. Cells holding a house stay planar, as retail. Default ON;
// WGR_TERRAIN_HIRES=0 = the retail subdivision exactly.
inline bool TerrainHiresEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_TERRAIN_HIRES");
        return v == nullptr || !(v[0] == '0' && v[1] == '\0');
    }();
    return on;
}
// The coarsest refinement TERRAIN-HIRES accepts, metres.
constexpr float TerrainHiresMaxGrid = 12.5f;

// TERRAIN-RELIEF (docs/handover/TERRAIN-HIRES.md): real small-scale relief written into the subdivided
// heightfield itself -- the SAME heights for SurfaceY / AI / vehicles and the renderer. Deterministic: a pure
// function of world position (multiplayer-safe, seamless across cells). Default ON with TERRAIN-HIRES;
// WGR_TERRAIN_RELIEF=0 = off. Applied by Landscape::ApplyTerrainRelief after the subdivision.
inline bool TerrainReliefEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_TERRAIN_RELIEF");
        return TerrainHiresEnabled() && (v == nullptr || !(v[0] == '0' && v[1] == '\0'));
    }();
    return on;
}
// The relief needs at least a 6.25 m heightfield to carry its 12.5 m octave. Owner 2026-11-09: 3.125 m by default
// (rounder terrain up close); WGR_TERRAIN_GRID_M=6.25 restores the previous grid. Clamped to 3.125..12.5 m.
inline float TerrainReliefMaxGrid()
{
    static const float grid = []
    {
        const char* v = std::getenv("WGR_TERRAIN_GRID_M");
        const float g = v != nullptr ? float(std::atof(v)) : 3.125f;
        return g >= 3.125f && g <= 12.5f ? g : 3.125f;
    }();
    return grid;
}

inline float TerrainReliefHash(int x, int z, unsigned salt)
{
    unsigned h = (unsigned(x) * 0x8da6b343u) ^ (unsigned(z) * 0xd8163841u) ^ salt;
    h = (h ^ (h >> 16)) * 0x7feb352du;
    h = (h ^ (h >> 15)) * 0x846ca68bu;
    h ^= h >> 16;
    return float(h >> 8) * (1.0f / 16777216.0f);
}

// Value noise in [-1, 1], quintic; arguments in wavelengths.
inline float TerrainReliefValue(float x, float z, unsigned salt)
{
    const float fx0 = std::floor(x), fz0 = std::floor(z);
    const int ix = int(fx0), iz = int(fz0);
    const float fx = x - fx0, fz = z - fz0;
    const float ux = fx * fx * fx * (fx * (fx * 6.0f - 15.0f) + 10.0f);
    const float uz = fz * fz * fz * (fz * (fz * 6.0f - 15.0f) + 10.0f);
    const float a = TerrainReliefHash(ix, iz, salt), b = TerrainReliefHash(ix + 1, iz, salt);
    const float c = TerrainReliefHash(ix, iz + 1, salt), d = TerrainReliefHash(ix + 1, iz + 1, salt);
    const float v = a + (b - a) * ux + (c - a) * uz + (a - b - c + d) * ux * uz;
    return v * 2.0f - 1.0f;
}

// Amplitudes (metres, scale of TerrainReliefShape) -- 2026-11-08 retune: at 0.9 m with a 64 m dominant octave
// the relief was invisible even to the owner (slopes median 1 deg). Now median ~5 deg, p95 ~11 deg on open ground.
constexpr float TerrainReliefOpenAmp = 3.0f;   // meadow, moor, open fields
constexpr float TerrainReliefForestAmp = 1.0f; // forest squares keep a rough conform plane: less, so trunks stay seated
constexpr float TerrainReliefSlopeGain = 0.5f; // up to x1.5 on 1:2 slopes
constexpr float TerrainReliefShoreAmp = 0.8f;  // berms / dune ridges in the 0..3 m band
// Bound of |TerrainReliefShape|: 0.40 + 0.32 + 0.26 + 0.32 * 0.55.
constexpr float TerrainReliefShapeBound = 1.16f;

// Keep-out around roads, buildings and walls: 0 within `margin` of the footprint, a smoothstep up to 1 over `fade`
// metres beyond it -- the relief eases in, so a road edge is no cliff and a house keeps a flat footing.
struct TerrainReliefKeepOut
{
    float margin, fade;
};
constexpr TerrainReliefKeepOut TerrainReliefRoadKeepOut{1.5f, 12.0f};
constexpr TerrainReliefKeepOut TerrainReliefBuildingKeepOut{1.5f, 9.0f};
constexpr TerrainReliefKeepOut TerrainReliefWallKeepOut{0.5f, 6.0f};

inline float TerrainReliefKeepFactor(float distance, TerrainReliefKeepOut k)
{
    const float t = std::clamp((distance - k.margin) / k.fade, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Distance (m, XZ) from a point to an oriented rectangle: centre (cx, cz), unit axes (ax, az) and (bx, bz), half
// sizes ha, hb. 0 inside.
inline float TerrainReliefRectDistance(float px, float pz, float cx, float cz, float ax, float az, float bx, float bz,
                                       float ha, float hb)
{
    const float dx = px - cx, dz = pz - cz;
    const float u = std::max(std::abs(dx * ax + dz * az) - ha, 0.0f);
    const float v = std::max(std::abs(dx * bx + dz * bz) - hb, 0.0f);
    return std::sqrt(u * u + v * v);
}

// AUTHORED-FLAT (owner 2026-11-22: "the runway is hilly and not usable for planes", Nogova): runways, taxiways and
// paved aprons are authored flat surfaces. Their land cells keep the retail ground exactly: linear subdivision (no
// TERRAIN-HIRES four-point overshoot), no TERRAIN-RELIEF, no TERRAIN-ROUND-HILLS. Physics == render, so a plane
// rolls on what it sees. Two witnesses mark a cell, either suffices:
//  - its ground texture (TerrainAirfieldTexture): Everon/Malden rw*.paa, Nogova runpi_* / runtr_* / rollpi*, and
//    any concrete or tarmac (pista, letist, runway, beton, asfalt, dlazb);
//  - the world's own ILS taxi paths (CfgWorlds ilsTaxiIn / ilsTaxiOff, also SecondaryAirports): the runway centre
//    line and the taxiway, so an airfield drawn in plain ground textures is covered too (TerrainMarkAirfieldCells).
inline bool TerrainAirfieldTexture(const char* lowerPath)
{
    if (!lowerPath)
        return false;
    const char* base = lowerPath;
    for (const char* p = lowerPath; *p; ++p)
        if (*p == 0x5C || *p == '/') // backslash or slash
            base = p + 1;
    auto starts = [base](const char* prefix)
    {
        for (size_t i = 0; prefix[i]; ++i)
            if (base[i] != prefix[i])
                return false;
        return true;
    };
    auto has = [lowerPath](const char* word)
    {
        for (const char* p = lowerPath; *p; ++p)
        {
            size_t i = 0;
            while (word[i] && p[i] == word[i])
                ++i;
            if (!word[i])
                return true;
        }
        return false;
    };
    return starts("rw") || starts("runpi") || starts("runtr") || starts("rollpi") || has("pista") || has("letist") ||
           has("runway") || has("beton") || has("asfalt") || has("dlazb");
}

// Marks (sets to 1) every land cell of a landRange x landRange grid (cells of landGrid metres, cell (x, z) at
// [x * landGrid, (x + 1) * landGrid) x [z ...]) that lies within halfWidth metres of the polyline xz[0..2n).
// Cell index z * landRange + x.
// BRIDGE-ALIGN: a road object taller than this (pillars under a deck) spans a gap; a flat road piece is ~0.1-1 m.
constexpr float TerrainBridgeMinHeight = 3.0f;
constexpr float TerrainAirfieldHalfWidth = 20.0f; // OFP runways are ~30-40 m wide on a 50 m cell
inline void TerrainMarkAirfieldCells(unsigned char* cells, int landRange, float landGrid, const float* xz, int n,
                                     float halfWidth = TerrainAirfieldHalfWidth)
{
    if (!cells || landRange <= 0 || landGrid <= 0.0f || n <= 0)
        return;
    auto markNear = [&](float px, float pz)
    {
        const int x0 = std::max(0, int(std::floor((px - halfWidth) / landGrid)));
        const int x1 = std::min(landRange - 1, int(std::floor((px + halfWidth) / landGrid)));
        const int z0 = std::max(0, int(std::floor((pz - halfWidth) / landGrid)));
        const int z1 = std::min(landRange - 1, int(std::floor((pz + halfWidth) / landGrid)));
        for (int z = z0; z <= z1; ++z)
            for (int x = x0; x <= x1; ++x)
            {
                const float dx = std::max({x * landGrid - px, 0.0f, px - (x + 1) * landGrid});
                const float dz = std::max({z * landGrid - pz, 0.0f, pz - (z + 1) * landGrid});
                if (dx * dx + dz * dz <= halfWidth * halfWidth)
                    cells[size_t(z) * landRange + x] = 1;
            }
    };
    for (int i = 0; i < n; ++i)
    {
        const float ax = xz[2 * i], az = xz[2 * i + 1];
        const float bx = i + 1 < n ? xz[2 * i + 2] : ax, bz = i + 1 < n ? xz[2 * i + 3] : az;
        const float len = std::sqrt((bx - ax) * (bx - ax) + (bz - az) * (bz - az));
        const int steps = std::max(1, int(std::ceil(len / (0.25f * halfWidth))));
        for (int k = 0; k <= steps; ++k)
        {
            const float t = float(k) / float(steps);
            markNear(ax + (bx - ax) * t, az + (bz - az) * t);
        }
    }
}

// TERRAIN-ROUND-HILLS (owner 2026-11-09, Malden: "hills still look low-poly, also up close"). The four-point scheme
// INTERPOLATES the 50 m land points, so every land vertex is a crease, and on hill cells the retail subdivision adds
// its white noise at full amplitude at EVERY level (only the fractal term is scaled by the grid), i.e. random bumps
// at the final 6.25 m spacing; the ridged relief octave adds a third crease (1 - |v|). With this on, hill cells get
// an approximating pass after the subdivision (TerrainRoundHills: a triple box filter ~ quadratic B-spline, ~9 m
// sigma, change capped per vertex, waterline side kept) and the ridged octave uses a smooth |v| there. Roads,
// buildings and walls keep their heights (the TERRAIN-RELIEF keep-out mask). Physics == render (it IS the
// heightfield). Default ON with TERRAIN-RELIEF; WGR_TERRAIN_ROUND_HILLS=0 off.
inline bool TerrainRoundHillsEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_TERRAIN_ROUND_HILLS");
        return TerrainReliefEnabled() && (v == nullptr || !(v[0] == '0' && v[1] == '\0'));
    }();
    return on;
}
constexpr float TerrainRoundHillsHalfWidth = 9.375f;  // m: box half width (x3 passes ~ quadratic B-spline)
constexpr float TerrainRoundHillsMaxChange = 1.5f;    // m per vertex, open hill ground
constexpr float TerrainRoundHillsForestChange = 0.5f; // m per vertex in forest (trunks sit on a conform plane)
constexpr float TerrainRoundHillsSlopeLo = 0.05f;     // land-cell rise/run where rounding starts ...
constexpr float TerrainRoundHillsSlopeHi = 0.15f;     // ... and is full

// The rounding pass over an n x n heightfield (index z * n + x) with `grid` metres spacing. weight[i] in [0, 1]
// blends towards the smoothed field (0 = untouched, exactly), cap[i] bounds the change in metres. A vertex never
// changes side of sea level (at least half way between the waterline and its old height). Deterministic.
// Returns the largest change.
inline float TerrainRoundHills(float* h, const float* weight, const float* cap, int n, float grid)
{
    const size_t count = size_t(n) * size_t(n);
    const int hw = std::max(1, int(std::lround(TerrainRoundHillsHalfWidth / grid)));
    const double invW = 1.0 / double(2 * hw + 1);
    std::vector<float> a(h, h + count), b(count);
    auto pass = [&](const std::vector<float>& in, std::vector<float>& out, bool alongX)
    {
        for (int line = 0; line < n; ++line)
        {
            auto at = [&](int i)
            {
                i = std::clamp(i, 0, n - 1);
                return double(alongX ? in[size_t(line) * n + i] : in[size_t(i) * n + line]);
            };
            double s = 0.0;
            for (int i = -hw; i <= hw; ++i)
                s += at(i);
            for (int i = 0; i < n; ++i)
            {
                (alongX ? out[size_t(line) * n + i] : out[size_t(i) * n + line]) = float(s * invW);
                s += at(i + hw + 1) - at(i - hw);
            }
        }
    };
    for (int k = 0; k < 3; ++k)
    {
        pass(a, b, true);
        pass(b, a, false);
    }
    float maxChange = 0.0f;
    for (size_t i = 0; i < count; ++i)
    {
        const float w = weight[i];
        if (!(w > 0.0f))
            continue;
        const float h0 = h[i];
        float r = h0 + std::clamp((a[i] - h0) * std::min(w, 1.0f), -cap[i], cap[i]);
        if (h0 > 0.0f)
            r = std::max(r, 0.5f * h0);
        else if (h0 < 0.0f)
            r = std::min(r, 0.5f * h0);
        else
            r = h0;
        maxChange = std::max(maxChange, std::abs(r - h0));
        h[i] = r;
    }
    return maxChange;
}

// The relief shape at a world point, within +-TerrainReliefShapeBound: domain-warped value noise at 44 / 23 / 14 m
// plus a ridged 17 m octave for hummocks and rock steps. Nothing shorter than 14 m: the heightfield is 6.25 m, so
// shorter wavelengths would alias into grid-aligned bumps. ridgeSoft in [0, 1] (TERRAIN-ROUND-HILLS) replaces the
// ridge's |v| crease by a smooth |v| of the same [0, 1] range, so the bound holds.
inline float TerrainReliefShape(float x, float z, float ridgeSoft = 0.0f)
{
    const float wx = x + 12.0f * TerrainReliefValue(x / 80.0f, z / 80.0f, 0x51ed27u);
    const float wz = z + 12.0f * TerrainReliefValue(x / 80.0f + 5.2f, z / 80.0f + 1.3f, 0x2c9277u);
    float s = 0.40f * TerrainReliefValue(wx / 44.0f, wz / 44.0f, 0x9e3779b9u)
            + 0.32f * TerrainReliefValue((0.8f * wx - 0.6f * wz) / 23.0f, (0.6f * wx + 0.8f * wz) / 23.0f, 0x3c6ef372u)
            + 0.26f * TerrainReliefValue(wx / 14.0f + 7.1f, wz / 14.0f - 3.3f, 0xdaa66d2bu);
    const float v = TerrainReliefValue((0.6f * wx + 0.8f * wz) / 17.0f, (0.8f * wx - 0.6f * wz) / 17.0f, 0x78dde6e4u);
    const float e = 0.35f * std::clamp(ridgeSoft, 0.0f, 1.0f);
    const float av = e > 0.0f ? (std::sqrt(v * v + e * e) - e) / (std::sqrt(1.0f + e * e) - e) : std::abs(v);
    const float r = 1.0f - av;
    return s + 0.32f * (r * r - 0.45f);
}

// Shore berms in [0, 1]: elongated ridges (14 m across, ~40 m along) in the 0..3 m band above sea level.
inline float TerrainReliefShore(float x, float z, float h)
{
    if (h <= 0.0f || h >= 3.0f)
        return 0.0f;
    const float band = h < 0.5f ? h / 0.5f : (h > 2.0f ? (3.0f - h) : 1.0f);
    const float ridge =
        1.0f - std::abs(TerrainReliefValue((0.7f * x + 0.7f * z) / 14.0f, (0.7f * x - 0.7f * z) / 40.0f, 0x1b873593u));
    return band * ridge * ridge;
}

// TERRAIN-COAST (owner 2026-11-09, Kolgujev: "the coastline still looks low-poly"). The relief clamp below kept
// every vertex on its side of sea level, so the coastline stayed the four-point interpolant of the 50 m land grid:
// 250 m straight beaches with rounded corners. With TERRAIN-COAST the relief may move the waterline inside a
// +-TerrainReliefCoastBand height band (the shape's 14..44 m wavelengths then wind the beach by ~10-25 m on a
// 1:25 slope), never more than TerrainReliefCoastCross metres past sea level; TerrainCoastKeepTopology then
// removes any island or lake that did not exist before. Default ON with TERRAIN-RELIEF; WGR_TERRAIN_COAST=0 off.
inline bool TerrainCoastEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_TERRAIN_COAST");
        return TerrainReliefEnabled() && (v == nullptr || !(v[0] == '0' && v[1] == '\0'));
    }();
    return on;
}
constexpr float TerrainReliefCoastBand = 1.5f;  // m either side of sea level in which the waterline may move
constexpr float TerrainReliefCoastAmp = 0.8f;   // relief amplitude at the waterline (open ground)
constexpr float TerrainReliefCoastCross = 0.75f; // m a vertex may end up past sea level on the other side

// The final height: h + amp * shape (+ berms). Without `coast` it never crosses sea level 0 (no new islands, no
// lakes); the relief eases down towards the waterline (a quarter at sea level, full from 4 m), so the clamp
// seldom flattens a beach. With `coast`, a vertex within TerrainReliefCoastBand of sea level may cross it (by at
// most TerrainReliefCoastCross); run TerrainCoastKeepTopology over the whole field afterwards.
inline float TerrainReliefApply(float x, float z, float h, float amp, bool coast = false, float ridgeSoft = 0.0f)
{
    if (amp <= 0.0f)
        return h;
    const float t = std::clamp(std::abs(h) / 4.0f, 0.0f, 1.0f);
    float a = amp * (0.25f + 0.75f * t * t * (3.0f - 2.0f * t));
    const bool inBand = coast && std::abs(h) < TerrainReliefCoastBand;
    if (inBand)
        a = std::max(a, TerrainReliefCoastAmp * std::min(amp / TerrainReliefForestAmp, 1.0f) *
                            (1.0f - std::abs(h) / TerrainReliefCoastBand));
    float r = h + a * TerrainReliefShape(x, z, ridgeSoft) +
              TerrainReliefShoreAmp * std::min(amp / TerrainReliefOpenAmp, 1.0f) * TerrainReliefShore(x, z, h);
    if (inBand)
    {
        if (h > 0.0f && r <= 0.0f)
            r = std::max(r, -TerrainReliefCoastCross);
        else if (h <= 0.0f && r > 0.0f)
            r = std::min(r, TerrainReliefCoastCross);
        return r;
    }
    if (h > 0.0f)
        r = std::max(r, 0.5f * h);
    else if (h < 0.0f)
        r = std::min(r, 0.5f * h);
    else
        r = h;
    return r;
}

// TERRAIN-COAST topology guard over an n x n heightfield (index z * n + x; land = height > 0). A vertex that
// changed side (`after` vs `before`) is reverted to 0.5 * before -- exactly what the side-keeping clamp gives it --
// when it belongs to an `after` component (4-connected) with no vertex that was on that side before (a new
// island or lake), or to a `before` component of which no vertex is left on its side (a vanished islet or
// pond). Repeated until nothing changes. Deterministic. Returns the number of reverted vertices.
inline size_t TerrainCoastKeepTopology(float* after, const float* before, int n)
{
    const size_t count = size_t(n) * size_t(n);
    std::vector<int> label(count);
    std::vector<size_t> stack, members;
    size_t total = 0;
    for (int iter = 0; iter < 8; ++iter)
    {
        size_t reverted = 0;
        for (int pass = 0; pass < 2; ++pass) // 0: components of `after` (new ones), 1: of `before` (vanished ones)
        {
            const float* field = pass == 0 ? after : before;
            const float* other = pass == 0 ? before : after;
            std::fill(label.begin(), label.end(), 0);
            for (size_t seed = 0; seed < count; ++seed)
            {
                if (label[seed])
                    continue;
                const bool land = field[seed] > 0.0f;
                bool anchored = false; // some member is on this side in the other field too
                members.clear();
                stack.assign(1, seed);
                label[seed] = 1;
                while (!stack.empty())
                {
                    const size_t i = stack.back();
                    stack.pop_back();
                    members.push_back(i);
                    anchored = anchored || ((other[i] > 0.0f) == land);
                    const int x = int(i % size_t(n)), z = int(i / size_t(n));
                    const size_t nb[4] = {x > 0 ? i - 1 : i, x + 1 < n ? i + 1 : i, z > 0 ? i - size_t(n) : i,
                                          z + 1 < n ? i + size_t(n) : i};
                    for (size_t j : nb)
                        if (!label[j] && (field[j] > 0.0f) == land)
                        {
                            label[j] = 1;
                            stack.push_back(j);
                        }
                }
                if (anchored)
                    continue;
                for (size_t i : members)
                    if ((after[i] > 0.0f) != (before[i] > 0.0f))
                    {
                        after[i] = 0.5f * before[i];
                        ++reverted;
                    }
            }
        }
        total += reverted;
        if (!reverted)
            break;
    }
    return total;
}
}
