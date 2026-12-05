// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's gun boats, included by ConquestReferee.cpp inside its anonymous namespace (owner, 2026-10-27: "make
// sure every team has one at start, fully crewed, and that those can also be built from the command view").
//
// A squad of role "boat" (CfgConquest >> Squads >> GunBoat) is a small armed boat and its crew. It is put in the
// water off the base that builds it -- a base with no water within 1.5 km cannot -- with its men already aboard
// (driver, gunner, the rest as crew), and they never get out. The planner's land tasks are not for it: on its own
// it patrols the coast off the side's coastal towns, closing on one under attack; the commander can send it
// anywhere there is water, and an order to a town takes it to the water nearest that town.

constexpr float BoatDepth = 4.0f;      // metres of water a boat needs under it (2.5 m: it scraped the bottom)
constexpr float BoatBaseReach = 1500.0f; // a base builds boats when it has such water this near
constexpr float BoatTownReach = 900.0f;  // an order to a town: water this near it, or none

bool IsBoatDef(const SquadDef& d)
{
    return d.role == "boat";
}

bool IsBoat(const Referee& r, const GroupRecord& rec)
{
    return rec.type >= 0 && rec.type < static_cast<int>(r.config.squads.size()) && IsBoatDef(r.config.squads[rec.type]);
}

bool DeepEnough(float x, float y)
{
    const float size = static_cast<float>(LandRange) * LandGrid;
    return GLandscape && x > 50.0f && y > 50.0f && x < size - 50.0f && y < size - 50.0f &&
           GLandscape->SurfaceY(x, y) < -BoatDepth; // the ground under the sea's datum (DeepWater's measure)
}

// The water nearest (x, y) within `reach`, in rings outwards.
bool WaterNear(float x, float y, float reach, Vector3& out)
{
    if (DeepEnough(x, y))
    {
        out = Vector3(x, 0.0f, y);
        return true;
    }
    for (float ring = 40.0f; ring <= reach; ring += 40.0f)
    {
        const int steps = std::max(12, static_cast<int>(ring / 25.0f));
        for (int k = 0; k < steps; k++)
        {
            const float a = static_cast<float>(k) * 6.2831853f / static_cast<float>(steps);
            const float px = x + std::cos(a) * ring, py = y + std::sin(a) * ring;
            if (DeepEnough(px, py))
            {
                out = Vector3(px, 0.0f, py);
                return true;
            }
        }
    }
    return false;
}

// Where base `base` puts a new boat in the water; false: it has no water near enough.
bool BoatSpot(const Referee& r, int base, Vector3& out)
{
    if (base < 0 || base >= static_cast<int>(r.war.defs.size()))
        return false;
    const ObjectiveDef& d = r.war.defs[base];
    return WaterNear(d.x, d.y, BoatBaseReach, out);
}

// The boat a side's gun boat squad gets: the first of the squad's better[] classes the game has with a gunner seat
// (the Tidewater boat once it carries a gun), else the side's own boat.
RString BoatClass(const SquadDef& def, int side)
{
    if (const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles"))
        for (const RString& cls : def.better)
            if (const ParamEntry* c = vehicles->FindEntry(cls); c && c->IsClass())
                if (Number(*c, "hasGunner", 0.0f) != 0.0f)
                    return cls;
    return def.vehicles[side].empty() ? RString() : def.vehicles[side][0];
}

// The crew straight into its boat: one drives, one mans the gun, the rest aboard.
void ManBoat(AIGroup* group, Transport* boat)
{
    if (!group || !boat)
        return;
    RunWith("{if (isNull driver _p) then {_x moveInDriver _p} else {if (isNull gunner _p) then {_x moveInGunner _p} else "
            "{if (isNull commander _p) then {_x moveInCommander _p}}}; if (vehicle _x == _x) then {_x moveInCargo _p}} "
            "forEach units _o",
            GameValueExt(group), GameValueExt(boat), RString());
}

// The commander's order for a boat: to (x, y) when that is water, else the water nearest it; "" when ordered,
// else why not.
// A way for a boat from where it is to (x, y), round the land (WaterRoute): false when there is none.
bool BoatRoute(GroupRecord& rec, float x, float y)
{
    AIGroup* grp = rec.group;
    if (!grp || !grp->Leader())
        return false;
    const Vector3 at = grp->Leader()->Position();
    return WaterRoute(at.X(), at.Z(), x, y, 40.0f, [](float px, float py, float) { return DeepEnough(px, py); }, rec.boatRoute);
}

std::string BoatOrder(Referee& r, GroupRecord& rec, float x, float y, float now)
{
    Vector3 to;
    if (!WaterNear(x, y, BoatTownReach, to))
        return "no water near there for a boat";
    if (!BoatRoute(rec, to.X(), to.Z()))
    {
        if (AIGroup* grp = rec.group; grp && grp->Leader())
            WarLog(Name(rec.side) + " " + Callsign(rec.id) + " boat: no water route from " +
                   std::to_string(static_cast<int>(grp->Leader()->Position().X())) + " " +
                   std::to_string(static_cast<int>(grp->Leader()->Position().Z())) + " to " +
                   std::to_string(static_cast<int>(to.X())) + " " + std::to_string(static_cast<int>(to.Z())));
        return "no way there over the water";
    }
    rec.lockedUntil = now + HumanLockSeconds;
    rec.duty = rec.operation = 0;
    rec.stalled = false;
    rec.bestDistance = 1.0e9f;
    rec.bestAt = now;
    rec.task = TaskKind::Move;
    rec.objective = -1;
    OrderPoint(rec, rec.boatRoute.front(), now); // the first leg; StepBoats gives it the next
    rec.selected = false;
    VoiceConfirm(rec, false, rec.boatRoute.size() > 1 ? "under way, round the land" : "under way");
    return "";
}

// Every second, for every boat: on along its route, and off the bottom when it has run into the shallows (owner,
// 2026-10-28: "make sure the smaller gunship is not stranding, it needs to remain on water").
void SteerBoats(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!IsBoat(r, rec) || !grp || !grp->Leader())
            continue;
        Transport* boat = grp->Leader()->GetVehicleIn();
        if (!boat || boat->IsDammageDestroyed())
            continue;
        const Vector3 at = boat->Position();
        if (GLandscape && GLandscape->SurfaceY(at.X(), at.Z()) > -1.5f)
        {
            // Aground (or nearly): put back in the nearest water deep enough, and on its way again from there.
            Vector3 water;
            if (WaterNear(at.X(), at.Z(), 400.0f, water))
            {
                Matrix4 to = boat->Transform();
                to.SetPosition(Vector3(water.X(), at.Y(), water.Z()));
                boat->MoveNetAware(to);
                boat->SetSpeed(VZero);
                WarLog(Name(rec.side) + " gun boat " + Callsign(rec.id) + " off the shallows at " +
                       std::to_string(static_cast<int>(at.X())) + " " + std::to_string(static_cast<int>(at.Z())));
                if (!rec.boatRoute.empty() && BoatRoute(rec, rec.boatRoute.back().X(), rec.boatRoute.back().Z()))
                    grp->Move(grp->MainSubgroup(), rec.boatRoute.front(), Command::Undefined);
            }
            continue;
        }
        if (rec.boatRoute.empty() || std::hypot(rec.boatRoute.front().X() - at.X(), rec.boatRoute.front().Z() - at.Z()) > 60.0f)
            continue;
        rec.boatRoute.erase(rec.boatRoute.begin());
        if (rec.boatRoute.empty())
            continue;
        if (now < rec.lockedUntil)
            OrderPoint(rec, rec.boatRoute.front(), now); // the commander's order, its next leg
        else
            grp->Move(grp->MainSubgroup(), rec.boatRoute.front(), Command::Undefined);
    }
}

// Every 60 s, a boat with no order of the commander's patrols: off the side's coastal town nearest an enemy that
// attacks one (contested or recently hit), else off a coastal town of its own, a different one each time.
void StepBoats(Referee& r, float now)
{
    SteerBoats(r, now);
    if (now < r.boatsAt)
        return;
    r.boatsAt = now + 60.0f;
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!IsBoat(r, rec) || !grp || !grp->Leader() || PlayerLeads(grp) || now < rec.lockedUntil)
            continue;
        const Vector3 at = grp->Leader()->Position();
        int best = -1;
        float bestScore = -1.0e9f;
        for (size_t o = 0; o < r.war.defs.size(); o++)
        {
            const ObjectiveDef& d = r.war.defs[o];
            const ObjectiveState& st = r.war.states[o];
            const float dist = std::hypot(d.x - at.X(), d.y - at.Z());
            if (dist > 5000.0f || static_cast<int>(o) == rec.boatTown)
                continue;
            Vector3 water;
            if (!WaterNear(d.x, d.y, BoatTownReach, water))
                continue;
            const bool trouble = st.contested || now - st.lastHitAt < 120.0f;
            const bool ours = st.owner == rec.side;
            const bool enemy = st.owner != NoSide && !ours;
            float score = -dist * 0.001f + (std::rand() % 100) * 0.01f;
            score += trouble && (ours || enemy) ? 6.0f : ours ? 2.0f : enemy ? 1.0f : 0.0f;
            if (score > bestScore)
            {
                bestScore = score;
                best = static_cast<int>(o);
            }
        }
        if (best < 0)
            continue;
        Vector3 to;
        rec.boatTown = best; // a different town next time (a town it cannot reach too)
        if (!WaterNear(r.war.defs[best].x, r.war.defs[best].y, BoatTownReach, to) || !BoatRoute(rec, to.X(), to.Z()))
            continue;
        grp->Move(grp->MainSubgroup(), rec.boatRoute.front(), Command::Undefined);
    }
}
