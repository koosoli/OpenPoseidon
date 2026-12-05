// SPDX-License-Identifier: GPL-3.0-or-later
//
// Arma 3 world queries as scripts see them, and Arma 2/3 hideObject.
//
// Until now these were script macros answering with a constant: nearestTerrainObjects "[]",
// lineIntersects* "false" / "[]", terrainIntersect* "false", checkVisibility "1", and
// hideObject did nothing at all. Arma 3's missions and functions decide with them:
// BIS_fnc_findSafePos (nearestTerrainObjects, lineIntersectsSurfaces; its isFlatEmpty is
// GameStateExtA2World's), BIS_fnc_findOverwatch (terrainIntersect), the campaign's
// "{_x hideObjectGlobal true} forEach nearestTerrainObjects [...]" that clears a spot for its
// own props, the Hide Terrain Objects module, and above all the staged units and vehicles a
// mission hides at its start ("this hideObject true; this enableSimulation false") and shows
// when their scene comes -- 321 hideObject lines in the Survive campaign alone. With a
// no-op they stood in plain view from the first frame.
//
// Each now asks this engine's own world:
//   nearestTerrainObjects [pos, types, radius, sort, 2D]   the map objects round a point, by
//       their model's `map` class (TREE, SMALL TREE, BUSH, HOUSE, ROCK, ...; [] = all)
//   terrainIntersect / terrainIntersectASL / terrainIntersectAtASL
//   lineIntersects / lineIntersectsWith / lineIntersectsObjs / lineIntersectsSurfaces
//   [ignore, lod, ignore2] checkVisibility [from, to]
//   pos findEmptyPosition [minDistance, maxDistance, vehicleType]
//   playSound3D [file, source, ...], getMissionPath "file", stance unit
//   alpha bezierInterpolation [points], difficultyOption "name"
//   unit weaponAccessories "weapon", primaryWeaponItems / secondaryWeaponItems / handgunItems unit
//   cameraView, unit setAmmo [weapon, count], x random seed
//   unit addPrimaryWeaponItem / addSecondaryWeaponItem / addHandgunItem "item" and the removes
//   obj hideObject bool, hideObject obj, isObjectHidden obj  (Arma 2 has them too)
//
// A hidden object is neither drawn nor collided with (Object::ScriptHidden, read by the draw
// walk, the collision and visibility queries and the GPU-driven admission); it is still
// simulated and still found by the queries above, as in Arma. Map objects a mission hid are
// shown again when the world is cleaned up for the next mission (ArmaRestoreHiddenObjects).
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Scripting/ScriptGame.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/MapTypes.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Simulation/CollisionQueryMath.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Poseidon;

bool A1TypeIsKindOf(const RString& type, const RString& base, bool className); // GameStateExt.cpp

namespace Poseidon
{
RString GetMissionDirectory();
}

namespace
{
// ---------------------------------------------------------------------------------------
// Positions
// ---------------------------------------------------------------------------------------

// [x, y, zASL] (or an object) -> the world point (x, height, y)
bool AslPoint(GameValuePar v, Vector3& out)
{
    if (v.GetType() == GameObject)
    {
        Object* o = GetObject(v);
        if (!o)
            return false;
        out = o->WorldPosition();
        return true;
    }
    if (v.GetType() != GameArray)
        return false;
    const GameArrayType& a = v;
    if (a.Size() < 2 || a[0].GetType() != GameScalar || a[1].GetType() != GameScalar)
        return false;
    const float z = a.Size() >= 3 && a[2].GetType() == GameScalar ? static_cast<float>(a[2]) : 0.0f;
    out = Vector3(static_cast<float>(a[0]), z, static_cast<float>(a[1]));
    return std::isfinite(out.X()) && std::isfinite(out.Y()) && std::isfinite(out.Z());
}

// [x, y, zAGL] (or an object) -> the world point; AGL over the sea is above its surface
bool AglPoint(GameValuePar v, Vector3& out)
{
    return GetPos(out, v) && std::isfinite(out.X()) && std::isfinite(out.Y()) && std::isfinite(out.Z());
}

GameValue AslArray(const GameState* state, Vector3Par p)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& a = result;
    a.Add(GameValue(p.X()));
    a.Add(GameValue(p.Z()));
    a.Add(GameValue(p.Y()));
    return result;
}

GameValue EmptyArray(const GameState* state)
{
    return state->CreateGameValue(GameArray);
}

const GameValue* Arg(const GameArrayType& a, int i, GameType type)
{
    return i < a.Size() && a[i].GetType() == type ? &a[i] : nullptr;
}

float ScalarArg(const GameArrayType& a, int i, float fallback)
{
    const GameValue* v = Arg(a, i, GameScalar);
    return v ? static_cast<float>(*v) : fallback;
}

bool BoolArg(const GameArrayType& a, int i, bool fallback)
{
    const GameValue* v = Arg(a, i, GameBool);
    return v ? static_cast<bool>(*v) : fallback;
}

Object* ObjectArg(const GameArrayType& a, int i)
{
    const GameValue* v = Arg(a, i, GameObject);
    return v ? GetObject(*v) : nullptr;
}

std::string Upper(const char* s)
{
    std::string r = s ? s : "";
    for (char& c : r)
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return r;
}

bool OverWater(float x, float z)
{
    return GLandscape->SurfaceY(x, z) < GLandscape->GetSeaLevel();
}

// ---------------------------------------------------------------------------------------
// The terrain
// ---------------------------------------------------------------------------------------

// Where the segment from..to first meets the ground, if it does.
bool TerrainHit(Vector3Par from, Vector3Par to, Vector3* at)
{
    const Vector3 dir = to - from;
    const float len = dir.Size();
    if (len < 1e-3f)
    {
        const bool under = from.Y() < GLandscape->SurfaceY(from.X(), from.Z());
        if (under && at)
            *at = from;
        return under;
    }
    Vector3 hit;
    // (no hit: Landscape answers a point 1.1 x the length away)
    GLandscape->IntersectWithGround(&hit, from, dir, 0, len);
    if (hit.Distance(from) > len + 0.01f)
        return false;
    if (at)
        *at = hit;
    return true;
}

Vector3 TerrainNormal(float x, float z)
{
    float dX = 0, dZ = 0;
    GLandscape->SurfaceY(x, z, &dX, &dZ);
    return Vector3(-dX, 1, -dZ).Normalized();
}

// ---------------------------------------------------------------------------------------
// Objects along a line
// ---------------------------------------------------------------------------------------

struct LineHit
{
    float t;        // 0..1 along the line
    Object* object; // the world object hit (a proxy's owner for a proxy), null = terrain
    Vector3 normal; // world, facing the line's start
};

// Arma's LOD names for an intersection; NONE (and anything unknown) -> false
bool LodType(const GameValue* v, ObjIntersect& type)
{
    const std::string lod = v && v->GetType() == GameString ? Upper((const char*)RString(*v)) : std::string("VIEW");
    if (lod == "VIEW")
        type = ObjIntersectView;
    else if (lod == "FIRE")
        type = ObjIntersectFire;
    else if (lod == "IFIRE")
        type = ObjIntersectIFire;
    else if (lod == "GEOM" || lod == "PHYSX")
        type = ObjIntersectGeom;
    else
        return false;
    return true;
}

bool HasLevel(const LODShape* shape, ObjIntersect type)
{
    if (type == ObjIntersectFire || type == ObjIntersectIFire)
        return shape->FindFireGeometryLevel() >= 0;
    if (type == ObjIntersectView)
        return shape->FindViewGeometryLevel() >= 0;
    return shape->FindGeometryLevel() >= 0;
}

enum class Kinds
{
    All,
    Static,
    Dynamic
};

// Every surface of every object the segment beg..end passes through, unsorted. A model
// without the `type` level is tested with `fallback` (lineIntersectsSurfaces' second LOD).
// Hidden objects, roads without geometry and temporary things are not there to hit.
void ObjectHits(Vector3Par beg, Vector3Par end, const Object* ignore1, const Object* ignore2, ObjIntersect type,
                bool hasFallback, ObjIntersect fallback, Kinds kinds, std::vector<LineHit>& out)
{
    const Vector3 line = end - beg;
    const float len = line.Size();
    if (len < 1e-4f)
        return;
    const Vector3 dirN = line / len;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, beg, end, 0);
    const float grid = GLandscape->GetLandGrid();
    CollisionBuffer buffer;
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            if (list.Null())
                continue;
            const float cx = x * grid + grid * 0.5f, cz = z * grid + grid * 0.5f;
            const float d2 = SegmentPointDistance2(beg.X(), 0, beg.Z(), end.X(), 0, end.Z(), cx, 0, cz);
            if (LineQueryMaySkipCell(d2, list.CullReachXZ()))
                continue;
            for (int i = 0; i < list.Size(); i++)
            {
                Object* obj = list[i];
                if (!obj || obj == ignore1 || obj == ignore2 || obj->ScriptHidden())
                    continue;
                const ObjectType ot = obj->GetType();
                if (ot == Temporary || ot == TypeTempVehicle)
                    continue;
                if (kinds == Kinds::Static && !obj->Static())
                    continue;
                if (kinds == Kinds::Dynamic && obj->Static())
                    continue;
                LODShape* shape = obj->GetShape();
                if (!shape || (ot == Network && shape->FindGeometryLevel() < 0))
                    continue;
                const Vector3 p = obj->Position();
                const float reach = 2 * obj->GetRadius() + 0.5f;
                if (SegmentPointDistance2(beg.X(), beg.Y(), beg.Z(), end.X(), end.Y(), end.Z(), p.X(), p.Y(), p.Z()) >
                    reach * reach)
                    continue;
                ObjIntersect use = type;
                if (!HasLevel(shape, use))
                {
                    if (!hasFallback || !HasLevel(shape, fallback))
                        continue;
                    use = fallback;
                }
                buffer.Resize(0);
                obj->Intersect(buffer, beg, end, 0, use);
                for (int k = 0; k < buffer.Size(); k++)
                {
                    const CollisionInfo& info = buffer[k];
                    Vector3 n = -dirN;
                    if (info.hierLevel == 0 && info.surfaceNormal.SquareSize() > 1e-8f)
                    {
                        n = obj->WorldTransform().Rotate(info.surfaceNormal);
                        const float s = n.Size();
                        n = s > 1e-6f ? n / s : -dirN;
                        // component planes face into the solid; the surface faces the line's start
                        if (n.DotProduct(dirN) > 0)
                            n = -n;
                    }
                    out.push_back({std::clamp(info.under, 0.0f, 1.0f), obj, n});
                }
            }
        }
    }
}

// Each object once, at its first hit, nearest first when asked.
std::vector<Object*> UniqueObjects(std::vector<LineHit>& hits, bool sort)
{
    if (sort)
        std::stable_sort(hits.begin(), hits.end(), [](const LineHit& a, const LineHit& b) { return a.t < b.t; });
    std::vector<Object*> objects;
    std::unordered_set<Object*> seen;
    for (const LineHit& h : hits)
        if (h.object && seen.insert(h.object).second)
            objects.push_back(h.object);
    return objects;
}

GameValue ObjectArray(const GameState* state, const std::vector<Object*>& objects)
{
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& a = result;
    for (Object* o : objects)
        a.Add(GameValueExt(o));
    return result;
}

// ---------------------------------------------------------------------------------------
// Objects round a point
// ---------------------------------------------------------------------------------------

// The horizontal reach of an object from its position: its model's box, not its bounding
// sphere (a tree's sphere spans its crown and would make every clearing "full").
float Footprint(const Object* obj)
{
    const LODShape* shape = obj->GetShape();
    if (!shape)
        return 0;
    const Vector3 mn = shape->Min(), mx = shape->Max();
    float r = std::max(std::max(std::fabs(mn.X()), std::fabs(mx.X())), std::max(std::fabs(mn.Z()), std::fabs(mx.Z())));
    if (!(r > 0) || !std::isfinite(r))
        r = obj->GetRadius();
    return r * obj->Scale();
}

// Does anything stand within `clear` metres (horizontally) of pos?
bool Occupied(Vector3Par pos, float clear, const Object* ignore)
{
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, clear);
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                Object* obj = list[i];
                if (!obj || obj == ignore || obj->ScriptHidden())
                    continue;
                const ObjectType ot = obj->GetType();
                if (ot == Network || ot == Temporary || ot == TypeTempVehicle)
                    continue;
                const LODShape* shape = obj->GetShape();
                if (!shape || shape->FindGeometryLevel() < 0)
                    continue; // nothing solid (clutter, effects)
                const Vector3 p = obj->Position();
                const float dx = p.X() - pos.X(), dz = p.Z() - pos.Z();
                if (std::sqrt(dx * dx + dz * dz) - Footprint(obj) < clear)
                    return true;
            }
        }
    }
    return false;
}

// The `map` class of a model, upper case, as Arma names it: its `map` property as authored
// ("TREE", "SMALL TREE", "HOUSE", "ROCKS", "POWER LINES", ...), or for a model without one
// the class this engine resolved for it (Shape.hpp ResolveMapTypeProperty).
std::string MapClassOf(const LODShape* shape)
{
    static const char* const kNames[] = {"TREE",          "SMALL TREE",  "BUSH",     "BUILDING",   "HOUSE",
                                         "FOREST BORDER", "FOREST TRIANGLE", "FOREST SQUARE", "CHURCH", "CHAPEL",
                                         "CROSS",         "ROCK",        "BUNKER",   "FORTRESS",   "FOUNTAIN",
                                         "VIEW-TOWER",    "LIGHTHOUSE",  "QUAY",     "FUELSTATION", "HOSPITAL",
                                         "FENCE",         "WALL",        "HIDE",     "BUSSTOP"};
    static_assert(sizeof(kNames) / sizeof(kNames[0]) == NMapTypes, "one name per MapType");
    std::string s;
    if (shape->NLevels() > 0)
    {
        const Shape* level = shape->GeometryLevel();
        if (!level)
            level = shape->LevelOpaque(0);
        if (level)
            s = Upper((const char*)level->PropertyValue("map"));
    }
    if (s.empty())
    {
        const int t = static_cast<int>(shape->GetMapType());
        s = t >= 0 && t < NMapTypes ? kNames[t] : "HIDE";
    }
    if (s == "SMALLTREE")
        s = "SMALL TREE";
    else if (s == "VIEWTOWER")
        s = "VIEW-TOWER";
    return s;
}

// ---------------------------------------------------------------------------------------
// Logging (test runs read what a mission asked and got)
// ---------------------------------------------------------------------------------------
int g_logBudget = 60;

bool LogOnce()
{
    return g_logBudget > 0 && g_logBudget--;
}

// ---------------------------------------------------------------------------------------
// hideObject
// ---------------------------------------------------------------------------------------

// Map objects a mission hid: they outlive the mission (the world stays loaded), so they are
// shown again for the next one. Mission entities die with their mission.
struct HiddenMapObject
{
    OLink<Object> object;
};
std::vector<HiddenMapObject> g_hiddenMapObjects;
int g_hideLogs = 40;

void SetHidden(Object* obj, bool hide)
{
    if (!obj || obj->ScriptHidden() == hide)
        return;
    obj->SetScriptHidden(hide);
    // A static object on the GPU-driven path is drawn without the CPU walk that reads the
    // flag: take it off that path while it is hidden, and give it back after.
    if (GEngine && obj->Static())
    {
        if (hide)
            GEngine->SceneObjectRemoved(obj);
        else if (obj->IsVisualResident())
            GEngine->SceneObjectCreated(obj);
    }
    const ObjectType ot = obj->GetType();
    if (hide && (ot == Primary || ot == Network))
        g_hiddenMapObjects.push_back({OLink<Object>(obj)});
    if (g_hideLogs > 0)
    {
        --g_hideLogs;
        const LODShape* shape = obj->GetShape();
        LOG_INFO(Mission, "Arma: hideObject {} {} ({}{})", hide ? "hides" : "shows", (const char*)obj->GetDebugName(),
                 shape ? shape->Name() : "", ot == Primary || ot == Network ? ", map object" : "");
    }
}

// ---------------------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------------------

// nearestTerrainObjects [position, types, radius, sort = true, 2D = false]
} // namespace

// A streamed world (Arma 2/3's: the camera's residency window holds only the map cells near it)
// makes the authored map objects within `radius` of `pos` (across the ground) resident before a
// script's question about them -- at a mission's start the window is often still elsewhere
// (A_in's H-barrier, a Livonia site's clearing, the buildings a site garrisons). A placement
// made resident stays, as a script's `object id` does. `wanted` judges the first placement of
// each model, so the others of a model not asked for stay unloaded. Nothing to do on a world
// loaded whole.
void ArmaResolveMapObjects(Vector3Par pos, float radius, const std::function<bool(Object*)>& wanted)
{
    if (!GLandscape || GLandscape->ModernObjectPlacements().empty() || !(radius > 0.0f))
        return;
    const auto& placements = GLandscape->ModernObjectPlacements();
    std::unordered_map<uint32_t, bool> modelWanted;
    const float r2 = radius * radius;
    // a bound per question: `nearestObjects [pos, [], 1000]` must not load a town's every bush
    constexpr int kMaxResolved = 1500;
    int resolved = 0;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, radius);
    for (int x = xMin; x <= xMax && resolved < kMaxResolved; x++)
        for (int z = zMin; z <= zMax && resolved < kMaxResolved; z++)
            for (uint32_t index : GLandscape->ModernObjectCell(x, z))
            {
                if (resolved >= kMaxResolved)
                    break;
                if (index >= placements.size())
                    continue;
                const auto& pl = placements[index];
                if (pl.id < 0 || pl.resident)
                    continue;
                const float dx = pl.rows[9] - pos.X(), dz = pl.rows[11] - pos.Z();
                if (dx * dx + dz * dz > r2)
                    continue;
                if (const auto known = modelWanted.find(pl.modelIndex); known != modelWanted.end() && !known->second)
                    continue;
                Object* obj = GLandscape->ResolvePlacement(index, false);
                if (!obj)
                    continue;
                ++resolved;
                if (modelWanted.find(pl.modelIndex) == modelWanted.end())
                    modelWanted[pl.modelIndex] = wanted(obj);
            }
    static int logged = 0;
    if (resolved > 0 && logged < 40)
    {
        ++logged;
        LOG_INFO(Mission, "Arma: {} map objects within {:.0f} m of {:.0f},{:.0f} made resident for a script{}",
                 resolved, radius, pos.X(), pos.Z(), resolved >= kMaxResolved ? " (bound reached)" : "");
    }
}

// createVehicle of an Arma 2/3 ammunition class (a bomb, shell, rocket, smoke or flare a script
// drops for an explosion or a signal -- "Bo_GBU12_LGB", "Sh_82mm_AMOS", "SmokeShellRed",
// "F_40mm_White"): the CWA round of its kind at that spot, falling from rest as the Arma one
// does, so it goes off where it lands. False for anything that is not such a class.
bool ArmaCreateAmmo(const GameState* state, const RString& armaClass, GameValuePar where, GameValue& result)
{
    if (ScriptDialectGame() < 2 || armaClass.GetLength() == 0)
        return false;
    if (Arma1Compat::FindConfigClass("CfgVehicles", armaClass))
        return false;
    const ParamEntry* ammo = Arma1Compat::FindConfigClass("CfgAmmo", armaClass);
    const ParamEntry* cwaAmmo = Pars.FindEntry("CfgAmmo");
    if (!ammo || !ammo->IsClass() || !cwaAmmo)
        return false;
    const auto text = [&](const char* key) {
        const ParamEntry* e = ammo->FindEntry(key);
        std::string v = e && !e->IsClass() && !e->IsArray() ? std::string((const char*)(RStringB)*e) : std::string();
        for (char& c : v)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        return v;
    };
    const auto number = [&](const char* key) {
        const ParamEntry* e = ammo->FindEntry(key);
        return e && !e->IsClass() && !e->IsArray() ? static_cast<float>(*e) : 0.0f;
    };
    std::string name = (const char*)armaClass;
    for (char& c : name)
        c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    const std::string sim = text("simulation");
    const auto colour = [&](const char* plain, const char* red, const char* green, const char* yellow) {
        return name.find("red") != std::string::npos      ? std::vector<const char*>{red, plain}
               : name.find("green") != std::string::npos  ? std::vector<const char*>{green, plain}
               : name.find("yellow") != std::string::npos ? std::vector<const char*>{yellow, plain}
                                                          : std::vector<const char*>{plain};
    };
    std::vector<const char*> kinds;
    const float indirect = number("indirectHit");
    if (sim == "shotsmoke" || sim == "shotsmokex")
        kinds = colour("SmokeShell", "SmokeShellRed", "SmokeShellGreen", "SmokeShell");
    else if (sim == "shotilluminating")
        kinds = colour("Flare", "FlareRed", "FlareGreen", "FlareYellow");
    else if (sim == "shotbullet" || sim == "shotspread")
        kinds = {"Bullet12_7", "Bullet7_6"};
    else if (sim == "shotmine" || sim == "shotboundingmine" || sim == "shotdirectionalbomb")
        kinds = {"Mine", "MineE"};
    else if (name.rfind("bo_", 0) == 0 || indirect >= 100.0f)
        kinds = {"LaserGuidedBomb", "Shell120", "Heat120"};
    else if (indirect >= 25.0f)
        kinds = {"Shell120", "Shell73"};
    else if (indirect >= 8.0f)
        kinds = {"Shell73", "Grenade"};
    else
        kinds = {"Grenade", "Shell73"};
    const char* chosen = nullptr;
    for (const char* k : kinds)
        if (cwaAmmo->FindEntry(k))
        {
            chosen = k;
            break;
        }
    Vector3 pos;
    if (!chosen || !GetPos(state, pos, where))
        return false;
    Ref<EntityType> type = VehicleTypes.New(chosen);
    AmmoType* aType = dynamic_cast<AmmoType*>(type.GetRef());
    Shot* shot = aType ? NewShot(nullptr, aType, nullptr) : nullptr;
    if (!shot)
        return false;
    const Vector3 speed(0.0f, -0.5f, 0.0f);
    shot->SetOrient(speed.Normalized(), VForward);
    shot->SetSpeed(speed);
    shot->SetPosition(pos);
    GWorld->AddFastVehicle(shot);
    static int logged = 0;
    if (logged++ < 30)
        LOG_INFO(Mission, "Arma: createVehicle '{}' ({} ammunition) makes a CWA '{}' at {:.0f},{:.0f}", (const char*)armaClass,
                 sim.empty() ? std::string("its") : sim, chosen, pos.X(), pos.Z());
    result = GameValueExt(shot);
    return true;
}

namespace
{

GameValue A3NearestTerrainObjects(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    GameValue result = EmptyArray(state);
    Vector3 pos;
    if (a.Size() < 3 || !AglPoint(a[0], pos))
        return result;
    std::unordered_set<std::string> wanted;
    if (const GameValue* types = Arg(a, 1, GameArray))
    {
        const GameArrayType& t = *types;
        for (int i = 0; i < t.Size(); i++)
            if (t[i].GetType() == GameString)
            {
                std::string w = Upper((const char*)RString(t[i]));
                if (w == "SMALLTREE")
                    w = "SMALL TREE";
                else if (w == "VIEWTOWER")
                    w = "VIEW-TOWER";
                wanted.insert(w);
            }
    }
    const float radius = std::max(0.0f, ScalarArg(a, 2, 0));
    const bool sort = BoolArg(a, 3, true);
    const bool flat = BoolArg(a, 4, false);

    std::unordered_map<const LODShape*, bool> ofKind; // models are shared by many objects
    std::vector<std::pair<float, Object*>> found;
    const auto isOfKind = [&](const LODShape* shape) {
        if (wanted.empty())
            return true;
        if (!shape)
            return false;
        auto it = ofKind.find(shape);
        if (it == ofKind.end())
            it = ofKind.emplace(shape, wanted.count(MapClassOf(shape)) != 0).first;
        return it->second;
    };
    // a streamed world's map objects around the point, resident or not (ArmaResolveMapObjects)
    ArmaResolveMapObjects(pos, radius, [&](Object* obj) { return isOfKind(obj->GetShape()); });
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, radius);
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                Object* obj = list[i];
                if (!obj || (obj->GetType() != Primary && obj->GetType() != Network))
                    continue;
                const Vector3 p = obj->Position();
                const float dx = p.X() - pos.X(), dz = p.Z() - pos.Z(), dy = flat ? 0 : p.Y() - pos.Y();
                const float d2 = dx * dx + dy * dy + dz * dz;
                if (d2 > radius * radius || !isOfKind(obj->GetShape()))
                    continue;
                found.emplace_back(d2, obj);
            }
        }
    }
    if (sort)
        std::stable_sort(found.begin(), found.end(), [](const auto& l, const auto& r) { return l.first < r.first; });
    GameArrayType& out = result;
    for (const auto& f : found)
        out.Add(GameValueExt(f.second));
    if (LogOnce())
        LOG_INFO(Mission, "Arma 3: nearestTerrainObjects at {:.0f},{:.0f} r {:.0f} ({} types) -> {} objects", pos.X(),
                 pos.Z(), radius, wanted.size(), found.size());
    return result;
}

// terrainIntersectASL [p1, p2]
GameValue A3TerrainIntersectASL(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e;
    return GameValue(a.Size() >= 2 && AslPoint(a[0], b) && AslPoint(a[1], e) && TerrainHit(b, e, nullptr));
}

// terrainIntersect [p1, p2] (AGL)
GameValue A3TerrainIntersect(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e;
    return GameValue(a.Size() >= 2 && AglPoint(a[0], b) && AglPoint(a[1], e) && TerrainHit(b, e, nullptr));
}

// terrainIntersectAtASL [p1, p2] -> where, or [0,0,0]
GameValue A3TerrainIntersectAtASL(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e, at;
    if (a.Size() >= 2 && AslPoint(a[0], b) && AslPoint(a[1], e) && TerrainHit(b, e, &at))
        return AslArray(state, at);
    return AslArray(state, Vector3(0, 0, 0));
}

// lineIntersects [p1, p2, ignore, ignore2] -- any object (view geometry)
GameValue A3LineIntersects(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e;
    if (a.Size() < 2 || !AslPoint(a[0], b) || !AslPoint(a[1], e))
        return GameValue(false);
    std::vector<LineHit> hits;
    ObjectHits(b, e, ObjectArg(a, 2), ObjectArg(a, 3), ObjIntersectView, false, ObjIntersectView, Kinds::All, hits);
    return GameValue(!hits.empty());
}

// lineIntersectsWith [p1, p2, ignore, ignore2, sort = false]
GameValue A3LineIntersectsWith(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e;
    if (a.Size() < 2 || !AslPoint(a[0], b) || !AslPoint(a[1], e))
        return EmptyArray(state);
    std::vector<LineHit> hits;
    ObjectHits(b, e, ObjectArg(a, 2), ObjectArg(a, 3), ObjIntersectView, false, ObjIntersectView, Kinds::All, hits);
    return ObjectArray(state, UniqueObjects(hits, BoolArg(a, 4, false)));
}

// lineIntersectsObjs [p1, p2, with, ignore, sort = false, flags = 0]
//   flags: 1 first contact only, 8 nearest only, 16 static objects only, 32 dynamic only
//   (the water flags are not interpreted)
GameValue A3LineIntersectsObjs(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    Vector3 b, e;
    if (a.Size() < 2 || !AslPoint(a[0], b) || !AslPoint(a[1], e))
        return EmptyArray(state);
    const int flags = static_cast<int>(ScalarArg(a, 5, 0));
    const Kinds kinds = (flags & 16) ? Kinds::Static : (flags & 32) ? Kinds::Dynamic : Kinds::All;
    std::vector<LineHit> hits;
    ObjectHits(b, e, ObjectArg(a, 2), ObjectArg(a, 3), ObjIntersectView, false, ObjIntersectView, kinds, hits);
    const bool nearest = (flags & 8) != 0;
    std::vector<Object*> objects = UniqueObjects(hits, BoolArg(a, 4, false) || nearest);
    if ((nearest || (flags & 1)) && objects.size() > 1)
        objects.resize(1);
    return ObjectArray(state, objects);
}

// lineIntersectsSurfaces [p1, p2, ignore, ignore2, sort = true, maxResults = 1, LOD1 = "VIEW",
//                         LOD2 = "FIRE", unique = true]
//   -> [[positionASL, normal, object, parentObject, selections, bisurf], ...]; the terrain is a
//      surface too (object objNull)
GameValue A3LineIntersectsSurfaces(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    GameValue result = EmptyArray(state);
    Vector3 b, e;
    if (a.Size() < 2 || !AslPoint(a[0], b) || !AslPoint(a[1], e))
        return result;
    const bool sort = BoolArg(a, 4, true);
    const int maxResults = static_cast<int>(ScalarArg(a, 5, 1));
    const bool unique = BoolArg(a, 8, true);
    ObjIntersect lod1 = ObjIntersectView, lod2 = ObjIntersectFire; // Arma's defaults
    const GameValue* lodArg1 = Arg(a, 6, GameString);
    const GameValue* lodArg2 = Arg(a, 7, GameString);
    const bool has1 = !lodArg1 || LodType(lodArg1, lod1);
    const bool has2 = !lodArg2 || LodType(lodArg2, lod2);
    std::vector<LineHit> hits;
    if (has1)
        ObjectHits(b, e, ObjectArg(a, 2), ObjectArg(a, 3), lod1, has2, lod2, Kinds::All, hits);
    else if (has2)
        ObjectHits(b, e, ObjectArg(a, 2), ObjectArg(a, 3), lod2, false, lod2, Kinds::All, hits);
    const float len = (e - b).Size();
    Vector3 ground;
    if (len > 1e-4f && TerrainHit(b, e, &ground))
        hits.push_back({std::clamp(ground.Distance(b) / len, 0.0f, 1.0f), nullptr,
                        TerrainNormal(ground.X(), ground.Z())});
    if (sort)
        std::stable_sort(hits.begin(), hits.end(), [](const LineHit& l, const LineHit& r) { return l.t < r.t; });
    std::unordered_set<Object*> seen;
    bool terrainSeen = false;
    GameArrayType& out = result;
    for (const LineHit& h : hits)
    {
        if (maxResults > 0 && out.Size() >= maxResults)
            break;
        if (unique)
        {
            if (!h.object)
            {
                if (terrainSeen)
                    continue;
                terrainSeen = true;
            }
            else if (!seen.insert(h.object).second)
                continue;
        }
        GameValue row = state->CreateGameValue(GameArray);
        GameArrayType& r = row;
        r.Add(AslArray(state, b + (e - b) * h.t));
        GameValue normal = state->CreateGameValue(GameArray);
        GameArrayType& n = normal;
        n.Add(GameValue(h.normal.X()));
        n.Add(GameValue(h.normal.Z()));
        n.Add(GameValue(h.normal.Y()));
        r.Add(normal);
        r.Add(GameValueExt(h.object));
        r.Add(GameValueExt(h.object));
        r.Add(EmptyArray(state));
        r.Add(GameValue(RString("")));
        out.Add(row);
    }
    return result;
}

// [ignore, LOD, ignore2] checkVisibility [p1, p2] -> 0..1
//   (a bare object on the left is the object to ignore)
GameValue A3CheckVisibility(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& r = oper2;
    Vector3 b, e;
    if (r.Size() < 2 || !AslPoint(r[0], b) || !AslPoint(r[1], e))
        return GameValue(0.0f);
    ObjIntersect type = ObjIntersectView;
    Object* ignore1 = nullptr;
    Object* ignore2 = nullptr;
    if (oper1.GetType() == GameObject)
        ignore1 = GetObject(oper1);
    else
    {
        const GameArrayType& l = oper1;
        ignore1 = ObjectArg(l, 0);
        ignore2 = ObjectArg(l, 2);
        if (const GameValue* lod = Arg(l, 1, GameString); lod && !LodType(lod, type))
            return GameValue(TerrainHit(b, e, nullptr) ? 0.0f : 1.0f); // "NONE": the ground only
    }
    // (a target radius of 0 would read as covered by the first ground cell: Landscape::Visible)
    const float vis = GLandscape->Visible(b, e, 0.1f, ignore1, ignore2, type);
    return GameValue(std::clamp(vis, 0.0f, 1.0f));
}

// The room a vehicle class needs round its position, by its kind.
float RoomFor(const RString& type)
{
    if (type.GetLength() == 0)
        return 1.0f;
    static const std::pair<const char*, float> kKinds[] = {{"Man", 0.7f},       {"Plane", 12.0f}, {"Helicopter", 9.0f},
                                                          {"Ship", 6.0f},      {"Tank", 5.0f},   {"Car", 3.5f},
                                                          {"StaticWeapon", 1.5f}};
    for (const auto& k : kKinds)
        if (A1TypeIsKindOf(type, RString(k.first), true))
            return k.second;
    return 2.0f;
}

// center findEmptyPosition [minDistance, maxDistance, vehicleType] -> AGL position or []
GameValue A3FindEmptyPosition(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const GameArrayType& p = oper2;
    Vector3 center;
    if (!AglPoint(oper1, center))
        return EmptyArray(state);
    const float minD = std::max(0.0f, ScalarArg(p, 0, 0));
    const float maxD = std::max(minD, ScalarArg(p, 1, minD));
    const GameValue* typeArg = Arg(p, 2, GameString);
    const RString type = typeArg ? RString(*typeArg) : RString();
    const float room = RoomFor(type);
    const bool ship = type.GetLength() > 0 && A1TypeIsKindOf(type, RString("Ship"), true);
    const float step = std::max(1.0f, room);
    for (float r = minD; r <= maxD + 1e-3f; r += step)
    {
        const int around = r < 0.5f ? 1 : std::max(6, static_cast<int>(6.2831853f * r / step));
        for (int k = 0; k < around; k++)
        {
            const float ang = 6.2831853f * k / around;
            const float x = center.X() + std::sin(ang) * r, z = center.Z() + std::cos(ang) * r;
            if (OverWater(x, z) != ship)
                continue;
            const Vector3 at(x, GLandscape->SurfaceY(x, z), z);
            if (Occupied(at, room, nullptr))
                continue;
            GameValue result = state->CreateGameValue(GameArray);
            GameArrayType& a = result;
            a.Add(GameValue(x));
            a.Add(GameValue(z));
            a.Add(GameValue(0.0f));
            return result;
        }
    }
    return EmptyArray(state);
}

// stance unit -> "STAND", "CROUCH", "PRONE", "UNDEFINED" (in a vehicle, dead), "" (no man)
GameValue A3Stance(const GameState*, GameValuePar oper1)
{
    const Man* man = dyn_cast<Man>(GetObject(oper1));
    if (!man)
        return GameValue(RString(""));
    const AIUnit* unit = man->Brain();
    if ((unit && unit->GetVehicleIn()) || man->IsDammageDestroyed())
        return GameValue(RString("UNDEFINED"));
    const int pos = man->StanceUpDegree();
    if (pos >= ManPosBinocLying && pos <= ManPosHandGunLying)
        return GameValue(RString("PRONE"));
    if (pos == ManPosCrouch || pos == ManPosHandGunCrouch)
        return GameValue(RString("CROUCH"));
    return GameValue(RString(pos == ManPosDead ? "UNDEFINED" : "STAND"));
}

// getMissionPath "file" -> the running mission's folder + file
GameValue A3GetMissionPath(const GameState*, GameValuePar oper1)
{
    return GameValue(GetMissionDirectory() + RString(oper1));
}

// playSound3D [file, source, isInside, positionASL, volume, pitch, distance, offset, local]
//   file from the game root ("a3\sounds_f\...", with its extension or without), or the
//   mission's own (getMissionPath, or a name inside the mission folder); played once where
//   it is said, at the position given or at the source's.
GameValue A3PlaySound3D(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 1 || a[0].GetType() != GameString || !GSoundScene)
        return GameValue();
    const std::string asked = (const char*)RString(a[0]);
    std::string file = Arma1Compat::Arma3SoundFile(asked);
    if (file.empty())
    {
        const std::string inMission = std::string((const char*)GetMissionDirectory()) + asked;
        file = Arma1Compat::Arma3SoundFile(inMission);
        if (file.empty() && QIFStreamB::FileExist(inMission.c_str()))
            file = inMission;
    }
    Object* source = ObjectArg(a, 1);
    Vector3 pos;
    const GameValue* at = Arg(a, 3, GameArray);
    const bool placed = (at && AslPoint(*at, pos)) || (source && (pos = source->WorldPosition(), true));
    static int logs = 20;
    if (logs > 0)
    {
        --logs;
        LOG_INFO(Mission, "Arma 3: playSound3D {} -> {}", asked, file.empty() ? "not found" : placed ? file : "no position");
    }
    if (file.empty() || !placed)
        return GameValue();
    const float volume = std::max(0.0f, ScalarArg(a, 4, 1.0f));
    const float pitch = std::max(0.01f, ScalarArg(a, 5, 1.0f));
    const Entity* moving = dyn_cast<Entity>(source);
    GSoundScene->OpenAndPlayOnce(GetSoundName(RString(file.c_str())), pos, moving ? moving->Speed() : VZero, volume,
                                 pitch);
    return GameValue();
}

// alpha bezierInterpolation [p0, p1, ..., pn] -> the point at alpha (0..1) of the Bezier curve
// over the points (any dimension; De Casteljau). The camera paths of the cinematics
// (BIS_fnc_bezierInterpolate[Vector]) are built on it; it answered nil.
GameValue A3BezierInterpolation(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const float t = std::clamp(static_cast<float>(oper1), 0.0f, 1.0f);
    const GameArrayType& in = oper2;
    std::vector<std::vector<float>> pts;
    size_t dim = 0;
    for (int i = 0; i < in.Size(); i++)
    {
        if (in[i].GetType() != GameArray)
            continue;
        const GameArrayType& p = in[i];
        std::vector<float> v;
        for (int k = 0; k < p.Size(); k++)
            v.push_back(p[k].GetType() == GameScalar ? static_cast<float>(p[k]) : 0.0f);
        dim = std::max(dim, v.size());
        pts.push_back(std::move(v));
    }
    GameValue result = state->CreateGameValue(GameArray);
    if (pts.empty())
        return result;
    for (auto& v : pts)
        v.resize(dim, 0.0f);
    for (size_t n = pts.size(); n > 1; n--)
        for (size_t i = 0; i + 1 < n; i++)
            for (size_t k = 0; k < dim; k++)
                pts[i][k] = pts[i][k] + (pts[i + 1][k] - pts[i][k]) * t;
    GameArrayType& out = result;
    for (size_t k = 0; k < dim; k++)
        out.Add(GameValue(pts[0][k]));
    return result;
}

// difficultyOption "name" -> the option's value in Arma 3's default difficulty preset
// (CfgDifficultyPresets >> defaultPreset >> Options), 0 for an unknown option. It answered 0
// for everything, which hid e.g. the notifications that ask for an option.
GameValue A3DifficultyOption(const GameState*, GameValuePar oper1)
{
    const ParamEntry* root = Arma1Compat::ConfigRoot();
    const ParamEntry* presets = root ? root->FindEntry("CfgDifficultyPresets") : nullptr;
    if (!presets || !presets->IsClass())
        return GameValue(0.0f);
    std::string preset = "Regular";
    if (const ParamEntry* d = presets->FindEntry("defaultPreset"); d && !d->IsClass() && !d->IsArray())
        preset = (const char*)(RStringB)*d;
    const ParamEntry* cls = presets->FindEntry(preset.c_str());
    const ParamEntry* options = cls && cls->IsClass() ? cls->FindEntry("Options") : nullptr;
    const ParamEntry* value = options && options->IsClass() ? options->FindEntry(RString(oper1)) : nullptr;
    if (!value || value->IsClass() || value->IsArray())
        return GameValue(0.0f);
    return GameValue(static_cast<float>(*value));
}

// [muzzle device, pointer, optic, bipod] a weapon wears (its a3Attachments[], from the preset's
// LinkedItems), "" where it wears nothing -- the order of weaponAccessories and *WeaponItems.
GameValue AccessoriesOf(const GameState* state, const WeaponType* weapon)
{
    RString slots[4];
    const ParamEntry* attachments = weapon && weapon->_parClass ? weapon->_parClass->FindEntry("a3Attachments") : nullptr;
    if (attachments && attachments->IsArray())
        for (int i = 0; i + 2 < attachments->GetSize(); i += 3)
        {
            const std::string proxy = Upper((const char*)(RStringB)(*attachments)[i]);
            const int at = proxy.find("MUZZLE") != std::string::npos   ? 0
                           : proxy.find("SIDE") != std::string::npos   ? 1
                           : proxy.find("TOP") != std::string::npos    ? 2
                           : proxy.find("UNDER") != std::string::npos || proxy.find("BIPOD") != std::string::npos ? 3
                                                                       : -1;
            if (at >= 0)
                slots[at] = (RStringB)(*attachments)[i + 2];
        }
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    for (const RString& s : slots)
        out.Add(GameValue(s));
    return result;
}

const WeaponType* WeaponOfKind(const EntityAI* ai, int mask)
{
    for (int i = 0; ai && i < ai->NWeaponSystems(); i++)
        if (const WeaponType* w = ai->GetWeaponSystem(i); w && (w->_weaponType & mask))
            return w;
    return nullptr;
}

// The same for a man's weapon, with what a script put on it or took off it (Man::SetA3WeaponItem)
GameValue AccessoriesOf(const GameState* state, const EntityAI* ai, const WeaponType* weapon)
{
    const Man* man = dyn_cast<const Man>(ai);
    if (!man || !weapon)
        return AccessoriesOf(state, weapon);
    RString slots[4];
    for (const WeaponType::A3Attachment& a : man->A3AttachmentsOf(weapon))
    {
        const std::string proxy = Upper(a.proxy);
        const int at = proxy.find("MUZZLE") != std::string::npos ? 0
                       : proxy.find("SIDE") != std::string::npos ? 1
                       : proxy.find("TOP") != std::string::npos  ? 2
                                                                 : 3;
        slots[at] = a.item;
    }
    GameValue result = state->CreateGameValue(GameArray);
    GameArrayType& out = result;
    for (const RString& s : slots)
        out.Add(GameValue(s));
    return result;
}

// unit weaponAccessories "weapon"
GameValue A3WeaponAccessories(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    const EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    const RString name = oper2;
    const WeaponType* found = nullptr;
    for (int i = 0; ai && i < ai->NWeaponSystems() && !found; i++)
        if (const WeaponType* w = ai->GetWeaponSystem(i); w && Arma1Compat::ScriptWeaponMatches(w->GetName(), name))
            found = w;
    return AccessoriesOf(state, ai, found);
}

template <int Mask> GameValue A3WeaponItems(const GameState* state, GameValuePar oper1)
{
    const EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    return AccessoriesOf(state, ai, WeaponOfKind(ai, Mask)); // four "" without such a weapon
}

// unit addPrimaryWeaponItem "item" and the others: the item on (or off) that weapon, drawn on it
// (Man::SetA3WeaponItem; Kind 0 rifle, 1 launcher, 2 handgun)
template <int Kind, bool Add> GameValue A3WeaponItem(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    if (Man* man = dyn_cast<Man>(GetObject(oper1)))
    {
        const bool done = man->SetA3WeaponItem(Kind, RString(oper2), Add);
        static int logs = 20;
        if (logs > 0)
        {
            --logs;
            LOG_INFO(Mission, "Arma 3: {} {} {} -> {}", (const char*)man->GetDebugName(), Add ? "puts on" : "takes off",
                     (const char*)RString(oper2), done ? "done" : "no such weapon or slot");
        }
    }
    return GameValue();
}

// cameraView -> "INTERNAL", "EXTERNAL", "GUNNER" or "GROUP" (it answered "INTERNAL" always)
GameValue A3CameraView(const GameState*)
{
    const CameraType type = GWorld ? GWorld->GetCameraType() : CamInternal;
    return GameValue(RString(type == CamExternal ? "EXTERNAL"
                             : type == CamGunner ? "GUNNER"
                             : type == CamGroup  ? "GROUP"
                                                 : "INTERNAL"));
}

// unit setAmmo [weapon, count]: the rounds in the weapon's loaded magazine (at most its size)
GameValue A3SetAmmo(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    const GameArrayType& a = oper2;
    if (!ai || a.Size() < 2 || a[0].GetType() != GameString || a[1].GetType() != GameScalar)
        return GameValue();
    const RString name = a[0];
    const int count = std::max(0, static_cast<int>(static_cast<float>(a[1])));
    for (int i = 0; i < ai->NMagazineSlots(); i++)
    {
        const MagazineSlot& slot = ai->GetMagazineSlot(i);
        Magazine* magazine = slot._magazine;
        if (!magazine || !slot._weapon || !Arma1Compat::ScriptWeaponMatches(slot._weapon->GetName(), name))
            continue;
        magazine->_ammo = std::min(count, magazine->_type ? magazine->_type->_maxAmmo : count);
        return GameValue();
    }
    return GameValue();
}

// x random seed -> a number in [0, x) that is always the same for the same seed (a number, or a
// position [x, y(, z)]). Arma 3's site scripts shape their props with it (s_polana_24: "1 random
// _seed" was an unknown operator).
GameValue A3RandomSeeded(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    const float range = oper1;
    uint64_t h = 0x9E3779B97F4A7C15ull;
    const auto mix = [&h](float v) {
        uint32_t bits = 0;
        static_assert(sizeof(bits) == sizeof(v));
        std::memcpy(&bits, &v, sizeof(bits));
        h ^= bits + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h *= 0xBF58476D1CE4E5B9ull;
        h ^= h >> 31;
    };
    if (oper2.GetType() == GameScalar)
        mix(static_cast<float>(oper2));
    else if (oper2.GetType() == GameArray)
    {
        const GameArrayType& a = oper2;
        for (int i = 0; i < a.Size() && i < 3; i++)
            mix(a[i].GetType() == GameScalar ? static_cast<float>(a[i]) : 0.0f);
    }
    const double unit = static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0); // [0, 1)
    return GameValue(static_cast<float>(unit * range));
}

// assignedVehicle / assignedDriver / assignedGunner / assignedCommander / assignedVehicleRole:
// the vehicle a unit is assigned to and its seats' assignees, from the AI's own assignment
namespace
{
AIUnit* BrainOf(GameValuePar v)
{
    Person* person = dyn_cast<Person>(GetObject(v));
    return person ? person->Brain() : nullptr;
}

GameValue PersonOf(AIUnit* unit)
{
    return GameValueExt(unit ? static_cast<Object*>(unit->GetPerson()) : static_cast<Object*>(nullptr));
}
} // namespace

GameValue A3AssignedVehicle(const GameState*, GameValuePar oper1)
{
    AIUnit* unit = BrainOf(oper1);
    return GameValueExt(unit ? static_cast<Object*>(unit->VehicleAssigned()) : static_cast<Object*>(nullptr));
}

template <int Seat> GameValue A3AssignedSeat(const GameState*, GameValuePar oper1)
{
    Transport* veh = dyn_cast<Transport>(GetObject(oper1));
    if (!veh)
        return PersonOf(nullptr);
    return PersonOf(Seat == 0 ? veh->GetDriverAssigned() : Seat == 1 ? veh->GetGunnerAssigned() : veh->GetCommanderAssigned());
}

GameValue A3AssignedVehicleRole(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    AIUnit* unit = BrainOf(oper1);
    Transport* veh = unit ? unit->VehicleAssigned() : nullptr;
    if (!veh)
        return result;
    GameArrayType& role = result;
    // Arma 3's turret paths: the gunner's [0], a tank commander's [0,0]
    const auto turret = [&](std::initializer_list<float> path) {
        role.Add(GameValue(RString("Turret")));
        GameValue p = state->CreateGameValue(GameArray);
        GameArrayType& a = p;
        for (float i : path)
            a.Add(GameValue(i));
        role.Add(p);
    };
    if (veh->GetDriverAssigned() == unit)
        role.Add(GameValue(RString("Driver")));
    else if (veh->GetGunnerAssigned() == unit)
        turret({0.0f});
    else if (veh->GetCommanderAssigned() == unit)
        turret({0.0f, 0.0f});
    else
        role.Add(GameValue(RString("Cargo")));
    return result;
}

// unit targetsQuery [ignore, side, type, position, maxAge] -> [[accuracy, target, side, type,
// position, age], ...]: what the unit's group knows (the targets its AI fights with), most
// accurate first. Side sideUnknown and type "" take any; maxAge <= 0 any age.
GameValue A3TargetsQuery(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue result = state->CreateGameValue(GameArray);
    Object* who = GetObject(oper1);
    AIUnit* unit = nullptr;
    if (Person* person = dyn_cast<Person>(who))
        unit = person->Brain();
    else if (EntityAI* ai = dyn_cast<EntityAI>(who))
        unit = ai->CommanderUnit();
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    if (!grp)
        return result;
    const GameArrayType& q = oper2;
    const Object* ignore = q.Size() > 0 && q[0].GetType() == GameObject ? GetObject(q[0]) : nullptr;
    const TargetSide side = q.Size() > 1 && q[1].GetType() == GameSide ? GetSide(q[1]) : TSideUnknown;
    const RString kind = q.Size() > 2 && q[2].GetType() == GameString ? RString(q[2]) : RString();
    const float maxAge = q.Size() > 4 && q[4].GetType() == GameScalar ? static_cast<float>(q[4]) : 0.0f;
    std::vector<std::pair<float, GameValue>> rows;
    const TargetList& list = grp->GetTargetList();
    for (int i = 0; i < list.Size(); i++)
    {
        const Target* t = list[i];
        if (!t || !t->IsKnown() || t->vanished)
            continue;
        Object* target = static_cast<Object*>(t->idExact.GetLink());
        if (!target || target == ignore)
            continue;
        if (side != TSideUnknown && t->side != side)
            continue;
        const RString typeName = t->type ? Arma1Compat::ScriptClassName(RString((const char*)t->type->GetName())) : RString();
        if (kind.GetLength() > 0 && !(t->type && A1TypeIsKindOf(RString((const char*)t->type->GetName()), kind, false)))
            continue;
        const float age = std::max(0.0f, Glob.time - t->lastSeen);
        if (maxAge > 0.0f && age > maxAge)
            continue;
        const float accuracy = std::clamp(t->FadingAccuracy(), 0.0f, 1.0f);
        GameValue row = state->CreateGameValue(GameArray);
        GameArrayType& r = row;
        r.Add(GameValue(accuracy));
        r.Add(GameValueExt(target));
        r.Add(CreateGameSide(t->side));
        r.Add(GameValue(typeName));
        GameValue pos = state->CreateGameValue(GameArray);
        GameArrayType& xyz = pos;
        xyz.Add(GameValue(t->position.X()));
        xyz.Add(GameValue(t->position.Z()));
        xyz.Add(GameValue(t->position.Y() - GLandscape->SurfaceY(t->position.X(), t->position.Z())));
        r.Add(pos);
        r.Add(GameValue(age));
        rows.emplace_back(accuracy, row);
    }
    std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    GameArrayType& out = result;
    for (const auto& row : rows)
        out.Add(row.second);
    return result;
}

// object setUserActionText [id, text, ...]: an addAction's title changed (its structured-text
// tags dropped, as addAction drops them: the action menu draws plain text)
GameValue A3SetUserActionText(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* veh = dyn_cast<EntityAI>(GetObject(oper1));
    const GameArrayType& a = oper2;
    if (!veh || a.Size() < 2 || a[0].GetType() != GameScalar || a[1].GetType() != GameString)
        return NOTHING;
    const UserActionDescription* action = veh->FindUserAction(toInt(static_cast<float>(a[0])));
    if (!action)
        return NOTHING;
    const std::string in = (const char*)RString(a[1]);
    std::string out;
    for (size_t i = 0; i < in.size(); i++)
    {
        const size_t close = in[i] == '<' ? in.find('>', i) : std::string::npos;
        if (close == std::string::npos)
            out.push_back(in[i]);
        else
            i = close;
    }
    // the entity's own action list; FindUserAction only hands it out read-only
    const_cast<UserActionDescription*>(action)->text = RString(out.c_str());
    return NOTHING;
}

GameValue A3IsObjectHidden(const GameState*, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    return GameValue(obj && obj->ScriptHidden());
}
} // namespace

// obj hideObject bool / hideObject obj (Arma 2 and 3; GameStateExtA2 registers them)
GameValue ArmaHideObject(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    SetHidden(GetObject(oper1), static_cast<bool>(oper2));
    return GameValue();
}

GameValue ArmaHideObjectUnary(const GameState*, GameValuePar oper1)
{
    SetHidden(GetObject(oper1), true);
    return GameValue();
}

// createAgent [type, ...] under --arma3: an agent carried with its own model (an animal that
// walks, A1x_<class>) starts its agent tasks, as one placed in the mission does
// (ArcadeTemplate: "[this] call {(_this select 0) execFSM ...}").
void ArmaStartAgentTasks(GameValuePar agent, GameValuePar createArgs)
{
    Object* obj = GetObject(agent);
    const Entity* entity = dyn_cast<Entity>(obj);
    const EntityType* type = entity ? entity->GetNonAIType() : nullptr;
    if (!type || _strnicmp(type->GetName(), "A1x_", 4) != 0 || createArgs.GetType() != GameArray)
        return;
    const GameArrayType& a = createArgs;
    if (a.Size() < 1 || a[0].GetType() != GameString)
        return;
    const RString code = Arma1Compat::Arma2AgentTasks(RString(a[0]));
    if (code.GetLength() == 0)
        return;
    GameState* gs = GWorld->GetGameState();
    gs->VarSet("this", agent, true);
    gs->Execute(RString("[this] call {") + code + RString("}"));
}

// World::CleanUpDeinit: the map objects the mission hid stand again for the next one.
void ArmaRestoreHiddenObjects()
{
    if (g_hiddenMapObjects.empty())
        return;
    int shown = 0;
    for (HiddenMapObject& h : g_hiddenMapObjects)
    {
        Object* obj = h.object.GetLink();
        if (!obj || !obj->ScriptHidden())
            continue;
        // Only the flag: this also runs as the game shuts down, when the renderer may be half
        // gone. Shown again, a static is drawn by the CPU walk; object streaming hands it back
        // to the GPU-driven scene the next time its cell is admitted.
        obj->SetScriptHidden(false);
        ++shown;
    }
    g_hiddenMapObjects.clear();
    g_logBudget = 60;
    g_hideLogs = 40;
    LOG_INFO(Mission, "Arma: {} map object(s) the mission hid are shown again", shown);
}

// Registered by Arma3RegisterScriptCommands before its macros and stubs: of two forms with the
// same arguments the first registered is the one used.
void RegisterArma3WorldCommands()
{
    GGameState.NewFunction(GameFunction(GameArray, "nearestTerrainObjects", A3NearestTerrainObjects, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "terrainIntersect", A3TerrainIntersect, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "terrainIntersectASL", A3TerrainIntersectASL, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "terrainIntersectAtASL", A3TerrainIntersectAtASL, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "lineIntersects", A3LineIntersects, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "lineIntersectsWith", A3LineIntersectsWith, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "lineIntersectsObjs", A3LineIntersectsObjs, GameArray));
    GGameState.NewFunction(GameFunction(GameArray, "lineIntersectsSurfaces", A3LineIntersectsSurfaces, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "isObjectHidden", A3IsObjectHidden, GameObject));
    GGameState.NewOperator(
        GameOperator(GameNothing, "setUserActionText", function, A3SetUserActionText, GameObject, GameArray));
    GGameState.NewOperator(GameOperator(GameArray, "targetsQuery", function, A3TargetsQuery, GameObject, GameArray));
    GGameState.NewFunction(GameFunction(GameObject, "assignedVehicle", A3AssignedVehicle, GameObject));
    GGameState.NewFunction(GameFunction(GameObject, "assignedDriver", A3AssignedSeat<0>, GameObject));
    GGameState.NewFunction(GameFunction(GameObject, "assignedGunner", A3AssignedSeat<1>, GameObject));
    GGameState.NewFunction(GameFunction(GameObject, "assignedCommander", A3AssignedSeat<2>, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "assignedVehicleRole", A3AssignedVehicleRole, GameObject));
    GGameState.NewFunction(GameFunction(GameString, "stance", A3Stance, GameObject));
    GGameState.NewFunction(GameFunction(GameScalar, "difficultyOption", A3DifficultyOption, GameString));
    GGameState.NewNularOp(GameNular(GameString, "cameraView", A3CameraView));
    GGameState.NewOperator(GameOperator(GameScalar, "random", function, A3RandomSeeded, GameScalar, GameScalar | GameArray));
    GGameState.NewOperator(GameOperator(GameNothing, "setAmmo", function, A3SetAmmo, GameObject, GameArray));
    GGameState.NewOperator(
        GameOperator(GameArray, "weaponAccessories", function, A3WeaponAccessories, GameObject, GameString));
    GGameState.NewFunction(GameFunction(GameArray, "primaryWeaponItems", A3WeaponItems<MaskSlotPrimary>, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "secondaryWeaponItems", A3WeaponItems<MaskSlotSecondary>, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "handgunItems", A3WeaponItems<MaskSlotHandGun>, GameObject));
    GGameState.NewOperator(
        GameOperator(GameNothing, "addPrimaryWeaponItem", function, A3WeaponItem<0, true>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameNothing, "removePrimaryWeaponItem", function, A3WeaponItem<0, false>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameNothing, "addSecondaryWeaponItem", function, A3WeaponItem<1, true>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameNothing, "removeSecondaryWeaponItem", function, A3WeaponItem<1, false>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameNothing, "addHandgunItem", function, A3WeaponItem<2, true>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameNothing, "removeHandgunItem", function, A3WeaponItem<2, false>, GameObject, GameString));
    GGameState.NewOperator(
        GameOperator(GameArray, "bezierInterpolation", function, A3BezierInterpolation, GameScalar, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "getMissionPath", A3GetMissionPath, GameString));
    GGameState.NewFunction(GameFunction(GameNothing, "playSound3D", A3PlaySound3D, GameArray));
    GGameState.NewOperator(
        GameOperator(GameScalar, "checkVisibility", function, A3CheckVisibility, GameArray | GameObject, GameArray));
    GGameState.NewOperator(
        GameOperator(GameArray, "findEmptyPosition", function, A3FindEmptyPosition, GameArray | GameObject, GameArray));
}
