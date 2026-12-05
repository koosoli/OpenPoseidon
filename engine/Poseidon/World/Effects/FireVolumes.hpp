// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <cstdint>
#include <vector>

namespace Poseidon
{
// FIRE-001: the fires burning this frame, for the renderer's volumetric fire (wgpu
// fire/mod.rs). Whatever burns reports itself every simulation step it burns; a fire not
// reported for half a second of game time is gone (and the renderer fades its box out).
// Timed fires (the dev panel's, explosions') are spawned once and burn out on their own.
enum FireVolumeKind
{
    FireKindBed = 0,       // a fireplace, a campfire: a steady flame
    FireKindWreck = 1,     // a burning vehicle: wide, smoky
    FireKindExplosion = 2, // a burst: hot, fast, short
    FireKindSmoke = 3,     // smoke without flame: a smoke grenade, a smouldering source
    FireKindSmokeStack = 4, // FIRE-002: a wreck's thick black column (Fire Pro's smoke stack)
    FireKindDirt = 5,       // BOOM-001: a ground burst's thrown earth: a brown crown of jets that falls back, dust that hangs
};

struct FireVolumeReport
{
    Vector3 base;        // the bed of the fire on the ground (world)
    float radius = 0;    // m
    float intensity = 0; // 0..1
    float smoke = 0;     // how much it smokes, 0..1
    uint32_t key = 0;    // stable per fire
    int kind = 0;        // FireVolumeKind
    // FIRE-SMOULDER: a crater's smoke (kind FireKindSmoke) that falls off over its life; the
    // renderer sees it as kind 3.25 (it ranks behind a burst for a box and is solved at 30 Hz)
    bool smoulder = false;
    float time = 0;      // game time of the report
    // the smoke's colour (linear albedo) and density scale; soot by default
    float color[4] = {0.0185f, 0.0212f, 0.0273f, 1.0f};
    // The solids around the fire, probed once when it starts (and again if it moves): the
    // renderer's box is boxWidth square on a FireSolidColumns x FireSolidColumns grid of
    // columns centred on `base`; each column is open between floor and ceiling (world y). A
    // column the bed cannot see at flame height (behind a wall) has ceiling < floor.
    float boxWidth = 0;
    float floor[100] = {};
    float ceiling[100] = {};
    Vector3 solidsAt{VZero};
    bool solidsValid = false;
};
constexpr int FireSolidColumns = 10;

void ReportFireVolume(const void* owner, Vector3Par base, float radius, float intensity, float smoke, int kind,
                      const float* color = nullptr);
// A fire that burns for `duration` seconds of game time (negative: until extinguished).
// Explosions fade from full strength to nothing over theirs; the others hold and fade at the end.
// `color`: the smoke's colour (linear albedo) and density scale; soot when null.
void SpawnFireVolume(Vector3Par base, float radius, float smoke, float duration, int kind,
                     const float* color = nullptr);
// FIRE-SMOULDER: seconds a big blast's crater goes on smoking (WGR_FIRE_SMOULDER; 40 by default, 0: off).
float FireSmoulderSeconds();
// SMOKE-LESS (MrDudeX, 2026-11-15: "der Rauch ist noch viel zu viel und viel zu stark ... nur bei einer
// Explosion soll es Rauch geben"): how much smoke and dust an explosion makes, as a share of the
// values of 2026-10-18 (POSEIDON_BLAST_SMOKE; 0.45 on this branch, 1 = those values). It thins the
// thrown earth and the fireball's soot, shortens how long they hang and how long a crater smokes,
// and thins out the 2001 sprite cloud of the burst.
float BlastSmokeAmount();
// SMOKE-LESS: whether the 2001 sprite smoke of a burst at `at` is left out because the volumetric
// fire draws that burst (the sprites, drawn through the same froxel grid, lay over the whole scene
// as an even grey veil for seconds: r28, 2026-11-15). Off beyond the volumetric fire's range and
// with POSEIDON_BLAST_SPRITES=1.
bool BlastSpritesReplaced(Vector3Par at);
// FIRE-SMOULDER: smoke rising from a crater for `duration` seconds, thinning out from the start --
// a smoke-only source whose strength falls off, drawn by the volumetric smoke (Fire Pro) only.
void SpawnSmoulderVolume(Vector3Par base, float radius, float duration, const float* color);
void ExtinguishFireVolumes();
int TimedFireVolumeCount();
// The live fires, stale ones dropped, and remembers which are near enough to `camera` to be
// drawn (the renderer draws the nearest MaxDrawnFireVolumes within FireVolumeRange).
void CollectFireVolumes(std::vector<FireVolumeReport>& out, Vector3Par camera);
// Whether the renderer draws this owner's flame: sprite flames step aside for it.
bool FireVolumeDrawn(const void* owner);
// False when the volumetric fire is switched off (WGR_FIRE=0).
bool FireVolumesEnabled();

constexpr int MaxDrawnFireVolumes = 6;
// a wreck column's wind-turned box: this many box widths long downwind (fire/mod.rs STACK_X / STACK_Z)
constexpr float FireStackLengthRatio = 176.0f / 48.0f;
constexpr float FireVolumeRange = 300.0f;
} // namespace Poseidon
