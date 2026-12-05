#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Game/Scripting/ScriptGame.hpp>
#include <Evaluator/express.hpp>
#include <Poseidon/Dev/Diag/OpDiag.hpp> // DIAG-001 hooks, empty unless POSEIDON_DIAG

#include <Poseidon/Core/BuildInfo.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/UI/Locale/StringtableExt.hpp>
#include <Poseidon/Foundation/Framework/AppFrame.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>

using Poseidon::LocalizeString;

namespace Poseidon
{
} // namespace Poseidon

class ParamArchiveFunctions : public ArchiveFunctions
{
  public:
    LSError Serialize(ParamArchive& ar, const RStringB& name, bool& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, bool& value, int minVersion, bool defValue) override
    {
        return ar.Serialize(name, value, minVersion, defValue);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, GameType& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, float& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, RString& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, AutoArray<GameValue>& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, const RStringB& name, Ref<GameData>& value, int minVersion) override
    {
        return ar.Serialize(name, value, minVersion);
    }
    LSError Serialize(ParamArchive& ar, GameState* value) override;
    GameData* CreateGameData(ParamArchive& ar, GameType type) override;
    bool IsSaving(ParamArchive& ar) override { return ar.IsSaving(); }

    // Registration happens via InitScriptingDefaults(), called from
    // Poseidon::InitDefaults() at app startup.
} GParamArchiveFunctions;

LSError ParamArchiveFunctions::Serialize(ParamArchive& ar, GameState* value)
{
    void* old = ar.GetParams();
    ar.SetParams(value);
    PARAM_CHECK(ar.Serialize("Variables", value->GetVariables(), 1))
    ar.SetParams(old);
    return LSOK;
}

GameData* ParamArchiveFunctions::CreateGameData(ParamArchive& ar, GameType type)
{
    GameState* context = reinterpret_cast<GameState*>(ar.GetParams());
    return context->CreateGameData(type);
}

class GameStateStringtableInfoFunctions : public GameStateInfoFunctions
{
  public:
    const char* GetErrorString(EvalError error) const override;
    RString GetTypeName(GameType type) const override;
    void DisplayErrorMessage(const char* position, const char* error) const override;

    void DisplayDebugMessage(const char* content, int timeMs) const override;

    // Registration via InitScriptingDefaults().
} GGameStateStringtableInfoFunctions;

const char* GameStateStringtableInfoFunctions::GetErrorString(EvalError error) const
{
    return LocalizeString(IDS_EVAL_GEN + error - EvalGen);
}

static void CatType(RString& a, RString b)
{
    if (a.GetLength() <= 0)
    {
        a = b;
    }
    else if (b.GetLength() <= 0)
    {
        ;
    }
    else
    {
        a = a + RString(",") + b;
    }
}

RString GameStateStringtableInfoFunctions::GetTypeName(GameType type) const
{
    if (type == GameVoid)
    {
        return LocalizeString(IDS_EVAL_TYPEANY);
    }
    RString ret = "";
    if (type & GameScalar)
    {
        CatType(ret, LocalizeString(IDS_EVAL_TYPESCALAR));
    }
    if (type & GameArray)
    {
        CatType(ret, LocalizeString(IDS_EVAL_TYPEARRAY));
    }
    if (type & GameBool)
    {
        CatType(ret, LocalizeString(IDS_EVAL_TYPEBOOL));
    }
    if (type & GameString)
    {
        CatType(ret, LocalizeString(IDS_EVAL_TYPESTRING));
    }
    if (type & GameNothing)
    {
        CatType(ret, LocalizeString(IDS_EVAL_TYPENOTHING));
    }
    if (type & GameIf)
    {
        CatType(ret, "if");
    }
    if (type & GameWhile)
    {
        CatType(ret, "while");
    }
    return ret;
}

// The same error at the same place, over and over (a script looping on a failing statement,
// 14,000 times a second in Arma 3's MP Ground Support before its modules started): after the
// first 20 only every 1000th is reported, with the count, so the log does not drown the game.
// Answers how often this one has been seen, 0 when this time is not reported.
static unsigned ReportScriptError(const char* position, const char* error)
{
    static std::unordered_map<std::string, unsigned> seen;
    if (seen.size() > 4096)
        seen.clear();
    std::string key(position ? position : "");
    key += '\x1f';
    key += error ? error : "";
    const unsigned n = ++seen[key];
    return n <= 20 || n % 1000 == 0 ? n : 0;
}

void GameStateStringtableInfoFunctions::DisplayErrorMessage(const char* position, const char* error) const
{
    const unsigned seenTimes = ReportScriptError(position, error);
    if (seenTimes == 0)
        return;
    if (seenTimes > 20)
        LOG_WARN(Script, "Script error repeated {} times (only every 1000th is reported):", seenTimes);
    const bool showInGame = std::strcmp(Poseidon::BuildInfo::BuildType, "RelWithDebInfo") == 0 &&
                            Poseidon::Foundation::AppConfig::Instance().DevMode();
    extern bool AutoTest;
#if POSEIDON_DIAG
    Poseidon::Dev::OpDiag::OnScriptError(position, error); // DIAG-001
    if (AutoTest && Poseidon::Dev::OpDiag::KeepGoingOnScriptError())
    {
        // --diag-keep-going: record it and let the mission run on
        LOG_WARN(Script, "Script error at '{}': {} (diag keep-going: mission continues)", position, error);
        return;
    }
#endif
    if (AutoTest && ScriptDialectGame() >= 2)
    {
        // Arma 2 test runs (--arma2-test-seconds) collect every error of a mission in one
        // pass instead of stopping at the first: the content still has gaps, and a run
        // that names all of them is worth more than one that names the first.
        // The scope's _this names the caller's arguments: a shared function (Warfare's
        // GetRandomPosition has some 70 callers) is otherwise impossible to trace back.
        RString args = GGameState.VarGet("_this").GetText();
        if (args.GetLength() > 300)
            args = RString((const char*)args, 300) + RString("...");
        LOG_WARN(Script, "Script error at '{}': {} (arma2 test: mission continues; _this={})", position, error,
                 (const char*)args);
        // OP_A2_ERRVARS=_a,_b,...: the values those variables have where the error happened
        // (a diagnosis aid for scripts whose state cannot be probed from outside, as an FSM's)
        if (const char* names = std::getenv("OP_A2_ERRVARS"); names && *names)
        {
            std::string list(names), dump;
            size_t start = 0;
            while (start <= list.size())
            {
                const size_t end = std::min(list.find(',', start), list.size());
                const std::string name = list.substr(start, end - start);
                if (!name.empty())
                {
                    RString v = GGameState.VarGet(name.c_str()).GetText();
                    if (v.GetLength() > 300)
                        v = RString((const char*)v, 300) + RString("...");
                    dump += name + "=" + (const char*)v + " ";
                }
                start = end + 1;
            }
            LOG_WARN(Script, "  variables there: {}", dump);
        }
    }
    // An Arma 1 mission is started through the autotest path (--arma1-mission) but is played,
    // not tested: one rejected line of the original's scripts must not end the mission. It is
    // reported like any other script error below.
    else if (AutoTest && !Poseidon::Arma1Compat::Active())
    {
        // Test mode: surface every SQF/SQS error as a hard failure so the
        // test reports it instead of silently timing out.  Logging at
        // ERROR + requesting a graceful close lets GameApplication run
        // its shutdown sequence (incl. test-mission cleanup, so we don't
        // pollute packages/<pkg>/Missions/).
        LOG_ERROR(Script, "Script error at '{}': {} (test mode — aborting)", position, error);
        GameState::s_abortLoops = true;
        if (Poseidon::GApp)
        {
            if (Poseidon::GApp->m_exitCode == 0)
                Poseidon::GApp->m_exitCode = 2;
            Poseidon::GApp->m_closeRequest = true;
        }
    }
    else if (Poseidon::Foundation::AppConfig::Instance().Strict())
    {
        // --strict: a script error is fatal. Logging at ERROR latches the strict
        // trip; GameApplication's main-loop poll turns it into a clean non-zero exit.
        LOG_ERROR(Script, "Script error at '{}': {} (strict — aborting)", position, error);
    }
    else
    {
        LOG_WARN(Script, "Script error at '{}': {}", position, error);
    }
    if (showInGame)
        GlobalShowMessage(10000, "'%s': Error %s", position, error);
}

void GameStateStringtableInfoFunctions::DisplayDebugMessage(const char* content, int timeMs) const
{
    GlobalShowMessage(timeMs, "%s", content);
}

// Explicit registration — call once from program startup (typically
// via Poseidon::InitDefaults()).  Idempotent and safe to call
// multiple times.
void InitScriptingDefaults()
{
    GameState::SetDefaultArchiveFunctions(&GParamArchiveFunctions);
    GameState::SetDefaultInfoFunctions(&GGameStateStringtableInfoFunctions);
}
