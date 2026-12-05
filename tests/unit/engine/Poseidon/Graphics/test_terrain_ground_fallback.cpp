// SPDX-License-Identifier: GPL-3.0-or-later
// GROUND-WHITE (TerrainGroundFallback.hpp): a paged ground bind must never leave a material on the white pad.
#include <WgpuRenderer/TerrainGroundFallback.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace TerrainGroundFallback;

TEST_CASE("ground bind defers only terrain pages", "[graphics][terrain]")
{
    // The defect: a non-resident SURFACE was deferred like a page and bound as layer 0.
    CHECK_FALSE(MayDeferUpload(/*terrainPage*/ false, /*deferEnabled*/ true, /*gpuResident*/ false));
    CHECK(MayDeferUpload(true, true, false));
    CHECK_FALSE(MayDeferUpload(true, true, true));   // resident: nothing to wait for
    CHECK_FALSE(MayDeferUpload(true, false, false)); // world-load / forced rebind uploads in place
}

TEST_CASE("authored material never keeps the white pad while it has an image", "[graphics][terrain]")
{
    SECTION("satellite deferred, legacy resident")
    {
        uint32_t legacy = 7, satellite = 0;
        CHECK_FALSE(ResolveWhiteFallback(legacy, satellite, true));
        CHECK(satellite == 7);
        CHECK(legacy == 7);
    }
    SECTION("legacy missing, satellite resident")
    {
        uint32_t legacy = 0, satellite = 12;
        CHECK_FALSE(ResolveWhiteFallback(legacy, satellite, true));
        CHECK(legacy == 12);
        CHECK(satellite == 12);
    }
    SECTION("both resolved: unchanged")
    {
        uint32_t legacy = 3, satellite = 9;
        CHECK_FALSE(ResolveWhiteFallback(legacy, satellite, true));
        CHECK(legacy == 3);
        CHECK(satellite == 9);
    }
    SECTION("nothing resolved is reported")
    {
        uint32_t legacy = 0, satellite = 0;
        CHECK(ResolveWhiteFallback(legacy, satellite, true));
    }
}

TEST_CASE("legacy-only material keeps its satellite semantics", "[graphics][terrain]")
{
    // OFP / Reforger materials: `satellite` 0 means "no generated far map", not white.
    uint32_t legacy = 5, satellite = 0;
    CHECK_FALSE(ResolveWhiteFallback(legacy, satellite, false));
    CHECK(satellite == 0);
    uint32_t noLegacy = 0, sat = 4;
    CHECK(ResolveWhiteFallback(noLegacy, sat, false)); // a legacy cell on layer 0 is white: reported
    CHECK(noLegacy == 0);
}
