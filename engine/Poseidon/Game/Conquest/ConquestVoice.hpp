// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Conquest by voice (owner, 2026-10-27: "a key as push to talk, so when I select a unit I can push to talk to
// that unit and they will reply and do what I tell them"). With squads selected in the commander view, what
// the talk key hears goes to them instead of to HQ: a few plain radio phrases ("attack Figari", "fall back",
// "hold fire", "report") become the same orders the command bar gives, and the squad leader answers on the
// radio. Without a selection the talk key talks to HQ as before.

#include <string>
#include <vector>

namespace Poseidon::Conquest::Voice
{
enum class Verb
{
    None,        // not understood
    Auto,        // a place and nothing else: attack it, or defend it when it is the side's own
    Attack,      // attack, assault, take, capture, clear
    Defend,      // defend, guard, secure, protect
    Move,        // move, go, head to: there, and hold
    SeekDestroy, // seek and destroy round a place
    Patrol,      // patrol round a place
    Stop,        // stop, halt, hold position
    Engage,      // open fire, weapons free
    HoldFire,    // hold fire, cease fire
    Board,       // mount up, get in
    GetOut,      // dismount, get out
    ToBase,      // fall back, retreat, return to base
    Report,      // report, status, sitrep
    PickUp,      // a helicopter: take the soldiers on foot below it aboard, lift off once all are in
};

struct Order
{
    Verb verb = Verb::None;
    int place = -1; // into `places`: the longest name the words contain
    // An attack from a side (owner, 2026-10-28: "attack from the north village X; you flank village X from the sides
    // as soon as the attack from the north starts"): the bearing it comes from (0 north, 90 east; -1 none), round
    // the flanks, and holding until another squad's attack has begun.
    float bearing = -1.0f;
    bool flank = false;
    bool waitForAttack = false;
    bool home = false; // "HQ", "base": the side's HQ, when no town is named
    int dest = -1;     // a pick-up: where to fly once everyone is aboard (into `places`)
    bool destHome = false;
    // How the squad does it, as NPC chat's dev-panel orders (owner, 2026-10-28: "like in the dev tools one should be
    // able to tell them to lie on the ground or whatever"): "" for unchanged.
    std::string stance;    // UP, MIDDLE, DOWN, AUTO
    std::string formation; // COLUMN, STAG COLUMN, WEDGE, ECH LEFT, ECH RIGHT, VEE, LINE
    std::string speed;     // LIMITED, NORMAL, FULL
    std::string behaviour; // CARELESS, SAFE, AWARE, COMBAT, STEALTH
    std::string combat;    // BLUE, GREEN, WHITE, YELLOW, RED
    bool styled() const { return !stance.empty() || !formation.empty() || !speed.empty() || !behaviour.empty() || !combat.empty(); }
    bool needsPlace() const
    {
        return (verb == Verb::Attack || verb == Verb::Defend || verb == Verb::Move || verb == Verb::SeekDestroy ||
                verb == Verb::Patrol || verb == Verb::Auto) &&
               !home;
    }
};

/// What `heard` (speech-to-text's words) tells a squad; `places` are the war's objective names.
Order Parse(const std::string& heard, const std::vector<std::string>& places);

/// Whom words spoken in first person are for (owner, 2026-10-28: "make it possible to talk to a squad in first person"):
/// the squad whose callsign they name ("Bravo, attack Figari", "alpha two"), the longest match among `callsigns`
/// (id, callsign); 0 when none. `ship` is set when they call the warship instead ("warship", "captain").
int AddressedTo(const std::string& heard, const std::vector<std::pair<int, std::string>>& callsigns, bool& ship);

/// The words as the language model took them (ConquestVoiceLlm.cpp): its JSON answer, `reply` what the squad leader
/// says. Places named "HQ" or "base" set `home`. Pure; an answer with no JSON object gives Verb::None and no reply.
Order ParseModelOrder(const std::string& text, const std::vector<std::string>& places, std::string& reply);
/// The system prompt for the selected squads' radio voice.
std::string ModelPrompt();

/// The model asked about `heard` (one at a time; newer words cancel older); false when no model is set up.
bool AskModel(const std::string& heard, const std::string& situation, std::string* why = nullptr,
              const std::vector<std::string>& places = {});
/// A stand-in for the model (POSEIDON_MOCK_LLM, the tests): the phrase parser's reading as the model's JSON, with a reply.
std::string MockAnswer(const std::string& heard, const std::vector<std::string>& places);
/// Its answer once it has come: the text, or why not in `error`.
bool TakeModelAnswer(std::string& text, std::string& error, bool* retried = nullptr);

/// Once a frame (the commander view): a model's answer to the last words, carried out and spoken.
void Poll();

/// NpcChat's heard-words hook: true when the words went to the selected squads (the commander view is open and
/// has a selection), false to let them go to HQ as before. Registered once by the commander view.
bool Heard(const std::string& heard);
} // namespace Poseidon::Conquest::Voice
