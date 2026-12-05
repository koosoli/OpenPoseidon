// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstdlib>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <Poseidon/Dev/NpcChat/NpcChatReply.hpp>
#include <Poseidon/Game/Conquest/ConquestLlm.hpp>

using namespace Poseidon::Conquest;

namespace
{
// _putenv_s is Windows-only; the Linux build stopped on it.
void SetTestEnv(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value);
#else
    setenv(name, value, 1);
#endif
}

const std::vector<std::string> Towns{"Morton", "Figari", "Montignac", "Airfield"};
const std::vector<std::string> Squads{"Rifle squad", "Tank"};
} // namespace

TEST_CASE("LLM commander: a well-formed answer becomes priorities, posture and a purchase", "[conquest][llm]")
{
    Llm::Advice advice;
    std::string error;
    const std::string text = R"({"priorities": [{"objective": "Figari", "weight": 3}, {"objective": "montignac", "weight": -1}],
        "posture": "attack", "buy": "tank", "barrage": "figari", "reason": "Figari first, it opens the road north.",
        "radio": "We hold Morton and push north. Alpha, Bravo: Figari."})";
    REQUIRE(Llm::ParseAdvice(text, Towns, Squads, advice, error));
    REQUIRE(advice.priorities.size() == 2);
    CHECK(advice.priorities[0].first == "Figari");
    CHECK(advice.priorities[0].second == Catch::Approx(3.0f));
    CHECK(advice.priorities[1].first == "Montignac"); // matched without regard to case
    CHECK(advice.posture == "attack");
    CHECK(advice.buy == "Tank");
    CHECK(advice.barrage == "Figari"); // the mortars, on a town the report named
    CHECK(advice.reason == "Figari first, it opens the road north.");
    CHECK(advice.radio == "We hold Morton and push north. Alpha, Bravo: Figari.");
}

TEST_CASE("LLM commander: prose and fences round the JSON are tolerated", "[conquest][llm]")
{
    Llm::Advice advice;
    std::string error;
    const std::string text = "Here is my plan:\n```json\n{\"priorities\": [{\"objective\": \"Morton\", \"weight\": 1}],"
                             " \"posture\": \"defend\"}\n```\nGood luck.";
    REQUIRE(Llm::ParseAdvice(text, Towns, Squads, advice, error));
    CHECK(advice.posture == "defend");
    REQUIRE(advice.priorities.size() == 1);
    CHECK(advice.buy.empty());
}

TEST_CASE("LLM commander: invented towns, wild weights and odd postures are cleaned up", "[conquest][llm]")
{
    Llm::Advice advice;
    std::string error;
    const std::string text = R"({"priorities": [{"objective": "Paris", "weight": 3}, {"objective": "Airfield", "weight": 99}],
        "posture": "blitzkrieg", "buy": "Battleship"})";
    REQUIRE(Llm::ParseAdvice(text, Towns, Squads, advice, error));
    REQUIRE(advice.priorities.size() == 1); // Paris dropped
    CHECK(advice.priorities[0].second == Catch::Approx(3.0f)); // clamped
    CHECK(advice.posture == "balanced");
    CHECK(advice.buy.empty());
}

TEST_CASE("LLM commander: an answer with nothing usable is a failure, so the standard commander carries on",
          "[conquest][llm]")
{
    Llm::Advice advice;
    std::string error;
    CHECK_FALSE(Llm::ParseAdvice("I would attack the nearest town.", Towns, Squads, advice, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(Llm::ParseAdvice("{\"priorities\": [", Towns, Squads, advice, error)); // truncated
    CHECK_FALSE(Llm::ParseAdvice(R"({"priorities": [{"objective": "Paris", "weight": 2}]})", Towns, Squads, advice, error));
    CHECK_FALSE(Llm::ParseAdvice("", Towns, Squads, advice, error));
}

TEST_CASE("NPC chat: a request to HQ for a main effort parses as a priority order", "[conquest][llm]")
{
    using namespace Poseidon::NpcChat;
    Reply reply;
    REQUIRE(ParseReply(R"({"say": [{"speaker": "HQ", "text": "Understood, Figari it is."}],
        "orders": [{"to": "all", "order": "priority", "value": "Figari"}]})",
                       "HQ", reply));
    REQUIRE(reply.orders.size() == 1);
    CHECK(reply.orders[0].kind == OrderKind::Priority);
    CHECK(reply.orders[0].value == "Figari"); // the name as given, not upper-cased
    CHECK(reply.rejected.empty());
}

TEST_CASE("NPC chat: a request to HQ for mortars or the plane parses as a support order", "[conquest][llm]")
{
    using namespace Poseidon::NpcChat;
    Reply reply;
    REQUIRE(ParseReply(R"({"say": [{"speaker": "HQ", "text": "Mortars on Figari, splash in seven."}],
        "orders": [{"to": "all", "order": "mortars", "value": " Figari "},
                   {"to": "all", "order": "air_support", "value": "Tyrone"}]})",
                       "HQ", reply));
    REQUIRE(reply.orders.size() == 2);
    CHECK(reply.orders[0].kind == OrderKind::Barrage);
    CHECK(reply.orders[0].value == "Figari");
    CHECK(reply.orders[1].kind == OrderKind::AirStrike);
    CHECK(reply.orders[1].value == "Tyrone");
    CHECK(reply.rejected.empty());
}

TEST_CASE("Radio words: the model's rewording is said when it keeps every name and number", "[conquest][llm]")
{
    const std::string script = "Commander, Alpha here. We are under fire in Figari, 3 men down. Requesting support.";
    CHECK(Llm::CleanWords("\"Alpha to Commander -- taking heavy fire in Figari, lost 3 already. Need backup!\"\nOver.", script) ==
          "Alpha to Commander -- taking heavy fire in Figari, lost 3 already. Need backup!");
    CHECK(Llm::CleanWords("Alpha here, we're hit hard at Figari and need help.", script).empty()); // the 3 lost
    CHECK(Llm::CleanWords("Commander, Alpha: 3 down in Regina, send help.", script).empty());      // the wrong town
    CHECK(Llm::CleanWords("   ", script).empty());
    CHECK(Llm::CleanWords(std::string(400, 'x') + " Alpha Figari 3", script).empty()); // a speech, not a radio line
}

TEST_CASE("Radio words: the prompt never shows past lines, only openings to avoid", "[conquest][llm]")
{
    // A 2.6B model copied the past lines it was shown instead of the line it was given (2026-11-02).
    const std::string p = Llm::WordsPrompt("Alpha", {"All units, the New Jersey is on station.", "Bravo copies, moving."});
    CHECK(p.find("You are Alpha") != std::string::npos);
    CHECK(p.find("own words") != std::string::npos);
    CHECK(p.find("New Jersey") == std::string::npos);
    CHECK(p.find("on station") == std::string::npos);
    CHECK(p.find("\"All units\"") != std::string::npos);
    CHECK(p.find("\"Bravo copies\"") != std::string::npos);
    CHECK(Llm::WordsPrompt("HQ", {}).find("Do not open") == std::string::npos);
}

TEST_CASE("Radio words: the three recycled answers from the owner's game are refused", "[conquest][llm]")
{
    // npcChat-traffic.log, 2026-11-02 13:57-14:02, liquid/lfm-2.5-2.6b:free: each came back with a line said earlier.
    std::string why;
    CHECK(Llm::CleanWords("All units, the New Jersey, our Iowa-class battleship, is now on station.",
                          "Commander, Charlie here. We are getting nowhere in Morton. Please advise.", {}, &why)
              .empty());
    CHECK(why.find("Charlie") != std::string::npos);
    why.clear();
    CHECK(Llm::CleanWords("All units, our New Jersey, our Iowa-class battleship, is on station.", "All units, our warship is sunk.",
                          {}, &why)
              .empty());
    CHECK(why.find("sunk") != std::string::npos); // the opposite news
    why.clear();
    CHECK(Llm::CleanWords("New Jersey here, Commander, on station, but I'm pinned down under fire near Morton.",
                          "Commander, Whiskey here. We are under attack near Morton. Requesting support.", {}, &why)
              .empty());
    CHECK(why.find("Whiskey") != std::string::npos);
}

TEST_CASE("Radio words: an added name, lost news or a near copy is refused; a true rewording is said", "[conquest][llm]")
{
    std::string why;
    // A name the line does not have.
    CHECK(Llm::CleanWords("Charlie here, stuck in Morton next to the New Jersey, advise.",
                          "Commander, Charlie here. We are stuck in Morton. Please advise.", {}, &why)
              .empty());
    CHECK(why.find("New") != std::string::npos);
    // A near copy of a line said lately.
    CHECK(Llm::CleanWords("Charlie here, we are stuck in Morton, please advise.",
                          "Commander, Charlie here. We are stuck in Morton. Please advise.",
                          {"Charlie here, we're stuck in Morton, please advise."}, &why)
              .empty());
    CHECK(why.find("near copy") != std::string::npos);
    // The real thing: same facts, same news, other words.
    CHECK(Llm::CleanWords("Charlie to Commander: we're bogged down in Morton, need orders. Over.",
                          "Commander, Charlie here. We are getting nowhere in Morton. Please advise.") ==
          "Charlie to Commander: we're bogged down in Morton, need orders. Over.");
    CHECK(Llm::CleanWords("HQ to all units: we've lost the warship, she's gone down.", "All units, our warship is sunk.").size() > 0);
}

TEST_CASE("LLM commander: propose-and-veto verdicts", "[conquest][llm]")
{
    Llm::Advice advice;
    std::string error;
    // confirm: bare word, or JSON
    REQUIRE(Llm::ParseAdvice("CONFIRM", Towns, Squads, advice, error));
    CHECK(advice.confirm);
    CHECK(std::string(Llm::VerdictName(true, true, advice, error)) == "confirm");
    REQUIRE(Llm::ParseAdvice("{\"confirm\": true}", Towns, Squads, advice, error));
    CHECK(advice.confirm);
    // change: the usual JSON
    REQUIRE(Llm::ParseAdvice(R"({"priorities": [{"objective": "Figari", "weight": 3}]})", Towns, Squads, advice, error));
    CHECK_FALSE(advice.confirm);
    CHECK(std::string(Llm::VerdictName(true, true, advice, error)) == "change");
    // malformed: the internal proposal stands
    CHECK_FALSE(Llm::ParseAdvice("{\"priorities\": [", Towns, Squads, advice, error));
    CHECK(std::string(Llm::VerdictName(true, false, advice, error)) == "malformed");
    CHECK_FALSE(Llm::ParseAdvice(R"({"priorities": [{"objective": "Paris", "weight": 2}]})", Towns, Squads, advice, error));
    CHECK(std::string(Llm::VerdictName(true, false, advice, error)) == "malformed");
    // timeout: nothing arrived
    CHECK(std::string(Llm::VerdictName(false, false, advice, "")) == "timeout");
    // the proposal reaches the model, and the switch works
    CHECK(Llm::ProposalBlock("- posture: attack\n").find("posture: attack") != std::string::npos);
    CHECK(Llm::ProposalBlock("x").find("CONFIRM") != std::string::npos);
    SetTestEnv("CONQUEST_LLM_PROPOSE", "0");
    CHECK_FALSE(Llm::ProposeEnabled());
    SetTestEnv("CONQUEST_LLM_PROPOSE", "1");
    CHECK(Llm::ProposeEnabled());
}
