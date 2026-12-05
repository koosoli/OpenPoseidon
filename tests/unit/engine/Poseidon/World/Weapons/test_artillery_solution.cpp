// Arma 3's artillery fire control (Artillery::Solve), which commandArtilleryFire, doArtilleryFire,
// inRangeOfArtillery and getArtilleryETA use through opArtillerySolve (GameStateExtA3.cpp). Checked against
// the closed-form vacuum parabola, the 82 mm mortar's charges (200 m/s x 0.35 / 0.7 / 1) and the shell
// lifetime: a mortar round flies longer than the 20 s a shell lives by default, and an expired shell is
// removed in the air without exploding.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <Poseidon/World/Entities/Weapons/ArtillerySolution.hpp>

#include <cmath>

using Catch::Approx;
using namespace Poseidon::Artillery;

namespace
{
constexpr float Mortar82InitSpeed = 200.0f;
constexpr float Mortar82Charges[] = {0.35f, 0.7f, 1.0f};

// Where a drag-free round at `speed` and `elevation` is after `time` seconds (horizontal, vertical).
void Fly(float speed, float elevation, float time, float& x, float& y)
{
    x = speed * std::cos(elevation) * time;
    y = speed * std::sin(elevation) * time - 0.5f * Gravity * time * time;
}
} // namespace

TEST_CASE("Artillery high angle lands on the target", "[artillery]")
{
    for (const float distance : {150.0f, 300.0f, 450.0f})
        for (const float height : {-40.0f, 0.0f, 25.0f})
        {
            float elevation = 0.0f, time = 0.0f;
            REQUIRE(HighAngle(70.0f, distance, height, Gravity, elevation, time));
            CHECK(elevation > 0.7853982f); // the high angle, above 45 degrees
            float x = 0.0f, y = 0.0f;
            Fly(70.0f, elevation, time, x, y);
            CHECK(x == Approx(distance).margin(0.05f));
            CHECK(y == Approx(height).margin(0.05f));
        }
}

TEST_CASE("Artillery high angle matches the closed form on level ground", "[artillery]")
{
    // sin(2a) = g d / v^2; the high angle is 90 - asin(.) / 2
    float elevation = 0.0f, time = 0.0f;
    REQUIRE(HighAngle(70.0f, 300.0f, 0.0f, Gravity, elevation, time));
    const float expected = 0.5f * (3.14159265f - std::asin(Gravity * 300.0f / (70.0f * 70.0f)));
    CHECK(elevation == Approx(expected).margin(1e-4f));
    CHECK(time == Approx(2.0f * 70.0f * std::sin(expected) / Gravity).margin(1e-3f));
}

TEST_CASE("Artillery picks the smallest mortar charge that reaches", "[artillery]")
{
    // 70 m/s reaches 499 m on level ground, 140 m/s 1999 m, 200 m/s 4079 m
    CHECK(Solve(Mortar82InitSpeed, Mortar82Charges, 3, 400.0f, 0.0f).charge == 0);
    CHECK(Solve(Mortar82InitSpeed, Mortar82Charges, 3, 600.0f, 0.0f).charge == 1);
    CHECK(Solve(Mortar82InitSpeed, Mortar82Charges, 3, 3000.0f, 0.0f).charge == 2);
    const Solution near = Solve(Mortar82InitSpeed, Mortar82Charges, 3, 400.0f, 0.0f);
    CHECK(near.reachable);
    CHECK(near.speed == Approx(70.0f));

    // the order the fire modes list them in does not matter
    const float shuffled[] = {1.0f, 0.35f, 0.7f};
    const Solution s = Solve(Mortar82InitSpeed, shuffled, 3, 600.0f, 0.0f);
    CHECK(s.speed == Approx(140.0f));
    CHECK(s.charge == 2);

    // a target uphill needs more: 490 m is charge 0 on the level, charge 1 fifty metres up
    CHECK(Solve(Mortar82InitSpeed, Mortar82Charges, 3, 490.0f, 0.0f).charge == 0);
    CHECK(Solve(Mortar82InitSpeed, Mortar82Charges, 3, 490.0f, 50.0f).charge == 1);
}

TEST_CASE("Artillery out of range fires the strongest charge and says so", "[artillery]")
{
    const Solution s = Solve(Mortar82InitSpeed, Mortar82Charges, 3, 5000.0f, 0.0f);
    CHECK_FALSE(s.reachable);
    CHECK(s.charge == 2);
    CHECK(s.speed == Approx(200.0f));
    CHECK(s.elevation == Approx(0.7853982f));
}

TEST_CASE("Artillery without charges uses the full muzzle speed", "[artillery]")
{
    const Solution s = Solve(100.0f, nullptr, 0, 500.0f, 0.0f);
    CHECK(s.reachable);
    CHECK(s.speed == Approx(100.0f));
    CHECK_FALSE(Solve(0.0f, nullptr, 0, 500.0f, 0.0f).reachable);
}

TEST_CASE("Artillery round outlives its flight", "[artillery]")
{
    // The shell's default timeToLive is 20 s (Ballistics::ShellParamsFor). A mortar round to 600 m flies
    // about 28 s on charge 1 and one to 3 km over 40 s: without the keep-alive it vanished in the air.
    const Solution at600 = Solve(Mortar82InitSpeed, Mortar82Charges, 3, 600.0f, 0.0f);
    const Solution at3k = Solve(Mortar82InitSpeed, Mortar82Charges, 3, 3000.0f, 0.0f);
    CHECK(at600.flightTime > 20.0f);
    CHECK(at3k.flightTime > 30.0f);
    for (const Solution& s : {at600, at3k})
        CHECK(Lifetime(s.flightTime) > s.flightTime + 5.0f);
}
