// SPDX-License-Identifier: GPL-3.0-or-later
// WP-WATER-GATES: WorldCover's water by what the heights say, on a synthetic 33 x 33 block at 10 m a texel.
#include <WgpuRenderer/EarthWaterGates.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <vector>

using namespace Poseidon::EarthWaterGates;

namespace
{
constexpr int N = 33;
constexpr double Cell = 10.0;
struct Block
{
    std::vector<float> h = std::vector<float>(N * N, 300.0f);
    std::vector<uint8_t> cover = std::vector<uint8_t>(N * N, Other);
    std::vector<uint8_t> dem = std::vector<uint8_t>(N * N, 1);
    float& H(int i, int j) { return h[size_t(j) * N + i]; }
    uint8_t& C(int i, int j) { return cover[size_t(j) * N + i]; }
    std::vector<uint8_t> Run(Switches use)
    {
        std::vector<uint8_t> flags, verdict;
        TerrainFlags(h, dem, N, Cell, flags);
        Gate(cover, flags, N, Cell, use, verdict);
        return verdict;
    }
};
uint8_t At(const std::vector<uint8_t>& v, int i, int j) { return v[size_t(j) * N + i]; }
} // namespace

TEST_CASE("water on a steep slope loses its water, flat water keeps it", "[graphics][earth]")
{
    Block b;
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
            b.H(i, j) = i < 16 ? 300.0f + 5.0f * float(i) : 300.0f + 5.0f * 16.0f; // a slope of 1 in 2, then flat
    for (int j = 4; j < 8; ++j)
        for (int i = 4; i < 8; ++i)
            b.C(i, j) = Water; // shadow on the slope
    for (int j = 20; j < 26; ++j)
        for (int i = 22; i < 28; ++i)
            b.C(i, j) = Water; // a pond on the flat
    const auto v = b.Run({true, false, false});
    CHECK(At(v, 5, 5) == ToBare);
    CHECK(At(v, 24, 22) == Keep);
    const auto off = b.Run({false, false, false});
    CHECK(At(off, 5, 5) == Keep);
}

TEST_CASE("a desert's dune shadow is not water, a level lake in it is", "[graphics][earth]")
{
    Block b;
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
        {
            b.C(i, j) = Bare;
            b.H(i, j) = 200.0f + 4.0f * std::sin(float(i) * 0.9f) * std::cos(float(j) * 0.7f); // dunes, +-4 m, gentle
        }
    b.C(5, 5) = b.C(6, 5) = b.C(5, 6) = Water; // shadow in the dunes
    for (int j = 20; j < 31; ++j)
        for (int i = 18; i < 31; ++i)
            b.C(i, j) = Water, b.H(i, j) = 190.0f; // a lake, level
    for (int j = 18; j < 33; ++j)
        for (int i = 16; i < 33; ++i)
            if (b.C(i, j) != Water)
                b.H(i, j) = 190.0f;
    const auto v = b.Run({false, true, false});
    CHECK(At(v, 5, 5) == DesertToBare);
    CHECK(At(v, 24, 25) == Keep);
    // Terrarium's whole metres say nothing about levelness: nothing is taken away
    b.dem.assign(b.dem.size(), 0);
    CHECK(At(b.Run({false, true, false}), 5, 5) == Keep);
}

TEST_CASE("farmland is not desert: its small waters stay", "[graphics][earth]")
{
    Block b;
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
            b.H(i, j) = 100.0f + 3.0f * std::sin(float(i) * 0.9f), b.C(i, j) = Other;
    b.C(16, 16) = Water;
    CHECK(At(b.Run({false, true, false}), 16, 16) == Keep);
}

TEST_CASE("a flat full reservoir mapped bare is water, a desert pan without mapped water is not", "[graphics][earth]")
{
    Block b;
    for (int j = 0; j < N; ++j)
        for (int i = 0; i < N; ++i)
            b.H(i, j) = 300.0f + 4.0f * std::sin(float(i) * 0.9f) * std::cos(float(j) * 0.7f);
    for (int j = 2; j < N; ++j)
        for (int i = 2; i < N; ++i)
            b.H(i, j) = 250.0f, b.C(i, j) = Bare; // the drawn-down basin, held flat at its full level
    for (int j = 2; j < 8; ++j)
        for (int i = 2; i < N; ++i)
            b.C(i, j) = Water; // the part the map has as water
    const auto v = b.Run({false, false, true});
    CHECK(At(v, 18, 17) == ToWater);
    CHECK(At(v, 0, 0) == Keep);
    // the same flat basin with no mapped water near it: a pan, not a lake
    for (auto& c : b.cover)
        if (c == Water)
            c = Bare;
    const auto pan = b.Run({false, false, true});
    CHECK(At(pan, 18, 17) == Keep);
    // and not at all with the switch off
    for (int j = 2; j < 8; ++j)
        for (int i = 2; i < N; ++i)
            b.C(i, j) = Water;
    CHECK(At(b.Run({true, true, false}), 18, 17) == Keep);
}

TEST_CASE("the sea and its shore are the coast field's", "[graphics][earth]")
{
    Block b;
    for (auto& h : b.h)
        h = 0.0f;
    for (auto& c : b.cover)
        c = Water;
    const auto v = b.Run({true, true, true});
    for (const auto x : v)
        CHECK(x == Keep);
}
