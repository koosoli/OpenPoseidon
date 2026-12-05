// OpDiag core: event log, frame stats, projectile tracking, time control, watched units.
// Compiled only with POSEIDON_DIAG=1 (see OpDiag.hpp).
//
// events.jsonl - every line has "ev" (type), "t" (mission time, s), "rt" (real time since start, s),
// "f" (frame number). Types and their fields:
//   boot       ok, mission, reason (the engine's worst error message while loading, when it failed)
//   addon      entry, owner              class used by the mission but not in its addOns[] ("Access denied")
//   script     pos, error                SQF/SQS error
//   sound      what, name                a sound that could not be found or opened
//   shot       id, by, ammo, pos, vel    projectile's first simulation step
//   impact     id, by, ammo, hit, pos, dir, dist, flight, path   projectile hit an object or the ground
//   shot_end   id, by, ammo, reason, pos, dist, path             projectile gone without an impact
//   hit        target, by, ammo, direct, pos, dist, before, after, delta, zones{}, undead{}, dead
//   melee      by, ammo, beg, end, r, candidates, hits  (one sweep); melee_hit by, target, ammo, pos, dist,
//              angle, cof;  melee_miss by, target, why
//   death      unit, killer
//   move       unit, from, to            watched units only (diag_watch), or every Man with "moveall"
//   frame_slow ms, phases{}, draws, vd
//   perf       every real second: fps, avg, max, p95, draws, vd, vehicles, fast, units, groups, shots
//   mark       text                      from diag_mark
//   OpDiag9:   dmg (undead damage path: path, why, zone, ammo, points, pool0, pool), melee_stuck (by, target, why,
//              misses: the same miss 5 times running); cofSawer1: hitzone, stagger
// round 2 (OpDiag2.patch, OpDiag2.cpp): sound_play, anim_load, anim_missing, skeleton, ai, stuck, spin,
//   corpse, group_slow, vdsweep, crash; "shot" also has elev/heading/target/weapon; "frame_slow" lists the
//   file loads done in that frame ("loads").

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>
#include <Poseidon/Dev/Diag/DiagPause.hpp>

#if POSEIDON_DIAG

#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Network/NetworkObject.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <vector>

namespace Poseidon::Dev::OpDiag
{
using Poseidon::Foundation::AppConfig;

namespace
{
using Clock = std::chrono::steady_clock;

struct State
{
    bool enabled = false;
    bool draw = false;
    bool keepGoing = false;
    bool allCats = true;
    std::set<std::string> cats;
    float slowMs = 40;
    std::string dir;
    std::FILE* events = nullptr;
    std::mutex mutex;
    Clock::time_point start = Clock::now();
    long long frame = 0;
    std::map<std::string, long long> counts;

    // time control (Open Poseidon): Dev::SetDiagPause (DiagPause.hpp) is the pause; stepTicks are released one
    // fixed simulation tick per frame through it (World::Simulate BeginStepTick / EndStepTick)
    int stepTicks = 0;

    // per-second frame stats
    double secStart = 0;
    int secFrames = 0;
    double secSumMs = 0;
    float secMaxMs = 0;
    long long secDraws = 0;
    std::vector<float> secMs;
    // whole-run frame stats (summary.json)
    long long runFrames = 0;
    double runSumMs = 0;
    float runMaxMs = 0;
    long long runSlow = 0;
};

State& S()
{
    static State s;
    return s;
}

double RealTime()
{
    return std::chrono::duration<double>(Clock::now() - S().start).count();
}

double MissionTime()
{
    return Glob.time - Poseidon::Foundation::Time(0);
}

void WriteLine(const std::string& line)
{
    State& s = S();
    std::lock_guard<std::mutex> lock(s.mutex);
    if (!s.events)
        return;
    std::fwrite(line.data(), 1, line.size(), s.events);
    std::fputc('\n', s.events);
    std::fflush(s.events); // the process may end with ExitProcess (no destructors)
}

void AppendNum(std::string& out, double v, const char* fmt = "%.6g")
{
    if (!std::isfinite(v))
    {
        out += "null";
        return;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), fmt, v);
    out += buf;
}

void AppendVec(std::string& out, Vector3Par v)
{
    // engine X,Y(up),Z -> [x, z, height] like getPos
    out += '[';
    AppendNum(out, v.X(), "%.2f");
    out += ',';
    AppendNum(out, v.Z(), "%.2f");
    out += ',';
    AppendNum(out, v.Y(), "%.2f");
    out += ']';
}

std::string ClassName(const Object* obj)
{
    if (!obj)
        return std::string();
    const Entity* ent = dyn_cast<Entity>(const_cast<Object*>(obj));
    if (ent && ent->GetNonAIType())
        return std::string((const char*)ent->GetNonAIType()->GetName());
    if (obj->GetShape())
        return std::string((const char*)obj->GetShape()->Name());
    return std::string();
}

// ---- projectiles --------------------------------------------------------------------------------
struct ShotTrack
{
    OLink<Object> link;
    const Shot* raw = nullptr;
    int id = 0;
    std::string by;
    std::string ammo;
    Vector3 start = VZero;
    double startT = 0;
    std::vector<Vector3> path;
    long long lastFrame = 0;
};
std::vector<ShotTrack> GShots;
int GNextShotId = 1;
const int kMaxPath = 48;

ShotTrack* FindShot(const Shot* shot)
{
    for (ShotTrack& t : GShots)
        if (t.raw == shot && t.link.GetLink() == shot)
            return &t;
    return nullptr;
}

void AppendPath(std::string& out, const std::vector<Vector3>& path)
{
    out += '[';
    for (size_t i = 0; i < path.size(); i++)
    {
        if (i)
            out += ',';
        AppendVec(out, path[i]);
    }
    out += ']';
}

void AddPathPoint(ShotTrack& t, Vector3Par p)
{
    if (!t.path.empty() && t.path.back().Distance2(p) < 0.01f)
        return;
    t.path.push_back(p);
    if ((int)t.path.size() > kMaxPath)
    {
        // keep the first point, thin out the rest
        std::vector<Vector3> thin;
        thin.push_back(t.path.front());
        for (size_t i = 2; i < t.path.size(); i += 2)
            thin.push_back(t.path[i]);
        if (thin.back().Distance2(t.path.back()) > 0.01f)
            thin.push_back(t.path.back());
        t.path.swap(thin);
    }
}

// ---- 3D overlay store ---------------------------------------------------------------------------
struct DrawItem
{
    int kind; // 0 line, 1 cross, 2 text
    Vector3 a, b;
    float size;
    uint32_t rgba;
    double until;
    std::string text;
};
std::vector<DrawItem> GDraw;
const size_t kMaxDraw = 4000;

void PushDraw(DrawItem&& it)
{
    if (!S().draw)
        return;
    if (GDraw.size() >= kMaxDraw)
        GDraw.erase(GDraw.begin(), GDraw.begin() + kMaxDraw / 4);
    GDraw.push_back(std::move(it));
}

// ---- watched units --------------------------------------------------------------------------------
std::vector<OLink<Object>> GWatched;

} // namespace

// ================================================================================================
// lifetime

// Open Poseidon: Start is Init's body with the settings passed in (the unit tests start the writer without AppConfig)
bool Start(const std::string& dir, const std::string& cats, bool draw, bool keepGoing, float slowMs)
{
    State& s = S();
    if (s.enabled || dir.empty())
        return s.enabled;
    s.dir = dir;
    std::error_code ec;
    std::filesystem::create_directories(s.dir, ec);
    std::string path = (std::filesystem::path(s.dir) / "events.jsonl").string();
    s.events = std::fopen(path.c_str(), "wb");
    if (!s.events)
    {
        LOG_ERROR(Core, "OpDiag: cannot write {}", path);
        return false;
    }
    s.enabled = true;
    s.draw = draw;
    s.keepGoing = keepGoing;
    s.slowMs = slowMs > 0 ? slowMs : 40.0f;
    s.allCats = true;
    s.cats.clear();
    s.counts.clear();
    s.frame = s.runFrames = s.runSlow = 0;
    s.runSumMs = 0;
    s.runMaxMs = 0;
    s.secStart = 0;
    s.secFrames = 0;
    s.secMs.clear();
    if (!cats.empty() && cats != "all")
    {
        s.allCats = false;
        std::stringstream ss(cats);
        std::string item;
        while (std::getline(ss, item, ','))
            if (!item.empty())
                s.cats.insert(item);
    }
    s.start = Clock::now();
    LOG_INFO(Core, "OpDiag: events -> {} (cats {}, draw {}, slow {} ms)", path, cats.empty() ? "all" : cats.c_str(),
             s.draw, s.slowMs);
    {
        Ev e("start");
        e.Str("dir", s.dir.c_str()).Str("cats", cats.empty() ? "all" : cats.c_str()).Bool("draw", s.draw);
    }
    Internal::InitRound2();
    return true;
}

void Init()
{
    const AppConfig& cfg = AppConfig::Instance();
    Start(cfg.GetDiagDir(), cfg.GetDiagCats(), cfg.DiagDraw(), cfg.DiagKeepGoing(), cfg.DiagSlowMs());
}

void Shutdown()
{
    State& s = S();
    if (!s.enabled)
        return;
    Internal::ShutdownRound2();
    {
        Ev e("exit");
        e.Int("frames", s.runFrames);
    }
    std::string sum = "{";
    sum += "\"frames\":" + std::to_string(s.runFrames);
    sum += ",\"avgMs\":";
    AppendNum(sum, s.runFrames ? s.runSumMs / s.runFrames : 0, "%.3f");
    sum += ",\"maxMs\":";
    AppendNum(sum, s.runMaxMs, "%.3f");
    sum += ",\"slowFrames\":" + std::to_string(s.runSlow);
    sum += ",\"realSeconds\":";
    AppendNum(sum, RealTime(), "%.1f");
    sum += ",\"events\":{";
    bool first = true;
    for (auto& kv : s.counts)
    {
        if (!first)
            sum += ',';
        first = false;
        AppendJsonString(sum, kv.first.c_str());
        sum += ':' + std::to_string(kv.second);
    }
    sum += "}}\n";
    std::string path = (std::filesystem::path(s.dir) / "summary.json").string();
    if (std::FILE* f = std::fopen(path.c_str(), "wb"))
    {
        std::fwrite(sum.data(), 1, sum.size(), f);
        std::fclose(f);
    }
    std::lock_guard<std::mutex> lock(s.mutex);
    if (s.events)
    {
        std::fclose(s.events);
        s.events = nullptr;
    }
    s.enabled = false;
}

bool Enabled()
{
    return S().enabled;
}

bool On(const char* cat)
{
    State& s = S();
    if (!s.enabled)
        return false;
    if (s.allCats)
        return std::strcmp(cat, "moveall") != 0 && std::strcmp(cat, "animall") != 0; // only when asked for
    return s.cats.count(cat) > 0;
}

bool DrawEnabled()
{
    return S().enabled && S().draw;
}

void SetDraw(bool on)
{
    S().draw = on;
}

bool KeepGoingOnScriptError()
{
    return S().enabled && S().keepGoing;
}

// ================================================================================================
// event writer

void AppendJsonString(std::string& out, const char* s)
{
    out += '"';
    for (const unsigned char* p = (const unsigned char*)(s ? s : ""); *p; p++)
    {
        switch (*p)
        {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (*p < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", *p);
                    out += buf;
                }
                else
                    out += (char)*p;
        }
    }
    out += '"';
}

std::string ObjName(const Object* obj)
{
    if (!obj)
        return std::string();
    RString var = obj->GetVarName();
    if (var.GetLength() > 0)
        return std::string((const char*)var);
    RString dbg = obj->GetDebugName();
    if (dbg.GetLength() > 0)
        return std::string((const char*)dbg);
    return ClassName(obj);
}

Ev::Ev(const char* type) : _active(S().enabled)
{
    if (!_active)
        return;
    State& s = S();
    {
        std::lock_guard<std::mutex> lock(s.mutex); // sound failures can come from the audio loader thread
        s.counts[type]++;
    }
    _buf.reserve(256);
    _buf += "{\"ev\":";
    AppendJsonString(_buf, type);
    _buf += ",\"t\":";
    AppendNum(_buf, MissionTime(), "%.3f");
    _buf += ",\"rt\":";
    AppendNum(_buf, RealTime(), "%.3f");
    _buf += ",\"f\":" + std::to_string(s.frame);
}

Ev::~Ev()
{
    if (!_active)
        return;
    _buf += '}';
    WriteLine(_buf);
}

void Ev::Key(const char* key)
{
    _buf += ',';
    AppendJsonString(_buf, key);
    _buf += ':';
}

Ev& Ev::Str(const char* key, const char* value)
{
    if (!_active)
        return *this;
    Key(key);
    AppendJsonString(_buf, value);
    return *this;
}

Ev& Ev::Num(const char* key, double value)
{
    if (!_active)
        return *this;
    Key(key);
    AppendNum(_buf, value);
    return *this;
}

Ev& Ev::Int(const char* key, long long value)
{
    if (!_active)
        return *this;
    Key(key);
    _buf += std::to_string(value);
    return *this;
}

Ev& Ev::Bool(const char* key, bool value)
{
    if (!_active)
        return *this;
    Key(key);
    _buf += value ? "true" : "false";
    return *this;
}

Ev& Ev::Vec(const char* key, Vector3Par v)
{
    if (!_active)
        return *this;
    Key(key);
    AppendVec(_buf, v);
    return *this;
}

Ev& Ev::Obj(const char* key, const Object* obj)
{
    if (!_active)
        return *this;
    Key(key);
    if (!obj)
    {
        _buf += "null";
        return *this;
    }
    _buf += "{\"name\":";
    AppendJsonString(_buf, ObjName(obj).c_str());
    _buf += ",\"cls\":";
    AppendJsonString(_buf, ClassName(obj).c_str());
    _buf += ",\"pos\":";
    AppendVec(_buf, obj->Position());
    _buf += '}';
    return *this;
}

Ev& Ev::Raw(const char* key, const char* json)
{
    if (!_active)
        return *this;
    Key(key);
    _buf += json && json[0] ? json : "null";
    return *this;
}

// ================================================================================================
// hooks

namespace
{
// problems seen so far, for the boot failure reason (kept even without --diag)
std::mutex GProblemMutex;
std::vector<std::string> GProblems;
int GProblemCount = 0;

void NoteProblem(const std::string& p)
{
    std::lock_guard<std::mutex> lock(GProblemMutex);
    GProblemCount++;
    for (const std::string& q : GProblems)
        if (q == p)
            return;
    if (GProblems.size() < 12)
        GProblems.push_back(p);
}
} // namespace

void OnBoot(bool ok, const char* mission, int errorLevel)
{
    if (ok)
        OnMissionStarted(); // --diag-seed
    std::string reason;
    if (!ok)
    {
        std::lock_guard<std::mutex> lock(GProblemMutex);
        reason = "error level " + std::to_string(errorLevel) + (errorLevel >= 2 ? " (EMError: a load step failed)" : "");
        if (GProblems.empty())
            reason += "; no addon, script or sound problem recorded";
        else
        {
            reason += "; " + std::to_string(GProblemCount) + " problem(s), first: ";
            for (size_t i = 0; i < GProblems.size(); i++)
                reason += (i ? " | " : "") + GProblems[i];
        }
        LOG_ERROR(Core, "OpDiag: mission failed to load: {}", reason);
    }
    if (!On("boot"))
        return;
    Ev e("boot");
    e.Bool("ok", ok).Str("mission", mission);
    if (!ok)
        e.Int("errorLevel", errorLevel).Str("reason", reason.c_str());
}

void OnAddonMissing(const char* entry, const char* owner)
{
    NoteProblem(std::string("addon class not activated: ") + (entry ? entry : "") + " (addon " + (owner ? owner : "") +
                ", add it to the mission's addOns[])");
    if (!On("addon"))
        return;
    Ev e("addon");
    e.Str("entry", entry).Str("owner", owner);
}

void OnScriptError(const char* position, const char* error)
{
    NoteProblem(std::string("script error: ") + (error ? error : ""));
    if (!On("script"))
        return;
    Ev e("script");
    e.Str("pos", position).Str("error", error);
}

void OnSoundMissing(const char* what, const char* name)
{
    NoteProblem(std::string("sound ") + (what ? what : "") + " failed: " + (name ? name : ""));
    if (!On("sound"))
        return;
    Ev e("sound");
    e.Str("what", what).Str("name", name);
}

void OnDeath(EntityAI* victim, EntityAI* killer)
{
    if (!On("death"))
    {
        if (Enabled())
            Internal::OnDeath2(victim);
        return;
    }
    Ev e("death");
    e.Obj("unit", victim).Obj("killer", killer);
    if (victim && killer && killer != victim)
        e.Num("dist", victim->Position().Distance(killer->Position()));
    if (Man* m = dyn_cast<Man>(victim))
        e.Str("move", m->DiagMoveName().c_str());
    Internal::OnDeath2(victim);
    if (DrawEnabled() && victim)
        DrawLabel(victim->Position() + VUp * 2.0f, ("DEAD " + ObjName(victim)).c_str(), 0xff3030ff, 8);
}

void OnMove(Man* man, const char* prevMove, const char* newMove)
{
    if (!man)
        return;
    bool watched = Watching(man) || Internal::Corpse(man);
    if (!(watched ? On("move") : On("moveall")))
        return;
    Ev e("move");
    e.Obj("unit", man).Str("from", prevMove).Str("to", newMove);
}

// Open Poseidon: Man::AdvanceMoveQueue calls this every tick with the primary move (Open Malprave calls OnMove
// from its melee bookkeeping instead); a change is passed on as OnMove
namespace
{
struct MoveSeen
{
    OLink<Object> obj;
    int id;
};
std::vector<MoveSeen> GMoveSeen;
} // namespace

void OnMoveTick(Man* man, int primaryMoveId)
{
    if (!man || !Enabled())
        return;
    const bool followed = Watching(man) || Internal::Corpse(man);
    if (!(followed ? On("move") : On("moveall")))
        return;
    MoveSeen* seen = nullptr;
    for (MoveSeen& m : GMoveSeen)
        if (m.obj.GetLink() == man)
            seen = &m;
    if (!seen)
    {
        GMoveSeen.erase(std::remove_if(GMoveSeen.begin(), GMoveSeen.end(),
                                       [](const MoveSeen& m) { return m.obj.GetLink() == nullptr; }),
                        GMoveSeen.end());
        GMoveSeen.push_back(MoveSeen{OLink<Object>(man), -1});
        seen = &GMoveSeen.back();
    }
    if (seen->id == primaryMoveId)
        return;
    const int prev = seen->id;
    seen->id = primaryMoveId;
    const ManType* type = man->Type();
    RStringB from = prev >= 0 && type ? type->GetMoveName(static_cast<MoveId>(prev)) : RStringB("");
    RStringB to = primaryMoveId >= 0 && type ? type->GetMoveName(static_cast<MoveId>(primaryMoveId)) : RStringB("");
    OnMove(man, static_cast<const char*>(from), static_cast<const char*>(to));
}

void OnShotStep(Shot* shot)
{
    if (!shot || !(On("shot") || DrawEnabled()))
        return;
    State& s = S();
    ShotTrack* t = FindShot(shot);
    if (!t)
    {
        // new projectile (first simulation step): drop tracks whose shot is gone
        GShots.erase(std::remove_if(GShots.begin(), GShots.end(),
                                    [](const ShotTrack& x) { return x.link.GetLink() == nullptr; }),
                     GShots.end());
        ShotTrack nt;
        nt.link = OLink<Object>(shot);
        nt.raw = shot;
        nt.id = GNextShotId++;
        nt.by = ObjName(shot->GetOwner());
        nt.ammo = shot->Type() ? std::string((const char*)shot->Type()->GetName()) : std::string();
        nt.start = shot->Position();
        nt.startT = MissionTime();
        GShots.push_back(std::move(nt));
        t = &GShots.back();
        if (On("shot"))
        {
            Ev e("shot");
            e.Int("id", t->id).Str("by", t->by.c_str()).Str("ammo", t->ammo.c_str()).Vec("pos", shot->Position());
            e.Vec("vel", shot->Speed());
            Vector3 v = shot->Speed();
            float sp = v.Size();
            e.Num("speed", sp);
            if (sp > 1e-3f)
            {
                // elevation above the horizontal and compass heading of the launch: a bad aim shows at once
                float elev = asin(std::clamp(v.Y() / sp, -1.0f, 1.0f)) * (180.0f / 3.14159265f);
                float head = atan2(v.X(), v.Z()) * (180.0f / 3.14159265f);
                e.Num("elev", elev).Num("heading", head < 0 ? head + 360 : head);
            }
            if (EntityAI* owner = shot->GetOwner())
            {
                Target* tgt = owner->GetFireTarget();
                if (tgt && tgt->idExact)
                {
                    e.Str("target", ObjName(tgt->idExact).c_str());
                    Vector3 to = tgt->idExact->Position() - shot->Position();
                    float d = to.Size();
                    if (d > 1e-3f)
                        e.Num("targetElev", asin(std::clamp(to.Y() / d, -1.0f, 1.0f)) * (180.0f / 3.14159265f));
                    e.Num("targetDist", d);
                    // (27 Nov 2026, bug 13) where the target is at the throw, its bearing, and which way the thrower's
                    // body faces - a throw the wrong way shows against all three
                    e.Vec("targetPos", tgt->idExact->Position());
                    const float bearing = atan2(to.X(), to.Z()) * (180.0f / 3.14159265f);
                    e.Num("targetBearing", bearing < 0 ? bearing + 360 : bearing);
                }
                else
                    e.Raw("target", "null");
                {
                    const Vector3 face = owner->Direction();
                    const float body = atan2(face.X(), face.Z()) * (180.0f / 3.14159265f);
                    e.Num("bodyHeading", body < 0 ? body + 360 : body);
                }
                int sel = owner->SelectedWeapon();
                if (sel >= 0 && sel < owner->NMagazineSlots())
                {
                    const MagazineSlot& slot = owner->GetMagazineSlot(sel);
                    e.Str("weapon", slot._weapon ? (const char*)slot._weapon->GetName() : "");
                }
            }
        }
    }
    if (DrawEnabled() && !t->path.empty())
        DrawLine(t->path.back(), shot->Position(), 0xffe040c0, 3);
    AddPathPoint(*t, shot->Position());
    t->lastFrame = s.frame;
}

void OnImpact(EntityAI* owner, Shot* shot, Object* directHit, Vector3Par pos, Vector3Par dir, const AmmoType* ammo)
{
    if (!Enabled())
        return;
    ShotTrack* t = shot ? FindShot(shot) : nullptr;
    if (t)
    {
        if (DrawEnabled() && !t->path.empty())
            DrawLine(t->path.back(), pos, 0xffe040c0, 3);
        AddPathPoint(*t, pos);
    }
    if (DrawEnabled())
        DrawCross(pos, directHit ? 0.3f : 0.2f, directHit ? 0xff3030ff : 0xffa0a0a0, 5);
    if (On("shot"))
    {
        Ev e("impact");
        e.Int("id", t ? t->id : 0).Obj("by", owner);
        e.Str("ammo", ammo ? (const char*)ammo->GetName() : "");
        e.Obj("hit", directHit).Vec("pos", pos).Vec("dir", dir);
        if (t)
        {
            e.Num("dist", t->start.Distance(pos));
            e.Num("flight", MissionTime() - t->startT);
            std::string path;
            AppendPath(path, t->path);
            e.Raw("path", path.c_str());
        }
    }
    if (t)
        t->raw = nullptr; // ended: a later step of the same pointer starts a new track
}

void OnShotEnd(Shot* shot, const char* reason)
{
    if (!shot || !Enabled())
        return;
    ShotTrack* t = FindShot(shot);
    if (!t)
        return;
    AddPathPoint(*t, shot->Position());
    if (On("shot"))
    {
        Ev e("shot_end");
        e.Int("id", t->id).Str("by", t->by.c_str()).Str("ammo", t->ammo.c_str()).Str("reason", reason);
        e.Vec("pos", shot->Position()).Num("dist", t->start.Distance(shot->Position()));
        std::string path;
        AppendPath(path, t->path);
        e.Raw("path", path.c_str());
    }
    t->raw = nullptr;
}

void OnMeleeSweep(Man* attacker, const AmmoType* ammo, Vector3Par beg, Vector3Par end, float radius, int candidates,
                  int hits)
{
    if (DrawEnabled())
    {
        uint32_t c = hits > 0 ? 0xff30ff30 : 0xff3030ff;
        DrawLine(beg, end, c, 4);
        DrawCross(end, radius, c, 4);
    }
    if (!On("melee"))
        return;
    Ev e("melee");
    e.Obj("by", attacker).Str("ammo", ammo ? (const char*)ammo->GetName() : "");
    e.Vec("beg", beg).Vec("end", end).Num("r", radius).Int("candidates", candidates).Int("hits", hits);
}

// OpDiag9: "melee_stuck" - the same attacker missing the same living target for the same reason again and again
// (job 161: the Sawer swung over a prone rifleman for 45 s, 15 identical misses, and nothing flagged it)
struct MissRun
{
    OLink<Object> by, target;
    std::string why;
    int n = 0;
};
static std::vector<MissRun> s_missRuns;

static void ForgetMissRuns(const Object* attacker)
{
    s_missRuns.erase(std::remove_if(s_missRuns.begin(), s_missRuns.end(),
                                    [&](const MissRun& r) { return !r.by.GetLink() || r.by.GetLink() == attacker; }),
                     s_missRuns.end());
}

void OnMeleeHit(Man* attacker, Object* target, const AmmoType* ammo, Vector3Par pos, bool coFPoints)
{
    ForgetMissRuns(attacker);
    if (DrawEnabled())
        DrawCross(pos, 0.25f, 0xff30ff30, 5);
    if (!On("melee"))
        return;
    Ev e("melee_hit");
    e.Obj("by", attacker).Obj("target", target).Str("ammo", ammo ? (const char*)ammo->GetName() : "");
    e.Vec("pos", pos);
    if (attacker && target)
    {
        Vector3 to = target->Position() - attacker->Position();
        e.Num("dist", sqrt(to.X() * to.X() + to.Z() * to.Z()));
        to[1] = 0;
        float ang = 0;
        if (to.SquareSize() > 1e-6f)
        {
            Vector3 d = attacker->Direction();
            d[1] = 0;
            if (d.SquareSize() > 1e-6f)
                ang = acos(std::clamp(to.Normalized() * d.Normalized(), -1.0f, 1.0f)) * (180.0f / 3.14159265f);
        }
        e.Num("angle", ang);
        e.Num("height", pos.Y() - target->Position().Y());
    }
    e.Bool("cof", coFPoints);
}

void OnMeleeNearMiss(Man* attacker, Object* target, const char* why)
{
    if (!On("melee"))
        return;
    {
        Ev e("melee_miss");
        e.Obj("by", attacker).Obj("target", target).Str("why", why);
    }
    if (!attacker || !target || target->IsDammageDestroyed())
        return; // a corpse beside the swing is no stalemate
    MissRun* run = nullptr;
    for (MissRun& r : s_missRuns)
        if (r.by.GetLink() == attacker && r.target.GetLink() == target)
            run = &r;
    if (!run)
    {
        s_missRuns.push_back(MissRun{});
        run = &s_missRuns.back();
        run->by = attacker;
        run->target = target;
    }
    if (run->why != why)
    {
        run->why = why;
        run->n = 0;
    }
    run->n++;
    if (run->n == 5 || (run->n > 5 && run->n % 10 == 0))
    {
        Ev e("melee_stuck");
        e.Obj("by", attacker).Obj("target", target).Str("why", why).Int("misses", run->n);
        if (DrawEnabled())
            DrawLabel(attacker->Position() + Vector3(0, 2.2f, 0), "MELEE STUCK", 0xff3030ff, 3);
    }
}

static bool s_traceFrames = false;
void SetFrameTrace(bool on)
{
    s_traceFrames = on;
}

void OnFrameEnd(float totalMs, const float* phaseMs, int phaseCount, int drawCalls, int landDrawCalls, int smallCulled,
                float viewDistance)
{
    State& s = S();
    if (!s.enabled)
        return;
    s.frame++;
    s.runFrames++;
    s.runSumMs += totalMs;
    s.runMaxMs = std::max(s.runMaxMs, totalMs);
    s.secFrames++;
    s.secSumMs += totalMs;
    s.secMaxMs = std::max(s.secMaxMs, totalMs);
    s.secDraws += drawCalls;
    s.secMs.push_back(totalMs);

    static const char* kNames[] = {"setup",    "drw:init", "drw:prep", "land:gnd", "land:obj", "drw:land",
                                   "drw:obj",  "drw:post", "hud",      "ai+veh",   "sound",    "swap"};
    // (24 Nov 2026, research list item 3 - a Tracy substitute) diag_trace {on}: EVERY frame with its CPU phases, for
    // perfetto_trace.py to lay beside the AI events (off by default: 60 lines a second)
    if (s_traceFrames)
    {
        std::string ph = "{";
        for (int i = 0; i < phaseCount && i < 12; i++)
        {
            if (i)
                ph += ',';
            AppendJsonString(ph, kNames[i]);
            ph += ':';
            AppendNum(ph, phaseMs[i], "%.3f");
        }
        ph += '}';
        Ev e("frame");
        e.Num("ms", totalMs).Raw("phases", ph.c_str()).Int("draws", drawCalls);
    }

    if (totalMs >= s.slowMs)
    {
        s.runSlow++;
        if (On("frame"))
        {
            std::string ph = "{";
            for (int i = 0; i < phaseCount && i < 12; i++)
            {
                if (i)
                    ph += ',';
                AppendJsonString(ph, kNames[i]);
                ph += ':';
                AppendNum(ph, phaseMs[i], "%.2f");
            }
            ph += '}';
            Ev e("frame_slow");
            e.Num("ms", totalMs).Raw("phases", ph.c_str()).Int("draws", drawCalls).Int("landDraws", landDrawCalls);
            e.Int("smallCulled", smallCulled).Num("vd", viewDistance);
            std::string loads = Internal::TakeLoads();
            if (loads.size() > 2)
                e.Raw("loads", loads.c_str());
        }
    }
    Internal::TakeLoads(); // not a slow frame: drop this frame's loads
    RewindRecord(); // (research item 4: the rewind recorder, 10 a second)
    Internal::Tick2(RealTime());
    Internal::VdFrame(totalMs, drawCalls, landDrawCalls);

    double now = RealTime();
    if (now - s.secStart >= 1.0)
    {
        if (On("perf") && s.secFrames > 0)
        {
            std::vector<float> v = s.secMs;
            std::sort(v.begin(), v.end());
            float p95 = v[std::min(v.size() - 1, (size_t)(v.size() * 0.95))];
            int units = 0, groups = 0;
            if (GWorld)
            {
                AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(),
                                       GWorld->GetGuerrilaCenter(), GWorld->GetCivilianCenter()};
                for (AICenter* c : centers)
                {
                    if (!c)
                        continue;
                    for (int g = 0; g < c->NGroups(); g++)
                    {
                        AIGroup* grp = c->GetGroup(g);
                        if (!grp)
                            continue;
                        groups++;
                        units += grp->NUnits();
                    }
                }
            }
            int shots = 0;
            for (const ShotTrack& t : GShots)
                if (t.raw && t.link.GetLink())
                    shots++;
            Ev e("perf");
            e.Num("fps", s.secFrames / (now - s.secStart)).Num("avg", s.secSumMs / s.secFrames).Num("max", s.secMaxMs);
            e.Num("p95", p95).Num("draws", (double)s.secDraws / s.secFrames).Num("vd", viewDistance);
            e.Int("vehicles", GWorld ? GWorld->NVehicles() : 0).Int("fast", GWorld ? GWorld->NFastVehicles() : 0);
            e.Int("units", units).Int("groups", groups).Int("shots", shots);
            e.Bool("paused", Paused());
        }
        s.secStart = now;
        s.secFrames = 0;
        s.secSumMs = 0;
        s.secMaxMs = 0;
        s.secDraws = 0;
        s.secMs.clear();
    }
}

void Mark(const char* text)
{
    if (!Enabled())
        return;
    Ev e("mark");
    e.Str("text", text);
}

// ================================================================================================
// damage bracket

struct DamageScope::Impl
{
    OLink<Object> target;
    OLink<EntityAI> owner;
    std::string ammo;
    Vector3 pos;
    float val, valRange;
    float before;
    std::vector<float> hits;
    float undeadBefore = -1;
};

namespace
{
int GDamageDepth = 0;

void SnapshotHits(Object* obj, std::vector<float>& out)
{
    out.clear();
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
        return;
    const HitPointList& list = ai->GetType()->GetHitPoints();
    for (int i = 0; i < list.Size(); i++)
        out.push_back(ai->GetHit(*list[i]));
}
} // namespace

DamageScope::DamageScope(Object* target, EntityAI* owner, const char* ammo, Vector3Par worldPos, float val,
                         float valRange)
    : _impl(nullptr)
{
    GDamageDepth++;
    if (GDamageDepth != 1 || !target || !(On("hit") || DrawEnabled()))
        return;
    _impl = new Impl;
    _impl->target = OLink<Object>(target);
    _impl->owner = OLink<EntityAI>(owner);
    _impl->ammo = ammo ? ammo : "";
    _impl->pos = worldPos;
    _impl->val = val;
    _impl->valRange = valRange;
    _impl->before = target->GetTotalDammage();
    SnapshotHits(target, _impl->hits);
#if OPDIAG_MALPRAVE_MONSTERS
    if (Man* m = dyn_cast<Man>(target))
        if (m->IsUndead())
            _impl->undeadBefore = m->DiagUndeadPool();
#endif
}

DamageScope::~DamageScope()
{
    GDamageDepth--;
    if (!_impl)
        return;
    Object* target = _impl->target.GetLink();
    if (target)
    {
        float after = target->GetTotalDammage();
        if (DrawEnabled() && after > _impl->before)
        {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.2f", after - _impl->before);
            DrawLabel(_impl->pos, buf, 0xff60c0ff, 4);
        }
        // (the camera's hit readout wants the hit with only the overlay on, as the scope is armed - not just with the
        // "hit" event logged; bug hunt 20 Nov 2026)
        if (On("hit") || DrawEnabled())
        {
            EntityAI* owner = _impl->owner.GetLink();
            std::string zones = "{";
            EntityAI* ai = dyn_cast<EntityAI>(target);
            if (ai)
            {
                const HitPointList& list = ai->GetType()->GetHitPoints();
                bool first = true;
                for (int i = 0; i < list.Size() && i < (int)_impl->hits.size(); i++)
                {
                    float d = ai->GetHit(*list[i]) - _impl->hits[i];
                    if (fabs(d) < 1e-4f)
                        continue;
                    if (!first)
                        zones += ',';
                    first = false;
                    AppendJsonString(zones, (const char*)ai->HitpointName(i));
                    zones += ':';
                    AppendNum(zones, d, "%.3f");
                }
            }
            zones += '}';
            if (On("hit"))
            {
                Ev e("hit");
                e.Obj("target", target).Obj("by", owner).Str("ammo", _impl->ammo.c_str());
                e.Bool("direct", _impl->valRange < 0).Vec("pos", _impl->pos);
                if (owner)
                    e.Num("dist", owner->Position().Distance(target->Position()));
                e.Num("val", _impl->val).Num("before", _impl->before).Num("after", after);
                e.Num("delta", after - _impl->before).Raw("zones", zones.c_str());
#if OPDIAG_MALPRAVE_MONSTERS
                if (_impl->undeadBefore >= 0)
                {
                    if (Man* m = dyn_cast<Man>(target))
                    {
                        std::string u = "{\"before\":";
                        AppendNum(u, _impl->undeadBefore, "%.1f");
                        u += ",\"after\":";
                        AppendNum(u, m->DiagUndeadPool(), "%.1f");
                        u += '}';
                        e.Raw("undead", u.c_str());
                    }
                }
#endif
                e.Bool("dead", target->IsDammageDestroyed());
            }
            // (diag_camera's hit readout) hit points lost: the undead pool's, else the damage share
            float lost = after - _impl->before;
#if OPDIAG_MALPRAVE_MONSTERS
            if (_impl->undeadBefore >= 0)
                if (Man* m = dyn_cast<Man>(target))
                    lost = _impl->undeadBefore - m->DiagUndeadPool();
#endif
            if (lost > 0)
                Internal::NoteHit(owner, target, _impl->ammo.c_str(), zones.c_str(), lost, target->IsDammageDestroyed());
        }
    }
    delete _impl;
}

// ================================================================================================
// watched units

bool Watching(const Object* obj)
{
    if (!obj || GWatched.empty())
        return false;
    for (const OLink<Object>& w : GWatched)
        if (w.GetLink() == obj)
            return true;
    return false;
}

void Watch(Object* obj, bool on)
{
    if (!obj)
        return;
    GWatched.erase(std::remove_if(GWatched.begin(), GWatched.end(),
                                  [obj](const OLink<Object>& w) { return !w.GetLink() || w.GetLink() == obj; }),
                   GWatched.end());
    if (on)
        GWatched.push_back(OLink<Object>(obj));
}

// ================================================================================================
// time control (Open Poseidon): the dev pause (DiagPause.hpp) is the pause; a step lets single fixed ticks
// through it. Open Malprave filters the frame's deltaT instead (FilterDeltaT); Poseidon's fixed-step loop needs this.

void Pause()
{
    S().stepTicks = 0;
    SetDiagPause(true);
    Mark("pause");
}

void Resume()
{
    S().stepTicks = 0;
    SetDiagPause(false);
    Mark("resume");
}

void Step(int ticks)
{
    State& s = S();
    SetDiagPause(true);
    s.stepTicks = std::max(0, ticks);
    if (Enabled())
    {
        Ev e("mark");
        e.Str("text", "step").Int("ticks", s.stepTicks);
    }
}

bool Paused()
{
    return DiagPauseActive();
}

bool BeginStepTick()
{
    State& s = S();
    if (s.stepTicks <= 0 || !DiagPauseActive())
        return false;
    s.stepTicks--;
    // straight to the flag, not SetDiagPause: that logs every toggle, and this is one tick
    g_diagPauseActive = false;
    return true;
}

void EndStepTick(bool stepped)
{
    if (stepped)
        g_diagPauseActive = true;
}

// ================================================================================================
// overlay store (drawing itself: OpDiagOverlay.cpp)

void DrawLine(Vector3Par a, Vector3Par b, uint32_t rgba, float ttlSec)
{
    PushDraw(DrawItem{0, a, b, 0, rgba, RealTime() + ttlSec, std::string()});
}

void DrawCross(Vector3Par p, float size, uint32_t rgba, float ttlSec)
{
    PushDraw(DrawItem{1, p, p, size, rgba, RealTime() + ttlSec, std::string()});
}

void DrawLabel(Vector3Par p, const char* text, uint32_t rgba, float ttlSec)
{
    PushDraw(DrawItem{2, p, p, 0, rgba, RealTime() + ttlSec, std::string(text ? text : "")});
}

// used by OpDiagOverlay.cpp
namespace Internal
{
void ForEachDrawItem(void (*fn)(int kind, Vector3Par a, Vector3Par b, float size, uint32_t rgba, const char* text,
                                void* ctx),
                     void* ctx)
{
    double now = RealTime();
    GDraw.erase(std::remove_if(GDraw.begin(), GDraw.end(), [now](const DrawItem& d) { return d.until < now; }),
                GDraw.end());
    for (const DrawItem& d : GDraw)
        fn(d.kind, d.a, d.b, d.size, d.rgba, d.text.c_str(), ctx);
}

void ForEachWatched(void (*fn)(Object* obj, void* ctx), void* ctx)
{
    for (const OLink<Object>& w : GWatched)
        if (Object* o = w.GetLink())
            fn(o, ctx);
}

std::vector<Object*> Watched()
{
    std::vector<Object*> out;
    for (const OLink<Object>& w : GWatched)
        if (Object* o = w.GetLink())
            out.push_back(o);
    return out;
}

double RealTimeNow()
{
    return RealTime();
}

double MissionTimeNow()
{
    return MissionTime();
}

long long FrameNo()
{
    return S().frame;
}

void Num(std::string& out, double v, const char* fmt)
{
    AppendNum(out, v, fmt);
}

void Vec(std::string& out, Vector3Par v)
{
    AppendVec(out, v);
}

std::string DirOut()
{
    return S().dir;
}

void AddDraw(int kind, Vector3Par a, Vector3Par b, float size, uint32_t rgba, float ttl, const char* text)
{
    PushDraw(DrawItem{kind, a, b, size, rgba, RealTime() + ttl, std::string(text ? text : "")});
}
} // namespace Internal

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
