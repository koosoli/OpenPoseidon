#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Effects/PillarFracture.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

using namespace Poseidon::PillarFracture;

TEST_CASE("FRACTURE-002: the blocks of a pillar fill it exactly and fit one another", "[PillarFracture]")
{
    const Params params;
    const Pillar pillar = Build(params);
    REQUIRE(pillar.cells.size() > 200);
    REQUIRE(pillar.cells.size() < 700);
    double volume = 0.0;
    int oneSided = 0, tied = 0, grounded = 0;
    for (size_t i = 0; i < pillar.cells.size(); ++i)
    {
        const Cell& cell = pillar.cells[i];
        volume += cell.volume;
        tied += cell.tied ? 1 : 0;
        grounded += cell.grounded ? 1 : 0;
        // a hull Box3D takes
        CHECK(cell.corners.size() >= 4);
        CHECK(cell.corners.size() <= 64);
        // 10 to 60 cm: the reference's angular pieces
        const float extent = std::max({cell.hi.x - cell.lo.x, cell.hi.y - cell.lo.y, cell.hi.z - cell.lo.z});
        CHECK(extent > 0.1f);
        CHECK(extent < 0.7f);
        for (const Face& f : cell.faces)
        {
            if (f.neighbour < 0) continue;
            bool back = false;
            for (const Face& g : pillar.cells[size_t(f.neighbour)].faces) back = back || g.neighbour == int(i);
            if (!back) ++oneSided;
        }
    }
    CHECK(volume == Catch::Approx(2.0 * params.halfX * 2.0 * params.halfZ * params.height).epsilon(0.001));
    CHECK(oneSided == 0);
    CHECK(tied > 50);
    CHECK(grounded > 5);
}

TEST_CASE("FRACTURE-002: a whole pillar stands, and a block with nothing under or beside it falls", "[PillarFracture]")
{
    const Pillar pillar = Build(Params());
    std::vector<uint8_t> held(pillar.cells.size(), 1), supported;
    Supported(pillar, held, supported);
    for (size_t i = 0; i < held.size(); ++i) CHECK(supported[i] == 1);
    // take away everything but one block that no bar runs through and that does not stand on the ground
    int lone = -1;
    for (size_t i = 0; i < pillar.cells.size(); ++i)
        if (!pillar.cells[i].tied && !pillar.cells[i].grounded) lone = int(i);
    REQUIRE(lone >= 0);
    held.assign(held.size(), 0);
    held[size_t(lone)] = 1;
    Supported(pillar, held, supported);
    CHECK(supported[size_t(lone)] == 0);
}

TEST_CASE("FRACTURE-002: a round strikes the first block in its way and passes where the blocks have gone", "[PillarFracture]")
{
    const Params params;
    const Pillar pillar = Build(params);
    std::vector<uint8_t> held(pillar.cells.size(), 1);
    float t = 0.0f;
    P3 normal;
    const int first = RayCell(pillar, held, {-3.0f, 1.8f, 0.1f}, {1, 0, 0}, 10.0f, t, normal);
    REQUIRE(first >= 0);
    CHECK(t == Catch::Approx(3.0f - params.halfX).margin(0.001));
    CHECK(normal.x == Catch::Approx(-1.0f));
    // with that block gone the round goes deeper
    held[size_t(first)] = 0;
    float deeper = 0.0f;
    const int second = RayCell(pillar, held, {-3.0f, 1.8f, 0.1f}, {1, 0, 0}, 10.0f, deeper, normal);
    REQUIRE(second >= 0);
    CHECK(second != first);
    CHECK(deeper > t);
    // and with a storey gone it passes
    for (size_t i = 0; i < held.size(); ++i)
        if (pillar.cells[i].hi.y > 1.5f && pillar.cells[i].lo.y < 2.1f) held[i] = 0;
    CHECK(RayCell(pillar, held, {-3.0f, 1.8f, 0.1f}, {1, 0, 0}, 10.0f, deeper, normal) < 0);
}

TEST_CASE("FRACTURE-003: a block cut into fragments is filled by them exactly, and they are small", "[PillarFracture]")
{
    const Pillar pillar = Build(Params());
    int cut = 0;
    for (size_t i = 0; i < pillar.cells.size(); i += 7)
    {
        const Cell& block = pillar.cells[i];
        const std::vector<Cell> fragments = Subdivide(block, std::max(0.085f, std::cbrt(block.volume / 22.0f)), 28, uint32_t(i) + 5u);
        REQUIRE(!fragments.empty());
        CHECK(fragments.size() <= 28);
        double volume = 0.0;
        for (size_t k = 0; k < fragments.size(); ++k)
        {
            const Cell& piece = fragments[k];
            volume += piece.volume;
            CHECK(piece.corners.size() >= 4);
            CHECK(piece.corners.size() <= 64);
            for (const Face& f : piece.faces)
            {
                // a sibling, the pillar's outside, or the block beyond
                CHECK(f.neighbour < int(fragments.size()));
                if (f.neighbour >= 0) CHECK(f.neighbour != int(k));
                if (f.neighbour <= -2) CHECK(-2 - f.neighbour < int(pillar.cells.size()));
            }
        }
        CHECK(volume == Catch::Approx(double(block.volume)).epsilon(0.002));
        if (fragments.size() > 1)
        {
            ++cut;
            for (const Cell& piece : fragments) CHECK(piece.volume < block.volume);
        }
    }
    CHECK(cut > 20);
}

TEST_CASE("FRACTURE-CALIBER: the CWA rounds by their real calibre", "[PillarFracture]")
{
    struct Expect
    {
        const char* ammo;
        float hit, mm;
        Weapon weapon;
    };
    const Expect rounds[] = {
        {"BulletSingle", 9.0f, 5.56f, Weapon::Rifle},     {"BulletSingleW", 9.0f, 5.56f, Weapon::Rifle},
        {"BulletFullAutoE", 9.0f, 5.45f, Weapon::Rifle},  {"BulletBurstG", 9.0f, 7.62f, Weapon::Rifle},
        {"BulletSniper", 12.0f, 7.62f, Weapon::Rifle},    {"Bullet7_6", 8.0f, 7.62f, Weapon::MachineGun},
        {"bullet7_6w", 8.0f, 7.62f, Weapon::MachineGun},  {"Bullet12_7", 13.0f, 12.7f, Weapon::HeavyMG},
        {"Bullet12_7E", 13.0f, 12.7f, Weapon::HeavyMG},   {"Bullet4x20", 30.0f, 20.0f, Weapon::Cannon},
        {"Bullet4x23", 30.0f, 23.0f, Weapon::Cannon},     {"Bullet30", 40.0f, 30.0f, Weapon::Cannon},
        {"Shell73", 250.0f, 73.0f, Weapon::Shell},        {"Heat120", 500.0f, 120.0f, Weapon::Shell},
        {"Shell125", 600.0f, 125.0f, Weapon::Shell},
    };
    for (const Expect& e : rounds)
    {
        INFO(e.ammo);
        const Calibre c = CalibreOf(e.ammo, e.hit);
        CHECK(c.from == Calibre::From::Table);
        CHECK(c.mm == Catch::Approx(e.mm));
        CHECK(c.weapon == e.weapon);
    }
    // the hit no longer decides: the M16's 9 and the sniper's 12 are both rifles, the 12.7's 13 heavy
    CHECK(CalibreOf("BulletSniper", 12.0f).weapon != WeaponByHit(12.0f));
    CHECK(WeaponByHit(9.0f) == Weapon::Rifle);
    CHECK(WeaponByHit(8.0f) == Weapon::Rifle);
    CHECK(WeaponByHit(13.0f) == Weapon::HeavyMG);
    CHECK(WeaponByHit(5.0f) == Weapon::Pistol);
    CHECK(WeaponByHit(80.0f) == Weapon::Shell);
}

TEST_CASE("FRACTURE-CALIBER: a name not in the table is read for its calibre, else the hit decides", "[PillarFracture]")
{
    struct Expect
    {
        const char* ammo;
        float mm;
        Weapon weapon;
    };
    const Expect named[] = {
        {"Bullet9x19", 9.0f, Weapon::Pistol},       {"Bullet9x18", 9.0f, Weapon::Pistol},
        {"Bullet7_62x25", 7.62f, Weapon::Pistol},   {"Bullet7_62x39", 7.62f, Weapon::Rifle},
        {"Bullet5_56x45", 5.56f, Weapon::Rifle},    {"Bullet5_45", 5.45f, Weapon::Rifle},
        {"Bullet14_5", 14.5f, Weapon::HeavyMG},     {"Bullet12_7x108", 12.7f, Weapon::HeavyMG},
        {"Bullet2x23", 23.0f, Weapon::Cannon},      {"Bullet25mm", 25.0f, Weapon::Cannon},
        {"Shell100", 100.0f, Weapon::Shell},        {"TokarevBullet", 7.62f, Weapon::Pistol},
        {"BerettaAmmo", 9.0f, Weapon::Pistol},
    };
    for (const Expect& e : named)
    {
        INFO(e.ammo);
        const Calibre c = CalibreOf(e.ammo, 9.0f);
        CHECK(c.from != Calibre::From::Hit);
        CHECK(c.mm == Catch::Approx(e.mm));
        CHECK(c.weapon == e.weapon);
    }
    for (const char* unknown : {"Heat", "MyMagicRound", "", static_cast<const char*>(nullptr)})
    {
        const Calibre c = CalibreOf(unknown, 13.0f);
        CHECK(c.from == Calibre::From::Hit);
        CHECK(c.mm == 0.0f);
        CHECK(c.weapon == Weapon::HeavyMG);
    }
}

TEST_CASE("FRACTURE-CALIBER: what each class breaks out, and which land with dust", "[PillarFracture]")
{
    // landing dust from 12.7 mm up
    CHECK_FALSE(YieldOf(Weapon::Pistol).landingDust);
    CHECK_FALSE(YieldOf(Weapon::Rifle).landingDust);
    CHECK_FALSE(YieldOf(Weapon::MachineGun).landingDust);
    CHECK(YieldOf(Weapon::HeavyMG).landingDust);
    CHECK(YieldOf(Weapon::Cannon).landingDust);
    CHECK(YieldOf(CalibreOf("Bullet12_7", 13.0f).weapon).landingDust);
    CHECK(HeavyFromMm == Catch::Approx(12.7f));
    // the small pieces a round takes, over every roll
    auto range = [](Weapon w, int& lo, int& hi) {
        lo = 99;
        hi = -1;
        for (uint32_t s = 0; s < 2000; ++s)
        {
            const int n = SmallCount(YieldOf(w), [&](int k) { return Hash(s, 40u + uint32_t(k)); });
            lo = std::min(lo, n);
            hi = std::max(hi, n);
        }
    };
    int lo = 0, hi = 0;
    range(Weapon::Pistol, lo, hi);
    CHECK((lo == 1 && hi == 1));
    range(Weapon::Rifle, lo, hi);
    CHECK((lo == 1 && hi == 2));
    range(Weapon::MachineGun, lo, hi);
    CHECK((lo == 1 && hi == 2));
    range(Weapon::HeavyMG, lo, hi);
    CHECK((lo == 3 && hi == 5));
    // larger calibres: small AND larger pieces
    CHECK(YieldOf(Weapon::HeavyMG).largeChance > 0.0f);
    CHECK(YieldOf(Weapon::Rifle).largeChance == 0.0f);
    CHECK(YieldOf(Weapon::Cannon).wholeBlock);
    CHECK(YieldOf(Weapon::Cannon).neighbourSplinters > 0);
    CHECK(YieldOf(Weapon::Shell).carve);
}
