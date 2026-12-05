// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <Poseidon/Foundation/Math/Math3D.hpp>

namespace Poseidon
{
// BOOM-SHAKE (WGR_CAMERA_SHAKE=<gain>, 1 by default since 2026-11-01, 0: off): a blast near the camera shakes the view
// (owner, 2026-11-01: "explosions near the camera should create some camera shake"). Whatever is
// looking -- a soldier's eyes, a vehicle's seat, a third-person or a free camera -- turns a little
// when the blast's pressure wave reaches it (distance / 340 m/s after the flash), more for a bigger
// blast and a nearer one (felt to ~65 m for a grenade, ~150 m for a shell), and settles within a second. Only the view moves: aim, bullets and the
// simulation are untouched.

//! Gain of the shake (WGR_CAMERA_SHAKE); 0 when off.
float CameraShakeGain();
//! A blast of `size` (Explosion's 0.25 grenade .. 1 shell) at world `pos`.
void AddCameraShake(Vector3Par pos, float size);
//! The frame's view, shaken: `transform` is the final camera, `deltaT` the frame's game time.
void ApplyCameraShake(Matrix4& transform, float deltaT);
} // namespace Poseidon
