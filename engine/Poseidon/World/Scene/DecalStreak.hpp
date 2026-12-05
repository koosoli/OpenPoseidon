// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
// BOOM-BLUR (WGR_PARTICLE_BLUR=<shutter in frames at 60 Hz>, 1 by default since 2026-11-01, 0: off): a fast billboard
// particle -- a blast's flying soil, its hot fragments, wall chunks -- is drawn as a streak from
// where it was one shutter ago to where it is, its alpha spread over the length (owner,
// 2026-11-01: "fast explosions could have some motion blur in the particles that fly away"). The
// same stretched quad the muzzle sparks and rain use (DrawDecalRotated); a slow puff is untouched.
struct DecalStreak
{
    Vector3 velocity{VZero}; // world m/s
    float exposure = 0;      // s
    bool active = false;
};

//! Set by a particle around its Object::DrawDecal call; read there.
DecalStreak& CurrentDecalStreak();
//! WGR_PARTICLE_BLUR: the shutter in 60 Hz frames (0: off).
float ParticleBlurShutter();
} // namespace Poseidon
