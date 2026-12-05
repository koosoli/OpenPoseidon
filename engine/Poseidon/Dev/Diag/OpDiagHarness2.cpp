// OpDiag round 2 harness commands (OpDiag2.patch). Registered by RegisterHarness (OpDiagHarness.cpp).
//
//   diag_render   {unit}                  was the object drawn: last frame and LOD (watched objects only),
//                                         distance and angle from the camera, LOD count
//   diag_model    {unit | path}           model report: LODs (resolution, faces, points, sections), named
//                                         selections, memory points, proxies, textures (missing ones flagged),
//                                         hit zones, skeleton bones with no selection, warnings
//   diag_skeleton {unit, draw?, ttl?}     bone and memory point positions of the current pose (world),
//                                         drawn as crosses + names in the overlay
//   diag_anim     {unit}                  current animation: move, RTM file, keyframes, step, speed, blend
//   diag_pose     {unit, move, time}      put the unit into a move at a fixed time (0..1) and pause the world
//                                         (pose contact sheets: pose, screenshot, next time, ...)
//   diag_kill     {unit, move?}           kill the unit (setDammage 1), optionally forcing a death move;
//                                         the corpse is followed (moves logged, "corpse" event after 6 s)
//   diag_hitzone  {unit, zone, damage?, from?, ammo?}  cofSawer1: a direct hit (as a bullet) at a point of a
//                                         Hitpoints LOD zone (cofSawer2: the zone's point nearest its centre that
//                                         resolves to the zone) of the unit's current pose (hlava, telo, ruce, nohy, or
//                                         an undeadZones[] name such as trny / pila / oko); the unit is watched, so
//                                         the "hitzone" / "stagger" events show what the engine made of it
//   diag_movecheck {cfg?}                 animation config check of CfgMoves* classes: RTM files exist,
//                                         connectTo / interpolateTo / actions point to existing moves,
//                                         death moves terminal, meleeHit windows, unreachable moves
//   diag_scripts  {}                      running SQS scripts: name, current line and its statement
//   diag_vdsweep  {from, to, step, hold?} view distance sweep (fps/draws per step as "vdsweep" events);
//   diag_vdsweep_result {}                progress and results so far
//   diag_stuck    {sec}                   seconds without moving before a "stuck" event
//
// Compiled only with POSEIDON_DIAG=1 (see OpDiag.hpp).

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>

#if POSEIDON_DIAG

// GameStateExtCommon.hpp first: the harness headers pull in windows.h (GetObject -> GetObjectA)
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Simulation/Animation/RtAnimation.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Rendering/Draw/SpecLods.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Game/Scripting/Scripts.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Evaluator/express.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifdef GetObject
#undef GetObject
#endif

namespace Poseidon
{
const char* LevelName(float resolution);
}

namespace Poseidon::Dev::OpDiag
{
namespace
{
using namespace Internal;

struct J
{
    std::string s = "{";
    bool first = true;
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
        Internal::Num(s, v, fmt);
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
        K(k);
        Internal::Vec(s, v);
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

std::string JS(const char* v)
{
    std::string o;
    AppendJsonString(o, v ? v : "");
    return o;
}

GameVarSpace s_diag2Scope;

Object* Eval2(const char* code, std::string& err)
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
    gs->BeginContext(&s_diag2Scope);
    GameValue v = gs->Evaluate(code);
    gs->EndContext();
    Object* obj = GetObject(v);
    if (!obj)
        err = std::string("'") + code + "' is not an object";
    return obj;
}

void Exec2(const std::string& code)
{
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs)
        return;
    gs->BeginContext(&s_diag2Scope);
    gs->Execute(code.c_str());
    gs->EndContext();
}

double NumArg(cJSON* root, const char* key, double def)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v && cJSON_IsNumber(v) ? v->valuedouble : def;
}

bool BoolArg(cJSON* root, const char* key, bool def)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!v)
        return def;
    if (cJSON_IsBool(v))
        return cJSON_IsTrue(v);
    if (cJSON_IsNumber(v))
        return v->valuedouble != 0;
    return def;
}

const char* StrArg(cJSON* root, const char* key)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v && cJSON_IsString(v) ? v->valuestring : nullptr;
}

// ---- render ------------------------------------------------------------------------------------------
std::string Render(cJSON* root)
{
    std::string err;
    Object* obj = Eval2(StrArg(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    J j;
    j.Str("name", ObjName(obj).c_str()).Bool("watched", Watching(obj));
    long long frame = 0;
    int lod = 0;
    if (LastDrawn(obj, frame, lod))
    {
        j.Int("lastDrawnFrame", frame).Int("framesAgo", FrameNo() - frame).Int("lod", lod);
        LODShape* sh = obj->GetShape();
        if (sh && lod >= 0 && lod < sh->NLevels())
            j.Str("lodName", LevelName(sh->Resolution(lod))).Int("lodFaces", sh->Level(lod) ? sh->Level(lod)->NFaces() : 0);
        else
            j.Str("lodName", "invisible");
    }
    else
        j.Raw("lastDrawnFrame", "null").Str("note", Watching(obj) ? "not drawn since it was watched"
                                                                   : "watch it first (diag_watch) to record draws");
    j.Int("frame", FrameNo()).Bool("invisibleFlag", obj->Invisible());
    if (GScene && GScene->GetCamera())
    {
        const Camera* cam = GScene->GetCamera();
        Vector3 to = obj->Position() - cam->Position();
        float d = to.Size();
        j.Num("camDist", d);
        if (d > 1e-3f)
            j.Num("camAngle", acos(std::clamp(to.Normalized() * cam->Direction(), -1.0f, 1.0f)) * (180.0f / 3.14159265f));
        j.Num("viewDistance", GScene->GetFogMaxRange());
    }
    if (LODShape* sh = obj->GetShape())
        j.Str("shape", sh->Name()).Int("lods", sh->NLevels());
    return Ok(j);
}

// ---- model report ------------------------------------------------------------------------------------
std::string ModelReport(LODShape* sh, Man* man)
{
    J j;
    std::string warn = "[";
    auto W = [&](const std::string& w)
    {
        if (warn.size() > 1)
            warn += ',';
        warn += JS(w.c_str());
    };
    j.Str("shape", sh->Name()).Int("lods", sh->NLevels());
    j.Num("boundingSphere", sh->BoundingSphere(), "%.2f");
    j.Vec("min", sh->Min()).Vec("max", sh->Max());
    std::string lods = "[";
    std::set<std::string> texSeen;
    std::string tex = "[";
    int missingTex = 0;
    bool hasGeo = false, hasMem = false, hasFire = false, hasView = false, hasHit = false, hasLand = false;
    for (int l = 0; l < sh->NLevels(); l++)
    {
        Shape* s = sh->Level(l);
        if (!s)
            continue;
        float res = sh->Resolution(l);
        const char* ln = LevelName(res);
        std::string lname = ln ? ln : "?";
        if (lname == "geometry")
            hasGeo = true;
        if (lname == "memory")
            hasMem = true;
        if (lname.find("fire") != std::string::npos)
            hasFire = true;
        if (lname.find("view") != std::string::npos && lname.find("Geom") != std::string::npos)
            hasView = true;
        if (lname.find("hitpoints") != std::string::npos || lname.find("HitPoints") != std::string::npos)
            hasHit = true;
        if (lname == "landContact")
            hasLand = true;
        J L;
        L.Int("i", l).Str("name", lname.c_str()).Num("res", res, "%.4g").Int("faces", s->NFaces());
        L.Int("points", s->NPos()).Int("selections", s->NNamedSel()).Int("proxies", s->NProxies());
        L.Int("textures", s->NTextures());
        if (lods.size() > 1)
            lods += ',';
        lods += L.Done();
        for (int t = 0; t < s->NTextures(); t++)
        {
            Texture* tx = s->GetTexture(t);
            if (!tx)
                continue;
            std::string n = tx->Name();
            if (n.empty() || !texSeen.insert(n).second)
                continue;
            bool there = QIFStreamB::FileExist(n.c_str());
            if (!there)
                missingTex++;
            if (tex.size() > 1)
                tex += ',';
            tex += "{\"file\":" + JS(n.c_str()) + ",\"exists\":" + (there ? "true" : "false") + "}";
        }
    }
    lods += ']';
    tex += ']';
    j.Raw("lodList", lods).Raw("textures", tex).Int("missingTextures", missingTex);
    if (missingTex)
        W(std::to_string(missingTex) + " texture file(s) not found");
    if (!hasGeo)
        W("no geometry LOD: no collision, bullets pass through");
    if (!hasMem)
        W("no memory LOD: no eye/weapon/proxy points");
    if (!hasFire)
        W("no fire geometry LOD (the geometry LOD is used for hits)");
    if (!hasLand && man == nullptr)
        W("no landContact LOD");
    (void)hasView;
    (void)hasHit;

    // named selections of LOD 0 and memory points
    Shape* lod0 = sh->NLevels() > 0 ? sh->Level(0) : nullptr;
    if (lod0)
    {
        std::string sel = "[";
        std::string prox = "[";
        for (int i = 0; i < lod0->NNamedSel(); i++)
        {
            const NamedSelection& ns = lod0->NamedSel(i);
            std::string n = ns.Name();
            if (n.rfind("proxy:", 0) == 0)
            {
                if (prox.size() > 1)
                    prox += ',';
                prox += JS(n.c_str());
                continue;
            }
            if (sel.size() > 1)
                sel += ',';
            sel += "[" + JS(n.c_str()) + "," + std::to_string(ns.Size()) + "]";
        }
        sel += ']';
        prox += ']';
        j.Raw("selections", sel).Raw("proxies", prox);
    }
    if (Shape* mem = sh->MemoryLevel())
    {
        std::string mp = "[";
        for (int i = 0; i < mem->NNamedSel(); i++)
        {
            if (mp.size() > 1)
                mp += ',';
            mp += JS(mem->NamedSel(i).Name());
        }
        mp += ']';
        j.Raw("memoryPoints", mp);
    }
    if (Shape* hit = sh->HitpointsLevel())
    {
        std::string hp = "[";
        for (int i = 0; i < hit->NNamedSel(); i++)
        {
            if (hp.size() > 1)
                hp += ',';
            hp += JS(hit->NamedSel(i).Name());
        }
        hp += ']';
        j.Raw("hitpointSelections", hp);
    }
    if (man)
    {
        // what the Man code and the config need from this model
        const ManType* type = man->Type();
        const Skeleton* sk = type->MotionType::GetSkeleton();
        std::string miss = "[";
        int nMiss = 0;
        if (sk && lod0)
        {
            for (int i = 0; i < sk->NBones(); i++)
            {
                RStringB b = sk->GetBone(i);
                if (lod0->FindNamedSel(b) >= 0)
                    continue;
                if (nMiss++ < 80)
                {
                    if (miss.size() > 1)
                        miss += ',';
                    miss += JS((const char*)b);
                }
            }
            j.Str("skeleton", (const char*)sk->GetName()).Int("bones", sk->NBones());
        }
        miss += ']';
        j.Int("bonesWithoutSelection", nMiss).Raw("frozenBones", miss);
        if (nMiss)
            W(std::to_string(nMiss) + " skeleton bone(s) have no named selection in LOD 0 (never animate)");
        static const char* kManBones[] = {"zbran", "roura", "lruka", "pruka", "hlava"};
        for (const char* b : kManBones)
            if (lod0 && lod0->FindNamedSel(b) < 0)
                W(std::string("Man code looks for selection '") + b + "' (weapon/hand/head); missing");
        // hit zones in the config vs selections in the hitpoints / fire LOD
        const HitPointList& list = type->GetHitPoints();
        std::string zones = "[";
        for (int i = 0; i < list.Size(); i++)
        {
            if (zones.size() > 1)
                zones += ',';
            zones += JS((const char*)man->HitpointName(i));
        }
        zones += ']';
        j.Raw("hitZones", zones);
    }
    warn += ']';
    j.Raw("warnings", warn);
    return Ok(j);
}

std::string Model(cJSON* root)
{
    const char* path = StrArg(root, "path");
    if (path && path[0])
    {
        Ref<LODShapeWithShadow> sh = Shapes.New(GetShapeName(path), false, true);
        if (!sh || sh->NLevels() == 0)
            return HarnessProtocol::ErrorResponse((std::string("cannot load model ") + path).c_str());
        return ModelReport(sh, nullptr);
    }
    std::string err;
    Object* obj = Eval2(StrArg(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    if (!obj->GetShape())
        return HarnessProtocol::ErrorResponse("object has no shape");
    return ModelReport(obj->GetShape(), dyn_cast<Man>(obj));
}

// ---- skeleton ------------------------------------------------------------------------------------------
//! the vertex of a selection with the highest weight, nearest the selection centre
int PickVertex(const Shape* s, const NamedSelection& ns)
{
    if (ns.Size() <= 0)
        return -1;
    Vector3 c = VZero;
    for (int i = 0; i < ns.Size(); i++)
        c += s->Pos(ns[i]);
    c *= 1.0f / ns.Size();
    int best = -1;
    float bestScore = 1e30f;
    for (int i = 0; i < ns.Size(); i++)
    {
        float score = s->Pos(ns[i]).Distance2(c) + (255 - ns.Weight(i)) * 0.01f;
        if (score < bestScore)
        {
            bestScore = score;
            best = ns[i];
        }
    }
    return best;
}

std::string SkeletonCmd(cJSON* root)
{
    std::string err;
    Object* obj = Eval2(StrArg(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    Man* man = dyn_cast<Man>(obj);
    if (!man)
        return HarnessProtocol::ErrorResponse("not a Man");
    bool draw = BoolArg(root, "draw", true) && DrawEnabled();
    float ttl = (float)NumArg(root, "ttl", 5);
    LODShape* sh = obj->GetShape();
    Shape* lod0 = sh && sh->NLevels() ? sh->Level(0) : nullptr;
    const Skeleton* sk = man->Type()->MotionType::GetSkeleton();
    if (!lod0 || !sk)
        return HarnessProtocol::ErrorResponse("no LOD 0 or skeleton");
    std::string bones = "[";
    std::map<std::string, Vector3> at; // (19 Nov 2026: joint places for the stick figure drawn below)
    for (int i = 0; i < sk->NBones(); i++)
    {
        RStringB b = sk->GetBone(i);
        int si = lod0->FindNamedSel(b);
        if (si < 0)
            continue;
        int v = PickVertex(lod0, lod0->NamedSel(si));
        if (v < 0)
            continue;
        Vector3 w = obj->PositionModelToWorld(man->AnimatePoint(0, v));
        at[(const char*)b] = w;
        if (bones.size() > 1)
            bones += ',';
        bones += "[" + JS((const char*)b) + ",";
        Internal::Vec(bones, w);
        bones += ']';
        if (draw)
        {
            AddDraw(1, w, w, 0.04f, 0x40ff40ff, ttl, nullptr);
            AddDraw(2, w, w, 0, 0xa0ffa0ff, ttl, (const char*)b);
        }
    }
    bones += ']';
    // (19 Nov 2026, Dec: "Use the skeleton diag view we had when doing zombies") a stick figure: the CWA soldier's
    // limbs as lines between their joints (green), so a pose reads at a glance in a picture - a raised fist, a hand off
    // the rifle, a twisted spine. Bones a model lacks are skipped.
    if (draw)
    {
        static const char* kLinks[][2] = {
            {"hlava", "krk"}, {"krk", "hrudnik"}, {"hrudnik", "zebra"}, {"zebra", "bricho"},
            {"krk", "prameno"}, {"prameno", "pbiceps"}, {"pbiceps", "ploket"}, {"ploket", "pruka"},
            {"krk", "lrameno"}, {"lrameno", "lbiceps"}, {"lbiceps", "lloket"}, {"lloket", "lruka"},
            {"bricho", "pzadek"}, {"pzadek", "pstehno"}, {"pstehno", "pholen"}, {"pholen", "pchodidlo"},
            {"pchodidlo", "pprsty"}, {"bricho", "lzadek"}, {"lzadek", "lstehno"}, {"lstehno", "lholen"},
            {"lholen", "lchodidlo"}, {"lchodidlo", "lprsty"}};
        for (auto& l : kLinks)
        {
            auto a = at.find(l[0]), c = at.find(l[1]);
            if (a != at.end() && c != at.end())
                AddDraw(0, a->second, c->second, 0, 0x40ff40ff, ttl, nullptr);
        }
    }
    std::string mem = "[";
    int memLevel = sh->FindMemoryLevel();
    if (Shape* ms = sh->MemoryLevel())
    {
        for (int i = 0; i < ms->NNamedSel(); i++)
        {
            const NamedSelection& ns = ms->NamedSel(i);
            if (ns.Size() <= 0)
                continue;
            Vector3 w = obj->PositionModelToWorld(man->AnimatePoint(memLevel, ns[0]));
            if (mem.size() > 1)
                mem += ',';
            mem += "[" + JS(ns.Name()) + ",";
            Internal::Vec(mem, w);
            mem += ']';
            // (19 Nov 2026) a proxy's selection is a triangle that places AND turns what it carries (the weapon in
            // the hands): all its points, as "<name>#1", "#2" - the rifle's direction in a pose (animation checks)
            if (strnicmp(ns.Name(), "proxy:", 6) == 0)
            {
                Vector3 wp[3] = {w, w, w};
                for (int k = 1; k < ns.Size() && k < 3; k++)
                {
                    const Vector3 wk = obj->PositionModelToWorld(man->AnimatePoint(memLevel, ns[k]));
                    wp[k] = wk;
                    mem += ",[" + JS((std::string(ns.Name()) + "#" + std::to_string(k)).c_str()) + ",";
                    Internal::Vec(mem, wk);
                    mem += ']';
                }
                // (19 Nov 2026) the weapon's barrel: the proxy triangle lies across it (one edge sideways, one up), so
                // the barrel runs along the triangle's normal - drawn yellow 0.7 m each way through the proxy's origin
                if (draw && ns.Size() >= 3)
                {
                    Vector3 side = wp[2] - wp[0], up = wp[1] - wp[0];
                    Vector3 n = side.CrossProduct(up);
                    if (n.SquareSize() > 1e-8f)
                    {
                        n.Normalize();
                        AddDraw(0, wp[0] - n * 0.7f, wp[0] + n * 0.7f, 0, 0xffe040ff, ttl, nullptr);
                    }
                }
            }
            if (draw)
            {
                AddDraw(1, w, w, 0.03f, 0x40a0ffff, ttl, nullptr);
                AddDraw(2, w, w, 0, 0x80c0ffff, ttl, (std::string("m:") + ns.Name()).c_str());
            }
        }
    }
    mem += ']';
    J j;
    j.Str("name", ObjName(obj).c_str()).Str("move", man->DiagMoveName().c_str());
    j.Raw("bones", bones).Raw("memory", mem);
    return Ok(j);
}

// ---- anim / pose / kill ----------------------------------------------------------------------------------
std::string AnimCmd(cJSON* root)
{
    std::string err;
    Object* obj = Eval2(StrArg(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    Man* man = dyn_cast<Man>(obj);
    if (!man)
        return HarnessProtocol::ErrorResponse("not a Man");
    std::string info;
    man->DiagAnimInfo(info);
    J j;
    j.Str("name", ObjName(obj).c_str()).Raw("anim", info);
    return Ok(j);
}

std::string PoseCmd(cJSON* root)
{
    std::string err;
    Object* obj = Eval2(StrArg(root, "unit"), err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    Man* man = dyn_cast<Man>(obj);
    if (!man)
        return HarnessProtocol::ErrorResponse("not a Man");
    const char* move = StrArg(root, "move");
    float t = (float)NumArg(root, "time", 0);
    if (!man->DiagSetPose(move ? move : "", t))
        return HarnessProtocol::ErrorResponse("unknown move");
    if (BoolArg(root, "pause", true))
        Pause();
    J j;
    j.Str("name", ObjName(obj).c_str()).Str("move", man->DiagMoveName().c_str()).Num("time", t);
    return Ok(j);
}

std::string KillCmd(cJSON* root)
{
    std::string err;
    const char* unit = StrArg(root, "unit");
    Object* obj = Eval2(unit, err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    Watch(obj, true);
    Exec2(std::string(unit) + " setDammage 1");
    const char* move = StrArg(root, "move");
    J j;
    j.Str("name", ObjName(obj).c_str()).Bool("dead", obj->IsDammageDestroyed());
    if (move && move[0])
    {
        if (Man* man = dyn_cast<Man>(obj))
        {
            man->SwitchMove(RStringB(move));
            j.Str("move", man->DiagMoveName().c_str());
        }
    }
    return Ok(j);
}


// cofSawer1: shoot one hit zone (Hitpoints LOD named selection, animated to the current pose) with a direct hit
std::string HitZoneCmd(cJSON* root)
{
#if !OPDIAG_MALPRAVE_MONSTERS
    return HarnessProtocol::ErrorResponse("diag_hitzone needs Open Malprave's hit zones (OPDIAG_MALPRAVE_MONSTERS)");
#else
    std::string err;
    const char* unit = StrArg(root, "unit");
    Object* obj = Eval2(unit, err);
    if (!obj)
        return HarnessProtocol::ErrorResponse(err.c_str());
    Man* man = dyn_cast<Man>(obj);
    if (!man)
        return HarnessProtocol::ErrorResponse("not a Man");
    const char* zone = StrArg(root, "zone");
    if (!zone || !zone[0])
        return HarnessProtocol::ErrorResponse("zone missing");
    LODShape* sh = obj->GetShape();
    Shape* hs = sh ? sh->HitpointsLevel() : nullptr;
    if (!hs)
        return HarnessProtocol::ErrorResponse("no Hitpoints LOD");
    int si = hs->FindNamedSel(zone);
    if (si < 0 || hs->NamedSel(si).Size() <= 0)
        return HarnessProtocol::ErrorResponse("no such zone in the Hitpoints LOD");
    const NamedSelection& sel = hs->NamedSel(si);
    const int level = sh->FindHitpoints();
    float cx = 0, cy = 0, cz = 0;
    for (int j = 0; j < sel.Size(); j++)
    {
        const Vector3 p = man->AnimatePoint(level, sel[j]);
        cx += p.X(), cy += p.Y(), cz += p.Z();
    }
    const Vector3 mid(cx / sel.Size(), cy / sel.Size(), cz / sel.Size());
    // cofSawer2: a zone made of several parts (the Faster's four limb spikes) has its centre somewhere else (job 161:
    // "trny" resolved to "nohy"), so aim at the zone's own point nearest that centre which the engine resolves to it
    Vector3 c = mid;
    float best = FLT_MAX;
    for (int j = 0; j < sel.Size(); j++)
    {
        const Vector3 p = man->AnimatePoint(level, sel[j]);
        const float d = p.Distance2(mid);
        if (d < best && stricmp((const char*)man->DiagHitZone(p), zone) == 0)
        {
            best = d;
            c = p;
        }
    }
    EntityAI* owner = nullptr;
    if (const char* from = StrArg(root, "from"); from && from[0])
    {
        std::string e2;
        owner = dyn_cast<EntityAI>(Eval2(from, e2));
    }
    const float dmg = (float)NumArg(root, "damage", 10);   // raw hit points (the ammo "hit" value)
    const char* ammo = StrArg(root, "ammo");
    Watch(obj, true);
    const float before = man->GetRawTotalDammage();
    const RStringB resolved = man->DiagHitZone(c);
    man->DoDammage(owner, c, dmg / floatMax(obj->GetArmor(), 1e-3f), -0.1f, RString(ammo && ammo[0] ? ammo : "BulletSingleW"));
    J j;
    j.Str("name", ObjName(obj).c_str()).Str("zone", zone).Str("resolved", (const char*)resolved).Vec("pos", obj->PositionModelToWorld(c))
        .Num("damage", dmg).Num("before", before).Num("after", man->GetRawTotalDammage())
        .Bool("dead", obj->IsDammageDestroyed()).Bool("staggered", man->IsStaggered());
    return Ok(j);
#endif
}

// ---- move config check ------------------------------------------------------------------------------------
bool IsMoveKeyWithStates(const ParamEntry& cls)
{
    return cls.IsClass() && cls.FindEntry("States") && cls.FindEntry("States")->IsClass();
}

void CheckMoves(const ParamEntry& cfg, std::string& out, int& problems, int& moves, int& files)
{
    const ParamEntry& states = cfg >> "States";
    std::set<std::string> names;
    for (int i = 0; i < states.GetEntryCount(); i++)
        if (states.GetEntry(i).IsClass())
        {
            std::string n = (const char*)states.GetEntry(i).GetName();
            std::transform(n.begin(), n.end(), n.begin(), ::tolower);
            names.insert(n);
        }
    auto has = [&](const char* n)
    {
        std::string s = n ? n : "";
        std::transform(s.begin(), s.end(), s.begin(), ::tolower);
        return names.count(s) > 0;
    };
    auto add = [&](const char* kind, const std::string& where, const std::string& what)
    {
        if (std::strncmp(kind, "info", 4) != 0)
            problems++; // "info-..." notes are listed but do not count as problems
        if (out.size() > 800000)
            return;
        if (out.size() > 1)
            out += ',';
        out += "{\"kind\":" + JS(kind) + ",\"where\":" + JS(where.c_str()) + ",\"what\":" + JS(what.c_str()) + "}";
    };
    std::string cfgName = (const char*)cfg.GetName();
    // edges for reachability
    std::map<std::string, std::vector<std::string>> edges;
    std::set<std::string> roots;
    std::set<std::string> dieMoves;
    std::set<std::string> fileChecked;
    for (int i = 0; i < states.GetEntryCount(); i++)
    {
        const ParamEntry& st = states.GetEntry(i);
        if (!st.IsClass())
            continue;
        moves++;
        std::string n = (const char*)st.GetName();
        std::string ln = n;
        std::transform(ln.begin(), ln.end(), ln.begin(), ::tolower);
        std::string where = cfgName + "/" + n;
        if (const ParamEntry* f = st.FindEntry("file"))
        {
            RString file = *f;
            if (file.GetLength() > 0)
            {
                RString full = GetAnimationName(file);
                if (fileChecked.insert((const char*)full).second)
                {
                    files++;
                    if (!QIFStreamB::FileExist(full))
                        add("rtm", where, std::string("animation file not found: ") + (const char*)full);
                }
            }
        }
        static const char* kLinks[] = {"connectTo", "interpolateTo", "connectFrom"};
        for (const char* key : kLinks)
        {
            const ParamEntry* a = st.FindEntry(key);
            if (!a || !a->IsArray())
                continue;
            for (int k = 0; k + 1 < a->GetSize() + 1; k += 2)
            {
                if (k >= a->GetSize())
                    break;
                RString to = (*a)[k];
                if (to.GetLength() == 0)
                    continue;
                if (!has(to))
                    add("link", where + " " + key, std::string("no move ") + (const char*)to);
                else if (std::string(key) != "connectFrom")
                {
                    std::string lt = (const char*)to;
                    std::transform(lt.begin(), lt.end(), lt.begin(), ::tolower);
                    edges[ln].push_back(lt);
                }
            }
        }
        if (const ParamEntry* mh = st.FindEntry("meleeHit"))
        {
            if (mh->IsArray())
                for (int k = 0; k + 1 < mh->GetSize(); k += 3)
                {
                    float b = (*mh)[k].GetFloat(), e = (*mh)[k + 1].GetFloat();
                    if (b < 0 || e > 1.0001f || e < b)
                        add("meleeHit", where, "window {" + std::to_string(b) + ", " + std::to_string(e) +
                                                   "} not inside 0..1 or reversed");
                }
        }
        if (const ParamEntry* sp = st.FindEntry("speed"))
            if ((float)(*sp) == 0 && !(st.FindEntry("looped") && (int)(*st.FindEntry("looped")) == 0))
                add("speed", where, "speed = 0 (the move never advances)");
    }
    // actions: every text value must name a move
    if (const ParamEntry* actions = cfg.FindEntry("Actions"))
    {
        for (int i = 0; i < actions->GetEntryCount(); i++)
        {
            const ParamEntry& map = actions->GetEntry(i);
            if (!map.IsClass())
                continue;
            for (int k = 0; k < map.GetEntryCount(); k++)
            {
                const ParamEntry& v = map.GetEntry(k);
                if (v.IsClass() || v.IsArray() || !v.IsTextValue())
                    continue;
                RString mv = v;
                if (mv.GetLength() == 0)
                    continue;
                std::string key = (const char*)v.GetName();
                if (stricmp(key.c_str(), "upDegree") == 0 || strnicmp((const char*)mv, "ManPos", 6) == 0)
                    continue; // posture name, not a move
                if (!has(mv))
                {
                    // a number stored as text (turnSpeed, upDegree, limitFast) is not a move
                    const char* p = mv;
                    bool numeric = (*p == '-' || (*p >= '0' && *p <= '9'));
                    if (!numeric)
                        add("action", cfgName + "/Actions/" + (const char*)map.GetName() + " " + key,
                            std::string("no move ") + (const char*)mv);
                    continue;
                }
                std::string lm = (const char*)mv;
                std::transform(lm.begin(), lm.end(), lm.begin(), ::tolower);
                roots.insert(lm);
                std::string lk = key;
                std::transform(lk.begin(), lk.end(), lk.begin(), ::tolower);
                if (lk == "die" || lk == "diver" || lk == "dieback")
                    dieMoves.insert(lm);
            }
        }
    }
    // death moves should be terminal
    for (const std::string& d : dieMoves)
    {
        for (int i = 0; i < states.GetEntryCount(); i++)
        {
            const ParamEntry& st = states.GetEntry(i);
            std::string n = (const char*)st.GetName();
            std::transform(n.begin(), n.end(), n.begin(), ::tolower);
            if (n != d)
                continue;
            auto isTerminal = [&](const char* name) {
                const ParamEntry* s2 = states.FindEntry(name);
                const ParamEntry* t = s2 ? s2->FindEntry("terminal") : nullptr;
                return t && (int)(*t) != 0;
            };
            bool ok = isTerminal(st.GetName());
            // a dying move that connects on to a terminal (dead) state is fine
            const ParamEntry* ct = st.FindEntry("connectTo");
            if (!ok && ct && ct->IsArray())
                for (int j = 0; j + 1 < ct->GetSize() && !ok; j += 2)
                    if ((*ct)[j].IsTextValue())
                    {
                        RString nm = (*ct)[j];
                        ok = isTerminal(nm);
                    }
            if (!ok)
                add("death", cfgName + "/" + (const char*)st.GetName(),
                    "death move is not terminal and does not connect to a terminal state");
        }
    }
    // reachability from the moves the actions use
    std::set<std::string> seen = roots;
    std::vector<std::string> todo(roots.begin(), roots.end());
    while (!todo.empty())
    {
        std::string m = todo.back();
        todo.pop_back();
        for (const std::string& n : edges[m])
            if (seen.insert(n).second)
                todo.push_back(n);
    }
    int unreachable = 0;
    std::string un = "";
    for (const std::string& n : names)
        if (!seen.count(n))
        {
            unreachable++;
            if (unreachable <= 30)
                un += (un.empty() ? "" : ", ") + n;
        }
    if (unreachable && !roots.empty())
        add("info-unreachable", cfgName, std::to_string(unreachable) + " move(s) not reachable from any action (only " +
                                        "switchMove/playMove can start them): " + un);
}

std::string MoveCheck(cJSON* root)
{
    const char* only = StrArg(root, "cfg");
    std::string out = "[";
    int problems = 0, moves = 0, files = 0, classes = 0;
    std::string names = "[";
    for (int i = 0; i < Pars.GetEntryCount(); i++)
    {
        const ParamEntry& e = Pars.GetEntry(i);
        std::string n = (const char*)e.GetName();
        if (n.rfind("CfgMoves", 0) != 0 || !IsMoveKeyWithStates(e))
            continue;
        if (only && only[0] && n != only)
            continue;
        classes++;
        if (names.size() > 1)
            names += ',';
        names += JS(n.c_str());
        CheckMoves(e, out, problems, moves, files);
    }
    out += ']';
    names += ']';
    J j;
    j.Raw("classes", names).Int("moves", moves).Int("files", files).Int("problems", problems).Raw("list", out);
    return Ok(j);
}

// ---- scripts --------------------------------------------------------------------------------------------
std::string Scripts()
{
    std::string arr = "[";
    int n = GWorld ? GWorld->DiagNScripts() : 0;
    for (int i = 0; i < n; i++)
    {
        Script* s = GWorld->DiagScript(i);
        if (!s)
            continue;
        J j;
        j.Str("name", (const char*)s->GetDebugName()).Int("line", s->DiagLine()).Int("lines", s->DiagNLines());
        j.Str("statement", s->DiagStatement(s->DiagLine())).Num("time", s->DiagTime(), "%.2f");
        j.Bool("terminated", s->IsTerminated());
        if (arr.size() > 1)
            arr += ',';
        arr += j.Done();
    }
    arr += ']';
    J j;
    j.Int("count", n).Raw("scripts", arr);
    return Ok(j);
}
} // namespace

void RegisterHarness2(HarnessServer& hs)
{
    using HarnessProtocol::ErrorResponse;
    hs.RegisterCommand({"diag_render", "OpDiag: was the object drawn (last frame, LOD), camera distance",
                        {{"unit", "string", true}}},
                       [](const std::string&, cJSON* root) -> std::string { return Render(root); });
    hs.RegisterCommand({"diag_model", "OpDiag: model report (LODs, selections, memory points, textures, warnings)",
                        {{"unit", "string", false}, {"path", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return Model(root); });
    hs.RegisterCommand({"diag_skeleton", "OpDiag: bone and memory point positions of the current pose",
                        {{"unit", "string", true}, {"draw", "bool", false}, {"ttl", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return SkeletonCmd(root); });
    hs.RegisterCommand({"diag_anim", "OpDiag: current animation (move, RTM, keyframes, step, speed, blend)",
                        {{"unit", "string", true}}},
                       [](const std::string&, cJSON* root) -> std::string { return AnimCmd(root); });
    hs.RegisterCommand({"diag_pose", "OpDiag: put a unit into a move at a fixed time and pause",
                        {{"unit", "string", true}, {"move", "string", true}, {"time", "number", false},
                         {"pause", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return PoseCmd(root); });
    hs.RegisterCommand({"diag_kill", "OpDiag: kill a unit (optionally forcing a death move) and follow the corpse",
                        {{"unit", "string", true}, {"move", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return KillCmd(root); });
    hs.RegisterCommand({"diag_hitzone", "OpDiag: a direct hit at the centre of one hit zone of a unit (cofSawer1)",
                        {{"unit", "string", true}, {"zone", "string", true}, {"damage", "number", false},
                         {"from", "string", false}, {"ammo", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return HitZoneCmd(root); });
    hs.RegisterCommand({"diag_movecheck", "OpDiag: animation config check of the CfgMoves* classes",
                        {{"cfg", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return MoveCheck(root); });
    hs.RegisterCommand({"diag_scripts", "OpDiag: running SQS scripts and their current line", {}},
                       [](const std::string&, cJSON*) -> std::string { return Scripts(); });
    hs.RegisterCommand({"diag_vdsweep", "OpDiag: view distance sweep (vdsweep events)",
                        {{"from", "number", true}, {"to", "number", true}, {"step", "number", true},
                         {"hold", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           std::string err;
                           if (!StartVdSweep((float)NumArg(root, "from", 500), (float)NumArg(root, "to", 3000),
                                             (float)NumArg(root, "step", 500), (float)NumArg(root, "hold", 3), err))
                               return ErrorResponse(err.c_str());
                           J j;
                           return Ok(j);
                       });
    hs.RegisterCommand({"diag_vdsweep_result", "OpDiag: view distance sweep progress and results", {}},
                       [](const std::string&, cJSON*) -> std::string
                       {
                           J j;
                           j.Raw("sweep", VdSweepResult());
                           return Ok(j);
                       });
    // (27 Nov 2026) objects that sat well inside the view within 40 m and were not drawn ("missing" events)
    hs.RegisterCommand({"diag_missing",
                        "OpDiag: check every frame for static objects within 40 m well inside the view that were not "
                        "drawn ('missing' events, why: occluded / not drawn); on 1 starts (counts reset), 0 stops; "
                        "returns the counts so far",
                        {{"on", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           if (cJSON_GetObjectItem(root, "on"))
                               SetMissingCheck(NumArg(root, "on", 0) != 0);
                           int frames, checked, missing, occl;
                           MissingStats(frames, checked, missing, occl);
                           J j;
                           j.Int("frames", frames).Int("checked", checked).Int("missing", missing).Int("occluded", occl);
                           return Ok(j);
                       });
    hs.RegisterCommand({"diag_motion",
                        "OpDiag: every watched unit's drawn place each frame as 'motion' events (on 1 / 0) - jerky "
                        "movement shows as stalls and jumps (tools/motion_report.py)",
                        {{"on", "number", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetMotionLog(NumArg(root, "on", 0) != 0);
                           J j;
                           return Ok(j);
                       });
    hs.RegisterCommand({"diag_stuck", "OpDiag: seconds without moving before a stuck event", {{"sec", "number", true}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           SetStuckSeconds((float)NumArg(root, "sec", 5));
                           J j;
                           return Ok(j);
                       });
    // (19 Nov 2026) the army runs' pathfinding tally: the first call starts it (path-check.ps1)
    hs.RegisterCommand({"diag_pathstats",
                        "OpDiag: every AI unit's progress to where it was sent - moving, stuck now/ever, spun, distance "
                        "made good, the worst units",
                        {{"worst", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string
                       {
                           J j;
                           j.Raw("stats", PathStats(static_cast<int>(NumArg(root, "worst", 12))));
                           return Ok(j);
                       });
}
} // namespace Poseidon::Dev::OpDiag

// ---- Man members used above -----------------------------------------------------------------------------
namespace Poseidon
{
void Man::DiagAnimInfo(std::string& out) const
{
    using namespace Dev::OpDiag;
    auto one = [&](const char* key, MoveId id, float time)
    {
        out += '"';
        out += key;
        out += "\":{\"move\":";
        AppendJsonString(out, (const char*)Type()->GetMoveName(id));
        const MoveInfo* mi = Type()->GetMoveInfo(id);
        AnimationRT* a = mi ? (AnimationRT*)*mi : nullptr;
        char b[256];
        if (a)
        {
            out += ",\"file\":";
            AppendJsonString(out, a->Name());
            Vector3 st = a->GetStep();
            std::snprintf(b, sizeof(b), ",\"keyframes\":%d,\"looped\":%s,\"step\":[%.3f,%.3f,%.3f]", a->GetKeyframeCount(),
                          a->GetLooped() ? "true" : "false", st.X(), st.Y(), st.Z());
            out += b;
        }
        if (mi)
        {
            // speed 1e10 marks a frozen (dead) state: no ground speed
            float speedZ = fabs(mi->GetSpeed()) > 1e6f ? 0.0f : mi->GetSpeed() * (a ? -a->GetStepLength() : 0);
            std::snprintf(b, sizeof(b),
                          ",\"speed\":%.3f,\"cycleSec\":%.3f,\"moveSpeed\":%.3f,\"relSpeed\":[%.2f,%.2f],\"duty\":%.2f,"
                          "\"terminal\":%s",
                          mi->GetSpeed(), mi->GetSpeed() != 0 ? 1.0f / fabs(mi->GetSpeed()) : 0.0f, speedZ,
                          mi->GetRelSpeedMin(), mi->GetRelSpeedMax(), mi->GetDuty(),
                          mi->GetTerminal() ? "true" : "false");
            out += b;
        }
        std::snprintf(b, sizeof(b), ",\"time\":%.3f}", time);
        out += b;
    };
    out = "{";
    one("primary", _primaryMove.id, _primaryTime);
    out += ',';
    one("secondary", _secondaryMove.id, _secondaryTime);
    char b[160];
    std::snprintf(b, sizeof(b), ",\"factor\":%.3f,\"unitSpeed\":%.3f,\"maxSpeedMs\":%.3f,\"queue\":%d}", _primaryFactor,
                  Speed().Size(), Type()->GetMaxSpeedMs(), _queueMove.Size());
    out += b;
}

bool Man::DiagSetPose(const char* move, float time)
{
    MoveId id = Type()->GetMoveId(RStringB(move ? move : ""));
    if (id == MoveIdNone)
        return false;
    // SwitchMove puts the previous external move back into the external queue, so a pose sheet
    // (many poses in a row) left every earlier pose queued and the unit replayed them after
    // diag_resume (job 44: a live Sawrunner went into its death moves). A pose replaces them all.
    _externalQueue.Clear();
    _externalMove = MotionPathItem((MoveId)MoveIdNone);
    _forceMove = MotionPathItem((MoveId)MoveIdNone);
    SwitchMove(id, nullptr);
    if (time < 0)
        time = 0;
    if (time > 1)
        time = 1;
    _primaryTime = time;
    _secondaryTime = time;
    _primaryFactor = 1;
    return true;
}
} // namespace Poseidon

#endif // POSEIDON_DIAG
