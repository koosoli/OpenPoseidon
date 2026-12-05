// OpDiag 3D overlay: shot paths, impacts, melee sweeps, damage numbers and watched-unit labels,
// projected with the scene camera and drawn on ImGui's background layer (under the dev panel,
// over the game), so harness screenshots show them. --diag-draw turns it on.
// Compiled only with POSEIDON_DIAG=1 (see OpDiag.hpp).

#include <Poseidon/Dev/Diag/OpDiag.hpp>

#if POSEIDON_DIAG

#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/Path/PathSteer.hpp>
#include <Poseidon/Dev/Diag/OpDiagInternal.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Detection/Detector.hpp> // (debug idea 10)
#include <Poseidon/AI/AICore.hpp>
#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AICenter.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>

// Logging.hpp (PCH) #defines DebugLog(), which collides with ImGui::DebugLog() (as in DebugOverlay.cpp)
#ifdef DebugLog
#undef DebugLog
#endif
#include <Poseidon/AI/EntityAIType.hpp> // (debug idea 8)
#include <Poseidon/Core/Global.hpp>
#include <imgui.h>
#include <map>
#include <vector>

#include <cmath>
#include <cstdio>
#include <string>

namespace Poseidon::Dev::OpDiag
{
namespace Internal
{
void ForEachDrawItem(void (*fn)(int kind, Vector3Par a, Vector3Par b, float size, uint32_t rgba, const char* text,
                                void* ctx),
                     void* ctx);
void ForEachWatched(void (*fn)(Object* obj, void* ctx), void* ctx);
} // namespace Internal

namespace
{
struct Proj
{
    const Camera* cam;
    Matrix4 inv;
    float x0, y0, w, h; //!< the 3D world rect in window pixels (aspect crop / pillarbox aware)
    ImDrawList* dl;
};

const float kNear = 0.3f;

// rgba as 0xRRGGBBAA -> ImGui ABGR
ImU32 Col(uint32_t rgba)
{
    return IM_COL32((rgba >> 24) & 0xff, (rgba >> 16) & 0xff, (rgba >> 8) & 0xff, rgba & 0xff);
}

ImVec2 ToScreen(const Proj& p, Vector3Par c)
{
    float invZ = 1.0f / c.Z();
    float x = 0.5f * (1.0f + c.X() * invZ * p.cam->InvLeft());
    float y = 0.5f * (1.0f - c.Y() * invZ * p.cam->InvTop());
    return ImVec2(p.x0 + x * p.w, p.y0 + y * p.h);
}

void Line(const Proj& p, Vector3Par a, Vector3Par b, ImU32 col, float thick)
{
    Vector3 ca = p.inv.FastTransform(a);
    Vector3 cb = p.inv.FastTransform(b);
    if (ca.Z() < kNear && cb.Z() < kNear)
        return;
    // clip against the near plane
    if (ca.Z() < kNear)
        ca = ca + (cb - ca) * ((kNear - ca.Z()) / (cb.Z() - ca.Z()));
    else if (cb.Z() < kNear)
        cb = cb + (ca - cb) * ((kNear - cb.Z()) / (ca.Z() - cb.Z()));
    p.dl->AddLine(ToScreen(p, ca), ToScreen(p, cb), col, thick);
}

bool Point(const Proj& p, Vector3Par a, ImVec2& out)
{
    Vector3 c = p.inv.FastTransform(a);
    if (c.Z() < kNear)
        return false;
    out = ToScreen(p, c);
    return true;
}

void DrawItemFn(int kind, Vector3Par a, Vector3Par b, float size, uint32_t rgba, const char* text, void* ctx)
{
    const Proj& p = *static_cast<const Proj*>(ctx);
    ImU32 col = Col(rgba);
    switch (kind)
    {
        case 0:
            Line(p, a, b, col, 2.0f);
            break;
        case 1:
        {
            float s = size > 0 ? size : 0.2f;
            Line(p, a - Vector3(s, 0, 0), a + Vector3(s, 0, 0), col, 2.0f);
            Line(p, a - Vector3(0, s, 0), a + Vector3(0, s, 0), col, 2.0f);
            Line(p, a - Vector3(0, 0, s), a + Vector3(0, 0, s), col, 2.0f);
            break;
        }
        case 2:
        {
            ImVec2 s;
            if (Point(p, a, s) && text && text[0])
            {
                p.dl->AddText(ImVec2(s.x + 1, s.y + 1), IM_COL32(0, 0, 0, 200), text);
                p.dl->AddText(s, col, text);
            }
            break;
        }
    }
}

void WatchedFn(Object* obj, void* ctx)
{
    const Proj& p = *static_cast<const Proj*>(ctx);
    ImVec2 s;
    // (its own label only when its head is on screen - seen through its own eyes it never is, and returning here
    // dropped everything below: trail, path, chase line, the brain's labels; 20 Nov 2026)
    const bool selfOnScreen = Point(p, obj->Position() + VUp * 2.1f, s);
    std::string label = ObjName(obj);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "  dmg %.2f", obj->GetTotalDammage());
    label += buf;
    if (Man* m = dyn_cast<Man>(obj))
    {
        std::string move = m->DiagMoveName();
        label += "\n" + move;
#if OPDIAG_MALPRAVE_MONSTERS
        if (m->IsUndead())
        {
            std::snprintf(buf, sizeof(buf), "  hp %.0f", m->DiagUndeadPool());
            label += buf;
        }
#endif
    }
    if (selfOnScreen)
    {
        p.dl->AddText(ImVec2(s.x + 1, s.y + 1), IM_COL32(0, 0, 0, 200), label.c_str());
        p.dl->AddText(s, IM_COL32(255, 255, 120, 255), label.c_str());
    }
    // facing line on the ground
    Vector3 base = obj->Position() + VUp * 0.1f;
    Line(p, base, base + obj->Direction() * 1.5f, IM_COL32(255, 255, 120, 255), 2.0f);

    // (26 Nov 2026) the live skeleton (diag_skeleton_live): every bone every frame, coloured by its twist against its
    // parent (green < 45, yellow < 90, red beyond, red too when folded back), joints labelled bend / twist
    if (Man* sm = dyn_cast<Man>(obj); sm && Internal::LiveSkeletonOn())
    {
        static std::vector<Internal::SkelSeg> segs;
        Internal::LiveSkeleton(sm, segs);
        for (const Internal::SkelSeg& sg : segs)
        {
            const float tw = sg.hasTwist ? std::fabs(sg.twist) : 0.0f;
            const bool folded = sg.hasBend && sg.bend > 165.0f && sg.bend - sg.bindBend > 70.0f;
            const ImU32 col = (tw > 90.0f || folded) ? IM_COL32(255, 60, 60, 255)
                              : tw > 45.0f           ? IM_COL32(255, 220, 60, 255)
                                                     : IM_COL32(80, 255, 80, 255);
            Line(p, sg.a, sg.b, col, (tw > 90.0f || folded) ? 3.0f : 2.0f);
            ImVec2 js;
            if (Point(p, sg.b, js))
                p.dl->AddCircleFilled(js, 2.5f, col);
            if (Internal::LiveSkeletonLabels() && ((sg.hasBend && sg.bend > 25.0f) || tw > 30.0f) && Point(p, sg.a, js))
            {
                char t[48];
                std::snprintf(t, sizeof(t), "%.0f/%+.0f", sg.hasBend ? sg.bend : 0.0f, sg.hasTwist ? sg.twist : 0.0f);
                p.dl->AddText(ImVec2(js.x + 4, js.y - 6), col, t);
            }
            // a joint whose mesh seam has opened (a hand coming off the wrist): magenta ring + the gap in cm
            if (sg.detach > 0 && Point(p, sg.a, js))
            {
                p.dl->AddCircle(js, 9.0f, IM_COL32(255, 0, 255, 255), 0, 3.0f);
                char t[32];
                std::snprintf(t, sizeof(t), "DETACH %.0fcm", sg.detach * 100.0f);
                p.dl->AddText(ImVec2(js.x + 10, js.y + 4), IM_COL32(255, 0, 255, 255), t);
            }
        }
    }

    // OpDiag7: last 10 s trail (white, fading), planned path (cyan), chase line (green direct / red blocked /
    // orange path). Drawn over everything, so they show through walls.
    if (const std::deque<Vector3>* tr = Internal::TrailOf(obj); tr && tr->size() > 1)
    {
        const size_t n = tr->size();
        for (size_t i = 1; i < n; i++)
        {
            const int a = (int)(60 + 195 * i / n);
            Line(p, (*tr)[i - 1] + VUp * 0.15f, (*tr)[i] + VUp * 0.15f, IM_COL32(255, 255, 255, a), 1.5f);
        }
    }
    if (Man* m = dyn_cast<Man>(obj))
    {
        if (AIUnit* unit = m->Brain())
        {
            const Path& path = unit->GetPath();
            for (int i = 1; i < path.Size(); i++)
                Line(p, path[i - 1]._pos + VUp * 0.3f, path[i]._pos + VUp * 0.3f, IM_COL32(60, 220, 255, 220), 2.0f);
            for (int i = 0; i < path.Size(); i++)
            {
                ImVec2 s2;
                if (Point(p, path[i]._pos + VUp * 0.3f, s2))
                    p.dl->AddCircleFilled(s2, 3.0f, IM_COL32(60, 220, 255, 255));
            }
        }
#if OPDIAG_MALPRAVE_MONSTERS
        if (m->IsChasing())
        {
            const Man::ChaseState& c = m->_chase;
            const ImU32 col = c.direct ? IM_COL32(60, 255, 60, 255)
                                       : (c.blocked ? IM_COL32(255, 60, 60, 255) : IM_COL32(255, 160, 40, 255));
            Line(p, m->Position() + VUp * 0.9f, c.pos + VUp * 0.9f, col, 2.5f);
            ImVec2 s3;
            if (Point(p, c.pos + VUp * 0.9f, s3))
                p.dl->AddText(ImVec2(s3.x + 4, s3.y - 6), col,
                              c.direct ? "direct" : (c.blocked ? "blocked" : "path"));
        }
#endif
        // (20 Nov 2026) a monster brain's eyes: over every man it knows, whether its last look saw him and, if not,
        // why - green SEEN, amber "seeing" (not yet seeChecks looks in a row), red the reason - with his distance
        // against the sight range it had for him, and its certainty. With diag_camera view "eye": what it sees and why.
#if OPDIAG_MALPRAVE_MONSTERS
        if (m->Type()->_monsterBrain)
        {
            const MonsterBrainState& b = m->_monster;
            for (const MonsterBrainTarget& k : b.known)
            {
                const Target* t = k.target;
                const Object* e = t ? static_cast<const Object*>(t->idExact.GetLink()) : nullptr;
                if (!e)
                    continue;
                ImVec2 s4;
                if (!Point(p, e->Position() + VUp * 2.0f, s4))
                    continue;
                const bool focus = b.focus.GetLink() == t;
                const ImU32 col = k.why == MBWhySeen       ? IM_COL32(80, 255, 80, 255)
                                  : k.why == MBWhyBuilding ? IM_COL32(255, 200, 60, 255)
                                                           : IM_COL32(255, 80, 80, 255);
                char lb[200];
                std::snprintf(lb, sizeof(lb), "%s%s\n%s  %.1f / %.1f m  cert %.2f", focus ? "> " : "",
                              ObjName(e).c_str(), MonsterBrainWhyName(k.why), k.dist, k.range, k.certainty);
                p.dl->AddText(ImVec2(s4.x + 1, s4.y + 1), IM_COL32(0, 0, 0, 220), lb);
                p.dl->AddText(s4, col, lb);
                if (focus || k.why == MBWhySeen)
                    Line(p, m->CameraPosition(), e->Position() + VUp * 1.5f, col, 1.0f);
            }
        }
#endif
    }
}

// OpDiag7: diag_xray objects as a wireframe of their geometry LOD (the renderer skips them)
void XrayFn(Object* obj, bool wire, void* ctx)
{
    if (!wire)
        return;
    const Proj& p = *static_cast<const Proj*>(ctx);
    LODShape* lshape = obj->GetShape();
    // (Open Malprave) a building's AI paths: its graph orange, its exits red, its positions green
    if (lshape && lshape->FindPaths() >= 0)
    {
        Shape* paths = lshape->PathsLevel();
        const ImU32 edge = IM_COL32(255, 160, 40, 170);
        for (Offset f = paths->BeginFaces(); f < paths->EndFaces(); paths->NextFace(f))
        {
            const Poly& poly = paths->Face(f);
            const int n = poly.N();
            for (int i = 0; i + 1 < n || (n > 2 && i < n); i++)
            {
                Vector3 a = obj->PositionModelToWorld(paths->Pos(poly.GetVertex(i)));
                Vector3 b = obj->PositionModelToWorld(paths->Pos(poly.GetVertex((i + 1) % n)));
                Line(p, a, b, edge, 1.0f);
            }
        }
        if (const IPaths* house = obj->GetIPaths())
        {
            auto mark = [&](Vector3Par c, ImU32 col)
            {
                Line(p, c + Vector3(-0.4f, 0, 0), c + Vector3(0.4f, 0, 0), col, 2.0f);
                Line(p, c + Vector3(0, 0, -0.4f), c + Vector3(0, 0, 0.4f), col, 2.0f);
                Line(p, c, c + Vector3(0, 1.0f, 0), col, 2.0f);
            };
            for (int i = 0; i < house->NExits(); i++)
                mark(house->GetPosition(house->GetExit(i)), IM_COL32(255, 40, 40, 255));
            for (int i = 0; i < house->NPos(); i++)
                mark(house->GetPosition(house->GetPos(i)), IM_COL32(60, 255, 60, 255));
        }
    }
    Shape* geom = lshape ? lshape->GeometryLevel() : nullptr;
    if (!geom)
        return;
    const ImU32 col = IM_COL32(120, 200, 255, 150);
    for (Offset f = geom->BeginFaces(); f < geom->EndFaces(); geom->NextFace(f))
    {
        const Poly& poly = geom->Face(f);
        const int n = poly.N();
        for (int i = 0; i < n; i++)
        {
            Vector3 a = obj->PositionModelToWorld(geom->Pos(poly.GetVertex(i)));
            Vector3 b = obj->PositionModelToWorld(geom->Pos(poly.GetVertex((i + 1) % n)));
            Line(p, a, b, col, 1.0f);
        }
    }
}
} // namespace

// (24 Nov 2026, debug idea 10) the mission overlay - diag_mission {on}: every trigger's area on the ground,
// coloured by its state (green waiting, amber counting down with the seconds left, red active), with its name / text,
// its activation and its condition; every group's waypoint chain from its leader, the current one ringed, each with
// its type and its condition when it has one. Community missions run on triggers, waypoints and flags.
bool s_missionOverlay = false;
void SetMissionOverlay(bool on) { s_missionOverlay = on; }

float GroundAt(Vector3Par v)
{
    return GLandscape ? GLandscape->SurfaceYAboveWater(v.X(), v.Z()) : v.Y();
}

void Label(const Proj& p, Vector3Par at, ImU32 col, const char* text)
{
    ImVec2 s;
    if (!Point(p, at, s))
        return;
    p.dl->AddText(ImVec2(s.x + 1, s.y + 1), IM_COL32(0, 0, 0, 220), text);
    p.dl->AddText(s, col, text);
}

void MissionOverlay(const Proj& p)
{
    const Vector3 camPos = p.cam->Position();
    // triggers
    for (int i = 0; i < sensorsMap.Size(); i++)
    {
        Detector* d = dyn_cast<Detector>(sensorsMap[i].GetLink());
        if (!d || (d->Position() - camPos).SquareSizeXZ() > Square(1500.0f))
            continue;
        const bool active = d->IsActive();
        const bool counting = d->IsCountdown();
        const ImU32 col = active ? IM_COL32(255, 70, 60, 230) : counting ? IM_COL32(255, 190, 40, 230)
                                                                         : IM_COL32(80, 230, 90, 230);
        const float a = d->GetAreaA(), b = d->GetAreaB();
        const float ang = d->GetAreaAngleDeg() * (H_PI / 180.0f);
        const float ca = std::cos(ang), sa = std::sin(ang);
        const Vector3 c = d->Position();
        auto world = [&](float x, float z)
        {
            // (the editor's area: a along its x, b along its z, turned by angle clockwise from north)
            Vector3 v(c.X() + x * ca + z * sa, 0, c.Z() - x * sa + z * ca);
            v[1] = GroundAt(v) + 0.3f;
            return v;
        };
        const int n = d->IsAreaRectangular() ? 4 : 36;
        Vector3 prev = VZero;
        for (int k = 0; k <= n; k++)
        {
            Vector3 v;
            if (d->IsAreaRectangular())
            {
                const float xs[5] = {-a, a, a, -a, -a}, zs[5] = {-b, -b, b, b, -b};
                v = world(xs[k], zs[k]);
            }
            else
            {
                const float t = k * (2 * H_PI / n);
                v = world(a * std::cos(t), b * std::sin(t));
            }
            if (k > 0)
                Line(p, prev, v, col, 2.0f);
            prev = v;
        }
        char lb[400];
        const char* state = active ? "ACTIVE" : counting ? "counting" : "waiting";
        std::string cond = static_cast<const char*>(d->GetCondition());
        if (cond.size() > 70)
            cond = cond.substr(0, 67) + "...";
        std::snprintf(lb, sizeof(lb), "trigger %s%s%s\n%s%s  h %g\ncond: %s", ObjName(d).c_str(),
                      d->GetText().GetLength() ? " - " : "", static_cast<const char*>(d->GetText()), state,
                      counting ? (" " + std::to_string(static_cast<int>(d->GetCountdown() + 0.5f)) + " s").c_str() : "",
                      OPDIAG_TRIGGER_HEIGHT_OF(d), cond.c_str());
        Label(p, Vector3(c.X(), GroundAt(c) + 2.0f, c.Z()), col, lb);
    }
    // waypoints
    if (!GWorld)
        return;
    AICenter* centers[] = {GWorld->GetWestCenter(), GWorld->GetEastCenter(), GWorld->GetGuerrilaCenter(),
                           GWorld->GetCivilianCenter()};
    for (AICenter* ctr : centers)
    {
        if (!ctr)
            continue;
        for (int g = 0; g < ctr->NGroups(); g++)
        {
            AIGroup* grp = ctr->GetGroup(g);
            if (!grp || grp->NWaypoints() <= 1 || !grp->Leader()) // (only its start: nothing to show)
                continue;
            int current = -1;
            if (grp->GetCurrent() && grp->GetCurrent()->_fsm)
                current = grp->GetCurrent()->_fsm->Var(0);
            const ImU32 col = IM_COL32(120, 180, 255, 220);
            Vector3 prev = grp->Leader()->Position() + VUp * 0.5f;
            for (int w = 0; w < grp->NWaypoints(); w++)
            {
                const ArcadeWaypointInfo& wp = grp->GetWaypoint(w);
                Vector3 v = wp.position;
                if (v.SquareSize() < 1)
                    continue; // (the group's start: no place of its own)
                v[1] = GroundAt(v) + 0.5f;
                if ((v - camPos).SquareSizeXZ() > Square(1500.0f))
                    continue;
                if (w >= current)
                    Line(p, prev, v, w == current ? IM_COL32(255, 255, 120, 240) : col, w == current ? 2.5f : 1.2f);
                ImVec2 s;
                if (Point(p, v, s))
                    p.dl->AddCircle(s, w == current ? 9.0f : 5.0f, w == current ? IM_COL32(255, 255, 120, 255) : col,
                                    16, 2.0f);
                char lb[300];
                std::string cond = static_cast<const char*>(wp.expCond);
                if (cond.size() > 50)
                    cond = cond.substr(0, 47) + "...";
                std::snprintf(lb, sizeof(lb), "%s wp %d %s%s%s", ObjName(grp->Leader()->GetVehicle()).c_str(), w,
                              static_cast<const char*>(Foundation::FindEnumName(wp.type)),
                              cond.size() && cond != "true" ? "  cond: " : "",
                              cond.size() && cond != "true" ? cond.c_str() : "");
                Label(p, v + VUp * 0.8f, w == current ? IM_COL32(255, 255, 120, 255) : col, lb);
                prev = v;
            }
        }
    }
}

// (24 Nov 2026, debug idea 8) the hit-zone overlay - diag_hitzones {on}, for watched units (diag_watch): each hit
// point's points of the Hitpoints LOD as dots where they are now (animated), coloured green -> red by the damage that
// hit point has, a label at its middle "zone armour damage"; a zone whose damage rose in the last 2 s flashes white.
// (diag_dmgmat, debug idea 9, colours the drawn faces by the same hit points.)
bool s_hitZones = false;
bool s_dmgMat = false;
struct ZoneMemo
{
    const void* type = nullptr; //!< a new object at a freed one's address starts afresh
    bool primed = false;        //!< first look: take its damage as it is, no flash
    float hit[32] = {};
    float flashUntil[32] = {};
};
std::map<const Object*, ZoneMemo>& ZoneMemos()
{
    static auto* m = new std::map<const Object*, ZoneMemo>(); // heap: no destructor at exit
    return *m;
}

void SetHitZoneOverlay(bool on) { s_hitZones = on; }
bool DamageMaterialView() { return s_dmgMat; }
void SetDamageMaterialView(bool on) { s_dmgMat = on; }

void HitZonesFn(Object* obj, void* ctx)
{
    const Proj& p = *static_cast<const Proj*>(ctx);
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    LODShape* lods = obj ? obj->GetShape() : nullptr;
    const int level = lods ? lods->FindHitpoints() : -1;
    if (!ai || level < 0)
        return;
    const Shape* hs = lods->LevelOpaque(level);
    const HitPointList& hits = ai->GetType()->GetHitPoints();
    ZoneMemo& memo = ZoneMemos()[obj];
    if (memo.type != ai->GetType())
    {
        memo = ZoneMemo();
        memo.type = ai->GetType();
    }
    const float now = Glob.time.toFloat();
    for (int i = 0; i < hits.Size(); i++)
    {
        const HitPoint& hp = *hits[i];
        const int sel = hp.GetSelection();
        if (!hs || sel < 0 || sel >= hs->NNamedSel())
            continue;
        const NamedSelection& ns = hs->NamedSel(sel);
        if (ns.Size() <= 0)
            continue;
        const float dmg = ai->GetHit(hp);
        if (i < 32)
        {
            if (memo.primed && dmg > memo.hit[i] + 0.001f)
                memo.flashUntil[i] = now + 2.0f;
            memo.hit[i] = dmg;
        }
        const bool flash = i < 32 && now < memo.flashUntil[i] && fmodf(now * 6.0f, 1.0f) < 0.5f;
        const float d = dmg < 0 ? 0 : (dmg > 1 ? 1 : dmg);
        const ImU32 col = flash ? IM_COL32(255, 255, 255, 255)
                                : IM_COL32((int)(60 + 195 * d), (int)(230 * (1 - d) + 25), 40, 230);
        Vector3 mid = VZero;
        const int n = ns.Size() < 400 ? ns.Size() : 400;
        for (int j = 0; j < n; j++)
        {
            const Vector3 w = obj->PositionModelToWorld(obj->AnimatePoint(level, ns[j]));
            mid += w;
            ImVec2 s;
            if (Point(p, w, s))
                p.dl->AddCircleFilled(s, flash ? 4.0f : 3.0f, col);
        }
        mid = mid * (1.0f / n);
        char buf[96];
        snprintf(buf, sizeof buf, "%s a%.0f d%.2f", ns.Name(), hp.GetArmor(), dmg);
        Label(p, mid, col, buf);
    }
    memo.primed = true;
}

// (24 Nov 2026, research list item 4) the rewind scrubber's moment: every recorded unit as it was - a magenta dot,
// facing line, label (name, brain, move, damage), its last 10 s of trail up to then, the chase line, and the stick
// figure of watched men. A banner says it is the past.
void RewindDraw(const Proj& p, const Internal::RewindSnap& snap)
{
    const ImU32 col = IM_COL32(255, 90, 255, 255);
    std::vector<Vector3> trail;
    for (const Internal::RewindUnit& u : snap.units)
    {
        ImVec2 s;
        if (Point(p, u.pos + VUp * 0.1f, s))
            p.dl->AddCircleFilled(s, 4.0f, col);
        Line(p, u.pos + VUp * 0.1f, u.pos + VUp * 0.1f + u.dir * 1.5f, col, 2.0f);
        Internal::RewindTrail(u.name, snap.t - 10, snap.t, trail);
        for (size_t i = 1; i < trail.size(); i++)
            Line(p, trail[i - 1] + VUp * 0.15f, trail[i] + VUp * 0.15f, IM_COL32(255, 90, 255, 140), 1.5f);
        if (u.hasChase)
            Line(p, u.pos + VUp * 0.9f, u.chase + VUp * 0.9f, IM_COL32(255, 160, 40, 220), 2.0f);
        for (size_t i = 0; i + 1 < u.bones.size(); i += 2)
            Line(p, u.bones[i], u.bones[i + 1], IM_COL32(120, 255, 120, 255), 2.0f);
        char buf[256];
        std::snprintf(buf, sizeof buf, "%s  dmg %.2f\n%s%s%s", u.name.c_str(), u.dmg, u.state.c_str(),
                      u.state.empty() ? "" : "\n", u.move.c_str());
        Label(p, u.pos + VUp * 1.1f, col, buf); // (below the live label at 2.1 m: a still unit has both)
    }
    char banner[96];
    std::snprintf(banner, sizeof banner, "REWIND  %.2f s  (%d units)", snap.t, (int)snap.units.size());
    ImFont* f = ImGui::GetFont();
    const float sz = ImGui::GetFontSize() * 2.0f;
    p.dl->AddText(f, sz, ImVec2(p.x0 + 13, p.y0 + p.h - 49), IM_COL32(0, 0, 0, 230), banner);
    p.dl->AddText(f, sz, ImVec2(p.x0 + 12, p.y0 + p.h - 50), col, banner);
}

void RenderOverlay()
{
    if (!DrawEnabled() || !GScene)
        return;
    const Camera* cam = GScene->GetCamera();
    if (!cam)
        return;
    ImGuiIO& io = ImGui::GetIO();
    Proj p;
    p.cam = cam;
    p.inv = cam->GetInvTransform();
    // project into the world render rect (AspectSettings world*: pillarbox / manual crop), not the whole
    // window, and clip to it so nothing is drawn over the bars around the 3D view
    float wl = 0, wt = 0, wr = 1, wb = 1;
    if (GEngine)
    {
        Poseidon::AspectSettings a;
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
    p.dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    Internal::ForEachDrawItem(&DrawItemFn, &p);
    Internal::ForEachXray(&XrayFn, &p);
    Internal::ForEachWatched(&WatchedFn, &p);
    if (s_missionOverlay)
        MissionOverlay(p); // (debug idea 10)
    if (s_hitZones)
        Internal::ForEachWatched(&HitZonesFn, &p); // (debug idea 8)
    if (const Internal::RewindSnap* rw = Internal::RewindShown())
        RewindDraw(p, *rw); // (research item 4: the rewind scrubber's moment)
    p.dl->PopClipRect();
    // (20 Nov 2026) diag_camera's hit readout (claw / overhead): move, hit window, the last hit - big, top of the view
    if (const std::string hud = Internal::CameraHud(); !hud.empty())
    {
        ImFont* f = ImGui::GetFont();
        const float sz = ImGui::GetFontSize() * 2.4f;
        const ImU32 col = hud.find("HIT WINDOW OPEN") != std::string::npos ? IM_COL32(255, 90, 60, 255)
                                                                             : IM_COL32(255, 255, 140, 255);
        p.dl->AddText(f, sz, ImVec2(p.x0 + 13, p.y0 + 33), IM_COL32(0, 0, 0, 230), hud.c_str());
        p.dl->AddText(f, sz, ImVec2(p.x0 + 12, p.y0 + 32), col, hud.c_str());
    }
    if (Paused())
        p.dl->AddText(ImVec2(10, 10), IM_COL32(255, 80, 80, 255), "OpDiag: PAUSED");
}

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
