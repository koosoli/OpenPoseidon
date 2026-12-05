#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Simulation/Cloth/ClothObject.h>

#include <Poseidon/Foundation/Containers/StaticArray.hpp>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>

using namespace Poseidon;

namespace Poseidon
{
namespace
{
// Flag cloth constants. The method follows the usual position-based cloth (Mueller et al. 2007,
// with long-range pole tethers after Kim et al. 2012) and a per-triangle drag + lift wind force
// after Keckeisen et al. 2004; the numbers are tuned for a ~2 x 1 m flag of light bunting.
constexpr float kStep = 1.0f / 30.0f;  // fixed step (s); the flag is re-uploaded once per step
constexpr int kMaxSubsteps = 3;        // a slow frame drops time rather than costing more
constexpr int kIterations = 2;         // constraint sweeps per step
constexpr float kArealDensity = 0.20f; // kg/m^2, flag bunting
constexpr float kDrag = 0.6125f;       // 0.5 * air density (1.225) * Cd 1.0
constexpr float kLift = 0.30f;         // 0.5 * air density * Cl, folded
constexpr float kShear = 0.5f;         // per-sweep stiffness of the diagonals
constexpr float kBend = 0.12f;         // per-sweep stiffness of the skip-one links
constexpr float kTetherSlack = 1.03f;  // a knot may sit 3% beyond its rest reach from the pole
constexpr float kDamping = 0.4f;       // 1/s velocity damping on top of the air drag
constexpr float kMaxRelSpeed = 40.0f;  // m/s, knot speed relative to the pole (blow-up guard)
constexpr float kMinBreeze = 1.0f;     // m/s, dead-calm floor (the wind model's calm is 1.5)
constexpr float kRipple = 0.35f;       // lateral gust amplitude, fraction of the wind speed
constexpr float kRippleSpeed = 0.55f;  // ripple phase speed, fraction of the wind speed

// One counter for every cloth, so a revision also tells two flags apart (the renderer keys its
// per-flag vertex copies on them). Main thread only, like the flag draw that bumps it.
uint32_t GNextRevision = 0;
uint32_t NextRevision()
{
    if (++GNextRevision == 0)
        ++GNextRevision;
    return GNextRevision;
}

void SolveLink(ClothKnot& a, ClothKnot& b, float wa, float wb, float rest, float k)
{
    const float w = wa + wb;
    if (w <= 0)
        return;
    Vector3 d = b._pos - a._pos;
    const float d2 = d.SquareSize();
    if (d2 < 1e-12f)
        return;
    const float inv = InvSqrt(d2);
    const float dist = d2 * inv;
    const Vector3 corr = d * ((dist - rest) * inv * k / w);
    a._pos += corr * wa;
    b._pos -= corr * wb;
}
} // namespace

ClothObject::ClothObject() = default;

ClothObject::~ClothObject()
{
    _knots.Clear();
}

void ClothObject::Init(int cols, int rows,
                       Matrix4Val pos, // initial position and orientation
                       float xMin, float yMin, float zRest, float sizeX, float sizeY, float phase)
{
    _xMin = xMin, _yMin = yMin, _zRest = zRest;
    _xSize = sizeX;
    _ySize = sizeY;
    _phase = phase;
    saturate(cols, 2, 16);
    saturate(rows, 2, 16);
    _knots.Dim(cols, rows);
    _knotMass = floatMax(kArealDensity * sizeX * sizeY / (cols * rows), 1e-3f);
    InitPos(pos, VZero);
    _simulated = false;
    _paused = true;
}

void ClothObject::InitPos(Matrix4Val pos, Vector3Val vel)
{
    // set initial positions: the authored, flat fabric
    const float xGrid = _xSize / (_knots.W() - 1);
    const float yGrid = _ySize / (_knots.H() - 1);
    const Vector3 restNorm = Vector3(1, 0, 0).CrossProduct(Vector3(0, 1, 0));
    const Vector3 norm = pos.Rotate(restNorm);
    for (int y = 0; y < _knots.H(); y++)
    {
        for (int x = 0; x < _knots.W(); x++)
        {
            ClothKnot& knot = _knots(x, y);
            Vector3 relPos(x * xGrid + _xMin, y * yGrid + _yMin, _zRest);
            knot._pos = pos.FastTransform(relPos);
            knot._prev = knot._pos;
            knot._vel = vel;
            knot._norm = norm;
            knot._mPos = relPos;
            knot._mNorm = restNorm;
        }
    }
    _pinFrame = pos;
    _acc = 0;
    _revision = NextRevision();
}

void ClothObject::UpdateModelSpace(Matrix4Val pos)
{
    const Matrix4 toModel = pos.InverseScaled();
    for (int i = 0; i < Knots(); i++)
    {
        ClothKnot& knot = _knots[i];
        knot._mPos = toModel.FastTransform(knot._pos);
        knot._mNorm = toModel.Rotate(knot._norm);
    }
    _revision = NextRevision();
}

int ClothObject::Simulate(Matrix4Val pos, // world space position of the pole frame
                          float time, Vector3Par wind)
{
    Vector3 velocity = VZero;
    if (_paused)
    {
        // Resuming after a pause (out of range, or not drawn): the pole may have moved, been
        // raised or driven off meanwhile. Carry the kept pose along with it rigidly rather than
        // letting the pinned column drag the rest across the map. (The model-space pose needs
        // nothing: a rigid carry does not change it.)
        _paused = false;
        const Matrix4 carry = pos * _pinFrame.InverseScaled();
        for (int i = 0; i < Knots(); i++)
        {
            ClothKnot& knot = _knots[i];
            knot._pos = carry.FastTransform(knot._pos);
            knot._prev = knot._pos;
            knot._vel = VZero;
        }
        _pinFrame = pos;
    }
    else if (pos.Position().Distance2(_pinFrame.Position()) > Square(10.0f))
    {
        InitPos(pos, VZero); // teleported (setPos, respawn)
    }
    else if (time > 0)
    {
        velocity = (pos.Position() - _pinFrame.Position()) * (1.0f / time);
    }

    if (!(time > 0))
        return 0;
    // Fixed steps; a slow frame drops time beyond kMaxSubsteps rather than costing more.
    _acc = floatMin(_acc + time, kStep * (kMaxSubsteps + 1) - 1e-4f);
    int n = 0;
    while (_acc >= kStep && n < kMaxSubsteps)
    {
        _acc -= kStep;
        n++;
    }
    const float h = kStep;
    if (n == 0)
    {
        _pinFrame = pos;
        return 0;
    }

    // `wind` is the world wind authority's instantaneous sample (GWind via Landscape::GetWind):
    // its gusts, veer and overcast-driven speed all reach the flag through it, so nothing here
    // adds weather of its own. The one exception is dead calm (a dev "no wind" override), where
    // a flag hanging motionless reads as a static model: a faint breeze along the same heading.
    Vector3 air = wind;
    const float speed2 = air.SquareSize();
    if (speed2 < Square(kMinBreeze))
    {
        Vector3 dir = speed2 > Square(0.05f) ? air * InvSqrt(speed2) : pos.Rotate(Vector3(1, 0, 0));
        dir[1] = 0;
        const float d2 = dir.SquareSize();
        air = d2 > 1e-6f ? dir * (kMinBreeze * InvSqrt(d2)) : Vector3(kMinBreeze, 0, 0);
    }

    for (int i = 0; i < n; i++)
    {
        Step(pos, velocity, h, air);
    }
    _pinFrame = pos;
    UpdateNormals();

    // A non-finite knot (a degenerate pole matrix, say) would poison the mesh for good.
    const Vector3& tip = _knots(_knots.W() - 1, _knots.H() - 1)._pos;
    if (!std::isfinite(tip.X()) || !std::isfinite(tip.Y()) || !std::isfinite(tip.Z()))
    {
        InitPos(pos, VZero);
        UpdateNormals();
    }
    UpdateModelSpace(pos);
    _simulated = true;
    return n;
}

void ClothObject::Step(Matrix4Val pos, Vector3Val velocity, float h, Vector3Val air)
{
    const int w = _knots.W();
    const int hgt = _knots.H();
    const int nKnots = w * hgt;
    const float xGrid = _xSize / (w - 1);
    const float yGrid = _ySize / (hgt - 1);
    const float diag = sqrtf(xGrid * xGrid + yGrid * yGrid);
    const float invMass = 1.0f / _knotMass;

    AUTO_STATIC_ARRAY(Vector3, accel, 256);
    accel.Realloc(nKnots);
    accel.Resize(nKnots);
    const Vector3 grav(0, -G_CONST, 0);
    for (int i = 0; i < nKnots; i++)
        accel[i] = grav;

    // Air: the wind plus a travelling lateral ripple (pole -> free edge), sampled per triangle --
    // the flutter a flag's own wake makes. Without it a flag lying flat in steady wind feels no
    // force at all and freezes.
    const float airSpeed = air.Size();
    const Vector3 airDir = air * (1.0f / airSpeed);
    Vector3 lateral(-airDir.Z(), 0, airDir.X());
    const float waveK = 2.0f * H_PI / floatMax(_xSize * 0.9f, 0.3f);
    const float waveW = waveK * airSpeed * kRippleSpeed;
    const float rippleAmp = kRipple * airSpeed;

    for (int y = 0; y + 1 < hgt; y++)
    {
        for (int x = 0; x + 1 < w; x++)
        {
            const int i00 = _knots.CoordOffset(x, y), i10 = _knots.CoordOffset(x + 1, y);
            const int i01 = _knots.CoordOffset(x, y + 1), i11 = _knots.CoordOffset(x + 1, y + 1);
            const int tris[2][3] = {{i00, i10, i11}, {i00, i11, i01}};
            const float ripple = rippleAmp * sinf(waveK * (x + 0.5f) * xGrid - waveW * _clock + _phase);
            const Vector3 local = air + lateral * ripple;
            for (const auto& t : tris)
            {
                const ClothKnot& k0 = _knots[t[0]];
                const ClothKnot& k1 = _knots[t[1]];
                const ClothKnot& k2 = _knots[t[2]];
                const Vector3 an = (k1._pos - k0._pos).CrossProduct(k2._pos - k0._pos); // |an| = 2 area
                const float an2 = an.SquareSize();
                if (an2 < 1e-10f)
                    continue;
                const Vector3 u = local - (k0._vel + k1._vel + k2._vel) * (1.0f / 3.0f); // air seen by the cloth
                const float u2 = u.SquareSize();
                if (u2 < 1e-6f)
                    continue;
                const float invAn = InvSqrt(an2);
                const float area = 0.5f * an2 * invAn;
                const Vector3 uHat = u * InvSqrt(u2);
                Vector3 nHat = an * invAn;
                float c = nHat.DotProduct(uHat);
                if (c < 0)
                {
                    nHat = nHat * -1.0f;
                    c = -c;
                }
                // drag along the flow, lift across it (on the side the pressure pushes)
                const float q = u2 * area * c;
                const Vector3 f = uHat * (q * kDrag) + (nHat - uHat * c) * (q * kLift);
                const Vector3 a = f * (invMass * (1.0f / 3.0f));
                accel[t[0]] += a;
                accel[t[1]] += a;
                accel[t[2]] += a;
            }
        }
    }
    _clock += h;

    // predict
    const float damp = floatMax(1.0f - kDamping * h, 0.0f);
    for (int y = 0; y < hgt; y++)
    {
        for (int x = 0; x < w; x++)
        {
            ClothKnot& knot = _knots(x, y);
            knot._prev = knot._pos;
            if (x == 0)
            {
                // pinned to the pole
                knot._pos = pos.FastTransform(Vector3(_xMin, y * yGrid + _yMin, _zRest));
                continue;
            }
            Vector3 rel = (knot._vel - velocity + accel[_knots.CoordOffset(x, y)] * h) * damp;
            const float rel2 = rel.SquareSize();
            if (rel2 > Square(kMaxRelSpeed))
                rel = rel * (kMaxRelSpeed * InvSqrt(rel2));
            knot._vel = velocity + rel;
            knot._pos += knot._vel * h;
        }
    }

    // constraints, swept from the pole outwards so a correction reaches the free edge in one pass
    for (int it = 0; it < kIterations; it++)
    {
        for (int y = 0; y < hgt; y++)
        {
            for (int x = 0; x < w; x++)
            {
                ClothKnot& k = _knots(x, y);
                const float wk = x == 0 ? 0.0f : 1.0f;
                if (x + 1 < w)
                    SolveLink(k, _knots(x + 1, y), wk, 1.0f, xGrid, 1.0f);
                if (y + 1 < hgt)
                    SolveLink(k, _knots(x, y + 1), wk, wk, yGrid, 1.0f);
                if (x + 1 < w && y + 1 < hgt)
                {
                    SolveLink(k, _knots(x + 1, y + 1), wk, 1.0f, diag, kShear);
                    SolveLink(_knots(x + 1, y), _knots(x, y + 1), 1.0f, wk, diag, kShear);
                }
                if (x + 2 < w)
                    SolveLink(k, _knots(x + 2, y), wk, 1.0f, 2.0f * xGrid, kBend);
                if (y + 2 < hgt)
                    SolveLink(k, _knots(x, y + 2), wk, wk, 2.0f * yGrid, kBend);
            }
        }
        // tethers: no knot strays further from its row's pole knot than the fabric reaches
        for (int y = 0; y < hgt; y++)
        {
            const Vector3 pole = _knots(0, y)._pos;
            for (int x = 1; x < w; x++)
            {
                ClothKnot& k = _knots(x, y);
                const Vector3 d = k._pos - pole;
                const float d2 = d.SquareSize();
                const float reach = x * xGrid * kTetherSlack;
                if (d2 > Square(reach))
                    k._pos = pole + d * (reach * InvSqrt(d2));
            }
        }
    }

    // velocities from the corrected positions
    const float invH = 1.0f / h;
    for (int y = 0; y < hgt; y++)
    {
        for (int x = 0; x < w; x++)
        {
            ClothKnot& knot = _knots(x, y);
            knot._vel = x == 0 ? velocity : (knot._pos - knot._prev) * invH;
        }
    }
}

void ClothObject::UpdateNormals()
{
    // Central differences across the grid; at rest this is model X cross Y, which is the
    // reference FlagAnimate compares the authored normals against.
    const int w = _knots.W();
    const int hgt = _knots.H();
    for (int y = 0; y < hgt; y++)
    {
        for (int x = 0; x < w; x++)
        {
            const Vector3 tx = _knots(x < w - 1 ? x + 1 : x, y)._pos - _knots(x > 0 ? x - 1 : x, y)._pos;
            const Vector3 ty = _knots(x, y < hgt - 1 ? y + 1 : y)._pos - _knots(x, y > 0 ? y - 1 : y)._pos;
            Vector3 norm = tx.CrossProduct(ty);
            const float n2 = norm.SquareSize();
            _knots(x, y)._norm = n2 > 1e-12f ? norm * InvSqrt(n2) : VUp;
        }
    }
}

Vector3Val ClothObject::GetPosition(float x, float y) const
{
    int xInt = toInt(x * (_knots.W() - 1));
    int yInt = toInt(y * (_knots.H() - 1));
    saturate(xInt, 0, _knots.W() - 1);
    saturate(yInt, 0, _knots.H() - 1);
    const ClothKnot& knot = _knots.Get(xInt, yInt);
    return knot._pos;
}

Vector3Val ClothObject::GetNormal(float x, float y) const
{
    int xInt = toInt(x * (_knots.W() - 1));
    int yInt = toInt(y * (_knots.H() - 1));
    saturate(xInt, 0, _knots.W() - 1);
    saturate(yInt, 0, _knots.H() - 1);
    const ClothKnot& knot = _knots.Get(xInt, yInt);
    return knot._norm;
}

Vector3Val ClothObject::GetModelPosition(float x, float y) const
{
    int xInt = toInt(x * (_knots.W() - 1));
    int yInt = toInt(y * (_knots.H() - 1));
    saturate(xInt, 0, _knots.W() - 1);
    saturate(yInt, 0, _knots.H() - 1);
    const ClothKnot& knot = _knots.Get(xInt, yInt);
    return knot._mPos;
}

Vector3Val ClothObject::GetModelNormal(float x, float y) const
{
    int xInt = toInt(x * (_knots.W() - 1));
    int yInt = toInt(y * (_knots.H() - 1));
    saturate(xInt, 0, _knots.W() - 1);
    saturate(yInt, 0, _knots.H() - 1);
    const ClothKnot& knot = _knots.Get(xInt, yInt);
    return knot._mNorm;
}

} // namespace Poseidon
