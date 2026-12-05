// Smoke grenade launchers and IR decoy flares (work package 4 of FABLE-AUDIT-SI-VBS1R-20261130): the salvo's fan, the
// grenade count, the flare odds, the reserved network indices and the Arma config names. Pure arithmetic: the engine
// side (World/Entities/Vehicles/Ground/VehicleSmoke.cpp, World/Entities/Weapons/Decoys.cpp) only applies it.

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <Poseidon/World/Entities/Weapons/Countermeasures.hpp>

#include <algorithm>
#include <cmath>
#include <set>

using namespace Poseidon::Countermeasures;
using Catch::Matchers::WithinAbs;

namespace
{
const Vec3 kForward{0, 0, 1}; // OFP: +Z north
const Vec3 kLeft{-1, 0, 0};   // forward x up
const Vec3 kUp{0, 1, 0};
} // namespace

TEST_CASE("A salvo is points x grenades per point and the magazine count follows", "[countermeasures]")
{
    SmokeSpec s; // 2 clusters x 3
    REQUIRE(PerSalvo(s) == 6);
    REQUIRE(SalvosLeft(s, 12) == 2);
    REQUIRE(SalvosLeft(s, 7) == 2); // the last one short
    REQUIRE(SalvosLeft(s, 0) == 0);
    REQUIRE(SalvoSize(s, 12) == 6);
    REQUIRE(SalvoSize(s, 4) == 4);
    REQUIRE(SalvoSize(s, -3) == 0);
    s.points = 4;
    s.grenadesPerPoint = 2;
    REQUIRE(PerSalvo(s) == 8);
    // a degenerate config still throws something
    s.points = 0;
    s.grenadesPerPoint = 0;
    REQUIRE(PerSalvo(s) == 1);
}

TEST_CASE("A salvo fans out ahead of the gun, both clusters outwards, and bursts 25-40 m out", "[countermeasures]")
{
    SmokeSpec s;
    std::set<int> points;
    float widest = 0;
    for (int k = 0; k < PerSalvo(s); k++)
    {
        const float side = (k % s.points == 0) ? 1.0f : -1.0f; // cluster 0 on the left
        const Launch l = SalvoGrenade(s, k, side, kForward, kLeft, kUp);
        points.insert(l.point);
        REQUIRE_THAT(Length(l.direction), WithinAbs(1.0, 1e-4));
        REQUIRE(l.direction.z > 0); // ahead of the gun
        REQUIRE(l.direction.y > 0); // up
        // the elevation is the configured one
        REQUIRE_THAT(std::asin(l.direction.y) * 180.0f / kPi, WithinAbs(s.elevationDeg, 0.01));
        // a left cluster throws to the left (-x here), a right cluster to the right
        if (side > 0)
            REQUIRE(l.direction.x < 0);
        else
            REQUIRE(l.direction.x > 0);
        REQUIRE(l.azimuthDeg >= s.fanFromDeg - 1e-4f);
        REQUIRE(l.azimuthDeg <= s.fanToDeg + 1e-4f);
        widest = std::max(widest, l.azimuthDeg);
    }
    REQUIRE(points.size() == 2);
    REQUIRE_THAT(widest, WithinAbs(s.fanToDeg, 1e-4));
    // the three grenades of a cluster are spread, first nearest the gun
    const Launch first = SalvoGrenade(s, 0, 1, kForward, kLeft, kUp);
    const Launch last = SalvoGrenade(s, 4, 1, kForward, kLeft, kUp);
    REQUIRE(first.azimuthDeg < last.azimuthDeg);
    const float range = BurstRange(s.speed, s.elevationDeg);
    REQUIRE(range >= 25.0f);
    REQUIRE(range <= 40.0f);
}

TEST_CASE("A single grenade per cluster flies down the middle of the fan", "[countermeasures]")
{
    SmokeSpec s;
    s.grenadesPerPoint = 1;
    const Launch l = SalvoGrenade(s, 0, 1, kForward, kLeft, kUp);
    REQUIRE_THAT(l.azimuthDeg, WithinAbs(0.5f * (s.fanFromDeg + s.fanToDeg), 1e-4));
}

TEST_CASE("The AI fires smoke after a surviving hit, once, with a cooldown", "[countermeasures]")
{
    SmokeSpec s;
    REQUIRE(AiSmokeAfterHit(s, 0.10f, 0.20f, 0, true, 12));
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.11f, 0, true, 12));  // a scratch
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.97f, 0, true, 12));  // about to die anyway
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.20f, 10, true, 12)); // cooling down
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.20f, 0, false, 12)); // launchers not loaded
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.20f, 0, true, 0));   // no grenades
    REQUIRE_FALSE(AiSmokeAfterHit(s, -1.0f, 0.20f, 0, true, 12));  // no damage reading yet
    s.aiDamage = 0; // switched off in the config
    REQUIRE_FALSE(AiSmokeAfterHit(s, 0.10f, 0.50f, 0, true, 12));
    // a better crew reacts sooner
    REQUIRE(AiSmokeReactionDelay(1.0f) < AiSmokeReactionDelay(0.2f));
}

TEST_CASE("Flare programs: sizes, sides and a deterministic scatter", "[countermeasures]")
{
    FlareSpec f;
    f.cartridges = 14;
    f.perProgram = 6;
    REQUIRE(ProgramsLeft(f) == 3);
    REQUIRE(ProgramSize(f) == 6);
    f.cartridges = 4;
    REQUIRE(ProgramSize(f) == 4);
    f.cartridges = 0;
    REQUIRE(ProgramsLeft(f) == 0);
    REQUIRE(ProgramSize(f) == 0);
    // they alternate sides
    REQUIRE_FALSE(FlareOnRight(0));
    REQUIRE(FlareOnRight(1));
    REQUIRE_FALSE(FlareOnRight(2));
    // every machine flies the same flares from the same seed
    unsigned a = FlareStreamSeed(1234, 3), b = FlareStreamSeed(1234, 3);
    for (int i = 0; i < 8; i++)
        REQUIRE(SeedRandom(a) == SeedRandom(b));
    unsigned c = FlareStreamSeed(1234, 4);
    unsigned d = FlareStreamSeed(1234, 3);
    REQUIRE(SeedRandom(c) != SeedRandom(d));
    // brightness: flares up, then fades out
    REQUIRE_THAT(FlareBrightness(0.0f, 4.0f), WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(FlareBrightness(0.15f, 4.0f), WithinAbs(1.0, 0.1));
    REQUIRE(FlareBrightness(3.9f, 4.0f) < FlareBrightness(1.0f, 4.0f));
}

TEST_CASE("A heat seeker takes a flare near its target, not one outside its view", "[countermeasures]")
{
    // a seeker that cannot tell a flare from an engine
    const float easy = DecoyChance(0.0f, 5.0f, 25.0f, 5.0f, 1500.0f);
    // one that mostly can
    const float hard = DecoyChance(0.85f, 5.0f, 25.0f, 5.0f, 1500.0f);
    REQUIRE(easy > 0.7f);
    REQUIRE(hard < 0.2f);
    REQUIRE(easy > hard);
    // outside the seeker's view: nothing
    REQUIRE(DecoyChance(0.0f, 30.0f, 25.0f, 5.0f, 1500.0f) == 0.0f);
    // nearer the target in its view, likelier
    REQUIRE(DecoyChance(0.3f, 2.0f, 25.0f, 5.0f, 1500.0f) > DecoyChance(0.3f, 20.0f, 25.0f, 5.0f, 1500.0f));
    // just launched, locked hard on the big signature; and late, the target fills the view
    REQUIRE(DecoyChance(0.3f, 5.0f, 25.0f, 0.5f, 1500.0f) < DecoyChance(0.3f, 5.0f, 25.0f, 5.0f, 1500.0f));
    REQUIRE(DecoyChance(0.3f, 5.0f, 25.0f, 5.0f, 100.0f) < DecoyChance(0.3f, 5.0f, 25.0f, 5.0f, 1500.0f));
    // a hot target outshines a flare
    REQUIRE(DecoyChance(0.3f, 5.0f, 25.0f, 5.0f, 1500.0f, 2.0f) < DecoyChance(0.3f, 5.0f, 25.0f, 5.0f, 1500.0f, 1.0f));
    // always a probability
    REQUIRE(DecoyChance(-1.0f, 0.0f, 25.0f, 5.0f, 5000.0f, 0.0f) <= 1.0f);
    REQUIRE(DecoyChance(2.0f, 0.0f, 25.0f, 5.0f, 5000.0f) >= 0.0f);
    // a flare is seeable once it has left the airframe and until it dies
    REQUIRE_FALSE(FlareSeeable(0.1f, 4.0f));
    REQUIRE(FlareSeeable(1.0f, 4.0f));
    REQUIRE_FALSE(FlareSeeable(3.8f, 4.0f));
}

TEST_CASE("A seeker judges each flare once", "[countermeasures]")
{
    SeekerMemory m;
    REQUIRE(m.taken == -1);
    REQUIRE_FALSE(m.Judged(7));
    m.Judge(7);
    REQUIRE(m.Judged(7));
    REQUIRE_FALSE(m.Judged(8));
    for (int i = 0; i < 40; i++)
        m.Judge(100 + i); // full: it does not overflow
    REQUIRE(m.judged == 16);
}

TEST_CASE("The reserved FireWeapon indices carry a salvo and a flare program, and never a real weapon",
          "[countermeasures]")
{
    REQUIRE(IsNetCountermeasure(kNetSmokeSalvo));
    REQUIRE_FALSE(IsNetCountermeasure(0));
    REQUIRE_FALSE(IsNetCountermeasure(3));
    REQUIRE_FALSE(IsNetCountermeasure(-1)); // other code's negative indices
    REQUIRE_FALSE(IsNetCountermeasure(-9));
    REQUIRE_FALSE(IsNetFlareIndex(kNetSmokeSalvo));
    for (int seed : {0, 1, 777, kFlareSeedMask})
    {
        const int w = NetFlareIndex(seed);
        REQUIRE(w < 0);
        REQUIRE(IsNetFlareIndex(w));
        REQUIRE(IsNetCountermeasure(w));
        REQUIRE(NetFlareSeed(w) == seed);
    }
    // the seed is cut to its 14 bits
    REQUIRE(NetFlareSeed(NetFlareIndex(kFlareSeedMask + 5)) == 4);
    REQUIRE_FALSE(IsNetFlareIndex(kNetFlareBase + 1));
    REQUIRE_FALSE(IsNetFlareIndex(kNetFlareBase - kFlareSeedMask - 1));
}

TEST_CASE("Arma 2 / 3 weapon and magazine names are told apart", "[countermeasures]")
{
    REQUIRE(IsSmokeLauncherWeapon("SmokeLauncher"));
    REQUIRE(IsSmokeLauncherWeapon("smokelauncher"));
    REQUIRE_FALSE(IsSmokeLauncherWeapon("SmokeShell"));
    REQUIRE_FALSE(IsSmokeLauncherWeapon("M16"));
    REQUIRE(IsFlareDispenserWeapon("CMFlareLauncher"));
    REQUIRE(IsFlareDispenserWeapon("FlareLauncher"));
    REQUIRE_FALSE(IsFlareDispenserWeapon("SmokeLauncher"));
    REQUIRE(IsFlareMagazine("120Rnd_CMFlare_Chaff_Magazine"));
    REQUIRE(IsFlareMagazine("60Rnd_CMFlareMagazine"));
    REQUIRE_FALSE(IsFlareMagazine("SmokeLauncherMag"));
    REQUIRE(IsSmokeLauncherMagazine("SmokeLauncherMag"));
    REQUIRE(LeadingCount("60Rnd_CMFlareMagazine") == 60);
    REQUIRE(LeadingCount("168Rnd_CMFlare_Chaff_Magazine") == 168);
    REQUIRE(LeadingCount("SmokeLauncherMag") == 0);
    REQUIRE(LeadingCount(nullptr) == 0);
    REQUIRE(NameHas("AB_CMFLARE_x", "cmflare"));
    REQUIRE_FALSE(NameHas("", "x"));
}
