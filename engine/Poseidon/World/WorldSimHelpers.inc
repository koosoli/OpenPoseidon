// Shared helpers for World.cpp — internal linkage only (safe to duplicate)

extern bool DisableTextures;
static bool timeJumpPreview = false;

#define LOG_ADD_REMOVE_VEHICLE 0
#define PERF_SIM 0

// Forward declarations for functions defined in WorldSetup.cpp
bool IsPlayerDead();
bool BreakIntro();
void ShowCinemaBorder(bool show);
ChatChannel ActualChatChannel();
void SetChatChannel(ChatChannel channel);
void PrevChatChannel();
void NextChatChannel();
#if _ENABLE_CHEATS
void DebugOperMap();
void DebugOperMap(AIUnit* unit);
void DebugOperMapTrouble();
extern bool forceControlsPaused;
#endif
extern bool showCinemaBorder;

const float ZoomSpeed = 8;

static void KeepNZone(float& value, float cursor, float pos, float size, float fov)
{
    float minNZone = pos - size;
    float maxNZone = pos + size;
    if (cursor < minNZone)
    {
        value += (minNZone - cursor) * fov;
    }
    else if (cursor > maxNZone)
    {
        value -= (cursor - maxNZone) * fov;
    }
}

inline Matrix3 CameraChange(float heading, float dive)
{
    return Matrix3(MRotationY, heading) * Matrix3(MRotationX, dive);
}

#if 1

struct SecondaryContext
{
    float deltaT;
    float noAccDeltaT;
    Entity* cameraVehicle;
    bool insideVehicle;
    World* world;
};

static void DoBackgroundSimulate(void* context)
{
    SecondaryContext* sContext = static_cast<SecondaryContext*>(context);
    sContext->world->BackgroundSimulate(sContext->deltaT, sContext->noAccDeltaT, sContext->cameraVehicle,
                                        sContext->insideVehicle);
}
#endif


static void DrawConnectionQuality(ConnectionQuality quality)
{
    PackedColor color;
    switch (quality)
    {
        default:
            Fail("Connection quality");
        case CQGood:
            // color = PackedColor(Color(0, 1, 0, 0.5));
            // break;
            return;
        case CQPoor:
            color = PackedColor(Color(1, 1, 0, 0.5));
            break;
        case CQBad:
            color = PackedColor(Color(1, 0, 0, 0.5));
            break;
    }
    float w = GEngine->Width2D(), h = GEngine->Height2D();
    MipInfo mip = GEngine->TextBank()->UseMipmap(nullptr, 0, 0);
    GEngine->Draw2D(mip, color, Rect2DPixel(0.97 * w, 0.96 * h, 0.03 * w, 0.04 * h));
}

// MrDudeX-Tunnel: the 3rd person camera of a man underground in a terrain hole (tunnel, cellar, bunker): a spring arm.
// Above ground ClipCamera keeps at least a third of the distance and lets the camera through models whose view density
// reads thin, and World.cpp then lifts it over the terrain between it and the man. Underground both put it outside the
// room: into the ceiling slab, or -- next to a wall, turning so the camera swings into it -- through the wall into the
// earth, from where the terrain lift took it up to the surface above (owner's test, 2026-11-07). Down here the arm from
// the head to the wanted camera position stops in front of the first solid: the geometry of any model, and the earth
// around the hole (under the terrain, outside every hole -- the fallback for a tunnel whose models have no geometry).
// It pulls in at once and eases out at the stock 1 m/s (maxDistSmooth); the camera stays on its line behind the man and
// only comes closer. Returns whether it applied (World.cpp then skips the terrain lift).
//   POSEIDON_CAM_UNDERGROUND=0  the stock behaviour        POSEIDON_CAM_LOG=1  one line a second on the arm
static bool UndergroundCameraArm(Vector3& cam, Object* focus, Vector3Val focusPos, Vector3Val wanted,
                                 float& maxDistSmooth)
{
    static const bool enabled = []
    {
        const char* v = std::getenv("POSEIDON_CAM_UNDERGROUND");
        return !(v && *v == '0');
    }();
    if (!enabled || !GLandscape || !GLandscape->InTerrainHoleBelow(focusPos, 0.5f))
    {
        return false;
    }
    const Vector3 seg = wanted - focusPos;
    const float len = seg.Size();
    if (!(len > 0.05f) || !std::isfinite(len))
    {
        return false;
    }
    const float margin = 0.3f; // kept in front of what stops the arm (the near plane must not reach into it)
    const float minArm = 0.2f;
    // the first model between the head and the wanted camera -- along the arm, and along four parallels 0.15 m beside,
    // above and below it: a wall the arm meets at a shallow angle then keeps its distance across the arm as well
    Vector3 aside = seg.CrossProduct(VUp);
    if (aside.SquareSize() < 1e-6f)
    {
        aside = Vector3(1, 0, 0); // looking straight down or up
    }
    aside.Normalize();
    Vector3 above = aside.CrossProduct(seg);
    above.Normalize();
    const float probe = 0.15f;
    const Vector3 offsets[] = {VZero, aside * probe, aside * -probe, above * probe, above * -probe};
    float geoLen = len; // how far the arm may reach before a model, its margin already taken off
    float geoHit = -1;  // where the first model is (log)
    for (const Vector3& off : offsets)
    {
        const bool parallel = off.SquareSize() > 0;
        CollisionBuffer geo;
        GLandscape->ObjectCollision(geo, focus, nullptr, focusPos + off, wanted + off, 0.15f, ObjIntersectGeom);
        for (int i = 0; i < geo.Size(); i++)
        {
            const CollisionInfo& hit = geo[i];
            if (!hit.object || hit.object == focus || !(hit.under < 1))
            {
                continue;
            }
            // a parallel that starts inside a model (a man walking along a wall, his shoulder at it) says nothing
            // about where the camera may go; only the arm itself counts then
            if (parallel && hit.under < 1e-3f)
            {
                continue;
            }
            const float at = len * hit.under;
            saturateMin(geoLen, at - (parallel ? 0.05f : margin)); // a parallel keeps its 0.15 m across the arm
            if (geoHit < 0 || at < geoHit)
            {
                geoHit = at;
            }
        }
    }
    // the earth: under the terrain and outside every hole (rock beside a tunnel, above its ceiling, below its floor)
    const auto earth = [](Vector3Par p)
    { return p.Y() < GLandscape->SurfaceY(p.X(), p.Z()) && !GLandscape->InTerrainHole(p.X(), p.Z(), nullptr, p.Y()); };
    float earthT = 1;
    int steps = int(len / 0.2f) + 1;
    saturateMax(steps, 2);
    saturateMin(steps, 40);
    float prevT = 0;
    for (int s = 1; s <= steps; s++)
    {
        const float t = float(s) / float(steps);
        if (earth(focusPos + seg * t))
        {
            float tIn = prevT, tOut = t;
            for (int i = 0; i < 6; i++)
            {
                const float m = 0.5f * (tIn + tOut);
                if (earth(focusPos + seg * m))
                {
                    tOut = m;
                }
                else
                {
                    tIn = m;
                }
            }
            earthT = tIn;
            break;
        }
        prevT = t;
    }
    float freeLen = geoLen;
    if (earthT < 1)
    {
        saturateMin(freeLen, len * earthT - margin);
    }
    saturateMax(freeLen, minArm);
    saturateMin(freeLen, len);
    saturateMin(maxDistSmooth, freeLen);
    const float used = floatMin(len, maxDistSmooth);
    cam = focusPos + seg * (used / len);

    static const bool logArm = []
    {
        const char* v = std::getenv("POSEIDON_CAM_LOG");
        return v && *v == '1';
    }();
    if (logArm)
    {
        static auto last = std::chrono::steady_clock::time_point{};
        const auto now = std::chrono::steady_clock::now();
        if (now - last > std::chrono::seconds(1))
        {
            last = now;
            LOG_INFO(World,
                     "Camera underground: head {:.2f} {:.2f} {:.2f}, arm {:.2f} m, model at {:.2f} m, "
                     "earth at {:.2f} m, used {:.2f} m, camera {:.2f} {:.2f} {:.2f}",
                     focusPos.X(), focusPos.Y(), focusPos.Z(), len, geoHit,
                     earthT < 1 ? len * earthT : -1.0f, used, cam.X(), cam.Y(), cam.Z());
        }
    }
    return true;
}

// returns whether the underground spring arm placed the camera (UndergroundCameraArm)
static bool ClipCamera(Vector3& cam, Object* focus, Vector3Val focusPos, float& maxDistSmooth)
{
    // find point on focus->cam line that is furthers and has no collision
    const Vector3 wanted = cam;

    CollisionBuffer col;
    // besides of direct line check also some area around
    const float sDist = 0.5;
    static const float coefs[][4] = {
        // up distance, aside distance, along distance, distance coef used
        {0, 0, 1, 1}, {sDist, 0, 1.2, 1.5}, {-sDist, 0, 1.2, 1.5}, {0, sDist, 1.2, 1.5}, {0, -sDist, 1.2, 1.5},
    };
    const int nCoefs = sizeof(coefs) / sizeof(*coefs);
    Vector3 dir = cam - focusPos;

    Vector3 up = VUp;
    Vector3 aside = dir.CrossProduct(up);
    aside.Normalize();
    up = dir.CrossProduct(aside);
    up.Normalize();
    /*
    LODShapeWithShadow *sphere = GScene->Preloaded(SphereModel);
    GScene->DrawDiagModel(focusPos+up*0.1,sphere);
    GScene->DrawDiagModel(focusPos+aside*0.1,sphere);
    */

    float dirSize2 = dir.SquareSize();
    float invDirSize = InvSqrt(dirSize2);
    float dirSize = dirSize2 * invDirSize;

    float minMaxDist = dirSize;
    Vector3 dirNorm = dir * invDirSize;

    int nCol = 0;
    for (int c = 0; c < nCoefs; c++)
    {
        float distTest = dirSize * coefs[c][2];
        Vector3 camPosAdj = cam + up * coefs[c][0] + aside * coefs[c][1] + dirNorm * coefs[c][2];
        GLandscape->ObjectCollision(col, focus, nullptr, focusPos, camPosAdj, 0.2, ObjIntersectView);
        if (col.Size() <= 0)
        {
            continue;
        }
        bool someCol = false;
        // find nearest t
        float minT = 1;
        for (int i = 0; i < col.Size(); i++)
        {
            const CollisionInfo& info = col[i];
            // ignore obstacle that are not opaque enough
            /*
            LOG_DEBUG(World,
                "%s: View density %.3f",
                (const char *)info.object->GetDebugName(),info.object->ViewDensity()
            );
            */
            if (info.object->ViewDensity() > -3.0f)
            {
                continue;
            }
            if (info.under < minT)
            {
                minT = info.under;
            }
            someCol = true;
        }

        if (someCol)
        {
            nCol++;
        }

        float maxDist = distTest * minT;
        maxDist -= 0.2f;
        saturateMax(maxDist, 0.5f);
        saturateMax(maxDist, 0.333f * dirSize);
        saturateMin(minMaxDist, maxDist * coefs[c][3]);
    }

    if (nCol > 3)
    {
        saturateMin(maxDistSmooth, minMaxDist);
    }
    cam = focusPos + dirNorm * floatMin(dirSize, maxDistSmooth);
    return UndergroundCameraArm(cam, focus, focusPos, wanted, maxDistSmooth);
}

