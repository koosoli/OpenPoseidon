// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Armour maths: rounds against armour, with no engine types so it can be unit-tested alone.
//
// Credit: ported from VBS1 Remastered's armour lane (v2.3.5 penetration / ricochet / no-pen, v2.6.1
// modules and spall; GPL-3.0-or-later like this tree).  The decisions, thresholds and cone
// tables are the fork's; the code is ported and adapted to this tree.

#include <algorithm>
#include <cmath>

namespace Poseidon
{
namespace ArmorMaths
{
constexpr float kDeg = 57.29578f;

enum Kind
{
    KApfsds = 0,
    KAp,
    KHeat,
    KTandem,
    KHe,
    KBullet,
    KCount
};
enum Outcome
{
    ONone = 0,   // not decided here: the stock damage
    ORicochet,   // glanced off, flies on
    ONoPen,      // stopped by the armour
    OFuseFail,   // a shaped charge's fuze did not fire at the graze
    OPen,        // through
    OModule,     // (network only: a module / crew / fire event behind the armour)
    OCount
};

inline bool Kinetic(int kind)
{
    return kind == KApfsds || kind == KAp || kind == KBullet;
}
inline bool Shaped(int kind)
{
    return kind == KHeat || kind == KTandem;
}

inline float Clamp(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/// The plate's effective thickness along the round's path: thickness over cos of the angle between the
/// path and the plate's normal (the cosine is floored: a plate nearly edge-on counts 16x, not infinity).
inline float EffectiveThickness(float thickness, float angleDeg)
{
    return thickness / std::max(std::cos(angleDeg / kDeg), 0.06f);
}

/// The round's penetration at `range` from a table of {range, mm} pairs: linear between the points,
/// the line goes on past the last one down to a quarter of the muzzle figure.  `flat` when no table.
inline float PenAt(const float* pairs, int pairCount, float flat, float range)
{
    if (pairCount <= 0 || !pairs)
        return flat;
    if (pairCount == 1 || range <= pairs[0])
        return pairs[1];
    for (int i = 0; i + 1 < pairCount; i++)
    {
        const float r0 = pairs[2 * i], p0 = pairs[2 * i + 1];
        const float r1 = pairs[2 * i + 2], p1 = pairs[2 * i + 3];
        if (range <= r1 || i + 2 == pairCount)
        {
            const float f = r1 > r0 ? (range - r0) / (r1 - r0) : 1.0f;
            return std::max(p0 + (p1 - p0) * f, pairs[1] * 0.25f);
        }
    }
    return pairs[2 * pairCount - 1];
}

/// Whether a round glances off.  A glance near its threshold is a coin toss (2 deg either side);
/// `rnd` is a uniform [0,1) draw.
inline bool GlanceRoll(float angleDeg, float thresholdDeg, float rnd)
{
    if (thresholdDeg <= 0)
        return false;
    if (angleDeg >= thresholdDeg + 2.0f)
        return true;
    if (angleDeg < thresholdDeg - 2.0f)
        return false;
    return rnd < (angleDeg - (thresholdDeg - 2.0f)) / 4.0f;
}

struct RoundData
{
    int kind = KApfsds;
    float ricochet = 0; // deg: a kinetic round glances off at or past this angle of incidence
    float fuseFail = 0; // deg: a shaped charge's fuze fails at or past this angle
};

/// The glance defaults by kind (the data may give its own).
inline void DefaultGlance(int kind, float& ricochet, float& fuseFail)
{
    ricochet = fuseFail = 0;
    switch (kind)
    {
        case KApfsds: ricochet = 76; break;
        case KAp: ricochet = 62; break;
        case KBullet: ricochet = 55; break;
        case KHeat: fuseFail = 80; break;
        case KTandem: fuseFail = 85; break;
        default: break;
    }
}

/// The outcome of a hit: `glanceDeg` the visible surface's angle (the glance), `penMm` the round's
/// penetration at this range, `effMm` the plate's effective thickness.  Light vehicles are penetrated
/// by everything.
inline Outcome Decide(const RoundData& r, bool light, float glanceDeg, float penMm, float effMm, float rnd)
{
    if (light)
        return OPen;
    if (Kinetic(r.kind) && GlanceRoll(glanceDeg, r.ricochet, rnd))
        return ORicochet;
    if (Shaped(r.kind) && GlanceRoll(glanceDeg, r.fuseFail, rnd))
        return OFuseFail;
    return penMm >= effMm ? OPen : ONoPen;
}

/// The share of the stock damage a decided hit lets through: `direct` the struck vehicle's share of the
/// hit's damage, `component` its hit points'.  With `modules` a penetration is mostly worn by the vehicle
/// (the spall behind the plate does the killing).
struct Scale
{
    float direct = 1, component = 1;
};
inline Scale Scales(Outcome o, int kind, bool external, bool light, bool modules, float penMm, float effMm)
{
    Scale s;
    const bool shaped = Shaped(kind);
    switch (o)
    {
        case OPen:
        {
            const float m = penMm / std::max(effMm, 1.0f);
            s.direct = light ? 1.0f : Clamp(0.5f + (m - 1.0f), 0.5f, 1.0f);
            if (modules && !light && !external)
                s.direct *= 0.3f;
            s.component = 1.0f;
            break;
        }
        case ONoPen:
            if (kind == KHe)
            {
                s.direct = external ? 0.25f : 0.1f;
                s.component = external ? 1.0f : 0.2f;
            }
            else if (shaped)
            {
                s.direct = external ? 0.1f : 0.03f;
                s.component = external ? 0.5f : 0.03f;
            }
            else
            {
                s.direct = external ? 0.08f : 0.0f;
                s.component = external ? 0.6f : 0.05f;
            }
            break;
        default:
            s.direct = s.component = 0;
            break;
    }
    return s;
}

/// A ricochet's new velocity: the part along the plate kept, a little of the part into it turned back
/// out; the more it grazes the more speed it keeps.  Vectors are {x,y,z}; `n` the plate's unit normal
/// (outward), `d` the round's unit direction.  `jitter` three draws in [-0.5,0.5], `rndTurn` in [0,1).
inline void RicochetOut(const float d[3], const float n[3], float speed, float angleDeg, float thresholdDeg,
                        float rndTurn, const float jitter[3], float out[3])
{
    const float dn = d[0] * n[0] + d[1] * n[1] + d[2] * n[2];
    float v[3];
    const float turn = 0.15f + 0.20f * rndTurn;
    for (int k = 0; k < 3; k++)
        v[k] = (d[k] - n[k] * dn) - n[k] * (dn * turn);
    auto unit = [&](float* a) {
        const float l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
        if (l > 1e-5f)
            for (int k = 0; k < 3; k++)
                a[k] /= l;
        else
            for (int k = 0; k < 3; k++)
                a[k] = n[k];
    };
    unit(v);
    for (int k = 0; k < 3; k++)
        v[k] += jitter[k] * 0.06f;
    unit(v);
    if (v[0] * n[0] + v[1] * n[1] + v[2] * n[2] < 0.02f)
    {
        for (int k = 0; k < 3; k++)
            v[k] += n[k] * 0.05f;
        unit(v);
    }
    const float graze = Clamp((angleDeg - thresholdDeg) / std::max(90.0f - thresholdDeg, 1.0f), 0.0f, 1.0f);
    const float keep = speed * (0.45f + 0.3f * graze);
    for (int k = 0; k < 3; k++)
        out[k] = v[k] * keep;
}

/// A slab test: the ray's entry distance into the box, or -1.
inline float RayBox(const float o[3], const float d[3], const float lo[3], const float hi[3], float len)
{
    float t0 = 0, t1 = len;
    for (int k = 0; k < 3; k++)
    {
        if (std::fabs(d[k]) < 1e-6f)
        {
            if (o[k] < lo[k] || o[k] > hi[k])
                return -1;
            continue;
        }
        float a = (lo[k] - o[k]) / d[k], b = (hi[k] - o[k]) / d[k];
        if (a > b)
            std::swap(a, b);
        t0 = std::max(t0, a);
        t1 = std::min(t1, b);
        if (t0 > t1)
            return -1;
    }
    return t0;
}

/// The spall cone a penetration throws behind the plate, by kind.
struct SpallCone
{
    int rays;
    float halfAngleDeg, length, energy;
};
inline SpallCone ConeFor(int kind)
{
    switch (kind)
    {
        case KApfsds: return {28, 18.0f, 4.5f, 0.55f};
        case KAp: return {18, 22.0f, 3.0f, 0.45f};
        case KHeat: return {18, 10.0f, 3.0f, 0.5f};
        case KTandem: return {22, 12.0f, 3.5f, 0.55f};
        case KHe: return {14, 40.0f, 1.8f, 0.4f};
        default: return {4, 8.0f, 1.2f, 0.3f};
    }
}
/// The energy each ray carries: the penetration left over the plate gives the pieces their energy (a bare
/// penetration sprays little).
inline float SpallEnergy(const SpallCone& c, float spall, float penMm, float effMm)
{
    const float left = Clamp((penMm - effMm) / std::max(effMm, 50.0f), 0.0f, 1.0f);
    return c.energy * spall * (0.45f + 0.55f * left);
}

/// A module's health from the damage it took: 1 whole .. 0 destroyed; state 0 whole, 1 damaged (<0.5),
/// 2 destroyed.
inline float ModuleHealth(float damage, float hp)
{
    return Clamp(1.0f - damage / std::max(hp, 0.25f), 0.0f, 1.0f);
}
inline int ModuleState(float damage, float hp)
{
    const float h = 1.0f - damage / std::max(hp, 0.25f);
    return h <= 0 ? 2 : (h < 0.5f ? 1 : 0);
}

/// A second module behind the first in a ray takes 40 % of the energy.
constexpr float kSecondModuleShare = 0.4f;
} // namespace ArmorMaths
} // namespace Poseidon
