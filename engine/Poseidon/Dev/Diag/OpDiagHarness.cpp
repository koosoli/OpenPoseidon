// OpDiag harness commands (Claude debug build). Registered on the game's harness server when the
// exe is a POSEIDON_DIAG build; they work with or without --diag (events need --diag).
//
//   diag_inspect  {unit}                 one unit/object: position, damage, hit zones, weapons,
//                                        animation, AI state, undead health ("unit" is SQF, e.g. "zd")
//   diag_groups   {side?}                every AI group: units alive, leader, spread, modes, stuck units
//   diag_near     {unit | pos:[x,y], r}  objects within r m (default 15): class, shape, type, damage,
//                                        geometry LODs present, distance
//   diag_geometry {unit, draw?}          an object's LODs and convex components (geometry, fire, view),
//                                        drawn as boxes in the 3D overlay when draw=true
//   diag_perf     {}                     frame time stats of the last 256 frames, per phase, + counters
//   diag_pause    {}  diag_resume {}  diag_step {frames, dt}   freeze / advance the mission clock
//   diag_watch    {unit, on}             label the unit in the overlay and log its animation changes
//   diag_mark     {text}                 put a marker line into events.jsonl
//   diag_draw     {on}                   overlay on/off at run time
//   diag_config_check {}                 (OpDiag9: + undead classes: zone names, 0 = armour (info), stagger keys,
//                                        death / pain / melee moves in the unit's own moves class; spawned units:
//                                        every zone has a Hitpoints LOD selection)
//   diag_config_check {}                 config problems: meleeHit ammo, meleeMoves, missing sound /
//                                        .lip files for melee ammo, UndeadSounds and CfgSounds
//
// Compiled only with POSEIDON_DIAG=1 (see OpDiag.hpp).

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>

#if POSEIDON_DIAG

// GameStateExtCommon.hpp first: the harness headers pull in windows.h, whose GetObject macro
// (GetObjectA) would rename the SQF helper GetObject() declared there. #undef again after all
// includes so the call below uses the real name too (as HarnessBuiltins.cpp / World.cpp do).
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/Dev/Diag/FrameProfiler.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#if OPDIAG_MALPRAVE_MONSTERS
#include <Poseidon/World/Entities/Weapons/Melee.hpp>
#endif
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Evaluator/express.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

#ifdef GetObject
#undef GetObject
#endif

namespace Poseidon::Dev::OpDiag
{
namespace
{
// ---- tiny JSON object builder (responses are {"ok":true,...}) -----------------------------------
struct J
{
    std::string s;
    bool first = true;
    J() { s = "{"; }
    void K(const char* k)
    {
        if (!first)
            s += ',';
        first = false;
        AppendJsonString(s, k);
        s += ':';
    }
    J& Str(const char* k, const char* v)
    {
        K(k);
        AppendJsonString(s, v ? v : "");
        return *this;
    }
    J& Num(const char* k, double v, const char* fmt = "%.4g")
    {
        K(k);
        if (!std::isfinite(v))
            s += "null";
        else
        {
            char b[64];
            std::snprintf(b, sizeof(b), fmt, v);
            s += b;
        }
        return *this;
    }
    J& Int(const char* k, long long v)
    {
        K(k);
        s += std::to_string(v);
        return *this;
    }
    J& Bool(const char* k, bool v)
    {
        K(k);
        s += v ? "true" : "false";
        return *this;
    }
    J& Vec(const char* k, Vector3Par v)
    {
        char b[96];
        std::snprintf(b, sizeof(b), "[%.2f,%.2f,%.2f]", v.X(), v.Z(), v.Y());
        K(k);
        s += b;
        return *this;
    }
    J& Raw(const char* k, const std::string& json)
    {
        K(k);
        s += json.empty() ? "null" : json;
        return *this;
    }
    std::string Done()
    {
        s += '}';
        return s;
    }
};

std::string Ok(J& j)
{
    j.Bool("ok", true);
    return j.Done() + "\n";
}

GameVarSpace s_diagScope;

//! evaluate SQF to an object ("zd", "player", "nearestObject [...]")
Object* EvalObject(const char* code, std::string& err)
{
    if (!code || !code[0])
    {
        err = "unit required";
        return nullptr;
    }
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs)
    {
        err = "no game state";
        return nullptr;
    }
    gs->BeginContext(&s_diagScope);
    GameValue v = gs->Evaluate(code);
    gs->EndContext();
    Object* obj = GetObject(v);
    if (!obj)
        err = std::string("'") + code + "' is not an object";
    return obj;
}

bool GetPosArg(cJSON* root, Vector3& pos)
{
    cJSON* p = cJSON_GetObjectItemCaseSensitive(root, "pos");
    if (!p || !cJSON_IsArray(p) || cJSON_GetArraySize(p) < 2)
        return false;
    float x = (float)cJSON_GetArrayItem(p, 0)->valuedouble;
    float z = (float)cJSON_GetArrayItem(p, 1)->valuedouble;
    float y = GLandscape ? GLandscape->SurfaceY(x, z) : 0;
    pos = Vector3(x, y, z);
    return true;
}

double GetNum(cJSON* root, const char* field, double def)
{
    cJSON* it = cJSON_GetObjectItemCaseSensitive(root, field);
    return (it && cJSON_IsNumber(it)) ? it->valuedouble : def;
}

std::string ClassOf(const Object* obj)
{
    const Entity* ent = dyn_cast<Entity>(const_cast<Object*>(obj));
    if (ent && ent->GetNonAIType())
        return std::string((const char*)ent->GetNonAIType()->GetName());
    return std::string();
}

std::string ShapeOf(const Object* obj)
{
    return obj && obj->GetShape() ? std::string(obj->GetShape()->Name()) : std::string();
}

float DirDeg(Vector3Par d)
{
    float a = atan2(d.X(), d.Z()) * (180.0f / 3.14159265f);
    return a < 0 ? a + 360 : a;
}

// ---- inspect -------------------------------------------------------------------------------------
std::string InspectEntity(Object* obj)
{
    J j;
    j.Str("name", ObjName(obj).c_str()).Str("cls", ClassOf(obj).c_str()).Str("shape", ShapeOf(obj).c_str());
    j.Vec("pos", obj->Position()).Num("dir", DirDeg(obj->Direction()), "%.1f");
    j.Num("damage", obj->GetTotalDammage(), "%.3f").Bool("destroyed", obj->IsDammageDestroyed());
    if (Entity* ent = dyn_cast<Entity>(obj))
        j.Num("speed", ent->Speed().Size(), "%.2f");
    j.Bool("watched", Watching(obj));
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (ai)
    {
        j.Int("side", (int)ai->GetTargetSide());
        // hit zones
        std::string zones = "{";
        const HitPointList& list = ai->GetType()->GetHitPoints();
        for (int i = 0; i < list.Size(); i++)
        {
            if (i)
                zones += ',';
            AppendJsonString(zones, (const char*)ai->HitpointName(i));
            char b[32];
            std::snprintf(b, sizeof(b), ":%.3f", ai->GetHit(*list[i]));
            zones += b;
        }
        zones += '}';
        j.Raw("zones", zones);
        // weapons, selected muzzle, magazines
        std::string w = "[";
        for (int i = 0; i < ai->NWeaponSystems(); i++)
        {
            const WeaponType* wt = ai->GetWeaponSystem(i);
            if (!wt)
                continue;
            if (w.size() > 1)
                w += ',';
            AppendJsonString(w, (const char*)wt->GetName());
        }
        w += ']';
        j.Raw("weapons", w);
        int sel = ai->SelectedWeapon();
        if (sel >= 0 && sel < ai->NMagazineSlots())
        {
            const MagazineSlot& slot = ai->GetMagazineSlot(sel);
            J s;
            s.Str("weapon", slot._weapon ? (const char*)slot._weapon->GetName() : "");
            s.Str("muzzle", slot._muzzle ? (const char*)slot._muzzle->GetName() : "");
            s.Bool("magazine", slot._magazine != nullptr);
            if (slot._magazine)
                s.Int("ammo", slot._magazine->_ammo);
            s.Bool("loaded", ai->GetWeaponLoaded(sel));
            j.Raw("selected", s.Done());
        }
        j.Int("magazines", ai->NMagazines());
        Target* tgt = ai->GetFireTarget();
        if (tgt && tgt->idExact)
            j.Str("fireTarget", ObjName(tgt->idExact).c_str());
        // brain
        AIUnit* unit = ai->CommanderUnit();
        if (unit)
        {
            J b;
            AIGroup* grp = unit->GetGroup();
            b.Str("group", grp ? grp->GetName() : "");
            b.Bool("groupLeader", unit->IsGroupLeader());
            b.Int("state", (int)unit->GetState()).Int("life", (int)unit->GetLifeState());
            b.Int("combatMode", (int)unit->GetCombatMode()).Int("semaphore", (int)unit->GetSemaphore());
            b.Int("planning", (int)unit->GetPlanningMode()).Int("mode", (int)unit->GetMode());
            j.Raw("brain", b.Done());
        }
    }
    if (Man* man = dyn_cast<Man>(obj))
    {
        std::string m;
        man->DiagInspect(m);
        j.Raw("man", m);
    }
    return Ok(j);
}

// ---- groups --------------------------------------------------------------------------------------
std::string Groups(cJSON* root)
{
    int onlySide = (int)GetNum(root, "side", -1);
    std::string arr = "[";
    int total = 0;
    AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(), GWorld->GetGuerrilaCenter(),
                           GWorld->GetCivilianCenter()};
    for (AICenter* c : centers)
    {
        if (!c)
            continue;
        if (onlySide >= 0 && (int)c->GetSide() != onlySide)
            continue;
        for (int g = 0; g < c->NGroups(); g++)
        {
            AIGroup* grp = c->GetGroup(g);
            if (!grp)
                continue;
            AIUnit* leader = grp->Leader();
            Vector3 lp = leader ? leader->Position() : VZero;
            int n = 0, alive = 0, still = 0;
            float spreadSum = 0, spreadMax = 0;
            for (int i = 0; i < MAX_UNITS_PER_GROUP; i++)
            {
                AIUnit* u = grp->UnitWithID(i + 1);
                if (!u)
                    continue;
                n++;
                EntityAI* v = u->GetVehicle();
                if (!v || v->IsDammageDestroyed())
                    continue;
                alive++;
                float d = v->Position().Distance(lp);
                spreadSum += d;
                spreadMax = std::max(spreadMax, d);
                Entity* ent = dyn_cast<Entity>(v);
                if (ent && ent->Speed().Size() < 0.2f)
                    still++;
            }
            J j;
            j.Str("name", grp->GetName()).Int("side", (int)c->GetSide()).Int("units", n).Int("alive", alive);
            j.Str("leader", leader && leader->GetVehicle() ? ObjName(leader->GetVehicle()).c_str() : "");
            j.Vec("leaderPos", lp).Num("spreadAvg", alive ? spreadSum / alive : 0, "%.1f");
            j.Num("spreadMax", spreadMax, "%.1f").Int("still", still);
            j.Int("formation", grp->MainSubgroup() ? (int)grp->MainSubgroup()->GetFormation() : -1).Int("semaphore", (int)grp->GetSemaphore());
            j.Int("combatMinor", (int)grp->GetCombatModeMinor());
            // AI cost: one group thinks per frame per side, so with many groups each one waits longer
            double lastT = 0, avgMs = 0;
            int thinks = 0;
            if (GroupThinkInfo(grp, lastT, avgMs, thinks))
                j.Num("thinkAge", Internal::MissionTimeNow() - lastT, "%.2f").Num("thinkMs", avgMs, "%.3f").Int("thinks", thinks);
            if (arr.size() > 1)
                arr += ',';
            arr += j.Done();
            total++;
        }
    }
    arr += ']';
    J r;
    r.Int("count", total).Raw("groups", arr);
    return Ok(r);
}

// ---- near / geometry -------------------------------------------------------------------------------
std::string LodInfo(const LODShape* shape)
{
    J l;
    if (!shape)
        return "null";
    l.Str("name", shape->Name()).Int("lods", shape->NLevels());
    l.Bool("geometry", shape->GeometryLevel() != nullptr).Bool("fire", shape->FireGeometryLevel() != nullptr);
    l.Bool("view", shape->ViewGeometryLevel() != nullptr).Bool("landContact", shape->LandContactLevel() != nullptr);
    l.Bool("memory", shape->MemoryLevel() != nullptr).Bool("hitpoints", shape->HitpointsLevel() != nullptr);
    l.Num("boundingSphere", shape->BoundingSphere(), "%.2f").Num("geometrySphere", shape->GeometrySphere(), "%.2f");
    l.Vec("min", shape->Min()).Vec("max", shape->Max());
    return l.Done();
}

std::string Near(cJSON* root)
{
    Vector3 pos;
    std::string err;
    const char* unit = HarnessProtocol::GetString(root, "unit");
    Object* center = nullptr;
    if (unit && unit[0])
    {
        center = EvalObject(unit, err);
        if (!center)
            return HarnessProtocol::ErrorResponse(err.c_str());
        pos = center->Position();
    }
    else if (!GetPosArg(root, pos))
        return HarnessProtocol::ErrorResponse("diag_near needs unit or pos:[x,y]");
    float r = (float)GetNum(root, "r", 15);
    struct Item
    {
        Object* obj;
        float dist;
    };
    std::vector<Item> items;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, r);
    for (int x = xMin; x <= xMax; x++)
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                Object* o = list[i];
                if (!o || o == center)
                    continue;
                float d = o->Position().Distance(pos);
                if (d <= r + o->GetRadius())
                    items.push_back({o, d});
            }
        }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.dist < b.dist; });
    std::string arr = "[";
    int n = 0;
    for (const Item& it : items)
    {
        if (n >= 200)
            break;
        J j;
        j.Str("name", ObjName(it.obj).c_str()).Str("cls", ClassOf(it.obj).c_str()).Str("shape", ShapeOf(it.obj).c_str());
        j.Int("type", (int)it.obj->GetType()).Bool("static", it.obj->Static());
        j.Vec("pos", it.obj->Position()).Num("dist", it.dist, "%.2f").Num("radius", it.obj->GetRadius(), "%.2f");
        j.Num("damage", it.obj->GetTotalDammage(), "%.3f").Int("destruct", (int)it.obj->GetDestructType());
        const LODShape* sh = it.obj->GetShape();
        j.Bool("geometry", sh && sh->GeometryLevel()).Bool("fire", sh && sh->FireGeometryLevel());
        j.Bool("view", sh && sh->ViewGeometryLevel());
        if (arr.size() > 1)
            arr += ',';
        arr += j.Done();
        n++;
    }
    arr += ']';
    J r2;
    r2.Vec("pos", pos).Num("r", r).Int("count", (long long)items.size()).Raw("objects", arr);
    return Ok(r2);
}

void DrawBox(const Object* obj, Vector3Par mn, Vector3Par mx, uint32_t rgba, float ttl)
{
    Vector3 c[8];
    for (int i = 0; i < 8; i++)
        c[i] = obj->PositionModelToWorld(
            Vector3((i & 1) ? mx.X() : mn.X(), (i & 2) ? mx.Y() : mn.Y(), (i & 4) ? mx.Z() : mn.Z()));
    static const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                                 {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    for (auto& k : e)
        DrawLine(c[k[0]], c[k[1]], rgba, ttl);
}

std::string Components(const Object* obj, const ConvexComponents& cc, uint32_t rgba, bool draw, float ttl)
{
    std::string arr = "[";
    for (int i = 0; i < cc.Size(); i++)
    {
        const ConvexComponent* c = cc[i];
        if (!c)
            continue;
        if (draw)
            DrawBox(obj, c->Min(), c->Max(), rgba, ttl);
        if (i >= 64)
            continue;
        J j;
        j.Vec("min", c->Min()).Vec("max", c->Max());
        if (arr.size() > 1)
            arr += ',';
        arr += j.Done();
    }
    arr += ']';
    return arr;
}

std::string Geometry(cJSON* root)
{
    std::string err;
    Object* obj = EvalObject(HarnessProtocol::GetString(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    const LODShape* sh = obj->GetShape();
    if (!sh)
        return HarnessProtocol::ErrorResponse("object has no shape");
    bool draw = HarnessProtocol::GetBool(root, "draw", false) && DrawEnabled();
    float ttl = (float)GetNum(root, "ttl", 30);
    J j;
    j.Str("name", ObjName(obj).c_str()).Raw("lod", LodInfo(sh));
    j.Raw("geometry", Components(obj, sh->GetGeomComponents(), 0xff40ffff, draw, ttl));   // cyan
    j.Raw("fire", Components(obj, sh->GetFireComponents(), 0xffff40ff, draw, ttl));       // magenta
    j.Raw("view", Components(obj, sh->GetViewComponents(), 0x40a0ffff, draw, ttl));       // blue
    if (draw)
        DrawBox(obj, sh->Min(), sh->Max(), 0xffffffff, ttl);
    return Ok(j);
}

// ---- perf ----------------------------------------------------------------------------------------------
std::string Perf()
{
    FrameProfiler& perf = GFrameProfiler();
    J j;
    FrameProfiler::PhaseStats t = perf.TotalStats();
    j.Int("frames", perf.FrameCount()).Num("fps", perf.AvgFps(), "%.1f");
    j.Num("avgMs", t.avgMs, "%.2f").Num("p95Ms", t.p95Ms, "%.2f").Num("maxMs", t.maxMs, "%.2f");
    j.Num("drawCalls", perf.AvgDrawCalls(), "%.0f");
    std::string ph = "{";
    for (int p = 0; p < FrameProfiler::PhaseCount; p++)
    {
        FrameProfiler::PhaseStats s = perf.Stats(static_cast<FrameProfiler::Phase>(p));
        if (p)
            ph += ',';
        AppendJsonString(ph, FrameProfiler::PhaseName(p));
        char b[96];
        std::snprintf(b, sizeof(b), ":[%.2f,%.2f,%.2f]", s.avgMs, s.p95Ms, s.maxMs);
        ph += b;
    }
    ph += '}';
    j.Raw("phases", ph); // [avg, p95, max] ms
    if (GWorld)
    {
        j.Num("viewDistance", GWorld->GetScene()->GetFogMaxRange(), "%.0f");
        j.Int("vehicles", GWorld->NVehicles()).Int("fast", GWorld->NFastVehicles());
        j.Int("animals", GWorld->NAnimals()).Int("buildings", GWorld->NBuildings());
        j.Num("accTime", GWorld->GetAcceleratedTime(), "%.2f");
    }
    j.Bool("paused", Paused());
    return Ok(j);
}

// ---- config check ----------------------------------------------------------------------------------------
struct Report
{
    std::string arr = "[";
    int n = 0;
    void Add(const char* kind, const std::string& where, const std::string& what)
    {
        if (n < 500)
        {
            J j;
            j.Str("kind", kind).Str("where", where.c_str()).Str("what", what.c_str());
            if (arr.size() > 1)
                arr += ',';
            arr += j.Done();
        }
        n++;
    }
};

// resolve like the engine does (GetValue(SoundPars) -> GetSoundName): no leading slash -> "sound\\"
// prefix, no extension -> ".wss"
std::string SoundPath(const RString& name)
{
    if (!name || !name[0])
        return std::string();
    RString full = GetSoundName(name);
    return std::string((const char*)full);
}

bool FileThere(const std::string& path)
{
    return !path.empty() && QIFStreamB::FileExist(path.c_str());
}

void CheckSoundArray(Report& rep, const ParamEntry& cls, const char* key, const std::string& where)
{
    const ParamEntry* e = cls.FindEntry(key);
    if (!e || !e->IsArray() || e->GetSize() < 1)
        return;
    // {"file", vol, freq} or {{"file", vol, freq}, ...}
    if ((*e)[0].IsArrayValue())
    {
        for (int i = 0; i < e->GetSize(); i++)
        {
            const IParamArrayValue& item = (*e)[i];
            if (!item.IsArrayValue() || item.GetItemCount() < 1)
                continue;
            RString f = item[0];
            std::string p = SoundPath(f);
            if (!p.empty() && !FileThere(p))
                rep.Add("sound", where + " " + key, p);
        }
    }
    else
    {
        RString f = (*e)[0];
        std::string p = SoundPath(f);
        if (!p.empty() && !FileThere(p))
            rep.Add("sound", where + " " + key, p);
    }
}

std::string ConfigCheck()
{
    Report rep;
    int checkedMoves = 0, checkedWeapons = 0, checkedUnits = 0, checkedAmmo = 0;
    // CfgMoves*: meleeHit[] ammo must be simulation=shotMelee.  Besides the stock three, every moves class
    // a unit names (moves = "CfgMovesX") is checked: an addon's own one held a dead ammo name for a whole
    // night's work and nothing reported it, because the Suitors' moves class was not on this list.
    std::vector<std::string> moveClasses = {"CfgMovesMC", "CfgMovesMCSwim", "CfgMoves"};
    if (const ParamEntry* vc = Pars.FindEntry("CfgVehicles"))
        for (int i = 0; i < vc->GetEntryCount(); i++)
        {
            const ParamEntry& u = vc->GetEntry(i);
            const ParamEntry* mv = u.IsClass() ? u.FindEntry("moves") : nullptr;
            if (!mv)
                continue;
            std::string name = (const char*)RStringB(*mv);
            if (!name.empty() && std::find(moveClasses.begin(), moveClasses.end(), name) == moveClasses.end())
                moveClasses.push_back(name);
        }
    for (const std::string& mvName : moveClasses)
    {
        const char* mv = mvName.c_str();
        const ParamEntry* cfg = Pars.FindEntry(mv);
        const ParamEntry* states = cfg ? cfg->FindEntry("States") : nullptr;
        if (!states)
            continue;
        for (int i = 0; i < states->GetEntryCount(); i++)
        {
            const ParamEntry& st = states->GetEntry(i);
            if (!st.IsClass())
                continue;
            const ParamEntry* hit = st.FindEntry("meleeHit");
            if (!hit)
                continue;
            checkedMoves++;
            std::string where = std::string(mv) + "/" + (const char*)st.GetName();
            if (hit->GetSize() % 3 != 0)
                rep.Add("meleeHit", where, "not triples {beg, end, \"ammo\"}");
            for (int k = 2; k < hit->GetSize(); k += 3)
            {
                RStringB ammo = (*hit)[k];
                if (stricmp(ammo, "this") == 0)
                    continue; // the attacker's own weapon says what the swing does (Melee.cpp)
                const ParamEntry* a = Pars.FindEntry("CfgAmmo") ? Pars.FindEntry("CfgAmmo")->FindEntry(ammo) : nullptr;
                if (!a)
                    rep.Add("meleeHit", where, std::string("ammo not in CfgAmmo: ") + (const char*)ammo);
                else
                {
                    const ParamEntry* sim = a->FindEntry("simulation");
                    RStringB simName = sim ? RStringB(*sim) : RStringB("");
                    if (stricmp(simName, "shotMelee") != 0)
                        rep.Add("meleeHit", where,
                                std::string("ammo ") + (const char*)ammo + " is simulation=" + (const char*)simName);
                }
            }
        }
    }
    // OpDiag9: the moves classes units name (moves = "CfgMovesX"): a melee move found in any of them is not reported
    std::vector<const ParamEntry*> unitMoveStates;
    if (const ParamEntry* vc = Pars.FindEntry("CfgVehicles"))
    {
        std::set<std::string> names;
        for (int i = 0; i < vc->GetEntryCount(); i++)
        {
            const ParamEntry& v = vc->GetEntry(i);
            const ParamEntry* mvn = v.IsClass() ? v.FindEntry("moves") : nullptr;
            if (!mvn)
                continue;
            std::string n = (const char*)RStringB(*mvn);
            if (!names.insert(n).second)
                continue;
            const ParamEntry* mc = Pars.FindEntry(n.c_str());
            if (const ParamEntry* st = mc ? mc->FindEntry("States") : nullptr)
                unitMoveStates.push_back(st);
        }
    }
    // CfgWeapons meleeMoves[] / meleeMovesLow[] must be moves in CfgMovesMC (or in a unit's own moves class)
    const ParamEntry* weapons = Pars.FindEntry("CfgWeapons");
    const ParamEntry* mcStates =
        Pars.FindEntry("CfgMovesMC") ? Pars.FindEntry("CfgMovesMC")->FindEntry("States") : nullptr;
    if (weapons)
        for (int i = 0; i < weapons->GetEntryCount(); i++)
        {
            const ParamEntry& w = weapons->GetEntry(i);
            if (!w.IsClass())
                continue;
            static const char* kKeys[] = {"meleeMoves", "meleeMovesLow"};
            for (const char* key : kKeys)
            {
                const ParamEntry* mm = w.FindEntry(key);
                if (!mm || !mm->IsArray())
                    continue;
                checkedWeapons++;
                for (int k = 0; k < mm->GetSize(); k++)
                {
                    RStringB mv = (*mm)[k];
                    bool elsewhere = false; // OpDiag9: CoF weapons use their unit's own moves class (checked below)
                    for (const ParamEntry* st : unitMoveStates)
                        elsewhere |= st->FindEntry(mv) != nullptr;
                    if ((!mcStates || !mcStates->FindEntry(mv)) && !elsewhere)
                        rep.Add("meleeMoves", std::string("CfgWeapons/") + (const char*)w.GetName() + " " + key,
                                std::string("no move ") + (const char*)mv + " in CfgMovesMC");
                }
            }
        }
    // CfgAmmo shotMelee sounds
    const ParamEntry* ammoCfg = Pars.FindEntry("CfgAmmo");
    if (ammoCfg)
        for (int i = 0; i < ammoCfg->GetEntryCount(); i++)
        {
            const ParamEntry& a = ammoCfg->GetEntry(i);
            if (!a.IsClass())
                continue;
            const ParamEntry* sim = a.FindEntry("simulation");
            if (!sim || stricmp(RStringB(*sim), "shotMelee") != 0)
                continue;
            checkedAmmo++;
            std::string where = std::string("CfgAmmo/") + (const char*)a.GetName();
            CheckSoundArray(rep, a, "meleeSwingSound", where);
            CheckSoundArray(rep, a, "meleeMissSound", where);
            static const char* kHits[] = {"hitMan1", "hitMan2", "hitMan3", "hitWall", "hitArmor1", "hitGround1"};
            for (const char* h : kHits)
                CheckSoundArray(rep, a, h, where);
        }
    // CfgVehicles UndeadSounds files + .lip
    const ParamEntry* veh = Pars.FindEntry("CfgVehicles");
    if (veh)
        for (int i = 0; i < veh->GetEntryCount(); i++)
        {
            const ParamEntry& v = veh->GetEntry(i);
            if (!v.IsClass())
                continue;
            const ParamEntry* us = v.FindEntry("UndeadSounds");
            if (!us || !us->IsClass())
                continue;
            checkedUnits++;
            std::string where = std::string("CfgVehicles/") + (const char*)v.GetName() + "/UndeadSounds";
            static const char* kEv[] = {"alert", "idle", "pain", "death", "attack", "loop", "loopStart", "loopIdle"};
            for (const char* ev : kEv)
                CheckSoundArray(rep, *us, ev, where);
        }
    // OpDiag9: undead unit classes - zone names, zero multipliers (armour), stagger keys, death / pain moves and their
    // weapons' meleeMoves[] / meleeMovesLow[] checked against the unit's OWN moves class (CoF units don't use CfgMovesMC)
    int checkedUndead = 0, infos = 0;
    std::string infoArr = "[";
    auto info = [&](const std::string& where, const std::string& what)
    {
        infos++;
        if (infos > 200)
            return;
        J j;
        j.Str("where", where.c_str()).Str("what", what.c_str());
        if (infoArr.size() > 1)
            infoArr += ',';
        infoArr += j.Done();
    };
    if (veh)
        for (int i = 0; i < veh->GetEntryCount(); i++)
        {
            const ParamEntry& v = veh->GetEntry(i);
            if (!v.IsClass())
                continue;
            const ParamEntry* ud = v.FindEntry("undead");
            if (!ud || (int)(*ud) == 0)
                continue;
            checkedUndead++;
            const std::string where = std::string("CfgVehicles/") + (const char*)v.GetName();
            const ParamEntry* mvName = v.FindEntry("moves");
            const ParamEntry* mvCfg = mvName ? Pars.FindEntry(RStringB(*mvName)) : nullptr;
            const ParamEntry* mvStates = mvCfg ? mvCfg->FindEntry("States") : nullptr;
            auto hasMove = [&](const char* m) { return mvStates && mvStates->FindEntry(m); };
            std::set<std::string> zones = {"hlava", "telo", "ruce", "nohy"};
            if (const ParamEntry* uz = v.FindEntry("undeadZones"); uz && uz->IsArray())
                for (int k = 0; k < uz->GetSize(); k++)
                {
                    std::string z = (const char*)RStringB((*uz)[k]);
                    std::transform(z.begin(), z.end(), z.begin(), ::tolower);
                    zones.insert(z);
                }
            std::set<std::string> listed;
            if (const ParamEntry* zm = v.FindEntry("undeadZoneMult"); zm && zm->IsArray())
                for (int k = 0; k < zm->GetSize(); k++)
                {
                    if (!(*zm)[k].IsTextValue())
                        continue;
                    std::string z = (const char*)RStringB((*zm)[k]);
                    std::transform(z.begin(), z.end(), z.begin(), ::tolower);
                    listed.insert(z);
                    float w = 1;
                    if (k + 1 < zm->GetSize() && !(*zm)[k + 1].IsTextValue())
                        w = (*zm)[k + 1].GetFloat();
                    if (!zones.count(z))
                        rep.Add("undeadZoneMult", where, "zone " + z + " is not hlava/telo/ruce/nohy or in undeadZones[]");
                    if (w == 0)
                        info(where, "zone " + z + " multiplier 0 = armour (kept since cofSawer2; before job 162 it was dropped)");
                    else if (w < 0)
                        rep.Add("undeadZoneMult", where, "zone " + z + " has a negative multiplier");
                }
            if (const ParamEntry* sm = v.FindEntry("staggerMeter"); sm && (float)(*sm) > 0)
            {
                const ParamEntry* smv = v.FindEntry("staggerMove");
                if (!smv)
                    rep.Add("stagger", where, "staggerMeter without staggerMove");
                else if (!hasMove(RStringB(*smv)))
                    rep.Add("stagger", where, std::string("staggerMove ") + (const char*)RStringB(*smv) + " not in its moves class");
                const ParamEntry* wz = v.FindEntry("staggerWeakZone");
                std::string z = wz ? (const char*)RStringB(*wz) : "";
                std::transform(z.begin(), z.end(), z.begin(), ::tolower);
                if (z.empty())
                    rep.Add("stagger", where, "staggerMeter without staggerWeakZone (nothing could hurt him while kneeling)");
                else if (!zones.count(z))
                    rep.Add("stagger", where, "staggerWeakZone " + z + " is not a zone (undeadZones[])");
            }
            static const char* kLists[] = {"deathMoves", "deathMovesHead", "deathMovesForward", "deathMovesBackward", "painMoves"};
            for (const char* key : kLists)
                if (const ParamEntry* l = v.FindEntry(key); l && l->IsArray())
                    for (int k = 0; k < l->GetSize(); k++)
                        if ((*l)[k].IsTextValue() && !hasMove(RStringB((*l)[k])))
                            rep.Add(key, where, std::string("no move ") + (const char*)RStringB((*l)[k]) + " in its moves class");
            if (const ParamEntry* ws = v.FindEntry("weapons"); ws && ws->IsArray() && weapons)
                for (int k = 0; k < ws->GetSize(); k++)
                {
                    const ParamEntry* w = weapons->FindEntry(RStringB((*ws)[k]));
                    if (!w)
                        continue;
                    static const char* kKeys2[] = {"meleeMoves", "meleeMovesLow"};
                    for (const char* key : kKeys2)
                        if (const ParamEntry* mm = w->FindEntry(key); mm && mm->IsArray())
                            for (int m = 0; m < mm->GetSize(); m++)
                                if (!hasMove(RStringB((*mm)[m])))
                                    rep.Add(key, where + " weapon " + (const char*)w->GetName(),
                                            std::string("no move ") + (const char*)RStringB((*mm)[m]) + " in its moves class");
                }
        }
    // OpDiag9: spawned undead units - every undeadZoneMult zone must exist in the model's Hitpoints LOD
    int checkedInstances = 0;
#if OPDIAG_MALPRAVE_MONSTERS
    if (GWorld)
    {
        std::set<const ManType*> seen;
        for (int i = 0; i < GWorld->NVehicles(); i++)
        {
            Man* m = dyn_cast<Man>(GWorld->GetVehicle(i));
            if (!m || !m->Type()->_undead || seen.count(m->Type()))
                continue;
            seen.insert(m->Type());
            checkedInstances++;
            Shape* hs = m->GetShape() ? m->GetShape()->HitpointsLevel() : nullptr;
            const std::string where = std::string("unit ") + ObjName(m) + " (" + (const char*)m->Type()->GetName() + ")";
            if (!hs)
            {
                rep.Add("model", where, "no Hitpoints LOD");
                continue;
            }
            for (int z = 0; z < m->Type()->_zoneNames.Size(); z++)
                if (hs->FindNamedSel(m->Type()->_zoneNames[z]) < 0)
                    rep.Add("model", where, std::string("zone ") + (const char*)m->Type()->_zoneNames[z] +
                                                " has no selection in the Hitpoints LOD");
        }
    }
#endif
    infoArr += ']';
    // CfgSounds files
    const ParamEntry* snd = Pars.FindEntry("CfgSounds");
    int checkedSounds = 0;
    if (snd)
        for (int i = 0; i < snd->GetEntryCount(); i++)
        {
            const ParamEntry& s = snd->GetEntry(i);
            if (!s.IsClass())
                continue;
            checkedSounds++;
            CheckSoundArray(rep, s, "sound", std::string("CfgSounds/") + (const char*)s.GetName());
        }
    rep.arr += ']';
    J j;
    j.Int("problems", rep.n).Raw("list", rep.arr);
    j.Int("meleeMoves", checkedMoves).Int("meleeWeapons", checkedWeapons).Int("meleeAmmo", checkedAmmo);
    j.Int("undeadUnits", checkedUnits).Int("cfgSounds", checkedSounds);
    j.Int("undeadClasses", checkedUndead).Int("undeadInstances", checkedInstances).Int("infos", infos).Raw("info", infoArr);
    return Ok(j);
}

} // namespace

// ================================================================================================
void RegisterHarness(HarnessServer& hs)
{
    using HarnessProtocol::ErrorResponse;
    using HarnessProtocol::GetString;

    RegisterHarness2(hs); // round 2 commands (OpDiagHarness2.cpp)
    RegisterHarness7(hs); // OpDiag7 commands (OpDiag7.cpp)
    RegisterHarness9(hs); // OpDiag9 commands (OpDiag9.cpp)
    RegisterHarnessSkeleton(hs); // live skeleton, bend / twist (OpDiagSkeleton.cpp)
    hs.RegisterCommand({"diag_inspect", "OpDiag: one unit/object's full state", {{"unit", "string", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           std::string err;
                           Object* obj = EvalObject(GetString(root, "unit"), err);
                           return obj ? InspectEntity(obj) : ErrorResponse(err.c_str());
                       });
    hs.RegisterCommand({"diag_groups", "OpDiag: every AI group, spread and modes", {{"side", "int", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       { return GWorld ? Groups(root) : ErrorResponse("no world"); });
    hs.RegisterCommand({"diag_near",
                        "OpDiag: objects near a unit or position",
                        {{"unit", "string", false}, {"pos", "array", false}, {"r", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       { return GLandscape ? Near(root) : ErrorResponse("no landscape"); });
    hs.RegisterCommand({"diag_geometry",
                        "OpDiag: an object's LODs and convex components (drawn with draw=true)",
                        {{"unit", "string", true}, {"draw", "bool", false}, {"ttl", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return Geometry(root); });
    hs.RegisterCommand({"diag_perf", "OpDiag: frame time stats (last 256 frames) and counters", {}},
                       [](const std::string&, cJSON*) -> std::string { return Perf(); });
    hs.RegisterCommand({"diag_pause", "OpDiag: freeze the mission clock", {}},
                       [](const std::string&, cJSON*) -> std::string
                       {
                           Pause();
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_resume", "OpDiag: run the mission clock again", {}},
                       [](const std::string&, cJSON*) -> std::string
                       {
                           Resume();
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_step",
                        "OpDiag: run N fixed simulation ticks (one per frame), then stay paused",
                        {{"ticks", "int", false}, {"frames", "int", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           Step(HarnessProtocol::GetInt(root, "ticks", HarnessProtocol::GetInt(root, "frames", 1)));
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_watch",
                        "OpDiag: label a unit in the overlay and log its animation changes",
                        {{"unit", "string", true}, {"on", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           std::string err;
                           Object* obj = EvalObject(GetString(root, "unit"), err);
                           if (!obj)
                               return ErrorResponse(err.c_str());
                           Watch(obj, HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_mark", "OpDiag: marker line in events.jsonl", {{"text", "string", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           Mark(GetString(root, "text"));
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_draw", "OpDiag: 3D overlay on/off", {{"on", "bool", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetDraw(HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_mission", "OpDiag: triggers (area by state, condition) and waypoint chains drawn in 3D (needs diag_draw)", {{"on", "bool", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetMissionOverlay(HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    // (24 Nov 2026, debug idea 7) the engine-side event log (OpDiagEvents.cpp)
    hs.RegisterCommand({"diag_events",
                        "OpDiag: every unit's script events (Fired, Hit, Dammaged, Killed, GetIn/Out, AnimChanged, "
                        "Impact...) to events.jsonl as \"eh\", no handlers needed; kinds \"\" = all but AnimChanged, "
                        "\"all\", or \"Fired,Hit,...\"",
                        {{"on", "bool", true}, {"kinds", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetEntityEvents(HarnessProtocol::GetBool(root, "on", true), GetString(root, "kinds"));
                           return HarnessProtocol::OkResponse();
                       });
    // (24 Nov 2026, debug ideas 8 / 9 / 12) hit zones, damage materials, script profiler
    hs.RegisterCommand({"diag_hitzones",
                        "OpDiag: watched units' hit zones drawn (Hitpoints LOD points as dots, green -> red by that "
                        "zone's damage, label zone/armour/damage, flashing 2 s after a hit); needs diag_draw",
                        {{"on", "bool", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetHitZoneOverlay(HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    hs.RegisterCommand({"diag_dmgmat",
                        "OpDiag: faces with a damage material (-materialNN) drawn in a colour per hit point, "
                        "darker/redder with its damage - which faces belong to which damage class",
                        {{"on", "bool", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetDamageMaterialView(HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    RegisterHarnessScriptProfile(hs);
    // (24 Nov 2026, research list items 3 / 4) the frame trace for perfetto_trace.py; the rewind recorder
    hs.RegisterCommand({"diag_trace",
                        "OpDiag: a \"frame\" event every frame with its CPU phases (setup, land, draw, ai+veh, "
                        "sound, swap...) - perfetto_trace.py lays them beside the AI events; off by default",
                        {{"on", "bool", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetFrameTrace(HarnessProtocol::GetBool(root, "on", true));
                           return HarnessProtocol::OkResponse();
                       });
    RegisterHarnessRewind(hs);
    hs.RegisterCommand({"diag_config_check", "OpDiag: broken melee / undead / sound references in config", {}},
                       [](const std::string&, cJSON*) -> std::string { return ConfigCheck(); });
    hs.RegisterEvent({"diag_ready", "OpDiag build: diag_* commands available", {}});
}

} // namespace Poseidon::Dev::OpDiag

// ================================================================================================
// Man members used by the inspector and the overlay (declared in SoldierOld.hpp under POSEIDON_DIAG)
namespace Poseidon
{
std::string Man::DiagMoveName() const
{
    RStringB n = Type()->GetMoveName(_primaryMove.id);
    return std::string((const char*)n);
}

void Man::DiagInspect(std::string& out) const
{
    using namespace Dev::OpDiag;
    char b[128];
    out = "{\"move\":";
    AppendJsonString(out, DiagMoveName().c_str());
    std::snprintf(b, sizeof(b), ",\"time\":%.3f,\"factor\":%.3f", _primaryTime, _primaryFactor);
    out += b;
    out += ",\"secondary\":";
    AppendJsonString(out, (const char*)Type()->GetMoveName(_secondaryMove.id));
    out += ",\"external\":";
    AppendJsonString(out, _externalMove.id != MoveIdNone ? (const char*)Type()->GetMoveName(_externalMove.id) : "");
    std::snprintf(b, sizeof(b), ",\"queue\":%d,\"down\":%s,\"unitPos\":%d", _queueMove.Size(), IsDown() ? "true" : "false",
                  (int)_unitPos);
    out += b;
#if OPDIAG_MALPRAVE_MONSTERS
    // the chase, which decides whether a monster closes and whether it swings.  Only "direct" chasing
    // swings, and "direct" needs the target seen, near and not behind cover - so when one of these stands
    // over a man without striking, this is what says why, and nothing else showed it.
    if (_chase.active || _chase.slot >= 0)
    {
        std::snprintf(b, sizeof(b),
                      ",\"chase\":{\"active\":%s,\"direct\":%s,\"seen\":%s,\"blocked\":%s,\"slot\":%d,"
                      "\"fireDist\":%.2f,\"stopDist\":%.2f,\"forceFire\":%d}",
                      _chase.active ? "true" : "false", _chase.direct ? "true" : "false",
                      _chase.seen ? "true" : "false", _chase.blocked ? "true" : "false", _chase.slot,
                      _chase.fireDist, _chase.stopDist, _forceFireWeapon);
        out += b;
    }
    if (IsUndead())
    {
        const ManType* t = Type();
        std::snprintf(b, sizeof(b), ",\"undead\":{\"hp\":%.1f,\"health\":%.1f,\"hitScale\":%.3f", _undeadPool,
                      t->_health, t->_undeadHitScale);
        out += b;
        // OpDiag9: the zone table as the engine LOADED it (job 161: entries with multiplier 0 had been dropped)
        out += ",\"zones\":[";
        for (int i = 0; i < t->_zoneNames.Size(); i++)
        {
            std::snprintf(b, sizeof(b), "%s[", i ? "," : "");
            out += b;
            AppendJsonString(out, (const char*)t->_zoneNames[i]);
            std::snprintf(b, sizeof(b), ",%.3g]", t->_zoneMults[i]);
            out += b;
        }
        out += ']';
        // the Hitpoints LOD selections the model really has (what UndeadHitZone can return)
        out += ",\"hitZones\":[";
        int noSel = 0, k = 0;
        if (Shape* hs = GetShape() ? GetShape()->HitpointsLevel() : nullptr)
        {
            const HitPointList& hp = t->GetHitPoints();
            for (int i = 0; i < hp.Size(); i++)
            {
                const int sel = hp[i]->GetSelection();
                if (sel < 0)
                {
                    noSel++;
                    continue;
                }
                if (k++)
                    out += ',';
                AppendJsonString(out, (const char*)hs->NamedSel(sel).GetName());
            }
        }
        std::snprintf(b, sizeof(b), "],\"hitPointsWithoutSelection\":%d", noSel);
        out += b;
        if (t->_staggerMeter > 0)
        {
            std::snprintf(b, sizeof(b), ",\"stagger\":{\"meter\":%.1f,\"fill\":%.1f,\"kneeling\":%s,\"weakZone\":",
                          t->_staggerMeter, _staggerFill, IsStaggered() ? "true" : "false");
            out += b;
            AppendJsonString(out, (const char*)t->_staggerWeakZone);
            out += ",\"move\":";
            AppendJsonString(out, (const char*)t->_staggerMove);
            out += '}';
        }
        out += '}';
    }
    std::snprintf(b, sizeof(b), ",\"melee\":{\"move\":%d,\"done\":%d,\"open\":%d}", (int)_melee.moveId,
                  _melee.windowsDone, _melee.windowsOpen);
    out += b;
#endif
    out += '}';
}
} // namespace Poseidon

#endif // POSEIDON_DIAG
