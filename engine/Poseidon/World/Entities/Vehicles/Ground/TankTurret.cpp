#include <Poseidon/Core/Global.hpp>
#include <cstdlib>
#include <Poseidon/Core/Application.hpp>

#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/AI/AI.hpp>

#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Dev/Diag/DiagModes.hpp>

#include <Random/randomGen.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/Asset/Formats/P3D/ModelBoneParents.hpp>
#include <map>
#include <algorithm>
#include <string>

#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Game/OperMap.hpp>

#include <Poseidon/Graphics/Rendering/Draw/SpecLods.hpp>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>

#define ARROWS 0

namespace Poseidon
{
TankType::TankType(const ParamEntry* param) : base(param)
{
    _scopeLevel = 1;

    // no dropdown for a cockpit
    _gunnerPilotPos = VZero;
}

void TankType::Load(const ParamEntry& par)
{
    base::Load(par);

    _mainTurret.Load(par >> "Turret");
    _mainTurret.ArmaServoSound(par);
    _comTurret.Load(par >> "ComTurret");
    if (const ParamEntry* e = par.FindEntry("opAISpeedCoef"); e && !e->IsClass() && !e->IsArray())
        _aiSpeedCoef = std::clamp(float(*e), 0.3f, 1.5f);
    if (const ParamEntry* e = par.FindEntry("opRoadPathCost"); e && !e->IsClass() && !e->IsArray())
        _roadPathCost = int(*e) != 0;
}

// (OP) A wheel's axle, when the model names one (memory point "osa_<wheel>", @OP_Tanks): without it the wheel turns
// about its points' centroid, which on a sprocket or an idler with uneven teeth sits a hand's breadth off the axle and
// the wheel wobbles round it (owner, 2026-10-31: "the first and last wheel are totally off"). A model without the point
// keeps the centroid (AnimationWithCenter), as every retail tank does.
static const char* WheelAxle(LODShapeWithShadow* shape, const RStringB& wheel)
{
    static char name[64];
    snprintf(name, sizeof(name), "osa_%s", (const char*)wheel);
    return shape && shape->MemoryPointExists(name) ? name : nullptr;
}

void TankType::InitShape()
{
    _scopeLevel = 2;
    base::InitShape();

    const ParamEntry& par = *_par;

    // turret animations
    _mainTurret.InitShape(par >> "Turret", _shape);
    _comTurret.InitShape(par >> "ComTurret", _shape);

    _comTurretOnMainTurret = true;
    {
        // check if commander turret is part of main turret
        // check in memory
        int level = _shape->FindMemoryLevel();
        Shape* shape = _shape->MemoryLevel();

        // a model whose memory level did not load (an Arma 3 mod's ODOL this engine cannot read) has none
        int mainBody = shape && level >= 0 ? _mainTurret.GetBodySelection(level) : -1;
        int comBody = shape && level >= 0 ? _comTurret.GetBodySelection(level) : -1;
        if (mainBody >= 0 && comBody >= 0)
        {
            const NamedSelection& mBody = shape->NamedSel(mainBody);
            const NamedSelection& cBody = shape->NamedSel(comBody);
            if (!mBody.IsSubset(cBody))
            {
                _comTurretOnMainTurret = false;
            }
        }
    }

    _radarIndicator.Init(_shape, par >> "IndicatorRadar");
    _turretIndicator.Init(_shape, par >> "IndicatorTurret");
    _watch.Init(_shape, par >> "IndicatorWatch");

    // track animations
    _leftOffset.Init(_shape, "PasOffsetP");
    _rightOffset.Init(_shape, "PasOffsetL");

    _hatchDriver.Init(_shape, par >> "HatchDriver");
    _hatchCommander.Init(_shape, par >> "HatchCommander");
    _hatchGunner.Init(_shape, par >> "HatchGunner");

    _animFire.Init(_shape, "zasleh", nullptr);

    // weapon directions and positions
    Point3 beg, end;
    beg = _shape->MemoryPoint("spice rakety", "usti hlavne");
    end = _shape->MemoryPoint("konec rakety", "konec hlavne");
    _missilePos = (beg + end) * 0.5f;
    _missileDir = (beg - end);
    _missileDir.Normalize();

    _gunDir = _mainTurret._dir;
    _gunPos = _shape->MemoryPoint("kulas");
    if (_gunPos.SquareSize() < 0.1f)
    {
        _gunPos = _mainTurret._pos;
    }

    int level;
    level = _shape->FindLevel(VIEW_GUNNER);
    if (level >= 0)
    {
        Shape* cockpit = _shape->LevelOpaque(level);
        cockpit->MakeCockpit();
        if (_gunnerPilotPos.SquareSize() <= 1e-6)
        {
            _gunnerPilotPos = cockpit->NamedPosition("pilot");
        }
    }

    _cargoLightPos = VZero;
    Shape* memory = _shape->MemoryLevel();
    if (memory)
    {
        _cargoLightPos = memory->NamedPosition("cargo light");
    }

    DEF_HIT_CFG(_shape, _hullHit, par >> "HitHull", GetArmor());
    DEF_HIT_CFG(_shape, _turretHit, par >> "HitTurret", GetArmor());
    DEF_HIT_CFG(_shape, _gunHit, par >> "HitGun", GetArmor());

    DEF_HIT_CFG(_shape, _trackLHit, par >> "HitLTrack", GetArmor());
    DEF_HIT_CFG(_shape, _trackRHit, par >> "HitRTrack", GetArmor());

    // scan wheels - load from cfg
    const ParamEntry& wheels = par >> "Wheels";
    const ParamEntry& rotLWheels = wheels >> "rotL";
    const ParamEntry& rotRWheels = wheels >> "rotR";
    const ParamEntry& upDownRWheels = wheels >> "upDownR";
    const ParamEntry& upDownLWheels = wheels >> "upDownL";

    _wheelsRotL.Clear();
    _wheelsRotR.Clear();
    _wheelsUpDownL.Clear();
    _wheelsUpDownR.Clear();
    _tracksUpDownL.Clear();
    _tracksUpDownR.Clear();

    _wheelsRotL.Realloc(rotLWheels.GetSize());
    for (int i = 0; i < rotLWheels.GetSize(); i++)
    {
        RStringB wheel = rotLWheels[i];
        AnimationWithCenter& anim = _wheelsRotL.Append();
        anim.Init(_shape, wheel, nullptr, WheelAxle(_shape, wheel));
        // check if Animation is non-empty in some LOD
        if (anim.IsEmpty())
        {
            _wheelsRotL.Delete(_wheelsRotL.Size() - 1);
        }
    }
    _wheelsRotR.Compact();

    _wheelsRotR.Realloc(rotRWheels.GetSize());
    for (int i = 0; i < rotRWheels.GetSize(); i++)
    {
        RStringB wheel = rotRWheels[i];
        AnimationWithCenter& anim = _wheelsRotR.Append();
        anim.Init(_shape, wheel, nullptr, WheelAxle(_shape, wheel));
        // check if Animation is non-empty in some LOD
        if (anim.IsEmpty())
        {
            _wheelsRotR.Delete(_wheelsRotR.Size() - 1);
        }
    }
    _wheelsRotL.Compact();

    _wheelsUpDownL.Realloc(upDownLWheels.GetSize() / 2);
    _tracksUpDownL.Realloc(upDownLWheels.GetSize() / 2);
    for (int i = 0; i < upDownLWheels.GetSize() - 1; i += 2)
    {
        RStringB wheel = upDownLWheels[i];
        RStringB track = upDownLWheels[i + 1];
        AnimationWithCenter& animW = _wheelsUpDownL.Append();
        AnimationWithCenter& animT = _tracksUpDownL.Append();
        animW.Init(_shape, wheel, nullptr, WheelAxle(_shape, wheel));
        animT.Init(_shape, track, nullptr, nullptr);
        // check if Animation is non-empty in some LOD
        if (animW.IsEmpty() != animT.IsEmpty())
        {
            RptF("Model %s: selections not corresponding: %s<->%s", _shape->Name(), (const char*)wheel,
                 (const char*)track);
        }
        if (animW.IsEmpty())
        {
            _wheelsUpDownL.Delete(_wheelsUpDownL.Size() - 1);
        }
        if (animT.IsEmpty())
        {
            _tracksUpDownL.Delete(_tracksUpDownL.Size() - 1);
        }
    }
    _wheelsUpDownL.Compact();
    _tracksUpDownL.Compact();

    _wheelsUpDownR.Realloc(upDownRWheels.GetSize() / 2);
    _tracksUpDownR.Realloc(upDownRWheels.GetSize() / 2);
    for (int i = 0; i < upDownRWheels.GetSize() - 1; i += 2)
    {
        RStringB wheel = upDownRWheels[i];
        RStringB track = upDownRWheels[i + 1];
        AnimationWithCenter& animW = _wheelsUpDownR.Append();
        AnimationWithCenter& animT = _tracksUpDownR.Append();
        animW.Init(_shape, wheel, nullptr, WheelAxle(_shape, wheel));
        animT.Init(_shape, track, nullptr, nullptr);
        // check if Animation is non-empty in some LOD
        if (animW.IsEmpty() != animT.IsEmpty())
        {
            RptF("Model %s: selections not corresponding: %s<->%s", _shape->Name(), (const char*)wheel,
                 (const char*)track);
        }
        if (animW.IsEmpty())
        {
            _wheelsUpDownR.Delete(_wheelsUpDownR.Size() - 1);
        }
        if (animT.IsEmpty())
        {
            _tracksUpDownR.Delete(_tracksUpDownR.Size() - 1);
        }
    }
    _wheelsUpDownR.Compact();
    _tracksUpDownR.Compact();

    if (const ParamEntry* above = par.FindEntry("opTrackRowAbove"))
        _trackRowAbove = std::clamp(static_cast<float>(*above), 0.0f, 0.5f);
    if (const ParamEntry* lift = par.FindEntry("opWheelLift"))
        _wheelRise = std::clamp(static_cast<float>(*lift), 0.0f, 1.0f);
    if (const ParamEntry* droop = par.FindEntry("opWheelDroop"))
        _wheelDroop = std::clamp(static_cast<float>(*droop), 0.0f, 0.5f);

    // (OP) the radius a wheel with no podkolo selection under it feels the ground at: half the first up/down wheel's
    // height in the first level that has it
    _wheelRadius = 0.0f;
    for (const AutoArray<AnimationWithCenter>* wheels : {&_wheelsUpDownL, &_wheelsUpDownR})
    {
        for (int w = 0; w < wheels->Size() && _wheelRadius <= 0; w++)
        {
            for (int level = 0; level < _shape->NLevels() && _wheelRadius <= 0; level++)
            {
                const int sel = wheels->Get(w).GetSelection(level);
                Shape* shape = _shape->Level(level);
                if (sel < 0 || !shape || sel >= shape->NNamedSel())
                    continue;
                const NamedSelection& ns = shape->NamedSel(sel);
                float lo = 1e10f, hi = -1e10f;
                for (int i = 0; i < ns.Size(); i++)
                {
                    saturateMin(lo, shape->Pos(ns[i]).Y());
                    saturateMax(hi, shape->Pos(ns[i]).Y());
                }
                if (hi > lo)
                    _wheelRadius = 0.5f * (hi - lo);
            }
        }
    }

    // (OP) tracks modelled as links: their centre lines (TrackBand)
    Shape* memoryLevel = _shape->MemoryLevel();
    static const char* const bandNames[2] = {"op_track_l", "op_track_r"};
    for (int side = 0; side < 2; side++)
    {
        TrackBand& band = _bands[side];
        band.path.Clear();
        band.along.Clear();
        band.length = 0.0f;
        for (int lod = 0; lod < MAX_LOD_LEVELS; lod++)
        {
            band.points[lod].Clear();
            band.pieces[lod].Clear();
            band.bound[lod] = false;
        }
        band.sel.Init(_shape, bandNames[side], nullptr);
        if (!memoryLevel || band.sel.IsEmpty())
            continue;
        for (int i = 0; i < 1000; i++)
        {
            char name[32];
            snprintf(name, sizeof(name), "%s_%03d", bandNames[side], i);
            if (memoryLevel->PointIndex(name) < 0)
                break;
            band.path.Add(_shape->MemoryPoint(name));
        }
        if (band.path.Size() < 3)
        {
            band.path.Clear();
            continue;
        }
        for (int i = 0; i < band.path.Size(); i++)
        {
            band.along.Add(band.length);
            band.length += band.path[i].Distance(band.path[(i + 1) % band.path.Size()]);
        }
        LOG_INFO(Graphics, "{}: track {} runs {} points round a {:.2f} m line", (const char*)_shape->Name(),
                 bandNames[side], band.path.Size(), band.length);
    }

    _driverOutGunElev = 0.0f;
    if (const ParamEntry* elev = par.FindEntry("opDriverOutGunElev"))
        _driverOutGunElev = std::clamp(static_cast<float>(*elev), 0.0f, 30.0f) * (H_PI / 180);
    _driverOutTurretTurn = 0.0f;
    if (const ParamEntry* turn = par.FindEntry("opDriverOutTurretTurn"))
        _driverOutTurretTurn = std::clamp(static_cast<float>(*turn), -90.0f, 90.0f) * (H_PI / 180);

    // (OP) the road wheels' springs (_suspension): each wheel's contact at rest, under its axle on the land contact's
    // bottom; and the tracks' front and rear runs, which climb a step
    _suspension = false;
    _suspContact[0].Clear();
    _suspContact[1].Clear();
    _climbPoints.Clear();
    if (const ParamEntry* on = par.FindEntry("opSuspension"); on && static_cast<float>(*on) > 0)
    {
        if (const ParamEntry* sag = par.FindEntry("opSuspensionSag"))
            _suspSag = std::clamp(static_cast<float>(*sag), 0.02f, 0.5f);
        if (const ParamEntry* damping = par.FindEntry("opSuspensionDamping"))
            _suspDamping = std::clamp(static_cast<float>(*damping), 0.0f, 2.0f);
        if (const ParamEntry* climb = par.FindEntry("opClimbHeight"))
            _climbHeight = std::clamp(static_cast<float>(*climb), 0.0f, 2.0f);
        Shape* lc = _shape->LandContactLevel();
        if (!lc)
            lc = _shape->GeometryLevel();
        float bottom = lc && lc->NPoints() > 0 ? lc->Min().Y() : 0.0f;
        const AutoArray<AnimationWithCenter>* wheels[2] = {&_wheelsUpDownL, &_wheelsUpDownR};
        float zFront = -1e10f, zRear = 1e10f;
        for (int side = 0; side < 2; side++)
        {
            for (int w = 0; w < wheels[side]->Size() && w < 16; w++)
            {
                const AnimationWithCenter& anim = wheels[side]->Get(w);
                int level = 0;
                while (level < _shape->NLevels() && anim.GetSelection(level) < 0)
                    level++;
                const Vector3 axle = anim.Center(level < _shape->NLevels() ? level : 0);
                const float y = lc && lc->NPoints() > 0 ? bottom : axle.Y() - _wheelRadius - _trackRowAbove;
                _suspContact[side].Add(Vector3(axle.X(), y, axle.Z()));
                saturateMax(zFront, axle.Z());
                saturateMin(zRear, axle.Z());
            }
        }
        if (memoryLevel)
        {
            for (const char* name : bandNames)
            {
                for (int i = 0; i < 1000; i++)
                {
                    char point[32];
                    snprintf(point, sizeof(point), "%s_%03d", name, i);
                    if (memoryLevel->PointIndex(point) < 0)
                        break;
                    const Vector3 p = _shape->MemoryPoint(point);
                    // (every other point: 6 cm apart is finer than a step needs)
                    const bool end = p.Z() > zFront + 0.1f || p.Z() < zRear - 0.1f;
                    if (i % 2 == 0 && end && p.Y() > bottom + 0.03f && p.Y() < bottom + _climbHeight)
                        _climbPoints.Add(p);
                }
            }
        }
        _suspension = _suspContact[0].Size() > 0 && _suspContact[1].Size() > 0;
        LOG_INFO(Physics, "{}: suspension {} -- {}+{} sprung wheels at rest {:.2f} m under the model's centre, sag {:.2f} m, "
                 "damping {:.2f}, {} track points climb (front z {:.2f}, rear {:.2f})",
                 (const char*)_shape->Name(), _suspension ? "on" : "off", _suspContact[0].Size(),
                 _suspContact[1].Size(), bottom, _suspSag, _suspDamping, _climbPoints.Size(), zFront, zRear);
    }
}

TurretType::TurretType() = default;

void TurretType::Load(const ParamEntry& cfg)
{
    _minElev = (float)(cfg >> "minElev") * (H_PI / 180);
    _maxElev = (float)(cfg >> "maxElev") * (H_PI / 180);
    _minTurn = (float)(cfg >> "minTurn") * (H_PI / 180);
    _maxTurn = (float)(cfg >> "maxTurn") * (H_PI / 180);
    GetValue(_servoSound, cfg >> "soundServo");
}

void TurretType::ArmaServoSound(const ParamEntry& vehicle)
{
    // an Arma 1 class carries its own turret's servo (the generated a1TurretSoundServo[])
    if (const ParamEntry* s = vehicle.FindEntry("a1TurretSoundServo"); s && s->IsArray() && s->GetSize() >= 3)
        GetValue(_servoSound, *s);
}

void TurretType::InitShape(const ParamEntry& cfg, LODShape* shape)
{
    // get selection names
    RStringB gunAxis = cfg >> "gunAxis";       //"OsaHlavne";
    RStringB turretAxis = cfg >> "turretAxis"; //"OsaVeze";

    RStringB gunBeg = cfg >> "gunBeg"; // "usti hlavne"
    RStringB gunEnd = cfg >> "gunEnd"; // "konec hlavne"

    Shape* memory = shape->MemoryLevel();
    if (memory)
    {
        _yAxisIndex = memory->PointIndex(turretAxis);
        _xAxisIndex = memory->PointIndex(gunAxis);
        if (_xAxisIndex < 0)
        {
            _xAxisIndex = _yAxisIndex;
        }
    }
    else
    {
        _yAxisIndex = -1;
        _xAxisIndex = -1;
    }

    _yAxis = shape->MemoryPoint(turretAxis);
    if (shape->MemoryPointExists(gunAxis))
    {
        _xAxis = shape->MemoryPoint(gunAxis);
    }
    else
    {
        _xAxis = _yAxis;
    }

    if (shape->MemoryPointExists(gunBeg))
    {
        Vector3Val beg = shape->MemoryPoint(gunBeg);
        Vector3Val end = shape->MemoryPoint(gunEnd);
        _pos = (beg + end) * 0.5f;
        _dir = (beg - end);
        _dir.Normalize();
    }
    else
    {
        _pos = VZero;
        _dir = VForward;
    }

    _neutralXRot = atan2(_dir.Y(), _dir.SizeXZ());
    _neutralYRot = 0;

    // AST-016 diagnostic (temporary): on the bridged tanks the turret orbits
    // out of the hull the moment it slews, and the A2 rotors orbit a wrong
    // pivot -- both are what a mis-resolved rotation centre produces. Print
    // the centre this turret will actually rotate around.
    LOG_WARN(Graphics, "TurretType::InitShape {}: turretAxis '{}' -> {} {} {}, gunAxis '{}' -> {} {} {}, gunBeg '{}' pos {} {} {}",
             (const char*)shape->GetName(), (const char*)turretAxis, _yAxis.X(), _yAxis.Y(), _yAxis.Z(),
             (const char*)gunAxis, _xAxis.X(), _xAxis.Y(), _xAxis.Z(), (const char*)gunBeg, _pos.X(), _pos.Y(), _pos.Z());

    LOG_WARN(Graphics, "TurretType::InitShape {}: gunBeg '{}' {} gunEnd '{}' {} dir {} {} {} turn {:.0f}..{:.0f} elev {:.0f}..{:.0f}",
             (const char*)shape->GetName(), (const char*)gunBeg, shape->MemoryPointExists(gunBeg) ? "found" : "MISSING",
             (const char*)gunEnd, shape->MemoryPointExists(gunEnd) ? "found" : "MISSING", _dir.X(), _dir.Y(), _dir.Z(),
             _minTurn * (180 / H_PI), _maxTurn * (180 / H_PI), _minElev * (180 / H_PI), _maxElev * (180 / H_PI));

    _muzzle = shape->MemoryPointExists(gunBeg) ? shape->MemoryPoint(gunBeg) : _pos;

    RString bodyName = cfg >> "body";
    RString gunName = cfg >> "gun";

    _body.Init(shape, bodyName, nullptr);
    _gun.Init(shape, gunName, nullptr);

    // An Arma model's parts below the turret and the gun in its skeleton ride with them. Another
    // turret's part (a commander's "otoc..." cupola) keeps its own animation.
    _bodyKids.clear();
    _gunKids.clear();
    _bodyBones.clear();
    _gunBones.clear();
    if (const auto* parents = Poseidon::Asset::Formats::FindModelBoneParents((const char*)shape->GetName()))
    {
        const std::string body = Poseidon::Asset::Formats::ModelBoneKey((const char*)bodyName);
        const std::string gun = Poseidon::Asset::Formats::ModelBoneKey((const char*)gunName);
        std::multimap<std::string, std::string> children;
        for (const auto& [bone, parent] : *parents)
            children.emplace(parent, bone);
        const auto collect = [&](const std::string& root, const std::string& stop, std::vector<Animation>& out) {
            std::vector<std::string> stack{root};
            std::string names;
            while (!stack.empty())
            {
                const std::string at = stack.back();
                stack.pop_back();
                const auto range = children.equal_range(at);
                for (auto it = range.first; it != range.second; ++it)
                {
                    const std::string& kid = it->second;
                    if (kid.empty() || kid == stop || kid.rfind("otoc", 0) == 0)
                        continue;
                    Animation part;
                    part.Init(shape, kid.c_str(), nullptr);
                    bool any = false;
                    for (int level = 0; level < shape->NLevels() && !any; level++)
                        any = part.GetSelection(level) >= 0;
                    if (any)
                    {
                        out.push_back(part);
                        names += " " + kid;
                    }
                    stack.push_back(kid);
                }
            }
            return names;
        };
        const std::string bodyNames = body.empty() ? std::string() : collect(body, gun, _bodyKids);
        const std::string gunNames = gun.empty() ? std::string() : collect(gun, std::string(), _gunKids);
        // every descendant bone, other turrets' parts included
        const auto all = [&](const std::string& root, const std::string& stop, std::vector<std::string>& out) {
            std::vector<std::string> stack{root};
            while (!stack.empty())
            {
                const std::string at = stack.back();
                stack.pop_back();
                const auto range = children.equal_range(at);
                for (auto it = range.first; it != range.second; ++it)
                    if (!it->second.empty() && it->second != stop &&
                        std::find(out.begin(), out.end(), it->second) == out.end())
                    {
                        out.push_back(it->second);
                        stack.push_back(it->second);
                    }
            }
        };
        if (!body.empty())
            all(body, gun, _bodyBones);
        if (!gun.empty())
            all(gun, std::string(), _gunBones);
        if (!_bodyKids.empty() || !_gunKids.empty())
            LOG_INFO(Graphics, "TurretType::InitShape {}: with turret '{}':{}; with gun '{}':{}",
                     (const char*)shape->GetName(), body, bodyNames.empty() ? " -" : bodyNames, gun,
                     gunNames.empty() ? " -" : gunNames);
    }
}

namespace
{
RStringB VehicleName(const ParamEntry& vehicle, const char* key)
{
    const ParamEntry* e = vehicle.FindEntry(key);
    if (!e || e->IsClass() || e->IsArray())
        return RStringB();
    return *e;
}
} // namespace

Vector3 ConfigMemoryPoint(const ParamEntry& vehicle, LODShape* shape, const char* key, const char* fallback)
{
    const RStringB name = VehicleName(vehicle, key);
    if (name.GetLength() > 0 && shape->MemoryPointExists(name))
        return shape->MemoryPoint(name);
    return shape->MemoryPoint(fallback);
}

bool TurretType::ArmaGunPoints(const ParamEntry& vehicle, LODShape* shape)
{
    const RStringB beg = VehicleName(vehicle, "a1GunBeg");
    const RStringB end = VehicleName(vehicle, "a1GunEnd");
    const RStringB gun = VehicleName(vehicle, "a1GunPoint");
    bool changed = false;
    if (beg.GetLength() > 0 && end.GetLength() > 0 && shape->MemoryPointExists(beg) && shape->MemoryPointExists(end))
    {
        const Vector3 b = shape->MemoryPoint(beg);
        const Vector3 e = shape->MemoryPoint(end);
        if (b.Distance2(e) > 1e-6f)
        {
            _pos = (b + e) * 0.5f;
            _dir = (b - e).Normalized();
            _muzzle = b;
            _neutralXRot = atan2(_dir.Y(), _dir.SizeXZ());
            changed = true;
        }
    }
    // Arma fires from memoryPointGun: the Mi-17's PKT and the AH-1Z's M197, whose models
    // have no "usti hlavne" -- CWA's point read as the model origin, up over the engines
    if (gun.GetLength() > 0 && shape->MemoryPointExists(gun))
    {
        _pos = shape->MemoryPoint(gun);
        if (!changed)
            _muzzle = _pos;
        changed = true;
    }
    if (changed)
        LOG_INFO(Graphics, "{}: Arma gun points '{}'/'{}'/'{}' -> fires from {:.2f},{:.2f},{:.2f} dir {:.2f},{:.2f},{:.2f}",
                 (const char*)shape->GetName(), (const char*)beg, (const char*)end, (const char*)gun, _pos.X(), _pos.Y(),
                 _pos.Z(), _dir.X(), _dir.Y(), _dir.Z());
    return changed;
}

Turret::Turret()
    : _yRot(0), _yRotWanted(0), _xRot(0), _xRotWanted(0), _xSpeed(0), _ySpeed(0), _servoVol(0), _gunStabilized(true)
{
}

LSError Turret::Serialize(ParamArchive& ar)
{
    SerializeBitBool(ar, "gunStabilized", _gunStabilized, 1, false) PARAM_CHECK(ar.Serialize("yRot", _yRot, 1, 0))
        PARAM_CHECK(ar.Serialize("xRot", _xRot, 1, 0)) PARAM_CHECK(ar.Serialize("yRotWanted", _yRotWanted, 1, 0))
            PARAM_CHECK(ar.Serialize("xRotWanted", _xRotWanted, 1, 0))
                PARAM_CHECK(ar.Serialize("xSpeed", _xSpeed, 1, 0)) PARAM_CHECK(ar.Serialize("ySpeed", _ySpeed, 1, 0))

                    return LSOK;
}

void Turret::Sound(const TurretType& type, bool inside, float deltaT, FrameBase& pos,
                   Vector3Val speed // parent position
)
{
    if (_servoVol > 0.001f)
    {
        const SoundPars& pars = type._servoSound;
        if (!_servoSound && pars.name.GetLength() > 0)
        {
            _servoSound = GSoundScene->OpenAndPlay(pars.name, pos.Position(), speed);
        }
        if (_servoSound)
        {
            float vol = pars.vol * _servoVol;
            float freq = pars.freq;
            _servoSound->SetVolume(vol, freq); // volume, frequency
            _servoSound->Set3D(!inside);
            _servoSound->SetPosition(pos.Position(), speed);
        }
    }
    else
    {
        _servoSound.Free();
    }
}

void Turret::UnloadSound()
{
    _servoSound.Free();
}

void Turret::Animate(const TurretType& type, const Object* obj, int level)
{
    int gunSel = type._gun.GetSelection(level);
    int bodySel = type._body.GetSelection(level);
    // check if there is something to animate
    if (bodySel < 0 && gunSel < 0)
    {
        return;
    }

    LODShape* lShape = obj->GetShape();
    Shape* shape = lShape ? lShape->Level(level) : nullptr;
    // A vehicle whose model does not carry its type's turret selections (BigShip, made by a script, crashed here,
    // 2026-10-27): what it does not have is not animated.
    if (!shape)
    {
        return;
    }
    if (bodySel >= shape->NNamedSel())
    {
        bodySel = -1;
    }
    if (gunSel >= shape->NNamedSel())
    {
        gunSel = -1;
    }
    if (bodySel < 0 && gunSel < 0)
    {
        return;
    }

    // AST-016 diagnostic (temporary): WGR_SKIP_TURRET_ANIM=1 skips the two
    // Transform calls, bisecting "the vanish happens inside Transform's side
    // effects" from "the vanish is outside animation entirely".
    static const bool skipTurretAnim = [] {
        const char* v = std::getenv("WGR_SKIP_TURRET_ANIM");
        return v && *v == '1';
    }();
    if (skipTurretAnim)
    {
        return;
    }

    if (bodySel >= 0 && shape->NamedSel(bodySel).Size() > 0)
    {
        Matrix4 mat = MIdentity;
        obj->AnimateMatrix(mat, level, bodySel);
        type._body.Transform(lShape, mat, level);
        // AST-016 diagnostic (temporary): the bridged tanks' turret is invisible
        // whenever the vehicle simulates, with displacement and section-hiding
        // both measured innocent. Print the ground truth of the first turret
        // animation: matrix translation, selection size, and where the first
        // vertex landed.
        {
            static int reported = 0;
            if (reported < 8 && level == 0)
            {
                ++reported;
                const NamedSelection& bs = shape->NamedSel(bodySel);
                int degenerate = 0, zero = 0, sane = 0;
                float minY = 1e9f, maxY = -1e9f;
                for (int vi = 0; vi < bs.Size(); ++vi)
                {
                    const Vector3 p = shape->Pos(bs[vi]);
                    const float m = p.SquareSize();
                    if (!(m >= 0.0f) || m > 1.0e4f)
                        ++degenerate;
                    else if (m < 1.0e-8f)
                        ++zero;
                    else
                        ++sane;
                    minY = std::min(minY, p.Y());
                    maxY = std::max(maxY, p.Y());
                }
                LOG_WARN(Graphics,
                         "Turret::Animate {} level {}: sel '{}' {} verts -> sane {} zero {} degenerate {}, Y [{} .. {}], mat pos {} {} {}",
                         (const char*)lShape->GetName(), level, (const char*)bs.Name(), bs.Size(), sane, zero,
                         degenerate, minY, maxY, mat.Position().X(), mat.Position().Y(), mat.Position().Z());
            }
        }
    }
    if (gunSel >= 0 && shape->NamedSel(gunSel).Size() > 0)
    {
        Matrix4 mat = MIdentity;
        obj->AnimateMatrix(mat, level, gunSel);
        type._gun.Transform(lShape, mat, level);
    }
    // an Arma model's parts below the turret / the gun (TurretType::_bodyKids, _gunKids) move as
    // the turret / the gun itself does -- with a turret this one rides on included (a commander's
    // hatch on his cupola on the main turret)
    if (!type._bodyKids.empty())
    {
        Matrix4 mat = TurretTransform(type);
        if (bodySel >= 0)
        {
            mat = MIdentity;
            obj->AnimateMatrix(mat, level, bodySel);
        }
        for (const Animation& part : type._bodyKids)
            part.Transform(lShape, mat, level);
    }
    if (!type._gunKids.empty())
    {
        Matrix4 mat = TurretTransform(type) * GunTransform(type);
        if (gunSel >= 0)
        {
            mat = MIdentity;
            obj->AnimateMatrix(mat, level, gunSel);
        }
        for (const Animation& part : type._gunKids)
            part.Transform(lShape, mat, level);
    }
}

void Turret::Deanimate(const TurretType& type, LODShape* shape, int level)
{
    if (type._body.GetSelection(level) >= 0)
    {
        type._body.Restore(shape, level);
    }
    if (type._gun.GetSelection(level) >= 0)
    {
        type._gun.Restore(shape, level);
    }
    for (const Animation& part : type._bodyKids)
        if (part.GetSelection(level) >= 0)
            part.Restore(shape, level);
    for (const Animation& part : type._gunKids)
        if (part.GetSelection(level) >= 0)
            part.Restore(shape, level);
}

Matrix3 Turret::GetAimWanted() const
{
    return (Matrix3(MRotationY, _yRotWanted) * Matrix3(MRotationX, -_xRotWanted));
}

bool Turret::Aim(const TurretType& type, Vector3Val relDir)
{
    _yRotWanted = AngleDifference(-atan2(relDir.X(), relDir.Z()), type._neutralYRot);
    // float neutralXRot=atan2(_missileDir.Y(),_missileDir.Z());
    float sizeXZ = relDir.SizeXZ();
    _xRotWanted = atan2(relDir.Y(), sizeXZ) - type._neutralXRot;

    if (type._maxTurn - type._minTurn < H_PI * 2)
    {
        // if turning is limited, saturate around turning midpoint
        float midTurn = (type._maxTurn + type._minTurn) * 0.5f;
        _yRotWanted = AngleDifference(_yRotWanted, midTurn) + midTurn;
    }
    else
    {
        _yRotWanted = AngleDifference(_yRotWanted, 0);
    }

    Limit(_xRotWanted, type._minElev, type._maxElev);
    Limit(_yRotWanted, type._minTurn, type._maxTurn);
    float xToAim = fabs(_xRotWanted - _xRot);
    float yToAim = fabs(_yRotWanted - _yRot);
    if (xToAim + yToAim > 1e-6)
    {
        return true; // enable simulation
    }
    return false;
}

void Turret::MoveWeapons(const TurretType& type, AIUnit* unit, float deltaT)
{
    _netDriven = true;
    float maxSpeed = 0;
    float ability = unit->GetAbility();
    float delta;
    float speed;

    speed = (_xRotWanted - _xRot) * 4;
    saturateMax(maxSpeed, fabs(speed));
    delta = speed - _xSpeed;
    Limit(delta, -1 * deltaT, +1 * deltaT);
    _xSpeed += delta;
    Limit(_xSpeed, -0.3f * ability, 0.3f * ability);
    _xRot += _xSpeed * deltaT;

    speed = AngleDifference(_yRotWanted, _yRot) * 4;
    saturateMax(maxSpeed, fabs(speed));
    delta = speed - _ySpeed;
    Limit(delta, -3 * deltaT, +3 * deltaT);
    _ySpeed += delta;
    Limit(_ySpeed, -1.2f * ability, +1.2f * ability);
    _yRot += _ySpeed * deltaT;
    if (type._maxTurn - type._minTurn < H_PI * 2)
    {
        // if turning is limited, saturate around turning midpoint
        float midTurn = (type._maxTurn + type._minTurn) * 0.5f;
        _yRot = AngleDifference(_yRot, midTurn) + midTurn;
    }
    else
    {
        _yRot = AngleDifference(_yRot, 0);
    }

    Limit(_xRot, type._minElev, type._maxElev);
    Limit(_yRot, type._minTurn, type._maxTurn);

    float servoVolWanted = 0;
    if (maxSpeed > 0.01f)
    {
        servoVolWanted = 1;
    }
    delta = servoVolWanted - _servoVol;
    Limit(delta, -2 * deltaT, +2 * deltaT);
    _servoVol += delta;
}

Matrix4 Turret::TurretTransform(const TurretType& type) const
{
    Vector3 yAxis = type._yAxis;
    return (Matrix4(MTranslation, yAxis) * Matrix4(MRotationY, _yRot) * Matrix4(MTranslation, -yAxis));
}

Matrix4 Turret::GunTransform(const TurretType& type) const
{
    Vector3 xAxis = type._xAxis;
    return (Matrix4(MTranslation, xAxis) * Matrix4(MRotationX, -_xRot) * Matrix4(MTranslation, -xAxis));
}

Vector3 Turret::GetCenter(const TurretType& type) const
{
    const Vector3& yAxis = type._yAxis; // rotate around this point
    const Vector3& xAxis = type._xAxis; // rotate around this point
    return Vector3(yAxis[0], xAxis[1], yAxis[2]);
}

void Turret::AnimatePoint(const TurretType& type, Vector3& pos, const Object* obj, int level, int index) const
{
    Shape* shape = obj->GetShape()->Level(level);
    bool onGun = false;
    int selI = type._gun.GetSelection(level);
    if (selI >= 0)
    {
        const NamedSelection& sel = shape->NamedSel(selI);
        if (sel.IsSelected(index))
        {
            // apply gun transformation
            Matrix4Val gunTransform = GunTransform(type);
            pos = gunTransform.FastTransform(pos);
            onGun = true;
        }
    }

    bool onBody = false;
    selI = type._body.GetSelection(level);
    if (selI >= 0)
    {
        const NamedSelection& sel = shape->NamedSel(selI);
        if (sel.IsSelected(index))
        {
            // apply turret transformation
            Matrix4Val turTransform = TurretTransform(type);
            pos = turTransform.FastTransform(pos);
            onBody = true;
        }
    }
    // The gun rides on the turret. OFP models say so by selection (every gun point is a
    // turret point too); Arma models through their skeleton instead, so a gun point need not
    // be in the turret selection -- the HMMWV M2's muzzle in the memory LOD -- and the gun
    // then only elevated, never traversed: its gunner saw his target and never fired.
    if (onGun && !onBody)
        pos = TurretTransform(type).FastTransform(pos);
}

void Turret::AnimateMatrix(const TurretType& type, Matrix4& mat, const Object* obj, int level, int selection) const
{
    if (selection < 0 || !obj || !obj->GetShape() || level < 0)
    {
        return;
    }
    // A level that is not loaded (a camera asking for a proxy of an Arma 2 helicopter as its
    // driver is moved in by a script: str_EW2's FSM, 0xC0000005 here in run 39) has nothing
    // to animate.
    Shape* shape = obj->GetShape()->Level(level);
    if (!shape || selection >= shape->NNamedSel())
    {
        return;
    }
    const NamedSelection& sel = shape->NamedSel(selection);

    bool onGun = false;
    int selI = type._gun.GetSelection(level);
    if (selI >= 0 && selI < shape->NNamedSel())
    {
        // check if sel is whole contained in particular selection
        const NamedSelection& tSel = shape->NamedSel(selI);
        if (tSel.IsSubset(sel))
        {
            // apply turret animation to this proxy
            Matrix4Val transform = GunTransform(type);
            mat = transform * mat;
            onGun = true;
        }
    }
    bool onBody = false;
    selI = type._body.GetSelection(level);
    if (selI >= 0 && selI < shape->NNamedSel())
    {
        // check if sel is whole contained in particular selection
        const NamedSelection& tSel = shape->NamedSel(selI);
        if (tSel.IsSubset(sel))
        {
            // apply turret animation to this proxy
            Matrix4Val transform = TurretTransform(type);
            mat = transform * mat;
            onBody = true;
        }
    }
    // The gun rides on the turret even where its selection is not inside the turret's (Arma
    // models, see AnimatePoint).
    if (onGun && !onBody)
        mat = TurretTransform(type) * mat;
    // An Arma model's part below this turret or its gun in the skeleton -- another turret's (the
    // commander's cupola under the main turret), whose own animation has run first -- rides on it.
    if (!onGun && !onBody && (!type._bodyBones.empty() || !type._gunBones.empty()))
    {
        std::string name = (const char*)sel.Name();
        for (char& c : name)
            c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (std::find(type._gunBones.begin(), type._gunBones.end(), name) != type._gunBones.end())
            mat = TurretTransform(type) * GunTransform(type) * mat;
        else if (std::find(type._bodyBones.begin(), type._bodyBones.end(), name) != type._bodyBones.end())
            mat = TurretTransform(type) * mat;
    }
}

void Turret::Stabilize(const Object* obj, const TurretType& type, Matrix3Val oldTrans, Matrix3Val newTrans)
{
    if (_gunStabilized && type._yAxisIndex >= 0)
    {
        Vector3Val gunDir = TurretTransform(type).Rotate(GunTransform(type).Direction());

        // move with _xRot, _yRot so that newDir is equal to oldDir

        // adjust newDir to be equal to oldDir

        Matrix3 invTrans = newTrans.InverseRotation();

        // assume oldDirection and newDirection are very near

        Vector3 gunDirNew = invTrans * (oldTrans * gunDir);

        float yRotNew = -atan2(gunDirNew.X(), gunDirNew.Z());
        float xRotNew = atan2(gunDirNew.Y(), gunDirNew.SizeXZ());
        _yRot += AngleDifference(yRotNew, _yRot);
        _xRot += AngleDifference(xRotNew, _xRot);

        Limit(_xRot, type._minElev, type._maxElev);
        Limit(_yRot, type._minTurn, type._maxTurn);
    }
}

void Turret::Stop(const TurretType& type)
{
    _netDriven = false;
    _gunStabilized = false;
    _servoVol = 0;
    _xSpeed = 0;
    _ySpeed = 0;
}

void Turret::GunBroken(const TurretType& type)
{
    _xRotWanted = type._minElev;
    _gunStabilized = false;
}

void Turret::TurretBroken(const TurretType& type)
{
    _yRotWanted = _yRot; // no rotation
    _gunStabilized = false;
}

class IndicesUpdateTurret : public NetworkMessageIndices
{
  public:
    int gunStabilized;
    int yRotWanted;
    int xRotWanted;
    int yRot; // the actual angles (body-relative)
    int xRot;

    IndicesUpdateTurret();
    NetworkMessageIndices* Clone() const override { return new IndicesUpdateTurret; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesUpdateTurret::IndicesUpdateTurret()
{
    gunStabilized = -1;
    yRotWanted = -1;
    xRotWanted = -1;
    yRot = -1;
    xRot = -1;
}

void IndicesUpdateTurret::Scan(NetworkMessageFormatBase* format)
{
    SCAN(gunStabilized) SCAN(yRotWanted) SCAN(xRotWanted) SCAN(yRot) SCAN(xRot)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdateTurret()
{
    using namespace Poseidon;
    return new IndicesUpdateTurret();
}
namespace Poseidon
{

NetworkMessageFormat& Turret::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    format.Add("gunStabilized", NDTBool, NCTNone, DEFVALUE(bool, true), DOC_MSG("Gun is stabilized"), ET_NOT_EQUAL,
               ERR_COEF_MODE);
    format.Add("yRotWanted", NDTFloat, NCTFloatAngle, DEFVALUE(float, 0), DOC_MSG("Wanted rotation in y axis"),
               ET_ABS_DIF, ERR_COEF_VALUE_MAJOR);
    format.Add("xRotWanted", NDTFloat, NCTFloatAngle, DEFVALUE(float, 0), DOC_MSG("Wanted rotation in x axis"),
               ET_ABS_DIF, ERR_COEF_VALUE_MAJOR);
    // where the turret actually points (relative to the body). Only the wanted angles used to
    // travel, so a turret nobody moves on a client (an empty vehicle) never learnt where the
    // owner's was (VBS1 Remastered 4e4ca8c)
    format.Add("yRot", NDTFloat, NCTFloatAngle, DEFVALUE(float, 0), DOC_MSG("Actual rotation in y axis (body)"),
               ET_ABS_DIF, ERR_COEF_VALUE_NORMAL);
    format.Add("xRot", NDTFloat, NCTFloatAngle, DEFVALUE(float, 0), DOC_MSG("Actual rotation in x axis (body)"),
               ET_ABS_DIF, ERR_COEF_VALUE_NORMAL);
    return format;
}

TMError Turret::TransferMsg(NetworkMessageContext& ctx)
{
    PoseidonAssert(dynamic_cast<const IndicesUpdateTurret*>(ctx.GetIndices())) const IndicesUpdateTurret* indices =
        static_cast<const IndicesUpdateTurret*>(ctx.GetIndices());

    ITRANSF(gunStabilized)
    ITRANSF(yRotWanted)
    ITRANSF(xRotWanted)
    // The owner's actual angles. A turret nobody moves here takes them as they are; one a unit
    // moves here follows the wanted angles as before and is only put right when it is far off (a
    // stale message of a turning turret must not pull it back on every update).
    float yRot = _yRot, xRot = _xRot;
    const TMError ey = ctx.IdxTransfer(indices->yRot, yRot);
    const TMError ex = ctx.IdxTransfer(indices->xRot, xRot);
    TMCHECK(ey)
    TMCHECK(ex)
    if (!ctx.IsSending() && ey == TMOK && ex == TMOK && !NetLegacyTurrets())
    {
        const float dy = AngleDifference(yRot, _yRot);
        const float dx = xRot - _xRot;
        const float farOff = 0.3f; // rad
        if (!_netDriven || std::fabs(dy) > farOff || std::fabs(dx) > farOff)
        {
            _yRot = yRot;
            _xRot = xRot;
            if (!_netDriven)
            {
                _xSpeed = _ySpeed = 0;
            }
        }
    }
    return TMOK;
}

// POSEIDON_NET_LEGACY_TURRETS=1: the old client behaviour (turrets take only the wanted angles,
// and a copy's placement jump is stabilised as a hull rotation)
bool NetLegacyTurrets()
{
    static const bool on = []
    {
        const char* e = std::getenv("POSEIDON_NET_LEGACY_TURRETS");
        return e && *e && *e != '0';
    }();
    return on;
}

float Turret::CalculateError(NetworkMessageContext& ctx)
{
    float error = 0;

    PoseidonAssert(dynamic_cast<const IndicesUpdateTurret*>(ctx.GetIndices())) const IndicesUpdateTurret* indices =
        static_cast<const IndicesUpdateTurret*>(ctx.GetIndices());

    ICALCERR_NEQ(bool, gunStabilized, ERR_COEF_MODE)
    ICALCERR_ABSDIF(float, yRotWanted, ERR_COEF_VALUE_MAJOR)
    ICALCERR_ABSDIF(float, xRotWanted, ERR_COEF_VALUE_MAJOR)
    {
        // the actual angles (yaw wraps)
        float yRot;
        if (ctx.IdxTransfer(indices->yRot, yRot) == TMOK)
        {
            error += ERR_COEF_VALUE_NORMAL * std::fabs(AngleDifference(yRot, _yRot));
        }
    }
    ICALCERR_ABSDIF(float, xRot, ERR_COEF_VALUE_NORMAL)
    return error;
}

Hatch::Hatch()
{
    _openAngle = 0;
}

void Hatch::Init(LODShape* shape, const ParamEntry& par)
{
    RString selection = par >> "selection";
    RString axis = par >> "axis";
    _animation.Init(shape, selection, nullptr, axis, nullptr);
    _openAngle = HDegree(par >> "angle");
}

void Hatch::Open(Matrix4Par parent, LODShape* shape, int level, float value) const
{
    if (_animation.GetSelection(level) < 0)
    {
        return;
    }
    float angle = value * _openAngle;
    Matrix4 rot;
    _animation.GetRotation(rot, angle, level);

    rot = parent * rot;
    _animation.Transform(shape, rot, level);
}

void Hatch::Restore(LODShape* shape, int level) const
{
    _animation.Restore(shape, level);
}

} // namespace Poseidon
