// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/UI/OPArsenal/OPArsenalCatalog.hpp>

#include <cstring>
#include <string>
#include <vector>

// Synthetic configs (no game data): how the arsenal sorts CWA's one-class-two-roles weapons and
// Arma 3's items into its categories.
using namespace Poseidon::OPArsenal;

namespace
{
void ParseInto(ParamFile& pf, const char* text)
{
    QIStream in(text, strlen(text));
    pf.Parse(in);
}

const Item* FindItem(const std::vector<Item>& items, const char* cls, Category category)
{
    for (const Item& item : items)
        if (item.className == cls && item.category == category)
            return &item;
    return nullptr;
}

int CountOf(const std::vector<Item>& items, Category category)
{
    int n = 0;
    for (const Item& item : items)
        n += item.category == category;
    return n;
}

const char* kCwa = R"(
class CfgPatches
{
    class MyAddon { units[]={}; weapons[]={"MyRifle"}; };
};
class CfgWeapons
{
    class Default { scopeWeapon=0; scopeMagazine=0; weaponType=0; magazineType=0; count=0; muzzles[]={"this"}; magazines[]={}; };
    class M16 : Default { scopeWeapon=2; scopeMagazine=2; weaponType=1; magazineType=256; count=30; displayName="M16"; magazines[]={"M16"}; };
    class MyRifle : M16 { displayName="Mine"; };
    class LAW : Default { scopeWeapon=2; scopeMagazine=2; weaponType=16; magazineType=512; count=1; magazines[]={"LAW"}; };
    class Glock : Default { scopeWeapon=2; scopeMagazine=2; weaponType=2; magazineType=32; count=15; magazines[]={"Glock"}; };
    class Binocular : Default { scopeWeapon=2; weaponType=4096; };
    class NVGoggles : Binocular {};
    class HandGrenade : Default { scopeMagazine=2; magazineType=256; count=1; };
    class Throw : Default { scopeWeapon=1; muzzles[]={"HandGrenadeMuzzle"}; class HandGrenadeMuzzle { magazines[]={"HandGrenade"}; }; };
    class TankGun : Default { scopeWeapon=2; scopeMagazine=2; weaponType=65536; magazineType=0; count=20; };
    class Hidden : Default { scopeWeapon=1; weaponType=1; };
};
)";

const char* kArma3 = R"(
class CfgPatches { class A3_Weapons_F { weapons[]={"arifle_MX_F"}; units[]={"B_AssaultPack_khk"}; }; };
class CfgWeapons
{
    class Default { scope=0; type=0; muzzles[]={"this"}; magazines[]={}; };
    class Rifle_Base_F : Default
    {
        type=1;
        reloadTime=0.1;
        maxRange=500;
        class WeaponSlotsInfo
        {
            mass=80;
            class CowsSlot { compatibleItems[]={"optic_Aco"}; };
            class MuzzleSlot { class compatibleItems { muzzle_snds_H=1; }; };
        };
    };
    class arifle_MX_F : Rifle_Base_F { scope=2; displayName="$STR_A3_MX"; magazines[]={"mag_65x39_caseless"}; };
    class arifle_MX_hidden : arifle_MX_F { scopeArsenal=0; };
    class hgun_P07_F : Default { scope=2; type=2; magazines[]={"mag_9x21"}; };
    class launch_NLAW_F : Default { scope=2; type=4; };
    class Binocular : Default { scope=2; type=4096; simulation="Binocular"; };
    class ItemCore : Default { type=131072; class ItemInfo { type=0; }; };
    class U_B_CombatUniform_mcam : ItemCore { scope=2; class ItemInfo { type=801; mass=40; }; };
    class V_PlateCarrier1_rgr : ItemCore { scope=2; class ItemInfo { type=701; containerClass="Supply120"; class HitpointsProtectionInfo { class Chest { armor=16; }; class Neck { armor=8; }; }; }; };
    class H_HelmetB : ItemCore { scope=2; class ItemInfo { type=605; }; };
    class NVGoggles : ItemCore { scope=2; class ItemInfo { type=616; }; };
    class optic_Aco : ItemCore { scope=2; class ItemInfo { type=201; }; };
    class muzzle_snds_H : ItemCore { scope=2; class ItemInfo { type=101; }; };
    class acc_flashlight : ItemCore { scope=2; class ItemInfo { type=301; }; };
    class bipod_01_F_snd : ItemCore { scope=2; class ItemInfo { type=302; }; };
    class ItemMap : ItemCore { scope=2; simulation="ItemMap"; };
    class FirstAidKit : ItemCore { scope=2; class ItemInfo { type=401; }; };
    class Throw : Default { scope=1; muzzles[]={"HandGrenadeMuzzle"}; class HandGrenadeMuzzle { magazines[]={"HandGrenade"}; }; };
};
class CfgMagazines
{
    class Default { scope=0; count=0; };
    class mag_65x39_caseless : Default { scope=2; count=30; mass=12; };
    class HandGrenade : Default { scope=2; count=1; };
    class FakeHidden : Default { scope=1; count=5; };
};
class CfgGlasses
{
    class None { scope=2; model=""; };
    class G_Combat { scope=2; model="\A3\characters_f\heads\glasses\g_combat"; };
};
class CfgVehicles
{
    class Bag_Base { scope=1; isBackpack=1; };
    class B_AssaultPack_khk : Bag_Base { scope=2; maximumLoad=160; };
    class Supply120 { maximumLoad=120; };
    class B_Soldier_F { scope=2; };
};
)";
} // namespace

TEST_CASE("OP arsenal: CWA weapons and magazines", "[op-arsenal]")
{
    ParamFile pf;
    ParseInto(pf, kCwa);
    const std::vector<Item> items = CollectCwa(pf);

    REQUIRE(FindItem(items, "M16", Category::Primary) != nullptr);
    REQUIRE(FindItem(items, "M16", Category::Magazine) != nullptr); // one class, both roles
    REQUIRE(FindItem(items, "M16", Category::Magazine)->count == 30);
    REQUIRE(FindItem(items, "LAW", Category::Launcher) != nullptr);
    REQUIRE(FindItem(items, "Glock", Category::Handgun) != nullptr);
    REQUIRE(FindItem(items, "Glock", Category::Magazine) != nullptr); // handgun magazine bits
    REQUIRE(FindItem(items, "Binocular", Category::Binocular) != nullptr);
    REQUIRE(FindItem(items, "NVGoggles", Category::NightVision) != nullptr);
    REQUIRE(FindItem(items, "HandGrenade", Category::Throwable) != nullptr);
    REQUIRE(FindItem(items, "TankGun", Category::Primary) == nullptr);  // hard mounted
    REQUIRE(FindItem(items, "TankGun", Category::Magazine) == nullptr); // vehicle ammo
    REQUIRE(FindItem(items, "Hidden", Category::Primary) == nullptr);   // not public
    REQUIRE(FindItem(items, "Throw", Category::Primary) == nullptr);

    const Item* mine = FindItem(items, "MyRifle", Category::Primary);
    REQUIRE(mine != nullptr);
    REQUIRE(mine->source == "MyAddon");
    REQUIRE(mine->magazines == std::vector<std::string>{"M16"});
    REQUIRE(mine->origin == Origin::CWA);
}

TEST_CASE("OP arsenal: CWA faces and voices", "[op-arsenal]")
{
    ParamFile pf;
    ParseInto(pf, R"(
class CfgWeapons { class Default {}; };
class CfgFaces
{
    class Default { name="Default"; texture=""; };
    class Face1 { name="Face 1"; texture="face01"; };
    class Face2 { name="Face 2"; texture="face02"; };
    class Custom { name="Custom"; disabled=1; };
    class NoName { texture="x"; };
};
class CfgVoice
{
    voices[]={"Adam","Dan"};
    class Adam { name="Adam"; };
    class Dan { name="Dan"; };
    class Words {};
};
)");
    const std::vector<Item> items = CollectCwa(pf);
    REQUIRE(CountOf(items, Category::Face) == 2);
    REQUIRE(FindItem(items, "Face1", Category::Face) != nullptr);
    REQUIRE(FindItem(items, "Face1", Category::Face)->displayName == "Face 1");
    REQUIRE(FindItem(items, "Default", Category::Face) == nullptr);
    REQUIRE(FindItem(items, "Custom", Category::Face) == nullptr);
    REQUIRE(CountOf(items, Category::Voice) == 2);
    REQUIRE(FindItem(items, "Dan", Category::Voice) != nullptr);
    REQUIRE(FindItem(items, "Words", Category::Voice) == nullptr);
    REQUIRE(std::string(CategoryLabel(Category::Face)) == "Gesicht");
}

TEST_CASE("OP arsenal: Arma 3 gear by ItemInfo type", "[op-arsenal]")
{
    ParamFile pf;
    ParseInto(pf, kArma3);
    const std::vector<Item> items = CollectMounted(pf, 3);

    REQUIRE(FindItem(items, "arifle_MX_F", Category::Primary) != nullptr);
    REQUIRE(FindItem(items, "arifle_MX_hidden", Category::Primary) == nullptr); // scopeArsenal 0
    REQUIRE(FindItem(items, "hgun_P07_F", Category::Handgun) != nullptr);
    REQUIRE(FindItem(items, "launch_NLAW_F", Category::Launcher) != nullptr);
    REQUIRE(FindItem(items, "Binocular", Category::Binocular) != nullptr);
    REQUIRE(FindItem(items, "U_B_CombatUniform_mcam", Category::Uniform) != nullptr);
    REQUIRE(FindItem(items, "V_PlateCarrier1_rgr", Category::Vest) != nullptr);
    REQUIRE(FindItem(items, "H_HelmetB", Category::Headgear) != nullptr);
    REQUIRE(FindItem(items, "NVGoggles", Category::NightVision) != nullptr);
    REQUIRE(FindItem(items, "optic_Aco", Category::Optic) != nullptr);
    REQUIRE(FindItem(items, "muzzle_snds_H", Category::Muzzle) != nullptr);
    REQUIRE(FindItem(items, "acc_flashlight", Category::Pointer) != nullptr);
    REQUIRE(FindItem(items, "bipod_01_F_snd", Category::Bipod) != nullptr);
    REQUIRE(FindItem(items, "ItemMap", Category::LinkedItem) != nullptr);
    REQUIRE(FindItem(items, "FirstAidKit", Category::Item) != nullptr);
    REQUIRE(FindItem(items, "mag_65x39_caseless", Category::Magazine) != nullptr);
    REQUIRE(FindItem(items, "HandGrenade", Category::Throwable) != nullptr);
    REQUIRE(FindItem(items, "FakeHidden", Category::Magazine) == nullptr);
    REQUIRE(FindItem(items, "G_Combat", Category::Goggles) != nullptr);
    REQUIRE(FindItem(items, "None", Category::Goggles) == nullptr); // no model
    REQUIRE(FindItem(items, "B_AssaultPack_khk", Category::Backpack) != nullptr);
    REQUIRE(CountOf(items, Category::Backpack) == 1); // Bag_Base is not public, the soldier no bag

    const Item* mx = FindItem(items, "arifle_MX_F", Category::Primary);
    REQUIRE(mx->source == "A3_Weapons_F");
    REQUIRE(mx->mass == 80);
    REQUIRE(mx->origin == Origin::Arma3);
    REQUIRE(mx->magazines == std::vector<std::string>{"mag_65x39_caseless"});
    REQUIRE(FindItem(items, "U_B_CombatUniform_mcam", Category::Uniform)->mass == 40);
    REQUIRE(mx->rpm > 599.0f);
    REQUIRE(mx->range == 500);
    const Item* vest = FindItem(items, "V_PlateCarrier1_rgr", Category::Vest);
    REQUIRE(vest->armor == 16);
    REQUIRE(vest->load == 120);
    REQUIRE(FindItem(items, "B_AssaultPack_khk", Category::Backpack)->load == 160);

    // Arma 3 night vision is a linked item, CWA's a weapon
    REQUIRE_FALSE(IsWeaponCategory(Category::NightVision, Origin::Arma3));
    REQUIRE(IsWeaponCategory(Category::NightVision, Origin::CWA));
}

TEST_CASE("OP arsenal: attachments fit by WeaponSlotsInfo", "[op-arsenal]")
{
    ParamFile pf;
    ParseInto(pf, kArma3);
    const ParamEntry* mx = pf.FindEntry("CfgWeapons")->FindEntry("arifle_MX_F");
    REQUIRE(mx != nullptr);
    REQUIRE(AttachmentFits(*mx, "optic_Aco"));     // array form
    REQUIRE(AttachmentFits(*mx, "muzzle_snds_H")); // class form, inherited from the base
    REQUIRE_FALSE(AttachmentFits(*mx, "acc_flashlight"));
}

TEST_CASE("OP arsenal: Collect merges CWA and the mounted game", "[op-arsenal]")
{
    ParamFile cwa, a3;
    ParseInto(cwa, kCwa);
    ParseInto(a3, kArma3);
    const std::vector<Item> items = Collect(&cwa, &a3, 3);
    REQUIRE(FindItem(items, "M16", Category::Primary) != nullptr);
    REQUIRE(FindItem(items, "arifle_MX_F", Category::Primary) != nullptr);
    for (size_t i = 1; i < items.size(); i++)
        REQUIRE(items[i - 1].category <= items[i].category); // grouped by category
    REQUIRE(Collect(&cwa, nullptr, 0).size() == CollectCwa(cwa).size());
}
