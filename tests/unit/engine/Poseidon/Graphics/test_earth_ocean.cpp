// SPDX-License-Identifier: GPL-3.0-or-later
// EARTH-COAST: EarthOcean's grid work -- reading NCEI's OPeNDAP response, the ocean flood fill (a depression inland
// is not sea), and the signed distance transform the coast is drawn from (EarthOceanGrid.cpp; the same transform
// makes the elevation pyramid's per-tile shoreline field, EarthHeightCache::CoastField).
#include <WgpuRenderer/EarthOcean.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace Poseidon;
using Catch::Matchers::WithinAbs;

namespace
{
void PutU32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int s = 24; s >= 0; s -= 8)
        out.push_back(uint8_t(v >> s));
}
} // namespace

TEST_CASE("an OPeNDAP binary response is read as big-endian floats after the DDS", "[graphics][earth]")
{
    const std::string dds = "Dataset {\n    Grid {\n     ARRAY:\n        Float32 z[lat = 2][lon = 3];\n    } z;\n} x;\n\nData:\n";
    std::vector<uint8_t> bytes(dds.begin(), dds.end());
    PutU32(bytes, 6);
    PutU32(bytes, 6);
    const float values[6] = {-4062.3f, 0.0f, 12.5f, -0.25f, 8848.0f, -10935.0f};
    for (const float f : values)
    {
        uint32_t u;
        std::memcpy(&u, &f, 4);
        PutU32(bytes, u);
    }
    std::vector<float> out;
    REQUIRE(EarthOcean::ParseDods(bytes, 6, out));
    for (int i = 0; i < 6; ++i)
        CHECK(out[size_t(i)] == values[i]);
    // a count that is not the grid's, or a truncated body, is refused
    CHECK_FALSE(EarthOcean::ParseDods(bytes, 7, out));
    bytes.resize(bytes.size() - 1);
    CHECK_FALSE(EarthOcean::ParseDods(bytes, 6, out));
}

TEST_CASE("the ocean is the deep sea and what connects to it below 0 m, not every depression", "[graphics][earth]")
{
    // 8 x 4: a deep sea on the west, a shelf joining it, land, a dry depression inland (-60 m), land
    const int w = 8, h = 4;
    std::vector<float> e(size_t(w) * h, 50.0f);
    for (int y = 0; y < h; ++y)
    {
        e[size_t(y) * w + 0] = -3000.0f;
        e[size_t(y) * w + 1] = -20.0f; // shelf: shallow, but joined to the deep sea
        e[size_t(y) * w + 5] = -60.0f; // Death Valley
    }
    const auto ocean = EarthOcean::FloodOcean(e, w, h);
    for (int y = 0; y < h; ++y)
    {
        CHECK(ocean[size_t(y) * w + 0]);
        CHECK(ocean[size_t(y) * w + 1]);
        CHECK_FALSE(ocean[size_t(y) * w + 2]);
        CHECK_FALSE(ocean[size_t(y) * w + 5]);
    }
    // the columns wrap round the world: a deep cell in the last column floods the first's shelf
    std::vector<float> wrap(size_t(w) * h, 50.0f);
    wrap[size_t(w - 1)] = -3000.0f;
    wrap[0] = -10.0f;
    const auto wrapped = EarthOcean::FloodOcean(wrap, w, h);
    CHECK(wrapped[0]);
}

TEST_CASE("the signed distance is exact Euclidean with its zero line between the cells", "[graphics][earth]")
{
    const int w = 32, h = 32;
    std::vector<uint8_t> sea(size_t(w) * h, 0);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < 10; ++x)
            sea[size_t(y) * w + x] = 1; // sea west of x = 10
    const auto sd = EarthOcean::SignedDistance(sea, w, h, false);
    // the shore runs between cells 9 and 10: half a cell either side of it
    CHECK_THAT(sd[size_t(16) * w + 9], WithinAbs(-0.5, 1e-5));
    CHECK_THAT(sd[size_t(16) * w + 10], WithinAbs(0.5, 1e-5));
    CHECK_THAT(sd[size_t(16) * w + 20], WithinAbs(10.5, 1e-5));
    CHECK_THAT(sd[size_t(16) * w + 2], WithinAbs(-7.5, 1e-5));
    // a single sea cell: Euclidean, not city-block, on the diagonal
    std::vector<uint8_t> dot(size_t(w) * h, 0);
    dot[size_t(16) * w + 16] = 1;
    const auto sdDot = EarthOcean::SignedDistance(dot, w, h, false);
    CHECK_THAT(sdDot[size_t(19) * w + 20], WithinAbs(5.0 - 0.5, 1e-5)); // (4, 3) away
    // wrapping: sea in the last column is one cell from the first
    std::vector<uint8_t> east(size_t(w) * h, 0);
    for (int y = 0; y < h; ++y)
        east[size_t(y) * w + w - 1] = 1;
    CHECK_THAT(EarthOcean::SignedDistance(east, w, h, true)[size_t(5) * w + 0], WithinAbs(0.5, 1e-5));
    CHECK(EarthOcean::SignedDistance(east, w, h, false)[size_t(5) * w + 0] > 10.0f);
    // all one kind: saturated, with the sign of that kind
    CHECK(EarthOcean::SignedDistance(std::vector<uint8_t>(16, 1), 4, 4, false)[0] < -1000.0f);
    CHECK(EarthOcean::SignedDistance(std::vector<uint8_t>(16, 0), 4, 4, false)[0] > 1000.0f);
}
