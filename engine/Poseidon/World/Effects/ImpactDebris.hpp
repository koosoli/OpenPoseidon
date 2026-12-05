// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

#include <cstdint>
#include <vector>

namespace Poseidon
{
// IMPACT-001 (owner, 2026-11-11: wall hits "should loosen single small particles and pieces from
// the wall or surface ... depending on the kind of firearm or calibre small pieces or holes, a
// grenade or explosion bigger pieces"): what a round or a blast knocks out of a surface.
//
// Two halves:
//   * the IMPACT MODEL (pure functions, unit-tested): from the round (hit, speed, explosive, its
//     blast) and the surface's material to a tier, a mark size, how many pieces, how big, how fast,
//     and how much the hit wears the wall;
//   * the BURST QUEUE: impacts reported this frame, taken once per frame by the WGPU renderer, which
//     expands each into GPU pieces (wgpu debris/mod.rs). Visual only, every client runs it from its
//     own copy of the round's flight, so multiplayer needs no message.
//
// When no renderer takes the queue (GL33, a dedicated server) Consumed() is false and the callers
// keep the 2001-style billboard chips.
namespace ImpactDebris
{
enum class Material : uint8_t
{
    Masonry,  // the default: rendered stone, mixed rubble
    Plaster,  // a painted or plastered face: flakes off in thin pale scales
    Brick,
    Tile,     // glazed tiles: flat shards that bounce
    Concrete, // hard, fine grey chips, slow to wear through
    Wood,     // splinters, wears through quickly
    Metal,    // a dent and sparks, no chips; never wears through
    Glass,
    Soil,     // the ground: earth and grass, clods that hardly bounce
    Sand,     // a fine spray, sinks in, no bounce
    Rock,     // the ground's stone and gravel: hard chips and a few sparks
};

/// The material from a texture's file name (OFP data is named in Czech and English).
Material ClassifySurface(const char* textureName);
/// The ground's material from its CfgSurfaces class and texture name (Landscape::SurfaceAt).
Material ClassifyGround(const char* surfaceClass, const char* textureName);
const char* MaterialName(Material m);

struct Round
{
    float hit = 0;              // CfgAmmo hit
    float indirectHit = 0;      // CfgAmmo indirectHit
    float indirectHitRange = 0; // CfgAmmo indirectHitRange
    bool explosive = false;
    float speed = 0;            // m/s at the impact (0: unknown, taken as muzzle-fresh)
};

enum class Tier : uint8_t
{
    Pistol,     // 9 mm and lighter
    Rifle,      // 5.45 / 5.56 / 7.62x39
    FullPower,  // 7.62x51/54R machine guns and marksman rifles
    Heavy,      // 12.7 / 14.5 mm and solid cannon rounds
    SmallBlast, // hand grenades, 20-40 mm HE, under-barrel grenades
    BigBlast,   // rockets, shells, satchels: the wall is breached (BuildingBreach)
};
const char* TierName(Tier t);

struct Impact
{
    Tier tier = Tier::Rifle;
    float energy = 0;      // the hit, scaled by the impact speed (what wears a wall)
    float markRadius = 0;  // m: the spalled crater left on the surface
    float pieces = 0;      // chips at full detail (before the distance level of detail)
    float maxPiece = 0;    // m: the largest chip's half-extent
    float launchSpeed = 0; // m/s, median
    float spread = 0;      // 0 a tight jet out of the hole .. 1 a hemisphere
    float dustPuffs = 0;   // billboard dust puffs
    // IMPACT-004: the lumps that come out of the crater whole -- a few, of a size with the crater, so
    // that a hit shows what calibre it was from where the shooter stands (the chips above are fine spall)
    float lumps = 0;       // how many
    float lumpSize = 0;    // m: the largest lump's half-extent
    float elongation = 1, flatness = 1, sparks = 0, restitution = 0.3f;
    float wearThreshold = 0; // energy a 0.35 m patch of this wall takes before a hole opens (0: never)
    float wearHoleRadius = 0;
};

/// What `round` does to `material`. Deterministic and allocation-free.
Impact ModelImpact(const Round& round, Material material);

/// Detail by distance: the share of an impact's pieces drawn at `distance` m from the camera
/// (1 up close, falling off past 40 m, 0 past 300 m).
float DistanceDetail(float distance);

struct Burst
{
    Vector3 pos{VZero}, normal{VZero}, dir{VZero};
    float pieces = 0, speed = 0, spread = 0;
    float color[3] = {0.55f, 0.52f, 0.47f}; // sRGB
    float maxPiece = 0.02f;
    float elongation = 1, flatness = 1, sparks = 0, restitution = 0.3f;
    float jitter = 0.02f, lifeScale = 1.0f;
    // DUST-001: the bush of dust the hit throws out (0 none, 2 a rifle round's, 7 a grenade's), and
    // the distance detail it was made for (the renderer thins the bush by it)
    float dust = 0.0f, detail = 1.0f;
    // IMPACT-004: lumps -- every piece between half of maxPiece and all of it, not the chips' power law
    // (handed to the renderer as a negative maxPiece, so the burst's layout stays as it is)
    bool lumps = false;
    // P6 (VFX audit, "Bruch -> Partikel"): a BREAK burst -- the splinters and sparks a piece of a breakable
    // pillar throws off as it comes loose. Then `dir` is the piece's own direction of flight, `speed` its
    // speed, and `spread` the scatter cone's half-angle in radians; the renderer gives each splinter a share of
    // that velocity plus a random push inside the cone (debris/mod.rs `Fracture`). Handed over as a negative
    // spread, so the burst's layout stays as it is.
    bool fracture = false;
    // SHOCKWAVE dust ring: dust raised off the ground by a blast front, not powder knocked out of a
    // wall -- its cloud takes the ground's colour instead of the pale masonry powder, and is thinner.
    // Handed over as a negative detail (debris/mod.rs DebrisBurst::extra).
    bool ground = false;
};

/// Queues a burst for the renderer (dropped when no renderer takes them, or WGR_DEBRIS=0).
void Report(const Burst& burst);
/// This frame's bursts; clears them and marks the queue as consumed (see Consumed()).
void Take(std::vector<Burst>& out);
/// A renderer took the queue within the last second of real time.
bool Consumed();
/// WGR_DEBRIS (the renderer's switch, read here too): 0 turns the GPU debris and its reports off.
bool Enabled();

/// A burst for a direct impact of `round` on a surface: the model, the material's look and the
/// distance detail applied. False when it is too far to show anything.
bool MakeBurst(const Round& round, Material material, Vector3Par pos, Vector3Par normal, Vector3Par dir,
               const float srgb[3], float cameraDistance, Burst& out);
/// IMPACT-004: the lumps of the same impact, from a burst MakeBurst filled: a second burst of a few
/// large pieces, slower and nearer the wall. False when this round on this material knocks none out.
bool MakeLumps(const Round& round, Material material, float cameraDistance, const Burst& chips, Burst& out);
} // namespace ImpactDebris
} // namespace Poseidon
