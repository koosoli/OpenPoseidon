// SPDX-License-Identifier: GPL-3.0-or-later
// The battleship's helicopter as a squad of its own, included by ConquestReferee.cpp inside its anonymous namespace
// after ConquestRefereeNaval.inc (owner, 2026-10-28: "make it that the commander can command the battle ship and
// separately its helicopter").
//
// The helicopter on the quarterdeck gets a crew of two pilots, sitting in it, and is a squad the commander selects
// and orders like any other: it flies where it is sent and holds there. "To base" brings it home to the ship, wherever
// she has sailed: near her it is set down on the helipad again, and the deck carries it. The AI's planner leaves it
// alone (on an AI side it waits on deck).

constexpr float ShipHeliHeight = 80.0f;   // metres it flies at
constexpr float ShipHeliLandReach = 150.0f; // home this near the ship: it is set down on the pad

// Its crew, in it, on the deck: a squad of the side's (PlaceDeckHelicopter's last step).
void CrewDeckHelicopter(Referee& r, int side, EntityAI* heli)
{
    Transport* transport = dyn_cast<Transport>(heli);
    AICenter* center = Center(side);
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!transport || !center || !gs || center->NGroups() >= MaxGroups)
        return;
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    group->AddFirstWaypoint(heli->Position());
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    int made = 0;
    for (int k = 0; k < 2; k++)
    {
        GameValue args = gs->CreateGameValue(GameArray);
        GameArrayType& a = args;
        a.Add(GameValue(RString(r.config.airPilot[side].c_str())));
        a.Add(Position(heli->Position().X() + 3.0f + static_cast<float>(k), heli->Position().Z(), 0.0f));
        if (EntityAI* pilot = dyn_cast<EntityAI>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args))))
        {
            UnitRecord u;
            u.unit = pilot;
            u.side = side;
            r.units.push_back(u);
            made++;
        }
    }
    if (made == 0)
    {
        group->RemoveFromCenter();
        return;
    }
    group->AddVehicle(transport);
    RunWith("{if (isNull driver _p) then {_x moveInDriver _p} else {_x moveInGunner _p; if (vehicle _x == _x) then {_x moveInCargo _p}}} "
            "forEach units _o; _o addVehicle _p; _p flyInHeight 80",
            GameValueExt(group.GetRef()), GameValueExt(heli), RString());
    GroupRecord rec;
    rec.id = r.nextGroupId++;
    rec.side = side;
    rec.type = -1;
    rec.group = group.GetRef();
    rec.bestAt = Now();
    rec.shipHeli = true;
    rec.stowed = true;
    r.groups.push_back(rec);
    r.live[side] += made;
    WarLog(Name(side) + " the warship's helicopter is group " + std::to_string(rec.id) + ", " + Callsign(rec.id) + " (" +
           std::to_string(made) + " pilots)");
}

// The commander's order: it lifts off and flies to (x, y), and holds there; `objective` an enemy's town, it attacks
// it, weapons free (owner, 2026-10-28: "if I select the helicopter on the big ship to attack something, it cannot do it").
std::string ShipHeliOrder(Referee& r, GroupRecord& rec, float x, float y, float now, int objective = -1)
{
    AIGroup* grp = rec.group;
    if (!grp || !grp->Leader())
        return "no crew";
    const EntityAI* ship = r.navy[rec.side].ship;
    if (EntityAI* heli = r.navy[rec.side].heli; ship && heli && ship->AsShip())
        const_cast<Ship*>(ship->AsShip())->Unpark(heli); // off the deck's lashings
    rec.stowed = rec.homing = false;
    rec.lockedUntil = now + HumanLockSeconds;
    rec.duty = rec.operation = 0;
    const bool attack = objective >= 0 && objective < static_cast<int>(r.war.states.size()) && r.war.states[objective].owner != rec.side;
    rec.task = attack ? TaskKind::Attack : TaskKind::Move;
    rec.objective = attack ? objective : -1;
    OrderPoint(rec, Ground(x, y), now);
    RunWith(attack ? "_o setCombatMode \"RED\"; _o setBehaviour \"COMBAT\"" : "_o setCombatMode \"YELLOW\"; _o setBehaviour \"AWARE\"",
            GameValueExt(grp), GameValue(), RString());
    VoiceConfirm(rec, false, attack ? "lifting off to attack" : "lifting off");
    return "";
}

// "To base": home to the ship.
void ShipHeliHome(Referee& r, GroupRecord& rec, float now)
{
    const EntityAI* ship = r.navy[rec.side].ship;
    AIGroup* grp = rec.group;
    if (!ship || ship->IsDammageDestroyed() || !grp || !grp->MainSubgroup())
        return;
    rec.homing = true;
    rec.stowed = false;
    rec.lockedUntil = now + HumanLockSeconds;
    rec.task = TaskKind::Move;
    rec.objective = -1;
    OrderPoint(rec, ship->Position(), now);
    VoiceConfirm(rec, false, "returning to the ship");
}

// Every second: a helicopter going home follows the ship, and near her is set down on the pad.
void StepShipHelis(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        if (!rec.shipHeli || !rec.homing)
            continue;
        AIGroup* grp = rec.group;
        EntityAI* ship = r.navy[rec.side].ship;
        EntityAI* heli = r.navy[rec.side].heli;
        if (!grp || !grp->Leader() || !ship || ship->IsDammageDestroyed() || !heli || heli->IsDammageDestroyed())
        {
            rec.homing = false;
            continue;
        }
        const float d = std::hypot(heli->Position().X() - ship->Position().X(), heli->Position().Z() - ship->Position().Z());
        if (d > ShipHeliLandReach)
        {
            if (std::hypot(rec.destination.X() - ship->Position().X(), rec.destination.Z() - ship->Position().Z()) > 100.0f)
                OrderPoint(rec, ship->Position(), now); // she has sailed on: after her
            continue;
        }
        if (PutOnHelipad(ship, heli))
        {
            rec.homing = false;
            rec.stowed = true;
            rec.task = TaskKind::None;
            Radio(r, rec.side, Callsign(rec.id) + " is back on the warship's deck.");
            WarLog(Name(rec.side) + " " + Callsign(rec.id) + " back on the warship's deck");
        }
    }
}
