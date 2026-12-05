#pragma once

// ZEUS-AIR: the Zeus tab's "Spawn in the air as pilot" -- an aircraft (the F-16C OP_F16 from @OP_Jet, or any
// CfgVehicles air class) placed above the Zeus cursor at a chosen height and speed, heading where the camera looks,
// with the player in the pilot seat. This header is the pure part (no engine types), so the numbers are unit-tested
// (tests/unit/engine/Poseidon/Dev/Debug/test_zeus_air_spawn.cpp); DebugOverlay.cpp does the spawning.

#include <algorithm>
#include <cmath>

namespace Poseidon::Dev
{
inline constexpr float kZeusAirDefaultAltitude = 500.0f; // metres above the ground under the cursor
inline constexpr float kZeusAirDefaultSpeed = 250.0f;    // m/s
inline constexpr float kZeusAirMinAltitude = 30.0f;
inline constexpr float kZeusAirMaxAltitude = 10000.0f;
inline constexpr float kZeusAirMinSpeed = 0.0f;
inline constexpr float kZeusAirMaxSpeed = 700.0f;

struct ZeusAirSpawnRequest
{
    float groundX = 0, groundY = 0, groundZ = 0; // the ground (or sea) point under the Zeus cursor
    float camDirX = 0, camDirZ = 1;              // the camera's forward, horizontal part
    float camUpX = 0, camUpZ = 0;                // the camera's up, horizontal part: forward when looking straight down
    float altitude = kZeusAirDefaultAltitude;    // above groundY
    float speed = kZeusAirDefaultSpeed;          // requested
    float maxSpeedMs = 0;                        // the class's config maxSpeed in m/s; 0 = unknown, no cap
};

struct ZeusAirSpawnPlan
{
    float x = 0, y = 0, z = 0; // where the aircraft goes
    float dirX = 0, dirZ = 1;  // its heading as a unit horizontal vector (x east, z north)
    float headingDeg = 0;      // the same as a compass heading, 0..360 (0 north, 90 east), as getDir reads it
    float speed = 0;           // what it is given, m/s
    float velX = 0, velZ = 0;  // speed along the heading
};

// Heading: the camera's horizontal forward; a Zeus camera looking straight down has none, and then its up vector
// (which points forward on screen) is used; with neither, north.
inline ZeusAirSpawnPlan PlanZeusAirSpawn(const ZeusAirSpawnRequest& r)
{
    ZeusAirSpawnPlan p;
    float dx = r.camDirX, dz = r.camDirZ;
    float len = std::sqrt(dx * dx + dz * dz);
    if (!(len > 1e-3f))
    {
        dx = r.camUpX;
        dz = r.camUpZ;
        len = std::sqrt(dx * dx + dz * dz);
    }
    if (!(len > 1e-3f))
    {
        dx = 0;
        dz = 1;
        len = 1;
    }
    p.dirX = dx / len;
    p.dirZ = dz / len;
    float heading = std::atan2(p.dirX, p.dirZ) * (180.0f / 3.14159265358979f);
    if (heading < 0)
        heading += 360.0f;
    if (heading >= 360.0f)
        heading -= 360.0f;
    p.headingDeg = heading;

    const float altitude =
        std::clamp(std::isfinite(r.altitude) ? r.altitude : kZeusAirDefaultAltitude, kZeusAirMinAltitude, kZeusAirMaxAltitude);
    p.x = r.groundX;
    p.z = r.groundZ;
    p.y = r.groundY + altitude;

    float speed = std::clamp(std::isfinite(r.speed) ? r.speed : kZeusAirDefaultSpeed, kZeusAirMinSpeed, kZeusAirMaxSpeed);
    // never faster than the aircraft can fly: 250 m/s is the F-16's cruise, the retail A-10 tops out near 200
    if (r.maxSpeedMs > 0)
        speed = std::min(speed, r.maxSpeedMs);
    p.speed = speed;
    p.velX = p.dirX * speed;
    p.velZ = p.dirZ * speed;
    return p;
}

// The class Zeus spawns in the air: the one asked for when the config has it, else the fallback (the F-16 needs
// @OP_Jet; without the pack the retail A10 flies instead, as the whole-world jet start does).
inline const char* ZeusAirClassOrFallback(const char* wanted, bool wantedExists, const char* fallback)
{
    return wantedExists || !fallback ? wanted : fallback;
}
} // namespace Poseidon::Dev
