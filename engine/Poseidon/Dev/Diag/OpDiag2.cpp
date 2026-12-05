// OpDiag round 2 (OpDiag2.patch): hooks and pollers added for the Cry of Fear port and AI/perf testing.
// Compiled only with POSEIDON_DIAG=1 (see OpDiag.hpp).
//
// Events (events.jsonl, same line format as OpDiag.cpp):
//   sound_play   file, is3D, ok, n        a wave was opened (first time, then at most every 2 s per file; n = opens)
//   anim_load    file, phases, bones, step[]   an RTM was read
//   anim_missing file                       the RTM does not exist: the engine plays an identity pose (frozen man)
//   skeleton     skeleton, shape, bones, missing[]   a motion type bound to a model; missing = bones with no
//                                           named selection in LOD 0 (those parts never move)
//   ai           unit, fields that changed  watched units: target, assigned, state, combat, semaphore,
//                                           planning, mode, path, wantDist (polled 4x per second)
//   stuck        unit, pos, wantDist, path, sec   has somewhere to go but has not moved 0.3 m for --diag-stuck-sec
//   spin         unit, pos, turned, sec     turned more than 540 deg while moving less than 1 m
//   corpse       unit, move, pos, ground, above, speed, sec   6 s after a death: final pose and where it lies
//   group_slow   group, side, ms           one group's AI think took more than 4 ms
//   vdsweep      vd, fps, avg, p95, max, draws, landDraws   one step of diag_vdsweep; vdsweep_done when finished
//   crash        code, addr, dump, stack    unhandled exception (summary.json is written too)

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>

#if POSEIDON_DIAG

#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Foundation/Platform/CrashHandler.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Core/Game/GameLoop.hpp> // LockstepPacingActive (--diag-fixed-dt)
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Simulation/Animation/RtAnimation.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Evaluator/express.hpp>
#include <Random/randomGen.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Poseidon/World/Scene/Camera/Camera.hpp>

namespace Poseidon::Dev::OpDiag
{
using Poseidon::Foundation::AppConfig;
using namespace Internal;

namespace
{
struct LoadItem
{
    std::string kind, name;
    double ms;
};

struct UnitTrack
{
    OLink<Object> obj;
    Vector3 anchor = VZero;  // position when the current "not moving" stretch began
    double anchorT = 0;      // real time of the anchor
    float turned = 0;        // heading change accumulated since the anchor (rad)
    Vector3 lastDir = VForward;
    bool reportedStuck = false;
    bool reportedSpin = false;
    double seenT = 0;
    // (diag_pathstats, 19 Nov 2026) how he gets on over the whole run: how far he had to go when first seen, how far
    // now, seconds he spent stuck in all, spins, whether he wants to move now and how long he has stood still
    double firstT = 0;
    float firstWant = -1, lastWant = -1;
    double stuckTotal = 0;
    int spins = 0;
    bool wantsNow = false;
    float stillSec = 0;
};

struct CorpseTrack
{
    OLink<Object> obj;
    double deathT = 0;
    std::string name;
};

struct GroupStat
{
    double lastT = -1;
    double sumMs = 0;
    double maxMs = 0;
    int n = 0;
};

struct VdStep
{
    float vd;
    double fps, avg, p95, max, draws, landDraws;
};

struct State2
{
    // sounds
    std::map<std::string, std::pair<double, int>> sounds; // file -> (last logged real time, opens)
    // loads this frame
    std::mutex loadMutex;
    std::vector<LoadItem> loads;
    // drawn watched objects
    std::map<const Object*, std::pair<long long, int>> drawn;
    // group AI cost
    std::map<const AIGroup*, GroupStat> groups;
    // watched units' AI state (last JSON of the polled fields)
    std::map<const Object*, std::string> aiLast;
    double aiNext = 0;
    // stuck / spin
    std::vector<UnitTrack> units;
    double unitsNext = 0;
    float stuckSec = 5;
    bool pathStats = false; // (diag_pathstats asked: track every unit whether "stuck" events are on or not)
    double lastPoll = 0;
    // corpses
    std::vector<CorpseTrack> corpses;
    // skeleton/shape pairs already reported
    std::set<std::pair<const void*, const void*>> skeletons;
    // settings
    float fixedDt = 0;
    int seed = -1;
    bool seeded = false;
    // view distance sweep
    bool vdOn = false;
    std::vector<float> vdList;
    size_t vdIndex = 0;
    float vdHold = 3;
    double vdStepStart = 0;
    float vdOrig = 0;
    std::vector<float> vdMs;
    long long vdDraws = 0, vdLandDraws = 0;
    std::vector<VdStep> vdResults;
};

State2& S2()
{
    static State2 s;
    return s;
}

const char* kStateNames[] = {"wait", "init", "busy", "completed", "delay", "inCargo", "stopping", "replan", "stopped",
                             "sending"};
const char* kCombatNames[] = {"unchanged", "careless", "safe", "aware", "combat", "stealth"};
const char* kSemNames[] = {"blue", "green", "white", "yellow", "red"};
const char* kPlanNames[] = {"doNotPlan", "leaderPlanned", "leaderDirect", "formationPlanned", "vehiclePlanned"};
const char* kModeNames[] = {"directNormal", "directExact", "normal", "exact"};

template <size_t N>
const char* EnumName(const char* (&names)[N], int v)
{
    return v >= 0 && v < (int)N ? names[v] : "?";
}

std::string JStr(const char* s)
{
    std::string out;
    AppendJsonString(out, s ? s : "");
    return out;
}

// every AI unit's vehicle (soldiers, vehicles with a crew)
template <typename Fn>
void ForEachUnit(Fn fn)
{
    if (!GWorld)
        return;
    AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(), GWorld->GetGuerrilaCenter(),
                           GWorld->GetCivilianCenter()};
    for (AICenter* c : centers)
    {
        if (!c)
            continue;
        for (int g = 0; g < c->NGroups(); g++)
        {
            AIGroup* grp = c->GetGroup(g);
            if (!grp)
                continue;
            for (int i = 0; i < MAX_UNITS_PER_GROUP; i++)
            {
                AIUnit* u = grp->UnitWithID(i + 1);
                if (u)
                    fn(u);
            }
        }
    }
}

float GroundY(Vector3Par p)
{
    return GLandscape ? GLandscape->SurfaceY(p.X(), p.Z()) : p.Y();
}

// the polled AI fields of one unit as a flat JSON object body (no braces), for change detection
std::string AiFields(EntityAI* ai)
{
    std::string f;
    Target* tgt = ai->GetFireTarget();
    f += "\"target\":" + (tgt && tgt->idExact ? JStr(ObjName(tgt->idExact).c_str()) : std::string("null"));
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
        return f;
    Target* as = unit->GetTargetAssigned();
    f += ",\"assigned\":" + (as && as->idExact ? JStr(ObjName(as->idExact).c_str()) : std::string("null"));
    f += ",\"state\":" + JStr(EnumName(kStateNames, (int)unit->GetState()));
    f += ",\"combat\":" + JStr(EnumName(kCombatNames, (int)unit->GetCombatMode()));
    f += ",\"semaphore\":" + JStr(EnumName(kSemNames, (int)unit->GetSemaphore()));
    f += ",\"planning\":" + JStr(EnumName(kPlanNames, (int)unit->GetPlanningMode()));
    f += ",\"mode\":" + JStr(EnumName(kModeNames, (int)unit->GetMode()));
    f += ",\"path\":" + std::to_string(unit->GetPath().Size());
    f += ",\"disabled\":" + std::to_string(unit->GetAIDisabled());
    return f;
}

void PollAi()
{
    State2& s = S2();
    for (Object* o : Watched())
    {
        EntityAI* ai = dyn_cast<EntityAI>(o);
        if (!ai || ai->IsDammageDestroyed())
            continue;
        std::string f = AiFields(ai);
        std::string& last = s.aiLast[o];
        if (f == last)
            continue;
        last = f;
        if (!On("ai"))
            continue;
        Ev e("ai");
        e.Obj("unit", o);
        e.Buffer() += ',';
        e.Buffer() += f;
        if (AIUnit* unit = ai->CommanderUnit())
        {
            // no wanted position is stored as a far-off sentinel: report it as null
            float wd = unit->GetWantedPosition().Distance(o->Position());
            if (wd < 1e6f)
                e.Num("wantDist", wd);
            else
                e.Raw("wantDist", "null");
            if (unit->GetPath().Size() > 0)
                e.Vec("pathEnd", unit->GetPath().End());
            // (24 Nov 2026) the points themselves, [x, z, 1 = a house's path point] (up to 12): a Grunt dithered on
            // Dum07's step on a path no event showed
            const Path& path = unit->GetPath();
            std::string pts = "[";
            for (int i = 0; i < path.Size() && i < 12; i++)
            {
                char b[64];
                snprintf(b, sizeof(b), "%s[%.2f,%.2f,%d]", i ? "," : "", path[i]._pos.X(), path[i]._pos.Z(),
                         path[i]._house ? 1 : 0);
                pts += b;
            }
            pts += "]";
            e.Raw("pathPts", pts.c_str());
        }
    }
}

void PollUnits(double now)
{
    State2& s = S2();
    // refresh the tracked list: every AI unit that is alive, not the player and on foot or driving
    ForEachUnit(
        [&](AIUnit* u)
        {
            EntityAI* v = u->GetVehicle();
            if (!v || v->IsDammageDestroyed() || u->IsPlayer())
                return;
            for (UnitTrack& t : s.units)
                if (t.obj.GetLink() == v)
                {
                    t.seenT = now;
                    return;
                }
            UnitTrack t;
            t.obj = OLink<Object>(v);
            t.anchor = v->Position();
            t.anchorT = now;
            t.lastDir = v->Direction();
            t.seenT = now;
            t.firstT = now;
            s.units.push_back(t);
        });
    s.units.erase(std::remove_if(s.units.begin(), s.units.end(),
                                 [now](const UnitTrack& t) { return !t.obj.GetLink() || t.seenT < now - 0.5; }),
                  s.units.end());

    for (UnitTrack& t : s.units)
    {
        Object* o = t.obj.GetLink();
        EntityAI* ai = dyn_cast<EntityAI>(o);
        AIUnit* unit = ai ? ai->CommanderUnit() : nullptr;
        if (!unit)
            continue;
        Vector3 pos = o->Position();
        Vector3 dir = o->Direction();
        // heading change since the last sample (flat)
        float a0 = atan2(t.lastDir.X(), t.lastDir.Z()), a1 = atan2(dir.X(), dir.Z());
        float da = a1 - a0;
        while (da > 3.14159265f)
            da -= 6.2831853f;
        while (da < -3.14159265f)
            da += 6.2831853f;
        t.turned += fabs(da);
        t.lastDir = dir;

        float moved = pos.Distance(t.anchor);
        // a unit "wants to move" only with a real destination (no wanted position is a far-off
        // sentinel) and either a path or a planning state; a unit waiting at a waypoint is not stuck
        float wantDist = unit->GetWantedPosition().Distance(pos);
        bool realWant = unit->GetWantedPosition().SquareSize() > 1.0f && wantDist > 3.0f && wantDist < 1e6f;
        const char* stName = EnumName(kStateNames, (int)unit->GetState());
        bool planning = stName && (stricmp(stName, "busy") == 0 || stricmp(stName, "init") == 0 ||
                                   stricmp(stName, "replan") == 0);
        bool wantsToMove = (unit->GetAIDisabled() & AIUnit::DAMove) == 0 && realWant &&
                           (unit->GetPath().Size() > 0 || planning);
        // (diag_pathstats) the run's tally
        const double step = s.lastPoll > 0 ? std::min(now - s.lastPoll, 5.0) : 0.0;
        if (realWant)
        {
            if (t.firstWant < 0)
                t.firstWant = wantDist;
            t.lastWant = wantDist;
        }
        t.wantsNow = wantsToMove;
        t.stillSec = static_cast<float>(now - t.anchorT);
        if (wantsToMove && moved < 0.3f && now - t.anchorT >= s.stuckSec)
            t.stuckTotal += step;
        if (moved > 1.0f)
        {
            // moving: start a new stretch
            t.anchor = pos;
            t.anchorT = now;
            t.turned = 0;
            t.reportedStuck = t.reportedSpin = false;
            continue;
        }
        double sec = now - t.anchorT;
        if (!t.reportedSpin && t.turned > 3 * 3.14159265f && sec < 10)
        {
            t.reportedSpin = true;
            t.spins++;
            if (On("stuck"))
            {
                Ev e("spin");
                e.Obj("unit", o).Vec("pos", pos).Num("turned", t.turned * (180.0f / 3.14159265f)).Num("sec", sec);
                e.Str("move", dyn_cast<Man>(o) ? static_cast<Man*>(o)->DiagMoveName().c_str() : "");
            }
            if (DrawEnabled())
                AddDraw(2, pos + VUp * 2.5f, pos, 0, 0xff8000ff, 5, "SPIN");
        }
        if (!t.reportedStuck && wantsToMove && moved < 0.3f && sec >= s.stuckSec)
        {
            t.reportedStuck = true;
            if (On("stuck"))
            {
                Ev e("stuck");
                e.Obj("unit", o).Vec("pos", pos).Num("sec", sec);
                e.Num("wantDist", unit->GetWantedPosition().Distance(pos)).Vec("want", unit->GetWantedPosition());
                e.Int("path", unit->GetPath().Size());
                e.Str("state", EnumName(kStateNames, (int)unit->GetState()));
                e.Str("move", dyn_cast<Man>(o) ? static_cast<Man*>(o)->DiagMoveName().c_str() : "");
            }
            if (DrawEnabled())
                AddDraw(2, pos + VUp * 2.5f, pos, 0, 0xff8000ff, 5, "STUCK");
        }
        if (moved >= 0.3f && sec > s.stuckSec * 2)
        {
            // creeping: restart the stretch so a slow walker is not flagged
            t.anchor = pos;
            t.anchorT = now;
            t.turned = 0;
        }
    }
}

void PollCorpses(double now)
{
    State2& s = S2();
    for (auto it = s.corpses.begin(); it != s.corpses.end();)
    {
        Object* o = it->obj.GetLink();
        if (!o)
        {
            it = s.corpses.erase(it);
            continue;
        }
        if (now - it->deathT < 6.0)
        {
            ++it;
            continue;
        }
        if (On("death"))
        {
            Vector3 pos = o->Position();
            float ground = GroundY(pos);
            Ev e("corpse");
            e.Obj("unit", o).Vec("pos", pos).Num("ground", ground).Num("above", pos.Y() - ground);
            if (Man* m = dyn_cast<Man>(o))
                e.Str("move", m->DiagMoveName().c_str());
            if (Entity* ent = dyn_cast<Entity>(o))
                e.Num("speed", ent->Speed().Size());
            // how far the body's up axis leans from vertical (a corpse lying flat reads about 0 for the
            // object frame: the pose is in the animation, not the object matrix)
            e.Num("tilt", acos(std::clamp(o->DirectionUp().Y(), -1.0f, 1.0f)) * (180.0f / 3.14159265f));
            e.Num("sec", now - it->deathT);
        }
        it = s.corpses.erase(it);
    }
}

void SetViewDistanceSqf(float vd)
{
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs)
        return;
    static GameVarSpace scope;
    char code[64];
    std::snprintf(code, sizeof(code), "setViewDistance %.0f", vd);
    gs->BeginContext(&scope);
    gs->Execute(code);
    gs->EndContext();
}

void TickVdSweep(double now, float lastFrameMs, int draws, int landDraws)
{
    State2& s = S2();
    if (!s.vdOn)
        return;
    double inStep = now - s.vdStepStart;
    if (inStep > 0.75) // let the terrain and object lists settle for 0.75 s after each change
    {
        s.vdMs.push_back(lastFrameMs);
        s.vdDraws += draws;
        s.vdLandDraws += landDraws;
    }
    if (inStep < 0.75 + s.vdHold)
        return;
    VdStep r{};
    r.vd = s.vdList[s.vdIndex];
    if (!s.vdMs.empty())
    {
        std::vector<float> v = s.vdMs;
        std::sort(v.begin(), v.end());
        double sum = 0;
        for (float x : v)
            sum += x;
        r.avg = sum / v.size();
        r.fps = r.avg > 0 ? 1000.0 / r.avg : 0;
        r.p95 = v[std::min(v.size() - 1, (size_t)(v.size() * 0.95))];
        r.max = v.back();
        r.draws = (double)s.vdDraws / v.size();
        r.landDraws = (double)s.vdLandDraws / v.size();
    }
    s.vdResults.push_back(r);
    {
        Ev e("vdsweep");
        e.Num("vd", r.vd).Num("fps", r.fps).Num("avg", r.avg).Num("p95", r.p95).Num("max", r.max);
        e.Num("draws", r.draws).Num("landDraws", r.landDraws).Int("frames", (long long)s.vdMs.size());
    }
    s.vdMs.clear();
    s.vdDraws = s.vdLandDraws = 0;
    s.vdIndex++;
    if (s.vdIndex >= s.vdList.size())
    {
        s.vdOn = false;
        SetViewDistanceSqf(s.vdOrig);
        Ev e("vdsweep_done");
        e.Int("steps", (long long)s.vdResults.size()).Num("restored", s.vdOrig);
        return;
    }
    SetViewDistanceSqf(s.vdList[s.vdIndex]);
    s.vdStepStart = now;
}

// crash notify (called from the crash filter: keep it simple, no allocations beyond the event line)
void OnCrashNotify(unsigned code, const void* addr, const char* dump, const char* stack)
{
    if (!Enabled())
        return;
    {
        Ev e("crash");
        char b[32];
        std::snprintf(b, sizeof(b), "0x%08X", code);
        e.Str("code", b);
        std::snprintf(b, sizeof(b), "%p", addr);
        e.Str("addr", b).Str("dump", dump).Str("stack", stack);
    }
    Shutdown(); // writes summary.json and closes events.jsonl
}
} // namespace

// ================================================================================================
namespace
{
// (integration, restored from DIAG-001) --diag-fixed-dt is not a second fixed-step mechanism: it sets Oli's
// lockstep pacing (GameLoop.cpp LockstepDeltaT), which reads POSEIDON_LOCKSTEP_HZ once. The Open Malprave
// import only stored the value, so the flag silently did nothing.
void ApplyFixedDt(float dt)
{
    if (dt <= 0)
        return;
    const char* have = std::getenv("POSEIDON_LOCKSTEP_HZ");
    if (have && have[0])
    {
        LOG_INFO(Core, "OpDiag: --diag-fixed-dt ignored, POSEIDON_LOCKSTEP_HZ={} is already set", have);
        return;
    }
    char hz[32];
    std::snprintf(hz, sizeof(hz), "%.6g", 1.0 / dt);
#ifdef _WIN32
    _putenv_s("POSEIDON_LOCKSTEP_HZ", hz);
#else
    setenv("POSEIDON_LOCKSTEP_HZ", hz, 1);
#endif
    if (!Poseidon::LockstepPacingActive())
        LOG_WARN(Core,
                 "OpDiag: --diag-fixed-dt {} came too late, lockstep pacing was already read; set "
                 "POSEIDON_LOCKSTEP_HZ={} instead",
                 dt, hz);
    else
        LOG_INFO(Core, "OpDiag: fixed dt {} s (POSEIDON_LOCKSTEP_HZ={})", dt, hz);
}
} // namespace

namespace Internal
{
void InitRound2()
{
    State2& s = S2();
    const AppConfig& cfg = AppConfig::Instance();
    s.fixedDt = cfg.DiagFixedDt();
    s.seed = cfg.DiagSeed();
    s.stuckSec = cfg.DiagStuckSec() > 0 ? cfg.DiagStuckSec() : 5.0f;
    Poseidon::Foundation::SetCrashNotify(&OnCrashNotify);
    if (s.fixedDt > 0 || s.seed >= 0)
        LOG_INFO(Core, "OpDiag: fixed dt {} s, seed {}", s.fixedDt, s.seed);
    ApplyFixedDt(s.fixedDt);
}

void ShutdownRound2()
{
    State2& s = S2();
    Poseidon::Foundation::SetCrashNotify(nullptr);
    // per-file open counts, most opened first
    std::vector<std::pair<std::string, int>> v;
    for (auto& kv : s.sounds)
        v.push_back({kv.first, kv.second.second});
    std::sort(v.begin(), v.end(), [](auto& a, auto& b) { return a.second > b.second; });
    if (!v.empty() && On("sound"))
    {
        std::string arr = "[";
        for (size_t i = 0; i < v.size() && i < 40; i++)
        {
            if (i)
                arr += ',';
            arr += "[" + JStr(v[i].first.c_str()) + "," + std::to_string(v[i].second) + "]";
        }
        arr += ']';
        Ev e("sound_stats");
        e.Int("files", (long long)v.size()).Raw("top", arr.c_str());
    }
}

void Tick2(double now)
{
    State2& s = S2();
    if (now >= s.aiNext)
    {
        s.aiNext = now + 0.25;
        PollAi();
        PollCorpses(now);
    }
    if (now >= s.unitsNext)
    {
        s.unitsNext = now + 1.0;
        if (On("stuck") || s.pathStats)
        {
            PollUnits(now);
            s.lastPoll = now;
        }
    }
    TickTrails(now); // OpDiag7
    Tick9(now);      // OpDiag9: diag_camera follow
}

std::string TakeLoads()
{
    State2& s = S2();
    std::lock_guard<std::mutex> lock(s.loadMutex);
    if (s.loads.empty())
        return "[]";
    std::string arr = "[";
    size_t n = 0;
    for (const LoadItem& l : s.loads)
    {
        if (n++ >= 24)
            break;
        if (arr.size() > 1)
            arr += ',';
        arr += "{\"kind\":" + JStr(l.kind.c_str()) + ",\"name\":" + JStr(l.name.c_str()) + ",\"ms\":";
        Num(arr, l.ms, "%.2f");
        arr += '}';
    }
    if (s.loads.size() > 24)
        arr += ",{\"more\":" + std::to_string(s.loads.size() - 24) + "}";
    arr += ']';
    s.loads.clear();
    return arr;
}

void OnDeath2(EntityAI* victim)
{
    if (!victim)
        return;
    State2& s = S2();
    CorpseTrack c;
    c.obj = OLink<Object>(victim);
    c.deathT = RealTimeNow();
    c.name = ObjName(victim);
    s.corpses.push_back(c);
}

bool Corpse(const Object* obj)
{
    for (const CorpseTrack& c : S2().corpses)
        if (c.obj.GetLink() == obj)
            return true;
    return false;
}

float FixedDt()
{
    return S2().fixedDt;
}

bool LastDrawn(const Object* obj, long long& frame, int& lod)
{
    auto it = S2().drawn.find(obj);
    if (it == S2().drawn.end())
        return false;
    frame = it->second.first;
    lod = it->second.second;
    return true;
}

bool StartVdSweep(float from, float to, float step, float hold, std::string& err)
{
    State2& s = S2();
    if (s.vdOn)
    {
        err = "a sweep is already running";
        return false;
    }
    if (step <= 0 || from <= 0 || to <= 0)
    {
        err = "from, to and step must be > 0";
        return false;
    }
    s.vdList.clear();
    if (from <= to)
        for (float v = from; v <= to + 0.5f && s.vdList.size() < 64; v += step)
            s.vdList.push_back(v);
    else
        for (float v = from; v >= to - 0.5f && s.vdList.size() < 64; v -= step)
            s.vdList.push_back(v);
    s.vdHold = hold > 0 ? hold : 3;
    s.vdIndex = 0;
    s.vdResults.clear();
    s.vdMs.clear();
    s.vdDraws = s.vdLandDraws = 0;
    s.vdOrig = GScene ? GScene->GetFogMaxRange() : 1200;
    s.vdOn = true;
    s.vdStepStart = RealTimeNow();
    SetViewDistanceSqf(s.vdList[0]);
    Mark("vdsweep start");
    return true;
}

std::string VdSweepResult()
{
    State2& s = S2();
    std::string arr = "[";
    for (size_t i = 0; i < s.vdResults.size(); i++)
    {
        const VdStep& r = s.vdResults[i];
        if (i)
            arr += ',';
        arr += "{\"vd\":";
        Num(arr, r.vd, "%.0f");
        arr += ",\"fps\":";
        Num(arr, r.fps, "%.1f");
        arr += ",\"avg\":";
        Num(arr, r.avg, "%.2f");
        arr += ",\"p95\":";
        Num(arr, r.p95, "%.2f");
        arr += ",\"max\":";
        Num(arr, r.max, "%.2f");
        arr += ",\"draws\":";
        Num(arr, r.draws, "%.0f");
        arr += ",\"landDraws\":";
        Num(arr, r.landDraws, "%.0f");
        arr += '}';
    }
    arr += ']';
    std::string out = "{\"running\":";
    out += s.vdOn ? "true" : "false";
    out += ",\"step\":" + std::to_string(s.vdIndex) + ",\"of\":" + std::to_string(s.vdList.size());
    out += ",\"results\":" + arr + "}";
    return out;
}

void SetStuckSeconds(float sec)
{
    if (sec > 0)
        S2().stuckSec = sec;
}

// (Open Malprave, 19 Nov 2026 - Dec: "soldier pathfinding like cry of fear stuff but improved for our 63unit tests")
// diag_pathstats: how every AI unit is getting on with where it was sent - for the army runs (63 groups of 12) where
// one unit's events drown in the rest.  The first call starts tracking (once a second, real time); every call returns
// the tally so far: units, how many want to move, are moving, are stuck now (wanting to move, under 0.3 m in stuckSec),
// were ever stuck, spun; the distance still to go against what it was when first seen (m, and the share made good);
// seconds stuck in all; and the worst units (stuck longest now, then most stuck in all), with where, what they want,
// their path, state and move - `worst` of them (default 12).
std::string PathStats(int worst)
{
    State2& s = S2();
    s.pathStats = true;
    int units = 0, wanting = 0, moving = 0, stuckNow = 0, everStuck = 0, spun = 0, measured = 0;
    double toGoFirst = 0, toGoNow = 0, stuckAll = 0;
    std::vector<const UnitTrack*> bad;
    for (const UnitTrack& t : s.units)
    {
        Object* o = t.obj.GetLink();
        if (!o)
            continue;
        units++;
        wanting += t.wantsNow;
        const bool stuck = t.wantsNow && t.stillSec >= s.stuckSec;
        stuckNow += stuck;
        moving += t.stillSec < 1.5f;
        everStuck += t.stuckTotal > 0;
        spun += t.spins > 0;
        stuckAll += t.stuckTotal;
        if (t.firstWant > 5 && t.lastWant >= 0)
        {
            measured++;
            toGoFirst += t.firstWant;
            toGoNow += t.lastWant;
        }
        if (stuck || t.stuckTotal > 0 || t.spins > 0)
            bad.push_back(&t);
    }
    std::sort(bad.begin(), bad.end(),
              [&](const UnitTrack* a, const UnitTrack* b)
              {
                  const float sa = a->wantsNow ? a->stillSec : 0, sb = b->wantsNow ? b->stillSec : 0;
                  return sa != sb ? sa > sb : a->stuckTotal > b->stuckTotal;
              });
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"units\":%d,\"wanting\":%d,\"moving\":%d,\"stuckNow\":%d,\"everStuck\":%d,\"spun\":%d,"
                  "\"stuckSecAll\":%.0f,\"stuckSec\":%.1f,\"measured\":%d,\"toGoFirst\":%.1f,\"toGoNow\":%.1f,\"madeGood\":%.3f,",
                  units, wanting, moving, stuckNow, everStuck, spun, stuckAll, s.stuckSec, measured,
                  measured ? toGoFirst / measured : 0.0, measured ? toGoNow / measured : 0.0,
                  toGoFirst > 0 ? 1.0 - toGoNow / toGoFirst : 0.0);
    std::string out = buf;
    out += "\"worst\":[";
    for (size_t i = 0; i < bad.size() && static_cast<int>(i) < worst; i++)
    {
        const UnitTrack& t = *bad[i];
        Object* o = t.obj.GetLink();
        EntityAI* ai = dyn_cast<EntityAI>(o);
        AIUnit* unit = ai ? ai->CommanderUnit() : nullptr;
        const Vector3 p = o->Position();
        if (i)
            out += ',';
        out += "{\"unit\":" + JStr(ObjName(o).c_str());
        std::snprintf(buf, sizeof(buf), ",\"pos\":[%.1f,%.1f,%.1f],\"still\":%.0f,\"stuckAll\":%.0f,\"spins\":%d,\"toGo\":%.1f,\"toGoFirst\":%.1f",
                      p.X(), p.Z(), p.Y() - GroundY(p), t.stillSec, t.stuckTotal, t.spins, t.lastWant, t.firstWant);
        out += buf;
        if (unit)
        {
            std::snprintf(buf, sizeof(buf), ",\"path\":%d,\"leader\":%d", unit->GetPath().Size(), unit->IsGroupLeader() ? 1 : 0);
            out += buf;
            out += ",\"state\":" + JStr(EnumName(kStateNames, (int)unit->GetState()));
            out += ",\"planning\":" + JStr(EnumName(kPlanNames, (int)unit->GetPlanningMode()));
        }
        if (Man* man = dyn_cast<Man>(o))
            out += ",\"move\":" + JStr(man->DiagMoveName().c_str());
        out += '}';
    }
    out += "]}";
    return out;
}

// fed from OpDiag.cpp OnFrameEnd through the sweep (needs the frame's numbers)
void VdFrame(float ms, int draws, int landDraws)
{
    TickVdSweep(RealTimeNow(), ms, draws, landDraws);
}
} // namespace Internal

// ================================================================================================
// hooks

void OnSoundOpen(const char* file, bool is3D, bool ok)
{
    if (!On("sound") || !file)
        return;
    State2& s = S2();
    double now = RealTimeNow();
    auto& e = s.sounds[file];
    e.second++;
    if (e.second > 1 && now - e.first < 2.0)
        return;
    e.first = now;
    Ev ev("sound_play");
    ev.Str("file", file).Bool("is3D", is3D).Bool("ok", ok).Int("n", e.second);
}

void OnAnimLoad(const char* file, bool found, int phases, int bones, Vector3Par step)
{
    if (!On("anim"))
        return;
    if (!found)
    {
        Ev e("anim_missing");
        e.Str("file", file);
        return;
    }
    // the stock anim bank (o\anim\..., hundreds of files) only with the "animall" category; addon RTMs always.
    // (OpDiag3 tested for "anim\" at the start, but the engine names them "o\anim\...": job 47 still logged 234)
    if (file && !On("animall"))
    {
        const char* f = file;
        if (*f == '\\')
            f++;
        if (strnicmp(f, "o\\anim\\", 7) == 0 || strnicmp(f, "anim\\", 5) == 0)
            return;
    }
    Ev e("anim_load");
    e.Str("file", file).Int("phases", phases).Int("bones", bones);
    std::string st = "[";
    Num(st, step.X(), "%.3f");
    st += ',';
    Num(st, step.Y(), "%.3f");
    st += ',';
    Num(st, step.Z(), "%.3f");
    st += ']';
    e.Raw("step", st.c_str());
}

void OnSkeletonPrepare(const Skeleton* skel, const LODShape* shape)
{
    if (!skel || !shape || !On("anim"))
        return;
    State2& s = S2();
    if (!s.skeletons.insert({skel, shape}).second)
        return;
    Shape* lod0 = shape->NLevels() > 0 ? shape->Level(0) : nullptr;
    std::string missing = "[";
    int nMissing = 0;
    for (int i = 0; i < skel->NBones(); i++)
    {
        RStringB bone = skel->GetBone(i);
        if (lod0 && lod0->FindNamedSel(bone) >= 0)
            continue;
        nMissing++;
        if (nMissing <= 60)
        {
            if (missing.size() > 1)
                missing += ',';
            missing += JStr((const char*)bone);
        }
    }
    missing += ']';
    Ev e("skeleton");
    e.Str("skeleton", (const char*)skel->GetName()).Str("shape", shape->Name()).Int("bones", skel->NBones());
    e.Int("missingCount", nMissing).Raw("missing", missing.c_str());
}

void NoteLoad(const char* kind, const char* name, double ms)
{
    if (!Enabled())
        return;
    State2& s = S2();
    std::lock_guard<std::mutex> lock(s.loadMutex);
    if (s.loads.size() < 200)
        s.loads.push_back(LoadItem{kind ? kind : "", name ? name : "", ms});
}

// (27 Nov 2026, Dec: "buildings/signs disappearing & appearing when panning side to side, 1 m or 10 m away")
// diag_missing: every object drawn this frame, and the objects the software occlusion hid; at the end of the frame
// CheckMissingDrawn lists static objects within 40 m that sit well inside the view yet were not drawn
namespace
{
std::unordered_set<const Object*> g_drawnNow, g_occludedNow;
bool g_motionOn = false;
std::unordered_map<const Object*, long long> g_motionFrame;
struct ListedInfo { int lod; const char* why; float dist2; };
std::unordered_map<const Object*, ListedInfo> g_listedNow; // (on the draw list this frame: level, why invisible)
long long g_drawnNowFrame = -1;
bool g_missOn = false;
int g_missFrames = 0, g_missTotal = 0, g_missOccl = 0, g_checked = 0;
std::unordered_map<const Object*, double> g_missLast;
void DrawnFrameRoll()
{
    if (FrameNo() != g_drawnNowFrame)
    {
        g_drawnNow.clear();
        g_occludedNow.clear();
        g_listedNow.clear();
        g_drawnNowFrame = FrameNo();
    }
}
} // namespace

void OnObjectListed(const Object* obj, int lod, const char* whyInvisible, float distance2)
{
    if (!Enabled() || !g_missOn)
        return;
    DrawnFrameRoll();
    g_listedNow[obj] = {lod, whyInvisible ? whyInvisible : "", distance2};
}

void SetMissingCheck(bool on)
{
    // (counts reset when it starts; stopping keeps them for the reply)
    if (on && !g_missOn)
    {
        g_missFrames = g_missTotal = g_missOccl = g_checked = 0;
        g_missLast.clear();
    }
    g_missOn = on;
}

bool MissingCheckOn()
{
    return g_missOn && Enabled();
}

void MissingStats(int& frames, int& checked, int& missing, int& occluded)
{
    frames = g_missFrames;
    checked = g_checked;
    missing = g_missTotal;
    occluded = g_missOccl;
}

void OnObjectOccluded(const Object* obj)
{
    if (!Enabled() || !g_missOn)
        return;
    DrawnFrameRoll();
    g_occludedNow.insert(obj);
}

void CheckMissingDrawn()
{
    if (!Enabled() || !g_missOn || !GScene || !GLandscape || !GWorld)
        return;
    const Camera* cam = GScene->GetCamera();
    if (!cam || FrameNo() != g_drawnNowFrame)
        return;
    g_missFrames++;
    const Vector3 cp = cam->Position(), dir = cam->Direction(), up = cam->DirectionUp(), side = cam->DirectionAside();
    const float L = cam->Left(), T = cam->Top();
    const float range = 40;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, cp, cp, range);
    for (int x = xMin; x <= xMax; x++)
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                const Object* obj = list[i];
                if (!obj || !obj->Static() || !obj->GetShape() || obj == GWorld->CameraOn())
                    continue;
                const float r = obj->GetRadius();
                if (r <= 0.05f || r > 20)
                    continue;
                const Vector3 rel = obj->Position() - cp;
                const float d = rel.Size();
                if (d > range || d < 2.0f + r)
                    continue;
                // well inside the view: the whole bounding sphere within 80 % of the frustum
                const float zc = rel.DotProduct(dir), xc = rel.DotProduct(side), yc = rel.DotProduct(up);
                if (zc < r + 1.0f || std::fabs(xc) + r > zc * L * 0.8f || std::fabs(yc) + r > zc * T * 0.8f)
                    continue;
                g_checked++;
                if (g_drawnNow.count(obj))
                    continue;
                const bool occl = g_occludedNow.count(obj) > 0;
                g_missTotal++;
                if (occl)
                    g_missOccl++;
                double& last = g_missLast[obj];
                const double now = RealTimeNow();
                if (now - last < 1.0)
                    continue;
                last = now;
                auto li = g_listedNow.find(obj);
                const bool listed = li != g_listedNow.end();
                const char* why = occl ? "occluded"
                                  : !listed ? "not on the draw list (view / cell test)"
                                  : li->second.lod == 127 ? "listed, level invisible"
                                                          : "listed with a level, not drawn";
                Ev ev("missing");
                ev.Str("model", obj->GetShape()->GetName()).Num("dist", d).Num("radius", r).Num("x", obj->Position().X())
                    .Num("z", obj->Position().Z()).Str("why", why).Int("lod", listed ? li->second.lod : -99)
                    .Str("rule", listed ? li->second.why : "").Num("listedDist", listed ? std::sqrt(li->second.dist2) : -1)
                    .Num("camDirX", dir.X()).Num("camDirZ", dir.Z()).Int("frame", (int)FrameNo());
            }
        }
}

void OnObjectDrawn(const Object* obj, int lod)
{
    if (!Enabled())
        return;
    if (g_missOn)
    {
        DrawnFrameRoll();
        g_drawnNow.insert(obj);
    }
    if (!Watching(obj))
        return;
    S2().drawn[obj] = {FrameNo(), lod};
    // (27 Nov 2026, Dec bug 1: "AI soldiers on screen jerking like low-ping lag") diag_motion: a watched unit's place
    // as it is drawn, every frame - stalls and jumps show in the steps between frames (tools/motion_report.py)
    if (g_motionOn && g_motionFrame[obj] != FrameNo())
    {
        g_motionFrame[obj] = FrameNo();
        const Vector3 p = obj->Position();
        Ev ev("motion");
        ev.Str("name", ObjName(obj).c_str()).Num("x", p.X()).Num("y", p.Y()).Num("z", p.Z()).Int("lod", lod);
    }
}

void SetMotionLog(bool on)
{
    g_motionOn = on;
    g_motionFrame.clear();
}

void OnGroupThink(const AIGroup* grp, double ms)
{
    if (!Enabled() || !grp)
        return;
    GroupStat& g = S2().groups[grp];
    g.lastT = MissionTimeNow();
    g.sumMs += ms;
    g.maxMs = std::max(g.maxMs, ms);
    g.n++;
    if (ms > 4.0 && On("perf"))
    {
        Ev e("group_slow");
        e.Str("group", const_cast<AIGroup*>(grp)->GetName()).Num("ms", ms);
    }
}

bool GroupThinkInfo(const AIGroup* grp, double& lastThinkT, double& avgMs, int& thinks)
{
    auto it = S2().groups.find(grp);
    if (it == S2().groups.end() || it->second.n == 0)
        return false;
    lastThinkT = it->second.lastT;
    avgMs = it->second.sumMs / it->second.n;
    thinks = it->second.n;
    return true;
}

void OnMissionStarted()
{
    State2& s = S2();
    if (s.seeded || s.seed < 0)
        return;
    s.seeded = true;
    GRandGen.SetSeed(s.seed);
    std::srand((unsigned)s.seed);
    Mark(("seed " + std::to_string(s.seed)).c_str());
}

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
