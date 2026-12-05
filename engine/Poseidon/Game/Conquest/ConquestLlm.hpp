// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Conquest's optional LLM commander, "Hybrid" mode (design notes §4.5).
//
// The model never moves a squad. Every few minutes, and soon after a capture, it reads a report of
// what its side KNOWS (never ground truth) and answers with priorities over the objectives, a
// posture and perhaps a purchase. The Standard commander folds those into its own planning and does
// every assignment and everything time-critical. A slow, failing or silly model therefore cannot
// stall the war: on a timeout, an error or an answer that does not parse, the Standard commander
// simply keeps going, as it always does.
//
// It talks through NPC chat's providers, keys and settings (Dev/NpcChat): the same LLM the player
// configured for talking to the squad. Requests run on a background thread; the game thread polls.

#include <string>
#include <utility>
#include <vector>

namespace Poseidon::Conquest::Llm
{
struct Advice
{
    std::vector<std::pair<std::string, float>> priorities; // objective name -> weight (-2 .. +3)
    std::string posture;                                   // "attack", "balanced" or "defend"
    std::string buy;                                       // a squad type the side should buy next, or ""
    std::string barrage;                                   // an objective whose known enemies the mortars should shell, or ""
    std::string reason;                                    // one sentence, for the war log and HQ
    std::string radio;                                     // the situation report HQ radios to the side's soldiers
    bool confirm = false;                                  // propose-and-veto: the model accepts the internal AI's proposal as it is
};

/// The commander's instructions and the JSON it must answer with.
std::string SystemPrompt();

/// Propose-and-veto (owner, 2026-11-10): the internal AI's decision is applied at once and shown to the model, which
/// confirms it or changes it. CONQUEST_LLM_PROPOSE=0 restores the old behaviour (the model decides from nothing).
bool ProposeEnabled();
/// The compact block appended to the report: the internal AI's proposal (one line per item) and how to answer
/// (CONFIRM, or a change in the usual JSON).
std::string ProposalBlock(const std::string& proposal);
/// How the answer to a proposal reads, for the war log: "confirm", "change", "malformed" or "timeout".
const char* VerdictName(bool answered, bool ok, const Advice& advice, const std::string& error);

/// Pure: read the model's answer (tolerates prose and ```json fences around the object). Objectives
/// and squad types not in the lists are dropped, weights clamped to -2..3, an unknown posture becomes
/// "balanced". False (with `error`) only when no JSON object is found or nothing usable is in it.
bool ParseAdvice(const std::string& text, const std::vector<std::string>& objectives,
                 const std::vector<std::string>& squadTypes, Advice& out, std::string& error);

/// Ask for advice for `side` with `report` (one request in flight per side; returns false when one
/// is already running or the LLM is not configured, with the reason in `why`).
bool Ask(int side, const std::string& report, const std::vector<std::string>& objectives,
         const std::vector<std::string>& squadTypes, std::string* why = nullptr, const std::string& model = std::string());
bool InFlight(int side);

struct Answer
{
    bool ok = false;
    Advice advice;
    std::string error;
    double seconds = 0.0; // how long the model took
    std::string note;     // the configured model could not chat; the provider's default answered instead
};
/// The finished answer for `side`, once (game thread).
bool TakeAnswer(int side, Answer& answer);

/// Abandon every request in flight (mission end, shutdown).
void CancelAll();

// Radio lines in the speaker's own words (owner, 2026-11-02: "not simply reading the script like 'commander alpha here
// we are under attack at x requesting support' but saying it in its own words, so that it is not as repetitive").
// The scripted line is what happened; the model only rewrites how it is said, and a line it got wrong, or did not
// answer in time, is said as scripted.

/// The rewriter's instructions; `recent` are lines said lately, whose wording it must not reuse.
std::string WordsPrompt(const std::string& speaker, const std::vector<std::string>& recent);
/// Pure: the model's answer as one line to speak, or "" when it is unusable (and `why`): empty, far longer than the
/// script, missing a name, number or the news the script has (sunk, taken, under attack, a request...), adding a name
/// the script does not have, or a near copy of a `recent` line.
std::string CleanWords(const std::string& answer, const std::string& script, const std::vector<std::string>& recent = {},
                       std::string* why = nullptr);
/// Ask for `script` in `speaker`'s own words (false, said by nobody, when the LLM is not configured or busy).
bool Reword(const std::string& speaker, int voiceSeed, const std::string& script, const std::string& model);
struct Words
{
    std::string speaker;
    int voiceSeed = 0;
    std::string text;      // the words to say: the model's, or the script when it failed
    std::string failure;   // why the script is said, or ""
    bool rateLimited = false; // the provider said 429 (counted for TakeRateNote, not logged one by one)
};
/// A finished line to say (game thread), oldest first.
bool TakeWords(Words& out);
/// At most every three minutes, when lines were said as scripted because the provider is rate-limiting: how many,
/// and what to do about it; "" otherwise.
std::string TakeRateNote();
} // namespace Poseidon::Conquest::Llm
