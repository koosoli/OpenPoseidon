#pragma once

#include <cmath>
#include <cstdlib>

namespace AudioMath
{

// Distance model for 3D sounds - ON by default (owner 2026-11-28); WGR_AUDIO_AIR_LOSS=0 restores the
// DX8 model with its -40 dB floor.
//
// Ported from VBS1 Remastered (GPLv3) commit f228b87. The DX8 port caps the inverse-distance
// law at 100x the reference distance (DirectSound's software MaxDistance), and past it the
// clamped model stops attenuating: every 3D sound holds at a -40 dB floor however far away it is
// (VBS1R: a rotor 9.6 km off, a turret servo at 400 m). With the switch on the law runs on (no
// max distance) and the air takes its share on top: a broadband 4 dB per km here, and the loss
// of high frequencies through EFX air absorption (OpenAL) / Steam Audio's own air absorption.
inline bool AirLossEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_AUDIO_AIR_LOSS");
        return !(v && v[0] == '0' && v[1] == 0);
    }();
    return on;
}

constexpr float kAirLossDbPerKm = 4.0f;

// Broadband attenuation by the atmosphere over `distance` metres (linear amplitude gain);
// 1 when the switch is off.
inline float AirGain(float distance)
{
    if (!AirLossEnabled() || distance <= 0.f)
        return 1.f;
    return std::pow(10.f, -kAirLossDbPerKm * distance * (0.001f / 20.f));
}

// 3D reference distance from volume and accommodation
// Used by OpenAL (AL_REFERENCE_DISTANCE)
// Origin: DirectSound MinDistance = sqrt(vol * accom) * 30
inline float ReferenceDistance(float volume, float accommodation)
{
    float d = std::sqrt(volume * accommodation) * 30.f;
    return d < 1e-6f ? 1e-6f : d;
}

// Max audible distance (100x reference, matching DirectSound MaxDistance)
inline float MaxDistance(float volume, float accommodation)
{
    return ReferenceDistance(volume, accommodation) * 100.f;
}

// 2D gain: volume * accommodation * categoryAdjust
// Clamped to [0, 1] matching DX8 dB roundtrip (float2db clamps at 0 dB)
inline float Gain2D(float volume, float accommodation, bool accomEnabled, float volumeAdjust)
{
    float g = volume;
    if (accomEnabled)
        g *= accommodation;
    g *= volumeAdjust;
    if (g <= 0.f)
        return 0.f;
    if (g >= 1.f)
        return 1.f;
    return g;
}

// 3D gain: category adjust only (distance handles volume via 3D curves)
// Match DX8 dB roundtrip: float2db clamps to 0 dB for values >= 1.0
inline float Gain3D(float volumeAdjust)
{
    if (volumeAdjust <= 0.f)
        return 0.f;
    if (volumeAdjust >= 1.f)
        return 1.f;
    return volumeAdjust;
}

} // namespace AudioMath

