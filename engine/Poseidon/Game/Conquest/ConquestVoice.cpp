// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest by voice: the selected squads take what the talk key hears (ConquestVoice.hpp).

#include <Poseidon/Foundation/platform.hpp>
#include <Poseidon/Game/Conquest/ConquestVoice.hpp>
#include <Poseidon/Game/Conquest/ConquestReferee.hpp>
#include <Poseidon/Game/Conquest/ConquestView.hpp>
#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/Dev/NpcChat/NpcChat.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>

#include <Poseidon/Foundation/Common/GamePaths.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fstream>

namespace Poseidon::Conquest::Voice
{
namespace
{
// Lower case, letters and digits only, single spaces, a space at each end: " attack saint pierre ".
// Speech-to-text writes "St. Pierre" and "Saint-Pierre" as readily as the map's "Saint Pierre".
std::string Words(const std::string& text)
{
    std::string out = " ";
    for (const char c : text)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        if (std::isalnum(u))
            out += static_cast<char>(std::tolower(u));
        else if (out.back() != ' ')
            out += ' ';
    }
    if (out.back() != ' ')
        out += ' ';
    for (size_t at; (at = out.find(" st ")) != std::string::npos;)
        out.replace(at, 4, " saint ");
    for (size_t at; (at = out.find(" isle of ")) != std::string::npos;) // "Isle of Airfield", as speech-to-text hears it
        out.replace(at, 9, " isle off ");
    // "alpha two" is "Alpha 2"
    static const char* numbers[] = {" two ", " three ", " four ", " five ", " six ", " seven ", " eight ", " nine "};
    for (int k = 0; k < 8; k++)
        for (size_t at; (at = out.find(numbers[k])) != std::string::npos;)
            out.replace(at, std::strlen(numbers[k]), " " + std::to_string(k + 2) + " ");
    return out;
}

bool Has(const std::string& words, std::initializer_list<const char*> phrases)
{
    for (const char* p : phrases)
        if (words.find(std::string(" ") + p + " ") != std::string::npos)
            return true;
    return false;
}
} // namespace

Order Parse(const std::string& heard, const std::vector<std::string>& places)
{
    const std::string w = Words(heard);
    Order o;
    size_t longest = 0;
    for (size_t i = 0; i < places.size(); i++)
    {
        const std::string name = Words(places[i]);
        if (name.size() > 2 && name.size() > longest && w.find(name) != std::string::npos)
        {
            longest = name.size();
            o.place = static_cast<int>(i);
        }
    }
    // The phrases that mean the same whatever the place, first: "hold fire" is not "hold Figari".
    if (Has(w, {"report", "status", "sitrep", "situation report", "where are you", "what are you doing"}))
        o.verb = Verb::Report;
    else if (Has(w, {"hold fire", "hold your fire", "cease fire", "ceasefire", "don t shoot", "do not shoot", "weapons hold"}))
        o.verb = Verb::HoldFire;
    else if (Has(w, {"seek and destroy", "search and destroy", "hunt"}))
        o.verb = Verb::SeekDestroy;
    else if (Has(w, {"patrol"}))
        o.verb = Verb::Patrol;
    // A helicopter told to take the men below it (owner, 2026-10-28: "take all the soldiers below you, don't take
    // off until everyone is in"): before "take" is read as an attack and "get in" as boarding.
    else if (Has(w, {"pick up", "pick them up", "take all the soldiers", "take all the soldier", "take the soldiers", "take the soldier",
                     "take the men", "take all the men", "take the troops", "take everyone", "take them aboard", "take them in",
                     "soldiers below", "soldier below", "men below", "troops below", "load the soldiers", "load the men",
                     "load the troops", "let them in", "let them board"}))
        o.verb = Verb::PickUp;
    else if (Has(w, {"fall back", "retreat", "withdraw", "return to base", "back to base", "rtb", "pull back"}))
        o.verb = Verb::ToBase;
    else if (Has(w, {"dismount", "disembark", "get out", "unload", "bail out"}))
        o.verb = Verb::GetOut;
    else if (Has(w, {"mount up", "get in", "get into", "board", "embark", "load up", "climb in", "climb aboard", "hop in",
                     "jump in", "all aboard", "everyone in"}))
        o.verb = Verb::Board;
    else if (o.place >= 0)
    {
        if (Has(w, {"move", "go", "go to", "head", "proceed", "advance", "travel", "drive", "walk", "march"}))
            o.verb = Verb::Move;
        else if (Has(w, {"defend", "guard", "secure", "protect", "hold", "reinforce"}))
            o.verb = Verb::Defend;
        else if (Has(w, {"attack", "assault", "take", "capture", "clear", "storm", "seize", "hit"}))
            o.verb = Verb::Attack;
        else
            o.verb = Verb::Auto;
    }
    else if (Has(w, {"open fire", "fire at will", "weapons free", "engage", "fire"}))
        o.verb = Verb::Engage;
    else if (Has(w, {"stop", "halt", "hold position", "hold your position", "stay", "wait", "freeze", "hold"}))
        o.verb = Verb::Stop;
    else if (Has(w, {"attack", "assault", "move", "go", "defend", "take", "capture", "flank"}))
        o.verb = Verb::Attack; // an order with no place the squad knows: it asks where (needsPlace)
    // How: lying, crouching, standing (owner, 2026-10-28: "tell them to lie on the ground")
    if (Has(w, {"get down", "go prone", "prone", "lie down", "lie on the ground", "hit the dirt", "hit the deck", "take cover",
                "get on the ground", "on the ground", "get underground", "go to ground", "down on the ground"}))
        o.stance = "DOWN";
    else if (Has(w, {"crouch", "kneel", "get low", "stay low"}))
        o.stance = "MIDDLE";
    else if (Has(w, {"stand up", "on your feet", "get up"}))
        o.stance = "UP";
    if (!o.stance.empty() && o.verb == Verb::Stop && !Has(w, {"stop", "halt", "hold position", "hold your position", "freeze"}))
        o.verb = Verb::None; // "get down" alone is a stance, not a halt
    // "HQ", "base": the side's HQ (Execute finds it), when no town is named.
    if (o.place < 0 && Has(w, {"hq", "headquarters", "home base", "main base", "our base", "the base", "base", "home"}))
    {
        o.home = true;
        if (o.verb == Verb::Attack && !Has(w, {"attack", "assault", "capture"}))
            o.verb = Verb::Move; // "go back to HQ"
    }
    if (o.verb == Verb::PickUp || o.verb == Verb::Board)
    {
        o.dest = o.place; // "... and then go to Figari / HQ": where it flies once all are aboard
        o.destHome = o.home;
        o.place = -1;
        o.home = false;
    }
    // The side it comes from, the flanks, the timing.
    static const std::pair<const char*, float> compass[] = {{"north east", 45.0f}, {"north west", 315.0f}, {"south east", 135.0f},
                                                            {"south west", 225.0f}, {"north", 0.0f}, {"east", 90.0f},
                                                            {"south", 180.0f}, {"west", 270.0f}};
    for (const auto& [name, bearing] : compass)
    {
        const std::string n(name);
        if (Has(w, {("from the " + n).c_str(), ("from " + n).c_str(), ("the " + n + " side").c_str(), ("from the " + n + "ern side").c_str(),
                    (n + "ern side").c_str()}))
        {
            o.bearing = bearing;
            break;
        }
    }
    o.flank = Has(w, {"flank", "flanks", "flanking", "from the sides", "from both sides", "both sides", "from the side", "pincer"});
    o.waitForAttack = Has(w, {"as soon as", "once the attack", "when the attack", "after the attack", "wait for the attack",
                              "when the main attack", "once the main attack", "when they attack", "when it starts"});
    if ((o.bearing >= 0.0f || o.flank || o.waitForAttack) && (o.verb == Verb::Auto || o.verb == Verb::Move || o.verb == Verb::Defend))
        o.verb = Verb::Attack; // "move in from the north", "flank Figari": an attack from a side
    return o;
}

namespace
{
// The leader of squad `id` on the radio: in his own voice with NPC chat's voices, in the chat lines always.
void Answer(int id, int side, const std::string& text)
{
    const std::string who = Callsign(id);
    GChatList.Add(CCSide, RString(who.c_str()), RString(text.c_str()), false, true);
    NpcChat::SayOnRadio(who, id * 7 + side, text);
}

// Every order heard, what it was taken for and what came of it, in conquest-orders.log beside the settings (owner,
// 2026-10-28: "make sure there is a log, so that we can later troubleshoot what commands could not be fulfilled").
void LogOrder(const std::string& heard, const Order& o, const std::vector<std::string>& places, const std::string& outcome)
{
    static const char* verbs[] = {"not understood", "town", "attack", "defend", "move", "seek and destroy", "patrol", "stop",
                                  "open fire", "hold fire", "mount up", "dismount", "fall back", "report", "pick up"};
    std::ofstream out(GamePaths::Instance().UserDir() + "conquest-orders.log", std::ios::app);
    if (!out)
        return;
    char stamp[32];
    const std::time_t t = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M:%S", std::localtime(&t));
    out << stamp << "  heard \"" << heard << "\"  -> " << verbs[static_cast<int>(o.verb)];
    if (o.place >= 0 && o.place < static_cast<int>(places.size()))
        out << " " << places[o.place];
    if (o.bearing >= 0.0f)
        out << " from " << o.bearing << " deg";
    if (o.flank)
        out << ", flanks";
    if (o.waitForAttack)
        out << ", when the attack starts";
    out << "  -> " << outcome << "\n";
}
} // namespace

// The warship selected (owner, 2026-10-28: "if I select the battleship why can I not set it to attack a place"): a
// town to attack is shelled (she sails into reach first), a town to go to has her sail to the water off it.
// The warship's orders, the model's or the phrase parser's; `reply` what her captain says (the model's words).
bool ExecuteShip(const std::string& heard, const Order& o, const std::string& reply)
{
    const Snapshot& snap = GetSnapshot();
    std::vector<std::string> places;
    for (const ObjectiveDef& d : snap.war.defs)
        places.push_back(d.name);
    const auto say = [](const std::string& text)
    {
        GChatList.Add(CCSide, RString("Warship"), RString(text.c_str()), false, true);
        NpcChat::SayOnRadio("Warship", 9101, text);
    };
    if (!reply.empty())
        say(reply);
    if (!reply.empty() && (o.place < 0 || o.verb == Verb::None || o.verb == Verb::Report))
    {
        LogOrder(heard, o, places, "warship talk: " + reply);
        return true;
    }
    if (o.place < 0 || (o.verb != Verb::Auto && o.verb != Verb::Attack && o.verb != Verb::SeekDestroy && o.verb != Verb::Move &&
                        o.verb != Verb::Defend && o.verb != Verb::Patrol))
    {
        say("Commander, warship here. Say again? Name a town to attack or to sail to.");
        LogOrder(heard, o, places, "warship: not understood");
        return true;
    }
    const ObjectiveDef& d = snap.war.defs[o.place];
    const bool attack = o.verb == Verb::Attack || o.verb == Verb::SeekDestroy ||
                        (o.verb == Verb::Auto && o.place < static_cast<int>(snap.war.states.size()) && snap.war.states[o.place].owner != PlayerSide());
    std::string why;
    const bool ok = attack ? AttackNavy(d.x, d.y, &why) : SailNavy(d.x, d.y, &why);
    if (ok && reply.empty())
        say(attack ? "Commander, warship here. Attacking " + d.name + "." : "Commander, warship here. Under way to " + d.name + ".");
    else if (!ok)
        say("Sir, we cannot do that: " + why + ". Please advise.");
    LogOrder(heard, o, places, ok ? (attack ? "warship attacks" : "warship sails") : "warship refused: " + why);
    return true;
}

namespace
{
// Words the model is thinking about, and who they were for.
struct Pending
{
    bool waiting = false;
    std::string heard;
    std::vector<int> ids;
    bool ship = false; // the warship was selected
};
Pending s_pending;

// What the model is told about the selected squads and the war, in a few lines.
std::string Situation(const std::vector<int>& ids, bool ship = false)
{
    const Snapshot& snap = GetSnapshot();
    const int me = PlayerSide();
    std::string out = "Your situation:\n";
    // The warship (owner, 2026-10-28: "I want to talk to any unit, so why would the battleship be different?")
    if (ship)
    {
        const NavalInfo n = Naval();
        out += "- You are the captain of our warship " + n.name + ": " + (n.moving ? "under way" : "on station") + ", her guns " +
               (n.cooldownLeft > 0.0f ? "reloading" : "ready") + ", " + std::to_string(static_cast<int>(n.range / 1000.0f)) +
               " km reach. Your orders: attack (a town: she sails into reach and shells it), move (she sails to the water off "
               "a town), none (talk). You cannot land troops.\n";
    }
    const auto nearest = [&](float x, float y)
    {
        int best = -1;
        float bestD = 1.0e9f;
        for (size_t o = 0; o < snap.war.defs.size(); o++)
            if (const float d = std::hypot(snap.war.defs[o].x - x, snap.war.defs[o].y - y); d < bestD)
            {
                bestD = d;
                best = static_cast<int>(o);
            }
        return best < 0 ? std::string("open ground") : (bestD < snap.war.defs[best].radius ? "in " : "near ") + snap.war.defs[best].name +
                                                            " (" + std::to_string(static_cast<int>(bestD)) + " m)";
    };
    std::vector<std::pair<float, float>> helis;
    ForEachGroup([&](const LiveGroup& g)
                 {
                     if (std::find(ids.begin(), ids.end(), g.id) == ids.end() || !g.group || !g.group->Leader())
                         return;
                     const Person* leader = g.group->Leader()->GetPerson();
                     const float x = leader ? leader->Position().X() : 0.0f, y = leader ? leader->Position().Z() : 0.0f;
                     const AIUnit* unit = g.group->Leader();
                     const bool riding = unit->GetVehicleIn() != nullptr;
                     out += "- " + Callsign(g.id) + ": " + g.typeName + ", " + std::to_string(g.group->NUnits()) + " men" +
                            (riding ? ", aboard a vehicle" : ", on foot") + ", " + nearest(x, y) + "; " +
                            (g.doing.empty() ? std::string("awaiting orders") : g.doing) + (g.fighting ? "; in contact with the enemy" : "") + ".\n";
                     if (g.role == "air" || g.typeName.find("elicopter") != std::string::npos)
                         helis.push_back({x, y});
                 });
    // for a helicopter: the friendly squads on foot near it (what "the soldiers below" are)
    if (!helis.empty())
    {
        std::string below;
        ForEachGroup([&](const LiveGroup& g)
                     {
                         if (g.side != me || !g.group || !g.group->Leader() || std::find(ids.begin(), ids.end(), g.id) != ids.end())
                             return;
                         const Person* leader = g.group->Leader()->GetPerson();
                         if (!leader || g.group->Leader()->GetVehicleIn())
                             return;
                         for (const auto& [hx, hy] : helis)
                             if (std::hypot(leader->Position().X() - hx, leader->Position().Z() - hy) < 300.0f)
                             {
                                 below += (below.empty() ? "" : ", ") + Callsign(g.id) + " (" + std::to_string(g.group->NUnits()) + " men)";
                                 break;
                             }
                     });
        out += "Friendly squads on foot near the helicopter: " + (below.empty() ? std::string("none") : below) + ".\n";
    }
    std::string ours, theirs, free;
    std::string hq;
    for (size_t o = 0; o < snap.war.defs.size() && o < snap.war.states.size(); o++)
    {
        const std::string& n = snap.war.defs[o].name;
        if (snap.war.defs[o].kind == ObjectiveKind::HQ && snap.war.states[o].owner == me)
            hq = n;
        std::string& list = snap.war.states[o].owner == me ? ours : snap.war.states[o].owner < 0 ? free : theirs;
        list += (list.empty() ? "" : ", ") + n;
    }
    out += "Our HQ: " + (hq.empty() ? std::string("none") : hq) + ".\nTowns we hold: " + ours + ".\nEnemy towns: " +
           (theirs.empty() ? std::string("none") : theirs) + ".\nUnclaimed towns: " + (free.empty() ? std::string("none") : free) + ".";
    return out;
}

// The order carried out for the squads `ids`; `reply`, the model's words, is what the leader says (else the
// squads' own short answers).
bool Execute(const std::string& heard, Order o, const std::vector<int>& ids, const std::string& reply)
{
    const Snapshot& snap = GetSnapshot();
    std::vector<std::string> places;
    for (const ObjectiveDef& d : snap.war.defs)
        places.push_back(d.name);
    // "HQ" / "base": the side's HQ
    int hq = -1;
    for (size_t i = 0; i < snap.war.defs.size() && i < snap.war.states.size(); i++)
        if (snap.war.defs[i].kind == ObjectiveKind::HQ && snap.war.states[i].owner == PlayerSide())
            hq = static_cast<int>(i);
    if (o.place < 0 && o.home)
        o.place = hq;
    if (o.dest < 0 && o.destHome)
        o.dest = hq;
    o.home = false;
    if (o.styled())
        for (const int id : ids)
            SquadStyle(id, o.stance, o.formation, o.speed, o.behaviour, o.combat);
    if (!reply.empty())
        SetQuietConfirmations(true); // the model's words, not "Bravo copies"
    struct Loud
    {
        ~Loud() { SetQuietConfirmations(false); }
    } loud;
    // Who answers when the order itself does not (a report, a question back): the first squad selected.
    int side = NoSide;
    std::vector<LiveGroup> squads;
    ForEachGroup([&](const LiveGroup& g)
                 {
                     if (std::find(ids.begin(), ids.end(), g.id) != ids.end())
                     {
                         squads.push_back(g);
                         side = g.side;
                     }
                 });
    if (squads.empty())
        return false;
    const LiveGroup& first = squads.front();
    const auto cannot = [&](const std::string& why)
    {
        SquadCannot(first.id, why);
        LogOrder(heard, o, places, "refused: " + why);
    };
    if (!reply.empty())
        Answer(first.id, side, reply);
    if (o.verb == Verb::None)
    {
        if (!reply.empty())
        {
            LogOrder(heard, o, places, "talk: " + reply);
            return true;
        }
        // No order in them and no model's words to answer with: a short line in character, never the list of
        // orders (owner, 2026-10-28: "they still do not want small talk")
        static int turn = 0;
        static const char* lines[] = {"All quiet here, sir. The men are holding up.", "Doing fine, Commander. Ready when you need us.",
                                      "Good to hear you, sir. Nothing to report.", "Copy that, Commander. We are in good spirits.",
                                      "Still in one piece, sir. Just say the word."};
        Answer(first.id, side, "Commander, " + Callsign(first.id) + " here. " + lines[turn++ % 5]);
        LogOrder(heard, o, places, "not understood: small talk");
        return true;
    }
    if (o.needsPlace() && o.place < 0)
    {
        if (!reply.empty())
        {
            LogOrder(heard, o, places, "no town: " + reply);
            return true;
        }
        Answer(first.id, side, "Commander, " + Callsign(first.id) + " here. Copy, but where to? Name the town.");
        LogOrder(heard, o, places, "no town named");
        return true;
    }
    const float x = o.place >= 0 ? snap.war.defs[o.place].x : 0.0f, y = o.place >= 0 ? snap.war.defs[o.place].y : 0.0f;
    std::string outcome = "done";
    switch (o.verb)
    {
        case Verb::PickUp:
            for (const LiveGroup& g : squads)
                if (const std::string why = OrderPickup(g.id, o.dest >= 0 ? o.dest : o.place); !why.empty())
                {
                    cannot(why);
                    return true;
                }
            break;
        case Verb::Report:
            if (!reply.empty())
                break; // the model said it, from the situation
            for (const LiveGroup& g : squads)
            {
                const int men = g.group ? g.group->NUnits() : 0;
                std::string line = "Commander, " + Callsign(g.id) + " here. " + std::to_string(men) + (men == 1 ? " man" : " men") + ", " +
                                   (g.doing.empty() ? std::string("awaiting orders") : g.doing) + (g.fighting ? ", in contact." : ".");
                Answer(g.id, g.side, line);
            }
            break;
        case Verb::Auto:
        case Verb::Attack:
        case Verb::Defend:
            if (o.bearing >= 0.0f || o.flank || o.waitForAttack)
            {
                // From a side, round the flanks, on another's attack (ConquestRefereeApproach.inc): the squads answer.
                if (const std::string why = OrderApproach(ids, x, y, o.bearing, o.flank, o.waitForAttack); !why.empty())
                {
                    cannot(why);
                    return true;
                }
            }
            else if (OrderGroups(ids, x, y, false) == 0) // the squads answer themselves ("Bravo copies, attacking Figari")
            {
                cannot(snap.war.defs[o.place].name + " is not on our front yet");
                return true;
            }
            break;
        case Verb::Move:
            if (OrderGroups(ids, x, y, true) == 0)
            {
                cannot("we cannot get there");
                return true;
            }
            break;
        case Verb::SeekDestroy:
        case Verb::Patrol:
            // The squads answer themselves ("Bravo copies, seeking and destroying").
            if (const std::string why = GiveDuties(ids, o.verb == Verb::SeekDestroy ? 1 : 2, x, y, 0); !why.empty())
            {
                cannot(why);
                return true;
            }
            break;
        default:
        {
            const SquadCommand c = o.verb == Verb::Stop     ? SquadCommand::Stop
                                   : o.verb == Verb::Engage ? SquadCommand::Engage
                                   : o.verb == Verb::HoldFire ? SquadCommand::HoldFire
                                   : o.verb == Verb::Board  ? SquadCommand::Board
                                   : o.verb == Verb::GetOut ? SquadCommand::GetOut
                                                            : SquadCommand::ToBase;
            // "Get into that chopper": no vehicle of their own, a helicopter of ours beside them picks them up, and
            // flies where they were told once all are in.
            if (c == SquadCommand::Board)
                if (const int heli = HelicopterNear(ids.front()); heli > 0 && CommandSquads(ids, c) == 0)
                {
                    if (const std::string why = OrderPickup(heli, o.dest); !why.empty())
                        cannot(why);
                    else
                        LogOrder(heard, o, places, "board the helicopter " + Callsign(heli));
                    return true;
                }
            if (CommandSquads(ids, c) == 0)
            {
                cannot(c == SquadCommand::Board    ? "we have no vehicle to board"
                       : c == SquadCommand::GetOut ? "nobody here can get out"
                                                   : "that does not apply to us now");
                return true;
            }
            break;
        }
    }
    LogOrder(heard, o, places, reply.empty() ? outcome : outcome + ": " + reply);
    return true;
}
} // namespace

void Poll()
{
    if (!s_pending.waiting)
        return;
    std::string text, error;
    bool retried = false;
    if (!TakeModelAnswer(text, error, &retried))
        return;
    const Pending p = s_pending;
    s_pending = {};
    const Snapshot& snap = GetSnapshot();
    std::vector<std::string> places;
    for (const ObjectiveDef& d : snap.war.defs)
        places.push_back(d.name);
    std::string reply;
    const Order o = error.empty() ? ParseModelOrder(text, places, reply) : Order{};
    if (retried)
        LogOrder(p.heard, Order{}, places, "model thought instead of answering; asked again with reasoning off");
    if (reply.empty()) // no model answer: the phrase parser, as before
    {
        const std::string why = error.empty() ? std::string("no JSON in its answer") : error;
        LogOrder(p.heard, Order{}, places, "model: " + why + "; phrases instead");
        NpcChat::ShowModelError("Squad voice: the model did not answer (" + why.substr(0, 160) + ")");
        // A busy free model: said on the radio once, then the phrases do what they can (owner's 429s, 2026-10-28)
        const Order parsed = Parse(p.heard, places);
        if (!p.ship && !p.ids.empty() && parsed.verb == Verb::None && !parsed.styled() &&
            (why.find("429") != std::string::npos || why.find("rate") != std::string::npos || why.find("busy") != std::string::npos ||
             why.find("timed out") != std::string::npos || why.find("no answer came") != std::string::npos))
        {
            Answer(p.ids.front(), PlayerSide(), "Commander, " + Callsign(p.ids.front()) + " here. The net is busy, say again in a moment.");
            return;
        }
        if (p.ship)
            ExecuteShip(p.heard, Parse(p.heard, places), "");
        else
            Execute(p.heard, Parse(p.heard, places), p.ids, "");
        return;
    }
    if (p.ship)
        ExecuteShip(p.heard, o, reply);
    else
        Execute(p.heard, o, p.ids, reply);
}

int AddressedTo(const std::string& heard, const std::vector<std::pair<int, std::string>>& callsigns, bool& ship)
{
    const std::string w = Words(heard);
    int best = 0;
    size_t longest = 0;
    for (const auto& [id, callsign] : callsigns)
    {
        const std::string c = Words(callsign); // "X-ray" -> " x ray "
        if (c.size() > longest && w.find(c) != std::string::npos)
        {
            longest = c.size();
            best = id;
        }
    }
    ship = best == 0 && Has(w, {"warship", "battleship", "captain", "the ship", "new jersey", "kirov"});
    return best;
}

bool Heard(const std::string& heard)
{
    std::vector<int> ids = View::SelectedSquads();
    bool ship = View::Active() && ids.empty() && View::ShipSelected();
    // In first person: a squad called by its callsign answers on the radio and takes the order; the rest goes to NPC
    // chat as before (the player's own squad, HQ).
    if (!View::Active() && GetSnapshot().active)
    {
        std::vector<std::pair<int, std::string>> callsigns;
        ForEachGroup([&](const LiveGroup& g)
                     {
                         if (g.side == PlayerSide() && g.group && !g.playerLed)
                             callsigns.push_back({g.id, Callsign(g.id)});
                     });
        if (const int id = AddressedTo(heard, callsigns, ship); id > 0)
            ids = {id};
        ship = ship && Naval().alive;
    }
    else if (!View::Active())
        return false;
    if (ids.empty() && !ship)
        return false; // no squad selected or named: the words go to HQ / the player's own squad
    const Snapshot& snap = GetSnapshot();
    std::vector<std::string> places;
    for (const ObjectiveDef& d : snap.war.defs)
        places.push_back(d.name);
    // The tests: the model's whole path with a stand-in answer and no network (POSEIDON_MOCK_LLM).
    if (const char* mock = std::getenv("POSEIDON_MOCK_LLM"); mock && std::string(mock) == "1")
    {
        std::string reply;
        const Order o = ParseModelOrder(MockAnswer(heard, places), places, reply);
        return ship ? ExecuteShip(heard, o, reply) : Execute(heard, o, ids, reply);
    }
    // The model thinks what to say and do (ConquestVoiceLlm.cpp); Poll carries it out when it answers.
    std::string why;
    if (s_pending.waiting)
        LogOrder(s_pending.heard, Order{}, places, "superseded by newer words before the model answered");
    if (AskModel(heard, Situation(ids, ship), &why, places))
    {
        s_pending = {true, heard, ids, ship};
        return true;
    }
    const Order o = Parse(heard, places);
    LogOrder(heard, o, places, "model not asked: " + why);
    if (ship)
        return ExecuteShip(heard, o, "");
    // Small talk with no model to answer it is not met with "say again, give us a town" (owner, 2026-10-28: "I was
    // asking how his day was and it just went with the script"): it goes to NPC chat's own conversation.
    if (o.verb == Verb::None)
        return false;
    return Execute(heard, o, ids, "");
}
} // namespace Poseidon::Conquest::Voice
