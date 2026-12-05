// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3 script commands (--arma3).
//
// Arma 3's scripts -- the missions, and above all the function library every mission
// leans on (BIS_fnc_*) -- are written in the SQF of 2013-2024: params, pushBack, apply,
// findIf, isEqualTo, select with ranges and filters, hash maps, vector maths. This file
// adds that language core on top of OFP's evaluator (express.cpp), plus the world and
// object commands Arma 3 content uses most, implemented on CWA's own systems.
//
// Written from the public description of each command (what it takes, what it returns),
// checked against how Arma 3's own scripts call them; no Bohemia code is used.
//
// Three kinds of command live here:
//   - the language core, in C++ with Arma 3's semantics (arrays are references and are
//     changed in place; params declares private variables in the caller's scope);
//   - "macro" commands: an Arma 3 command written as a line of SQF over commands this
//     engine has (setPosWorld = setPosASL, createVehicleCrew = createGroup + createUnit +
//     moveIn*, ...). They run with _this = the operand, or [left, right] for a binary one;
//   - presentation-only commands (UI, curator, Eden editor, cosmetics) are in
//     GameStateExtA3Stubs.cpp.
//
// Code ({...}) is a GameDataCode with --arma3 (typeName "CODE"), still a string to
// every command that runs it.

#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Scripting/ScriptGame.hpp>
#include <Evaluator/ScriptDialect.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Game/Commands/GameStateExtA3Rsc.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/UI/Arma3Menu.hpp>
#include <Poseidon/UI/Controls/UIControls.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/AI/AICenter.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AICore.hpp>
#include <Poseidon/AI/ArcadeTemplate.hpp>
#include <Poseidon/AI/Path/ArcadeWaypoint.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Simulation/DynamicSimulation.hpp>
#include <Poseidon/World/Detection/Detector.hpp>
#include <Poseidon/World/Entities/Weapons/ArtillerySolution.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Weather/WindModel.hpp>
#include <Poseidon/World/Scene/Fireplace.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/World/World.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using namespace Poseidon;

// GameStateExtUi.cpp (outside the anonymous namespace below)
GameValue A3LockNumber(const GameState*, GameValuePar oper1, GameValuePar oper2);
// waypoint getters (GameStateExtWorldWaypoint.cpp), unitPos (GameStateExtGrp.cpp)
GameValue ObjGetUnitPos(const GameState*, GameValuePar oper1);
GameValue A3WeaponState(const GameState*, GameValuePar oper1);   // GameStateExtObj.cpp
GameValue A3WeaponStateArray(const GameState*, GameValuePar oper1); // GameStateExtObj.cpp
GameValue A3IsDamageAllowed(const GameState*, GameValuePar oper1); // GameStateExtObj.cpp
GameValue A3Binocular(const GameState*, GameValuePar oper1);       // GameStateExtObj.cpp
GameValue WaypointGetType(const GameState*, GameValuePar);
GameValue WaypointGetSpeed(const GameState*, GameValuePar);
GameValue WaypointGetBehaviour(const GameState*, GameValuePar);
GameValue WaypointGetCombatMode(const GameState*, GameValuePar);
GameValue WaypointGetFormation(const GameState*, GameValuePar);
GameValue WaypointGetTimeout(const GameState*, GameValuePar);
GameValue WaypointGetStatements(const GameState*, GameValuePar);
GameValue WaypointGetScript(const GameState*, GameValuePar);

GameValue SideResistance(const GameState* state); // GameStateExtUi.cpp

GameValue A1TypeName(const GameState* state, GameValuePar oper1); // GameStateExtA1Config.cpp
GameValue ObjGetVectorDir(const GameState* state, GameValuePar oper1);
GameValue ObjGetVectorUp(const GameState* state, GameValuePar oper1);
GameValue ObjVehicle(const GameState* state, GameValuePar oper1);
bool A1TypeIsKindOf(const RString& type, const RString& base, bool className); // GameStateExt.cpp
GameValue Arma3SetSimpleTaskType(const GameState*, GameValuePar oper1, GameValuePar oper2); // GameStateExtA2.cpp
GameValue Arma3TaskType(const GameState*, GameValuePar oper1);                               // GameStateExtA2.cpp
GameValue Arma3AttachedTo(const GameState*, GameValuePar oper1);                            // GameStateExtA2.cpp
GameValue Arma3AttachedObjects(const GameState* state, GameValuePar oper1);                 // GameStateExtA2.cpp
GameValue Arma3AllVariables(const GameState* state, GameValuePar oper1);                    // GameStateExtA2.cpp
GameValue Arma3SetDiaryRecordText(const GameState*, GameValuePar oper1, GameValuePar oper2); // GameStateExtA2.cpp
GameValue Arma3RemoveDiaryRecord(const GameState*, GameValuePar oper1, GameValuePar oper2);  // GameStateExtA2.cpp
GameValue Arma3DiarySubjectExists(const GameState*, GameValuePar oper1, GameValuePar oper2); // GameStateExtA2.cpp

namespace
{
// ---------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------

GameValue Nil()
{
    return GameValue(new GameDataNil(GameVoid));
}

bool IsCode(GameValuePar v)
{
    return v.GetType() == GameString && v.GetData() && v.GetData()->IsCode();
}

GameValue Code(const RString& text)
{
    if (GameState::s_codeValues)
        return GameValue(new GameDataCode(text));
    return GameValue(text);
}

GameValue Array(const GameState* state)
{
    return state->CreateGameValue(GameArray);
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Upper(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// The type name Arma 3 gives a value ("SCALAR", "CODE", "OBJECT", "HASHMAP", ...).
std::string TypeKey(const GameState* state, GameValuePar v)
{
    if (v.GetNil())
        return "NIL";
    if (v.GetData() && strcmp(v.GetData()->GetTypeName(), "hashmap") == 0)
        return "HASHMAP";
    return (const char*)(RString)A1TypeName(state, v);
}

bool ScalarOf(GameValuePar v, float& out)
{
    if (v.GetType() != GameScalar)
        return false;
    out = (float)v;
    return true;
}

bool Vec3(GameValuePar v, float out[3])
{
    if (v.GetType() != GameArray)
        return false;
    const GameArrayType& a = v;
    if (a.Size() < 2)
        return false;
    for (int i = 0; i < 3; i++)
        out[i] = i < a.Size() && a[i].GetType() == GameScalar ? (float)a[i] : 0.0f;
    return true;
}

GameValue MakeVec(const GameState* state, float x, float y, float z)
{
    GameValue r = Array(state);
    GameArrayType& a = r;
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    a.Add(GameValue(z));
    return r;
}

// A position from an object (ASL) or a position array ([x, y] or [x, y, z]).
bool PositionOf(GameValuePar v, float out[3])
{
    if (v.GetType() == GameObject)
    {
        Object* obj = GetObject(v);
        if (!obj)
            return false;
        const Vector3 p = obj->Position();
        out[0] = p.X();
        out[1] = p.Z();
        out[2] = p.Y();
        return true;
    }
    return Vec3(v, out);
}

// Runs `code` with _x (and _y, _forEachIndex) set in a scope of its own.
GameValue RunWithX(const GameState* state, const RString& code, GameValuePar x, const GameValue* y = nullptr,
                   int index = -1)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_x", x, false, true);
    if (y)
        state->VarSetLocal("_y", *y, false, true);
    if (index >= 0)
        state->VarSetLocal("_forEachIndex", GameValue(static_cast<float>(index)), false, true);
    GameValue result = state->EvaluateMultiple(code);
    state->EndContext();
    return result;
}

bool Failed(const GameState* state)
{
    return state->GetLastError() != EvalOK;
}

bool Writable(const GameState* state, GameValuePar array)
{
    if (array.GetReadOnly())
    {
        state->SetError(EvalBadVar);
        return false;
    }
    return true;
}

GameArrayType& MutableArray(GameValuePar v)
{
    const GameArrayType& a = v;
    return const_cast<GameArrayType&>(a);
}

std::mt19937& Rng()
{
    static std::mt19937 rng{std::random_device{}()};
    return rng;
}

// random [min, mid, max]: a bell around mid, from min to max (the mean of four uniform draws)
GameValue A3RandomGaussian(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() != 3 || a[0].GetType() != GameScalar || a[1].GetType() != GameScalar || a[2].GetType() != GameScalar)
    {
        state->SetError(EvalDim, a.Size(), 3);
        return GameValue(0.0f);
    }
    const float lo = a[0], mid = a[1], hi = a[2];
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    float u = 0.0f;
    for (int i = 0; i < 4; i++)
        u += uniform(Rng());
    u *= 0.25f;
    return GameValue(u < 0.5f ? lo + (mid - lo) * u * 2.0f : mid + (hi - mid) * (u - 0.5f) * 2.0f);
}

// ---------------------------------------------------------------------------------------
// params / param
// ---------------------------------------------------------------------------------------

// Whether `value` passes an Arma 3 type/size filter ([name, default, types, sizes]).
bool PassesFilter(const GameState* state, GameValuePar value, const GameArrayType& spec)
{
    if (spec.Size() > 2 && spec[2].GetType() == GameArray)
    {
        const GameArrayType& types = spec[2];
        if (types.Size() > 0)
        {
            const std::string key = TypeKey(state, value);
            bool ok = false;
            for (int i = 0; i < types.Size() && !ok; i++)
                ok = TypeKey(state, types[i]) == key;
            if (!ok)
                return false;
        }
    }
    if (spec.Size() > 3 && value.GetType() == GameArray)
    {
        const int size = static_cast<const GameArrayType&>(value).Size();
        if (spec[3].GetType() == GameScalar)
            return toInt((float)spec[3]) == size;
        if (spec[3].GetType() == GameArray)
        {
            const GameArrayType& sizes = spec[3];
            if (sizes.Size() == 0)
                return true;
            for (int i = 0; i < sizes.Size(); i++)
                if (sizes[i].GetType() == GameScalar && toInt((float)sizes[i]) == size)
                    return true;
            return false;
        }
    }
    return true;
}

GameValue ParamsOf(const GameState* state, GameValuePar input, GameValuePar oper)
{
    GameArrayType wrapped;
    const GameArrayType* in = nullptr;
    if (input.GetType() == GameArray)
        in = &static_cast<const GameArrayType&>(input);
    else
    {
        if (!input.GetNil())
            wrapped.Add(input);
        in = &wrapped;
    }
    const GameArrayType& specs = oper;
    bool allValid = true;
    for (int i = 0; i < specs.Size(); i++)
    {
        const GameValue& spec = specs[i];
        GameValue value = i < in->Size() ? (*in)[i] : Nil();
        if (spec.GetType() == GameString)
        {
            const RString name = spec;
            if (name.GetLength() == 0)
                continue;
            state->VarSetLocal(name, value, false, true);
            continue;
        }
        if (spec.GetType() != GameArray)
            continue;
        const GameArrayType& s = spec;
        if (s.Size() < 1 || s[0].GetType() != GameString)
            continue;
        const RString name = s[0];
        const GameValue fallback = s.Size() > 1 ? s[1] : Nil();
        if (value.GetNil() || value.GetType() == GameNothing)
            value = fallback;
        else if (!PassesFilter(state, value, s))
        {
            allValid = false;
            value = fallback;
        }
        if (name.GetLength() > 0)
            state->VarSetLocal(name, value, false, true);
    }
    return GameValue(allValid);
}

// playableSlotsNumber side: the mission's playable slots of that side, empty or taken. In Arma 3 this counts
// the slots of the hosted scenario, so a multiplayer mission played here still reports them:
// BIS_fnc_paramRespawnTickets gives tickets only to a side with slots, and MP_GroundSupport04/05 then copy the
// player side's tickets to the enemy ("Set enemy tickets"). With 0 everywhere the copy carried -1 and the
// enemy side started at 0 tickets, so the mission flow ended the scenario as lost after its first check.
GameValue A3PlayableSlotsNumber(const GameState*, GameValuePar oper1)
{
    const TargetSide side = GetSide(oper1);
    int slots = 0;
    const ArcadeTemplate& t = CurrentTemplate;
    for (int g = 0; g < t.groups.Size(); g++)
    {
        const ArcadeGroupInfo& group = t.groups[g];
        for (int u = 0; u < group.units.Size(); u++)
            if (group.units[u].player != APNonplayable && (group.units[u].side == side || group.side == side))
                slots++;
    }
    return GameValue(static_cast<float>(slots));
}

GameValue A3Params(const GameState* state, GameValuePar oper1)
{
    return ParamsOf(state, state->VarGet("_this"), oper1);
}

GameValue A3ParamsBinary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return ParamsOf(state, oper1, oper2);
}

GameValue ParamOf(const GameState* state, GameValuePar input, GameValuePar oper)
{
    GameArrayType wrapped;
    const GameArrayType* in = nullptr;
    if (input.GetType() == GameArray)
        in = &static_cast<const GameArrayType&>(input);
    else
    {
        if (!input.GetNil())
            wrapped.Add(input);
        in = &wrapped;
    }
    GameArrayType spec;
    if (oper.GetType() == GameArray)
        spec = static_cast<const GameArrayType&>(oper);
    else
        spec.Add(oper);
    const int index = spec.Size() > 0 && spec[0].GetType() == GameScalar ? toInt((float)spec[0]) : 0;
    const GameValue fallback = spec.Size() > 1 ? spec[1] : Nil();
    GameValue value = index >= 0 && index < in->Size() ? (*in)[index] : Nil();
    if (value.GetNil() || value.GetType() == GameNothing)
        return fallback;
    GameArrayType filter;
    filter.Add(GameValue(RString("")));
    filter.Add(fallback);
    for (int i = 2; i < spec.Size(); i++)
        filter.Add(spec[i]);
    return PassesFilter(state, value, filter) ? value : fallback;
}

GameValue A3Param(const GameState* state, GameValuePar oper1)
{
    return ParamOf(state, state->VarGet("_this"), oper1);
}

GameValue A3ParamBinary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return ParamOf(state, oper1, oper2);
}

// ---------------------------------------------------------------------------------------
// Arrays
// ---------------------------------------------------------------------------------------

GameValue A3PushBack(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return GameValue(-1.0f);
    GameArrayType& a = MutableArray(oper1);
    a.Add(oper2);
    return GameValue(static_cast<float>(a.Size() - 1));
}

GameValue A3PushBackUnique(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return GameValue(-1.0f);
    GameArrayType& a = MutableArray(oper1);
    for (int i = 0; i < a.Size(); i++)
        if (a[i].IsEqualTo(oper2))
            return GameValue(-1.0f);
    a.Add(oper2);
    return GameValue(static_cast<float>(a.Size() - 1));
}

GameValue A3Append(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return NOTHING;
    const GameArrayType src = static_cast<const GameArrayType&>(oper2); // copy: a append a
    GameArrayType& a = MutableArray(oper1);
    for (int i = 0; i < src.Size(); i++)
        a.Add(src[i]);
    return NOTHING;
}

GameValue A3Apply(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const RString code = oper2;
    GameValue result = Array(state);
    GameArrayType& out = result;
    for (int i = 0; i < a.Size(); i++)
    {
        const GameValue v = RunWithX(state, code, a[i]);
        if (Failed(state))
            break;
        out.Add(v.GetType() == GameNothing ? Nil() : v);
    }
    return result;
}

GameValue A3FindIf(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const RString code = oper2;
    for (int i = 0; i < a.Size(); i++)
    {
        const GameValue v = RunWithX(state, code, a[i]);
        if (Failed(state))
            break;
        if (v.GetType() == GameBool && (bool)v)
            return GameValue(static_cast<float>(i));
    }
    return GameValue(-1.0f);
}

// array select [start, count] / array select {condition}
GameValue A3SelectRange(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const GameArrayType& r = oper2;
    GameValue result = Array(state);
    GameArrayType& out = result;
    if (r.Size() < 1 || r[0].GetType() != GameScalar)
        return result;
    const int start = std::max(0, toInt((float)r[0]));
    const int count = r.Size() > 1 && r[1].GetType() == GameScalar ? toInt((float)r[1]) : a.Size();
    for (int i = start; i < a.Size() && i < start + count; i++)
        out.Add(a[i]);
    return result;
}

GameValue A3SelectFilter(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const RString code = oper2;
    GameValue result = Array(state);
    GameArrayType& out = result;
    for (int i = 0; i < a.Size(); i++)
    {
        const GameValue v = RunWithX(state, code, a[i]);
        if (Failed(state))
            break;
        if (v.GetType() == GameBool && (bool)v)
            out.Add(a[i]);
    }
    return result;
}

GameValue A3DeleteAt(const GameState* state, GameValuePar oper1, GameValuePar oper2);  // hash maps too, below
GameValue A3DeleteRange(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return NOTHING;
    GameArrayType& a = MutableArray(oper1);
    const GameArrayType& r = oper2;
    if (r.Size() < 2)
        return NOTHING;
    const int from = std::clamp(toInt((float)r[0]), 0, a.Size());
    const int count = std::clamp(toInt((float)r[1]), 0, a.Size() - from);
    for (int i = 0; i < count; i++)
        a.Delete(from);
    return NOTHING;
}

GameValue A3Insert(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return NOTHING;
    GameArrayType& a = MutableArray(oper1);
    const GameArrayType& args = oper2;
    if (args.Size() < 2 || args[1].GetType() != GameArray)
        return NOTHING;
    int at = args[0].GetType() == GameScalar ? toInt((float)args[0]) : a.Size();
    if (at < 0 || at > a.Size())
        at = a.Size();
    const bool unique = args.Size() > 2 && args[2].GetType() == GameBool && (bool)args[2];
    const GameArrayType items = static_cast<const GameArrayType&>(args[1]);
    for (int i = 0; i < items.Size(); i++)
    {
        if (unique)
        {
            bool found = false;
            for (int k = 0; k < a.Size() && !found; k++)
                found = a[k].IsEqualTo(items[i]);
            if (found)
                continue;
        }
        a.Insert(at++, items[i]);
    }
    return NOTHING;
}

// try {code} catch {code}: the code runs where it stands (its _this is the caller's, which
// `params` inside it reads). Each try names its scope, and throw -- "throw value" or "if
// (cond) throw value" -- leaves the innermost try through it (as breakOut does, across the
// calls in between); catch then runs its code with _exception set to the value. A throw
// outside any try is ignored, as before.
namespace
{
thread_local int tls_tryDepth = 0;
thread_local bool tls_thrown = false;     // the try that just ended was left by a throw
thread_local GameValue tls_thrownValue;

std::string TryScopeName(int depth)
{
    return "__op_a3_try_" + std::to_string(depth);
}
} // namespace

GameValue A3Try(const GameState* state, GameValuePar oper1)
{
    const int depth = ++tls_tryDepth;
    tls_thrown = false;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    const RString code = RString(("scopeName \"" + TryScopeName(depth) + "\";\n").c_str()) + RString(oper1);
    GameValue ret = state->EvaluateMultiple(code);
    state->EndContext();
    --tls_tryDepth;
    // a throw to this try unwound to here; anything else breaking further keeps going
    return ret;
}

GameValue A3Catch(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!tls_thrown)
        return oper1;
    tls_thrown = false;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    local.VarSet("_exception", tls_thrownValue);
    tls_thrownValue = GameValue();
    const GameValue ret = state->EvaluateMultiple(RString(oper2));
    state->EndContext();
    return ret;
}

GameValue A3Throw(const GameState* state, GameValuePar oper1)
{
    if (tls_tryDepth <= 0)
    {
        LOG_DEBUG(Script, "Arma 3: throw {} outside try (ignored; the script goes on)",
                  (const char*)oper1.GetText());
        return NOTHING;
    }
    tls_thrown = true;
    tls_thrownValue = oper1;
    state->BreakOutWithValue(TryScopeName(tls_tryDepth).c_str(), GameValue(NOTHING));
    return NOTHING;
}

// if (cond) throw value
GameValue A3IfThrow(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const bool test = oper1;
    if (!test)
        return NOTHING;
    return A3Throw(state, oper2);
}

GameValue A3Reverse(const GameState* state, GameValuePar oper1)
{
    if (!Writable(state, oper1))
        return NOTHING;
    GameArrayType& a = MutableArray(oper1);
    for (int i = 0, j = a.Size() - 1; i < j; i++, j--)
    {
        const GameValue t = a[i];
        a[i] = a[j];
        a[j] = t;
    }
    return NOTHING;
}

// Arma 3 orders numbers, strings (case-insensitively) and arrays (by their first element,
// then the next ...); mixed types keep their order.
int CompareSort(const GameValue& a, const GameValue& b)
{
    if (a.GetType() == GameScalar && b.GetType() == GameScalar)
    {
        const float x = a, y = b;
        return x < y ? -1 : x > y ? 1 : 0;
    }
    if (a.GetType() == GameString && b.GetType() == GameString)
        return _stricmp((const char*)(RString)a, (const char*)(RString)b);
    if (a.GetType() == GameArray && b.GetType() == GameArray)
    {
        const GameArrayType& x = a;
        const GameArrayType& y = b;
        for (int i = 0; i < x.Size() && i < y.Size(); i++)
            if (const int c = CompareSort(x[i], y[i]); c != 0)
                return c;
        return x.Size() < y.Size() ? -1 : x.Size() > y.Size() ? 1 : 0;
    }
    return 0;
}

GameValue A3Sort(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!Writable(state, oper1))
        return NOTHING;
    GameArrayType& a = MutableArray(oper1);
    const bool ascending = (bool)oper2;
    std::vector<GameValue> v;
    for (int i = 0; i < a.Size(); i++)
        v.push_back(a[i]);
    std::stable_sort(v.begin(), v.end(), [&](const GameValue& x, const GameValue& y)
                     { return ascending ? CompareSort(x, y) < 0 : CompareSort(x, y) > 0; });
    for (int i = 0; i < a.Size(); i++)
        a[i] = v[static_cast<size_t>(i)];
    return NOTHING;
}

GameValue A3ArrayIntersect(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const GameArrayType& b = oper2;
    GameValue result = Array(state);
    GameArrayType& out = result;
    for (int i = 0; i < a.Size(); i++)
    {
        bool inB = false, already = false;
        for (int k = 0; k < b.Size() && !inB; k++)
            inB = a[i].IsEqualTo(b[k]);
        for (int k = 0; k < out.Size() && !already; k++)
            already = out[k].IsEqualTo(a[i]);
        if (inB && !already)
            out.Add(a[i]);
    }
    return result;
}

GameValue A3SelectRandom(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() == 0)
        return Nil();
    std::uniform_int_distribution<int> d(0, a.Size() - 1);
    return a[d(Rng())];
}

GameValue A3SelectRandomWeighted(const GameState*, GameValuePar oper1)
{
    // [item, weight, item, weight, ...]
    const GameArrayType& a = oper1;
    float total = 0;
    for (int i = 1; i < a.Size(); i += 2)
        if (a[i].GetType() == GameScalar)
            total += std::max(0.0f, (float)a[i]);
    if (total <= 0)
        return Nil();
    std::uniform_real_distribution<float> d(0.0f, total);
    float pick = d(Rng());
    for (int i = 1; i < a.Size(); i += 2)
    {
        pick -= a[i].GetType() == GameScalar ? std::max(0.0f, (float)a[i]) : 0.0f;
        if (pick <= 0)
            return a[i - 1];
    }
    return a[a.Size() - 2];
}

GameValue A3SelectRandomWeightedBinary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    // items selectRandomWeighted weights
    const GameArrayType& items = oper1;
    const GameArrayType& weights = oper2;
    GameValue pairs = Array(state);
    GameArrayType& p = pairs;
    for (int i = 0; i < items.Size() && i < weights.Size(); i++)
    {
        p.Add(items[i]);
        p.Add(weights[i]);
    }
    return A3SelectRandomWeighted(state, pairs);
}

GameValue SelectExtreme(GameValuePar oper1, bool max)
{
    const GameArrayType& a = oper1;
    int best = -1;
    for (int i = 0; i < a.Size(); i++)
    {
        if (a[i].GetType() != GameScalar && a[i].GetType() != GameBool)
            continue;
        if (best < 0 || (max ? (float)a[i] > (float)a[best] : (float)a[i] < (float)a[best]))
            best = i;
    }
    return best < 0 ? Nil() : a[best];
}

GameValue A3SelectMax(const GameState*, GameValuePar oper1)
{
    return SelectExtreme(oper1, true);
}

GameValue A3SelectMin(const GameState*, GameValuePar oper1)
{
    return SelectExtreme(oper1, false);
}

// ---------------------------------------------------------------------------------------
// Comparison and types
// ---------------------------------------------------------------------------------------

bool DeepEqual(const GameState* state, GameValuePar a, GameValuePar b)
{
    if (a.GetNil() || b.GetNil())
        return a.GetNil() && b.GetNil();
    if (TypeKey(state, a) != TypeKey(state, b))
        return false;
    if (a.GetType() == GameArray)
    {
        const GameArrayType& x = a;
        const GameArrayType& y = b;
        if (x.Size() != y.Size())
            return false;
        for (int i = 0; i < x.Size(); i++)
            if (!DeepEqual(state, x[i], y[i]))
                return false;
        return true;
    }
    if (a.GetType() == GameString)
        return strcmp((const char*)(RString)a, (const char*)(RString)b) == 0; // case-sensitive
    return a.IsEqualTo(b);
}

GameValue A3IsEqualTo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return GameValue(DeepEqual(state, oper1, oper2));
}

GameValue A3IsNotEqualTo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return GameValue(!DeepEqual(state, oper1, oper2));
}

GameValue A3IsEqualType(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return GameValue(TypeKey(state, oper1) == TypeKey(state, oper2));
}

GameValue A3IsEqualTypeAll(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    if (a.Size() == 0)
        return GameValue(false);
    const std::string key = TypeKey(state, oper2);
    for (int i = 0; i < a.Size(); i++)
        if (TypeKey(state, a[i]) != key)
            return GameValue(false);
    return GameValue(true);
}

GameValue A3IsEqualTypeAny(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& types = oper2;
    const std::string key = TypeKey(state, oper1);
    for (int i = 0; i < types.Size(); i++)
        if (TypeKey(state, types[i]) == key)
            return GameValue(true);
    return GameValue(false);
}

GameValue A3IsEqualTypeArray(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (oper1.GetType() != GameArray)
        return GameValue(false);
    const GameArrayType& a = oper1;
    const GameArrayType& t = oper2;
    if (a.Size() != t.Size())
        return GameValue(false);
    for (int i = 0; i < a.Size(); i++)
        if (TypeKey(state, a[i]) != TypeKey(state, t[i]))
            return GameValue(false);
    return GameValue(true);
}

GameValue A3IsEqualTypeParams(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    // like isEqualTypeArray, but `value` may be longer, and nil in the template is any
    if (oper1.GetType() != GameArray)
        return GameValue(false);
    const GameArrayType& a = oper1;
    const GameArrayType& t = oper2;
    if (a.Size() < t.Size())
        return GameValue(false);
    for (int i = 0; i < t.Size(); i++)
        if (!t[i].GetNil() && TypeKey(state, a[i]) != TypeKey(state, t[i]))
            return GameValue(false);
    return GameValue(true);
}

// ---------------------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------------------

GameValue A3JoinString(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& a = oper1;
    const std::string sep = (const char*)(RString)oper2;
    std::string out;
    for (int i = 0; i < a.Size(); i++)
    {
        if (i)
            out += sep;
        if (a[i].GetType() == GameString && !IsCode(a[i]))
            out += (const char*)(RString)a[i];
        else
            out += (const char*)a[i].GetText(); // code keeps its braces, as str gives it
    }
    return GameValue(RString(out.c_str()));
}

GameValue A3SplitString(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const std::string text = (const char*)(RString)oper1;
    const std::string seps = (const char*)(RString)oper2;
    GameValue result = Array(state);
    GameArrayType& out = result;
    if (seps.empty())
    {
        for (char c : text)
            out.Add(GameValue(RString(std::string(1, c).c_str())));
        return result;
    }
    std::string cur;
    for (char c : text)
    {
        if (seps.find(c) != std::string::npos)
        {
            if (!cur.empty())
                out.Add(GameValue(RString(cur.c_str())));
            cur.clear();
        }
        else
            cur += c;
    }
    if (!cur.empty())
        out.Add(GameValue(RString(cur.c_str())));
    return result;
}

GameValue A3Trim(const GameState*, GameValuePar oper1)
{
    std::string s = (const char*)(RString)oper1;
    const auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!s.empty() && ws(s.back()))
        s.pop_back();
    size_t start = 0;
    while (start < s.size() && ws(s[start]))
        start++;
    return GameValue(RString(s.substr(start).c_str()));
}

GameValue A3ToLowerAnsi(const GameState*, GameValuePar oper1)
{
    return GameValue(RString(Lower((const char*)(RString)oper1).c_str()));
}

// opMagKey "class": the engine magazine (lower case) an Arma magazine becomes, the class itself when it resolves to
// none. Two names with one key are one magazine to the engine (OP_INV_SYNC matches by it).
GameValue A3OpMagKey(const GameState*, GameValuePar oper1)
{
    const RString name = oper1;
    RString cwa = Poseidon::Arma1Compat::ResolveMagazineClass(name);
    if (cwa.GetLength() == 0)
        cwa = name;
    return GameValue(RString(Lower(cwa.Data()).c_str()));
}

// opArtillerySolve [initSpeed, [charges], distance, height]: Arma 3's artillery computer for kArtilleryFire,
// inRangeOfArtillery and getArtilleryETA (Artillery::Solve) -> [reachable, speed m/s, elevation deg,
// flight s, lifetime s the round must be kept alive for].
GameValue A3OpArtillerySolve(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& args = oper1;
    float initSpeed = 0.0f, distance = 0.0f, height = 0.0f;
    std::vector<float> charges;
    if (args.Size() >= 4)
    {
        ScalarOf(args[0], initSpeed);
        ScalarOf(args[2], distance);
        ScalarOf(args[3], height);
        if (args[1].GetType() == GameArray)
        {
            const GameArrayType& list = args[1];
            for (int i = 0; i < list.Size(); i++)
                if (float c = 0.0f; ScalarOf(list[i], c))
                    charges.push_back(c);
        }
    }
    const Poseidon::Artillery::Solution s = Poseidon::Artillery::Solve(
        initSpeed, charges.empty() ? nullptr : charges.data(), static_cast<int>(charges.size()), distance, height);
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    out.Add(GameValue(s.reachable));
    out.Add(GameValue(s.speed));
    out.Add(GameValue(s.elevation * (180.0f / 3.14159265f)));
    out.Add(GameValue(s.flightTime));
    out.Add(GameValue(Poseidon::Artillery::Lifetime(s.flightTime)));
    return result;
}

// shot opShotKeepAlive seconds: the round lives at least that long (Shot::KeepAliveFor)
GameValue A3OpShotKeepAlive(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (Poseidon::Shot* shot = dyn_cast<Poseidon::Shot>(GetObject(oper1)))
        shot->KeepAliveFor(static_cast<float>(oper2));
    return NOTHING;
}

// isBurning: a fireplace that burns. This engine sets no man or vehicle on fire (no burning state, no fire damage),
// so for them false is the true answer; the feedback system (fn_feedbackMain.fsm, fn_radialRed.sqf) asks it of the
// player in every mission.
GameValue A3IsBurning(const GameState*, GameValuePar oper1)
{
    const Poseidon::Fireplace* fire = dyn_cast<Poseidon::Fireplace>(GetObject(oper1));
    return GameValue(fire != nullptr && fire->Burning());
}

// forceWeatherChange: what `t setOvercast x`, `t setFog x` and `t setRain x` asked for over time is there now
// (Arma 3's missions set the weather and force it at their start; 101 missions).
GameValue A3ForceWeatherChange(const GameState*)
{
    if (GWorld)
        GWorld->ForceWeatherChange();
    return NOTHING;
}

// sunOrMoon: 1 by day, 0 by night, between in the twilight (the sun light's night effect)
GameValue A3SunOrMoon(const GameState*)
{
    const LightSun* sun = GScene ? GScene->MainLight() : nullptr;
    return GameValue(sun ? std::clamp(1.0f - sun->NightEffect(), 0.0f, 1.0f) : 1.0f);
}

// moonPhase date: how much of the moon is lit, 0 new to 1 full -- tonight's moon (the sun light's), whatever the date
GameValue A3MoonPhase(const GameState*, GameValuePar)
{
    const LightSun* sun = GScene ? GScene->MainLight() : nullptr;
    return GameValue(sun ? std::clamp(sun->MoonIllumination(), 0.0f, 1.0f) : 0.5f);
}

// getShotParents projectile: [vehicle or unit that fired it, unit that pulled the trigger]
GameValue A3GetShotParents(const GameState* state, GameValuePar oper1)
{
    EntityAI* owner = nullptr;
    if (const Poseidon::Shot* shot = dyn_cast<Poseidon::Shot>(GetObject(oper1)))
        owner = shot->GetOwner();
    Object* instigator = owner;
    if (owner)
        if (AIUnit* gunner = owner->EffectiveGunnerUnit())
            if (Object* person = dyn_cast<Object>(gunner->GetPerson()))
                instigator = person;
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    out.Add(GameValueExt(static_cast<Object*>(owner)));
    out.Add(GameValueExt(instigator));
    return result;
}

// triggerStatements trigger: [condition, activation, deactivation]; triggerTimeout trigger: [min, mid, max,
// interruptable] -- what the trigger holds (they were fixed answers: ["this", "", ""] and [0, 0, 0, false])
GameValue A3TriggerStatements(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    const Poseidon::Detector* det = dyn_cast<Poseidon::Detector>(GetObject(oper1));
    out.Add(GameValue(det ? det->GetCondition() : RString("this")));
    out.Add(GameValue(det ? det->GetActivationStatement() : RString()));
    out.Add(GameValue(det ? det->GetDeactivationStatement() : RString()));
    return result;
}

GameValue A3TriggerTimeout(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    const Poseidon::Detector* det = dyn_cast<Poseidon::Detector>(GetObject(oper1));
    out.Add(GameValue(det ? det->GetTimeoutMin() : 0.0f));
    out.Add(GameValue(det ? det->GetTimeoutMid() : 0.0f));
    out.Add(GameValue(det ? det->GetTimeoutMax() : 0.0f));
    out.Add(GameValue(det ? det->IsInterruptable() : false));
    return result;
}

// time setWindDir bearing / time setWindStr strength / time setWindForce strength: the mission's wind conditions
// (WindModel::SetConditions, the replicable mission state the closed-form wind is evaluated from). The heading is a
// compass bearing the air travels toward, as windDir reads it; a strength of 1 is a 10 m/s mean, as windStr reads
// it, and no longer grows with the overcast. The change is applied at once: the closed form has no state to blend
// from, so the transition time is not honoured (a ramp would need a blend in the model itself). Arma 3 tells
// setWindForce apart only by its gusts; here both set the mean.
GameValue A3SetWindDir(const GameState*, GameValuePar, GameValuePar oper2)
{
    Poseidon::WindConditions c = GWind.Conditions();
    c.baseDirectionRad = (90.0f - static_cast<float>(oper2)) * (3.14159265f / 180.0f);
    GWind.SetConditions(c);
    return NOTHING;
}

GameValue A3SetWindStrength(const GameState*, GameValuePar, GameValuePar oper2)
{
    Poseidon::WindConditions c = GWind.Conditions();
    c.calmSpeed = std::clamp(static_cast<float>(oper2), 0.0f, 1.0f) * 10.0f;
    c.overcastSpeed = 0.0f;
    GWind.SetConditions(c);
    return NOTHING;
}

GameValue A3ToUpperAnsi(const GameState*, GameValuePar oper1)
{
    return GameValue(RString(Upper((const char*)(RString)oper1).c_str()));
}

GameValue A3StringFind(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const std::string hay = (const char*)(RString)oper1;
    const std::string needle = (const char*)(RString)oper2;
    const size_t at = hay.find(needle);
    return GameValue(at == std::string::npos ? -1.0f : static_cast<float>(at));
}

GameValue A3StringFindFrom(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    // string find [needle, startIndex]
    const std::string hay = (const char*)(RString)oper1;
    const GameArrayType& a = oper2;
    if (a.Size() < 1 || a[0].GetType() != GameString)
        return GameValue(-1.0f);
    const std::string needle = (const char*)(RString)a[0];
    const size_t from = a.Size() > 1 && a[1].GetType() == GameScalar ? static_cast<size_t>(std::max(0, toInt((float)a[1]))) : 0;
    const size_t at = from <= hay.size() ? hay.find(needle, from) : std::string::npos;
    return GameValue(at == std::string::npos ? -1.0f : static_cast<float>(at));
}

GameValue A3StringIn(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const std::string needle = (const char*)(RString)oper1;
    const std::string hay = (const char*)(RString)oper2;
    return GameValue(hay.find(needle) != std::string::npos);
}

// string select [start, length]
GameValue A3StringSelectRange(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const std::string s = (const char*)(RString)oper1;
    const GameArrayType& r = oper2;
    if (r.Size() < 1 || r[0].GetType() != GameScalar)
        return GameValue(RString(""));
    const int start = std::max(0, toInt((float)r[0]));
    if (start >= static_cast<int>(s.size()))
        return GameValue(RString(""));
    const int len = r.Size() > 1 && r[1].GetType() == GameScalar ? std::max(0, toInt((float)r[1]))
                                                                  : static_cast<int>(s.size()) - start;
    return GameValue(RString(s.substr(static_cast<size_t>(start), static_cast<size_t>(len)).c_str()));
}

GameValue A3ToFixed(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(toInt((float)oper2), 0, 20), (float)oper1);
    return GameValue(RString(buf));
}

GameValue A3Endl(const GameState*)
{
    return GameValue(RString("\r\n"));
}

// ---------------------------------------------------------------------------------------
// Numbers and vectors
// ---------------------------------------------------------------------------------------

GameValue A3LinearConversion(const GameState*, GameValuePar oper1)
{
    // [minFrom, maxFrom, value, minTo, maxTo, clip]
    const GameArrayType& a = oper1;
    if (a.Size() < 5)
        return GameValue(0.0f);
    const float f0 = a[0], f1 = a[1], v = a[2], t0 = a[3], t1 = a[4];
    const bool clip = a.Size() > 5 && a[5].GetType() == GameBool && (bool)a[5];
    float k = std::fabs(f1 - f0) > 1e-12f ? (v - f0) / (f1 - f0) : 0.0f;
    if (clip)
        k = std::clamp(k, 0.0f, 1.0f);
    return GameValue(t0 + (t1 - t0) * k);
}

#define VEC_BINARY(Name, Expr)                                                         \
    GameValue Name(const GameState* state, GameValuePar oper1, GameValuePar oper2)       \
    {                                                                                  \
        float a[3], b[3];                                                              \
        if (!Vec3(oper1, a) || !Vec3(oper2, b))                                        \
            return MakeVec(state, 0, 0, 0);                                            \
        Expr                                                                           \
    }

VEC_BINARY(A3VectorAdd, return MakeVec(state, a[0] + b[0], a[1] + b[1], a[2] + b[2]);)
VEC_BINARY(A3VectorDiff, return MakeVec(state, a[0] - b[0], a[1] - b[1], a[2] - b[2]);)
VEC_BINARY(A3VectorCross,
           return MakeVec(state, a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]);)

GameValue A3VectorDot(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!Vec3(oper1, a) || !Vec3(oper2, b))
        return GameValue(0.0f);
    return GameValue(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]);
}

GameValue A3VectorMultiply(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    float a[3];
    if (!Vec3(oper1, a))
        return MakeVec(state, 0, 0, 0);
    const float k = oper2;
    return MakeVec(state, a[0] * k, a[1] * k, a[2] * k);
}

float Length(const float a[3])
{
    return std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
}

GameValue A3VectorMagnitude(const GameState*, GameValuePar oper1)
{
    float a[3];
    return GameValue(Vec3(oper1, a) ? Length(a) : 0.0f);
}

GameValue A3VectorMagnitudeSqr(const GameState*, GameValuePar oper1)
{
    float a[3];
    return GameValue(Vec3(oper1, a) ? a[0] * a[0] + a[1] * a[1] + a[2] * a[2] : 0.0f);
}

GameValue A3VectorNormalized(const GameState* state, GameValuePar oper1)
{
    float a[3];
    if (!Vec3(oper1, a))
        return MakeVec(state, 0, 0, 0);
    const float l = Length(a);
    if (l < 1e-12f)
        return MakeVec(state, 0, 0, 0);
    return MakeVec(state, a[0] / l, a[1] / l, a[2] / l);
}

GameValue A3VectorDistance(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!Vec3(oper1, a) || !Vec3(oper2, b))
        return GameValue(0.0f);
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return GameValue(Length(d));
}

GameValue A3VectorDistanceSqr(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!Vec3(oper1, a) || !Vec3(oper2, b))
        return GameValue(0.0f);
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return GameValue(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

GameValue A3VectorFromTo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!Vec3(oper1, a) || !Vec3(oper2, b))
        return MakeVec(state, 0, 0, 0);
    float d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const float l = Length(d);
    if (l < 1e-12f)
        return MakeVec(state, 0, 0, 0);
    return MakeVec(state, d[0] / l, d[1] / l, d[2] / l);
}

GameValue A3VectorCos(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!Vec3(oper1, a) || !Vec3(oper2, b))
        return GameValue(0.0f);
    const float la = Length(a), lb = Length(b);
    if (la < 1e-12f || lb < 1e-12f)
        return GameValue(0.0f);
    return GameValue((a[0] * b[0] + a[1] * b[1] + a[2] * b[2]) / (la * lb));
}

GameValue A3VectorLinearConversion(const GameState* state, GameValuePar oper1)
{
    // [rangeFrom, rangeTo, value, vectorFrom, vectorTo, clip]
    const GameArrayType& a = oper1;
    float v0[3], v1[3];
    if (a.Size() < 5 || !Vec3(a[3], v0) || !Vec3(a[4], v1))
        return MakeVec(state, 0, 0, 0);
    const float f0 = a[0], f1 = a[1], v = a[2];
    float k = std::fabs(f1 - f0) > 1e-12f ? (v - f0) / (f1 - f0) : 0.0f;
    if (a.Size() > 5 && a[5].GetType() == GameBool && (bool)a[5])
        k = std::clamp(k, 0.0f, 1.0f);
    return MakeVec(state, v0[0] + (v1[0] - v0[0]) * k, v0[1] + (v1[1] - v0[1]) * k, v0[2] + (v1[2] - v0[2]) * k);
}

GameValue A3Distance2D(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!PositionOf(oper1, a) || !PositionOf(oper2, b))
        return GameValue(1e10f);
    return GameValue(std::hypot(a[0] - b[0], a[1] - b[1]));
}

GameValue A3DistanceSqr(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float a[3], b[3];
    if (!PositionOf(oper1, a) || !PositionOf(oper2, b))
        return GameValue(1e20f);
    const float d[3] = {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    return GameValue(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
}

// object getRelDir position: the direction to the position, relative to the object's
float RelDir(Object* obj, const float target[3])
{
    const Vector3 p = obj->Position();
    const Vector3 dir = obj->Direction();
    const float to = std::atan2(target[0] - p.X(), target[1] - p.Z());
    const float heading = std::atan2(dir.X(), dir.Z());
    float deg = (to - heading) * 180.0f / 3.14159265f;
    deg = std::fmod(deg, 360.0f);
    if (deg < 0)
        deg += 360.0f;
    return deg;
}

GameValue A3GetRelDir(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    float t[3];
    if (!obj || !PositionOf(oper2, t))
        return GameValue(0.0f);
    return GameValue(RelDir(obj, t));
}

GameValue A3GetDirTo(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    // pos1 getDir pos2: compass direction from one to the other
    float a[3], b[3];
    if (!PositionOf(oper1, a) || !PositionOf(oper2, b))
        return GameValue(0.0f);
    float deg = std::atan2(b[0] - a[0], b[1] - a[1]) * 180.0f / 3.14159265f;
    if (deg < 0)
        deg += 360.0f;
    return GameValue(deg);
}

// object/position getPos [distance, heading]
GameValue A3GetPosRel(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    float p[3];
    const GameArrayType& a = oper2;
    if (!PositionOf(oper1, p) || a.Size() < 2)
        return MakeVec(state, 0, 0, 0);
    const float dist = a[0], dir = (float)a[1] * 3.14159265f / 180.0f;
    const float x = p[0] + std::sin(dir) * dist, y = p[1] + std::cos(dir) * dist;
    return MakeVec(state, x, y, 0.0f);
}

GameValue A3GetRelPos(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    // object getRelPos [distance, direction relative to the object]
    Object* obj = GetObject(oper1);
    const GameArrayType& a = oper2;
    if (!obj || a.Size() < 2)
        return MakeVec(state, 0, 0, 0);
    const Vector3 p = obj->Position();
    const Vector3 d = obj->Direction();
    const float heading = std::atan2(d.X(), d.Z());
    const float dir = heading + (float)a[1] * 3.14159265f / 180.0f;
    const float dist = a[0];
    return MakeVec(state, p.X() + std::sin(dir) * dist, p.Z() + std::cos(dir) * dist, 0.0f);
}

GameValue A3TerrainHeightASL(const GameState*, GameValuePar oper1)
{
    float p[3];
    if (!Vec3(oper1, p) || !GLandscape)
        return GameValue(0.0f);
    return GameValue(GLandscape->SurfaceY(p[0], p[1]));
}

GameValue A3WorldToModel(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    float p[3];
    if (!obj || !Vec3(oper2, p))
        return MakeVec(state, 0, 0, 0);
    // worldToModel takes AGL: lift it to world height first
    const float ground = GLandscape ? GLandscape->SurfaceYAboveWater(p[0], p[1]) : 0.0f;
    const Matrix4 inv = obj->GetInvTransform();
    Vector3 m;
    m.SetFastTransform(inv, Vector3(p[0], p[2] + ground, p[1]));
    return MakeVec(state, m.X(), m.Z(), m.Y());
}

GameValue A3VectorModelToWorld(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    float v[3];
    if (!obj || !Vec3(oper2, v))
        return MakeVec(state, 0, 0, 0);
    const Vector3 w = obj->DirectionModelToWorld(Vector3(v[0], v[2], v[1]));
    return MakeVec(state, w.X(), w.Z(), w.Y());
}

GameValue A3VectorWorldToModel(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    float v[3];
    if (!obj || !Vec3(oper2, v))
        return MakeVec(state, 0, 0, 0);
    const Matrix4 inv = obj->GetInvTransform();
    Vector3 m;
    m.SetRotate(inv, Vector3(v[0], v[2], v[1]));
    return MakeVec(state, m.X(), m.Z(), m.Y());
}

// position inArea [center, a, b, angle, isRectangle, c] / inArea marker / inArea trigger
bool InArea(const GameState* state, const float p[3], GameValuePar area)
{
    float c[3] = {0, 0, 0};
    float a = 0, b = 0, angle = 0;
    bool rect = false;
    if (area.GetType() == GameArray)
    {
        const GameArrayType& s = area;
        if (s.Size() < 3 || !PositionOf(s[0], c))
            return false;
        a = s[1];
        b = s[2];
        angle = s.Size() > 3 ? (float)s[3] : 0.0f;
        rect = s.Size() > 4 && s[4].GetType() == GameBool && (bool)s[4];
    }
    else if (area.GetType() == GameString)
    {
        // a marker: its position, size, direction and shape
        GameState* gs = const_cast<GameState*>(state);
        GameVarSpace local(state->GetContext());
        state->BeginContext(&local);
        state->VarSetLocal("_m", area, false, true);
        const GameValue info = gs->EvaluateMultiple(
            "[getMarkerPos _m, getMarkerSize _m, markerDir _m, markerShape _m]");
        state->EndContext();
        if (info.GetType() != GameArray)
            return false;
        const GameArrayType& i = info;
        if (i.Size() < 4 || !PositionOf(i[0], c) || i[1].GetType() != GameArray)
            return false;
        const GameArrayType& size = i[1];
        a = size.Size() > 0 ? (float)size[0] : 0.0f;
        b = size.Size() > 1 ? (float)size[1] : 0.0f;
        angle = i[2].GetType() == GameScalar ? (float)i[2] : 0.0f;
        rect = i[3].GetType() == GameString && _stricmp((const char*)(RString)i[3], "RECTANGLE") == 0;
    }
    else if (area.GetType() == GameObject)
    {
        // a trigger: [position, a, b, angle, rectangular] from triggerArea
        GameVarSpace local(state->GetContext());
        state->BeginContext(&local);
        state->VarSetLocal("_t", area, false, true);
        const GameValue info = const_cast<GameState*>(state)->EvaluateMultiple("[getPosASL _t] + triggerArea _t");
        state->EndContext();
        if (info.GetType() != GameArray)
            return false;
        const GameArrayType& i = info;
        if (i.Size() < 5 || !PositionOf(i[0], c))
            return false;
        a = i[1];
        b = i[2];
        angle = i[3];
        rect = i[4].GetType() == GameBool && (bool)i[4];
    }
    else
        return false;
    const float rad = -angle * 3.14159265f / 180.0f;
    const float dx = p[0] - c[0], dy = p[1] - c[1];
    const float x = dx * std::cos(rad) - dy * std::sin(rad);
    const float y = dx * std::sin(rad) + dy * std::cos(rad);
    if (a <= 0 || b <= 0)
        return false;
    if (rect)
        return std::fabs(x) <= a && std::fabs(y) <= b;
    return (x * x) / (a * a) + (y * y) / (b * b) <= 1.0f;
}

GameValue A3InArea(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    float p[3];
    if (!PositionOf(oper1, p))
        return GameValue(false);
    return GameValue(InArea(state, p, oper2));
}

GameValue A3InAreaArray(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& items = oper1;
    GameValue result = Array(state);
    GameArrayType& out = result;
    for (int i = 0; i < items.Size(); i++)
    {
        float p[3];
        if (PositionOf(items[i], p) && InArea(state, p, oper2))
            out.Add(items[i]);
    }
    return result;
}

GameValue A3InPolygon(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    float p[3];
    if (!PositionOf(oper1, p))
        return GameValue(false);
    const GameArrayType& poly = oper2;
    bool inside = false;
    for (int i = 0, j = poly.Size() - 1; i < poly.Size(); j = i++)
    {
        float a[3], b[3];
        if (!Vec3(poly[i], a) || !Vec3(poly[j], b))
            continue;
        if (((a[1] > p[1]) != (b[1] > p[1])) && (p[0] < (b[0] - a[0]) * (p[1] - a[1]) / (b[1] - a[1]) + a[0]))
            inside = !inside;
    }
    return GameValue(inside);
}

// ---------------------------------------------------------------------------------------
// Markers (the mission's marker list, markersMap)
// ---------------------------------------------------------------------------------------

const ArcadeMarkerInfo* FindMarker(GameValuePar name)
{
    const RString n = name;
    for (int i = 0; i < markersMap.Size(); i++)
        if (_stricmp(markersMap[i].name, n) == 0)
            return &markersMap[i];
    return nullptr;
}

GameValue A3MarkerShape(const GameState*, GameValuePar oper1)
{
    const ArcadeMarkerInfo* m = FindMarker(oper1);
    const char* shape = !m                                ? ""
                        : m->markerType == MTRectangle    ? "RECTANGLE"
                        : m->markerType == MTEllipse      ? "ELLIPSE"
                                                          : "ICON";
    return GameValue(RString(shape));
}

GameValue A3MarkerText(const GameState*, GameValuePar oper1)
{
    const ArcadeMarkerInfo* m = FindMarker(oper1);
    return GameValue(m ? m->text : RString(""));
}

GameValue A3MarkerBrush(const GameState*, GameValuePar oper1)
{
    const ArcadeMarkerInfo* m = FindMarker(oper1);
    return GameValue(m ? m->fillName : RString(""));
}

GameValue A3AllMapMarkers(const GameState* state)
{
    GameValue result = Array(state);
    GameArrayType& out = result;
    for (int i = 0; i < markersMap.Size(); i++)
        out.Add(GameValue(markersMap[i].name));
    return result;
}

// ---------------------------------------------------------------------------------------
// Hash maps
// ---------------------------------------------------------------------------------------

const GameType GameHashMap(0x8000);

struct HashEntry
{
    GameValue key;
    GameValue value;
};

class GameDataHashMap : public GameData
{
  public:
    std::map<std::string, HashEntry> entries;
    bool readOnly = false;

    GameType GetType() const override { return GameHashMap; }
    RString GetText() const override
    {
        std::string s = "[";
        bool first = true;
        for (const auto& [k, e] : entries)
        {
            s += std::string(first ? "" : ",") + "[" + (const char*)e.key.GetText() + "," + (const char*)e.value.GetText() + "]";
            first = false;
        }
        return RString((s + "]").c_str());
    }
    bool IsEqualTo(const GameData* data) const override { return data == this; }
    const char* GetTypeName() const override { return "hashmap"; }
    GameData* Clone() const override { return new GameDataHashMap(*this); }
};

GameDataHashMap* MapOf(GameValuePar v)
{
    if (v.GetType() != GameHashMap)
        return nullptr;
    return static_cast<GameDataHashMap*>(v.GetData());
}

// Arma 3 keys strings case-sensitively and compares numbers, sides, objects... by value.
std::string HashKey(const GameState* state, GameValuePar key)
{
    std::string k = TypeKey(state, key) + ":";
    if (key.GetType() == GameString)
        k += (const char*)(RString)key;
    else
        k += (const char*)key.GetText();
    return k;
}

GameData* CreateGameDataHashMap()
{
    return new GameDataHashMap();
}

GameValue A3CreateHashMap(const GameState*)
{
    return GameValue(new GameDataHashMap());
}

GameValue A3CreateHashMapFromArray(const GameState* state, GameValuePar oper1)
{
    auto* map = new GameDataHashMap();
    const GameArrayType& a = oper1;
    for (int i = 0; i < a.Size(); i++)
    {
        if (a[i].GetType() != GameArray)
            continue;
        const GameArrayType& pair = a[i];
        if (pair.Size() < 1)
            continue;
        map->entries[HashKey(state, pair[0])] = {pair[0], pair.Size() > 1 ? pair[1] : Nil()};
    }
    return GameValue(map);
}

GameValue A3CreateHashMapFromKeys(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    // keys createHashMapFromArray values
    auto* map = new GameDataHashMap();
    const GameArrayType& k = oper1;
    const GameArrayType& v = oper2;
    for (int i = 0; i < k.Size(); i++)
        map->entries[HashKey(state, k[i])] = {k[i], i < v.Size() ? v[i] : Nil()};
    return GameValue(map);
}

GameValue A3HashGet(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    if (!map)
        return Nil();
    const auto it = map->entries.find(HashKey(state, oper2));
    return it == map->entries.end() ? Nil() : it->second.value;
}

GameValue A3HashGetOrDefault(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    const GameArrayType& a = oper2;
    if (!map || a.Size() < 1)
        return Nil();
    const auto it = map->entries.find(HashKey(state, a[0]));
    if (it != map->entries.end())
        return it->second.value;
    const GameValue fallback = a.Size() > 1 ? a[1] : Nil();
    if (a.Size() > 2 && a[2].GetType() == GameBool && (bool)a[2])
        map->entries[HashKey(state, a[0])] = {a[0], fallback};
    return fallback;
}

GameValue A3HashSet(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    const GameArrayType& a = oper2;
    if (!map || a.Size() < 2)
        return GameValue(false);
    const std::string key = HashKey(state, a[0]);
    const bool existed = map->entries.count(key) > 0;
    const bool insertOnly = a.Size() > 2 && a[2].GetType() == GameBool && (bool)a[2];
    if (existed && insertOnly)
        return GameValue(true);
    map->entries[key] = {a[0], a[1]};
    return GameValue(existed);
}

GameValue A3HashKeys(const GameState* state, GameValuePar oper1)
{
    GameValue result = Array(state);
    GameArrayType& out = result;
    if (GameDataHashMap* map = MapOf(oper1))
        for (const auto& [k, e] : map->entries)
            out.Add(e.key);
    return result;
}

GameValue A3HashValues(const GameState* state, GameValuePar oper1)
{
    GameValue result = Array(state);
    GameArrayType& out = result;
    if (GameDataHashMap* map = MapOf(oper1))
        for (const auto& [k, e] : map->entries)
            out.Add(e.value);
    return result;
}

GameValue A3HashCount(const GameState*, GameValuePar oper1)
{
    GameDataHashMap* map = MapOf(oper1);
    return GameValue(map ? static_cast<float>(map->entries.size()) : 0.0f);
}

GameValue A3HashIn(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper2);
    return GameValue(map && map->entries.count(HashKey(state, oper1)) > 0);
}

GameValue A3HashToArray(const GameState* state, GameValuePar oper1)
{
    // [keys, values]
    GameValue result = Array(state);
    GameArrayType& out = result;
    out.Add(A3HashKeys(state, oper1));
    out.Add(A3HashValues(state, oper1));
    return result;
}

GameValue A3HashMerge(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* dst = MapOf(oper1);
    GameDataHashMap* src = nullptr;
    bool overwrite = false;
    if (oper2.GetType() == GameArray)
    {
        const GameArrayType& a = oper2;
        if (a.Size() > 0)
            src = MapOf(a[0]);
        overwrite = a.Size() > 1 && a[1].GetType() == GameBool && (bool)a[1];
    }
    else
        src = MapOf(oper2);
    if (!dst || !src)
        return NOTHING;
    for (const auto& [k, e] : src->entries)
        if (overwrite || !dst->entries.count(k))
            dst->entries[k] = e;
    return NOTHING;
}

GameValue A3HashForEach(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper2);
    if (!map)
        return NOTHING;
    const RString code = oper1;
    const auto copy = map->entries; // the code may change the map
    for (const auto& [k, e] : copy)
    {
        RunWithX(state, code, e.key, &e.value);
        if (Failed(state))
            break;
    }
    return NOTHING;
}

GameValue A3HashApply(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    GameValue result = Array(state);
    GameArrayType& out = result;
    if (!map)
        return result;
    const RString code = oper2;
    const auto copy = map->entries;
    for (const auto& [k, e] : copy)
    {
        const GameValue v = RunWithX(state, code, e.key, &e.value);
        if (Failed(state))
            break;
        out.Add(v);
    }
    return result;
}

GameValue A3HashSelectFilter(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    auto* out = new GameDataHashMap();
    GameValue result(out);
    if (!map)
        return result;
    const RString code = oper2;
    const auto copy = map->entries;
    for (const auto& [k, e] : copy)
    {
        const GameValue v = RunWithX(state, code, e.key, &e.value);
        if (Failed(state))
            break;
        if (v.GetType() == GameBool && (bool)v)
            out->entries[k] = e;
    }
    return result;
}

GameValue A3HashFindIf(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameDataHashMap* map = MapOf(oper1);
    if (!map)
        return Nil();
    const RString code = oper2;
    const auto copy = map->entries;
    for (const auto& [k, e] : copy)
    {
        const GameValue v = RunWithX(state, code, e.key, &e.value);
        if (Failed(state))
            break;
        if (v.GetType() == GameBool && (bool)v)
            return e.key;
    }
    return Nil();
}

GameValue A3DeleteAtImpl(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (GameDataHashMap* map = MapOf(oper1))
    {
        const auto it = map->entries.find(HashKey(state, oper2));
        if (it == map->entries.end())
            return Nil();
        const GameValue v = it->second.value;
        map->entries.erase(it);
        return v;
    }
    if (oper1.GetType() != GameArray || oper2.GetType() != GameScalar || !Writable(state, oper1))
        return Nil();
    GameArrayType& a = MutableArray(oper1);
    const int i = toInt((float)oper2);
    if (i < 0 || i >= a.Size())
        return Nil();
    const GameValue v = a[i];
    a.Delete(i);
    return v;
}

GameValue A3CountHashOrString(const GameState* state, GameValuePar oper1)
{
    return A3HashCount(state, oper1);
}

// ---------------------------------------------------------------------------------------
// Scripts
// ---------------------------------------------------------------------------------------

GameValue A3CompileFinal(const GameState*, GameValuePar oper1)
{
    if (oper1.GetType() == GameString)
        return Code((RString)oper1);
    return oper1;
}

// Every entity of the mission -- units, vehicles, objects, logics -- for allMissionObjects
// (allUnits leaves out logics and empty objects).
GameValue A3AllEntities(const GameState* state)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& array = result;
    if (!GWorld)
        return result;
    const auto add = [&](Entity* e) {
        if (e && !e->IsDammageDestroyed() && dyn_cast<EntityAI>(e))
            array.Add(GameValueExt(static_cast<Object*>(e)));
    };
    for (int i = 0; i < GWorld->NVehicles(); i++)
        add(GWorld->GetVehicle(i));
    for (int i = 0; i < GWorld->NOutVehicles(); i++)
        add(GWorld->GetOutVehicle(i));
    return result;
}

// entities / allMissionObjects: every entity (logics and modules too) and every unit with its
// vehicle, of any of `kinds` (all of them when there are none). Native: as SQF these took 0.6 s
// a call on pushBackUnique and isKindOf with Old Man's 6000 entities, and it calls entities a
// dozen times for each of its 62 areas. Each class is tested against each kind once.
GameValue A3EntitiesOf(const GameState* state, const std::vector<RString>& kinds)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& array = result;
    std::unordered_set<Object*> seen;
    std::unordered_map<const EntityType*, bool> ofKind;
    const auto add = [&](Object* obj)
    {
        if (!obj || !seen.insert(obj).second)
            return;
        if (!kinds.empty())
        {
            const Entity* entity = dyn_cast<Entity>(obj);
            const EntityType* entityType = entity ? entity->GetNonAIType() : nullptr;
            auto it = ofKind.find(entityType);
            if (it == ofKind.end())
            {
                // a class's ancestry does not change: each answer is kept for the session
                static std::unordered_map<std::string, bool> kindOfClass;
                const RString type = entityType ? RString(entityType->GetName()) : RString();
                bool any = false;
                for (const RString& kind : kinds)
                {
                    std::string key = std::string(type.GetLength() > 0 ? (const char*)type : "") + '|' +
                                      (kind.GetLength() > 0 ? (const char*)kind : "");
                    for (char& c : key)
                        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                    auto known = kindOfClass.find(key);
                    if (known == kindOfClass.end())
                        known = kindOfClass.emplace(key, A1TypeIsKindOf(type, kind, false)).first;
                    if ((any = known->second))
                        break;
                }
                it = ofKind.emplace(entityType, any).first;
            }
            if (!it->second)
                return;
        }
        array.Add(GameValueExt(obj));
    };
    const GameValue all = A3AllEntities(state);
    const GameArrayType& entities = all;
    for (int i = 0; i < entities.Size(); i++)
        add(GetObject(entities[i]));
    const GameValue units = state->Evaluate("allUnits");
    const GameArrayType& men = units;
    for (int i = 0; i < men.Size(); i++)
    {
        add(GetObject(ObjVehicle(state, men[i])));
        add(GetObject(men[i]));
    }
    return result;
}

GameValue A3EntitiesOfKind(const GameState* state, GameValuePar oper1)
{
    std::vector<RString> kinds;
    if (const RString kind = oper1; kind.GetLength() > 0)
        kinds.push_back(kind);
    return A3EntitiesOf(state, kinds);
}

// entities [[include...], [exclude...], withCrew, excludeDead]: the excludes and flags are not read
GameValue A3EntitiesOfKinds(const GameState* state, GameValuePar oper1)
{
    std::vector<RString> kinds;
    const GameArrayType& args = oper1;
    if (args.Size() > 0 && args[0].GetType() == GameArray)
    {
        const GameArrayType& include = args[0];
        for (int i = 0; i < include.Size(); i++)
            if (include[i].GetType() == GameString)
                kinds.push_back(include[i]);
    }
    return A3EntitiesOf(state, kinds);
}

GameValue A3ScriptNull(const GameState*)
{
    // script handles are numbers here; -1 is no script (scriptDone -1 is true)
    return GameValue(-1.0f);
}

// a && {b} / a || {b}: the right side runs only when it decides the result
GameValue RunCode(const GameState* state, const RString& code)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    const GameValue r = state->EvaluateMultiple(code);
    state->EndContext();
    return r;
}

GameValue A3LazyAnd(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (!(bool)oper1)
        return GameValue(false);
    const GameValue r = RunCode(state, (RString)oper2);
    return GameValue(r.GetType() == GameBool && (bool)r);
}

GameValue A3LazyOr(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if ((bool)oper1)
        return GameValue(true);
    const GameValue r = RunCode(state, (RString)oper2);
    return GameValue(r.GetType() == GameBool && (bool)r);
}

// ---------------------------------------------------------------------------------------
// Mission event handlers (addMissionEventHandler)
// ---------------------------------------------------------------------------------------

struct MissionHandler
{
    int id;
    std::string type; // lower case
    RString code;
    int errors = 0;
};

struct MissionHandlers
{
    std::string mission;
    std::vector<MissionHandler> list;
    int next = 0;
};

MissionHandlers& Handlers()
{
    static MissionHandlers h;
    return h;
}

GameValue A3AddMissionEventHandler(const GameState*, GameValuePar oper1)
{
    // [type, code(, arguments)]
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameString)
        return GameValue(-1.0f);
    MissionHandlers& h = Handlers();
    MissionHandler handler;
    handler.id = h.next++;
    handler.type = Lower((const char*)(RString)a[0]);
    handler.code = a[1].GetType() == GameString ? (RString)a[1] : RString("");
    h.list.push_back(handler);
    return GameValue(static_cast<float>(handler.id));
}

GameValue A3RemoveMissionEventHandler(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameString || a[1].GetType() != GameScalar)
        return NOTHING;
    const std::string type = Lower((const char*)(RString)a[0]);
    const int id = toInt((float)a[1]);
    auto& list = Handlers().list;
    list.erase(std::remove_if(list.begin(), list.end(), [&](const MissionHandler& m) { return m.id == id && m.type == type; }),
               list.end());
    return NOTHING;
}

GameValue A3RemoveAllMissionEventHandlers(const GameState*, GameValuePar oper1)
{
    const std::string type = Lower((const char*)(RString)oper1);
    auto& list = Handlers().list;
    list.erase(std::remove_if(list.begin(), list.end(), [&](const MissionHandler& m) { return m.type == type; }), list.end());
    return NOTHING;
}

// Music event handlers (addMusicEventHandler ["MusicStart" | "MusicStop", code]). The code gets
// _this = [CfgMusic class, handler id]. Fired from Arma3RuntimeSimulate when the music track starts or ends:
// missions loop a track with it (Showcase_Infantry restarts its track on MusicStop) or wait for a piece to finish.
struct MusicHandlers
{
    std::vector<MissionHandler> list;
    int next = 0;
    bool playing = false;
    RString track; // the class that is playing, as playMusic named it
};

MusicHandlers& MusicEvents()
{
    static MusicHandlers h;
    return h;
}

GameValue A3AddMusicEventHandler(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameString)
        return GameValue(-1.0f);
    MusicHandlers& h = MusicEvents();
    MissionHandler handler;
    handler.id = h.next++;
    handler.type = Lower((const char*)(RString)a[0]);
    handler.code = a[1].GetType() == GameString ? (RString)a[1] : RString("");
    h.list.push_back(handler);
    return GameValue(static_cast<float>(handler.id));
}

GameValue A3RemoveMusicEventHandler(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2 || a[0].GetType() != GameString || a[1].GetType() != GameScalar)
        return NOTHING;
    const std::string type = Lower((const char*)(RString)a[0]);
    const int id = toInt((float)a[1]);
    auto& list = MusicEvents().list;
    list.erase(std::remove_if(list.begin(), list.end(), [&](const MissionHandler& m) { return m.id == id && m.type == type; }),
               list.end());
    return NOTHING;
}

GameValue A3RemoveAllMusicEventHandlers(const GameState*, GameValuePar oper1)
{
    const std::string type = Lower((const char*)(RString)oper1);
    auto& list = MusicEvents().list;
    list.erase(std::remove_if(list.begin(), list.end(), [&](const MissionHandler& m) { return m.type == type; }), list.end());
    return NOTHING;
}

GameValue A3True(const GameState*)
{
    return GameValue(true);
}

GameValue A3False(const GameState*)
{
    return GameValue(false);
}

GameValue A3Two(const GameState*)
{
    return GameValue(2.0f);
}

GameValue A3TwoUnary(const GameState*, GameValuePar)
{
    return GameValue(2.0f);
}

GameValue A3CanSuspend(const GameState*)
{
    // a scheduled script (spawn / execVM / a coroutine) may suspend
    return GameValue(GameState::s_scheduledYields != nullptr);
}

// Arma 3's UI coordinates. Its own screens are laid out in its safe zone ("safezoneX +
// 10 * (pixelW * pixelGrid * 2)", "((safezoneW / safezoneH) min 1.2) / 40"), where 0..1 is a 4:3
// box of the interface size's height in the middle of the screen. Scripts keep this engine's
// 0..1-is-the-screen answers (safeZone* 0 / 1, GameStateExtA2.cpp); while Arma3Menu evaluates one
// of Arma 3's screens (Arma3Rsc::SetUiCoordinates) they answer as Arma 3 would, and Arma3Menu maps
// the result back onto the screen. Pixel-grid sizes come out the same either way.
float A3ScreenWidth()
{
    return GEngine && GEngine->Width2D() > 0 ? float(GEngine->Width2D()) : 1920.0f;
}

float A3ScreenHeight()
{
    return GEngine && GEngine->Height2D() > 0 ? float(GEngine->Height2D()) : 1080.0f;
}

Poseidon::Arma3Rsc::SafeZone A3Zone()
{
    return Poseidon::Arma3Rsc::UiCoordinates() ? Poseidon::Arma3Rsc::UiSafeZone()
                                               : Poseidon::Arma3Rsc::SafeZone{0.0f, 0.0f, 1.0f, 1.0f};
}

GameValue A3PixelW(const GameState*)
{
    return GameValue(A3Zone().w / A3ScreenWidth());
}

GameValue A3PixelH(const GameState*)
{
    return GameValue(A3Zone().h / A3ScreenHeight());
}

// Arma 3 derives the grid from the screen height (uiScaleMaxGrids = 60 rows, a multiple of 4) and
// scales it by the interface size; 16 at 1080p is the value RscDisplayMain.sqf itself assumes when
// the command is missing.
float A3GridOf(float rows)
{
    return std::max(4.0f, 4.0f * std::round(rows / 4.0f));
}

GameValue A3PixelGridNoUIScale(const GameState*)
{
    return GameValue(A3GridOf(A3ScreenHeight() * 16.0f / 1080.0f));
}

GameValue A3PixelGrid(const GameState*)
{
    return GameValue(A3GridOf(A3ScreenHeight() * 12.0f / 1080.0f));
}

// parent createDisplay class: the Arma 3 screens this engine runs natively (Arma3Menu::CreateScriptDisplay,
// Old Man's save mode) open over the game as a user dialog; any other class opens nothing (-1, as the
// stub answered).
GameValue A3CreateDisplay(const GameState*, GameValuePar, GameValuePar oper2)
{
    if (!GWorld)
        return GameValue(-1.0f);
    ControlsContainer* top = dynamic_cast<ControlsContainer*>(GWorld->UserDialog());
    while (top && top->Child())
        top = top->Child();
    Display* display = Arma3Menu::CreateScriptDisplay(top, RString(oper2));
    if (!display)
        return GameValue(-1.0f);
    if (display != top)
    {
        if (top)
            top->CreateChild(display);
        else
            GWorld->SetUserDialog(display);
    }
    return GameValue(1.0f);
}

// Controls Arma 3's scripts make at run time (Arma3Menu::Script): ctrlCreate and its kin.
namespace
{
namespace A3Ui = Poseidon::Arma3Menu::Script;
int Handle(GameValuePar v)
{
    return v.GetType() == GameScalar ? toInt(static_cast<float>(v)) : -1;
}
} // namespace

// display ctrlCreate [class, idc, (controls group)]
GameValue A3CtrlCreate(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const int display = Handle(oper1);
    if (display < 0 || oper2.GetType() != GameArray)
        return GameValue(-1.0f);
    const GameArrayType& a = oper2;
    if (a.Size() < 1 || a[0].GetType() != GameString)
        return GameValue(-1.0f);
    const int idc = a.Size() > 1 && a[1].GetType() == GameScalar ? toInt(static_cast<float>(a[1])) : -1;
    const int group = a.Size() > 2 ? Handle(a[2]) : -1;
    return GameValue(static_cast<float>(A3Ui::Create(display, RString(a[0]), idc, group)));
}

GameValue A3CtrlDelete(const GameState*, GameValuePar oper1)
{
    return GameValue(A3Ui::Delete(Handle(oper1)));
}

GameValue A3ControlsGroupCtrl(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    return GameValue(static_cast<float>(A3Ui::FindInGroup(Handle(oper1), Handle(oper2))));
}

GameValue A3CtrlScale(const GameState*, GameValuePar oper1)
{
    return GameValue(A3Ui::Scale(Handle(oper1)));
}

// control ctrlSetAngle [angle, centreX, centreY]
GameValue A3CtrlSetAngle(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (oper2.GetType() == GameArray)
    {
        const GameArrayType& a = oper2;
        if (a.Size() > 0 && a[0].GetType() == GameScalar)
            A3Ui::SetAngle(Handle(oper1), static_cast<float>(a[0]));
    }
    return NOTHING;
}

GameValue A3CtrlAngle(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& a = value;
    a.Add(GameValue(A3Ui::Angle(Handle(oper1))));
    a.Add(GameValue(0.5f));
    a.Add(GameValue(0.5f));
    return value;
}

GameValue A3CtrlTextHeight(const GameState*, GameValuePar oper1)
{
    return GameValue(A3Ui::TextHeight(Handle(oper1)));
}

GameValue A3CtrlIdc(const GameState*, GameValuePar oper1)
{
    return GameValue(static_cast<float>(A3Ui::Idc(Handle(oper1))));
}

GameValue A3CtrlType(const GameState*, GameValuePar oper1)
{
    return GameValue(static_cast<float>(A3Ui::Type(Handle(oper1))));
}

GameValue A3CtrlClassName(const GameState*, GameValuePar oper1)
{
    return GameValue(A3Ui::ClassName(Handle(oper1)));
}

// control ctrlSetPositionX/Y/W/H value: one coordinate, committed later
template <int Which> GameValue A3CtrlSetPositionPart(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (oper2.GetType() == GameScalar)
        A3Ui::SetPosition(Handle(oper1), static_cast<float>(oper2), 0, 0, 0, Which);
    return NOTHING;
}

// ctrlSetFont / ctrlSetFontHeight: a script control keeps its class's font
GameValue A3CtrlIgnoredBinary(const GameState*, GameValuePar, GameValuePar)
{
    return NOTHING;
}

// Arma 3's headgear, vest and backpack put on and taken off by script (Man::SetA3Gear), and read back.
namespace
{
Man* GearMan(GameValuePar unit)
{
    return dyn_cast<Man>(GetObject(unit));
}

template <int Slot> GameValue A3AddGear(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (Man* man = GearMan(oper1); man && oper2.GetType() == GameString)
        man->SetA3Gear(Slot, RString(oper2));
    return NOTHING;
}

template <int Slot> GameValue A3RemoveGear(const GameState*, GameValuePar oper1)
{
    if (Man* man = GearMan(oper1))
        man->SetA3Gear(Slot, RString());
    return NOTHING;
}

template <int Slot> GameValue A3GearOf(const GameState*, GameValuePar oper1)
{
    Man* man = GearMan(oper1);
    return GameValue(man ? man->A3GearClass(Slot) : RString());
}

// linkItem / assignItem: the worn items among the assigned ones -- headgear (ItemInfo type
// 605), night vision goggles (616) and goggles (CfgGlasses); map, compass and the like have
// nothing to draw. unlinkItem / unassignItem take off what he wears of that class.
int WornItemSlot(const RString& item)
{
    if (item.GetLength() == 0)
        return -1;
    if (const ParamEntry* g = Arma1Compat::FindConfigClass("CfgGlasses", item); g && g->IsClass())
        return ManType::A3GearGoggles;
    const ParamEntry* cls = Arma1Compat::FindConfigClass("CfgWeapons", item);
    const ParamEntry* info = cls && cls->IsClass() ? cls->FindEntry("ItemInfo") : nullptr;
    const ParamEntry* type = info && info->IsClass() ? info->FindEntry("type") : nullptr;
    const int kind = type && !type->IsClass() && !type->IsArray() ? (int)*type : 0;
    return kind == 605 ? ManType::A3GearHeadgear : kind == 616 ? ManType::A3GearNVG : -1;
}

GameValue A3LinkItem(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Man* man = GearMan(oper1);
    if (!man || oper2.GetType() != GameString)
        return NOTHING;
    const RString item = oper2;
    if (const int slot = WornItemSlot(item); slot >= 0)
        man->SetA3Gear(slot, item);
    else
        man->SetA3Item(item, true); // map, compass, watch, radio, GPS
    return NOTHING;
}

GameValue A3UnlinkItem(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Man* man = GearMan(oper1);
    if (!man || oper2.GetType() != GameString)
        return NOTHING;
    const RString item = oper2;
    const int slot = WornItemSlot(item);
    if (slot >= 0 && Upper((const char*)man->A3GearClass(slot)) == Upper((const char*)item))
        man->SetA3Gear(slot, RString());
    else if (slot < 0)
        man->SetA3Item(item, false);
    return NOTHING;
}

// unassignItem: the slot items only (map ... GPS, night vision goggles); headgear and goggles stay
// on -- the VR scenario unassigns every assigned item but the map and still finds its VR goggles
// -- and an item it takes out of its slot goes into the inventory (the first container worn), as in Arma 3
GameValue A3UnassignItem(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (oper2.GetType() != GameString)
        return NOTHING;
    const int slot = WornItemSlot(RString(oper2));
    if (slot == ManType::A3GearHeadgear || slot == ManType::A3GearGoggles)
        return NOTHING;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(oper1);
    args.Add(oper2);
    state->VarSetLocal("_this", GameValue(args), false, true);
    state->EvaluateMultiple("private _u = _this select 0; private _i = _this select 1; "
                            "if ((assignedItems _u) findIf {_x == _i} >= 0) then {_u unlinkItem _i; _u addItem _i}");
    state->EndContext();
    return NOTHING;
}

// assignItem: links the item, taking it out of the container it sits in when it is there (Arma 3 moves it from the
// inventory into its slot; the VR scenario does addItem "ItemMap"; assignItem "ItemMap" and expects one map)
GameValue A3AssignItem(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    if (oper2.GetType() != GameString)
        return NOTHING;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(oper1);
    args.Add(oper2);
    state->VarSetLocal("_this", GameValue(args), false, true);
    state->EvaluateMultiple("private _u = _this select 0; private _i = _this select 1; "
                            "if (((uniformItems _u) + (vestItems _u) + (backpackItems _u)) find _i >= 0) then {_u removeItem _i}; "
                            "_u linkItem _i");
    state->EndContext();
    return NOTHING;
}

// assignedItems: the small items (map, compass, watch, radio, GPS), the night vision goggles,
// the headgear and the goggles -- what BIS_fnc_kbTellLocal looks for ("ItemRadio" in assignedItems
// player: radio lines are heard only with a radio). Registered by the Arma 2 table (its name).
GameValue A3AssignedItemsOf(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    Man* man = GearMan(oper1);
    if (!man)
        return result;
    for (const RString& item : man->A3Items())
        out.Add(GameValue(item));
    for (const int slot : {static_cast<int>(ManType::A3GearNVG), static_cast<int>(ManType::A3GearHeadgear),
                           static_cast<int>(ManType::A3GearGoggles)})
        if (const RString item = man->A3GearClass(slot); item.GetLength() > 0)
            out.Add(GameValue(item));
    return result;
}

// forceAddUniform / addUniform / removeUniform / uniform: his body (Man::SetA3Uniform)
GameValue A3AddUniform(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (Man* man = GearMan(oper1); man && oper2.GetType() == GameString)
        man->SetA3Uniform(RString(oper2));
    return NOTHING;
}

GameValue A3RemoveUniform(const GameState*, GameValuePar oper1)
{
    if (Man* man = GearMan(oper1))
        man->SetA3Uniform(RString());
    return NOTHING;
}

GameValue A3UniformOf(const GameState*, GameValuePar oper1)
{
    Man* man = GearMan(oper1);
    return GameValue(man ? man->A3UniformClass() : RString());
}
} // namespace

// enableSimulation, and Arma 3's dynamic simulation (World/Simulation/DynamicSimulation.hpp)
namespace
{
// the entity, or for a group every unit and the vehicle it sits in
template <typename F> void ForEachSimEntity(GameValuePar v, F f)
{
    if (v.GetType() == GameGroup)
    {
        AIGroup* group = GetGroup(v);
        for (int i = 0; group && i < MAX_UNITS_PER_GROUP; i++)
            if (AIUnit* unit = group->UnitWithID(i + 1))
            {
                if (Person* man = unit->GetPerson())
                    f(man);
                if (EntityAI* vehicle = unit->GetVehicle(); vehicle && vehicle != unit->GetPerson())
                    f(vehicle);
            }
    }
    else if (Entity* entity = dyn_cast<Entity>(GetObject(v)))
        f(entity);
}

Entity* SimEntityOf(GameValuePar v)
{
    if (v.GetType() == GameGroup)
    {
        AIGroup* group = GetGroup(v);
        AIUnit* leader = group ? group->Leader() : nullptr;
        return leader ? leader->GetPerson() : nullptr;
    }
    return dyn_cast<Entity>(GetObject(v));
}

GameValue A3EnableSimulation(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const bool on = oper2;
    ForEachSimEntity(oper1, [on](Entity* e) { e->SetScriptSimulationDisabled(!on); });
    return NOTHING;
}

// triggerType: the trigger's type ("NONE", "EAST G", "SWITCH", "END1", "LOOSE"...); an object
// that is no trigger has none. BIS_fnc_moduleTriggers counts the synchronised objects whose
// type is "NONE" as a module's triggers: answering "NONE" for every object kept every
// trigger-activated module (Sector, Spawn AI) waiting for triggers it does not have.
GameValue A3TriggerType(const GameState*, GameValuePar oper1)
{
    static const char* const kNames[] = {"NONE", "EAST G", "WEST G", "GUER G", "SWITCH", "END1", "END2",
                                         "END3", "END4", "END5", "END6", "LOOSE"};
    const Detector* det = dyn_cast<Detector>(GetObject(oper1));
    if (!det)
        return GameValue(RString(""));
    const int action = det->GetAction();
    return GameValue(RString(action >= 0 && action < int(std::size(kNames)) ? kNames[action] : "NONE"));
}

// triggerTimeoutCurrent: the seconds left of the trigger's countdown, -1 when it is not counting
GameValue A3TriggerTimeoutCurrent(const GameState*, GameValuePar oper1)
{
    Detector* det = dyn_cast<Detector>(GetObject(oper1));
    if (!det || !det->IsCountdown())
        return GameValue(-1.0f);
    return GameValue(std::max(0.0f, det->GetCountdown()));
}

GameValue A3SimulationEnabled(const GameState*, GameValuePar oper1)
{
    const Entity* e = SimEntityOf(oper1);
    return GameValue(e && !e->SimulationFrozen());
}

GameValue A3EnableDynSim(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const bool on = oper2;
    ForEachSimEntity(oper1, [on](Entity* e) { e->SetDynamicSimulationEnabled(on); });
    return NOTHING;
}

GameValue A3DynSimEnabled(const GameState*, GameValuePar oper1)
{
    const Entity* e = SimEntityOf(oper1);
    return GameValue(e && e->DynamicSimulationEnabled());
}

GameValue A3EnableDynSimSystem(const GameState*, GameValuePar oper1)
{
    DynSim::SetSystemEnabled(oper1);
    return NOTHING;
}

GameValue A3DynSimSystemEnabled(const GameState*)
{
    return GameValue(DynSim::SystemEnabled());
}

// "Group" setDynamicSimulationDistance 500 (also "Vehicle", "EmptyVehicle", "Prop")
GameValue A3SetDynSimDistance(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    DynSim::Kind kind;
    if (DynSim::KindFromName(RString(oper1), kind))
        DynSim::SetDistance(kind, oper2);
    return NOTHING;
}

GameValue A3DynSimDistance(const GameState*, GameValuePar oper1)
{
    DynSim::Kind kind;
    return GameValue(DynSim::KindFromName(RString(oper1), kind) ? DynSim::Distance(kind) : 0.0f);
}

// "IsMoving" setDynamicSimulationDistanceCoef 2 (the only coefficient there is)
GameValue A3SetDynSimCoef(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (_stricmp(RString(oper1), "IsMoving") == 0)
        DynSim::SetMovingCoef(oper2);
    return NOTHING;
}

GameValue A3DynSimCoef(const GameState*, GameValuePar oper1)
{
    return GameValue(_stricmp(RString(oper1), "IsMoving") == 0 ? DynSim::MovingCoef() : 1.0f);
}
} // namespace

// unit getSlotItemName slot: the item in an inventory slot (611 the radio, 612 the GPS, ...); this
// engine keeps no such slots, so none is named (BIS_fnc_kbTellLocal asks for the radio)
// unit getSlotItemName slot: 605 headgear, 603 goggles, 616 night vision, 608 map, 609 compass,
// 610 watch, 611 radio, 612 GPS / terminal
GameValue A3GetSlotItemName(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Man* man = GearMan(oper1);
    if (!man || oper2.GetType() != GameScalar)
        return GameValue(RString());
    const int slot = static_cast<int>(static_cast<float>(oper2));
    if (slot == 605)
        return GameValue(man->A3GearClass(ManType::A3GearHeadgear));
    if (slot == 603)
        return GameValue(man->A3GearClass(ManType::A3GearGoggles));
    if (slot == 616)
        return GameValue(man->A3GearClass(ManType::A3GearNVG));
    for (const RString& item : man->A3Items())
        if (Man::A3SlotOfItem(item) == slot)
            return GameValue(item);
    return GameValue(RString());
}

// getOxygenRemaining unit: this engine has no breath to hold underwater; always a full breath.
GameValue A3OxygenRemaining(const GameState*, GameValuePar)
{
    return GameValue(1.0f);
}

// diag_log anything: Arma 3 writes it to its report file (.rpt); here to the game's log.
GameValue A3DiagLog(const GameState*, GameValuePar oper1)
{
    const RString text = oper1.GetType() == GameString ? RString(oper1) : oper1.GetText();
    LOG_INFO(Script, "diag_log: {}", (const char*)text);
    return NOTHING;
}

// ---------------------------------------------------------------------------------------
// "Macro" commands: Arma 3 commands as SQF over this engine's commands
// ---------------------------------------------------------------------------------------

struct Macro
{
    const char* name;
    char kind; // 'n' nular, 'u' unary, 'b' binary
    GameType retType;
    GameType left;  // binary: left operand
    GameType right; // unary: operand; binary: right operand
    const char* code;
};

// _this: the operand (unary), [left, right] (binary), nothing (nular).
// Arma 3 containers. This engine carries weapons and magazines per unit; what sits in the uniform, the vest and the
// backpack is kept per unit in the object variable op_inv = [uniform, vest, backpack], each a list of class names:
// items live only there, magazines are also the engine's (firing and reloading use those). OP_INV_SYNC (with _u set)
// matches the lists to the unit's magazines, in container order (by opMagKey, the engine magazine an Arma one
// becomes: several Arma magazines share one, and the engine reports it under one of their names): a recorded magazine the unit no longer has goes,
// one magazine per carried weapon counts as loaded, the rest lands in the first container worn; a container no
// longer worn loses its contents. It leaves the lists in _opInv and _opIsMag defined.
#define OP_INV_SYNC                                                                                                    \
    "private _opIsMag = {isClass (configFile >> 'CfgMagazines' >> _this)}; "                                        \
    "private _opSlots = [uniform _u, vest _u, backpack _u]; "                                                       \
    "private _opInv = (_u getVariable ['op_inv', [[], [], []]]) apply {+_x}; "                                      \
    "for '_k' from 0 to 2 do { if ((_opSlots select _k) == '') then {_opInv set [_k, []]} }; "                      \
    "private _opMags = magazines _u; private _opMK = _opMags apply {opMagKey _x}; "                                  \
    "{ if (_x != '') then { private _ok = (getArray (configFile >> 'CfgWeapons' >> _x >> 'magazines')) apply {opMagKey _x}; " \
    "  private _i = _opMK findIf {_x in _ok}; if (_i >= 0) then {_opMags deleteAt _i; _opMK deleteAt _i} } } "        \
    "  forEach [primaryWeapon _u, handgunWeapon _u, secondaryWeapon _u]; "                                          \
    "_opInv = _opInv apply { private _out = []; { private _e = _x; if (_e call _opIsMag) then { "                  \
    "  private _ek = opMagKey _e; private _i = _opMK findIf {_x == _ek}; "                                           \
    "  if (_i >= 0) then {_opMags deleteAt _i; _opMK deleteAt _i; _out pushBack _e} } "                               \
    "  else {_out pushBack _e} } forEach _x; _out }; "                                                               \
    "private _opFirst = _opSlots findIf {_x != ''}; if (_opFirst < 0) then {_opFirst = 0}; "                         \
    "_opInv set [_opFirst, (_opInv select _opFirst) + _opMags]; _u setVariable ['op_inv', _opInv]; "
// mass of one item / magazine / weapon, and a worn container's capacity (index 0..2), both from the config
#define OP_INV_MASS                                                                                                    \
    "private _opMass = { private _c = _this; if (isClass (configFile >> 'CfgMagazines' >> _c)) then "               \
    "  {getNumber (configFile >> 'CfgMagazines' >> _c >> 'mass')} else { private _w = configFile >> 'CfgWeapons' >> _c; " \
    "  if (isClass (_w >> 'ItemInfo')) then {getNumber (_w >> 'ItemInfo' >> 'mass')} else {getNumber (_w >> 'WeaponSlotsInfo' >> 'mass')} } }; " \
    "private _opCap = { private _k = _this; private _n = [uniform _u, vest _u, backpack _u] select _k; if (_n == '') then {0} else { " \
    "  if (_k == 2) then {getNumber (configFile >> 'CfgVehicles' >> _n >> 'maximumLoad')} else { "               \
    "  getNumber (configFile >> 'CfgVehicles' >> getText (configFile >> 'CfgWeapons' >> _n >> 'ItemInfo' >> 'containerClass') >> 'maximumLoad')} } }; " \
    "private _opLoad = { private _k = _this; private _cap = _k call _opCap; if (_cap <= 0) then {0} else { "        \
    "  private _m = 0; { _m = _m + (_x call _opMass) } forEach (_opInv select _k); _m / _cap } }; "

// Container objects. uniformContainer / vestContainer / backpackContainer hand out one hidden object per worn
// container (an invisible helipad far off the map, made on first use and kept in the unit's op_cont), marked with
// op_owner and op_slot (0 uniform, 1 vest, 2 backpack). The cargo commands below send what is put into or read from
// such an object to the unit's per-container lists (OP_INV_SYNC); on any other object, items and backpacks are kept
// in its op_items / op_bp variables, magazines and weapons in the engine's cargo.
#define OP_CONT_GET(K)                                                                                                 \
    "private _u = _this; private _k = " K "; if (([uniform _u, vest _u, backpack _u] select _k) == '') then {objNull} else { " \
    "private _cs = _u getVariable ['op_cont', [objNull, objNull, objNull]]; private _o = _cs select _k; "            \
    "if (isNull _o) then { _o = 'HeliHEmpty' createVehicleLocal [-5000, -5000, 0]; if (!isNull _o) then { "          \
    "  _o hideObject true; _o setVariable ['op_owner', _u]; _o setVariable ['op_slot', _k]; _cs set [_k, _o]; "      \
    "  _u setVariable ['op_cont', _cs] } }; _o }"
// with _o set: _opOw (the wearer, objNull for an ordinary object) and _opK; _opList the container's contents
// The hit point's model selection on this entity, '' if it has none. An Arma 3 man is drawn with its own model but
// takes its hit zones from its CWA carrier, whose selections have the Czech names ("nohy" legs, "ruce" hands, "hlava"
// head, "telo" body): an Arma 3 name the entity lacks goes to that zone (05.12.: setHitPointDamage ["HitLegs", 0.8]
// did nothing). Needs _sels (the entity's hit selections, lower case).
// A crate's or vehicle's own items and backpacks (its config's TransportItems / TransportBackpacks) go into op_items /
// op_bp the first time a cargo command looks (createVehicle and the mission make the object without them). A worn
// container (op_owner) and a man have none. Needs _o. Clearing marks it done so the config does not refill it.
#define OP_CFG_CARGO                                                                                                   \
    "if (isNil {_o getVariable 'op_cfgCargo'} && {!(_o isKindOf 'Man')} && {isNull (_o getVariable ['op_owner', objNull])}) then { " \
    "  _o setVariable ['op_cfgCargo', true]; private _cv = configFile >> 'CfgVehicles' >> typeOf _o; "                 \
    "  private _li = _o getVariable ['op_items', []]; { for '_i' from 1 to (getNumber (_x >> 'count')) do "            \
    "  {_li pushBack getText (_x >> 'name')} } forEach ('true' configClasses (_cv >> 'TransportItems')); "            \
    "  _o setVariable ['op_items', _li]; private _lb = _o getVariable ['op_bp', []]; "                                  \
    "  { for '_i' from 1 to (getNumber (_x >> 'count')) do {_lb pushBack getText (_x >> 'backpack')} } "              \
    "  forEach ('true' configClasses (_cv >> 'TransportBackpacks')); _o setVariable ['op_bp', _lb] }; "

#define OP_HIT_SEL                                                                                                     \
    "private _opHitSel = { private _s = _this; if (_s in _sels) then {_s} else { "                                     \
    "  private _m = ['legs','nohy','hands','ruce','arms','ruce','head','hlava','face_hub','hlava','neck','hlava', "      \
    "  'body','telo','pelvis','telo','spine1','telo','spine2','telo','spine3','telo']; "                               \
    "  private _k = _m find _s; private _r = if (_k >= 0 && {_k % 2 == 0}) then {_m select (_k + 1)} else {''}; "      \
    "  if (_r in _sels) then {_r} else {''} } }; "

#define OP_CONT_OWNER                                                                                                  \
    "private _opOw = _o getVariable ['op_owner', objNull]; private _opK = _o getVariable ['op_slot', -1]; "         \
    "if (!isNull _opOw && {(([uniform _opOw, vest _opOw, backpack _opOw] select (_opK max 0)) == '') || "             \
    "  {!(((_opOw getVariable ['op_cont', [objNull, objNull, objNull]]) select (_opK max 0)) isEqualTo _o)}}) then {_opOw = objNull}; " \
    "private _opList = { if (_opK == 0) then {uniformItems _opOw} else { if (_opK == 1) then {vestItems _opOw} else {backpackItems _opOw} } }; " \
    "private _opAdd = { if (_opK == 0) then {_opOw addItemToUniform _this} else { if (_opK == 1) then {_opOw addItemToVest _this} else {_opOw addItemToBackpack _this} } }; " \
    "private _opDel = { if (_opK == 0) then {_opOw removeItemFromUniform _this} else { if (_opK == 1) then {_opOw removeItemFromVest _this} else {_opOw removeItemFromBackpack _this} } }; "
// [[kinds], [counts]] of a list of class names
#define OP_CONT_GROUP                                                                                                  \
    "private _opGroup = { private _ks = []; private _ns = []; { private _i = _ks find _x; "                         \
    "  if (_i < 0) then {_ks pushBack _x; _ns pushBack 1} else {_ns set [_i, (_ns select _i) + 1]} } forEach _this; [_ks, _ns] }; "
#define OP_CONT_FLAT                                                                                                   \
    "private _opFlat = { private _r = []; private _g = _this; { for '_i' from 1 to ((_g select 1) select _forEachIndex) do {_r pushBack _x} } forEach (_g select 0); _r }; "

const Macro kMacros[] = {
    // positions
    {"setPosWorld", 'b', GameNothing, GameObject, GameArray, "(_this select 0) setPosASL (_this select 1)"},
    {"getPosWorld", 'u', GameArray, 0, GameObject, "getPosASL _this"},
    {"getPosWorldVisual", 'u', GameArray, 0, GameObject, "getPosASL _this"},
    {"getPosASLVisual", 'u', GameArray, 0, GameObject, "getPosASL _this"},
    {"visiblePositionASL", 'u', GameArray, 0, GameObject, "getPosASL _this"},
    {"getPosATLVisual", 'u', GameArray, 0, GameObject, "getPosATL _this"},
    {"getPosVisual", 'u', GameArray, 0, GameObject, "getPos _this"},
    {"visiblePosition", 'u', GameArray, 0, GameObject, "getPos _this"},
    {"getDirVisual", 'u', GameScalar, 0, GameObject, "getDir _this"},
    {"vectorDirVisual", 'u', GameArray, 0, GameObject, "vectorDir _this"},
    {"vectorUpVisual", 'u', GameArray, 0, GameObject, "vectorUp _this"},
    {"modelToWorldVisual", 'b', GameArray, GameObject, GameArray, "(_this select 0) modelToWorld (_this select 1)"},
    {"modelToWorldWorld", 'b', GameArray, GameObject, GameArray,
     "AGLToASL ((_this select 0) modelToWorld (_this select 1))"},
    {"modelToWorldVisualWorld", 'b', GameArray, GameObject, GameArray,
     "AGLToASL ((_this select 0) modelToWorld (_this select 1))"},
    {"worldToModelVisual", 'b', GameArray, GameObject, GameArray, "(_this select 0) worldToModel (_this select 1)"},
    {"AGLToASL", 'u', GameArray, 0, GameArray,
     "[_this select 0, _this select 1, ((_this + [0]) select 2) + (getTerrainHeightASL _this max 0)]"},
    {"ASLToAGL", 'u', GameArray, 0, GameArray,
     "[_this select 0, _this select 1, ((_this + [0]) select 2) - (getTerrainHeightASL _this max 0)]"},
    {"ATLToASL", 'u', GameArray, 0, GameArray,
     "[_this select 0, _this select 1, ((_this + [0]) select 2) + getTerrainHeightASL _this]"},
    {"ASLToATL", 'u', GameArray, 0, GameArray,
     "[_this select 0, _this select 1, ((_this + [0]) select 2) - getTerrainHeightASL _this]"},
    {"eyePos", 'u', GameArray, 0, GameObject,
     "private _p = getPosASL _this; [_p select 0, _p select 1, (_p select 2) + (if (_this isKindOf 'Man') then {1.6} else {1.0})]"},
    {"aimPos", 'u', GameArray, 0, GameObject, "private _p = getPosASL _this; [_p select 0, _p select 1, (_p select 2) + 1.2]"},
    {"boundingBoxReal", 'u', GameArray, 0, GameObject, "boundingBox _this"},
    {"boundingCenter", 'u', GameArray, 0, GameObject, "[0,0,0]"},
    // isTouchingGround: the model's lowest point, not its origin, within half a metre of the ground -- a
    // landed Ghost Hawk's origin is 1.8 m up, and Showcase_Combined_Arms orders the squad aboard the
    // extraction helicopter only once it touches the ground (2026-11-23)
    {"isTouchingGround", 'u', GameBool, 0, GameObject,
     "((getPosATL _this) select 2) + ((((boundingBox _this) select 0) select 2) min 0) < 0.5"},
    // underwater: below the sea's surface by more than a metre (Showcase_Gunships polls it for the
    // Mi-48 every frame; unknown, it raised 1,234 script errors in 40 s)
    {"underwater", 'u', GameBool, 0, GameObject, "((getPosASL _this) select 2) < -1"},
    // getSuppression: native now (GameStateExt.cpp, the AI's own measure; Contact's FSMs read it)
    // stamina and fatigue: this engine's soldiers do not tire, so what a script sets is what it reads back (missions
    // read them in loops, and some turn stamina off and check isStaminaEnabled)
    {"setFatigue", 'b', GameNothing, GameObject, GameScalar, "(_this select 0) setVariable ['op_fatigue', ((_this select 1) max 0) min 1]"},
    {"getFatigue", 'u', GameScalar, 0, GameObject, "_this getVariable ['op_fatigue', 0]"},
    {"enableStamina", 'b', GameNothing, GameObject, GameBool, "(_this select 0) setVariable ['op_staminaOn', _this select 1]"},
    {"isStaminaEnabled", 'u', GameBool, 0, GameObject, "_this getVariable ['op_staminaOn', true]"},
    {"setStamina", 'b', GameNothing, GameObject, GameScalar, "(_this select 0) setVariable ['op_stamina', (_this select 1) max 0]"},
    {"getStamina", 'u', GameScalar, 0, GameObject, "_this getVariable ['op_stamina', 60]"},
    {"getAnimSpeedCoef", 'u', GameScalar, 0, GameObject, "1"},
    // UAVControl: [controlling unit, role]; nobody controls a drone here
    {"UAVControl", 'u', GameArray, 0, GameObject, "[objNull, '']"},
    // the cargo commands' Global forms: this engine has one machine, so the local ones (which
    // take Arma class names already); the supply crates of the sites and Contact's FreeRoam
    {"addMagazineCargoGlobal", 'b', GameNothing, GameObject, GameArray,
     "private _o = _this select 0; private _a = _this select 1; private _c = _a select 0; private _n = _a param [1, 1]; " OP_CONT_OWNER "if (!isNull _opOw) then { for '_i' from 1 to _n do {_c call _opAdd} } else {_o addMagazineCargo [_c, _n]}"},
    {"addWeaponCargoGlobal", 'b', GameNothing, GameObject, GameArray,
     "private _o = _this select 0; private _a = _this select 1; private _c = _a select 0; private _n = _a param [1, 1]; " OP_CONT_OWNER "if (!isNull _opOw) then { for '_i' from 1 to _n do {_c call _opAdd} } else {_o addWeaponCargo [_c, _n]}"},
    // container objects and item / backpack cargo (OP_CONT_GET, OP_CONT_OWNER)
    {"uniformContainer", 'u', GameObject, 0, GameObject, OP_CONT_GET("0")},
    {"vestContainer", 'u', GameObject, 0, GameObject, OP_CONT_GET("1")},
    {"backpackContainer", 'u', GameObject, 0, GameObject, OP_CONT_GET("2")},
    {"addItemCargo", 'b', GameNothing, GameObject, GameArray,
     "private _o = _this select 0; private _a = _this select 1; private _c = _a select 0; private _n = _a param [1, 1]; " OP_CFG_CARGO OP_CONT_OWNER "if (!isNull _opOw) then { for '_i' from 1 to _n do {_c call _opAdd} } else {if (isClass (configFile >> 'CfgMagazines' >> _c)) then {_o addMagazineCargo [_c, _n]} else { private _l = _o getVariable ['op_items', []]; for '_i' from 1 to _n do {_l pushBack _c}; _o setVariable ['op_items', _l] }}"},
    {"addItemCargoGlobal", 'b', GameNothing, GameObject, GameArray, "(_this select 0) addItemCargo (_this select 1)"},
    {"addBackpackCargo", 'b', GameNothing, GameObject, GameArray,
     "private _o = _this select 0; " OP_CFG_CARGO "private _l = _o getVariable ['op_bp', []]; "
     "for '_i' from 1 to ((_this select 1) param [1, 1]) do {_l pushBack ((_this select 1) select 0)}; _o setVariable ['op_bp', _l]"},
    {"addBackpackCargoGlobal", 'b', GameNothing, GameObject, GameArray, "(_this select 0) addBackpackCargo (_this select 1)"},
    {"itemCargo", 'u', GameArray, 0, GameObject,
     "private _o = _this; " OP_CFG_CARGO OP_CONT_OWNER "if (!isNull _opOw) then { (call _opList) select {!isClass (configFile >> 'CfgMagazines' >> _x)} } "
     "else {+(_o getVariable ['op_items', []])}"},
    {"magazineCargo", 'u', GameArray, 0, GameObject,
     "private _o = _this; " OP_CONT_OWNER OP_CONT_FLAT "if (!isNull _opOw) then { (call _opList) select {isClass (configFile >> 'CfgMagazines' >> _x)} } "
     "else {(getMagazineCargo _o) call _opFlat}"},
    {"weaponCargo", 'u', GameArray, 0, GameObject,
     "private _o = _this; " OP_CONT_OWNER OP_CONT_FLAT "if (!isNull _opOw) then {[]} else {(getWeaponCargo _o) call _opFlat}"},
    {"backpackCargo", 'u', GameArray, 0, GameObject, "private _o = _this; " OP_CFG_CARGO "+(_o getVariable ['op_bp', []])"},
    {"getItemCargo", 'u', GameArray, 0, GameObject, OP_CONT_GROUP "(itemCargo _this) call _opGroup"},
    {"getBackpackCargo", 'u', GameArray, 0, GameObject, OP_CONT_GROUP "(backpackCargo _this) call _opGroup"},
    {"clearItemCargo", 'u', GameNothing, 0, GameObject,
     "private _o = _this; " OP_CONT_OWNER "if (!isNull _opOw) then { { _x call _opDel } forEach (itemCargo _o) } "
     "else {_o setVariable ['op_cfgCargo', true]; _o setVariable ['op_items', []]}"},
    {"clearItemCargoGlobal", 'u', GameNothing, 0, GameObject, "clearItemCargo _this"},
    {"clearBackpackCargo", 'u', GameNothing, 0, GameObject, "_this setVariable ['op_cfgCargo', true]; _this setVariable ['op_bp', []]"},
    {"clearBackpackCargoGlobal", 'u', GameNothing, 0, GameObject, "clearBackpackCargo _this"},
    // everyContainer: [[class, container object], ...] of the uniforms, vests (op_items) and backpacks (op_bp) stored in
    // a crate or vehicle. Each gets an ordinary hidden container object (its cargo in its own op_items / op_bp and the
    // engine's cargo), kept in the crate's op_every so what a script puts into it stays; one whose class left the crate
    // is deleted. It said [] for every crate (BIS_fnc_saveInventory, the arsenal and the supply crates read it).
    {"everyContainer", 'u', GameArray, 0, GameObject,
     "private _o = _this; " OP_CFG_CARGO "private _want = []; "
     "{ private _t = getNumber (configFile >> 'CfgWeapons' >> _x >> 'ItemInfo' >> 'type'); "
     "  if (_t == 801 || _t == 701) then {_want pushBack _x} } forEach (_o getVariable ['op_items', []]); "
     "{ _want pushBack _x } forEach (_o getVariable ['op_bp', []]); "
     "private _old = +(_o getVariable ['op_every', []]); private _r = []; "
     "{ private _c = _x; private _i = -1; "
     "  { if (_i < 0 && {(_x select 0) == _c} && {!isNull (_x select 1)}) then {_i = _forEachIndex} } forEach _old; "
     "  private _e = []; if (_i >= 0) then {_e = _old select _i; _old deleteAt _i} else { "
     "    private _h = 'HeliHEmpty' createVehicleLocal [-5000, -5000, 0]; if (!isNull _h) then {_h hideObject true}; _e = [_c, _h] }; "
     "  _r pushBack _e } forEach _want; "
     "{ if (!isNull (_x select 1)) then {deleteVehicle (_x select 1)} } forEach _old; "
     "_o setVariable ['op_every', _r]; +_r"},
    {"everyBackpack", 'u', GameArray, 0, GameObject,
     "private _r = []; { if (isClass (configFile >> 'CfgVehicles' >> (_x select 0))) then {_r pushBack (_x select 1)} } "
     "forEach (everyContainer _this); _r"},
    {"firstBackpack", 'u', GameObject, 0, GameObject,
     "private _b = everyBackpack _this; if (count _b > 0) then {_b select 0} else {objNull}"},
    // getEnvSoundController: the environment sound controllers this engine can tell (rain, night, sea, windy, the
    // altitudes, waterDepth); the surroundings (meadows, trees, houses, forest, coast, ...) are 0. It said nil, and
    // the ambient-sound scripts that compute with it threw errors (97 missions).
    {"getEnvSoundController", 'b', GameScalar, GameObject, GameString,
     "private _o = _this select 0; private _c = toLower (_this select 1); private _p = getPosASL _o; private _r = 0; "
     "if (_c == 'rain') then {_r = rain}; "
     "if (_c == 'night') then {_r = 1 - sunOrMoon}; "
     "if (_c == 'sea') then {_r = if (surfaceIsWater _p) then {1} else {0}}; "
     "if (_c == 'windy') then {_r = ((vectorMagnitude wind) / 10) min 1}; "
     "if (_c == 'altitudeground') then {_r = (getPosATL _o) select 2}; "
     "if (_c == 'altitudesea') then {_r = (_p select 2) max 0}; "
     "if (_c == 'waterdepth') then {_r = if (surfaceIsWater _p) then {(0 - (getTerrainHeightASL _p)) max 0} else {0}}; "
     "_r"},
    {"load", 'u', GameScalar, 0, GameObject,
     "private _o = _this; " OP_CONT_OWNER "if (!isNull _opOw) then { if (_opK == 0) then {loadUniform _opOw} else { "
     "if (_opK == 1) then {loadVest _opOw} else {loadBackpack _opOw} } } else {0}"},
    // maxLoad: a worn container (uniformContainer ...) holds what its uniform, vest or backpack class allows; any other
    // man what his uniform, vest and backpack hold together (Arma 3's men have no maximumLoad), any other object (a crate,
// a vehicle) its own maximumLoad. Was missing: "maxLoad player" stopped a script (05.12.).
    {"maxLoad", 'u', GameScalar, 0, GameObject,
     "private _o = _this; " OP_CONT_OWNER "if (!isNull _opOw) then { private _u = _opOw; private _opInv = []; " OP_INV_MASS
     "_opK call _opCap } else { if (_o isKindOf 'Man') then { private _u = _o; private _opInv = []; " OP_INV_MASS
     "(0 call _opCap) + (1 call _opCap) + (2 call _opCap) } else {getNumber (configFile >> 'CfgVehicles' >> typeOf _o >> 'maximumLoad')} }"},
    {"clearMagazineCargoGlobal", 'u', GameNothing, 0, GameObject, "clearMagazineCargo _this"},
    {"clearWeaponCargoGlobal", 'u', GameNothing, 0, GameObject, "clearWeaponCargo _this"},
    // isUniformAllowed: the uniform's soldier class lists the sides that may wear it (modelSides,
    // 0 east, 1 west, 2 resistance, 3 civilian); none listed allows all (Warlords' arsenal filter)
    {"isUniformAllowed", 'b', GameBool, GameObject, GameString,
     "private _c = getText (configFile >> 'CfgWeapons' >> (_this select 1) >> 'ItemInfo' >> 'uniformClass'); "
     "private _s = if (_c == '') then {[]} else {getArray (configFile >> 'CfgVehicles' >> _c >> 'modelSides')}; "
     "if (count _s == 0) then {_c != ''} else "
     "{([east, west, resistance, civilian] find (side group (_this select 0))) in _s}"},
    // aimedAtTarget: how well the weapon points at the target, 1 dead on, 0 from about 25 degrees
    // off (Outro2's anti-air FSM waits for > 0 before it fires)
    {"aimedAtTarget", 'b', GameScalar, GameObject, GameArray,
     "private _v = vehicle (_this select 0); private _a = _this select 1; "
     "private _t = if (count _a > 0) then {_a select 0} else {objNull}; "
     "if (isNull _t || {!alive _t}) then {0} else { "
     "private _w = if (count _a > 1) then {_a select 1} else {currentWeapon _v}; "
     "if (_w == '' && {count weapons _v > 0}) then {_w = (weapons _v) select 0}; "
     "private _c = (_v weaponDirection _w) vectorCos ((getPosASL _t) vectorDiff (getPosASL _v)); "
     "(((_c - 0.9) / 0.1) max 0) min 1 }"},
    // fireAtTarget: fire the weapon where it points, without aiming
    {"fireAtTarget", 'b', GameBool, GameObject, GameArray,
     "private _v = _this select 0; private _a = _this select 1; "
     "private _w = if (count _a > 1) then {_a select 1} else {currentWeapon _v}; "
     "if (_w == '' && {count weapons _v > 0}) then {_w = (weapons _v) select 0}; "
     "_v fire _w; true"},
    {"surfaceNormal", 'u', GameArray, 0, GameArray, "[0,0,1]"},
    {"setVehiclePosition", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) setPos (((_this select 1) select 0) call {if (typeName _this == 'STRING') then {getMarkerPos _this} else {_this}})"},
    {"setVelocityModelSpace", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) setVelocity ((_this select 0) vectorModelToWorld (_this select 1))"},
    {"velocityModelSpace", 'u', GameArray, 0, GameObject, "_this vectorWorldToModel (velocity _this)"},
    {"positionCameraToWorld", 'u', GameArray, 0, GameArray,
     "private _p = getPos (vehicle player); [_p select 0, _p select 1, (_p select 2) + 1.6]"},
    {"screenToWorld", 'u', GameArray, 0, GameArray, "getPos (vehicle player)"},
    {"worldToScreen", 'u', GameArray, 0, GameArray, "[]"},
    {"getTerrainGrid", 'n', GameScalar, 0, 0, "12.5"},

    // objects, world
    {"hideObjectGlobal", 'b', GameNothing, GameObject, GameBool, "(_this select 0) hideObject (_this select 1)"},
    {"hideObjectGlobal", 'u', GameNothing, 0, GameObject, "_this hideObject true"},
    {"setObjectTextureGlobal", 'b', GameNothing, GameObject, GameArray, "(_this select 0) setObjectTexture (_this select 1)"},
    {"enableSimulationGlobal", 'b', GameNothing, GameObject, GameBool,
     "(_this select 0) enableSimulation (_this select 1)"},
    {"animateSource", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) animate [(_this select 1) select 0, (_this select 1) select 1]"},
    {"animateDoor", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) animate [(_this select 1) select 0, (_this select 1) select 1]"},
    {"animationSourcePhase", 'b', GameScalar, GameObject, GameString, "(_this select 0) animationPhase (_this select 1)"},
    {"doorPhase", 'b', GameScalar, GameObject, GameString, "(_this select 0) animationPhase (_this select 1)"},
    {"objectParent", 'u', GameObject, 0, GameObject,
     "private _w = _this getVariable ['op_owner', objNull]; if (!isNull _w) then {_w} else { if (vehicle _this == _this) then {objNull} else {vehicle _this} }"},
    // enableEnvironment [ambient life, ambient sound] (Arma 3's array form); one switch here
    {"enableEnvironment", 'u', GameNothing, 0, GameArray, "enableEnvironment ((_this select 0) || (_this select 1))"},
    // "enableWeaponDisassembly false" without its object (seen in Eden init lines): nothing to do
    {"enableWeaponDisassembly", 'u', GameNothing, 0, GameBool, ""},
    {"lifeState", 'u', GameString, 0, GameObject, "if (alive _this) then {'HEALTHY'} else {'DEAD'}"},
    {"incapacitatedState", 'u', GameString, 0, GameObject, "if (lifeState _this == 'INCAPACITATED') then {'UNCONSCIOUS'} else {''}"},
    // Hit points: the names come from the Arma class's CfgVehicles >> HitPoints (with what it inherits), the damage
    // from the model selection the hit point names ("motor", "vez", "zbran" -- the same Czech names CWA uses) when
    // this entity has it, otherwise the overall damage
    {"getHitPointDamage", 'b', GameScalar, GameObject, GameString,
     "private _v = _this select 0; private _n = toLower (_this select 1); private _hps = configProperties [configFile >> 'CfgVehicles' >> typeOf _v >> 'HitPoints', 'isClass _x', true]; private _sels = (GetHitpointsNames _v) apply {toLower _x}; " OP_HIT_SEL "private _hd = { private _s = (toLower getText (_this >> 'name')) call _opHitSel; if (_s != '') then {_v getSelectionDamage _s} else {damage _v} }; "
     "private _i = _hps findIf {toLower configName _x == _n}; if (_i < 0) then {damage _v} else {(_hps select _i) call _hd}"},
    {"getHitIndex", 'b', GameScalar, GameObject, GameScalar,
     "private _v = _this select 0; private _hps = configProperties [configFile >> 'CfgVehicles' >> typeOf _v >> 'HitPoints', 'isClass _x', true]; private _sels = (GetHitpointsNames _v) apply {toLower _x}; " OP_HIT_SEL "private _hd = { private _s = (toLower getText (_this >> 'name')) call _opHitSel; if (_s != '') then {_v getSelectionDamage _s} else {damage _v} }; "
     "private _k = _this select 1; if (_k < 0 || {_k >= count _hps}) then {damage _v} else {(_hps select _k) call _hd}"},
    {"getAllHitPointsDamage", 'u', GameArray, 0, GameObject,
     "private _v = _this; private _cv = configFile >> 'CfgVehicles' >> typeOf _v; private _hps = configProperties [_cv >> 'HitPoints', 'isClass _x', true]; "
     "{ _hps append configProperties [_x >> 'HitPoints', 'isClass _x', true]; { _hps append configProperties [_x >> 'HitPoints', 'isClass _x', true] } "
     "forEach configProperties [_x >> 'Turrets', 'isClass _x', true] } forEach configProperties [_cv >> 'Turrets', 'isClass _x', true]; private _sels = (GetHitpointsNames _v) apply {toLower _x}; " OP_HIT_SEL "private _hd = { private _s = (toLower getText (_this >> 'name')) call _opHitSel; if (_s != '') then {_v getSelectionDamage _s} else {damage _v} }; "
     "if (count _hps == 0) then {[]} else {[_hps apply {configName _x}, _hps apply {getText (_x >> 'name')}, _hps apply {_x call _hd}]}"},
    {"getHit", 'b', GameScalar, GameObject, GameString, "(_this select 0) getSelectionDamage (_this select 1)"},
    // setHitPointDamage [name, value]: the hit point's model selection when this entity has it; "HitHull" / "HitBody"
    // (the whole vehicle / body) without one sets the overall damage
    {"setHitPointDamage", 'b', GameNothing, GameObject, GameArray,
     "private _v = _this select 0; private _a = _this select 1; private _n = toLower (_a select 0); private _val = _a select 1; private _hps = configProperties [configFile >> 'CfgVehicles' >> typeOf _v >> 'HitPoints', 'isClass _x', true]; "
     "private _sels = (GetHitpointsNames _v) apply {toLower _x}; private _i = _hps findIf {toLower configName _x == _n}; "
     OP_HIT_SEL "private _s = if (_i < 0) then {''} else {(toLower getText ((_hps select _i) >> 'name')) call _opHitSel}; "
     "if (_s != '') then {_v setSelectionDamage [_s, _val]} else { if (_n in ['hithull', 'hitbody']) then {_v setDamage _val} }"},
    {"setHitIndex", 'b', GameNothing, GameObject, GameArray,
     "private _v = _this select 0; private _hps = configProperties [configFile >> 'CfgVehicles' >> typeOf _v >> 'HitPoints', 'isClass _x', true]; "
     "private _k = (_this select 1) select 0; if (_k >= 0 && {_k < count _hps}) then {_v setHitPointDamage [configName (_hps select _k), (_this select 1) select 1]}"},
    {"cursorObject", 'n', GameObject, 0, 0, "cursorTarget"},
    // parseNumber true / false (BIS_fnc_initDisplay: parseNumber _register)
    {"parseNumber", 'u', GameScalar, 0, GameBool, "if (_this) then {1} else {0}"},
    // a module attribute arrives here as a number where Arma 3 keeps the text ("0"): MP_COOP_m04's
    // sector logic parses it again (parseNumber _sideIDA)
    {"parseNumber", 'u', GameScalar, 0, GameScalar, "_this"},
    // flags: the cloth stays at the top of the pole
    {"flagAnimationPhase", 'u', GameScalar, 0, GameObject, "1"},
    // compileScript [path, final, prefix]: the file, preprocessed, behind its prefix
    {"compileScript", 'u', GameAny, 0, GameArray,
     "compile ((_this param [2, '']) + (preprocessFileLineNumbers (_this select 0)))"},
    {"allPlayers", 'n', GameArray, 0, 0, "if (isNull player) then {[]} else {[player]}"},
    {"allDeadMen", 'n', GameArray, 0, 0, "[]"},
    // unit targetKnowledge target: [known by group, known by unit, last seen, last threatened, side, position error,
    // position], from knowsAbout (this engine keeps no per-target timestamps: "now" while known, else never)
    {"targetKnowledge", 'b', GameArray, GameObject, GameObject,
     "private _u = _this select 0; private _t = _this select 1; private _g = (group _u) knowsAbout _t; "
     "private _k = _u knowsAbout _t; [_g > 0, _k > 0, if (_g > 0) then {time} else {-2147483648}, -2147483648, "
     "side _t, if (_g > 0) then {(4 - _g) * 10 max 0} else {0}, if (_g > 0) then {getPosASL _t} else {[0,0,0]}]"},
    {"allDead", 'n', GameArray, 0, 0, "[]"},
    {"fullCrew", 'u', GameArray, 0, GameObject,
     "private _v = _this; private _r = []; "
     "if (!isNull driver _v) then {_r pushBack [driver _v, 'driver', -1, [], false]}; "
     "if (!isNull gunner _v) then {_r pushBack [gunner _v, 'gunner', -1, [0], false]}; "
     "if (!isNull commander _v) then {_r pushBack [commander _v, 'commander', -1, [0,0], false]}; "
     "private _n = 0; {if !(_x in [driver _v, gunner _v, commander _v]) then {_r pushBack [_x, 'cargo', _n, [], false]; _n = _n + 1}} forEach crew _v; _r"},
    {"fullCrew", 'b', GameArray, GameObject, GameArray,
     "private _all = fullCrew (_this select 0); private _role = toLower (((_this select 1) + ['']) select 0); "
     "if (_role == '') then {_all} else {_all select {(_x select 1) == _role}}"},
    {"createVehicleCrew", 'u', GameGroup, 0, GameObject,
     "private _v = _this; private _cls = getText (configFile >> 'CfgVehicles' >> typeOf _v >> 'crew'); "
     "private _sn = getNumber (configFile >> 'CfgVehicles' >> typeOf _v >> 'side'); "
     "private _side = [east, west, resistance, civilian] select ((_sn max 0) min 3); "
     "if (_cls == '') then {_cls = ['O_crew_F','B_crew_F','I_crew_F','C_man_1'] select ((_sn max 0) min 3)}; "
     "private _g = if (isNull group driver _v) then {createGroup _side} else {group driver _v}; "
     "if (isNull driver _v) then {private _u = _g createUnit [_cls, getPos _v, [], 0, 'NONE']; _u moveInDriver _v}; "
     "if (isNull gunner _v) then {private _u = _g createUnit [_cls, getPos _v, [], 0, 'NONE']; _u moveInGunner _v; if (vehicle _u == _u) then {deleteVehicle _u}}; "
     "if (isNull commander _v) then {private _u = _g createUnit [_cls, getPos _v, [], 0, 'NONE']; _u moveInCommander _v; if (vehicle _u == _u) then {deleteVehicle _u}}; "
     "_g"},
    {"deleteVehicleCrew", 'b', GameNothing, GameObject, GameObject, "deleteVehicle (_this select 1)"},
    {"deleteVehicleCrew", 'u', GameNothing, 0, GameObject, "{deleteVehicle _x} forEach crew _this"},
    {"moveInAny", 'b', GameBool, GameObject, GameObject,
     "private _u = _this select 0; private _v = _this select 1; "
     "if (isNull driver _v) then {_u moveInDriver _v} else {if (isNull gunner _v) then {_u moveInGunner _v} else {_u moveInCargo _v}}; "
     "vehicle _u == _v"},
    {"assignAsCargoIndex", 'b', GameNothing, GameObject, GameArray, "(_this select 0) assignAsCargo ((_this select 1) select 0)"},
    {"moveInCargoIndex", 'b', GameNothing, GameObject, GameArray, "(_this select 0) moveInCargo ((_this select 1) select 0)"},
    {"createSimpleObject", 'u', GameObject, 0, GameArray,
     "private _c = _this select 0; private _p = _this select 1; "
     "if (isClass (configFile >> 'CfgVehicles' >> _c)) then {private _o = createVehicle [_c, [_p select 0, _p select 1, 0], [], 0, 'CAN_COLLIDE']; _o setPosASL _p; _o} else {objNull}"},
    {"createSimpleObject", 'b', GameObject, GameString, GameArray,
     "private _o = createVehicle [_this select 0, [0,0,0], [], 0, 'CAN_COLLIDE']; _o setPosASL (_this select 1); _o"},
    {"isSimpleObject", 'u', GameBool, 0, GameObject, "false"},
    {"createMine", 'u', GameObject, 0, GameArray,
     "createVehicle [_this select 0, _this select 1, (_this + [[]]) select 2, (_this + [[], 0]) select 3, 'NONE']"},
    {"mineActive", 'u', GameBool, 0, GameObject, "alive _this"},
    {"say3D", 'b', GameNothing, GameObject, GameString | GameArray,
     "(_this select 0) say (if (typeName (_this select 1) == 'ARRAY') then {(_this select 1) select 0} else {_this select 1})"},
    {"say2D", 'b', GameNothing, GameObject, GameString | GameArray,
     "(_this select 0) say (if (typeName (_this select 1) == 'ARRAY') then {(_this select 1) select 0} else {_this select 1})"},
    {"systemChat", 'u', GameNothing, 0, GameString, "if (!isNull player) then {player globalChat _this}"},
    {"limitSpeed", 'b', GameNothing, GameObject, GameScalar, "(_this select 0) forceSpeed ((_this select 1) / 3.6)"},
    {"setUnitPosWeak", 'b', GameNothing, GameObject, GameString, "(_this select 0) setUnitPos (_this select 1)"},
    {"setBehaviourStrong", 'b', GameNothing, GameObject | GameGroup, GameString,
     "(_this select 0) setBehaviour (_this select 1)"},
    {"setGroupIdGlobal", 'b', GameNothing, GameGroup, GameArray, "(_this select 0) setGroupId (_this select 1)"},
    {"joinAsSilent", 'b', GameNothing, GameObject, GameArray, "[_this select 0] joinSilent ((_this select 1) select 0)"},
    {"groupId", 'u', GameString, 0, GameGroup, "str _this"},
    {"units", 'u', GameArray, 0, GameSide, "private _s = _this; allUnits select {side _x == _s}"},
    {"groups", 'u', GameArray, 0, GameSide, "private _s = _this; allGroups select {side _x == _s}"},
    {"allUnitsUAV", 'n', GameArray, 0, 0, "[]"},
    {"vehicles", 'n', GameArray, 0, 0,
     "private _r = []; {if (vehicle _x != _x) then {_r pushBackUnique vehicle _x}} forEach allUnits; _r"},
    // nearestTerrainObjects, findEmptyPosition, lineIntersects*, terrainIntersect* and
    // checkVisibility ask the world now (GameStateExtA3World.cpp); isFlatEmpty and
    // selectBestPlaces are GameStateExtA2World's, registered before these
    {"intersect", 'b', GameArray, GameArray, GameArray, "[]"},

    // inventory: what this engine can carry is weapons and magazines
    // inventory: magazines are the engine's, everything is listed by container (OP_INV_SYNC)
    {"addItem", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if (_c call _opIsMag) then {_u addMagazine _c} else { private _k = _opSlots findIf {_x != ''}; "
     "if (_k >= 0) then {_opInv set [_k, (_opInv select _k) + [_c]]; _u setVariable ['op_inv', _opInv]} }"},
    {"uniformItems", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "_opInv select 0"},
    {"vestItems", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "_opInv select 1"},
    {"backpackItems", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "_opInv select 2"},
    {"uniformMagazines", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "(_opInv select 0) select {_x call _opIsMag}"},
    {"vestMagazines", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "(_opInv select 1) select {_x call _opIsMag}"},
    {"backpackMagazines", 'u', GameArray, 0, GameObject, "private _u = _this; " OP_INV_SYNC "(_opInv select 2) select {_x call _opIsMag}"},
    {"itemsWithMagazines", 'u', GameArray, 0, GameObject,
     "private _u = _this; " OP_INV_SYNC "(_opInv select 0) + (_opInv select 1) + (_opInv select 2)"},
    {"loadUniform", 'u', GameScalar, 0, GameObject, "private _u = _this; " OP_INV_SYNC OP_INV_MASS "0 call _opLoad"},
    {"loadVest", 'u', GameScalar, 0, GameObject, "private _u = _this; " OP_INV_SYNC OP_INV_MASS "1 call _opLoad"},
    {"loadBackpack", 'u', GameScalar, 0, GameObject, "private _u = _this; " OP_INV_SYNC OP_INV_MASS "2 call _opLoad"},
    {"removeItem", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if (_c call _opIsMag) then {_u removeMagazine _c} else { private _done = false; for '_k' from 0 to 2 do { if (!_done) then { "
     "private _l = _opInv select _k; private _i = _l findIf {_x == _c}; if (_i >= 0) then {_l deleteAt _i; _opInv set [_k, _l]; _done = true} } }; "
     "_u setVariable ['op_inv', _opInv] }"},
    {"clearAllItemsFromBackpack", 'u', GameNothing, 0, GameObject,
     "private _u = _this; " OP_INV_SYNC "{ if (_x call _opIsMag) then {_u removeMagazine _x} } forEach (_opInv select 2); "
     "_opInv set [2, []]; _u setVariable ['op_inv', _opInv]"},
    // dateToNumber [y, m, d, h, min]: the part of the year gone (0 on 1 January 0:00);
    // numberToDate [y, part]: back to a date (Old Man's day planner counts with them)
    {"dateToNumber", 'u', GameScalar, 0, GameArray,
     "private _y = _this select 0; private _leap = (_y % 4 == 0) && ((_y % 100 != 0) || (_y % 400 == 0)); "
     "private _len = [31, if (_leap) then {29} else {28}, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]; "
     "private _m = (((_this select 1) max 1) min 12); private _d = 0; "
     "for '_i' from 0 to (_m - 2) do {_d = _d + (_len select _i)}; "
     "_d = _d + ((_this select 2) - 1) + ((_this param [3, 0]) / 24) + ((_this param [4, 0]) / 1440); "
     "_d / (if (_leap) then {366} else {365})"},
    {"numberToDate", 'u', GameArray, 0, GameArray,
     "private _y = _this select 0; private _leap = (_y % 4 == 0) && ((_y % 100 != 0) || (_y % 400 == 0)); "
     "private _len = [31, if (_leap) then {29} else {28}, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31]; "
     "private _days = ((_this select 1) max 0) * (if (_leap) then {366} else {365}); private _m = 0; "
     "while {(_m < 11) && (_days >= (_len select _m))} do {_days = _days - (_len select _m); _m = _m + 1}; "
     "private _d = floor _days; private _hours = (_days - _d) * 24; private _h = floor _hours; "
     "private _min = round ((_hours - _h) * 60); if (_min >= 60) then {_min = 0; _h = _h + 1}; "
     "[_y, _m + 1, _d + 1, _h, _min]"},
    // paramsArray: the value of every mission parameter (description.ext's class Params), which
    // in a single-player game is each one's default
    {"paramsArray", 'n', GameArray, 0, 0,
     "private _r = []; {_r pushBack (getNumber (_x >> 'default'))} forEach "
     "('true' configClasses (missionConfigFile >> 'Params')); _r"},
    // finite: neither NaN nor infinite (both make x - x NaN, which equals nothing)
    {"finite", 'u', GameBool, 0, GameScalar, "(_this - _this) == 0"},
    {"rankId", 'u', GameScalar, 0, GameObject,
     "(['PRIVATE','CORPORAL','SERGEANT','LIEUTENANT','CAPTAIN','MAJOR','COLONEL'] find (rank _this)) max 0"},
    {"removeItems", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if (_c call _opIsMag) then {_u removeMagazines _c} else { _opInv = _opInv apply { private _l = _x; _l select {_x != _c} }; "
     "_u setVariable ['op_inv', _opInv] }"},
    // a group is local where its leader is; in a single-player game everything is
    {"local", 'u', GameBool, 0, GameGroup, "true"},
    {"addItemToUniform", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if ((_opSlots select 0) != '') then { _opInv set [0, (_opInv select 0) + [_c]]; _u setVariable ['op_inv', _opInv]; "
     "if (_c call _opIsMag) then {_u addMagazine _c} }"},
    {"removeItemFromUniform", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "private _l = _opInv select 0; private _i = _l findIf {_x == _c}; if (_i >= 0) then { _l deleteAt _i; _opInv set [0, _l]; "
     "_u setVariable ['op_inv', _opInv]; if (_c call _opIsMag) then {_u removeMagazine _c} }"},
    {"canAddItemToUniform", 'b', GameBool, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC OP_INV_MASS
     "private _cap = 0 call _opCap; _cap > 0 && {(0 call _opLoad) + ((_c call _opMass) / _cap) <= 1}"},
    {"addItemToVest", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if ((_opSlots select 1) != '') then { _opInv set [1, (_opInv select 1) + [_c]]; _u setVariable ['op_inv', _opInv]; "
     "if (_c call _opIsMag) then {_u addMagazine _c} }"},
    {"removeItemFromVest", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "private _l = _opInv select 1; private _i = _l findIf {_x == _c}; if (_i >= 0) then { _l deleteAt _i; _opInv set [1, _l]; "
     "_u setVariable ['op_inv', _opInv]; if (_c call _opIsMag) then {_u removeMagazine _c} }"},
    {"canAddItemToVest", 'b', GameBool, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC OP_INV_MASS
     "private _cap = 1 call _opCap; _cap > 0 && {(1 call _opLoad) + ((_c call _opMass) / _cap) <= 1}"},
    {"addItemToBackpack", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "if ((_opSlots select 2) != '') then { _opInv set [2, (_opInv select 2) + [_c]]; _u setVariable ['op_inv', _opInv]; "
     "if (_c call _opIsMag) then {_u addMagazine _c} }"},
    {"removeItemFromBackpack", 'b', GameNothing, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC
     "private _l = _opInv select 2; private _i = _l findIf {_x == _c}; if (_i >= 0) then { _l deleteAt _i; _opInv set [2, _l]; "
     "_u setVariable ['op_inv', _opInv]; if (_c call _opIsMag) then {_u removeMagazine _c} }"},
    {"canAddItemToBackpack", 'b', GameBool, GameObject, GameString,
     "private _u = _this select 0; private _c = _this select 1; " OP_INV_SYNC OP_INV_MASS
     "private _cap = 2 call _opCap; _cap > 0 && {(2 call _opLoad) + ((_c call _opMass) / _cap) <= 1}"},
    {"addMagazines", 'b', GameNothing, GameObject, GameArray,
     "for '_i' from 1 to (((_this select 1) select 1) min 20) do {(_this select 0) addMagazine ((_this select 1) select 0)}"},
    {"addMagazineGlobal", 'b', GameNothing, GameObject, GameString, "(_this select 0) addMagazine (_this select 1)"},
    {"addWeaponGlobal", 'b', GameNothing, GameObject, GameString, "(_this select 0) addWeapon (_this select 1)"},
    {"removeMagazineGlobal", 'b', GameNothing, GameObject, GameString, "(_this select 0) removeMagazine (_this select 1)"},
    {"removeWeaponGlobal", 'b', GameNothing, GameObject, GameString, "(_this select 0) removeWeapon (_this select 1)"},
    // the carried weapon whose CfgWeapons type is a handgun (2); binocular is A3Binocular (GameStateExtObj.cpp)
    {"handgunWeapon", 'u', GameString, 0, GameObject,
     "private _r = ''; { if (getNumber (configFile >> 'CfgWeapons' >> _x >> 'type') == 2) exitWith {_r = _x} } forEach weapons _this; _r"},
    {"currentMagazine", 'u', GameString, 0, GameObject, "private _m = magazines _this; if (count _m > 0) then {_m select 0} else {''}"},
    {"primaryWeaponMagazine", 'u', GameArray, 0, GameObject, "private _m = magazines _this; if (count _m > 0) then {[_m select 0]} else {[]}"},
    {"magazinesAmmo", 'u', GameArray, 0, GameObject, "(magazines _this) apply {[_x, 30]}"},
    {"magazinesAmmoFull", 'u', GameArray, 0, GameObject, "(magazines _this) apply {[_x, 30, false, -1, '']}"},
    {"getUnitLoadout", 'u', GameArray, 0, GameString,
     "[[], [], [], [], [], [], '', '', [], ['','','','','','']]"},
    {"uiSleep", 'u', GameNothing, 0, GameScalar, "sleep _this"},
    // getDebriefingText "end1": [title, subtitle, description] of the ending's CfgDebriefing class
    {"getDebriefingText", 'u', GameArray, 0, GameString,
     "private _c = missionConfigFile >> 'CfgDebriefing' >> _this; "
     "if (!isClass _c) then {_c = configFile >> 'CfgDebriefing' >> _this}; "
     "[getText (_c >> 'title'), getText (_c >> 'subtitle'), getText (_c >> 'description')]"},
    // of the assigned items only the night vision goggles are worn where they show
    {"removeAllAssignedItems", 'u', GameNothing, 0, GameObject,
     "private _u = _this; {_u unlinkItem _x} forEach ((assignedItems _u) - [headgear _u, goggles _u])"},
    {"enginesIsOnRTD", 'u', GameBool, 0, GameObject, "isEngineOn _this"},
    {"getMissionLayerEntities", 'u', GameArray, 0, GameString | GameScalar,
     "private _n = toLower (if (typeName _this == 'STRING') then {_this} else {str _this}); "
     "[(missionNamespace getVariable ['op_eden_layer_' + _n, []]) select {!isNull _x}, "
     "missionNamespace getVariable ['op_eden_layer_markers_' + _n, []]]"},
};

template <size_t I>
GameValue MacroNular(const GameState* state)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue MacroUnary(const GameState* state, GameValuePar oper1)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_this", oper1, false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue MacroBinary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(oper1);
    args.Add(oper2);
    state->VarSetLocal("_this", GameValue(args), false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros[I].code);
    state->EndContext();
    return r;
}

constexpr size_t kMacroCount = sizeof(kMacros) / sizeof(kMacros[0]);

template <size_t... I>
void RegisterMacros(std::index_sequence<I...>)
{
    static const ProcNular nulars[] = {&MacroNular<I>...};
    static const ProcUnary unaries[] = {&MacroUnary<I>...};
    static const ProcBinary binaries[] = {&MacroBinary<I>...};
    for (size_t i = 0; i < sizeof...(I); i++)
    {
        const Macro& m = kMacros[i];
        if (m.kind == 'n')
            GGameState.NewNularOp(GameNular(m.retType, m.name, nulars[i]));
        else if (m.kind == 'u')
            GGameState.NewFunction(GameFunction(m.retType, m.name, unaries[i], m.right));
        else
            GGameState.NewOperator(GameOperator(m.retType, m.name, function, binaries[i], m.left, m.right));
    }
}


// ---------------------------------------------------------------------------------------
// More macros
// ---------------------------------------------------------------------------------------

// setUnitLoadout [primary, secondary, handgun, uniform, vest, backpack, headgear, goggles,
// binocular, linked items]: what this engine carries are weapons and magazines, and the worn
// gear of Man::SetA3Gear / SetA3Uniform. An entry that is nil leaves that part as it is -- the
// function library sets one part at a time (BIS_fnc_limitAmmunition: [nil, nil, nil, uniform,
// vest, backpack, nil, ...]) -- and [] or "" empties it. A full loadout (every one of the first
// six given) replaces weapons and magazines; a partial one changes only the weapons it names,
// and the containers' magazines stay as they are.
const char* const kSetUnitLoadout =
    "private _u = _this select 0; private _l = _this select 1; "
    "if (typeName _l == 'ARRAY' && {count _l >= 6}) then { "
    "private _has = {(count _l > _this) && {!(isNil {_l select _this})}}; "
    "private _full = true; { if !(_x call _has) then {_full = false} } forEach [0, 1, 2, 3, 4, 5]; "
    "private _addMags = { { if (typeName _x == 'ARRAY' && {count _x > 0} && {typeName (_x select 0) == 'STRING'} && {isClass (configFile >> 'CfgMagazines' >> (_x select 0))}) then {_u addMagazine (_x select 0)} } forEach _this }; "
    "if (_full) then { removeAllWeapons _u } else { "
    "  private _cur = [primaryWeapon _u, secondaryWeapon _u, handgunWeapon _u]; "
    "  { if (_x call _has) then { private _w = _cur select _x; if (_w != '') then {_u removeWeapon _w} } } forEach [0, 1, 2] }; "
    "{ if (_x call _has) then { private _e = _l select _x; if (typeName _e == 'ARRAY' && {count _e > 5}) then {[_e select 4, _e select 5] call _addMags} } } forEach [0, 1, 2]; "
    "{ if (_x call _has) then { private _e = _l select _x; if (typeName _e == 'ARRAY' && {count _e > 0} && {typeName (_e select 0) == 'STRING'} && {(_e select 0) != ''}) then {_u addWeapon (_e select 0)} } } forEach [0, 1, 2]; "
    "if (3 call _has) then { private _un = _l select 3; if (typeName _un == 'ARRAY' && {count _un > 0}) then {_u forceAddUniform (_un select 0)} else {removeUniform _u} }; "
    "if (4 call _has) then { private _v = _l select 4; if (typeName _v == 'ARRAY' && {count _v > 0}) then {_u addVest (_v select 0)} else {removeVest _u} }; "
    "if (5 call _has) then { private _b = _l select 5; if (typeName _b == 'ARRAY' && {count _b > 0}) then {_u addBackpack (_b select 0)} else {removeBackpack _u} }; "
    // a full loadout fills the containers it just dressed him in: magazines, items and weapons, each in its own
    "if (_full) then { _u setVariable ['op_inv', [[], [], []]]; { private _k = _x - 3; private _c = _l select _x; "
    "  if (typeName _c == 'ARRAY' && {count _c > 1} && {typeName (_c select 1) == 'ARRAY'}) then { { if (typeName _x == 'ARRAY' && {count _x > 1}) then { "
    "    private _n = _x select 0; if (typeName _n == 'ARRAY') then {_n = _n param [0, '']}; "
    "    if (typeName _n == 'STRING' && {_n != ''}) then { for '_i' from 1 to (((_x select 1) max 0) min 12) do { "
    "      if (_k == 0) then {_u addItemToUniform _n} else { if (_k == 1) then {_u addItemToVest _n} else {_u addItemToBackpack _n} } } } } } "
    "  forEach (_c select 1) } } forEach [3, 4, 5] }; "
    "if (6 call _has) then { private _h = _l select 6; if (typeName _h == 'STRING' && {_h != ''}) then {_u addHeadgear _h} else {removeHeadgear _u} }; "
    "if (7 call _has) then { private _g = _l select 7; if (typeName _g == 'STRING' && {_g != ''}) then {_u addGoggles _g} else {removeGoggles _u} }; "
    "if (8 call _has) then { private _n = _l select 8; if (typeName _n == 'ARRAY' && {count _n > 0} && {(_n select 0) != ''}) then {_u addWeapon (_n select 0)} }; "
    "if (9 call _has) then { private _li = _l select 9; if (typeName _li == 'ARRAY' && {count _li > 5}) then { "
    "  private _nv = _li select 5; if (typeName _nv == 'STRING' && {_nv != ''}) then {_u linkItem _nv} else {_u unlinkItem (hmd _u)} } }; "
    // the weapons' items: [weapon, muzzle, pointer, optic, magazine, magazine, bipod]
    "private _wi = { private _w = _this select 0; if (typeName _w == 'ARRAY' && {count _w > 3}) then { "
    "  private _r = [_w select 1, _w select 2, _w select 3]; if (count _w > 6) then {_r set [3, _w select 6]}; _r } else {[]} }; "
    "if (0 call _has) then { { if (typeName _x == 'STRING' && {_x != ''}) then {_u addPrimaryWeaponItem _x} } forEach ([_l select 0] call _wi) }; "
    "if (1 call _has) then { { if (typeName _x == 'STRING' && {_x != ''}) then {_u addSecondaryWeaponItem _x} } forEach ([_l select 1] call _wi) }; "
    "if (2 call _has) then { { if (typeName _x == 'STRING' && {_x != ''}) then {_u addHandgunItem _x} } forEach ([_l select 2] call _wi) }; "
    "if ((0 call _has || 1 call _has || 2 call _has) && {count weapons _u > 0}) then {_u selectWeapon ((weapons _u) select 0)} }";

// Arma 3's artillery fire control, shared by commandArtilleryFire, doArtilleryFire, inRangeOfArtillery and
// getArtilleryETA. Given _gun (the vehicle) and _mag (its magazine, '' for the loaded one) it sets _v0 (the
// magazine's initSpeed) and _ch (the artilleryCharge of each of the weapon's fire modes; mortar_82mm: 0.35 / 0.7 /
// 1) from the Arma config. The generated classes' prefixes (A1v_ weapon, A1m_ magazine) are taken off first.
#define OP_ARTILLERY_PARAMS \
    "private _strip = {if (_this select [0, 2] == 'A1' && {_this select [3, 1] == '_'}) then {_this select [4]} else {_this}}; " \
    "if (typeName _mag != 'STRING') then {_mag = ''}; " \
    "if (_mag == '') then { private _ms = magazines _gun; if (count _ms > 0) then {_mag = _ms select 0} }; " \
    "_mag = _mag call _strip; private _wpn = ''; " \
    "if (count weapons _gun > 0) then {_wpn = ((weapons _gun) select 0) call _strip}; " \
    "private _v0 = getNumber (configFile >> 'CfgMagazines' >> _mag >> 'initSpeed'); if (_v0 <= 0) then {_v0 = 200}; " \
    "private _ch = []; { private _c = getNumber (configFile >> 'CfgWeapons' >> _wpn >> _x >> 'artilleryCharge'); " \
    "  if (_c > 0) then {_ch pushBack _c} } forEach (getArray (configFile >> 'CfgWeapons' >> _wpn >> 'modes')); " \
    "if (count _ch == 0) then {_ch = [0.35, 0.7, 1]}; "

// commandArtilleryFire / doArtilleryFire: [position, magazine, rounds] for a unit, an array of units or a vehicle.
// The gun fires a real round of its own weapon, loaded with the ordered magazine; its Fired handler then puts the
// round on a high arc to the ordered position. The arc is the artillery computer's (opArtillerySolve,
// Artillery::Solve): the smallest charge that reaches, high angle, drag-free (Arma 3's artillery shells have
// airFriction 0; this engine's shell carries CWA's drag, so its velocity is set along the arc while it flies).
// The round is kept alive for its flight (opShotKeepAlive): an 82 mm round to 600 m flies 28 s, and the shell's
// own timeToLive (20 s) removed it in the air without exploding -- the mortar fired and nothing landed.
const char* const kArtilleryFire =
    "private _who = _this select 0; if (typeName _who == 'ARRAY') then {_who = _who select 0}; "
    "if (typeName _who == 'GROUP') then {_who = leader _who}; private _v = vehicle _who; "
    "private _a = _this select 1; private _n = 1; if (count _a > 2) then {_n = _a select 2}; "
    "private _m = ''; if (count _a > 1) then {_m = _a select 1}; if (typeName _m != 'STRING') then {_m = ''}; "
    "_v setVariable ['op_artTarget', _a select 0]; "
    "if (isNil {_v getVariable 'op_artEH'}) then { _v setVariable ['op_artEH', _v addEventHandler ['Fired', { "
    "  private _pr = _this select 6; private _gun = _this select 0; private _t = _gun getVariable ['op_artTarget', []]; "
    "  if (!isNull _pr && {count _t >= 2}) then { "
    "    private _o = getPosASL _pr; private _dx = (_t select 0) - (_o select 0); private _dy = (_t select 1) - (_o select 1); "
    "    private _d = sqrt (_dx * _dx + _dy * _dy) max 1; private _h = (getTerrainHeightASL _t) - (_o select 2); "
    "    private _g = 9.8066; private _mag = _this select 5; "
    OP_ARTILLERY_PARAMS
    "    private _s = opArtillerySolve [_v0, _ch, _d, _h]; "
    "    private _sp = _s select 1; private _an = _s select 2; "
    "    private _vx = _sp * (cos _an) * _dx / _d; private _vy = _sp * (cos _an) * _dy / _d; private _vz = _sp * (sin _an); "
    "    _pr setVelocity [_vx, _vy, _vz]; _pr opShotKeepAlive (_s select 4); "
    "    diag_log format ['OP artillery: %1 fires %2 at %3 m, %4 m/s, %5 deg, %6 s flight%7', typeOf _gun, _mag, round _d, "
    "      round _sp, round _an, round (_s select 3), if (_s select 0) then {''} else {' (out of range)'}]; "
    "    [_pr, _vx, _vy, _vz, time, _g, _t] spawn { private _pr = _this select 0; private _last = getPosASL _pr; "
    "      while {!isNull _pr} do { _last = getPosASL _pr; "
    "        _pr setVelocity [_this select 1, _this select 2, (_this select 3) - (_this select 5) * (time - (_this select 4))]; sleep 0.02; }; "
    "      private _tg = _this select 6; "
    "      diag_log format ['OP artillery: splash after %1 s, %2 m from the ordered position', "
    "        (round (10 * (time - (_this select 4)))) / 10, round (sqrt (((_last select 0) - (_tg select 0)) ^ 2 + ((_last select 1) - (_tg select 1)) ^ 2))]; }; "
    "  }; }]]; }; "
    "[_v, _n, _m] spawn { private _v = _this select 0; private _w = weapons _v; private _m = _this select 2; "
    "  if (count _w > 0) then { for '_i' from 1 to (_this select 1) do { "
    "    if (_m != '') then {_v fire [_w select 0, 'op', _m]} else {_v fire (_w select 0)}; sleep 3; }; }; }";

// position inRangeOfArtillery [units, magazine]: whether one of the units' guns reaches it with that magazine
const char* const kInRangeOfArtillery =
    "private _p = _this select 0; private _b = _this select 1; private _u = _b select 0; "
    "if (typeName _u != 'ARRAY') then {_u = [_u]}; private _r = false; "
    "{ private _gun = vehicle _x; private _mag = ''; if (count _b > 1) then {_mag = _b select 1}; "
    "  if (!_r && {count weapons _gun > 0}) then { "
    OP_ARTILLERY_PARAMS
    "    private _o = getPosASL _gun; private _dx = (_p select 0) - (_o select 0); private _dy = (_p select 1) - (_o select 1); "
    "    private _h = (getTerrainHeightASL _p) - (_o select 2); "
    "    if ((opArtillerySolve [_v0, _ch, sqrt (_dx * _dx + _dy * _dy), _h]) select 0) then {_r = true}; }; } forEach _u; _r";

// unit getArtilleryETA [position, magazine]: seconds the round flies, -1 out of range
const char* const kGetArtilleryETA =
    "private _gun = vehicle (_this select 0); private _b = _this select 1; private _p = _b select 0; "
    "private _mag = ''; if (count _b > 1) then {_mag = _b select 1}; "
    "private _r = -1; if (count weapons _gun > 0) then { "
    OP_ARTILLERY_PARAMS
    "  private _o = getPosASL _gun; private _dx = (_p select 0) - (_o select 0); private _dy = (_p select 1) - (_o select 1); "
    "  private _s = opArtillerySolve [_v0, _ch, sqrt (_dx * _dx + _dy * _dy), (getTerrainHeightASL _p) - (_o select 2)]; "
    "  if (_s select 0) then {_r = _s select 3}; }; _r";

// The pylons of _v = _opV (set before) as [[name, magazine, ammo], ...] in _l (kept in its op_pylons, first from the Arma
// config's TransportPylonsComponent, with each pylon's attachment); _opPyIdx turns a pylon number (from 1) or name into
// an index of _l, -1 for none.
#define OP_PYLONS \
    "private _v = _opV; private _l = _v getVariable ['op_pylons', -1]; if (typeName _l != 'ARRAY') then { _l = []; " \
    "  { private _m = getText (_x >> 'attachment'); _l pushBack [configName _x, _m, getNumber (configFile >> 'CfgMagazines' >> _m >> 'count')] } " \
    "  forEach ('true' configClasses (configFile >> 'CfgVehicles' >> typeOf _v >> 'Components' >> 'TransportPylonsComponent' >> 'pylons')); " \
    "  _v setVariable ['op_pylons', _l] }; " \
    "private _opPyIdx = { private _k = _this; if (typeName _k == 'SCALAR') then { if (_k >= 1 && {_k <= count _l}) then {_k - 1} else {-1} } " \
    "  else { private _f = -1; { if (_f < 0 && {(_x select 0) == _k}) then {_f = _forEachIndex} } forEach _l; _f } }; "

const Macro kMacros2[] = {
    {"setUnitLoadout", 'b', GameNothing, GameObject, GameArray | GameString, kSetUnitLoadout},
    {"addMPEventHandler", 'b', GameScalar, GameObject, GameArray,
     "private _t = ((_this select 1) select 0); if ((toLower _t) find 'mp' == 0) then {_t = _t select [2]}; "
     "(_this select 0) addEventHandler [_t, (_this select 1) select 1]"},
    {"removeMPEventHandler", 'b', GameNothing, GameObject, GameArray, ""},
    {"setFlagAnimationPhase", 'b', GameNothing, GameObject, GameScalar, ""},
    // "name" addPublicVariableEventHandler [target, code]: in single player a public variable
    // fires no handler, the array form as little as the code form (BIS_fnc_dynamicGroups)
    {"addPublicVariableEventHandler", 'b', GameNothing, GameString, GameArray, ""},
    // agent setDestination [position, planningMode, forceReplan]: an agent here is a unit in a
    // civilian group of its own (createAgent), so it goes there by Arma 2's moveTo (Tac-Ops'
    // civilian presence walks Old Man's townsfolk so)
    {"setDestination", 'b', GameNothing, GameObject, GameArray,
     "private _p = (_this select 1) param [0, []]; if (count _p >= 2) then {(_this select 0) moveTo _p}"},
    {"removeAllMPEventHandlers", 'b', GameNothing, GameObject, GameString, ""},
    // Arma 3's control forms of list, slider and display commands this engine knows only
    // with an [idc, ...] argument (counted over Arma 3's own scripts: lbSetCurSel 227 times,
    // lbData 207, lbAdd 174, ...). Controls are numbers here; the dialogs they fill are not
    // shown, so the commands take effect on nothing and answer neutrally.
    {"lbSetCurSel", 'b', GameNothing, GameAny, GameScalar, ""},
    {"lbData", 'b', GameString, GameAny, GameScalar, "''"},
    {"lbAdd", 'b', GameScalar, GameAny, GameString, "0"},
    {"lbValue", 'b', GameScalar, GameAny, GameScalar, "0"},
    {"lbText", 'b', GameString, GameAny, GameScalar, "''"},
    {"lbPicture", 'b', GameString, GameAny, GameScalar, "''"},
    {"lbSetData", 'b', GameNothing, GameAny, GameArray, ""},
    {"lbSetValue", 'b', GameNothing, GameAny, GameArray, ""},
    {"lbSetPicture", 'b', GameNothing, GameAny, GameArray, ""},
    {"lbSetColor", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbAddRow", 'b', GameScalar, GameAny, GameArray, "0"},
    {"lnbData", 'b', GameString, GameAny, GameArray, "''"},
    {"lnbText", 'b', GameString, GameAny, GameArray, "''"},
    {"lnbValue", 'b', GameScalar, GameAny, GameArray, "0"},
    {"lnbSetData", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbSetText", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbSetValue", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbSetPicture", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbSetColor", 'b', GameNothing, GameAny, GameArray, ""},
    {"lnbSetCurSelRow", 'b', GameNothing, GameAny, GameScalar, ""},
    {"sliderSetPosition", 'b', GameNothing, GameAny, GameScalar, ""},
    {"sliderSetRange", 'b', GameNothing, GameAny, GameArray, ""},
    // a title display (BIS_fnc_playVideo's, cutRsc's stand-ins) closes, its script controls with it
    {"closeDisplay", 'b', GameNothing, GameAny, GameScalar,
     "if ((_this select 0) isEqualType 0) then {opA3RscClose (_this select 0)}"},
    // unit skill "aimingAccuracy": this engine has one skill per unit
    {"skill", 'b', GameScalar, GameObject, GameString, "skill (_this select 0)"},
    {"getGroupIcon", 'b', GameArray, GameGroup, GameScalar, "[]"},
    // position nearRoads radius: the road network is not exposed to scripts yet
    {"nearRoads", 'b', GameArray, GameArray | GameObject, GameScalar, "[]"},
    // forms Arma 3 adds to older commands (seen in the showcases): a skill by name (the
    // engine has one skill per unit), fog with decay and base, a named or numbered cut layer
    {"setSkill", 'b', GameNothing, GameObject, GameArray, ""},
    // addMagazine [name, rounds]: the magazine (a full one)
    {"addMagazine", 'b', GameNothing, GameObject, GameArray, "(_this select 0) addMagazine ((_this select 1) select 0)"},
    // reveal [target, knowledge]: the knowledge level has no counterpart, the target is revealed
    {"reveal", 'b', GameNothing, GameObject | GameGroup, GameArray, "(_this select 0) reveal ((_this select 1) select 0)"},
    {"setFog", 'b', GameNothing, GameScalar, GameArray, "(_this select 0) setFog ((_this select 1) select 0)"},
    {"cutText", 'b', GameNothing, GameString | GameScalar, GameArray, "cutText (_this select 1)"},
    {"titleText", 'b', GameNothing, GameString | GameScalar, GameArray, "titleText (_this select 1)"},
    {"enableWeaponDisassembly", 'b', GameNothing, GameObject, GameBool, ""},
    // vehicle lock 0..3 (Arma 3: unlocked, default, locked, locked for the player)
    // setDamage [damage, useEffects]: the effects flag has no counterpart
    {"setDamage", 'b', GameNothing, GameObject, GameArray, "(_this select 0) setDamage ((_this select 1) select 0)"},
    // Artillery (Arma 3 audit, Showcase_Infantry: its mortar fires with commandArtilleryFire and the mission waits for
    // the splash). The gun fires a real round of its own weapon (sound, muzzle, Fired event with the projectile),
    // which then flies a high arc to the ordered position (kArtilleryFire).
    {"getArtilleryAmmo", 'u', GameArray, 0, GameArray,
     "private _r = []; { private _v = vehicle _x; { if !(_x in _r) then {_r pushBack _x} } forEach (magazines _v) } forEach _this; _r"},
    {"commandArtilleryFire", 'b', GameNothing, GameAny, GameArray, kArtilleryFire},
    {"doArtilleryFire", 'b', GameNothing, GameAny, GameArray, kArtilleryFire},
    {"inRangeOfArtillery", 'b', GameBool, GameArray, GameArray, kInRangeOfArtillery},
    {"getArtilleryETA", 'b', GameScalar, GameObject, GameArray, kGetArtilleryETA},
    // ---- former stubs whose neutral answer changed the game (docs/verification/arma3-stub-bewertung.md) ----
    // weather and sky from the world: wind as the engine blows it, the fog it shows
    {"windDir", 'n', GameScalar, 0, 0, "private _w = wind; (((_w select 0) atan2 (_w select 1)) + 360) mod 360"},
    {"windStr", 'n', GameScalar, 0, 0, "((vectorMagnitude wind) / 10) min 1"},
    {"fogParams", 'n', GameArray, 0, 0, "[fog, 0, 0]"},
    // the unit's group leader leads its formation; it looks where it faces; it breathes with its eyes above the sea
    {"formationLeader", 'u', GameObject, 0, GameObject, "leader _this"},
    {"eyeDirection", 'u', GameArray, 0, GameObject, "vectorDir _this"},
    {"unitAimPositionVisual", 'u', GameArray, 0, GameObject, "aimPos _this"},
    {"isAbleToBreathe", 'u', GameBool, 0, GameObject, "((eyePos _this) select 2) > 0"},
    {"getBleedingRemaining", 'u', GameScalar, 0, GameObject, "0"},
    {"currentCommand", 'u', GameString, 0, GameObject, "''"},
    {"nameSound", 'u', GameString, 0, GameObject, "''"},
    {"missileTarget", 'u', GameObject, 0, GameObject, "objNull"},
    {"configOf", 'u', GameString, 0, GameObject, "configFile >> 'CfgVehicles' >> typeOf _this"},
    // a street lamp is lit when it is switched on, or on automatic at night
    {"isLightOn", 'u', GameBool, 0, GameAny,
     "if (typeName _this != 'OBJECT') then {false} else { private _s = lightIsOn _this; "
     "_s == 'ON' || {_s == 'AUTO' && {sunOrMoon < 0.5}} }"},
    // unit traits: what a script sets, else the soldier class's own (attendant, engineer, canDeactivateMines,
    // uavHacker), the coefficients 1
    {"setUnitTrait", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) setVariable ['op_trait_' + toLower ((_this select 1) select 0), (_this select 1) select 1]"},
    {"getUnitTrait", 'b', GameAny, GameObject, GameString,
     "private _u = _this select 0; private _t = toLower (_this select 1); private _v = _u getVariable ['op_trait_' + _t, 'op_none']; "
     "if (typeName _v == 'STRING' && {_v == 'op_none'}) then { private _c = configFile >> 'CfgVehicles' >> typeOf _u; "
     "  _v = if (_t == 'medic') then {getNumber (_c >> 'attendant') > 0} else { if (_t == 'engineer') then {getNumber (_c >> 'engineer') > 0} else { "
     "  if (_t == 'explosivespecialist') then {getNumber (_c >> 'canDeactivateMines') > 0} else { "
     "  if (_t == 'uavhacker') then {getNumber (_c >> 'uavHacker') > 0} else { "
     "  if (_t in ['audiblecoef', 'camouflagecoef', 'loadcoef']) then {1} else {false} } } } } }; _v"},
    // side scores and the player's: kept per side; [infantry, soft, armour, air, deaths, total] with the total
    {"addScoreSide", 'b', GameNothing, GameSide, GameScalar,
     "private _k = 'op_scoreSide_' + str (_this select 0); "
     "missionNamespace setVariable [_k, (missionNamespace getVariable [_k, 0]) + (_this select 1)]"},
    {"scoreSide", 'u', GameScalar, 0, GameSide, "missionNamespace getVariable ['op_scoreSide_' + str _this, 0]"},
    {"getPlayerScores", 'u', GameArray, 0, GameObject, "[0, 0, 0, 0, 0, score _this]"},
    // weapons with their attachments, and what a crate holds, in Arma 3's layouts
    {"weaponsItems", 'u', GameArray, 0, GameObject,
     "private _u = _this; private _p = primaryWeapon _u; (weapons _u) apply { if (_x == _p && {_p != ''}) then { "
     "  private _i = primaryWeaponItems _u + ['', '', '', '']; [_x, _i select 0, _i select 1, _i select 2, [], [], _i select 3] } "
     "  else {[_x, '', '', '', [], [], '']} }"},
    {"weaponsItemsCargo", 'u', GameArray, 0, GameObject,
     "private _g = getWeaponCargo _this; private _r = []; "
     "{ for '_i' from 1 to ((_g select 1) select _forEachIndex) do {_r pushBack [_x, '', '', '', [], [], '']} } forEach (_g select 0); _r"},
    {"magazinesAmmoCargo", 'u', GameArray, 0, GameObject,
     "private _g = getMagazineCargo _this; private _r = []; "
     "{ private _n = getNumber (configFile >> 'CfgMagazines' >> _x >> 'count') max 1; "
     "  for '_i' from 1 to ((_g select 1) select _forEachIndex) do {_r pushBack [_x, _n]} } forEach (_g select 0); _r"},
    // turrets: a CWA carrier has one weapons list, its gunner's (aircraft: the pilot's too); turret [0] and the
    // driver's [-1] answer it, any other turret has none
    {"weaponsTurret", 'b', GameArray, GameObject, GameArray,
     "if ((_this select 1) isEqualTo [0] || {(_this select 1) isEqualTo [-1]}) then {weapons (_this select 0)} else {[]}"},
    {"magazinesTurret", 'b', GameArray, GameObject, GameArray,
     "if ((_this select 1) isEqualTo [0] || {(_this select 1) isEqualTo [-1]}) then {magazines (_this select 0)} else {[]}"},
    {"currentWeaponTurret", 'b', GameString, GameObject, GameArray,
     "if ((_this select 1) isEqualTo [0] || {(_this select 1) isEqualTo [-1]}) then {currentWeapon (_this select 0)} else {''}"},
    {"magazinesAllTurrets", 'u', GameArray, 0, GameObject,
     "(magazines _this) apply {[_x, [0], getNumber (configFile >> 'CfgMagazines' >> _x >> 'count') max 1, -1, -1]}"},
    // pylons: the loadout is kept and read back ([name, magazine, ammo] per pylon in op_pylons, first from the
    // vehicle's TransportPylonsComponent); the CWA carrier's own weapons still fire (no pylon weapon simulation)
    {"setPylonLoadout", 'b', GameBool, GameObject, GameArray, "private _opV = _this select 0; " OP_PYLONS
     "private _a = _this select 1; private _i = (_a select 0) call _opPyIdx; if (_i < 0) then {false} else { "
     "  private _m = _a select 1; (_l select _i) set [1, _m]; "
     "  (_l select _i) set [2, getNumber (configFile >> 'CfgMagazines' >> _m >> 'count')]; _v setVariable ['op_pylons', _l]; true }"},
    {"setAmmoOnPylon", 'b', GameNothing, GameObject, GameArray, "private _opV = _this select 0; " OP_PYLONS
     "private _a = _this select 1; private _i = (_a select 0) call _opPyIdx; "
     "if (_i >= 0) then { (_l select _i) set [2, (_a select 1) max 0]; _v setVariable ['op_pylons', _l] }"},
    {"ammoOnPylon", 'b', GameScalar, GameObject, GameAny, "private _opV = _this select 0; " OP_PYLONS
     "private _i = (_this select 1) call _opPyIdx; if (_i < 0) then {0} else {(_l select _i) select 2}"},
    {"getPylonMagazines", 'u', GameArray, 0, GameObject,
     "private _opV = _this; " OP_PYLONS "_l apply {_x select 1}"},
    {"getAllPylonsInfo", 'u', GameArray, 0, GameObject,
     "private _opV = _this; " OP_PYLONS
     "private _r = []; { _r pushBack [_forEachIndex + 1, _x select 0, [-1], _x select 1, _x select 2, '']} forEach _l; _r"},
    // the turret paths Arma 3's config gives the class ([[0], [0, 0], ...], two levels), and whether it is a drone
    {"allTurrets", 'u', GameArray, 0, GameAny,
     "private _v = _this; if (typeName _v == 'ARRAY') then {_v = _v select 0}; private _r = []; "
     "{ private _i = _forEachIndex; _r pushBack [_i]; { _r pushBack [_i, _forEachIndex] } forEach ('true' configClasses (_x >> 'Turrets')) } "
     "forEach ('true' configClasses (configFile >> 'CfgVehicles' >> typeOf _v >> 'Turrets')); _r"},
    {"unitIsUAV", 'u', GameBool, 0, GameObject, "getNumber (configFile >> 'CfgVehicles' >> typeOf _this >> 'isUav') == 1"},
    // isAutonomous: Arma 3's drones fly on their own until a terminal takes them (setAutonomous is a stub, so this
    // stays the default): true for a drone, false for anything else. Was missing (05.12.).
    {"isAutonomous", 'u', GameBool, 0, GameObject, "getNumber (configFile >> 'CfgVehicles' >> typeOf _this >> 'isUav') == 1"},
    // Ropes and sling loading (05.12.; the commands were missing or stubs). A rope is a hidden helper object
    // (op_rope = [from, fromPoint, to, toPoint, length]); the hooked object hangs attachTo'd under its vehicle at the
    // rope's length, so it moves with the helicopter but does not swing, and no rope is drawn yet. Memory points
    // given by name hang at the vehicle's centre. op_ropes on the vehicle lists its ropes, op_ropeFrom on the load
    // the vehicle it hangs from. enableRopeAttach false (op_ropeOff) keeps an object from being hooked.
    {"ropeAttachEnabled", 'u', GameBool, 0, GameObject, "!isNull _this && {!(_this getVariable ['op_ropeOff', false])}"},
    {"enableRopeAttach", 'b', GameNothing, GameObject, GameBool, "(_this select 0) setVariable ['op_ropeOff', !(_this select 1)]"},
    {"ropeCreate", 'u', GameObject, 0, GameArray,
     "private _a = _this; private _from = _a select 0; private _fp = _a select 1; if (typeName _fp != 'ARRAY') then {_fp = [0,0,-1]}; "
     "private _to = objNull; private _tp = [0,0,0]; private _len = 10; "
     "if (count _a >= 4 && {typeName (_a select 2) == 'OBJECT'}) then { _to = _a select 2; _tp = _a select 3; "
     "  if (typeName _tp != 'ARRAY') then {_tp = [0,0,0]}; "
     // [from, fromPoint, to, toPoint, segments, length] (Arma 3 1.34) or [from, fromPoint, to, toPoint, length, ...]
     "  _len = if (count _a >= 6 && {typeName (_a select 5) == 'SCALAR'}) then {_a select 5} else { "
     "    if (count _a >= 5 && {typeName (_a select 4) == 'SCALAR'}) then {_a select 4} else {10} } } "
     "else { if (count _a >= 3 && {typeName (_a select 2) == 'SCALAR'}) then {_len = _a select 2} }; "
     "if (isNull _from || {!isNull _to && {!(ropeAttachEnabled _to)}}) then {objNull} else { "
     "  private _r = 'HeliHEmpty' createVehicleLocal [-5000, -5000, 0]; if (isNull _r) then {objNull} else { _r hideObject true; "
     "  _r setVariable ['op_rope', [_from, _fp, _to, _tp, _len]]; "
     "  private _l = (_from getVariable ['op_ropes', []]) select {!isNull _x}; _l pushBack _r; _from setVariable ['op_ropes', _l]; "
     "  if (!isNull _to) then { _to attachTo [_from, [(_fp select 0) - (_tp select 0), (_fp select 1) - (_tp select 1), (_fp select 2) - (_tp select 2) - _len]]; "
     "    _to setVariable ['op_ropeFrom', _from] }; _r } }"},
    {"ropes", 'u', GameArray, 0, GameObject, "(_this getVariable ['op_ropes', []]) select {!isNull _x}"},
    {"ropeLength", 'u', GameScalar, 0, GameObject, "((_this getVariable ['op_rope', [objNull, [], objNull, [], 0]]) select 4)"},
    {"ropeAttachedObjects", 'u', GameArray, 0, GameObject,
     "private _r = []; { private _t = (_x getVariable ['op_rope', [objNull, [], objNull]]) select 2; "
     "if (!isNull _t && {!(_t in _r)}) then {_r pushBack _t} } forEach ropes _this; _r"},
    {"ropeAttachedTo", 'u', GameObject, 0, GameObject, "_this getVariable ['op_ropeFrom', objNull]"},
    {"ropeDestroy", 'u', GameNothing, 0, GameObject,
     "private _d = _this getVariable ['op_rope', []]; if (count _d > 0) then { private _from = _d select 0; private _to = _d select 2; "
     "  _from setVariable ['op_ropes', (ropes _from) - [_this]]; "
     "  if (!isNull _to && {{((_x getVariable ['op_rope', [objNull, [], objNull]]) select 2) isEqualTo _to} count (ropes _from) == 0}) then "
     "  { detach _to; _to setVariable ['op_ropeFrom', objNull] }; deleteVehicle _this }"},
    {"ropeCut", 'b', GameNothing, GameObject, GameScalar, "ropeDestroy (_this select 0)"},
    {"ropeDetach", 'b', GameNothing, GameObject, GameObject,
     "private _d = (_this select 1) getVariable ['op_rope', []]; if (count _d > 0 && {(_d select 2) isEqualTo (_this select 0)}) then "
     "{ detach (_this select 0); (_this select 0) setVariable ['op_ropeFrom', objNull]; _d set [2, objNull]; (_this select 1) setVariable ['op_rope', _d] }"},
    {"ropeAttachTo", 'b', GameNothing, GameObject, GameAny,
     "private _o = _this select 0; private _a = _this select 1; private _r = if (typeName _a == 'ARRAY') then {_a select 0} else {_a}; "
     "private _tp = if (typeName _a == 'ARRAY' && {count _a > 1} && {typeName (_a select 1) == 'ARRAY'}) then {_a select 1} else {[0,0,0]}; "
     "private _d = _r getVariable ['op_rope', []]; if (count _d > 0 && {ropeAttachEnabled _o}) then { private _from = _d select 0; private _fp = _d select 1; "
     "  _o attachTo [_from, [(_fp select 0) - (_tp select 0), (_fp select 1) - (_tp select 1), (_fp select 2) - (_tp select 2) - (_d select 4)]]; "
     "  _o setVariable ['op_ropeFrom', _from]; _d set [2, _o]; _d set [3, _tp]; _r setVariable ['op_rope', _d] }"},
    {"ropeUnwind", 'b', GameNothing, GameObject, GameArray,
     "private _r = _this select 0; private _a = _this select 1; private _d = _r getVariable ['op_rope', []]; if (count _d > 0) then { "
     "  private _len = if (count _a > 2 && {_a select 2}) then {(_d select 4) + (_a select 1)} else {_a select 1}; _d set [4, _len max 0.5]; "
     "  _r setVariable ['op_rope', _d]; private _to = _d select 2; if (!isNull _to) then {_to ropeAttachTo [_r, _d select 3]} }"},
    {"ropeUnwound", 'u', GameBool, 0, GameObject, "true"},
    {"ropeEndPosition", 'u', GameArray, 0, GameObject,
     "private _d = _this getVariable ['op_rope', []]; if (count _d == 0) then {[]} else { private _from = _d select 0; private _to = _d select 2; "
     "  private _p1 = AGLToASL (_from modelToWorld (_d select 1)); "
     "  [_p1, if (isNull _to) then {[_p1 select 0, _p1 select 1, (_p1 select 2) - (_d select 4)]} else {AGLToASL (_to modelToWorld (_d select 3))}] }"},
    // sling loading: what the vehicle's config may lift (slingLoadMaxCargoMass) against the load's mass
    {"canSlingLoad", 'b', GameBool, GameObject, GameObject,
     "private _m = getNumber (configFile >> 'CfgVehicles' >> typeOf (_this select 0) >> 'slingLoadMaxCargoMass'); "
     "_m > 0 && {ropeAttachEnabled (_this select 1)} && {getMass (_this select 1) <= _m}"},
    {"setSlingLoad", 'b', GameBool, GameObject, GameObject,
     "private _v = _this select 0; private _c = _this select 1; { ropeDestroy _x } forEach ropes _v; "
     "if (isNull _c) then {true} else { if (_v canSlingLoad _c) then { !isNull (ropeCreate [_v, [0,0,-1], _c, [0,0,0], 10]) } else {false} }"},
    {"getSlingLoad", 'u', GameObject, 0, GameObject, "private _l = ropeAttachedObjects _this; if (count _l > 0) then {_l select 0} else {objNull}"},
    // orders and weapons that map onto CWA's own commands
    {"forceWeaponFire", 'b', GameNothing, GameObject, GameArray, "(_this select 0) fire (_this select 1)"},
    {"setVehicleAmmoDef", 'b', GameNothing, GameObject, GameScalar, "(_this select 0) setVehicleAmmo (_this select 1)"},
    {"selectWeaponTurret", 'b', GameNothing, GameObject, GameArray, "(_this select 0) selectWeapon ((_this select 1) select 0)"},
    {"addWeaponItem", 'b', GameNothing, GameObject, GameArray,
     "private _u = _this select 0; private _a = _this select 1; private _i = _a select 1; "
     "if (typeName _i == 'ARRAY') then {_i = _i select 0}; "
     "if ((_a select 0) == primaryWeapon _u) then {_u addPrimaryWeaponItem _i} else { "
     "  if ((_a select 0) == secondaryWeapon _u) then {_u addSecondaryWeaponItem _i} else {_u addHandgunItem _i} }"},
    {"addWeaponWithAttachmentsCargo", 'b', GameNothing, GameObject, GameArray,
     "private _a = _this select 1; (_this select 0) addWeaponCargo [(_a select 0) select 0, _a param [1, 1]]"},
    {"addWeaponWithAttachmentsCargoGlobal", 'b', GameNothing, GameObject, GameArray,
     "(_this select 0) addWeaponWithAttachmentsCargo (_this select 1)"},
    // Arma 3's locked is 0..3; the driver, cargo and turret seats are locked from 2 on
    {"lockedDriver", 'u', GameBool, 0, GameObject, "(locked _this) >= 2"},
    {"lockedCargo", 'b', GameBool, GameObject, GameScalar, "(locked (_this select 0)) >= 2"},
    {"lockedTurret", 'b', GameBool, GameObject, GameArray, "(locked (_this select 0)) >= 2"},
    // the CWA carrier's gunner sits in turret [0], its driver (an aircraft's pilot) in [-1]; others in none
    {"unitTurret", 'b', GameArray, GameObject, GameObject,
     "private _v = _this select 0; private _u = _this select 1; "
     "if (gunner _v == _u) then {[0]} else { if (driver _v == _u) then {[-1]} else {[]} }"},
    {"assignAsTurret", 'b', GameNothing, GameObject, GameArray, "(_this select 0) assignAsGunner ((_this select 1) select 0)"},
    {"commandGetOut", 'u', GameNothing, 0, GameObject | GameArray,
     "if (typeName _this == 'ARRAY') then { {doGetOut _x} forEach _this } else {doGetOut _this}"},
    {"doSuppressiveFire", 'b', GameNothing, GameObject | GameArray, GameObject | GameArray,
     "private _t = _this select 1; if (typeName _t == 'OBJECT') then { "
     "  { _x doFire _t } forEach (if (typeName (_this select 0) == 'ARRAY') then {_this select 0} else {[_this select 0]}) }"},
    {"setPosASLW", 'b', GameNothing, GameObject, GameArray, "(_this select 0) setPosASL (_this select 1)"},
    // chat and radio on CWA's channels: the command channel is the group's, a custom one everybody's
    {"commandChat", 'b', GameNothing, GameObject, GameString, "(_this select 0) groupChat (_this select 1)"},
    {"commandRadio", 'b', GameNothing, GameObject, GameString, "(_this select 0) groupRadio (_this select 1)"},
    {"customChat", 'b', GameNothing, GameObject, GameArray, "(_this select 0) globalChat ((_this select 1) select 1)"},
    {"customRadio", 'b', GameNothing, GameObject, GameArray, "(_this select 0) groupRadio ((_this select 1) select 1)"},
    // ctrlIDD display: displays are numbered by their IDD here (findDisplay 46 is 46); a stand-in title display
    // (from 100000, GameStateExtA3Rsc.cpp) and displayNull answer -1. It said -1 for every display (162 missions)
    {"ctrlIDD", 'u', GameScalar, 0, GameScalar, "if (_this >= 0 && {_this < 100000}) then {floor _this} else {-1}"},
    // matrixMultiply [a, b]: a (n x m) times b (m x p)
    {"matrixMultiply", 'b', GameArray, GameArray, GameArray,
     "private _b = _this select 1; private _p = count (_b select 0); private _r = []; "
     "{ private _row = _x; private _o = []; for '_j' from 0 to (_p - 1) do { private _s = 0; "
     "  { _s = _s + _x * ((_b select _forEachIndex) select _j) } forEach _row; _o pushBack _s }; _r pushBack _o } forEach (_this select 0); _r"},
};

template <size_t I>
GameValue Macro2Binary(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(oper1);
    args.Add(oper2);
    state->VarSetLocal("_this", GameValue(args), false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros2[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue Macro2Nular(const GameState* state)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros2[I].code);
    state->EndContext();
    return r;
}

template <size_t I>
GameValue Macro2Unary(const GameState* state, GameValuePar oper1)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_this", oper1, false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kMacros2[I].code);
    state->EndContext();
    return r;
}

// By kind, as RegisterMacros does. This table used to register every entry as a binary operator, whatever its kind:
// a unary macro put here (getArtilleryAmmo) became an "unknown operator" at run time, with no error at start-up.
template <size_t... I>
void RegisterMacros2(std::index_sequence<I...>)
{
    static const ProcNular nulars[] = {&Macro2Nular<I>...};
    static const ProcUnary unaries[] = {&Macro2Unary<I>...};
    static const ProcBinary binaries[] = {&Macro2Binary<I>...};
    for (size_t i = 0; i < sizeof...(I); i++)
    {
        const Macro& m = kMacros2[i];
        if (m.kind == 'n')
            GGameState.NewNularOp(GameNular(m.retType, m.name, nulars[i]));
        else if (m.kind == 'u')
            GGameState.NewFunction(GameFunction(m.retType, m.name, unaries[i], m.right));
        else
            GGameState.NewOperator(GameOperator(m.retType, m.name, function, binaries[i], m.left, m.right));
    }
}

// ---------------------------------------------------------------------------------------
// Tables
// ---------------------------------------------------------------------------------------

const GameNular A3Nular[] = {
    GameNular(GameNothing, "forceWeatherChange", A3ForceWeatherChange),
    GameNular(GameScalar, "sunOrMoon", A3SunOrMoon),
    GameNular(GameHashMap, "createHashMap", A3CreateHashMap),
    GameNular(GameString, "endl", A3Endl),
    GameNular(GameScalar, "scriptNull", A3ScriptNull),
    GameNular(GameArray, "opA3AllEntities", A3AllEntities),
    GameNular(GameBool, "dynamicSimulationSystemEnabled", A3DynSimSystemEnabled),
    // Arma 3's name for the resistance side (BIS_fnc_sideColor, BIS_fnc_sideID, ...)
    GameNular(GameSide, "independent", SideResistance),
    GameNular(GameBool, "canSuspend", A3CanSuspend),
    GameNular(GameScalar, "pixelW", A3PixelW),
    GameNular(GameScalar, "pixelH", A3PixelH),
    GameNular(GameScalar, "pixelGrid", A3PixelGrid),
    GameNular(GameScalar, "pixelGridBase", A3PixelGridNoUIScale),
    GameNular(GameScalar, "pixelGridNoUIScale", A3PixelGridNoUIScale),
    GameNular(GameBool, "hasInterface", A3True),
    GameNular(GameBool, "isDedicated", A3False),
    GameNular(GameBool, "isMultiplayer", A3False),
    GameNular(GameBool, "isMultiplayerSolo", A3False),
    GameNular(GameBool, "didJIP", A3False),
    GameNular(GameScalar, "clientOwner", A3Two),
    GameNular(GameScalar, "remoteExecutedOwner", A3Two),
    GameNular(GameBool, "isRemoteExecuted", A3False),
    GameNular(GameBool, "isRemoteExecutedJIP", A3False),
    GameNular(GameBool, "is3DEN", A3False),
    GameNular(GameBool, "is3DENMultiplayer", A3False),
    GameNular(GameBool, "is3DENPreview", A3False),
    GameNular(GameBool, "isGamePaused", A3False),
    GameNular(GameBool, "isFilePatchingEnabled", A3False),
    GameNular(GameBool, "isSteamMission", A3False),
    GameNular(GameArray, "allMapMarkers", A3AllMapMarkers),
};

const GameFunction A3Unary[] = {
    GameFunction(GameString, "opMagKey", A3OpMagKey, GameString),
    GameFunction(GameArray, "opArtillerySolve", A3OpArtillerySolve, GameArray),
    GameFunction(GameBool, "isBurning", A3IsBurning, GameObject),
    GameFunction(GameScalar, "moonPhase", A3MoonPhase, GameArray),
    GameFunction(GameArray, "getShotParents", A3GetShotParents, GameObject),
    GameFunction(GameArray, "triggerStatements", A3TriggerStatements, GameObject),
    GameFunction(GameArray, "triggerTimeout", A3TriggerTimeout, GameObject),
    GameFunction(GameObject, "attachedTo", Arma3AttachedTo, GameObject),
    GameFunction(GameArray, "attachedObjects", Arma3AttachedObjects, GameObject),
    GameFunction(GameArray, "allVariables", Arma3AllVariables, GameObject | GameGroup | GameString),
    GameFunction(GameString, "taskType", Arma3TaskType, GameString),
    GameFunction(GameBool, "params", A3Params, GameArray),
    GameFunction(GameScalar, "playableSlotsNumber", A3PlayableSlotsNumber, GameSide),
    GameFunction(GameString, "waypointType", WaypointGetType, GameArray),
    GameFunction(GameString, "unitPos", ObjGetUnitPos, GameObject),
    GameFunction(GameArray, "weaponState", A3WeaponState, GameObject),
    GameFunction(GameArray, "weaponState", A3WeaponStateArray, GameArray),
    GameFunction(GameBool, "isDamageAllowed", A3IsDamageAllowed, GameObject),
    GameFunction(GameString, "binocular", A3Binocular, GameObject),
    GameFunction(GameString, "waypointSpeed", WaypointGetSpeed, GameArray),
    GameFunction(GameString, "waypointBehaviour", WaypointGetBehaviour, GameArray),
    GameFunction(GameString, "waypointCombatMode", WaypointGetCombatMode, GameArray),
    GameFunction(GameString, "waypointFormation", WaypointGetFormation, GameArray),
    GameFunction(GameArray, "waypointTimeout", WaypointGetTimeout, GameArray),
    GameFunction(GameArray, "waypointStatements", WaypointGetStatements, GameArray),
    GameFunction(GameString, "waypointScript", WaypointGetScript, GameArray),
    GameFunction(GameAny, "param", A3Param, GameArray | GameScalar),
    GameFunction(GameNothing, "reverse", A3Reverse, GameArray),
    GameFunction(GameNothing, "diag_log", A3DiagLog, GameAny),
    GameFunction(GameBool, "ctrlDelete", A3CtrlDelete, GameScalar),
    GameFunction(GameNothing, "removeHeadgear", A3RemoveGear<ManType::A3GearHeadgear>, GameObject),
    GameFunction(GameNothing, "removeVest", A3RemoveGear<ManType::A3GearVest>, GameObject),
    GameFunction(GameNothing, "removeBackpackGlobal", A3RemoveGear<ManType::A3GearBackpack>, GameObject),
    // every entity, logics and modules too (BIS_fnc_initModules finds the mission's modules so;
    // Old Man's init_systems.sqf its sectors and patrol areas)
    GameFunction(GameArray, "entities", A3EntitiesOfKind, GameString),
    GameFunction(GameArray, "entities", A3EntitiesOfKinds, GameArray),
    GameFunction(GameArray, "allMissionObjects", A3EntitiesOfKind, GameString),
    GameFunction(GameScalar, "random", A3RandomGaussian, GameArray),
    GameFunction(GameBool, "simulationEnabled", A3SimulationEnabled, GameObject),
    GameFunction(GameString, "triggerType", A3TriggerType, GameObject),
    GameFunction(GameScalar, "triggerTimeoutCurrent", A3TriggerTimeoutCurrent, GameObject),
    GameFunction(GameBool, "dynamicSimulationEnabled", A3DynSimEnabled, GameObject | GameGroup),
    GameFunction(GameNothing, "enableDynamicSimulationSystem", A3EnableDynSimSystem, GameBool),
    GameFunction(GameScalar, "dynamicSimulationDistance", A3DynSimDistance, GameString),
    GameFunction(GameScalar, "dynamicSimulationDistanceCoef", A3DynSimCoef, GameString),
    GameFunction(GameNothing, "removeGoggles", A3RemoveGear<ManType::A3GearGoggles>, GameObject),
    GameFunction(GameString, "goggles", A3GearOf<ManType::A3GearGoggles>, GameObject),
    GameFunction(GameString, "hmd", A3GearOf<ManType::A3GearNVG>, GameObject),
    GameFunction(GameNothing, "removeUniform", A3RemoveUniform, GameObject),
    GameFunction(GameString, "uniform", A3UniformOf, GameObject),
    GameFunction(GameString, "headgear", A3GearOf<ManType::A3GearHeadgear>, GameObject),
    GameFunction(GameString, "vest", A3GearOf<ManType::A3GearVest>, GameObject),
    GameFunction(GameString, "backpack", A3GearOf<ManType::A3GearBackpack>, GameObject),
    GameFunction(GameScalar, "ctrlScale", A3CtrlScale, GameScalar),
    GameFunction(GameArray, "ctrlAngle", A3CtrlAngle, GameScalar),
    GameFunction(GameScalar, "ctrlTextHeight", A3CtrlTextHeight, GameScalar),
    GameFunction(GameScalar, "ctrlIDC", A3CtrlIdc, GameScalar),
    GameFunction(GameScalar, "ctrlType", A3CtrlType, GameScalar),
    GameFunction(GameString, "ctrlClassName", A3CtrlClassName, GameScalar),
    GameFunction(GameScalar, "getOxygenRemaining", A3OxygenRemaining, GameObject),
    GameFunction(GameAny, "try", A3Try, GameString),
    GameFunction(GameNothing, "throw", A3Throw, GameVoid),
    GameFunction(GameAny, "selectRandom", A3SelectRandom, GameArray),
    GameFunction(GameAny, "selectRandomWeighted", A3SelectRandomWeighted, GameArray),
    GameFunction(GameAny, "selectMax", A3SelectMax, GameArray),
    GameFunction(GameAny, "selectMin", A3SelectMin, GameArray),
    GameFunction(GameString, "trim", A3Trim, GameString),
    GameFunction(GameString, "toLowerANSI", A3ToLowerAnsi, GameString),
    GameFunction(GameString, "toUpperANSI", A3ToUpperAnsi, GameString),
    GameFunction(GameScalar, "linearConversion", A3LinearConversion, GameArray),
    GameFunction(GameArray, "vectorLinearConversion", A3VectorLinearConversion, GameArray),
    GameFunction(GameScalar, "vectorMagnitude", A3VectorMagnitude, GameArray),
    GameFunction(GameScalar, "vectorMagnitudeSqr", A3VectorMagnitudeSqr, GameArray),
    GameFunction(GameArray, "vectorNormalized", A3VectorNormalized, GameArray),
    GameFunction(GameScalar, "getTerrainHeightASL", A3TerrainHeightASL, GameArray),
    GameFunction(GameHashMap, "createHashMapFromArray", A3CreateHashMapFromArray, GameArray),
    GameFunction(GameArray, "keys", A3HashKeys, GameHashMap),
    GameFunction(GameArray, "values", A3HashValues, GameHashMap),
    GameFunction(GameScalar, "count", A3CountHashOrString, GameHashMap),
    GameFunction(GameArray, "toArray", A3HashToArray, GameHashMap),
    GameFunction(GameString, "compileFinal", A3CompileFinal, GameString),
    GameFunction(GameScalar, "owner", A3TwoUnary, GameObject | GameGroup),
    GameFunction(GameString, "markerShape", A3MarkerShape, GameString),
    GameFunction(GameScalar, "addMissionEventHandler", A3AddMissionEventHandler, GameArray),
    GameFunction(GameNothing, "removeMissionEventHandler", A3RemoveMissionEventHandler, GameArray),
    GameFunction(GameNothing, "removeAllMissionEventHandlers", A3RemoveAllMissionEventHandlers, GameString),
    GameFunction(GameScalar, "addMusicEventHandler", A3AddMusicEventHandler, GameArray),
    GameFunction(GameNothing, "removeMusicEventHandler", A3RemoveMusicEventHandler, GameArray),
    GameFunction(GameNothing, "removeAllMusicEventHandlers", A3RemoveAllMusicEventHandlers, GameString),
    GameFunction(GameString, "markerText", A3MarkerText, GameString),
    GameFunction(GameString, "markerBrush", A3MarkerBrush, GameString),
};

// array # index: select with the highest precedence (Arma 3 2.x); a string gives its
// character; out of range gives nil
GameValue A3HashIndex(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const int i = toIntFloor((float)oper2 + 0.5f);
    if (oper1.GetType() == GameString)
    {
        const RString s = oper1;
        if (i < 0 || i >= s.GetLength())
            return GameValue(RString());
        return GameValue(RString(s.Data() + i, 1));
    }
    const GameArrayType& a = oper1;
    if (i < 0 || i >= a.Size())
        return GameValue();
    return a[i];
}

const GameOperator A3Binary[] = {
    GameOperator(GameNothing, "opShotKeepAlive", function, A3OpShotKeepAlive, GameObject, GameScalar),
    GameOperator(GameNothing, "setSimpleTaskType", function, Arma3SetSimpleTaskType, GameString, GameString),
    GameOperator(GameNothing, "setDiaryRecordText", function, Arma3SetDiaryRecordText, GameObject, GameArray),
    GameOperator(GameNothing, "setWindDir", function, A3SetWindDir, GameScalar, GameScalar),
    GameOperator(GameBool, "diarySubjectExists", function, Arma3DiarySubjectExists, GameObject, GameString),
    GameOperator(GameNothing, "setWindStr", function, A3SetWindStrength, GameScalar, GameScalar),
    GameOperator(GameNothing, "setWindForce", function, A3SetWindStrength, GameScalar, GameScalar),
    GameOperator(GameNothing, "removeDiaryRecord", function, Arma3RemoveDiaryRecord, GameObject, GameArray),
    GameOperator(GameScalar, "createDisplay", function, A3CreateDisplay, GameAny, GameString),
    GameOperator(GameString, "getSlotItemName", function, A3GetSlotItemName, GameObject, GameScalar),
    GameOperator(GameNothing, "lock", function, A3LockNumber, GameObject, GameScalar),
    GameOperator(GameNothing, "addGoggles", function, A3AddGear<ManType::A3GearGoggles>, GameObject, GameString),
    GameOperator(GameNothing, "linkItem", function, A3LinkItem, GameObject, GameString),
    GameOperator(GameNothing, "assignItem", function, A3AssignItem, GameObject, GameString),
    GameOperator(GameNothing, "unlinkItem", function, A3UnlinkItem, GameObject, GameString),
    GameOperator(GameNothing, "unassignItem", function, A3UnassignItem, GameObject, GameString),
    GameOperator(GameNothing, "forceAddUniform", function, A3AddUniform, GameObject, GameString),
    GameOperator(GameNothing, "addUniform", function, A3AddUniform, GameObject, GameString),
    GameOperator(GameNothing, "addHeadgear", function, A3AddGear<ManType::A3GearHeadgear>, GameObject, GameString),
    GameOperator(GameNothing, "addVest", function, A3AddGear<ManType::A3GearVest>, GameObject, GameString),
    GameOperator(GameScalar, "ctrlCreate", function, A3CtrlCreate, GameScalar, GameArray),
    GameOperator(GameScalar, "controlsGroupCtrl", function, A3ControlsGroupCtrl, GameScalar, GameScalar),
    GameOperator(GameNothing, "ctrlSetAngle", function, A3CtrlSetAngle, GameScalar, GameArray),
    GameOperator(GameNothing, "ctrlSetPositionX", function, A3CtrlSetPositionPart<0>, GameScalar, GameScalar),
    GameOperator(GameNothing, "ctrlSetPositionY", function, A3CtrlSetPositionPart<1>, GameScalar, GameScalar),
    GameOperator(GameNothing, "ctrlSetPositionW", function, A3CtrlSetPositionPart<2>, GameScalar, GameScalar),
    GameOperator(GameNothing, "ctrlSetPositionH", function, A3CtrlSetPositionPart<3>, GameScalar, GameScalar),
    GameOperator(GameNothing, "ctrlSetFont", function, A3CtrlIgnoredBinary, GameScalar, GameAny),
    GameOperator(GameNothing, "ctrlSetFontHeight", function, A3CtrlIgnoredBinary, GameScalar, GameAny),
    // below a unary command, as in Arma 3: `ctrlPosition _ctrl # 2` is (ctrlPosition _ctrl) # 2
    GameOperator(GameAny, "#", unar, A3HashIndex, GameArray | GameString, GameScalar),
    GameOperator(GameBool, "params", function, A3ParamsBinary, GameVoid, GameArray),
    GameOperator(GameAny, "catch", function, A3Catch, GameAny, GameString),
    GameOperator(GameNothing, "throw", function, A3IfThrow, GameIf, GameVoid),
    GameOperator(GameBool, "&&", logicAnd, A3LazyAnd, GameBool, GameString),
    GameOperator(GameBool, "and", logicAnd, A3LazyAnd, GameBool, GameString),
    GameOperator(GameBool, "||", logicOr, A3LazyOr, GameBool, GameString),
    GameOperator(GameBool, "or", logicOr, A3LazyOr, GameBool, GameString),
    GameOperator(GameAny, "param", function, A3ParamBinary, GameVoid, GameArray | GameScalar),
    GameOperator(GameScalar, "pushBack", function, A3PushBack, GameArray, GameVoid),
    GameOperator(GameScalar, "pushBackUnique", function, A3PushBackUnique, GameArray, GameVoid),
    GameOperator(GameNothing, "append", function, A3Append, GameArray, GameArray),
    GameOperator(GameArray, "apply", function, A3Apply, GameArray, GameString),
    GameOperator(GameArray, "apply", function, A3HashApply, GameHashMap, GameString),
    GameOperator(GameScalar, "findIf", function, A3FindIf, GameArray, GameString),
    GameOperator(GameAny, "findIf", function, A3HashFindIf, GameHashMap, GameString),
    GameOperator(GameArray, "select", function, A3SelectRange, GameArray, GameArray),
    GameOperator(GameArray, "select", function, A3SelectFilter, GameArray, GameString),
    GameOperator(GameHashMap, "select", function, A3HashSelectFilter, GameHashMap, GameString),
    GameOperator(GameString, "select", function, A3StringSelectRange, GameString, GameArray),
    GameOperator(GameAny, "deleteAt", function, A3DeleteAtImpl, GameArray, GameScalar),
    GameOperator(GameAny, "deleteAt", function, A3DeleteAtImpl, GameHashMap, GameVoid),
    GameOperator(GameNothing, "deleteRange", function, A3DeleteRange, GameArray, GameArray),
    GameOperator(GameNothing, "insert", function, A3Insert, GameArray, GameArray),
    GameOperator(GameNothing, "sort", function, A3Sort, GameArray, GameBool),
    GameOperator(GameArray, "arrayIntersect", function, A3ArrayIntersect, GameArray, GameArray),
    GameOperator(GameAny, "selectRandomWeighted", function, A3SelectRandomWeightedBinary, GameArray, GameArray),
    GameOperator(GameBool, "isEqualTo", function, A3IsEqualTo, GameVoid, GameVoid),
    GameOperator(GameBool, "isNotEqualTo", function, A3IsNotEqualTo, GameVoid, GameVoid),
    GameOperator(GameBool, "isEqualType", function, A3IsEqualType, GameVoid, GameVoid),
    GameOperator(GameBool, "isEqualTypeAll", function, A3IsEqualTypeAll, GameArray, GameVoid),
    GameOperator(GameBool, "isEqualTypeAny", function, A3IsEqualTypeAny, GameVoid, GameArray),
    GameOperator(GameBool, "isEqualTypeArray", function, A3IsEqualTypeArray, GameVoid, GameArray),
    GameOperator(GameBool, "isEqualTypeParams", function, A3IsEqualTypeParams, GameVoid, GameArray),
    GameOperator(GameString, "joinString", function, A3JoinString, GameArray, GameString),
    GameOperator(GameArray, "splitString", function, A3SplitString, GameString, GameString),
    GameOperator(GameScalar, "find", function, A3StringFind, GameString, GameString),
    GameOperator(GameScalar, "find", function, A3StringFindFrom, GameString, GameArray),
    GameOperator(GameBool, "in", function, A3StringIn, GameString, GameString),
    GameOperator(GameBool, "in", function, A3HashIn, GameVoid, GameHashMap),
    GameOperator(GameString, "toFixed", function, A3ToFixed, GameScalar, GameScalar),
    GameOperator(GameArray, "vectorAdd", function, A3VectorAdd, GameArray, GameArray),
    GameOperator(GameArray, "vectorDiff", function, A3VectorDiff, GameArray, GameArray),
    GameOperator(GameArray, "vectorCrossProduct", function, A3VectorCross, GameArray, GameArray),
    GameOperator(GameScalar, "vectorDotProduct", function, A3VectorDot, GameArray, GameArray),
    GameOperator(GameArray, "vectorMultiply", function, A3VectorMultiply, GameArray, GameScalar),
    GameOperator(GameScalar, "vectorDistance", function, A3VectorDistance, GameArray, GameArray),
    GameOperator(GameScalar, "vectorDistanceSqr", function, A3VectorDistanceSqr, GameArray, GameArray),
    GameOperator(GameArray, "vectorFromTo", function, A3VectorFromTo, GameArray, GameArray),
    GameOperator(GameScalar, "vectorCos", function, A3VectorCos, GameArray, GameArray),
    GameOperator(GameScalar, "distance2D", function, A3Distance2D, GameObject | GameArray, GameObject | GameArray),
    GameOperator(GameScalar, "distanceSqr", function, A3DistanceSqr, GameObject | GameArray, GameObject | GameArray),
    GameOperator(GameScalar, "getRelDir", function, A3GetRelDir, GameObject, GameObject | GameArray),
    GameOperator(GameScalar, "getDir", function, A3GetDirTo, GameObject | GameArray, GameObject | GameArray),
    GameOperator(GameArray, "getPos", function, A3GetPosRel, GameObject | GameArray, GameArray),
    GameOperator(GameArray, "getRelPos", function, A3GetRelPos, GameObject, GameArray),
    GameOperator(GameArray, "worldToModel", function, A3WorldToModel, GameObject, GameArray),
    GameOperator(GameArray, "vectorModelToWorld", function, A3VectorModelToWorld, GameObject, GameArray),
    GameOperator(GameArray, "vectorWorldToModel", function, A3VectorWorldToModel, GameObject, GameArray),
    GameOperator(GameArray, "vectorModelToWorldVisual", function, A3VectorModelToWorld, GameObject, GameArray),
    GameOperator(GameArray, "vectorWorldToModelVisual", function, A3VectorWorldToModel, GameObject, GameArray),
    GameOperator(GameNothing, "enableSimulation", function, A3EnableSimulation, GameObject | GameGroup, GameBool),
    GameOperator(GameNothing, "enableDynamicSimulation", function, A3EnableDynSim, GameObject | GameGroup, GameBool),
    GameOperator(GameNothing, "setDynamicSimulationDistance", function, A3SetDynSimDistance, GameString, GameScalar),
    GameOperator(GameNothing, "setDynamicSimulationDistanceCoef", function, A3SetDynSimCoef, GameString, GameScalar),
    GameOperator(GameBool, "inArea", function, A3InArea, GameObject | GameArray, GameArray | GameString | GameObject),
    GameOperator(GameArray, "inAreaArray", function, A3InAreaArray, GameArray, GameArray | GameString | GameObject),
    GameOperator(GameBool, "inPolygon", function, A3InPolygon, GameObject | GameArray, GameArray),
    GameOperator(GameHashMap, "createHashMapFromArray", function, A3CreateHashMapFromKeys, GameArray, GameArray),
    GameOperator(GameAny, "get", function, A3HashGet, GameHashMap, GameVoid),
    GameOperator(GameAny, "getOrDefault", function, A3HashGetOrDefault, GameHashMap, GameArray),
    GameOperator(GameBool, "set", function, A3HashSet, GameHashMap, GameArray),
    GameOperator(GameNothing, "merge", function, A3HashMerge, GameHashMap, GameHashMap | GameArray),
    GameOperator(GameNothing, "forEach", function, A3HashForEach, GameString, GameHashMap),
};
} // namespace

// (outside the file's anonymous namespace, which ends here) Arma 2 has enableSimulation and simulationEnabled too (ea7b50aa moved them here from
// GameStateExtA2's no-op entries, which left Arma 2's own missions without them: run 46,
// 33 missions with "Unbekannter Operator enableSimulation"). GameStateExtA2 registers these.
GameValue ArmaEnableSimulation(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    // Arma 2: a vehicle switched off holds its crew with it. CE2_Pathfinder parks its C-130s
    // and Chinook in the air for later scenes ("this enableSimulation false" in the mission);
    // with only the airframe frozen, the crew's group went on thinking and the co-pilot got out
    // at 50-145 m and fell (four dead within six seconds of the start).
    if (ScriptDialectGame() == 2 && oper1.GetType() == GameObject)
        if (Transport* veh = dyn_cast<Transport>(GetObject(oper1)))
        {
            const bool on = oper2;
            for (Person* man : {veh->Driver(), veh->Gunner(), veh->Commander()})
                if (man)
                    man->SetScriptSimulationDisabled(!on);
            const ManCargo& cargo = veh->GetManCargo();
            for (int i = 0; i < cargo.Size(); i++)
                if (Person* man = cargo[i])
                    man->SetScriptSimulationDisabled(!on);
        }
    return A3EnableSimulation(state, oper1, oper2);
}

GameValue ArmaSimulationEnabled(const GameState* state, GameValuePar oper1)
{
    return A3SimulationEnabled(state, oper1);
}


// Arma 3's ten-slot loadout, for the native setUnitLoadout (which takes this engine's own
// [weapons, magazines, selected] form)
GameValue A3SetUnitLoadout(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return Macro2Binary<0>(state, oper1, oper2);
}

// getUnitLoadout in Arma 3's ten slots: [primary, secondary, handgun, uniform, vest, backpack, headgear, goggles,
// binocular, linked items], each weapon [class, muzzle, pointer, optic, magazine, magazine, bipod] with the magazine
// it holds as [class, ammo]. The containers' contents come from the per-container lists (OP_INV_SYNC): magazines as
// [class, 1, rounds], items as [class, count], which setUnitLoadout reads back. Old Man's MineDispenser edits the primary's magazine ("select 0 select 4 set [1, 17]"),
// which failed against the old [weapons, magazines, selected] form.
const char* const kGetUnitLoadout =
    "private _u = _this select 0; private _mags = +(_this select 1); "
    "private _fit = { private _w = _this; private _ok = (getArray (configFile >> 'CfgWeapons' >> _w >> 'magazines')) apply {toLower _x}; "
    "  private _i = _mags findIf {(toLower (_x select 0)) in _ok}; "
    "  if (_i < 0) then {[]} else { private _m = _mags select _i; _mags deleteAt _i; [_m select 0, _m select 1] } }; "
    "private _wpn = { if (_this == '') then {[]} else {[_this, '', '', '', _this call _fit, [], '']} }; "
    "private _p = (primaryWeapon _u) call _wpn; private _s = (secondaryWeapon _u) call _wpn; private _h = (handgunWeapon _u) call _wpn; "
    "private _un = uniform _u; private _ve = vest _u; private _bp = backpack _u; " OP_INV_SYNC
    // each container's list as loadout entries: a magazine [class, 1, rounds], an item [class, count]
    "private _cont = { private _out = []; { private _e = _x; if (_e call _opIsMag) then { "
    "  private _i = _mags findIf {(_x select 0) == _e}; "
    "  private _a = if (_i >= 0) then { private _m = _mags select _i; _mags deleteAt _i; _m select 1 } else {getNumber (configFile >> 'CfgMagazines' >> _e >> 'count')}; "
    "  _out pushBack [_e, 1, _a] } else { private _j = _out findIf {(count _x == 2) && {(_x select 0) == _e}}; "
    "  if (_j >= 0) then { private _it = _out select _j; _it set [1, (_it select 1) + 1]; _out set [_j, _it] } else {_out pushBack [_e, 1]} } } forEach _this; _out }; "
    "private _c = [(_opInv select 0) call _cont, (_opInv select 1) call _cont, (_opInv select 2) call _cont]; "
    "private _items = assignedItems _u; "
    "private _link = { private _k = _this; private _i = _items findIf {((toLower _x) find _k) >= 0}; if (_i < 0) then {''} else {_items select _i} }; "
    "[_p, _s, _h, "
    " if (_un == '') then {[]} else {[_un, _c select 0]}, "
    " if (_ve == '') then {[]} else {[_ve, _c select 1]}, "
    " if (_bp == '') then {[]} else {[_bp, _c select 2]}, "
    " headgear _u, goggles _u, "
    " if (binocular _u == '') then {[]} else {[binocular _u, '', '', '', [], [], '']}, "
    " ['itemmap' call _link, 'itemgps' call _link, 'itemradio' call _link, 'itemcompass' call _link, 'itemwatch' call _link, hmd _u]]";

// items unit (Arma 3): the items in its containers, magazines left out (registered in the Arma 2 table, which
// answers [] for Arma 2)
GameValue A3Items(const GameState* state, GameValuePar unit)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_this", unit, false, true);
    const GameValue r = state->EvaluateMultiple(
        "(itemsWithMagazines _this) select {!isClass (configFile >> 'CfgMagazines' >> _x)}");
    state->EndContext();
    return r;
}

GameValue A3GetUnitLoadout(const GameState* state, GameValuePar unit, GameValuePar magazines)
{
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    GameArrayType args;
    args.Add(unit);
    args.Add(magazines);
    state->VarSetLocal("_this", GameValue(args), false, true);
    const RecordedDialectScope a3Body(ScriptDialect::Arma3); // the body is Arma 3 code (OP_SCRIPT_DIALECT)
    const GameValue r = state->EvaluateMultiple(kGetUnitLoadout);
    state->EndContext();
    return r;
}

GameValue A3DeleteAt(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return A3DeleteAtImpl(state, oper1, oper2);
}

namespace Poseidon
{
RString GetMissionDirectory();
extern RString GLastMusicClass; // GameStateExtUi.cpp, set by playMusic
}

// Called once a simulation step (from Arma2RuntimeSimulate): EachFrame mission event
// handlers. A handler that keeps failing is dropped after a few errors (logged).
void Arma3RuntimeSimulate()
{
    if (ScriptDialectGame() != 3 || !GWorld || !GWorld->GetGameState())
        return;
    MissionHandlers& h = Handlers();
    const std::string mission = (const char*)GetMissionDirectory();
    const bool newMission = mission != h.mission;
    if (newMission)
    {
        h.mission = mission;
        h.list.clear();
        h.next = 0;
    }
    GameState* gs = GWorld->GetGameState();
    MusicHandlers& music = MusicEvents();
    if (newMission)
        music = MusicHandlers();
    else if (GSoundScene)
    {
        // the music track started or ended since the last step
        const bool playing = GSoundScene->MusicPlaying();
        const RString track = playing ? GLastMusicClass : music.track;
        if (playing != music.playing || (playing && track != music.track))
        {
            // MusicStop is for a track that played to its end (the wiki's wording: "finished playing"); a track the
            // script stopped (playMusic "") or replaced by another one does not report it here (inferred) -- a
            // handler that restarts its track on MusicStop would otherwise take the music back from the next track.
            const bool finished = !playing && GLastMusicClass.GetLength() > 0;
            const RString ended = music.track;
            music.playing = playing;
            music.track = track;
            const auto fire = [&](const char* type, const RString& cls)
            {
                const std::vector<MissionHandler> handlers = music.list; // a handler may add or remove handlers
                for (const MissionHandler& m : handlers)
                {
                    if (m.type != type)
                        continue;
                    GameArrayType args;
                    args.Add(GameValue(cls));
                    args.Add(GameValue(static_cast<float>(m.id)));
                    GameVarSpace local(gs->GetContext());
                    gs->BeginContext(&local);
                    gs->VarSetLocal("_this", GameValue(args), false, true);
                    gs->VarSetLocal("_thisEventHandler", GameValue(static_cast<float>(m.id)), false, true);
                    gs->EvaluateMultiple(m.code);
                    gs->EndContext();
                }
            };
            if (finished)
                fire("musicstop", ended);
            if (playing)
                fire("musicstart", track);
        }
    }
    const std::vector<MissionHandler> current = h.list;
    for (const MissionHandler& m : current)
    {
        if (m.type != "eachframe")
            continue;
        GameVarSpace local(gs->GetContext());
        gs->BeginContext(&local);
        gs->VarSetLocal("_thisEventHandler", GameValue(static_cast<float>(m.id)), false, true);
        gs->VarSetLocal("_thisEvent", GameValue(RString("EachFrame")), false, true);
        gs->EvaluateMultiple(m.code);
        const bool failed = gs->GetLastError() != EvalOK;
        gs->EndContext();
        if (!failed)
            continue;
        for (MissionHandler& live : h.list)
            if (live.id == m.id && ++live.errors >= 3)
            {
                LOG_WARN(Script, "Arma 3: EachFrame handler {} dropped after repeated script errors", m.id);
                live.type = "dropped";
            }
    }
}

void RegisterArma3ConfigCommands(); // GameStateExtA1Config.cpp
void RegisterArma3Stubs();          // GameStateExtA3Stubs.cpp
void RegisterArma3WorldCommands();  // GameStateExtA3World.cpp

namespace
{
bool InArma2FromArma3(const char* name); // below
// Menu switch P1-3: an Arma 3 table entry is for Arma 3 scripts; the names Arma 2 takes from the
// Arma 3 tables (InArma2FromArma3) for Arma 2 and Arma 3. Only OP_SCRIPT_DIALECT=1 hides them
// from other games' scripts.
uint8_t Arma3TableGames(const char* name)
{
    return InArma2FromArma3(name) ? uint8_t((1u << 2) | (1u << 3)) : uint8_t(1u << 3);
}
// Tags every command registered while it lives, and takes the tag off again.
struct Arma3TableTag
{
    Arma3TableTag() { GameState::s_registrationGamesFor = &Arma3TableGames; }
    ~Arma3TableTag() { GameState::s_registrationGamesFor = nullptr; }
};
} // namespace

// Registered only when --arma3 mounts its archives (Arma1Compat::MountArchives): Arma 3
// names commands with words older missions use as variables ("get", "keys", "load").
void Arma3RegisterScriptCommands()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    const Arma3TableTag tag;
    GGameState.NewType("HASHMAP", GameHashMap, CreateGameDataHashMap, "HashMap");
    for (const GameNular& n : A3Nular)
        GGameState.NewNularOp(n);
    for (const GameFunction& f : A3Unary)
        GGameState.NewFunction(f);
    for (const GameOperator& o : A3Binary)
        GGameState.NewOperator(o);
    RegisterArma3WorldCommands();
    Poseidon::Arma3Rsc::Register();
    RegisterMacros(std::make_index_sequence<kMacroCount>{});
    RegisterMacros2(std::make_index_sequence<sizeof(kMacros2) / sizeof(kMacros2[0])>{});
    RegisterArma3ConfigCommands();
    RegisterArma3Stubs();
    LOG_INFO(Script, "Arma 3: script commands registered");
}

// Arma 2 / Operation Arrowhead commands whose implementation lives with Arma 3's: every name
// here is in Arma 2 OA's own command help (the descriptions ArmA2OA.exe carries for its
// editor), used by Arma 2's scripts, and missing from the Arma 2 table -- try/catch/throw in
// the function library, vehicles, entities, say3D, markerText, the turret seat getters, the
// *CargoGlobal and MP event handler commands, ... Only these are taken; the Arma 3 stubs
// (fixed answers) are not. A few are approximations in the Arma 3 table too (screenToWorld,
// worldToScreen, surfaceNormal, visiblePosition = getPos). Not taken: the Arma 3 macros written
// in Arma 3 syntax (pushBackUnique, param, select [n], a && {b}) -- vehicles and the MP event
// handlers are Arma 2's own (GameStateExtA2.cpp), setDestination, fireAtTarget and aimedAtTarget
// stay missing.
namespace
{
bool InArma2FromArma3(const char* name)
{
    static const std::set<std::string> names = {
        "try", "catch", "throw", "addmagazinecargoglobal", "addweaponcargoglobal",
        "aimpos", "allmissionobjects", "asltoatl", "assignedcommander", "assigneddriver",
        "assignedgunner", "assignedvehicle", "assignedvehiclerole", "atltoasl", "cameraview", "clearmagazinecargoglobal",
        "clearweaponcargoglobal", "createdisplay", "createmine", "ctrlscale", "ctrlsetfont", "ctrlsetfontheight",
        "ctrltype", "currentmagazine", "datetonumber", "diag_log", "entities", "eyepos", "findemptyposition",
        "finite", "getterrainheightasl", "hasinterface", "intersect", "joinassilent",
        "lineintersects", "lineintersectswith", "markerbrush", "markershape", "markertext", "numbertodate",
        "positioncameratoworld", "rankid", "say3d",
        "screentoworld", "setunitposweak", "setvehicleposition", "surfacenormal", "systemchat",
        "targetsquery", "terrainintersect", "triggertype", "visibleposition", "visiblepositionasl",
        "worldtoscreen"};
    std::string lower(name ? name : "");
    for (char& c : lower)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return names.count(lower) > 0;
}
} // namespace

void Arma3RegisterForArma2()
{
    static bool done = false;
    if (done)
        return;
    done = true;
    GameState::s_registrationFilter = &InArma2FromArma3;
    {
        const Arma3TableTag tag; // ends before opA3RscClose below, which is for every game
        for (const GameNular& n : A3Nular)
            GGameState.NewNularOp(n);
        for (const GameFunction& f : A3Unary)
            GGameState.NewFunction(f);
        for (const GameOperator& o : A3Binary)
            GGameState.NewOperator(o);
        RegisterArma3WorldCommands();
        Poseidon::Arma3Rsc::Register();
        RegisterMacros(std::make_index_sequence<kMacroCount>{});
        RegisterMacros2(std::make_index_sequence<sizeof(kMacros2) / sizeof(kMacros2[0])>{});
        RegisterArma3ConfigCommands();
    }
    GameState::s_registrationFilter = nullptr;
    // the stand-in title displays (GameStateExtA3Rsc.cpp) close themselves with it
    GGameState.NewFunction(GameFunction(GameNothing, "opA3RscClose", Poseidon::Arma3Rsc::RscClose, GameScalar));
    LOG_INFO(Script, "Arma 2: its commands kept with Arma 3's registered (try/catch, vehicles, entities, say3D, ...)");
}

// for the Arma 2 table, which registers assignedItems (GameStateExtA2.cpp)
GameValue A3AssignedItems(const GameState* state, GameValuePar oper1)
{
    return A3AssignedItemsOf(state, oper1);
}
