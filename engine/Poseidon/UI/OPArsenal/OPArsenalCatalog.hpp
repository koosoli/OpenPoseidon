// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Open Poseidon's own Virtual Arsenal: the catalogue of everything a man can wear or carry.
//
// It is read from the configs that are loaded right now -- CWA's own CfgWeapons (with every
// add-on merged into it) and, when --arma1 / --arma2 / --arma3 mounted a game, that game's
// private config tree (Arma1Compat::ConfigRoot) -- and sorted into the arsenal's categories.
// Nothing here touches the world or a unit, so it can be built and tested from a config text.
//
// What decides a category (see the BI wiki "ItemInfo Config Reference" for the item codes):
//   CWA (one CfgWeapons class can be a weapon AND a magazine): scopeWeapon / weaponType for the
//     weapon, scopeMagazine / magazineType / count for the magazine; Throw and Put's muzzles are
//     the throwables.
//   Arma 1-3: CfgWeapons type 1 primary, 2 handgun, 4 launcher, 4096 binocular (simulation
//     NVGoggles: night vision), 131072 item -- ItemInfo type 801 uniform, 701 vest, 605 headgear,
//     616 night vision, 101 muzzle, 201 optic, 301 pointer, 302 bipod; ItemMap / ItemCompass /
//     ItemWatch / ItemRadio / ItemGPS the linked items; anything else an inventory item.
//     CfgMagazines (Throw / Put's magazines are throwables), CfgGlasses (Arma 3), CfgVehicles
//     with isBackpack (Arma 2 OA, Arma 3). scopeArsenal wins over scope where a class has it.
//   Identity (Arma 3's Face and Voice tabs): CWA's CfgFaces (classes with a name, not disabled, not
//     Default) and CfgVoice >> voices -- the lists the engine's setFace / setSpeaker know.

#include <string>
#include <vector>

namespace Poseidon
{
class ParamEntry; // IO/ParamFile/ParamFile.hpp
}

namespace Poseidon::OPArsenal
{
enum class Category : int
{
    Primary,
    Launcher,
    Handgun,
    Uniform,
    Vest,
    Headgear,
    Goggles,
    Backpack,
    NightVision,
    Binocular,
    Optic,
    Muzzle,
    Pointer,
    Bipod,
    LinkedItem,
    Magazine,
    Throwable,
    Item,
    Face,  // CfgFaces (CWA's own faces; setFace)
    Voice, // CfgVoice >> voices (setSpeaker)
    Count
};

constexpr int kCategoryCount = static_cast<int>(Category::Count);

enum class Origin : int
{
    CWA,
    Arma1,
    Arma2,
    Arma3,
};

// German labels: the owner's language; the arsenal is Open Poseidon's own screen.
const char* CategoryLabel(Category category);
const char* OriginLabel(Origin origin);
// A weapon the man holds (primary, launcher, handgun, and for CWA / Arma 1 / 2 the binocular and
// night vision, which are weapons there).
bool IsWeaponCategory(Category category, Origin origin);

struct Item
{
    std::string className;
    std::string displayName; // as the config writes it ("$STR_..." is localised by the screen)
    std::string picture;     // as the config writes it
    std::string source;      // the CfgPatches class that lists it, else empty
    Category category = Category::Item;
    Origin origin = Origin::CWA;
    float mass = 0; // Arma 3's mass (WeaponSlotsInfo / ItemInfo), 0 when none
    int count = 0;  // a magazine's rounds
    // the arsenal's value bars (0 when the config has none): a weapon's rounds per minute and range
    // (its first mode's reloadTime / maxRange), worn gear's armour (Arma 3 HitpointsProtectionInfo,
    // the highest) and a container's load (maximumLoad of its container class)
    float rpm = 0;
    float range = 0;
    float armor = 0;
    float load = 0;
    std::vector<std::string> magazines; // a weapon's magazines, its muzzles' in order
};

// CWA's own CfgWeapons under `root` (the config root: CfgWeapons and CfgPatches below it).
std::vector<Item> CollectCwa(const ParamEntry& root);
// A mounted game's config root (generation 1, 2 or 3).
std::vector<Item> CollectMounted(const ParamEntry& root, int generation);
// Both, CWA first; `mounted` may be null.
std::vector<Item> Collect(const ParamEntry* cwa, const ParamEntry* mounted, int generation);

// The weapon slot an Arma 3 attachment item fits, from WeaponSlotsInfo of `weapon`
// (CowsSlot, MuzzleSlot, PointerSlot, UnderBarrelSlot): whether `attachment` is listed there
// (compatibleItems as an array or as a class of item = 1 entries). Used by the self-test to find
// a weapon an attachment can go on.
bool AttachmentFits(const ParamEntry& weapon, const std::string& attachment);
} // namespace Poseidon::OPArsenal
