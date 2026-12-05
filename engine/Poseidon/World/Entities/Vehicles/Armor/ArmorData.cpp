// SPDX-License-Identifier: GPL-3.0-or-later
// Vehicle armour: the built-in table for the stock tanks and their ammunition.  The figures are rounded
// public ones (rolled-steel-equivalent mm along the plate's normal), in the manner of VBS1 Remastered's
// CfgVBS1RArmor data - it ships its own; these are written for the stock T-72 and M1A1 models, whose
// zone boxes are fractions of the hull / turret / gun fire geometry (see ArmorData.hpp).
#include <Poseidon/World/Entities/Vehicles/Armor/ArmorData.hpp>
#include <Poseidon/World/Entities/Vehicles/Armor/ArmorMaths.hpp>

#include <cstring>
#include <map>
#include <memory>
#include <string>

namespace Poseidon
{
namespace ArmorData
{
namespace
{
using ArmorMaths::KAp;
using ArmorMaths::KApfsds;
using ArmorMaths::KBullet;
using ArmorMaths::KHeat;

Zone Z(const char* name, int frame, float x0, float x1, float y0, float y1, float z0, float z1, float ke, float ce,
       bool external = false)
{
    Zone z;
    z.name = RString(name);
    z.turret = frame;
    z.lo[0] = x0, z.hi[0] = x1, z.lo[1] = y0, z.hi[1] = y1, z.lo[2] = z0, z.hi[2] = z1;
    z.ke = ke;
    z.ce = ce;
    z.external = external;
    return z;
}
Zone Facing(Zone z, float dx, float dy, float dz, float cosMin)
{
    z.facing = true;
    z.facingDir[0] = dx, z.facingDir[1] = dy, z.facingDir[2] = dz;
    z.facingMin = cosMin;
    return z;
}
Module M(const char* name, int kind, int frame, float x0, float x1, float y0, float y1, float z0, float z1, float hp,
         const char* seat = "", bool blowout = false)
{
    Module m;
    m.name = RString(name);
    m.kind = kind;
    m.turret = frame;
    m.lo[0] = x0, m.hi[0] = x1, m.lo[1] = y0, m.hi[1] = y1, m.lo[2] = z0, m.hi[2] = z1;
    m.hp = hp;
    m.seat = RString(seat);
    m.blowout = blowout;
    return m;
}

// The T-72: composite turret and glacis, thin sides, a carousel autoloader in the middle of the hull
// (a hit in it takes the vehicle).  Crew: driver in the hull front, gunner and commander in the turret.
std::unique_ptr<VehicleEntry> T72()
{
    auto v = std::make_unique<VehicleEntry>();
    v->cls = RString("T72");
    v->normalised = true;
    // hull (turret = 0).  First match wins: tracks, roof, rear, front, then the sides.
    v->zones.push_back(Z("TrackL", 0, 0, 0.16f, 0, 0.55f, 0, 1, 25, 25, true));
    v->zones.push_back(Z("TrackR", 0, 0.84f, 1, 0, 0.55f, 0, 1, 25, 25, true));
    v->zones.push_back(Z("HullRoof", 0, 0, 1, 0.88f, 1, 0, 1, 25, 25));
    v->zones.push_back(Z("HullRear", 0, 0, 1, 0, 1, 0, 0.12f, 30, 30));
    v->zones.push_back(Z("HullGlacis", 0, 0, 1, 0, 1, 0.84f, 1, 210, 330));
    v->zones.push_back(Z("HullSide", 0, 0, 1, 0, 1, 0, 1, 70, 70));
    // turret (turret = 1, yaw 0)
    v->zones.push_back(Facing(Z("TurretFront", 1, 0, 1, 0, 1, 0.55f, 1, 380, 520), 0, 0, 1, 0.5f));
    v->zones.push_back(Z("TurretRoof", 1, 0, 1, 0.86f, 1, 0, 1, 30, 30));
    v->zones.push_back(Z("TurretSide", 1, 0, 1, 0, 1, 0, 1, 90, 90));
    // the gun
    v->zones.push_back(Z("GunBarrel", 2, 0, 1, 0, 1, 0, 1, 40, 40, true));
    // modules (the carousel's blowout = 0: it cooks off the whole vehicle)
    v->modules.push_back(M("Driver", MKCrew, 0, 0.38f, 0.62f, 0.25f, 0.8f, 0.7f, 0.98f, 1.5f, "driver"));
    v->modules.push_back(M("Engine", MKEngine, 0, 0.15f, 0.85f, 0.2f, 0.85f, 0.0f, 0.22f, 6.0f));
    v->modules.push_back(M("Transmission", MKTransmission, 0, 0.3f, 0.7f, 0.2f, 0.8f, 0.22f, 0.4f, 5.0f));
    v->modules.push_back(M("FuelL", MKFuel, 0, 0.0f, 0.3f, 0.2f, 0.7f, 0.35f, 0.8f, 8.0f));
    v->modules.push_back(M("FuelR", MKFuel, 0, 0.7f, 1.0f, 0.2f, 0.7f, 0.35f, 0.8f, 8.0f));
    v->modules.push_back(M("Carousel", MKAmmo, 0, 0.28f, 0.72f, 0.1f, 0.55f, 0.4f, 0.7f, 5.0f, "", false));
    v->modules.push_back(M("Gunner", MKCrew, 1, 0.1f, 0.4f, 0.2f, 0.75f, 0.2f, 0.6f, 1.5f, "gunner"));
    v->modules.push_back(M("Commander", MKCrew, 1, 0.6f, 0.9f, 0.2f, 0.85f, 0.2f, 0.6f, 1.5f, "commander"));
    v->modules.push_back(M("Breech", MKBreech, 1, 0.3f, 0.7f, 0.3f, 0.7f, 0.35f, 0.65f, 5.0f));
    v->modules.push_back(M("TurretDrive", MKTurretDrive, 1, 0.4f, 0.6f, 0.0f, 0.3f, 0.3f, 0.7f, 4.0f));
    return v;
}

// The M1A1: heavy turret front, the ammunition in a bustle behind the turret whose blow-off panels vent
// upward (the crew lives), a small hull stowage, fuel at the sides.
std::unique_ptr<VehicleEntry> M1A1()
{
    auto v = std::make_unique<VehicleEntry>();
    v->cls = RString("M1Abrams");
    v->normalised = true;
    v->zones.push_back(Z("TrackL", 0, 0, 0.16f, 0, 0.5f, 0, 1, 25, 25, true));
    v->zones.push_back(Z("TrackR", 0, 0.84f, 1, 0, 0.5f, 0, 1, 25, 25, true));
    v->zones.push_back(Z("HullRoof", 0, 0, 1, 0.88f, 1, 0, 1, 30, 30));
    v->zones.push_back(Z("HullRear", 0, 0, 1, 0, 1, 0, 0.12f, 35, 35));
    v->zones.push_back(Z("HullGlacis", 0, 0, 1, 0, 1, 0.82f, 1, 330, 650));
    v->zones.push_back(Z("HullSide", 0, 0, 1, 0, 1, 0, 1, 90, 110));
    v->zones.push_back(Facing(Z("TurretFront", 1, 0, 1, 0, 1, 0.5f, 1, 620, 1000), 0, 0, 1, 0.5f));
    v->zones.push_back(Z("TurretRoof", 1, 0, 1, 0.86f, 1, 0, 1, 35, 35));
    v->zones.push_back(Z("TurretSide", 1, 0, 1, 0, 1, 0, 1, 110, 120));
    v->zones.push_back(Z("GunBarrel", 2, 0, 1, 0, 1, 0, 1, 40, 40, true));
    v->modules.push_back(M("Driver", MKCrew, 0, 0.38f, 0.62f, 0.25f, 0.8f, 0.7f, 0.98f, 1.5f, "driver"));
    v->modules.push_back(M("Engine", MKEngine, 0, 0.15f, 0.85f, 0.2f, 0.85f, 0.0f, 0.25f, 6.0f));
    v->modules.push_back(M("Transmission", MKTransmission, 0, 0.3f, 0.7f, 0.2f, 0.8f, 0.25f, 0.4f, 5.0f));
    v->modules.push_back(M("FuelL", MKFuel, 0, 0.0f, 0.3f, 0.2f, 0.7f, 0.4f, 0.8f, 8.0f));
    v->modules.push_back(M("FuelR", MKFuel, 0, 0.7f, 1.0f, 0.2f, 0.7f, 0.4f, 0.8f, 8.0f));
    v->modules.push_back(M("HullRounds", MKAmmo, 0, 0.35f, 0.65f, 0.1f, 0.5f, 0.42f, 0.6f, 6.0f, "", false));
    // the bustle: vented (blowout = 1)
    v->modules.push_back(M("Bustle", MKAmmo, 1, 0.1f, 0.9f, 0.3f, 0.9f, 0.0f, 0.3f, 5.0f, "", true));
    v->modules.push_back(M("Gunner", MKCrew, 1, 0.1f, 0.4f, 0.2f, 0.75f, 0.35f, 0.7f, 1.5f, "gunner"));
    v->modules.push_back(M("Commander", MKCrew, 1, 0.6f, 0.9f, 0.2f, 0.85f, 0.35f, 0.7f, 1.5f, "commander"));
    v->modules.push_back(M("Breech", MKBreech, 1, 0.3f, 0.7f, 0.3f, 0.7f, 0.4f, 0.65f, 5.0f));
    v->modules.push_back(M("TurretDrive", MKTurretDrive, 1, 0.4f, 0.6f, 0.0f, 0.3f, 0.3f, 0.7f, 4.0f));
    return v;
}

std::unique_ptr<AmmoEntry> Ammo(const char* cls, int kind, std::initializer_list<float> pen, float spall = 1.0f)
{
    auto a = std::make_unique<AmmoEntry>();
    a->cls = RString(cls);
    a->kind = kind;
    a->pen.assign(pen);
    a->penFlat = a->pen.size() >= 2 ? a->pen[1] : 0;
    ArmorMaths::DefaultGlance(kind, a->ricochet, a->fuseFail);
    a->spall = spall;
    return a;
}

struct Tables
{
    std::map<std::string, std::unique_ptr<VehicleEntry>> veh;
    std::map<std::string, std::unique_ptr<AmmoEntry>> ammo;
    Tables()
    {
        veh["t72"] = T72();
        veh["m1abrams"] = M1A1();
        // kinetic tank rounds (rolled steel, near range and 2 km); the CfgAmmo parent chain is
        // Shell120 -> Shell105 -> Shell73 -> Shell, so a figure here covers its children
        ammo["shell73"] = Ammo("Shell73", KAp, {0, 160, 2000, 120});
        ammo["shell105"] = Ammo("Shell105", KApfsds, {0, 420, 2000, 380});
        ammo["shell120"] = Ammo("Shell120", KApfsds, {0, 540, 2000, 480});
        ammo["shell125"] = Ammo("Shell125", KApfsds, {0, 500, 2000, 440});
        // shaped charges: one figure, range does not matter
        ammo["heat73"] = Ammo("Heat73", KHeat, {350});
        ammo["heat105"] = Ammo("Heat105", KHeat, {430});
        ammo["heat120"] = Ammo("Heat120", KHeat, {500});
        ammo["heat125"] = Ammo("Heat125", KHeat, {520});
        // small arms: a sting on the thin parts, a ring off the rest
        ammo["bulletsingle"] = Ammo("BulletSingle", KBullet, {0, 8, 400, 5});
        ammo["bullet7_6"] = Ammo("Bullet7_6", KBullet, {0, 22, 400, 14});
        ammo["bullet12_7"] = Ammo("Bullet12_7", KBullet, {0, 45, 400, 30});
    }
};
const Tables& T()
{
    static const Tables t;
    return t;
}
std::string Lower(const char* s)
{
    std::string r = s ? s : "";
    for (char& c : r)
        c = (char)tolower((unsigned char)c);
    return r;
}
} // namespace

const VehicleEntry* BuiltinVehicle(const char* cls)
{
    const auto it = T().veh.find(Lower(cls));
    return it == T().veh.end() ? nullptr : it->second.get();
}
const AmmoEntry* BuiltinAmmo(const char* cls)
{
    const auto it = T().ammo.find(Lower(cls));
    return it == T().ammo.end() ? nullptr : it->second.get();
}
} // namespace ArmorData
} // namespace Poseidon
