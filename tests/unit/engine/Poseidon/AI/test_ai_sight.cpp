// AI-SIGHT: the foliage/snow line attenuation and the darkness/fog model, on a synthetic flat
// world. The properties are the ones the owner asked for, stated as numbers:
//   * a standing man in an open field stays fully visible (the AI must not go blind);
//   * a standing man in grass stays visible (head and shoulders show);
//   * a prone man in tall grass at 60-150 m is hidden; close up he starts to show;
//   * a prone man in 0.3 m of snow is partly hidden, in 0.45 m wholly;
//   * the answer is a pure function of its inputs (same call, same bits);
//   * a moonless night sees far less than a full moon, a lamp lights its target, NVG helps.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/AI/AISight.hpp>

#include <chrono>
#include <cmath>
#include <cstring>

using namespace Poseidon;
using namespace Poseidon::AISight;

namespace
{
struct FlatField final : Field
{
    float grass = 0.0f; // cover everywhere with x > grassFromX
    float grassFromX = -1e9f;
    float snow = 0.0f;
    float GroundY(float, float) const override { return 0.0f; }
    float GrassCover(float x, float) const override { return x > grassFromX ? grass : 0.0f; }
    float SnowDepth(float, float) const override { return snow; }
    float MaxSnowDepth() const override { return snow; }
};

const Vector3 kEye(0.0f, 1.65f, 0.0f); // standing observer's eye
constexpr float kStandingHead = 1.62f, kCrouchHead = 1.05f, kProneHead = 0.32f;

float Exposure(const Field& f, float dist, float headY)
{
    return BodyExposure(f, Params{}, kEye, Vector3(dist, 0.0f, 0.0f), headY);
}
} // namespace

TEST_CASE("AI-SIGHT: open field keeps every stance visible", "[ai][ai-sight]")
{
    FlatField open;
    for (float d : {20.0f, 60.0f, 150.0f, 400.0f})
    {
        CHECK(Exposure(open, d, kStandingHead) == 1.0f);
        CHECK(Exposure(open, d, kCrouchHead) == 1.0f);
        CHECK(Exposure(open, d, kProneHead) == 1.0f);
    }
}

TEST_CASE("AI-SIGHT: tall grass hides a prone man at range, not a standing one", "[ai][ai-sight]")
{
    FlatField meadow;
    meadow.grass = 1.0f;
    for (float d : {60.0f, 100.0f, 150.0f})
    {
        CHECK(Exposure(meadow, d, kStandingHead) == Catch::Approx(1.0f).margin(0.05));
        CHECK(Exposure(meadow, d, kCrouchHead) > 0.75f);
        CHECK(Exposure(meadow, d, kProneHead) < 0.05f);
    }
    // close up the grass is thin enough to show him
    CHECK(Exposure(meadow, 6.0f, kProneHead) > 0.3f);
    // a meadow edge: prone man 3 m behind the first blades at 100 m is already hidden
    FlatField edge;
    edge.grass = 1.0f;
    edge.grassFromX = 97.0f;
    CHECK(Exposure(edge, 100.0f, kProneHead) < Exposure(FlatField{}, 100.0f, kProneHead));
}

TEST_CASE("AI-SIGHT: lying snow hides a prone man", "[ai][ai-sight]")
{
    // 0.3 m: only the top of his head and back clear the surface -- partly seen, not a whole man
    FlatField snow;
    snow.snow = 0.30f;
    CHECK(Exposure(snow, 100.0f, kProneHead) < 0.75f);
    CHECK(Exposure(snow, 100.0f, kStandingHead) == 1.0f);
    CHECK(Exposure(snow, 100.0f, kCrouchHead) == 1.0f);
    // 0.4 m: the top of his head only; 0.45 m (over his head): gone
    FlatField deep;
    deep.snow = 0.40f;
    CHECK(Exposure(deep, 100.0f, kProneHead) < 0.4f);
    deep.snow = 0.45f;
    CHECK(Exposure(deep, 100.0f, kProneHead) < 0.05f);
}

TEST_CASE("AI-SIGHT: deterministic", "[ai][ai-sight]")
{
    FlatField meadow;
    meadow.grass = 0.7f;
    meadow.snow = 0.2f;
    const float a = Exposure(meadow, 87.3f, 0.41f);
    const float b = Exposure(meadow, 87.3f, 0.41f);
    CHECK(std::memcmp(&a, &b, sizeof a) == 0);
}

TEST_CASE("AI-SIGHT: darkness follows the light at the target", "[ai][ai-sight]")
{
    const float moonless = SkyLux(1.0f, 0.0f, 0.0f);
    const float fullMoon = SkyLux(1.0f, 1.0f, 0.0f);
    const float day = SkyLux(0.0f, 0.0f, 0.0f);
    CHECK(SightRange(moonless, false) < 40.0f);
    CHECK(SightRange(fullMoon, false) == Catch::Approx(200.0f).margin(30));
    CHECK(SightRange(day, false) > 5000.0f);
    CHECK(DarknessFactor(day, 300.0f, false) == Catch::Approx(1.0f).margin(0.01));
    // at 100 m: moonless is near blind, full moon sees him
    CHECK(DarknessFactor(moonless, 100.0f, false) < 0.01f);
    CHECK(DarknessFactor(fullMoon, 100.0f, false) > 0.4f);
    // a man under a street lamp (5 lux) is lit
    CHECK(DarknessFactor(moonless + 5.0f, 100.0f, false) > 0.6f);
    // NVG on a moonless night: about full-moon eyes, capped range
    CHECK(DarknessFactor(moonless, 100.0f, true) > 0.5f);
    CHECK(SightRange(moonless, true) <= 350.0f);
    // overcast darkens
    CHECK(SkyLux(1.0f, 1.0f, 1.0f) < fullMoon * 0.3f);
}

TEST_CASE("AI-SIGHT: layered ground fog", "[ai][ai-sight]")
{
    CHECK(LayeredFogTransmittance(0.0f, 300.0f, 1.6f, 1.0f) == 1.0f);
    CHECK(LayeredFogTransmittance(1.0f, 150.0f, 1.6f, 1.0f) == Catch::Approx(std::exp(-1.2f)).margin(1e-4));
    // a line high above the layer is clear
    CHECK(LayeredFogTransmittance(1.0f, 500.0f, 200.0f, 150.0f) == 1.0f);
}

TEST_CASE("AI-SIGHT: falling snow is a white-out only where it raised the fog", "[ai][ai-sight]")
{
    // nothing falling (render fog == authored): no change, whatever the authored fog
    CHECK(SnowfallTransmittance(0.0f, 0.0f, 300.0f) == 1.0f);
    CHECK(SnowfallTransmittance(0.7f, 0.7f, 300.0f) == 1.0f);
    // heavy snowfall (render fog 0.6 over a clear day): range 387 m, extra 3/387 - 3/900 per metre
    const float extra = 3.0f / (900.0f * (1.0f - 0.57f)) - 3.0f / 900.0f;
    CHECK(SnowfallTransmittance(0.0f, 0.6f, 300.0f) == Catch::Approx(std::exp(-extra * 300.0f)).margin(1e-4));
    CHECK(SnowfallTransmittance(0.0f, 0.6f, 50.0f) > 0.75f);
    CHECK(SnowfallTransmittance(0.0f, 0.6f, 300.0f) < 0.3f);
}

TEST_CASE("AI-SIGHT: cost of one body exposure", "[ai][ai-sight][!benchmark]")
{
    FlatField meadow;
    meadow.grass = 1.0f;
    meadow.snow = 0.2f;
    const int n = 20000;
    float sink = 0.0f;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < n; ++i)
        sink += Exposure(meadow, 60.0f + (i % 90), (i & 1) ? kProneHead : kStandingHead);
    const auto t1 = std::chrono::steady_clock::now();
    const double us = std::chrono::duration<double, std::micro>(t1 - t0).count() / n;
    WARN("AI-SIGHT synthetic body exposure: " << us << " us/call (sink " << sink << ")");
    CHECK(us < 50.0);
}
