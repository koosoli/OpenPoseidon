// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

#include <cstdint>
#include <vector>

namespace Poseidon
{
class Object;
class AmmoType;

// WGR_WINDOW_GLASS (owner, 2026-10-31: "that glass should also be destroyable"): the window panes
// of OFP buildings break when a round goes through them or a blast reaches them.
//
// What the 2001 data gives: nothing. A building is `class Househospoda_mesto: House { model=...; }`
// -- one damage value, no hit points, no glass selections, no damaged textures (only vehicles have
// `dammageHalf[]`/`dammageFull[]` swaps), and its fire geometry has no glass in it. So the pane is
// found where the renderer finds it: the visual LOD's faces whose texture is a pane
// (WindowGlassRule::PaneTexture), at a texel that is glass (its alpha, TexelGlassWeight). That is
// what the round is tested against.
//
// A break is a sphere in world space on the building. The renderer gets the nearest ones every
// frame and the shader cuts the glass texels inside them out, with a ragged rim of shards
// (shader3d.wgsl, building_glass_broken); walls, frames and every other texel are untouched.
//
// Multiplayer: like the Reforger panes (RFG-158) every client runs it -- from the round's own
// flight (Shot::Simulate, which every machine runs for every round) and from the explosion's
// effects (Landscape::ExplosionDammageEffects) -- so it needs no message of its own. A player who
// joins later does not see windows broken before they joined (the same as RFG-158 and the
// BOOM-007 bullet marks).
//
// Visual only: the pane never stopped a round (no fire geometry) and does not now. Off with the
// switch: nothing is recorded and nothing is tested. WGR_WINDOW_GLASS_TRACE=1 logs every round
// that passes a building with panes. Proof missions: tests/perf/missions/window_glass_break.eden
// (a real M16 round + scripted ones) and window_glass_blast.eden (a hand grenade).
namespace WindowGlass
{
bool Enabled();

struct Break
{
    float x = 0, y = 0, z = 0; //!< world
    float radius = 0;
};

/// A round flies from..to (world, up to its first solid contact this tick): the first pane it
/// passes through breaks. Returns how many panes broke (0 or 1).
int BreakAlongSegment(Vector3Par from, Vector3Par to, const AmmoType* type);

/// A blast at `centre`: every pane within `radius` breaks. Returns how many buildings lost glass.
int BreakInRadius(Vector3Par centre, float radius, const AmmoType* type);

/// The breaks nearest `camera`, at most `maxCount`, as (x, y, z, radius) quadruples appended to
/// `out`. Cleared first.
void Collect(std::vector<float>& out, Vector3Par camera, size_t maxCount);

/// Mission start/restart: every window whole again.
void Reset();
int BrokenPanes();

// --- pure geometry, unit-tested ---------------------------------------------------------------

/// Moller-Trumbore: where the segment p..q crosses triangle a, b, c (both sides). Returns false,
/// or true with `t` in [0, 1] and barycentric `u`, `v` (the point is a + u (b - a) + v (c - a)).
bool SegmentTriangle(Vector3Par p, Vector3Par q, Vector3Par a, Vector3Par b, Vector3Par c, float& t, float& u,
                     float& v);

/// Is a world point inside one of `breaks` (its glass already gone)? `margin` < 1 shrinks them.
bool InsideBreak(const std::vector<Break>& breaks, Vector3Par point, float margin);
} // namespace WindowGlass
} // namespace Poseidon
