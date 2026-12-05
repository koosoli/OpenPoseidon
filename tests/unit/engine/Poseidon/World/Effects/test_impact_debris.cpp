#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Effects/ImpactDebris.hpp>

using namespace Poseidon;
using namespace Poseidon::ImpactDebris;

namespace
{
Impact Bullet(float hit, Material m, float speed = 0.0f)
{
    Round r;
    r.hit = hit;
    r.speed = speed;
    return ModelImpact(r, m);
}
} // namespace

TEST_CASE("IMPACT-001: calibre tiers grow from pistol to heavy machine gun", "[ImpactDebris]")
{
    const Impact pistol = Bullet(5.0f, Material::Masonry);
    const Impact rifle = Bullet(8.0f, Material::Masonry);
    const Impact mg = Bullet(12.0f, Material::Masonry);
    const Impact heavy = Bullet(25.0f, Material::Masonry);
    CHECK(pistol.tier == Tier::Pistol);
    CHECK(rifle.tier == Tier::Rifle);
    CHECK(mg.tier == Tier::FullPower);
    CHECK(heavy.tier == Tier::Heavy);
    CHECK(pistol.markRadius < rifle.markRadius);
    CHECK(rifle.markRadius < mg.markRadius);
    CHECK(mg.markRadius < heavy.markRadius);
    CHECK(pistol.pieces < rifle.pieces);
    CHECK(rifle.maxPiece < heavy.maxPiece);
}

TEST_CASE("IMPACT-001: blasts throw bigger pieces than any bullet", "[ImpactDebris]")
{
    Round grenade;
    grenade.explosive = true;
    grenade.hit = 20.0f;
    grenade.indirectHit = 18.0f;
    grenade.indirectHitRange = 7.0f;
    Round rocket = grenade;
    rocket.indirectHit = 150.0f;
    rocket.indirectHitRange = 10.0f;
    const Impact g = ModelImpact(grenade, Material::Masonry);
    const Impact r = ModelImpact(rocket, Material::Masonry);
    const Impact heavy = Bullet(25.0f, Material::Masonry);
    CHECK(g.tier == Tier::SmallBlast);
    CHECK(r.tier == Tier::BigBlast);
    CHECK(g.maxPiece > heavy.maxPiece);
    CHECK(r.pieces > g.pieces);
    CHECK(g.sparks > 0.0f);
    // blasts make their own holes; only bullets wear walls through
    CHECK(g.wearThreshold == 0.0f);
    CHECK(heavy.wearThreshold > 0.0f);
}

TEST_CASE("IMPACT-001: a spent round does less than a fresh one", "[ImpactDebris]")
{
    const Impact fresh = Bullet(12.0f, Material::Brick, 850.0f);
    const Impact spent = Bullet(12.0f, Material::Brick, 350.0f);
    CHECK(spent.energy < fresh.energy);
    CHECK(spent.tier <= fresh.tier);
}

TEST_CASE("IMPACT-001: materials shape the pieces", "[ImpactDebris]")
{
    CHECK(ClassifySurface("data\\drevo_prkna.paa") == Material::Wood);
    CHECK(ClassifySurface("data\\plech_rez.paa") == Material::Metal);
    CHECK(ClassifySurface("data\\cihla_zed.paa") == Material::Brick);
    CHECK(ClassifySurface("data\\beton_panel.paa") == Material::Concrete);
    CHECK(ClassifySurface("data\\omitka_bila.paa") == Material::Plaster);
    CHECK(ClassifySurface("data\\okno_sklo.paa") == Material::Glass);
    CHECK(ClassifySurface("") == Material::Masonry);
    CHECK(ClassifySurface(nullptr) == Material::Masonry);
    const Impact wood = Bullet(8.0f, Material::Wood);
    const Impact plaster = Bullet(8.0f, Material::Plaster);
    const Impact metal = Bullet(8.0f, Material::Metal);
    CHECK(wood.elongation > 2.0f);            // splinters
    CHECK(plaster.flatness < 0.5f);           // flakes
    CHECK(metal.sparks > 0.5f);               // sparks, not chips
    CHECK(metal.wearThreshold == 0.0f);       // a rifle never wears through a steel plate
    CHECK(wood.wearThreshold < Bullet(8.0f, Material::Concrete).wearThreshold);
}

TEST_CASE("IMPACT-001: detail falls with distance and stops at 300 m", "[ImpactDebris]")
{
    CHECK(DistanceDetail(10.0f) == 1.0f);
    CHECK(DistanceDetail(40.0f) == 1.0f);
    CHECK(DistanceDetail(100.0f) < 1.0f);
    CHECK(DistanceDetail(200.0f) < DistanceDetail(100.0f));
    CHECK(DistanceDetail(301.0f) == 0.0f);
    Round r;
    r.hit = 8.0f;
    const float srgb[3] = {0.5f, 0.5f, 0.5f};
    Burst b;
    CHECK(MakeBurst(r, Material::Masonry, Vector3(0, 1, 0), Vector3(0, 0, -1), Vector3(0, 0, 1), srgb, 10.0f, b));
    CHECK(b.pieces >= 10.0f);
    CHECK_FALSE(MakeBurst(r, Material::Masonry, Vector3(0, 1, 0), Vector3(0, 0, -1), Vector3(0, 0, 1), srgb, 320.0f, b));
}

TEST_CASE("IMPACT-001: the ground throws earth, sand or stone", "[ImpactDebris]")
{
    CHECK(ClassifyGround("#sand", "data\\pisek.pac") == Material::Sand);
    CHECK(ClassifyGround("", "data\\skala_01.pac") == Material::Rock);
    CHECK(ClassifyGround("#grass", "data\\trava.pac") == Material::Soil);
    CHECK(ClassifyGround(nullptr, nullptr) == Material::Soil);
    const Impact sand = Bullet(8.0f, Material::Sand);
    const Impact soil = Bullet(8.0f, Material::Soil);
    const Impact rock = Bullet(8.0f, Material::Rock);
    CHECK(sand.maxPiece < soil.maxPiece);   // a fine spray
    CHECK(sand.restitution < rock.restitution);
    CHECK(rock.sparks > 0.0f);
    CHECK(soil.wearThreshold == 0.0f);      // the ground is not worn through
}

TEST_CASE("IMPACT-004: every calibre knocks out several lumps, larger with the calibre", "[ImpactDebris]")
{
    const Impact pistol = Bullet(5.0f, Material::Masonry);
    const Impact rifle = Bullet(8.0f, Material::Masonry);
    const Impact mg = Bullet(12.0f, Material::Masonry);
    const Impact heavy = Bullet(25.0f, Material::Masonry);
    CHECK(pistol.lumps >= 2.0f);
    CHECK(rifle.lumps >= pistol.lumps);
    CHECK(mg.lumps > rifle.lumps);
    CHECK(heavy.lumps > mg.lumps);
    CHECK(pistol.lumpSize < rifle.lumpSize);
    CHECK(rifle.lumpSize < mg.lumpSize);
    CHECK(mg.lumpSize < heavy.lumpSize);
    // a lump is of a size with the crater it left, never larger than it
    CHECK(heavy.lumpSize < heavy.markRadius);
    CHECK(heavy.lumpSize > 0.035f);
    // a plate and a pane keep theirs
    CHECK(Bullet(12.0f, Material::Metal).lumps == 0.0f);
    CHECK(Bullet(12.0f, Material::Glass).lumps == 0.0f);

    Round round;
    round.hit = 25.0f;
    const float grey[3] = {0.5f, 0.5f, 0.5f};
    Burst chips, lumps;
    REQUIRE(MakeBurst(round, Material::Masonry, VZero, Vector3(0, 0, 1), Vector3(0, 0, -1), grey, 12.0f, chips));
    REQUIRE(MakeLumps(round, Material::Masonry, 12.0f, chips, lumps));
    CHECK(lumps.lumps);
    CHECK(lumps.pieces >= 5.0f);
    CHECK(lumps.pieces < chips.pieces);
    CHECK(lumps.maxPiece > chips.maxPiece * 0.9f);
    CHECK(lumps.speed < chips.speed);
    CHECK(lumps.dust == 0.0f);
}
