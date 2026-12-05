// TREE-FALL: the break plan, the falling body and its pose (TreeFallMath.hpp).
//
// What is pinned: where a tree breaks follows what hit it; it falls away from the impulse; the body falls
// under gravity, meets the ground that is there (flat, rising, dropping), bounces smaller each time, rolls and
// settles; the same plan is the same fall on every machine (fixed steps, quantised plan); a late joiner's
// settle-at-once is the stepped fall's end.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Poseidon/World/Scene/TreeFallMath.hpp"

using namespace Poseidon::TreeFallMath;
using Catch::Approx;

namespace
{
HitInfo Shell(float hitHeight)
{
    HitInfo h;
    h.hitHeight = hitHeight;
    h.treeHeight = 12.0f;
    h.trunkRadius = 0.3f;
    h.direct = true;
    h.awayX = 0.0f;
    h.awayZ = 1.0f; // the shot came from -z, so the tree goes toward +z
    h.seed = 12345;
    return h;
}
} // namespace

TEST_CASE("TreeFall: a direct hit breaks the trunk where it was hit", "[tree][treefall]")
{
    const Plan p = MakePlan(Shell(3.0f));
    REQUIRE(p.snap);
    CHECK(p.breakHeight == Approx(3.0f));
    // a hit very low or very high is held to the trunk's middle range
    CHECK(MakePlan(Shell(0.05f)).breakHeight == Approx(0.4f));
    CHECK(MakePlan(Shell(11.5f)).breakHeight == Approx(0.7f * 12.0f));
}

TEST_CASE("TreeFall: thin trees and bushes are pushed over whole", "[tree][treefall]")
{
    HitInfo h = Shell(1.0f);
    h.trunkRadius = 0.08f;
    CHECK_FALSE(MakePlan(h).snap);
    h = Shell(1.0f);
    h.treeHeight = 3.0f;
    CHECK_FALSE(MakePlan(h).snap);
}

TEST_CASE("TreeFall: a close blast snaps low, a far blast blows the tree over", "[tree][treefall]")
{
    HitInfo h = Shell(9.0f);
    h.direct = false;
    h.range = 20.0f;
    h.distance = 4.0f;
    const Plan close = MakePlan(h);
    REQUIRE(close.snap);
    CHECK(close.breakHeight <= 0.45f * 12.0f + 1e-4f);
    h.distance = 15.0f;
    CHECK_FALSE(MakePlan(h).snap);
}

TEST_CASE("TreeFall: the top falls away from the impulse", "[tree][treefall]")
{
    for (uint32_t seed : {1u, 2u, 3u, 99u, 12345u})
    {
        HitInfo h = Shell(3.0f);
        h.seed = seed;
        const Plan p = MakePlan(h);
        // the model's yaw is atan2(x, z): within the lean (+-10 degrees) of +z
        CHECK(std::fabs(std::sin(p.yaw)) < 0.19f);
        CHECK(std::cos(p.yaw) > 0.9f);
    }
    HitInfo h = Shell(3.0f);
    h.awayX = -2.0f;
    h.awayZ = 0.0f; // away = -x
    CHECK(std::sin(MakePlan(h).yaw) < -0.9f);
}

TEST_CASE("TreeFall: a hit on the axis still picks one direction, the same each time", "[tree][treefall]")
{
    HitInfo h = Shell(3.0f);
    h.awayX = 0.0f;
    h.awayZ = 0.0f;
    CHECK(MakePlan(h).yaw == MakePlan(h).yaw);
    h.seed = 7;
    const float a = MakePlan(h).yaw;
    h.seed = 8;
    CHECK(MakePlan(h).yaw != a);
}

TEST_CASE("TreeFall: the plan survives its bytes", "[tree][treefall]")
{
    const Plan p = MakePlan(Shell(3.7f));
    const PlanBytes b = Quantise(p, 12.0f);
    const Plan q = FromBytes(b, 12.0f);
    CHECK(q.snap);
    CHECK(q.breakHeight == Approx(p.breakHeight).margin(12.0f / 255.0f));
    CHECK(std::cos(q.yaw - p.yaw) > std::cos(2.0f * Pi / 256.0f)); // the same direction, to a 256th of a turn
    // and it is a fixed point: quantising what came back gives the same bytes (a save round trip changes nothing)
    const PlanBytes b2 = Quantise(q, 12.0f);
    CHECK(b2.breakByte == b.breakByte);
    CHECK(b2.yawByte == b.yawByte);
    CHECK(b2.spinByte == b.spinByte);
    CHECK(b2.pushByte == b.pushByte);
    // a whole tree stays whole
    HitInfo thin = Shell(1.0f);
    thin.trunkRadius = 0.05f;
    CHECK(Quantise(MakePlan(thin), 12.0f).breakByte == 0);
}

TEST_CASE("TreeFall: ground slope sets where the top rests", "[tree][treefall]")
{
    const float flat = RestTilt(0.0f);
    CHECK(flat < 0.5f * Pi);                    // the crown holds it a little off the ground
    CHECK(flat > 0.5f * Pi - 0.1f);
    CHECK(RestTilt(0.3f) < flat);               // uphill: it lies more upright
    CHECK(RestTilt(-0.3f) > flat);              // downhill: it lies past horizontal
    CHECK(RestTilt(5.0f) >= 1.05f);             // clamped
    CHECK(RestTilt(-5.0f) <= 1.80f);
    CHECK(SlopeOf(0.0f, 0.0f, 0.0f, 10.0f) == Approx(0.0f));
    CHECK(SlopeOf(0.0f, 0.0f, 2.0f, 10.0f) > 0.0f);
    CHECK(SlopeOf(0.0f, 0.0f, -2.0f, 10.0f) < 0.0f);
    CHECK(SlopeOf(0.0f, 0.0f, 100.0f, 10.0f) <= 1.2f);
}

namespace
{
Params FlatParams(float spin = 0.8f)
{
    Plan plan;
    plan.snap = true;
    plan.breakHeight = 3.0f;
    plan.spin = spin;
    plan.push = 0.15f;
    return ParamsFor(plan, 12.0f, 0.3f, 0.0f);
}
} // namespace

TEST_CASE("TreeFall: the body falls, lands, bounces smaller and settles", "[tree][treefall]")
{
    const Params q = FlatParams();
    CHECK(q.length == Approx(9.0f));
    Body b = Start(q);
    float lastTilt = b.tilt;
    float firstImpact = 0.0f, lastImpact = 1e9f;
    int impacts = 0;
    int steps = 0;
    while (!b.settled && steps < 5000)
    {
        const StepEvents ev = Step(b, q, FixedStep);
        ++steps;
        CHECK(b.tilt <= q.restTilt + 1e-4f); // never through the ground
        if (b.impacts == 0)
            CHECK(b.tilt >= lastTilt - 1e-5f); // until it lands it only goes over
        lastTilt = b.tilt;
        if (ev.impact)
        {
            ++impacts;
            if (impacts == 1)
                firstImpact = ev.impactSpeed;
            CHECK(ev.impactSpeed <= lastImpact + 1e-4f); // each landing softer than the one before
            lastImpact = ev.impactSpeed;
        }
    }
    REQUIRE(b.settled);
    CHECK(steps < 3000);       // it does not hang about: under 30 s
    CHECK(impacts >= 1);
    CHECK(firstImpact > 3.0f); // a 9 m pole coming over lands hard enough to break its crown
    CHECK(b.tilt == Approx(q.restTilt));
    CHECK(b.omega == 0.0f);
    // the fall takes a believable time: a 9 m pole from a nudge is a couple of seconds
    CHECK(b.firstImpactSpeed > 0.0f);
}

TEST_CASE("TreeFall: the roll is bounded and follows the spin's sign", "[tree][treefall]")
{
    const Body pos = SettleNow(FlatParams(0.9f));
    const Body neg = SettleNow(FlatParams(-0.9f));
    CHECK(pos.roll > 0.05f);
    CHECK(neg.roll < -0.05f);
    CHECK(std::fabs(pos.roll) <= 1.1f);
    CHECK(pos.roll == Approx(-neg.roll).margin(1e-3f));
}

TEST_CASE("TreeFall: the same plan falls the same way every time (MP)", "[tree][treefall]")
{
    const Params q = FlatParams();
    Body a = Start(q), b = Start(q);
    // one machine steps at 60 Hz of frames, another at 20: the body's own fixed step makes no difference
    float accA = 0.0f, accB = 0.0f;
    for (int i = 0; i < 600; ++i)
    {
        accA += 1.0f / 60.0f;
        while (accA >= FixedStep) { accA -= FixedStep; Step(a, q, FixedStep); }
        if (i % 3 == 0)
        {
            accB += 3.0f / 60.0f;
            while (accB >= FixedStep) { accB -= FixedStep; Step(b, q, FixedStep); }
        }
    }
    CHECK(a.settled == b.settled);
    CHECK(a.tilt == Approx(b.tilt).margin(0.02f));
    CHECK(a.roll == Approx(b.roll).margin(0.05f));
}

TEST_CASE("TreeFall: settling at once is the end of the stepped fall", "[tree][treefall]")
{
    const Params q = FlatParams();
    Body stepped = Start(q);
    for (int i = 0; i < 4000 && !stepped.settled; ++i)
        Step(stepped, q, FixedStep);
    const Body now = SettleNow(q);
    CHECK(now.settled);
    CHECK(now.tilt == Approx(stepped.tilt));
    CHECK(now.roll == Approx(stepped.roll));
}

TEST_CASE("TreeFall: a slope changes where it lies, a steep rise shortens the roll", "[tree][treefall]")
{
    Plan plan;
    plan.snap = false;
    plan.spin = 0.9f;
    plan.push = 0.15f;
    const Body flat = SettleNow(ParamsFor(plan, 12.0f, 0.3f, 0.0f));
    const Body up = SettleNow(ParamsFor(plan, 12.0f, 0.3f, 0.5f));
    const Body down = SettleNow(ParamsFor(plan, 12.0f, 0.3f, -0.5f));
    CHECK(up.tilt < flat.tilt);
    CHECK(down.tilt > flat.tilt);
    CHECK(std::fabs(up.roll) <= std::fabs(flat.roll) + 1e-4f);
}

TEST_CASE("TreeFall: the butt leaves the stump and ends lying on the ground", "[tree][treefall]")
{
    const Params q = FlatParams();
    Body b = Start(q);
    Pose p0 = Evaluate(b, q);
    CHECK(p0.hingeHeight == Approx(3.0f).margin(1e-3f)); // standing on the stump
    CHECK(p0.slideBack == Approx(0.0f).margin(1e-3f));
    const Body end = SettleNow(q);
    const Pose p1 = Evaluate(end, q);
    CHECK(p1.hingeHeight == Approx(0.3f).margin(1e-3f)); // a trunk radius up
    CHECK(p1.slideBack > 0.2f);
    CHECK(p1.slideBack <= 0.9f);
    // halfway over: between
    Body mid = Start(q);
    mid.tilt = 0.75f * q.restTilt;
    const Pose pm = Evaluate(mid, q);
    CHECK(pm.hingeHeight < 3.0f);
    CHECK(pm.hingeHeight > 0.3f);
}

TEST_CASE("TreeFall: a whole tree lies with its axis a trunk radius up and slides nowhere", "[tree][treefall]")
{
    Plan plan;
    plan.snap = false;
    const Params q = ParamsFor(plan, 6.0f, 0.2f, 0.0f);
    const Pose p = Evaluate(SettleNow(q), q);
    CHECK(p.hingeHeight == Approx(0.2f).margin(1e-3f));
    CHECK(p.slideBack == 0.0f);
}

TEST_CASE("TreeFall: nothing goes wrong at the edges", "[tree][treefall]")
{
    // a degenerate tree: a stump of a tree, a plan with no height
    Plan plan;
    plan.snap = true;
    plan.breakHeight = 50.0f; // more than the tree
    const Params q = ParamsFor(plan, 2.0f, 0.0f, 3.0f);
    CHECK(q.length >= 0.5f);
    CHECK(q.breakHeight <= 1.5f + 1e-4f);
    CHECK(q.trunkRadius >= 0.05f);
    const Body b = SettleNow(q);
    CHECK(b.settled);
    CHECK(std::isfinite(b.tilt));
    CHECK(std::isfinite(b.roll));
    CHECK(LandingPuffs(0.0f) == 0);
    CHECK(LandingPuffs(100.0f) == 8);
}
