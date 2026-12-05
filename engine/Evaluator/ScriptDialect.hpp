#pragma once

// Script dialect: which game's scripting rules a piece of code runs under
// (menu switch, docs/handover/MENU-SWITCH-SCRIPTS.md).
//
// Operation Flashpoint / Cold War Assault, Arma 1, Arma 2 and Arma 3 read the same SQF/SQS text
// differently ('text' is a string or not, {...} is CODE or a string, an empty statement keeps the
// value before it, a local assigned nil stays declared). Until now those rules were four static
// switches on GameState, set once per program by Arma1Compat::MountArchives for the one Arma game
// that was mounted. With several games loaded at once each script needs its own rules.
//
// This header bundles the four switches into one value and gives a scope that sets them for the
// code run inside it and restores the previous ones afterwards. The switches stay where they are,
// so the parser is unchanged.
//
// P1-2: scripts (Script, also scheduled fibers) and CODE values ({...}) record the dialect they were
// made in, and `call`/`spawn` and every script step run under it again. That only takes effect with
// OP_SCRIPT_DIALECT=1 (ScriptDialect::PerScript()); without it every scope below does nothing, so a
// single-game start behaves exactly as before.
//
// Not covered here (later packages): GameState::s_commandsBeforeVariables and s_resolveGlobal
// (Arma 3, still decided per program by their own callbacks), the command table (P1-3).

#include <Evaluator/express.hpp>
#include <cstdlib>

struct ScriptDialect
{
    // Same values as Poseidon::ArmaGame (Game/Compat/ArmaGame.hpp) and Arma1Compat::Generation().
    enum Game : int
    {
        Cwa = 0,
        Arma1 = 1,
        Arma2 = 2,
        Arma3 = 3,
    };

    int game = Cwa;
    bool singleQuoteStrings = false;
    bool codeValues = false;
    bool emptyStatementKeepsValue = false;
    bool nilAssignmentKeepsLocal = false;

    // The rules of one game: exactly what Arma1Compat::MountArchives sets for --arma<game>,
    // and the evaluator's defaults for Cold War Assault.
    static constexpr ScriptDialect For(int g)
    {
        ScriptDialect d;
        d.game = g < Cwa ? Cwa : g > Arma3 ? Arma3 : g;
        d.singleQuoteStrings = d.game >= Arma2;
        d.codeValues = d.game >= Arma2;
        d.emptyStatementKeepsValue = d.game >= Arma1;
        d.nilAssignmentKeepsLocal = d.game == Arma2;
        return d;
    }

    // The rules in force now. The game is read back from the switches: For() gives each game a
    // different combination, so the four switches name the game unambiguously. A combination no
    // game has (a test that set one switch by hand) reads as the nearest game below it.
    static ScriptDialect Current()
    {
        ScriptDialect d;
        d.singleQuoteStrings = GameState::s_singleQuoteStrings;
        d.codeValues = GameState::s_codeValues;
        d.emptyStatementKeepsValue = GameState::s_emptyStatementKeepsValue;
        d.nilAssignmentKeepsLocal = GameState::s_nilAssignmentKeepsLocal;
        if (d.nilAssignmentKeepsLocal)
            d.game = Arma2;
        else if (d.codeValues && d.singleQuoteStrings)
            d.game = Arma3;
        else if (d.emptyStatementKeepsValue)
            d.game = Arma1;
        else
            d.game = Cwa;
        return d;
    }

    void Apply() const
    {
        GameState::s_singleQuoteStrings = singleQuoteStrings;
        GameState::s_codeValues = codeValues;
        GameState::s_emptyStatementKeepsValue = emptyStatementKeepsValue;
        GameState::s_nilAssignmentKeepsLocal = nilAssignmentKeepsLocal;
    }

    constexpr bool operator==(const ScriptDialect& o) const
    {
        return game == o.game && singleQuoteStrings == o.singleQuoteStrings && codeValues == o.codeValues &&
               emptyStatementKeepsValue == o.emptyStatementKeepsValue &&
               nilAssignmentKeepsLocal == o.nilAssignmentKeepsLocal;
    }
    constexpr bool operator!=(const ScriptDialect& o) const { return !(*this == o); }

    // OP_SCRIPT_DIALECT=1: scripts and code values run under the dialect they were made in.
    // Off by default; tests switch it with SetPerScript.
    static bool& PerScriptFlag()
    {
        static bool on = [] {
            const char* e = std::getenv("OP_SCRIPT_DIALECT");
            return e && *e == '1';
        }();
        return on;
    }
    static bool PerScript() { return PerScriptFlag(); }
    static void SetPerScript(bool on) { PerScriptFlag() = on; }

    // The game recorded for a script or code value made now: the current dialect's game.
    static int GameNow() { return Current().game; }
};

// Runs the code inside it under `dialect` and puts the previous rules back when it ends,
// also when it is left by an exception. Scopes nest (a Cold War Assault event handler that
// fires inside an Arma 3 script, and an Arma 3 call inside that).
class ScriptDialectScope
{
  public:
    explicit ScriptDialectScope(const ScriptDialect& dialect) : _saved(ScriptDialect::Current())
    {
        dialect.Apply();
    }
    explicit ScriptDialectScope(int game) : ScriptDialectScope(ScriptDialect::For(game)) {}
    ~ScriptDialectScope() { _saved.Apply(); }

    ScriptDialectScope(const ScriptDialectScope&) = delete;
    ScriptDialectScope& operator=(const ScriptDialectScope&) = delete;

    const ScriptDialect& Saved() const { return _saved; }

  private:
    ScriptDialect _saved;
};

// The scope a recorded dialect asks for: `game` < 0 (not recorded) or OP_SCRIPT_DIALECT off leaves
// the rules as they are; otherwise they are set to `game` for the block and restored afterwards.
class RecordedDialectScope
{
  public:
    explicit RecordedDialectScope(int game)
    {
        if (game < 0 || !ScriptDialect::PerScript())
            return;
        const ScriptDialect want = ScriptDialect::For(game);
        _saved = ScriptDialect::Current();
        if (want == _saved)
            return;
        want.Apply();
        _active = true;
    }
    // A CODE value ({...}) runs under the dialect it was written in; a plain string under the
    // caller's.
    explicit RecordedDialectScope(GameValuePar code) : RecordedDialectScope(RecordedGame(code)) {}
    ~RecordedDialectScope()
    {
        if (_active)
            _saved.Apply();
    }

    RecordedDialectScope(const RecordedDialectScope&) = delete;
    RecordedDialectScope& operator=(const RecordedDialectScope&) = delete;

    bool Active() const { return _active; }

    static int RecordedGame(GameValuePar value)
    {
        const GameData* data = value.GetData();
        return data && data->IsCode() ? static_cast<const GameDataCode*>(data)->Dialect() : -1;
    }

  private:
    ScriptDialect _saved;
    bool _active = false;
};
