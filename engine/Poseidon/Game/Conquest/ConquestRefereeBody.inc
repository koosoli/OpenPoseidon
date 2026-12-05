// SPDX-License-Identifier: GPL-3.0-or-later
// The player's own body in a Conquest war: parked at the side's HQ, in an officer's uniform. Included by
// ConquestReferee.cpp inside its anonymous namespace (moved out of it to keep it under the file-size limit).

// The commander in an officer's uniform (owner, 2026-10-27: "give the player that is commander a commander
// uniform"): the mission's body is a rifleman, so an officer of the chosen side takes its place at the tent --
// a captive like it -- and the player is put in him. A class the game does not have leaves the rifleman.
void DressCommander(Referee& r, Person* body, Vector3Par at)
{
    static const char* officers[] = {"OfficerW", "OfficerE", "OfficerG"};
    if (r.options.side < 0 || r.options.side >= 3 || !body->Brain() || !body->Brain()->GetGroup())
        return;
    const char* cls = officers[r.options.side];
    if (body->GetType() && std::string(static_cast<const char*>(body->GetType()->GetName())) == cls)
        return; // already dressed
    GameState* gs = GWorld->GetGameState();
    if (!gs)
        return;
    GameValue args = gs->CreateGameValue(GameArray);
    GameArrayType& arr = args;
    arr.Add(GameValue(RString(cls)));
    arr.Add(Position(at.X(), at.Z(), 0.0f));
    // In a group of his own side: the mission's body is a WEST rifleman, and an officer put in its group was a WEST
    // man at the EAST HQ when the player chose EAST -- the base "took fire" from the start and lost six men, and its
    // production stood still (2026-10-28 test).
    AICenter* center = Center(r.options.side);
    if (!center)
        return;
    Ref<AIGroup> group = new AIGroup();
    center->AddGroup(group);
    group->AddFirstWaypoint(Ground(at.X(), at.Z()));
    Mission mis;
    mis._action = Mission::Arcade;
    center->SendMission(group, mis);
    GetNetworkManager().CreateObject(group);
    Person* officer = dyn_cast<Person>(GetObject(A1UnitCreate(gs, GameValueExt(group.GetRef()), args)));
    if (officer && officer->Brain())
        officer->Brain()->SetCaptive(true);
    else
        group->RemoveFromCenter();
    if (!officer || !officer->Brain())
    {
        WarLog(std::string("no ") + cls + " in this game: the commander keeps his rifleman's uniform");
        return;
    }
    RunWith("_o setCaptive true; _o setDir (getDir _p)", GameValueExt(officer), GameValueExt(body), RString());
    if (GWorld->CameraOn() == body)
        GWorld->SwitchCameraTo(officer, GWorld->GetCameraType()); // the commander view keeps its own camera
    GWorld->SwitchPlayerTo(officer);
    GWorld->SetRealPlayer(officer);
    if (GWorld->UI())
        GWorld->UI()->ResetVehicle(officer);
    // The mission's player slot marked the rifleman a player (SetRemotePlayer(0)), and deleteVehicle leaves any player
    // standing: he stayed by the tent, a WEST soldier under AI that nobody shot, and killed the Soviet HQ's men
    // (owner, 2026-11-02: "a us soldier on the soviet airbase next to the command tent ... he does kill the soviet troops").
    body->SetRemotePlayer(AI_PLAYER);
    DeleteVehicle(body);
    WarLog(std::string("the commander wears an officer's uniform (") + cls + ")");
}

// The player's own body (the captive spectator the mission starts with) waits at the side's HQ, beside its
// command tent (owner, 2026-10-27: "make sure the Me player is in the command tent, that is where we spawn");
// a captive counts in no capture (Alive). Without an HQ: on land, 600 m from every objective, as before.
void ParkBody(Referee& r)
{
    Person* body = GWorld->GetRealPlayer();
    if (!body || InMultiplayer() || !GLandscape || (body->Brain() && body->Brain()->GetVehicleIn()))
        return;
    const AIUnit* brain = body->Brain();
    if (!brain || !brain->GetCaptive())
        return; // the mission gave the player a real soldier: leave him
    // Before a side is chosen the body (the mission's WEST rifleman) waits away from every base: parked at the tent
    // of the side played last, a US soldier stood in the Soviet HQ through the setup screen (owner, 2026-10-31,
    // after a restart: "in the russian base there is a us soldier spawning").
    int hq = -1;
    for (size_t o = 0; o < r.war.defs.size() && r.started; o++)
        if (r.war.defs[o].kind == ObjectiveKind::HQ && r.war.defs[o].initialOwner == r.options.side)
            hq = static_cast<int>(o);
    if (hq >= 0)
    {
        Vector3 at(r.war.defs[hq].x - 4.0f, 0.0f, r.war.defs[hq].y - 5.0f); // by the tent's door, clear of its flag
        at[1] = Ground(at.X(), at.Z()).Y();
        AIUnit::FindNearestEmpty(at, true, body);
        RunWith("_o setPos _p", GameValueExt(body), Position(at.X(), at.Z(), 0.0f));
        WarLog("the player's body waits at " + r.war.defs[hq].name + "'s command tent");
        if (r.started)
            DressCommander(r, body, at);
        return;
    }
    const float size = static_cast<float>(LandRange) * LandGrid;
    float best = -1.0e9f, bx = 0.0f, by = 0.0f;
    for (float x = 100.0f; x < size; x += 150.0f)
        for (float y = 100.0f; y < size; y += 150.0f)
        {
            if (GLandscape->SurfaceY(x, y) < 3.0f)
                continue; // sea or shore
            float nearest = 1.0e9f;
            for (const ObjectiveDef& d : r.war.defs)
                nearest = std::min(nearest, std::hypot(d.x - x, d.y - y));
            if (nearest < 600.0f)
                continue;
            const float score = std::min(nearest, 900.0f) - (hq >= 0 ? 0.1f * std::hypot(r.war.defs[hq].x - x, r.war.defs[hq].y - y) : 0.0f);
            if (score > best)
            {
                best = score;
                bx = x;
                by = y;
            }
        }
    if (best <= -1.0e9f)
        return;
    RunWith("_o setPos _p", GameValueExt(body), Position(bx, by, 0.0f));
    WarLog("the player's body waits at " + std::to_string(static_cast<int>(bx)) + ", " + std::to_string(static_cast<int>(by)));
}
