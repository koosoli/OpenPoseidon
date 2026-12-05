// SPDX-License-Identifier: GPL-3.0-or-later
// The squads report to the commander themselves, included by ConquestReferee.cpp inside its anonymous namespace
// (owner, 2026-10-28: "always when a unit gets idle they should call it, like waiting for orders, could not do x
// because... please advise, or we are under attack at..., or we got stuck at... they should address the commander
// directly -- even if the commander is AI, we still want to be in the loop").
//
// Each report is the squad leader's own line to the commander, on the player's side's radio in his voice, written
// in the chat and the war log; the other side's go to the war log only. A squad says the same thing at most every
// three minutes, and a side's radio carries one report in eight seconds, so a battle does not drown it.

constexpr float ReportRepeat = 180.0f;    // seconds before a squad says the same kind of thing again
constexpr float ReportGap = 8.0f;         // seconds between two reports on one side's radio
constexpr float IdleReportAfter = 25.0f;  // a squad standing without orders this long says so

enum ReportKind
{
    ReportIdle,
    ReportStuck,
    ReportHit,
    ReportUnable,
};

// Where a squad is, in words: in or near the town nearest it, else map metres.
std::string WhereIs(const Referee& r, float x, float y)
{
    std::string where;
    float best = 1500.0f;
    for (const ObjectiveDef& d : r.war.defs)
        if (const float dist = std::hypot(d.x - x, d.y - y); dist < best)
        {
            best = dist;
            where = (dist < d.radius + 150.0f ? "in " : "near ") + d.name;
        }
    if (where.empty())
        where = "at " + std::to_string(static_cast<int>(x)) + " " + std::to_string(static_cast<int>(y));
    return where;
}

// The squad leader to the commander. `force`: an answer to an order, said whatever the pacing.
bool SquadReport(Referee& r, GroupRecord& rec, ReportKind kind, const std::string& text, bool force = false)
{
    const float now = Now();
    if (rec.side < 0 || rec.side >= MaxSides || IsMirror())
        return false;
    if (!force && (now - rec.reportAt[kind] < ReportRepeat || now - r.reportGap[rec.side] < ReportGap))
        return false;
    rec.reportAt[kind] = now;
    r.reportGap[rec.side] = now;
    const std::string who = Callsign(rec.id);
    const std::string line = "Commander, " + who + " here. " + text;
    WarLog(Name(rec.side) + " report from " + who + ": " + text);
    if (rec.side == r.playerSide)
    {
        GChatList.Add(CCSide, RString(who.c_str()), RString(line.c_str()), false, true);
        OnScreen(r, who, text, kind == ReportHit || kind == ReportStuck);
        SayRadio(r, rec.side, who, rec.id * 7 + rec.side, line);
    }
    if (GWorld && GWorld->GetMode() == GModeNetware)
    {
        r.radioLog.push_back({++r.radioSeq, rec.side, who + ": " + line});
        if (r.radioLog.size() > 16)
            r.radioLog.erase(r.radioLog.begin());
    }
    return true;
}

// Every tick: who has something to tell the commander.
void StepReports(Referee& r, float now)
{
    for (GroupRecord& rec : r.groups)
    {
        AIGroup* grp = rec.group;
        if (!grp || !grp->Leader() || PlayerLeads(grp))
            continue;
        const Vector3 p = grp->Leader()->Position();
        rec.lastPos = p;
        // Stuck: the referee backed it off to try another way (Detour).
        if (rec.nudgedAt > rec.reportNudgeSeen)
        {
            rec.reportNudgeSeen = rec.nudgedAt;
            SquadReport(r, rec, ReportStuck, "We are stuck " + WhereIs(r, p.X(), p.Z()) + ". Trying another way.");
        }
        // Hit: under attack, where. Or a fight it got into before anyone was hit (owner, 2026-10-28: "units still do not
        // call in that they are under attack": only a wound had them call).
        const bool fighting = Fighting(rec, now);
        if (rec.hitAt > rec.hitSeen && now - rec.hitAt < 10.0f)
        {
            if (SquadReport(r, rec, ReportHit, "We are under attack " + WhereIs(r, p.X(), p.Z()) + ". Requesting support."))
                rec.hitSeen = rec.hitAt; // (else again next second: the side's radio was busy)
        }
        else if (fighting && !rec.wasFighting && !rec.shipHeli && !IsSupply(r, rec))
        {
            if (!SquadReport(r, rec, ReportHit, "Contact " + WhereIs(r, p.X(), p.Z()) + ". We are engaging the enemy."))
                continue; // the radio was busy: wasFighting stays false, so it calls next second
        }
        rec.wasFighting = fighting;
        // Idle (owner, 2026-10-28: "we need a better idle detection"): no task; or there, at the point it was sent to;
        // or a task and not 15 m on in 90 s, out of a fight and not holding back on purpose (overwatch, a stand-off,
        // waiting to flank, a garrison in its town). Its card flashes (ConquestView), and it says so.
        if (now - rec.stillCheckAt >= 30.0f)
        {
            const float moved = std::hypot(p.X() - rec.stillPos.X(), p.Z() - rec.stillPos.Z());
            rec.stillFor = moved < 15.0f && rec.stillCheckAt > 0.0f ? rec.stillFor + (now - rec.stillCheckAt) : 0.0f;
            rec.stillPos = p;
            rec.stillCheckAt = now;
        }
        const bool exempt = rec.dropPending || (rec.shipHeli && rec.stowed) || IsBoat(r, rec) || IsSupply(r, rec) || rec.gunPost >= 0 ||
                            rec.ferry || rec.taxi || rec.duty != 0 || rec.overwatch || rec.standoff || rec.approach == 2 ||
                            Fighting(rec, now);
        const bool there = rec.task == TaskKind::Move && std::hypot(p.X() - rec.destination.X(), p.Z() - rec.destination.Z()) < 50.0f;
        const bool garrison = rec.task == TaskKind::Defend && rec.objective >= 0 && rec.objective < static_cast<int>(r.war.defs.size()) &&
                              Dist(p, r.war.defs[rec.objective]) < r.war.defs[rec.objective].radius + 100.0f;
        const bool waiting = rec.task == TaskKind::None || there;
        const bool nowhere = rec.task != TaskKind::None && !there && !garrison && rec.stillFor >= 90.0f;
        rec.idle = !exempt && (waiting || nowhere);
        if (!rec.idle)
            rec.idleSince = -1.0f;
        else if (rec.idleSince < 0.0f)
            rec.idleSince = now;
        else if (now - rec.idleSince > IdleReportAfter)
            SquadReport(r, rec, ReportIdle,
                        waiting ? "Waiting for orders " + WhereIs(r, p.X(), p.Z()) + "."
                                : "We are getting nowhere " + WhereIs(r, p.X(), p.Z()) + ". Please advise.");
    }
}

// A squad killed to the last man (owner, 2026-10-28: "if all members of a squad get killed, the squad should get
// greyed out in the squad list ... and this should be called out, I want to be informed by voice"): HQ says it on
// the radio, spoken, and the list keeps it, greyed out.
void SquadLost(Referee& r, const GroupRecord& rec, float now)
{
    if (rec.side < 0 || rec.side >= r.war.sideCount || IsMirror())
        return;
    Referee::Lost lost;
    lost.id = rec.id;
    lost.side = rec.side;
    lost.type = rec.shipHeli ? "Ship's helicopter"
                : rec.gunPost >= 0 ? "Gun crew"
                : rec.type >= 0 && rec.type < static_cast<int>(r.config.squads.size()) ? r.config.squads[rec.type].name
                                                                                       : "Squad";
    lost.where = WhereIs(r, rec.lastPos.X(), rec.lastPos.Z());
    lost.at = now;
    r.lost.push_back(lost);
    if (r.lost.size() > 24)
        r.lost.erase(r.lost.begin());
    WarLog(Name(rec.side) + " " + Callsign(rec.id) + " (" + lost.type + ") wiped out " + lost.where);
    Radio(r, rec.side, "All units, " + Callsign(rec.id) + " has been wiped out " + lost.where + ".");
}
