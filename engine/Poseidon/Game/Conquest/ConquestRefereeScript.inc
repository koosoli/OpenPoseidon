// SPDX-License-Identifier: GPL-3.0-or-later
// The SQF commands of Conquest's referee (conquestStart, conquestOrder, ...: the setup screen's, the commander
// view's and the test harnesses' way in). Included by ConquestReferee.cpp at file scope, after namespace
// Poseidon::Conquest closes and before INIT_MODULE registers them.

// conquestStats: [started, ended, sides, squads, [soldiers alive per side], [objectives held per side]] -- the
// war in numbers for scripted tests (tests/integration/conquest).
static GameValue ConquestStatsNular(const GameState* state)
{
    const Poseidon::Conquest::Snapshot& snap = Poseidon::Conquest::GetSnapshot();
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& a = result;
    a.Add(GameValue(snap.active && Poseidon::Conquest::PlayerSide() != Poseidon::Conquest::NoSide && !Poseidon::Conquest::SetupPending()));
    a.Add(GameValue(snap.winner != Poseidon::Conquest::NoSide));
    a.Add(GameValue(static_cast<float>(snap.war.sideCount)));
    a.Add(GameValue(static_cast<float>(snap.groups.size())));
    GameValue live = state->CreateGameValue(GameArray);
    GameValue owned = state->CreateGameValue(GameArray);
    for (int s = 0; s < snap.war.sideCount; s++)
    {
        static_cast<GameArrayType&>(live).Add(GameValue(static_cast<float>(snap.live[s])));
        static_cast<GameArrayType&>(owned).Add(GameValue(static_cast<float>(Poseidon::Conquest::OwnedCount(snap.war, s))));
    }
    a.Add(live);
    a.Add(owned);
    return result;
}

static GameValue ConquestStateNular(const GameState*)
{
    return GameValue(RString(Poseidon::Conquest::StatusText().c_str()));
}

// conquestMapClick [_pos, _shift, _alt]: the commander's map click (onMapSingleClick); true when
// Conquest used the click, so the map does not also move the player's own group.
static GameValue ConquestMapClickUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 3 || a[0].GetType() != GameArray)
        return GameValue(false);
    const GameArrayType& pos = a[0];
    if (pos.Size() < 2)
        return GameValue(false);
    const bool shift = a[1].GetType() == GameBool && static_cast<bool>(a[1]);
    const bool alt = a[2].GetType() == GameBool && static_cast<bool>(a[2]);
    return GameValue(Poseidon::Conquest::MapClick(static_cast<float>(pos[0]), static_cast<float>(pos[1]), shift, alt));
}

// conquestBuy ["Morton", "Motorised"]: the player's side buys that squad type (config class name)
// at that objective (its name). Returns the new squad's id, or the reason it was refused.
static GameValue ConquestBuyUnary(const GameState*, GameValuePar oper1)
{
    using namespace Poseidon::Conquest;
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameString || a[1].GetType() != GameString)
        return GameValue(RString("usage: conquestBuy [objective, squad type]"));
    const std::string base = static_cast<const char*>(RString(a[0]));
    const std::string type = static_cast<const char*>(RString(a[1]));
    const Snapshot& snap = GetSnapshot();
    int baseIndex = -1;
    for (size_t o = 0; o < snap.war.defs.size(); o++)
        if (_stricmp(snap.war.defs[o].name.c_str(), base.c_str()) == 0)
            baseIndex = static_cast<int>(o);
    const int typeIndex = SquadTypeIndex(type);
    if (baseIndex < 0 || typeIndex < 0)
        return GameValue(RString("unknown objective or squad type"));
    std::string why;
    const int id = BuySquad(baseIndex, typeIndex, &why);
    return id ? GameValue(static_cast<float>(id)) : GameValue(RString(why.c_str()));
}

// conquestTakeControl id: the player takes over the leader of their side's squad `id`
// (conquestCommanderView true brings them back). True, or the reason it was refused.
static GameValue ConquestTakeControlUnary(const GameState*, GameValuePar oper1)
{
    std::string why;
    if (Poseidon::Conquest::Possess(static_cast<int>(static_cast<float>(oper1)), &why))
    {
        Poseidon::Conquest::View::SetActive(false); // as the HUD's "Take control" does: the soldier's eyes
        return GameValue(true);
    }
    return GameValue(RString(why.c_str()));
}

// conquestStart ["EAST", "soldier"|"commander", "contacts"|"shroud", "noview"|"", ["WEST"]]: the setup screen's Start, from a
// script (the soak and test harnesses). Missing entries keep the mission's defaults.
static GameValue ConquestStartUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Poseidon::Conquest::Options options = Poseidon::Conquest::GetOptions();
    const auto text = [&](int i) -> std::string
    {
        if (i >= a.Size() || a[i].GetType() != GameString)
            return std::string();
        const GameStringType value = a[i];
        std::string s(static_cast<const char*>(value));
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        return s;
    };
    const std::vector<std::string> sides = Poseidon::Conquest::SideNames();
    for (size_t s = 0; s < sides.size(); s++)
        if (sides[s] == text(0))
            options.side = static_cast<int>(s);
    if (const std::string start = text(1); !start.empty())
        options.startInCommand = start == "COMMANDER";
    if (const std::string fog = text(2); !fog.empty())
        options.fog = fog == "SHROUD" ? Poseidon::Conquest::FogMode::Shroud : Poseidon::Conquest::FogMode::Contacts;
    if (text(3) == "NOVIEW")
    {
        options.commanderView = false;
        options.startInCommand = false;
    }
    // [..., ["EAST"]]: the sides whose commander asks an LLM (Hybrid).
    if (a.Size() > 4 && a[4].GetType() == GameArray)
    {
        const GameArrayType& llm = a[4];
        for (int i = 0; i < llm.Size(); i++)
            if (llm[i].GetType() == GameString)
                for (size_t s = 0; s < sides.size(); s++)
                    if (_stricmp(sides[s].c_str(), static_cast<const char*>(static_cast<GameStringType>(llm[i]))) == 0)
                        options.llmCommander[s] = true;
    }
    // [..., resistance (bool), villages to win, [supplies per side]]
    if (a.Size() > 5 && a[5].GetType() == GameBool)
        options.resistance = static_cast<bool>(a[5]);
    if (a.Size() > 6 && a[6].GetType() == GameScalar)
        options.victoryTowns = std::max(0, static_cast<int>(static_cast<float>(a[6])));
    if (a.Size() > 7 && a[7].GetType() == GameArray)
    {
        const GameArrayType& pools = a[7];
        for (int i = 0; i < pools.Size() && i < Poseidon::Conquest::MaxSides; i++)
            if (pools[i].GetType() == GameScalar)
                options.startPool[i] = std::max(0.0f, static_cast<float>(pools[i]));
    }
    // [..., time limit (minutes), the Resistance with WEST (bool), support delay (seconds; tests: 0)]
    if (a.Size() > 8 && a[8].GetType() == GameScalar)
        options.timeLimit = std::max(0, static_cast<int>(static_cast<float>(a[8])));
    if (a.Size() > 9 && a[9].GetType() == GameBool)
        options.resistanceAlly = static_cast<bool>(a[9]);
    if (a.Size() > 10 && a[10].GetType() == GameScalar)
        Poseidon::Conquest::SetSupportDelay(static_cast<float>(a[10]));
    if (a.Size() > 11 && a[11].GetType() == GameScalar) // [..., weather (0-6)]
        options.weather = std::clamp(static_cast<int>(static_cast<float>(a[11])), 0, 6);
    // [..., rebels (bool)]: a scripted war (the tests, the soak) has none unless it asks.
    options.rebels = a.Size() > 12 && a[12].GetType() == GameBool && static_cast<bool>(a[12]);
    // [..., civilians (bool)]: likewise none unless asked.
    options.civilians = a.Size() > 13 && a[13].GetType() == GameBool && static_cast<bool>(a[13]);
    // [..., warships (bool)]: likewise none unless asked.
    options.navy = a.Size() > 14 && a[14].GetType() == GameBool && static_cast<bool>(a[14]);
    return GameValue(Poseidon::Conquest::BeginWar(options));
}

// conquestSquad [[ids], "engage"|"holdfire"|"stop"|"board"|"getout"|"land"|"tobase"]: the command bar's
// contextual orders. Returns how many squads took it.
static GameValue ConquestSquadUnary(const GameState*, GameValuePar oper1)
{
    using Poseidon::Conquest::SquadCommand;
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameArray || a[1].GetType() != GameString)
        return GameValue(0.0f);
    std::vector<int> ids;
    const GameArrayType& list = a[0];
    for (int i = 0; i < list.Size(); i++)
        if (list[i].GetType() == GameScalar)
            ids.push_back(static_cast<int>(static_cast<float>(list[i])));
    const std::string what = static_cast<const char*>(static_cast<GameStringType>(a[1]));
    const std::pair<const char*, SquadCommand> names[] = {
        {"engage", SquadCommand::Engage}, {"holdfire", SquadCommand::HoldFire}, {"stop", SquadCommand::Stop},
        {"board", SquadCommand::Board},   {"getout", SquadCommand::GetOut},     {"land", SquadCommand::Land},
        {"tobase", SquadCommand::ToBase}};
    for (const auto& [name, command] : names)
        if (_stricmp(what.c_str(), name) == 0)
            return GameValue(static_cast<float>(Poseidon::Conquest::CommandSquads(ids, command)));
    return GameValue(0.0f);
}

// conquestEngage [[ids], x, y]: the command bar's Engage and a click on a target. Returns what was
// targeted ("" when no building or vehicle is within 30 m of the point).
static GameValue ConquestEngageUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 3 || a[0].GetType() != GameArray)
        return GameValue(RString());
    std::vector<int> ids;
    const GameArrayType& list = a[0];
    for (int i = 0; i < list.Size(); i++)
        if (list[i].GetType() == GameScalar)
            ids.push_back(static_cast<int>(static_cast<float>(list[i])));
    return GameValue(RString(Poseidon::Conquest::EngageAt(ids, static_cast<float>(a[1]), static_cast<float>(a[2])).c_str()));
}

// conquestAirStrike [x, y]: the player's side calls its plane on that point. true, or why not.
static GameValue ConquestAirStrikeUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("conquestAirStrike [x, y]"));
    std::string why;
    if (Poseidon::Conquest::OrderAirStrike(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestAirCover [x, y]: the player's side's plane holds over the point for three minutes with its gun. true, or why not.
static GameValue ConquestAirCoverUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("conquestAirCover [x, y]"));
    std::string why;
    if (Poseidon::Conquest::OrderAirCover(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestBarrage [x, y]: the player's side fires its mortars there. true, or why not.
static GameValue ConquestBarrageUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("conquestBarrage [x, y]"));
    std::string why;
    if (Poseidon::Conquest::OrderBarrage(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestTestArsenalTake ["weapon"|"magazine", supplies]: the test of the arsenal's price. Runs the
// physical inventory's own transfer (InventoryModel::Transfer, what a drag does) for the first item of
// that kind the player can take from an arsenal in reach, after setting the box owner's supplies when
// `supplies` is given. "result=<InvTransferResult> pool=<before>-><after>", or why nothing was tried.
static GameValue ConquestTestArsenalTakeUnary(const GameState*, GameValuePar oper1)
{
    using namespace Poseidon;
    const GameArrayType& a = oper1;
    if (a.Size() < 1 || a[0].GetType() != GameString)
        return GameValue(RString("usage: conquestTestArsenalTake [\"weapon\"|\"magazine\", supplies]"));
    const bool weapon = _stricmp(static_cast<const char*>(static_cast<GameStringType>(a[0])), "weapon") == 0;
    Person* player = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!player)
        return GameValue(RString("no player"));
    if (a.Size() > 1 && a[1].GetType() == GameScalar)
        Conquest::SetArsenalOwnerPoolForTest(player->Position(), static_cast<float>(a[1]));
    InventoryModel model(player);
    model.Refresh();
    std::string last = "no arsenal item of that kind in reach";
    for (int i = 0; i < model.Vicinity().Size(); i++)
    {
        const InvCell& cell = model.Vicinity()[i];
        if (!cell.container || cell.fromBody || (cell.kind == InvItemKind::Weapon) != weapon ||
            !Conquest::IsArsenal(cell.container))
            continue;
        const float before = Conquest::ArsenalOwnerPool(cell.container);
        const InvTransferResult result = model.Transfer(cell, InvPane::Grid);
        char line[96];
        std::snprintf(line, sizeof(line), "result=%d pool=%.0f->%.0f", static_cast<int>(result), before,
                      Conquest::ArsenalOwnerPool(cell.container));
        last = line;
        if (result == InvTransferResult::Ok || result == InvTransferResult::Unavailable)
            break; // taken, or refused (the price): either way the answer
    }
    return GameValue(RString(last.c_str()));
}

// conquestArsenals: each post's arsenal box as the inventory sees it (class, supply, cargo, listed).
static GameValue ConquestArsenalsNular(const GameState*)
{
    return GameValue(RString(Poseidon::Conquest::ArsenalReport().c_str()));
}

// conquestLog: the war log's latest lines, newest last (a multiplayer client's is the server's, mirrored).
static GameValue ConquestLogNular(const GameState*)
{
    const auto& log = Poseidon::Conquest::GetSnapshot().log;
    std::string text;
    const size_t first = log.size() > 40 ? log.size() - 40 : 0;
    for (size_t i = first; i < log.size(); i++)
        text += log[i] + "\n";
    return GameValue(RString(text.c_str()));
}

// conquestOrder [[ids], x, y, go]: the commander view's right click for the player's squads `ids`, from a
// script. Returns how many squads took it (asked of the server from a multiplayer client).
static GameValue ConquestOrderUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 3 || a[0].GetType() != GameArray)
        return GameValue(0.0f);
    std::vector<int> ids;
    const GameArrayType& list = a[0];
    for (int i = 0; i < list.Size(); i++)
        ids.push_back(static_cast<int>(static_cast<float>(list[i])));
    return GameValue(static_cast<float>(
        Poseidon::Conquest::OrderGroups(ids, static_cast<float>(a[1]), static_cast<float>(a[2]),
                                        a.Size() > 3 && a[3].GetType() == GameBool && static_cast<bool>(a[3]))));
}

// conquestRequest [player, kind, args]: a multiplayer client's commander action, run on the server
// (`_this remoteExec ["conquestRequest", 2]`).
static GameValue ConquestRequestUnary(const GameState*, GameValuePar oper1)
{
    Poseidon::Conquest::HandleNetRequest(oper1);
    return GameValue();
}

// conquestCivilianKilled [victim, killer]: a civilian's "killed" event; the killer's side pays.
static GameValue ConquestCivilianKilledUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() >= 2)
        Poseidon::Conquest::CivilianKilled(dyn_cast<EntityAI>(GetObject(a[1])));
    return GameValue();
}

// conquestPost n: objective n's command post (its tent), [x, y] -- for the tests' soldier at a post.
static GameValue ConquestPostUnary(const GameState* gs, GameValuePar oper1)
{
    GameValue out = gs->CreateGameValue(GameArray);
    GameArrayType& a = out;
    const Poseidon::Conquest::Snapshot& snap = Poseidon::Conquest::GetSnapshot();
    const int o = static_cast<int>(static_cast<float>(oper1));
    if (o >= 0 && o < static_cast<int>(snap.war.defs.size()))
    {
        a.Add(GameValue(snap.war.defs[o].x));
        a.Add(GameValue(snap.war.defs[o].y));
    }
    return out;
}

// conquestOperation [[ids], x, y]: the command bar's Operation on the town at (x, y). "" when it starts, else why not.
static GameValue ConquestOperationUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 3 || a[0].GetType() != GameArray)
        return GameValue(RString("usage: conquestOperation [[ids], x, y]"));
    std::vector<int> ids;
    const GameArrayType& list = a[0];
    for (int i = 0; i < list.Size(); i++)
        ids.push_back(static_cast<int>(static_cast<float>(list[i])));
    return GameValue(RString(Poseidon::Conquest::StartOperations(ids, static_cast<float>(a[1]), static_cast<float>(a[2])).c_str()));
}

// conquestSquadLeader id: the leader of squad `id` (objNull when there is none) -- for the tests' cameras.
static GameValue ConquestSquadLeaderUnary(const GameState*, GameValuePar oper1)
{
    const int id = static_cast<int>(static_cast<float>(oper1));
    Object* leader = nullptr;
    Poseidon::Conquest::ForEachGroup(
        [&](const Poseidon::Conquest::LiveGroup& g)
        {
            if (g.id == id && g.group && g.group->Leader())
                leader = g.group->Leader()->GetPerson();
        });
    return GameValueExt(leader);
}

// conquestNaval [x, y]: the player's side's naval barrage there. true, or why not.
static GameValue ConquestNavalUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    std::string why;
    if (a.Size() >= 2 && Poseidon::Conquest::OrderNaval(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestNavalAttack [x, y]: the player's side's warship attacks there (sails into reach first). true, or why not.
static GameValue ConquestNavalAttackUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    std::string why;
    if (a.Size() >= 2 && Poseidon::Conquest::AttackNavy(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestSelectShip: the warship selected in the commander view (push-to-talk orders then go to her).
static GameValue ConquestSelectShipNular(const GameState*)
{
    Poseidon::Conquest::View::SelectWarship();
    return GameValue(Poseidon::Conquest::View::ShipSelected());
}

// conquestRadio: the radio lines of the last 30 s on the command view's screen, "who: text" each.
static GameValue ConquestRadioNular(const GameState* gs)
{
    GameValue out = gs->CreateGameValue(GameArray);
    GameArrayType& a = out;
    for (const Poseidon::Conquest::RadioLine& l : Poseidon::Conquest::RecentRadio(30.0f))
        a.Add(GameValue(RString((l.who + ": " + l.text).c_str())));
    return out;
}

// conquestHqSupport [objective, kind]: the player's request to HQ ("paradrop", "naval", "boat", "helicopter"); HQ's answer.
static GameValue ConquestHqSupportUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("HQ: what do you need?"));
    const std::string objective = static_cast<const char*>(static_cast<RString>(a[0]));
    const std::string kind = static_cast<const char*>(static_cast<RString>(a[1]));
    return GameValue(RString(Poseidon::Conquest::RequestHqSupport(objective, kind).c_str()));
}

// conquestSupplyMode n: the commander's supply policy (0 automatic, 1 keep at the HQ, 2 chosen towns); the policy.
static GameValue ConquestSupplyModeUnary(const GameState*, GameValuePar oper1)
{
    Poseidon::Conquest::SetSupplyMode(static_cast<int>(static_cast<float>(oper1)));
    return GameValue(static_cast<float>(Poseidon::Conquest::SupplyMode()));
}

// conquestSail [x, y]: the player's side's warship sails there. true, or why not.
static GameValue ConquestSailUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    std::string why;
    if (a.Size() >= 2 && Poseidon::Conquest::SailNavy(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestNavy: the player's side's warship, [alive, x, y (whole metres), the ship, its name, seconds until a new one is
// built (0: none being built)].
static GameValue ConquestNavyNular(const GameState* gs)
{
    const Poseidon::Conquest::NavalInfo n = Poseidon::Conquest::Naval();
    GameValue out = gs->CreateGameValue(GameArray);
    GameArrayType& a = out;
    a.Add(GameValue(n.alive));
    a.Add(GameValue(std::round(n.x)));
    a.Add(GameValue(std::round(n.y)));
    a.Add(GameValueExt(n.ship));
    a.Add(GameValue(RString(n.name.c_str())));
    a.Add(GameValue(n.rebuildLeft));
    return out;
}

// conquestParadrop [x, y]: the player's side's paradrop there. true, or why not.
static GameValue ConquestParadropUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    std::string why;
    if (a.Size() >= 2 && Poseidon::Conquest::OrderParadrop(static_cast<float>(a[0]), static_cast<float>(a[1]), &why))
        return GameValue(true);
    return GameValue(RString(why.c_str()));
}

// conquestBuildWarship "OP_Kirov": the player's side orders that warship (the command view's buttons). true, or why not.
static GameValue ConquestBuildWarshipUnary(const GameState*, GameValuePar oper1)
{
    const RString cls = oper1;
    const std::vector<std::string> classes = Poseidon::Conquest::Naval().classes;
    int kind = -1;
    for (size_t i = 0; i < classes.size(); i++)
        if (stricmp(classes[i].c_str(), cls) == 0)
            kind = static_cast<int>(i);
    std::string why;
    if (kind >= 0 && Poseidon::Conquest::RebuildNavy(&why, kind))
        return GameValue(true);
    return GameValue(RString((kind < 0 ? std::string("no such warship") : why).c_str()));
}
