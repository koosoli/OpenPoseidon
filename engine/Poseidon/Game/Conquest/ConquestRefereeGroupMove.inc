// SPDX-License-Identifier: GPL-3.0-or-later
// How a squad is sent somewhere (Walks, MoveGroup, Order, OrderPoint), included by ConquestReferee.cpp inside its
// anonymous namespace (moved out to keep ConquestReferee.cpp under its size limit).

// Every squad move goes through here. A squad whose helicopter has set down for good walks: AIGroup::Move
// sends a squad more than 200 m from its destination back into its vehicles, and the parked helicopter is no
// longer theirs (the soak logged the AI's get-in checks failing for its six men). So it goes in hops of 180 m;
// TrackGroups gives the next as soon as one is done. (A squad that left its stuck trucks needs no hops: it gave
// them up, see TrackGroups.)
bool Walks(const GroupRecord& rec)
{
    return rec.parkedHeli;
}

// Open water between two points (sampled every 50 m): a squad on foot cannot cross it.
bool CrossesWater(float ax, float ay, float bx, float by)
{
    const float len = std::hypot(bx - ax, by - ay);
    for (float t = 0.0f; GLandscape && t <= len; t += 50.0f)
    {
        const float k = len > 0.0f ? t / len : 0.0f;
        if (GLandscape->SurfaceY(ax + (bx - ax) * k, ay + (by - ay) * k) < -1.0f)
            return true;
    }
    return false;
}

void MoveGroup(GroupRecord& rec, const Vector3& destination)
{
    AIGroup* grp = rec.group;
    Vector3 go = destination;
    rec.detouring = false;
    if (Walks(rec) && grp->Leader())
    {
        const Vector3 p = grp->Leader()->Position();
        const float dx = destination.X() - p.X(), dz = destination.Z() - p.Z();
        const float d = std::hypot(dx, dz);
        // Over water, or far: the squad boards its parked helicopter and flies (owner, 2026-10-31: "the helicopter
        // transports the soldiers to capture a small island, then hovers over it idling while they try to swim back
        // to the main land for their next objective; it must take them to the next assignment").
        Transport* heli = nullptr;
        for (int v = 0; v < grp->NVehicles(); v++)
            if (Transport* t = grp->GetVehicle(v); t && dynamic_cast<Helicopter*>(t) && !t->IsDammageDestroyed() && t->Driver())
                heli = t;
        if (heli && (d > 1500.0f || CrossesWater(p.X(), p.Z(), destination.X(), destination.Z())))
        {
            rec.parkedHeli = false;
            rec.landing = false;
            for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
                if (AIUnit* unit = grp->UnitWithID(id); unit && unit->IsFreeSoldier())
                    unit->OrderGetIn(true);
            grp->GetInVehicles();
            heli->LandStarted(Transport::LMGetIn);
            WarLog("group " + std::to_string(rec.id) + " boards its helicopter for " + std::to_string(static_cast<int>(d)) + " m" +
                   (d > 1500.0f ? "" : " over the water"));
            grp->Move(grp->MainSubgroup(), destination, Command::Undefined);
            return;
        }
        if (d > 180.0f)
            go = Ground(p.X() + dx / d * 180.0f, p.Z() + dz / d * 180.0f);
    }
    grp->Move(grp->MainSubgroup(), go, Command::Undefined);
}

void Order(GroupRecord& rec, const ObjectiveDef& d, float now)
{
    AIGroup* grp = rec.group;
    if (!grp || !grp->MainSubgroup())
        return;
    rec.destination = TaskPoint(d, rec.id);
    MoveGroup(rec, rec.destination);
    rec.orderedAt = now;
    rec.holding = false;
    rec.landing = false;
    rec.engageName.clear();
}

void OrderPoint(GroupRecord& rec, const Vector3& destination, float now)
{
    AIGroup* grp = rec.group;
    if (!grp || !grp->MainSubgroup())
        return;
    if (std::hypot(destination.X() - rec.destination.X(), destination.Z() - rec.destination.Z()) > 30.0f)
    {
        rec.bestDistance = 1.0e9f; // somewhere new: progress is measured afresh
        rec.bestAt = now;
        rec.tries = 0;
    }
    rec.destination = destination;
    MoveGroup(rec, rec.destination);
    rec.orderedAt = now;
    rec.holding = false;
    rec.landing = false;
}
