// OpDiag9 (Claude, CoF port chat, job 163): test tools that jobs 160-162 (the Faster / Sawer tests) showed missing.
//   diag_camera  {unit, view?, dist?, height?, az?, elev?, follow?, clear?, off?}
//                pins the render camera on a unit: view "front" | "rear" | "left" | "right" | "top" | "corner" (front-
//                right, 25 deg up) | "corner2" (rear-left) | "low" (front, knee height) or a free az (deg from the unit's
//                front, + = its right) / elev (deg up). dist defaults to fit the model (1.7 x its size), the focus is
//                the middle of the model (height = metres above the unit's feet to override). follow (default true)
//                keeps the camera on the unit every frame (walking clips), clear (default true) hides the objects
//                between camera and unit (x-ray, owner 2). Works while the world is paused (diag_pose), so a pose
//                can be shot from every side: tools\posesheet.py writes those step lists. {off:true} gives the
//                camera back to the mission.
//   diag_melee   {from, target, ammo, zone?}
//                a melee hit with a shotMelee ammo from one unit on another, through the same entry point the
//                swing uses (Man::MeleeHit, the stagger rules and "from behind" included). Put the attacker where
//                you want him first (setPos / setDir); no range or arc test. zone = a Hitpoints LOD zone to hit.
//   diag_explode {unit | pos:[x,z], ammo, offset?:[dx,dz], height? (0.3)}
//                a real projectile of that ammo created at the point ("ammo" createVehicle), so it explodes there
//                with its normal damage path (job 164: damage without a Shot has no ammo name and the undead code
//                read it as a share of the unit's health). Tests "explosions only while ..." rules.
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
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Evaluator/express.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <string>

#ifdef GetObject
#undef GetObject
#endif

// World.cpp: the render-view override (also used by the triSetView test verb)
extern void World_SetTriViewOverride(Vector3Par pos, Vector3Par dir, Vector3Par up);
extern void World_ClearTriViewOverride();
extern void World_SetTriViewFov(float fov);

namespace Poseidon::Dev::OpDiag
{
namespace
{
GameVarSpace s_diag9Scope;

Object* Eval9(const char* code)
{
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs || !code || !code[0])
        return nullptr;
    gs->BeginContext(&s_diag9Scope);
    GameValue v = gs->Evaluate(code);
    gs->EndContext();
    return GetObject(v);
}

const char* Str9(cJSON* root, const char* key)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v && cJSON_IsString(v) ? v->valuestring : nullptr;
}

bool Has9(cJSON* root, const char* key)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v && cJSON_IsNumber(v);
}

double Num9(cJSON* root, const char* key, double def)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    return v && cJSON_IsNumber(v) ? v->valuedouble : def;
}

bool Bool9(cJSON* root, const char* key, bool def)
{
    cJSON* v = cJSON_GetObjectItemCaseSensitive(root, key);
    if (!v)
        return def;
    return cJSON_IsTrue(v) || (cJSON_IsNumber(v) && v->valuedouble != 0);
}

std::string Err9(const char* what)
{
    std::string o = "{\"ok\":false,\"error\":";
    AppendJsonString(o, what);
    return o + "}\n";
}

std::string V9(Vector3Par v)
{
    std::string o;
    Internal::Vec(o, v);
    return o;
}

// ---- diag_camera ----------------------------------------------------------------------------------------
struct CamState
{
    OLink<Object> unit;
    bool active = false;
    bool follow = true;
    bool clear = true;
    float az = 0, elev = 10, dist = -1, height = -1;
    Vector3 lastPos = VZero;
    // (20 Nov 2026) view "eye": through the unit's own eyes - its "pilot" point (CameraPosition), looking where its
    // body faces (what a monster brain's view test uses), with the brain's own field of view (x fovAlertMul when
    // roused, capped for the picture) unless fov (degrees across) is given
    bool eye = false;
    float eyeFov = 0;
    // (20 Nov 2026) view "overhead": height m (default 3) straight above its head, looking down, its front up the
    // picture; view "claw" / "bone": riding a forearm - behind the "from" joint looking down the arm past the "to"
    // joint (claw: side "left" (default) / "right": an Amnesia rig's elbow -> hand end, else the CWA soldier's
    // ploket -> pruka / lloket -> lruka); both show the hit readout (CameraHud)
    bool overhead = false;
    bool bone = false;
    std::string from, to;
    std::vector<std::string> fromAlt, toAlt; // (claw: names tried in turn)
    float side = 0; // which side of the body the camera keeps (-1 left, +1 right; 0: from the hand's first place)
    // (20 Nov 2026) view "feet": at shin height beside its feet (side, dist 1.6 m), looking at the ground between them;
    // each toe marked green planted / red sliding on the ground / white in the air, with a readout (CameraHud)
    bool feet = false;
};
CamState s_cam;

// the feet view's measure of each toe, every frame: place, ground speed, height over the ground
struct FootNow
{
    std::string name;
    Vector3 pos = VZero, last = VZero;
    double lastT = -1;
    float speed = 0, height = 0;
    float lowest = 1e9f; // the lowest it has been: a rig's toe joint sits above the sole (CWA soldier ~9 cm)
    bool valid = false;
    bool Down() const { return height < lowest + 0.05f; }
    // (26 Nov 2026) one footfall: where it came down, the ground it slid over since (summed), when
    bool wasDown = false;
    Vector3 downAt = VZero, prevDown = VZero;
    double downT = 0;
    float slid = 0;
};
FootNow s_foot[2];

bool JointWorld(Man* man, const char* name, Vector3& out); // (below)

//! the two toe joints of a rig: Amnesia's (joint25 / joint28), else the CWA soldier's toes or feet
bool FeetJoints(Man* m, Vector3& a, Vector3& b, const char*& na, const char*& nb)
{
    static const char* kPairs[][2] = {{"joint25", "joint28"}, {"lprsty", "pprsty"}, {"lchodidlo", "pchodidlo"}};
    for (auto& pr : kPairs)
        if (JointWorld(m, pr[0], a) && JointWorld(m, pr[1], b))
        {
            na = pr[0];
            nb = pr[1];
            return true;
        }
    return false;
}

//! measure both feet now (speed over the ground from the last frame; height above the surface)
void MeasureFeet(Man* m)
{
    Vector3 p[2];
    const char* n[2];
    if (!FeetJoints(m, p[0], p[1], n[0], n[1]))
    {
        s_foot[0].valid = s_foot[1].valid = false;
        return;
    }
    const double now = Glob.time.toFloat();
    for (int i = 0; i < 2; i++)
    {
        FootNow& f = s_foot[i];
        if (f.name != n[i])
            f = FootNow{};
        f.name = n[i];
        f.pos = p[i];
        // (over at least 0.1 s of mission time: across one short frame a swinging foot read 9-13 m/s)
        if (f.lastT < 0)
        {
            f.last = p[i];
            f.lastT = now;
        }
        else if (now - f.lastT >= 0.1)
        {
            Vector3 d = p[i] - f.last;
            d[1] = 0;
            f.speed = d.Size() / float(now - f.lastT);
            f.last = p[i];
            f.lastT = now;
        }
        f.height = GLandscape ? p[i].Y() - GLandscape->SurfaceY(p[i].X(), p[i].Z()) : 0;
        f.lowest = std::min(f.lowest, f.height);
        f.valid = true;
        // (26 Nov 2026, Dec: "Brute still moves odd") each footfall's slide, as an event when the foot lifts:
        // foot_slide {foot, sec down, cm slid (path over the ground), cm net (where it lifted from where it landed),
        // move} - the real foot, after the engine's blend and rate stretch (the offline foot_slide.py is the clip)
        if (f.lowest < 1e8f)
        {
            const bool down = f.Down();
            if (down && !f.wasDown)
            {
                f.downAt = f.prevDown = p[i];
                f.downT = now;
                f.slid = 0;
            }
            else if (down)
            {
                Vector3 d = p[i] - f.prevDown;
                d[1] = 0;
                f.slid += d.Size();
                f.prevDown = p[i];
            }
            else if (f.wasDown && now - f.downT > 0.03)
            {
                Vector3 net = f.prevDown - f.downAt;
                net[1] = 0;
                ::Poseidon::Dev::OpDiag::Ev e("foot_slide");
                e.Obj("unit", m).Str("foot", f.name.c_str()).Str("move", m->DiagMoveName().c_str())
                    .Num("sec", now - f.downT).Num("cm", f.slid * 100.0f).Num("net", net.Size() * 100.0f)
                    .Num("speed", m->Speed().SizeXZ());
            }
            f.wasDown = down;
        }
    }
}

//! a joint's place in the current pose (world): the selection's heaviest vertex near its middle, animated
bool JointWorld(Man* man, const char* name, Vector3& out)
{
    LODShape* sh = man->GetShape();
    Shape* lod0 = sh && sh->NLevels() ? sh->Level(0) : nullptr;
    if (!lod0 || !name || !*name)
        return false;
    const int si = lod0->FindNamedSel(name);
    if (si < 0)
        return false;
    const NamedSelection& ns = lod0->NamedSel(si);
    if (ns.Size() <= 0)
        return false;
    Vector3 c = VZero;
    for (int i = 0; i < ns.Size(); i++)
        c += lod0->Pos(ns[i]);
    c *= 1.0f / ns.Size();
    int best = -1;
    float bestScore = 1e30f;
    for (int i = 0; i < ns.Size(); i++)
    {
        const float score = lod0->Pos(ns[i]).Distance2(c) + (255 - ns.Weight(i)) * 0.01f;
        if (score < bestScore)
        {
            bestScore = score;
            best = ns[i];
        }
    }
    if (best < 0)
        return false;
    out = man->PositionModelToWorld(man->AnimatePoint(0, best));
    return true;
}

bool JointAny(Man* man, const std::string& first, const std::vector<std::string>& alt, Vector3& out)
{
    if (JointWorld(man, first.c_str(), out))
        return true;
    for (const std::string& n : alt)
        if (JointWorld(man, n.c_str(), out))
            return true;
    return false;
}

// the hit readout: the last damaging hit by the camera's unit
struct HitNote
{
    double when = -1;
    std::string text;
};
HitNote s_hit;

//! the eye view's field of view across, degrees: the given one, or a monster brain's own, else 90
float EyeFovDeg(const Object* o)
{
    if (s_cam.eyeFov > 0)
        return s_cam.eyeFov;
#if OPDIAG_MALPRAVE_MONSTERS
    if (const Man* m = dyn_cast<const Man>(o))
        if (const MonsterBrainParams* p = m->Type()->_monsterBrain)
        {
            const uint8_t s = m->_monster.state;
            const bool roused = s == MBInvestigate || MonsterRoused(s);
            return std::min(160.0f, p->fov * (roused ? p->fovAlertMul : 1.0f));
        }
#endif
    return 90.0f;
}

bool ViewAngles(const char* view, float& az, float& elev)
{
    struct V
    {
        const char* name;
        float az, elev;
    };
    static const V kViews[] = {{"front", 0, 8},     {"rear", 180, 8},     {"left", -90, 8},  {"right", 90, 8},
                               {"top", 0, 89},      {"corner", 45, 25},   {"corner2", 225, 25},
                               {"corner3", -45, 25}, {"corner4", 135, 25}, {"low", 0, -5}};
    for (const V& v : kViews)
        if (stricmp(view, v.name) == 0)
        {
            az = v.az;
            elev = v.elev;
            return true;
        }
    return false;
}

//! camera position / direction / up for the current state; false when the unit is gone
bool CamTransform(Vector3& pos, Vector3& dir, Vector3& up, Vector3& focus, float& dist)
{
    Object* o = s_cam.unit.GetLink();
    if (!o)
        return false;
    Vector3 fwd = o->Direction();
    fwd[1] = 0;
    if (fwd.SquareSize() < 1e-6f)
        fwd = Vector3(0, 0, 1);
    fwd.Normalize();
    if (s_cam.eye)
    {
        pos = o->CameraPosition();
        if (pos.SquareSize() < 1e-6f)
            pos = o->Position() + VUp * 1.7f;
        dir = fwd;
        up = VUp;
        pos += dir * 0.3f; // (just in front of its face: from inside the head the model's own skull fills the view)
        focus = pos + dir * 10.0f;
        dist = 0;
        return true;
    }
    if (s_cam.feet)
    {
        Man* m = dyn_cast<Man>(o);
        Vector3 a, b;
        const char *na, *nb;
        if (!m || !FeetJoints(m, a, b, na, nb))
            return false;
        const Vector3 side = VUp.CrossProduct(fwd);
        focus = (a + b) * 0.5f + VUp * 0.15f;
        pos = focus + side * ((s_cam.side >= 0 ? 1.0f : -1.0f) * (s_cam.dist > 0 ? s_cam.dist : 1.6f)) + VUp * 0.2f;
        dir = focus - pos;
        dir.Normalize();
        up = VUp;
        dist = pos.Distance(focus);
        return true;
    }
    if (s_cam.overhead)
    {
        Vector3 head = o->CameraPosition();
        if (head.SquareSize() < 1e-6f)
            head = o->Position() + VUp * 1.7f;
        focus = head;
        pos = head + VUp * (s_cam.height > 0 ? s_cam.height : 3.0f);
        dir = -VUp;
        up = fwd; // (its front up the picture)
        dist = pos.Y() - head.Y();
        return true;
    }
    if (s_cam.bone)
    {
        Man* m = dyn_cast<Man>(o);
        Vector3 a, b;
        if (!m || !JointAny(m, s_cam.from, s_cam.fromAlt, a) || !JointAny(m, s_cam.to, s_cam.toAlt, b))
            return false;
        (void)a;
        // over the claw: outside the arm (on the hand's side of the body), behind and above it, looking ahead past the
        // hand - the claw in the near corner, what it swings at beyond. (Looking DOWN the arm, a hanging arm put the
        // view on the ground past its own belly: the first try, 20 Nov 2026.)
        const Vector3 side = VUp.CrossProduct(fwd);
        // (the side is kept: chosen each frame from the hand, a swing across the body flipped the camera over)
        if (s_cam.side == 0)
            s_cam.side = (b - o->Position()) * side >= 0 ? 1.0f : -1.0f;
        const float s = s_cam.side;
        const float back = s_cam.dist > 0 ? s_cam.dist : 0.9f;
        pos = b + side * (0.7f * s) + VUp * 0.35f - fwd * back;
        focus = b + fwd * 1.2f;
        dir = focus - pos;
        dir.Normalize();
        up = VUp;
        dist = pos.Distance(b);
        return true;
    }
    const Vector3 right = VUp.CrossProduct(fwd); // +X = the unit's right (Melee.cpp convention)
    float lo = 0, hi = 1.8f, size = 1.8f;
    if (LODShape* sh = o->GetShape())
    {
        lo = sh->Min().Y();
        hi = sh->Max().Y();
        const float w = std::max(sh->Max().X() - sh->Min().X(), sh->Max().Z() - sh->Min().Z());
        size = std::max(hi - lo, w);
    }
    focus = o->Position() + Vector3(0, s_cam.height >= 0 ? s_cam.height : (lo + hi) * 0.5f, 0);
    if (s_cam.height < 0)
        if (Man* m = dyn_cast<Man>(o))
            if (Shape* hs = o->GetShape() ? o->GetShape()->HitpointsLevel() : nullptr; hs && hs->NPos() > 0)
            {
                // job 164: a kneeling / fallen / dead pose left the bind-pose middle: aim at the middle of the pose
                const int level = o->GetShape()->FindHitpoints();
                Vector3 mn(1e9f, 1e9f, 1e9f), mx(-1e9f, -1e9f, -1e9f);
                for (int i = 0; i < hs->NPos(); i++)
                {
                    const Vector3 p = m->AnimatePoint(level, i);
                    for (int k = 0; k < 3; k++)
                    {
                        mn[k] = std::min(mn[k], p[k]);
                        mx[k] = std::max(mx[k], p[k]);
                    }
                }
                focus = o->PositionModelToWorld((mn + mx) * 0.5f);
            }
    dist = s_cam.dist > 0 ? s_cam.dist : std::max(2.0f, size * 1.7f);
    const float a = s_cam.az * (H_PI / 180.0f), e = s_cam.elev * (H_PI / 180.0f);
    const Vector3 flat = fwd * std::cos(a) + right * std::sin(a);
    pos = focus + flat * (std::cos(e) * dist) + VUp * (std::sin(e) * dist);
    if (GLandscape)
    {
        const float g = GLandscape->SurfaceY(pos.X(), pos.Z());
        if (pos.Y() < g + 0.15f)
            pos[1] = g + 0.15f;
    }
    dir = focus - pos;
    dir.Normalize();
    up = std::fabs(dir.Y()) > 0.97f ? fwd : VUp; // straight down: the unit's front is "up" in the picture
    return true;
}

bool CamApply(std::string* hidden, int* nHidden)
{
    Vector3 pos, dir, up, focus;
    float dist;
    if (!CamTransform(pos, dir, up, focus, dist))
        return false;
    // orthonormal up for SetDirectionAndUp
    Vector3 side = up.CrossProduct(dir);
    side.Normalize();
    up = dir.CrossProduct(side);
    World_SetTriViewOverride(pos, dir, up);
    // the eye: the view as wide as the brain's (engine fov 0.75 = 90 degrees across: tan(half) x 0.75)
    const float fovDeg = s_cam.eye ? EyeFovDeg(s_cam.unit.GetLink())
                                   : (s_cam.bone || s_cam.overhead || s_cam.feet) && s_cam.eyeFov > 0 ? s_cam.eyeFov
                                   : s_cam.bone ? 80.0f
                                   : s_cam.feet ? 60.0f : 0.0f;
    World_SetTriViewFov(fovDeg > 0 ? std::tan(fovDeg * 0.5f * (H_PI / 180.0f)) * 0.75f : 0.0f);
    if (s_cam.feet)
        if (Man* m = dyn_cast<Man>(s_cam.unit.GetLink()))
        {
            MeasureFeet(m);
            for (const FootNow& f : s_foot)
                if (f.valid)
                {
                    // green planted, red on the ground but sliding, white in the air (one frame's mark)
                    const bool down = f.Down();
                    const uint32_t col = !down ? 0xffffffff : f.speed > 0.25f ? 0xff3030ff : 0x30ff30ff;
                    Internal::AddDraw(1, f.pos, f.pos, 0.05f, col, 0.04f, nullptr);
                }
        }
    if (s_cam.clear && !s_cam.eye && !s_cam.bone && !s_cam.feet) // (eye / claw / feet hide nothing)
    {
        Internal::XrayClearOwner(2);
        // everything whose footprint comes within 0.6 m of the line of sight, except the unit itself
        const Vector3 nearPt = pos + dir * 0.3f; // not "near": a Windows macro
        const int n = Internal::XrayAddSegment(nearPt, focus, 0.6f, false, 2, s_cam.unit.GetLink(), hidden);
        if (nHidden)
            *nHidden = n;
    }
    s_cam.lastPos = pos;
    return true;
}

std::string CameraCmd(cJSON* root)
{
    if (Bool9(root, "off", false))
    {
        s_cam = CamState{};
        World_ClearTriViewOverride();
        Internal::XrayClearOwner(2);
        return "{\"camera\":\"mission\",\"ok\":true}\n";
    }
    Object* o = Eval9(Str9(root, "unit"));
    if (!o)
        return Err9("unit required (a mission variable name)");
    CamState c;
    c.unit = o;
    c.active = true;
    float az = 0, elev = 8;
    if (const char* view = Str9(root, "view"))
    {
        c.eyeFov = (float)Num9(root, "fov", 0);
        if (c.eyeFov > 0) // (tan(fov/2) runs away near 180: keep a usable lens; bug hunt 20 Nov 2026)
            c.eyeFov = std::clamp(c.eyeFov, 5.0f, 150.0f);
        if (stricmp(view, "eye") == 0)
            c.eye = true;
        else if (stricmp(view, "overhead") == 0)
            c.overhead = true;
        else if (stricmp(view, "feet") == 0)
        {
            c.feet = true;
            const char* side = Str9(root, "side");
            c.side = side && stricmp(side, "left") == 0 ? -1.0f : 1.0f;
        }
        else if (stricmp(view, "claw") == 0)
        {
            c.bone = true;
            const char* side = Str9(root, "side");
            const bool right = side && stricmp(side, "right") == 0;
            c.side = right ? 1.0f : -1.0f;
            c.from = right ? "rightelbow" : "leftelbow";
            c.to = right ? "rightindexfinger03" : "lefthandend";
            c.fromAlt = {right ? "righthand" : "lefthand", right ? "ploket" : "lloket"};
            c.toAlt = {right ? "righthand" : "lefthand", right ? "pruka" : "lruka"};
        }
        else if (stricmp(view, "bone") == 0)
        {
            c.bone = true;
            const char* f = Str9(root, "from");
            const char* t = Str9(root, "to");
            if (!f || !t)
                return Err9("view bone: from and to (joint selection names, e.g. leftelbow, lefthandend)");
            c.from = f;
            c.to = t;
        }
        else if (!ViewAngles(view, az, elev))
            return Err9("view: eye, overhead, claw, bone, front, rear, left, right, top, corner, corner2, corner3, "
                        "corner4, low (or az / elev)");
    }
    c.az = (float)Num9(root, "az", az);
    c.elev = std::clamp((float)Num9(root, "elev", elev), -30.0f, 89.0f);
    c.dist = (float)Num9(root, "dist", -1);
    c.height = Has9(root, "height") ? (float)Num9(root, "height", -1) : -1.0f;
    c.follow = Bool9(root, "follow", true);
    c.clear = Bool9(root, "clear", true);
    s_cam = c;
    std::string hidden = "[";
    int n = 0;
    if (!CamApply(&hidden, &n))
        return Err9("unit gone");
    hidden += ']';
    Vector3 pos, dir, up, focus;
    float dist = 0;
    CamTransform(pos, dir, up, focus, dist);
    char b[160];
    std::snprintf(b, sizeof b, ",\"az\":%.1f,\"elev\":%.1f,\"dist\":%.2f,\"follow\":%s,\"hidden\":%d,\"objects\":", s_cam.az,
                  s_cam.elev, dist, s_cam.follow ? "true" : "false", n);
    std::string out = "{\"unit\":";
    AppendJsonString(out, ObjName(o).c_str());
    out += ",\"pos\":" + V9(pos) + ",\"focus\":" + V9(focus) + b + hidden + ",\"ok\":true}\n";
    return out;
}

// ---- diag_melee -------------------------------------------------------------------------------------------
const AmmoType* FindAmmo(const char* name)
{
    if (!name || !name[0])
        return nullptr;
    return dynamic_cast<const AmmoType*>(VehicleTypes.New(name));
}

//! a world point of a Hitpoints LOD zone (the zone vertex nearest the zone's centre that resolves to the zone)
bool ZonePoint(Man* man, const char* zone, Vector3& world)
{
#if !OPDIAG_MALPRAVE_MONSTERS
    return false; // hit zones are Open Malprave's (Man::DiagHitZone)
#else
    LODShape* sh = man->GetShape();
    Shape* hs = sh ? sh->HitpointsLevel() : nullptr;
    if (!hs)
        return false; // (ZonePoint)
    const int si = hs->FindNamedSel(zone);
    if (si < 0 || hs->NamedSel(si).Size() <= 0)
        return false;
    const NamedSelection& sel = hs->NamedSel(si);
    const int level = sh->FindHitpoints();
    float cx = 0, cy = 0, cz = 0;
    for (int j = 0; j < sel.Size(); j++)
    {
        const Vector3 p = man->AnimatePoint(level, sel[j]);
        cx += p.X(), cy += p.Y(), cz += p.Z();
    }
    const Vector3 mid(cx / sel.Size(), cy / sel.Size(), cz / sel.Size());
    Vector3 best = mid;
    float bd = FLT_MAX;
    for (int j = 0; j < sel.Size(); j++)
    {
        const Vector3 p = man->AnimatePoint(level, sel[j]);
        const float d = p.Distance2(mid);
        if (d < bd && stricmp((const char*)man->DiagHitZone(p), zone) == 0)
        {
            bd = d;
            best = p;
        }
    }
    world = man->PositionModelToWorld(best);
    return true;
#endif
}

std::string MeleeCmd(cJSON* root)
{
#if !OPDIAG_MALPRAVE_MONSTERS
    return Err9("diag_melee needs Open Malprave's melee (OPDIAG_MALPRAVE_MONSTERS)");
#else
    Man* from = dyn_cast<Man>(Eval9(Str9(root, "from")));
    Object* target = Eval9(Str9(root, "target"));
    if (!from || !target)
        return Err9("from (a Man) and target required");
    const AmmoType* ammo = FindAmmo(Str9(root, "ammo"));
    if (!ammo || ammo->_simulation != AmmoShotMelee)
        return Err9("ammo: a CfgAmmo class with simulation = shotMelee");
    Vector3 pos = target->Position() + Vector3(0, 1.0f, 0);
    Man* tm = dyn_cast<Man>(target);
    if (const char* zone = Str9(root, "zone"))
        if (!tm || !ZonePoint(tm, zone, pos))
            return Err9("no such zone in the target's Hitpoints LOD");
    Watch(target, true);
    Vector3 to = from->Position() - target->Position();
    to[1] = 0;
    const bool behind = to.SquareSize() > 1e-4f && to.Normalized().DotProduct(target->Direction()) < -0.3f;
    const float before = target->GetRawTotalDammage();
    bool handled = tm && tm->MeleeHit(from, ammo, pos);
    if (!handled)
        target->DirectDammage(nullptr, from, pos, ammo->hit); // what Melee.cpp ApplyHit does for anything else
    OnMeleeHit(from, target, ammo, pos, handled);
    std::string out = "{\"from\":";
    AppendJsonString(out, ObjName(from).c_str());
    out += ",\"target\":";
    AppendJsonString(out, ObjName(target).c_str());
    char b[200];
    std::snprintf(b, sizeof b, ",\"behind\":%s,\"cof\":%s,\"before\":%.4f,\"after\":%.4f,\"dead\":%s,\"staggered\":%s",
                  behind ? "true" : "false", handled ? "true" : "false", before, target->GetRawTotalDammage(),
                  target->IsDammageDestroyed() ? "true" : "false", tm && tm->IsStaggered() ? "true" : "false");
    out += b;
    out += ",\"pos\":" + V9(pos) + ",\"ok\":true}\n";
    return out;
#endif
}

// ---- diag_explode -----------------------------------------------------------------------------------------
// job 164: Landscape::ExplosionDammage without a Shot passes NO ammo name to DoDammage, which the undead code treats as
// "a share of the whole unit" (falls, run over): 620 points from a Shell73 8 m away. So the explosion is a real
// projectile: "<ammo>" createVehicle [x, z, h] - it explodes where it is created, the damage carries the ammo name.
GameVarSpace s_diag9Exec;

std::string ExplodeCmd(cJSON* root)
{
    const char* ammoName = Str9(root, "ammo");
    const AmmoType* ammo = FindAmmo(ammoName);
    if (!ammo)
        return Err9("ammo: a CfgAmmo class (e.g. a grenade or shell)");
    Vector3 pos;
    bool have = false;
    if (Object* o = Eval9(Str9(root, "unit")))
    {
        pos = o->Position();
        have = true;
    }
    cJSON* p = cJSON_GetObjectItemCaseSensitive(root, "pos");
    if (!have && p && cJSON_IsArray(p) && cJSON_GetArraySize(p) >= 2)
    {
        pos = Vector3((float)cJSON_GetArrayItem(p, 0)->valuedouble, 0, (float)cJSON_GetArrayItem(p, 1)->valuedouble);
        have = true;
    }
    if (!have || !GLandscape)
        return Err9("unit or pos:[x,z] required");
    cJSON* off = cJSON_GetObjectItemCaseSensitive(root, "offset");
    if (off && cJSON_IsArray(off) && cJSON_GetArraySize(off) >= 2)
        pos += Vector3((float)cJSON_GetArrayItem(off, 0)->valuedouble, 0, (float)cJSON_GetArrayItem(off, 1)->valuedouble);
    const float h = (float)Num9(root, "height", 0.3);
    GameState* gs = GWorld ? GWorld->GetGameState() : nullptr;
    if (!gs)
        return Err9("no game state");
    char code[256];
    std::snprintf(code, sizeof code, "\"%s\" createVehicle [%.2f, %.2f, %.2f]", ammoName, pos.X(), pos.Z(), h);
    gs->BeginContext(&s_diag9Exec);
    gs->Execute(code);
    gs->EndContext();
    if (DrawEnabled())
        DrawCross(pos + Vector3(0, h, 0), std::max(0.3f, ammo->indirectHitRange), 0xff3090ff, 5);
    char b[200];
    std::snprintf(b, sizeof b, ",\"indirectHit\":%.2f,\"indirectHitRange\":%.2f,\"ok\":true}\n", ammo->indirectHit,
                  ammo->indirectHitRange);
    return "{\"pos\":" + V9(pos) + b;
}
} // namespace

namespace Internal
{
void Tick9(double /*realNow*/)
{
    if (!s_cam.active)
        return;
    if (!s_cam.unit.GetLink())
    {
        s_cam = CamState{};
        World_ClearTriViewOverride();
        XrayClearOwner(2);
        return;
    }
    if (s_cam.follow)
        CamApply(nullptr, nullptr);
}

void NoteHit(const Object* by, const Object* target, const char* ammo, const char* zones, float lost, bool dead)
{
    if (!s_cam.active || !by || by != s_cam.unit.GetLink())
        return;
    char b[320];
    std::snprintf(b, sizeof b, "HIT %s  %s  -%.1f%s  %s", target ? ObjName(target).c_str() : "?", zones ? zones : "",
                  lost, dead ? "  KILLED" : "", ammo ? ammo : "");
    s_hit.when = Glob.time.toFloat();
    s_hit.text = b;
}

std::string CameraHud()
{
    if (!s_cam.active || !(s_cam.bone || s_cam.overhead || s_cam.feet))
        return "";
    Man* m = dyn_cast<Man>(s_cam.unit.GetLink());
    if (!m)
        return "";
    std::string out = m->DiagMoveName();
    if (s_cam.feet)
    {
        char b[200];
        std::snprintf(b, sizeof b, "   body %.2f m/s", m->Speed().SizeXZ());
        out += b;
        for (const FootNow& f : s_foot)
            if (f.valid)
            {
                const bool down = f.Down();
                std::snprintf(b, sizeof b, "\n%s  %s  %.2f m/s  %.2f m up", f.name.c_str(),
                              !down ? "in the air" : f.speed > 0.25f ? "SLIDING" : "planted", f.speed, f.height);
                out += b;
            }
        return out;
    }
#if OPDIAG_MALPRAVE_MONSTERS
    const MeleeSwingState& ms = m->DiagMelee();
    if (ms.windowsOpen)
        out += "   HIT WINDOW OPEN";
    else if (ms.windowsDone)
        out += "   (window done)";
#endif
    if (s_hit.when >= 0 && Glob.time.toFloat() - s_hit.when < 3.0)
        out += "\n" + s_hit.text;
    return out;
}
} // namespace Internal

void RegisterHarness9(HarnessServer& hs)
{
    hs.RegisterCommand({"diag_camera",
                        "OpDiag9: pin the render camera on a unit (front / rear / left / right / top / corner... or "
                        "az / elev), follow it, hide what is in between; {off:true} back to the mission camera",
                        {{"unit", "string", false},
                         {"view", "string", false},
                         {"dist", "number", false},
                         {"height", "number", false},
                         {"az", "number", false},
                         {"elev", "number", false},
                         {"follow", "bool", false},
                         {"clear", "bool", false},
                         {"fov", "number", false},
                         {"side", "string", false},
                         {"from", "string", false},
                         {"to", "string", false},
                         {"off", "bool", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return CameraCmd(root); });
    hs.RegisterCommand({"diag_melee",
                        "OpDiag9: a melee hit (shotMelee ammo) from one unit on another through Man::MeleeHit",
                        {{"from", "string", true}, {"target", "string", true}, {"ammo", "string", true},
                         {"zone", "string", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return MeleeCmd(root); });
    hs.RegisterCommand({"diag_explode",
                        "OpDiag9: a real projectile of an ammo created at a unit / point: it explodes there",
                        {{"ammo", "string", true}, {"unit", "string", false}, {"pos", "array", false},
                         {"offset", "array", false}, {"height", "number", false}}},
                       [](const std::string&, cJSON* root) -> std::string { return ExplodeCmd(root); });
}

} // namespace Poseidon::Dev::OpDiag

#endif // POSEIDON_DIAG
