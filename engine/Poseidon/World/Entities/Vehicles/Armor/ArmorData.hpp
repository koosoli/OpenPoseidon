// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Vehicle armour: the data an entry holds (VehicleArmor.cpp reads it from CfgVBS1RArmor /
// CfgVBS1RPenetration, ArmorData.cpp builds in a default table so the stock tanks have armour without
// any config).  Internal to the armour lane.

#include <Poseidon/Foundation/Strings/RString.hpp>

#include <vector>

namespace Poseidon
{
namespace ArmorData
{
// the contract's module kinds
enum ModKind
{
    MKCrew = 0,
    MKEngine,
    MKTransmission,
    MKFuel,
    MKAmmo,
    MKBreech,
    MKTurretDrive,
    MKSight,
    MKRadio,
    MKTrack,
    MKBarrel,
    MKCount
};
inline const char* ModKindName(int k)
{
    static const char* const n[MKCount] = {"crew",        "engine", "transmission", "fuel",  "ammo", "breech",
                                           "turretdrive", "sight",  "radio",        "track", "barrel"};
    return k >= 0 && k < MKCount ? n[k] : "?";
}

struct Zone
{
    RString name;
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}; // armour frame (config) or 0..1 of the reference box (norm)
    float ke = 0, ce = 0;
    int turret = 0; // 0 hull, 1 turret (yaw 0), 2 gun
    bool external = false;
    bool facing = false;
    float facingDir[3] = {0, 1, 0};
    float facingMin = 0;
};
struct Module
{
    RString name, seat;
    int kind = MKCrew;
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    float hp = 1;
    int turret = 0;
    bool blowout = false;
};
struct VehicleEntry
{
    RString cls, model;
    std::vector<Module> modules;
    bool light = false;
    bool visualSlope = false;
    // The boxes are fractions (0..1 along x right, y up, z forward) of the reference box of their frame -
    // the model's fire geometry measured at load (hull components, turret components, gun components) -
    // so the built-in table needs no model numbers.  Config entries give real boxes.
    bool normalised = false;
    float blastImpulse = 0.05f;
    std::vector<Zone> zones;
};
struct AmmoEntry
{
    RString cls;
    int kind = 0;
    std::vector<float> pen; // range, mm pairs
    float penFlat = 0;
    float ricochet = 0;
    float fuseFail = 0;
    float spall = 1;
    bool topAttack = false;
};

// The built-in tables (ArmorData.cpp); nullptr when the class has none.
const VehicleEntry* BuiltinVehicle(const char* cls);
const AmmoEntry* BuiltinAmmo(const char* cls);
} // namespace ArmorData
} // namespace Poseidon
