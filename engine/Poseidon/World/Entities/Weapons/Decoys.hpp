// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// IR decoy flares (work package 4, FABLE-AUDIT-SI-VBS1R-20261130; the idea and the odds are the VBS1R fork's Decoys.*).
//
// A flare is thrown out of a dispenser on an aircraft's (or a vehicle's) side, flies with its speed and its own heavy
// drag, falls and burns 3.6-4.6 s: a point of white light, a streak, a trail of white smoke. A flare is not a network
// object: a program (count, interval, a seed) goes to every machine as one FireWeapon message (VehicleSmoke.hpp) and
// each flies the same flares from the seed.
//
// An IR seeker in flight (a Missile whose ammo has irLock) that sees a flare near its target may take it instead:
// the chance per flare is (1 - the seeker's flare rejection) x how near the flare is to the target in the seeker's
// view x how long the missile has flown x how far it still has to go (Countermeasures::DecoyChance). A seduced
// missile flies at the flare and goes blind when it burns out. The machine that simulates the missile decides.

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/World/Entities/Weapons/Countermeasures.hpp>

namespace Poseidon
{
class EntityAI;
class Object;
class AmmoType;

namespace Decoys
{
//! where the cartridges leave the airframe: model space, and the direction they are thrown (left = [0], right = [1])
struct Mount
{
    Vector3 pos[2];
    Vector3 dir[2];
};

//! a program from `owner`'s dispenser: `count` flares `interval` s apart, alternating sides; `seed` scatters them
void Release(EntityAI* owner, const Mount& mount, int count, float interval, int seed);
//! every frame (World::Simulate): the pending cartridges, the flares' flight and burn, their light and smoke
void Simulate(float deltaT);

enum class Verdict
{
    NotDecoyed, // the seeker keeps its target
    Seduced,    // follow `aim`
    Blind,      // the flare it followed burnt out: nothing to see
};
//! Missile::Simulate asks every frame while the missile is locked on an aircraft: its seeker memory, where it is,
//! how long it has flown, and the ammo (irLock only; `opFlareResist` on the ammo class sets how well it tells a flare
//! from an engine, default 0.5; `opSeekerCone` its view in degrees, default 25).
Verdict Guidance(const AmmoType* ammo, Object* target, Vector3Par missilePos, float flightTime,
                 Countermeasures::SeekerMemory& memory, Vector3& aim);

//! burning flares in the world, and one's position (tests, the HUD)
int Count();
Vector3 Position(int i);
void Clear();
} // namespace Decoys
} // namespace Poseidon
