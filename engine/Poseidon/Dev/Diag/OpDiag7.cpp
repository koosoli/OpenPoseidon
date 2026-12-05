// OpDiag7 (Claude, CoF port chat): building / AI debugging aids for the Claude debug build.
//   * "trail" events: every 0.25 s of mission time per watched man: position, move, speed, chase state
//     (feeds the top-down replay maps, tools\mwmap.py)
//   * X-ray: diag_xray {unit | pos:[x,z], radius, mode:"hide"|"wire", off} hides the buildings / walls /
//     objects near a point (they still block, path and collide as usual) and draws their geometry as a
//     wireframe, so screenshots show the AI inside or behind them
//   * the overlay (--diag-draw) also draws, for watched AI men: the planned path, the chase line to the
//     target (green = straight steering, red = blocked, orange = following the path) and the last 10 s trail
//     (drawing in OpDiagOverlay.cpp)
// Compiled only with POSEIDON_DIAG=1. Release builds are unchanged.

#include <Poseidon/Dev/Diag/OpDiag.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>

#if POSEIDON_DIAG

// GameStateExtCommon.hpp first: the harness headers pull in windows.h (GetObject -> GetObjectA)
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Dev/Harness/HarnessServer.hpp>
#include <Poseidon/Dev/Harness/HarnessProtocol.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Evaluator/express.hpp>

#include <cjson/cJSON.h>
#include <Poseidon/Game/OperMap.hpp>
#include <Poseidon/AI/Path/AITypes.hpp>
#include <Poseidon/AI/Path/PathPlanner.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#ifdef GetObject
#undef GetObject
#endif

namespace Poseidon::Dev::OpDiag
{
namespace Internal
{
namespace
{
struct XrayItem
{
    OLink<Object> obj;
    bool wire = true;
    int owner = 0; // OpDiag9: 0 = diag_xray, 1 = auto x-ray around watched units, 2 = diag_camera line of sight
};
std::vector<XrayItem> s_xray;
// OpDiag9: auto x-ray (diag_xray {auto:true}): rebuilt every 0.5 s around every watched unit
bool s_xrayAuto = false;
float s_xrayAutoRadius = 8;
bool s_xrayAutoWire = true;
double s_xrayAutoNext = 0;
// (Open Malprave, Far Cry's bunker) diag_xray {all:true}: also the objects with no geometry LOD (palms, bushes, the
// bunker's invisible path houses); {ground:false}: the terrain is not drawn (rooms under a hill seen from above)
bool s_xrayAll = false;
bool s_xrayGround = true;

struct Trail
{
    OLink<Object> obj;
    std::deque<Vector3> pts;
    float lastMission = -1;
    float lastWalls = -1; // job 95: "walls" probe
};
std::vector<Trail> s_trails;
double s_trailNext = 0;

constexpr size_t kTrailMax = 40; // 10 s at 0.25 s
} // namespace

bool XrayCandidate(Object* o, const Object* keep)
{
    if (!o || o == keep || !o->GetShape() || (!s_xrayAll && o->GetShape()->FindGeometryLevel() < 0))
        return false;
    return !dyn_cast<Person>(o) && !dyn_cast<Transport>(o); // men and vehicles stay visible
}

bool XrayPush(Object* o, bool wire, int owner)
{
    for (const XrayItem& xi : s_xray)
        if (xi.obj.GetLink() == o)
            return false;
    XrayItem it;
    it.obj = o;
    it.wire = wire;
    it.owner = owner;
    s_xray.push_back(it);
    return true;
}

// OpDiag9: every object with a geometry LOD whose footprint (XZ) comes within 'radius' of the segment a-b
int XrayAddSegment(Vector3Par a, Vector3Par b, float radius, bool wire, int owner, const Object* keep,
                   std::string* names)
{
    if (!GLandscape)
        return 0;
    const float inv = InvLandGrid;
    const int range = LandRange;
    const float pad = radius + 30;
    int x0 = std::max(0, (int)std::floor((std::min(a.X(), b.X()) - pad) * inv));
    int x1 = std::min(range - 1, (int)std::floor((std::max(a.X(), b.X()) + pad) * inv));
    int z0 = std::max(0, (int)std::floor((std::min(a.Z(), b.Z()) - pad) * inv));
    int z1 = std::min(range - 1, (int)std::floor((std::max(a.Z(), b.Z()) + pad) * inv));
    const float dx = b.X() - a.X(), dz = b.Z() - a.Z();
    const float len2 = dx * dx + dz * dz;
    int n = 0;
    for (int x = x0; x <= x1; x++)
        for (int z = z0; z <= z1; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                Object* o = list[i];
                if (!XrayCandidate(o, keep))
                    continue;
                const float px = o->Position().X() - a.X(), pz = o->Position().Z() - a.Z();
                float t = len2 > 1e-6f ? (px * dx + pz * dz) / len2 : 0.0f;
                t = std::clamp(t, 0.0f, 1.0f);
                const float ex = px - dx * t, ez = pz - dz * t;
                if (std::sqrt(ex * ex + ez * ez) - o->GetRadius() > radius)
                    continue;
                if (!XrayPush(o, wire, owner))
                    continue;
                if (names && n < 40)
                {
                    if (names->size() > 1)
                        *names += ',';
                    AppendJsonString(*names, ObjName(o).c_str());
                }
                n++;
            }
        }
    return n;
}

void XrayClearOwner(int owner)
{
    s_xray.erase(std::remove_if(s_xray.begin(), s_xray.end(), [&](const XrayItem& x) { return x.owner == owner; }),
                 s_xray.end());
}

void XraySetAuto(bool on, float radius, bool wire)
{
    s_xrayAuto = on;
    s_xrayAutoRadius = radius;
    s_xrayAutoWire = wire;
    s_xrayAutoNext = 0;
    if (!on)
        XrayClearOwner(1);
}

void ForEachXray(void (*fn)(Object* obj, bool wire, void* ctx), void* ctx)
{
    for (const XrayItem& x : s_xray)
        if (Object* o = x.obj.GetLink())
            fn(o, x.wire, ctx);
}

const std::deque<Vector3>* TrailOf(const Object* obj)
{
    for (const Trail& t : s_trails)
        if (t.obj.GetLink() == obj)
            return &t.pts;
    return nullptr;
}

void TickTrails(double realNow)
{
    if (s_xrayAuto && realNow >= s_xrayAutoNext)
    {
        // OpDiag9: roofs and walls around the watched units stay hidden wherever they go (no diag_xray per test)
        s_xrayAutoNext = realNow + 0.5;
        XrayClearOwner(1);
        for (Object* o : Watched())
            XrayAddSegment(o->Position(), o->Position(), s_xrayAutoRadius, s_xrayAutoWire, 1, nullptr, nullptr);
    }
    if (realNow < s_trailNext)
        return;
    s_trailNext = realNow + 0.05; // poll often, sample on mission time
    const float mission = (float)MissionTimeNow();
    std::vector<Object*> watched = Watched();
    // drop trails of units no longer watched
    s_trails.erase(std::remove_if(s_trails.begin(), s_trails.end(),
                                  [&](const Trail& t)
                                  {
                                      Object* o = t.obj.GetLink();
                                      return !o || std::find(watched.begin(), watched.end(), o) == watched.end();
                                  }),
                   s_trails.end());
    for (Object* o : watched)
    {
        Man* m = dyn_cast<Man>(o);
        if (!m)
            continue;
        Trail* tr = nullptr;
        for (Trail& t : s_trails)
            if (t.obj.GetLink() == o)
                tr = &t;
        if (!tr)
        {
            s_trails.push_back(Trail{});
            tr = &s_trails.back();
            tr->obj = o;
        }
        // job 95: "walls" - a moving monster (undeadChase) within 1.2 m of a wall: distances to the nearest geometry
        // (and view geometry) at 1.0 m height along 5 rays, left (-90) to right (+90) of its heading, every 0.1 s.
        // Finds which side of a doorway a Sawrunner / Slower rubs and whether it was steering straight or on the path
        if (On("walls") && OPDIAG_UNDEAD_CHASER(m) && GLandscape && m->Speed().SizeXZ() > 0.3f &&
            (tr->lastWalls < 0 || mission - tr->lastWalls >= 0.1f))
        {
            tr->lastWalls = mission;
            const Vector3 from = m->Position() + Vector3(0, 1.0f, 0);
            const Vector3 fwd = m->Direction();
            const Vector3 aside = m->DirectionAside();
            const float angs[5] = {-90, -45, 0, 45, 90};
            float geo[5], view[5];
            float nearest = 10;
            Object* nearObj = nullptr;
            for (int i = 0; i < 5; i++)
            {
                const float a = angs[i] * (H_PI / 180.0f);
                Vector3 dir = fwd * std::cos(a) + aside * std::sin(a);
                dir[1] = 0;
                dir.Normalize();
                for (int k = 0; k < 2; k++)
                {
                    CollisionBuffer hits;
                    GLandscape->ObjectCollision(hits, m, m, from, from + dir * 1.5f, 0,
                                                k == 0 ? ObjIntersectGeom : ObjIntersectView);
                    float best = 1.5f;
                    for (int h = 0; h < hits.Size(); h++)
                    {
                        Object* obj = hits[h].object;
                        if (!obj || obj == m || dyn_cast<Person>(obj))
                            continue;
                        const Vector3 wp = obj->PositionModelToWorld(hits[h].pos);
                        const float d = (wp - from).SizeXZ();
                        if (d < best)
                        {
                            best = d;
                            if (k == 0 && d < nearest)
                            {
                                nearest = d;
                                nearObj = obj;
                            }
                        }
                    }
                    (k == 0 ? geo : view)[i] = best;
                }
            }
            float mn = 10;
            for (int i = 0; i < 5; i++)
                mn = std::min(mn, std::min(geo[i], view[i]));
            if (mn < 1.2f)
            {
                char buf[160];
                Ev e("walls");
                e.Obj("unit", m).Str("move", m->DiagMoveName().c_str()).Num("speed", m->Speed().SizeXZ());
                std::snprintf(buf, sizeof buf, "[%.2f,%.2f,%.2f,%.2f,%.2f]", geo[0], geo[1], geo[2], geo[3], geo[4]);
                e.Raw("geo", buf);
                std::snprintf(buf, sizeof buf, "[%.2f,%.2f,%.2f,%.2f,%.2f]", view[0], view[1], view[2], view[3], view[4]);
                e.Raw("view", buf);
                e.Num("heading", std::atan2(fwd.X(), fwd.Z()) * (180.0f / H_PI));
                if (nearObj)
                    e.Obj("wall", nearObj);
#if OPDIAG_MALPRAVE_MONSTERS
                if (m->IsChasing())
                {
                    const Man::ChaseState& c = m->_chase;
                    e.Str("chase", c.direct ? "direct" : (c.blocked ? "blocked" : (c.smoothOk ? "smooth" : "path")));
                }
#endif
            }
        }
        if (tr->lastMission >= 0 && mission - tr->lastMission < 0.25f)
            continue;
        tr->lastMission = mission;
        tr->pts.push_back(m->Position());
        while (tr->pts.size() > kTrailMax)
            tr->pts.pop_front();
        if (On("trail"))
        {
            Ev e("trail");
            e.Obj("unit", m).Str("move", m->DiagMoveName().c_str()).Num("speed", m->Speed().Size());
#if OPDIAG_MALPRAVE_MONSTERS
            if (m->IsChasing())
            {
                const Man::ChaseState& c = m->_chase;
                e.Str("chase", c.direct ? "direct" : (c.blocked ? "blocked" : (c.smoothOk ? "smooth" : "path")));
                e.Vec("chasePos", c.pos);
            }
#endif
        }
    }
}
} // namespace Internal

bool XrayHidden(const Object* obj)
{
    if (Internal::s_xray.empty() || !obj)
        return false;
    for (const Internal::XrayItem& x : Internal::s_xray)
        if (x.obj.GetLink() == obj)
            return true;
    return false;
}

bool XrayHidesGround()
{
    return !Internal::s_xrayGround;
}

namespace
{
GameVarSpace s_diag7Scope;

Object* Eval7(const char* code)
{
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs || !code || !code[0])
        return nullptr;
    gs->BeginContext(&s_diag7Scope);
    GameValue v = gs->Evaluate(code);
    gs->EndContext();
    return GetObject(v);
}

std::string XrayCmd(cJSON* root)
{
    std::string out = "{";
    cJSON* off = cJSON_GetObjectItemCaseSensitive(root, "off");
    cJSON* au = cJSON_GetObjectItemCaseSensitive(root, "auto");
    cJSON* r0 = cJSON_GetObjectItemCaseSensitive(root, "radius");
    cJSON* mode0 = cJSON_GetObjectItemCaseSensitive(root, "mode");
    if (au && (cJSON_IsBool(au)))
    {
        // OpDiag9: {auto:true, radius (8), mode} keeps the objects around every watched unit hidden (rebuilt every
        // 0.5 s); {auto:false} stops it. mw-test-steps.ps1 sends {auto:true} at the start of every diag-exe run
        const bool on = cJSON_IsTrue(au);
        Internal::XraySetAuto(on, r0 && cJSON_IsNumber(r0) ? (float)r0->valuedouble : 8.0f,
                              !(mode0 && cJSON_IsString(mode0) && std::string(mode0->valuestring) == "hide"));
        return std::string("{\"auto\":") + (on ? "true" : "false") + ",\"ok\":true}\n";
    }
    if (off && cJSON_IsTrue(off))
    {
        Internal::XraySetAuto(false, 8, true);
        Internal::s_xray.clear();
        Internal::s_xrayGround = true;
        return "{\"xray\":0,\"ok\":true}\n";
    }
    Vector3 center = VZero;
    bool have = false;
    cJSON* unit = cJSON_GetObjectItemCaseSensitive(root, "unit");
    if (unit && cJSON_IsString(unit))
    {
        if (Object* o = Eval7(unit->valuestring))
        {
            center = o->Position();
            have = true;
        }
    }
    cJSON* pos = cJSON_GetObjectItemCaseSensitive(root, "pos");
    if (!have && pos && cJSON_IsArray(pos) && cJSON_GetArraySize(pos) >= 2)
    {
        center = Vector3((float)cJSON_GetArrayItem(pos, 0)->valuedouble, 0,
                         (float)cJSON_GetArrayItem(pos, 1)->valuedouble);
        have = true;
    }
    if (!have || !GLandscape)
        return "{\"ok\":false,\"error\":\"need unit or pos:[x,z]\"}\n";
    cJSON* r = cJSON_GetObjectItemCaseSensitive(root, "radius");
    const float radius = r && cJSON_IsNumber(r) ? (float)r->valuedouble : 12.0f;
    cJSON* mode = cJSON_GetObjectItemCaseSensitive(root, "mode");
    const bool wire = !(mode && cJSON_IsString(mode) && std::string(mode->valuestring) == "hide");
    cJSON* all = cJSON_GetObjectItemCaseSensitive(root, "all");
    cJSON* ground = cJSON_GetObjectItemCaseSensitive(root, "ground");
    if (ground && cJSON_IsBool(ground))
        Internal::s_xrayGround = cJSON_IsTrue(ground);
    Internal::s_xrayAll = all && cJSON_IsTrue(all);
    std::string names = "[";
    const int n = Internal::XrayAddSegment(center, center, radius, wire, 0, nullptr, &names);
    Internal::s_xrayAll = false;
    names += "]";
    out += "\"added\":" + std::to_string(n) + ",\"total\":" + std::to_string(Internal::s_xray.size()) +
           ",\"objects\":" + names + ",\"ok\":true}\n";
    return out;
}
// (Open Malprave, Far Cry's bunker) diag_opermap {unit, pos:[x,z]?, radius (30), path}: the planning map the unit's
// operative paths are searched on, round a point (default the unit), as a picture: one pixel an item (the map's
// finest cell: LandGrid / OperItemRange), north up; white free, grey dearer the darker, black not to be crossed
// (GET_UNACCESSIBLE). Written as a binary PGM to 'path' (default <diag folder>/opermap.pgm).
std::string OperMapCmd(cJSON* root)
{
    cJSON* unit = cJSON_GetObjectItemCaseSensitive(root, "unit");
    Object* o = unit && cJSON_IsString(unit) ? Eval7(unit->valuestring) : nullptr;
    EntityAI* veh = dyn_cast<EntityAI>(o);
    if (!veh || !GLandscape)
        return "{\"ok\":false,\"error\":\"need unit (a man)\"}\n";
    Vector3 c = veh->Position();
    cJSON* pos = cJSON_GetObjectItemCaseSensitive(root, "pos");
    if (pos && cJSON_IsArray(pos) && cJSON_GetArraySize(pos) >= 2)
        c = Vector3((float)cJSON_GetArrayItem(pos, 0)->valuedouble, 0, (float)cJSON_GetArrayItem(pos, 1)->valuedouble);
    cJSON* r = cJSON_GetObjectItemCaseSensitive(root, "radius");
    const float radius = r && cJSON_IsNumber(r) ? (float)r->valuedouble : 30.0f;
    cJSON* path = cJSON_GetObjectItemCaseSensitive(root, "path");
    std::string file = path && cJSON_IsString(path) ? path->valuestring : "opermap.pgm";
    const bool soldier = dyn_cast<Person>(o) != nullptr;
    const int x0 = toIntFloor((c.X() - radius) * InvOperItemGrid), x1 = toIntFloor((c.X() + radius) * InvOperItemGrid);
    const int z0 = toIntFloor((c.Z() - radius) * InvOperItemGrid), z1 = toIntFloor((c.Z() + radius) * InvOperItemGrid);
    if (x0 < 0 || z0 < 0 || x1 <= x0 || z1 <= z0 || (x1 - x0) > 4096 || (z1 - z0) > 4096)
        return "{\"ok\":false,\"error\":\"area out of the map or too big\"}\n";
    veh->PerformUnlock();
    OperMap map;
    map.CreateMap(veh, x0 / OperItemRange, z0 / OperItemRange, x1 / OperItemRange, z1 / OperItemRange);
    const int w = x1 - x0 + 1, h = z1 - z0 + 1;
    std::vector<unsigned char> img((size_t)w * h);
    int blocked = 0;
    for (int z = z0; z <= z1; z++)
        for (int x = x0; x <= x1; x++)
        {
            const float cost = map.DiagItemCost(x, z, veh, soldier);
            unsigned char v = 255;
            if (cost >= GET_UNACCESSIBLE)
            {
                v = 0;
                blocked++;
            }
            else if (cost > 0)
                v = (unsigned char)std::clamp(255.0f - 40.0f * std::log2(1.0f + cost), 40.0f, 250.0f);
            img[(size_t)(z1 - z) * w + (x - x0)] = v; // (north up)
        }
    veh->PerformLock();
    FILE* f = std::fopen(file.c_str(), "wb");
    if (!f)
        return "{\"ok\":false,\"error\":\"cannot write the file\"}\n";
    std::fprintf(f, "P5\n%d %d\n255\n", w, h);
    std::fwrite(img.data(), 1, img.size(), f);
    std::fclose(f);
    char buf[512];
    std::snprintf(buf, sizeof(buf),
                  "{\"ok\":true,\"file\":\"%s\",\"w\":%d,\"h\":%d,\"item\":%.3f,\"x0\":%.2f,\"z0\":%.2f,\"blocked\":%d}\n",
                  file.c_str(), w, h, OperItemGrid, x0 * OperItemGrid, z0 * OperItemGrid, blocked);
    return buf;
}
} // namespace

void RegisterHarness7(HarnessServer& hs)
{
    hs.RegisterCommand({"diag_opermap",
                        "the AI's planning map round a unit / point as a PGM picture (white free, black not to be "
                        "crossed): {unit, pos:[x,z]?, radius (30), path}",
                        {{"unit", "string", true},
                         {"pos", "array", false},
                         {"radius", "number", false},
                         {"path", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return OperMapCmd(root); });
    hs.RegisterCommand({"diag_xray",
                        "OpDiag7: hide the objects near a unit / point from the renderer (they still block and collide) "
                        "and draw their geometry as a wireframe (a building's AI paths too); all:true also hides "
                        "objects with no geometry, ground:false hides the terrain; {off:true} restores them",
                        {{"unit", "string", false},
                         {"pos", "array", false},
                         {"radius", "number", false},
                         {"mode", "string", false},
                         {"off", "bool", false},
                         {"all", "bool", false},
                         {"ground", "bool", false},
                         {"auto", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return XrayCmd(root); });
}

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
