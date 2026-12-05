// SPDX-License-Identifier: GPL-3.0-or-later
// Production, the commander view's side of it (ConquestReferee.hpp): included by ConquestReferee.cpp inside
// namespace Poseidon::Conquest, after the anonymous namespace (ConquestRefereeBuild.inc holds the rules). Also the
// commander's detach and merge (ConquestRefereeSquads.inc holds those rules).

std::vector<StructureType> StructureTypes()
{
    std::vector<StructureType> out;
    for (const StructureDef& d : StructureDefs)
        out.push_back({d.name, d.cost, d.seconds, d.unlocks, d.defence});
    return out;
}

float SquadBuildSeconds(int type)
{
    const Referee& r = R();
    if (type < 0 || type >= static_cast<int>(r.config.squads.size()))
        return 0.0f;
    Build b;
    b.type = type;
    return BuildSeconds(r, b);
}

std::string SquadMissing(int base, int type)
{
    const Referee& r = R();
    if (base < 0 || base >= static_cast<int>(r.war.defs.size()))
        return std::string();
    return MissingFor(r, base, type);
}

std::string QueueAt(int base, int type, bool structure)
{
    Referee& r = R();
    if (!IsMirror())
        return QueueBuild(r, r.playerSide, base, type, structure, true);
    // A client: checked here as far as it can be, then asked of the server.
    if (std::string why = QueueRefusal(r, r.playerSide, base, type, structure); !why.empty())
        return why;
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(static_cast<float>(base)));
    a.Add(GameValue(static_cast<float>(type)));
    a.Add(GameValue(structure));
    Request("buy", args);
    return std::string();
}

bool CancelAt(int base, int type, bool structure)
{
    Referee& r = R();
    if (!IsMirror())
        return CancelBuild(r, r.playerSide, base, type, structure);
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(static_cast<float>(base)));
    a.Add(GameValue(static_cast<float>(type)));
    a.Add(GameValue(structure));
    Request("cancel", args);
    return true;
}

std::string PlacementCheck(int base, float x, float y)
{
    const Referee& r = R();
    if (base < 0 || base >= static_cast<int>(r.war.defs.size()))
        return "no such base";
    return PlacementRefusal(r, base, x, y);
}

std::string PlaceAt(int base, int kind, float x, float y)
{
    Referee& r = R();
    if (base < 0 || base >= static_cast<int>(r.war.defs.size()))
        return "no such base";
    if (!IsMirror())
        return PlaceBuilt(r, r.playerSide, base, kind, x, y);
    if (std::string why = PlacementRefusal(r, base, x, y); !why.empty())
        return why;
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(static_cast<float>(base)));
    a.Add(GameValue(static_cast<float>(kind)));
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    Request("place", args);
    return std::string();
}

bool LocalBuild(int base)
{
    const Referee& r = R();
    return LocalBuildAllowed(r, r.playerSide, base);
}

void AllowLocalBuild(int base, bool on)
{
    Referee& r = R();
    if (!IsMirror())
    {
        SetLocalBuild(r, base, on);
        WarLog(std::string("commander: soldiers ") + (on ? "may" : "may not") + " build at " + r.war.defs[base].name);
        return;
    }
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(static_cast<float>(base)));
    a.Add(GameValue(on));
    Request("lbuild", args);
}

int SoldierBase()
{
    const Referee& r = R();
    const Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!r.active || !me || me->IsDammageDestroyed() || r.playerSide == NoSide)
        return -1;
    for (size_t o = 0; o < r.war.defs.size(); o++)
    {
        const ObjectiveDef& d = r.war.defs[o];
        if (r.war.states[o].owner == r.playerSide &&
            std::hypot(me->Position().X() - d.x, me->Position().Z() - d.y) <= CommandTentReach)
            return static_cast<int>(o);
    }
    return -1;
}

std::string SoldierBuild(int base, int kind, bool place)
{
    Referee& r = R();
    Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!IsMirror())
        return place ? SoldierPlace(r, me, r.playerSide, base, kind) : SoldierQueue(r, me, r.playerSide, base, kind);
    if (std::string why = SoldierRefusal(r, me, r.playerSide, base); !why.empty())
        return why;
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(static_cast<float>(base)));
    a.Add(GameValue(static_cast<float>(kind)));
    Request(place ? "splace" : "sbuild", args);
    return std::string();
}

// ---- squads split and joined (the rules: ConquestRefereeSquads.inc) ----

int DetachSoldier(Person* soldier, std::string* reason)
{
    Referee& r = R();
    if (!r.active || r.playerSide == NoSide)
        return 0;
    if (IsMirror())
    {
        GameValue args = NetArray();
        GameArrayType& a = args;
        a.Add(GameValueExt(static_cast<Object*>(soldier)));
        Request("detach", args);
        return -1;
    }
    int made = 0;
    const std::string why = DetachFor(r, r.playerSide, soldier, &made);
    if (reason)
        *reason = why;
    return why.empty() ? made : 0;
}

std::string MergeSquads(const std::vector<int>& ids)
{
    Referee& r = R();
    if (!r.active || r.playerSide == NoSide)
        return "no war";
    if (!IsMirror())
        return MergeFor(r, r.playerSide, ids);
    GameValue args = NetArray();
    GameArrayType& a = args;
    GameValue list = NetArray();
    GameArrayType& l = list;
    for (int id : ids)
        l.Add(GameValue(static_cast<float>(id)));
    a.Add(list);
    Request("merge", args);
    return std::string();
}

std::string GiveDuties(const std::vector<int>& ids, int duty, float x, float y, int of)
{
    Referee& r = R();
    if (!r.active || r.playerSide == NoSide || ids.empty())
        return "no squads";
    if (!IsMirror())
        return GiveDuty(r, r.playerSide, ids, duty, x, y, of);
    GameValue args = NetArray();
    GameArrayType& a = args;
    GameValue list = NetArray();
    GameArrayType& l = list;
    for (int id : ids)
        l.Add(GameValue(static_cast<float>(id)));
    a.Add(list);
    a.Add(GameValue(static_cast<float>(duty)));
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    a.Add(GameValue(static_cast<float>(of)));
    Request("duty", args);
    return std::string();
}

void CivilianKilled(EntityAI* killer)
{
    Referee& r = R();
    if (!IsMirror())
        CivilianKilledBy(r, killer);
}

std::string StartOperations(const std::vector<int>& ids, float x, float y)
{
    Referee& r = R();
    if (!r.active || r.playerSide == NoSide || ids.empty())
        return "no squads";
    if (!IsMirror())
        return OperationAt(r, r.playerSide, ids, x, y);
    GameValue args = NetArray();
    GameArrayType& a = args;
    GameValue list = NetArray();
    GameArrayType& l = list;
    for (int id : ids)
        l.Add(GameValue(static_cast<float>(id)));
    a.Add(list);
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    Request("operation", args);
    return std::string();
}

// ---- the warship (the rules: ConquestRefereeNaval.inc) ----

NavalInfo Naval()
{
    const Referee& r = R();
    NavalInfo n;
    n.cost = NavalCost;
    n.range = NavalRange;
    n.rebuildCost = NavalRebuildCost;
    n.cooldown = NavalCooldown;
    // A multiplayer client has the server's ship and clocks (ConquestRefereeNet.inc), not its options.
    if (!r.active || r.playerSide == NoSide || (!IsMirror() && !r.options.navy))
        return n;
    const NavyState& s = r.navy[r.playerSide];
    const EntityAI* ship = s.ship;
    n.present = !s.none && (r.navyPlaced || IsMirror());
    n.alive = ship && !ship->IsDammageDestroyed();
    n.moving = s.moving;
    if (ship)
    {
        n.x = ship->Position().X();
        n.y = ship->Position().Z();
        n.halfLength = s.halfLength;
    }
    const float now = Now();
    // the support delay at the war's start counts too, as for the mortars and the plane (owner, 2026-11-02: "text says
    // firing it as soon as they are ready but it is not doing it" -- the button said ready while support was minutes
    // off, and the order waited them out without a word)
    n.cooldownLeft = IsMirror() ? s.netCooldown : std::max({0.0f, s.lastShot + NavalCooldown - now, SupportWait(r, now)});
    if (n.cooldownLeft > NavalCooldown)
        n.cooldown = r.config.supportDelay;
    n.attack = s.attack;
    n.attackX = s.attackX;
    n.attackY = s.attackY;
    n.attackIn = n.cooldownLeft;
    n.rebuildLeft = n.alive ? 0.0f : IsMirror() ? s.netRebuild : NavalClock(r, r.playerSide, true, now);
    n.choosing = n.present && !n.alive && n.rebuildLeft <= 0.0f;
    for (const std::string& k : WarshipKinds(r, r.playerSide))
    {
        n.kinds.push_back(WarshipName(k));
        n.classes.push_back(k);
    }
    if (s.kind >= 0 && s.kind < static_cast<int>(n.kinds.size()))
        n.name = n.kinds[s.kind];
    n.ship = s.ship.GetLink();
    return n;
}

namespace
{
bool AskNaval(const char* kind, float x, float y)
{
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    Request(kind, args);
    return true;
}
} // namespace

bool OrderNaval(float x, float y, std::string* reason)
{
    Referee& r = R();
    return IsMirror() ? AskNaval("naval", x, y) : NavalFor(r, r.playerSide, x, y, reason);
}

bool AttackNavy(float x, float y, std::string* reason)
{
    Referee& r = R();
    return IsMirror() ? AskNaval("attack", x, y) : NavyAttackFor(r, r.playerSide, x, y, reason);
}

bool SailNavy(float x, float y, std::string* reason)
{
    Referee& r = R();
    return IsMirror() ? AskNaval("sail", x, y) : SailFor(r, r.playerSide, x, y, reason);
}

bool RebuildNavy(std::string* reason, int kind)
{
    Referee& r = R();
    return IsMirror() ? AskNaval("navy", static_cast<float>(kind), 0.0f) : RebuildNavyFor(r, r.playerSide, reason, kind);
}

CivilianTollInfo CivilianToll()
{
    const Referee& r = R();
    CivilianTollInfo t;
    t.penalty = CivilianPenalty;
    if (!r.active || r.playerSide == NoSide || r.playerSide >= MaxSides)
        return t;
    t.secondsAgo = Now() - r.civilianPenaltyAt[r.playerSide];
    t.killed = r.civiliansKilled[r.playerSide];
    return t;
}

// ---- the paradrop (the rules: ConquestRefereeParadrop.inc) ----

ParadropInfo Paradrop()
{
    const Referee& r = R();
    ParadropInfo p;
    p.cost = ParadropCost;
    p.cooldown = ParadropCooldown;
    if (!r.active || r.playerSide == NoSide)
        return p;
    p.cooldownLeft = IsMirror() ? r.netDropWait[r.playerSide] : ParadropWait(r, r.playerSide, Now());
    p.inbound = IsMirror() ? r.netDropInbound[r.playerSide] : ParadropInbound(r, r.playerSide);
    p.charges = IsMirror() ? r.netDropCharges[r.playerSide] : r.dropCharges[r.playerSide];
    p.maxCharges = ParadropMaxCharges;
    return p;
}

bool OrderParadrop(float x, float y, std::string* reason)
{
    Referee& r = R();
    if (!IsMirror())
        return ParadropFor(r, r.playerSide, x, y, reason);
    GameValue args = NetArray();
    GameArrayType& a = args;
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    Request("paradrop", args);
    return true;
}

// ---- attacks from a side, and the squads' answers (ConquestRefereeApproach.inc, ConquestRefereeReports.inc) ----

std::string OrderApproach(const std::vector<int>& ids, float x, float y, float bearing, bool flank, bool wait)
{
    Referee& r = R();
    if (!r.active || r.playerSide == NoSide)
        return "no war";
    if (IsMirror())
        return "attacks from a side are not given over the network yet";
    return ApproachFor(r, r.playerSide, ids, x, y, bearing, flank, wait);
}

void SquadCannot(int id, const std::string& why)
{
    Referee& r = R();
    for (GroupRecord& rec : r.groups)
        if (rec.id == id && rec.side == r.playerSide)
            SquadReport(r, rec, ReportUnable, "Sir, we cannot do that: " + why + ". Please advise.", true);
}

void CommanderCaptive(bool captive)
{
    const Referee& r = R();
    Person* body = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!r.active || !body || !body->Brain() || (r.commanderBody && body != r.commanderBody.GetLink()))
        return; // inside another soldier: not the commander's body
    body->Brain()->SetCaptive(captive);
}

std::vector<RadioLine> RecentRadio(float seconds)
{
    const Referee& r = R();
    std::vector<RadioLine> out;
    const float now = Now();
    for (const Referee::Heard& h : r.heard)
        if (now - h.at <= seconds && now >= h.at)
            out.push_back({h.who, h.text, now - h.at, h.urgent});
    return out;
}

std::vector<LostSquadInfo> LostSquads()
{
    const Referee& r = R();
    std::vector<LostSquadInfo> out;
    if (!r.active)
        return out;
    for (const Referee::Lost& l : r.lost)
        if (l.side == r.playerSide)
            out.push_back({l.id, l.type, l.where, Now() - l.at});
    return out;
}

std::vector<SupplyFlow> SupplyLedger()
{
    const Referee& r = R();
    std::vector<SupplyFlow> out;
    if (!r.active || r.playerSide == NoSide || IsMirror())
        return out;
    float sums[CostKinds] = {};
    const float now = Now();
    for (const Referee::LedgerEntry& e : r.ledger[r.playerSide])
        if (now - e.at <= LedgerWindow && e.cause >= 0 && e.cause < CostKinds)
            sums[e.cause] += e.amount;
    for (int c = 0; c < CostKinds; c++)
        if (std::abs(sums[c]) >= 1.0f)
            out.push_back({CostName(static_cast<Cost>(c)), sums[c]});
    std::sort(out.begin(), out.end(), [](const SupplyFlow& a, const SupplyFlow& b) { return a.amount < b.amount; });
    return out;
}

bool TakeWarship(std::string* reason)
{
    Referee& r = R();
    const auto refuse = [&](const char* why)
    {
        if (reason)
            *reason = why;
        return false;
    };
    if (!r.active || r.playerSide == NoSide || !GWorld || IsMirror())
        return refuse("no war here");
    NavyState& n = r.navy[r.playerSide];
    EntityAI* ship = n.ship;
    Transport* helm = dyn_cast<Transport>(ship);
    if (!helm || ship->IsDammageDestroyed())
        return refuse("there is no warship");
    Person* body = r.commanderBody ? r.commanderBody.GetLink() : GWorld->GetRealPlayer();
    if (!AliveSoldier(body))
        return refuse("you have no body to take the helm");
    if (helm->Driver() && helm->Driver() != body)
        return refuse("someone else is at her helm");
    n.moving = false;
    n.route.clear();
    n.attack = false;
    if (body->Brain() && body->Brain()->GetVehicleIn() != helm)
        RunWith("_o moveInDriver _p", GameValueExt(body), GameValueExt(ship), RString());
    if (helm->Driver() != body)
        return refuse("her helm could not be taken");
    TakeBody(body);
    WarLog(Name(r.playerSide) + " commander takes the warship's helm");
    return true;
}

std::string OrderPickup(int groupId, int dest)
{
    Referee& r = R();
    if (!r.active || IsMirror())
        return "not here";
    for (GroupRecord& rec : r.groups)
        if (rec.id == groupId && rec.side == r.playerSide)
            return PickupFor(r, rec, dest, Now());
    return "no such squad";
}

void SetQuietConfirmations(bool quiet)
{
    s_quietConfirmations = quiet;
}

int HelicopterNear(int groupId)
{
    const Referee& r = R();
    Vector3 at;
    bool found = false;
    for (const GroupRecord& rec : r.groups)
        if (AIGroup* g = rec.group; rec.id == groupId && g && g->Leader())
        {
            at = g->Leader()->Position();
            found = true;
        }
    int best = 0;
    float bestD = PickupReach;
    for (const GroupRecord& rec : r.groups)
        if (Transport* heli = rec.side == r.playerSide ? HelicopterOf(rec.group) : nullptr; found && heli && !rec.ferry)
            if (const float d = std::hypot(heli->Position().X() - at.X(), heli->Position().Z() - at.Z()); d < bestD)
            {
                bestD = d;
                best = rec.id;
            }
    return best;
}

SupplyHoldings Holdings()
{
    const Referee& r = R();
    SupplyHoldings h;
    if (!r.active || r.playerSide == NoSide)
        return h;
    h.hq = r.war.pool[r.playerSide];
    for (size_t o = 0; o < r.war.defs.size() && o < r.war.states.size(); o++)
        if (r.war.states[o].owner == r.playerSide && r.war.defs[o].kind != ObjectiveKind::HQ && r.war.states[o].stock > 0.5f)
        {
            h.bases += r.war.states[o].stock;
            h.stocked++;
        }
    for (const GroupRecord& rec : r.groups)
        if (rec.side == r.playerSide)
            h.trucks += std::max(0.0f, rec.supplyLoad);
    return h;
}

int SupplyMode()
{
    const Referee& r = R();
    return r.playerSide >= 0 && r.playerSide < MaxSides ? r.supplyMode[r.playerSide] : 0;
}

void SetSupplyMode(int mode)
{
    Referee& r = R();
    if (r.playerSide < 0 || r.playerSide >= MaxSides)
        return;
    r.supplyMode[r.playerSide] = std::clamp(mode, 0, 2);
    static const char* words[] = {"the trucks decide where supplies go", "supplies stay at the HQ; trucks go only where sent",
                                  "supplies go only to the towns the commander chose"};
    WarLog(Name(r.playerSide) + " supply policy: " + words[r.supplyMode[r.playerSide]]);
}

bool WantsSupplies(int o)
{
    const Referee& r = R();
    return o >= 0 && o < static_cast<int>(r.supplyWant.size()) && r.supplyWant[o];
}

void SetWantsSupplies(int o, bool want)
{
    Referee& r = R();
    if (o < 0 || o >= static_cast<int>(r.war.defs.size()))
        return;
    if (r.supplyWant.size() < r.war.defs.size())
        r.supplyWant.resize(r.war.defs.size(), 0);
    r.supplyWant[o] = want ? 1 : 0;
    WarLog(Name(r.playerSide) + " supplies " + (want ? "wanted at " : "no longer sent to ") + r.war.defs[o].name);
}

bool SquadStyle(int groupId, const std::string& stance, const std::string& formation, const std::string& speed,
                const std::string& behaviour, const std::string& combat)
{
    Referee& r = R();
    for (GroupRecord& rec : r.groups)
        if (AIGroup* grp = rec.group; rec.id == groupId && rec.side == r.playerSide && grp)
        {
            std::string code;
            if (!stance.empty())
                code += "{_x setUnitPos \"" + stance + "\"} forEach units _o; ";
            if (!formation.empty())
                code += "_o setFormation \"" + formation + "\"; ";
            if (!speed.empty())
                code += "_o setSpeedMode \"" + speed + "\"; ";
            if (!behaviour.empty())
                code += "_o setBehaviour \"" + behaviour + "\"; ";
            if (!combat.empty())
                code += "_o setCombatMode \"" + combat + "\"; ";
            if (code.empty())
                return true;
            RunWith((code + "true").c_str(), GameValueExt(grp), GameValue(), RString());
            rec.lockedUntil = std::max(rec.lockedUntil, Now() + HumanLockSeconds);
            WarLog("commander: " + Callsign(rec.id) + " style" + (stance.empty() ? "" : " stance " + stance) +
                   (formation.empty() ? "" : " formation " + formation) + (speed.empty() ? "" : " speed " + speed) +
                   (behaviour.empty() ? "" : " behaviour " + behaviour) + (combat.empty() ? "" : " combat " + combat));
            return true;
        }
    return false;
}

// Transport for the player's own squad (tester, 2026-10-31: "as squad leader I should be able to ask HQ for
// support: ordered to capture an island, I should be able to ask for a boat"). A boat: an empty one of the side's
// in the water nearest him. A helicopter: the taxi, to `objective` (else to the town HQ ordered him to).
std::string TransportFor(Referee& r, bool boat, int objective)
{
    Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr;
    AIUnit* brain = me ? me->Brain() : nullptr;
    AIGroup* mine = brain ? brain->GetGroup() : nullptr;
    GroupRecord* rec = nullptr;
    for (GroupRecord& g : r.groups)
        if (g.group == mine && mine)
            rec = &g;
    if (!me || !rec)
        return "HQ: we have no record of your squad.";
    const Vector3 at = me->Position();
    if (boat)
    {
        Vector3 water;
        if (!WaterNear(at.X(), at.Z(), 800.0f, water))
            return "HQ: negative, there is no water near you for a boat.";
        RString cls;
        for (const SquadDef& def : r.config.squads)
            if (def.role == "boat" && cls.GetLength() == 0)
                cls = BoatClass(def, rec->side);
        if (cls.GetLength() == 0)
            return "HQ: negative, we have no boats in this war.";
        EntityAI* made = CreateVehicleAt(cls, water.X(), water.Z());
        Transport* t = dyn_cast<Transport>(made);
        if (!t)
            return "HQ: negative, no boat could be sent.";
        mine->AddVehicle(t);
        const float d = std::hypot(water.X() - at.X(), water.Z() - at.Z());
        WarLog(Name(rec->side) + " HQ: a boat for the player's squad " + Callsign(rec->id) + " at " + std::to_string(static_cast<int>(water.X())) +
               " " + std::to_string(static_cast<int>(water.Z())));
        return "HQ: a boat is waiting for you in the water, " + std::to_string(static_cast<int>(d)) + " metres away.";
    }
    if (objective >= 0)
    {
        rec->task = TaskKind::Attack;
        rec->objective = objective;
    }
    std::vector<GroupRecord> born;
    AskTaxi(r, *rec, Now(), born, true);
    if (born.empty())
        return "HQ: negative, no helicopter can fly to you now (none free, no helipad, or nowhere to go).";
    for (GroupRecord& g : born)
        r.groups.push_back(std::move(g));
    return "HQ: a helicopter is on its way to you.";
}

std::string RequestHqSupport(const std::string& objective, const std::string& kind)
{
    Referee& r = R();
    if (!r.active || !r.started || r.playerSide == NoSide)
        return "HQ: there is no war to support.";
    int found = -1;
    for (size_t o = 0; o < r.war.defs.size(); o++)
        if (_stricmp(r.war.defs[o].name.c_str(), objective.c_str()) == 0)
            found = static_cast<int>(o);
    if (kind == "boat" || kind == "helicopter")
        return TransportFor(r, kind == "boat", found);
    if (found < 0)
        return "HQ: no objective called " + objective + ".";
    const ObjectiveDef& d = r.war.defs[found];
    std::string why;
    const bool paradrop = kind == "paradrop";
    const bool done = paradrop ? ParadropFor(r, r.playerSide, d.x, d.y, &why) : NavyAttackFor(r, r.playerSide, d.x, d.y, &why);
    WarLog(Name(r.playerSide) + " HQ: the player asked for " + (paradrop ? "a paradrop" : "the naval guns") + " on " + d.name +
           (done ? "" : " -- refused: " + why));
    if (!done)
        return "HQ: negative, " + why + ".";
    return paradrop ? "HQ: paradrop inbound to " + d.name + ", green light in about a minute."
                    : "HQ: the warship takes " + d.name + " under fire" + ".";
}
