// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Smoke grenade launchers and IR decoy flares: the arithmetic, with no engine types, so a unit test can check it.
//
// Work package 4 of design notes The design (a salvo thrown in a fan from
// launcher clusters on the turret, flares that a heat seeker may take instead of its target, the AI using both) is
// the VBS1R fork's (D:\OPRef\vbs1-remastered, GPLv3: TankSmoke.{hpp,cpp}, Decoys.{hpp,cpp}); the numbers and the
// config keys here are this engine's own. The code that uses it: World/Entities/Vehicles/Ground/VehicleSmoke.*,
// World/Entities/Weapons/Decoys.*.

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>

namespace Poseidon::Countermeasures
{
inline constexpr float kPi = 3.14159265358979f;
inline constexpr float kGravity = 9.81f;

//! The FireWeapon network message carries a smoke salvo and a flare program as a reserved NEGATIVE weapon index
//! (a real weapon index is >= 0, the crew stations of other code use -1.. -9): the receiver recognises it before it
//! looks at the magazine. A salvo is exactly kNetSmokeSalvo; a flare program is kNetFlareBase - seed.
inline constexpr int kNetSmokeSalvo = -200;
inline constexpr int kNetFlareBase = -1000;
//! flare programs differ by a 14 bit seed (it scatters the cartridges; every machine flies the same flares)
inline constexpr int kFlareSeedMask = 0x3fff;

inline constexpr int NetFlareIndex(int seed)
{
    return kNetFlareBase - (seed & kFlareSeedMask);
}
inline constexpr bool IsNetFlareIndex(int weapon)
{
    return weapon <= kNetFlareBase && weapon >= kNetFlareBase - kFlareSeedMask;
}
inline constexpr int NetFlareSeed(int weapon)
{
    return kNetFlareBase - weapon;
}
inline constexpr bool IsNetCountermeasure(int weapon)
{
    return weapon == kNetSmokeSalvo || IsNetFlareIndex(weapon);
}

//! ATManualFire with this param: fire the smoke launchers (the action menu, `action ["manualFire", veh, 1443]`)
inline constexpr int kSmokeActionParam = 0x5a3;
//! ATManualFire with this param: drop flares
inline constexpr int kFlareActionParam = 0x5a4;

// ---------------------------------------------------------------------------------------------------------- smoke

struct Vec3
{
    float x = 0, y = 0, z = 0;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b)
{
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
inline Vec3 operator*(const Vec3& a, float k)
{
    return {a.x * k, a.y * k, a.z * k};
}
inline float Dot(const Vec3& a, const Vec3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}
inline float Length(const Vec3& a)
{
    return std::sqrt(Dot(a, a));
}
inline Vec3 Normalized(const Vec3& a)
{
    const float l = Length(a);
    return l > 1e-9f ? a * (1.0f / l) : Vec3{0, 0, 1};
}

//! The launchers of one vehicle, as its config gives them.
struct SmokeSpec
{
    int points = 2;                 // launcher clusters (left, right)
    int grenadesPerPoint = 3;       // thrown from each cluster in one salvo
    float fanFromDeg = 10.0f;       // off the turret's front, outwards
    float fanToDeg = 50.0f;
    float elevationDeg = 22.0f;     // over the horizon
    float speed = 22.0f;            // m/s off the tube
    float speedRandom = 0.08f;      // share of random speed, +-
    float interval = 0.08f;         // s between the grenades of a salvo
    float reload = 3.0f;            // s after a salvo before the next can go
    float aiDamage = 0.03f;         // AI: a hit raising the damage at least this much
    float aiCooldown = 45.0f;       // AI: s before it fires again
};

//! grenades in one full salvo
inline int PerSalvo(const SmokeSpec& s)
{
    return std::max(1, s.points) * std::max(1, s.grenadesPerPoint);
}
//! salvos a store of `grenades` still gives, the last one maybe short
inline int SalvosLeft(const SmokeSpec& s, int grenades)
{
    const int per = PerSalvo(s);
    return grenades > 0 ? (grenades + per - 1) / per : 0;
}
//! grenades the next salvo throws
inline int SalvoSize(const SmokeSpec& s, int grenades)
{
    return std::max(0, std::min(PerSalvo(s), grenades));
}

//! Where a grenade of a salvo goes: grenade `k` of the salvo comes from cluster k % points, and is the (k / points)th
//! of that cluster, which sets its azimuth on the fan (the first nearest the gun, the last widest). `side` is +1 for
//! the vehicle's left cluster, -1 for its right: the fan opens away from the gun on its own side.
struct Launch
{
    int point = 0;
    float azimuthDeg = 0;   // off the gun, towards `side`
    Vec3 direction;         // unit, in the frame (forward, left, up)
};

//! `forward`, `left`, `up`: the gun's horizontal heading and the axes it makes (any right-handed frame; the result is
//! in the same frame). Direction = forward*cos(az)*cos(el) + left*side*sin(az)*cos(el) + up*sin(el).
inline Launch SalvoGrenade(const SmokeSpec& s, int k, float side, const Vec3& forward, const Vec3& left,
                           const Vec3& up)
{
    Launch r;
    const int np = std::max(1, s.points);
    r.point = k % np;
    const int j = k / np;
    const int per = std::max(1, s.grenadesPerPoint);
    const float t = per > 1 ? float(std::min(j, per - 1)) / float(per - 1) : 0.5f;
    r.azimuthDeg = s.fanFromDeg + (s.fanToDeg - s.fanFromDeg) * t;
    const float az = r.azimuthDeg * (kPi / 180.0f);
    const float el = s.elevationDeg * (kPi / 180.0f);
    const Vec3 flat = Normalized(forward * std::cos(az) + left * (side * std::sin(az)));
    r.direction = Normalized(flat * std::cos(el) + up * std::sin(el));
    return r;
}

//! how far a grenade thrown with `speed` at `elevationDeg` lands on level ground
inline float BurstRange(float speed, float elevationDeg)
{
    return speed * speed * std::sin(2.0f * elevationDeg * (kPi / 180.0f)) / kGravity;
}

//! The AI commander fires when a hit it survives raised the damage by `spec.aiDamage`, the launchers are loaded, it is
//! not cooling down and the tank is not about to die anyway.
inline bool AiSmokeAfterHit(const SmokeSpec& s, float damageBefore, float damageNow, float cooldownLeft, bool ready,
                            int grenades)
{
    return s.aiDamage > 0 && damageBefore >= 0 && damageNow >= damageBefore + s.aiDamage && damageNow < 0.95f &&
           cooldownLeft <= 0 && ready && grenades > 0;
}

//! A guided anti-tank missile is on its way to this tank: fire a screen once, `delay` later (a crew needs a moment).
inline float AiSmokeReactionDelay(float ability)
{
    return 0.8f + 1.6f * (1.0f - std::clamp(ability, 0.0f, 1.0f));
}

// ---------------------------------------------------------------------------------------------------------- flares

//! A flare program: `count` cartridges `interval` seconds apart, alternating sides, from one dispenser.
struct FlareSpec
{
    int cartridges = 0;         // in the dispenser
    int perProgram = 6;         // a program
    float interval = 0.22f;     // s between cartridges
    float burn = 4.0f;          // s a flare burns (3.6 .. 4.6 with the scatter)
    float aiDelayBase = 0.6f;   // s the AI needs to react at best
};

inline int ProgramsLeft(const FlareSpec& f)
{
    const int per = std::max(1, f.perProgram);
    return f.cartridges > 0 ? (f.cartridges + per - 1) / per : 0;
}
inline int ProgramSize(const FlareSpec& f)
{
    return std::max(0, std::min(std::max(1, f.perProgram), f.cartridges));
}

//! the cartridge `index` of a program goes out on the right when odd
inline bool FlareOnRight(int index)
{
    return (index & 1) != 0;
}

//! A tiny deterministic generator: every machine flies the same flares from the same seed.
inline float SeedRandom(unsigned& state)
{
    state = state * 1664525u + 1013904223u;
    return float((state >> 8) & 0xffffff) / 16777216.0f;
}
inline unsigned FlareStreamSeed(int seed, int index)
{
    return unsigned(seed) * 2654435761u + unsigned(index) * 40503u + 17u;
}

//! brightness of a burning flare over its life: it flares up in 0.15 s, then fades
inline float FlareBrightness(float age, float life)
{
    if (age < 0.15f)
        return std::max(age, 0.0f) / 0.15f;
    return std::clamp(1.0f - (age - 0.5f) / std::max(life, 0.5f), 0.0f, 1.0f);
}

//! What a heat seeker sees in a flare. `resist`: how well it tells a flare from an engine (0: not at all, 1: always).
//! `offAngleDeg`: the flare's angle from the target as the seeker sees them; `holdConeDeg`: the seeker's view.
//! `flightTime`: s since launch; `targetRange`: m to the target. `signature`: >1 for a big, hot target (outshines).
//! 0 when the flare is outside the seeker's view.
inline float DecoyChance(float resist, float offAngleDeg, float holdConeDeg, float flightTime, float targetRange,
                         float signature = 1.0f)
{
    if (offAngleDeg > holdConeDeg)
        return 0.0f;
    // near the target in the view: it is in the seeker's spot
    const float angleF = 1.0f - 0.5f * offAngleDeg / std::max(holdConeDeg, 0.5f);
    // just launched, the seeker is locked hard on the big signature
    const float ageF = flightTime < 1.0f ? 0.5f : 1.0f;
    // too late: the target already fills the view
    const float rangeF = targetRange < 200.0f ? 0.3f : (targetRange < 600.0f ? 0.7f : 1.0f);
    const float c = (1.0f - std::clamp(resist, 0.0f, 1.0f)) * angleF * ageF * rangeF / std::max(signature, 0.25f);
    return std::clamp(c, 0.0f, 1.0f);
}

//! A flare may be taken once it has separated from the aircraft and while it still burns.
inline bool FlareSeeable(float age, float life)
{
    return age >= 0.25f && age <= life - 0.6f;
}

//! The flares a seeker has judged (kept its target through), so it does not roll for the same one twice.
struct SeekerMemory
{
    int taken = -1;                     // the flare it follows, -1: none
    int judged = 0;
    std::array<int, 16> judgedUid{};
    bool Judged(int uid) const
    {
        for (int i = 0; i < judged; i++)
            if (judgedUid[i] == uid)
                return true;
        return false;
    }
    void Judge(int uid)
    {
        if (judged < int(judgedUid.size()))
            judgedUid[judged++] = uid;
    }
};

//! A flare is thrown out of the dispenser: its speed over the aircraft's, m/s
inline float FlareEjectSpeed(float random01)
{
    return 26.0f + 10.0f * random01;
}

//! The AI aircraft's reaction to a heat seeker launched at it: the first program `delay` s later, a second a bit
//! after if the missile still comes (the caller decides: it asks again).
inline float AiFlareReactionDelay(float ability, float base)
{
    return base + 1.4f * (1.0f - std::clamp(ability, 0.0f, 1.0f));
}

// ---------------------------------------------------------------------------------------------------------- config

//! "60Rnd_CMFlareMagazine" -> 60, "SmokeLauncherMod" -> 0: the number a magazine's name starts with
inline int LeadingCount(const char* name)
{
    if (!name)
        return 0;
    long n = 0;
    int digits = 0;
    while (*name && std::isdigit(static_cast<unsigned char>(*name)) && digits < 6)
    {
        n = n * 10 + (*name - '0');
        name++;
        digits++;
    }
    return int(n);
}

//! Case-insensitive "does `name` contain `part`"
inline bool NameHas(const char* name, const char* part)
{
    if (!name || !part || !*part)
        return false;
    for (const char* a = name; *a; a++)
    {
        const char* x = a;
        const char* y = part;
        while (*x && *y && std::tolower(static_cast<unsigned char>(*x)) == std::tolower(static_cast<unsigned char>(*y)))
        {
            x++;
            y++;
        }
        if (!*y)
            return true;
    }
    return false;
}

//! An Arma weapon name that is a smoke launcher / a flare dispenser (SmokeLauncher, CMFlareLauncher, FlareLauncher,
//! CMFlare ... ; not a hand grenade "SmokeShell")
inline bool IsSmokeLauncherWeapon(const char* name)
{
    return NameHas(name, "smokelauncher") || NameHas(name, "smoke_launcher");
}
inline bool IsFlareDispenserWeapon(const char* name)
{
    return NameHas(name, "cmflare") || NameHas(name, "flarelauncher") || NameHas(name, "flare_launcher") ||
           NameHas(name, "cmlauncher");
}
//! the magazine of an Arma 2/3 flare dispenser ("120Rnd_CMFlare_Chaff_Magazine", "60Rnd_CMFlareMagazine"),
//! not a chaff-only one
inline bool IsFlareMagazine(const char* name)
{
    return NameHas(name, "cmflare") || NameHas(name, "flare_magazine") || NameHas(name, "flaremagazine");
}
inline bool IsSmokeLauncherMagazine(const char* name)
{
    return NameHas(name, "smokelauncher") || NameHas(name, "smoke_launcher");
}
} // namespace Poseidon::Countermeasures
