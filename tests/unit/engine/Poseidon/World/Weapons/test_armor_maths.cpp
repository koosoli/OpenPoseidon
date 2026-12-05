// SPDX-License-Identifier: GPL-3.0-or-later
// The vehicle armour maths (ArmorMaths.hpp, ported from VBS1 Remastered's armour lane): effective
// thickness, penetration by range, the glance coin toss, the outcome, the damage shares, the ricochet's
// flight, the spall cone's rays and the module health.  Pure functions, no engine state.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Entities/Vehicles/Armor/ArmorMaths.hpp>

#include <cmath>

using namespace Poseidon::ArmorMaths;
using Catch::Approx;

TEST_CASE("effective thickness grows with the angle and is floored", "[armor]")
{
    CHECK(EffectiveThickness(100.0f, 0.0f) == Approx(100.0f));
    CHECK(EffectiveThickness(100.0f, 60.0f) == Approx(200.0f).epsilon(0.01));
    CHECK(EffectiveThickness(80.0f, 68.0f) == Approx(213.5f).epsilon(0.01)); // a T-72 glacis plate
    // edge-on: the cosine is floored at 0.06, never a division by ~0
    CHECK(EffectiveThickness(50.0f, 89.9f) == Approx(50.0f / 0.06f));
}

TEST_CASE("penetration falls with range along the table and floors at a quarter", "[armor]")
{
    const float t[] = {0, 500, 2000, 400};
    CHECK(PenAt(t, 2, 0, 0) == Approx(500));
    CHECK(PenAt(t, 2, 0, -10) == Approx(500)); // before the first point
    CHECK(PenAt(t, 2, 0, 1000) == Approx(450));
    CHECK(PenAt(t, 2, 0, 2000) == Approx(400));
    // past the last point the line goes on, but not below a quarter of the muzzle figure (125 mm)
    CHECK(PenAt(t, 2, 0, 6000) == Approx(200).epsilon(0.001));
    CHECK(PenAt(t, 2, 0, 1e6f) == Approx(125));
    // one point or none
    const float one[] = {0, 350};
    CHECK(PenAt(one, 1, 0, 3000) == Approx(350));
    CHECK(PenAt(nullptr, 0, 480, 100) == Approx(480));
}

TEST_CASE("a glance near its threshold is a coin toss two degrees either side", "[armor]")
{
    CHECK_FALSE(GlanceRoll(70, 76, 0.0f));
    CHECK(GlanceRoll(78.5f, 76, 0.99f));
    CHECK(GlanceRoll(80, 76, 0.99f));
    CHECK_FALSE(GlanceRoll(75.0f, 76, 0.5f)); // 75 deg: probability 0.25
    CHECK(GlanceRoll(75.0f, 76, 0.1f));
    CHECK(GlanceRoll(76.0f, 76, 0.49f)); // probability 0.5
    CHECK_FALSE(GlanceRoll(76.0f, 76, 0.51f));
    CHECK_FALSE(GlanceRoll(89, 0, 0.0f)); // no threshold: never
}

TEST_CASE("the outcome: pen against effective thickness, glance first", "[armor]")
{
    RoundData apfsds;
    apfsds.kind = KApfsds;
    DefaultGlance(KApfsds, apfsds.ricochet, apfsds.fuseFail);
    CHECK(apfsds.ricochet == 76);
    // square on: 540 mm against 210 plate -> through; against 620 -> stopped
    CHECK(Decide(apfsds, false, 5, 540, 210, 0.5f) == OPen);
    CHECK(Decide(apfsds, false, 5, 540, 620, 0.5f) == ONoPen);
    // a glance beats penetration
    CHECK(Decide(apfsds, false, 84, 900, 50, 0.5f) == ORicochet);
    // a light vehicle is penetrated by everything, even a glance
    CHECK(Decide(apfsds, true, 84, 1, 500, 0.5f) == OPen);

    RoundData heat;
    heat.kind = KHeat;
    DefaultGlance(KHeat, heat.ricochet, heat.fuseFail);
    CHECK(heat.ricochet == 0);
    CHECK(heat.fuseFail == 80);
    // a shaped charge never ricochets, its fuze fails at the graze
    CHECK(Decide(heat, false, 88, 500, 100, 0.5f) == OFuseFail);
    CHECK(Decide(heat, false, 40, 500, 100, 0.5f) == OPen);
    CHECK(Decide(heat, false, 40, 400, 520, 0.5f) == ONoPen);
}

TEST_CASE("damage shares: a no-pen takes little, a pen takes by its margin", "[armor]")
{
    // a bare penetration is half the stock damage, a margin of 1.5x or more all of it
    CHECK(Scales(OPen, KApfsds, false, false, false, 200, 200).direct == Approx(0.5f));
    CHECK(Scales(OPen, KApfsds, false, false, false, 300, 200).direct == Approx(1.0f));
    CHECK(Scales(OPen, KApfsds, false, false, false, 1000, 200).direct == Approx(1.0f));
    // with modules the plate only wears the vehicle: what kills is behind it
    CHECK(Scales(OPen, KApfsds, false, false, true, 300, 200).direct == Approx(0.3f));
    CHECK(Scales(OPen, KApfsds, true, false, true, 300, 200).direct == Approx(1.0f)); // an external zone
    CHECK(Scales(OPen, KApfsds, false, true, true, 1, 200).direct == Approx(1.0f));   // a light vehicle
    // no penetration inside: nothing; external zones (tracks, barrel) take a little
    CHECK(Scales(ONoPen, KApfsds, false, false, true, 100, 200).direct == 0.0f);
    CHECK(Scales(ONoPen, KApfsds, true, false, true, 100, 200).direct == Approx(0.08f));
    CHECK(Scales(ONoPen, KHeat, false, false, true, 100, 200).direct == Approx(0.03f));
    CHECK(Scales(ONoPen, KHe, false, false, true, 100, 200).direct == Approx(0.1f));
    // a ricochet or a dud does no damage at all
    CHECK(Scales(ORicochet, KApfsds, false, false, true, 500, 100).direct == 0.0f);
    CHECK(Scales(OFuseFail, KHeat, false, false, true, 500, 100).component == 0.0f);
}

TEST_CASE("a ricochet leaves the plate: away from it, slower, still moving along", "[armor]")
{
    const float d[3] = {0.0f, -std::sin(0.2f), std::cos(0.2f)}; // nearly along the plate
    // a horizontal plate facing up
    const float n[3] = {0, 1, 0};
    const float jitter[3] = {0, 0, 0};
    float out[3];
    RicochetOut(d, n, 1500.0f, 80.0f, 76.0f, 0.5f, jitter, out);
    const float speed = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);
    CHECK(out[1] > 0.0f);              // off the plate, not into it
    CHECK(out[2] > 0.0f);              // the part along it is kept
    CHECK(speed < 1500.0f);            // slowed
    CHECK(speed > 0.4f * 1500.0f);     // but it keeps most of its way at a graze
    // the more it grazes the more speed it keeps
    float out2[3];
    RicochetOut(d, n, 1500.0f, 77.0f, 76.0f, 0.5f, jitter, out2);
    const float speed2 = std::sqrt(out2[0] * out2[0] + out2[1] * out2[1] + out2[2] * out2[2]);
    CHECK(speed > speed2);
}

TEST_CASE("the ray / box slab test", "[armor]")
{
    const float lo[3] = {-1, -1, -1}, hi[3] = {1, 1, 1};
    const float o[3] = {0, 0, -5}, d[3] = {0, 0, 1};
    CHECK(RayBox(o, d, lo, hi, 10.0f) == Approx(4.0f));
    CHECK(RayBox(o, d, lo, hi, 3.0f) == -1.0f); // too short to reach it
    const float miss[3] = {3, 0, -5};
    CHECK(RayBox(miss, d, lo, hi, 10.0f) == -1.0f);
    const float inside[3] = {0, 0, 0};
    CHECK(RayBox(inside, d, lo, hi, 10.0f) == Approx(0.0f)); // starts in the box
}

TEST_CASE("the spall cone by kind and the energy a bare penetration carries", "[armor]")
{
    const SpallCone rod = ConeFor(KApfsds), jet = ConeFor(KHeat), scab = ConeFor(KHe);
    CHECK(rod.halfAngleDeg == Approx(18.0f));
    CHECK(jet.halfAngleDeg == Approx(10.0f));
    CHECK(scab.halfAngleDeg == Approx(40.0f));
    CHECK(rod.rays > scab.rays);
    // a bare penetration (pen == plate) sprays 45 % of the cone's energy, a pen left of the plate's own
    // thickness or more all of it
    CHECK(SpallEnergy(rod, 1.0f, 200, 200) == Approx(rod.energy * 0.45f));
    CHECK(SpallEnergy(rod, 1.0f, 400, 200) == Approx(rod.energy * 1.0f));
    // the round's own spall factor scales it
    CHECK(SpallEnergy(rod, 2.0f, 200, 200) == Approx(rod.energy * 0.9f));
}

TEST_CASE("a module is damaged under half health and destroyed at none", "[armor]")
{
    CHECK(ModuleState(0.0f, 1.0f) == 0);
    CHECK(ModuleState(0.49f, 1.0f) == 0);
    CHECK(ModuleState(0.51f, 1.0f) == 1);
    CHECK(ModuleState(0.99f, 1.0f) == 1);
    CHECK(ModuleState(1.0f, 1.0f) == 2);
    CHECK(ModuleHealth(0.25f, 1.0f) == Approx(0.75f));
    CHECK(ModuleHealth(5.0f, 1.0f) == 0.0f);
    // hp is floored (a config with hp = 0 is not a one-hit module for ever)
    CHECK(ModuleState(0.1f, 0.0f) == 0);
    // the second module a ray meets takes 40 %: a 0.55 ray destroys a 0.25 hp crewman it meets first, and only
    // wounds one behind another module (0.22)
    CHECK(ModuleState(0.55f, 0.25f) == 2);
    CHECK(ModuleState(0.55f * kSecondModuleShare, 0.25f) == 1);
    CHECK(ModuleState(0.55f * kSecondModuleShare, 0.5f) == 0);
}
