// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

namespace Poseidon::JetFx
{
// JET-FX (WGR_JET_FX): the afterburner flame, the vapour cone near the speed of sound, the wing and
// tip-vortex vapour in a hard pull and the contrail high up (the contrail on every airplane with a running engine, the rest on fast jets). Ported from
// SmartImposter (MIT) src/flight.rs (vapour_cone, wing_vapour, contrail, humid) and
// shaders/aircraft.glsl; see THIRD_PARTY_NOTICES.md 1.11. The renderer half is
// engine/WgpuRenderer/rust/src/jet_fx.rs + jet_fx.wgsl.
//
// The engine works the state out (Mach from speed and height, g from the velocity's change, the
// throttle) and sends one record per jet each frame through wgr_set_jet_fx. Levers (triRenderTune
// or environment): WGR_JET_FX (master), WGR_JET_FX_FLAME, _CONE, _WING, _TRAIL.
// WGR_JET_FX_FORCE=1 is a capture lever: every effect at full strength whatever the flight.

//! GLSL smoothstep, edges in either order (SmartImposter calls it with the high edge first).
inline float Smooth(float e0, float e1, float x)
{
    const float d = e1 - e0;
    if (std::fabs(d) < 1e-9f)
        return x < e0 ? 0.0f : 1.0f;
    const float t = std::clamp((x - e0) / d, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

//! The 1976 standard atmosphere's temperature (K) at `alt` metres, troposphere and the isothermal layer above.
inline float TemperatureK(float alt) { return std::max(288.15f - 0.0065f * std::max(alt, 0.0f), 216.65f); }

//! Speed of sound (m/s) at `alt` metres.
inline float SpeedOfSound(float alt) { return 340.294f * std::sqrt(TemperatureK(alt) / 288.15f); }

//! How humid the air is taken to be (0..1): vapour forms low down.
inline float Humid(float alt) { return Smooth(5000.0f, 800.0f, alt); }

//! The condensation cloud round the aircraft near the speed of sound (0..1).
inline float VapourCone(float mach, float alt)
{
    return Smooth(0.90f, 0.97f, mach) * Smooth(1.09f, 1.02f, mach) * Humid(alt);
}

//! Vapour over the wings and in the tip vortices in hard turns (0..1); `g` is the load factor.
inline float WingVapour(float mach, float g, float alt)
{
    return Smooth(4.0f, 7.5f, std::fabs(g)) * Humid(alt) * Smooth(1.05f, 0.95f, mach);
}

//! The standard atmosphere's pressure (Pa) at `alt` metres.
inline double PressurePa(double alt)
{
    alt = std::max(alt, 0.0);
    if (alt < 11000.0)
        return 101325.0 * std::pow((288.15 - 0.0065 * alt) / 288.15, 5.2559);
    return 22632.0 * std::exp(-(alt - 11000.0) / 6341.6);
}

//! Saturation vapour pressure over liquid water (Pa), Sonntag 1990.
inline double SaturationPressureWater(double tK)
{
    return 100.0 * std::exp(-6096.9385 / tK + 16.635794 - 2.711193e-2 * tK + 1.673952e-5 * tK * tK +
                            2.433502 * std::log(tK));
}

//! What burns: a jet or a piston/propeller engine (the overall efficiency differs, see ContrailThresholdK).
enum class Propulsion
{
    Jet,
    Prop
};

//! The overall propulsive efficiency eta of the engine kind (turbofan/turbojet about 0.30, piston and turboprop lower).
inline double OverallEfficiency(Propulsion e) { return e == Propulsion::Jet ? 0.30 : 0.22; }

//! Schmidt-Appleman criterion: the warmest ambient temperature (K) at which the exhaust still condenses into a
//! contrail, at pressure `pressurePa`, for an engine of overall efficiency `eta`, in air of relative humidity `rh`
//! (over liquid water, 0..1). The mixing line of the exhaust plume has the slope G = EI_H2O cp p / (eps Q (1 - eta))
//! and is tangent to the saturation curve at T_LM; the threshold is where that line starts from the ambient state
//! (T, rh e_w(T)). Warmer than it: the plume never saturates. A lower eta (a piston engine) lowers the threshold by
//! about 1 K; lower pressure (higher up) lowers G and with it the threshold.
inline double ContrailThresholdK(double pressurePa, double eta, double rh)
{
    const double G = 1.25 * 1004.0 * pressurePa / (0.622 * 43.2e6 * (1.0 - eta));
    // T_LM: de_w/dT = G (the slope grows with T, bisect)
    double lo = 180.0, hi = 300.0;
    for (int i = 0; i < 40; ++i)
    {
        const double m = 0.5 * (lo + hi);
        const double d = (SaturationPressureWater(m + 0.05) - SaturationPressureWater(m - 0.05)) / 0.1;
        (d < G ? lo : hi) = m;
    }
    const double tlm = 0.5 * (lo + hi);
    const double eLm = SaturationPressureWater(tlm);
    // T_LC: tlm - (e_w(tlm) - rh e_w(T)) / G = T, bisected below tlm
    double a = tlm - 80.0, b = tlm;
    for (int i = 0; i < 40; ++i)
    {
        const double m = 0.5 * (a + b);
        ((m - tlm + (eLm - rh * SaturationPressureWater(m)) / G) < 0.0 ? a : b) = m;
    }
    return 0.5 * (a + b);
}

//! The air is taken to be this damp at flight level (over liquid water).
constexpr double kContrailHumidity = 0.7;
//! A propeller aircraft's trail is thinner than a jet's (less water and heat in the plume).
constexpr float kPropContrailStrength = 0.6f;

//! A condensation trail forms behind a running engine where the Schmidt-Appleman criterion is met: the air is colder
//! than the threshold for the pressure up there (about -47 C at 10 km for a jet), over a +-3 K blend. `power` is the
//! throttle (an idling engine leaves none), `tempOffsetK` shifts the air temperature from the standard atmosphere
//! (latitude, season). The result is 0..1; a propeller engine tops out at kPropContrailStrength.
inline float Contrail(float alt, float power, Propulsion engine = Propulsion::Jet, float tempOffsetK = 0.0f)
{
    const float t = TemperatureK(alt) + tempOffsetK;
    if (t > 242.0f) // the threshold never exceeds about 238 K (sea level), so the solver is for cold air only
        return 0.0f;
    const float tc = static_cast<float>(ContrailThresholdK(PressurePa(alt), OverallEfficiency(engine), kContrailHumidity));
    const float strength = engine == Propulsion::Jet ? 1.0f : kPropContrailStrength;
    return Smooth(tc + 3.0f, tc - 3.0f, t) * Smooth(0.1f, 0.4f, power) * strength;
}

//! The afterburner (0..1) from the throttle, for a jet that has one.
inline float Afterburner(float throttle, bool engineOn, bool hasBurner)
{
    return (engineOn && hasBurner) ? Smooth(0.82f, 1.0f, throttle) : 0.0f;
}

//! A fast airplane worth the jet-only effects (afterburner, vapour cone, wing vapour); propeller planes make contrails only.
inline bool IsJet(float maxSpeedMs) { return maxSpeedMs >= 160.0f; }
//! One with an afterburner (the A-10 is a jet and has none).
inline bool HasBurner(float maxSpeedMs) { return maxSpeedMs >= 250.0f; }

//! The load factor along the aircraft's up axis from its acceleration along it: 1 g in level flight.
inline float LoadFactor(float accelAlongUp) { return std::clamp(1.0f + accelAlongUp / 9.80665f, -4.0f, 12.0f); }

bool Enabled();

//! This frame's jets for the renderer, nearest first, relative to the camera (the layout is
//! wgpu_renderer.hpp's wgr_set_jet_fx). Leaves `out` empty when nothing is in range; the caller
//! sends one empty header after the last jet has gone.
void Collect(std::vector<float>& out, float camX, float camY, float camZ);
} // namespace Poseidon::JetFx
