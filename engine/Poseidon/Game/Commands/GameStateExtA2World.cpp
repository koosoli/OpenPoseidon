// Arma 2 script commands about the world around a unit, needed by Arma 2's own FSMs and
// modules (ALICE, SILVIE, the ambient animals and combat, SOM, the missions' own FSMs):
//
//   pos isFlatEmpty [minDist, precisePos, maxGradient, gradientRadius, onWater, onShore, skip]
//       the position when the place is flat and free enough, else []
//   pos nearObjectsReady radius        true: the objects of the area are always loaded here
//   selectBestPlaces [pos, radius, expression, precision, sourcesCount]
//       [[pos, value], ...]: the places in the area that score best by the expression over
//       meadow, forest, trees, houses, sea, hills, night, rain, windy, deadBody, waterDepth
//   unit nearTargets range             [[pos, type, side, cost, object, accuracy], ...] of the
//                                      targets the unit's group knows within range
//   triggerText trigger, triggerActivation trigger
//   unit setUnconscious bool           kept per unit (no unconscious move set here yet)
//   group setGroupIcon [id, icon, ...] (group icons are not drawn by this engine)
//   removeAllItems unit                the special items (map, compass, watch, radio, GPS)
//
// Run 39 (2026-10-24) listed these as the commands Arma 2's FSMs lack once they run.

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Modules/Modules.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/World/Detection/Detector.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>

#include <algorithm>
#include <functional>
#include <cctype>
#include <cmath>
#include <map>
#include <string>
#include <vector>

using namespace Poseidon;

// a streamed world's map objects in range made resident first (GameStateExtA3World.cpp)
void ArmaResolveMapObjects(Vector3Par pos, float radius, const std::function<bool(Object*)>& wanted);

namespace
{
std::string LowerShapeName(const Object* obj)
{
    const LODShapeWithShadow* shape = obj ? obj->GetShape() : nullptr;
    std::string n = shape ? std::string((const char*)shape->GetName()) : std::string();
    for (char& c : n)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return n;
}

bool IsTree(const Object* obj)
{
    const std::string n = LowerShapeName(obj);
    return n.find("\\tree") != std::string::npos || n.find("\\str_") != std::string::npos ||
           n.find("\\les") != std::string::npos || n.find("\\t_") != std::string::npos;
}

template <class F> void ForObjectsNear(Vector3Par pos, float radius, F&& f)
{
    if (!GLandscape)
        return;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, radius);
    for (int x = xMin; x <= xMax; x++)
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
                if (Object* obj = list[i])
                    f(obj);
        }
}

bool IsWater(float x, float z)
{
    return GLandscape && GLandscape->SurfaceY(x, z) < 0.0f;
}

float NumberOr(const GameArrayType& a, int i, float fallback)
{
    return i < a.Size() && a[i].GetType() == GameScalar ? static_cast<float>(a[i]) : fallback;
}

GameValue ScriptPos(const GameState* state, float x, float z)
{
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& a = v;
    a.Add(GameValue(x));
    a.Add(GameValue(z));
    a.Add(GameValue(0.0f));
    return v;
}

// pos isFlatEmpty [minDist, precisePos, maxGradient, gradientRadius, onWater, onShore, skipObj]
GameValue A2IsFlatEmpty(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue empty = state->CreateGameValue(GameArray);
    Vector3 pos;
    if (!GLandscape || !GetPos(state, pos, oper1))
        return empty;
    const GameArrayType& p = oper2;
    const float minDist = NumberOr(p, 0, -1.0f);
    const float maxGradient = NumberOr(p, 2, -1.0f);
    const float gradientRadius = NumberOr(p, 3, 0.0f);
    const int onWater = static_cast<int>(NumberOr(p, 4, 0.0f));
    const bool onShore = p.Size() > 5 && p[5].GetType() == GameBool && static_cast<bool>(p[5]);
    Object* skip = p.Size() > 6 && p[6].GetType() == GameObject ? GetObject(p[6]) : nullptr;

    const bool water = IsWater(pos.X(), pos.Z());
    if ((onWater == 0 && water) || (onWater == 2 && !water))
        return empty;
    if (onShore)
    {
        bool shore = water;
        for (int k = 0; k < 8 && !shore; k++)
        {
            const float a = k * 0.785398f;
            shore = IsWater(pos.X() + 25.0f * std::cos(a), pos.Z() + 25.0f * std::sin(a));
        }
        if (!shore)
            return empty;
    }
    if (maxGradient >= 0.0f && gradientRadius > 0.0f)
    {
        const float h0 = GLandscape->SurfaceY(pos.X(), pos.Z());
        for (int k = 0; k < 8; k++)
        {
            const float a = k * 0.785398f;
            const float h = GLandscape->SurfaceY(pos.X() + gradientRadius * std::cos(a),
                                                 pos.Z() + gradientRadius * std::sin(a));
            if (std::abs(h - h0) > maxGradient)
                return empty;
        }
    }
    if (minDist >= 0.0f)
    {
        bool blocked = false;
        // the map's objects there, also where the camera has not streamed them in yet
        ArmaResolveMapObjects(pos, minDist + 15.0f, [](Object*) { return true; });
        ForObjectsNear(pos, minDist + 30.0f, [&](Object* obj) {
            if (blocked || obj == skip || obj->ScriptHidden()) // (hideObject: not there)
                return;
            const float r = obj->GetRadius();
            if (r <= 0.05f)
                return;
            Vector3 d = obj->Position() - pos;
            d[1] = 0;
            if (d.Size() - r < minDist)
                blocked = true;
        });
        if (blocked)
            return empty;
    }
    return ScriptPos(state, pos.X(), pos.Z());
}

// pos nearObjectsReady radius: every object of the world is loaded with it here
GameValue A2NearObjectsReady(const GameState*, GameValuePar, GameValuePar)
{
    return GameValue(true);
}

// selectBestPlaces [pos, radius, expression, precision, sourcesCount]
GameValue A2SelectBestPlaces(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    const GameArrayType& p = oper1;
    Vector3 center;
    if (!GLandscape || p.Size() < 3 || !GetPos(state, center, p[0]) || p[2].GetType() != GameString)
        return result;
    const float radius = std::max(1.0f, NumberOr(p, 1, 50.0f));
    float precision = std::max(1.0f, NumberOr(p, 3, 10.0f));
    const int count = std::max(1, static_cast<int>(NumberOr(p, 4, 1.0f)));
    // at most 24 x 24 samples over the area, however fine the precision asked
    precision = std::max(precision, 2.0f * radius / 24.0f);
    const RString expression = p[2];

    GameState* gs = const_cast<GameState*>(state);
    const float daytime = [&] {
        const GameValue v = gs->EvaluateMultiple("daytime");
        return v.GetType() == GameScalar ? static_cast<float>(v) : 12.0f;
    }();
    const float rain = [&] {
        const GameValue v = gs->EvaluateMultiple("rain");
        return v.GetType() == GameScalar ? static_cast<float>(v) : 0.0f;
    }();
    const float night = daytime < 5.0f || daytime > 20.0f ? 1.0f : 0.0f;

    struct Place
    {
        float x, z, value;
    };
    std::vector<Place> places;
    for (float dz = -radius; dz <= radius; dz += precision)
        for (float dx = -radius; dx <= radius; dx += precision)
        {
            if (dx * dx + dz * dz > radius * radius)
                continue;
            const float x = center.X() + dx, z = center.Z() + dz;
            const float y = GLandscape->SurfaceY(x, z);
            const float sea = y < 0.0f ? 1.0f : 0.0f;
            int trees = 0, forestTrees = 0, houses = 0;
            const Vector3 at(x, y, z);
            ForObjectsNear(at, 50.0f, [&](Object* obj) {
                Vector3 d = obj->Position() - at;
                d[1] = 0;
                const float dist2 = d.SquareSize();
                if (IsTree(obj))
                {
                    if (dist2 < 50.0f * 50.0f)
                        forestTrees++;
                    if (dist2 < 15.0f * 15.0f)
                        trees++;
                }
                else if (dist2 < 25.0f * 25.0f && dyn_cast<Building>(obj) && obj->GetRadius() > 2.0f)
                    houses++;
            });
            const float vTrees = std::min(1.0f, trees / 4.0f);
            const float vForest = std::min(1.0f, forestTrees / 40.0f);
            const float vHouses = std::min(1.0f, houses / 3.0f);
            float hills = 0.0f;
            for (int k = 0; k < 4; k++)
            {
                const float a = k * 1.5708f;
                hills = std::max(hills, std::abs(GLandscape->SurfaceY(x + 10.0f * std::cos(a), z + 10.0f * std::sin(a)) - y));
            }
            hills = std::min(1.0f, hills / 5.0f);
            const float meadow = (1.0f - vTrees) * (1.0f - vForest) * (1.0f - vHouses) * (1.0f - sea);

            GameVarSpace local(state->GetContext());
            state->BeginContext(&local);
            state->VarSetLocal("meadow", GameValue(meadow), false, true);
            state->VarSetLocal("forest", GameValue(vForest), false, true);
            state->VarSetLocal("trees", GameValue(vTrees), false, true);
            state->VarSetLocal("houses", GameValue(vHouses), false, true);
            state->VarSetLocal("sea", GameValue(sea), false, true);
            state->VarSetLocal("hills", GameValue(hills), false, true);
            state->VarSetLocal("night", GameValue(night), false, true);
            state->VarSetLocal("rain", GameValue(rain), false, true);
            state->VarSetLocal("windy", GameValue(0.0f), false, true);
            state->VarSetLocal("deadbody", GameValue(0.0f), false, true);
            state->VarSetLocal("waterdepth", GameValue(std::max(0.0f, -y)), false, true);
            state->VarSetLocal("camdepth", GameValue(0.0f), false, true);
            const GameValue v = gs->EvaluateMultiple(expression);
            state->EndContext();
            places.push_back({x, z, v.GetType() == GameScalar ? static_cast<float>(v) : 0.0f});
        }
    std::stable_sort(places.begin(), places.end(), [](const Place& a, const Place& b) { return a.value > b.value; });
    GameArrayType& out = result;
    for (int i = 0; i < count && i < static_cast<int>(places.size()); i++)
    {
        GameValue pair = state->CreateGameValue(GameArray);
        GameArrayType& pa = pair;
        GameValue pos = state->CreateGameValue(GameArray);
        GameArrayType& xy = pos;
        xy.Add(GameValue(places[i].x));
        xy.Add(GameValue(places[i].z));
        pa.Add(pos);
        pa.Add(GameValue(places[i].value));
        out.Add(pair);
    }
    return result;
}

// unit nearTargets range
GameValue A2NearTargets(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue result = state->CreateGameValue(GameArray);
    AIUnit* unit = GetUnit(state, oper1);
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    EntityAI* veh = unit ? unit->GetVehicle() : nullptr;
    if (!grp || !veh)
        return result;
    const float range = static_cast<float>(oper2);
    GameArrayType& out = result;
    const TargetList& list = grp->GetTargetList();
    for (int i = 0; i < list.Size(); i++)
    {
        const Target* t = list[i];
        if (!t || !t->IsKnown() || t->destroyed || t->vanished)
            continue;
        // Not the unit's own vehicle: radarnt (Utes) -- 1.64's pilot listed 9 targets, never his own
        // Su-25; ours listed the plane itself.
        if (t->idExact.GetLink() == veh)
            continue;
        if (t->position.Distance(veh->Position()) > range)
            continue;
        GameValue entry = state->CreateGameValue(GameArray);
        GameArrayType& e = entry;
        GameValue pos = state->CreateGameValue(GameArray);
        GameArrayType& xyz = pos;
        xyz.Add(GameValue(t->position.X()));
        xyz.Add(GameValue(t->position.Z()));
        xyz.Add(GameValue(t->position.Y() - GLandscape->SurfaceY(t->position.X(), t->position.Z())));
        e.Add(pos);
        e.Add(GameValue(t->type ? RString((const char*)t->type->GetName()) : RString()));
        e.Add(CreateGameSide(t->side));
        e.Add(GameValue(t->subjectiveCost));
        e.Add(GameValueExt(static_cast<Object*>(t->idExact.GetLink())));
        e.Add(GameValue(t->posError.Size()));
        out.Add(entry);
    }
    return result;
}

// unit findNearestEnemy position: "Find the nearest enemy from the specified position" (Arma 2's
// command help) -- of the targets the unit's group knows, alive and seen as enemy by its side,
// the one nearest to the position (or object); objNull when there is none.
GameValue A2FindNearestEnemy(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    AIUnit* unit = GetUnit(state, oper1);
    AIGroup* grp = unit ? unit->GetGroup() : nullptr;
    AICenter* center = grp ? grp->GetCenter() : nullptr;
    Vector3 from;
    if (!center || !GetPos(state, from, oper2))
        return GameValueExt(static_cast<Object*>(nullptr));
    const TargetList& list = grp->GetTargetList();
    Object* best = nullptr;
    float bestDist2 = 1e30f;
    for (int i = 0; i < list.Size(); i++)
    {
        const Target* t = list[i];
        if (!t || !t->IsKnown() || t->destroyed || t->vanished || !center->IsEnemy(t->side))
            continue;
        Object* obj = t->idExact.GetLink();
        if (!obj)
            continue;
        const float d2 = t->position.Distance2(from);
        if (d2 < bestDist2)
        {
            bestDist2 = d2;
            best = obj;
        }
    }
    return GameValueExt(best);
}

// position nearRoads radius (SILVIE asks it of a town logic): the road pieces of the map --
// objects of the road class, or Arma 2's road models (ca\roads2, ca\roads_e ...) -- whose centre
// is within the radius, nearest first.
GameValue A2NearRoads(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue result = state->CreateGameValue(GameArray);
    Vector3 pos;
    if (!GetPos(state, pos, oper1))
        return result;
    const float radius = std::max(0.0f, (float)oper2);
    const auto isRoad = [](Object* obj) {
        if (obj->GetType() == Network)
            return true;
        const LODShape* shape = obj->GetShape();
        if (!shape)
            return false;
        std::string name = (const char*)shape->Name();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        return name.find("\\roads") != std::string::npos;
    };
    ArmaResolveMapObjects(pos, radius, isRoad);
    std::vector<std::pair<float, Object*>> found;
    ForObjectsNear(pos, radius, [&](Object* obj) {
        Vector3 d = obj->Position() - pos;
        d[1] = 0;
        const float d2 = d.SquareSize();
        if (d2 <= radius * radius && isRoad(obj))
            found.emplace_back(d2, obj);
    });
    std::stable_sort(found.begin(), found.end(), [](const auto& l, const auto& r) { return l.first < r.first; });
    GameArrayType& out = result;
    for (const auto& f : found)
        out.Add(GameValueExt(f.second));
    return result;
}

// vehicle turretUnit path: the unit in the turret (Arma 2 command; C4_BitterChill's vehicle
// crewing asks it after ten minutes). This engine's vehicles have the turret paths
// assignedVehicleRole gives: [0] the gunner, [0,0] the commander; objNull for any other.
GameValue A2TurretUnit(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Transport* veh = dyn_cast<Transport>(GetObject(oper1));
    if (!veh || oper2.GetType() != GameArray)
        return GameValueExt(static_cast<Object*>(nullptr));
    const GameArrayType& path = oper2;
    Person* who = nullptr;
    if (path.Size() == 1 && path[0].GetType() == GameScalar && toInt((float)path[0]) == 0)
        who = veh->Gunner();
    else if (path.Size() == 2 && path[0].GetType() == GameScalar && path[1].GetType() == GameScalar &&
             toInt((float)path[0]) == 0 && toInt((float)path[1]) == 0)
        who = veh->Commander();
    return GameValueExt(static_cast<Object*>(who));
}

// assignedTarget vehicle: the target its commander gave it (doTarget / commandTarget), objNull
// when none.
GameValue A2AssignedTarget(const GameState* state, GameValuePar oper1)
{
    AIUnit* unit = GetUnit(state, oper1);
    const Target* t = unit ? unit->GetTargetAssigned() : nullptr;
    return GameValueExt(t ? static_cast<Object*>(t->idExact.GetLink()) : static_cast<Object*>(nullptr));
}

GameValue A2TriggerText(const GameState*, GameValuePar oper1)
{
    Detector* det = dyn_cast<Detector>(GetObject(oper1));
    return GameValue(det ? det->GetText() : RString());
}

GameValue A2TriggerActivation(const GameState* state, GameValuePar oper1)
{
    GameValue result = state->CreateGameValue(GameArray);
    Detector* det = dyn_cast<Detector>(GetObject(oper1));
    if (!det)
        return result;
    GameArrayType& a = result;
    a.Add(GameValue(RString(Foundation::FindEnumName((ArcadeSensorActivation)det->GetActivationBy()))));
    a.Add(GameValue(RString(Foundation::FindEnumName((ArcadeSensorActivationType)det->GetActivationType()))));
    a.Add(GameValue(det->IsRepeating()));
    return result;
}

// unit setUnconscious bool: kept per unit (lifeState-like queries can read it later); this
// engine has no unconscious move set for it yet, so the unit itself does not fall.
std::map<const Object*, bool>& Unconscious()
{
    static std::map<const Object*, bool> u;
    return u;
}

GameValue A2SetUnconscious(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (obj)
    {
        const bool down = static_cast<bool>(oper2);
        const bool was = Unconscious()[obj];
        Unconscious()[obj] = down;
        // Arma 3's man has the moves for it (the lying state "Unconscious"; waking goes back to lying with the
        // weapon), so the unit falls and gets up as there (05.12.). Arma 2's moves are not checked yet: there it is only kept.
        if (Poseidon::Arma1Compat::Generation() >= 3 && dyn_cast<Person>(obj) && down != was)
        {
            GameVarSpace local;
            GameState* gs = GWorld->GetGameState();
            gs->BeginContext(&local);
            gs->VarSetLocal("_u", GameValueExt(obj), false, true);
            // The state itself (Arma 3's lying "Unconscious"): its action name is no action of this engine, so
            // playActionNow 'Unconscious' left the man standing (tests_a3chk3_423bdb4). His AI holds still meanwhile.
            gs->Execute(down ? "_u disableAI 'MOVE'; _u disableAI 'ANIM'; _u switchMove 'Unconscious'"
                             : "_u enableAI 'MOVE'; _u enableAI 'ANIM'; _u switchMove 'AmovPpneMstpSrasWrflDnon'");
            gs->EndContext();
        }
        static bool logged = false;
        if (!logged && Poseidon::Arma1Compat::Generation() < 3)
        {
            logged = true;
            LOG_INFO(Mission, "Arma 2: setUnconscious is kept per unit; the unit does not fall unconscious here yet");
        }
    }
    return NOTHING;
}

// Group icons (Arma 2's high command): each group keeps the icons scripts add to it and the
// parameters they set, so getGroupIcons / getGroupIcon / getGroupIconParams give back what was
// put in (TE15's UAV module copies one group's icons to another). They are not drawn yet.
struct GroupIcon
{
    int id;
    RString icon;
    float offX, offY;
};
struct GroupIconSet
{
    OLink<AIGroup> group;
    int next = 0;
    std::vector<GroupIcon> icons;
    bool hasParams = false;
    float colour[4] = {1, 1, 1, 1};
    RString text;
    float scale = 1;
    bool visible = true;
};

std::vector<GroupIconSet>& IconSets()
{
    // never destroyed: its links must not be torn down after the groups at exit
    static std::vector<GroupIconSet>* sets = new std::vector<GroupIconSet>();
    return *sets;
}

GroupIconSet* FindIcons(AIGroup* grp, bool create)
{
    std::vector<GroupIconSet>& sets = IconSets();
    sets.erase(std::remove_if(sets.begin(), sets.end(), [](const GroupIconSet& s) { return !s.group; }), sets.end());
    if (!grp)
        return nullptr;
    for (GroupIconSet& s : sets)
        if (s.group == grp)
            return &s;
    if (!create)
        return nullptr;
    sets.emplace_back();
    sets.back().group = grp;
    return &sets.back();
}

bool ReadOffset(const GameValue& v, float& x, float& y)
{
    x = y = 0;
    if (v.GetType() != GameArray)
        return false;
    const GameArrayType& a = v;
    if (a.Size() > 0 && a[0].GetType() == GameScalar)
        x = a[0];
    if (a.Size() > 1 && a[1].GetType() == GameScalar)
        y = a[1];
    return true;
}

GameValue OffsetValue(const GameState* state, float x, float y)
{
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& a = v;
    a.Add(GameValue(x));
    a.Add(GameValue(y));
    return v;
}

// group addGroupIcon [icon, offset] -> id
GameValue A2AddGroupIcon(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GroupIconSet* set = FindIcons(GetGroup(oper1), true);
    const GameArrayType& a = oper2;
    if (!set || a.Size() < 1 || a[0].GetType() != GameString)
        return GameValue(-1.0f);
    GroupIcon icon{set->next++, RString(a[0]), 0, 0};
    if (a.Size() > 1)
        ReadOffset(a[1], icon.offX, icon.offY);
    set->icons.push_back(icon);
    return GameValue(static_cast<float>(icon.id));
}

// group setGroupIcon [id, icon, offset]
GameValue A2SetGroupIcon(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GroupIconSet* set = FindIcons(GetGroup(oper1), false);
    const GameArrayType& a = oper2;
    if (!set || a.Size() < 2 || a[0].GetType() != GameScalar || a[1].GetType() != GameString)
        return NOTHING;
    const int id = static_cast<int>(static_cast<float>(a[0]));
    for (GroupIcon& icon : set->icons)
        if (icon.id == id)
        {
            icon.icon = RString(a[1]);
            if (a.Size() > 2)
                ReadOffset(a[2], icon.offX, icon.offY);
        }
    return NOTHING;
}

// group removeGroupIcon id
GameValue A2RemoveGroupIcon(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GroupIconSet* set = FindIcons(GetGroup(oper1), false);
    if (set && oper2.GetType() == GameScalar)
    {
        const int id = static_cast<int>(static_cast<float>(oper2));
        set->icons.erase(std::remove_if(set->icons.begin(), set->icons.end(),
                                        [id](const GroupIcon& i) { return i.id == id; }),
                         set->icons.end());
    }
    return NOTHING;
}

// clearGroupIcons group
GameValue A2ClearGroupIcons(const GameState*, GameValuePar oper1)
{
    if (GroupIconSet* set = FindIcons(GetGroup(oper1), false))
        set->icons.clear();
    return NOTHING;
}

// getGroupIcons group -> [[id, icon, [x, y]], ...]
GameValue A2GetGroupIcons(const GameState* state, GameValuePar oper1)
{
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& out = v;
    if (GroupIconSet* set = FindIcons(GetGroup(oper1), false))
        for (const GroupIcon& icon : set->icons)
        {
            GameValue e = state->CreateGameValue(GameArray);
            GameArrayType& a = e;
            a.Add(GameValue(static_cast<float>(icon.id)));
            a.Add(GameValue(icon.icon));
            a.Add(OffsetValue(state, icon.offX, icon.offY));
            out.Add(e);
        }
    return v;
}

// group getGroupIcon id -> [icon, [x, y]]
GameValue A2GetGroupIcon(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& out = v;
    GroupIconSet* set = FindIcons(GetGroup(oper1), false);
    if (set && oper2.GetType() == GameScalar)
    {
        const int id = static_cast<int>(static_cast<float>(oper2));
        for (const GroupIcon& icon : set->icons)
            if (icon.id == id)
            {
                out.Add(GameValue(icon.icon));
                out.Add(OffsetValue(state, icon.offX, icon.offY));
                break;
            }
    }
    return v;
}

// group setGroupIconParams [colour, text, scale, visible]
GameValue A2SetGroupIconParams(const GameState*, GameValuePar oper1, GameValuePar oper2)
{
    GroupIconSet* set = FindIcons(GetGroup(oper1), true);
    const GameArrayType& a = oper2;
    if (!set)
        return NOTHING;
    set->hasParams = true;
    if (a.Size() > 0 && a[0].GetType() == GameArray)
    {
        const GameArrayType& c = a[0];
        for (int i = 0; i < 4 && i < c.Size(); i++)
            if (c[i].GetType() == GameScalar)
                set->colour[i] = c[i];
    }
    if (a.Size() > 1 && a[1].GetType() == GameString)
        set->text = RString(a[1]);
    if (a.Size() > 2 && a[2].GetType() == GameScalar)
        set->scale = a[2];
    if (a.Size() > 3 && a[3].GetType() == GameBool)
        set->visible = a[3];
    return NOTHING;
}

// getGroupIconParams group -> [colour, text, scale, visible]; neutral ones for a group no
// script has given any.
GameValue A2GetGroupIconParams(const GameState* state, GameValuePar oper1)
{
    GroupIconSet def;
    GroupIconSet* set = FindIcons(GetGroup(oper1), false);
    if (!set)
        set = &def;
    GameValue v = state->CreateGameValue(GameArray);
    GameArrayType& a = v;
    GameValue colour = state->CreateGameValue(GameArray);
    GameArrayType& c = colour;
    for (float f : set->colour)
        c.Add(GameValue(f));
    a.Add(colour);
    a.Add(GameValue(set->text));
    a.Add(GameValue(set->scale));
    a.Add(GameValue(set->visible));
    return v;
}

GameValue A2RemoveAllItems(const GameState* state, GameValuePar oper1)
{
    if (!GetObject(oper1))
        return NOTHING;
    GameVarSpace local(state->GetContext());
    state->BeginContext(&local);
    state->VarSetLocal("_u", oper1, false, true);
    const_cast<GameState*>(state)->EvaluateMultiple(
        "{_u removeWeapon _x} forEach [\"ItemMap\",\"ItemCompass\",\"ItemWatch\",\"ItemRadio\",\"ItemGPS\"]");
    state->EndContext();
    return NOTHING;
}
} // namespace

// lifeState reads what setUnconscious kept (GameStateExtA2.cpp)
bool A2ScriptUnconscious(const Object* obj)
{
    const auto& u = Unconscious();
    const auto it = u.find(obj);
    return it != u.end() && it->second;
}

// Called from GameStateExtA2's module start: an INIT_MODULE of its own here was dropped by
// the linker with this otherwise unreferenced object file (run 41 still had none of these).
void RegisterA2WorldCommands()
{
    GGameState.NewOperator(GameOperator(GameArray, "isFlatEmpty", function, A2IsFlatEmpty, GameArray, GameArray));
    GGameState.NewOperator(
        GameOperator(GameBool, "nearObjectsReady", function, A2NearObjectsReady, GameArray | GameObject, GameScalar));
    GGameState.NewFunction(GameFunction(GameArray, "selectBestPlaces", A2SelectBestPlaces, GameArray));
    GGameState.NewOperator(GameOperator(GameArray, "nearTargets", function, A2NearTargets, GameObject, GameScalar));
    GGameState.NewOperator(GameOperator(GameObject, "findNearestEnemy", function, A2FindNearestEnemy, GameObject, GameArray | GameObject));
    GGameState.NewFunction(GameFunction(GameObject, "assignedTarget", A2AssignedTarget, GameObject));
    GGameState.NewOperator(GameOperator(GameObject, "turretUnit", function, A2TurretUnit, GameObject, GameArray));
    GGameState.NewOperator(GameOperator(GameArray, "nearRoads", function, A2NearRoads, GameArray | GameObject, GameScalar));
    GGameState.NewFunction(GameFunction(GameString, "triggerText", A2TriggerText, GameObject));
    GGameState.NewFunction(GameFunction(GameArray, "triggerActivation", A2TriggerActivation, GameObject));
    GGameState.NewOperator(GameOperator(GameNothing, "setUnconscious", function, A2SetUnconscious, GameObject, GameBool));
    GGameState.NewOperator(GameOperator(GameNothing, "setGroupIcon", function, A2SetGroupIcon, GameGroup, GameArray));
    GGameState.NewOperator(GameOperator(GameScalar, "addGroupIcon", function, A2AddGroupIcon, GameGroup, GameArray));
    GGameState.NewOperator(GameOperator(GameNothing, "removeGroupIcon", function, A2RemoveGroupIcon, GameGroup, GameScalar));
    GGameState.NewOperator(GameOperator(GameArray, "getGroupIcon", function, A2GetGroupIcon, GameGroup, GameScalar));
    GGameState.NewOperator(
        GameOperator(GameNothing, "setGroupIconParams", function, A2SetGroupIconParams, GameGroup, GameArray));
    GGameState.NewFunction(GameFunction(GameNothing, "clearGroupIcons", A2ClearGroupIcons, GameGroup));
    GGameState.NewFunction(GameFunction(GameArray, "getGroupIcons", A2GetGroupIcons, GameGroup));
    GGameState.NewFunction(GameFunction(GameArray, "getGroupIconParams", A2GetGroupIconParams, GameGroup));
    GGameState.NewFunction(GameFunction(GameNothing, "removeAllItems", A2RemoveAllItems, GameObject));
}
