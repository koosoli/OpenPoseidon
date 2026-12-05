// SPDX-License-Identifier: GPL-3.0-or-later
// Portions rewritten from SmartImposter (c) 2026 SamG-Coder, MIT, PRs #18 and #19 (tiles.rs water_field, dem.rs
// flatness); see THIRD_PARTY_NOTICES.md (section 1.11). No code copied verbatim.
// WP-WATER-GATES (design notes 1.1): ESA WorldCover's water class is wrong in three
// ways the heights can tell, and each gets its own switch:
//   steep     ground rising more than 1 in 3 over ten metres is not water (a mountain's shadow);
//   desert    in arid country the map's small waters are dune shadow and dark rock: only water the heights have level
//             too (a lake, a great river) counts;
//   reservoir a full reservoir was mapped when it was drawn down (bare); where the heights hold it exactly flat and
//             mapped water lies near it, it is water. Only with mapped water near it: a salt flat or desert pan is as
//             level as a lake.
// Pure functions over an n x n block (the pyramid's tile, 256 x 256), so a unit test can hold them.
#pragma once

#include "EarthSiRefresh.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace Poseidon::EarthWaterGates
{
struct Switches
{
    bool steep = true, desert = true, reservoir = true;
    bool Any() const { return steep || desert || reservoir; }
    // POSEIDON_EARTH_STEEP_WATER / _DESERT_WATER / _RESERVOIR_WATER: "0" off, "1" on, unset the default
    static Switches FromEnvironment(Switches defaults)
    {
        const auto read = [](const char* name, bool fallback)
        {
            const char* v = std::getenv(name);
            return v && v[0] ? v[0] != '0' : fallback;
        };
        return {read("POSEIDON_EARTH_STEEP_WATER", defaults.steep), read("POSEIDON_EARTH_DESERT_WATER", defaults.desert),
                read("POSEIDON_EARTH_RESERVOIR_WATER", defaults.reservoir)};
    }
};

// per-texel facts about the ground
enum Flag : uint8_t
{
    Steep = 1, // rises more than 1 in 3 over ten metres
    Level = 2, // the heights within ~30 m differ by no more than 2 m, all from the DEM
    Exact = 4, // the heights within ~60 m do not differ at all (a hydro-flattened surface), all from the DEM
    Known = 8, // every height within ~30 m is the DEM's (not Terrarium's whole metres)
    Low = 16,  // at or below half a metre: the sea and its shore, which the coast field owns
};

// the cover classes the gates care about
enum Cover : uint8_t
{
    Other = 0,
    Water = 1,
    Bare = 2,
};
// what the gates say about a texel
enum Verdict : uint8_t
{
    Keep = 0,
    ToBare = 1,
    ToWater = 2,
    DesertToBare = 3, // as ToBare, by the desert rule (counted apart)
};

namespace detail
{
// the min and max over a (2r+1) square, clamped at the block's edge, separably
inline void Extremes(const std::vector<float>& v, int n, int r, std::vector<float>& lo, std::vector<float>& hi)
{
    std::vector<float> tl(v.size()), th(v.size());
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            float a = v[size_t(j) * n + i], b = a;
            for (int d = std::max(0, i - r); d <= std::min(n - 1, i + r); ++d)
                a = std::min(a, v[size_t(j) * n + d]), b = std::max(b, v[size_t(j) * n + d]);
            tl[size_t(j) * n + i] = a, th[size_t(j) * n + i] = b;
        }
    lo.resize(v.size());
    hi.resize(v.size());
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            float a = tl[size_t(j) * n + i], b = th[size_t(j) * n + i];
            for (int d = std::max(0, j - r); d <= std::min(n - 1, j + r); ++d)
                a = std::min(a, tl[size_t(d) * n + i]), b = std::max(b, th[size_t(d) * n + i]);
            lo[size_t(j) * n + i] = a, hi[size_t(j) * n + i] = b;
        }
}
// a summed-area table of a 0/1 grid, (n+1)^2
inline std::vector<int> Integral(const std::vector<uint8_t>& m, int n)
{
    std::vector<int> s(size_t(n + 1) * (n + 1), 0);
    for (int j = 0; j < n; ++j)
    {
        int row = 0;
        for (int i = 0; i < n; ++i)
        {
            row += m[size_t(j) * n + i];
            s[size_t(j + 1) * (n + 1) + i + 1] = s[size_t(j) * (n + 1) + i + 1] + row;
        }
    }
    return s;
}
// the count inside the square of half-width r about (i, j), clamped to the block, and its area
inline int Within(const std::vector<int>& s, int n, int i, int j, int r, int& area)
{
    const int x0 = std::max(0, i - r), x1 = std::min(n, i + r + 1), y0 = std::max(0, j - r), y1 = std::min(n, j + r + 1);
    area = (x1 - x0) * (y1 - y0);
    return s[size_t(y1) * (n + 1) + x1] - s[size_t(y0) * (n + 1) + x1] - s[size_t(y1) * (n + 1) + x0] +
           s[size_t(y0) * (n + 1) + x0];
}
inline int Texels(double metres, double cellMetres, int lo, int hi)
{
    return std::clamp(int(std::lround(metres / std::max(cellMetres, 0.01))), lo, hi);
}
} // namespace detail

// The ground's facts for an n x n block of heights; dem[k] is 1 where the height is the DEM's own.
inline void TerrainFlags(const std::vector<float>& h, const std::vector<uint8_t>& dem, int n, double cellMetres,
                         std::vector<uint8_t>& flags)
{
    flags.assign(h.size(), 0);
    const int k = detail::Texels(10.0, cellMetres, 1, 16);
    const float run = 2.0f * float(k) * float(cellMetres);
    const auto at = [&](int i, int j)
    { return h[size_t(std::clamp(j, 0, n - 1)) * n + size_t(std::clamp(i, 0, n - 1))]; };
    const int rs = detail::Texels(30.0, cellMetres, 1, 12), rl = detail::Texels(60.0, cellMetres, 2, 24);
    std::vector<float> lo, hi, lo2, hi2;
    detail::Extremes(h, n, rs, lo, hi);
    detail::Extremes(h, n, rl, lo2, hi2);
    std::vector<uint8_t> notDem(h.size());
    for (size_t q = 0; q < h.size(); ++q)
        notDem[q] = !dem[q];
    const auto bad = detail::Integral(notDem, n);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            const size_t q = size_t(j) * n + i;
            uint8_t f = 0;
            if (EarthSiRefresh::SteepGround(at(i + k, j) - at(i - k, j), run) ||
                EarthSiRefresh::SteepGround(at(i, j + k) - at(i, j - k), run))
                f |= Steep;
            int area = 0;
            if (detail::Within(bad, n, i, j, rs, area) == 0)
            {
                f |= Known;
                if (hi[q] - lo[q] <= 2.0f)
                    f |= Level;
            }
            if (detail::Within(bad, n, i, j, rl, area) == 0 && hi2[q] - lo2[q] <= 0.01f)
                f |= Exact;
            if (h[q] <= 0.5f)
                f |= Low;
            flags[q] = f;
        }
}

// The verdict for each texel of an n x n class block (Cover), given its TerrainFlags.
inline void Gate(const std::vector<uint8_t>& cover, const std::vector<uint8_t>& flags, int n, double cellMetres,
                 const Switches& use, std::vector<uint8_t>& verdict)
{
    verdict.assign(cover.size(), Keep);
    if (!use.Any())
        return;
    std::vector<uint8_t> water(cover.size()), bare(cover.size()), exact(cover.size());
    for (size_t q = 0; q < cover.size(); ++q)
    {
        water[q] = cover[q] == Water;
        bare[q] = cover[q] == Bare;
        exact[q] = (flags[q] & Exact) && !(flags[q] & Low);
    }
    const auto sw = detail::Integral(water, n), sb = detail::Integral(bare, n), se = detail::Integral(exact, n);
    const int arid = detail::Texels(450.0, cellMetres, 3, 64), near = detail::Texels(900.0, cellMetres, 3, 96),
              flatR = detail::Texels(60.0, cellMetres, 2, 24);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            const size_t q = size_t(j) * n + i;
            const uint8_t f = flags[q];
            if (f & Low)
                continue; // the sea and its shore: the coast field's
            if (cover[q] == Water)
            {
                if (use.steep && (f & Steep))
                {
                    verdict[q] = ToBare;
                    continue;
                }
                if (use.desert && (f & Known) && !(f & Level))
                {
                    // arid: the land about it is mostly bare
                    int area = 0;
                    const int wet = detail::Within(sw, n, i, j, arid, area);
                    const int dry = detail::Within(sb, n, i, j, arid, area);
                    if (area - wet > 0 && dry * 10 > (area - wet) * 6)
                        verdict[q] = DesertToBare;
                }
            }
            else if (cover[q] == Bare && use.reservoir && (f & Exact))
            {
                int flatArea = 0, area = 0;
                const int flat = detail::Within(se, n, i, j, flatR, flatArea);
                const int wet = detail::Within(sw, n, i, j, near, area);
                // flatness above one half, and more than 3 % mapped water within ~900 m
                if (flat * 2 > flatArea && wet * 100 > area * 3)
                    verdict[q] = ToWater;
            }
        }
}
} // namespace Poseidon::EarthWaterGates
