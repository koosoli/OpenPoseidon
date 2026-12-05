// SPDX-License-Identifier: GPL-3.0-or-later
// Taking control of a soldier and leaving him again, included by ConquestReferee.cpp inside its anonymous namespace
// (moved out to keep it under the file-size limit).

// The soldier the player leaves goes back under the AI, and his squad with him (owner, 2026-11-04: "every soldier i
// once took control in conquest mode will no longer be ai driven once i leave its control"). While the player led it,
// the squad was a player's squad: HQ gave it its objective as words only (HqOrders: task, objective, destination, no
// order the AI follows), and the planner, which leaves player squads alone, took that task for one in hand once he had
// gone -- the squad stood where it was left for the rest of the war. The task is cleared and the side replans; the
// unit's state is handed back the way the engine's own hand-back does it (World.cpp, the manual toggle).
void HandBack(Person* left)
{
    Referee& r = R();
    if (!left || left == r.commanderBody.GetLink() || !left->Brain() || left->Brain()->GetLifeState() != AIUnit::LSAlive)
        return;
    left->Brain()->SetState(AIUnit::Wait);
    // He is put back among his squad's men: led by the player he stood in a subgroup of his own, which kept the command
    // it last had and so was never merged back (AIGroup::Think joins only one without a command); every order to the
    // squad went to the others, and he stood still while they boarded a helicopter without him (2026-11-04 probe).
    AIGroup* grp = left->Brain()->GetGroup();
    AISubgroup* own = left->Brain()->GetSubgroup();
    if (grp && own && grp->MainSubgroup() && own != grp->MainSubgroup())
    {
        own->ClearAllCommands();
        own->JoinToSubgroup(grp->MainSubgroup());
    }
    for (GroupRecord& rec : r.groups)
        if (rec.group.GetLink() == left->Brain()->GetGroup())
        {
            if (rec.hqObjective >= 0)
            {
                rec.task = TaskKind::None;
                rec.objective = -1;
                rec.hqObjective = -1;
                rec.hqText.clear();
            }
            if (rec.side >= 0 && rec.side < MaxSides)
                r.replan[rec.side] = true;
            WarLog("commander: " + Describe(r, rec) + " is back under the AI");
        }
}

// Hand the player's control and camera to `person`, the way the engine's own player switch does.
void TakeBody(Person* person)
{
    AIUnit* brain = person ? person->Brain() : nullptr;
    if (!brain || !GWorld)
        return;
    Person* left = GWorld->GetRealPlayer();
    // His AI's last move order ends, and no key the command view had down stays held for him: a soldier taken over
    // mid-walk kept walking on his own (owner, 2026-10-28: "make sure he is under my control and the walking command
    // is not stuck").
    RunWith("doStop _o", GameValueExt(person), GameValue(), RString());
    InputSubsystem::Instance().ForgetKeys();
    GWorld->SwitchCameraTo(brain->GetVehicle(), CamInternal);
    GWorld->SetPlayerManual(true);
    GWorld->SwitchPlayerTo(person);
    GWorld->SetRealPlayer(person);
    if (GWorld->UI())
        GWorld->UI()->ResetVehicle(brain->GetVehicle());
    if (left != person)
        HandBack(left);
}

bool AliveSoldier(Person* person)
{
    return person && person->Brain() && person->Brain()->GetLifeState() == AIUnit::LSAlive;
}

// The player becomes `person`; their own body (the commander's) waits where it is.
bool EnterSoldier(Referee& r, Person* person)
{
    if (!AliveSoldier(person) || !GWorld)
        return false;
    if (!r.commanderBody || GWorld->GetRealPlayer() == r.commanderBody.GetLink())
        r.commanderBody = GWorld->GetRealPlayer();
    TakeBody(person);
    return true;
}

const GroupRecord* RecordOf(const Referee& r, const AIGroup* grp)
{
    for (const GroupRecord& rec : r.groups)
        if (rec.group.GetLink() == grp)
            return &rec;
    return nullptr;
}

// After the player's soldier died: a living soldier of the player's side to carry on in, first from
// the dead man's own squad, then the squad nearest to where he fell (its leader first).
Person* NextSoldier(const Referee& r, Person* dead)
{
    AIGroup* own = dead && dead->Brain() ? dead->Brain()->GetGroup() : nullptr;
    if (own)
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            if (AIUnit* unit = own->UnitWithID(id); Alive(unit) && unit->GetPerson() != dead)
                return unit->GetPerson();
    const Vector3 at = dead ? dead->Position() : VZero;
    Person* best = nullptr;
    float bestDist = 1.0e18f;
    for (const GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (rec.side != r.playerSide || !grp || grp == own)
            continue;
        for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
        {
            AIUnit* unit = grp->UnitWithID(id);
            if (!Alive(unit) || unit->GetPerson() == dead)
                continue;
            const float d = (unit->Position() - at).SquareSize() + (unit == grp->Leader() ? 0.0f : 1.0e4f);
            if (d < bestDist)
            {
                bestDist = d;
                best = unit->GetPerson();
            }
        }
    }
    return best;
}
