// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Vehicle armour: rounds against armour - thickness, angle, penetration, ricochet (stage 1) - and what a
// penetration does behind the plate: modules, spall into the crew, fire, ammunition (stage 2).
//
// Ported from VBS1 Remastered (GPLv3, same licence) v2.3.5 / v2.6.1: the decisions and tables are the
// fork's, adapted to this tree.  Effects go through the wgpu renderer's own paths (ImpactDebris
// bursts, volumetric FireVolumes), not the fork's GL particle pool.  The pure maths is ArmorMaths.hpp.
//
// A round that strikes a vehicle with an armour entry (config CfgVBS1RArmor, else the built-in table in
// ArmorData.cpp; found walking the CfgVehicles parents) with ammunition that has a penetration entry
// (CfgVBS1RPenetration, else built in; walking the CfgAmmo parents) is decided here instead of the stock
// "damage points by zone":
//   - the zone: the first box of the entry holding the hit point (boxes in the armour frame: x right,
//     y up, z forward, the P3D origin = the engine's model space + the bounding centre; turret = 1 boxes at
//     turret yaw 0, turret = 2 with the gun);
//   - the plate's slope: the fire geometry's surface normal at the hit; the effective thickness is ke
//     (kinetic) / ce (shaped charge) over cos of the angle;
//   - penetration by range (kinetic: pen[] = {range, mm, ...}; heat / tandem / he: one figure).
// Outcomes: ricochet (flies on, reflected and slowed), fuze failure, no penetration, penetration.
// A penetration throws a cone of spall from the entry point; each ray damages the first two Modules boxes
// it meets (the second at 40 %): engine / transmission -> no drive, breech / barrel -> no main gun, turret
// drive -> slow turret, fuel -> fire (put out automatically), ammunition -> blowout (a vented bustle: the
// crew lives; a carousel: the vehicle goes up), crew -> the man in that seat wounded / killed.
//
// Multiplayer: the machine the round is local on decides (as every stock hit) and applies the damage the
// stock way (AskForDammage to the vehicle's owner); its verdict goes to every machine (NMTArmorHit): the
// ricochet's new flight for the round's copies (a kinetic round's copy waits at the plate for it), the
// effects.  Module damage is decided only on the vehicle's owner; its events go to every machine as an
// NMTArmorHit with AOModule.  Bullets are decided by every machine for its own copy.
//
// Switches: POSEIDON_ARMOUR=0 stock damage everywhere (default on); POSEIDON_ARMOUR_LOG=1 a line per
// decision (2: also hits on vehicles / rounds without data); POSEIDON_ARMOUR_FORCE=ricochet|nopen|pen|dud
// (every armour hit has that outcome - for the effects); POSEIDON_ARMOUR_NODAMAGE=1.

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

namespace Poseidon
{
class Object;
class Shot;
class AmmoType;
class EntityAI;
struct CollisionInfo;

enum ArmorOutcome
{
    AONone = 0,  // not decided here: the stock damage
    AORicochet,  // glanced off, flies on
    AONoPen,     // stopped by the armour
    AOFuseFail,  // a shaped charge's fuze did not fire at the graze
    AOPen,       // through
    AOModule,    // (network only: a module / crew / fire event behind the armour)
    AOCount
};

enum ArmorKind
{
    AKApfsds = 0,
    AKAp,
    AKHeat,
    AKTandem,
    AKHe,
    AKBullet,
    AKCount
};

// the decision of one hit (what the network message carries, plus local detail)
struct ArmorVerdict
{
    ArmorOutcome outcome = AONone;
    int kind = AKApfsds;
    bool small = false;         // a bullet: every machine decides its own copy, no message, no hold
    int zone = -1;              // index in the vehicle's zone list
    RString zoneName;
    bool external = false;
    bool turretHit = false;     // the fire geometry component was the turret's
    float angle = 0;            // deg between the round and the plate's normal (thickness)
    float angleVis = -1;        // deg for the glance, -1 none found
    float thick = 0;            // ke / ce of the zone (mm along the normal)
    float eff = 0;              // thick / cos(angle)
    float pen = 0;              // the round's penetration here (mm)
    float range = 0;            // m from the shooter
    float speed = 0;            // m/s at the hit
    float directScale = 1;      // the struck vehicle's share of the damage of this hit
    float componentScale = 1;   // its hit points'
    Vector3 pos = VZero;        // world, where it struck
    Vector3 vel = VZero;        // world, the round's velocity at the plate
    Vector3 normal = VUp;       // world, the plate's outward normal
    Vector3 out = VZero;        // ricochet: the round's new velocity (world)
};

namespace VehicleArmor
{
// POSEIDON_ARMOUR (default on)
bool Enabled();

// The round `shot` strikes `target` (fire geometry hit `info`) with world velocity `vel`.  false: the
// stock path (no data, switch off, not a vehicle).  Pure apart from the random glance near its threshold.
bool Decide(Shot* shot, Object* target, const CollisionInfo& info, Vector3Par vel, ArmorVerdict& v);

// The kind of round the data gives `ammo` (-1: none)
int KindOf(const AmmoType* ammo);
inline bool Kinetic(int kind) { return kind == AKApfsds || kind == AKAp || kind == AKBullet; }

// The decided hit's side effects on the machine where the round is local: effects, sound, the
// network message (not for bullets), the penetration record, the spall.  `local`: this machine owns the
// round (false: a bullet's copy decided for itself - effects only).
void Commit(Shot* shot, Object* target, const ArmorVerdict& v, bool local);

// A kinetic round's copy on a machine that does not own it struck an armoured vehicle: it waits there
// (hidden, not moving) for the owner's verdict.  HoldState: 0 not held, 1 waiting, 2 waited too long
// (the caller deletes it).
void Hold(Shot* shot, Object* target, Vector3Par pos);
int HoldState(const Shot* shot);

// The damage of the hit being applied (a scope round the stock calls: ExplosionDammage, DirectLocalHit) -
// the struck vehicle gets this share of it.
class DamageScope
{
  public:
    DamageScope(Object* target, const Shot* shot, const ArmorVerdict& v);
    ~DamageScope();
    DamageScope(const DamageScope&) = delete;
    DamageScope& operator=(const DamageScope&) = delete;

  private:
    const void* _prevTarget;
    const void* _prevShot;
    float _prevDirect, _prevComp;
};
// Landscape::ExplosionDammage: the share of a burst's push an armoured vehicle takes (1 without an entry)
float BlastImpulseFactor(const Object* vehicle);
// The vehicle has an entry with Modules: a destroyed engine immobilises, the stock "engine >= 0.9 -> the
// tank explodes" does not apply
bool HasModules(const Object* vehicle);
// Object::DirectDammage / IndirectDammage: the factor for `obj` hit by `shot` (1 outside a scope)
float DamageFactor(const Object* obj, const Shot* shot);
// the factor of a hit point's damage (DirectLocalHit) of `obj` by `shot`
float ComponentFactor(const Object* obj, const Shot* shot);

// The owner's verdict arrived from another machine (NMTArmorHit)
void OnNet(Object* target, Object* shot, Object* shooter, const RString& ammo, int info, Vector3Par pos,
           Vector3Par vel, Vector3Par out, float eff, float pen);

// A vehicle just destroyed (Object::SetDestroyed, every machine): "target destroyed" for the shooter
void OnDestroyed(Object* vehicle);

// The last penetration of a vehicle on its owner (entry point and direction in its model space, the
// penetration left, the round's spall).
struct PenetrationRecord
{
    float time = -1;
    Vector3 entryModel = VZero;
    Vector3 dirModel = VZero;
    float residual = 0; // mm of penetration left behind the plate
    float spall = 1;
    int kind = AKApfsds;
    int zone = -1;
    RString ammo;
};
const PenetrationRecord* LastPenetration(const Object* vehicle);

struct ModuleInfo
{
    RString name, kind, seat;
    float health = 1; // 1 whole .. 0 destroyed
    int state = 0;    // 0 whole, 1 damaged, 2 destroyed
};
// the vehicle's modules as its owner knows them; the count written
int Modules(const Object* vehicle, ModuleInfo* out, int max);

// once a frame (World::Simulate): fires on vehicles (their flames, the suppression), on every machine
void FrameTick();
} // namespace VehicleArmor
} // namespace Poseidon
