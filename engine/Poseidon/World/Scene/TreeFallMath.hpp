// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// TREE-FALL: the maths of one tree breaking and falling. Header-only and free of engine types so that it
// can be unit-tested (tests/unit/engine/Poseidon/World/Scene/test_tree_fall_math.cpp).
//
// The method is VBS1 Remastered's treefx (the fork's TreeFx.cpp, GPL-3.0-or-later, see CREDITS.md), reduced to
// what a forest-block tree needs:
//   - a PLAN made once from the hit: where the trunk breaks (a snap leaves a stump standing; a thin tree, or a
//     tree blown over from afar, is pushed over whole), which way the top falls (away from the impulse) and
//     which way it rolls;
//   - a BODY: the top is a pole hinged at the break. It falls under gravity (3g/2L sin(tilt)), its crown meets
//     the ground (which may slope), bounces, rolls about its own axis and comes to rest; its butt slides off the
//     stump as it goes over;
//   - a POSE per body state: tilt, roll, hinge height and the butt's slide, which the renderer turns into a matrix.
// Fixed steps (Step) make the same body on every machine from the same plan, whatever the frame rate.

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Poseidon
{
namespace TreeFallMath
{
constexpr float Pi = 3.14159265358979f;
constexpr float Gravity = 9.81f;
/// The step the body is integrated with: the same on every machine.
constexpr float FixedStep = 1.0f / 100.0f;

/// What hit the tree, in the forest block's model space (the same numbers on every machine: they come from the
/// damage message, never from a vehicle's speed on the machine that happens to simulate it).
struct HitInfo
{
    float hitHeight = 0.0f;   ///< m above the trunk's base (a blast's height, a bullet's, a vehicle's contact)
    float treeHeight = 8.0f;  ///< m, base to top
    float trunkRadius = 0.2f; ///< m
    bool direct = true;       ///< a bullet / shell / vehicle contact on the trunk (else a blast)
    float distance = 0.0f;    ///< horizontal m from a blast's centre to the trunk (blasts only)
    float range = 0.0f;       ///< the blast's reach, m (blasts only)
    float awayX = 0.0f;       ///< trunk minus the hit point, model x
    float awayZ = 0.0f;       ///< trunk minus the hit point, model z
    uint32_t seed = 0;        ///< per tree, stable (a hash of its index)
};

/// How a tree goes down. All of it fits in a few bytes (see Quantise), which is what the save and the late joiner keep.
struct Plan
{
    bool snap = false;        ///< true: the trunk breaks, a stump stays. false: pushed / blown over whole
    float breakHeight = 0.0f; ///< m above the base, 0 when not snap
    float yaw = 0.0f;         ///< radians: direction the top falls (model xz: atan2(x, z))
    float spin = 0.0f;        ///< -1..1: the roll's direction and strength
    float push = 0.1f;        ///< rad/s: the first shove
};

inline float Clamp(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

/// Hash of a tree index, the same everywhere.
inline uint32_t SeedOf(uint32_t index)
{
    uint32_t h = index * 2654435761u + 0x9E3779B9u;
    h ^= h >> 15;
    h *= 2246822519u;
    h ^= h >> 13;
    return h;
}

inline float Unit(uint32_t seed, int salt)
{
    uint32_t h = seed ^ (static_cast<uint32_t>(salt) * 0x85EBCA6Bu);
    h ^= h >> 16;
    h *= 0x7FEB352Du;
    h ^= h >> 15;
    return static_cast<float>(h & 0xFFFFu) * (1.0f / 65535.0f);
}

/// Direction (radians, atan2(x, z) as the rest of the engine's yaw bytes) the top falls: away from the impulse,
/// a little off the line by the tree's own lean so a felled stand does not lie as one comb.
inline float FallYaw(float awayX, float awayZ, uint32_t seed)
{
    const float lean = (Unit(seed, 1) - 0.5f) * 0.35f; // +-10 degrees
    if (awayX * awayX + awayZ * awayZ < 1e-4f)
        return Unit(seed, 2) * 2.0f * Pi; // on the axis: any direction, but the same on every machine
    return std::atan2(awayX, awayZ) + lean;
}

/// The plan for a tree that has just taken its killing hit.
///  - thin trunks and bushes (radius < 0.14, height < 3.5): pushed over whole;
///  - a blast: close (under half its reach) it snaps the trunk at the blast's height, kept low; from afar it
///    blows the tree over whole;
///  - a direct hit (shell, vehicle): the trunk snaps where it was hit, between 0.4 m and 70 % of its height.
inline Plan MakePlan(const HitInfo& h)
{
    Plan p;
    p.yaw = FallYaw(h.awayX, h.awayZ, h.seed);
    p.spin = (Unit(h.seed, 3) - 0.5f) * 2.0f;
    if (std::fabs(p.spin) < 0.35f)
        p.spin = p.spin < 0.0f ? -0.35f : 0.35f;
    p.push = 0.08f + 0.22f * Unit(h.seed, 4);
    const float H = std::max(h.treeHeight, 1.0f);
    const bool thin = h.trunkRadius < 0.14f || H < 3.5f;
    bool snap = !thin;
    float at = h.hitHeight;
    if (!h.direct)
    {
        const float reach = std::max(h.range, 0.5f);
        snap = snap && h.distance < 0.5f * reach;
        at = std::min(at, 0.45f * H); // a blast lifts its break low
        p.push += 0.25f * Clamp(1.0f - h.distance / reach, 0.0f, 1.0f);
    }
    if (snap)
    {
        const float lo = std::min(0.4f, 0.5f * H);
        p.snap = true;
        p.breakHeight = Clamp(at, lo, std::max(lo, 0.7f * H));
    }
    return p;
}

/// A plan is kept as bytes: the break as a share of the tree's height, the yaw in 256 steps, the spin in 256.
struct PlanBytes
{
    uint8_t breakByte = 0; ///< 0 = whole tree; else share of the height, 1..255
    uint8_t yawByte = 0;
    uint8_t spinByte = 128;
    uint8_t pushByte = 0;
};

inline PlanBytes Quantise(const Plan& p, float treeHeight)
{
    PlanBytes b;
    const float H = std::max(treeHeight, 1.0f);
    if (p.snap)
        b.breakByte = static_cast<uint8_t>(Clamp(std::floor(255.0f * p.breakHeight / H + 0.5f), 1.0f, 255.0f));
    float y = std::fmod(p.yaw, 2.0f * Pi);
    if (y < 0.0f)
        y += 2.0f * Pi;
    b.yawByte = static_cast<uint8_t>(static_cast<int>(y * (256.0f / (2.0f * Pi)) + 0.5f) & 255);
    b.spinByte = static_cast<uint8_t>(Clamp(std::floor((p.spin * 0.5f + 0.5f) * 255.0f + 0.5f), 0.0f, 255.0f));
    b.pushByte = static_cast<uint8_t>(Clamp(std::floor(p.push * 255.0f / 0.8f + 0.5f), 0.0f, 255.0f));
    return b;
}

inline Plan FromBytes(const PlanBytes& b, float treeHeight)
{
    Plan p;
    const float H = std::max(treeHeight, 1.0f);
    p.snap = b.breakByte > 0;
    p.breakHeight = p.snap ? H * (static_cast<float>(b.breakByte) / 255.0f) : 0.0f;
    p.yaw = b.yawByte * (2.0f * Pi / 256.0f);
    p.spin = (static_cast<float>(b.spinByte) / 255.0f - 0.5f) * 2.0f;
    p.push = static_cast<float>(b.pushByte) * (0.8f / 255.0f);
    if (p.push < 0.05f)
        p.push = 0.05f;
    return p;
}

/// Tilt (rad from upright) at which the lying top rests: 90 degrees on flat ground, less when the ground rises
/// along the fall, more when it drops, and a little under it (the crown holds the trunk off the ground).
/// `slope` = rise per metre of the ground along the fall direction.
inline float RestTilt(float slope)
{
    constexpr float crownLift = 0.07f;
    return Clamp(0.5f * Pi - std::atan(slope) - crownLift, 1.05f, 1.80f);
}

/// The ground's slope under the fall from three heights: at the base, at 15 % of the top's length and at its
/// end (the caller samples the terrain).
inline float SlopeOf(float yBase, float yNear, float yEnd, float length)
{
    if (length < 0.5f)
        return 0.0f;
    (void)yBase;
    return Clamp((yEnd - yNear) / (0.85f * length), -1.2f, 1.2f);
}

struct Params
{
    float length = 8.0f;     ///< m, the top's length (tree height - break height, or the whole tree)
    float breakHeight = 0.0f;
    float trunkRadius = 0.2f;
    float restTilt = 0.5f * Pi - 0.07f;
    float spin = 0.0f;
    float push = 0.1f;
    float slope = 0.0f;
};

inline Params ParamsFor(const Plan& plan, float treeHeight, float trunkRadius, float slope)
{
    Params q;
    const float H = std::max(treeHeight, 1.0f);
    q.breakHeight = plan.snap ? std::min(plan.breakHeight, H - 0.5f) : 0.0f;
    q.length = std::max(H - q.breakHeight, 0.5f);
    q.trunkRadius = Clamp(trunkRadius, 0.05f, 1.2f);
    q.restTilt = RestTilt(slope);
    q.spin = plan.spin;
    q.push = plan.push;
    q.slope = slope;
    return q;
}

struct Body
{
    float tilt = 0.02f; ///< rad from upright, about the hinge
    float omega = 0.0f; ///< rad/s
    float roll = 0.0f;  ///< rad about the top's own axis
    float rollOmega = 0.0f;
    int impacts = 0;
    float time = 0.0f;
    float firstImpactSpeed = 0.0f; ///< m/s at the crown, the first time it met the ground
    bool landed = false;  ///< the crown is on the ground for good (only the roll is left)
    bool settled = false;
};

struct StepEvents
{
    bool impact = false;
    float impactSpeed = 0.0f; ///< m/s at the crown
    bool settledNow = false;
};

inline Body Start(const Params& q)
{
    Body b;
    b.omega = q.push;
    return b;
}

inline StepEvents Step(Body& b, const Params& q, float dt)
{
    StepEvents ev;
    if (b.settled)
        return ev;
    b.time += dt;
    // roll: the top turns about its axis while it moves, and goes on a little after it lands
    b.roll += b.rollOmega * dt;
    b.rollOmega -= b.rollOmega * 1.4f * dt;
    b.roll = Clamp(b.roll, -1.1f, 1.1f);
    if (b.landed)
    {
        // lying on the ground: only the roll is left, and it dies away
        b.tilt = q.restTilt;
        b.omega = 0.0f;
        if (std::fabs(b.rollOmega) < 0.04f)
        {
            b.rollOmega = 0.0f;
            b.settled = true;
            ev.settledNow = true;
        }
    }
    else
    {
        // a pole hinged at its butt: alpha = 3 g / (2 L) sin(tilt)
        const float k = 1.5f * Gravity / q.length;
        b.omega += k * std::sin(b.tilt) * dt;
        b.tilt += b.omega * dt;
        if (b.tilt >= q.restTilt && b.omega > 0.0f)
        {
            const float speed = b.omega * q.length;
            ev.impact = true;
            ev.impactSpeed = speed;
            if (b.impacts == 0)
                b.firstImpactSpeed = speed;
            b.impacts++;
            b.tilt = q.restTilt;
            b.omega = -0.28f * b.omega;
            // the crown's landing throws the top round its axis, the harder the landing, the more
            const float uphillDamp = 1.0f / (1.0f + 2.0f * std::max(q.slope, 0.0f));
            b.rollOmega += q.spin * (0.7f + 0.25f * std::min(speed, 8.0f)) * uphillDamp;
            if (std::fabs(b.omega) < 0.3f || b.impacts >= 5)
            {
                b.omega = 0.0f;
                b.landed = true;
            }
        }
    }
    if (b.time > 30.0f && !b.settled)
    {
        b.tilt = q.restTilt;
        b.omega = 0.0f;
        b.rollOmega = 0.0f;
        b.landed = true;
        b.settled = true;
        ev.settledNow = true;
    }
    return ev;
}

/// Run a body to rest at once (a saved game, a late joiner): the same steps, nobody watches them.
inline Body SettleNow(const Params& q)
{
    Body b = Start(q);
    for (int i = 0; i < 4000 && !b.settled; ++i)
        Step(b, q, FixedStep);
    if (!b.settled)
    {
        b.tilt = q.restTilt;
        b.omega = 0.0f;
        b.settled = true;
    }
    return b;
}

/// The renderer's view of a body.
struct Pose
{
    float tilt = 0.0f;       ///< rad about the horizontal axis at right angles to the fall direction
    float roll = 0.0f;       ///< rad about the top's own axis
    float hingeHeight = 0.0f; ///< m: where the top's butt is above the tree's base (the break height while it stands on the stump)
    float slideBack = 0.0f;  ///< m: how far the butt has kicked off the stump, against the fall direction
};

inline Pose Evaluate(const Body& b, const Params& q)
{
    Pose p;
    p.tilt = b.tilt;
    p.roll = b.roll;
    // the butt leaves the stump over the last half of the fall and ends lying on the ground
    const float u = Clamp((b.tilt / std::max(q.restTilt, 0.1f) - 0.5f) / 0.5f, 0.0f, 1.0f);
    const float g = u * u * (3.0f - 2.0f * u);
    // a whole tree lies with its axis a trunk radius up, a broken one's butt comes down off the stump to the same
    p.hingeHeight = q.breakHeight * (1.0f - g) + q.trunkRadius * g;
    p.slideBack = q.breakHeight > 0.0f ? std::min(0.25f + 0.8f * q.trunkRadius, 0.9f) * g : 0.0f;
    return p;
}

/// Splinters / leaves on a landing: how many puffs and how hard, from the speed at the crown.
inline int LandingPuffs(float impactSpeed)
{
    return static_cast<int>(Clamp(impactSpeed * 0.8f, 0.0f, 8.0f));
}

} // namespace TreeFallMath
} // namespace Poseidon
