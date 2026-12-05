// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
class Object;

// BOOM-002: a rocket or shell that hits a building punches a hole in the wall instead of only
// adding damage until the house collapses.
//
// The hole is real geometry. The building gets its own copy of its model (the shared model
// of every other house of that type is untouched), and in each visual LOD the wall faces the
// blast reaches are re-triangulated around a ragged hole: a ring of triangles between the
// face's own edges and the hole outline, plus a short rim extruded into the wall so the
// breach shows the wall's thickness. Only the faces the hole reaches change -- a few dozen
// triangles, no per-frame cost -- and the face order of the model is kept, so door and
// window animations (which index faces) stay valid.
//
// Chunks of the wall fly out as Box3D boxes (capped, and removed after a while), and a grey
// volumetric dust burst (the fire solver's dirt kind) comes out of the hole.
namespace BuildingBreach
{
struct Settings
{
    bool enabled = true; // BREAK-MAT-1: OP_BUILDING_BREACH=0 sets it false (the whole system off)
    bool debris = true;
    int maxHolesPerBuilding = 8;
    // FRACTURE-001: the rubble is what shows that a wall was shot at; it lies for a while
    int maxLiveChunks = 220;
    float chunkLifeSeconds = 90.0f;
    // IMPACT-001: sustained fire wears a hole into a wall (POSEIDON_WALL_WEAR=0 off); such small
    // holes count apart from the blast holes (whose count decides when a house comes down)
    bool wallWear = true;
    int maxWearHolesPerBuilding = 12;
};
Settings& Get();

/// The hole's radius for a blast (config indirectHit, LAW = 150), metres.
float HoleRadius(float indirectHit);

/// Punches a hole where an explosive round hit `building` (world position, flight direction).
/// Returns false (and changes nothing) for anything that is not a standing building, or when
/// the building has had its share of holes.
/// `radiusOverride` > 0: a hole of that radius worn by sustained fire (IMPACT-001), counted against
/// maxWearHolesPerBuilding instead of maxHolesPerBuilding, with fewer and smaller chunks.
/// BREAK-MAT-1: the wall's material (StructureMaterial) decides first: a blast opens masonry, wood and sheet metal,
/// not steel, armour, sandbags, earth, glass or "none"; `*refusedByMaterial` then says so (the caller shows the
/// mark, soot and sparks instead -- BlastImpact). OP_BUILDING_MATERIALS=0: every material as before.
bool Breach(Object* building, Vector3Par worldPos, Vector3Par worldDir, float indirectHit, float indirectHitRange,
            float radiusOverride = 0.0f, bool* refusedByMaterial = nullptr);

/// The share of an explosive direct hit's damage that reaches `building` itself. A hit that
/// can breach spends most of itself on the hole (owner, 2026-10-19: a LAW "just destroyed the
/// building and did not make a hole" -- the same explosion cut the hole and then the full
/// damage swapped the house for its ruin). 1 for anything that cannot be breached.
float StructureDamageShare(const Object* building, float indirectHit, bool explosive);

/// The building's damage after one more hit, capped: all the damage one blast does to a building
/// that can still be breached (direct hit, blast wave, the explosion entity -- several calls in
/// the same instant) adds at most 0.12. The 2001 house died of one LAW, so the hole it had just
/// cut vanished with it into the ruin (owner, 2026-10-19). Eight heavy hits bring it down.
float CapBlastDamage(const Object* building, float before, float after);

/// Gameplay through the hole: does the stretch of a line inside one of `building`'s geometry
/// components (entry `bModel`, exit `eModel`, model space) run through a breach -- both ends in
/// the hole's tunnel through the wall? Object::Intersect then ignores that component, so
/// bullets, shells and AI sight pass. False at once for a building without holes.
bool PassesThroughHole(const Object* building, Vector3Par bModel, Vector3Par eModel);
/// Any breach at all (the fast gate for the per-intersection test).
inline bool AnyBreach();

/// BOOM-007 (owner, 2026-10-19: "if i rifle shoot a wall that the wall will be impacted by it
/// in a realistic manner"): a bullet that stops in (or goes through) a static object leaves a
/// mark there -- a dark puncture in a crater of spalled material -- and knocks out a puff of the
/// wall's dust and a few chips. `surface` is the face's texture (the dust takes its colour);
/// `normal` the surface normal (world), `dir` the round's flight direction (world).
///
/// IMPACT-001: `dir` may be the round's velocity (its length is then the impact speed). What the
/// hit throws depends on the round (pistol .. 14.5 mm, ImpactDebris::ModelImpact) and on the face's
/// material (from its texture name): pale plaster flakes, brick and tile shards, wood splinters,
/// sparks off metal. Repeated hits on the same patch of wall wear a hole through it.
void BulletImpact(Object* object, Vector3Par worldPos, Vector3Par normal, Vector3Par dir, float hit, Texture* surface,
                  const char* ammo = nullptr);
/// IMPACT-001: an explosive round too small to breach (a hand grenade, 20-40 mm HE) striking a wall:
/// a wide spalled crater, a spray of chips and hot fragments, a dust puff.
void BlastImpact(Object* object, Vector3Par worldPos, Vector3Par dir, float indirectHit, float indirectHitRange,
                 Texture* surface);
int WornHoles();
/// IMPACT-001: a bullet striking the ground: clods of earth, a spray of sand or stone chips (with a
/// spark or two), by calibre and by the ground's material. `velocity` is the round's (m/s).
void GroundImpact(Vector3Par worldPos, Vector3Par velocity, float hit);
int BulletMarks();

/// Per frame, inside the scene's BeginObjects/EndObjects window: draw the live chunks.
void DrawDebris();
/// Mission start/restart: forget every breach and chunk.
void Reset();
int LiveChunks();
int BreachedBuildings();
extern int g_breachedCount;
inline bool AnyBreach() { return g_breachedCount > 0; }
} // namespace BuildingBreach
} // namespace Poseidon
