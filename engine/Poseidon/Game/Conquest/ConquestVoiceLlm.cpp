// SPDX-License-Identifier: GPL-3.0-or-later
// The selected squads' radio voice by the language model (owner, 2026-10-28: "they always say the same thing, are
// you sure the LLM is working? the LLM should think what to say and not go only by script"). What the talk key hears
// goes to the model with the squads' situation; it answers in the squad leader's own words and picks the order
// that carries out the commander's (ParseModelOrder). The phrase parser (Parse) stays as the fallback: no model set
// up, or none answering.
#include <Poseidon/Game/Conquest/ConquestVoice.hpp>

#include <Poseidon/Dev/NpcChat/NpcChatHttp.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatProviders.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSecrets.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSettings.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cctype>
#include <memory>
#include <mutex>
#include <thread>

namespace Poseidon::Conquest::Voice
{
namespace
{
struct Job
{
    std::atomic<bool> done{false};
    std::atomic<bool> cancel{false};
    std::string text, error;
    bool retried = false; // the model thought instead of answering: asked again with reasoning off
};
std::mutex s_mutex;
std::shared_ptr<Job> s_job;

std::string Lower(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Field(const cJSON* root, const char* name)
{
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(root, name);
    return cJSON_IsString(item) && item->valuestring ? std::string(item->valuestring) : std::string();
}

// A town by name (any case, "St." for "Saint"), -1 when none; "HQ" / "base" / "home" set `home`.
int Place(const std::string& name, const std::vector<std::string>& places, bool& home)
{
    const std::string n = Lower(name);
    if (n.empty())
        return -1;
    if (n == "hq" || n == "base" || n == "home" || n.find("headquarters") != std::string::npos || n.find("our hq") != std::string::npos)
    {
        home = true;
        return -1;
    }
    for (size_t i = 0; i < places.size(); i++)
        if (Lower(places[i]) == n)
            return static_cast<int>(i);
    for (size_t i = 0; i < places.size(); i++) // "Isle off Morton (10 ha)" for "isle off morton"
        if (Lower(places[i]).find(n) == 0 || n.find(Lower(places[i])) != std::string::npos)
            return static_cast<int>(i);
    return -1;
}
} // namespace

std::string ModelPrompt()
{
    return "You are the radio voice of the squad (or squads) the commander has selected in a Cold War war game "
           "(1985, the island of Malden). He talks to you by radio. Answer as the squad's leader: one or two short "
           "sentences in military radio style, addressing him as Commander or sir. Use your own words every time and "
           "speak to what he actually said and to your situation (given below). If you cannot do what he asks, say why "
           "and ask for orders.\n"
           "Then choose the order that carries out his words. Reply with ONE JSON object and nothing else:\n"
           "{\"reply\": \"what you say on the radio\", \"order\": \"attack|defend|move|seek|patrol|stop|engage|holdfire|"
           "board|getout|tobase|pickup|none\", \"place\": \"a town from the list, or HQ, or empty\", \"dest\": \"a town or "
           "HQ or empty\", \"from\": \"north|north east|east|south east|south|south west|west|north west or empty\", "
           "\"flank\": false, \"wait\": false, \"stance\": \"\", \"formation\": \"\", \"speed\": \"\", \"behaviour\": \"\", "
           "\"combat\": \"\"}\n"
           "Orders: attack/defend/move/seek/patrol need a place (move: go there and hold). stop: hold where you are. "
           "engage: weapons free. holdfire: fire only when fired upon. board: the squad gets into its own vehicles. "
           "getout: dismount (a helicopter lands for its passengers). tobase: fall back to the nearest town we hold "
           "(for the HQ itself use move with place HQ). pickup: a helicopter lands where it is and takes the soldiers "
           "on foot near it aboard, and does not take off until every one of them is in; dest is where it then flies. "
           "from/flank/wait: an attack from that side, round the flanks, or holding until another squad's attack "
           "starts. none: just talking, a question, or a report (answer it from the situation). Never invent a town "
           "that is not in the list.\n"
           "How they do it, with any order or alone (empty: unchanged): stance UP|MIDDLE|DOWN|AUTO (\"get down\", \"go "
           "prone\", \"lie on the ground\" = DOWN; \"crouch\" = MIDDLE; \"stand up\" = UP); formation COLUMN|STAG COLUMN|"
           "WEDGE|ECH LEFT|ECH RIGHT|VEE|LINE; speed LIMITED|NORMAL|FULL; behaviour CARELESS|SAFE|AWARE|COMBAT|STEALTH; "
           "combat BLUE (never fire)|GREEN (hold fire)|WHITE|YELLOW (fire at will)|RED. Improvise with these for anything "
           "else he asks of the men.";
}

Order ParseModelOrder(const std::string& text, const std::vector<std::string>& places, std::string& reply)
{
    Order o;
    reply.clear();
    const size_t a = text.find('{'), b = text.rfind('}');
    if (a == std::string::npos || b == std::string::npos || b < a)
        return o;
    cJSON* root = cJSON_Parse(text.substr(a, b - a + 1).c_str());
    if (!root)
        return o;
    reply = Field(root, "reply");
    const std::string verb = Lower(Field(root, "order"));
    static const std::pair<const char*, Verb> verbs[] = {
        {"attack", Verb::Attack},    {"defend", Verb::Defend},     {"move", Verb::Move},     {"seek", Verb::SeekDestroy},
        {"patrol", Verb::Patrol},    {"stop", Verb::Stop},         {"engage", Verb::Engage}, {"holdfire", Verb::HoldFire},
        {"board", Verb::Board},      {"getout", Verb::GetOut},     {"tobase", Verb::ToBase}, {"pickup", Verb::PickUp},
        {"report", Verb::Report}};
    for (const auto& [name, v] : verbs)
        if (verb == name)
            o.verb = v;
    o.place = Place(Field(root, "place"), places, o.home);
    o.dest = Place(Field(root, "dest"), places, o.destHome);
    static const std::pair<const char*, float> compass[] = {{"north east", 45.0f}, {"north west", 315.0f}, {"south east", 135.0f},
                                                            {"south west", 225.0f}, {"northeast", 45.0f}, {"northwest", 315.0f},
                                                            {"southeast", 135.0f},  {"southwest", 225.0f}, {"north", 0.0f},
                                                            {"east", 90.0f},        {"south", 180.0f},     {"west", 270.0f}};
    const std::string from = Lower(Field(root, "from"));
    for (const auto& [name, bearing] : compass)
        if (from == name)
        {
            o.bearing = bearing;
            break;
        }
    // how: each from its list, else unchanged
    const auto pick = [&](const char* field, std::initializer_list<const char*> allowed)
    {
        std::string v = Field(root, field);
        for (char& c : v)
            c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        for (const char* a : allowed)
            if (v == a)
                return v;
        return std::string();
    };
    o.stance = pick("stance", {"UP", "MIDDLE", "DOWN", "AUTO"});
    o.formation = pick("formation", {"COLUMN", "STAG COLUMN", "WEDGE", "ECH LEFT", "ECH RIGHT", "VEE", "LINE"});
    o.speed = pick("speed", {"LIMITED", "NORMAL", "FULL"});
    o.behaviour = pick("behaviour", {"CARELESS", "SAFE", "AWARE", "COMBAT", "STEALTH"});
    o.combat = pick("combat", {"BLUE", "GREEN", "WHITE", "YELLOW", "RED"});
    o.flank = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "flank"));
    o.waitForAttack = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(root, "wait"));
    // a place-needing order without one is only talk: the reply asks
    if (o.needsPlace() && o.place < 0)
        o.verb = Verb::None;
    cJSON_Delete(root);
    return o;
}

std::string MockAnswer(const std::string& heard, const std::vector<std::string>& places)
{
    const Order o = Parse(heard, places);
    static const char* names[] = {"none", "attack", "attack", "defend", "move", "seek", "patrol", "stop", "engage",
                                  "holdfire", "board", "getout", "tobase", "report", "pickup"};
    const auto place = [&](int i, bool home) { return home ? std::string("HQ") : i >= 0 && i < static_cast<int>(places.size()) ? places[i] : std::string(); };
    static const std::pair<float, const char*> compass[] = {{0.0f, "north"}, {45.0f, "north east"}, {90.0f, "east"}, {135.0f, "south east"},
                                                            {180.0f, "south"}, {225.0f, "south west"}, {270.0f, "west"}, {315.0f, "north west"}};
    std::string from;
    for (const auto& [bearing, name] : compass)
        if (o.bearing == bearing)
            from = name;
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "reply", o.verb == Verb::None ? ("Mock: doing fine, sir. You said: " + heard).c_str()
                                                                : (std::string("Mock: copy, ") + names[static_cast<int>(o.verb)] + ".").c_str());
    cJSON_AddStringToObject(root, "order", names[static_cast<int>(o.verb)]);
    cJSON_AddStringToObject(root, "place", place(o.place, o.home).c_str());
    cJSON_AddStringToObject(root, "dest", place(o.dest, o.destHome).c_str());
    cJSON_AddStringToObject(root, "from", from.c_str());
    cJSON_AddBoolToObject(root, "flank", o.flank);
    cJSON_AddBoolToObject(root, "wait", o.waitForAttack);
    cJSON_AddStringToObject(root, "stance", o.stance.c_str());
    char* text = cJSON_PrintUnformatted(root);
    std::string out = text ? text : "";
    cJSON_free(text);
    cJSON_Delete(root);
    return out;
}

bool AskModel(const std::string& heard, const std::string& situation, std::string* why, const std::vector<std::string>& places)
{
    // The tests' thinking model (POSEIDON_MOCK_LLM=reasoning): an answer that is all reasoning and no reply, then the
    // second try's reply -- the owner's free Nemotron, without a network.
    // A model that thinks even with reasoning off (POSEIDON_MOCK_LLM=stubborn): both tries all reasoning, no reply.
    if (const char* mock = std::getenv("POSEIDON_MOCK_LLM"); mock && std::string(mock) == "stubborn")
    {
        auto job = std::make_shared<Job>();
        job->retried = true;
        job->error = "the model used its whole token budget thinking and wrote no reply, twice";
        job->done = true;
        std::lock_guard lock(s_mutex);
        s_job = job;
        return true;
    }
    if (const char* mock = std::getenv("POSEIDON_MOCK_LLM"); mock && std::string(mock) == "reasoning")
    {
        auto job = std::make_shared<Job>();
        const std::string first =
            R"({"choices":[{"message":{"content":null,"reasoning":"The commander asks about my day..."},"finish_reason":"length"}]})";
        if (NpcChat::LlmThoughtInstead(first))
        {
            job->retried = true;
            job->text = MockAnswer(heard, places);
        }
        else
            job->error = "the mock's thinking answer was not seen as one";
        job->done = true;
        std::lock_guard lock(s_mutex);
        s_job = job;
        return true;
    }
    if (std::getenv("POSEIDON_NO_LLM"))
    {
        if (why)
            *why = "language models are off (POSEIDON_NO_LLM)";
        return false; // the test runs: never the owner's key
    }
    // The remembered keys first: nothing else may have read them yet (the owner's first words of a war went to
    // the phrases, 2026-10-28, until the panel's check loaded the key two minutes later).
    NpcChat::LoadRememberedKeys();
    NpcChat::Settings settings = NpcChat::CurrentSettings();
    const std::string key = NpcChat::GetKey(NpcChat::LlmKeySlot(settings.llm));
    if (key.empty() && settings.llm != NpcChat::LlmProvider::Ollama && settings.llm != NpcChat::LlmProvider::Custom)
    {
        if (why)
            *why = std::string("no API key for ") + NpcChat::LlmProviderName(settings.llm);
        return false;
    }
    if (!NpcChat::IsChatModelId(settings.EffectiveLlmModel()))
        settings.llmModel.clear();
    auto job = std::make_shared<Job>();
    {
        std::lock_guard lock(s_mutex);
        if (s_job && !s_job->done)
            s_job->cancel = true; // newer words win
        s_job = job;
    }
    const std::string user = situation + "\nThe commander says: \"" + heard + "\"";
    std::thread(
        [job, settings, key, user]()
        {
            NpcChat::HttpRequest request = NpcChat::BuildLlmRequest(settings, key, ModelPrompt(), {{"user", user}});
            request.timeoutSeconds = std::max(10, settings.requestTimeoutSeconds); // the panel's "Answer timeout": free models queue
            bool retried = false;
            const NpcChat::HttpResponse response = NpcChat::PostLlm(settings.llm, request, &job->cancel, &retried);
            job->retried = retried;
            std::string text, error;
            if (!response.Ok())
                job->error = NpcChat::DescribeHttpFailure(NpcChat::LlmProviderName(settings.llm), response);
            else if (!NpcChat::ParseLlmResponse(settings.llm, response.body, text, error))
                job->error = error.empty() ? std::string("unreadable answer") : error;
            else
                job->text = text;
            job->done = true;
        })
        .detach();
    return true;
}

bool TakeModelAnswer(std::string& text, std::string& error, bool* retried)
{
    std::lock_guard lock(s_mutex);
    if (!s_job || !s_job->done)
        return false;
    text = s_job->text;
    error = s_job->error;
    if (retried)
        *retried = s_job->retried;
    s_job.reset();
    return true;
}
} // namespace Poseidon::Conquest::Voice
