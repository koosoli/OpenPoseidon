// SPDX-License-Identifier: GPL-3.0-or-later
// FOREST-DESTRUCT: the trees inside a forest block fall one by one (see ForestTreeDestruct.hpp).

#include <Poseidon/World/Scene/ForestTreeDestruct.hpp>

#include <Poseidon/Core/Application.hpp>
#include <Poseidon/World/Scene/ObjectClasses.hpp>
#include <Poseidon/World/Effects/ImpactDebris.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <unordered_map>

namespace Poseidon
{
namespace ForestDestruct
{
namespace
{
struct ShapeEntry
{
    // The shape is NOT pinned: a Ref here outlived the renderer at exit (the static table is destroyed after
    // it, and the shape's vertex buffers then called into a dead wgpu_renderer). A shape freed and another
    // allocated at the same address is caught by its name and component count; a reload of the same file
    // gives the same table anyway.
    std::string name;
    int components = -1;
    std::unique_ptr<ShapeTrees> trees;
};
std::unordered_map<const LODShape*, ShapeEntry>& ShapeTable()
{
    static std::unordered_map<const LODShape*, ShapeEntry> table;
    return table;
}
std::vector<ForestPlain*>& FallingBlocks()
{
    static std::vector<ForestPlain*> blocks;
    return blocks;
}
Stats& MutableStats()
{
    static Stats stats;
    return stats;
}

// component -> nearest trunk within `reach` (xz), -1 = not a trunk
std::vector<int16_t> MapComponents(const ConvexComponents* cc, const ShapeTrees& st, float reach)
{
    std::vector<int16_t> out;
    if (!cc)
        return out;
    out.resize(cc->Size(), -1);
    for (int i = 0; i < cc->Size(); ++i)
    {
        const ConvexComponent& c = *cc->Get(i);
        const Vector3 mn = c.Min(), mx = c.Max();
        // a component much wider than a trunk (a block-sized view box) belongs to no tree
        if (mx.X() - mn.X() > 4.0f || mx.Z() - mn.Z() > 4.0f)
            continue;
        out[i] = static_cast<int16_t>(NearestTrunk(st, 0.5f * (mn.X() + mx.X()), 0.5f * (mn.Z() + mx.Z()), reach));
    }
    return out;
}
} // namespace

bool Enabled()
{
    static const bool on = [] {
        const char* v = std::getenv("OP_FOREST_DESTRUCT");
        return !(v && v[0] == '0');
    }();
    return on;
}

bool TreeFallEnabled()
{
    static const bool on = [] {
        const char* v = std::getenv("OP_TREE_FALL");
        return !(v && v[0] == '0');
    }();
    return on;
}

const ShapeTrees* TreesOf(LODShape* shape)
{
    if (!shape)
        return nullptr;
    auto& table = ShapeTable();
    const int geom = shape->FindGeometryLevel();
    const ConvexComponents* gcc = geom >= 0 ? shape->GetConvexComponents(geom) : nullptr;
    const int components = gcc ? gcc->Size() : -1;
    if (auto it = table.find(shape); it != table.end())
    {
        if (it->second.components == components && it->second.name == static_cast<const char*>(shape->Name()))
            return it->second.trees.get();
        table.erase(it);
    }
    ShapeEntry entry;
    entry.name = static_cast<const char*>(shape->Name());
    entry.components = components;
    if (gcc && gcc->Size() >= 8 && gcc->Size() < 32000)
    {
        auto st = std::make_unique<ShapeTrees>();
        st->geomLevel = geom;
        int trunkSized = 0;
        for (int i = 0; i < gcc->Size(); ++i)
        {
            const ConvexComponent& c = *gcc->Get(i);
            const Vector3 mn = c.Min(), mx = c.Max();
            Trunk t;
            t.x = 0.5f * (mn.X() + mx.X());
            t.z = 0.5f * (mn.Z() + mx.Z());
            t.y0 = mn.Y();
            t.y1 = mx.Y();
            t.r = std::max(0.15f, 0.5f * std::max(mx.X() - mn.X(), mx.Z() - mn.Z()));
            if (t.r < 1.5f)
                ++trunkSized;
            st->trunks.push_back(t);
        }
        // a forest whose Geometry is trunks (pruchozi blocks), not a few walls or one box
        if (trunkSized * 10 >= static_cast<int>(st->trunks.size()) * 8)
        {
            st->fireLevel = shape->FindFireGeometryLevel();
            st->viewLevel = shape->FindViewGeometryLevel();
            if (st->fireLevel >= 0)
                st->fireTree = MapComponents(shape->GetConvexComponents(st->fireLevel), *st, 1.5f);
            if (st->viewLevel >= 0)
                st->viewTree = MapComponents(shape->GetConvexComponents(st->viewLevel), *st, 1.5f);
            LOG_INFO(Graphics, "FOREST-DESTRUCT {}: {} trees, fire components {} ({} trunks), view components {}",
                     shape->Name(), st->trunks.size(), st->fireTree.size(),
                     std::count_if(st->fireTree.begin(), st->fireTree.end(), [](int16_t t) { return t >= 0; }),
                     st->viewTree.size());
            entry.trees = std::move(st);
        }
    }
    const ShapeTrees* result = entry.trees.get();
    table.emplace(shape, std::move(entry));
    return result;
}

int NearestTrunk(const ShapeTrees& st, float x, float z, float reach)
{
    int best = -1;
    float bestD2 = reach * reach;
    for (size_t i = 0; i < st.trunks.size(); ++i)
    {
        const float dx = st.trunks[i].x - x, dz = st.trunks[i].z - z;
        const float d2 = dx * dx + dz * dz;
        if (d2 < bestD2)
        {
            bestD2 = d2;
            best = static_cast<int>(i);
        }
    }
    return best;
}

float TreeMass()
{
    static const float mass = [] {
        const char* v = std::getenv("OP_FOREST_TREE_MASS");
        const float m = v ? static_cast<float>(std::atof(v)) : 0.0f;
        return m > 10.0f ? m : 3000.0f;
    }();
    return mass;
}

bool VehicleContact(Object* obj, EntityAI* vehicle, Vector3Par contactModel, float vehMass, float dSpeed)
{
    if (!obj || !obj->TakesPartDamage())
        return false;
    const float dammage = dSpeed * obj->GetInvArmor() * (vehMass / TreeMass()) * 0.2f;
    if (dammage > 0.01f)
        obj->LocalDammage(nullptr, vehicle, contactModel, dammage, -100.0f); // direct: the struck trunk
    return true;
}

void StartFalling(ForestPlain* block)
{
    auto& blocks = FallingBlocks();
    if (std::find(blocks.begin(), blocks.end(), block) == blocks.end())
        blocks.push_back(block);
}

void Forget(ForestPlain* block)
{
    auto& blocks = FallingBlocks();
    blocks.erase(std::remove(blocks.begin(), blocks.end(), block), blocks.end());
}

void Simulate(float deltaT)
{
    auto& blocks = FallingBlocks();
    MutableStats().fallingBlocks = static_cast<int>(blocks.size());
    if (blocks.empty() || deltaT <= 0.0f)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    for (size_t i = 0; i < blocks.size();)
    {
        if (!blocks[i]->SimulateTreeFalls(deltaT))
        {
            blocks[i] = blocks.back();
            blocks.pop_back();
            continue;
        }
        ++i;
    }
    Stats& st = MutableStats();
    st.simMicros += std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    st.simFrames++;
}

Stats GetStats()
{
    return MutableStats();
}
void CountFelled()
{
    ++MutableStats().felled;
}
void CountDamagedBlock(int delta)
{
    MutableStats().damagedBlocks += delta;
}
} // namespace ForestDestruct

using namespace ForestDestruct;

namespace
{
// same falloff as Object::DoDammage (Dammage.cpp CalcDammage)
inline float FalloffDammage(float distance2, float valRange2)
{
    return distance2 <= valRange2 ? 1.0f : Square(valRange2) / Square(distance2);
}

uint8_t YawByte(float dx, float dz, int tree)
{
    if (dx * dx + dz * dz < 1e-4f)
    {
        // straight on the trunk axis: a fixed direction per tree (the same on every machine)
        return static_cast<uint8_t>((tree * 97u + 31u) & 255u);
    }
    float a = std::atan2(dx, dz); // -pi..pi
    if (a < 0)
        a += 2.0f * H_PI;
    return static_cast<uint8_t>(static_cast<int>(a * (256.0f / (2.0f * H_PI)) + 0.5f) & 255);
}
} // namespace

namespace
{
// the stock tree's crack (CfgDestroy >> TreeHit, Object::Destroy), at a place, softer / lower for a landing
void PlayTreeSound(Vector3Par at, float volumeK, float freqK)
{
    if (!GSoundScene)
        return;
    const ParamEntry& par = Pars >> "CfgDestroy" >> "TreeHit";
    SoundPars soundPars;
    GetValue(soundPars, par >> "sound");
    if (soundPars.name.GetLength() <= 0)
        return;
    if (IWave* sound = GSoundScene->OpenAndPlayOnce(soundPars.name, at, VZero))
    {
        sound->SetVolume(soundPars.vol * volumeK, soundPars.freq * freqK);
        GSoundScene->SimulateSpeedOfSound(sound);
        GSoundScene->AddSound(sound);
    }
}
} // namespace

// TREE-FALL: the plan, the body and the stepping of one felled tree (they need the block's private state)
struct ForestTreeAccess
{
    static float SlopeAlong(const ForestPlain& block, const Trunk& t, float yaw, float length)
    {
        if (!GLandscape)
            return 0.0f;
        Vector3 d = block.DirectionModelToWorld(Vector3(std::sin(yaw), 0.0f, std::cos(yaw)));
        d[1] = 0.0f;
        if (d.SquareSize() < 1e-6f)
            return 0.0f;
        d.Normalize();
        const Vector3 base = block.PositionModelToWorld(Vector3(t.x, t.y0, t.z));
        const float y0 = GLandscape->SurfaceY(base.X(), base.Z());
        const float yN = GLandscape->SurfaceY(base.X() + d.X() * 0.15f * length, base.Z() + d.Z() * 0.15f * length);
        const float yE = GLandscape->SurfaceY(base.X() + d.X() * length, base.Z() + d.Z() * length);
        return TreeFallMath::SlopeOf(y0, yN, yE, length);
    }

    static void MakeBody(ForestPlain& block, int tree, const ShapeTrees& st, const TreeFallMath::PlanBytes& bytes,
                         bool settleNow)
    {
        ForestTreeState& ts = *block._trees;
        if (ts.bodies.size() != st.trunks.size())
            ts.bodies.assign(st.trunks.size(), ForestTreeBody());
        const Trunk& t = st.trunks[tree];
        ForestTreeBody& tb = ts.bodies[tree];
        tb.height = std::max(t.y1 - t.y0, 1.0f);
        tb.bytes = bytes;
        const TreeFallMath::Plan plan = TreeFallMath::FromBytes(bytes, tb.height);
        const float length = std::max(tb.height - plan.breakHeight, 0.5f);
        const float slope = SlopeAlong(block, t, plan.yaw, length);
        tb.params = TreeFallMath::ParamsFor(plan, tb.height, t.r, slope);
        tb.body = settleNow ? TreeFallMath::SettleNow(tb.params) : TreeFallMath::Start(tb.params);
        tb.acc = 0.0f;
        if (!settleNow && tb.params.breakHeight > 0.0f)
        {
            // the trunk splinters at the break: a spray of wood off the stump, up and away from the fall
            ImpactDebris::Burst b;
            b.pos = block.PositionModelToWorld(Vector3(t.x, t.y0 + tb.params.breakHeight, t.z));
            b.normal = Vector3(0.0f, 1.0f, 0.0f);
            b.dir = Vector3(0.0f, 1.0f, 0.0f);
            b.pieces = 18.0f;
            b.speed = 4.5f;
            b.spread = 1.0f;
            b.color[0] = 0.42f;
            b.color[1] = 0.30f;
            b.color[2] = 0.18f;
            b.maxPiece = 0.09f;
            b.elongation = 4.0f;
            b.fracture = true;
            ImpactDebris::Report(b);
        }
    }

    static void StartBody(ForestPlain& block, int tree, const ShapeTrees& st, Vector3Par from, bool direct, float range)
    {
        const Trunk& t = st.trunks[tree];
        TreeFallMath::HitInfo h;
        h.hitHeight = from.Y() - t.y0;
        h.treeHeight = std::max(t.y1 - t.y0, 1.0f);
        h.trunkRadius = t.r;
        h.direct = direct;
        h.range = range;
        h.distance = std::sqrt(Square(t.x - from.X()) + Square(t.z - from.Z()));
        h.awayX = t.x - from.X();
        h.awayZ = t.z - from.Z();
        const Vector3 pos = block.Position();
        h.seed = TreeFallMath::SeedOf(static_cast<uint32_t>(tree) ^
                                      (static_cast<uint32_t>(static_cast<int32_t>(std::floor(pos.X()))) * 73856093u) ^
                                      (static_cast<uint32_t>(static_cast<int32_t>(std::floor(pos.Z()))) * 19349663u));
        const TreeFallMath::Plan plan = TreeFallMath::MakePlan(h);
        const TreeFallMath::PlanBytes bytes = TreeFallMath::Quantise(plan, h.treeHeight);
        block._trees->yaw[tree] = bytes.yawByte;
        MakeBody(block, tree, st, bytes, false);
    }

    /// Advance the trees' bodies; true while any still moves
    static bool StepBodies(ForestPlain& block, float deltaT)
    {
        ForestTreeState& ts = *block._trees;
        const ShapeTrees* st = ts.trees;
        for (size_t i = 0; i < ts.bodies.size() && i < ts.phase.size(); ++i)
        {
            uint8_t& p = ts.phase[i];
            ForestTreeBody& tb = ts.bodies[i];
            if (p == 0 || p == 255 || tb.height <= 0.0f)
                continue;
            tb.acc = std::min(tb.acc + deltaT, 0.1f);
            while (tb.acc >= TreeFallMath::FixedStep && !tb.body.settled)
            {
                tb.acc -= TreeFallMath::FixedStep;
                const TreeFallMath::StepEvents ev = TreeFallMath::Step(tb.body, tb.params, TreeFallMath::FixedStep);
                if (ev.impact && st && ev.impactSpeed > 1.0f)
                {
                    // the crown meets the ground: a thud where the top ends
                    const Trunk& t = st->trunks[i];
                    const TreeFallMath::Plan plan = TreeFallMath::FromBytes(tb.bytes, tb.height);
                    const Vector3 tip = block.PositionModelToWorld(
                        Vector3(t.x + std::sin(plan.yaw) * tb.params.length, t.y0, t.z + std::cos(plan.yaw) * tb.params.length));
                    PlayTreeSound(tip, std::min(0.25f + 0.1f * ev.impactSpeed, 0.9f), 0.8f);
                    // the crown breaks on the ground: twigs and leaves thrown up, a puff of dust
                    ImpactDebris::Burst b;
                    b.pos = tip;
                    b.normal = Vector3(0.0f, 1.0f, 0.0f);
                    b.dir = Vector3(0.0f, 1.0f, 0.0f);
                    b.pieces = static_cast<float>(TreeFallMath::LandingPuffs(ev.impactSpeed)) * 3.0f;
                    b.speed = 2.0f + 0.4f * std::min(ev.impactSpeed, 8.0f);
                    b.spread = 0.9f;
                    b.color[0] = 0.22f;
                    b.color[1] = 0.30f;
                    b.color[2] = 0.10f;
                    b.maxPiece = 0.05f;
                    b.dust = std::min(0.5f * ev.impactSpeed, 3.0f);
                    b.ground = true;
                    ImpactDebris::Report(b);
                }
            }
            if (tb.body.settled)
            {
                p = 255;
                ts.falling--;
            }
            if (GEngine)
                GEngine->SceneObjectPartTreeChanged(&block, static_cast<int>(i));
        }
        return ts.falling > 0;
    }
};

ForestPlain::~ForestPlain()
{
    if (_trees)
    {
        ForestDestruct::Forget(this);
        ForestDestruct::CountDamagedBlock(-1);
    }
}

bool ForestPlain::TakesPartDamage() const
{
    return ForestDestruct::Enabled() && ForestDestruct::TreesOf(_shape) != nullptr;
}

bool ForestPlain::ComponentRemoved(int level, int component) const
{
    if (!_trees)
        return false;
    const ShapeTrees* st = _trees->trees; // cached: this runs per component in collision loops
    if (!st || component < 0)
        return false;
    int tree = -1;
    if (level == st->geomLevel)
        tree = component;
    else if (level == st->fireLevel && component < static_cast<int>(st->fireTree.size()))
        tree = st->fireTree[component];
    else if (level == st->viewLevel && component < static_cast<int>(st->viewTree.size()))
        tree = st->viewTree[component];
    return tree >= 0 && tree < static_cast<int>(_trees->phase.size()) && _trees->phase[tree] > 0;
}

int ForestPlain::PartTreeAt(Vector3Par baseModel) const
{
    const ShapeTrees* st = _trees ? _trees->trees : nullptr;
    return st ? NearestTrunk(*st, baseModel.X(), baseModel.Z(), 1.5f) : -1;
}

bool ForestPlain::PartTreeFall(int tree, Vector3& axis, float& angle) const
{
    if (!_trees || tree < 0 || tree >= static_cast<int>(_trees->phase.size()) || _trees->phase[tree] == 0)
        return false;
    const float u = _trees->phase[tree] * (1.0f / 255.0f);
    angle = FallAngle * u * u; // accelerating, as a tree falls
    const float a = _trees->yaw[tree] * (2.0f * H_PI / 256.0f);
    Vector3 d = DirectionModelToWorld(Vector3(std::sin(a), 0.0f, std::cos(a)));
    d[1] = 0.0f;
    if (d.SquareSize() < 1e-6f)
        d = Vector3(0, 0, 1);
    d.Normalize();
    axis = Vector3(d.Z(), 0.0f, -d.X()); // up x d: turning about it tips the top toward d
    return true;
}

bool ForestPlain::PartTreePose(int tree, PartTreePoseData& pose) const
{
    if (!_trees || tree < 0 || tree >= static_cast<int>(_trees->phase.size()) || _trees->phase[tree] == 0 ||
        tree >= static_cast<int>(_trees->bodies.size()) || _trees->bodies[tree].height <= 0.0f)
        return false;
    const ForestTreeBody& tb = _trees->bodies[tree];
    const TreeFallMath::Plan plan = TreeFallMath::FromBytes(tb.bytes, tb.height);
    const TreeFallMath::Pose p = TreeFallMath::Evaluate(tb.body, tb.params);
    Vector3 d = DirectionModelToWorld(Vector3(std::sin(plan.yaw), 0.0f, std::cos(plan.yaw)));
    d[1] = 0.0f;
    if (d.SquareSize() < 1e-6f)
        d = Vector3(0, 0, 1);
    d.Normalize();
    pose.dirX = d.X();
    pose.dirZ = d.Z();
    pose.tilt = p.tilt;
    pose.roll = p.roll;
    pose.hingeHeight = p.hingeHeight;
    pose.slideBack = p.slideBack;
    pose.cutHeight = tb.params.breakHeight;
    pose.jagPhase = static_cast<float>(tb.bytes.spinByte) * 0.0245f;
    pose.settled = tb.body.settled;
    return true;
}

void ForestPlain::DoDammage(EntityAI* owner, Vector3Par pos, float val, float valRange, RString ammo)
{
    const ShapeTrees* st = TakesPartDamage() ? TreesOf(_shape) : nullptr;
    if (!st)
    {
        base::DoDammage(owner, pos, val, valRange, ammo);
        return;
    }
    if (!(val > 0.0f) || !std::isfinite(val))
        return;
    saturateMin(val, 2000.0f);
    const int n = static_cast<int>(st->trunks.size());
    auto ensure = [&]() {
        if (!_trees)
        {
            _trees = std::make_unique<ForestTreeState>();
            _trees->trees = st;
            _trees->damage.assign(n, 0.0f);
            _trees->phase.assign(n, 0);
            _trees->yaw.assign(n, 0);
            ForestDestruct::CountDamagedBlock(1);
        }
    };
    bool started = false;
    auto hitTree = [&](int i, float d, Vector3Par from, bool direct, float range) {
        if (d <= 1e-3f || _trees && _trees->phase[i] > 0)
            return;
        ensure();
        _trees->damage[i] += d;
        if (_trees->damage[i] >= 1.0f)
        {
            _trees->damage[i] = 1.0f;
            _trees->phase[i] = 1;
            _trees->yaw[i] = YawByte(st->trunks[i].x - from.X(), st->trunks[i].z - from.Z(), i);
            if (ForestDestruct::TreeFallEnabled())
                ForestTreeAccess::StartBody(*this, i, *st, from, direct, range);
            _trees->falling++;
            _partsRemoved = true;
            started = true;
            ForestDestruct::CountFelled();
            if (GSoundScene && GLandscape)
            {
                // the stock tree's crack (CfgDestroy >> TreeHit, Object::Destroy)
                const ParamEntry& par = Pars >> "CfgDestroy" >> "TreeHit";
                SoundPars soundPars;
                GetValue(soundPars, par >> "sound");
                if (soundPars.name.GetLength() > 0)
                {
                    const Vector3 at = PositionModelToWorld(Vector3(st->trunks[i].x, st->trunks[i].y0 + 1.0f, st->trunks[i].z));
                    if (IWave* sound = GSoundScene->OpenAndPlayOnce(soundPars.name, at, VZero))
                    {
                        sound->SetVolume(soundPars.vol, soundPars.freq);
                        GSoundScene->SimulateSpeedOfSound(sound);
                        GSoundScene->AddSound(sound);
                    }
                }
            }
        }
    };
    // the point of a trunk nearest to `pos`, and the tree's "geometry sphere" (as a stock tree's)
    auto trunkPoint = [&](const Trunk& t) {
        return Vector3(t.x, std::clamp(pos.Y(), t.y0, std::max(t.y0, t.y1)), t.z);
    };
    auto treeRadius = [](const Trunk& t) { return std::clamp(0.5f * (t.y1 - t.y0), 1.0f, 6.0f); };

    if (valRange < 0.0f)
    {
        // direct hit (a bullet, a shell, a vehicle's contact): the trunk it struck
        const float range = -valRange;
        int best = -1;
        float bestD = 1e9f;
        for (int i = 0; i < n; ++i)
        {
            const float d = trunkPoint(st->trunks[i]).Distance(pos) - st->trunks[i].r;
            if (d < bestD)
            {
                bestD = d;
                best = i;
            }
        }
        if (best >= 0 && bestD < 1.0f)
        {
            const float objRadius = treeRadius(st->trunks[best]);
            hitTree(best, val * Square(std::min(range, objRadius) / objRadius), pos, true, 0.0f);
        }
    }
    else
    {
        // explosion: every trunk in reach, with Object::DoDammage's min/mid/max average
        const float valRange2 = Square(valRange);
        for (int i = 0; i < n; ++i)
        {
            const Trunk& t = st->trunks[i];
            const float objRadius = treeRadius(t);
            const float dist = trunkPoint(t).Distance(pos);
            const float minDist = std::max(dist - objRadius, 0.0f);
            if (FalloffDammage(Square(minDist), valRange2) * val <= 1e-3f)
                continue;
            const float avg = (FalloffDammage(Square(minDist), valRange2) + FalloffDammage(Square(dist), valRange2) +
                               FalloffDammage(Square(dist + objRadius), valRange2)) *
                              (0.33f * val);
            hitTree(i, avg, pos, false, valRange);
        }
    }
    if (started)
        ForestDestruct::StartFalling(this);
}

bool ForestPlain::SimulateTreeFalls(float deltaT)
{
    if (!_trees || _trees->falling <= 0)
        return false;
    if (!_trees->bodies.empty())
        ForestTreeAccess::StepBodies(*this, deltaT);
    const int step = std::max(1, static_cast<int>(deltaT * (255.0f / FallSeconds) + 0.5f));
    for (size_t i = 0; i < _trees->phase.size(); ++i)
    {
        uint8_t& p = _trees->phase[i];
        if (p == 0 || p == 255)
            continue;
        if (i < _trees->bodies.size() && _trees->bodies[i].height > 0.0f)
            continue; // a simulated body, stepped above
        p = static_cast<uint8_t>(std::min(255, p + step));
        if (p == 255)
            _trees->falling--;
        if (GEngine)
            GEngine->SceneObjectPartTreeChanged(this, static_cast<int>(i));
    }
    return _trees->falling > 0;
}

int ForestPlain::FallenTrees() const
{
    if (!_trees)
        return 0;
    return static_cast<int>(std::count_if(_trees->phase.begin(), _trees->phase.end(), [](uint8_t p) { return p > 0; }));
}

bool ForestPlain::MustBeSaved() const
{
    if (_trees)
        return true;
    return base::MustBeSaved();
}

LSError ForestPlain::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    // FOREST-DESTRUCT: "forestTrees" = one entry per damaged tree, "<index> <damage> <phase> <yaw>". A falling
    // tree is saved as down (its fall is no state worth keeping).
    if (ar.IsSaving())
    {
        if (_trees)
        {
            RString text;
            std::string s;
            char buf[64];
            for (size_t i = 0; i < _trees->damage.size(); ++i)
            {
                if (_trees->damage[i] <= 0.0f && _trees->phase[i] == 0)
                    continue;
                // TREE-FALL: the plan's bytes follow (break, spin, push); an old reader stops after four numbers
                const bool body = i < _trees->bodies.size() && _trees->bodies[i].height > 0.0f;
                const TreeFallMath::PlanBytes pb = body ? _trees->bodies[i].bytes : TreeFallMath::PlanBytes();
                std::snprintf(buf, sizeof(buf), "%s%d %.4f %d %d %d %d %d", s.empty() ? "" : ";", static_cast<int>(i),
                              _trees->damage[i], _trees->phase[i] ? 255 : 0, _trees->yaw[i], body ? pb.breakByte : 0,
                              body ? pb.spinByte : 128, body ? pb.pushByte : 40);
                s += buf;
            }
            text = s.c_str();
            PARAM_CHECK(ar.Serialize("forestTrees", text, 1))
        }
        return LSOK;
    }
    // Landscape::Serialize hands static objects over in the SECOND pass, where ParamArchive reads nothing;
    // read this entry in the first.
    const ParamArchive::Pass pass = ar.GetPass();
    ar.FirstPass();
    RString text;
    const LSError err = ar.Serialize("forestTrees", text, 1);
    if (pass != ParamArchive::PassFirst)
        ar.SecondPass();
    if (err != LSOK || text.GetLength() == 0)
        return LSOK; // nothing saved for this block (an old save or an intact block)
    const ShapeTrees* st = TreesOf(_shape);
    if (!st)
        return LSOK;
    const int n = static_cast<int>(st->trunks.size());
    if (!_trees)
    {
        _trees = std::make_unique<ForestTreeState>();
        _trees->trees = st;
        _trees->damage.assign(n, 0.0f);
        _trees->phase.assign(n, 0);
        _trees->yaw.assign(n, 0);
        ForestDestruct::CountDamagedBlock(1);
    }
    const char* p = text;
    while (p && *p)
    {
        int index = -1, phase = 0, yaw = 0, brk = 0, spin = 128, push = 40;
        float damage = 0.0f;
        const int got = std::sscanf(p, "%d %f %d %d %d %d %d", &index, &damage, &phase, &yaw, &brk, &spin, &push);
        if (got >= 4 && index >= 0 && index < n)
        {
            _trees->damage[index] = damage;
            _trees->phase[index] = phase ? 255 : 0;
            _trees->yaw[index] = static_cast<uint8_t>(yaw & 255);
            if (phase)
            {
                _partsRemoved = true;
                if (ForestDestruct::TreeFallEnabled())
                {
                    // TREE-FALL: the same plan, run to rest at once (an older save has no plan: a whole tree)
                    TreeFallMath::PlanBytes pb;
                    pb.yawByte = static_cast<uint8_t>(yaw & 255);
                    pb.breakByte = static_cast<uint8_t>(got >= 5 ? std::clamp(brk, 0, 255) : 0);
                    pb.spinByte = static_cast<uint8_t>(got >= 6 ? std::clamp(spin, 0, 255) : 128);
                    pb.pushByte = static_cast<uint8_t>(got >= 7 ? std::clamp(push, 0, 255) : 40);
                    ForestTreeAccess::MakeBody(*this, index, *st, pb, true);
                }
                if (GEngine)
                    GEngine->SceneObjectPartTreeChanged(this, index);
            }
        }
        p = std::strchr(p, ';');
        if (p)
            ++p;
    }
    static int traced = 0;
    if (traced < 8)
    {
        ++traced;
        LOG_INFO(Graphics, "FOREST-DESTRUCT load: {} at {:.0f},{:.0f}: {} trees down", _shape->Name(), Position().X(),
                 Position().Z(), FallenTrees());
    }
    return LSOK;
}

void ForestPlain::ResetStatus()
{
    base::ResetStatus();
    if (_trees)
    {
        std::vector<int> down;
        for (size_t i = 0; i < _trees->phase.size(); ++i)
            if (_trees->phase[i])
                down.push_back(static_cast<int>(i));
        ForestDestruct::Forget(this);
        _trees.reset();
        _partsRemoved = false;
        ForestDestruct::CountDamagedBlock(-1);
        if (GEngine)
            for (int i : down)
                GEngine->SceneObjectPartTreeChanged(this, i);
    }
}
} // namespace Poseidon
