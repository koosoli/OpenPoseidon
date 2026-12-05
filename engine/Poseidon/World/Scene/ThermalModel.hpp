// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// VBS1R-THERMAL: the heat state behind the thermal imager (wgpu renderer, thermal.rs).
//
// Ported from VBS1 Remastered (GPL-3.0-or-later, commits 0c9ed90 / 6213e76 / 4023860): the heat
// model, not its GL33 shaders. Heat is a relative temperature on the imager's scale, 0 cold .. 1
// hot (the sky ~0, open ground ~0.40, a man 0.80, a running engine deck ~1.1):
//
//   * ambient: unheated surfaces sit at 0.36 at night and warm to 0.46 in the day (Ambient());
//   * a man's body relaxes to 0.80 over ~30 s; a corpse cools towards ambient + 0.06 over ~15 min;
//     the face is a hot spot (+0.2); each shot warms the weapon's barrel (+0.05 up to 0.7) and it
//     cools over ~90 s;
//   * a vehicle's hull warms to 0.80 over a minute with the engine running and cools for ~5 min
//     after shutdown (tracked vehicles keep most of that in their engine deck and exhaust spots);
//     a wreck starts at 0.95 and cools over ~20 min; the main gun heats from firing; tracks and
//     wheels warm with driving;
//   * the sun warms faces turned to it, the night sky cools what faces it (renderer side).
//
// Each value is a first-order relaxation in game time towards its target, evaluated lazily when
// the imager is on (Relax), so it costs nothing while the view is off.
//
// The view: 0 off, 1 white hot, 2 black hot. Selected by `true setCamUseTi 0` (OA), `setThermalView n`,
// or WGR_THERMAL_VIEW=1|2 (dev, captures). WGR_THERMAL=0 removes the mode entirely.
#include <vector>

namespace Poseidon
{
class Camera;

namespace Thermal
{
// floats per packed record (EngineWgpu -> wgr_set_thermal)
inline constexpr int HeaderFloats = 8;
inline constexpr int BodyFloats = 16;
inline constexpr int SpotFloats = 8;
inline constexpr int MaxBodies = 96;
inline constexpr int MaxSpots = 128;

// WGR_THERMAL=0: no thermal mode at all
bool Enabled();
// 0 off, 1 white hot, 2 black hot (script, then the WGR_THERMAL_VIEW override)
int ViewMode();
void SetViewMode(int mode);

// unheated surfaces: 0.36 at night .. 0.46 in daylight
float Ambient();
// 0 night .. 1 day
float DayFactor();
// first-order relaxation of a cached temperature towards a target, tau seconds of game time
float Relax(float& value, float& lastTime, float target, float tau);

// The packed scene for the renderer (empty when the view is off):
//   header {mode, ambient, day, bodies, spots, overcast, 0, 0}
//   bodies {centre xyz (absolute), heat, half axis X xyz, kind, half axis Y xyz, 0, half axis Z xyz, 0}
//   spots  {centre xyz (absolute), radius, heat, 0, 0, 0}
void Collect(std::vector<float>& out, float eyeX, float eyeY, float eyeZ);
} // namespace Thermal
} // namespace Poseidon
