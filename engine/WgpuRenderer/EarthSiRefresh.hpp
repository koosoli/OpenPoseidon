// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
// SI-REFRESH (design notes WP3): later SmartImposter changes in code we already
// ported, as pure functions so a unit test can hold them. Each is used behind its existing switch
// (WGR_EARTH_HORIZON_TREES for the crowns, the coast field for the water rule).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Poseidon::EarthSiRefresh
{
// A hashed lattice value, 0..1.
inline double Lattice(int64_t x, int64_t y, uint64_t salt)
{
    uint64_t v = uint64_t(x) * 0x9E3779B97F4A7C15ull ^ uint64_t(y) * 0xC2B2AE3D27D4EB4Full ^ salt;
    v = (v ^ (v >> 30)) * 0xbf58476d1ce4e5b9ull;
    v = (v ^ (v >> 27)) * 0x94d049bb133111ebull;
    v ^= v >> 31;
    return double(v >> 11) / 9007199254740992.0;
}
// Smooth value noise, 0..1.
inline double ValueNoise(double x, double y, uint64_t salt)
{
    const double fx = std::floor(x), fy = std::floor(y);
    const double tx = x - fx, ty = y - fy;
    const double sx = tx * tx * (3 - 2 * tx), sy = ty * ty * (3 - 2 * ty);
    const int64_t ix = int64_t(fx), iy = int64_t(fy);
    const double a = Lattice(ix, iy, salt), b = Lattice(ix + 1, iy, salt);
    const double c = Lattice(ix, iy + 1, salt), d = Lattice(ix + 1, iy + 1, salt);
    const double top = a + (b - a) * sx, bottom = c + (d - c) * sx;
    return top + (bottom - top) * sy;
}
// SI forest.rs' `stand`: two octaves at about 110 m and 32 m, so a stand's trees share an age and the next stand has
// another. Input in metres.
inline double Stand(double eastMetres, double northMetres)
{
    return ValueNoise(eastMetres / 110.0, northMetres / 110.0, 0x57A4D1ull) * 0.65 +
           ValueNoise(eastMetres / 32.0, northMetres / 32.0, 0x8E1F3Bull) * 0.35;
}

// A tree's size against the average crown (SI forest.rs, 2026-11-28): from a half-grown tree to one that overtops the
// stand by the stand's age and the tree's own share; drawn up or broad by a tenth (build); one tree in twenty stands
// over its neighbours. rAge, rBuild, rOver are the tree's own 0..1 draws. The mean is about 1.0, so the horizon's
// overall amount of green is unchanged.
inline double TreeScale(double stand, double rAge, double rBuild, double rOver)
{
    const double age = 0.5 + 0.6 * std::clamp((stand - 0.5) * 1.8 + 0.5, 0.0, 1.0) + 0.38 * rAge;
    const double build = 0.86 + 0.3 * rBuild;
    return age * build * (rOver < 0.05 ? 1.3 : 1.0);
}

// Water does not lie on a slope (SI tiles.rs water_field, PR #19): the land cover maps a mountain's shadow as water,
// and ground that rises more than 1 in 3 over ten metres is not water, whatever the map says.
inline bool SteepGround(float rise, float runMetres) { return runMetres > 0 && std::abs(rise) / runMetres > 0.33f; }
} // namespace Poseidon::EarthSiRefresh
