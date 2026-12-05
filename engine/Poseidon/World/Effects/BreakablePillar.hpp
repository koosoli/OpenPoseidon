// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
class Object;

// FRACTURE-002 (owner, 2026-11-14: "baue als naechstes einen Betonpfeiler exakt wie du ihn gesehen
// hast" -- the reference video's pillars): a concrete pillar that is solid, and comes apart.
//
// A house of 2001 is a shell of single faces; a hole in it shows nothing behind. This pillar is the
// other kind of object: 1.1 m square and 3.6 m high, cut beforehand into some four hundred angular
// blocks of 20 to 50 cm (PillarFracture.hpp), each with the weathered face of the concrete where it
// lies at the surface and the pale, stony break everywhere else, around a cage of reinforcing bars.
//
// A round knocks the block it strikes loose -- a rifle needs a few, a machine gun one or two, a heavy
// machine gun takes the block and cracks its neighbours -- and the block falls out as a body of its
// own shape (Box3D) and lies at the pillar's foot. An explosion throws out everything in its reach.
// A block that then has nothing to stand on, no bar through it and no neighbours to wedge it falls
// too. What is left in the end is the cage.
//
// To the rest of the engine the pillar is one static object with a box for its geometry; the line
// test asks here whether the stretch through the box meets a block that is still in place, so
// rounds and sight pass through the gaps.
namespace BreakablePillar
{
/// Puts a pillar on the ground at (x, z), turned by `azimuthDegrees`. At a place that has one
/// already, that one is made whole again. False when the world is not ready.
bool Spawn(float x, float z, float azimuthDegrees);

extern int g_pillars;
inline bool Any() { return g_pillars > 0; }
bool IsPillar(const Object* object);

/// Object::Intersect: does the stretch of a line through the pillar's box (entry, exit; model
/// space) miss every block that is still in place?
bool PassesThrough(const Object* object, Vector3Par bModel, Vector3Par eModel);

/// A round that the line test stopped at `object`. `fly` is its direction (unit), `tier` its
/// ImpactDebris::Tier, `hit` its CfgAmmo hit, `ammo` its CfgAmmo class name (may be null). What it breaks
/// out goes by the real calibre the name stands for (FRACTURE-CALIBER, PillarFracture's CalibreOf and
/// Yield; by `hit` where the name says nothing): small arms take one or two fragments, the heavy machine
/// gun several and now and then a block, a cannon the block and splinters round it. False: it met nothing
/// after all. Otherwise where it struck (world) and the face's normal there, for the dust and the chips.
bool Bullet(Object* object, Vector3Par worldPos, Vector3Par fly, int tier, float hit, const char* ammo, Vector3& at,
            Vector3& normal);

/// An explosion at `worldPos` (config indirectHit; a LAW is 150), near a pillar or not; `directHit` is
/// the object the round struck, if any.
void Blast(Vector3Par worldPos, float indirectHit, float indirectHitRange, const Object* directHit);

/// A rocket or shell has struck `object` at `worldPos`, flying along `dir`. The engine reports the
/// explosion itself from a point moved back and lifted; Blast() takes the place from here.
void Strike(const Object* object, Vector3Par worldPos, Vector3Par dir);

/// A round flying from `from` to `to` this step (world; `hit` its CfgAmmo hit): a piece lying loose in
/// its way is knocked on. True when the piece is big enough to stop the round there (`stoppedAt`, the
/// point): the caller ends the round. Cheap when nothing lies loose.
bool Graze(Vector3Par from, Vector3Par to, float hit, Vector3* stoppedAt = nullptr);

/// Per frame, inside the scene's BeginObjects/EndObjects window.
void Draw();
/// Mission start/restart: the pillars go, and their rubble.
void Reset();

int Pillars();
int BlocksInPlace();
int BlocksLoose();
} // namespace BreakablePillar
} // namespace Poseidon
