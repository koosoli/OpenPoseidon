// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
// GRASS-FIRE (POSEIDON_GRASS_FIRE=1, off by default): a fire in dry grass spreads (owner, 2026-11-02:
// "fire in dry grass will spread around, not indefinitely but it will grow until it reaches no dry
// grass, so at one point it also burns off when it has no more fuel").
//
// The ground is cut into 2 m cells as the fire reaches them. A cell is fuel when its surface is grass
// (the map's CfgSurfaces grass classes, else the texture's name) and it is dry: no rain falling, no
// snow lying, not on a road. A burning cell catches its neighbours -- faster downwind and with more
// fuel -- and burns out after ~15-30 s; then it is burnt for good (the CraterField scorch: charred
// stubble and ash, no grass growing). Roads, tracks, dirt, sand, rock, water and wet ground stop it;
// so does the fuel running out. The burning front is reported to the volumetric fire in 10 m
// patches (beds), and patches the volumetric fire has no box for burn as the old sprite flames.

//! POSEIDON_GRASS_FIRE (0 or unset: off).
bool GrassFireEnabled();
//! Start a grass fire in a circle of `radius` metres at world `pos`, if it catches anywhere in it.
//! `chance` 0..1 is how likely each fuelled cell in it is to catch. Returns whether any did.
bool IgniteGrass(Vector3Par pos, float radius, float chance = 1.0f);
//! The spread, the burning out, the flames and the burnt ground: once per simulation tick.
void SimulateGrassFire(float deltaT);
//! A new mission or world: every grass fire is out.
void ResetGrassFire();
//! Cells burning now (diagnostics).
int GrassFireBurning();
} // namespace Poseidon
