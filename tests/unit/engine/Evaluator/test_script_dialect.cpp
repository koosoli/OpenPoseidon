// Menu switch, package P1-1: the script dialect (engine/Evaluator/ScriptDialect.hpp).
// Checks that the four switches per game are the ones Arma1Compat::MountArchives sets for a
// single-game start, that a scope sets and restores them, and that the evaluator follows them.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Evaluator/ScriptDialect.hpp>
#include <string>
#include "evaluator_fixture.hpp"

namespace
{
// The switches as Arma1Compat::MountArchives sets them for --arma1/2/3 (Arma1Compat.cpp,
// MountArchives), and the evaluator defaults without any Arma game.
struct Expected
{
    int game;
    bool singleQuote, code, emptyKeeps, nilKeeps;
};
constexpr Expected kExpected[] = {
    {0, false, false, false, false},
    {1, false, false, true, false},
    {2, true, true, true, true},
    {3, true, true, true, false},
};

// Leaves the four switches as the test found them, whatever happens inside.
struct SwitchGuard
{
    ScriptDialect saved = ScriptDialect::Current();
    ~SwitchGuard() { saved.Apply(); }
};
} // namespace

TEST_CASE("Script dialect - rules per game match a single-game start", "[menuswitch][dialect]")
{
    for (const Expected& e : kExpected)
    {
        const ScriptDialect d = ScriptDialect::For(e.game);
        INFO("game " << e.game);
        REQUIRE(d.game == e.game);
        REQUIRE(d.singleQuoteStrings == e.singleQuote);
        REQUIRE(d.codeValues == e.code);
        REQUIRE(d.emptyStatementKeepsValue == e.emptyKeeps);
        REQUIRE(d.nilAssignmentKeepsLocal == e.nilKeeps);
    }
    // out-of-range games are clamped, never undefined
    REQUIRE(ScriptDialect::For(-1) == ScriptDialect::For(0));
    REQUIRE(ScriptDialect::For(7) == ScriptDialect::For(3));
}

TEST_CASE("Script dialect - every game reads back as itself", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    for (int g = 0; g <= 3; g++)
    {
        ScriptDialect::For(g).Apply();
        INFO("game " << g);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(g));
    }
}

TEST_CASE("Script dialect - scopes set, nest and restore", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    ScriptDialect::For(ScriptDialect::Cwa).Apply();
    {
        ScriptDialectScope a3(ScriptDialect::Arma3);
        REQUIRE(ScriptDialect::Current().game == ScriptDialect::Arma3);
        REQUIRE(GameState::s_codeValues);
        {
            ScriptDialectScope a1(ScriptDialect::Arma1);
            REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma1));
            REQUIRE_FALSE(GameState::s_codeValues);
            {
                ScriptDialectScope a2(ScriptDialect::Arma2);
                REQUIRE(GameState::s_nilAssignmentKeepsLocal);
            }
            REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma1));
        }
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma3));
    }
    REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
}

TEST_CASE("Script dialect - a scope is restored when left by an exception", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    ScriptDialect::For(ScriptDialect::Cwa).Apply();
    try
    {
        ScriptDialectScope a2(ScriptDialect::Arma2);
        throw 1;
    }
    catch (int)
    {
    }
    REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
}

TEST_CASE("Script dialect - the evaluator follows the scope", "[menuswitch][dialect]")
{
    EvaluatorFixture fixture;
    SwitchGuard guard;
    ScriptDialect::For(ScriptDialect::Cwa).Apply();

    SECTION("Cold War Assault: forEach gives nothing")
    {
        ScriptDialectScope cwa(ScriptDialect::Cwa);
        GameValue result = GGameState.Evaluate("{_x * 2} forEach [1, 2, 3]");
        REQUIRE(GGameState.GetLastError() == EvalOK);
        REQUIRE((result.GetType() & GameNothing) != 0);
    }

    SECTION("Arma 3: forEach gives the last run's value")
    {
        GameValue result;
        EvalError error;
        {
            ScriptDialectScope a3(ScriptDialect::Arma3);
            result = GGameState.Evaluate("{_x * 2} forEach [1, 2, 3]");
            error = GGameState.GetLastError();
        }
        REQUIRE(error == EvalOK);
        REQUIRE(result.GetType() == GameScalar);
        REQUIRE((float)result == Catch::Approx(6.0f));
        // and the program's rules are back afterwards
        REQUIRE_FALSE(GameState::s_codeValues);
    }

    SECTION("Arma 2: 'text' is a string")
    {
        GameValue result;
        EvalError error;
        {
            ScriptDialectScope a2(ScriptDialect::Arma2);
            result = GGameState.Evaluate("'abc'");
            error = GGameState.GetLastError();
        }
        REQUIRE(error == EvalOK);
        REQUIRE(result.GetType() == GameString);
        REQUIRE(RString(result) == RString("abc"));
        REQUIRE_FALSE(GameState::s_singleQuoteStrings);
    }
}

// ---- P1-2: dialects recorded on code values and applied by `call` (OP_SCRIPT_DIALECT) ----

namespace
{
// Switches OP_SCRIPT_DIALECT's flag for one test and puts it back.
struct PerScriptGuard
{
    bool saved = ScriptDialect::PerScript();
    explicit PerScriptGuard(bool on) { ScriptDialect::SetPerScript(on); }
    ~PerScriptGuard() { ScriptDialect::SetPerScript(saved); }
};

GameValue CodeFrom(int game, const char* text)
{
    GameDataCode* code = new GameDataCode(RString(text));
    code->SetDialect(game);
    return GameValue(code);
}
} // namespace

TEST_CASE("Script dialect - a code value records the rules it was written under", "[menuswitch][dialect]")
{
    EvaluatorFixture fixture;
    SwitchGuard guard;
    GameValue code;
    {
        ScriptDialectScope a3(ScriptDialect::Arma3);
        code = GGameState.Evaluate("{1 + 1}");
        REQUIRE(GGameState.GetLastError() == EvalOK);
    }
    REQUIRE(code.GetData() != nullptr);
    REQUIRE(code.GetData()->IsCode());
    REQUIRE(RecordedDialectScope::RecordedGame(code) == ScriptDialect::Arma3);
    // a copy keeps it
    GameValue copy = code;
    REQUIRE(RecordedDialectScope::RecordedGame(copy) == ScriptDialect::Arma3);
    // a plain string records nothing
    REQUIRE(RecordedDialectScope::RecordedGame(GameValue(RString("1 + 1"))) == -1);
}

TEST_CASE("Script dialect - recorded dialects do nothing without OP_SCRIPT_DIALECT", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    PerScriptGuard off(false);
    ScriptDialect::For(ScriptDialect::Cwa).Apply();
    {
        RecordedDialectScope scope(ScriptDialect::Arma3);
        REQUIRE_FALSE(scope.Active());
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
    }
    REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
}

TEST_CASE("Script dialect - recorded scopes apply, skip unknown, restore", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    PerScriptGuard on(true);
    ScriptDialect::For(ScriptDialect::Cwa).Apply();
    {
        RecordedDialectScope unknown(-1);
        REQUIRE_FALSE(unknown.Active());
    }
    {
        RecordedDialectScope same(ScriptDialect::Cwa);
        REQUIRE_FALSE(same.Active()); // already in force: nothing to set or restore
    }
    {
        RecordedDialectScope a2(ScriptDialect::Arma2);
        REQUIRE(a2.Active());
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma2));
    }
    REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
}

TEST_CASE("Script dialect - call runs a code value under its own rules", "[menuswitch][dialect]")
{
    EvaluatorFixture fixture;
    SwitchGuard guard;
    PerScriptGuard on(true);
    ScriptDialect::For(ScriptDialect::Cwa).Apply();

    // Arma 2 code ('text' is a string) called from a Cold War Assault script
    GGameState.VarSet("menuswitch_a2code", CodeFrom(ScriptDialect::Arma2, "'abc'"));
    GameValue result = GGameState.Evaluate("call menuswitch_a2code");
    const EvalError error = GGameState.GetLastError();
    GGameState.VarSet("menuswitch_a2code", GameValue());
    REQUIRE(error == EvalOK);
    REQUIRE(result.GetType() == GameString);
    REQUIRE(RString(result) == RString("abc"));
    // the caller's rules are back after the call
    REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
}

// ---- P1-3: commands carry the games whose scripts see them (OP_SCRIPT_DIALECT) ----

namespace
{
GameValue MenuSwitchNular42(const GameState*)
{
    return GameValue(42.0f);
}
GameValue MenuSwitchTimesTen(const GameState*, GameValuePar oper1)
{
    return GameValue(static_cast<float>(oper1) * 10.0f);
}

// Two commands only Arma 3 scripts see, registered once into the shared table.
void RegisterArma3OnlyTestCommands()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    const uint8_t saved = GameState::s_registrationGames;
    GameState::s_registrationGames = uint8_t(1u << ScriptDialect::Arma3);
    GGameState.NewNularOp(GameNular(GameScalar, "menuswitcha3only", &MenuSwitchNular42));
    GGameState.NewFunction(GameFunction(GameScalar, "menuswitcha3times", &MenuSwitchTimesTen, GameScalar));
    GameState::s_registrationGames = saved;
}

GameValue EvalIn(int game, const char* code, EvalError& error)
{
    ScriptDialectScope scope(game);
    GameValue r = GGameState.EvaluateMultiple(code); // statements, not a single expression
    error = GGameState.GetLastError();
    return r;
}
} // namespace

TEST_CASE("Script dialect - commands registered for one game are tagged", "[menuswitch][dialect]")
{
    REQUIRE(GameState::s_registrationGames == 0x0F);
    REQUIRE(GameState::s_registrationGamesFor == nullptr);
    REQUIRE(GameState::CommandVisible(0x0F));
    SwitchGuard guard;
    PerScriptGuard on(true);
    ScriptDialect::For(ScriptDialect::Arma1).Apply();
    REQUIRE(GameState::CommandVisible(0x0F));
    REQUIRE_FALSE(GameState::CommandVisible(uint8_t(1u << 3)));
    REQUIRE(GameState::CommandVisible(uint8_t((1u << 1) | (1u << 3))));
}

TEST_CASE("Script dialect - without OP_SCRIPT_DIALECT every command is seen by every script",
          "[menuswitch][dialect]")
{
    EvaluatorFixture fixture;
    RegisterArma3OnlyTestCommands();
    SwitchGuard guard;
    PerScriptGuard off(false);
    EvalError error;
    GameValue r = EvalIn(ScriptDialect::Cwa, "menuswitcha3only", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(42.0f));
    r = EvalIn(ScriptDialect::Arma1, "menuswitcha3times 2", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(20.0f));
}

TEST_CASE("Script dialect - an Arma 3 command is no command in older games' scripts", "[menuswitch][dialect]")
{
    EvaluatorFixture fixture;
    RegisterArma3OnlyTestCommands();
    SwitchGuard guard;
    PerScriptGuard on(true);
    EvalError error;

    // Arma 3 sees both
    GameValue r = EvalIn(ScriptDialect::Arma3, "menuswitcha3only", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(42.0f));
    r = EvalIn(ScriptDialect::Arma3, "menuswitcha3times 2", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(20.0f));

    // Cold War Assault: the nular's name is an (unset) variable
    r = EvalIn(ScriptDialect::Cwa, "menuswitcha3only", error);
    REQUIRE(error == EvalOK);
    REQUIRE(r.GetNil());

    // Arma 1: a variable of that name is the variable (ra_m03.porto sets "agents")
    r = EvalIn(ScriptDialect::Arma1, "menuswitcha3only = 7; menuswitcha3only", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(7.0f));
    {
        ScriptDialectScope a1(ScriptDialect::Arma1);
        GGameState.VarSet("menuswitcha3only", GameValue());
    }

    // Arma 2: the unary is no command, so "name 2" does not parse
    r = EvalIn(ScriptDialect::Arma2, "menuswitcha3times 2", error);
    REQUIRE(error != EvalOK);

    // commands for every game stay commands everywhere
    r = EvalIn(ScriptDialect::Cwa, "abs -3", error);
    REQUIRE(error == EvalOK);
    REQUIRE((float)r == Catch::Approx(3.0f));
}

// ---- P1-4: script commands ask the game of the script that calls them ----

#include <Poseidon/Game/Scripting/ScriptGame.hpp>

TEST_CASE("Script dialect - commands ask the calling script's game", "[menuswitch][dialect]")
{
    SwitchGuard guard;
    {
        // without the switch: the program's game, whatever scope is active
        PerScriptGuard off(false);
        ScriptDialectScope a3(ScriptDialect::Arma3);
        REQUIRE(ScriptDialectGame() == Poseidon::Arma1Compat::Generation());
    }
    {
        PerScriptGuard on(true);
        for (int g = 0; g <= 3; g++)
        {
            ScriptDialectScope scope(g);
            INFO("game " << g);
            REQUIRE(ScriptDialectGame() == g);
        }
    }
}

// ---- P1-5: the mission's and the main menu's dialect ----

#include <Poseidon/Game/Scripting/MissionDialect.hpp>

TEST_CASE("Script dialect - mission dialect names", "[menuswitch][dialect]")
{
    namespace MD = Poseidon::MissionDialect;
    REQUIRE(MD::ParseName("cwa") == 0);
    REQUIRE(MD::ParseName("OFP") == 0);
    REQUIRE(MD::ParseName(" Arma1 ") == 1);
    REQUIRE(MD::ParseName("a2") == 2);
    REQUIRE(MD::ParseName("ARMA3") == 3);
    REQUIRE(MD::ParseName("3") == 3);
    REQUIRE(MD::ParseName("arma4") == -1);
    REQUIRE(MD::ParseName("") == -1);
    REQUIRE(MD::ParseName(nullptr) == -1);
    for (int g = 0; g <= 3; g++)
        REQUIRE(MD::ParseName(MD::Name(g)) == g);
    // without a mounted Arma game every mission folder is Cold War Assault's
    REQUIRE(MD::GameForMissionDirectory("missions\\01TakeTheCar.ABEL\\") == 0);
    REQUIRE(MD::GameForMissionDirectory("") == 0);
}

TEST_CASE("Script dialect - a mission's dialect sets the rules only with OP_SCRIPT_DIALECT",
          "[menuswitch][dialect]")
{
    namespace MD = Poseidon::MissionDialect;
    SwitchGuard guard;
    ScriptDialect::For(ScriptDialect::Cwa).Apply();
    {
        PerScriptGuard off(false);
        MD::Apply(3, "test");
        REQUIRE(MD::Current() == 3);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
        MD::OnMissionSelected("missions\\x.abel\\", "arma2");
        REQUIRE(MD::Current() == 2);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
    }
    {
        PerScriptGuard on(true);
        MD::OnMissionSelected("missions\\x.abel\\", "arma3"); // description.ext wins
        REQUIRE(MD::Current() == 3);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma3));
        MD::OnMissionSelected("missions\\x.abel\\", nullptr); // CWA folder
        REQUIRE(MD::Current() == 0);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Cwa));
        MD::OnMainMenu(1);
        REQUIRE(ScriptDialect::Current() == ScriptDialect::For(ScriptDialect::Arma1));
        MD::OnMainMenu(MD::ProgramGame());
    }
}

TEST_CASE("Script dialect - the editor's script language", "[menuswitch][dialect]")
{
    namespace MD = Poseidon::MissionDialect;
    SwitchGuard guard;
    PerScriptGuard on(true);
    MD::OnMainMenu(3); // the Arma 3 menu
    REQUIRE(MD::MenuGame() == 3);
    // a saved value wins over what the folder gave
    MD::Apply(0, "test: folder");
    REQUIRE(MD::EditorGame("arma2") == 2);
    REQUIRE(MD::EditorGame("") == 0);
    REQUIRE(MD::EditorGame(nullptr) == 0);
    REQUIRE(MD::EditorGame("nonsense") == 0);
    REQUIRE(std::string(MD::DisplayName(0)) == "Cold War Assault");
    REQUIRE(std::string(MD::DisplayName(3)) == "Arma 3");
    MD::OnMainMenu(0); // the CWA / Open Poseidon menu
    REQUIRE(MD::MenuGame() == 0);
    MD::OnMainMenu(MD::ProgramGame());
}
