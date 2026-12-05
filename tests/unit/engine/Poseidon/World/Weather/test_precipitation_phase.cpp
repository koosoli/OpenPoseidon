// SPDX-License-Identifier: GPL-3.0-or-later
// WINTER-SNOW: which share of the precipitation falls as snow (PrecipitationPhase.hpp).
#include <Poseidon/World/Weather/PrecipitationPhase.hpp>
#include <Poseidon/World/Weather/SeasonFoliage.hpp>
#include <Poseidon/World/Weather/SnowField.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

using namespace Poseidon::PrecipitationPhase;

TEST_CASE("Winter snow: December to February is all snow, summer all rain", "[weather][winter-snow]")
{
    for (float day : {334.0f, 345.0f, 364.0f, 0.0f, 14.0f, 31.0f, 58.0f})
        CHECK(SnowShare(day, 40.0f, 0.0f) == 1.0f);
    for (float day : {90.0f, 150.0f, 195.0f, 250.0f, 300.0f, 318.0f})
        CHECK(SnowShare(day, 40.0f, 0.0f) == 0.0f);
}

TEST_CASE("Winter snow: sleet at the season's edges, monotonic", "[weather][winter-snow]")
{
    const float nov = SnowShare(326.0f, 40.0f, 0.0f); // 23 November
    const float mar = SnowShare(66.0f, 40.0f, 0.0f);  // 8 March
    CHECK(nov > 0.1f);
    CHECK(nov < 0.9f);
    CHECK(mar > 0.1f);
    CHECK(mar < 0.9f);
    float prev = 0.0f;
    for (int d = 300; d <= 334; ++d)
    {
        const float s = SnowShare(float(d), 40.0f, 0.0f);
        CHECK(s >= prev);
        prev = s;
    }
}

TEST_CASE("Winter snow: agrees with the shared snow months", "[weather][winter-snow]")
{
    static const int mid[12] = {14, 45, 73, 104, 134, 165, 195, 226, 257, 287, 318, 348};
    for (int m = 1; m <= 12; ++m)
        if (Poseidon::SeasonFoliage::IsSnowMonth(m, 40.0f))
            CHECK(SnowShare(float(mid[m - 1]), 40.0f, 0.0f) == 1.0f);
    // the south is half a year apart, the tropics never snow
    CHECK(SnowShare(195.0f, -40.0f, 0.0f) == 1.0f);
    CHECK(SnowShare(14.0f, -40.0f, 0.0f) == 0.0f);
    CHECK(SnowShare(14.0f, 10.0f, 0.0f) == 0.0f);
}

TEST_CASE("Winter snow: month of the day", "[weather][winter-snow]")
{
    CHECK(MonthOfDay(0.0f) == 1);
    CHECK(MonthOfDay(30.9f) == 1);
    CHECK(MonthOfDay(31.0f) == 2);
    CHECK(MonthOfDay(58.5f) == 2);
    CHECK(MonthOfDay(334.0f) == 12);
    CHECK(MonthOfDay(364.9f) == 12);
    CHECK(MonthOfDay(365.0f + 14.0f) == 1);
}

TEST_CASE("Winter snow: higher ground has a longer snow season", "[weather][winter-snow]")
{
    const float day = 310.0f; // 7 November: rain at the coast
    CHECK(SnowShare(day, 40.0f, 0.0f) == 0.0f);
    CHECK(SnowShare(day, 40.0f, 600.0f) > 0.5f);
    CHECK(SnowShare(195.0f, 40.0f, 3000.0f) == 0.0f); // July stays rain
}

TEST_CASE("Winter snow: temperature phase for live weather", "[weather][winter-snow]")
{
    CHECK(SnowShareFromTemperature(-5.0f) == 1.0f);
    CHECK(SnowShareFromTemperature(0.5f) == 1.0f);
    CHECK(SnowShareFromTemperature(10.0f) == 0.0f);
    const float sleet = SnowShareFromTemperature(1.75f);
    CHECK(sleet > 0.2f);
    CHECK(sleet < 0.8f);
}

TEST_CASE("Winter snow: off means all liquid; the amount is conserved", "[weather][winter-snow]")
{
    EnabledRef().store(false);
    CurrentShareRef().store(1.0f);
    CHECK(LiquidRain(0.7f) == 0.7f);
    CHECK(Snowfall(0.7f) == 0.0f);
    EnabledRef().store(true);
    CurrentShareRef().store(0.25f);
    CHECK(LiquidRain(0.8f) + Snowfall(0.8f) == Catch::Approx(0.8f));
    CurrentShareRef().store(1.0f);
    CHECK(LiquidRain(1.0f) == 0.0f);
    EnabledRef().store(EnvEnabled());
    CurrentShareRef().store(0.0f);
}

TEST_CASE("Winter snow: the camera floor is the snow lying there, pressed tracks lower it", "[winter-snow][snow]")
{
    Poseidon::SnowField snow;
    snow.snowlineEnabled = false;
    CHECK(snow.SurfaceDepthAt(10.0f, 10.0f) == 0.0f); // no cover
    snow.enabled = true;
    snow.falling = false;
    snow.Deposit(0.2f);
    CHECK(snow.SurfaceDepthAt(10.0f, 10.0f) == Catch::Approx(0.2f));
    snow.Stamp(10.0f, 10.0f, 0.5f, 1.0f); // a full press, e.g. a body
    CHECK(snow.SurfaceDepthAt(10.0f, 10.0f) < 0.05f);
    CHECK(snow.SurfaceDepthAt(30.0f, 30.0f) == Catch::Approx(0.2f)); // untouched snow beside it
    snow.enabled = false;
    CHECK(snow.SurfaceDepthAt(30.0f, 30.0f) == 0.0f);
}
