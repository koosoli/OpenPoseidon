// Per-weapon animation sets and the magazine bone (ManAnimSets.hpp), ported from VBS1 Remastered (GPLv3).
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Entities/Infantry/ManAnimSets.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>

using namespace Poseidon;
using namespace Poseidon::ManAnimSets;

TEST_CASE("an animation set replaces the moves that play a listed stock file", "[anim-sets][infantry]")
{
    const std::vector<Replacement> set = ParseReplacements({"ca\\anims\\Reload.rtm", "m16a4\\reload_m16.rtm", //
                                                            "walk.rtm", "m16a4\\walk_m16.rtm"});
    REQUIRE(set.size() == 2);

    SECTION("a full path matches whatever its case or slashes")
    {
        const Replacement* r = FindReplacement(set, "\\CA/anims/RELOAD.RTM");
        REQUIRE(r != nullptr);
        REQUIRE(r->to == "m16a4\\reload_m16.rtm");
    }
    SECTION("a bare file name in the set matches that file in any folder")
    {
        const Replacement* r = FindReplacement(set, "ca\\anims\\Walk.rtm");
        REQUIRE(r != nullptr);
        REQUIRE(r->to == "m16a4\\walk_m16.rtm");
    }
    SECTION("a move the set does not list stays stock")
    {
        REQUIRE(FindReplacement(set, "ca\\anims\\stand.rtm") == nullptr);
        REQUIRE(FindReplacement(set, "") == nullptr);
        REQUIRE(FindReplacement(set, nullptr) == nullptr);
    }
    SECTION("a full path in the set does not match the same file in another folder")
    {
        REQUIRE(FindReplacement(set, "other\\Reload.rtm") == nullptr);
    }
}

TEST_CASE("a malformed replace[] loses only its bad pairs", "[anim-sets][infantry]")
{
    // odd tail, an empty side
    const auto set = ParseReplacements({"a.rtm", "b.rtm", "", "c.rtm", "d.rtm", ""});
    REQUIRE(set.size() == 1);
    REQUIRE(FindReplacement(set, "a.rtm") != nullptr);
    REQUIRE(ParseReplacements({}).empty());
    REQUIRE(ParseReplacements({"lonely.rtm"}).empty());
    // the first listing of a file wins
    const auto twice = ParseReplacements({"a.rtm", "first.rtm", "a.rtm", "second.rtm"});
    REQUIRE(FindReplacement(twice, "a.rtm")->to == "first.rtm");
}

TEST_CASE("the magazine bone: in the well, gone, out, or not animated", "[anim-sets][infantry]")
{
    const Matrix4 gun(MTranslation, Vector3(0.2f, 1.1f, 0.4f));

    SECTION("an animation without the bone reads as identity: the model's magazine stays")
    {
        REQUIRE(ClassifyMagazineBone(Matrix4(MIdentity), gun) == MagBoneState::Absent);
    }
    SECTION("the bone on the weapon bone is a magazine in the rifle")
    {
        REQUIRE(ClassifyMagazineBone(gun, gun) == MagBoneState::InWell);
    }
    SECTION("a bone squashed to nothing is no magazine anywhere")
    {
        REQUIRE(ClassifyMagazineBone(Matrix4(MScale, 0.0f, 0.0f, 0.0f), gun) == MagBoneState::Gone);
        REQUIRE(ClassifyMagazineBone(Matrix4(MScale, 0.01f, 0.01f, 0.01f), gun) == MagBoneState::Gone);
    }
    SECTION("a bone elsewhere, at full size, is the magazine in the hand")
    {
        const Matrix4 inHand(MTranslation, Vector3(0.5f, 0.9f, 0.1f));
        REQUIRE(ClassifyMagazineBone(inHand, gun) == MagBoneState::Out);
        // turned over as well
        REQUIRE(ClassifyMagazineBone(Matrix4(MRotationX, 1.2f) * inHand, gun) == MagBoneState::Out);
    }
}

TEST_CASE("the magazine is hidden and redrawn only while a reload carries it", "[anim-sets][infantry]")
{
    SECTION("nothing changes for a weapon without a loose magazine model")
    {
        for (const MagBoneState s : {MagBoneState::Absent, MagBoneState::InWell, MagBoneState::Gone, MagBoneState::Out})
        {
            const MagazineDraw d = PlanMagazineDraw(true, false, s);
            REQUIRE_FALSE(d.hideModelMagazine);
            REQUIRE_FALSE(d.drawLooseMagazine);
        }
    }
    SECTION("nothing changes unless a reload is animating")
    {
        for (const MagBoneState s : {MagBoneState::Absent, MagBoneState::InWell, MagBoneState::Gone, MagBoneState::Out})
        {
            const MagazineDraw d = PlanMagazineDraw(false, true, s);
            REQUIRE_FALSE(d.hideModelMagazine);
            REQUIRE_FALSE(d.drawLooseMagazine);
        }
    }
    SECTION("a reload with the bone: the model's magazine is hidden once it leaves the well")
    {
        REQUIRE_FALSE(PlanMagazineDraw(true, true, MagBoneState::Absent).hideModelMagazine);
        REQUIRE_FALSE(PlanMagazineDraw(true, true, MagBoneState::InWell).hideModelMagazine);
        const MagazineDraw gone = PlanMagazineDraw(true, true, MagBoneState::Gone);
        REQUIRE(gone.hideModelMagazine);
        REQUIRE_FALSE(gone.drawLooseMagazine); // between the pouch and the well: neither
        const MagazineDraw out = PlanMagazineDraw(true, true, MagBoneState::Out);
        REQUIRE(out.hideModelMagazine);
        REQUIRE(out.drawLooseMagazine);
    }
}

TEST_CASE("a weapon class declares a set and a reload move, and the defaults change nothing", "[anim-sets][infantry]")
{
    WeaponType stock;
    REQUIRE(stock._vbs1rAnimSet.GetLength() == 0);
    REQUIRE(stock._reloadMove.GetLength() == 0);
    REQUIRE_FALSE(stock._vbs1rMag);
    MagazineType mag;
    REQUIRE(mag._vbs1rReloadMove.GetLength() == 0);
}
