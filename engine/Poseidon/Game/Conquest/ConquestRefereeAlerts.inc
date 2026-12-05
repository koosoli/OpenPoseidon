// SPDX-License-Identifier: GPL-3.0-or-later
// HQ's alerts about the side's own bases, heard whoever commands (owner, 2026-10-27: "command needs to be more
// chatty, even if a human is in command: I want to hear if the enemy is attacking or taking a base"). Included
// by ConquestReferee.cpp inside its anonymous namespace.
//
// What HQ knows, not ground truth: enemies the side has seen near the base, its own men hit there, and the
// base's bar. Each alert waits a while before it is repeated for the same base. Lines that start "All units"
// are spoken on the radio as well as written (Radio, and a multiplayer client's copy of it).

constexpr float AlertAttackRepeat = 180.0f; // seconds before "enemy attacking X" is said again for X
constexpr float AlertFallingRepeat = 90.0f; // ... and "X is being taken"

bool Alert(Referee& r, int side, int o, int kind, float repeat, const std::string& text)
{
    float& last = r.alertAt[(o * MaxSides + side) * 4 + kind];
    const float now = Now();
    if (last > 0.0f && now - last < repeat)
        return false;
    last = now;
    Radio(r, side, text);
    return true;
}

void StepAlerts(Referee& r, float now)
{
    StepReports(r, now); // the squads' own reports to the commander (ConquestRefereeReports.inc)
    for (int s = 0; s < r.war.sideCount; s++)
    {
        if (r.war.defeated[s])
            continue;
        const std::vector<Contact> enemies = KnownEnemies(s);
        for (size_t o = 0; o < r.war.defs.size(); o++)
        {
            const ObjectiveDef& d = r.war.defs[o];
            const ObjectiveState& st = r.war.states[o];
            if (st.owner != s || now - st.capturedAt < 30.0f)
                continue;
            int seen = 0;
            for (const Contact& c : enemies)
                if (c.age <= 60.0f && std::hypot(c.x - d.x, c.y - d.y) <= d.radius + 150.0f)
                    seen++;
            const bool hit = now - st.lastHitAt < 20.0f;
            // Its bar going to someone else, or contested: the base is being taken.
            if ((st.holder != s && st.level > 0.0f) || (st.contested && st.level < 0.9f))
            {
                Alert(r, s, static_cast<int>(o), 1, AlertFallingRepeat,
                      "All units, " + d.name + " is being taken. " + (d.kind == ObjectiveKind::HQ ? "Defend the HQ!" : "Send help."));
                continue;
            }
            // Under a human commander a town is never given up without him (the planner's 1c does it under the AI):
            // the squads there ask for permission to withdraw when they are outnumbered three to one.
            if (Human(r, s) && d.kind != ObjectiveKind::HQ && seen >= 6)
            {
                int ours = 0;
                for (const GroupRecord& g : r.groups)
                    if (g.side == s && g.group && g.group->Leader() &&
                        std::hypot(g.group->Leader()->Position().X() - d.x, g.group->Leader()->Position().Z() - d.y) <= d.radius + 150.0f)
                        ours += g.group->NUnits();
                if (ours > 0 && seen >= 3 * ours)
                    Alert(r, s, static_cast<int>(o), 2, AlertAttackRepeat,
                          "Commander, we are outnumbered at " + d.name + ", " + std::to_string(seen) + " against " + std::to_string(ours) +
                              ". Request permission to withdraw.");
            }
            if (seen > 0 || hit || st.contested)
            {
                std::string what = seen >= 8 ? "a strong enemy force" : seen > 0 ? "enemy" : "we are under fire";
                Alert(r, s, static_cast<int>(o), 0, AlertAttackRepeat,
                      "All units, " + (seen > 0 ? what + " attacking " + d.name : d.name + ": " + what) + ".");
            }
        }
    }
}

// HQ's patience with the squad the player leads (owner, 2026-10-27: "let command get angry when you do not do your
// objective -- but it is a game: if the player wants to do something else, do not spam him"). Under the AI
// commander, a player squad that has made no progress towards HQ's objective for five minutes, and is not in a
// fight, hears about it: at most three times for one objective, each sharper, eight minutes apart at least, and
// then HQ lets it be. Progress (200 m nearer) or a new objective starts its patience again.
constexpr float PatienceSeconds = 300.0f;
constexpr float NagGapSeconds = 480.0f;

void StepPatience(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!grp || !grp->Leader() || !PlayerLeads(grp) || Human(r, rec.side) || rec.hqObjective < 0 ||
            rec.hqObjective >= static_cast<int>(r.war.defs.size()))
            continue;
        const ObjectiveDef& d = r.war.defs[rec.hqObjective];
        const float dist = std::hypot(grp->Leader()->Position().X() - d.x, grp->Leader()->Position().Z() - d.y);
        if (rec.nagProgressAt < 0.0f || dist < rec.nagBest - 200.0f || dist < d.radius || Fighting(rec, now))
        {
            if (rec.nagProgressAt < 0.0f || dist < rec.nagBest - 200.0f)
                rec.nags = 0; // a fresh start: on its way, or a new objective (HqOrders resets nagProgressAt)
            rec.nagBest = std::min(rec.nagBest, dist);
            rec.nagProgressAt = now;
            continue;
        }
        if (rec.nags >= 3 || now - rec.nagProgressAt < PatienceSeconds || now - rec.nagAt < NagGapSeconds)
            continue;
        static const char* lines[] = {
            ", HQ. You are not moving on %s. Report your status.",
            ", HQ. I said %s. Get your squad moving, now.",
            ", what the hell are you doing out there? %s, now! That is an order.",
        };
        char text[256];
        std::snprintf(text, sizeof(text), lines[rec.nags], d.name.c_str());
        Radio(r, rec.side, Callsign(rec.id) + text);
        rec.nags++;
        rec.nagAt = now;
    }
}

