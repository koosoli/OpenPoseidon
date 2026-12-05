// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Prefetch along the motion, after SmartImposter (MIT; src/globe/scene.rs prepare() and LEAD_FRAMES / MAX_LEAD /
// MIN_LEAD): moving fast, missing ground tiles are requested by their distance from where the camera will be about
// 30 frames from now, so the workers fill the ground ahead instead of chasing the tiles under the camera, which are
// behind it by the time they arrive. Still or slow (a lead under 60 m), nearest the camera first. Capped at 15 km.
//
// Only the ORDER of requests changes. Which tiles a view wants, and so every texel drawn once they are in, is chosen
// from the camera as before (EarthTileCache::Plan, EarthHeightCache::Run, EarthGroundNodes::Draw).
//
// SmartImposter counts frames; this counts time -- 30 frames at 60 Hz, 0.5 s -- so the lead does not shrink when the
// frame rate rises. POSEIDON_EARTH_PREFETCH=0 turns it off (nearest first, always); POSEIDON_EARTH_PREFETCH_LEAD_S
// sets the lead time. Both are read every frame, so a harness can A/B them in one run (triSetEnv).
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace Poseidon
{
struct EarthMotionLead
{
    static constexpr double LeadSeconds = 0.5; // SmartImposter LEAD_FRAMES = 30, at 60 Hz
    static constexpr double MaxLead = 15000.0; // m
    static constexpr double MinLead = 60.0;    // m: below this the camera counts as still
    static constexpr double Smoothing = 0.5;   // s: the velocity's time constant (harness poses arrive in steps)

    // Velocity in the local frame (m/s, x east, z north) and the lead's horizontal offset (m).
    double velocity[2] = {0, 0};
    double lead[2] = {0, 0};
    bool active = false;

    static bool Enabled()
    {
        const char* v = std::getenv("POSEIDON_EARTH_PREFETCH");
        return !(v && v[0] == '0');
    }
    static double Seconds()
    {
        const char* v = std::getenv("POSEIDON_EARTH_PREFETCH_LEAD_S");
        const double s = v && *v ? std::atof(v) : LeadSeconds;
        return std::isfinite(s) ? std::clamp(s, 0.0, 60.0) : LeadSeconds;
    }
    // The horizontal lead for a velocity: v * seconds, capped at MaxLead, none under MinLead.
    static bool LeadFor(const double v[2], double seconds, double out[2])
    {
        out[0] = v[0] * seconds;
        out[1] = v[1] * seconds;
        const double length = std::hypot(out[0], out[1]);
        if (!(length > MinLead))
        {
            out[0] = out[1] = 0;
            return false;
        }
        if (length > MaxLead)
        {
            out[0] *= MaxLead / length;
            out[1] *= MaxLead / length;
        }
        return true;
    }

    // Once a frame with the camera's local position. `revision` changes when the local frame's origin moves (the
    // position jumps then): the velocity restarts from zero.
    void Update(double x, double z, std::chrono::steady_clock::time_point now, uint64_t revision)
    {
        if (revision != _revision || !_started)
        {
            _revision = revision;
            _started = true;
            velocity[0] = velocity[1] = 0;
        }
        else
        {
            const double dt = std::chrono::duration<double>(now - _at).count();
            if (dt > 0.0 && dt < 0.5)
            {
                const double k = std::min(dt / Smoothing, 1.0);
                velocity[0] += ((x - _x) / dt - velocity[0]) * k;
                velocity[1] += ((z - _z) / dt - velocity[1]) * k;
            }
        }
        _x = x;
        _z = z;
        _at = now;
        active = Enabled() && LeadFor(velocity, Seconds(), lead);
        if (!active)
            lead[0] = lead[1] = 0;
    }

  private:
    double _x = 0, _z = 0;
    std::chrono::steady_clock::time_point _at{};
    uint64_t _revision = 0;
    bool _started = false;
};
} // namespace Poseidon
