// The dev panel's "World" tab: geometry, walkable surfaces, platforms and unit info drawn over the world.
// (Open Poseidon: from Open Malprave f8a1838e6. Its moving platforms and riding on vehicles are Open Malprave
// features not in this fork yet: WORLDDEBUG_PLATFORMS 1 when they are brought across.)
#ifndef WORLDDEBUG_PLATFORMS
#define WORLDDEBUG_PLATFORMS 0
#endif
// (Claude for Dec, 15 Nov 2026 - see WorldDebugView.hpp.)  Projection as the mwDiag overlay's (OpDiagOverlay.cpp),
// but in every build: the panel needs only --dev.

#include <Poseidon/Dev/Debug/WorldDebugView.hpp>

#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>

// Logging.hpp (PCH) #defines DebugLog(), which collides with ImGui::DebugLog() (as in DebugOverlay.cpp)
#ifdef DebugLog
#undef DebugLog
#endif
#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace Poseidon::Dev::WorldDebug
{
namespace
{
struct Settings
{
    bool geometry = false;     // collision LOD
    bool fire = false;         // what bullets hit
    bool view = false;         // what blocks sight
    bool walkable = false;     // roadway, or a vehicle's flat geometry faces (SoldierPlatform.cpp)
    bool memory = false;       // memory points
    bool paths = false;        // buildings' AI path graphs, exits, positions
    bool unitInfo = false;     // a label over every man and vehicle
    bool speed = false;        // speed arrows
    bool platforms = false;    // who stands on what
    bool staticToo = false;    // also the island's own objects (buildings, trees ...), not only what moves
    float range = 40;          // metres from the camera
    int maxObjects = 150;
};
Settings S;

struct Proj
{
    const Camera* cam = nullptr;
    Matrix4 inv;
    float x0 = 0, y0 = 0, w = 0, h = 0;
    ImDrawList* dl = nullptr;
};
const float kNear = 0.3f;

bool ToScreen(const Proj& p, Vector3Par world, ImVec2& out)
{
    const Vector3 c = p.inv.FastTransform(world);
    if (c.Z() < kNear)
        return false;
    const float invZ = 1.0f / c.Z();
    out = ImVec2(p.x0 + 0.5f * (1.0f + c.X() * invZ * p.cam->InvLeft()) * p.w,
                 p.y0 + 0.5f * (1.0f - c.Y() * invZ * p.cam->InvTop()) * p.h);
    return true;
}

void Line(const Proj& p, Vector3Par a, Vector3Par b, ImU32 col, float thick = 1.0f)
{
    Vector3 ca = p.inv.FastTransform(a);
    Vector3 cb = p.inv.FastTransform(b);
    if (ca.Z() < kNear && cb.Z() < kNear)
        return;
    if (ca.Z() < kNear)
        ca = ca + (cb - ca) * ((kNear - ca.Z()) / (cb.Z() - ca.Z()));
    else if (cb.Z() < kNear)
        cb = cb + (ca - cb) * ((kNear - cb.Z()) / (ca.Z() - cb.Z()));
    const auto scr = [&](Vector3Par c)
    {
        const float invZ = 1.0f / c.Z();
        return ImVec2(p.x0 + 0.5f * (1.0f + c.X() * invZ * p.cam->InvLeft()) * p.w,
                      p.y0 + 0.5f * (1.0f - c.Y() * invZ * p.cam->InvTop()) * p.h);
    };
    p.dl->AddLine(scr(ca), scr(cb), col, thick);
}

// every face of a LOD as lines; `only` (optional) picks the faces to draw by their plane
template <class Pick>
void Wire(const Proj& p, const Object* obj, Shape* shape, ImU32 col, Pick only, bool usePlanes = true)
{
    if (!shape)
        return;
    // (planes only when faces are picked by them - the walkable view; made for any LOD, they stay with the shape)
    if (usePlanes)
        shape->InitPlanes();
    int i = 0;
    for (Offset f = shape->BeginFaces(), e = shape->EndFaces(); f < e; shape->NextFace(f), i++)
    {
        if (usePlanes && !only(shape->GetPlane(i)))
            continue;
        const Poly& poly = shape->Face(f);
        const int n = poly.N();
        for (int k = 0; k < n; k++)
        {
            Line(p, obj->PositionModelToWorld(shape->Pos(poly.GetVertex(k))),
                 obj->PositionModelToWorld(shape->Pos(poly.GetVertex((k + 1) % n))), col);
        }
    }
}

void Wire(const Proj& p, const Object* obj, Shape* shape, ImU32 col)
{
    Wire(p, obj, shape, col, [](const Plane&) { return true; }, false);
}

// a LOD as it is posed now (a man's limbs, a turret, a door), put back after - as the collision tests do
template <class Fn>
void Posed(Object* obj, int level, Fn draw)
{
    if (level < 0)
        return;
    obj->Animate(level);
    draw();
    obj->Deanimate(level);
}

void Cross(const Proj& p, Vector3Par c, float r, ImU32 col)
{
    Line(p, c - Vector3(r, 0, 0), c + Vector3(r, 0, 0), col);
    Line(p, c - Vector3(0, r, 0), c + Vector3(0, r, 0), col);
    Line(p, c - Vector3(0, 0, r), c + Vector3(0, 0, r), col);
}

void Label(const Proj& p, Vector3Par at, const char* text, ImU32 col)
{
    ImVec2 s;
    if (!ToScreen(p, at, s))
        return;
    const ImVec2 size = ImGui::CalcTextSize(text);
    s.x -= size.x * 0.5f;
    p.dl->AddRectFilled(ImVec2(s.x - 3, s.y - 2), ImVec2(s.x + size.x + 3, s.y + size.y + 2), IM_COL32(0, 0, 0, 140), 3);
    p.dl->AddText(s, col, text);
}

// a name to show: its id, or else its model's file name
std::string NameOf(Object* obj)
{
    std::string name = (const char*)obj->GetDebugName();
    if (name.empty() || name.rfind("NOID", 0) == 0)
    {
        // (a vehicle or a man: its config class - Truck5t, SoldierWB)
        if (const Entity* ent = dyn_cast<Entity>(obj))
        {
            const char* cls = ent->GetName();
            if (cls && cls[0])
                return cls;
        }
    }
    if ((name.empty() || name.rfind("NOID", 0) == 0) && obj->GetShape())
    {
        std::string file = obj->GetShape()->Name();
        const size_t slash = file.find_last_of("\\/");
        name = slash == std::string::npos ? file : file.substr(slash + 1);
    }
    return name;
}

void DrawObject(const Proj& p, Object* obj, float dist)
{
    LODShape* ls = obj->GetShape();
    if (!ls)
        return;
    if (S.geometry)
        Posed(obj, ls->FindGeometryLevel(), [&] { Wire(p, obj, ls->GeometryLevel(), IM_COL32(120, 200, 255, 160)); });
    if (S.fire)
        Posed(obj, ls->FindFireGeometryLevel(), [&] { Wire(p, obj, ls->FireGeometryLevel(), IM_COL32(255, 90, 90, 150)); });
    if (S.view)
        Posed(obj, ls->FindViewGeometryLevel(), [&] { Wire(p, obj, ls->ViewGeometryLevel(), IM_COL32(255, 230, 80, 140)); });
    if (S.walkable && GLandscape)
    {
        int walkLevel = -1;
#if WORLDDEBUG_PLATFORMS
        Shape* walk = GLandscape->WalkableSurface(obj, true, &walkLevel);
#else
        // (Open Poseidon) the roadway only: vehicle floors men walk on are Open Malprave's moving platforms
        Shape* walk = ls->RoadwayLevel();
        walkLevel = ls->FindRoadwayLevel();
#endif
        if (walk && walkLevel >= 0)
        {
            obj->Animate(walkLevel);
            // what a man's feet find: a roadway's faces up to the game's own -0.2, a vehicle's geometry under 45 deg
            const bool roadway = walk == ls->RoadwayLevel();
            const float steepest = roadway ? -0.2f : -0.7f;
            walk->RecalculateNormalsAsNeeded();
            Wire(p, obj, walk, roadway ? IM_COL32(80, 255, 80, 220) : IM_COL32(170, 255, 60, 220),
                 [&](const Plane& pl) { return pl.Normal().Y() <= steepest; });
            obj->Deanimate(walkLevel);
        }
    }
    if (S.memory && ls->MemoryLevel() && dist < 25)
    {
        Shape* mem = ls->MemoryLevel();
        for (int i = 0; i < mem->NPos(); i++)
            Cross(p, obj->PositionModelToWorld(mem->Pos(i)), 0.05f, IM_COL32(255, 120, 255, 200));
    }
    if (S.paths && ls->FindPaths() >= 0)
    {
        Wire(p, obj, ls->PathsLevel(), IM_COL32(255, 160, 40, 170));
        if (const IPaths* house = obj->GetIPaths())
        {
            for (int i = 0; i < house->NExits(); i++)
                Cross(p, house->GetPosition(house->GetExit(i)), 0.4f, IM_COL32(255, 40, 40, 255));
            for (int i = 0; i < house->NPos(); i++)
                Cross(p, house->GetPosition(house->GetPos(i)), 0.4f, IM_COL32(60, 255, 60, 255));
        }
    }

    Entity* ent = dyn_cast<Entity>(obj);
    if (!ent)
        return;
    if (S.speed && ent->Speed().SquareSize() > Square(0.2f))
    {
        const Vector3 c = obj->Position() + VUp * 1.0f;
        Line(p, c, c + ent->Speed() * 0.5f, IM_COL32(80, 220, 255, 230), 2.0f); // (half a second ahead)
    }
    Man* man = dyn_cast<Man>(obj);
#if WORLDDEBUG_PLATFORMS
    if (S.platforms && man && man->Platform())
    {
        const Vector3 c = obj->Position() + VUp * 1.0f;
        Line(p, c, man->Platform()->Position(), IM_COL32(255, 255, 255, 230), 2.0f);
        Cross(p, obj->Position(), 0.25f, IM_COL32(255, 255, 255, 230));
    }
#endif
    if (S.unitInfo && dist < S.range)
    {
        char text[256];
        const float kmh = ent->Speed().Size() * 3.6f;
        int n = snprintf(text, sizeof(text), "%s  %.0f m\ndamage %.0f%%  %.0f km/h", NameOf(obj).c_str(), dist,
                         obj->GetTotalDammage() * 100, kmh);
#if WORLDDEBUG_PLATFORMS
        if (man)
        {
            if (man->Platform() && n > 0 && n < (int)sizeof(text))
                n += snprintf(text + n, sizeof(text) - n, "\non %s", NameOf(man->Platform()).c_str());
            if (man->RidingOn() && n > 0 && n < (int)sizeof(text))
                n += snprintf(text + n, sizeof(text) - n, "\nriding %s", NameOf(man->RidingOn()).c_str());
        }
#endif
        Label(p, obj->Position() + VUp * (man ? 2.1f : obj->GetRadius() * 0.8f), text, IM_COL32(255, 255, 255, 255));
    }
}
} // namespace

void SetViews(int bits, float range)
{
    bool* flags[] = {&S.geometry, &S.fire, &S.view, &S.walkable, &S.memory, &S.paths, &S.unitInfo, &S.speed, &S.platforms,
                     &S.staticToo};
    for (int i = 0; i < 10; i++)
        *flags[i] = (bits >> i) & 1;
    if (range > 0)
        S.range = range;
}

bool AnyOn()
{
    return S.geometry || S.fire || S.view || S.walkable || S.memory || S.paths || S.unitInfo || S.speed || S.platforms;
}

void DrawTab()
{
    ImGui::TextWrapped("Drawn over the world; stays on with the panel closed. Range from the camera.");
    ImGui::SliderFloat("Range (m)", &S.range, 5, 300, "%.0f");
    ImGui::SliderInt("Most objects", &S.maxObjects, 10, 1000);
    ImGui::Checkbox("Also the island's own objects (buildings, trees, walls)", &S.staticToo);
    ImGui::SeparatorText("Geometry");
    ImGui::Checkbox("Collision (geometry LOD) - blue", &S.geometry);
    ImGui::Checkbox("What bullets hit (fire geometry) - red", &S.fire);
    ImGui::Checkbox("What blocks sight (view geometry) - yellow", &S.view);
    ImGui::Checkbox("Walkable: roadway (green), vehicle floors (lime)", &S.walkable);
    ImGui::Checkbox("Memory points (within 25 m) - pink", &S.memory);
    ImGui::SeparatorText("AI");
    ImGui::Checkbox("Buildings' AI paths: graph, exits (red), positions (green)", &S.paths);
    ImGui::SeparatorText("Units");
    ImGui::Checkbox("Info over men and vehicles", &S.unitInfo);
    ImGui::Checkbox("Speed (where it will be in half a second)", &S.speed);
    ImGui::Checkbox("Moving platforms: who stands on what", &S.platforms);
    if (ImGui::Button("All off"))
    {
        const float range = S.range;
        const int most = S.maxObjects;
        S = Settings();
        S.range = range;
        S.maxObjects = most;
    }
}

void Draw()
{
    if (!AnyOn() || !GScene || !GLandscape)
        return;
    const Camera* cam = GScene->GetCamera();
    if (!cam)
        return;
    ImGuiIO& io = ImGui::GetIO();
    Proj p;
    p.cam = cam;
    p.inv = cam->GetInvTransform();
    float wl = 0, wt = 0, wr = 1, wb = 1;
    if (GEngine)
    {
        AspectSettings a;
        GEngine->GetAspectSettings(a);
        if (a.worldRight > a.worldLeft && a.worldBottom > a.worldTop)
        {
            wl = a.worldLeft;
            wt = a.worldTop;
            wr = a.worldRight;
            wb = a.worldBottom;
        }
    }
    p.x0 = wl * io.DisplaySize.x;
    p.y0 = wt * io.DisplaySize.y;
    p.w = (wr - wl) * io.DisplaySize.x;
    p.h = (wb - wt) * io.DisplaySize.y;
    p.dl = ImGui::GetBackgroundDrawList();
    if (p.w <= 0 || p.h <= 0 || !p.dl)
        return;

    // what is near the camera, nearest first
    const Vector3 eye = cam->Position();
    struct Item
    {
        Object* obj;
        float dist;
    };
    std::vector<Item> items;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, eye, eye, S.range);
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int i = 0; i < list.Size(); i++)
            {
                Object* o = list[i];
                if (!o || (!S.staticToo && o->Static()))
                    continue;
                if (o->GetType() == Temporary || o->GetType() == TypeTempVehicle)
                    continue; // (tyre tracks, smoke, shells' cases: not things to look at here)
                const float d = o->Position().Distance(eye);
                // (not what sits on the eye itself - a script camera is an object there, and its lines filled the
                // screen)
                if (d < 1.0f && o->GetRadius() < 3.0f)
                    continue;
                if (d <= S.range + o->GetRadius())
                    items.push_back({o, d});
            }
        }
    }
    std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.dist < b.dist; });
    if ((int)items.size() > S.maxObjects)
        items.resize(S.maxObjects);

    p.dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    for (const Item& it : items)
        DrawObject(p, it.obj, it.dist);
    p.dl->PopClipRect();
}

} // namespace Poseidon::Dev::WorldDebug
