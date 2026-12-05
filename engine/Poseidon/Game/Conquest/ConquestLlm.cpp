// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's optional LLM commander: see ConquestLlm.hpp.
#include <Poseidon/Game/Conquest/ConquestLlm.hpp>

#include <Poseidon/Dev/NpcChat/NpcChatHttp.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatProviders.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSecrets.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSettings.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <atomic>
#include <cctype>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>

namespace Poseidon::Conquest::Llm
{
namespace
{
constexpr int Sides = 3;

struct Job
{
    std::atomic<bool> cancel{false};
    std::atomic<bool> done{false};
    Answer answer;
};

struct Slots
{
    std::mutex mutex;
    std::array<std::shared_ptr<Job>, Sides> jobs;
};

Slots& S()
{
    static Slots s;
    return s;
}

void MarkBusy(const std::string& model); // the provider is rate-limiting: the radio's rewording waits (below)

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// The name in `names` that `wanted` means (case-insensitive), or "".
std::string Match(const std::vector<std::string>& names, const std::string& wanted)
{
    const std::string w = Lower(wanted);
    for (const std::string& n : names)
        if (Lower(n) == w)
            return n;
    return std::string();
}
} // namespace

std::string SystemPrompt()
{
    return "You are the strategic commander of one side in a war for the towns of an island (Cold War, 1985). "
           "You see only what your side knows: the report lists the objectives, who holds them, what your side "
           "has seen of the enemy near each, your squads and your supplies. Your officers carry out the plan: "
           "you decide where the weight of the war goes.\n"
           "Answer with ONE JSON object and nothing else:\n"
           "{\"priorities\": [{\"objective\": \"<objective name>\", \"weight\": <-2..3>}],\n"
           " \"posture\": \"attack\" | \"balanced\" | \"defend\",\n"
           " \"buy\": \"<squad type name>\" or \"\",\n"
           " \"barrage\": \"<objective name>\" or \"\",\n"
           " \"radio\": \"<a situation report for your soldiers, 1-2 short sentences: what is happening and what "
           "you want from them>\",\n"
           " \"reason\": \"<one short sentence a radio operator could read out>\"}\n"
           "Weight 3 = the main effort, 1 = worth pushing, 0 = no opinion, -2 = leave it alone for now. Name only "
           "objectives and squad types from the report. You can only capture an objective next to one you hold; "
           "your HQ falls last. \"barrage\" calls the mortars on the enemy your side has seen at that objective (it "
           "costs supplies and needs an objective of yours in range; leave it empty to keep the supplies). Keep the "
           "reason short.";
}

bool ProposeEnabled()
{
    const char* v = std::getenv("CONQUEST_LLM_PROPOSE");
    return !(v && (v[0] == '0' || Lower(v) == "off" || Lower(v) == "false"));
}

std::string ProposalBlock(const std::string& proposal)
{
    return "\nYOUR STAFF'S PROPOSAL (already in force; it stands unless you answer in time):\n" + proposal +
           "Answer CONFIRM (alone, or {\"confirm\": true}) if it is sound, or the usual JSON with only what you want "
           "changed. Do not repeat the proposal.\n";
}

const char* VerdictName(bool answered, bool ok, const Advice& advice, const std::string& error)
{
    if (!answered)
        return "timeout";
    if (!ok)
        return error.find("JSON") != std::string::npos || error.find("names no known") != std::string::npos ? "malformed"
                                                                                                           : "timeout";
    return advice.confirm ? "confirm" : "change";
}

bool ParseAdvice(const std::string& text, const std::vector<std::string>& objectives,
                 const std::vector<std::string>& squadTypes, Advice& out, std::string& error)
{
    out = Advice();
    {
        // CONFIRM on its own, with no object: the model accepts the proposal.
        const std::string low = Lower(text);
        if (low.find("confirm") != std::string::npos && text.find('{') == std::string::npos &&
            low.find("change") == std::string::npos)
        {
            out.confirm = true;
            out.posture = "balanced";
            return true;
        }
    }
    const size_t first = text.find('{');
    const size_t last = text.rfind('}');
    if (first == std::string::npos || last == std::string::npos || last < first)
    {
        error = "the answer holds no JSON object";
        return false;
    }
    cJSON* root = cJSON_Parse(text.substr(first, last - first + 1).c_str());
    if (!root || !cJSON_IsObject(root))
    {
        cJSON_Delete(root);
        error = "the answer's JSON does not parse";
        return false;
    }
    if (const cJSON* list = cJSON_GetObjectItemCaseSensitive(root, "priorities"); cJSON_IsArray(list))
    {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, list)
        {
            const cJSON* name = cJSON_GetObjectItemCaseSensitive(item, "objective");
            const cJSON* weight = cJSON_GetObjectItemCaseSensitive(item, "weight");
            if (!cJSON_IsString(name) || !cJSON_IsNumber(weight))
                continue;
            const std::string known = Match(objectives, name->valuestring);
            if (known.empty())
                continue; // a town the model made up
            out.priorities.emplace_back(known, std::clamp(static_cast<float>(weight->valuedouble), -2.0f, 3.0f));
        }
    }
    if (const cJSON* posture = cJSON_GetObjectItemCaseSensitive(root, "posture"); cJSON_IsString(posture))
    {
        const std::string p = Lower(posture->valuestring);
        out.posture = (p == "attack" || p == "defend") ? p : "balanced";
    }
    if (const cJSON* buy = cJSON_GetObjectItemCaseSensitive(root, "buy"); cJSON_IsString(buy))
        out.buy = Match(squadTypes, buy->valuestring);
    if (const cJSON* barrage = cJSON_GetObjectItemCaseSensitive(root, "barrage"); cJSON_IsString(barrage))
        out.barrage = Match(objectives, barrage->valuestring);
    if (const cJSON* reason = cJSON_GetObjectItemCaseSensitive(root, "reason"); cJSON_IsString(reason))
        out.reason = std::string(reason->valuestring).substr(0, 240);
    if (const cJSON* radio = cJSON_GetObjectItemCaseSensitive(root, "radio"); cJSON_IsString(radio))
        out.radio = std::string(radio->valuestring).substr(0, 300);
    if (const cJSON* confirm = cJSON_GetObjectItemCaseSensitive(root, "confirm");
        cJSON_IsTrue(confirm) && out.priorities.empty() && out.buy.empty() && out.barrage.empty())
    {
        cJSON_Delete(root);
        out.confirm = true;
        out.posture = "balanced";
        return true;
    }
    cJSON_Delete(root);
    if (out.priorities.empty() && out.posture.empty() && out.buy.empty() && out.barrage.empty())
    {
        error = "the answer names no known objective, posture or squad type";
        return false;
    }
    if (out.posture.empty())
        out.posture = "balanced";
    return true;
}

bool Ask(int side, const std::string& report, const std::vector<std::string>& objectives,
         const std::vector<std::string>& squadTypes, std::string* why, const std::string& model)
{
    if (side < 0 || side >= Sides)
        return false;
    if (std::getenv("POSEIDON_NO_LLM"))
    {
        if (why)
            *why = "language models are off (POSEIDON_NO_LLM, the test runs)";
        return false;
    }
    NpcChat::LoadRememberedKeys(); // nothing else may have read them yet
    NpcChat::Settings settings = NpcChat::CurrentSettings(); // a copy for the worker
    if (!model.empty())
        settings.llmModel = model; // this side's own model
    const std::string key = NpcChat::GetKey(NpcChat::LlmKeySlot(settings.llm));
    if (key.empty() && settings.llm != NpcChat::LlmProvider::Ollama && settings.llm != NpcChat::LlmProvider::Custom)
    {
        if (why)
            *why = std::string("no API key for ") + NpcChat::LlmProviderName(settings.llm);
        return false;
    }
    auto job = std::make_shared<Job>();
    {
        std::lock_guard lock(S().mutex);
        if (S().jobs[side] && !S().jobs[side]->done)
        {
            if (why)
                *why = "a request is already in flight";
            return false;
        }
        S().jobs[side] = job;
    }
    std::thread(
        [job, settings, key, report, objectives, squadTypes]()
        {
            const auto t0 = std::chrono::steady_clock::now();
            Answer answer;
            // A model that cannot chat (a live / realtime voice model, picked from the list) is never asked:
            // the provider's default model commands instead, and the war log says so.
            NpcChat::Settings use = settings;
            const std::string chosen = settings.EffectiveLlmModel();
            if (!chosen.empty() && !NpcChat::IsChatModelId(chosen))
            {
                use.llmModel.clear();
                answer.note = "the model " + chosen + " cannot chat; " + use.EffectiveLlmModel() + " commands instead";
            }
            const auto post = [&](const NpcChat::Settings& s)
            {
                NpcChat::HttpRequest request = NpcChat::BuildLlmRequest(s, key, SystemPrompt(), {{"user", report}});
                request.timeoutSeconds = std::max(10, s.requestTimeoutSeconds);
                return NpcChat::PostLlm(s.llm, request, &job->cancel); // (a thinking model's empty answer: once more without)
            };
            NpcChat::HttpResponse response = post(use);
            // The provider refused the model itself (unknown, retired, or not for chat): once more with
            // its default model, rather than an LLM commander that never answers.
            const bool modelRefused =
                (response.status == 400 || response.status == 404) && !use.llmModel.empty() &&
                (response.body.find("model") != std::string::npos || response.body.find("Model") != std::string::npos);
            if (modelRefused)
            {
                const std::string refused = use.EffectiveLlmModel();
                use.llmModel.clear();
                response = post(use);
                answer.note = "the model " + refused + " was refused; " + use.EffectiveLlmModel() + " commands instead";
            }
            if (NpcChat::IsBusy(response))
                MarkBusy(use.EffectiveLlmModel());
            if (!response.Ok())
                answer.error = NpcChat::DescribeHttpFailure(NpcChat::LlmProviderName(settings.llm), response);
            else
            {
                std::string text, error;
                if (!NpcChat::ParseLlmResponse(settings.llm, response.body, text, error))
                    answer.error = error.empty() ? std::string("the provider's answer could not be read") : error;
                else if (!ParseAdvice(text, objectives, squadTypes, answer.advice, error))
                    answer.error = error;
                else
                    answer.ok = true;
            }
            // One line for the war log: transport errors arrive with a trailing newline.
            std::replace(answer.error.begin(), answer.error.end(), '\n', ' ');
            std::replace(answer.error.begin(), answer.error.end(), '\r', ' ');
            while (!answer.error.empty() && answer.error.back() == ' ')
                answer.error.pop_back();
            answer.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            job->answer = std::move(answer);
            job->done = true;
        })
        .detach();
    return true;
}

bool InFlight(int side)
{
    if (side < 0 || side >= Sides)
        return false;
    std::lock_guard lock(S().mutex);
    return S().jobs[side] && !S().jobs[side]->done;
}

bool TakeAnswer(int side, Answer& answer)
{
    if (side < 0 || side >= Sides)
        return false;
    std::lock_guard lock(S().mutex);
    std::shared_ptr<Job>& job = S().jobs[side];
    if (!job || !job->done)
        return false;
    answer = job->answer;
    job.reset();
    return true;
}

void CancelAll()
{
    std::lock_guard lock(S().mutex);
    for (std::shared_ptr<Job>& job : S().jobs)
        if (job)
        {
            job->cancel = true;
            job.reset(); // the worker keeps its own reference and finishes into nothing
        }
}

namespace
{
constexpr size_t WordsInFlight = 3; // more lines than this waiting on the model: the next is said as scripted
constexpr size_t WordsRemembered = 8;
constexpr double WordsDeadline = 12.0; // seconds: a report said later than this is worth less than one said plainly now
constexpr double BusyPause = 20.0;     // seconds the rewording leaves a rate-limiting provider to the commanders
constexpr double RateNoteEvery = 180.0;

struct WordsJob
{
    Words words;
    std::string script;
    std::atomic<bool> done{false};
    double asked = 0.0; // Clock()
};

struct WordsState
{
    std::mutex mutex;
    std::vector<std::shared_ptr<WordsJob>> jobs; // in the order asked: said in that order
    std::vector<std::string> recent;             // lines the model said lately
    double busyUntil = -1.0e9;                   // the provider said 429: no rewording until then (Clock)
    std::string busyModel;
    int rateFallbacks = 0;                       // lines said as scripted for it since the last note
    double lastNote = -1.0e9;
};

double Clock()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

WordsState& W()
{
    static WordsState w;
    return w;
}

void MarkBusy(const std::string& model)
{
    std::lock_guard lock(W().mutex);
    W().busyUntil = Clock() + BusyPause;
    W().busyModel = model;
}

// Names and numbers a line must keep: the words with a capital that do not open a sentence ("Figari", "Alpha"), and
// every number.
std::vector<std::string> Facts(const std::string& script)
{
    std::vector<std::string> out;
    bool opens = true;
    std::string word;
    const auto flush = [&]()
    {
        if (!word.empty())
        {
            const bool number = std::isdigit(static_cast<unsigned char>(word[0])) != 0;
            const bool name = std::isupper(static_cast<unsigned char>(word[0])) != 0 && !opens && word != "I";
            if (number || name)
                out.push_back(word);
            opens = false;
        }
        word.clear();
    };
    for (const char c : script)
    {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '-')
            word += c;
        else
        {
            flush();
            if (c == '.' || c == '!' || c == '?' || c == ':')
                opens = true;
        }
    }
    flush();
    return out;
}
// What a line is about, by kinds of news: a line that says one of these must still say it, in these words or
// others of its group ("Requesting support" may become "need backup", never "on station").
const std::vector<std::vector<std::string>>& NewsWords()
{
    static const std::vector<std::vector<std::string>> groups = {
        {"sunk", "sinking", "sank", "going down", "gone down", "went down"},
        {"lost", "gone", "fallen"},
        {"won", "victory"},
        {"taken", "captured", "secured", "ours"},
        {"hold", "holding", "defend"},
        {"stuck", "nowhere", "blocked", "bogged", "no progress", "can't get", "cannot get"},
        {"under attack", "under fire", "fire", "contact", "engag", "hit", "attacked", "ambush"},
        {"firing", "fire", "rounds", "shells", "splash"},
        {"wiped out", "destroyed", "killed", "dead", "down", "lost", "casualt"},
        {"reloading", "reload"},
        {"support", "backup", "help", "reinforce", "assist"},
        {"advise", "orders", "instructions", "guidance"},
        {"waiting", "standing by", "stand by", "idle"},
        {"on station", "in position"},
    };
    return groups;
}

// `text` (lower case) has `word` starting a word.
bool HasWord(const std::string& text, const std::string& word)
{
    for (size_t at = text.find(word); at != std::string::npos; at = text.find(word, at + 1))
        if (at == 0 || !std::isalpha(static_cast<unsigned char>(text[at - 1])))
            return true;
    return false;
}

// Capitalised words a radio line may add without adding a fact.
bool RadioWord(const std::string& word)
{
    static const std::vector<std::string> words = {"commander", "hq", "command", "base", "over", "out", "roger", "copy",
                                                   "sir", "wilco", "affirmative", "negative", "break", "ok", "okay", "i",
                                                   "all", "units", "repeat", "say", "again"};
    return std::find(words.begin(), words.end(), Lower(word)) != words.end();
}

// The words of a line that are 3 letters or more, lower case, for comparing two lines.
std::vector<std::string> ContentWords(const std::string& line)
{
    std::vector<std::string> out;
    std::string word;
    for (const char c : line + " ")
        if (std::isalnum(static_cast<unsigned char>(c)))
            word += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        else
        {
            if (word.size() >= 3 && std::find(out.begin(), out.end(), word) == out.end())
                out.push_back(word);
            word.clear();
        }
    return out;
}

// How much of two lines' wording is the same: shared words over all words (0..1).
float Overlap(const std::string& a, const std::string& b)
{
    const std::vector<std::string> wa = ContentWords(a), wb = ContentWords(b);
    if (wa.empty() || wb.empty())
        return 0.0f;
    size_t shared = 0;
    for (const std::string& w : wa)
        shared += std::find(wb.begin(), wb.end(), w) != wb.end() ? 1 : 0;
    return static_cast<float>(shared) / static_cast<float>(wa.size() + wb.size() - shared);
}

// The first two words of a line: how it opens.
std::string Opening(const std::string& line)
{
    std::string out;
    int words = 0;
    bool in = false;
    for (const char c : line)
    {
        const bool letter = std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '\'';
        if (!letter && in && ++words == 2)
            break;
        in = letter;
        if (letter || (!out.empty() && c == ' '))
            out += c;
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}
} // namespace

// Lines said lately are never shown in full: a small model copied them instead of the line it was given ("All units,
// our warship is sunk." came back as "... our Iowa-class battleship, is on station", 2026-11-02). Only how they
// opened is passed, as openings to avoid.
std::string WordsPrompt(const std::string& speaker, const std::vector<std::string>& recent)
{
    std::string p = "You are " + speaker +
                    " on a military field radio in a Cold War battle on a small island. You get the line you must "
                    "say. Say THAT line in your own words, as a soldier would on the radio: short (one or two "
                    "sentences), plain spoken English. Keep every fact: every place name, callsign, number and "
                    "request stays, and add nothing that is not in the line -- no other unit, ship or place. Answer "
                    "with the spoken words only -- no quotes, no stage directions, no speaker name in front.";
    std::vector<std::string> openings;
    for (const std::string& line : recent)
        if (const std::string o = Opening(line); !o.empty() && std::find(openings.begin(), openings.end(), o) == openings.end())
            openings.push_back(o);
    if (!openings.empty())
    {
        p += " Do not open with any of these:";
        for (size_t i = 0; i < openings.size(); i++)
            p += (i ? ", \"" : " \"") + openings[i] + "\"";
        p += ".";
    }
    return p;
}

std::string CleanWords(const std::string& answer, const std::string& script, const std::vector<std::string>& recent,
                       std::string* why)
{
    const auto refuse = [&](const std::string& reason)
    {
        if (why)
            *why = reason;
        return std::string();
    };
    std::string line = answer.substr(0, answer.find('\n'));
    const auto trim = [](std::string& t)
    {
        while (!t.empty() && (std::isspace(static_cast<unsigned char>(t.back())) || t.back() == '"'))
            t.pop_back();
        size_t a = 0;
        while (a < t.size() && (std::isspace(static_cast<unsigned char>(t[a])) || t[a] == '"'))
            a++;
        t.erase(0, a);
    };
    trim(line);
    if (line.empty())
        return refuse("an empty answer");
    if (line.size() > script.size() * 2 + 80)
        return refuse("a speech, not a radio line");
    const std::string lower = Lower(line), scriptLower = Lower(script);
    for (const std::string& fact : Facts(script))
        if (lower.find(Lower(fact)) == std::string::npos)
            return refuse("it lost \"" + fact + "\"");
    for (const std::vector<std::string>& group : NewsWords())
    {
        const bool said = std::any_of(group.begin(), group.end(), [&](const std::string& w) { return HasWord(scriptLower, w); });
        if (said && std::none_of(group.begin(), group.end(), [&](const std::string& w) { return HasWord(lower, w); }))
            return refuse("it lost what the line was about (\"" + group.front() + "\")");
    }
    for (const std::string& name : Facts(line))
        if (!RadioWord(name) && scriptLower.find(Lower(name)) == std::string::npos &&
            !std::isdigit(static_cast<unsigned char>(name[0])))
            return refuse("it added \"" + name + "\", which the line does not have");
    for (const std::string& said : recent)
        if (Overlap(line, said) >= 0.6f)
            return refuse("a near copy of a line said lately");
    return line;
}

bool Reword(const std::string& speaker, int voiceSeed, const std::string& script, const std::string& model)
{
    if (std::getenv("POSEIDON_NO_LLM"))
        return false;
    NpcChat::LoadRememberedKeys();
    NpcChat::Settings settings = NpcChat::CurrentSettings();
    if (!model.empty())
        settings.llmModel = model;
    if (const std::string chosen = settings.EffectiveLlmModel(); !chosen.empty() && !NpcChat::IsChatModelId(chosen))
        settings.llmModel.clear(); // a voice-only model cannot chat: the provider's default speaks
    const std::string key = NpcChat::GetKey(NpcChat::LlmKeySlot(settings.llm));
    if (key.empty() && settings.llm != NpcChat::LlmProvider::Ollama && settings.llm != NpcChat::LlmProvider::Custom)
        return false;
    // The commanders go first (2026-11-02: both shared one free model's rate limit, and 10 of 15 commander requests
    // got 429): no rewording while one is asking, nor for a while after the provider said it is rate-limiting.
    for (int side = 0; side < Sides; side++)
        if (InFlight(side))
            return false;
    auto job = std::make_shared<WordsJob>();
    job->words = {speaker, voiceSeed, script, std::string()};
    job->script = script;
    job->asked = Clock();
    std::vector<std::string> recent;
    {
        std::lock_guard lock(W().mutex);
        if (Clock() < W().busyUntil)
        {
            W().rateFallbacks++;
            return false;
        }
        if (W().jobs.size() >= WordsInFlight)
            return false;
        W().jobs.push_back(job);
        recent = W().recent;
    }
    std::thread(
        [job, settings, key, recent]()
        {
            NpcChat::HttpRequest request =
                NpcChat::BuildLlmRequest(settings, key, WordsPrompt(job->words.speaker, recent), {{"user", job->script}});
            request.timeoutSeconds = static_cast<long>(WordsDeadline);
            const NpcChat::HttpResponse response = NpcChat::PostLlm(settings.llm, request, nullptr, nullptr, WordsDeadline);
            std::string text, error, why;
            if (NpcChat::IsBusy(response))
            {
                MarkBusy(settings.EffectiveLlmModel());
                job->words.rateLimited = true;
            }
            if (!response.Ok())
                job->words.failure = NpcChat::DescribeHttpFailure(NpcChat::LlmProviderName(settings.llm), response);
            else if (!NpcChat::ParseLlmResponse(settings.llm, response.body, text, error))
                job->words.failure = error.empty() ? std::string("the answer could not be read") : error;
            else if (std::string words = CleanWords(text, job->script, recent, &why); words.empty())
                job->words.failure = "the model's answer was refused, " + why + ": \"" + text.substr(0, 160) + "\"";
            else
                job->words.text = std::move(words);
            std::replace(job->words.failure.begin(), job->words.failure.end(), '\n', ' ');
            job->done = true;
        })
        .detach();
    return true;
}

bool TakeWords(Words& out)
{
    std::lock_guard lock(W().mutex);
    if (W().jobs.empty())
        return false;
    const std::shared_ptr<WordsJob>& job = W().jobs.front();
    if (!job->done)
    {
        // In the order asked, so a reply never overtakes the report before it -- but a request that hangs past its
        // deadline holds nothing up: its line is said as scripted, and whatever the model says later is dropped.
        if (Clock() - job->asked < WordsDeadline + 3.0)
            return false;
        out = Words{job->words.speaker, job->words.voiceSeed, job->script, "the model did not answer in time", false};
    }
    else
        out = job->words;
    W().jobs.erase(W().jobs.begin());
    if (out.rateLimited)
        W().rateFallbacks++;
    if (out.failure.empty())
    {
        W().recent.push_back(out.text);
        if (W().recent.size() > WordsRemembered)
            W().recent.erase(W().recent.begin());
    }
    return true;
}

std::string TakeRateNote()
{
    std::lock_guard lock(W().mutex);
    const double now = Clock();
    if (W().rateFallbacks == 0 || now - W().lastNote < RateNoteEvery)
        return std::string();
    const std::string note = std::to_string(W().rateFallbacks) + " radio line(s) said as scripted: " +
                             (W().busyModel.empty() ? std::string("the model") : W().busyModel) +
                             " is rate-limiting (HTTP 429). Pick another model in the AI & voice panel, or add your own "
                             "provider key on OpenRouter (Settings, Integrations) for a rate limit of your own.";
    W().rateFallbacks = 0;
    W().lastNote = now;
    return note;
}
} // namespace Poseidon::Conquest::Llm
