#include <Poseidon/Network/NetworkScriptEventDispatch.hpp>
#include <catch2/catch_test_macros.hpp>
#include <Evaluator/express.hpp>
#include <Poseidon/Game/Commands/GameStateExtEvents.hpp>
#include <limits>
#include <vector>

TEST_CASE("Script events preserve registration order during mutation", "[scriptEvents]")
{
    Poseidon::ScriptEventRegistry registry;
    const int first = registry.Add("TAG_test", "first");
    const int second = registry.Add("TAG_test", "second");
    std::vector<std::string> calls;
    REQUIRE(registry.Dispatch("TAG_test",
                              [&](const std::string& code, int id)
                              {
                                  calls.push_back(code);
                                  if (id == first)
                                  {
                                      REQUIRE(registry.Remove("TAG_test", second));
                                      REQUIRE(registry.Remove("TAG_test", first));
                                      REQUIRE(registry.Add("TAG_test", "later") >= 0);
                                  }
                              }));
    REQUIRE(calls == std::vector<std::string>{"first"});
    registry.Dispatch("TAG_test", [&](const auto& code, int) { calls.push_back(code); });
    REQUIRE(calls == std::vector<std::string>{"first", "later"});
}

TEST_CASE("Script event reset invalidates subscriptions and stale handles", "[scriptEvents]")
{
    GameState state;
    state.Init();
    const int old = state.ScriptEvents().Add("TAG_test", "value = 1");
    state.Reset();
    const int current = state.ScriptEvents().Add("TAG_test", "value = 2");
    REQUIRE(current != old);
    REQUIRE_FALSE(state.ScriptEvents().Remove("TAG_test", old));
    REQUIRE(state.DispatchScriptEvent("TAG_test", GameValue(3.0f)));
    REQUIRE(static_cast<float>(state.VarGet("value")) == 2.0f);
}

TEST_CASE("Script handlers receive arguments and independent local scopes", "[scriptEvents]")
{
    GameState state;
    state.Init();
    state.ScriptEvents().Add("TAG_test", "value = _this; _private = 7; handler = _eventHandlerId; event = _eventName");
    REQUIRE(state.DispatchScriptEvent("TAG_test", GameValue(42.0f)));
    REQUIRE(static_cast<float>(state.VarGet("value")) == 42.0f);
    REQUIRE(static_cast<float>(state.VarGet("handler")) == 0.0f);
    REQUIRE(std::string((const char*)(RString)state.VarGet("event")) == "TAG_test");
    REQUIRE(state.GetContext() == nullptr);
}

TEST_CASE("Script event limits reject malformed registrations and bound recursion", "[scriptEvents]")
{
    Poseidon::ScriptEventRegistry registry;
    REQUIRE(registry.Add("", "code") == -1);
    REQUIRE(registry.Add("bad;name", "code") == -1);
    REQUIRE(registry.Add(std::string(129, 'a'), "code") == -1);
    REQUIRE(registry.Add("TAG_ok", "") == -1);
    REQUIRE(registry.Add("TAG_ok", std::string(65537, 'a')) == -1);
    registry.Add("TAG_loop", "loop");
    int calls = 0;
    auto recurse = [&](auto&& self) -> void
    {
        registry.Dispatch("TAG_loop",
                          [&](const auto&, int)
                          {
                              ++calls;
                              self(self);
                          });
    };
    recurse(recurse);
    REQUIRE(calls == 16);
    registry.Clear();
    REQUIRE(registry.Dispatch("TAG_loop", [](const auto&, int) { FAIL("cleared callback ran"); }));
}

TEST_CASE("Native script event commands work without a network world", "[scriptEvents]")
{
    GameState state;
    state.Init();
    state.NewFunction(GameFunction(GameScalar, "opAddEventHandler", OpAddEventHandler, GameArray));
    state.NewFunction(GameFunction(GameBool, "opRemoveEventHandler", OpRemoveEventHandler, GameArray));
    state.NewFunction(GameFunction(GameBool, "opLocalEvent", OpLocalEvent, GameArray));
    state.NewFunction(GameFunction(GameBool, "opGlobalEvent", OpGlobalEvent, GameArray));
    state.NewFunction(GameFunction(GameBool, "opServerEvent", OpServerEvent, GameArray));
    state.NewFunction(GameFunction(GameBool, "opTargetEvent", OpTargetEvent, GameArray));
    state.EvaluateMultiple("eventCount = 0; id = opAddEventHandler [\"TAG_test\", {eventCount = eventCount + _this}]");
    INFO((const char*)state.GetLastErrorText());
    REQUIRE(state.GetLastError() == EvalOK);
    for (const char* command : {"opLocalEvent", "opGlobalEvent", "opServerEvent"})
    {
        REQUIRE(static_cast<bool>(state.Evaluate((std::string(command) + " [\"TAG_test\", 1]").c_str())));
        INFO((const char*)state.GetLastErrorText());
        REQUIRE(state.GetLastError() == EvalOK);
    }
    REQUIRE(static_cast<float>(state.VarGet("eventCount")) == 3.0f);
    REQUIRE(static_cast<bool>(state.Evaluate("[\"TAG_test\", 0] call OP_fnc_localEvent")));
    REQUIRE(static_cast<bool>(state.Evaluate("opTargetEvent [\"TAG_test\", 1, [2, 2]]")));
    REQUIRE(static_cast<float>(state.VarGet("eventCount")) == 4.0f);
    REQUIRE(static_cast<bool>(state.Evaluate("opTargetEvent [\"TAG_test\", 1, []]")));
    REQUIRE(static_cast<float>(state.VarGet("eventCount")) == 4.0f);
    REQUIRE_FALSE(static_cast<bool>(state.Evaluate("opTargetEvent [\"TAG_test\", 1, 0]")));
    REQUIRE_FALSE(static_cast<bool>(state.Evaluate("opRemoveEventHandler [\"TAG_test\", 0.5]")));
    REQUIRE(static_cast<bool>(state.Evaluate("opRemoveEventHandler [\"TAG_test\", id]")));
    state.Evaluate("opLocalEvent [\"TAG_test\", 1]");
    REQUIRE(static_cast<float>(state.VarGet("eventCount")) == 4.0f);
}

TEST_CASE("Network script events deduplicate hosted global and targeted deliveries", "[scriptEvents][network]")
{
    using namespace Poseidon;
    RemoteExecTargetSelector selector;
    int server = 0;
    std::vector<int> clients;
    const int players[] = {10, 11, 12}; // 10 is the host, 12 is not ready
    auto dispatch = [&]()
    {
        DispatchScriptEventTargets(
            selector, 3, 10, [&](int i) { return players[i]; }, [](int i) { return i == 2 ? 0 : 1; }, 1,
            [&](int id) { clients.push_back(id); }, [&]() { ++server; }, [](const NetworkId&) { return 11; });
    };
    SECTION("global includes host once")
    {
        selector.scalar = 0;
        dispatch();
        REQUIRE(server == 1);
        REQUIRE(clients == std::vector<int>{11});
    }
    SECTION("server only")
    {
        selector.scalar = 2;
        dispatch();
        REQUIRE(server == 1);
        REQUIRE(clients.empty());
    }
    SECTION("repeated client targets never execute on server")
    {
        selector.kind = RemoteExecTargetKind::Array;
        selector.items.Resize(2);
        selector.items[0].scalar = 11;
        selector.items[1].scalar = 11;
        dispatch();
        REQUIRE(server == 0);
        REQUIRE(clients == std::vector<int>{11});
    }
    SECTION("empty list means nobody")
    {
        selector.kind = RemoteExecTargetKind::Array;
        dispatch();
        REQUIRE(server == 0);
        REQUIRE(clients.empty());
    }
    SECTION("host owner ID plus server selector executes once")
    {
        selector.kind = RemoteExecTargetKind::Array;
        selector.items.Resize(2);
        selector.items[0].scalar = 2;
        selector.items[1].scalar = 10;
        dispatch();
        REQUIRE(server == 1);
        REQUIRE(clients.empty());
    }
}

TEST_CASE("Network event names dispatch subscriptions rather than same-named functions", "[scriptEvents]")
{
    GameState state;
    state.Init();
    state.VarSet("op_event_TAG_notice", RString("wrong = 1"), true);
    state.ScriptEvents().Add("TAG_notice", "correct = _this");
    REQUIRE(Poseidon::IsScriptEventMessage("op_event_TAG_notice"));
    REQUIRE_FALSE(Poseidon::IsScriptEventMessage("another_function"));
    Poseidon::ReceiveScriptEvent(&state, "op_event_TAG_notice", GameValue(7.0f));
    REQUIRE(static_cast<float>(state.VarGet("correct")) == 7.0f);
    REQUIRE(state.VarGet("wrong").GetNil());
    Poseidon::ReceiveScriptEvent(&state, "op_event_bad;code", GameValue(1.0f));
    REQUIRE(static_cast<float>(state.VarGet("correct")) == 7.0f);
}

TEST_CASE("Script handlers restore caller scope and continue after a handler error", "[scriptEvents]")
{
    GameState state;
    state.Init();
    GameVarSpace caller;
    state.BeginContext(&caller);
    state.VarSetLocal("_this", GameValue(99.0f), false, true);
    state.ScriptEvents().Add("TAG_test", "bad = 1 / 0");
    state.ScriptEvents().Add("TAG_test", "good = _this");
    REQUIRE(state.DispatchScriptEvent("TAG_test", GameValue(5.0f)));
    REQUIRE(static_cast<float>(state.VarGet("good")) == 5.0f);
    REQUIRE(static_cast<float>(state.VarGet("_this")) == 99.0f);
    REQUIRE(state.GetContext() == &caller);
    state.EndContext();
}

TEST_CASE("Script events suppress and restore scheduled execution hooks", "[scriptEvents]")
{
    GameState state;
    state.Init();
    state.NewNularOp(GameNular(
        GameBool, "testScheduled", [](const GameState*) -> GameValue
        { return GameValue(GameState::s_scheduledYields != nullptr || GameState::s_scheduledTick != nullptr); }));
    const auto previousYields = GameState::s_scheduledYields;
    const auto previousTick = GameState::s_scheduledTick;
    auto yields = +[]() -> unsigned { return 1; };
    auto tick = +[]() {};
    GameState::s_scheduledYields = yields;
    GameState::s_scheduledTick = tick;
    state.ScriptEvents().Add("TAG_test", "scheduledInHandler = testScheduled");
    const bool dispatched = state.DispatchScriptEvent("TAG_test", GameValue(1.0f));
    const bool restored = GameState::s_scheduledYields == yields && GameState::s_scheduledTick == tick;
    GameState::s_scheduledYields = previousYields;
    GameState::s_scheduledTick = previousTick;
    REQUIRE(dispatched);
    REQUIRE(restored);
    REQUIRE_FALSE(static_cast<bool>(state.VarGet("scheduledInHandler")));
}

TEST_CASE("Script event object targets follow current ownership", "[scriptEvents][network]")
{
    using namespace Poseidon;
    RemoteExecTargetSelector selector;
    selector.kind = RemoteExecTargetKind::Array;
    selector.items.Resize(2);
    selector.items[0].kind = RemoteExecTargetKind::Object;
    selector.items[0].id = NetworkId(10, 1);
    selector.items[1].kind = RemoteExecTargetKind::Group;
    selector.items[1].id = NetworkId(10, 2);
    int owner = 11;
    int server = 0;
    std::vector<int> clients;
    auto dispatch = [&]()
    {
        DispatchScriptEventTargets(
            selector, 1, 10, [](int) { return 11; }, [](int) { return 1; }, 1, [&](int id) { clients.push_back(id); },
            [&]() { ++server; }, [&](const NetworkId&) { return owner; });
    };
    dispatch();
    REQUIRE(server == 0);
    REQUIRE(clients == std::vector<int>{11});
    clients.clear();
    owner = AI_PLAYER;
    dispatch();
    REQUIRE(server == 1);
    REQUIRE(clients.empty());
    owner = 0; // deleted/unresolved
    dispatch();
    REQUIRE(server == 1);
    REQUIRE(clients.empty());
}

TEST_CASE("Script event payload limits apply before serialization", "[scriptEvents][network]")
{
    AutoArray<char> encoded;
    REQUIRE(Poseidon::EncodeScriptEventPayload(encoded, GameValue(42.0f)));
    REQUIRE(encoded.Size() > 0);
    REQUIRE_FALSE(Poseidon::EncodeScriptEventPayload(encoded, GameValue(std::numeric_limits<float>::infinity())));
    REQUIRE(encoded.Size() == 0);
    REQUIRE_FALSE(Poseidon::EncodeScriptEventPayload(encoded, GameValue()));
    REQUIRE_FALSE(Poseidon::EncodeScriptEventPayload(encoded, GameValue(RString(std::string(65536, 'x').c_str()))));
    GameValue nested(1.0f);
    for (int i = 0; i < 18; ++i)
    {
        GameArrayType a;
        a.Add(nested);
        nested = GameValue(a);
    }
    REQUIRE_FALSE(Poseidon::EncodeScriptEventPayload(encoded, nested));
}
