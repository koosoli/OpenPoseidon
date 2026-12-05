#pragma once

// Getting an AI-driven ground vehicle (car, truck, motorcycle, tank) free of a wall (fix/ai-car-wall-stuck, 2026-11-07).
//
// Car::AIPilot and Motorcycle::AIPilot back off when something blocks the front -- but with no reverse already
// running (_reverseTimeLeft is 0) that back-off lasts ONE pilot tick: the timer goes negative at once, a fresh
// plan is asked for (which EntityAI::CreateFreshPlan ignores while the path is younger than 5 s) and the pilot
// is held forward for a second, into the same wall. Forever: the jeeps nosed into Morton's houses in Conquest.
//
// GroundUnstick is the back-off that pilot meant. A vehicle that has pushed for a second against what blocks its
// front (2 s of body contact alone), wanting on and barely moving, reverses for real (2.5 s), its nose swinging
// away from the obstacle, drives on to that side for 2 s, and replans at once. Each further back-off before the
// vehicle gets 15 m away from where the first began is a second longer and swings the other way. After
// MaxCycles it gives up there: IsAbleToMove() turns false while it stays, and the group's existing logic for a
// vehicle that cannot move unassigns the crew, who get out and go on foot. A vehicle that is moving, not pushing
// forward, braking for someone (AvoidCollision), waiting for a man or a crewed vehicle, or afloat is never touched.
// TankWithAI::AIPilot had no back-off at all (a tank nosed into a wall pushed for ever); it uses the same.
// Leaders and formation followers alike, in every mode: it lives in the vehicles' own pilots.
//
// OP_AI_UNSTICK=0 (or POSEIDON_CAR_UNSTICK=0) turns it off (the old pilots, for an A/B);
// POSEIDON_CAR_PILOT_LOG=1 logs each AI car's and tank's pilot once a second.

namespace Poseidon
{
class EntityAI;
class Object;

struct GroundUnstick
{
    static constexpr int MaxCycles = 6;

    float blockedTime = 0.0f; // s the front has been blocked (or the body in contact) while wanting on, slow
    float reverseLeft = 0.0f; // s left of a committed reverse away from what blocks the front
    float turnLeft = 0.0f;    // s left of driving on to the side the nose swung to, after that reverse
    float steer = 0.0f;       // which way the nose swings while backing off: +1 right / -1 left (heading sense)
    int cycles = 0;           // back-offs since the vehicle last got 15 m from where the first one began
    float startX = 0.0f, startZ = 0.0f; // where the first of those back-offs began
    bool abandoned = false;   // gave up there

    static bool Enabled();
    static bool PilotLog();

    struct Inputs
    {
        float speedWanted = 0;     // the pilot's (Leader/FormationPilot), before AvoidCollision
        float forwardSpeed = 0;    // ModelSpeed().Z()
        bool blockedAhead = false; // the pilot's sweep 1.5 x CollisionSize ahead hit something (blocker)
        bool objectContact = false;
        bool yielding = false;     // AvoidCollision is holding it back for someone (convoy spacing, a man ahead)
        bool swimming = false;     // in water without land contact (an amphibian afloat): not this logic's business
        bool rotating = false;     // turning on the spot (a tank pivoting): that is progress, not being stuck
    };

    // Before the pilot's own reverse logic. May start a back-off. A blocker that gives way (a man, a crewed
    // vehicle that is not a wreck) never counts: the pilot waits for it, as before.
    void Update(EntityAI& veh, float deltaT, const Inputs& in, Object* blocker, float& forwardTimeLeft,
                float& reverseTimeLeft);
    // A back-off or the turn after it is running: steers it (speedWanted, headChange as the pilot's, headChange
    // being the nose's wanted turn -- a wheeled pilot mirrors its steering for reverse, a tracked one need not).
    // False when nothing runs: the pilot's own logic goes on as before.
    bool Drive(EntityAI& veh, float deltaT, float& speedWanted, float& headChange, bool& reverse);
    // Gave up here and nobody drives it by hand: the vehicle is not able to move.
    bool Wedged(const EntityAI& veh, bool manual) const;
};

// EntityAI::CreateFreshPlan without its "only when the path is 5 s old": the vehicle is somewhere else now.
void ForceFreshPlan(EntityAI& veh);
} // namespace Poseidon
