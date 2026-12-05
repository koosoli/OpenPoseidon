#pragma once
#include <cstdio>

// VEH-CRASH diagnostic (owner report 2026-11-18: "in old OFP missions some vehicles just explode").
// POSEIDON_CRASH_LOG=1 logs every collision crash a ground vehicle takes damage from -- the vehicle, its
// position and speed, the crash amount, and the object it hit (shape, distance, destruct type, mass) --
// and every vehicle death, with whether the vehicle stood on a road or bridge. Off by default, log only.

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>

#include <cstdlib>
#include <unordered_map>

namespace Poseidon::CrashLog
{
inline bool Enabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("POSEIDON_CRASH_LOG");
        return v && v[0] == '1';
    }();
    return on;
}

// "road <texture> +<lift> m" when a road or bridge surface is under (x, z), "off-road" otherwise
inline void RoadAt(float x, float z, char* out, size_t size)
{
    Texture* texture = nullptr;
    const float road = GLandscape->RoadSurfaceY(x, z, nullptr, nullptr, &texture);
    const float ground = GLandscape->SurfaceY(x, z);
    if (road > ground + 0.02f)
        std::snprintf(out, size, "ROAD/BRIDGE +%.2f m (%s)", road - ground, texture ? texture->Name() : "-");
    else if (texture && texture->Name())
        std::snprintf(out, size, "ground (%s)", texture->Name());
    else
        std::snprintf(out, size, "ground");
}

inline void Crash(const char* kind, const Object& vehicle, float crash, float speed, const Object* hit, float hitSpeed)
{
    if (!Enabled())
        return;
    char road[256];
    const Vector3 p = vehicle.Position();
    RoadAt(p.X(), p.Z(), road, sizeof(road));
    const char* shape = hit && hit->GetShape() ? (const char*)hit->GetShape()->GetName() : "-";
    const float dist = hit ? hit->Position().Distance(p) : 0.0f;
    LOG_INFO(Physics,
             "VEH-CRASH {} {} crash={:.2f} dmg={:.3f} speed={:.1f} at [{:.1f}, {:.1f}, {:.1f}] {} | hit {} id={} "
             "dist={:.1f} destruct={} static={} mass={:.0f} relSpeed={:.1f}",
             kind, (const char*)vehicle.GetDebugName(), crash, vehicle.GetTotalDammage(), speed, p.X(), p.Z(), p.Y(),
             road, shape, hit ? hit->ID() : -1, dist, hit ? int(hit->GetDestructType()) : -1,
             hit ? int(hit->Static()) : -1, hit ? hit->GetMass() : 0.0f, hitSpeed);
}

inline void ShooterText(const Object& vehicle, const Object* owner, char* out, size_t n);

// Damage without a shot (crashes, fording, impulses, scripts' objects): summed per vehicle and logged every 0.02,
// so a slow drain (deep water) shows as well as one blow. `owner` is who the engine says did it.
inline void Unshot(const Object& vehicle, const Object* owner, float val, float valRange)
{
    if (!Enabled() || val <= 0.0f)
        return;
    static std::unordered_map<const Object*, float> pending;
    float& sum = pending[&vehicle];
    sum += val;
    if (sum < 0.02f)
        return;
    char road[256];
    const Vector3 p = vehicle.Position();
    RoadAt(p.X(), p.Z(), road, sizeof(road));
    const float sea = GLandscape->GetSeaLevel();
    char who[256];
    ShooterText(vehicle, owner, who, sizeof(who));
    LOG_INFO(Physics, "VEH-DMG {} +{:.3f} (range {:.1f}) by {} -> total {:.3f} at [{:.1f}, {:.1f}, {:.1f}] ground {:.2f} sea {:.2f} {}",
             (const char*)vehicle.GetDebugName(), sum, valRange,
             who, vehicle.GetTotalDammage(),
             p.X(), p.Z(), p.Y(), GLandscape->SurfaceY(p.X(), p.Z()), sea, road);
    sum = 0.0f;
}

// The delayed explosion is armed (a fuel, engine or hull hit at 0.9): the vehicle blows up 2-20 s later whatever
// happens next, which is what "it just exploded" looks like.
inline void ExplosionArmed(const Object& vehicle, float fuel, float engine, float hull, float delay)
{
    if (!Enabled())
        return;
    const Vector3 p = vehicle.Position();
    LOG_INFO(Physics, "VEH-ARMED {} explodes in {:.1f} s: fuel hit {:.2f} engine hit {:.2f} hull hit {:.2f} total {:.3f} at [{:.1f}, {:.1f}, {:.1f}]",
             (const char*)vehicle.GetDebugName(), delay, fuel, engine, hull, vehicle.GetTotalDammage(), p.X(), p.Z(), p.Y());
}

// The shooter's name, distance and position (owner 2026-11-19: "find out from how far the tank was shot").
inline void ShooterText(const Object& vehicle, const Object* owner, char* out, size_t n)
{
    if (!owner)
    {
        std::snprintf(out, n, "-");
        return;
    }
    if (owner == &vehicle)
    {
        std::snprintf(out, n, "self");
        return;
    }
    const Vector3 o = owner->Position();
    const float d = (o - vehicle.Position()).Size();
    std::snprintf(out, n, "%s from %.0f m at [%.1f, %.1f, %.1f]", (const char*)owner->GetDebugName(), d, o.X(), o.Z(),
                  o.Y());
}

// A shot or explosion that hit the vehicle: the ammo, the damage and the shooter's distance.
inline void Shot(const Object& vehicle, const Object* owner, const char* ammo, float val, float valRange)
{
    if (!Enabled() || val <= 0.0f)
        return;
    char who[256];
    ShooterText(vehicle, owner, who, sizeof(who));
    LOG_INFO(Physics, "VEH-HIT {} +{:.3f} (range {:.1f}) ammo={} by {} -> total {:.3f}", (const char*)vehicle.GetDebugName(),
             val, valRange, ammo && *ammo ? ammo : "-", who, vehicle.GetTotalDammage());
}

inline void Death(const Object& vehicle, const Object* killer)
{
    if (!Enabled())
        return;
    char road[256];
    const Vector3 p = vehicle.Position();
    RoadAt(p.X(), p.Z(), road, sizeof(road));
    char who[256];
    ShooterText(vehicle, killer, who, sizeof(who));
    LOG_INFO(Physics, "VEH-DEATH {} killer={} at [{:.1f}, {:.1f}, {:.1f}] up={:.2f} {}",
             (const char*)vehicle.GetDebugName(), who, p.X(), p.Z(), p.Y(), vehicle.DirectionUp().Y(), road);
}
} // namespace Poseidon::CrashLog
