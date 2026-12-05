// Test and debug tools (Open Malprave, 23 Nov 2026; the ofp-knowledge skill's debug-tool-ideas A1-A6: CWA has no
// allUnits, no config text, no log, no weapon direction - every test had to name its units and hard-code values)
//   triAllUnits                    every unit of every side (AI and players, in vehicles too)
//   triUnitsNear [pos, radius]     those within radius
//   triConfigText "Cfg/Class/key"  any config entry as text (an array {a, b, ...}; a class "class Name"); "Res/..." the
//                                  resource file (dialogs) instead
//   triConfigClasses "Cfg/Class"   the classes directly in it
//   triLog "text"                  "<mission time> text" appended to <game>\_mw\script.log
//   triWeaponDir unit              [x, y, z] where its current weapon points
//   triGridPos [x, y]              the map grid label there, as the map and the AI radio name it (24 Nov 2026)
// Round 3 (24 Nov 2026, debug ideas 2/5/12/17):
//   triConfigSource "Cfg/Class/key"  which addons write that entry, in merge order (Diag exe)
//   triSelectionPos [obj, "sel", lod] where a named selection of the model is now, animated
//   triScriptStats                   every SQS script's cost since the last call (Diag exe; BUSY / SLOW flags)
//   triDropStats                     particles alive by kind/shape and by the script that dropped them, their cost

#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/AI/EntityAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/UI/Map/UIMapCommon.hpp>
#include <Poseidon/Asset/Addon/AddonSystem.hpp> // (debug idea 2)
#include <Poseidon/World/Terrain/Landscape.hpp>   // (debug idea 5)
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp> // (debug idea 17)
#include <Poseidon/Dev/Diag/OpDiag.hpp>                   // (debug ideas 12/17; empty outside the Diag build)
#include <algorithm>
#include <vector>

#include <cstdio>
#include <Poseidon/World/Scene/Camera/CamRecord.hpp> // (debug idea 18)
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <map>
#include <string>

using namespace Poseidon;

namespace
{
const ParamEntry* ConfigAt(const char* path, std::string& err)
{
    const ParamEntry* cur = &Pars;
    std::string p(path ? path : "");
    // (24 Nov 2026) "Res/...": the resource file (dialogs, RESOURCE.BIN + resource-extra.cpp) instead of the config
    if (_strnicmp(p.c_str(), "Res/", 4) == 0)
    {
        cur = &Res;
        p = p.substr(4);
    }
    size_t start = 0;
    while (start < p.size())
    {
        size_t end = p.find('/', start);
        if (end == std::string::npos)
        {
            end = p.size();
        }
        const std::string seg = p.substr(start, end - start);
        start = end + 1;
        if (seg.empty())
        {
            continue;
        }
        if (!cur->IsClass())
        {
            err = "not a class before '" + seg + "'";
            return nullptr;
        }
        const ParamEntry* next = cur->FindEntry(seg.c_str());
        if (!next || _stricmp((const char*)next->GetName(), seg.c_str()) != 0)
        {
            err = "missing '" + seg + "'";
            return nullptr;
        }
        cur = next;
    }
    return cur;
}

GameValue MakeVec(const GameState* state, Vector3Par v)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& a = value;
    a.Add(GameValue(v.X()));
    a.Add(GameValue(v.Z()));
    a.Add(GameValue(v.Y()));
    return value;
}
} // namespace

namespace
{
RString EntryText(const ParamEntry* e)
{
    if (e->IsClass())
    {
        return RString("class ") + e->GetName();
    }
    if (e->IsArray())
    {
        RString out = "{";
        for (int i = 0; i < e->GetSize(); i++)
        {
            const IParamArrayValue& v = (*e)[i];
            out = out + (i ? ", " : "") + (v.IsArrayValue() ? RString("{...}") : RString(v.GetValue()));
        }
        return out + "}";
    }
    return RString(*e);
}

} // namespace


// (integration) these are test tools: none of them works in a multiplayer session (triAllUnits, triAimAt, the
// sound overlay and the World view would all be wallhacks or an aimbot there). They are registered only in
// POSEIDON_DIAG builds (not Release); this is the run-time half. Logged once per session.
bool DiagToolsRefusedInMp()
{
    static bool s_logged = false;
    const bool mp = GWorld && GWorld->GetMode() == GModeNetware;
    if (mp && !s_logged)
    {
        s_logged = true;
        LOG_WARN(Core, "tri* debug tools (Open Malprave imports) are disabled in multiplayer");
    }
    if (!mp)
        s_logged = false;
    return mp;
}

GameValue TriConfigText(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const GameStringType path = oper1;
    std::string err;
    const ParamEntry* e = ConfigAt(path, err);
    if (!e)
    {
        return GameValue(RString(("FAIL:" + err).c_str()));
    }
    return GameValue(EntryText(e));
}

/// triConfigSource "Cfg/Class/key" (debug idea 2, 24 Nov 2026) -> [value now, set last by, [[addon, its value], ...]]
/// - every addon whose own config writes that entry, in merge order (the last one wins); "game config or inherited"
/// when none writes it at that path (BIN\config, which holds the BIS addons merged in - or the value comes from a base
/// class: ask triConfigSource of the base class's path). Diag exe only (recorded at the merge, as text).
/// (First form walked the addons' own configs kept past the merge: crashed - they do not survive it.)
GameValue TriConfigSource(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    const GameStringType path = oper1;
    std::string err;
    const ParamEntry* e = ConfigAt(path, err);
    out.Add(GameValue(e ? EntryText(e) : RString(("FAIL:" + err).c_str())));
#if !POSEIDON_DIAG
    out.Add(GameValue(RString("FAIL:diag_exe_only")));
    return value;
#else
    GameValue listValue = state->CreateGameValue(GameArray);
    GameArrayType& list = listValue;
    RString last = "game config or inherited";
    AutoArray<RString> prov;
    AddonSystem::ConfigProvenance(path, prov);
    for (int i = 0; i < prov.Size(); i++)
    {
        const char* s = prov[i];
        const char* eq = strchr(s, '=');
        GameValue pairValue = state->CreateGameValue(GameArray);
        GameArrayType& pair = pairValue;
        last = eq ? RString(s, (int)(eq - s)) : RString(s);
        pair.Add(GameValue(last));
        pair.Add(GameValue(RString(eq ? eq + 1 : "")));
        list.Add(pairValue);
    }
    out.Add(GameValue(last));
    out.Add(listValue);
    return value;
#endif
}

GameValue TriConfigClasses(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    const GameStringType path = oper1;
    std::string err;
    const ParamEntry* e = ConfigAt(path, err);
    if (!e || !e->IsClass())
    {
        return value;
    }
    for (int i = 0; i < e->GetEntryCount(); i++)
    {
        const ParamEntry& c = e->GetEntry(i);
        if (c.IsClass())
        {
            out.Add(GameValue(RString(c.GetName())));
        }
    }
    return value;
}

GameValue TriAllUnits(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    if (!GWorld)
    {
        return value;
    }
    AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(), GWorld->GetGuerrilaCenter(),
                           GWorld->GetCivilianCenter()};
    for (AICenter* center : centers)
    {
        for (int g = 0; center && g < center->NGroups(); g++)
        {
            AIGroup* grp = center->GetGroup(g);
            for (int i = 0; grp && i < MAX_UNITS_PER_GROUP; i++)
            {
                AIUnit* u = grp->UnitWithID(i + 1);
                if (u && u->GetPerson())
                {
                    out.Add(GameValueExt(static_cast<Object*>(u->GetPerson())));
                }
            }
        }
    }
    return value;
}

GameValue TriAllUnitsNear(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue all = TriAllUnits(state);
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    const GameArrayType& a = oper1;
    Vector3 pos;
    if (a.Size() != 2 || !GetPos(state, pos, a[0]) || a[1].GetType() != GameScalar)
    {
        return value;
    }
    const float r = (float)a[1];
    const GameArrayType& list = all;
    for (int i = 0; i < list.Size(); i++)
    {
        Object* o = GetObject(list[i]);
        if (o && o->Position().DistanceXZ2(pos) <= Square(r))
        {
            out.Add(list[i]);
        }
    }
    return value;
}

// (24 Nov 2026, debug idea 4) a mission's global variables: triVars "prefix" -> [["name", "value"], ...] sorted
// (trigger-driven missions run on global flags; isNil had to be faked with format); triVarsDiff -> what changed
// since the last triVarsDiff: [["name", "before", "now"], ...] ("<none>" for a variable new or gone)
namespace
{
std::map<std::string, std::string> GlobalsNow(const char* prefix)
{
    std::map<std::string, std::string> out;
    const std::string pre = prefix ? prefix : "";
    const VarBankType& vars = GWorld->GetGameState()->GetVariables();
    if (vars.NItems() <= 0)
        return out;
    for (int i = 0; i < vars.NTables(); i++)
        for (int j = 0; j < vars.GetTable(i).Size(); j++)
        {
            const GameVariable& var = vars.GetTable(i)[j];
            const std::string name = static_cast<const char*>(var.GetName());
            if (!pre.empty() && _strnicmp(name.c_str(), pre.c_str(), pre.size()) != 0)
                continue;
            out[name] = static_cast<const char*>(var.GetValueText());
        }
    return out;
}
std::map<std::string, std::string>& s_varsBefore = *new std::map<std::string, std::string>();
} // namespace

GameValue TriVars(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& a = value;
    const RString prefix = oper1.GetType() == GameString ? RString(static_cast<GameStringType>(oper1)) : RString();
    for (const auto& kv : GlobalsNow(prefix))
    {
        GameValue pair = state->CreateGameValue(GameArray);
        GameArrayType& p = pair;
        p.Add(GameValue(RString(kv.first.c_str())));
        p.Add(GameValue(RString(kv.second.c_str())));
        a.Add(pair);
    }
    return value;
}

GameValue TriVarsDiff(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& a = value;
    const std::map<std::string, std::string> now = GlobalsNow("");
    auto add = [&](const std::string& n, const std::string& was, const std::string& is)
    {
        GameValue row = state->CreateGameValue(GameArray);
        GameArrayType& r = row;
        r.Add(GameValue(RString(n.c_str())));
        r.Add(GameValue(RString(was.c_str())));
        r.Add(GameValue(RString(is.c_str())));
        a.Add(row);
    };
    for (const auto& kv : now)
    {
        auto it = s_varsBefore.find(kv.first);
        if (it == s_varsBefore.end())
            add(kv.first, "<none>", kv.second);
        else if (it->second != kv.second)
            add(kv.first, it->second, kv.second);
    }
    for (const auto& kv : s_varsBefore)
        if (!now.count(kv.first))
            add(kv.first, kv.second, "<none>");
    s_varsBefore = now;
    return value;
}

// (24 Nov 2026, debug idea 18) triCamRecord "label" - the view on screen now (any camera) appended to
// <game>\_mw\camrec.txt as a ready test step on "cam" and as SQS lines (CamRecord.cpp); -> the step line.
// Its FOV: the scene camera's Left(), what camSetFov sets
GameValue TriCamRecord(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    if (!GScene || !GScene->GetCamera())
        return GameValue(RString("FAIL:no camera"));
    const Camera& cam = *GScene->GetCamera();
    const RString label = oper1.GetType() == GameString ? RString(static_cast<GameStringType>(oper1)) : RString();
    const Vector3 pos = cam.Position();
    // (the camera keeps camSetFov x 4/3 as its width - measured: camSetFov 0.9 read 1.200)
    const std::string step = CamRecordWrite(label, pos, pos + cam.Direction() * 10.0f, cam.Left() * 0.75f);
    return GameValue(RString(step.c_str()));
}

GameValue TriLog(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const GameStringType text = oper1;
    if (FILE* f = fopen("_mw/script.log", "a"))
    {
        fprintf(f, "%9.2f %s%c", Glob.time.toFloat(), (const char*)text, 10);
        fclose(f);
    }
    return NOTHING;
}

GameValue TriWeaponDir(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    Vector3 d = VZero;
    if (ai && ai->SelectedWeapon() >= 0)
    {
        d = ai->GetWeaponDirection(ai->SelectedWeapon());
    }
    else if (ai)
    {
        d = ai->Direction();
    }
    return MakeVec(state, d);
}

// the map grid's label at a position (UIMap PositionToAA11: the map, the AI radio) - [x, y] or [x, y, z]
GameValue TriGridPos(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    Vector3 pos;
    if (!GetPos(state, pos, oper1))
    {
        return GameValue(GameStringType(""));
    }
    char buffer[64] = {0};
    PositionToAA11(pos, buffer);
    return GameValue(GameStringType(buffer));
}

/// triSelectionPos [obj, "name", lod] (debug idea 5, 24 Nov 2026) -> [x, y, height above ground] where that named
/// selection of the model is now, as animated (a soldier's hand, a turret's muzzle, a wheel); a selection of several
/// points gives their middle. lod: "memory" (default), "geometry", "fire", "hit", "view", or a LOD number (0 = the
/// nearest drawn one). [] when the object, the LOD or the selection is missing. (modelToWorld does fixed offsets.)
GameValue TriSelectionPos(const GameState* state, GameValuePar oper1)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue empty = state->CreateGameValue(GameArray);
    if (oper1.GetType() != GameArray)
    {
        return empty;
    }
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[1].GetType() != GameString)
    {
        return empty;
    }
    Object* obj = GetObject(a[0]);
    LODShapeWithShadow* lods = obj ? obj->GetShape() : nullptr;
    if (!lods)
    {
        return empty;
    }
    int level = lods->FindMemoryLevel();
    if (a.Size() > 2 && a[2].GetType() == GameScalar)
    {
        level = toInt((GameScalarType)a[2]);
    }
    else if (a.Size() > 2 && a[2].GetType() == GameString)
    {
        const GameStringType which = a[2];
        if (!_stricmp(which, "geometry"))
            level = lods->FindGeometryLevel();
        else if (!_stricmp(which, "fire"))
            level = lods->FindFireGeometryLevel();
        else if (!_stricmp(which, "hit"))
            level = lods->FindHitpoints();
        else if (!_stricmp(which, "view"))
            level = lods->FindViewGeometryLevel();
    }
    if (level < 0 || level >= lods->NLevels())
    {
        return empty;
    }
    const Shape* shape = lods->LevelOpaque(level);
    const GameStringType name = a[1];
    const int sel = shape ? shape->FindNamedSel(name) : -1;
    if (sel < 0 || shape->NamedSel(sel).Size() <= 0)
    {
        return empty;
    }
    const Selection& points = shape->NamedSel(sel);
    const int n = std::min(points.Size(), 256);
    Vector3 sum = VZero;
    for (int i = 0; i < n; i++)
    {
        sum += obj->AnimatePoint(level, points[i]);
    }
    Vector3 w = obj->PositionModelToWorld(sum * (1.0f / n));
    if (GLandscape)
    {
        w[1] -= GLandscape->SurfaceYAboveWater(w.X(), w.Z()); // (height above the ground, as getPos)
    }
    return MakeVec(state, w);
}

namespace
{
GameValue CountList(const GameState* state, const std::map<std::string, int>& counts, int top)
{
    std::vector<std::pair<std::string, int>> v(counts.begin(), counts.end());
    std::sort(v.begin(), v.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    for (int i = 0; i < (int)v.size() && i < top; i++)
    {
        GameValue pairValue = state->CreateGameValue(GameArray);
        GameArrayType& pair = pairValue;
        pair.Add(GameValue(RString(v[i].first.c_str())));
        pair.Add(GameValue((float)v[i].second));
        out.Add(pairValue);
    }
    return value;
}
} // namespace

/// triDropStats (debug idea 17, 24 Nov 2026) -> [alive, of them from drop, [[kind shape, n] x12],
/// [[script, n] x12], particles' simulation ms last frame, ms average] - every particle in the world (smoke, dust,
/// fire puffs the engine makes, and drop's): what they are and which SQS script dropped them ("(no script)" = a
/// drop from a trigger, an init line or the harness). The two times are the Diag exe's (else -1).
GameValue TriDropStats(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    std::map<std::string, int> byShape, byScript;
    int n = 0, dropped = 0;
    for (int i = 0; GWorld && i < GWorld->NCloudlets(); i++)
    {
        const Entity* e = GWorld->GetCloudlet(i);
        if (!e)
        {
            continue;
        }
        n++;
        const CParticle* p = dynamic_cast<const CParticle*>(e);
        const char* shape = e->GetShape() ? (const char*)e->GetShape()->GetName() : "?";
        std::string kind = std::string(p ? "drop " : "engine ") + (shape && *shape ? shape : "?");
        byShape[kind]++;
        if (p)
        {
            dropped++;
            byScript[p->_dropScript.GetLength() > 0 ? (const char*)p->_dropScript : "(no script)"]++;
        }
    }
    out.Add(GameValue((float)n));
    out.Add(GameValue((float)dropped));
    out.Add(CountList(state, byShape, 12));
    out.Add(CountList(state, byScript, 12));
#if POSEIDON_DIAG
    int cn = 0;
    double msLast = 0, msAvg = 0;
    Dev::OpDiag::CloudletCost(cn, msLast, msAvg);
    out.Add(GameValue((float)msLast));
    out.Add(GameValue((float)msAvg));
#else
    out.Add(GameValue(-1.0f));
    out.Add(GameValue(-1.0f));
#endif
    return value;
}

/// triScriptStats (debug idea 12, 24 Nov 2026) -> [seconds measured, [[script, runs, lines/s, ms/s, worst run ms,
/// share of runs stopped at the 100-line cap, @/~ waits/s, flag], ...]] busiest first, then starts a new window.
/// flag "BUSY" = mostly stopped at the cap (a goto loop with no ~ / @), "SLOW" = over 1 ms a second. Diag exe only
/// ([-1, []] elsewhere). diag_script_profile gives the same as JSON.
GameValue TriScriptStats(const GameState* state)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& out = value;
    GameValue listValue = state->CreateGameValue(GameArray);
    GameArrayType& list = listValue;
#if POSEIDON_DIAG
    std::vector<Dev::OpDiag::ScriptStat> st;
    double window = 0;
    Dev::OpDiag::ScriptProfile(st, window, true);
    out.Add(GameValue((float)window));
    for (const auto& s : st)
    {
        GameValue rowValue = state->CreateGameValue(GameArray);
        GameArrayType& row = rowValue;
        row.Add(GameValue(RString(s.name.c_str())));
        row.Add(GameValue((float)s.runs));
        row.Add(GameValue((float)s.linesPerS));
        row.Add(GameValue((float)s.msPerS));
        row.Add(GameValue((float)s.maxMs));
        row.Add(GameValue((float)s.cappedFrac));
        row.Add(GameValue((float)s.waitsPerS));
        row.Add(GameValue(RString(s.flag.c_str())));
        list.Add(rowValue);
    }
#else
    out.Add(GameValue(-1.0f));
#endif
    out.Add(listValue);
    return value;
}

// ---- (from Open Malprave) the dev panel's World tab, the sound overlay, the CPU sampler --------------------------
#include <Poseidon/Dev/Debug/DebugOverlay.hpp>
#include <Poseidon/Dev/Debug/SoundOverlay.hpp>
#include <Poseidon/Dev/Debug/WorldDebugView.hpp>
#include <Poseidon/Dev/Diag/CpuSampler.hpp>
#ifdef _WIN32
#include <windows.h>
#endif

//! triWorldView [bits, range] -> bits: the World tab's views (1 geometry, 2 fire, 4 view, 8 walkable, 16 memory,
//! 32 paths, 64 info, 128 speed, 256 platforms, 512 the island's own objects too)
GameValue TriWorldView(const GameState* state, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const GameArrayType& a = arg;
    const int bits = a.Size() > 0 ? toInt((float)a[0]) : 0;
    Poseidon::Dev::WorldDebug::SetViews(bits, a.Size() > 1 ? (float)a[1] : 0.0f);
    return GameValue((float)bits);
}

//! triDevPanelSelectWorld - put the dev panel's "World" tab in front (open the panel with triSetDevPanel 1, --dev)
GameValue TriDevPanelSelectWorld(const GameState* /*state*/)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    Poseidon::Dev::DebugOverlay::SelectWorldTab();
    return GameValue(1.0f);
}

//! triSoundOverlay 0/1 -> "on"/"off": what is sounding, where, how loud (also Ctrl+Shift+F8)
GameValue TriSoundOverlay(const GameState* /*state*/, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
    const float on = arg;
    Poseidon::Dev::SoundOverlay::SetEnabled(on != 0);
    return GameValue(RString(Poseidon::Dev::SoundOverlay::IsEnabled() ? "on" : "off"));
}

//! triCpuSample s -> the main thread sampled for s seconds; the report goes to <exe folder>\_mw\cpu-sample.txt when
//! done - returns that path, or "" when one is running already
GameValue TriCpuSample(const GameState* /*state*/, GameValuePar arg)
{
    if (DiagToolsRefusedInMp())
        return GameValue();
#ifdef _WIN32
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    std::string path(exe);
    path = path.substr(0, path.find_last_of("\\/") + 1) + "_mw\\cpu-sample.txt";
    // (integration) at most two minutes: the sample buffer is reserved up front (~0.6 MB a second)
    const float s = std::min(static_cast<float>(arg), 120.0f);
    return GameValue(RString(Poseidon::Dev::CpuSampler::Start(s > 0 ? s : 5.0, path.c_str()) ? path.c_str() : ""));
#else
    (void)arg;
    return GameValue(RString(""));
#endif
}
