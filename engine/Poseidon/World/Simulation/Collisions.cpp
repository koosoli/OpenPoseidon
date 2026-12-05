#include <Poseidon/Core/RuntimeSwitch.hpp>
#include <Poseidon/World/Entities/Weapons/A3ShotLayers.hpp>
#include <Poseidon/World/Entities/Weapons/GrenadeFuse.hpp>
#include <Poseidon/World/Weather/AirflowField.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/World/Terrain/Roads.hpp>
#include <Poseidon/Dev/Diag/OpDiag.hpp> // DIAG-001 hooks, empty unless POSEIDON_DIAG
#include <Poseidon/World/Simulation/CollisionQueryMath.hpp>
#include <Poseidon/World/Physics/ProjectileImpulse.hpp>
#include <Poseidon/World/Entities/Weapons/Ballistics.hpp>
#include <Poseidon/Dev/Diag/TerrainBrush.hpp>
#include <Poseidon/World/Terrain/CraterField.hpp>
#include <Poseidon/World/Effects/FireVolumes.hpp>
#include <Poseidon/World/Effects/BuildingBreach.hpp>
#include <Poseidon/World/Effects/BreakablePillar.hpp>
#include <Poseidon/World/Effects/WindowGlass.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Weather/SnowField.hpp>
#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Terrain/EarthStreamingMode.hpp>
#include <Poseidon/World/Terrain/WaterSurfaceQuery.hpp>
#include <Poseidon/World/Terrain/WaterBodies.hpp>
#include <Poseidon/World/Terrain/WaterZones.hpp>
#include <stdlib.h>
#include <algorithm>
#include <atomic>
#include <vector>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Containers/Array2D.hpp>
#include <Poseidon/Foundation/Containers/StreamArray.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Memory/MemAlloc.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>

using namespace Poseidon;
namespace Poseidon
{
using Poseidon::Foundation::MStorage;
} // namespace Poseidon
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp> // aiExposed
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Rendering/WaterInteractionBridge.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/World/Scene/Thing.hpp>
#include <Poseidon/Dev/Diag/DiagModes.hpp>
#include <Poseidon/Dev/Diag/PhysicsProbe.hpp>
#include <Poseidon/Graphics/Rendering/Effects/UnderwaterBubbles.hpp>
#include <Poseidon/World/Entities/Infantry/SwimView.hpp>
#include <Poseidon/World/Entities/Weapons/UnderwaterBallistics.hpp>
#include <Poseidon/World/Entities/Vehicles/Armor/VehicleArmor.hpp> // armour
#define PROFILE_COLLISIONS 1

#if PROFILE_COLLISIONS
#else
#define START_PROFILE(name)
#define END_PROFILE(name)
#define PROFILE_SCOPE(name)
#endif

#if _ENABLE_CHEATS
#define STARS 1
#endif

void ObjRadiusRectangle(int& xMin, int& xMax, int& zMin, int& zMax, Vector3Par oPos, Vector3Par nPos, float radius)
{
    const float maxObjRadius = 25;
    radius += maxObjRadius;
    float xMinF = floatMin(nPos.X(), oPos.X()) - radius;
    float xMaxF = floatMax(nPos.X(), oPos.X()) + radius;
    float zMinF = floatMin(nPos.Z(), oPos.Z()) - radius;
    float zMaxF = floatMax(nPos.Z(), oPos.Z()) + radius;
    xMin = toIntFloor(xMinF * InvObjGrid);
    xMax = toIntFloor(xMaxF * InvObjGrid);
    zMin = toIntFloor(zMinF * InvObjGrid);
    zMax = toIntFloor(zMaxF * InvObjGrid);
    // make sure always at least one square is valid
    if (xMin < 0)
    {
        xMin = 0;
    }
    if (xMin > ObjRange - 1)
    {
        xMin = ObjRange - 1;
    }
    if (xMax < 0)
    {
        xMax = 0;
    }
    if (xMax > ObjRange - 1)
    {
        xMax = ObjRange - 1;
    }
    if (zMin < 0)
    {
        zMin = 0;
    }
    if (zMin > ObjRange - 1)
    {
        zMin = ObjRange - 1;
    }
    if (zMax < 0)
    {
        zMax = 0;
    }
    if (zMax > ObjRange - 1)
    {
        zMax = ObjRange - 1;
    }
}

void ObjRadiusRectangle(int& xMin, int& xMax, int& zMin, int& zMax, Vector3Par oPos, float radius)
{
    float xMinF = oPos.X() - radius;
    float xMaxF = oPos.X() + radius;
    float zMinF = oPos.Z() - radius;
    float zMaxF = oPos.Z() + radius;
    xMin = toIntFloor(xMinF * InvObjGrid);
    xMax = toIntFloor(xMaxF * InvObjGrid);
    zMin = toIntFloor(zMinF * InvObjGrid);
    zMax = toIntFloor(zMaxF * InvObjGrid);
    // make sure always at least one square is valid
    if (xMin < 0)
    {
        xMin = 0;
    }
    if (xMin > ObjRange - 1)
    {
        xMin = ObjRange - 1;
    }
    if (xMax < 0)
    {
        xMax = 0;
    }
    if (xMax > ObjRange - 1)
    {
        xMax = ObjRange - 1;
    }
    if (zMin < 0)
    {
        zMin = 0;
    }
    if (zMin > ObjRange - 1)
    {
        zMin = ObjRange - 1;
    }
    if (zMax < 0)
    {
        zMax = 0;
    }
    if (zMax > ObjRange - 1)
    {
        zMax = ObjRange - 1;
    }
}

extern Ref<Object> DrawDiagLine(Vector3Par from, Vector3Par to, PackedColor color);

#define DIAG 0
#define DIAG_LAND 0
#define DIAG_VISIBLE_THROUGH 0

void Landscape::ObjectCollision(CollisionBuffer& retVal, Object* with, const Frame& withPos, bool onlyVehicles) const
{
    if (!with->GetShape()->GeometryLevel())
    {
        return; // no geometry - no test
    }
    Vector3Val nPos = withPos.Position();
    Vector3Val oPos = with->Position();
    float radius = with->GetRadius();
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, oPos, nPos, radius);
    int x, z;
    for (x = xMin; x <= xMax; x++)
    {
        for (z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = _objects(x, z);
            const ObjectListFull* fullList = list.GetList();
            if (onlyVehicles && (!fullList || fullList->GetTypeVehicleCount() <= 0))
            {
                continue;
            }
            int n = onlyVehicles ? fullList->GetTypeVehicleCount() : list.Size();
            for (int i = 0; i < n; i++)
            {
                Object* obj = onlyVehicles ? fullList->GetTypeVehicle(i) : list[i];
                if (obj == with)
                {
                    continue;
                }
                if (obj->GetType() == Network && obj->GetShape()->FindGeometryLevel() < 0)
                {
                    continue; // no collisions with roads
                }
                if (obj->GetType() == Temporary)
                {
                    continue; // no collisions with temporary
                }
                if (obj->GetType() == TypeTempVehicle)
                {
                    continue;
                }
                // do not collide with "soft" dead objects (man bodies, trees)
                if (!obj->HasGeometry())
                {
                    continue;
                }
                // ObjectCollision(retVal,obj,with,withPos,prec);
                obj->Intersect(retVal, with);
            }
        }
    }
}

struct CheckObjectCollisionContext
{
    Object *with, *ignore;
    Vector3 beg, end;
    float radius;
    ObjIntersect type;
};

void Landscape::CheckObjectCollision(int x, int z, CollisionBuffer& retVal, CheckObjectCollisionContext& context) const
{
    if (!this_InRange(x, z))
    {
        return;
    }
    const ObjectList& list = _objects(x, z);
    int n = list.Size();
    for (int i = 0; i < n; i++)
    {
        Object* obj = list[i];
        if (obj == context.with)
        {
            continue;
        }
        if (obj == context.ignore)
        {
            continue;
        }
        if (obj->ScriptHidden())
        {
            continue; // Arma 2/3 hideObject: no collision
        }
        if (obj->GetType() == Network && obj->GetShape()->FindGeometryLevel() < 0)
        {
            continue; // no collisions with roads
        }
        if (obj->GetType() == Temporary)
        {
            continue; // no collisions with temporary
        }
        if (obj->GetType() == TypeTempVehicle)
        {
            continue;
        }
        obj->Intersect(retVal, context.beg, context.end, context.radius, context.type);
    }
}

void Landscape::ObjectCollision(CollisionBuffer& retVal, Object* with, Object* ignore, Vector3Par beg, Vector3Par end,
                                float radius, ObjIntersect type) const
{
    const int firstContact = retVal.Size();
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, beg, end, radius);
    int x, z;
    Vector3 boundingCenter = (end + beg) * 0.5;
    float boundingSphere = SweptSegmentBoundingRadius(end.Distance(beg), radius);

#define DDA_OPTIMIZED 0
#if DDA_OPTIMIZED
    if (boundingSphere < 50)
#endif
    {
        // PERF (2026-10-14): the rectangle above spans the whole segment, so a long query
        // walks O(length^2) cells -- the HUD's cursor ray (InGameUI::CheckCursorTarget, every
        // frame, several hundred metres) was 11% of the Durras main thread, nearly all of it
        // loading Objects this loop then threw away. A cell holding only static objects is
        // skipped when the segment passes beyond its reach: nothing in it could survive
        // Object::Intersect's own first test (LineQueryMaySkipCell has the proof). Cells with
        // anything non-static are walked as before.
        //   POSEIDON_OBJCOLL_CELL_CULL=0       the full walk, for an A/B
        //   POSEIDON_OBJCOLL_CELL_CULL=verify  both, and log any query where they differ
        static const int cellCull = []
        {
            const char* v = std::getenv("POSEIDON_OBJCOLL_CELL_CULL");
            if (v && std::strcmp(v, "verify") == 0)
                return 2;
            return (v && *v == '0') ? 0 : 1;
        }();
        int cellsSkipped = 0, cellsWalked = 0;
        const auto visitCell = [&](const ObjectList& list, CollisionBuffer& out)
        {
            const int n = list.SizeNotEmpty();
            for (int i = 0; i < n; i++)
            {
                Object* obj = list[i];
                if (obj == with)
                {
                    continue;
                }
                if (obj == ignore)
                {
                    continue;
                }
                if (obj->ScriptHidden())
                {
                    continue; // Arma 2/3 hideObject: no collision
                }
                if (obj->GetType() == Network && obj->GetShape()->FindGeometryLevel() < 0)
                {
                    continue; // no collisions with roads
                }
                if (obj->GetType() == Temporary)
                {
                    continue; // no collisions with temporary
                }
                if (obj->GetType() == TypeTempVehicle)
                {
                    continue;
                }
                float dist2 = obj->Position().Distance2Inline(boundingCenter);
                float maxDist2 = Square(boundingSphere + obj->GetRadius());
                if (dist2 > maxDist2)
                {
                    continue;
                }
                obj->Intersect(out, beg, end, radius, type);
            }
        };
        const auto walk = [&](CollisionBuffer& out, bool cull)
        {
            if (!cull)
            {
                for (x = xMin; x <= xMax; x++)
                {
                    for (z = zMin; z <= zMax; z++)
                    {
                        const ObjectList& list = _objects(x, z);
                        if (!list.Null())
                        {
                            visitCell(list, out);
                        }
                    }
                }
                return;
            }
            // The cells are stored row by row (z * range + x), and the walk above goes down
            // columns: on a 1024-cell native grid every step is a 16 KB stride, a cache and a
            // TLB miss per cell, and a cursor ray out to tacticalZ spans tens of thousands of
            // them. So scan rows, in memory order, keeping only cells the inline XZ summary
            // cannot rule out -- then visit those in the column order above, so results come
            // out exactly as the full walk orders them.
            const int height = zMax - zMin + 1;
            std::vector<int> keep;
            keep.reserve(64);
            for (z = zMin; z <= zMax; z++)
            {
                const float cz = z * _landGrid + _landGrid * 0.5f;
                for (x = xMin; x <= xMax; x++)
                {
                    const ObjectList& list = _objects(x, z);
                    if (list.Null())
                    {
                        continue;
                    }
                    const float cx = x * _landGrid + _landGrid * 0.5f;
                    const float d2 = SegmentPointDistance2(beg.X(), 0, beg.Z(), end.X(), 0, end.Z(), cx, 0, cz);
                    if (LineQueryMaySkipCell(d2, list.CullReachXZ()))
                    {
                        ++cellsSkipped;
                        continue;
                    }
                    keep.push_back((x - xMin) * height + (z - zMin));
                }
            }
            std::sort(keep.begin(), keep.end());
            for (const int key : keep)
            {
                x = xMin + key / height;
                z = zMin + key % height;
                const ObjectList& list = _objects(x, z);
                // Then in 3D against the cell's own sphere centre, which needs the list.
                if (list->GetNonStaticCount() == 0)
                {
                    const Vector3 c = list->GetBSphereCenter();
                    const float d2 = SegmentPointDistance2(beg.X(), beg.Y(), beg.Z(), end.X(), end.Y(), end.Z(), c.X(),
                                                           c.Y(), c.Z());
                    if (LineQueryMaySkipCell(d2, list->GetStaticReach()))
                    {
                        ++cellsSkipped;
                        continue;
                    }
                }
                ++cellsWalked;
                visitCell(list, out);
            }
        };
        walk(retVal, cellCull != 0);
        if (cellCull == 2)
        {
            CollisionBuffer reference;
            walk(reference, false);
            const int got = retVal.Size() - firstContact;
            bool equal = reference.Size() == got;
            for (int i = 0; equal && i < got; ++i)
            {
                const CollisionInfo& a = retVal[firstContact + i];
                const CollisionInfo& b = reference[i];
                equal = a.object == b.object && a.under == b.under && a.pos == b.pos;
            }
            // The denominators say whether a 0 means anything: queries that hit something,
            // and how many occupied cells the cull actually dropped.
            static std::atomic<int64_t> queries{0}, mismatches{0}, hitting{0}, hits{0}, skipped{0}, walked{0};
            const int64_t q = ++queries;
            const int64_t m = equal ? mismatches.load() : ++mismatches;
            hitting += reference.Size() > 0 ? 1 : 0;
            hits += reference.Size();
            skipped += cellsSkipped;
            walked += cellsWalked;
            if (!equal || (q & (q - 1)) == 0)
            {
                LOG_INFO(World,
                         "ObjectCollision cell cull verify: {} queries ({} with hits, {} hits), {} mismatched{}; "
                         "occupied cells skipped {} walked {}",
                         q, hitting.load(), hits.load(), m, equal ? "" : " (this one)", skipped.load(), walked.load());
            }
        }
    }
#if DDA_OPTIMIZED
    else
    {
        CheckObjectCollisionContext context;
        context.beg = beg;
        context.end = end;
        context.ignore = ignore;
        context.with = with;
        context.radius = radius;
        context.type = type;

        // assume max. 50 m objects present
        int border = toIntFloor(1.5 + 50 * _invLandGrid);

        int ox = toIntFloor(end.X() * _invLandGrid);
        int oz = toIntFloor(end.Z() * _invLandGrid);
        int sx = toIntFloor(beg.X() * _invLandGrid);
        int sz = toIntFloor(beg.Z() * _invLandGrid);
        int aox = abs(ox - sx), aoz = abs(oz - sz);
        const float sBorder = 1.5;

        if (aox > aoz)
        {
            // mainly horizontal - primary coordinate is x, derived is z
            float dd = float(oz - sz) / aox;
            int pd = ox > sx ? +1 : -1;
            int p = sx - pd * border;
            float d = sz - dd * border;
            int plen = aox + 2 * border + 1;
            for (int i = plen; --i >= 0;)
            {
                int dis = toIntFloor(d - sBorder);
                int die = toIntFloor(d + sBorder);
                for (int di = dis; di <= die; di++)
                {
                    CheckObjectCollision(p, di, retVal, context);
                }
                d += dd;
                p += pd;
            }
        }
        else if (aoz != 0)
        {
            // mainly vertical - primary coordinate is z, derived is x
            float dd = float(ox - sx) / aoz;
            int pd = oz > sz ? +1 : -1;
            int p = sz - pd * border;
            PoseidonAssert(abs(p) < 2000);
            float d = sx - dd * border;
            int plen = aoz + 2 * border + 1;
            for (int i = plen; --i >= 0;)
            {
                int dis = toIntFloor(d - sBorder);
                int die = toIntFloor(d + sBorder);
                for (int di = dis; di <= die; di++)
                {
                    CheckObjectCollision(p, di, retVal, context);
                }
                d += dd;
                p += pd;
            }
        }
        else
        {
            int ssx, ssz;
            for (ssx = -border; ssx <= border; ssx++)
                for (ssz = -border; ssz <= border; ssz++)
                {
                    CheckObjectCollision(ox + ssx, oz + ssz, retVal, context);
                }
        }
    }
#endif
    // Intersect can return a child proxy (e.g. a passenger) even when the
    // top-level vehicle is not excluded. Honour the query's exclusions there
    // too, without excluding the carrier or any of its other occupants.
    for (int i = retVal.Size() - 1; i >= firstContact; --i)
    {
        const Object* hit = retVal[i].object;
        if (hit && (hit == with || hit == ignore))
        {
            retVal.Delete(i);
        }
    }
}

float Landscape::UnderRoadSurface(const Object* obj, Vector3Par modelPos, float bumpy, float* dX, float* dZ,
                                  Texture** texture) const
{
    // if we are on road, return road surface parameters
    LODShape* lShape = obj->GetShape();
    Shape* shape = lShape->RoadwayLevel();
    PoseidonAssert(shape);
    if (!(shape->GetOrHints() & ClipLandOn))
    {
        float maxY = -1e10;
        float maxDX = 0, maxDZ = 0;
        Texture* maxTexture = nullptr;
        int i = 0;
        shape->InitPlanes();
        for (Offset f = shape->BeginFaces(), e = shape->EndFaces(); f < e; shape->NextFace(f), i++)
        {
            const Poly& face = shape->Face(f);
            const Plane& plane = shape->GetPlane(i);
            if (plane.Normal().Y() > -0.2f)
            {
                // ignore roadways that are too steep
                continue;
            }
            float y, dX, dZ;
            float under = plane.Distance(modelPos);
// max 1 m step allowed
#if STARS
            if (CHECK_DIAG(DECollision))
            {
                Vector3 sPos;
                LOG_DEBUG(Physics, "ModelPos {:.1f},{:.1f},{:.1f}", modelPos[0], modelPos[1], modelPos[2]);
                sPos = modelPos;
                obj->PositionModelToWorld(sPos, sPos);
                LOG_DEBUG(Physics, "      -- world {:.1f},{:.1f},{:.1f}", sPos[0], sPos[1], sPos[2]);
                _world->GetScene()->DrawCollisionStar(sPos, 0.05, PackedColor(Color(0, 0.5, 0)));
                // calculate nearest point on the plane
                sPos = modelPos - plane.Normal() * under;
                LOG_DEBUG(Physics, "ModelPos+under {:.1f},{:.1f},{:.1f}", sPos[0], sPos[1], sPos[2]);
                obj->PositionModelToWorld(sPos, sPos);
                LOG_DEBUG(Physics, "      -- world {:.1f},{:.1f},{:.1f}", sPos[0], sPos[1], sPos[2]);
                _world->GetScene()->DrawCollisionStar(sPos, 0.035, PackedColor(Color(0, 0.5, 0.5)));
            }
#endif
            if (under <= -0.5f || under > 1.0f)
            {
                continue;
            }
            if (face.InsideFromTop(*shape, plane, modelPos, &y, &dX, &dZ))
            {
#if STARS
                if (CHECK_DIAG(DECollision))
                {
                    Vector3 sPos = modelPos;
                    sPos[1] = y;
                    LOG_DEBUG(Physics, "result     {:.1f},{:.1f},{:.1f}", sPos[0], sPos[1], sPos[2]);
                    obj->PositionModelToWorld(sPos, sPos);
                    LOG_DEBUG(Physics, "  -- world {:.1f},{:.1f},{:.1f}", sPos[0], sPos[1], sPos[2]);
                    _world->GetScene()->DrawCollisionStar(sPos, 0.025, PackedColor(Color(0.5, 0.5, 0)));
                }
#endif
                if (maxY < y)
                {
                    maxY = y, maxDX = dX, maxDZ = dZ;
                    maxTexture = face.GetTexture();
                }
            }
        }
        if (maxY >= -1e3)
        {
            if (dX || dZ)
            {
                Vector3 normal(-maxDX, 1, -maxDZ);
                obj->DirectionModelToWorld(normal, normal);
                if (fabs(normal.Y()) > 1e-2)
                {
                    maxDX = -normal.X() / normal.Y();
                    maxDZ = -normal.Z() / normal.Y();
                }
                else
                {
                    maxDX = 0;
                    maxDZ = 0;
                }

                if (dX)
                {
                    *dX = maxDX;
                }
                if (dZ)
                {
                    *dZ = maxDZ;
                }
            }
            if (texture)
            {
                *texture = maxTexture;
            }
            return maxY - modelPos.Y();
        }
    }
    else
    {
        float minUnder = 1e10;
        float maxDX = 0, maxDZ = 0;
        Texture* maxTexture = nullptr;
        int i = 0;
        shape->InitPlanes();
        for (Offset f = shape->BeginFaces(), e = shape->EndFaces(); f < e; shape->NextFace(f), i++)
        {
            const Poly& face = shape->Face(f);
            const Plane& plane = shape->GetPlane(i);
            float y, dX, dZ;
            if (face.InsideFromTop(*shape, plane, modelPos, &y, &dX, &dZ))
            {
                Vector3 wPos = obj->PositionModelToWorld(modelPos);
                float y = SurfaceY(wPos[0], wPos[2], &dX, &dZ);
                float under = y - wPos.Y();
#if STARS
                if (CHECK_DIAG(DECollision))
                {
                    Vector3 spos = wPos;
                    spos[1] = y;
                    _world->GetScene()->DrawCollisionStar(spos, 0.025, PackedColor(Color(0.5, 0.5, 0)));
                }
#endif
                // Log("under %f",under);
                if (under < -1.0f)
                {
                    continue; // avoid checking landscape right above roadway
                }
                // the face is not sure to be a triangle
                if (minUnder > under)
                {
                    minUnder = under, maxDX = dX, maxDZ = dZ;
                    maxTexture = face.GetTexture();
                }
            }
        }
        if (minUnder < 1e3)
        {
            if (dX)
            {
                *dX = maxDX;
            }
            if (dZ)
            {
                *dZ = maxDZ;
            }
            if (texture)
            {
                *texture = maxTexture;
            }
            return minUnder;
        }
    }
    // otherwise return no collision
    return -10;
}

void Landscape::GroundCollision(GroundCollisionBuffer& retVal, Object* with, const Frame& withPos, float above,
                                float bumpy, bool enableLandcontact, bool soldier) const
{
    if (EarthStreaming::Enabled())
    {
        // One immutable resident patch for all contact vertices. Legacy map
        // roads, terrain holes and water are not part of the Earth near mesh.
        const auto ground = EarthStreaming::Locations().Ground();
        // On the moon (moon frame) the ground is its sphere, from QueryGround (EarthStreamingMode.hpp).
        const bool moon = EarthStreaming::OnMoon;
        if ((!ground && !moon) || !with || !with->GetShape()) return;
        int level = with->GetShape()->FindLandContactLevel();
        if (level < 0 || (!soldier && (!enableLandcontact || withPos.DirectionUp().Y() < 0.7f)))
            level = with->GetShape()->FindGeometryLevel();
        if (level < 0) return;
        Shape* shape = with->GetShape()->LevelOpaque(level);
        if (!shape) return;
        with->Animate(level);
        for (int j = 0; j < shape->NPos(); ++j)
        {
            const Point3 pos(VFastTransform, withPos.Transform(), shape->Pos(j));
            const auto sample = moon ? EarthStreaming::QueryGround(pos.X(), pos.Z()) : ground->Sample(pos.X(), pos.Z());
            if (!sample || sample->Penetration(pos.Y(), above) <= 0) continue;
            UndergroundInfo& info = retVal.Append();
            info.texture = nullptr;
            info.obj = nullptr;
            info.under = sample->Penetration(pos.Y(), above);
            info.underFlat = info.under;
            info.pos = pos;
            info.dX = sample->dX;
            info.dZ = sample->dZ;
            info.vertex = j;
            info.level = level;
            info.type = GroundSolid;
        }
        with->Deanimate(level);
        return;
    }
    Vector3Val wPos = withPos.Position();

    // for normal orientation use LandContact LOD level
    int level = with->GetShape()->FindLandContactLevel();
    if (!soldier)
    {
        // soldier uses always landcontact
        if (!enableLandcontact || level < 0)
        {
            level = with->GetShape()->FindGeometryLevel();
        }
        else
        {
            float dx, dz;
            float posY = SurfaceY(wPos.X(), wPos.Z(), &dx, &dz);
            (void)posY;

            Vector3 normal(-dx, 1, -dz);
            if (posY < GetSeaLevel())
            {
                normal = VUp;
            }

            float surfaceAngle = normal.CosAngle(withPos.DirectionUp());
            if (surfaceAngle < 0.86)
            {
                level = with->GetShape()->FindGeometryLevel();
            }
        }
    }
    if (level < 0)
    {
        return;
    }
    Shape* withShape = with->GetShape()->LevelOpaque(level);
    if (!withShape)
    {
        Fail("!withShape");
        return;
    }

    int xMin, xMax, zMin, zMax;
    float wRad = with->GetRadius();
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, wPos, wPos, wRad);
    int x, z;
    with->Animate(level);
    Matrix4Val withTrans = withPos.Transform();
    // Sinkhole W1 (Malprave terrainHole1: no terrain (or sea) contact where a building has cut the ground away;
    // its roadway, checked below, is the ground there
    TerrainHoleArea holes[32]; // terrainHole3: up to 32 hole areas near the object (was 8)
    int nHoles = GatherTerrainHoles(wPos, wRad, holes, 32);
    for (int j = 0; j < withShape->NPos(); j++)
    {
        Point3 pos(VFastTransform, withTrans, withShape->Pos(j));
        // terrainHole3: inside a hole the hole's floor (its lowest roadway point, flat) stands in for the ground, so
        // nothing falls through a gap; the roadway entries below (floor, stairs) win wherever they are higher
        const int hole = nHoles > 0 ? TerrainHoleIndex(holes, nHoles, pos[0], pos[2], pos[1]) : -1;
        float dX, dZ;

        Texture* texture = nullptr;
        float surfaceY;
        float bump = 0;
        if (hole >= 0)
        {
            surfaceY = holes[hole].floorY;
            dX = dZ = 0;
        }
        else if (bumpy > 0)
        {
            surfaceY = BumpySurfaceY(pos[0], pos[2], dX, dZ, texture, bumpy, bump);
        }
        else
        {
            surfaceY = SurfaceY(pos[0], pos[2], &dX, &dZ, &texture);
        }
        // Generated road ways (.ways sidecar): wheel/track contacts use GroundCollision, not
        // RoadSurfaceY. Replace the terrain contact by the way surface AND its donor's roadway
        // texture, or the vehicle keeps the grass roughness, dust and sound. No-op without ways.
        if (hole < 0 && GRoadNet && GRoadNet->HasWays())
        {
            Texture* wayTexture = nullptr;
            if (GRoadNet->WaySurface(pos[0], pos[2], 0.f, &wayTexture))
            {
                surfaceY = SurfaceY(pos[0], pos[2], &dX, &dZ, &texture) + RoadWaySurfaceOffset;
                texture = wayTexture;
                bump = 0.f; // no grassy height noise on a paved road
            }
        }
        float underLevel = surfaceY + above - pos[1];
        // WRL-003 / WRL-006b — the local water surface is the containing BODY's mean level when
        // the point lies inside a registered lake or river, and the global sea otherwise. This is
        // the one place a hull point learns its immersion, so an elevated lake supports a boat
        // through exactly the force/torque model the sea does, with the body's own wave scale
        // (a lake has ripples, not swell) and its own `underFlat` datum -- never the sea's.
        // With no bodies registered (every stock world) this is a single empty-vector check.
        // WASSER-ZONEN (MrDudeX, 2026-12-02): a point inside a sealed dry zone (a dock below the
        // waterline) has the zone's water level instead -- LocalWaterAt asks with the point's
        // height, so a hull under the zone's box is still in the sea. Without a zone at the point
        // it returns exactly the body's level and wave scale, else the sea's (the old lookup).
        // (The body carries no tide: its level already is the mean surface.)
        const LocalWater localWater = LocalWaterAt(pos[0], pos[1], pos[2], _seaLevelWave);
        const float localSeaLevel = localWater.level;
        const float localWaveScale = localWater.waveScale;
        // Sinkhole W1 (Malprave terrainHole3b): down in a terrain hole there is no sea contact either -- the floor
        // is the hole's, not the terrain's, and a cellar below sea level is not flooded. (Flooded caves come with W4:
        // a water body registered over a hole is the place to revisit this.)
        if (hole < 0 && surfaceY < localSeaLevel)
        {
            // simulate water "bump" waves
            float bumpySea = localSeaLevel;
            if (bumpy)
            {
                float bumpX = pos[0] * 0.3;
                float bumpZ = pos[2] * 0.3;
                int iBumpX = toIntFloor(bumpX);
                int iBumpZ = toIntFloor(bumpZ);
                float bump00 = _randGen.RandomValue(_randGen.GetSeed(iBumpX, iBumpZ));
                float bump01 = _randGen.RandomValue(_randGen.GetSeed(iBumpX + 1, iBumpZ));
                float bump10 = _randGen.RandomValue(_randGen.GetSeed(iBumpX, iBumpZ + 1));
                float bump11 = _randGen.RandomValue(_randGen.GetSeed(iBumpX + 1, iBumpZ + 1));

                bumpX -= iBumpX; // relative in-bump coordinates
                bumpZ -= iBumpZ;
                // bilinear interpolation of bumpY
                float bump0 = bump00 + (bump01 - bump00) * bumpX;
                float bump1 = bump10 + (bump11 - bump10) * bumpX;
                float bump = bump0 + (bump1 - bump0) * bumpZ; // result in range 0 .. 1
                bumpySea -= bump * 0.5;
            }

            // WAVE BUOYANCY. The flat `_seaLevelWave` above is why a boat rode the sea like a
            // road: this is the ONE place a floating body learns how deep each of its hull
            // points is, and it asked a horizontal plane. Everything downstream was already
            // right -- the callers turn `under` into a per-point up-force and a torque about
            // the centre of mass (Ship.cpp, Car/Tank/Airplane/Helicopter/Parachute), so heave,
            // pitch and roll all fall out of feeding this the real surface. There is no
            // kinematic override to write and nothing to hand-tune.
            //
            // QueryWaterSurface is the CPU predictor the infantry buoyancy already uses: a
            // six-component Gerstner sum scaled by the live water look, deterministic, no GPU
            // texture, so the server and every client agree. It matches the drawn sea in scale,
            // period and roughness -- not crest for crest.
            //
            // Cost is contained: this branch runs only for points that are ALREADY over water
            // (`surfaceY < _seaLevelWave`), so a land vehicle never pays for it.
            //
            // WGR_WAVE_BUOYANCY=0 restores the flat plane, for A/B and as the escape hatch if
            // a vehicle turns out to have been tuned around a dead-flat sea.
            static const bool waveBuoyancy = []
            {
                const char* v = std::getenv("WGR_WAVE_BUOYANCY");
                return !(v && v[0] == '0');
            }();
            if (waveBuoyancy)
            {
                bumpySea =
                    QueryWaterSurfaceScaled(pos[0], pos[2], Glob.time.toFloat(), localSeaLevel, localWaveScale).height;
            }

            // water on level bumpySea
            float underWater = above + bumpySea - pos[1];
            const float underFlat = above + localSeaLevel - pos[1];
            if (!ShouldReportWaterContact(underWater, underFlat))
            {
                continue; // above water, must be above ground
            }
            UndergroundInfo& info = retVal.Append();
            info.texture = texture;
            info.obj = nullptr;
            info.under = underWater;
            // The same depth with the wave taken out; see UndergroundInfo::underFlat for why the
            // two have to be told apart now that `bumpySea` follows a real surface.
            info.underFlat = underFlat;
            info.pos = pos;
            info.pos[1] = bumpySea; // applied directly on surface
            info.dX = 0;
            info.dZ = 0;
            info.vertex = j;
            info.level = level;
            info.type = GroundWater;
        }

        // Now we know we are in contact with the ground. Take bump into account.
        underLevel += bump;
        if (underLevel <= 0)
        {
            continue;
        }
        UndergroundInfo& info = retVal.Append();
        info.texture = texture;
        info.obj = nullptr;
        info.under = underLevel;
        info.underFlat = info.under;
        info.pos = pos;
        info.dX = dX;
        info.dZ = dZ;
        info.vertex = j;
        info.level = level;
        info.type = GroundSolid;
    }
    int nLands = retVal.Size();
    // one roadway object: its contact with each of our points
    auto touchRoadway = [&](Object* obj)
    {
        LODShape* objShape = obj->GetShape();
        if (!objShape)
        {
            return;
        }
        int roadwayLevel = objShape->FindRoadwayLevel();
        if (obj == with || obj->ScriptHidden()) // (hideObject: nothing to stand on)
        {
            return;
        }

        float oRad = obj->GetRadius();
        if (obj->Position().Distance2Inline(wPos) > Square(oRad + wRad))
        {
            return;
        }

        obj->Animate(roadwayLevel);
        objShape->RoadwayLevel()->RecalculateNormalsAsNeeded();

        Matrix4Val fromWithToObj = obj->GetInvTransform() * withTrans;

        for (int j = 0; j < withShape->NPos(); j++)
        {
            Vector3Val wPos = withShape->Pos(j);
            // check against topplane equation
            // if( wTopPlane.Distance(wPos)<0 ) continue; // no colision is possible
            Point3 pos(VFastTransform, fromWithToObj, wPos - Vector3(0, above, 0));
            float dX, dZ; // plane differential in obj model space
            Texture* texture = nullptr;
            float underLevel = UnderRoadSurface(obj, pos, bumpy, &dX, &dZ, &texture);
            if (underLevel <= -1.5f)
            {
                continue;
            }
            if (!soldier && underLevel < -0.15)
            {
                continue;
            }
            UndergroundInfo info;
            info.texture = texture;
            info.obj = obj;
            info.under = underLevel;
            info.underFlat = info.under;
            info.pos = obj->PositionModelToWorld(pos);
            info.dX = dX;
            info.dZ = dZ;

            info.vertex = j;
            info.level = level;
            info.type = GroundSolid;
            // prefer road to deal with landscape bumps
            float preferRoad = bumpy * 0.5;
            bool noAdd = false;
            for (int p = 0; p < nLands; p++)
            {
                UndergroundInfo& pInfo = retVal[p];
                if (pInfo.vertex != j)
                {
                    continue;
                }
                // A vessel's deck (the roadway of something that moves: a boat) is dry: its hull keeps the
                // sea off it. A wave crest standing higher than the deck at this point read as deeper
                // "ground" and threw the deck's contact away, and the man on it dropped half a metre
                // through it (2026-10-19, Tidewater's boat in a swell).
                if (pInfo.type == GroundWater && !obj->Static())
                {
                    retVal.Delete(p);
                    nLands--;
                    break;
                }
                // prefer road: delete land info already present if road is higher
                if (pInfo.under <= underLevel + preferRoad)
                {
                    retVal.Delete(p);
                    nLands--;
                }
                else
                {
                    noAdd = true;
                }
                break;
            }
            for (int p = nLands; p < retVal.Size(); p++)
            {
                UndergroundInfo& pInfo = retVal[p];
                if (pInfo.vertex != j)
                {
                    continue;
                }
                if (pInfo.under <= underLevel)
                {
                    retVal.Delete(p);
                }
                else
                {
                    noAdd = true;
                }
                break;
            }
            if (!noAdd)
            {
                retVal.Add(info);
            }
        }
        obj->Deanimate(roadwayLevel);
    };
    for (z = zMin; z <= zMax; z++)
    {
        for (x = xMin; x <= xMax; x++)
        {
            // Point3 pos(xC,0,zC);
            const ObjectList& list = _objects(x, z);
            const ObjectListFull* fullList = list.GetList();
            if (!fullList)
            {
                continue;
            }
            int n = fullList->GetRoadwayObjectCount();
            for (int i = 0; i < n; i++)
            {
                touchRoadway(fullList->GetRoadwayObject(i));
            }
        }
    }
    // (OP) and the long ones, wherever they stand (Landscape::AddWideRoadway): a man on the New Jersey's foredeck
    // fell through her
    for (int i = 0; i < _wideRoadways.Size(); i++)
    {
        if (Object* longOne = _wideRoadways[i].GetLink())
            touchRoadway(longOne); // (again if the cells above held it: the highest contact wins either way)
    }
    with->Deanimate(level);

#if STARS
    if (CHECK_DIAG(DECollision))
    {
        int i = 0;
        for (; i < nLands; i++)
        {
            UndergroundInfo& info = retVal[i];
            _world->GetScene()->DrawCollisionStar(info.pos, 0.05, PackedColor(Color(1, 1, 0)));
        }
        for (; i < retVal.Size(); i++)
        {
            UndergroundInfo& info = retVal[i];
            _world->GetScene()->DrawCollisionStar(info.pos, 0.05, PackedColor(Color(1, 0, 0)));
        }
    }
#endif
}

void Landscape::GroundCollisionPlane(GroundCollisionBuffer& retVal, Object* with, const Frame& withPos, float above,
                                     float bumpy, bool enableLandcontact)
{
    if (EarthStreaming::Enabled())
    {
        GroundCollision(retVal, with, withPos, above, 0, enableLandcontact);
        return;
    }
    // for normal orientation use LandContact LOD level
    int level = with->GetShape()->FindLandContactLevel();
    if (level < 0 || withPos.DirectionUp().Y() < 0.7 || !enableLandcontact)
    {
        level = with->GetShape()->FindGeometryLevel();
    }
    if (level < 0)
    {
        return;
    }
    Shape* withShape = with->GetShape()->LevelOpaque(level);
    PoseidonAssert(withShape);

    with->Animate(level);

    float dX, dZ;
    Texture* texture = nullptr;
    Vector3 comDown = with->GetCenterOfMass();
    comDown[1] = withShape->Min().Y() + above;
    Vector3 pos = withPos.Transform().FastTransform(comDown);
    pos[1] += 0.5; // max. 0.5 m above lowest object point
    Object* obj = nullptr;
    float surfaceY = RoadSurfaceY(pos, &dX, &dZ, &texture, &obj);
    Vector3 normal(-dX, 1, -dZ);
    Vector3 point(pos.X(), surfaceY + above, pos.Z());
    normal.Normalize();
#if _ENABLE_CHEATS
    if (CHECK_DIAG(DECollision))
    {
        GScene->DrawCollisionStar(pos, 0.06, PackedColor(Color(1, 0, 0)));
        GScene->DrawCollisionStar(point, 0.1, PackedColor(Color(1, 0.5, 0)));
    }
#endif

    Plane plane(normal, point);

    // TW-WATER W6f: the water a hull point is in, found as GroundCollision finds it -- the
    // containing water body's level or the sea, and the CPU wave predictor on it. This plane path
    // compared every point with the flat sea level, and it is the path every tank takes whenever
    // it is not the one the player is in (prec >= SimulateVisibleNear, Tank.cpp) and cars at a
    // distance: the BMP in .tw/shots-rough-* heaved the same 0.54 m -- the tide wave alone -- in a
    // calm sea and a rough one, with no WGR_AMPHIB_WAVE value making any difference, while the
    // drawn sea washed over its deck.
    static const bool waveBuoyancy = []
    {
        const char* v = std::getenv("WGR_WAVE_BUOYANCY");
        return !(v && v[0] == '0');
    }();

    Matrix4Val withTrans = withPos.Transform();
    for (int j = 0; j < withShape->NPos(); j++)
    {
        Vector3 jpos = withTrans * withShape->Pos(j);
        float localSeaLevel = _seaLevelWave;
        float localWaveScale = 1.0f;
        if (const WaterBody* body = GetWaterBodies().Find(jpos[0], jpos[2]))
        {
            localSeaLevel = body->SurfaceLevelAt(jpos[0], jpos[2]);
            localWaveScale = body->waveScale;
        }
        const float waterY = waveBuoyancy ? QueryWaterSurfaceScaled(jpos[0], jpos[2], Glob.time.toFloat(), localSeaLevel,
                                                                    localWaveScale)
                                                .height
                                          : localSeaLevel;
        const float underWater = waterY - jpos.Y();
        const float underFlat = localSeaLevel - jpos.Y();
        if (ShouldReportWaterContact(underWater, underFlat))
        {
            UndergroundInfo& info = retVal.Append();
            info.texture = texture;
            info.obj = nullptr;
            info.under = underWater;
            info.underFlat = underFlat;
            info.pos = jpos;
            info.pos[1] = waterY;
            info.dX = 0;
            info.dZ = 0;
            info.vertex = j;
            info.level = level;
            info.type = GroundWater;
        }

        float underLevel = -plane.Distance(jpos);

        underLevel += CalculateBump(jpos.X(), jpos.Z(), texture, bumpy);
        if (underLevel <= 0)
        {
            continue;
        }
        UndergroundInfo& info = retVal.Append();
        info.texture = texture;
        info.obj = obj;
        info.under = underLevel;
        info.underFlat = info.under;
        info.pos = jpos;
        info.dX = dX;
        info.dZ = dZ;
        info.vertex = j;
        info.level = level;
        info.type = GroundSolid;
    }
    with->Deanimate(level);
}

namespace Poseidon
{
bool TidewaterWaterBurst(float x, float y, float z)
{
    static const bool keepLegacy = []
    {
        const char* v = std::getenv("WGR_TW_LEGACY_WATER_FX");
        return v != nullptr && v[0] == '1';
    }();
    static const int envBackend = []
    {
        const char* v = std::getenv("WGR_WATER_BACKEND");
        return (v != nullptr && (v[0] == '0' || v[0] == '1') && v[1] == '\0') ? v[0] - '0' : -1;
    }();
    if (keepLegacy || !GLandscape)
        return false;
    const int backend = envBackend >= 0 ? envBackend : (GEngine != nullptr ? GEngine->GetWaterSettings().waterBackend : 0);
    if (backend != 1)
        return false;
    const float sea = GLandscape->GetSeaLevel();
    return sea - GLandscape->SurfaceY(x, z) > 0.5f && y < sea + 1.5f;
}

namespace
{
float Rand01() { return GRandGen.RandomValue(); }

// One billboard particle of the 1.85 particle system (the SQF `drop`): gravity, air drag
// (rubbing), a size and colour curve over its life.
// `hang`: neutrally buoyant (dust that stops where the air braked it) instead of falling.
void DropBurstParticle(LODShapeWithShadow* shape, float life, Vector3Par at, Vector3Par vel, float weight,
                       float rubbing, std::initializer_list<float> sizes, std::initializer_list<Color> colors,
                       bool hang = false)
{
    AutoArray<float> size;
    for (float s : sizes)
        size.Add(s);
    AutoArray<Color> color;
    for (const Color& c : colors)
        color.Add(c);
    AutoArray<float> phase;
    phase.Add(0.0f);
    GLOB_WORLD->AddCloudlet(new CParticle(shape, "", PT_Billboard, 1000.0f, life, at, vel, Rand01() * 2.0f - 1.0f,
                                          weight, hang ? weight / 1.275f : 0.0f, rubbing, size, color, phase, 1000.0f,
                                          0.0f, "", ""));
}
} // namespace

// BOOM-001: what a charge going off at the ground throws up (reference: photos of HE and
// dirt bursts). The volumetric thrown earth (fire solver, FireKindDirt): a brown crown of
// jets that falls back and a dust skirt that hangs; the 2001 game's 3D clods, thrown on
// realistic arcs; a spray of soil chunks; and, for a high-explosive charge, hot fragments.
// `ground` is the ground under the burst, `height` how far above it the charge went off.
// Runs on every client (ExplosionDammageEffects).
void GroundBurstEffects(Vector3Par ground, float height, const AmmoType& type)
{
    const float s = BlastScale(std::max(type.indirectHit, 1.0f)); // shell = 1, hand grenade ~0.2
    const float coupling = std::clamp(1.0f - height / (2.5f * std::max(s, 0.4f)), 0.0f, 1.0f);
    if (coupling <= 0.0f)
        return;
    const float k = std::sqrt(coupling);
    // the earth's colour: loam, linear albedo; the solver's density scale in w
    // (owner, 2026-10-18: no sprite smoke -- the volumetric one, and much more of it)
    // SMOKE-LESS: thinner by the blast-smoke share, and it hangs for less long
    const float less = BlastSmokeAmount();
    // (the cloud stood near black against a sunlit scene: dry earth and dust, not wet loam, below a share of 1)
    // (r32, WGR_FIRE=0 against it: the hand grenade's black cloud IS this thrown earth -- loam at an
    // albedo of 0.14 under its own shadow. Dry dust in sunlight, as in the references, is 0.4-0.5.)
    const bool dry = less < 0.99f;
    const float soil[4] = {dry ? 0.44f : 0.085f, dry ? 0.38f : 0.060f, dry ? 0.30f : 0.040f,
                           1.6f * less * (dry ? 0.6f : 1.0f)};
    if (FireVolumesEnabled())
        SpawnFireVolume(ground, (0.5f + 2.7f * s) * k, 1.0f, (1.0f + 2.5f * s) * (0.5f + 0.5f * less), FireKindDirt,
                        soil); // shell: 3.2 m, 3.5 s at a share of 1

    const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
    if (!camera || camera->Position().Distance2(ground) > Square(700.0f))
        return;
    // every lump below is an entity: the full spray close by, a quarter of it far off where
    // the lumps are a few pixels each (owner: "make sure the PC does not lag")
    const float detail = std::clamp(1.0f - camera->Position().Distance(ground) / 600.0f, 0.25f, 1.0f);
    // 3D clods (the game's own thrown-earth models), on ballistic arcs out of the crater
    const int clods = std::clamp(int((10 + 100 * s) * k * detail), 3, 140); // shell 110, grenade ~30
    for (int i = 0; i < clods; ++i)
    {
        const float a = Rand01() * 2.0f * H_PI;
        const float elevation = (50.0f + 38.0f * Rand01()) * (H_PI / 180.0f);
        const float speed = (12.0f + 18.0f * Rand01()) * std::sqrt(s) * k;
        const Vector3 vel(std::cos(a) * std::cos(elevation) * speed, std::sin(elevation) * speed,
                          std::sin(a) * std::cos(elevation) * speed);
        Matrix4 at(MIdentity);
        at.SetOrientation(Matrix3(MRotationX, Rand01() * 2.0f * H_PI) * Matrix3(MRotationY, Rand01() * 2.0f * H_PI));
        at.SetPosition(ground + Vector3(std::cos(a) * 0.4f * s, 0.2f, std::sin(a) * 0.4f * s));
        CreateThingEffect(TEGround, at, vel);
    }
    static LODShapeWithShadow* puff = Shapes.New(GetShapeName("cl_basic"), false, false);
    if (!puff)
        return;
    // debris: lumps of soil and stone, dark, heavy, fast out of the crater in the crown's jets,
    // falling back (small and opaque: specks of solid matter, not smoke)
    const int chunks = std::clamp(int((40 + 420 * s) * k * detail), 10, 600); // shell 460, grenade ~120
    const float jetPhase = Rand01() * 6.2831853f;
    for (int i = 0; i < chunks; ++i)
    {
        float a = Rand01() * 2.0f * H_PI;
        // bunch them into the crown's jets
        a += 0.35f * std::sin(a * 3.5f + jetPhase);
        const float elevation = (55.0f + 33.0f * Rand01()) * (H_PI / 180.0f);
        const float speed = (16.0f + 34.0f * Rand01() * Rand01()) * std::sqrt(s) * k;
        const Vector3 vel(std::cos(a) * std::cos(elevation) * speed, std::sin(elevation) * speed,
                          std::sin(a) * std::cos(elevation) * speed);
        const float tone = 0.6f + 0.6f * Rand01();
        const Color c(0.11f * tone, 0.08f * tone, 0.055f * tone, 1.0f);
        // lumps of every size: mostly fist-sized, some a spade's worth (visible at 50 m)
        const float size = (0.12f + 0.45f * Rand01() * Rand01()) * std::sqrt(s);
        DropBurstParticle(puff, 2.5f + 2.0f * Rand01(), ground + Vector3(0, 0.3f, 0), vel, 3.0f, 0.002f,
                          {size, size, size}, {c, c, c, Color(c.R(), c.G(), c.B(), 0.0f)});
    }
    // hot fragments: high explosive only (a big indirect-hit range), bright, fast, short-lived.
    // SPARK-STREAK (2026-11-21): with the debris renderer on, its streaks are the blast's sparks
    // (ExplosionDammageEffects); these 0.14 m sprites read as coarse blobs beside them. Streaks are
    // MrDudeX's spark look (WGR_SPARK_VIS / WGR_DUDEX_VFX, debris/mod.rs spark_vis): off, the sprites stay.
    static const bool sparkStreaks = []
    {
        const char* v = std::getenv("WGR_SPARK_VIS");
        if (!v || !*v) v = std::getenv("WGR_DUDEX_VFX");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    if (type.indirectHitRange >= 2.0f && !(sparkStreaks && ImpactDebris::Enabled()))
    {
        const int sparks = std::clamp(int((20 + 25 * s) * k), 8, 70);
        for (int i = 0; i < sparks; ++i)
        {
            const float a = Rand01() * 2.0f * H_PI;
            const float elevation = (8.0f + 70.0f * Rand01()) * (H_PI / 180.0f);
            const float speed = (35.0f + 45.0f * Rand01()) * k;
            const Vector3 vel(std::cos(a) * std::cos(elevation) * speed, std::sin(elevation) * speed,
                              std::sin(a) * std::cos(elevation) * speed);
            DropBurstParticle(puff, 0.25f + 0.5f * Rand01(), ground + Vector3(0, 0.5f, 0), vel, 0.05f, 0.0005f,
                              {0.14f, 0.11f, 0.06f},
                              {Color(1.0f, 0.92f, 0.65f, 1.0f), Color(1.0f, 0.62f, 0.22f, 0.9f),
                               Color(0.8f, 0.3f, 0.08f, 0.0f)});
        }
    }
}
} // namespace Poseidon

void Landscape::ExplosionDammageEffects(EntityAI* owner, Shot* shot, Object* directHit, Vector3Par pos, Vector3Par dir,
                                        const AmmoType* type, bool enemyDammage)
{
    if (!type)
    {
        return;
    }

    // BOOM-002: a rocket or shell that hits a building punches a hole in the wall (every
    // client runs this, and the hole's shape comes from the impact position).
    if (directHit && type->explosive && type->indirectHit >= 40.0f)
    {
        static const bool breachTrace = [] { const char* v = std::getenv("POSEIDON_BREACH_TRACE"); return v && v[0] == '1'; }();
        if (breachTrace)
            LOG_INFO(World, "Breach call trace: pos [{:.2f},{:.2f},{:.2f}] shot {} at [{:.2f},{:.2f},{:.2f}] speed [{:.1f},{:.1f},{:.1f}] dir [{:.2f},{:.2f},{:.2f}]",
                     pos.X(), pos.Y(), pos.Z(), shot ? "yes" : "no", shot ? shot->Position().X() : 0.0f,
                     shot ? shot->Position().Y() : 0.0f, shot ? shot->Position().Z() : 0.0f,
                     shot ? shot->Speed().X() : 0.0f, shot ? shot->Speed().Y() : 0.0f, shot ? shot->Speed().Z() : 0.0f,
                     dir.X(), dir.Y(), dir.Z());
        bool refused = false;
        BuildingBreach::Breach(directHit, pos, dir, type->indirectHit, type->indirectHitRange, 0.0f, &refused);
        // BREAK-MAT-1: a wall whose material does not open (steel, armour, sandbags, earth) still shows the blast:
        // a scorch mark, sparks, dust
        if (refused && directHit->Static())
            BuildingBreach::BlastImpact(directHit, pos, dir, type->indirectHit, type->indirectHitRange, nullptr);
    }
    // IMPACT-001: a grenade or a 20-40 mm HE round too small to breach still spalls the wall it hits
    else if (directHit && type->explosive && type->indirectHit > 0.0f && directHit->Static())
    {
        BuildingBreach::BlastImpact(directHit, pos, dir, type->indirectHit, type->indirectHitRange, nullptr);
    }

    // BLAST-SPARKS (MrDudeX, 2026-11-16: "es kommen keine Funken bei einem LAW-Einschlag in Gebaeude oder
    // Objekte. Auch Handgranaten erzeugen keine Funken"): every explosion throws a rain of hot fragments,
    // as the references do -- on the ground, on a wall, on the pillar. The ground burst's own sparks
    // were 0.14 m sprites for half a second and only for a large range; these are the debris
    // renderer's streaks, half of them out along the surface, the rest back up the line of flight.
    if (type->explosive && type->indirectHit > 0.0f && ImpactDebris::Enabled())
    {
        const float strength = std::clamp(std::cbrt(type->indirectHit / 20.0f), 0.8f, 3.0f);
        float distance = 50.0f;
        if (GScene && GScene->GetCamera()) distance = GScene->GetCamera()->Position().Distance(pos);
        const float detail = ImpactDebris::DistanceDetail(distance);
        if (detail > 0.0f)
        {
            ImpactDebris::Burst b;
            b.pos = pos;
            Vector3 back = -dir;
            if (!directHit || back.SquareSize() < 1e-4f) back = Vector3(0, 1, 0);
            back.Normalize();
            b.normal = (back + Vector3(0, 0.6f, 0)).Normalized();
            b.dir = dir;
            // (r36: at 30-50 m/s a hand grenade's sparks had left the picture 0.2 s on)
            // (owner, 2026-11-16: a hand grenade still shows few sparks -- its own dust swallows them:
            // a small charge throws more of them, and fast enough to leave its cloud)
            // (2026-11-20: part of MrDudeX's spark look, off until the owner accepts it --
            // WGR_SPARK_VIS=1 or WGR_DUDEX_VFX=1, as in the renderer's debris/mod.rs spark_vis)
            static const bool sparkVis = []
            {
                const char* v = std::getenv("WGR_SPARK_VIS");
                if (!v || !*v) v = std::getenv("WGR_DUDEX_VFX");
                return v && *v && std::strcmp(v, "0") != 0;
            }();
            // SPARK-P1 (MrDudeX 2026-11-23, VFX audit: a LAW throws ~450, the audit says 300-600) is part
            // of the same look: with it on, (150 + 130 s)(1 + 0.5 small); off, the 70 + 90 s of before
            const float small = sparkVis ? 1.0f - std::clamp((strength - 1.0f) / 0.6f, 0.0f, 1.0f) : 0.0f;
            b.pieces = sparkVis ? (150.0f + 130.0f * strength) * (1.0f + 0.5f * small) * detail
                                : (70.0f + 90.0f * strength) * detail;
            b.speed = 8.0f + 6.0f * strength + 5.0f * small;
            b.spread = 1.0f;
            b.color[0] = 1.0f; b.color[1] = 0.62f; b.color[2] = 0.25f;
            b.maxPiece = 0.012f;
            b.elongation = 4.0f;
            b.flatness = 1.0f;
            b.sparks = 1.0f;
            b.restitution = 0.45f;
            b.jitter = 0.05f;
            b.lifeScale = 1.6f;
            b.dust = 0.0f;
            b.detail = detail;
            ImpactDebris::Report(b);
        }
    }

    // FRACTURE-002: and an explosion at or beside a breakable pillar throws its blocks out
    if (type->explosive && type->indirectHit > 0.0f && BreakablePillar::Any()) BreakablePillar::Blast(pos, type->indirectHit, type->indirectHitRange, directHit);

    // BLAST-AIR: the blast wave pushes the air, and with it every other fire's flames and smoke
    // (every client runs this, so every client's smoke moves alike).
    if (type->explosive && type->indirectHit > 0 && type->indirectHitRange > 0)
    {
        GAirflow.AddBlast(pos, type->indirectHit, type->indirectHitRange);
    }

    // RFG-158: native Enfusion window panes inside the blast break (every client runs this).
    if (type->explosive && type->indirectHit > 0 && type->indirectHitRange > 0 && _enfusionGlass.Count() > 0)
    {
        static const float blastScale = []
        {
            const char* env = std::getenv("POSEIDON_ENFUSION_GLASS_BLAST");
            const float v = env ? static_cast<float>(std::atof(env)) : 1.5f;
            return v > 0.0f ? v : 1.5f;
        }();
        BreakNativeGlassInRadius(pos, std::min(type->indirectHitRange * blastScale, 30.0f), type);
    }

    // WGR_WINDOW_GLASS: and the OFP buildings' panes, out to twice the lethal range -- glass goes
    // well beyond the blast that hurts people (every client runs this).
    if (type->explosive && type->indirectHit > 0 && type->indirectHitRange > 0 && WindowGlass::Enabled())
    {
        WindowGlass::BreakInRadius(pos, std::min(type->indirectHitRange * 2.0f, 25.0f), type);
    }

    // TW-WATER W8a: an explosion on open water tells the water renderers so, with the ammo's blast
    // (indirectHit, indirectHitRange) for the Tidewater plume. Submitted here rather than where the
    // round meets the sea because every client runs this (the shooter's machine, and the others
    // through the replicated explosion effects), and shells, rockets, missiles and bombs all end
    // here. Lanes as the Hydro bridge's explosion event (Current OP's ring is unchanged); the mass
    // lane carries indirectHit and the depth lane indirectHitRange (neither is read by Current OP).
    if (type->explosive && !directHit)
    {
        const float sea = GetSeaLevel();
        const float depth = sea - SurfaceY(pos.X(), pos.Z());
        if (depth > 0.5f && pos.Y() < sea + std::max(1.5f, type->indirectHitRange * 0.5f))
        {
            HydroWaterInteractionEvent event{};
            event.positionRadius[0] = pos.X();
            event.positionRadius[1] = pos.Z();
            event.positionRadius[2] = 3.5f;
            event.positionRadius[3] = 4.5f;
            event.velocityKind[2] = -25.0f;
            event.velocityKind[3] = HydroWaterInteractionExplosion;
            event.timeLifeFoamMass[1] = 1.8f;
            event.timeLifeFoamMass[2] = 1.0f;
            event.timeLifeFoamMass[3] = std::max(type->indirectHit, 1.0f);
            event.directionDepthFlags[2] = std::max(type->indirectHitRange, 0.1f);
            event.directionDepthFlags[3] = HydroWaterInteractionPendingImpulse;
            SubmitWaterInteraction(event);
        }
    }

    // UNDERWATER: the blast's flash, gas bubble and bubble cloud. Here rather than in the
    // shot so every client sees it (this runs for replicated explosions too).
    if (type->explosive && Underwater::Enabled())
    {
        const float waterY = SwimMeanWaterLevel(pos.X(), pos.Z());
        if (pos.Y() < waterY - 0.3f)
        {
            static std::uint32_t blasts = 0;
            render::BubbleBlast blast;
            blast.centre = {pos.X(), pos.Y(), pos.Z()};
            blast.radius = std::clamp(type->indirectHitRange * 0.25f, 0.4f, 2.5f);
            blast.surfaceY = waterY;
            blast.birthMs = Glob.time.toInt();
            blast.seed = ++blasts * 2654435761u ^ std::uint32_t(blast.birthMs);
            render::RecordBubbleBlast(blast);
        }
    }

    if (GSnow().CoverActive() && type->explosive)
    {
        const float surface = SurfaceY(pos.X(), pos.Z());
        const float radius = std::clamp(type->indirectHitRange, 0.5f, 15.0f);
        if (surface > GetSeaLevel() && std::abs(pos.Y() - surface) < radius)
            GSnow().Stamp(pos.X(), pos.Z(), radius, 1.0f);
    }

    // Grass reactions are visual-only and are deliberately driven from this
    // shared impact path, so local and replicated explosions bend identically.
    // Restrict it to explosive ammo: ordinary bullet strikes should not mash a
    // visible circular patch into the meadow.
    if (type->explosive && GEngine)
    {
        const float radius = std::clamp(2.0f + std::sqrt(std::max(type->hit, 0.0f)) * 0.55f, 2.0f, 14.0f);
        GEngine->AddGrassImpact(pos, radius);
    }

    // Collision paths for distant terrain tiles can bypass ShotShell's explicit
    // sea-intersection branch and arrive here as a normal ground impact. Suppress
    // that legacy presentation too when a non-explosive round is at the waterline.
    // The Water tab switch deliberately controls both paths; Hydro ripples remain
    // renderer-side and are not affected.
    if (!type->explosive && pos.Y() <= GetSeaLevel() + 0.3f && !RifleWaterImpactSprayEnabled())
    {
        return;
    }

    AIUnit* ownerUnit = owner ? owner->CommanderUnit() : nullptr;
    AIGroup* ownerGroup = ownerUnit ? ownerUnit->GetGroup() : nullptr;
    AICenter* ownerCenter = ownerGroup ? ownerGroup->GetCenter() : nullptr;

    // perform hit sound
    float rndFreq = GRandGen.RandomValue() * 0.1 + 0.95;
    const RandomSound* hitSounds = &type->_hitGround;
    if (directHit)
    {
        hitSounds = &type->_hitBuilding;
        // different hit types for different objects
        EntityAI* hitAI = dyn_cast<EntityAI>(directHit);
        if (hitAI)
        {
            const VehicleType* typeAI = hitAI->GetType();
            if (typeAI->IsKindOf(GWorld->Preloaded(VTypeMan)))
            {
                hitSounds = &type->_hitMan;
            }
            else if (typeAI->IsKindOf(GWorld->Preloaded(VTypeAllVehicles)))
            {
                hitSounds = &type->_hitArmor;
            }
        }
    }
    // Arma 3 rounds name more surfaces (A3ShotLayers.hpp): stone and gravel underfoot sound hard,
    // a tree sounds like wood
    if (const RandomSound* a3 = A3HitSoundsFor(*type, directHit, pos))
        hitSounds = a3;
    const SoundPars& pars = hitSounds->SelectSound(GRandGen.RandomValue());
    if (pars.name.GetLength() > 0)
    {
        IWave* sound = GSoundScene->OpenAndPlayOnce(pars.name, pos, VZero, pars.vol, pars.freq * rndFreq);
        if (sound)
        {
            GSoundScene->SimulateSpeedOfSound(sound);
            GSoundScene->AddSound(sound);
        }
        if (A3SoundLog())
            LOG_INFO(Audio, "A3HIT {} {} vol={:.4f}", (const char*)type->GetName(), (const char*)pars.name, pars.vol);
    }

    // small/big explosion
    bool smallExplosion = !type->explosive;
    const float craterTimeCoef = 5;
    if (smallExplosion)
    {
        // crater visible - draw it
        float landAlpha = floatMin(type->hit * (1.0 / 100), 1);
        float scale = landAlpha * 0.2 * (GRandGen.RandomValue() * 0.3 + 0.8);
        float alpha = 10 * landAlpha * (GRandGen.RandomValue() * 0.3 + 0.7);
        saturateMin(alpha, 1);
        saturateMin(scale, 0.05);

        float timeToLive = 60 * scale;
        timeToLive *= craterTimeCoef;
        saturate(timeToLive, 10, 30);

        if (directHit)
        {
#if 1
            LODShapeWithShadow* shape = nullptr;
            // directHit may be a part of a hierarchy
            Vehicle* vehicleHit = dyn_cast<Vehicle>(directHit);
            Matrix4Val toModel = directHit->WorldInvTransform();
            Vector3 rPos = toModel.FastTransform(pos);
            Vector3 rDir = dir;
            Crater* crater = nullptr;
            if (vehicleHit)
            {
                CraterOnVehicle* cov = new CraterOnVehicle(shape, VehicleTypes.New("crateronvehicle"), timeToLive,
                                                           scale * 0.5, directHit, rPos, rDir);
                crater = cov;
            }
            else
            {
                // The legacy water-crater variant dereferences invalid effect state for
                // projectile/vehicle explosions. Use the normal crater path until a
                // dedicated Hydro splash effect replaces it.
                crater = new Crater(shape, VehicleTypes.New("crater"), timeToLive, scale * 0.5, false, false, false);
                Matrix4 transform;
                Matrix4 toWorld = directHit->WorldTransform();
                Vector3Val wDir = toWorld.Rotate(rDir);
                Vector3 pDir = fabs(wDir.Y()) < 0.9 ? VUp : VForward;
                transform.SetDirectionAndUp(wDir, pDir);
                transform.SetScale(scale * 0.5);
                Vector3 wPos = toWorld.FastTransform(rPos) - wDir * 0.05;
                transform.SetPosition(wPos);
                crater->SetTransform(transform);
            }
            crater->SetAlpha(alpha);

            GLOB_WORLD->AddAnimal(crater);
#endif
        }
        else if (RoadSurfaceY(pos) >= GetSeaLevel()) // TW-WATER W6c: no impact mark on the sea bed
        {
            LODShapeWithShadow* shape = GLOB_SCENE->Preloaded(CraterShell);
            float azimut = GRandGen.RandomValue() * H_PI * 2;

            Matrix4 transform(MIdentity);
            transform.SetOrientation(Matrix3(MRotationY, azimut));
            transform.SetScale(scale * 0.5);

            transform.SetPosition(pos);

            Crater* crater =
                new Crater(shape, VehicleTypes.New("crater"), timeToLive, scale * 0.5, false, false, false);
            crater->SetTransform(transform);
            crater->SetAlpha(alpha);
            GLOB_WORLD->AddAnimal(crater);
        }
    }
    else
    {
        float maxY = floatMax(type->indirectHitRange * 2, 0.5);
        float surfY = RoadSurfaceY(pos);
        float y = pos[1] - surfY;
        // TW-WATER W6c: no scorched crater (nor its thrown earth and dust) where the ground is
        // under the sea. `surfY` is the sea bed there, so a vehicle exploding afloat left a burnt
        // disk -- and a dust column -- on the bottom beneath it, seen through the water.
        const bool underWater = surfY < GetSeaLevel();
        // BOOM-001: the crater as ground geometry (CraterField, 0.25 m cells) instead of the
        // 2001 flat crater decal. Every client runs this, and the seed comes from the impact
        // position, so replicated explosions dig the same crater everywhere.
        bool dug = false;
        if (!directHit && !underWater && y < maxY)
            GroundBurstEffects(Vector3(pos.X(), surfY, pos.Z()), y, *type);
        if (!directHit && !underWater && Dev::RocketCraters().enabled)
        {
            const CraterShape shape = CraterShapeFor(type->indirectHit, type->indirectHitRange, y);
            const uint32_t seed = uint32_t(int32_t(std::floor(pos.X() * 8.0f))) * 73856093u ^
                                  uint32_t(int32_t(std::floor(pos.Z() * 8.0f))) * 19349663u;
            dug = shape.Valid() && GCraters().Dig(pos.X(), pos.Z(), shape, seed);
            if (dug)
                LOG_INFO(World, "Crater: [{:.1f},{:.1f}] radius {:.2f} m depth {:.2f} m lip {:.2f} m (blast {} range {}, "
                                "{:.2f} m above ground); {} craters, {} chunks",
                         pos.X(), pos.Z(), shape.radius, shape.depth, shape.lip, type->indirectHit,
                         type->indirectHitRange, y, GCraters().Craters(), GCraters().Chunks());
        }
        // REF-SWEEP-20261203 (idea: VBS1 Remastered 2.3.9 craterfix, GPLv3): a direct hit on a vehicle, house or
        // rock digs no hole and throws no clods; a light scorch only within 0.3 m of the ground. Before, any
        // big burst under 2 x indirectHitRange over the ground left the full crater decal and clods (5 m up
        // for an RPG). POSEIDON_CRATERFIX=0 restores.
        static const RuntimeFlag craterFix("POSEIDON_CRATERFIX", true);
        const bool scorchOnly = directHit && craterFix.On();
        if (y < maxY && !underWater && !dug && (!scorchOnly || y < 0.3f))
        {
            // place explosion crater on the ground
            float hit = floatMax(type->indirectHit * type->indirectHitRange, 5);
            float landAlpha = (1 - y / maxY) * hit * (1.0 / 200);
            // if( landAlpha>0.05 )
            if (landAlpha > 0.001)
            {
                // crater visible - draw it
                saturateMin(landAlpha, 2);
                // use smoke simulation for drawing
                float scale = landAlpha * (GRandGen.RandomValue() * 0.3 + 0.8);
                if (scorchOnly)
                    scale *= 0.4f; // a light scorch
                float alpha = 0.5 * landAlpha * (GRandGen.RandomValue() * 0.3 + 0.7);
                float azimut = GRandGen.RandomValue() * H_PI * 2;
                Matrix4 transform(MIdentity);
                transform.SetOrientation(Matrix3(MRotationY, azimut));
                transform.SetScale(scale * 0.5);
                LODShapeWithShadow* shape = GLOB_SCENE->Preloaded(CraterShell);
                // small/big explosion

                // CraterShell is optional presentation content. Some mission/explosion
                // paths reach this effect before the preload is available; do not
                // dereference a missing shape (crash-34524.dmp, 0xC0000005).
                Vector3 offset = shape ? transform.Rotate(shape->BoundingCenter()) : VZero;
                transform.SetPosition(Vector3(pos[0], surfY, pos[2]) + offset);

                float timeToLive = scale * 60;
                timeToLive *= craterTimeCoef;
                saturateMin(timeToLive, 120);

                // create vehicle
                Crater* crater =
                    new Crater(shape, VehicleTypes.New("crater"), timeToLive, scale * 0.5, true, false, false);
                crater->SetTransform(transform);
                crater->SetAlpha(alpha);
                GLOB_WORLD->AddAnimal(crater);

#if 1
                float distance2ToCamera = GScene->GetCamera()->Position().Distance2(transform.Position());
                if (distance2ToCamera < Square(500))
                {
                    int count = toIntFloor(landAlpha * 10);
                    while (--count >= 0)
                    {
                        // some ground effects flying out
                        Vector3 vel((GRandGen.RandomValue() * 15 - 7.5) * landAlpha,
                                    (GRandGen.RandomValue() * 10) * landAlpha,
                                    (GRandGen.RandomValue() * 15 - 7.5) * landAlpha);
                        Vector3 posOffset((GRandGen.RandomValue() * 2 - 1) * scale,
                                          (GRandGen.RandomValue() * 1) * scale,
                                          (GRandGen.RandomValue() * 2 - 1) * scale);
                        Matrix4 fxTrans = transform;
                        // random orientation
                        fxTrans.SetOrientation(Matrix3(MRotationX, GRandGen.RandomValue() * (2 * H_PI)) *
                                               Matrix3(MRotationY, GRandGen.RandomValue() * (2 * H_PI)));
                        fxTrans.SetPosition(transform.Position() + posOffset);

                        ThingEffectKind kind = dyn_cast<Transport>(directHit) ? TEArmor : TEGround;
                        Entity* fx = CreateThingEffect(kind, fxTrans, vel);
                        (void)fx;
                    }
                }
#endif
            }
        }
    }

    if (ownerCenter)
    {
        float maxDist = type->hit * 0.5f + type->indirectHit * type->indirectHitRange * 0.5f;
        float maxRange = floatMax(300, TACTICAL_VISIBILITY);
        saturate(maxDist, 3, maxRange);
        Disclose(owner, pos, maxDist, enemyDammage, type->visibleFire > 1);
    }
}

void Landscape::ExplosionDammage(EntityAI* owner, Shot* shot, Object* directHit, Vector3Par pos, Vector3Par dir,
                                 const AmmoType* type)
{
#if POSEIDON_DIAG
    Dev::OpDiag::OnImpact(owner, shot, directHit, pos, dir, type); // DIAG-001: impact + path
#endif
    Dev::PhysicsShowcaseExplosion(pos, type->indirectHit, type->indirectHitRange);
    bool enemyDammage = false;

    AIUnit* ownerUnit = owner ? owner->CommanderUnit() : nullptr;
    AIGroup* ownerGroup = ownerUnit ? ownerUnit->GetGroup() : nullptr;
    AICenter* ownerCenter = ownerGroup ? ownerGroup->GetCenter() : nullptr;

    const float impulseKinScale = 1;
    const float impulseExplScale = 600;
    if (directHit)
    {
        float hitVal = (type->hit - type->indirectHit) * (shot ? shot->DamageScale() : 1.0f);
        // BOOM-002: a hit that cuts a hole in a wall spends most of itself on the hole
        hitVal *= BuildingBreach::StructureDamageShare(directHit, type->indirectHit, type->explosive);

        directHit->DirectDammage(shot, owner, pos, hitVal);
        // if directHit is vehicle, add force impulse
        Vehicle* veh = dyn_cast<Vehicle>(directHit);
        if (veh && shot)
        {
            if (ownerCenter && ownerCenter->IsEnemy(veh->GetTargetSide()))
            {
                enemyDammage = true;
            }
            float factor = veh->GetShape()->GeometrySphere() * (1.0 / 6);
            Vector3 relPos = pos - veh->COMPosition();
            Vector3 forcePos = relPos + Vector3(GRandGen.RandomValue() * 2 * factor - factor,
                                                GRandGen.RandomValue() * 2 * factor - factor,
                                                GRandGen.RandomValue() * 2 * factor - factor);
            // calculate force
            // direct hit - transfer all intertia plus direct explosion
            Vector3 force = shot->Speed() * (shot->GetMass() * impulseKinScale);
            if (type->explosive)
            {
                force += relPos.Normalized() * (hitVal * factor * -impulseExplScale) *
                         VehicleArmor::BlastImpulseFactor(veh); // armour: a burst on a tank does not shove and roll it
            }
            Vector3 torque=forcePos.CrossProduct(force);
            if (!type->explosive && dyn_cast<ShotBullet>(shot) && dyn_cast<Man>(veh))
            {
                // The legacy visual ShotBullet mass is 50 g and its lever is
                // randomized. Ragdoll limbs need the existing ballistic mass
                // in kg and the actual struck point, not that recoil effect.
                const auto projectile=Ballistics::ShellParamsFor(*type);
                if (!RifleProjectileImpulse(shot->Speed(),projectile.mass,pos,veh->COMPosition(),force,torque))
                { force=torque=VZero; }
            }
            veh->AddImpulseNetAware(force, torque);
        }
    }
    // UNDERWATER: a charge below the surface reaches submerged bodies over twice the
    // range (water carries the shock) and hits what is above the surface far less.
    const float blastWaterY = SwimMeanWaterLevel(pos.X(), pos.Z());
    const float blastDepth = Underwater::Enabled() && type->explosive ? blastWaterY - pos.Y() : 0.0f;
    const float maxRadius = type->indirectHitRange * 4 * (blastDepth > 0.3f ? 2.0f : 1.0f);
    const float hit = type->indirectHit;
    // terrainHole5: the object hit is normally left out of the shielding test (the explosion sits on its surface).
    // When it cuts a terrain hole (a cellar roof or floor), it still shields the other side of the ground: a shell on
    // the roof does not reach the men down in the cellar through it, a grenade on the cellar floor not the men above.
    const bool holeHit = directHit && CutsTerrainHole(directHit);
    const bool explosionBelow = holeHit && InTerrainHoleBelow(pos, 0.5f);
    const Vector3 holeHitFrom = pos + (dir.SquareSize() > 1e-8f ? -dir.Normalized() * 0.3f : VUp * 0.3f);
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, maxRadius);
    int x, z;
    for (x = xMin; x <= xMax; x++)
    {
        for (z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = _objects(x, z);
            int n = list.Size();
            for (int i = 0; i < n; i++)
            {
                Object* obj = list[i];
                if (!obj->GetShape())
                {
                    continue;
                }
                if (obj->GetType() == Temporary)
                {
                    continue;
                }
                if (obj->GetType() == TypeTempVehicle)
                {
                    continue;
                }
                if (obj == shot)
                {
                    continue;
                }
                float dist2 = obj->Position().Distance2(pos);
                float maxDist2 = Square(maxRadius + obj->GetRadius());
                if (dist2 > maxDist2)
                {
                    continue;
                }
                float unshielded = 1;
                // FOREST-DESTRUCT: a forest block's trees stand all over it; its centre says nothing about
                // what shields them (ForestPlain::DoDammage weighs every trunk by its own distance)
                if (obj != directHit && !obj->TakesPartDamage())
                {
                    float objectSize = obj->VisibleSizeRequired() * 0.8;
                    unshielded = Visible(pos, obj->Position(), objectSize, directHit, obj, ObjIntersectIFire);
                    if (holeHit && InTerrainHoleBelow(obj->Position(), 0.5f) != explosionBelow)
                    {
                        // terrainHole5: lines from just outside the hit surface to the target's feet and chest: the share
                        // not crossing the hole object's fire geometry (its roof / floor) is open
                        int open = 0;
                        const float heights[2] = {0.3f, 1.5f};
                        for (float h : heights)
                        {
                            CollisionBuffer col;
                            ObjectCollision(col, obj, nullptr, holeHitFrom, obj->Position() + VUp * h, 0, ObjIntersectFire);
                            bool blocked = false;
                            for (int c = 0; c < col.Size() && !blocked; c++)
                            {
                                blocked = col[c].object == directHit;
                            }
                            if (!blocked)
                            {
                                open++;
                            }
                        }
                        unshielded *= open * 0.5f;
                    }
                }
                float unshieldedHit = hit * unshielded;
                if (obj == directHit)
                    unshieldedHit *= BuildingBreach::StructureDamageShare(directHit, type->indirectHit, type->explosive);
                float hitRange = type->indirectHitRange;
                Underwater::BlastShaping shaping;
                // A body counts as in the water when its middle is under the surface (a swimmer is).
                const bool submerged = obj->Position().Y() + 0.9f < SwimMeanWaterLevel(obj->Position().X(), obj->Position().Z());
                if (Underwater::ShapeUnderwaterBlast(blastDepth, submerged, shaping))
                {
                    unshieldedHit *= shaping.hitScale;
                    hitRange *= shaping.rangeScale;
                }

                obj->IndirectDammage(shot, owner, pos, unshieldedHit, hitRange);
                Vehicle* veh = dyn_cast<Vehicle>(obj);
                if (veh && shot)
                {
                    if (ownerCenter && ownerCenter->IsEnemy(veh->GetTargetSide()))
                    {
                        enemyDammage = true;
                    }
                    float factor = veh->GetShape()->GeometrySphere() * (1.0 / 6);
                    Vector3 relPos = pos - veh->COMPosition();
                    Vector3 forcePos =
                        relPos + Vector3(GRandGen.RandomValue() * 2 * factor - factor,
                                         floatMin(0, -GRandGen.RandomValue() * 2 * factor - factor), // upward bias
                                         GRandGen.RandomValue() * 2 * factor - factor);
                    float relDist = relPos.SquareSize();
                    float minRelDist = Square(type->indirectHitRange);
                    float hitFactor = relDist > minRelDist ? minRelDist / relDist : 1;
                    float hitVal = unshieldedHit * hitFactor;
                    Vector3 force = relPos.Normalized() * (hitVal * factor * -impulseExplScale) *
                                    VehicleArmor::BlastImpulseFactor(veh); // armour
                    veh->AddImpulseNetAware(force, forcePos.CrossProduct(force));
                }
            }
        }
    }

    ExplosionDammageEffects(owner, shot, directHit, pos, dir, type, enemyDammage);
    GetNetworkManager().ExplosionDammageEffects(owner, shot, directHit, pos, dir, type, enemyDammage);
    // Apply after damage/effects so their ground queries see the impact's original surface.
    // ShotBullet inherits ShotShell: classify by ammo simulation, not that base class.
    // Timed hand grenades retain their existing behaviour (stock ones are timed too now: AI-XRAY-003).
    const bool impactShell = type->_simulation == AmmoShotShell &&
                             GrenadeFuse::FuseSeconds(type->explosionTime, type->thrown) <= 0.0f;
    if (Dev::RocketCraters().enabled && shot && (dyn_cast<Missile>(shot) || impactShell))
    {
        const bool changed = !directHit && type->indirectHit > 0 &&
            Dev::RocketTerrainImpact(pos.X(),pos.Y(),pos.Z(),type->indirectHit);
        LOG_INFO(World, "Rocket crater: impact=[{},{},{}] direct={} blast={} changed={}",
                 pos.X(),pos.Y(),pos.Z(),directHit != nullptr,type->indirectHit,changed);
    }
}

#include <Poseidon/Foundation/Containers/StaticArray.hpp>
void Landscape::Disclose(EntityAI* owner, Vector3Par pos, float maxDist, bool discloseSide, bool disclosePosition)
{
    AUTO_STATIC_ARRAY(Ref<AIGroup>, disclose, 32);

    // tell all near enemy vehicles they are disclosed
    if (!owner)
    {
        LOG_DEBUG(Physics, "No owner");
        return;
    }
    AIUnit* ownerUnit = owner->CommanderUnit();
    if (!ownerUnit)
    {
        return;
    }
    AIGroup* ownerGroup = ownerUnit->GetGroup();
    if (!ownerGroup)
    {
        return;
    }

    AICenter* myCenter = ownerGroup->GetCenter();
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, pos, maxDist);
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = _objects(x, z);
            int n = list.Size();
            for (int i = 0; i < n; i++)
            {
                Object* obj = list[i];
                if (obj->GetType() != TypeVehicle)
                {
                    continue;
                }
                EntityAI* veh = dyn_cast<EntityAI>(obj);
                if (!veh)
                {
                    continue;
                }
                if (veh->Position().Distance2(pos) > Square(maxDist))
                {
                    continue;
                }
                AIUnit* vehBrain = veh->CommanderUnit();
                if (vehBrain && vehBrain->GetLifeState() == AIUnit::LSAlive)
                {
                    AIGroup* vehGroup = vehBrain->GetGroup();
                    if (vehGroup && myCenter != vehGroup->GetCenter())
                    {
                        if (myCenter->IsEnemy(veh->GetTargetSide()))
                        {
                            disclose.Add(vehGroup);
                            vehBrain->Disclose(false);
                            if (veh->PilotUnit() && veh->PilotUnit() != vehBrain)
                            {
                                veh->PilotUnit()->Disclose(false);
                            }
                            if (veh->GunnerUnit() && veh->GunnerUnit() != vehBrain)
                            {
                                veh->GunnerUnit()->Disclose(false);
                            }
                        }
                        // add owner to group sensor list
                        float delay = 3.0f * veh->GetInvAbility();
                        if (vehBrain->GetTargetAssigned())
                        {
                            // vehicle already busy
                            delay *= 2;
                        }

                        float accuracy = 0.1f;
                        float sideAcc = discloseSide ? 1.5f : 0.1f;
                        if (disclosePosition)
                        {
                            vehGroup->AddTarget(owner, accuracy, sideAcc, delay);
                        }
                        else
                        {
                            // assume owner is at explosion position
                            vehGroup->AddTarget(owner, accuracy, sideAcc, delay, &pos);
                        }
                    }
                }
            }
        }
    }
    // disclose units before groups: group Disclose sets Combat mode, which
    // prevents units from executing the Danger reaction triggered by unit Disclose
    for (int i = 0; i < disclose.Size(); i++)
    {
        AIGroup* vehGroup = disclose[i];
        vehGroup->Disclose(nullptr);
    }
}

static void NearestPoint(float& t1, float& t2, Vector3Val b1, Vector3Val d1, Vector3Val b2, Vector3Val d2)
{
    // Finds t1,t2 such that (b1+d1*t1 - b2-d2*t2) is perpendicular to both directions.
    // Note: untested; results may be unreliable on degenerate inputs.
    Vector3 b = b1 - b2;
    float d2d2 = d2 * d2;
    float d1d1 = d1 * d1;
    float d1d2 = d1 * d2;
    float denom = d1d1 * d2d2 - d1d2 * d1d2;
    float bd2 = b * d2;
    float bd1 = b * d1;
    t1 = t2 = 0;
    if (fabs(denom) > 1e-5) // for parallel any t1 will do
    {                       // not parallel
        t1 = (d1d2 * bd2 - bd1 * d2d2) / denom;
    }
    if (d2d2 > 1e-5)
    { // t2 can be solved
        t2 = (bd2 + d1d2 * t1) / d2d2;
    }
}

static float NearestPoint(Vector3Val b1, Vector3Val d1, Vector3Val b2, Vector3Val d2)
{
    // Returns t minimising |b1-b2 + (d1-d2)*t|. Solved via f'(t)=0.
    Vector3 b = b1 - b2;
    Vector3 d = d1 - d2;
    float denom = d * d;
    if (denom > 1e-5)
    {
        return -(b * d) / denom;
    }
    return 0;
}

void Landscape::PredictCollision(VehicleCollisionBuffer& ret, const Vehicle* vehicle, float maxTime, float gap,
                                 float maxDistance) const
{
    // Note: allow exclusions (e.g. bridges, gas-stations)
    float vRadius = vehicle->CollisionSize() * 0.8;
    float maxDist2 = vehicle->Speed().SquareSize() * Square(maxTime);
    saturateMax(maxDist2, Square(maxDistance));
    float radius = maxDist2 * InvSqrt(maxDist2);
    int xMin, xMax, zMin, zMax;
    Vector3Val vehPos = vehicle->Position();
    ::ObjRadiusRectangle(xMin, xMax, zMin, zMax, vehPos, radius);
    for (int x = xMin; x <= xMax; x++)
    {
        for (int z = zMin; z <= zMax; z++)
        {
            const ObjectListFull* list = _objects(x, z).GetList();
            // PERF-031: the loop below rejects everything that is not `TypeVehicle`
            // (see the `GetType()` test a few lines down), so ask for exactly that.
            // `GetNonStaticCount()` used to be a fair proxy; footprint decals are
            // non-static too, so a cell holding them lost this skip entirely.
            if (!list || list->GetTypeVehicleCount() <= 0)
            {
                continue; // no vehicles in this list
            }
            for (int i = 0; i < list->GetTypeVehicleCount(); i++)
            {
                const Object* obj = list->GetTypeVehicle(i);
                if (obj->ScriptHidden() || obj->Position().Distance2Inline(vehPos) > maxDist2)
                {
                    continue; // (a hidden vehicle is nothing to steer round)
                }
                const EntityAI* ai = dyn_cast<const EntityAI>(obj);
                if (!ai)
                {
                    continue;
                }
                if (!obj->GetShape())
                {
                    continue;
                }
                if (!obj->GetShape()->GeometryLevel())
                {
                    continue;
                }
                if (!obj->HasGeometry())
                {
                    continue;
                }
                if (obj == vehicle)
                {
                    continue;
                }
                float minTime =
                    NearestPoint(vehicle->Position(), vehicle->Speed(), obj->Position(), obj->ObjectSpeed());
                saturate(minTime, 0, maxTime);
                Vector3 pt1 = vehicle->Position() + vehicle->Speed() * minTime;
                Vector3 pt2 = obj->Position() + obj->ObjectSpeed() * minTime;
                float minDist2 = pt1.Distance2Inline(pt2);

                if (minDist2 < Square(maxDistance))
                {
                    float cRadius = obj->CollisionSize();
                    Vector3Val norm = (obj->Position() - vehicle->Position());
                    Vector3 relDir = norm.Normalized();
                    float relSpeed = relDir * (vehicle->Speed() - obj->ObjectSpeed());
                    // if relative speed is small, there is no need to have big gap?
                    float iGap = Interpolativ(relSpeed, 0, 10, gap * 0.2, gap);
                    float sumR = vRadius + cRadius + iGap;
                    float minDist = sqrt(minDist2);

                    if (minDist < sumR)
                    {
                        VehicleCollision& info = ret.Append();
                        info.pos = pt2;
                        info.who = ai;
                        info.distance = minDist - vRadius - cRadius;
                        info.time = minTime;
                    }
                }
            }
        }
    }
}

inline float InterpolativC(float control, const float cMin, const float cMax, const float vMin, float vMax)
{
    if (control < cMin)
    {
        return vMin;
    }
    if (control > cMax)
    {
        return vMax;
    }
    return (control - cMin) * (1 / (cMax - cMin)) * (vMax - vMin) + vMin;
}

struct VisCheckContext
{
    const Object *skip1, *target;
    Vector3 sensorPos;
    Vector3 objectPos;
    Vector3 lineDist;
    Vector3 lineDir;
    float lineSize;
    float objectSize;
    float objectSeem;
    float objVis;
};

bool Landscape::CheckVisibility(int x, int z, VisCheckContext& context, ObjIntersect isect) const
{
    if (!this_InRange(x, z))
    {
        return false;
    }
    const ObjectListFull* list = _objects(x, z).GetList();
    if (!list)
    {
        return false;
    }
    int no = list->GetVisibilityObjectCount();
    for (int oi = 0; oi < no; oi++)
    {
        Object* obstacle = list->GetVisibilityObject(oi);
        LODShape* obstacleShape = obstacle->GetShape();
        if (!obstacleShape)
        {
            continue;
        }
        if (isect == ObjIntersectFire || isect == ObjIntersectIFire)
        {
            if (!obstacle->OcclusionFire())
            {
                continue;
            }
        }
        else
        {
            if (!obstacle->OcclusionView())
            {
                continue;
            }
        }
        if (obstacle == context.skip1 || obstacle == context.target)
        {
            continue;
        }
        if (obstacle->ScriptHidden())
        {
            continue; // Arma 2/3 hideObject: blocks no view
        }
        if (obstacle->GetType() == TypeTempVehicle)
        {
            continue;
        }
        if (obstacle->GetType() == Network && obstacleShape->FindGeometryLevel() < 0)
        {
            continue;
        }
        if (obstacle->GetDestructType() == DestructTree && obstacle->IsDestroyed())
        {
            continue;
        }
        Vector3Val obstaclePos = obstacle->VisiblePosition();
        float t = context.lineDir * (obstaclePos - context.sensorPos);
        saturate(t, 0.01, context.lineSize);
        Vector3 nearest = t * context.lineDir + context.sensorPos;
        float dist2 = obstaclePos.Distance2Inline(nearest);
        float obstacleSize = obstacle->VisibleSize();
        if (dist2 > Square(obstacleSize))
        {
            continue;
        }
        if (context.target && context.target->IgnoreObstacle(obstacle, isect))
        {
            continue;
        }
        CollisionBuffer result;
        obstacle->Intersect(result, context.objectPos, context.sensorPos, 0, isect);
        // A carrier's intersection includes occupant proxies. The sensor and
        // target must not occlude themselves, even inside that hierarchy.
        for (int i = result.Size() - 1; i >= 0; --i)
        {
            const Object* hit = result[i].object;
            if (hit && (hit == context.skip1 || hit == context.target))
                result.Delete(i);
        }
        if (result.Size() > 0)
        {
            float visibleThrough = 1;
            if (isect == ObjIntersectIFire)
            {
                float distanceThrough = 0;
                for (int i = 0; i < result.Size(); i++)
                {
                    distanceThrough += result[i].dirOut.Size();
                }
                float obstacleLogArmor = obstacle->GetLogArmor();
                // exp(-logArmor * dist): armor protection decays exponentially with thickness
                float unshielded = exp(-obstacleLogArmor * distanceThrough) * 3;
                visibleThrough = floatMin(unshielded, 1);
            }
            else if (isect == ObjIntersectFire)
            {
                // direct fire dammage
                visibleThrough = 0;
#if DIAG_VISIBLE_THROUGH
                float distanceThrough = 0;
                for (int i = 0; i < result.Size(); i++)
                {
                    distanceThrough += result[i].dirOut.Size();
                }
                LOG_DEBUG(Physics, "  fire obstacle, through {:.2f}", distanceThrough);
#endif
            }
            else
            {
                float obstacleAlpha = obstacleShape->Color().A8() * (1.0f / 255);
                if (obstacleAlpha > 0.975f * 0.5f)
                {
                    visibleThrough = 0;
#if DIAG_VISIBLE_THROUGH
                    if (context.skip1 && context.target)
                    {
                        float distanceThrough = 0;
                        for (int i = 0; i < result.Size(); i++)
                        {
                            distanceThrough += result[i].dirOut.Size();
                        }
                        LOG_DEBUG(Physics, "  {} to {}: {}, solid, obstacleAlpha {:.3f}, through {:.2f}",
                                  (const char*)context.skip1->GetDebugName(),
                                  (const char*)context.target->GetDebugName(), (const char*)obstacleShape->Name(),
                                  obstacleAlpha, distanceThrough);
                    }
#endif
                }
                else
                {
                    float distanceThrough = 0;
                    for (int i = 0; i < result.Size(); i++)
                    {
                        distanceThrough += result[i].dirOut.Size();
                    }
                    // (OP) Measurement switch OP_A2_VIEWDENSITY=file: also a shape whose colour alpha is 0
                    // but which carries a view density of its own (Arma 2 ODOL; see ShapeAdapter.cpp).
                    static const bool a2FileDensity = [] {
                        const char* v = std::getenv("OP_A2_VIEWDENSITY");
                        return v && std::strcmp(v, "file") == 0;
                    }();
                    if (distanceThrough > 0 && (obstacleAlpha > 0 || (a2FileDensity && obstacle->ViewDensity() < 0)))
                    {
                        float viewDensity = obstacle->ViewDensity();
                        float vtLog = viewDensity * distanceThrough;
                        if (vtLog <= -4.6) // -4.6 gives 0.01 visibility
                        {
                            visibleThrough = 0;
#if DIAG_VISIBLE_THROUGH
                            if (context.skip1 && context.target)
                            {
                                LOG_DEBUG(Physics, "  {} to {}: {}, opaque, distance {:.1f}, viewDensity {:.2f}",
                                          (const char*)context.skip1->GetDebugName(),
                                          (const char*)context.target->GetDebugName(),
                                          (const char*)obstacleShape->Name(), distanceThrough, viewDensity);
                            }
#endif
                        }
                        else
                        {
                            visibleThrough = exp(vtLog);
                            saturateMin(visibleThrough, 1);
#if DIAG_VISIBLE_THROUGH
                            if (context.skip1 && context.target)
                            {
                                LOG_DEBUG(
                                    Physics, "  %s to %s: %s, distance %.1f, visibleThrough %.2f, dens %.2f, a %.2f",
                                    (const char*)context.skip1->GetDebugName(),
                                    (const char*)context.target->GetDebugName(), (const char*)obstacleShape->Name(),
                                    distanceThrough, visibleThrough, viewDensity, obstacleAlpha);
                            }
#endif
                        }
                    }
                }
            }
            context.objVis *= visibleThrough;
            if (context.objVis <= 0.025)
            {
                context.objVis = 0;
                return true; // invisible
            }
        }
    }
    return false;
}

float Landscape::CheckUnderLand(Vector3Par beg, Vector3Par dir, float tMin, float tMax, int x, int z) const
{
    // beg+tMin*dir and beg+tMax*dir must lie within square (x,z)
    float y00, y01, y10, y11;
#if !USE_SWIZZLED_ARRAYS
    if (!this_TerrainInRange(z, x) || !this_TerrainInRange(z + 1, x + 1))
    {
        y00 = y01 = y10 = y11 = -100;
    }
    else
    {
        y00 = GetData(x, z);
        y01 = GetData(x + 1, z);
        y10 = GetData(x, z + 1);
        y11 = GetData(x + 1, z + 1);
    }
#else
    if (!this_TerrainInRange(z, x) || !this_TerrainInRange(z + 1, x + 1))
        return false; // no bump outside landscape
    RawType y4[2][2];
    _data.GetFour(y4, x, z);
    y00 = RawToHeight(y4[0][0]);
    y01 = RawToHeight(y4[0][1]);
    y10 = RawToHeight(y4[1][0]);
    y11 = RawToHeight(y4[1][1]);
#endif

    Vector3 begPoint = beg + tMin * dir;
    Vector3 endPoint = beg + tMax * dir;

#if DIAG

    Ref<Object> obj = DrawDiagLine(begPoint, endPoint, PackedColor(Color(1, 1, 0, 1)));
    const_cast<Landscape*>(this)->ShowObject(obj);

#endif

#if DIAG_LAND
    LOG_DEBUG(Physics, "Check {:.1f},{:.1f},{:.1f} to {:.1f},{:.1f},{:.1f} (t = {:.1f},{:.1f})", begPoint[0],
              begPoint[1], begPoint[2], endPoint[0], endPoint[1], endPoint[2], tMin, tMax);
#endif
    float maxSurfY = floatMax(floatMax(y00, y01), floatMax(y10, y11));
    float minLineY = floatMin(begPoint.Y(), endPoint.Y());
    if (minLineY > maxSurfY)
    {
#if DIAG_LAND
        LOG_DEBUG(Physics, "  minmax failed");
#endif
        return 0;
    }
    // each face is split into two triangles; determine which contains each endpoint
    Vector3 normal1;
    Vector3 normal2;
    // triangle 00,01,10
    normal1.Init();
    normal2.Init();
    normal1[0] = (y01 - y00) * -_invTerrainGrid;
    normal1[1] = 1;
    normal1[2] = (y10 - y00) * -_invTerrainGrid;
    // triangle 01,10,11
    normal2[0] = (y11 - y10) * -_invTerrainGrid;
    normal2[1] = 1;
    normal2[2] = (y11 - y01) * -_invTerrainGrid;
    //
    Vector3 point((x + 1) * _terrainGrid, y01, z * _terrainGrid);
    Plane plane1(normal1, point);
    Plane plane2(normal2, point);

    Plane *begPlane, *endPlane;

    {
        float xIn = begPoint.X() * _invTerrainGrid - x; // relative 0..1 in square
        float zIn = begPoint.Z() * _invTerrainGrid - z;
        begPlane = xIn <= 1 - zIn ? &plane1 : &plane2;
    }

    {
        float xIn = endPoint.X() * _invTerrainGrid - x; // relative 0..1 in square
        float zIn = endPoint.Z() * _invTerrainGrid - z;
        endPlane = xIn <= 1 - zIn ? &plane1 : &plane2;
    }

    float dist1 = -begPlane->Distance(begPoint);
    float dist2 = -endPlane->Distance(endPoint);
#if DIAG_LAND
    LOG_DEBUG(Physics, "  Dist {:.3f},{:.3f}", dist1, dist2);
#endif
    // Sinkhole W1 (Malprave terrainHole2: a line under the terrain inside a terrain hole is not hidden by it
    if (dist1 > 0 && InTerrainHole(begPoint.X(), begPoint.Z(), nullptr, begPoint.Y()))
    {
        dist1 = 0;
    }
    if (dist2 > 0 && InTerrainHole(endPoint.X(), endPoint.Z(), nullptr, endPoint.Y()))
    {
        dist2 = 0;
    }
    float under1 = tMin > 0 && dist1 > 0 ? dist1 / tMin : 0;
    float under2 = tMax > 0 && dist2 > 0 ? dist2 / tMax : 0;
    float under = floatMax(under1, under2);
#if DIAG_LAND
    LOG_DEBUG(Physics, "  under {:.3f},{:.3f}", under1, under2);
#endif
    float squareX = x * _terrainGrid, squareZ = z * _terrainGrid;
    float diagNom = _terrainGrid - beg.X() - beg.Z() + squareX + squareZ;
    float diagDenom = dir.X() + dir.Z();
    // diagDenom may be negative; normalise sign to avoid division in the check below
    if (diagDenom < 0)
    {
        diagNom = -diagNom, diagDenom = -diagDenom;
    }
    if (diagNom >= tMin * diagDenom && diagNom <= tMax * diagDenom) // avoids division
    {
        float diagT = diagNom / diagDenom;
        // calculate position on diagonal
        Vector3 diagPoint = beg + diagT * dir;
        float distD1 = -plane1.Distance(diagPoint);
#if DIAG_LAND
        // distance from both planes should be nearly the same
        float distD2 = -plane2.Distance(diagPoint);
        if (fabs(distD1 - distD2) > 1e-3)
        {
            LOG_DEBUG(Physics, "  Dist diag {:.3f} vs {:.3f}", distD1, distD2);
        }
        // verify it is on diagonal
        float diagX = diagPoint.X() - squareX;
        float diagZ = diagPoint.Z() - squareZ;
        if (fabs(diagX + diagZ - _terrainGrid) > 1e-3)
        {
            LOG_DEBUG(Physics, "  Diag {:.3f},{:.3f}, sum {:.3f}", diagX, diagZ, diagX + diagZ);
        }
#endif
        if (distD1 > 0 && InTerrainHole(diagPoint.X(), diagPoint.Z(), nullptr, diagPoint.Y()))
        {
            distD1 = 0; // Sinkhole W1 (Malprave terrainHole2
        }
        float underD = diagT > 0 ? distD1 / diagT : 0;
        saturateMax(under, underD);
#if DIAG_LAND
        LOG_DEBUG(Physics, "  distD {:.3f}", distD1);
        LOG_DEBUG(Physics, "  underD {:.3f}", underD);
#endif
    }
    return under;
}

float Landscape::Visible(Vector3Par from, Vector3Par to, float toRadius, const Object* skip1, const Object* target,
                         ObjIntersect isect) const
{
    if (!from.IsFinite() || !to.IsFinite() || !std::isfinite(toRadius))
    {
        return 0;
    }
#if DIAG
    LOG_DEBUG(Physics, "***From {} to {}, type {}", skip1 ? (const char*)skip1->GetDebugName() : "<null>",
              target ? (const char*)target->GetDebugName() : "<null>", isect);
#endif
    float objectSize = toRadius;
    Vector3Val objectPos = to;
    Vector3Val sensorPos = from;

    Vector3 objDir = objectPos - sensorPos;
    float dist2 = objDir.SquareSize();
    float invDist = InvSqrt(dist2);
    float dist = dist2 * invDist;
    objDir *= invDist;

    Vector3 pos = sensorPos;
    Vector3 tgt = objectPos + Vector3(0, -objectSize, 0);
    Vector3 norm = (tgt - pos);
    Vector3 dNorm = norm.Normalized();
    float deltaX = dNorm.X();
    float deltaZ = dNorm.Z();

    float minVis = 1;

    {
        int xInt = toIntFloor(pos.X() * _invTerrainGrid);
        int zInt = toIntFloor(pos.Z() * _invTerrainGrid);

        float invDeltaX = fabs(deltaX) < 1e-10 ? 1e10 : 1 / deltaX;
        float invDeltaZ = fabs(deltaZ) < 1e-10 ? 1e10 : 1 / deltaZ;
        int ddx = deltaX >= 0 ? 1 : -1;
        int ddz = deltaZ >= 0 ? 1 : -1;
        float dnx = deltaX >= 0 ? _terrainGrid : 0;
        float dnz = deltaZ >= 0 ? _terrainGrid : 0;

        float tRest = dist;
        int maxIter = toInt(ENGINE_CONFIG.horizontZ * _invTerrainGrid * 15);
        float tMin = 0, tMax = 0;
        float maxNUnder = 0;
        while (tRest > 0)
        {
            if (--maxIter < 0)
            {
                LOG_DEBUG(Physics, "From {} to {}, type {}", skip1 ? (const char*)skip1->GetDebugName() : "<null>",
                          target ? (const char*)target->GetDebugName() : "<null>", (int)isect);
                LOG_DEBUG(Physics, "Max iters failed (dist {:.1f}), from {:.1f},{:.1f},{:.1f}, to {:.1f},{:.1f},{:.1f}",
                          dist, sensorPos[0], sensorPos[1], sensorPos[2], objectPos[0], objectPos[1], objectPos[2]);
                LOG_DEBUG(Physics, "hz {:.0f}, hz*5 {:.0f}", ENGINE_CONFIG.horizontZ, ENGINE_CONFIG.horizontZ * 5);
                break;
            }
            tMin = tMax;

            int xio = xInt, zio = zInt;
            Vector3 tPoint = pos + dNorm * tMin;
            float tx = (xInt * _terrainGrid + dnx - tPoint.X()) * invDeltaX;
            float tz = (zInt * _terrainGrid + dnz - tPoint.Z()) * invDeltaZ;
            if (tx <= tz)
            {
                saturateMin(tx, tRest);
                xInt += ddx;
                tMax += tx;
                tRest -= tx;
            }
            else
            {
                saturateMin(tz, tRest);
                zInt += ddz;
                tRest -= tz;
                tMax += tz;
            }

            float maxUnder = CheckUnderLand(sensorPos, dNorm, tMin, tMax, xio, zio);
            saturateMax(maxNUnder, maxUnder);
            if ((objectSize * 2 * invDist) <= maxNUnder)
            {
#if DIAG
                LOG_DEBUG(Physics, "  fully covered by ground");
#endif
                return 0;
            }
        }
        minVis = 1 - maxNUnder / (objectSize * 2 * invDist);

        if (minVis < 1e-3)
        {
            return minVis;
        }
    }

    saturate(minVis, 0, 1);

    VisCheckContext context;
    context.lineDist = objectPos - sensorPos;
    context.lineDir = objDir;
    context.lineSize = dist;
    context.objectSeem = objectSize * invDist;
    context.objectPos = objectPos;
    context.sensorPos = sensorPos;
    context.skip1 = skip1;
    context.target = target;
    context.objectSize = objectSize;
    context.objVis = 1;

    int border = toIntFloor(1.5 + objectSize * _invLandGrid);

    int ox = toIntFloor(objectPos.X() * _invLandGrid);
    int oz = toIntFloor(objectPos.Z() * _invLandGrid);
    int sx = toIntFloor(sensorPos.X() * _invLandGrid);
    int sz = toIntFloor(sensorPos.Z() * _invLandGrid);
    int aox = abs(ox - sx), aoz = abs(oz - sz);
    const float sBorder = 1.5;
    if (aox > aoz)
    {
        // mainly horizontal - primary coordinate is x, derived is z
        float dd = float(oz - sz) / aox;
        int pd = ox > sx ? +1 : -1;
        int p = sx - pd * border;
        float d = sz - dd * border;
        int plen = aox + 2 * border + 1;
        for (int i = plen; --i >= 0;)
        {
            int dis = toIntFloor(d - sBorder);
            int die = toIntFloor(d + sBorder);
            for (int di = dis; di <= die; di++)
            {
                CheckVisibility(p, di, context, isect);
                if (context.objVis <= 0)
                {
                    return 0;
                }
            }
            d += dd;
            p += pd;
        }
    }
    else if (aoz != 0)
    {
        // mainly vertical - primary coordinate is z, derived is x
        float dd = float(ox - sx) / aoz;
        int pd = oz > sz ? +1 : -1;
        int p = sz - pd * border;
        PoseidonAssert(abs(p) < 2000);
        float d = sx - dd * border;
        int plen = aoz + 2 * border + 1;
        for (int i = plen; --i >= 0;)
        {
            int dis = toIntFloor(d - sBorder);
            int die = toIntFloor(d + sBorder);
            for (int di = dis; di <= die; di++)
            {
                CheckVisibility(di, p, context, isect);
                if (context.objVis <= 0)
                {
                    return 0;
                }
            }
            d += dd;
            p += pd;
        }
    }
    else
    {
        int ssx, ssz;
        for (ssx = -border; ssx <= border; ssx++)
        {
            for (ssz = -border; ssz <= border; ssz++)
            {
                CheckVisibility(sx + ssx, sz + ssz, context, isect);
                if (context.objVis <= 0)
                {
                    return 0;
                }
            }
        }
    }

    return minVis * context.objVis;
}

void Landscape::IsInside(StaticArrayAuto<OLink<Object>>& objects, Object* ignore, Vector3Par pos, ObjIntersect isect)
{
    objects.Clear();
    int xMin, xMax, zMin, zMax;
    ::ObjRadiusRectangle(xMin, xMax, zMin, zMax, pos, 25);
    int x, z;
    for (x = xMin; x <= xMax; x++)
    {
        for (z = zMin; z <= zMax; z++)
        {
            const ObjectList& list = _objects(x, z);
            int n = list.Size();
            for (int i = 0; i < n; i++)
            {
                Object* obj = list[i];
                if (obj == ignore || obj->ScriptHidden())
                {
                    continue;
                }
                if (obj->IsInside(pos, isect))
                {
                    objects.Add(obj);
                }
            }
        }
    }
}

static RString ShapeName(const Object* obj)
{
    if (!obj)
    {
        return RString();
    }
    if (!obj->GetShape())
    {
        return RString();
    }
    return obj->GetShape()->GetName();
}

static RString ShapeDebugName(const Object* obj)
{
    if (!obj)
    {
        return RString("<nullptr>");
    }
    return ShapeName(obj) + RString(" ") + obj->GetDebugName();
}

float Landscape::Visible(Vector3Par sensorPos, const Object* sensor, const Object* object, float reserve,
                         ObjIntersect isect) const
{
    LODShape* objectShape = object->GetShape();
    if (!objectShape)
    {
        return 0;
    }
    float objectSize = object->VisibleSizeRequired() * reserve * 0.8;
    saturateMax(objectSize, 0.01); // area-based: must not be zero

    Vector3Val objectPos = object->AimingPosition();

    float dist2 = objectPos.Distance2(sensorPos);
    if (dist2 < Square(ENGINE_CONFIG.horizontZ * 8))
    {
        float visible = Visible(sensorPos, objectPos, objectSize, sensor, object, isect);
        // A torso hidden by low cover is not a completely hidden person. Keep
        // the normal perception pipeline and its range/knowledge checks; only
        // sample one physically visible upper-body point when necessary.
        if (isect == ObjIntersectView && visible < 0.63f && dyn_cast<const Man>(object))
        {
            const Man* observer = dyn_cast<const Man>(sensor);
            if (observer && observer->ImprovedAutonomousCombat())
                visible = floatMax(visible, Visible(sensorPos,
                    object->CameraPosition() - Vector3(0, 0.08f, 0), 0.08f, sensor, object, isect));
        }
        // Malprave aiExposed (optional, CfgAIFork exposedParts = 1): the aiming point mostly hidden -- try other
        // parts of a man's body (an arm round a door, legs under a truck)
        if (visible < 0.5f)
        {
            if (Person* man = dyn_cast<Person>(const_cast<Object*>(object)))
            {
                visible = floatMax(visible, man->ExposedVisibility(sensorPos, sensor, objectSize, (int)isect));
            }
        }
        return visible;
    }
    RptF("Dist %.1f, between %s (%.1f,%.1f,%.1f) and %s (%.1f,%.1f,%.1f)", sqrt(dist2),
         (const char*)ShapeDebugName(sensor), sensorPos.X(), sensorPos.Y(), sensorPos.Z(),
         (const char*)ShapeDebugName(object), objectPos.X(), objectPos.Y(), objectPos.Z());
    return 0;
}

float Landscape::Visible(const Object* sensor, const Object* object, float reserve, ObjIntersect isect) const
{
    return Visible(sensor->CameraPosition(), sensor, object, reserve, isect);
}

float Landscape::VisibleStrategic(int xs, int zs, int xe, int ze) const
{
    Fail("Not implemented.");
    return 1;
}

float Landscape::VisibleStrategic(Vector3Par from, Vector3Par to) const
{
#if 1
    float dist = to.Distance(from);
    int samples = toIntFloor(dist * _invTerrainGrid * 2);
    // Two samples per terrain cell is ~40 for a kilometre of CWA terrain (50 m grid) but
    // 1600 on an Arma 3 world's 1.25 m heightmap, and the AI exposure map asks this for every
    // dirty field against every armed target in range: on Tanoa (Apex) one simulation step
    // took minutes. Strategic visibility is a coarse estimate; 256 samples (a CWA line of
    // 6.4 km) are plenty, and nothing shorter than that changes.
    if (samples > 256)
        samples = 256;
    if (samples <= 0)
    {
        return 1;
    }
    float invSamples = 1.0 / samples;
    Vector3 step = (to - from) * invSamples;
    Point3 pt;
    int i;
    int tLog = GetTerrainRangeLog() - GetLandRangeLog();
    for (i = samples, pt = from; --i >= 0; pt += step)
    {
        int ix = toIntFloor(pt.X() * _invTerrainGrid);
        int iz = toIntFloor(pt.Z() * _invTerrainGrid);
        if (!this_TerrainInRange(ix, iz))
        {
            continue;
        }
        if (!this_TerrainInRange(ix + 1, iz + 1))
        {
            continue;
        }
        float y00 = GetData(ix, iz);
        float y01 = GetData(ix, iz + 1);
        float y10 = GetData(ix + 1, iz);
        float y11 = GetData(ix + 1, iz + 1);
        float y = y00;
        saturateMin(y, y01);
        saturateMin(y, y10);
        saturateMin(y, y11);
        saturateMax(y, 0);
        y -= 3; // slight pessimism for GeographyInfo coverage
        int ixt = ix >> tLog;
        int izt = iz >> tLog;
        GeographyInfo g = GetGeography(ixt, izt);
        if (g.u.full)
        {
            y += 15;
        }
        static const float objectsHeight[] = {0, 0, 2, 5};
        y += objectsHeight[g.u.howManyObjects];
        if (y > pt[1])
        {
            return 0;
        }
    }
#endif
    return 1;
}

bool Landscape::CheckIntersection(Vector3Par beg, Vector3Par end, int x, int z, float& tRet) const
{
    // beg and end must be in square (x,z)
    // Sinkhole W1 (Malprave terrainHole2: a hit inside a terrain hole does not count (the ray goes on into the hole; the building's
    // own geometry stops it). InTerrainHole costs nothing until a hole-cutting model has been seen.
    float y00, y01, y10, y11;
#if !USE_SWIZZLED_ARRAYS
    if (!this_TerrainInRange(z, x) || !this_TerrainInRange(z + 1, x + 1))
    {
        y00 = y01 = y10 = y11 = -100;
    }
    else
    {
        y00 = GetData(x, z);
        y01 = GetData(x + 1, z);
        y10 = GetData(x, z + 1);
        y11 = GetData(x + 1, z + 1);
    }
#else
    if (!this_TerrainInRange(z, x) || !this_TerrainInRange(z + 1, x + 1))
        return false; // no bump outside landscape
    RawType y4[2][2];
    _data.GetFour(y4, x, z);
    y00 = RawToHeight(y4[0][0]);
    y01 = RawToHeight(y4[0][1]);
    y10 = RawToHeight(y4[1][0]);
    y11 = RawToHeight(y4[1][1]);
#endif

    float maxSurfY = floatMax(floatMax(y00, y01), floatMax(y10, y11));
    float minLineY = floatMin(beg.Y(), end.Y());
    if (minLineY > maxSurfY)
    {
        return false;
    }
    Vector3 normal1;
    Vector3 normal2;
    normal1.Init();
    normal2.Init();
    // triangle 00,01,10
    normal1[0] = (y01 - y00) * -_invTerrainGrid;
    normal1[1] = 1;
    normal1[2] = (y10 - y00) * -_invTerrainGrid;
    // triangle 01,10,11
    normal2[0] = (y11 - y10) * -_invTerrainGrid;
    normal2[1] = 1;
    normal2[2] = (y11 - y01) * -_invTerrainGrid;
    //
    Vector3 point((x + 1) * _terrainGrid, y01, z * _terrainGrid);
    Plane plane1(normal1, point);
    Plane plane2(normal2, point);

    const float inEps = _invTerrainGrid * 0.01;

    Vector3 direction = end - beg;
    float dist1 = plane1.Distance(beg);
    if (dist1 < 0)
    {
        float xIn = beg.X() * _invTerrainGrid - x; // relative 0..1 in square
        float zIn = beg.Z() * _invTerrainGrid - z;
        if (xIn <= 1 - zIn + inEps && !InTerrainHole(beg.X(), beg.Z(), nullptr, beg.Y()))
        {
            tRet = 0;
            return true;
        }
    }
    float dist2 = plane2.Distance(beg);
    if (dist2 < 0)
    {
        float xIn = beg.X() * _invTerrainGrid - x; // relative 0..1 in square
        float zIn = beg.Z() * _invTerrainGrid - z;
        if (xIn >= 1 - zIn - inEps && !InTerrainHole(beg.X(), beg.Z(), nullptr, beg.Y()))
        {
            tRet = 0;
            return true;
        }
    }

    float denom1 = -plane1.Normal() * direction;
    if (fabs(denom1) > 1e-10)
    // if( denom1>1e-10 )
    {
        float t = dist1 / denom1;
        if (t >= 0 && t <= 1)
        {
            Vector3 nPos = beg + t * direction;

            float xIn = nPos.X() * _invTerrainGrid - x; // relative 0..1 in square
            float zIn = nPos.Z() * _invTerrainGrid - z;
            if (xIn <= 1 - zIn + inEps && !InTerrainHole(nPos.X(), nPos.Z(), nullptr, nPos.Y()))
            {
                tRet = t;
                return true;
            }
        }
    }

    float denom2 = -plane2.Normal() * direction;
    if (denom2 > 1e-10)
    {
        float t = dist2 / denom2;
        if (t >= 0 && t <= 1)
        {
            Vector3 nPos = beg + t * direction;

            float xIn = nPos.X() * _invTerrainGrid - x; // relative 0..1 in square
            float zIn = nPos.Z() * _invTerrainGrid - z;
            if (xIn >= 1 - zIn - inEps && !InTerrainHole(nPos.X(), nPos.Z(), nullptr, nPos.Y()))
            {
                tRet = t;
                return true;
            }
        }
    }
    return false;
}

inline float FloatSign(float x)
{
    if (x >= 0)
    {
        return 1;
    }
    return -1;
}

float Landscape::IntersectWithGround(Vector3* ret, Vector3Par from, Vector3Par dir, float minDist, float maxDist) const
{
    float maxDist0 = maxDist * 1.1f;
    saturateMin(maxDist, ENGINE_CONFIG.horizontZ);
    Vector3 pos = from;

    Vector3 dNorm = dir.Normalized();
    float deltaX = dNorm.X();
    float deltaZ = dNorm.Z();

    int xInt = toIntFloor(pos.X() * _invTerrainGrid);
    int zInt = toIntFloor(pos.Z() * _invTerrainGrid);

    float invDeltaX = fabs(deltaX) < 1e-10 ? FloatSign(deltaX) * 1e10 : 1 / deltaX;
    float invDeltaZ = fabs(deltaZ) < 1e-10 ? FloatSign(deltaZ) * 1e10 : 1 / deltaZ;
    int ddx = deltaX >= 0 ? 1 : -1;
    int ddz = deltaZ >= 0 ? 1 : -1;
    float dnx = deltaX >= 0 ? _terrainGrid : 0;
    float dnz = deltaZ >= 0 ? _terrainGrid : 0;

    float tRest = maxDist;
    int maxIter = toInt(ENGINE_CONFIG.horizontZ * _invTerrainGrid * 15);
    while (tRest > 0)
    {
        if (--maxIter < 0)
        {
            LOG_DEBUG(Physics, "IntersectWithGround: Max iters failed (dist {:.1f})", maxDist);
            break;
        }
        Vector3 beg = pos;

        int xio = xInt, zio = zInt;
        float tx = (xInt * _terrainGrid + dnx - pos.X()) * invDeltaX;
        float tz = (zInt * _terrainGrid + dnz - pos.Z()) * invDeltaZ;
        // Clamp to 0: when direction component is near-zero, floating-point
        // imprecision in (gridEdge - pos) * hugeInvDelta can produce small negatives
        if (tx < 0)
            tx = 0;
        if (tz < 0)
            tz = 0;
        if (tx <= tz)
        {
            saturateMin(tx, tRest);
            xInt += ddx;
            tRest -= tx;
            pos += dNorm * tx;
        }
        else
        {
            saturateMin(tz, tRest);
            zInt += ddz;
            tRest -= tz;
            pos += dNorm * tz;
        }

        float t;
        bool col = CheckIntersection(beg, pos, xio, zio, t);
        if (col)
        {
            if (ret)
            {
                *ret = beg * (1 - t) + pos * t;
            }
            return t;
        }
    }
    if (ret)
    {
        *ret = from + dNorm * maxDist0;
    }
    return maxDist0;
}

float Landscape::IntersectWithGroundOrSea(Vector3* ret, bool& sea, Vector3Par from, Vector3Par dir, float minDist,
                                          float maxDist) const
{
    sea = false;
    float seaLevel = _seaLevelWave;
    float tSea = maxDist * 2;
    float denom = dir[1];
    float nom = seaLevel - from[1];
    if (nom > 0)
    {
        // already under sea
        if (ret)
        {
            *ret = from + minDist * dir;
        }
        sea = true;
        return minDist;
    }
    if (denom < -1e-6)
    {
        // check only when dir goes down
        tSea = nom / denom;

        if (tSea < minDist)
        {
            if (ret)
            {
                *ret = from + minDist * dir;
            }
            sea = true;
            return minDist;
        }
    }
    saturateMin(maxDist, tSea);

    float t = IntersectWithGround(ret, from, dir, minDist, maxDist);
    if (t > tSea)
    {
        if (ret)
        {
            *ret = from + dir * tSea;
        }
        sea = true;
        return tSea;
    }
    return t;
}

float Landscape::IntersectWithGroundOrSea(Vector3* ret, Vector3Par from, Vector3Par dir, float minDist,
                                          float maxDist) const
{
    bool sea;
    return IntersectWithGroundOrSea(ret, sea, from, dir, minDist, maxDist);
}

Vector3 Landscape::IntersectWithGround(Vector3Par from, Vector3Par dir, float minDist, float maxDist) const
{
    Vector3 ret;
    IntersectWithGround(&ret, from, dir, minDist, maxDist);
    return ret;
}

Vector3 Landscape::IntersectWithGroundOrSea(Vector3Par from, Vector3Par dir, float minDist, float maxDist) const
{
    Vector3 ret;
    IntersectWithGroundOrSea(&ret, from, dir, minDist, maxDist);
    return ret;
}

Object* Landscape::PreviewFire(const Object* ignore, Vector3Par from, Vector3Par speed, Vector3 accel,
                               float timeToLive) const
{
    // Note: implement trajectory preview
    return nullptr;
}

CollisionBuffer::CollisionBuffer()
{
    static StaticStorage<CollisionInfo> storage;
    SetStorage(storage.Init(128));
}

CollisionBuffer::~CollisionBuffer() = default;

VehicleCollisionBuffer::VehicleCollisionBuffer()
{
    static StaticStorage<VehicleCollision> storage;
    SetStorage(storage.Init(128));
}

VehicleCollisionBuffer::~VehicleCollisionBuffer() = default;

GroundCollisionBuffer::GroundCollisionBuffer()
{
    static StaticStorage<UndergroundInfo> storage;
    SetStorage(storage.Init(512));
}

GroundCollisionBuffer::~GroundCollisionBuffer() = default;
