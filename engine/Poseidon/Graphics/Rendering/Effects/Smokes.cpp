
#include <Poseidon/World/Effects/BlastWaves.hpp>
#include <Poseidon/Game/Scripting/Scripts.hpp> // CurrentScriptName (triDropStats)
#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/World/Weather/AirflowField.hpp>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <Poseidon/World/Effects/SmokeWorldQuery.hpp> // SMK-030: room lookup + contained step
#include <Poseidon/World/Effects/FireVolumes.hpp> // FIRE-001
#include <Poseidon/World/Effects/CameraShake.hpp> // BOOM-SHAKE
#include <Poseidon/World/Scene/DecalStreak.hpp> // BOOM-BLUR
#include <Poseidon/World/Effects/GrassFire.hpp>  // GRASS-FIRE
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/Graphics/Rendering/Effects/SmokeVolumetric.hpp> // SMK-038 system selector
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/BoolArray.hpp>
#include <Poseidon/Foundation/Containers/StreamArray.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>

using namespace Poseidon;
namespace Poseidon
{

// SMOKE-HUE (WGR_PTCL_AMBHUE=1 restores the old tint): the ambient light a puff gets. The sun's
// ambient is the blue of the sky dome (~1.17 1.21 1.41 at noon), but a puff in the air is also lit
// from below by the ground and inside by sunlight scattered through it, so its shaded side is near
// grey, not sky blue: a clear sky turned smoke blue, the more so the more blasts piled up.
// The hue is taken out, the luminance kept. Ported from VBS1 Remastered (GPLv3) 00848eb / a27b8b0.
static Color CloudletAmbient(ColorVal a)
{
    static const bool keepHue = []
    {
        const char* e = std::getenv("WGR_PTCL_AMBHUE");
        return e && *e && *e != '0';
    }();
    if (keepHue)
    {
        return a;
    }
    const float y = 0.2126f * a.R() + 0.7152f * a.G() + 0.0722f * a.B();
    return Color(y, y, y, a.A());
}
using Poseidon::Foundation::Time;

#define DEBUG_NAME(x) (x) ? (const char*)(x)->GetDebugName() : "<null>"

DEFINE_FAST_ALLOCATOR(Smoke)

static VehicleNonAIType* SmokeType()
{
    static Ref<VehicleNonAIType> type;
    if (type)
    {
        return type;
    }
    type = VehicleTypes.New("smoke");
    return type;
}

Smoke::Smoke(LODShapeWithShadow* shape, VehicleNonAIType* type, float duration, float loopedDuration)
    : Vehicle(shape, type, -1), _animation(0), _animationSpeed(1 / duration), _invisible(false), _firstLoop(true),
      _timeToLive(loopedDuration ? loopedDuration : 0), _alpha(1.0), _fadeValue(0), _fadeIn(0), _fadeInTime(0),
      _fadeInInv(1000), _fadeOut(0), _fadeOutTime(0), _fadeOutInv(1000)
{
    Object::_type = TypeTempVehicle;
    _constantColor = PackedColorRGB(_constantColor, 0);
    SetSimulationPrecision(1.0 / 5);
}

Smoke::~Smoke() = default;

SmokeSource::SmokeSource(LODShapeWithShadow* shape, float density, float size)
    : CloudletSource(shape, 0.3 / density), _density(density), _size(size), _sourceSize(size), _inOutDensity(1),
      _timeToLive(30), _color(HWhite), _in(1), _inTime(0), _inInv(1), _out(1), _outTime(1), _outInv(1),
      _speed(Vector3(0, 1.5 + size * 2, 0))
{
    CloudletSource::SetSize(size);
}

const float MinGeneralize = 1.0;

} // namespace Poseidon
bool EnableVisualEffects(const Poseidon::Foundation::Vector3P& effPos, SimulationImportance prec);
bool GetPos(Poseidon::Foundation::Vector3P&, const class GameValue&);
namespace Poseidon
{

// SMK-031: does the land cell under `pos` hold a solid object at all? A geography array
// read, so smoke over open ground never reaches the room query behind it.
static bool HardObjectsNear(Vector3Par pos)
{
    if (GLandscape == nullptr)
        return false;
    const int range = GLandscape->GetLandRange();
    const int x = toIntFloor(pos.X() * InvLandGrid);
    const int z = toIntFloor(pos.Z() * InvLandGrid);
    if (x < 0 || z < 0 || x >= range || z >= range)
        return false;
    const GeographyInfo geog = GLandscape->GetGeography(x, z);
    return geog.u.howManyHardObjects > 0 || geog.u.full != 0;
}

// SMK-033: the wind a cloudlet is born with. Legacy smoke bakes the wind into its speed at
// the moment it is dropped and never consults the wind again, so a plume lit INSIDE a house
// used to be blown across the room by the weather outside -- and, once containment holds it
// against the wall, it simply piles up there. Indoors the wind is not felt.
//
// Cost: one geography array read per spawn, and the room query only when the cell holds a
// solid object at all. This is a per-SPAWN query, not per step -- the reason SMK-031's
// per-step version of the same lookup is off by default.
// SMOKE-WIND: seconds the air a puff rides in takes to follow a change of the wind (a time
// constant: two thirds of the way after one, ~92 % after 2.5 of them). POSEIDON_SMOKE_WIND_RELAX
// overrides it for A/B (0.1 .. 20 s).
static float LegacySmokeWindRelax()
{
    static const float relax = []
    {
        if (const char* v = std::getenv("POSEIDON_SMOKE_WIND_RELAX"))
            return std::clamp(static_cast<float>(std::atof(v)), 0.1f, 20.0f);
        return 1.2f;
    }();
    return relax;
}

// The share of the gap to the wind closed in one step: dt / (tau + dt), the implicit-Euler
// form of exp(-dt / tau) -- stable at any step, no exp per puff.
static float LegacySmokeWindBlend(float deltaT)
{
    const float tau = LegacySmokeWindRelax();
    return deltaT > 0.0f ? deltaT / (tau + deltaT) : 0.0f;
}

static Vector3 LegacySmokeWind(Vector3Par pos, float coef)
{
    if (GLandscape == nullptr)
        return VZero;
    const Vector3 wind = GLandscape->GetWind() * coef;
    LegacySmokeContainment& contain = GLegacySmokeContainment();
    if (!contain.enabled || !contain.windOutdoorsOnly || !HardObjectsNear(pos))
        return wind;
    int room = -1;
    ++contain.windQueries;
    if (GSmokeWorldQuery().IndoorRoomAt(pos, room))
    {
        ++contain.windBlocked;
        return VZero;
    }
    return wind;
}

bool SmokeSource::Simulate(Vector3Par pos, Vector3Par speed, float deltaT, SimulationImportance prec)
{
    if (_inTime > 0)
    {
        _inTime -= deltaT;
        _inOutDensity = 1 - _inTime * _inInv;
    }
    else if (_timeToLive > 0)
    {
        _timeToLive -= deltaT;
        _inOutDensity = 1;
    }
    else if (_outTime > 0)
    {
        _outTime -= deltaT;
        _inOutDensity = _outTime * _outInv;
    }
    else
    {
        return true;
    }
    if (EnableVisualEffects(pos, prec))
    {
        _nextTime -= deltaT;
        while (_nextTime <= 0)
        {
            const Camera& camera = *GLOB_SCENE->GetCamera();
            float dist = camera.Position().Distance(pos);
            float invZoom = camera.Left();

            _generalize = dist * invZoom * GScene->GetSmokeGeneralization();

            saturate(_generalize, MinGeneralize, 3);
            _nextTime += _interval * _generalize * _generalize;
            float size05 = 0.5 * _sourceSize;
            Vector3Val windSpeed = LegacySmokeWind(pos, 0.5f); // SMK-033
            Vector3 speed(GRandGen.RandomValue() * (1 + _sourceSize) - (0.5 + size05) + _speed[0],
                          GRandGen.RandomValue() - 0.5 + _speed[1],
                          GRandGen.RandomValue() * (1 + _sourceSize) - (0.5 + size05) + _speed[2]);
            Vector3 offset((GRandGen.RandomValue() * 2 - 1) * _sourceSize,
                           (GRandGen.RandomValue() * 2 - 1) * _sourceSize,
                           (GRandGen.RandomValue() * 2 - 1) * _sourceSize);
            CloudletSource::SetSize((GRandGen.RandomValue() + 2) * _size * 2);
            CloudletSource::SetAlpha(_inOutDensity * _density * 0.7);
            //  simulate cloudlet source
            Cloudlet* cloudlet = Drop(pos + offset, speed, &pos);
            cloudlet->SetSpeed(speed + windSpeed);
            GLOB_WORLD->AddCloudlet(cloudlet);
        }
    }
    return false;
}

LSError Smoke::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("animation", _animation, 1))
    PARAM_CHECK(ar.Serialize("animationSpeed", _animationSpeed, 1))
    PARAM_CHECK(ar.Serialize("timeToLive", _timeToLive, 1))
    PARAM_CHECK(ar.Serialize("firstLoop", _firstLoop, 1))
    PARAM_CHECK(ar.Serialize("invisible", _invisible, 1))
    PARAM_CHECK(ar.Serialize("alpha", _alpha, 1))
    PARAM_CHECK(ar.Serialize("fadeValue", _fadeValue, 1))
    PARAM_CHECK(ar.Serialize("fadeIn", _fadeIn, 1))
    PARAM_CHECK(ar.Serialize("fadeInTime", _fadeInTime, 1))
    PARAM_CHECK(ar.Serialize("fadeOut", _fadeOut, 1))
    PARAM_CHECK(ar.Serialize("fadeOutTime", _fadeOutTime, 1))
    if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst)
    {
        _fadeInInv = 1.0f / _fadeIn;
        _fadeOutInv = 1.0f / _fadeOut;
    }
    return LSOK;
}

void SmokeSource::Load(const ParamEntry& cls)
{
    base::Load(cls);

    _density = cls >> "density";
    _size = cls >> "cloudletSize";
    _sourceSize = cls >> "size";
    // SMK-020: a source that emits for a fixed time emits for longer too (0 = forever stays 0).
    _timeToLive = static_cast<float>(cls >> "timeToLive") * GLegacySmokeScale().lifetime;
    float in = cls >> "in";
    SetIn(in);
    float out = cls >> "out";
    SetOut(out);
    _speed[1] = cls >> "initYSpeed";
}

LSError SmokeSource::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("color", _color, 1))
    PARAM_CHECK(ar.Serialize("speed", _speed, 1))
    PARAM_CHECK(ar.Serialize("density", _density, 1))
    PARAM_CHECK(ar.Serialize("size", _size, 1))
    PARAM_CHECK(ar.Serialize("sourceSize", _sourceSize, 1, 0))
    PARAM_CHECK(ar.Serialize("inOutDensity", _inOutDensity, 1, 1))
    PARAM_CHECK(ar.Serialize("timeToLive", _timeToLive, 1))
    PARAM_CHECK(ar.Serialize("in", _in, 1))
    PARAM_CHECK(ar.Serialize("inTime", _inTime, 1))
    PARAM_CHECK(ar.Serialize("out", _out, 1))
    PARAM_CHECK(ar.Serialize("outTime", _outTime, 1))
    if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst)
    {
        _inInv = 1.0f / _in;
        _outInv = 1.0f / _out;
    }

    return LSOK;
}

DEFINE_FAST_ALLOCATOR(SmokeSourceVehicle)
DEFINE_CASTING(SmokeSourceVehicle)

SmokeSourceVehicle::SmokeSourceVehicle(LODShapeWithShadow* shape, float density, float size, EntityAI* owner)
    : Vehicle(nullptr, VehicleTypes.New("SmokeSource"), -1), _darkFire(GLOB_SCENE->Preloaded(CloudletBasic), 0.05),
      _minExplosionFactor(0.5), _maxExplosionFactor(0.75), _exploded(false), _lightTime(0), _owner(owner),
      SmokeSource(shape, density, size)
{
    Object::_type = TypeTempVehicle;
    SetSimulationPrecision(_interval);
    _fire.Load(Pars >> "CfgCloudlets" >> "Explosion");
    _fire.SetSize(size);
    _darkFire.SetSize(size);
    _darkFire.SetColor(Color(0.15, 0.15, 0.10));
}

void SmokeSourceVehicle::Sound(bool inside, float deltaT) {}

void SmokeSourceVehicle::UnloadSound() {}

#pragma warning(disable : 4723)

void SmokeSourceVehicle::Explode(Time time)
{
    if (_explosionTime > time + 30)
    {
        _explosionTime = time;
    }
    SimulateExplosion();
}

bool SmokeSourceVehicle::ExplosionFinished() const
{
    if (!_exploded)
    {
        return false;
    }
    if (_fire.Active() || _darkFire.Active())
    {
        return false;
    }
    return true;
}

LSError SmokeSourceVehicle::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(SmokeSource::Serialize(ar))
    PARAM_CHECK(ar.Serialize("_lightTime", _lightTime, 1))
    PARAM_CHECK(ar.SerializeRef("_owner", _owner, 1))
    PARAM_CHECK(ar.Serialize("_fire", _fire, 1))
    PARAM_CHECK(ar.Serialize("_darkFire", _darkFire, 1))
    PARAM_CHECK(ar.Serialize("_minExplosionFactor", _minExplosionFactor, 1, 0.5))
    PARAM_CHECK(ar.Serialize("_maxExplosionFactor", _maxExplosionFactor, 1, 0.75))
    PARAM_CHECK(ar.Serialize("_exploded", _exploded, 1))
    PARAM_CHECK(ar.Serialize("_explosionTime", _explosionTime, 1, TIME_MIN));

    return LSOK;
}

static const Color ExploColor(1, 1, 1);
static const Color ExploAmbient(0.2, 0.2, 0.2);

static const Color FireColor(1, 0.8, 0);
static const Color FireAmbient(0.2, 0.2, 0.2);

void SmokeSourceVehicle::SimulateExplosion()
{
    if (!_exploded && _explosionTime <= Glob.time)
    {
        _exploded = true;
        {
            // FIRE-002: with Fire Pro drawing it, a wreck burns and smokes for ten minutes and
            // takes three more to die down -- a real car fire burns 10-20 minutes (the 2001 wreck:
            // 40 s and 40 s). Every wreck: this was inside the "big fuel explosion" branch below,
            // so a jeep (little fuel, hit <= 50) kept the config's ~10 s and went out in seconds
            // (owner, 2026-10-19: "the burning jeep ... is only burning for several seconds").
            const float rndTime = GRandGen.RandomValue() * 0.4f + 0.8f;
            if (FireProSmokeActive() && FireVolumesEnabled())
                SetSourceTimes(0, 600 * rndTime, 180 * rndTime);
            else
                SetSourceTimes(0, 40 * rndTime, 40 * rndTime);
        }
        VehicleNonAIType* vType = VehicleTypes.New("FuelExplosion");
        AmmoType* aType = dynamic_cast<AmmoType*>(vType);
        if (!aType)
        {
            Fail("No explosion type");
            return;
        }
        AmmoType type = *aType;
        if (GetObject())
        {
            float gauss = GRandGen.RandomValue() + GRandGen.RandomValue();
            float randomFactor = gauss * (_maxExplosionFactor - _minExplosionFactor) + _minExplosionFactor;

            float hit = GetObject()->GetExplosives() * randomFactor;
            float indirectRatio = type.indirectHit / type.hit;
            type.hit = hit;
            type.indirectHit = indirectRatio * hit;
        }
        if (type.hit > 50)
        {
            // FIRE-001: the fuel goes up as a fireball, then the wreck burns (Simulate)
            if (Object* wreck = GetObject())
            {
                const Vector3 p = wreck->Position();
                const float ground = GLandscape ? GLandscape->SurfaceY(p.X(), p.Z()) : p.Y();
                // FIRE-002: Fire Pro's fuel fireball -- a vehicle's fuel goes up black (smoke 1)
                SpawnFireVolume(Vector3(p.X(), ground, p.Z()), std::clamp(wreck->GetRadius() * 0.5f, 1.2f, 3.5f),
                                1.0f, 5.0f, FireKindExplosion);
            }
            // change fire and darkFire parameters based on type.hit value
            float fireSize = type.hit * 0.001;
            float fireTime = type.hit * 0.002;
            saturate(fireSize, 0.25, 1.25);
            saturate(fireTime, 0.25, 1.25);
            _fire.SetSize(fireSize);
            _darkFire.SetSize(fireSize);
            _fire.Start(fireTime);
            _darkFire.Start(fireTime);
            // sound of explosion
            const ParamEntry& par = Pars >> "CfgDestroy" >> "EngineHit";
            SoundPars soundPars;
            GetValue(soundPars, par >> "sound");
            float rndFreq = GRandGen.RandomValue() * 0.1 + 0.95;
            IWave* sound = GSoundScene->OpenAndPlayOnce(soundPars.name, Position(), VZero, soundPars.vol,
                                                        soundPars.freq * rndFreq);
            if (sound)
            {
                GSoundScene->SimulateSpeedOfSound(sound);
                GSoundScene->AddSound(sound);
            }
            PoseidonAssert(_owner);
            if (IsLocal())
            {
                GLOB_LAND->ExplosionDammage(_owner, nullptr, GetObject(), Position(), VUp, &type);
            }
        }
    }
}

void SmokeSourceVehicle::Simulate(float deltaT, SimulationImportance prec)
{
    SimulateExplosion();
    bool canDelete = false;
    if (SmokeSource::Simulate(Position(), Speed(), deltaT, prec))
    {
        canDelete = true;
    }
    // FIRE-002: a destroyed vehicle in Fire Pro's three acts. The fuel goes up as a fireball
    // (SimulateExplosion); a thick black column then climbs off the hull and drifts with the wind
    // (its smoke stack); and the wreck catches and burns (its delayed ignition: the flames start a
    // couple of seconds after the blast and grow, instead of being there at full size at once).
    // The column and the flames are separate solver boxes; both keep out of walls (FireVolumes).
    if (Object* wreck = GetObject(); wreck && _inOutDensity > 0.02f)
    {
        _burnAge += deltaT;
        const Vector3 p = wreck->Position();
        const float ground = GLandscape ? GLandscape->SurfaceY(p.X(), p.Z()) : p.Y();
        const float radius = std::clamp(wreck->GetRadius() * 0.35f, 0.6f, 2.2f);
        // seconds since the fireball, or since the smoke began when there was none
        const float since = _exploded ? std::max((Glob.time - _explosionTime), 0.0f) : _burnAge;
        const auto ramp = [](float a, float b, float x)
        {
            const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
            return t * t * (3.0f - 2.0f * t);
        };
        const float ignition = ramp(_exploded ? 1.5f : 2.0f, _exploded ? 4.5f : 6.0f, since);
        if (ignition > 0.0f)
        {
            ReportFireVolume(this, Vector3(p.X(), std::max(ground, Position().Y() - 1.2f), p.Z()), radius,
                             _inOutDensity * ignition, 0.5f, FireKindWreck);
            // GRASS-FIRE: burning fuel and tyres on dry grass set it alight within a few seconds
            if (GrassFireEnabled() && p.Y() - ground < 3.0f)
                IgniteGrass(Vector3(p.X(), ground, p.Z()), radius + 1.0f, 0.004f * ignition);
        }
        // the column rises out of the fire itself, from the same bed as the flames (it stood on the
        // hull's top and read as smoke hanging over the wreck -- owner, 2026-10-13); the probes
        // that keep it out of walls start outside the hull (FireVolumes ProbeSolids)
        const float bedY = std::max(ground, Position().Y() - 1.2f);
        const float column = ramp(0.3f, 2.0f, since);
        const void* columnOwner = reinterpret_cast<const char*>(this) + 1;
        if (column > 0.0f)
        {
            // soot: near black, and dense (x6 per metre in the renderer: 15 / m)
            static const float kSoot[4] = {0.012f, 0.012f, 0.013f, 2.5f};
            ReportFireVolume(columnOwner, Vector3(p.X(), bedY, p.Z()),
                             std::clamp(wreck->GetRadius() * 0.25f, 0.8f, 1.6f), _inOutDensity * column, 1.0f,
                             FireKindSmokeStack, kSoot);
        }
        // while the column is drawn, the 2001 puffs only carry it on where it leaves its box (as
        // for a smoke grenade) -- and then far: they live half a minute and drift with the wind
        // (owner, 2026-10-13: "make the smoke really go far and live long")
        if (FireVolumeDrawn(columnOwner))
        {
            const float wind = GLandscape ? GLandscape->GetWind().SizeXZ() : 0.0f;
            const float columnRadius = std::clamp(wreck->GetRadius() * 0.25f, 0.8f, 1.6f);
            const float reach = 0.85f * FireStackLengthRatio * std::max(columnRadius * 12.0f, 16.0f);
            SetHandoffFadeIn(std::clamp(reach / std::max(wind, 1.5f), 3.0f, 20.0f));
            SetTimes(30.0f, 3.0f);
        }
        else
            SetHandoffFadeIn(0.0f);
    }
    if (_fire.Active() || _darkFire.Active())
    {
        _fire.Simulate(Position(), Speed(), 0.8, deltaT);
        _darkFire.Simulate(Position(), Speed(), 0.8, deltaT);
    }
    else if (_exploded)
    {
        if (canDelete)
        {
            _delete = true;
        }
    }

    if (_fire.Active() && prec <= SimulateInvisibleNear && (ENGINE_CONFIG.lights & LIGHT_EXPLO))
    {
        if (!_light)
        {
            _light = new LightPoint(HBlack, HBlack);
            GLOB_SCENE->AddLight(_light);
        }
    }
    if (_light)
    {
        _lightTime += deltaT * 1.0;
        float intensity = (1 - fabs(_lightTime - 1)) * _size;
        saturateMax(intensity, 0);
        _light->SetPosition(Position());
        _light->SetDiffuse(ExploColor * intensity);
        _light->SetAmbient(ExploAmbient * intensity);
        if (_lightTime >= 2.0)
        {
            _light.Free();
        }
    }
}

DEFINE_FAST_ALLOCATOR(SmokeSourceOnVehicle)

SmokeSourceOnVehicle::SmokeSourceOnVehicle(LODShapeWithShadow* shape, float density, float size, EntityAI* owner,
                                           Object* vehicle, Vector3Par position)
    : SmokeSourceVehicle(shape, density, size, owner), AttachedOnVehicle(vehicle, position, Vector3(0, 0, 1))
{
    _explosionTime = TIME_MAX;
}

void SmokeSourceOnVehicle::UpdatePosition()
{
    if (_vehicle != nullptr)
    {
        Matrix4 toWorld = _vehicle->WorldTransform();
        Matrix4 transf;
        transf.SetPosition(toWorld.FastTransform(_pos));
        transf.SetDirectionAndUp(toWorld.Rotate(_dir), toWorld.DirectionUp());
        Move(transf);
    }
}

LSError SmokeSourceOnVehicle::Serialize(ParamArchive& ar)
{
    // Note: PARAM_CHECK(AttachedOnVehicle::Serialize(ar))
    PARAM_CHECK(SmokeSourceVehicle::Serialize(ar))

    return LSOK;
}

DEFINE_FAST_ALLOCATOR(ObjectDestructed)

const float DestroyerTimeToLive = 2;

DEFINE_CASTING(ObjectDestructed)

ObjectDestructed::ObjectDestructed(LODShapeWithShadow* shape)
    : Vehicle(shape, VehicleTypes.New("ObjectDestructed"), -1), _destroy(nullptr), _anim(0),
      _speed(1.0 / DestroyerTimeToLive), _dust(GLOB_SCENE->Preloaded(CloudletBasic), 2.0, 0.5)
{
    _soundPars.name = RString(nullptr);
    // dust parameters
    _dust.SetClimbRate(-0.5, -1, 1);
    _dust.SetSpeed(Vector3(0, 0.2, 0));
    _dust.SetColor(Color(0.51, 0.46, 0.33) * 0.5);
    float timeToLive = DestroyerTimeToLive;
    _dust.SetSourceTimes(timeToLive * 0.4, timeToLive * 0.2, timeToLive * 0.4);
    _dust.SetFades(0.8, 0.2, 1.5);
    _dust.SetTimes(0.5, 1.0);
}

ObjectDestructed::ObjectDestructed(Object* destroy, const SoundPars& soundPars, float timeToLive, float size)
    : Vehicle(nullptr, VehicleTypes.New("ObjectDestructed"), -1), _destroy(destroy), _anim(0), _speed(1 / timeToLive),
      _dust(GLOB_SCENE->Preloaded(CloudletBasic), 2.0, destroy->GetShape()->GeometrySphere() * 0.2),
      _soundPars(soundPars)
{
    if (_soundPars.name.GetLength() > 0)
    {
        IWave* sound = GSoundScene->OpenAndPlayOnce(_soundPars.name, destroy->Position(), destroy->ObjectSpeed());
        if (sound)
        {
            _sound = sound;
            GSoundScene->SimulateSpeedOfSound(sound);
            GSoundScene->AddSound(sound);
        }
    }
    // dust parameters
    _dust.SetClimbRate(-0.5, -1, 1);
    _dust.SetSpeed(Vector3(0, 0.2, 0));
    _dust.SetColor(Color(0.51, 0.46, 0.33) * 0.5);
    _dust.SetSourceTimes(timeToLive * 0.4, timeToLive * 0.2, timeToLive * 0.4);
    _dust.SetFades(0.8, 0.2, 1.5);
    _dust.SetTimes(0.5, 1.0);
}

void ObjectDestructed::Simulate(float deltaT, SimulationImportance prec)
{
    if (!EnableVisualEffects(prec))
    {
        _anim = 1;
    }
    if (!_destroy || !_destroy->GetShape())
    {
        _delete = true;
        return;
    }
    _anim += _speed * deltaT * 2;
    if (_anim >= 1)
    {
        _anim = 1;
        _delete = true;
    }
    // check object destruction class
    // apply special destruction for trees
    _destroy->SetDestroyed(_anim);
    _dust.Simulate(Position(), Speed(), deltaT, prec);
}

void ObjectDestructed::Sound(bool inside, float deltaT)
{
    if (_sound)
    {
        _sound->SetVolume(_soundPars.vol, _soundPars.freq); // volume, frequency
        _sound->SetPosition(Position(), Speed());
    }
}

void ObjectDestructed::UnloadSound() {}

LSError ObjectDestructed::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("soundPars", _soundPars, 1))
    PARAM_CHECK(ar.SerializeRef("destroy", _destroy, 1))
    PARAM_CHECK(ar.Serialize("anim", _anim, 1))
    PARAM_CHECK(ar.Serialize("destSpeed", _speed, 1))
    PARAM_CHECK(ar.Serialize("Dust", _dust, 1))
    return LSOK;
}

NetworkMessageType ObjectDestructed::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCCreate:
            return NMTCreateObjectDestructed;
        case NMCUpdateDammage:
            return NMTNone;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesCreateObjectDestructed : public IndicesCreateVehicle
{
    typedef IndicesCreateVehicle base;

  public:
    int destroy;
    int timeToLive;
    int soundName;
    int soundVolume;
    int soundFrequency;

    IndicesCreateObjectDestructed();
    NetworkMessageIndices* Clone() const override { return new IndicesCreateObjectDestructed; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesCreateObjectDestructed::IndicesCreateObjectDestructed()
{
    destroy = -1;
    timeToLive = -1;
    soundName = -1;
    soundVolume = -1;
    soundFrequency = -1;
}

void IndicesCreateObjectDestructed::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(destroy)
    SCAN(timeToLive)
    SCAN(soundName)
    SCAN(soundVolume)
    SCAN(soundFrequency)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesCreateObjectDestructed()
{
    return new Poseidon::IndicesCreateObjectDestructed();
}
namespace Poseidon
{

NetworkMessageFormat& ObjectDestructed::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCCreate:
            base::CreateFormat(cls, format);
            format.Add("destroy", NDTRef, NCTNone, DEFVALUENULL, DOC_MSG("Destroying object"));
            format.Add("timeToLive", NDTFloat, NCTNone, DEFVALUE(float, 2), DOC_MSG("Time to live"));
            format.Add("soundName", NDTString, NCTNone, DEFVALUE(RString, RString(nullptr)),
                       DOC_MSG("ID of played sound"));
            format.Add("soundVolume", NDTFloat, NCTNone, DEFVALUE(float, 1), DOC_MSG("Volume of played sound"));
            format.Add("soundFrequency", NDTFloat, NCTNone, DEFVALUE(float, 1), DOC_MSG("Pitch of played sound"));
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError ObjectDestructed::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCCreate:
            if (ctx.IsSending())
            {
                TMCHECK(base::TransferMsg(ctx))

                PoseidonAssert(dynamic_cast<const IndicesCreateObjectDestructed*>(ctx.GetIndices()))
                    const IndicesCreateObjectDestructed* indices =
                        static_cast<const IndicesCreateObjectDestructed*>(ctx.GetIndices());

                ITRANSF_REF(destroy)
                float timeToLive = 1.0 / _speed;
                TMCHECK(ctx.IdxTransfer(indices->timeToLive, timeToLive))
                TMCHECK(ctx.IdxTransfer(indices->soundName, _soundPars.name))
                TMCHECK(ctx.IdxTransfer(indices->soundVolume, _soundPars.vol))
                TMCHECK(ctx.IdxTransfer(indices->soundFrequency, _soundPars.freq))
            }
            break;
        default:
            TMCHECK(base::TransferMsg(ctx))
            break;
    }
    return TMOK;
}

ObjectDestructed* ObjectDestructed::CreateObject(NetworkMessageContext& ctx)
{
    base* veh = base::CreateObject(ctx);
    ObjectDestructed* destroyer = dyn_cast<ObjectDestructed>(veh);
    if (!destroyer)
    {
        return nullptr;
    }

    PoseidonAssert(dynamic_cast<const IndicesCreateObjectDestructed*>(ctx.GetIndices()))
        const IndicesCreateObjectDestructed* indices =
            static_cast<const IndicesCreateObjectDestructed*>(ctx.GetIndices());

    float timeToLive;
    if (ctx.IdxTransferRef(indices->destroy, destroyer->_destroy) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->timeToLive, timeToLive) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->soundName, destroyer->_soundPars.name) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->soundVolume, destroyer->_soundPars.vol) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->soundFrequency, destroyer->_soundPars.freq) != TMOK)
    {
        return nullptr;
    }

    destroyer->_speed = 1.0 / timeToLive;
    destroyer->_dust.SetSourceTimes(timeToLive * 0.4, timeToLive * 0.2, timeToLive * 0.4);
    if (destroyer->_soundPars.name.GetLength() > 0)
    {
        IWave* sound =
            GSoundScene->OpenAndPlayOnce(destroyer->_soundPars.name, destroyer->Position(), destroyer->Speed());
        if (sound)
        {
            destroyer->_sound = sound;
            GSoundScene->SimulateSpeedOfSound(sound);
            GSoundScene->AddSound(sound);
        }
    }
    return destroyer;
}

void Cloudlet::Draw(int level, ClipFlags clipFlags, const FrameBase& frame)
{
#if !ALPHA_SPLIT
    PoseidonAssert(level != LOD_INVISIBLE);
    // SMK-038: with the volumetric system selected, a particle that was INJECTED into the
    // froxel field must not also be drawn as a sprite -- that renders the same smoke twice.
    // The test is the injection predicate itself (SampleShadow), not the mode alone, so a
    // particle too faint to inject still draws, and so does every hot emissive one: a
    // fireball and a muzzle flash are not smoke and are not in the field.
    if (SmokeBillboardsSuppressed())
    {
        CloudletShadowSample sample;
        if (SampleShadow(sample))
        {
            return;
        }
    }
    DrawDecal(level, clipFlags, frame);
#endif
}

#if ALPHA_SPLIT
void Cloudlet::DrawAlpha(int level, ClipFlags clipFlags)
{
    PoseidonAssert(level != LOD_INVISIBLE);
    DrawDecal(clipFlags, pos);
}
#endif

void Smoke::Simulate(float deltaT, SimulationImportance prec)
{
    _animation += deltaT * _animationSpeed;
    while (_animation >= 1.0)
    {
        _animation -= 1.0, _firstLoop = false;
    }
    if (_fadeInTime > 0)
    {
        _fadeValue = 1 - _fadeInTime * _fadeInInv;
        _fadeInTime -= deltaT;
    }
    else if (_timeToLive > 0)
    {
        _fadeValue = 1.0;
        _timeToLive -= deltaT;
    }
    else if (_fadeOutTime > 0)
    {
        _fadeValue = _fadeOutTime * _fadeOutInv;
        _fadeOutTime -= deltaT;
        _firstLoop = false; // if fading is valid, we never wait for loop
    }
    else
    {
        if (_firstLoop)
        {
            _fadeValue = 1;
        }
        else
        {
            _fadeValue = 0;
            _invisible = true;
            _delete = true;
        }
    }
    int alpha255 = toIntFloor(_alpha * _fadeValue * 255);
    if (alpha255 > 255)
    {
        alpha255 = 255;
    }
    if (alpha255 < 0)
    {
        alpha255 = 0;
    }
    _constantColor = PackedColorRGB(_constantColor, alpha255);
}

bool Smoke::IsAnimated(int level) const
{
    return true;
}
bool Smoke::IsAnimatedShadow(int level) const
{
    return true;
}

void Smoke::Animate(int level)
{
    // animate all animated textures
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    if (shape->NFaces() <= 0)
    {
        return;
    }
    // normal smoke is single-LOD single face object
    Poly& face = shape->Face(shape->BeginFaces());
    if (face.Special() & ::IsAnimated)
    {
        face.AnimateTexture(_animation);
    }
}

void Smoke::Deanimate(int level)
{
    // unanimated smoke is nonsense and should never exist
}

LSError CloudletTItem::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(ar.Serialize("maxT", maxT, 1, 0))
    PARAM_CHECK(ar.Serialize("color", color, 1, Color(HBlack)))
    return LSOK;
}

int CloudletTTable::Add(float maxT, Color color)
{
    int index = base::Add();
    Set(index).maxT = maxT;
    Set(index).color = color;
    return index;
}

Color CloudletTTable::GetColor(float t) const
{
    // linear interpolation in table
    if (Size() == 0)
    {
        Log("Empty CloudletTTable");
        return HWhite;
    }

    if (t <= Get(0).maxT)
    {
        return Get(0).color;
    }
    int index = -1;
    for (int i = 1; i < Size(); i++)
    {
        if (t <= Get(i).maxT)
        {
            index = i;
            break;
        }
    }
    if (index < 0)
    {
        return Get(Size() - 1).color;
    }
    float t0 = Get(index - 1).maxT;
    float t1 = Get(index).maxT;
    float coef = (t - t0) / (t1 - t0);
    return Get(index - 1).color * (1.0 - coef) + Get(index).color * coef;
}

DEFINE_FAST_ALLOCATOR(Cloudlet)

namespace
{
void ApplyCloudletShapeSpecials(LODShapeWithShadow* shape)
{
    if (!shape)
        return;

    shape->OrSpecial(ClampU | ClampV | NoZWrite | IsAlpha | IsAlphaFog | NoShadow | IsColored | IsAlphaOrdered);
}
} // namespace

// basic element from which smoke trails are built
Cloudlet::Cloudlet(LODShapeWithShadow* shape, float duration, float loopedDuration)
    : Smoke(shape, SmokeType(), duration, loopedDuration), _size(1), _growSize(0), _growUpTime(0), _growUpInv(1),
      _accY(-0.8), _minYSpeed(0), _maxYSpeed(5), _xSpeed0(0), _zSpeed0(0), _xFriction(0), _zFriction(0), _t(0), _dt(0),
      _cloudletColor(HWhite)
{
    ApplyCloudletShapeSpecials(shape);
}

SimulationImportance Cloudlet::WorstImportance() const
{
    return SimulateVisibleFar;
}

float Cloudlet::CloudletClippingCoef() const
{
    return 10;
}

SimulationImportance Cloudlet::BestImportance() const
{
    return SimulateVisibleFar;
}

void Cloudlet::Simulate(float deltaT, SimulationImportance prec)
{
    if (_growUpTime > 0)
    {
        _growSize = 1 - _growUpTime * _growUpInv;
        _growUpTime -= deltaT;
    }
    else
    {
        _growSize = 1;
    }
    // simulate acceleration
    _speed[1] += _accY * deltaT;
    // BLAST-AIR: another explosion's blast wave shoves the puff (outdoors); the side friction below
    // brakes it back to the drift afterwards
    if (_roomId < 0)
    {
        const Vector3 gust = GAirflow.SampleBlast(Position());
        if (gust.SquareSize() > 0.01f)
        {
            _speed += (gust - _speed) * std::min(deltaT * 6.0f, 1.0f) * 0.6f;
        }
    }
    if (_smokeShadow && GLandscape != nullptr && _roomId < 0)
    {
        // FIRE-002: smoke in the air drifts with the wind as it is NOW. The 2001 puff took the
        // wind once, when it was dropped, and its side friction then braked it to a standstill,
        // so a change of wind never reached the smoke already up (owner, 2026-10-13). The
        // horizontal speed relaxes toward the current wind instead of toward zero (a room's
        // smoke, _roomId >= 0, still feels none).
        //
        // SMOKE-WIND (owner, 2026-11-17: grenade smoke already up kept drifting the old way after
        // the wind turned): that relaxation was a linear brake of at most 0.6 m/s^2 per axis, so a
        // reversed 5 m/s wind took ~13 s to reach the puff -- longer than most puffs live. The
        // velocity is now split into the AIR the puff rides in and its own motion through it:
        // the air relaxes toward the current wind exponentially (LegacySmokeWindRelax, ~1.2 s),
        // the own motion (burst, spread, blast shove) brakes exactly as before. In a steady
        // wind the air IS the wind and this is the old law to the bit.
        const Vector3 wind = GLandscape->GetWind() * 0.8f;
        if (!_airInit)
        {
            _airInit = true;
            _airX = wind.X();
            _airZ = wind.Z();
        }
        const float rate = floatMax(floatMax(_xFriction, _zFriction), 0.6f) * deltaT;
        float relX = _speed[0] - _airX;
        float relZ = _speed[2] - _airZ;
        relX -= std::clamp(relX, -rate, rate);
        relZ -= std::clamp(relZ, -rate, rate);
        const float k = LegacySmokeWindBlend(deltaT);
        _airX += (wind.X() - _airX) * k;
        _airZ += (wind.Z() - _airZ) * k;
        _speed[0] = _airX + relX;
        _speed[2] = _airZ + relZ;
    }
    else
    {
        // SMOKE-WIND: rifle smoke's side speed is the wind -- the wind as it is now, not the one
        // at the muzzle when the shot was fired (outdoors; a room's smoke feels none)
        if (_sideWindCoef >= 0.0f && _roomId < 0 && GLandscape != nullptr)
        {
            const Vector3 wind = GLandscape->GetWind() * _sideWindCoef;
            const float k = LegacySmokeWindBlend(deltaT);
            _xSpeed0 += (wind.X() - _xSpeed0) * k;
            _zSpeed0 += (wind.Z() - _zSpeed0) * k;
        }
        // Brake towards the side speed the source asked for (SetSideSpeed). Every legacy
        // source asks for 0, 0, so for them this is the original braking to a standstill;
        // rifle smoke asks for the wind at the muzzle and drifts off with it.
        float relX = _speed[0] - _xSpeed0;
        float relZ = _speed[2] - _zSpeed0;
        Friction(relX, _xFriction, 0, deltaT);
        Friction(relZ, _zFriction, 0, deltaT);
        _speed[0] = _xSpeed0 + relX;
        _speed[2] = _zSpeed0 + relZ;
    }
    Limit(_speed[1], _minYSpeed, _maxYSpeed);
    // SMK-030: keep the step inside the room it started in. Outdoors this costs one
    // room lookup for the whole life of the cloudlet (see the header note).
    // SMK-039: how far through its life this particle is. Shared by the dispersal below
    // and by the shading's optical depth further down -- one definition, not two.
    float ageFrac = _shadeAge / floatMax(_shadeLife, 0.01f);
    saturate(ageFrac, 0.0f, 1.0f);
    LegacySmokeDisperse& disperse = GLegacySmokeDisperse();
    if (disperse.enabled && disperse.spread > 0.0f)
    {
        // Push the puff away from its plume's axis, harder the older it is, so a column
        // opens out as it rises instead of staying the width it was born. Horizontal only:
        // the vertical is what the class's own climb rate is for.
        Vector3 lateral = Position() - _shadeOrigin;
        lateral[1] = 0.0f;
        const float dist = lateral.Size();
        if (dist > 0.05f)
        {
            _speed += lateral * ((disperse.spread * ageFrac * deltaT) / dist);
        }
    }

    const Vector3 from = Position();
    // SMK-036: the ground under this particle, sampled ONCE. A cloudlet lives seconds and
    // travels metres; the terrain under it does not move, and the shadow pass only needs to
    // know how far the blob floats above it.
    if (!_groundChecked)
    {
        _groundChecked = true;
        _groundY = GSmokeWorldQuery().FloorHeightBelow(from);
    }
    Vector3 to = from + _speed * deltaT;
    LegacySmokeContainment& contain = GLegacySmokeContainment();
    if (contain.enabled)
    {
        if (!_roomChecked)
        {
            _roomChecked = true;
            int room = -1;
            ++contain.spawnQueries;
            _roomId = GSmokeWorldQuery().IndoorRoomAt(from, room) ? room : -1;
            if (_roomId >= 0)
                ++contain.indoor;
        }
        if (_roomId >= 0)
        {
            ++contain.stepQueries;
            const SmokeContainStep step = GSmokeWorldQuery().IndoorContainStep(from, to, _roomId);
            if (!step.allowed)
            {
                ++contain.blocked;
                to = step.position;
                // Remove the velocity INTO the wall and keep a little of the rest, so smoke
                // slides along the surface and curls instead of stopping dead against it.
                const float into = _speed * step.normal;
                if (into < 0.0f)
                    _speed -= step.normal * (into * (1.0f + contain.slide));
            }
            // Follow legitimate room changes (an open doorway); -1 means it left the
            // building, and from then on this cloudlet is outdoors and free.
            _roomId = step.room;
        }
        else if (contain.blockOutsideIn && HardObjectsNear(to))
        {
            // SMK-031: outdoors, but over a land cell that holds a solid object -- the only
            // place a building can be. Ask at intervals, not every step.
            const float now = Glob.time.toFloat();
            if (now >= _nextOutsideCheck)
            {
                _nextOutsideCheck = now + contain.outsideInterval;
                ++contain.outsideChecks;
                int roomTo = -1;
                if (GSmokeWorldQuery().IndoorRoomAt(to, roomTo))
                {
                    int roomFrom = -1;
                    if (GSmokeWorldQuery().IndoorRoomAt(from, roomFrom))
                    {
                        // It was inside all along (its spawn query missed, or it slipped in
                        // between two checks). Adopt the room and let containment hold it.
                        _roomId = roomFrom;
                    }
                    else
                    {
                        // Outside going in: hold it at the wall and take the speed that was
                        // carrying it inwards.
                        ++contain.blockedIn;
                        to = from;
                        _speed *= contain.slide;
                    }
                }
            }
        }
    }
    SetPosition(to);

    // SMK-032: the drawn footprint. Indoors, clamp the billboard to the room clearance so a
    // puff beside a wall cannot paint through it; the 10 cm is the soft edge the modern path
    // uses. Outdoors this costs nothing: the branch is not taken.
    float drawScale = _growSize * _size;
    if (disperse.enabled)
    {
        // Keep growing after grow-up, and thin by what that expansion implies: the same
        // smoke spread over k^2 more area is k^-2 as opaque. This is the whole trick -- a
        // puff that fades as it swells is gone before it is deleted, and nothing pops.
        const float k = 1.0f + (disperse.expand - 1.0f) * ageFrac;
        drawScale *= k;
        if (_alpha0 < 0.0f)
        {
            _alpha0 = _alpha; // the source's authored alpha, captured on the first step
        }
        float density = 1.0f / std::pow(k, 2.0f * disperse.thin);
        saturate(density, disperse.floorAlpha, 1.0f);
        _alpha = _alpha0 * density;
    }
    if (contain.enabled && contain.clampDraw && _roomId >= 0)
    {
        const float now = Glob.time.toFloat();
        if (_clearance < 0.0f || now >= _nextClearanceCheck)
        {
            // Staggered so the whole plume does not re-measure in the same frame.
            _nextClearanceCheck = now + contain.drawInterval * (0.75f + 0.5f * GRandGen.RandomValue());
            ++contain.drawQueries;
            _clearance = GSmokeWorldQuery().IndoorClearanceAt(Position(), _roomId, _size);
        }
        const float allowed = floatMax(_clearance + 0.10f, 0.08f);
        if (allowed < drawScale)
        {
            ++contain.drawClamped;
            drawScale = allowed;
        }
    }
    _drawScale = drawScale; // SMK-036
    SetOrientScaleOnly(drawScale);
    if (contain.enabled)
    {
        // SMK-030: the counters, at most every two seconds and only while they move. This
        // is the number that says whether the containment budget is being respected: one
        // spawn query per cloudlet, per-step work only for the indoor ones.
        static float nextReport = 0.0f;
        static long long lastStep = -1;
        const float now = Glob.time.toFloat();
        if (now >= nextReport && contain.stepQueries != lastStep)
        {
            nextReport = now + 2.0f;
            lastStep = contain.stepQueries;
            LOG_INFO(World, "SMK-030 legacy containment: {} cloudlets asked for a room, {} started indoors, {} contained steps, {} blocked at a wall",
                     contain.spawnQueries, contain.indoor, contain.stepQueries, contain.blocked);
        }
    }

    _t += _dt * deltaT;
    _shadeAge += deltaT; // SMK-035
    Color color = _cloudletColor * _cloudletTTable->GetColor(_t);

    // SMK-035: shade the particle. See the header for why a flat colour is what makes a
    // plume look like a decal.
    LegacySmokeShading& shading = GLegacySmokeShading();
    if (shading.enabled)
    {
        // A hot particle is emissive: a fireball and a muzzle flash make their own light and
        // must not be shaded by the sun. Fade the shading in as the particle cools.
        float lit = 1.0f;
        if (_t > shading.emissiveT - shading.emissiveBand)
        {
            lit = (shading.emissiveT - _t) / floatMax(shading.emissiveBand, 1.0f);
        }
        saturate(lit, 0.0f, 1.0f);
        if (lit <= 0.0f)
        {
            ++shading.emissive;
        }
        else
        {
            ++shading.shaded;
            const Vector3 d = Position() - _shadeOrigin;
            // How far along its life this particle is -- see the header: that, and not any
            // distance in metres, is what says how much smoke surrounds it. Computed once
            // at the top of this function (SMK-039).
            const float age = ageFrac;
            // The pseudo-normal, outward from the column's axis with the vertical flattened:
            // that is the surface of the plume, which is the part the eye is looking at.
            Vector3 n(d.X(), d.Y() * 0.35f, d.Z());
            const float len = n.Size();
            n = (len > 1e-3f) ? n * (1.0f / len) : VUp;
            const LightSun* sun = GLOB_SCENE->MainLight();
            const Vector3 toLight = -sun->Direction();
            // Wrap-around diffuse: smoke is translucent, so the far side is lit through
            // rather than black.
            float wrap = (n * toLight + shading.wrap) / (1.0f + shading.wrap);
            saturate(wrap, 0.0f, 1.0f);
            // Optical depth: the root of a plume is thick and dark, the fringe it has spread
            // out into is thin and bright. This is the self-shadow, and it is what stops a
            // plume reading as one flat grey decal.
            const float depth = 1.0f - age;
            const float occ = 1.0f - shading.selfShadow * depth;
            Color scene = CloudletAmbient(sun->Ambient()) * shading.ambient + sun->Diffuse() * (wrap * occ * shading.diffuse);
            scene.SetA(1.0f);
            const Color unlit(1.0f, 1.0f, 1.0f, 1.0f);
            color = color * (scene * lit + unlit * (1.0f - lit));
        }
    }
    _constantColor = PackedColor(color);

    Smoke::Simulate(deltaT, prec);
}

bool Cloudlet::SampleShadow(CloudletShadowSample& out) const
{
    // Impact dust, blood and droplets are not dense smoke. Keep their sprites,
    // but do not inject opaque smoke shadows or substitute volumetric smoke.
    if (!_smokeShadow) return false;
    const LegacySmokeShading& shading = GLegacySmokeShading();
    // The alpha the particle is actually being drawn with -- fades included, because
    // Smoke::Simulate packs `_alpha * _fadeValue` into the constant colour every step.
    const float density = GetConstantColor().A8() * (1.0f / 255.0f) * shading.groundWeight;
    if (density <= 0.02f)
    {
        return false;
    }
    // where the puff is DRAWN this frame (REN-INTERP-001), not where the last tick left it: the
    // volumetric smoke that takes it otherwise steps on with the ticks while the camera glides
    out.pos = RenderTransform().Position();
    out.radius = floatMax(_drawScale, 0.05f);
    out.density = density;
    // FIRE-002: what the puff looks like, as a scattering albedo for the volumetric renderer
    // (a wreck's soot near black, a smoke grenade's near white)
    const PackedColor c = GetConstantColor();
    out.albedo = std::clamp((0.2126f * c.R8() + 0.7152f * c.G8() + 0.0722f * c.B8()) * (1.0f / 255.0f), 0.02f, 0.92f);
    out.heightAboveGround = floatMax(out.pos.Y() - _groundY, 0.0f);
    return true;
}

bool SampleCloudletShadow(const Entity* entity, CloudletShadowSample& out)
{
    // The world's cloudlet list also holds SmokeVolumes, script particles and Things, so
    // the cast is doing real work here -- it is not a formality.
    const Cloudlet* cloudlet = dynamic_cast<const Cloudlet*>(entity);
    return cloudlet != nullptr && cloudlet->SampleShadow(out);
}

void Cloudlet::SetTemperature(float t, float dt, CloudletTTable* table)
{
    _t = t;
    _dt = dt;
    _cloudletTTable = table;
}

CloudletSource::CloudletSource(LODShapeWithShadow* shape, float interval)
    : // cloudlet generator
      _cloudletShape(shape), _interval(interval), _nextTime(0),

      // cloudlett parameters
      _cloudletDuration(1.0), _cloudletAnimPeriod(3.0), _cloudletSize(1), _cloudletAlpha(1), _cloudletGrowUp(1.0),
      _cloudletFadeIn(0.5), _cloudletFadeOut(2.0), _cloudletSpeed(VZero), _cloudletColor(HWhite), _cloudletInitT(0),
      _cloudletDeltaT(0),

      _generalize(1.0),

      _lastPositionValid(false)
{
    SetClimbRate(0, -10, +10);
    _cloudletTTable = new CloudletTTable();
    _cloudletTTable->Resize(1);
    _cloudletTTable->Set(0).maxT = 10000;
    _cloudletTTable->Set(0).color = HWhite;
}

Cloudlet* CloudletSource::Drop(Vector3Par pos, Vector3Par speed, const Vector3* centre)
{
    Cloudlet* cloudlet = new Cloudlet(_cloudletShape, _cloudletAnimPeriod, _cloudletDuration);
    cloudlet->SetSmokeShadow(_smokeShadow);
    const float fadeIn = floatMax(_cloudletFadeIn, _handoffFadeIn);
    cloudlet->SetFades(fadeIn, _cloudletFadeOut);
    cloudlet->SetGrowUp(_cloudletGrowUp, _cloudletSize * _generalize);
    cloudlet->SetAlpha(_cloudletAlpha);
    cloudlet->SetSpeed(_cloudletSpeed + speed);
    cloudlet->SetClimbRate(_cloudletAccY, _cloudletMinYSpeed, _cloudletMaxYSpeed);
    Color colorA0 = _cloudletColor;
    colorA0.SetA(0);
    cloudlet->SetColor(PackedColor(colorA0));
    float delta = _cloudletDeltaT * (0.7 + 0.6 * GRandGen.RandomValue());
    cloudlet->SetTemperature(_cloudletInitT, delta, _cloudletTTable);
    // SMK-035: where this particle's plume starts, and the life it is given -- the yardstick
    // the optical depth is measured against.
    const float life = floatMax(fadeIn + _cloudletDuration + _cloudletFadeOut, 0.05f);
    cloudlet->SetShadeOrigin(centre ? *centre : pos, life);
    cloudlet->SetPosition(pos);
    return cloudlet;
}

void CloudletSource::Simulate(Vector3Par pos, Vector3Par speed, float deltaT)
{
    _nextTime -= deltaT;
    if (_nextTime <= 0)
    {
        _nextTime = _interval;
        Cloudlet* cloudlet = Drop(pos, speed);
        GLOB_WORLD->AddCloudlet(cloudlet);
    }
}

LegacySmokeContainment& GLegacySmokeContainment()
{
    static LegacySmokeContainment containment = []
    {
        LegacySmokeContainment c;
        if (const char* v = std::getenv("POSEIDON_SMOKE_CONTAIN_LEGACY"))
            c.enabled = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_CONTAIN_SLIDE"))
            c.slide = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 1.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_CONTAIN_OUTSIDE_IN"))
            c.blockOutsideIn = (*v == '1');
        if (const char* v = std::getenv("POSEIDON_SMOKE_CONTAIN_DRAW"))
            c.clampDraw = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_WIND_INDOORS"))
            c.windOutdoorsOnly = !(*v == '1');
        if (const char* v = std::getenv("POSEIDON_SMOKE_CONTAIN_DRAW_INTERVAL"))
            c.drawInterval = std::clamp(static_cast<float>(std::atof(v)), 0.02f, 2.0f);
        return c;
    }();
    return containment;
}

LegacySmokeDisperse& GLegacySmokeDisperse()
{
    static LegacySmokeDisperse disperse = []
    {
        LegacySmokeDisperse d;
        if (const char* v = std::getenv("POSEIDON_SMOKE_DISPERSE"))
            d.enabled = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_DISPERSE_EXPAND"))
            d.expand = std::clamp(static_cast<float>(std::atof(v)), 1.0f, 6.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_DISPERSE_THIN"))
            d.thin = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 2.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_DISPERSE_SPREAD"))
            d.spread = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 5.0f);
        return d;
    }();
    return disperse;
}

LegacySmokeShading& GLegacySmokeShading()
{
    static LegacySmokeShading shading = []
    {
        LegacySmokeShading s;
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE"))
            s.enabled = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE_AMBIENT"))
            s.ambient = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 3.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE_DIFFUSE"))
            s.diffuse = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 3.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE_WRAP"))
            s.wrap = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 4.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE_SELFSHADOW"))
            s.selfShadow = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 1.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_SHADE_EMISSIVE_T"))
            s.emissiveT = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 5000.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_GROUND_SHADOW_LEGACY"))
            s.groundShadow = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_GROUND_SHADOW_LEGACY_WEIGHT"))
            s.groundWeight = std::clamp(static_cast<float>(std::atof(v)), 0.0f, 4.0f);
        return s;
    }();
    return shading;
}

LegacySmokeScale& GLegacySmokeScale()
{
    static LegacySmokeScale scale = []
    {
        LegacySmokeScale s;
        if (const char* v = std::getenv("POSEIDON_SMOKE_LIFETIME_SCALE"))
            s.lifetime = std::clamp(static_cast<float>(std::atof(v)), 0.1f, 10.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_RISE_SCALE"))
            s.rise = std::clamp(static_cast<float>(std::atof(v)), 0.1f, 5.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_LOOK"))
            s.look = !(*v == '0');
        if (const char* v = std::getenv("POSEIDON_SMOKE_LOOK_DENSITY"))
            s.density = std::clamp(static_cast<float>(std::atof(v)), 0.25f, 6.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_LOOK_SIZE"))
            s.size = std::clamp(static_cast<float>(std::atof(v)), 0.25f, 3.0f);
        if (const char* v = std::getenv("POSEIDON_SMOKE_LOOK_ALPHA"))
            s.alpha = std::clamp(static_cast<float>(std::atof(v)), 0.1f, 2.0f);
        return s;
    }();
    return scale;
}

void CloudletSource::Load(const ParamEntry& cls)
{
    const LegacySmokeScale& scale = GLegacySmokeScale();
    // SMK-034: the look multipliers, or 1.0 each when the lever is off.
    const float lookDensity = scale.look ? scale.density : 1.0f;
    const float lookSize = scale.look ? scale.size : 1.0f;
    const float lookAlpha = scale.look ? scale.alpha : 1.0f;
    const float lookGrow = scale.look ? scale.grow : 1.0f;
    _interval = static_cast<float>(cls >> "interval") / lookDensity;
    _cloudletDuration = static_cast<float>(cls >> "cloudletDuration") * scale.lifetime; // SMK-020
    _cloudletAnimPeriod = cls >> "cloudletAnimPeriod";
    _cloudletSize = static_cast<float>(cls >> "cloudletSize") * lookSize;
    _cloudletAlpha = static_cast<float>(cls >> "cloudletAlpha") * lookAlpha;
    _cloudletGrowUp = static_cast<float>(cls >> "cloudletGrowUp") * lookGrow;
    _cloudletFadeIn = static_cast<float>(cls >> "cloudletFadeIn") * lookGrow;
    _cloudletFadeOut = static_cast<float>(cls >> "cloudletFadeOut") * lookGrow;
    _cloudletAccY = cls >> "cloudletAccY";
    _cloudletMinYSpeed = static_cast<float>(cls >> "cloudletMinYSpeed") * scale.rise; // SMK-020
    _cloudletMaxYSpeed = static_cast<float>(cls >> "cloudletMaxYSpeed") * scale.rise;
    _cloudletColor = ::GetColor(cls >> "cloudletColor");
    _cloudletInitT = cls >> "initT";
    _cloudletDeltaT = cls >> "deltaT";
    const ParamEntry& table = cls >> "Table";
    int n = table.GetEntryCount();
    _cloudletTTable->Resize(n);
    for (int i = 0; i < n; i++)
    {
        const ParamEntry& item = table.GetEntry(i);
        _cloudletTTable->Set(i).maxT = item >> "maxT";
        _cloudletTTable->Set(i).color = ::GetColor(item >> "color");
    }
    _cloudletShape = Shapes.New(GetShapeName(cls >> "cloudletShape"), false, false);
    ApplyCloudletShapeSpecials(_cloudletShape);
}

LSError CloudletSource::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(ar.Serialize("interval", _interval, 1))
    PARAM_CHECK(ar.Serialize("nextTime", _nextTime, 1))

    // parameters of cloudlets
    if (ar.IsSaving())
    {
        RString name;
        if (_cloudletShape)
        {
            name = _cloudletShape->Name();
        }
        PARAM_CHECK(ar.Serialize("cloudletShape", name, 1))
    }
    else if (ar.GetPass() == ParamArchive::PassFirst)
    {
        RString name;
        PARAM_CHECK(ar.Serialize("cloudletShape", name, 1))
        if (name.GetLength() > 0)
        {
            _cloudletShape = Shapes.New(name, false, true);
        }
        else
        {
            _cloudletShape = nullptr;
        }
    }

    if (ar.IsSaving())
    {
        PARAM_CHECK(ar.Serialize("cloudletTTable", *_cloudletTTable, 1))
    }
    else if (ar.GetPass() == ParamArchive::PassFirst)
    {
        _cloudletTTable = new CloudletTTable;
        PARAM_CHECK(ar.Serialize("cloudletTTable", *_cloudletTTable, 1))
    }

    PARAM_CHECK(ar.Serialize("cloudletDuration", _cloudletDuration, 1))
    PARAM_CHECK(ar.Serialize("cloudletAnimPeriod", _cloudletAnimPeriod, 1))
    PARAM_CHECK(ar.Serialize("cloudletSize", _cloudletSize, 1))
    PARAM_CHECK(ar.Serialize("cloudletAlpha", _cloudletAlpha, 1))
    PARAM_CHECK(ar.Serialize("cloudletGrowUp", _cloudletGrowUp, 1))
    PARAM_CHECK(ar.Serialize("cloudletFadeIn", _cloudletFadeIn, 1))
    PARAM_CHECK(ar.Serialize("cloudletFadeOut", _cloudletFadeOut, 1))
    PARAM_CHECK(ar.Serialize("cloudletAccY", _cloudletAccY, 1))
    PARAM_CHECK(ar.Serialize("cloudletMinYSpeed", _cloudletMinYSpeed, 1))
    PARAM_CHECK(ar.Serialize("cloudletMaxYSpeed", _cloudletMaxYSpeed, 1))
    PARAM_CHECK(ar.Serialize("cloudletColor", _cloudletColor, 1))
    PARAM_CHECK(ar.Serialize("cloudletSpeed", _cloudletSpeed, 1))
    PARAM_CHECK(ar.Serialize("generalize", _generalize, 1))
    PARAM_CHECK(ar.Serialize("cloudletInitT", _cloudletInitT, 1, 0))
    PARAM_CHECK(ar.Serialize("cloudletDeltaT", _cloudletDeltaT, 1, 0))

    /* Note: ?? serialize
    Vector3 _lastPosition;
    bool _lastPositionValid;
    */
    return LSOK;
}

void DustSource::Init()
{
    SetClimbRate(-2, -3, 3);
    SetColor(Color(0.51, 0.46, 0.33));
    SetFades(0.2, 0.2, 1);
    SetTimes(0.5, 1.0);
    SetAlpha(0.6);
    SetSize(0.5);
    _generalizeFactor = 1;
    _maxGeneralize = 3;
    _windCoef = 0.5;
}

DustSource::DustSource(LODShapeWithShadow* shape, float interval) : CloudletSource(shape, interval)
{
    Init();
}

DustSource::DustSource(float interval)
    : CloudletSource(GLOB_SCENE->Preloaded(CloudletBasic), interval), _maxGeneralize(3)
{
    Init();
}

void DustSource::Load(const ParamEntry& cls)
{
    base::Load(cls);
    _size = cls >> "size";
    _sourceSize = cls >> "sourceSize";
}

LSError DustSource::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("size", _size, 1))
    PARAM_CHECK(ar.Serialize("sourceSize", _sourceSize, 1))
    PARAM_CHECK(ar.Serialize("maxGeneralize", _maxGeneralize, 1))
    PARAM_CHECK(ar.Serialize("windCoef", _windCoef, 1))
    return LSOK;
}

WaterSource::WaterSource(LODShapeWithShadow* shape, float interval) : DustSource(shape, interval)
{
    SetClimbRate(-3, -0.1, 2);
    SetColor(HWhite);
    SetFades(0.5, 0.2, 1.3);
    SetTimes(0.5, 1.0);
    SetSize(0.1);
}

WaterSource::WaterSource(float interval) : DustSource(GLOB_SCENE->Preloaded(CloudletWater), interval)
{
    SetClimbRate(-3, -0.1, 2);
    SetColor(HWhite);
    SetFades(0.5, 0.2, 1.3);
    SetTimes(0.5, 1.0);
    SetSize(0.1);
}

void ExhaustSource::Init()
{
    SetClimbRate(-2, -2, 2);
    Color color(0.2, 0.2, 0.5);
    SetColor(color);
    base::SetSize(0.3, 0.1);
    SetFades(0.1, 0.2, 1);
    SetTimes(0.1, 1.0);
}

ExhaustSource::ExhaustSource(LODShapeWithShadow* shape, float interval) : base(shape, interval)
{
    Init();
}

ExhaustSource::ExhaustSource(float interval) : base(GLOB_SCENE->Preloaded(CloudletBasic), interval)
{
    Init();
}

void ExhaustSource::SetSize(float size)
{
    base::SetSize(0.3 * size, 0.1 * size);
}

void DustSource::Simulate(Vector3Par pos, Vector3Par speed, float density, float deltaT)
{
    if (density < 0.01)
    {
        return; // no dust
    }
    _nextTime -= deltaT;
    while (_nextTime <= 0)
    {
        const Camera& camera = *GLOB_SCENE->GetCamera();
        float dist = camera.Position().Distance(pos);
        float invZoom = camera.Left();

        _generalize = dist * invZoom * GScene->GetSmokeGeneralization();

        saturate(_generalize, MinGeneralize, _maxGeneralize);
        _nextTime += _interval * _generalize * _generalize;
        const float size2 = 2 * _size;
        const float size05 = 0.5 * _size;
        Vector3Val windSpeed = LegacySmokeWind(pos, _windCoef); // SMK-033
        Vector3 cSpeed((GRandGen.RandomValue() * (1 + _size) - (0.5 + size05)) * 2,
                       GRandGen.RandomValue() * 1 + size2 * 1,
                       (GRandGen.RandomValue() * (1 + _size) - (0.5 + size05)) * 2);
        Vector3 offset((GRandGen.RandomValue() * 2 - 1) * _sourceSize, (GRandGen.RandomValue() * 2 - 1) * _sourceSize,
                       (GRandGen.RandomValue() * 2 - 1) * _sourceSize);
        float cSize = floatMax(_size, _size * 3 * density);
        CloudletSource::SetSize((GRandGen.RandomValue() + 2) * cSize);
        // simulate cloudlet source
        Cloudlet* cloudlet = Drop(pos + offset, cSpeed * density * 0.5 + windSpeed + speed, &pos);
        cloudlet->SetClimbRate(_cloudletAccY, _cloudletMinYSpeed, _cloudletMaxYSpeed);
        cloudlet->SetSideSpeed(0, 0, 1.5, 1.5);
        GLOB_WORLD->AddCloudlet(cloudlet);
    }
}

void WeaponCloudsSource::Init()
{
    _generalizeFactor = 2;
    SetSize(0.2, 0.2);
    SetClimbRate(+0.4, +0.2, +0.8);
    SetFades(0.1, 0.01, 0.3);
    SetTimes(0.3, 1.0);
}

WeaponCloudsSource::WeaponCloudsSource(LODShapeWithShadow* shape, float interval)
    : DustSource(shape, interval), _timeToLive(-1)
{
    Init();
}
WeaponCloudsSource::WeaponCloudsSource(float interval)
    : DustSource(GLOB_SCENE->Preloaded(CloudletBasic), interval), _timeToLive(-1)
{
    Init();
}

void WeaponCloudsSource::Start(float time)
{
    _timeToLive = time;
}

bool WeaponCloudsSource::RifleSmokeEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("POSEIDON_RIFLE_SMOKE");
        return !(value && value[0] == '0');
    }();
    return enabled;
}

void WeaponCloudsSource::SetRifleSmoke()
{
    SetTimes(1.4f, 1.0f);           // retail: 0.05 s
    SetFades(0.6f, 0.02f, 0.8f);    // swell over 0.6 s, thin out towards the end
    SetAlpha(0.28f);                // several overlapping thin puffs per shot
    SetSize(0.30f, 0.03f);
    SetColor(Color(0.80f, 0.80f, 0.78f));
    SetClimbRate(0.25f, 0.0f, 0.5f);
    _sideFriction = 10.0f;          // the (halved) muzzle blast stops within ~1 m, even at 5 Hz
    _windDrift = true;
    _windCoef = 0.6f;
}

void WeaponCloudsSource::Simulate(Vector3Par pos, Vector3Par speed, float density, float deltaT)
{
    if (_timeToLive < 0)
    {
        return;
    }
    _timeToLive -= deltaT;

    if (density < 0.01)
    {
        return; // no dust
    }
    _nextTime -= deltaT;
    while (_nextTime <= 0)
    {
        const Camera& camera = *GLOB_SCENE->GetCamera();
        float dist = camera.Position().Distance(pos);
        float invZoom = camera.Left();

        _generalize = dist * invZoom * GScene->GetSmokeGeneralization();

        saturate(_generalize, MinGeneralize, _maxGeneralize);
        _nextTime += _interval * _generalize * _generalize;

        const float size = GetSize();
        const float size2 = 2 * size;
        const float size05 = 0.5 * size;
        Vector3 cSpeed((GRandGen.RandomValue() * (1 + size) - (0.5 + size05)) * 2,
                       GRandGen.RandomValue() * 1 + size2 * 1,
                       (GRandGen.RandomValue() * (1 + size) - (0.5 + size05)) * 2);
        const float sourceSize = GetSourceSize();
        Vector3 offset((GRandGen.RandomValue() * 2 - 1) * sourceSize, (GRandGen.RandomValue() * 2 - 1) * sourceSize,
                       (GRandGen.RandomValue() * 2 - 1) * sourceSize);
        float cSize = floatMax(size, size * 3 * density);
        CloudletSource::SetSize((GRandGen.RandomValue() + 2) * cSize);
        // simulate cloudlet source
        Cloudlet* cloudlet = Drop(pos + offset, speed, &pos);

        float newSize = GetSize() * _generalize * (0.5 + 1.0 * GRandGen.RandomValue());
        cloudlet->SetGrowUp(_cloudletGrowUp, newSize);
        Vector3 dir = cloudlet->Position() - pos;
        saturateMax(dir[1], 0);

        float speed2 = 4.0 * dir.Size();
        saturateMin(speed2, 25);
        dir.Normalize();

        cloudlet->SetSpeed(speed + speed2 * dir);

        cloudlet->SetClimbRate(_cloudletAccY * density * 1.5, _cloudletMinYSpeed, _cloudletMaxYSpeed);
        if (_windDrift)
        {
            Vector3Val wind = LegacySmokeWind(pos, _windCoef); // SMK-033
            cloudlet->SetSideSpeed(wind.X(), wind.Z(), _sideFriction, _sideFriction);
            // SMOKE-WIND: and keeps following it (LegacySmokeWind is zero indoors: none there)
            if (wind.SquareSize() > 1e-6f)
                cloudlet->SetSideWindCoef(_windCoef);
        }
        else
        {
            cloudlet->SetSideSpeed(0, 0, 1.5, 1.5);
        }
        GLOB_WORLD->AddCloudlet(cloudlet);
    }
}

LSError WeaponCloudsSource::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("timeToLive", _timeToLive, 1))
    return LSOK;
}

WeaponLightSource::WeaponLightSource()
{
    Init();
}

void WeaponLightSource::Init()
{
    _timeToLight = -1;
    _invTotalTimeToLight = 0;
    _lightIntensity = 0;
    _lightMGun = false;
    _muzzlePulse = false;
}

void WeaponLightSource::Start(float time, float intensity, bool mGun)
{
    if (_muzzlePulse) _light.Free(); // switching source kind never reuses the pulse subclass
    _muzzlePulse = false;
    float lightTime = time * 3;
    _timeToLight = lightTime;
    _invTotalTimeToLight = 1 / lightTime;
    _lightIntensity = intensity;
    _lightMGun = mGun;
}

void WeaponLightSource::StartMuzzle(Vector3Par actualMuzzlePosition)
{
    static const bool enabled = [] {
        const char* value = std::getenv("POSEIDON_MUZZLE_LIGHT");
        return !(value && value[0] == '0');
    }();
    if (!enabled)
    {
        Start(0.05f, 0.004f, true); // exact previous light; sprite/smoke/shot stay unchanged
        return;
    }
    if (!_muzzlePulse) _light.Free();
    _muzzlePulse = true;
    // Preserve the legacy infantry housekeeping/random-call schedule. Visible
    // energy expires independently after 110ms inside the actual point light.
    _timeToLight = 0.05f * 3.0f;
    _invTotalTimeToLight = 1.0f / _timeToLight;
    _lightIntensity = 0.004f;
    _lightMGun = true;
    if (!(ENGINE_CONFIG.lights & LIGHT_EXPLO) || !GLOB_SCENE) return;
    if (!_light)
    {
        _light = new MuzzleFlashLight();
        GLOB_SCENE->AddLight(_light);
    }
    static_cast<MuzzleFlashLight*>(_light.GetRef())->Trigger(actualMuzzlePosition);
    static const bool trace = [] {
        const char* value = std::getenv("POSEIDON_MUZZLE_LIGHT_TRACE");
        return value && value[0] == '1';
    }();
    if (trace)
        LOG_INFO(Graphics, "MUZZLE_LIGHT event=bullet timeMs={} pos={:.3f},{:.3f},{:.3f} lifeMs={} core={:.2f} reach={:.2f} daylight=true immediate=true active={}",
                 Glob.time.toInt(), actualMuzzlePosition.X(), actualMuzzlePosition.Y(), actualMuzzlePosition.Z(),
                 MuzzleFlashPulse::LifetimeMs, MuzzleFlashPulse::CoreMetres,
                 MuzzleFlashPulse::CoreMetres * MuzzleFlashPulse::EndScale, _light->IsOn());
}

bool WeaponLightSource::Active() const
{
    return _timeToLight >= 0 || _light;
}

void WeaponLightSource::Simulate(Vector3Par pos, float deltaT)
{
    if (_muzzlePulse)
    {
        if (_timeToLight < 0)
            _light.Free();
        else
        {
            _timeToLight -= deltaT;
            if (ENGINE_CONFIG.lights & LIGHT_EXPLO)
            {
                // Keep exactly the legacy cosmetic RNG draw so firing/recoil's
                // shared random stream does not shift when illumination changes.
                (void)GRandGen.PlusMinus(0.8, 0.2);
                // The pulse belongs to the actual fired muzzle/pose, not a
                // weapon selected after the shot or a later AI simulation pose.
            }
            else _light.Free();
        }
        return;
    }
    if (_timeToLight < 0)
    {
        _light.Free();
    }
    else
    {
        _timeToLight -= deltaT;
        // simulate light
        if (ENGINE_CONFIG.lights & LIGHT_EXPLO)
        {
            if (!_light)
            {
                _light = new LightPoint(FireColor, FireAmbient);
                GLOB_SCENE->AddLight(_light);
            }
            if (_light)
            {
                float animation = _timeToLight * _invTotalTimeToLight;
                float intensity = _lightIntensity;
                if (_lightMGun)
                {
                    intensity *= GRandGen.PlusMinus(0.8, 0.2);
                }
                else
                {
                    intensity *= (0.5 - fabs(animation - 0.5)) * 2.0 * _lightIntensity;
                }

                saturateMax(intensity, 0);
                _light->SetPosition(pos);
                _light->SetBrightness(intensity);
            }
        }
    }
}

LSError WeaponLightSource::Serialize(ParamArchive& ar)
{
    // A transient muzzle flash must not become a long-range legacy light after
    // load. Keep the existing archive fields, saving this cosmetic pulse inactive.
    float time = _muzzlePulse ? -1.0f : _timeToLight;
    float inverse = _muzzlePulse ? 0.0f : _invTotalTimeToLight;
    float intensity = _muzzlePulse ? 0.0f : _lightIntensity;
    PARAM_CHECK(ar.Serialize("timeToLight", time, 1))
    PARAM_CHECK(ar.Serialize("invTotalTimeToLight", inverse, 1))
    PARAM_CHECK(ar.Serialize("lightIntensity", intensity, 1))
    if (ar.IsLoading())
    {
        _light.Free();
        _muzzlePulse = false;
        _timeToLight = time;
        _invTotalTimeToLight = inverse;
        _lightIntensity = intensity;
    }

    return LSOK;
}

WeaponFireSource::WeaponFireSource(float interval) : WeaponCloudsSource(GLOB_SCENE->Preloaded(CloudletFire), interval)
{
    Init();
}

WeaponFireSource::WeaponFireSource(LODShapeWithShadow* shape, float interval) : WeaponCloudsSource(shape, interval)
{
    Init();
}

void WeaponFireSource::Init()
{
    _generalizeFactor = 1;
    SetSize(0.5, 0.5);
    SetClimbRate(+0.4, +0.2, +0.8);
    SetFades(0.2, 0.01, 0.5);
    SetTimes(0.2, 1.0);
}

LSError WeaponFireSource::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(base2::Serialize(ar))
    return LSOK;
}

void WeaponFireSource::Simulate(Vector3Par pos, Vector3Par speed, float density, float deltaT)
{
    // simulate light
    base2::Simulate(pos, deltaT);
    // simulate clouds
    base::Simulate(pos, speed, density, deltaT);
}

void WeaponFireSource::Start(float time, float intensity, bool lightMGun)
{
    base2::Start(time, intensity, lightMGun);
    base::Start(time);
}

bool WeaponFireSource::Active() const
{
    return _timeToLive >= 0 || base2::Active();
}

DEFINE_FAST_ALLOCATOR(Crater)
DEFINE_CASTING(Crater)

Crater::Crater(LODShapeWithShadow* shape, VehicleNonAIType* type, float timeToLive, float size, bool smoke, bool blood,
               bool water)
    : Smoke(shape, type, timeToLive, timeToLive)
{
    Init(timeToLive, size, smoke, blood, water);
}

void Crater::Init(float timeToLive, float size, bool smoke, bool blood, bool water)
{
    _isSmoke = smoke;
    _isWater = water;
    _isBlood = blood && ENGINE_CONFIG.blood;
    _size = size;
    _dust.SetSmokeShadow(_isSmoke && !_isBlood && !_isWater);

    // set crater parameters
    SetFades(0.1, timeToLive * 0.6);
    if (_isBlood)
    {
        // blood
        _dustTimeToLive = 0.1;
        _dust.Load(Pars >> "CfgCloudlets" >> "CraterBlood");

        float angle = 2.0 * H_PI * GRandGen.RandomValue();
        Vector3 dir(sin(angle), 0, cos(angle));

        _dust.SetSpeed(-VUp * 0.5 + dir * 0.5);
        _dust.SetWindCoef(0);
    }
    else if (_isWater)
    {
        // water
        _dustTimeToLive = 0.3;
        _dust.Load(Pars >> "CfgCloudlets" >> "CraterWater");
        _dust.SetSpeed(3.0 * VUp);
        _dust.SetWindCoef(0.1);
    }
    else if (_isSmoke)
    {
        // big explosion
        float timeSize = floatMin(size * 2, timeToLive);
        saturate(timeSize, 0.2, 1.0);
        _dustTimeToLive = timeSize;
        _dust.Load(Pars >> "CfgCloudlets" >> "CraterDustBig");
        _dust.SetSpeed(VUp * 10 * size);
        _dust.SetSize(size, size * 1.5);
        // set smoke parameters
        float cloudletSize = size;
        saturate(cloudletSize, 0.5, 1.2);
        _smoke1.Load(Pars >> "CfgCloudlets" >> "CraterSmoke1");
        _smoke1.SetSize(2.0 * cloudletSize, 1.5 * size);
        _smoke1.SetColor(_smoke1.GetColor() * GRandGen.RandomValue());
        _smoke2.Load(Pars >> "CfgCloudlets" >> "CraterSmoke2");
        _smoke2.SetSize(2.0 * cloudletSize, 1.5 * size);
        _smoke2.SetColor(_smoke2.GetColor() * (0.6 + 0.4 * GRandGen.RandomValue()));
        _smoke3.Load(Pars >> "CfgCloudlets" >> "CraterSmoke3");
        _smoke3.SetSize(1.0 * cloudletSize, 1.5 * size);
        _smoke3.SetColor(_smoke3.GetColor() * (0.6 + 0.4 * GRandGen.RandomValue()));
    }
    else
    {
        // small explosion
        float timeSize = floatMin(size * 100, timeToLive);
        saturate(timeSize, 0.2, 2.0);

        _dustTimeToLive = 0.1 * timeSize;

        _dust.Load(Pars >> "CfgCloudlets" >> "CraterDustSmall");
        _dust.SetFades(0.6 * timeSize, 0, 0.6 * timeSize);
        _dust.SetTimes(0.2 * timeSize, 1.0 * timeSize);

        _dust.SetSpeed(VUp * 2 * timeSize);
        _dust.SetClimbRate(-3.8, -20 * timeSize, 10 * timeSize);
        _dust.SetSize(20 * size, 2 * size);
    }
}

void Crater::Simulate(float deltaT, SimulationImportance prec)
{
    // consider: server-side simulation?
    if (prec > SimulateVisibleFar)
    {
        _delete = true;
        return;
    }
    // SMOKE-LESS: a big burst's crater smoke is the volumetric fire's where that draws it
    if (_isSmoke && !BlastSpritesReplaced(Position()))
    {
        _smoke1.Simulate(Position(), Speed(), deltaT, prec);
        _smoke2.Simulate(Position(), Speed(), deltaT, prec);
        _smoke3.Simulate(Position(), Speed(), deltaT, prec);
    }
    if (_dustTimeToLive > 0)
    {
        const float scale = 0.8;
        Vector3 up((GRandGen.RandomValue() * 6 * scale - 3 * scale) * _size, 10 * scale * _size,
                   (GRandGen.RandomValue() * 6 * scale - 3 * scale) * _size);
        float density = floatMax(_size, 0.02);
        _dustTimeToLive -= deltaT;
        if (!_isSmoke)
        {
            _dust.Simulate(Position(), Speed() + up, density, deltaT);
        }
    }
    Smoke::Simulate(deltaT, prec);
}

LSError Crater::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("isSmoke", _isSmoke, 1, false))
    PARAM_CHECK(ar.Serialize("isBlood", _isBlood, 1, false))
    PARAM_CHECK(ar.Serialize("isWater", _isWater, 1, false))
    PARAM_CHECK(ar.Serialize("smoke", _smoke1, 1))
    PARAM_CHECK(ar.Serialize("smoke2", _smoke2, 1))
    PARAM_CHECK(ar.Serialize("smoke3", _smoke3, 1))
    PARAM_CHECK(ar.Serialize("dust", _dust, 1))
    // Reconstruct from existing crater flags, including saves predating this policy.
    _dust.SetSmokeShadow(_isSmoke && !_isBlood && !_isWater);
    PARAM_CHECK(ar.Serialize("size", _size, 1))
    PARAM_CHECK(ar.Serialize("dustTimeToLive", _dustTimeToLive, 1))
    return LSOK;
}

NetworkMessageType Crater::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCCreate:
            return NMTCreateCrater;
        case NMCUpdateDammage:
        case NMCUpdateGeneric:
            return NMTNone;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesCreateCrater : public IndicesCreateVehicle
{
    typedef IndicesCreateVehicle base;

  public:
    int timeToLive;
    int size;
    int isSmoke;
    int isBlood;
    int isWater;
    int alpha;

    IndicesCreateCrater();
    NetworkMessageIndices* Clone() const override { return new IndicesCreateCrater; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesCreateCrater::IndicesCreateCrater()
{
    timeToLive = -1;
    size = -1;
    isSmoke = -1;
    isBlood = -1;
    isWater = -1;
    alpha = -1;
}

void IndicesCreateCrater::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(timeToLive)
    SCAN(size)
    SCAN(isSmoke)
    SCAN(isBlood)
    SCAN(isWater)
    SCAN(alpha)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesCreateCrater()
{
    return new Poseidon::IndicesCreateCrater();
}
namespace Poseidon
{

NetworkMessageFormat& Crater::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCCreate:
            base::CreateFormat(cls, format);
            format.Add("timeToLive", NDTFloat, NCTNone, DEFVALUE(float, 20), DOC_MSG("Time to live"));
            format.Add("size", NDTFloat, NCTNone, DEFVALUE(float, 1), DOC_MSG("Size"));
            format.Add("isSmoke", NDTBool, NCTNone, DEFVALUE(bool, true), DOC_MSG("Source of smoke"));
            format.Add("isBlood", NDTBool, NCTNone, DEFVALUE(bool, false), DOC_MSG("Source of blood"));
            format.Add("isWater", NDTBool, NCTNone, DEFVALUE(bool, false), DOC_MSG("Source of water"));
            format.Add("alpha", NDTFloat, NCTNone, DEFVALUE(float, 1), DOC_MSG("Transparency"));
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError Crater::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCCreate:
            if (ctx.IsSending())
            {
                TMCHECK(base::TransferMsg(ctx))

                PoseidonAssert(dynamic_cast<const IndicesCreateCrater*>(ctx.GetIndices()))
                    const IndicesCreateCrater* indices = static_cast<const IndicesCreateCrater*>(ctx.GetIndices());

                ITRANSF(timeToLive)
                ITRANSF(size)
                ITRANSF(isSmoke)
                ITRANSF(isBlood)
                ITRANSF(isWater)
                ITRANSF(alpha)
            }
            break;
        default:
            TMCHECK(base::TransferMsg(ctx))
            break;
    }
    return TMOK;
}

Crater* Crater::CreateObject(NetworkMessageContext& ctx)
{
    Vehicle* veh = base::CreateObject(ctx);
    Crater* crater = dyn_cast<Crater>(veh);
    if (!crater)
    {
        return nullptr;
    }

    PoseidonAssert(dynamic_cast<const IndicesCreateCrater*>(ctx.GetIndices())) const IndicesCreateCrater* indices =
        static_cast<const IndicesCreateCrater*>(ctx.GetIndices());

    float timeToLive, size, alpha;
    bool smoke, blood, water;
    if (ctx.IdxTransfer(indices->timeToLive, timeToLive) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->size, size) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->isSmoke, smoke) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->isBlood, blood) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->isWater, water) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->alpha, alpha) != TMOK)
    {
        return nullptr;
    }

    crater->SetTimeToLive(timeToLive);
    crater->_animationSpeed = 1.0 / timeToLive;
    crater->SetAlpha(alpha);
    crater->Init(timeToLive, size, smoke, blood, water);
    return crater;
}

DEFINE_FAST_ALLOCATOR(CraterOnVehicle)
DEFINE_CASTING(CraterOnVehicle)

CraterOnVehicle::CraterOnVehicle(LODShapeWithShadow* shape, VehicleNonAIType* type, float timeToLive, float size,
                                 Object* vehicle, Vector3Par position, Vector3Par direction)
    : Crater(shape, type, timeToLive, size, false, dyn_cast<VehicleWithBrain>(vehicle) != nullptr),
      AttachedOnVehicle(vehicle, position, direction)
{
    if (_vehicle != nullptr)
    {
        Matrix4 toWorld = _vehicle->WorldTransform();
        Matrix4 transf;
        transf.SetPosition(toWorld.FastTransform(_pos));
        transf.SetDirectionAndUp(toWorld.Rotate(_dir), toWorld.DirectionUp());
        Vehicle::SetTransform(transf);
    }
}

// used for serialization only
CraterOnVehicle::CraterOnVehicle(LODShapeWithShadow* shape, VehicleNonAIType* type)
    : Crater(shape, type), AttachedOnVehicle(nullptr, VZero, VForward)
{
    if (_vehicle != nullptr)
    {
        Matrix4 toWorld = _vehicle->WorldTransform();
        Matrix4 transf;
        transf.SetPosition(toWorld.FastTransform(_pos));
        transf.SetDirectionAndUp(toWorld.Rotate(_dir), toWorld.DirectionUp());
        Vehicle::SetTransform(transf);
    }
}

void CraterOnVehicle::UpdatePosition()
{
    if (_vehicle != nullptr)
    {
        Matrix4 toWorld = _vehicle->WorldTransform();
        Matrix4 transf;
        transf.SetPosition(toWorld.FastTransform(_pos));
        transf.SetDirectionAndUp(toWorld.Rotate(_dir), toWorld.DirectionUp());
        Move(transf);
    }
}

LSError CraterOnVehicle::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(AttachedOnVehicle::Serialize(ar))
    PARAM_CHECK(Crater::Serialize(ar))
    return LSOK;
}

NetworkMessageType CraterOnVehicle::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCCreate:
            return NMTCreateCraterOnVehicle;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesCreateCraterOnVehicle : public IndicesCreateCrater
{
    typedef IndicesCreateCrater base;

  public:
    int vehicle;
    int pos;
    int dir;

    IndicesCreateCraterOnVehicle();
    NetworkMessageIndices* Clone() const override { return new IndicesCreateCraterOnVehicle; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesCreateCraterOnVehicle::IndicesCreateCraterOnVehicle()
{
    vehicle = -1;
    pos = -1;
    dir = -1;
}

void IndicesCreateCraterOnVehicle::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(vehicle)
    SCAN(pos)
    SCAN(dir)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesCreateCraterOnVehicle()
{
    return new Poseidon::IndicesCreateCraterOnVehicle();
}
namespace Poseidon
{

NetworkMessageFormat& CraterOnVehicle::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCCreate:
            base::CreateFormat(cls, format);
            format.Add("vehicle", NDTRef, NCTNone, DEFVALUENULL, DOC_MSG("Attached vehicle (where this crater is)"));
            format.Add("pos", NDTVector, NCTNone, DEFVALUE(Vector3, VZero), DOC_MSG("Position on vehicle"));
            format.Add("dir", NDTVector, NCTNone, DEFVALUE(Vector3, VUp), DOC_MSG("Orientation on vehicle"));
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError CraterOnVehicle::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCCreate:
            if (ctx.IsSending())
            {
                TMCHECK(base::TransferMsg(ctx))
            }
            {
                PoseidonAssert(dynamic_cast<const IndicesCreateCraterOnVehicle*>(ctx.GetIndices()))
                    const IndicesCreateCraterOnVehicle* indices =
                        static_cast<const IndicesCreateCraterOnVehicle*>(ctx.GetIndices());

                ITRANSF_REF(vehicle)
                ITRANSF(pos)
                ITRANSF(dir)
            }
            break;
        default:
            TMCHECK(base::TransferMsg(ctx))
            break;
    }
    return TMOK;
}

CraterOnVehicle* CraterOnVehicle::CreateObject(NetworkMessageContext& ctx)
{
    base* veh = base::CreateObject(ctx);
    CraterOnVehicle* crater = dyn_cast<CraterOnVehicle>(veh);
    if (!crater)
    {
        return nullptr;
    }

    if (crater->TransferMsg(ctx) != TMOK)
    {
        return nullptr;
    }
    return crater;
}

DEFINE_FAST_ALLOCATOR(Slop)
DEFINE_CASTING(Slop)

Slop::Slop(LODShapeWithShadow* shape, VehicleNonAIType* type, const Matrix4& trans, float timeToLive, float size)
    : Smoke(shape, type, timeToLive, timeToLive)
{
    _growSize = 0;
    _origTransform = trans;

    Init(timeToLive, size);
}

void Slop::Init(float timeToLive, float size)
{
    float fadeIn = 0;
    float fadeOut = 0.25 * timeToLive;
    SetFades(fadeIn, fadeOut);

    float growUp = 0.11 * timeToLive;
    SetGrowUp(growUp, size);

    SetTimeToLive(timeToLive - fadeIn - fadeOut);
}

void Slop::Simulate(float deltaT, SimulationImportance prec)
{
    _animation += deltaT * _animationSpeed;
    if (_animation >= 1.0)
    {
        _animation = 1.0;
    }

    if (_growUpTime > 0)
    {
        _growSize = 1 - _growUpTime * _growUpInv;
        _growUpTime -= deltaT;
    }
    else
    {
        _growSize = 1;
    }

    float scale = _growSize * _size;
    saturateMax(scale, 0.1);

    Matrix4 trans;
    trans.SetOrientation(_origTransform.Orientation() * scale);
    trans.SetPosition(_origTransform.Position());
    SetTransform(trans);

    if (_fadeInTime > 0)
    {
        _fadeValue = 1 - _fadeInTime * _fadeInInv;
        _fadeInTime -= deltaT;
    }
    else if (_timeToLive > 0)
    {
        _fadeValue = 1.0;
        _timeToLive -= deltaT;
    }
    else if (_fadeOutTime > 0)
    {
        _fadeValue = _fadeOutTime * _fadeOutInv;
        _fadeOutTime -= deltaT;
        _firstLoop = false; // if fading is valid, we never wait for loop
    }
    else
    {
        if (_firstLoop)
        {
            _fadeValue = 1;
        }
        else
        {
            _fadeValue = 0;
            _invisible = true;
            _delete = true;
        }
    }
    int alpha255 = toIntFloor(_alpha * _fadeValue * 255);
    saturate(alpha255, 0, 255);
    _constantColor = PackedColorRGB(_constantColor, alpha255);

    Entity::Simulate(deltaT, prec);
}

DEFINE_FAST_ALLOCATOR(Explosion)

// Lazy initialization to avoid SIOF
static const RStringB& GetExplosionName()
{
    static const RStringB ExplosionName = "Explosion";
    return ExplosionName;
}

DEFINE_CASTING(Explosion)

// SMOKE-LESS: a rocket or shell that strikes an object goes off at hit x 0.001 (the ground: x 0.003),
// 0.3 to 0.6 for the usual ones, and had no fireball below 0.5 -- only the sprite cloud. From 0.3 up
// the burst is the volumetric one; a hand grenade (0.25) still flashes and throws dust.
static constexpr float FireballMinSize = 0.3f;

// WGR_DUDEX_VFX=1: MrDudeX's smoke/fire/spark look (renderer fire/mod.rs dudex_vfx). Owner, 2026-11-18
// "lass unseren rauch": off by default, so BLAST-FLASH and its 30 Hz light are his look only.
static bool DudexVfx()
{
    static const bool on = []
    {
        const char* v = std::getenv("WGR_DUDEX_VFX");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    return on;
}

Explosion::Explosion(LODShapeWithShadow* shape, Vehicle* owner, float duration)
    : Vehicle(nullptr, VehicleTypes.New(GetExplosionName()), -1), _soundDone(false), _exSize(duration), _owner(owner)
{
    // BLAST-FLASH (WGR_DUDEX_VFX=1): 30 steps a second, not 5 -- the flash lives a tenth of a second
    SetSimulationPrecision(DudexVfx() ? 1.0 / 30 : 1.0 / 5);
    float coef = (1.0 / 0.6) * _exSize;
    float invCoef = 1.0 / coef;
    _fire.Load(Pars >> "CfgCloudlets" >> "Explosion");
    _fire.SetSize(_fire.GetSize(), coef * _fire.GetSourceSize());
    // SMOKE-LESS: fewer of the 2001 sprite puffs by the blast-smoke share
    _fire.SetInterval(Square(invCoef) * _fire.GetInterval() / BlastSmokeAmount());
    _fire.Start(duration * 0.05);
    // BLAST-FLASH (WGR_DUDEX_VFX=1): the light outlives the burst by its afterglow
    _minLightTime = DudexVfx() ? 0.9 : 0.2;
}

Explosion::~Explosion() = default;

void Explosion::Simulate(float deltaT, SimulationImportance prec)
{
    _minLightTime -= deltaT;
    // BOOM-SHAKE: the blast's pressure wave reaches the camera and jolts the view
    if (!_shakeSent)
    {
        _shakeSent = true;
        AddCameraShake(Position(), _exSize);
        // SHOCKWAVE (WGR_SHOCKWAVE): and the shell of air it compresses (BlastWaves.hpp)
        BlastWaves::Instance().AddExplosion(Position(), _exSize);
    }
    // FIRE-001: a big blast (a shell, a rocket: size 0.5 .. 1) also gets a short volumetric
    // fireball on the ground under it. Grenades and small charges (size 0.25 .. 0.5) do not:
    // they flash and throw dust, they do not burn.
    if (!_fireVolumeSpawned && FireVolumesEnabled())
    {
        _fireVolumeSpawned = true;
        LOG_INFO(World, "Explosion: size {:.2f} at [{:.1f},{:.1f},{:.1f}], fireball {}", _exSize, Position().X(),
                 Position().Y(), Position().Z(), _exSize >= FireballMinSize ? "yes" : "no");
        if (_exSize >= FireballMinSize)
        {
            const Vector3 p = Position();
            const float ground = GLandscape ? GLandscape->SurfaceY(p.X(), p.Z()) : p.Y();
            const float size = std::min(_exSize, 1.0f);
            // BOOM-001: a burst at the ground is a ball sitting on it, not a ring flattened
            // against it: the ball's centre half a radius up
            // (owner, 2026-10-18: "the fireball needs to be bigger") -- free: the solver box is a
            // fixed cell count whatever its size, so a bigger ball costs the same to simulate
            // SMOKE-LESS (r30: a shell's ball stood 7 m across over the pillar for two seconds, an even
            // orange balloon): below a blast-smoke share of 1 the ball is 0.62 of that across and burns
            // 0.6 as long -- a flash and a roll of fire, then its smoke.
            const bool less = BlastSmokeAmount() < 0.99f;
            const float radius = (1.2f + 2.8f * size) * (less ? 0.62f : 1.0f);
            // a burst against a wall or in the air is a ball where it went off (owner, 2026-10-19:
            // "when i shoot at a wall, the fireball can not come from the ground"); one at the
            // ground sits on it
            const bool raised = p.Y() - ground > 1.0f;
            const float baseY = raised ? p.Y() : std::max(ground + 0.5f * radius, p.Y() - 1.5f);
            // (the soot stays near its share: it is what laces the fire dark, and it thins fast now)
            SpawnFireVolume(Vector3(p.X(), baseY, p.Z()), radius, 0.6f * std::max(BlastSmokeAmount(), 0.75f),
                            (0.6f + 0.8f * size) * (less ? 0.6f : 1.0f), FireKindExplosion);
            // GRASS-FIRE: a fireball on dry grass sets it alight here and there (a shell goes off a
            // metre or so up: "raised" is for a wall or an air burst)
            if (p.Y() - ground < 4.0f)
                IgniteGrass(Vector3(p.X(), ground, p.Z()), std::max(0.5f * radius, 2.5f), 0.3f + 0.3f * size);
            // FIRE-SMOULDER (WGR_FIRE_SMOULDER=seconds): the crater goes on smoking, less and less,
            // grey-brown burnt earth and charge residue rather than the fireball's black soot
            // (SMOKE-LESS: only a burst at the ground leaves a smoking crater; one a few metres up a
            // wall left a dark smudge standing beside it -- r30)
            if (FireSmoulderSeconds() > 0.0f && p.Y() - ground < (less ? 1.0f : 4.0f))
            {
                // a metre up: at the ground the crater's own rim and the debris probe as solids
                // round the source and nothing it gives off survives
                static const float crater[4] = {0.11f, 0.10f, 0.088f, 1.3f};
                SpawnSmoulderVolume(Vector3(p.X(), ground + 1.0f, p.Z()), 0.45f * radius,
                                    FireSmoulderSeconds() * (0.6f + 0.4f * size), crater);
            }
        }
    }

    if (prec > SimulateInvisibleNear)
    {
        _delete = true;
    }
    else
    {
        // SMOKE-LESS: the burst's sprite cloud only where the volumetric fireball does not stand in for it
        // (a hand grenade too: its "black cloud" through r31 was this sprite cloud, drawn through the
        // froxel grid -- not its thrown earth, which three builds of thinning never changed)
        const bool volumetric = BlastSpritesReplaced(Position());
        if (_fire.Active() && volumetric)
            _fire.Start(-1.0f);
        if (_fire.Active())
        {
            _fire.Simulate(Position(), Speed(), _exSize * 0.7, deltaT);
        }
        if (!_fire.Active() && _minLightTime <= 0)
        {
            _delete = true;
        }
    }

    if (_delete || !_fire.Active())
    {
        if (GLOB_WORLD->CameraOn() == this && _owner != nullptr)
        {
            GLOB_WORLD->SwitchCameraTo(_owner, GLOB_WORLD->GetCameraType());
        }
    }

    if ((_fire.Active() || _minLightTime > 0) && prec <= SimulateInvisibleNear && (ENGINE_CONFIG.lights & LIGHT_EXPLO))
    {
        if (!_light)
        {
            _light = new LightPoint(HBlack, HBlack);
            GLOB_SCENE->AddLight(_light);
        }
        if (_light)
        {
            // BLAST-FLASH (VFX project, 2026-11-21; reference: RedefineFX rocket launcher, frame by frame):
            // the first two tenths of a second wash the whole wall round the hit orange -- a white-yellow
            // flash that drops within a tenth of a second, then the fireball's orange glow for half a
            // second more. The 2001 light was white 1.0 with a 500 m reach and, not marked visible by
            // day, drew nothing in daylight at all (r70: no light on the wall). Intensity in the colour,
            // reach 6-16 m, the day boost of the fire lights (SmokeVolume::UpdateFireLight).
            // POSEIDON_BLAST_FLASH=gain (default 0 = the 2001 light; 4 under WGR_DUDEX_VFX=1 -- r73 at 14
            // washed the whole wall white). The env var overrides either default.
            static const float flashGain = []
            {
                const char* v = std::getenv("POSEIDON_BLAST_FLASH");
                return v && *v ? std::max(0.0f, float(std::atof(v))) : (DudexVfx() ? 4.0f : 0.0f);
            }();
            _flashAge += deltaT;
            if (flashGain > 0.0f)
            {
                float dayBoost = 2.5f;
                if (GScene && GScene->MainLight())
                    dayBoost = 2.5f - 1.5f * std::clamp(GScene->MainLight()->NightEffect(), 0.0f, 1.0f);
                const float size = std::clamp(_exSize, 0.15f, 1.5f);
                const float hot = std::exp(-_flashAge / 0.07f);
                const float glow = 0.22f * std::exp(-_flashAge / 0.45f);
                const float intensity = flashGain * size * dayBoost * (hot + glow);
                // white-yellow while it flashes, orange as it glows
                const float w = std::clamp(hot / (hot + glow + 1e-4f), 0.0f, 1.0f);
                const Color tint(1.0f, 0.55f + 0.33f * w, 0.18f + 0.5f * w, 1.0f);
                _light->SetDaylightVisible(true);
                _light->SetPosition(Position());
                _light->SetDiffuse(tint * intensity);
                _light->SetAmbient(tint * (0.15f * intensity));
                _light->SetBrightness((6.0f + 10.0f * size) / 50.0f);
            }
            else
            {
                float intensity = 1.0;
                saturateMax(intensity, 0);
                _light->SetPosition(Position());
                _light->SetDiffuse(ExploColor * intensity);
                _light->SetAmbient(ExploAmbient * intensity);
                _light->SetBrightness(10 * _exSize);
            }
        }
    }
    else
    {
        _light.Free();
    }
}

void Explosion::Sound(bool inside, float deltaT) {}

LSError Explosion::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(ar.Serialize("_fire", _fire, 1))
    PARAM_CHECK(ar.Serialize("_soundDone", _soundDone, 1))
    /* Note: ?? serialize
    float _exSize;
    Ref<LightPoint> _light;
    OLink<Vehicle> _owner; // who owned the shot
    */
    return LSOK;
}

NetworkMessageType Explosion::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCCreate:
            return NMTCreateExplosion;
        case NMCUpdateGeneric:
        case NMCUpdateDammage:
            return NMTNone;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesCreateExplosion : public IndicesCreateVehicle
{
    typedef IndicesCreateVehicle base;

  public:
    int owner;
    int duration;

    IndicesCreateExplosion();
    NetworkMessageIndices* Clone() const override { return new IndicesCreateExplosion; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesCreateExplosion::IndicesCreateExplosion()
{
    owner = -1;
    duration = -1;
}

void IndicesCreateExplosion::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(owner)
    SCAN(duration)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesCreateExplosion()
{
    return new Poseidon::IndicesCreateExplosion();
}
namespace Poseidon
{

NetworkMessageFormat& Explosion::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCCreate:
            base::CreateFormat(cls, format);
            format.Add("owner", NDTRef, NCTNone, DEFVALUENULL, DOC_MSG("Who is responsible for explosion"));
            format.Add("duration", NDTFloat, NCTNone, DEFVALUE(float, 1), DOC_MSG("Duration of explosion"));
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError Explosion::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCCreate:
            if (ctx.IsSending())
            {
                TMCHECK(base::TransferMsg(ctx))

                PoseidonAssert(dynamic_cast<const IndicesCreateExplosion*>(ctx.GetIndices()))
                    const IndicesCreateExplosion* indices =
                        static_cast<const IndicesCreateExplosion*>(ctx.GetIndices());

                ITRANSF_REF(owner)
                TMCHECK(ctx.IdxTransfer(indices->duration, _exSize))
            }
            break;
        default:
            TMCHECK(base::TransferMsg(ctx))
            break;
    }
    return TMOK;
}

Explosion* Explosion::CreateObject(NetworkMessageContext& ctx)
{
    base* veh = base::CreateObject(ctx);
    Explosion* explosion = dyn_cast<Explosion>(veh);
    if (!explosion)
    {
        return nullptr;
    }

    PoseidonAssert(dynamic_cast<const IndicesCreateExplosion*>(ctx.GetIndices()))
        const IndicesCreateExplosion* indices = static_cast<const IndicesCreateExplosion*>(ctx.GetIndices());

    float duration;
    if (ctx.IdxTransferRef(indices->owner, explosion->_owner) != TMOK)
    {
        return nullptr;
    }
    if (ctx.IdxTransfer(indices->duration, duration) != TMOK)
    {
        return nullptr;
    }
    explosion->_exSize = duration;
    float invDuration = 1.0 / duration;
    explosion->_fire.SetSize(explosion->_fire.GetSize(), duration * explosion->_fire.GetSourceSize());
    explosion->_fire.SetInterval(Square(invDuration) * explosion->_fire.GetInterval());
    explosion->_fire.Start(duration * 0.05);
    return explosion;
}

RString GetString(const ParamEntry& cls, const char* name);

DEFINE_FAST_ALLOCATOR(CParticle)

CParticle::CParticle(LODShapeWithShadow* Shape, RString AnimationName, EParticleType PType, float TimerPeriod,
                     float LifeTime, Vector3Par Position, Vector3Par MoveVelocity, float RotationVelocity, float Weight,
                     float Volume, float Rubbing, AutoArray<float> Size, AutoArray<Color> PColor,
                     AutoArray<float> AnimationPhase, float RandomDirectionPeriod, float RandomDirectionIntensity,
                     RString OnTimerScript, RString BeforeDestroyScript)
    : Vehicle(Shape, SmokeType(), -1)
{
    // Create random orientation
    Matrix3 RX;
    RX.SetRotationX(((float)rand() / RAND_MAX) * 2.0f * H_PI);
    Matrix3 RY;
    RY.SetRotationY(((float)rand() / RAND_MAX) * 2.0f * H_PI);
    Matrix3 RZ;
    RZ.SetRotationZ(((float)rand() / RAND_MAX) * 2.0f * H_PI);
    Matrix3 Orientation = RZ * RY * RX;

    // Create random axis to rotate around
    Vector3 Dir(((float)rand()) / RAND_MAX, ((float)rand()) / RAND_MAX, ((float)rand()) / RAND_MAX);
    Vector3 Up;
    // The unlikely case - all 3 scalars are set to 0 - we will take a x axis (or anything else)
    if ((Dir[0] == 0.0f) && (Dir[1] == 0.0f) && (Dir[2] == 0.0f))
    {
        Dir[0] = 1.0f;
        Up = Vector3(0.0f, 1.0f, 0.0f);
    }
    else
    {
        Up = Dir.CrossProduct(Vector3(1.0f, 0.0f, 0.0f));
        // The unlikely case - Up lies on the x axis - we will use y axis for the scalar product (or anything else)
        if ((Up[0] == 0.0f) && (Up[1] == 0.0f) && (Up[2] == 0.0f))
        {
            Up = Dir.CrossProduct(Vector3(0.0f, 1.0f, 0.0f));
        }
    }
    Matrix3 RotOrientation0;
    RotOrientation0.SetDirectionAndUp(Dir, Up);
    _InvRotOrientation0 = RotOrientation0.InverseRotation();
    _RotOrientation0_m_Orientation = RotOrientation0 * Orientation;

    // Assign values
    _Type = PType;
    _TimerPeriod = TimerPeriod;
    _Lifetime = LifeTime;
    _Position = Position;
    _MoveVelocity = MoveVelocity;
    _RotationVelocity = RotationVelocity;
    _Weight = Weight;
    _Volume = Volume;
    _Rubbing = Rubbing;
    _Size = Size;
    _Color = PColor;
    _AnimationPhase = AnimationPhase;
    _RandomDirectionPeriod = RandomDirectionPeriod;
    _RandomDirectionIntensity = RandomDirectionIntensity;
    _OnTimerScript = OnTimerScript;
    _BeforeDestroyScript = BeforeDestroyScript;

    // Animation
    if (AnimationName.GetLength() > 0)
    {
        _Skeleton = new Skeleton();
        AnimationRTName Name;
        Name.name = GetAnimationName(AnimationName);
        Name.skeleton = _Skeleton;
        _Animation = new AnimationRT(Name, false);
        _Animation->Prepare(_shape, _Skeleton, _Weights, false);
    }

    // Alpha setting
    const int cloudletSpec = ClampU | ClampV | NoZWrite | IsAlpha | IsAlphaFog | NoShadow | IsColored;
    Shape->OrSpecial(cloudletSpec);

    // Initialize rest of the values
    _Age = 0.0f;
    _Rotation = 0.0f;
    _LastOnTimerScriptCalling = 0.0f;
}

CParticle::~CParticle() = default;

void CParticle::Simulate(float deltaT, SimulationImportance prec)
{
    float ShrinkedAge = _Age / _Lifetime;

    // --- Update age and return in case it exceeded lifetime. ---
    _Age += deltaT;
    if (_Age > _Lifetime)
    {
        // BeforeDestroy script calling
        if (_BeforeDestroyScript != RString(""))
        {
            // Create parameters of the script
            GameArrayType GA(3);
            GA.Resize(3);
            GA[0] = _Position[0];
            GA[1] = _Position[2];
            GA[2] = _Position[1] - GLandscape->SurfaceYAboveWater(_Position.X(), _Position.Z());
            GameValue GV(GA);
            // Create a instance of the script and call it
            Script* script = new Script(_BeforeDestroyScript, GV);
            GWorld->AddScript(script);
        }
        SetDelete();
        return;
    }

    // --- OnTimer script calling ---
    float Age_Minus_TimerPeriod = _Age - _TimerPeriod;
    while (_LastOnTimerScriptCalling < Age_Minus_TimerPeriod)
    {
        if (_OnTimerScript != RString(""))
        {
            // Create parameters of the script
            GameArrayType GA(3);
            GA.Resize(3);
            GA[0] = _Position[0];
            GA[1] = _Position[2];
            GA[2] = _Position[1] - GLandscape->SurfaceYAboveWater(_Position.X(), _Position.Z());
            GameValue GV(GA);
            // Create a instance of the script and call it
            Script* script = new Script(_OnTimerScript, GV);
            GWorld->AddScript(script);
        }
        _LastOnTimerScriptCalling += _TimerPeriod;
    }

    // --- Update position ---
    Vector3 MoveVelocity = _MoveVelocity;
    // Gravity
    MoveVelocity += Vector3(0.0f, -9.81f * deltaT, 0.0f);
    // Wind and rubbing
    Vector3 WindVelocity = GLandscape->GetWind();
    Vector3 WindMoveVelocity = (WindVelocity - _MoveVelocity);
    MoveVelocity += ((WindMoveVelocity * WindMoveVelocity.Size() * _Rubbing) / (_Weight + 1)) * deltaT;
    // Lift vector using lift force
    MoveVelocity += Vector3(0.0f, (_Volume * 9.81f * 1.275 / _Weight) * deltaT, 0.0f);
    // Random value
    if (((float)rand() / RAND_MAX) < (deltaT / _RandomDirectionPeriod))
    {
        float RIntensity = _RandomDirectionIntensity;
        MoveVelocity[0] += ((float)rand() / RAND_MAX) * RIntensity * 2 - RIntensity;
        MoveVelocity[1] += ((float)rand() / RAND_MAX) * RIntensity * 2 - RIntensity;
        MoveVelocity[2] += ((float)rand() / RAND_MAX) * RIntensity * 2 - RIntensity;
    }
    // Update position
    _Position += MoveVelocity * deltaT;
    _MoveVelocity = MoveVelocity;

    // --- Update orientation ---
    float RotationVelocity = _RotationVelocity;
    // Rubbing and weight
    RotationVelocity += (-RotationVelocity * _Rubbing / (_Weight + 1)) * deltaT;
    // Update rotation
    _Rotation += RotationVelocity * deltaT;
    _RotationVelocity = RotationVelocity;
    // Rotation
    Matrix3 RotZ;
    RotZ.SetRotationZ(_Rotation * 2 * H_PI);
    Matrix3 Orientation = _RotOrientation0_m_Orientation * RotZ * _InvRotOrientation0;

    // Size
    float AuxFloat;
    AA_GETVALUELINEAR(_Size, ShrinkedAge, AuxFloat);

    // --- Apply all transformations ---
    Matrix4 Trans;
    Trans.SetIdentity();
    Trans.SetOrientation(Orientation * AuxFloat);
    Trans.SetPosition(_Position);
    SetTransform(Trans);

    // --- Set color ---
    Color AuxColor;
    AA_GETVALUELINEAR(_Color, ShrinkedAge, AuxColor);
    _constantColor = PackedColor(AuxColor);
}

bool CParticle::IsAnimated(int level) const
{
    return true;
}

bool CParticle::IsAnimatedShadow(int level) const
{
    return true;
}

void CParticle::Animate(int level)
{
    // Get phase
    float Phase;
    AA_GETVALUELINEAR(_AnimationPhase, _Age / _Lifetime, Phase);
    // animate all animated textures
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    if (shape->NFaces() <= 0)
    {
        return;
    }
    // normal smoke is single-LOD single face object
    Offset beg = shape->BeginFaces();
    Offset end = shape->EndFaces();
    for (Offset o = beg; o < end; shape->NextFace(o))
    {
        Poly& face = shape->Face(o);
        if (face.Special() & ::IsAnimated)
        {
            face.AnimateTexture(Phase);
        }
    }

    if (_Animation)
    {
        _Animation->Apply(_Weights, _shape, level, Phase);
    }
}

void CParticle::Deanimate(int level)
{
    // unanimated smoke is nonsense and should never exist

    if (_Animation)
    {
        _Animation->Apply(_Weights, _shape, level, 0);
    }
}

void CParticle::Draw(int level, ClipFlags clipFlags, const FrameBase& frame)
{
    PoseidonAssert(level != LOD_INVISIBLE);
    switch (_Type)
    {
        case PT_Billboard:
            // BOOM-BLUR: what flies fast is drawn as a streak (WGR_PARTICLE_BLUR=0: off)
            if (ParticleBlurShutter() > 0.0f && _MoveVelocity.SquareSize() > 36.0f)
            {
                DecalStreak& streak = CurrentDecalStreak();
                streak.velocity = _MoveVelocity;
                streak.exposure = ParticleBlurShutter() / 60.0f;
                streak.active = true;
                DrawDecal(level, clipFlags, frame);
                streak.active = false;
            }
            else
            {
                DrawDecal(level, clipFlags, frame);
            }
            break;
        case PT_SpaceObject:
            base::Draw(level, clipFlags, frame);
            break;
    }
}

bool GetVector3(Vector3& ret, GameValuePar oper)
{
    const GameArrayType& Array = oper;
    if (Array.Size() != 3)
    {
        return false;
    }
    if (Array[0].GetType() != GameScalar || Array[1].GetType() != GameScalar || Array[2].GetType() != GameScalar)
    {
        return false;
    }
    ret[0] = Array[0];
    ret[1] = Array[2];
    ret[2] = Array[1];
    return true;
}

bool GetParticlePosition(Vector3& position, GameValuePar value, bool modelRelative)
{
    if (value.GetType() != GameArray)
    {
        return false;
    }
    return modelRelative ? GetVector3(position, value) : ::GetPos(position, value);
}

bool GetColor(Color& ret, GameValuePar oper)
{
    const GameArrayType& Array = oper;
    if (Array.Size() != 4)
    {
        return false;
    }
    if (Array[0].GetType() != GameScalar || Array[1].GetType() != GameScalar || Array[2].GetType() != GameScalar ||
        Array[3].GetType() != GameScalar)
    {
        return false;
    }
    ret = ColorP(Array[0], Array[1], Array[2], Array[3]);
    return true;
}

bool IsParticleDropArgumentCountSupported(int count)
{
    return count == 18 || count == 19;
}

GameValue ParticleDrop(const GameState* state, GameValuePar oper1)
{
    // GetPos is the global ::GetPos (declared at file scope above).

    const GameArrayType& Array = oper1;

    // In case number of parameters doesn't match required number.
    if (!IsParticleDropArgumentCountSupported(Array.Size()))
    {
        state->SetError(EvalDim, Array.Size(), 19);
        return GameValue();
    }

    // Match the required types of parameters and get its values

    // ShapeName
    if (Array[0].GetType() != GameString)
    {
        state->TypeError(GameString, Array[0].GetType());
        return GameValue();
    }

    // AnimationName
    if (Array[1].GetType() != GameString)
    {
        state->TypeError(GameString, Array[1].GetType());
        return GameValue();
    }

    // _Type
    if (Array[2].GetType() != GameString)
    {
        state->TypeError(GameString, Array[2].GetType());
        return GameValue();
    }
    EParticleType ParticleType;
    RString STRPT = Array[2];
    if (STRPT == RString("Billboard"))
    {
        ParticleType = PT_Billboard;
    }
    else if (STRPT == RString("SpaceObject"))
    {
        ParticleType = PT_SpaceObject;
    }
    else
    {
        state->SetError(EvalGen);
        return GameValue();
    }

    // _TimerPeriod
    if (Array[3].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[3].GetType());
        return GameValue();
    }

    // _LifeTime
    if (Array[4].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[4].GetType());
        return GameValue();
    }

    // _MoveVelocity
    if (Array[6].GetType() != GameArray)
    {
        state->TypeError(GameArray, Array[6].GetType());
        return GameValue();
    }
    Vector3 MoveVelocity;
    if (!GetVector3(MoveVelocity, Array[6]))
    {
        state->SetError(EvalGen);
        return GameValue();
    }

    // _RotationVelocity
    if (Array[7].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[7].GetType());
        return GameValue();
    }

    // _Weight
    if (Array[8].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[8].GetType());
        return GameValue();
    }

    // _Volume
    if (Array[9].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[9].GetType());
        return GameValue();
    }

    // _Rubbing
    if (Array[10].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[10].GetType());
        return GameValue();
    }

    // _Size
    if (Array[11].GetType() != GameArray)
    {
        state->TypeError(GameArray, Array[11].GetType());
        return GameValue();
    }
    const GameArrayType& ArraySize = Array[11];
    AutoArray<float> Size(ArraySize.Size());
    Size.Resize(ArraySize.Size());
    for (int i = 0; i < ArraySize.Size(); i++)
    {
        if (ArraySize[i].GetType() != GameScalar)
        {
            state->TypeError(GameScalar, ArraySize[i].GetType());
            return GameValue();
        }
        Size[i] = ArraySize[i];
    }

    // _Color
    if (Array[12].GetType() != GameArray)
    {
        state->TypeError(GameArray, Array[12].GetType());
        return GameValue();
    }
    const GameArrayType& ArrayColor = Array[12];
    AutoArray<Color> PColor(ArrayColor.Size());
    PColor.Resize(ArrayColor.Size());
    for (int i = 0; i < ArrayColor.Size(); i++)
    {
        if (ArrayColor[i].GetType() != GameArray)
        {
            state->TypeError(GameArray, ArrayColor[i].GetType());
            return GameValue();
        }
        Color AuxColor;
        if (!GetColor(AuxColor, ArrayColor[i]))
        {
            state->SetError(EvalGen);
            return GameValue();
        }
        PColor[i] = AuxColor;
    }

    // _AnimationPhase
    if (Array[13].GetType() != GameArray)
    {
        state->TypeError(GameArray, Array[13].GetType());
        return GameValue();
    }
    const GameArrayType& ArrayAnimationPhase = Array[13];
    AutoArray<float> AnimationPhase(ArrayAnimationPhase.Size());
    AnimationPhase.Resize(ArrayAnimationPhase.Size());
    for (int i = 0; i < ArrayAnimationPhase.Size(); i++)
    {
        if (ArrayAnimationPhase[i].GetType() != GameScalar)
        {
            state->TypeError(GameScalar, ArrayAnimationPhase[i].GetType());
            return GameValue();
        }
        AnimationPhase[i] = ArrayAnimationPhase[i];
    }

    // _RandomDirectionPeriod
    if (Array[14].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[14].GetType());
        return GameValue();
    }

    // _RandomDirectionIntensity
    if (Array[15].GetType() != GameScalar)
    {
        state->TypeError(GameScalar, Array[15].GetType());
        return GameValue();
    }

    // OnTimer
    if (Array[16].GetType() != GameString)
    {
        state->TypeError(GameString, Array[16].GetType());
        return GameValue();
    }

    // BeforeDestroy
    if (Array[17].GetType() != GameString)
    {
        state->TypeError(GameString, Array[17].GetType());
        return GameValue();
    }

    // Object
    Vector3 Position;
    if (Array.Size() == 19 && Array[18].GetType() == GameObject)
    {
        const Object* pObject = static_cast<GameDataObject*>(Array[18].GetData())->GetObject();
        if (pObject == nullptr)
        {
            return GameValue();
        }
        if (Array[5].GetType() == GameArray)
        {
            if (!GetParticlePosition(Position, Array[5], true))
            {
                state->SetError(EvalGen);
                return GameValue();
            }
        }
        else if (Array[5].GetType() == GameString)
        {
            RString sPosition;
            sPosition = Array[5];
            Position = pObject->GetShape()->MemoryPoint(sPosition);
        }
        else
        {
            state->TypeError(GameArray, Array[5].GetType());
            return GameValue();
        }
        Position = pObject->PositionModelToWorld(Position);
        MoveVelocity = pObject->DirectionModelToWorld(MoveVelocity);
    }
    else
    {
        // In case there is no object assigned and position reference is not an array...
        if (Array[5].GetType() != GameArray)
        {
            state->TypeError(GameArray, Array[5].GetType());
            return GameValue();
        }
        else
        {
            if (!GetParticlePosition(Position, Array[5], false))
            {
                state->SetError(EvalGen);
                return GameValue();
            }
        }
    }

    LODShapeWithShadow* shape = Shapes.New(GetShapeName(Array[0]), false, false);
    if (shape)
    {
        CParticle* Particle = new CParticle(shape, Array[1], ParticleType, Array[3], Array[4], Position, MoveVelocity,
                                            Array[7], Array[8], Array[9], Array[10], Size, PColor, AnimationPhase,
                                            Array[14], Array[15], Array[16], Array[17]);
        Particle->_dropScript = CurrentScriptName(); // (from Open Malprave: triDropStats)
        GLOB_WORLD->AddCloudlet(Particle);
    }

    return GameValue();
}
} // namespace Poseidon

SmokeSourceVehicle::~SmokeSourceVehicle() {}
