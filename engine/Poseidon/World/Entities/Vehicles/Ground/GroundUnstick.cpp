#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/GroundUnstick.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <cmath>
#include <cstdlib>

namespace Poseidon
{

bool GroundUnstick::Enabled()
{
    // OP_AI_UNSTICK=0 (or the older POSEIDON_CAR_UNSTICK=0): the old pilots, for an A/B
    static const bool on = [] {
        for (const char* name : {"OP_AI_UNSTICK", "POSEIDON_CAR_UNSTICK"})
        {
            const char* e = std::getenv(name);
            if (e && *e == '0')
            {
                return false;
            }
        }
        return true;
    }();
    return on;
}

bool GroundUnstick::PilotLog()
{
    static const bool on = [] {
        const char* e = std::getenv("POSEIDON_CAR_PILOT_LOG");
        return e && *e == '1';
    }();
    return on;
}

void ForceFreshPlan(EntityAI& veh)
{
    AIUnit* unit = veh.PilotUnit();
    if (!unit || !unit->GetSubgroup() || unit->GetSubgroup()->GetMode() == AISubgroup::DirectGo)
    {
        return;
    }
    if (unit->IsSubgroupLeader())
    {
        unit->SendAnswer(AI::StepTimeOut);
    }
    else
    {
        unit->ForceReplan();
    }
}

// Something the pilot waits for rather than drives round: a man, or a crewed vehicle that is not wrecked (the
// convoy ahead; AvoidCollision keeps the spacing). Parked empty vehicles, wrecks, houses, walls, fences and trees
// are obstacles.
static bool GivesWay(Object* blocker)
{
    if (!blocker)
    {
        return false;
    }
    if (dynamic_cast<Person*>(blocker))
    {
        return true;
    }
    Transport* t = dynamic_cast<Transport*>(blocker);
    return t && !dynamic_cast<Building*>(blocker) && !t->IsDammageDestroyed() && t->Driver();
}

void GroundUnstick::Update(EntityAI& veh, float deltaT, const Inputs& in, Object* blocker, float& forwardTimeLeft,
                           float& reverseTimeLeft)
{
    const Vector3 pos = veh.Position();
    if ((cycles > 0 || abandoned) && Square(pos.X() - startX) + Square(pos.Z() - startZ) > Square(15.0f))
    {
        // it got away: what happened there is over
        cycles = 0;
        abandoned = false;
    }
    if (reverseLeft > 0 || turnLeft > 0 || abandoned)
    {
        blockedTime = 0;
        return;
    }
    const bool blockedAhead = in.blockedAhead && !GivesWay(blocker);
    // Pushing: the pilot wants on (> 0.5 m/s), the vehicle is not braking for someone (AvoidCollision's hold), not
    // swimming, and it barely moves -- against what blocks its front (1 s), in contact with something (2 s), or
    // with nothing in the way at all, up a slope or on a stump it cannot climb (3 s under 0.3 m/s).
    float needed = 1e10f;
    if (in.speedWanted > 0.5f && !in.yielding && !in.swimming && !in.rotating)
    {
        if (blockedAhead && fabs(in.forwardSpeed) < 1.0f)
        {
            needed = 1.0f;
        }
        else if (in.objectContact && !GivesWay(blocker) && fabs(in.forwardSpeed) < 1.0f)
        {
            needed = 2.0f;
        }
        else if (fabs(in.forwardSpeed) < 0.3f)
        {
            needed = 3.0f;
        }
    }
    if (needed > 1e9f)
    {
        blockedTime = 0;
        return;
    }
    blockedTime += deltaT;
    if (blockedTime < needed)
    {
        return;
    }
    blockedTime = 0;
    if (cycles == 0)
    {
        startX = pos.X();
        startZ = pos.Z();
    }
    cycles++;
    if (cycles > MaxCycles)
    {
        abandoned = true;
        LOG_INFO(AI, "Car unstick: {} gave up at [{:.0f}, {:.0f}] after {} back-offs -- the crew gets out t={:.1f}",
                 (const char*)veh.GetDebugName(), pos.X(), pos.Z(), MaxCycles, Glob.time.toFloat());
        return;
    }
    if (cycles == 1 || steer == 0)
    {
        // swing the nose away from the obstacle (model X is to the right; heading grows to the right)
        const float side = blocker ? veh.DirectionWorldToModel(blocker->Position() - pos).X() : 0.0f;
        steer = side > 0 ? -1.0f : +1.0f;
    }
    else
    {
        steer = -steer;
    }
    reverseLeft = floatMin(2.5f + 1.0f * static_cast<float>(cycles - 1), 5.5f);
    forwardTimeLeft = 0;
    reverseTimeLeft = 0;
    const char* why = needed == 1.0f ? "front blocked" : needed == 2.0f ? "in contact" : "not moving";
    LOG_INFO(AI, "Car unstick: {} {} ({}) at [{:.0f}, {:.0f}], back-off {} for {:.1f} s, nose to the {} t={:.1f}",
             (const char*)veh.GetDebugName(), why, blocker ? (const char*)blocker->GetDebugName() : "-", pos.X(),
             pos.Z(), cycles, reverseLeft, steer > 0 ? "right" : "left", Glob.time.toFloat());
}

bool GroundUnstick::Drive(EntityAI& veh, float deltaT, float& speedWanted, float& headChange, bool& reverse)
{
    if (reverseLeft > 0)
    {
        CollisionBuffer retVal;
        GLandscape->ObjectCollision(retVal, &veh, nullptr, veh.Position(),
                                    veh.Position() - veh.CollisionSize() * 2 * veh.Direction(), 1.5, ObjIntersectGeom);
        if (retVal.Size() > 0 || speedWanted <= 0)
        {
            // boxed in behind as well (or told to stop): turn away going forward instead
            reverseLeft = 0;
            turnLeft = speedWanted > 0 ? 2.0f : 0.0f;
            return turnLeft > 0 ? Drive(veh, deltaT, speedWanted, headChange, reverse) : false;
        }
        reverseLeft -= deltaT;
        reverse = true;
        speedWanted = -floatMax(3.0f, floatMin(speedWanted, 5.0f));
        // the nose's wanted turn: the pilot mirrors its turn command for reverse
        headChange = steer * (H_PI / 3);
        if (reverseLeft <= 0)
        {
            reverseLeft = 0;
            turnLeft = 2.0f;
            ForceFreshPlan(veh);
        }
        return true;
    }
    if (turnLeft > 0)
    {
        // on to the side the nose swung to, not straight back into the wall
        turnLeft -= deltaT;
        if (headChange * steer < H_PI / 6)
        {
            headChange = steer * (H_PI / 6);
        }
        saturateMin(speedWanted, 4.0f);
        return true;
    }
    return false;
}

bool GroundUnstick::Wedged(const EntityAI& veh, bool manual) const
{
    const Vector3 pos = veh.Position();
    return abandoned && !manual && Square(pos.X() - startX) + Square(pos.Z() - startZ) < Square(15.0f);
}

} // namespace Poseidon
