// SPDX-License-Identifier: GPL-3.0-or-later
// IR decoy flares - see Decoys.hpp. The design and the seduction odds are the VBS1R fork's (Decoys.cpp, GPLv3).

#include <Poseidon/World/Entities/Weapons/Decoys.hpp>

#include <Poseidon/AI/EntityAI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/VehicleSmoke.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/ScriptLight.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>

#include <cmath>
#include <memory>
#include <vector>

namespace Poseidon
{
namespace
{
using namespace Countermeasures;

struct Flare
{
    int uid = 0;
    Vector3 pos = VZero, vel = VZero;
    float age = 0, life = 4.0f;
    OLink<Object> light;
    std::unique_ptr<CloudletSource> trail;
    bool trailReady = false;
};

struct Pending
{
    OLink<EntityAI> owner;
    Decoys::Mount mount;
    float t = 0;
    int index = 0;
    int seed = 0;
};

std::vector<std::unique_ptr<Flare>> s_flares;
std::vector<Pending> s_pending;
int s_uid = 1;

Vector3 NormOr(Vector3Par v, Vector3Par def)
{
    const float l2 = v.SquareSize();
    return l2 > 1e-12f ? v * (1.0f / std::sqrt(l2)) : def;
}

float AngleDeg(Vector3Par a, Vector3Par b)
{
    float c = a.CosAngle(b);
    c = c < -1.0f ? -1.0f : (c > 1.0f ? 1.0f : c);
    return std::acos(c) * (180.0f / kPi);
}

void Eject(EntityAI* owner, const Decoys::Mount& mount, int index, int seed)
{
    if (!owner)
        return;
    unsigned r = FlareStreamSeed(seed, index);
    const bool right = FlareOnRight(index);
    const int side = right ? 1 : 0;
    Vector3 dir = NormOr(mount.dir[side], Vector3(right ? 1.0f : -1.0f, -0.7f, -0.25f));
    const float jx = SeedRandom(r) - 0.5f, jy = SeedRandom(r) - 0.5f, jz = SeedRandom(r) - 0.5f;
    dir = NormOr(dir + Vector3(jx, jy, jz) * 0.35f, dir);
    auto f = std::make_unique<Flare>();
    f->uid = s_uid++;
    f->pos = owner->PositionModelToWorld(mount.pos[side]);
    f->vel = owner->ObjectSpeed() + owner->DirectionModelToWorld(dir) * FlareEjectSpeed(SeedRandom(r));
    f->life = 3.6f + 1.0f * SeedRandom(r);
    f->light = CreateScriptLight(f->pos);
    if (ScriptLight* l = dyn_cast<ScriptLight>(f->light.GetLink()))
    {
        // a magnesium / PTFE point: white, hot, bright for its first second
        l->SetColor(Color(3.0f, 2.7f, 2.1f, 1.0f));
        l->SetBrightness(0.5f);
    }
    s_flares.push_back(std::move(f));
}

const Flare* FlareByUid(int uid)
{
    for (const auto& f : s_flares)
        if (f->uid == uid)
            return f.get();
    return nullptr;
}
} // namespace

namespace Decoys
{
void Release(EntityAI* owner, const Mount& mount, int count, float interval, int seed)
{
    if (!owner || count <= 0)
        return;
    count = count > 24 ? 24 : count;
    for (int i = 0; i < count; i++)
    {
        Pending p;
        p.owner = owner;
        p.mount = mount;
        p.t = float(i) * interval;
        p.index = i;
        p.seed = seed;
        s_pending.push_back(p);
    }
    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "flares: {} drops {} every {:.2f} s (seed {})", (const char*)owner->GetDebugName(), count,
                 interval, seed);
}

void Simulate(float deltaT)
{
    if (deltaT <= 0)
        return;
    for (size_t i = 0; i < s_pending.size();)
    {
        s_pending[i].t -= deltaT;
        if (s_pending[i].t <= 0)
        {
            Eject(s_pending[i].owner.GetLink(), s_pending[i].mount, s_pending[i].index, s_pending[i].seed);
            s_pending.erase(s_pending.begin() + i);
        }
        else
            i++;
    }
    if (s_flares.empty())
        return;
    const Vector3 wind = GLandscape ? GLandscape->GetWind() : VZero;
    for (size_t i = 0; i < s_flares.size();)
    {
        Flare& f = *s_flares[i];
        f.age += deltaT;
        // a dense pellet: heavy drag, falling
        const Vector3 u = f.vel - wind;
        f.vel += (u * (-0.03f * u.Size()) - Vector3(0, G_CONST, 0)) * deltaT;
        const Vector3 prev = f.pos;
        f.pos += f.vel * deltaT;
        const float g = GLandscape ? GLandscape->SurfaceYAboveWater(f.pos.X(), f.pos.Z()) : -1e9f;
        if (f.pos.Y() < g + 0.2f)
        {
            f.pos[1] = g + 0.2f;
            f.vel = VZero;
        }
        if (f.age > f.life)
        {
            if (f.light)
                DeleteScriptLight(f.light.GetLink());
            s_flares.erase(s_flares.begin() + i);
            continue;
        }
        const float k = FlareBrightness(f.age, f.life);
        if (ScriptLight* l = f.light ? dyn_cast<ScriptLight>(f.light.GetLink()) : nullptr)
        {
            l->MoveTo(f.pos);
            l->SetBrightness(0.08f + 0.5f * k);
        }
        // the white smoke trail
        if (!f.trail && GLOB_SCENE)
        {
            f.trail = std::make_unique<CloudletSource>(GLOB_SCENE->Preloaded(CloudletBasic), 0.05f);
            if (const ParamEntry* cls = Pars.FindEntry("CfgCloudlets"))
                if (const ParamEntry* m = cls->FindEntry("CloudletsMissile"); m && m->IsClass())
                    f.trail->Load(*m);
            f.trail->SetColor(Color(0.92f, 0.92f, 0.92f, 1.0f));
            f.trail->SetSize(0.9f);
        }
        if (f.trail)
        {
            Vector3 cs = f.vel * 0.05f;
            f.trail->Simulate(f.pos, cs, deltaT);
        }
        (void)prev;
        i++;
    }
}

Verdict Guidance(const AmmoType* ammo, Object* target, Vector3Par missilePos, float flightTime, SeekerMemory& memory,
                 Vector3& aim)
{
    if (s_flares.empty() && memory.taken < 0)
        return Verdict::NotDecoyed;
    if (memory.taken < 0)
    {
        if (!target)
            return Verdict::NotDecoyed;
        const Vector3 toT = target->AimingPosition() - missilePos;
        const float rT = toT.Size();
        float resist = 0.5f, cone = 25.0f;
        if (ammo)
        {
            if (const ParamEntry* e = ammo->ParClass().FindEntry("opFlareResist"))
                resist = (float)*e;
            if (const ParamEntry* e = ammo->ParClass().FindEntry("opSeekerCone"))
                cone = (float)*e;
        }
        // a big, hot signature outshines a flare: a jet's pair of engines more than a helicopter's one
        const float signature = 1.0f;
        for (const auto& fp : s_flares)
        {
            const Flare& f = *fp;
            if (!FlareSeeable(f.age, f.life) || memory.Judged(f.uid))
                continue;
            const Vector3 toF = f.pos - missilePos;
            const float off = AngleDeg(toF, toT);
            if (off > cone)
                continue; // outside the seeker's view
            memory.Judge(f.uid);
            const float chance = DecoyChance(resist, off, cone, flightTime, rT, signature);
            const float roll = GRandGen.RandomValue();
            if (VehicleSmokeLogEnabled())
                LOG_INFO(World, "flares: a missile sees flare #{} {:.1f} deg off its target at {:.0f} m, t {:.1f}: "
                                "chance {:.2f} roll {:.2f}{}",
                         f.uid, off, rT, flightTime, chance, roll, roll < chance ? " - DECOYED" : "");
            if (roll < chance)
            {
                memory.taken = f.uid;
                break;
            }
        }
        if (memory.taken < 0)
            return Verdict::NotDecoyed;
    }
    const Flare* f = FlareByUid(memory.taken);
    if (!f || !FlareSeeable(f->age, f->life + 0.6f))
        return Verdict::Blind; // burnt out: the seeker has nothing
    aim = f->pos;
    return Verdict::Seduced;
}

int Count()
{
    return int(s_flares.size());
}

Vector3 Position(int i)
{
    return i >= 0 && i < int(s_flares.size()) ? s_flares[i]->pos : VZero;
}

void Clear()
{
    for (auto& f : s_flares)
        if (f->light)
            DeleteScriptLight(f->light.GetLink());
    s_flares.clear();
    s_pending.clear();
}
} // namespace Decoys
} // namespace Poseidon
