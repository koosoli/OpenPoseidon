// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>

// Open Poseidon's own Virtual Arsenal: a native screen over the running mission where every
// piece of equipment the loaded content has (OPArsenalCatalog) is chosen and put on a unit at
// once. Laid out as Arma 3's Virtual Arsenal is (owner, 29.11.: "1:1 like Arma 3, blue instead of
// orange"): icon tabs down each edge (left: what he holds and wears; right: weapon attachments and
// cargo), the open tab's list beside them, value bars and the item's name at the bottom centre, a
// button bar along the bottom (Close, Hide, Random, Camera | Save, Load, Export, Import), a message
// line at the top. A camera orbits the unit in the middle (drag, wheel zooms); Backspace hides the
// interface. Our own icons (assets\arsenal\icons) and Open Poseidon's blue; no Arma 3 interface data.
//
// It is not Arma 3's arsenal (that is the Arma 3 screen run by BIS_fnc_arsenal, a separate task
// on MrDudeX-arma3) and needs nothing of Arma 3: with CWA alone it lists CWA's weapons,
// magazines, binoculars and night vision; Arma 1 / 2 add theirs when mounted, Arma 3 its
// uniforms, vests, headgear, goggles, backpacks, attachments and items.
//
// Everything is put on through the same script commands a mission uses (addWeapon,
// forceAddUniform, addVest, linkItem, addPrimaryWeaponItem, ...), so the arsenal builds no
// second way of dressing a man. Loadouts are getUnitLoadout / setUnitLoadout arrays, kept in
// <user>\Config\op-arsenal-loadouts.txt and exported to the clipboard as a setUnitLoadout line.
//
// Entry points: the main menu's ARSENAL entry (an empty scene, assets\arsenal), the script
// commands below, and the self-test.
//
//   opArsenal unit            opens the arsenal on `unit` (true when it opened)
//   opArsenalIsOpen           whether it is open
//   opArsenalSelfTest unit    opens it and puts every item on once through the screen's own
//                             path, reads each back and logs "OPARSENAL ..." lines; returns
//                             [[category, n, ok, model], ...]
//   OP_ARSENAL_SELFTEST=1     (environment) the arsenal mission runs the self-test on start

namespace Poseidon
{
class Person;
}

namespace Poseidon::OPArsenal
{
constexpr int kIdd = 62400;
constexpr int kMenuId = 62490; // the main menu's ARSENAL entry

// A file of the arsenal's under assets\ (scenes, icons): the game folder's, else beside the build
// (<build>\assets or, for <folder>\bin\, <folder>\assets), so a test build needs nothing copied
// into the game. The relative path when it is nowhere.
std::string AssetPath(const std::string& relative);

// The arsenal mission shipped with the engine (assets\arsenal): its mission.sqm path.
std::string MissionFile();

// Open on `unit` over the running mission; false when there is no unit or it is open already.
bool Open(Person* unit);
bool IsOpen();
} // namespace Poseidon::OPArsenal
