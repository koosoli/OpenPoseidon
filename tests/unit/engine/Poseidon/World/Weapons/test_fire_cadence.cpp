// A full-auto weapon's rate of fire must not depend on the frame rate. These tests run the engine's
// own order: World::Simulate runs whole fixed steps (each one steps the reload countdown,
// EntityAI::SimulateWeaponActivity), then the held trigger is read once and fires while the weapon is
// loaded (FireTrigger), each shot resetting the countdown through FireCadence::ReloadAfterShot.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <Poseidon/World/Entities/Weapons/FireCadence.hpp>

#include <algorithm>

using namespace Poseidon;

namespace
{
constexpr double FixedStep = 1.0 / 60.0;

struct Gun
{
    float interval;
    float reload = -FireCadence::MaxCatchUpSeconds; // loaded and idle: the countdown has run to its floor
    int shots = 0;
};

struct Clock
{
    double frameTime = 0.0; // real time handed to the accumulator
    double simulated = 0.0; // whole steps run so far
};

// One frame: the fixed steps this frame's time buys, then the trigger.
void StepFrame(Gun& gun, Clock& clock, double frameSeconds, bool triggerHeld)
{
    clock.frameTime += frameSeconds;
    int steps = 0;
    while (clock.simulated + FixedStep <= clock.frameTime + 1e-9)
    {
        clock.simulated += FixedStep;
        steps++;
        if (gun.reload > -FireCadence::MaxCatchUpSeconds)
        {
            gun.reload = std::max(gun.reload - static_cast<float>(FixedStep), -FireCadence::MaxCatchUpSeconds);
        }
    }
    if (!triggerHeld)
    {
        return;
    }
    const float simulatedThisFrame = static_cast<float>(steps * FixedStep);
    for (int shot = 0; shot < FireCadence::MaxShotsPerFrame && gun.reload <= 0.0f; shot++)
    {
        gun.reload = FireCadence::ReloadAfterShot(gun.interval, gun.reload, simulatedThisFrame);
        gun.shots++;
    }
}

// Rounds per minute while the trigger is held for `seconds` at `fps`.
double HeldRate(float interval, double fps, double seconds = 30.0)
{
    Gun gun{interval};
    Clock clock;
    const int frames = static_cast<int>(seconds * fps);
    for (int i = 0; i < frames; i++)
    {
        StepFrame(gun, clock, 1.0 / fps, true);
    }
    return gun.shots / seconds * 60.0;
}
} // namespace

TEST_CASE("full-auto fires at its own rate whatever the frame rate", "[weapons][firecadence]")
{
    // 0.1 s is 600 rpm; the old reset gave 450 at 15 fps and 600 only when a frame divides 0.1 s.
    for (const float interval : {0.1f, 0.08f, 0.05f, 0.03f, 0.015f})
    {
        const double wanted = 60.0 / interval;
        for (const double fps : {144.0, 60.0, 45.0, 30.0, 20.0, 15.0, 12.0})
        {
            INFO("interval " << interval << " s at " << fps << " fps");
            // a few rounds of slack over 30 s: the first shot and the cut at the end of the window
            CHECK_THAT(HeldRate(interval, fps), Catch::Matchers::WithinAbs(wanted, 2.0 + 0.01 * wanted));
        }
    }
}

TEST_CASE("a single shot's countdown is the plain interval", "[weapons][firecadence]")
{
    CHECK(FireCadence::ReloadAfterShot(0.08f, 0.0f, 1.0f / 60.0f) == 0.08f);
    // a countdown that never reached zero (scripted fire) keeps the old behaviour
    CHECK(FireCadence::ReloadAfterShot(0.08f, 0.02f, 1.0f / 60.0f) == 0.08f);
}

TEST_CASE("tapping the trigger is never faster than holding it", "[weapons][firecadence]")
{
    // A round due for longer than this frame sat in the chamber with the trigger released.
    CHECK(FireCadence::ReloadAfterShot(0.1f, -0.1f, 1.0f / 60.0f) == 0.1f);

    // Single taps one interval and a bit apart: every tap fires and is followed by a full interval.
    Gun gun{0.1f};
    Clock clock;
    for (int tap = 0; tap < 20; tap++)
    {
        StepFrame(gun, clock, 1.0 / 60.0, true);
        CHECK_THAT(gun.reload, Catch::Matchers::WithinAbs(0.1, 1e-6));
        for (int i = 0; i < 9; i++) StepFrame(gun, clock, 1.0 / 60.0, false);
    }
    CHECK(gun.shots == 20);
}

TEST_CASE("a hitch does not turn into a burst", "[weapons][firecadence]")
{
    Gun gun{0.08f};
    Clock clock;
    for (int i = 0; i < 60; i++) StepFrame(gun, clock, 1.0 / 60.0, true);
    const int before = gun.shots;
    // a one-second frame owes at most the catch-up window's rounds plus the one that was due
    StepFrame(gun, clock, 1.0, true);
    CHECK(gun.shots - before <= 1 + static_cast<int>(FireCadence::MaxCatchUpSeconds / 0.08f) + 1);
    CHECK(gun.shots - before <= FireCadence::MaxShotsPerFrame);
}
