// SPDX-License-Identifier: GPL-3.0-or-later
#include "CameraShake.hpp"

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace Poseidon
{
namespace
{
struct Blast
{
    Vector3 pos;
    float size = 0;
    float age = 0;        // s since the flash
    float arrive = -1;    // s after the flash the wave reached the camera (-1: not yet)
    float strength = 0;   // 0..1 at arrival
};

std::vector<Blast>& Blasts()
{
    static std::vector<Blast> blasts;
    return blasts;
}

float g_clock = 0;
} // namespace

float CameraShakeGain()
{
    static const float gain = []
    {
        const char* v = std::getenv("WGR_CAMERA_SHAKE");
        // on by default since 2026-11-01 (the owner's pick); 0 turns it off
        return v ? std::clamp(static_cast<float>(std::atof(v)), 0.0f, 4.0f) : 1.0f;
    }();
    return gain;
}

void AddCameraShake(Vector3Par pos, float size)
{
    if (CameraShakeGain() <= 0.0f)
        return;
    auto& blasts = Blasts();
    if (blasts.size() >= 16)
        blasts.erase(blasts.begin());
    Blast b;
    b.pos = pos;
    b.size = std::clamp(size, 0.0f, 2.0f);
    blasts.push_back(b);
}

void ApplyCameraShake(Matrix4& transform, float deltaT)
{
    auto& blasts = Blasts();
    if (blasts.empty())
        return;
    const float dt = std::clamp(deltaT, 0.0f, 0.1f);
    g_clock += dt;
    const Vector3 cam = transform.Position();
    float trauma = 0;
    for (Blast& b : blasts)
    {
        b.age += dt;
        const float dist = (b.pos - cam).Size();
        if (b.arrive < 0 && b.age * 340.0f >= dist)
        {
            // felt out to ~65 m for a grenade, ~150 m for a shell; strongest close in (owner,
            // 2026-11-01: at ~25 / 85 m and trauma squared a shell 40 m off turned the view a
            // quarter of a degree, which nobody felt)
            const float reach = 40.0f + 110.0f * b.size;
            const float u = std::clamp(1.0f - dist / reach, 0.0f, 1.0f);
            b.strength = std::min(1.0f, (0.4f + 0.6f * b.size) * u * std::sqrt(u) * 1.8f);
            b.arrive = b.age;
            if (b.strength > 0.02f)
                LOG_INFO(World, "Camera shake: blast size {:.2f} at {:.0f} m, strength {:.2f}", b.size, dist, b.strength);
        }
        if (b.arrive >= 0)
            trauma += b.strength * std::exp(-(b.age - b.arrive) / 0.35f);
    }
    blasts.erase(std::remove_if(blasts.begin(), blasts.end(),
                                [](const Blast& b) { return b.arrive >= 0 && b.age - b.arrive > 3.0f; }),
                 blasts.end());
    trauma = std::min(trauma, 1.0f);
    if (trauma < 1e-3f)
        return;
    // trauma^1.5: a distant thud still moves the view a little, a near one jolts it (a shell at
    // 40 m about 2 degrees); smooth noise from incommensurate sines -- a fast rattle (~15-25 Hz) on
    // a slower shove (~6 Hz), so it reads as a blow and not as a sway
    const float t = g_clock;
    const float a = trauma * std::sqrt(trauma) * CameraShakeGain();
    const float pitch = a * (0.026f * (std::sin(t * 97.0f) * 0.6f + std::sin(t * 151.0f + 1.3f) * 0.4f) +
                             0.014f * std::sin(t * 37.0f + 0.7f));
    const float yaw = a * (0.018f * (std::sin(t * 113.0f + 2.1f) * 0.6f + std::sin(t * 167.0f + 0.4f) * 0.4f) +
                           0.010f * std::sin(t * 41.0f + 2.6f));
    const float roll = a * 0.016f * (std::sin(t * 89.0f + 4.2f) * 0.6f + std::sin(t * 139.0f + 3.3f) * 0.4f);
    Matrix3 shake = Matrix3(MRotationY, yaw) * Matrix3(MRotationX, pitch) * Matrix3(MRotationZ, roll);
    transform.SetOrientation(transform.Orientation() * shake);
}
} // namespace Poseidon
