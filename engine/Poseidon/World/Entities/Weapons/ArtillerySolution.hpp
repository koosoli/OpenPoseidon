// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <cmath>

namespace Poseidon::Artillery
{

/// Fire control for a scripted artillery round (Arma 3's commandArtilleryFire, doArtilleryFire,
/// inRangeOfArtillery, getArtilleryETA; GameStateExtA3.cpp).
///
/// Arma 3's artillery fires a drag-free round (its artillery shells have airFriction 0) on the high
/// angle, at the magazine's initSpeed times the `artilleryCharge` of one of the weapon's fire modes
/// (mortar_82mm: 200 m/s x 0.35 / 0.7 / 1). The artillery computer takes the smallest charge that
/// reaches. Inferred from the config values and the public description of the artillery computer;
/// the original's fire control code is not known.
///
/// Its flights are long: an 82 mm round to 600 m flies 28 s, to 3 km over 40 s. This engine's shells
/// expire after their `timeToLive` (20 s when the ammunition names none, ShellParamsFor), and an
/// expired shell is removed without exploding -- a mortar round ordered past ~450 m vanished in the
/// air (2026-11-18). The round is therefore kept alive for its flight (`Lifetime`).

inline constexpr float Gravity = 9.8066f;

/// Seconds a round must live to land: its flight plus a margin for the drag the engine still applies
/// between the script's velocity updates and for a target below the gun.
inline float Lifetime(float flightTime)
{
    return std::max(flightTime, 0.0f) * 1.25f + 10.0f;
}

/// The high-angle solution for a drag-free round at `speed` (m/s) over a horizontal distance `distance`
/// (m) to a target `height` (m) above the muzzle. False when the round cannot reach it.
inline bool HighAngle(float speed, float distance, float height, float g, float& elevation, float& flightTime)
{
    if (!(speed > 0.0f) || !(g > 0.0f))
        return false;
    const float d = std::max(distance, 1.0f);
    const float v2 = speed * speed;
    const float q = v2 * v2 - g * (g * d * d + 2.0f * height * v2);
    if (q < 0.0f)
        return false;
    elevation = std::atan((v2 + std::sqrt(q)) / (g * d));
    flightTime = d / (speed * std::cos(elevation));
    return true;
}

struct Solution
{
    bool reachable = false;
    int charge = -1;         ///< index into the charges; the strongest when out of range
    float speed = 0.0f;      ///< muzzle speed, m/s
    float elevation = 0.0f;  ///< radians above the horizon
    float flightTime = 0.0f; ///< seconds
};

/// The smallest of `charges` (fractions of `initSpeed`) that reaches the target, fired high angle.
/// No charges: the full `initSpeed`. Out of reach: the strongest charge at 45 degrees, reachable false.
inline Solution Solve(float initSpeed, const float* charges, int chargeCount, float distance, float height,
                      float g = Gravity)
{
    static const float full = 1.0f;
    if (!charges || chargeCount <= 0)
    {
        charges = &full;
        chargeCount = 1;
    }
    Solution best;
    int strongest = -1;
    for (int i = 0; i < chargeCount; i++)
    {
        const float speed = initSpeed * charges[i];
        if (!(speed > 0.0f))
            continue;
        if (strongest < 0 || speed > initSpeed * charges[strongest])
            strongest = i;
        float elevation = 0.0f, time = 0.0f;
        if (HighAngle(speed, distance, height, g, elevation, time) && (!best.reachable || speed < best.speed))
        {
            best.reachable = true;
            best.charge = i;
            best.speed = speed;
            best.elevation = elevation;
            best.flightTime = time;
        }
    }
    if (!best.reachable && strongest >= 0)
    {
        best.charge = strongest;
        best.speed = initSpeed * charges[strongest];
        best.elevation = 0.7853982f;
        best.flightTime = std::max(distance, 1.0f) / (best.speed * std::cos(best.elevation));
    }
    return best;
}

} // namespace Poseidon::Artillery
