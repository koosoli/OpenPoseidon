#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Core/Config/EngineConfig.hpp>

#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/FlightCeiling.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Simulation/FrameInv.hpp>
#include <Poseidon/Dev/Diag/DiagModes.hpp>

#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/UI/Locale/StringtableExt.hpp>
#include <stdio.h>
#include <string.h>
#include <cmath>
#include <string>
#include <vector>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/platform.hpp>
#include <Poseidon/Asset/Formats/P3D/ModelBoneParents.hpp>
#include <map>
#include <functional>

#if _ENABLE_CHEATS
#define ARROWS 1
#else
#define ARROWS 0
#endif

#if _ENABLE_CHEATS
#define LOG_SWEEP 1
#endif

namespace Poseidon
{
DEFINE_CASTING(Airplane)

Airplane::Airplane(VehicleType* name, Person* pilot)
    : Transport(name, pilot),

      _rpm(0), // on/off
      _rotorSpeed(0), _rotorPosition(0),

      _lastAngVelocity(VZero),

      _thrust(0), _thrustWanted(0), // turning motor on/off
      _elevator(0), _elevatorWanted(0), _rudder(0), _rudderWanted(0), _aileron(0), _aileronWanted(0), _gearsUp(0),
      _flaps(0), _brake(0), _rndFrequency(1 - GRandGen.RandomValue() * 0.05), // do not use same sound frequency

      _pilotGear(true), _rocketLRToggle(false), _pilotFlaps(0), _servoVol(0),

      _gunYRot(0), _gunYRotWanted(0), _gunXRot(0), _gunXRotWanted(0), _gunXSpeed(0), _gunYSpeed(0),

      _gearDammage(false),

      _pilotBrake(1)
{
    _head.SetPars("Air");
    _head.Init(Type()->_pilotPos - Vector3(0, 0.2, 0), Type()->_pilotPos, this);
    SetSimulationPrecision(1.0 / 15);

    _mGunClouds.Load((*Type()->_par) >> "MGunClouds");

    _mGunFireFrames = 0;
    _mGunFireTime = UITIME_MIN;
    _mGunFirePhase = 0;
}

Airplane::~Airplane() = default;

void Airplane::CrashFireball()
{
    if (_crashFireball || !IsLocal())
        return;
    _crashFireball = true;
    // the fuel and the ordnance going up: two bombs' blast where the plane strikes (dropped onto it from just above, as
    // the warship's rounds are: ShipBattery.cpp), and the wreck destroyed at once rather than seconds later
    const AmmoType* ammo = dynamic_cast<const AmmoType*>(VehicleTypes.New("LaserGuidedBomb"));
    if (ammo)
    {
        for (int k = 0; k < 2; k++)
        {
            const Vector3 speed(0.5f, -60.0f, 0.3f);
            Shot* shot = NewShot(this, ammo, nullptr);
            if (!shot)
                continue;
            shot->SetOrient(speed.Normalized(), VForward);
            shot->SetSpeed(speed);
            shot->SetPosition(Position() + Vector3(k == 0 ? -3.0f : 3.0f, 5.0f, k == 0 ? 2.0f : -2.0f));
            GWorld->AddFastVehicle(shot);
            if (GWorld->GetMode() == GModeNetware)
                GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
        }
    }
    _explosionTime = Glob.time;
    // and the wreck ends where it struck: without this it bounced off the runway and tumbled on in one piece
    _speed = _speed * 0.1f;
    _angMomentum = VZero;
    _angVelocity = VZero;
    LOG_INFO(Physics, "{}: crashed, fireball", (const char*)GetDebugName());
}

bool Airplane::ScriptRoll(float turns)
{
    if (_landContact || IsDammageDestroyed() || turns == 0.0f)
        return false;
    // (full aileron turns the A-10 about once in 1.8 s, the aileron's own travel included; Z-a10-roll, D held 4 s: two
    // rolls) -- the last part of a turn is flown on until upright (Simulate)
    _scriptRollDir = turns > 0 ? 1.0f : -1.0f;
    _scriptRollUntil = Glob.time.toFloat() + std::max(std::abs(turns) * 1.8f - 0.6f, 0.2f);
    return true;
}

AirplaneType::AirplaneType(const ParamEntry* param) : base(param)
{
    _scopeLevel = 1;

    _gunPos = VZero;
    _gunDir = VForward;
}

void AirplaneType::Load(const ParamEntry& par)
{
    base::Load(par);

    _minGunElev = (float)(par >> "minGunElev") * (H_PI / 180);
    _maxGunElev = (float)(par >> "maxGunElev") * (H_PI / 180);
    _minGunTurn = (float)(par >> "minGunTurn") * (H_PI / 180);
    _maxGunTurn = (float)(par >> "maxGunTurn") * (H_PI / 180);

    _gearRetracting = par >> "gearRetracting";

    _aileronSensitivity = par >> "aileronSensitivity";
    _aerobatic = false;
    if (const ParamEntry* aerobatic = par.FindEntry("opAerobatic"))
        _aerobatic = static_cast<float>(*aerobatic) > 0;
    _gearFrontAngle = 0.58f;
    if (const ParamEntry* angle = par.FindEntry("opGearFrontAngle"))
        _gearFrontAngle = static_cast<float>(*angle);
    _gearMainAngle = 0.45f;
    if (const ParamEntry* angle = par.FindEntry("opGearMainAngle"))
        _gearMainAngle = static_cast<float>(*angle);
    _gearMainShift = VZero;
    if (const ParamEntry* shift = par.FindEntry("opGearMainShift"); shift && shift->IsArray() && shift->GetSize() >= 3)
        _gearMainShift = Vector3((*shift)[0], (*shift)[1], (*shift)[2]);
    _gearHideUp = false;
    if (const ParamEntry* hide = par.FindEntry("opGearHideUp"))
        _gearHideUp = static_cast<float>(*hide) > 0;
    _taxiReverse = false;
    if (const ParamEntry* reverse = par.FindEntry("opTaxiReverse"))
        _taxiReverse = static_cast<float>(*reverse) > 0;
    _elevatorSensitivity = par >> "elevatorSensitivity";
    _wheelSteeringSensitivity = par >> "wheelSteeringSensitivity";
    _landingSpeed = par >> "landingSpeed";
    if (_landingSpeed < 1)
    {
        _landingSpeed = GetMaxSpeedMs() * 0.33f;
        saturateMax(_landingSpeed, 120 / 3.6f);
    }
    else
    {
        _landingSpeed *= 1.0f / 3.6f;
    }
    if (_landingSpeed > 21)
    {
        _stallSpeed = _landingSpeed * 0.65f;
    }
    else
    {
        _stallSpeed = _landingSpeed * 0.87f;
    }
    _takeOffSpeed = floatMin(_landingSpeed, 65);

    _flapsFrictionCoef = par >> "flapsFrictionCoef";
    _noseDownCoef = par >> "noseDownCoef";
    _landingAoa = par >> "landingAoa";

    _ejectSpeed = Vector3((par >> "ejectSpeed")[0], (par >> "ejectSpeed")[1], (par >> "ejectSpeed")[2]);
}

namespace
{
// a rotation by `angle` about the line through `centre` along unit `axis` (as AnimationRotation)
Matrix4 RotationAboutAxis(Vector3Par centre, Vector3Par axis, float angle)
{
    Matrix4 align(MIdentity);
    if (fabs(axis * VForward) > 0.9f)
        align.SetDirectionAndUp(axis, VUp);
    else
        align.SetDirectionAndUp(axis, VForward);
    const Matrix4 invAlign(MInverseRotation, align);
    return Matrix4(MTranslation, centre) * align * Matrix4(MRotationZ, angle) * invAlign * Matrix4(MTranslation, -centre);
}
} // namespace

void AirplaneType::BuildA1CfgGear()
{
    _a1CfgGear.clear();
    const auto* anims = Poseidon::Asset::Formats::FindModelAnimations((const char*)_shape->GetName());
    const auto* parents = Poseidon::Asset::Formats::FindModelBoneParents((const char*)_shape->GetName());
    Shape* memory = _shape->MemoryLevel();
    Shape* lod0 = _shape->LevelOpaque(0);
    if (!anims || !parents || !memory || !lod0)
        return;
    // the gear rotations, by bone; an axis the memory LOD carries ("<bone>_axis" / "<name>_axis")
    struct Turn
    {
        const Poseidon::Asset::Formats::ModelAnimation* a;
        Vector3 centre, axis;
        float sign;
    };
    std::map<std::string, Turn> turns;
    int dotsAgree = 0, dotsDisagree = 0;
    for (const auto& a : *anims)
    {
        if (a.type > 3 || a.source != "gear" || a.bone.empty() || fabs(a.angle1 - a.angle0) < 1e-4f)
            continue;
        int axisSel = -1;
        for (const std::string& n : {a.bone + "_axis", a.name + "_axis"})
            if ((axisSel = memory->FindNamedSel(n.c_str())) >= 0)
                break;
        if (axisSel < 0 || memory->NamedSel(axisSel).Size() < 2)
        {
            LOG_INFO(Graphics, "{}: model.cfg gear part '{}' has no axis in the memory LOD; left out", (const char*)GetName(),
                     a.bone);
            continue;
        }
        const NamedSelection& ax = memory->NamedSel(axisSel);
        const Vector3 p0 = memory->Pos(ax[0]), p1 = memory->Pos(ax[1]);
        Vector3 dir = p1 - p0;
        if (dir.SquareSize() < 1e-8f)
            continue;
        dir.Normalize();
        float sign = 1;
        if (a.hasAxis)
        {
            const float dot = dir.X() * a.axisDir[0] + dir.Y() * a.axisDir[1] + dir.Z() * a.axisDir[2];
            if (dot < 0)
                sign = -1, dotsDisagree++;
            else
                dotsAgree++;
        }
        auto& t = turns[a.bone];
        if (t.a) // two animations on one bone (a "_modifier"): the first wins
            continue;
        t = {&a, p0, dir, sign};
    }
    if (turns.empty())
        return;
    // every bone that moves: a turned bone and all below it
    std::map<std::string, int> index;
    std::vector<std::string> order;
    const std::function<int(const std::string&)> depth = [&](const std::string& b) {
        int d = 0;
        for (std::string at = b; ; d++)
        {
            const auto it = parents->find(at);
            if (it == parents->end() || it->second.empty() || d > 64)
                break;
            at = it->second;
        }
        return d;
    };
    const auto moves = [&](const std::string& b) {
        for (std::string at = b; !at.empty();)
        {
            if (turns.count(at))
                return true;
            const auto it = parents->find(at);
            if (it == parents->end())
                break;
            at = it->second;
        }
        return false;
    };
    for (const auto& [bone, parent] : *parents)
        if (moves(bone))
            order.push_back(bone);
    std::stable_sort(order.begin(), order.end(),
                     [&](const std::string& x, const std::string& y) { return depth(x) < depth(y); });
    int withSel = 0;
    for (const std::string& bone : order)
    {
        A1CfgGearPart part;
        part.sel.Init(_shape, bone.c_str(), nullptr);
        for (int level = 0; level < _shape->NLevels(); level++)
            if (part.sel.GetSelection(level) >= 0)
            {
                withSel++;
                break;
            }
        const auto pit = parents->find(bone);
        if (pit != parents->end())
            if (const auto ii = index.find(pit->second); ii != index.end())
                part.parent = ii->second;
        if (const auto t = turns.find(bone); t != turns.end())
        {
            const auto& a = *t->second.a;
            part.animated = true;
            part.centre = t->second.centre;
            part.axis = t->second.axis;
            part.angle0 = a.angle0 * t->second.sign;
            part.angle1 = a.angle1 * t->second.sign;
            part.value0 = a.minValue;
            part.value1 = a.maxValue;
        }
        if (bone.rfind("wheel_", 0) == 0)
        {
            part.wheel = true;
            const int s = lod0->FindNamedSel(bone.c_str());
            part.wheelCentre = s >= 0 && lod0->NamedSel(s).Size() > 0 ? lod0->CalculateCenter(lod0->NamedSel(s)) : VZero;
        }
        index[bone] = static_cast<int>(_a1CfgGear.size());
        _a1CfgGear.push_back(std::move(part));
    }
    LOG_INFO(Graphics, "{}: Arma 1 gear from model.cfg: {} turning parts, {} bones moved ({} with a selection); axis "
                       "direction agrees with the model's {}x, opposite {}x",
             (const char*)GetName(), turns.size(), _a1CfgGear.size(), withSel, dotsAgree, dotsDisagree);
}

void AirplaneType::InitShape()
{
    const ParamEntry& par = *_par;

    _scopeLevel = 2;
    base::InitShape();

    _lRudder.Init(_shape, "leva smerovka", nullptr, "osa leve smerovky");
    _rRudder.Init(_shape, "prava smerovka", nullptr, "osa prave smerovky");
    _lElevator.Init(_shape, "leva vejskovka", nullptr, "osa leve vejskovky");
    _rElevator.Init(_shape, "prava vejskovka", nullptr, "osa prave vejskovky");
    _lAileronT.Init(_shape, "lkh klapka", nullptr, "osa lk klapky", "osa lkh klapky");
    _rAileronT.Init(_shape, "pkh klapka", nullptr, "osa pk klapky", "osa pkh klapky");
    _lAileronB.Init(_shape, "lkd klapka", nullptr, "osa lk klapky", "osa lkd klapky");
    _rAileronB.Init(_shape, "pkd klapka", nullptr, "osa pk klapky", "osa pkd klapky");
    _lFlap.Init(_shape, "ls klapka", nullptr, "osa ls klapky");
    _rFlap.Init(_shape, "ps klapka", nullptr, "osa ps klapky");

    _rotors[0].Init(_shape, "vrtule", "vrtule 0", "osa vrtule", "osa vrtule 0");
    for (int i = 1; i < MaxRotors; i++)
    {
        char selName[64];
        char axisName[64];
        snprintf(selName, sizeof(selName), "vrtule %d", i);
        snprintf(axisName, sizeof(axisName), "osa vrtule %d", i);
        _rotors[i].Init(_shape, selName, nullptr, axisName);
    }

    // Arma 1 propellers (the DC-3): "rotor_1", "rotor_2" ... about "rotor_N_axis" in the
    // memory LOD; no OFP "vrtule" anywhere in its visual LOD
    if (Shape* lod0 = _shape->LevelOpaque(0); lod0 && _rotors[0].GetSelection(0) < 0)
    {
        Shape* memory = _shape->MemoryLevel();
        int found = 0;
        for (int i = 0; i < MaxRotors; i++)
        {
            char selName[32];
            char axisName[40];
            snprintf(selName, sizeof(selName), "rotor_%d", i + 1);
            snprintf(axisName, sizeof(axisName), "rotor_%d_axis", i + 1);
            if (lod0->FindNamedSel(selName) < 0)
                continue;
            _rotors[i].Init(_shape, selName, nullptr, axisName, nullptr, memory && memory->FindNamedSel(axisName) >= 0);
            found++;
        }
        if (found)
            LOG_INFO(Graphics, "{}: {} Arma 1 propeller(s) rotor_N", (const char*)GetName(), found);
    }

    _rotorStill.Init(_shape, "vrtule staticka", nullptr);
    _rotorMove.Init(_shape, "vrtule blur", nullptr);

    _lWheel.Init(_shape, "levy kolo", nullptr, "osa leveho kola");
    _rWheel.Init(_shape, "pravy kolo", nullptr, "osa praveho kola");
    _fWheel.Init(_shape, "predni kolo", nullptr, "osa predniho kola");

    // Arma 1 gear (the A-10, the Su-34): the legs are model.cfg bones "gear_1".."gear_3" or
    // "gear_1_1", "gear_2_1", "gear_2_2" (leg 1_1 the nose), each turning about its
    // "gear_<leg>_axis" with every "gear_<leg>..." part and the nearest "wheel_...". The Su-34
    // also names "predni kolo" -- outside its visual LOD -- so its gear never folded.
    _nA1Gear = 0;
    if (Shape* lod0 = _shape->LevelOpaque(0); lod0)
    {
        const auto lower = [](std::string n) {
            for (char& ch : n)
                ch = (char)tolower((unsigned char)ch);
            return n;
        };
        // the leg a "gear_..." name belongs to: "1" of gear_1_damper, "2_1" of gear_2_1_rot
        const auto legOf = [](const std::string& name) -> std::string {
            if (name.rfind("gear_", 0) != 0 || name.size() < 6 || !isdigit((unsigned char)name[5]))
                return {};
            size_t i = 5;
            while (i < name.size() && isdigit((unsigned char)name[i]))
                i++;
            if (i + 1 < name.size() && name[i] == '_' && isdigit((unsigned char)name[i + 1]))
            {
                i++;
                while (i < name.size() && isdigit((unsigned char)name[i]))
                    i++;
            }
            return name.substr(5, i - 5);
        };
        struct Leg
        {
            std::string id;
            Vector3 centre;
        };
        std::vector<Leg> legs;
        const int oldFront = lod0->FindNamedSel("predni kolo");
        const bool oldGear = oldFront >= 0 && lod0->NamedSel(oldFront).Size() > 0;
        for (int i = 0; !oldGear && i < lod0->NNamedSel(); i++)
        {
            const std::string name = lower(lod0->NamedSel(i).Name());
            const std::string id = legOf(name);
            if (id.empty() || name != "gear_" + id || lod0->NamedSel(i).Size() <= 0)
                continue;
            legs.push_back({id, lod0->CalculateCenter(lod0->NamedSel(i))});
        }
        float frontZ = -1e10f;
        for (const Leg& leg : legs)
            frontZ = floatMax(frontZ, leg.centre.Z());
        Shape* memory = _shape->MemoryLevel();
        std::vector<int> partLeg;
        std::vector<Vector3> legWheel(legs.size(), VZero), legHinge(legs.size(), VZero);
        std::vector<bool> legHasWheel(legs.size(), false);
        std::vector<float> legWheelLow(legs.size(), 1e10f); // lowest point of the leg's wheel
        for (size_t k = 0; k < legs.size(); k++)
        {
            const std::string axis = "gear_" + legs[k].id + "_axis";
            legHinge[k] = memory && memory->FindNamedSel(axis.c_str()) >= 0 ? _shape->MemoryPoint(axis.c_str())
                                                                           : legs[k].centre;
        }
        for (int i = 0; !legs.empty() && i < lod0->NNamedSel() && _nA1Gear < MaxA1GearParts; i++)
        {
            const auto& sel = lod0->NamedSel(i);
            const std::string name = lower(sel.Name());
            int leg = -1;
            if (const std::string id = legOf(name); !id.empty() && name.find("hatch") == std::string::npos &&
                                                    name.find("lock") == std::string::npos &&
                                                    name.find("_axis") == std::string::npos)
            {
                for (size_t k = 0; k < legs.size(); k++)
                    if (legs[k].id == id)
                        leg = (int)k;
            }
            else if (name.rfind("wheel_", 0) == 0 && sel.Size() > 0)
            {
                // a wheel turns with the leg nearest to it
                const Vector3 c = lod0->CalculateCenter(sel);
                float best = 1e10f;
                for (size_t k = 0; k < legs.size(); k++)
                    if (const float d = c.Distance2(legs[k].centre); d < best)
                    {
                        best = d;
                        leg = (int)k;
                    }
            }
            if (leg < 0)
                continue;
            if (name.rfind("wheel_", 0) == 0 && !legHasWheel[leg])
            {
                legWheel[leg] = lod0->CalculateCenter(sel);
                legHasWheel[leg] = true;
                for (int v = 0; v < sel.Size(); v++)
                    legWheelLow[leg] = floatMin(legWheelLow[leg], lod0->Pos(sel[v]).Y());
            }
            partLeg.push_back(leg);
            _a1GearWheel[_nA1Gear] = name.rfind("wheel_", 0) == 0;
            _a1GearWheelCentre[_nA1Gear] = sel.Size() > 0 ? lod0->CalculateCenter(sel) : VZero;
            const std::string axis = "gear_" + legs[leg].id + "_axis";
            const bool inMemory = memory && memory->FindNamedSel(axis.c_str()) >= 0 && lod0->FindNamedSel(axis.c_str()) < 0;
            if (inMemory)
                _a1Gear[_nA1Gear].Init(_shape, sel.Name(), nullptr, nullptr);
            else
                _a1Gear[_nA1Gear].Init(_shape, sel.Name(), nullptr, axis.c_str());
            if (inMemory)
            {
                // the hinge from the memory LOD for every LOD that has the part
                const Vector3 hinge = _shape->MemoryPoint(axis.c_str());
                _a1Gear[_nA1Gear].SetCenterAll(hinge);
            }
            _a1GearFront[_nA1Gear] = legs[leg].centre.Z() >= frontZ - 0.01f;
            _nA1Gear++;
        }
        // Stored retracted? Its wheels sit well above the land contact points (the AV-8B: the
        // gear came out as it "retracted" and was in at rest -- owner, 2026-10-27). Then each
        // leg swings down to where its wheel hangs lowest under its hinge. Measured by the wheel's
        // lowest point, not its centre: a big wheel standing on the ground (the DC-3's, ~0.6 m
        // radius) put its centre past the threshold and the gear came out "stored retracted".
        float wheelMin = 1e10f, contactMin = 1e10f;
        for (size_t k = 0; k < legs.size(); k++)
            if (legHasWheel[k])
                wheelMin = floatMin(wheelMin, legWheelLow[k]);
        if (const Shape* contact = _shape->LandContactLevel())
            for (int p = 0; p < contact->NPos(); p++)
                contactMin = floatMin(contactMin, contact->Pos(p).Y());
        _a1GearRestUp = wheelMin < 1e9f && contactMin < 1e9f && wheelMin - contactMin > 0.4f;
        if (_a1GearRestUp)
        {
            std::vector<float> legAngle(legs.size(), 0.0f);
            for (size_t k = 0; k < legs.size(); k++)
            {
                if (!legHasWheel[k])
                    continue;
                const Vector3 arm = legWheel[k] - legHinge[k];
                float best = 1e10f;
                for (int deg = -170; deg <= 170; deg += 2)
                {
                    const float a = deg * (H_PI / 180);
                    const float y = Matrix4(MRotationX, a).Rotate(arm).Y();
                    if (y < best - 1e-4f)
                    {
                        best = y;
                        legAngle[k] = a;
                    }
                }
            }
            for (int i = 0; i < _nA1Gear && i < (int)partLeg.size(); i++)
                _a1GearDownAngle[i] = legAngle[partLeg[i]];
        }
        // gear doors: shut as the gear goes up (A-10 -- owner, 2026-10-27: "Klappen bleiben offen")
        for (int i = 0; !legs.empty() && !_a1GearRestUp && memory && i < lod0->NNamedSel() && _nA1Hatch < MaxA1Hatches;
             i++)
        {
            const auto& sel = lod0->NamedSel(i);
            const std::string name = lower(sel.Name());
            const std::string id = legOf(name);
            if (id.empty() || name.find("hatch") == std::string::npos || name.find("_axis") != std::string::npos ||
                sel.Size() <= 0)
                continue;
            const std::string axis = name + "_axis";
            if (memory->FindNamedSel(axis.c_str()) < 0)
                continue;
            float legX = 0;
            bool haveLeg = false;
            for (const Leg& leg : legs)
                if (leg.id == id)
                {
                    legX = leg.centre.X();
                    haveLeg = true;
                }
            if (!haveLeg)
                continue;
            AnimationRotation& door = _a1Hatch[_nA1Hatch];
            door.Init(_shape, sel.Name(), nullptr, axis.c_str(), nullptr, true);
            if (door.GetSelection(0) < 0)
                continue;
            // lowest point and centre of the door at each candidate angle
            float bestY = -1e10f, bestSide = 1e10f, bestA = 0;
            std::vector<std::pair<float, float>> score; // (min y, |centre x - leg x|) per angle
            for (int deg = -150; deg <= 150; deg += 2)
            {
                Matrix4 rot;
                door.GetRotation(rot, deg * (H_PI / 180), 0);
                float minY = 1e10f;
                Vector3 c = VZero;
                for (int v = 0; v < sel.Size(); v++)
                {
                    const Vector3 p = rot.FastTransform(lod0->Pos(sel[v]));
                    minY = floatMin(minY, p.Y());
                    c += p;
                }
                c *= 1.0f / sel.Size();
                score.push_back({minY, fabs(c.X() - legX)});
                bestY = floatMax(bestY, minY);
            }
            for (size_t k = 0; k < score.size(); k++)
                if (score[k].first >= bestY - 0.03f && score[k].second < bestSide)
                {
                    bestSide = score[k].second;
                    bestA = (-150 + 2 * (int)k) * (H_PI / 180);
                }
            // The model's own angle (its binarised model.cfg: the door's rotation driven by the gear)
            // where it has one. Its sign is in the model's axis convention, not necessarily ours: the
            // way that shuts the door by the measure above is taken.
            float cfgAngle = 0;
            if (const auto* anims = Poseidon::Asset::Formats::FindModelAnimations((const char*)_shape->GetName()))
                for (const auto& a : *anims)
                    if (a.bone == name && a.type <= 3 && a.source.find("gear") != std::string::npos &&
                        fabs(a.angle1 - a.angle0) > 1e-3f)
                        cfgAngle = a.angle1 - a.angle0;
            const float heuristic = bestA;
            if (cfgAngle != 0)
            {
                const auto measure = [&](float angle) {
                    Matrix4 rot;
                    door.GetRotation(rot, angle, 0);
                    float minY = 1e10f;
                    Vector3 c = VZero;
                    for (int v = 0; v < sel.Size(); v++)
                    {
                        const Vector3 p = rot.FastTransform(lod0->Pos(sel[v]));
                        minY = floatMin(minY, p.Y());
                        c += p;
                    }
                    c *= 1.0f / sel.Size();
                    return std::pair<float, float>(minY, fabs(c.X() - legX));
                };
                const auto plus = measure(fabs(cfgAngle)), minus = measure(-fabs(cfgAngle));
                const bool takePlus = plus.first > minus.first + 0.03f ||
                                      (fabs(plus.first - minus.first) <= 0.03f && plus.second <= minus.second);
                bestA = takePlus ? fabs(cfgAngle) : -fabs(cfgAngle);
            }
            _a1HatchAngle[_nA1Hatch++] = bestA;
            LOG_INFO(Graphics, "{}: Arma 1 gear door '{}' shuts by {:.0f} deg ({}; estimate {:.0f})", (const char*)GetName(),
                     name, bestA * (180 / H_PI), cfgAngle != 0 ? "model.cfg angle" : "estimated", heuristic * (180 / H_PI));
        }
        if (const auto* anims = Poseidon::Asset::Formats::FindModelAnimations((const char*)_shape->GetName()); anims && !legs.empty())
            for (const auto& a : *anims)
                if (a.source.find("gear") != std::string::npos)
                    LOG_INFO(Graphics, "{}: model.cfg '{}' bone '{}' source '{}' type {} value {:.2f}..{:.2f} angle {:.1f}..{:.1f} deg "
                                       "offset {:.2f}..{:.2f}{}",
                             (const char*)GetName(), a.name, a.bone, a.source, a.type, a.minValue, a.maxValue,
                             a.angle0 * (180 / H_PI), a.angle1 * (180 / H_PI), a.offset0, a.offset1,
                             a.hasAxis ? "" : " (no axis)");
        BuildA1CfgGear();
        if (!legs.empty())
            LOG_INFO(Graphics, "{}: Arma 1 gear, {} legs, {} parts animated{}, {} doors", (const char*)GetName(),
                     legs.size(), _nA1Gear, _a1GearRestUp ? ", stored retracted (swings down)" : "", _nA1Hatch);
    }

    _altRadarIndicator.Init(_shape, par >> "IndicatorAltRadar");
    _altRadarIndicator2.Init(_shape, par >> "IndicatorAltRadar2");
    _altBaroIndicator.Init(_shape, par >> "IndicatorAltBaro");
    _speedIndicator.Init(_shape, par >> "IndicatorSpeed");
    _vertSpeedIndicator.Init(_shape, par >> "IndicatorVertSpeed");
    _vertSpeedIndicator2.Init(_shape, par >> "IndicatorVertSpeed2");
    _rpmIndicator.Init(_shape, par >> "IndicatorRPM");
    _compass.Init(_shape, par >> "IndicatorCompass");
    _compass2.Init(_shape, par >> "IndicatorCompass2");
    _watch.Init(_shape, par >> "IndicatorWatch");
    _watch2.Init(_shape, par >> "IndicatorWatch2");

    _vario.Init(_shape, "horizont", nullptr, "osa_horizont", nullptr);
    for (int i = 0; i < _shape->NLevels(); i++)
    {
        int sel = _vario.GetSelection(i);
        int selCenter = _vario.GetCenterSelection(i);
        if (sel >= 0 && selCenter >= 0)
        {
            Shape* shape = _shape->Level(i);
            _varioDirection[i] = _vario.Center(i) - shape->CalculateCenter(shape->NamedSel(sel));
        }
        else
        {
            _varioDirection[i] = VForward;
        }
    }

    if (_shape->MemoryLevel()->FindNamedSel("kulomet"))
    {
        _gunPos = _shape->MemoryPoint("kulomet");
    }

    // an Arma 1 class names its own gun point (the Su-34's "machinegun")
    if (const ParamEntry* g = par.FindEntry("memoryPointGun"); g && !g->IsClass() && !g->IsArray())
        if (const RStringB name = *g; name.GetLength() > 0 && _shape->MemoryPointExists(name))
            _gunPos = _shape->MemoryPoint(name);
    _rocketLPos = ConfigMemoryPoint(par, _shape, "memoryPointLRocket", "L raketa");
    _rocketRPos = ConfigMemoryPoint(par, _shape, "memoryPointRRocket", "P raketa");

    _lDust = _shape->MemoryPoint("levy prach");
    _rDust = _shape->MemoryPoint("pravy prach");

    int level;
    level = _shape->FindLevel(1100);
    if (level >= 0)
    {
        _shape->LevelOpaque(level)->MakeCockpit();
        _pilotPos = _shape->LevelOpaque(level)->NamedPosition("pilot");
    }
    level = _shape->FindLevel(1000);
    if (level >= 0)
    {
        _shape->LevelOpaque(level)->MakeCockpit();
        _gunnerPos = _shape->LevelOpaque(level)->NamedPosition("pilot");
    }

    if (_pilotPos.SquareSize() < 0.1)
    {
        _pilotPos = _shape->MemoryPoint("pilot");
    }
    if (_gunnerPos.SquareSize() < 0.1)
    {
        _gunnerPos = _shape->MemoryPoint("gunner");
    }

    _animFire.Init(_shape, "zasleh", nullptr);
}

static float UpForce(float speed, float aoa, float maxSpeed)
{
    Vector3 force(VZero);
    // speed in knots, force in G; indexed 0–450 knots in 50-knot steps
    const static float maxG[] = {0.0, 0.1, 0.4, 2.2, 3.3, 3.5, 3.2, 2.5, 1.0, 0.0};
    const int maxI = sizeof(maxG) / sizeof(*maxG) - 1;
    const float maxAoa = 16 * H_PI / 180;
    const float minAoa = -3 * H_PI / 180;
    const float neutralAoa = 5 * H_PI / 180;
    aoa += neutralAoa;

    if (aoa > maxAoa)
    {
        aoa = 2 * maxAoa - aoa;
        if (aoa < 0)
        {
            aoa = 0;
        }
    }
    if (aoa < minAoa)
    {
        aoa = minAoa;
    }
    aoa *= 1 / maxAoa;
    float fSpeed = maxI * (speed * 0.7 / maxSpeed);
    int iLow = toIntFloor(fSpeed);
    float frac = fSpeed - iLow;
    if (iLow >= maxI)
    {
        return 0; // no up force
    }
    if (iLow < 0)
    {
        return 0;
    }
    float fLow = maxG[iLow];
    float fHigh = maxG[iLow + 1];
    float speedCoef = fLow + (fHigh - fLow) * frac;
    float ret = speedCoef * aoa;
    return ret;
}

#define FV(x) (x)[0], (x)[1], (x)[2]
#define FFV "[%.0f,%.0f,%.0f]"

static const Color HeliLightColor(0.8, 0.8, 1.0);
static const Color HeliLightAmbient(0.07, 0.07, 0.1);

bool Airplane::CastProxyShadow(int level, int index) const
{
    return base::CastProxyShadow(level, index);
}

static int CountMissiles(const EntityAI* ai)
{
    int total = 0;
    for (int i = 0; i < ai->NMagazines(); i++)
    {
        const Magazine* mag = ai->GetMagazine(i);
        if (mag->_type->_modes.Size() <= 0)
        {
            continue;
        }
        const WeaponModeType* mode = mag->_type->_modes[0];
        const AmmoType* ammo = mode->_ammo;
        if (!ammo)
        {
            continue;
        }
        if (ammo->_simulation != AmmoShotMissile)
        {
            continue;
        }
        if (ammo->maxControlRange < 10)
        {
            continue;
        }
        total += mag->_ammo;
    }
    return total;
}

static int CountAmmo(const EntityAI* ai, const char* weapon)
{
    int total = 0;
    for (int i = 0; i < ai->NMagazines(); i++)
    {
        const Magazine* mag = ai->GetMagazine(i);
        if (strcmpi(mag->_type->GetName(), weapon) != 0)
        {
            continue;
        }
        total += mag->_ammo;
    }
    return total;
}

int Airplane::GetProxyComplexity(int level, const FrameBase& pos, float dist2) const
{
    return base::GetProxyComplexity(level, pos, dist2);
}

void Airplane::DrawProxies(int level, ClipFlags clipFlags, const Matrix4& transform, const Matrix4& invTransform,
                           float dist2, float z2, const LightList& lights)
{
    base::DrawProxies(level, clipFlags, transform, invTransform, dist2, z2, lights);
}

Object* Airplane::GetProxy(LODShapeWithShadow*& shape, int level, Matrix4& transform, Matrix4& invTransform,
                           const FrameBase& parentPos, int i) const
{
    return base::GetProxy(shape, level, transform, invTransform, parentPos, i);
}

void Airplane::Draw(int level, ClipFlags clipFlags, const FrameBase& pos)
{
    base::Draw(level, clipFlags, pos);
}

void AirplaneAuto::DrawDiags()
{
    // draw ILS position and direction

    LODShapeWithShadow* forceArrow = GScene->ForceArrow();

    Vector3 ilsPos, ilsDir;
    GWorld->GetILS(ilsPos, ilsDir, _targetSide, Airport());
    {
        Ref<Object> arrow = new ObjectColored(forceArrow, -1);

        float size = 3;
        arrow->SetPosition(ilsPos);
        arrow->SetOrient(VUp, VForward);
        arrow->SetPosition(arrow->PositionModelToWorld(forceArrow->BoundingCenter() * size));
        arrow->SetScale(size);
        arrow->SetConstantColor(PackedColor(Color(0, 0, 0)));
        GScene->ObjectForDrawing(arrow);
    }

    // if (!QIsManual())
    {
        Vector3 dir = Matrix3(MRotationY, -_pilotHeading).Direction();

        Ref<Object> arrow = new ObjectColored(forceArrow, -1);

        float size = 0.3f;
        arrow->SetPosition(Position() + VUp * 2);
        arrow->SetOrient(dir, VUp);
        arrow->SetPosition(arrow->PositionModelToWorld(forceArrow->BoundingCenter() * size));
        arrow->SetScale(size);
        arrow->SetConstantColor(PackedColor(Color(0, 1, 0)));
        GScene->ObjectForDrawing(arrow);
    }

    {
        Ref<Object> arrow = new ObjectColored(forceArrow, -1);

        float size = 1;
        arrow->SetPosition(ilsPos + ilsDir * 10);
        arrow->SetOrient(VUp, VForward);
        arrow->SetPosition(arrow->PositionModelToWorld(forceArrow->BoundingCenter() * size));
        arrow->SetScale(size);
        arrow->SetConstantColor(PackedColor(Color(0, 0, 0)));
        GScene->ObjectForDrawing(arrow);
    }

    if (_sweepTarget)
    {
        {
            Ref<Object> arrow = new ObjectColored(forceArrow, -1);

            float size = 5;
            arrow->SetPosition(_sweepTarget->AimingPosition());
            arrow->SetOrient(VUp, VForward);
            arrow->SetPosition(arrow->PositionModelToWorld(forceArrow->BoundingCenter() * size));
            arrow->SetScale(size);
            arrow->SetConstantColor(PackedColor(Color(1, 0, 0)));
            GScene->ObjectForDrawing(arrow);
        }
        {
            Ref<Object> arrow = new ObjectColored(forceArrow, -1);

            float size = 5;
            Vector3 pos = Position() + Direction() * 10;
            arrow->SetPosition(pos);
            arrow->SetOrient(_sweepTarget->AimingPosition() - pos, VUp);
            arrow->SetPosition(arrow->PositionModelToWorld(forceArrow->BoundingCenter() * size));
            arrow->SetScale(size);
            arrow->SetConstantColor(PackedColor(Color(1, 0, 0)));
            GScene->ObjectForDrawing(arrow);
        }
    }

    base::DrawDiags();
}

RString AirplaneAuto::DiagText() const
{
    RString text = base::DiagText();
    char buf[256];
    snprintf(buf, sizeof(buf), " h=%.1f, d=%.2f", _pilotHeight, _forceDive);
    if (_sweepTarget)
    {
        sprintf(buf + strlen(buf), " sweep %d", _sweepState);
    }
    return text + RString(buf);
}

inline const float DecreaseAbs(float x, float y)
{
    if (fabs(x) < y)
    {
        return 0;
    }
    if (x > 0)
    {
        return x - y;
    }
    return x + y;
}

inline float CalculateAOA(Vector3Par speed)
{
    float speedSize2 = speed.SquareSize();
    return speedSize2 > 1e-6 ? -speed.Y() * InvSqrt(speedSize2) : 0;
}

float Airplane::DetectStall() const
{
    if (_landContact)
    {
        return 0;
    }
    float aoa = CalculateAOA(ModelSpeed());

    float stallSpeed = Type()->_stallSpeed;

    float stall = 1.5 - ModelSpeed().Z() / stallSpeed;
    saturateMax(stall, 0);
    stall += 0.3f;
    saturateMin(stall, 1);

    const float maxAoa = 10 * H_PI / 180;
    const float okAoa = 5 * H_PI / 180;

    float aoaStall = (aoa - okAoa) / maxAoa;
    saturate(aoaStall, 0, 1);

    return stall * aoaStall;
}

void Airplane::PerformFF(FFEffects& eff)
{
    base::PerformFF(eff);
    eff.engineFreq = 7;
    eff.engineMag = DetectStall() * 0.25f;
    eff.stiffnessX = 0.6f;
    eff.stiffnessY = 0.6f;
}

void Airplane::Simulate(float deltaT, SimulationImportance prec)
{
    _isDead = IsDammageDestroyed();

    if (_thrust > 0)
    {
        ConsumeFuel(deltaT * 0.03f);
    }

    float delta;

    if (_isDead)
    {
        _engineOff = true, _pilotBrake = 1;
    }
    if (_fuel <= 0)
    {
        _engineOff = true;
    }
    if (_engineOff)
    {
        _thrustWanted = 0;
        if (_landContact)
        {
            _pilotBrake = 1;
        }
    }

    delta = !_engineOff - _rpm;
    Limit(delta, -0.1f * deltaT, +0.1f * deltaT);
    _rpm += delta;

    // Arma 1 wheels roll with the ground speed (a ~0.35 m wheel; the A-10's stood still)
    if (_landContact && (Type()->_nA1Gear > 0 || !Type()->_a1CfgGear.empty()))
    {
        _a1WheelPhase += ModelSpeed()[2] * deltaT / 0.35f;
        _a1WheelPhase = fmodf(_a1WheelPhase, 2 * H_PI);
    }
    Limit(_rpm, 0, 1);

    delta = _thrustWanted - _thrust;
    Limit(delta, -0.7f * deltaT, +0.4f * deltaT);
    _thrust += delta;
    Limit(_thrust, 0, 1);

    _rotorSpeed = 10.0f * _rpm * (0.4f + _thrust);
    _rotorPosition += _rotorSpeed * deltaT * 20.0f;

    Vector3Val speed = ModelSpeed();

    // AIR-010: available force in thin air. Was a straight line from 5000 m to
    // zero at 13000 m -- and PAST 13000 m it went negative, inverting thrust,
    // lift and (below) drag. Now an exponential falloff with a positive floor;
    // FlightCeiling.hpp has the derivation and the runtime switch back to the
    // stock curve.
    const float alt = Position().Y();
    const float altCoef = Air::PlaneAirCoef(alt);

    float flapEff = fabs(speed[2]) / (Type()->_landingSpeed * 0.65f) - 0.5f;
    saturate(flapEff, 0, 1);
    flapEff *= altCoef;

    Matrix3 undive;
    undive.SetUpAndDirection(VUp, Direction());
    Vector3 bankSide = undive.InverseRotation() * DirectionAside();
    float bank = bankSide.Y();
    float rudderWanted = bank * flapEff + _rudderWanted; //*(1-flapEff);
    const float fullElevSpeed = floatMin(25, Type()->_landingSpeed * 0.8f);
    const float noElevSpeed = fullElevSpeed * 0.5;
    if (speed[2] < fullElevSpeed && _landContact)
    {
        float maxElev = (speed[2] - 13.5f) / (fullElevSpeed - noElevSpeed);
        saturate(maxElev, 0, 1);
        // do not use ailerons and elevators when ground steering
        saturate(_aileronWanted, -maxElev, +maxElev);
        saturate(_elevatorWanted, -maxElev, +maxElev);
    }

    delta = rudderWanted - _rudder;
    Limit(delta, -4 * deltaT, 4 * deltaT);
    _rudder += delta;
    Limit(_rudder, -1, +1);

    // (OP) planeRoll: full aileron while the roll lasts, then on until upright; the elevator neutral, the pilot's
    // helper steering again after (the show's barrel rolls: set by a script frame by frame, the orientation fought
    // the flight model and the cockpit shook, owner 2026-11-01)
    if (_scriptRollDir != 0.0f)
    {
        if (_landContact || IsDammageDestroyed() ||
            (Glob.time.toFloat() > _scriptRollUntil && DirectionUp().Y() > 0.9f))
        {
            _scriptRollDir = 0.0f;
        }
        else
        {
            _aileronWanted = -_scriptRollDir;
            _elevatorWanted = 0.0f;
        }
    }

    delta = _aileronWanted - _aileron;
    Limit(delta, -4 * deltaT, 4 * deltaT);
    _aileron += delta;
    Limit(_aileron, -1, +1);

    delta = _elevatorWanted - _elevator;
    Limit(delta, -4 * deltaT, 4 * deltaT);
    _elevator += delta;
    Limit(_elevator, -1, +1);

    bool doServo = false;

    // (OP) an AI pilot high and fast, and not landing, flies with the gear up: its path following (PathAutopilot) asks
    // for the gear down, and the A-10s of the feature reel flew their whole attack with the wheels hanging (owner,
    // 2026-11-01: "the a10 wheel looks wrong"). The joystick's auto-gear-up (JoystickDirPilot) is the same rule.
    if (_pilotGear && !_landContact && PilotUnit() && !PilotUnit()->IsAnyPlayer() &&
        CruisingFlight() &&
        ModelSpeed().Z() > GetType()->GetMaxSpeedMs() * 0.5f &&
        Position().Y() - GLandscape->SurfaceYAboveWater(Position().X(), Position().Z()) > 80.0f)
    {
        _pilotGear = false;
    }

    // (OP) POSEIDON_PLANE_GEAR_LOG=1: each change of a plane's gear wish or damage, with its state, height and speed
    {
        static const bool gearLog = [] {
            const char* e = std::getenv("POSEIDON_PLANE_GEAR_LOG");
            return e && *e == '1';
        }();
        const int code = (_pilotGear ? 1 : 0) | (_gearDammage ? 2 : 0) | (_landContact ? 4 : 0) | (CruisingFlight() ? 8 : 0);
        if (gearLog && code != _gearLogCode)
        {
            _gearLogCode = code;
            LOG_INFO(Physics, "Plane gear: {} gearWanted {} damaged {} landContact {} cruising {} height {:.0f} speed {:.0f}",
                     (const char*)GetDebugName(), int(_pilotGear), int(_gearDammage), int(_landContact),
                     int(CruisingFlight()),
                     Position().Y() - GLandscape->SurfaceYAboveWater(Position().X(), Position().Z()),
                     ModelSpeed().Z());
        }
    }

    float gearWanted = 1 - _pilotGear;
    if (_gearDammage)
    {
        gearWanted = -0.66f;
    }
    if (!Type()->_gearRetracting)
    {
        gearWanted = 0;
    }
    delta = gearWanted - _gearsUp;
    if (fabs(delta) > 0.01)
    {
        doServo = true;
    }
    Limit(delta, -0.5f * deltaT, +0.3f * deltaT);
    float oldGears = _gearsUp;
    _gearsUp += delta;
    const float tholdUp = 0.95f;
    const float tholdDown = 0.05f;
    if (_gearsUp >= tholdUp && oldGears < tholdUp)
    {
        OnEvent(EEGear, false);
    }
    if (_gearsUp <= tholdDown && oldGears > tholdDown)
    {
        OnEvent(EEGear, true);
    }
    Limit(_gearsUp, -1, 1);

    delta = _pilotFlaps * 0.5 - _flaps;
    if (fabs(delta) > 0.01)
    {
        doServo = true;
    }
    Limit(delta, -0.33 * deltaT, 0.33 * deltaT);
    _flaps += delta;
    Limit(_flaps, 0, 1);

    delta = doServo - _servoVol;
    Limit(delta, -2 * deltaT, 2 * deltaT);
    _servoVol += delta;

    float brakeWanted = _pilotBrake;
    if (_landContact && fabs(speed[2]) < 10)
    {
        brakeWanted = 0;
    }
    if (_isDead)
    {
        brakeWanted = 0;
    }
    delta = brakeWanted - _brake;
    Limit(delta, -1 * deltaT, 1 * deltaT);
    _brake += delta;
    Limit(_brake, 0, 1);

    // do not predict too much (MP)
    if (!CheckPredictionFrozen())
    {
        Vector3 force(VZero), friction(VZero);
        Vector3 torque(VZero), torqueFriction(VZero);

        Vector3 wCenter(VFastTransform, ModelToWorld(), GetCenterOfMass());

        Vector3 pForce(VZero), pCenter(VZero);

        float maxSpeed = GetType()->GetMaxSpeedMs();
        float spdCoef = Interpolativ(speed.Z(), maxSpeed * 0.66f, maxSpeed * 1.15f, 1, 0);
        // (OP) backing on the ground (AirplaneType::_taxiReverse; owner, 2026-11-01: "reverse during taxi is not
        // working" -- the wanted speed is held at 0 or more): a gentle push back, to a walking pace
        if (_reverse > 0 && _landContact && speed.Z() > -3.0f)
        {
            force[2] -= _reverse * GetMass() * 1.5f;
        }
        force[2] += _thrust * GetMass() * sqrt(maxSpeed) * (0.4 * G_CONST / 13) * altCoef * spdCoef;
        // real aoa - angle between plane axis and plane speed direction
        // assume x==sin(x) for small x
        float aoa = CalculateAOA(ModelSpeed()) + _flaps * (3 * H_PI / 180);

        float upForce = UpForce(fabs(speed[2]), aoa, maxSpeed) * altCoef;
        force[1] += upForce * G_CONST * GetMass();
#if ARROWS
        AddForce(wCenter, DirectionModelToWorld(force) * InvMass(), Color(0, 1, 0));
#endif
        PoseidonAssert(force.Size() < G_CONST * GetMass() * 10);
        if (_landContact && speed[2] < 15)
        {
            // steering engaged
            pCenter = Vector3(0, 0, 0.75);
            float steerEff = fabs(speed[2] * 6);
            saturateMin(steerEff, 40);
            steerEff *= Type()->_wheelSteeringSensitivity;
            pForce = Vector3(-_rudder * GetMass() * steerEff, 0, 0);
            torque += pCenter.CrossProduct(pForce);
#if ARROWS
            AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass());
#endif
        }
        else
        {
            float sizeCoef = GetRadius() * (1.0 / 6) * Type()->_aileronSensitivity;
            pCenter = Vector3(5, 0, 0);
            pForce = Vector3(0, _aileron * GetMass() * flapEff * G_CONST * 0.8 * sizeCoef, 0);
            torque += pCenter.CrossProduct(pForce);
#if ARROWS
            AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass());
#endif
        }
        pForce = Vector3(0, _elevator * GetMass() * flapEff * G_CONST * 0.6 * Type()->_elevatorSensitivity, 0);
        pCenter = Vector3(0, 0, -5);
        torque += pCenter.CrossProduct(pForce);
#if ARROWS
        AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass(), Color(0, 0, 1));
#endif

        if (_isDead)
        {
            torque += Vector3(1.5, 3.2, -2.5).CrossProduct(Vector3(0, GetMass(), 0));
        }
        else if (fabs(ModelSpeed().Z()) < Type()->_landingSpeed * 0.65f)
        {
            float stall = DetectStall();
            torque += Vector3(1.5, 3.2, -2.5).CrossProduct(Vector3(0, GetMass() * stall, 0));
        }

        float rudderZ = GetRadius() * 0.38f;
        pForce = Vector3(_rudder * GetMass() * flapEff, 0, 0);
        pCenter = Vector3(0, -0.25, -rudderZ); // rudder causes some change in bank as well
        torque += pCenter.CrossProduct(pForce);
        PoseidonAssert(torque.IsFinite());
#if ARROWS
        AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass());
#endif

        pForce = Vector3(bank * 0.3 * GetMass() * flapEff, 0, 0);
        pCenter = Vector3(0, 0, -3);
        torque += pCenter.CrossProduct(pForce);
#if ARROWS
        AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass());
#endif

        float highSpeed = speed[2] / (Type()->_landingSpeed * 0.65f * 0.7f) - 0.3f;
        saturate(highSpeed, 0, 1);
        pForce[1] = (speed[1] * -0.05f + speed[1] * fabs(speed[1]) * -0.10f) * GetMass();
        pForce[0] = (speed[0] * -0.1f + speed[0] * fabs(speed[0]) * -0.04f) * GetMass();
        pForce[2] = 0;
        pCenter = VZero;
        pForce *= highSpeed * altCoef;
        force += pForce;
#if ARROWS
        AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass(), Color(1, 1, 0));
#endif
        if (highSpeed < 1)
        {
            pForce = -speed * 0.25f * (1 - highSpeed) * GetMass();
            pCenter = Vector3(0, 0, -4);
            torque += pCenter.CrossProduct(pForce);
#if ARROWS
            AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce) * InvMass(),
                     Color(0, 0, 1));
#endif
        }

        friction[0] = speed[0] * fabs(speed[0]) * 0.00028 + speed[0] * 0.028;
        friction[1] = speed[1] * fabs(speed[1]) * 0.00050 + speed[1] * 0.050;
        friction[2] = speed[2] * fabs(speed[2]) * 0.00006 + speed[2] * 0.006;
        friction[2] *= (1.0 + _flaps * Type()->_flapsFrictionCoef + fabs(1 - _gearsUp) * 0.5 + 3 * _brake);
        friction *= GetMass() * altCoef;

#if ARROWS
        AddForce(wCenter, DirectionModelToWorld(friction) * InvMass(), Color(1, 0, 0));
#endif

        DirectionModelToWorld(torque, torque);
        DirectionModelToWorld(force, force);
        DirectionModelToWorld(friction, friction);

        // when the plane is banking, nose goes down
        // I have no proper explanation for this, but it happens
        // this force is key for turning
        // bank causes plane front tip to go down (in world coordinate system)
        float noseCoef = fabs(bank);

        saturateMin(noseCoef, 0.6f);
        pForce = Vector3(0, noseCoef * GetMass() * 7 * noseCoef * Type()->_noseDownCoef, 0);
        pCenter = -3 * Direction();
        torque += pCenter.CrossProduct(pForce);

#if ARROWS
        AddForce(pCenter + wCenter, pForce * InvMass(), Color(0, 1, 1));
#endif

        torqueFriction = _angMomentum * 2.0;

        Matrix4 movePos;
        ApplySpeed(movePos, deltaT);
        Frame moveTrans;
        moveTrans.SetTransform(movePos);

#if ARROWS
        AddForce(wCenter, -friction * InvMass());
#endif

        pForce = Vector3(0, -1, 0) * (GetMass() * G_CONST);
        force += pForce;
#if ARROWS
        AddForce(wCenter, pForce * InvMass());
#endif

        float totalPressure = 0;

        wCenter.SetFastTransform(movePos, GetCenterOfMass());

        float soft = 0, dust = 0;
        if (deltaT > 0)
        {
            bool wasLandContact = _landContact;
            _objectContact = false;
            _landContact = false;
            _waterContact = false;

            Vector3 totForce(VZero);

            float crash = 0;
            if (IsLocal())
            {
                CollisionBuffer collision;
                GLandscape->ObjectCollision(collision, this, moveTrans);
                if (collision.Size() > 0)
                {
#define MAX_IN 0.4
#define MAX_IN_FORCE 0.2
#define MAX_IN_FRICTION 0.4

                    _objectContact = true;
                    for (int i = 0; i < collision.Size(); i++)
                    {
                        CollisionInfo& info = collision[i];
                        if (info.object)
                        {
                            if (info.object->GetMass() >= 1000)
                            {
                                Point3 pos = info.object->PositionModelToWorld(info.pos);
                                Vector3 dirOut = info.object->DirectionModelToWorld(info.dirOut);
                                float forceIn = floatMin(info.under, MAX_IN_FORCE);
                                Vector3 pForce = dirOut * GetMass() * 30 * forceIn;
                                pCenter = pos - wCenter;
                                totForce += pForce;
                                torque += pCenter.CrossProduct(pForce);

                                Vector3Val objSpeed = info.object->ObjectSpeed();
                                Vector3 colSpeed = _speed - objSpeed;
                                // if info.under is bigger than MAX_IN, move out
                                if (info.under > MAX_IN)
                                {
                                    Point3 newPos = moveTrans.Position();
                                    float moveOut = info.under - MAX_IN;
                                    newPos += dirOut * moveOut * 0.1;
                                    moveTrans.SetPosition(newPos);
                                }

                                saturateMax(crash, (colSpeed.SquareSize() - 25) * (1.0 / 25));

                                const float maxRelSpeed = 5;
                                if (colSpeed.SquareSize() > Square(maxRelSpeed))
                                {
                                    // adapt _speed to match criterion
                                    colSpeed.Normalize();
                                    colSpeed *= maxRelSpeed;
                                    // only slow down
                                    float oldSize = _speed.Size();
                                    _speed = colSpeed + objSpeed;
                                    if (_speed.SquareSize() > Square(oldSize))
                                    {
                                        _speed = _speed.Normalized() * oldSize;
                                    }
                                }

                                // second is "land friction" - causing no momentum

                                float frictionIn = floatMin(info.under, MAX_IN_FRICTION);
                                pForce[0] = fSign(speed[0]) * 20000;
                                pForce[1] =
                                    speed[1] * fabs(speed[1]) * 1000 + speed[1] * 8000 + fSign(speed[1]) * 10000;
                                pForce[2] = speed[2] * fabs(speed[2]) * 150 + speed[2] * 250 + fSign(speed[2]) * 2000;

                                pForce = DirectionModelToWorld(pForce) * GetMass() * (1.0 / 1000) * frictionIn;
#if ARROWS
                                AddForce(wCenter + pCenter, -pForce * InvMass());
#endif
                                friction += pForce;
                                torqueFriction += _angMomentum * 0.15;
                            }
                        }
                    }
                }
            }

            GroundCollisionBuffer gCollision;
            bool enableLandcontact = true;
            if (wasLandContact)
            {
                float dx, dz;
                GLandscape->RoadSurfaceY(Position(), &dx, &dz);
                Vector3 up(-dx, 1, -dz);
                up.Normalize();
                // check aside and front-back separetelly
                Vector3 relUp = DirectionWorldToModel(up);

                if (fabs(relUp.X()) > 0.17f || fabs(relUp.Z()) > 0.34f) // sin 10 deg, sin 20 deg
                {
                    enableLandcontact = false;
                }
            }
            GLOB_LAND->GroundCollision(gCollision, this, moveTrans, 0.05, 1, enableLandcontact);

            if (gCollision.Size() > 0)
            {
                Vector3 gFriction(VZero);
                float maxUnder = 0;
#define MAX_UNDER 0.1
#define MAX_UNDER_FORCE 0.1
                Shape* landcontact = GetShape()->LandContactLevel();
                int nContactPoint = landcontact ? landcontact->NPos() : 3;
                saturateMax(nContactPoint, gCollision.Size());
                const float nPointCoef = 3.0f / nContactPoint;
                for (int i = 0; i < gCollision.Size(); i++)
                {
                    UndergroundInfo& info = gCollision[i];
                    if (info.under < 0)
                    {
                        continue;
                    }
                    float under;
                    if (info.type == GroundWater)
                    {
                        under = floatMin(info.under, 2) * 0.00025 * nPointCoef;
                        _waterContact = true;
                        if (_speed.SquareSize() > Square(8))
                        {
                            crash = 2;
                        }
                    }
                    else
                    {
                        _landContact = true;
                        if (maxUnder < info.under)
                        {
                            maxUnder = info.under;
                        }
                        under = floatMin(info.under, MAX_UNDER_FORCE);
                    }

                    Vector3 dirOut = Vector3(0, info.dZ, 1).CrossProduct(Vector3(1, info.dX, 0)).Normalized();
                    pForce = dirOut * (GetMass() * 120.0 * under * nPointCoef);
                    pCenter = info.pos - wCenter;
                    torque += pCenter.CrossProduct(pForce);
                    totForce += pForce;

                    if (pForce.SquareSize() > Square(GetMass() * G_CONST * 2))
                    {
                        if (IsLocal())
                        {
                            if (_gearsUp < 0.5)
                            {
                                _gearDammage = true;
                            }
                        }
                    }

#if ARROWS
                    AddForce(wCenter + pCenter, pForce * InvMass());
#endif

                    Vector3 sSpeed = speed - dirOut * (dirOut * speed);
                    float pressure = under * 10 * nPointCoef;
                    pForce[0] = fSign(sSpeed[0]) * 24000 * pressure;
                    pForce[1] = fSign(sSpeed[1]) * 24000 * pressure;
                    pForce[2] = sSpeed[2] * 300 * pressure + fSign(sSpeed[2]) * 500 * pressure;

                    if (info.texture)
                    {
                        soft = info.texture->Roughness() * 2.5;
                        dust = info.texture->Dustness() * 2.5;
                    }

                    pForce[0] += pressure * soft * sSpeed[0] * fabs(sSpeed[0]) * 100;
                    pForce[1] += pressure * soft * sSpeed[1] * fabs(sSpeed[1]) * 100;
                    pForce[2] += pressure * soft * sSpeed[2] * fabs(sSpeed[2]) * 25;

                    if (IsDammageDestroyed() || !enableLandcontact)
                    {
                        if (fabs(sSpeed[2]) > 2)
                        {
                            pForce[2] += fSign(sSpeed[2]) * 160000 * pressure;
                        }
                        else
                        {
                            pForce[2] += fSign(sSpeed[2]) * 40000 * pressure;
                        }
                    }
                    else if (fabs(sSpeed[2]) < 25)
                    {
                        pForce[2] += fSign(sSpeed[2]) * 20000 * pressure * _pilotBrake;
                    }

                    totalPressure += pressure;

                    if (fabs(sSpeed[0]) < 0.1)
                    {
                        pForce[0] = 0;
                    }
                    if (fabs(sSpeed[1]) < 0.1)
                    {
                        pForce[1] = 0;
                    }
                    if (fabs(sSpeed[2]) < 0.1)
                    {
                        pForce[2] = 0;
                    }

                    pForce = DirectionModelToWorld(pForce) * nPointCoef * (GetMass() * (1.0 / 10000));

                    if (pForce.SquareSize() > Square(GetMass() * G_CONST))
                    {
                        if (IsLocal())
                        {
                            if (_gearsUp < 0.5)
                            {
                                _gearDammage = true;
                            }
                        }
                    }

                    friction += pForce;

#if ARROWS
                    AddForce(wCenter + pCenter + Vector3(0, 0.2, 0), -pForce * InvMass());
#endif
                    torque -= pCenter.CrossProduct(pForce); // sub: it is friction

                    torqueFriction += _angMomentum * 0.5;
                }
                if (_waterContact)
                {
                    const SurfaceInfo& info = GLandscape->GetWaterSurface();
                    soft = info._roughness * 2.5;
                    dust = info._dustness * 2.5;
                }
                if (_gearsUp > 0.5)
                {
                    saturateMax(crash, (_speed.SquareSize() - 25) * (1.0 / 20));
                }
                else if (_gearsUp > -0.5)
                {
                    Vector3 crashSpeed = ModelSpeed();
                    crashSpeed[0] = DecreaseAbs(crashSpeed[0], 2);
                    crashSpeed[1] = DecreaseAbs(crashSpeed[1], 3);
                    crashSpeed[2] = DecreaseAbs(crashSpeed[2], maxSpeed * 0.40);
                    saturateMax(crash, (crashSpeed.SquareSize() - 15) * (1.0 / 20));
                }
                else
                {
                    Vector3 crashSpeed = ModelSpeed();
                    crashSpeed[0] = DecreaseAbs(crashSpeed[0], 2);
                    crashSpeed[1] = DecreaseAbs(crashSpeed[1], 2);
                    crashSpeed[2] = DecreaseAbs(crashSpeed[2], maxSpeed * 0.25);
                    saturateMax(crash, (crashSpeed.SquareSize() - 10) * (1.0 / 20));
                }
                if (maxUnder > MAX_UNDER)
                {
                    Point3 newPos = moveTrans.Position();
                    float moveUp = maxUnder - MAX_UNDER;
                    newPos[1] += moveUp;
                    moveTrans.SetPosition(newPos);

                    if (_speed.SquareSize() > Square(70))
                    {
                        _speed.Normalize();
                        _speed *= 70;
                    }
                    saturateMax(_speed[1], -0.1);
                }
                if (_waterContact)
                {
                    friction += 8 * _speed;
                }
            }
            force += totForce;

            if (crash > 0)
            {
                if (Glob.time > _disableDammageUntil)
                {
                    _disableDammageUntil = Glob.time + 0.5;
                    _doCrash = CrashLand;
                    if (_objectContact)
                    {
                        _doCrash = CrashObject;
                    }
                    if (_waterContact)
                    {
                        _doCrash = CrashWater;
                    }
                    _crashVolume = crash;
                    saturateMax(_crashVolume, crash);

                    CrashDammage(crash);
                    // (OP) a plane flown into the ground goes up in a fireball (owner, 2026-11-01: "make sure if a
                    // plane crashes to the ground it will end in a fireball explosion")
                    // -- flown into it: a plane parked on a carrier deck or a pad settles onto it at mission start with a
                    // hard contact but no speed, and went up with the planes beside it (Showcase_Jets, 2026-11-05)
                    if (crash > 5 && !_waterContact && _speed.SquareSize() > Square(15.0f))
                        CrashFireball();
                    if (IsLocal() && crash > 5)
                    {
                        float maxTime = 5 - crash * 0.2;
                        saturate(maxTime, 0.5, 3);
                        if (_explosionTime > Glob.time + maxTime)
                        {
                            _explosionTime = Glob.time + GRandGen.Gauss(0, maxTime * 0.3, maxTime);
                        }
                    }
                }
            }
        }

        if (_pilotBrake > 0.5f && _landContact)
        {
            if (_speed.SquareSize() < 0.5f)
            {
                _speed = VZero;
            }
        }

        _lastAngVelocity = _angVelocity; // helper for prediction
        ApplyForces(deltaT, force, torque, friction, torqueFriction);

        if (prec <= SimulateCamera)
        {
            _head.Move(deltaT, moveTrans, *this);
        }

        if (prec <= SimulateVisibleFar && _landContact && DirectionUp().Y() >= 0.3 && fabs(ModelSpeed()[2]) > 1)
        {
            float dSoft = floatMax(dust, 0.001) * totalPressure;
            float density = fabs(ModelSpeed()[2]) * (1.0 / 10) * dSoft * (2 + _pilotBrake * 8);
            density *= GetMass() * (1.0 / 40000);
            if (density >= 0.002)
            {
                Vector3 lPos = PositionModelToWorld(Type()->_lDust);
                Vector3 rPos = PositionModelToWorld(Type()->_rDust);
                saturate(density, 0, 1);
                float dustColor = dSoft * 8;
                saturate(dustColor, 0, 1);
                Color color = Color(0.51, 0.46, 0.33) * dustColor + Color(0.5, 0.5, 0.5) * (1 - dustColor);
                _leftDust.SetColor(color);
                _rightDust.SetColor(color);
                _leftDust.Simulate(lPos + _speed * 0.1, _speed * 0.66, density, deltaT);
                _rightDust.Simulate(rPos + _speed * 0.1, _speed * 0.66, density, deltaT);
            }
        }

        if (_isDead && (_landContact || _objectContact))
        {
            // (OP) a plane shot down goes up in a fireball where it strikes, not only a puff of its smoke
            if (!_waterContact && _speed.SquareSize() > Square(15.0f))
                CrashFireball();
            NeverDestroy();
            SmokeSourceVehicle* smoke = dyn_cast<SmokeSourceVehicle>(GetSmoke());
            if (smoke)
            {
                smoke->Explode();
            }
        }

        Move(moveTrans); // finally apply move
        DirectionWorldToModel(_modelSpeed, _speed);
    } // if (!CheckPredictionFrozen())

    if (EnableVisualEffects(prec))
    {
        if (_mGunClouds.Active() || _mGunFire.Active())
        {
            Matrix4Val toWorld = Transform();
            Vector3Val dir = toWorld.Direction();
            Vector3 gunPos(VFastTransform, toWorld, Type()->_gunPos);
            _mGunClouds.Simulate(gunPos, Speed() * 0.7 + dir * 5.0, 0.35, deltaT);
            _mGunFire.Simulate(gunPos, deltaT);
        }
    }

    base::Simulate(deltaT, prec);
}

Vector3 Airplane::GetEyeDirection() const
{
    AIUnit* unit = CommanderUnit();
    if (!unit)
    {
        return base::GetEyeDirection();
    }
    if (unit != PilotUnit())
    {
        return base::GetEyeDirection();
    }
    if (QIsManual(unit))
    {
        return base::GetEyeDirection();
    }
    Person* person = unit->GetPerson();
    Target* tgt = _fire._fireTarget;
    if (!tgt)
    {
        tgt = unit->GetTargetAssigned();
    }
    if (!tgt)
    {
        return base::GetEyeDirection();
    }
    Vector3 tgtPos = tgt->LandAimingPosition();
    Vector3 relDir = PositionWorldToModel(tgtPos);
    float heading = atan2(relDir.X(), relDir.Z());
    float dive = 0;
    float fov = 1;
    Type()->_viewPilot.LimitVirtual(CamInternal, heading, dive, fov);
    Matrix3 rotHeading(MRotationY, -heading);
    Vector3 dir = rotHeading.Direction();
    Vector3 wDir = DirectionModelToWorld(dir);
    if (person)
    {
        // Matrix4P invTrans = person->WorldTransform().InverseRotation();
        //  our model space is worldspace of the person
        // Vector3 personDir = invTrans.Rotate(wDir);
        person->AimObserver(dir);
    }
    return wDir;
}

bool Airplane::IsContinuous(CameraType camType) const
{
    return false; // input.IsLookAroundEnabled();
}

bool Airplane::Airborne() const
{
    return !_landContact;
}

bool AirplaneAuto::IsAway(float factor)
{
    return false;
}

void AirplaneAuto::EngineOn()
{
    base::EngineOn();
}
void AirplaneAuto::EngineOff()
{
    _thrustWanted = 0;
    base::EngineOff();
}

float Airplane::GetEngineVol(float& freq) const
{
    freq = _rndFrequency * (_thrust + 0.5) * _rpm;
    return (_thrust + 0.5);
}

float Airplane::GetEnvironVol(float& freq) const
{
    freq = 1;
    return _speed.Size() / Type()->GetMaxSpeedMs();
}

void Airplane::Sound(bool inside, float deltaT)
{
    if (_servoVol > 0.001)
    {
        const SoundPars& pars = Type()->GetServoSound();
        if (!_servoSound)
        {
            _servoSound = GSoundScene->OpenAndPlay(pars.name, Position(), Speed());
        }
        if (_servoSound)
        {
            float vol = pars.vol * _servoVol;
            float freq = pars.freq;
            _servoSound->SetVolume(vol, freq); // volume, frequency
            _servoSound->Set3D(!inside);
            _servoSound->SetPosition(Position(), Speed());
        }
    }
    else
    {
        _servoSound.Free();
    }

    base::Sound(inside, deltaT);
}

void Airplane::UnloadSound()
{
    base::UnloadSound();
}

Matrix4 Airplane::InsideCamera(CameraType camType) const
{
    return base::InsideCamera(camType);
}

int Airplane::InsideLOD(CameraType camType) const
{
    return base::InsideLOD(camType);
}

void Airplane::InitVirtual(CameraType camType, float& heading, float& dive, float& fov) const
{
    base::InitVirtual(camType, heading, dive, fov);
}

void Airplane::LimitVirtual(CameraType camType, float& heading, float& dive, float& fov) const
{
    base::LimitVirtual(camType, heading, dive, fov);
}

bool Airplane::IsAnimated(int level) const
{
    return true;
}
bool Airplane::IsAnimatedShadow(int level) const
{
    return !ShadowPoseFrozen();
}

void Airplane::Animate(int level)
{
    Type()->_lFlap.Rotate(_shape, -_flaps * 0.5, level);
    Type()->_rFlap.Rotate(_shape, +_flaps * 0.5, level);
    Type()->_lElevator.Rotate(_shape, -_elevator * 0.5, level);
    Type()->_rElevator.Rotate(_shape, -_elevator * 0.5, level);
    float abOff = _brake * 1.5;
    float tAileron = floatMin(_aileron * 0.5 + abOff, +1.4);
    float bAileron = floatMax(_aileron * 0.5 - abOff, -1.4);
    Type()->_lAileronT.Rotate(_shape, tAileron, level);
    Type()->_lAileronB.Rotate(_shape, bAileron, level);
    Type()->_rAileronT.Rotate(_shape, bAileron, level);
    Type()->_rAileronB.Rotate(_shape, tAileron, level);
    Type()->_lRudder.Rotate(_shape, -_rudder * 0.4, level);
    Type()->_rRudder.Rotate(_shape, -_rudder * 0.4, level);
    for (int i = 0; i < Type()->MaxRotors; i++)
    {
        Type()->_rotors[i].Rotate(_shape, _rotorPosition, level);
    }
    // a blur selection of a few vertices is an Arma proxy disc CWA does not draw: keep the
    // turning blades instead of hiding them (as for helicopters)
    const int blurSel = Type()->_rotorMove.GetSelection(level);
    const bool realBlur = blurSel >= 0 && _shape->Level(level) && _shape->Level(level)->NamedSel(blurSel).Size() > 8;
    if (_rotorSpeed < 1.0 || !realBlur)
    {
        Type()->_rotorMove.Hide(_shape, level);
    }
    else
    {
        Type()->_rotorStill.Hide(_shape, level);
    }

    Matrix4 fGear(MRotationX, -_gearsUp * (H_PI * Type()->_gearFrontAngle));
    Type()->_fWheel.Apply(_shape, fGear, level);
    // (folded, then shifted in the plane's axes: the right factor applies first)
    Matrix4 bGear = Matrix4(MTranslation, Type()->_gearMainShift * _gearsUp) *
                    Matrix4(MRotationX, -_gearsUp * (H_PI * Type()->_gearMainAngle));
    if (Type()->_gearHideUp && _gearsUp > 0.98f)
    {
        // fully up: each leg collapsed onto its hinge (Apply scales about it), which is inside the airframe
        const Matrix4 gone(MScale, 0.001f, 0.001f, 0.001f);
        fGear = fGear * gone;
        bGear = bGear * gone;
    }
    Type()->_rWheel.Apply(_shape, bGear, level);
    Type()->_lWheel.Apply(_shape, bGear, level);
    // Arma 1 legs retract forward about their own axes (A-10); the nose leg like OFP's
    // front wheel, the main legs like its rear ones
    const auto& cfgGear = Type()->_a1CfgGear;
    if (!cfgGear.empty())
    {
        // the model's own gear (BuildA1CfgGear): each part by its own angle, carried by its parent
        std::vector<Matrix4> world(cfgGear.size(), Matrix4(MIdentity));
        for (size_t i = 0; i < cfgGear.size(); i++)
        {
            const auto& part = cfgGear[i];
            Matrix4 local(MIdentity);
            if (part.animated)
            {
                const float span = part.value1 - part.value0;
                float p = fabs(span) > 1e-6f ? (_gearsUp - part.value0) / span : (_gearsUp >= part.value1 ? 1.0f : 0.0f);
                saturate(p, 0, 1);
                local = RotationAboutAxis(part.centre, part.axis, part.angle0 + p * (part.angle1 - part.angle0));
            }
            if (part.wheel && fabs(_a1WheelPhase) > 1e-4f)
                local = local * Matrix4(MTranslation, part.wheelCentre) * Matrix4(MRotationX, _a1WheelPhase) *
                        Matrix4(MTranslation, -part.wheelCentre);
            world[i] = part.parent >= 0 ? world[part.parent] * local : local;
            if (part.sel.GetSelection(level) >= 0)
                part.sel.Transform(_shape, world[i], level);
        }
    }
    for (int i = 0; cfgGear.empty() && i < Type()->_nA1Gear; i++)
    {
        Matrix4 leg = Type()->_a1GearRestUp ? Matrix4(MRotationX, Type()->_a1GearDownAngle[i] * (1 - _gearsUp))
                                            : (Type()->_a1GearFront[i] ? fGear : bGear);
        if (Type()->_a1GearWheel[i] && fabs(_a1WheelPhase) > 1e-4f)
        {
            // spin about the wheel's own centre, then swing with the leg about its hinge:
            // Apply wraps the matrix about the hinge, so the spin goes in hinge-relative
            const Vector3 rel = Type()->_a1GearWheelCentre[i] - Type()->_a1Gear[i].Center(level);
            leg = leg * Matrix4(MTranslation, rel) * Matrix4(MRotationX, _a1WheelPhase) * Matrix4(MTranslation, -rel);
        }
        Type()->_a1Gear[i].Apply(_shape, leg, level);
    }
    for (int i = 0; cfgGear.empty() && i < Type()->_nA1Hatch; i++)
        Type()->_a1Hatch[i].Rotate(_shape, Type()->_a1HatchAngle[i] * _gearsUp, level);

    if (_mGunFireFrames > 0 || Glob.uiTime < _mGunFireTime + 0.05)
    {
        Type()->_animFire.Unhide(_shape, level);
        Type()->_animFire.SetPhase(_shape, level, _mGunFirePhase);
        _mGunFireFrames--;
    }
    else
    {
        Type()->_animFire.Hide(_shape, level);
    }

    // indicators
    float value = fastFmod(Position().Y(), 304);
    Type()->_altRadarIndicator.SetValue(_shape, level, value);
    Type()->_altRadarIndicator2.SetValue(_shape, level, value);
    value = Position().Y() - GLandscape->SurfaceYAboveWater(Position().X(), Position().Z());
    Type()->_altBaroIndicator.SetValue(_shape, level, value);
    value = fabs(ModelSpeed()[2]);
    Type()->_speedIndicator.SetValue(_shape, level, value);
    value = _speed.Y();
    Type()->_vertSpeedIndicator.SetValue(_shape, level, value);
    Type()->_vertSpeedIndicator2.SetValue(_shape, level, value);
    value = _rpm * _thrust;
    Type()->_rpmIndicator.SetValue(_shape, level, value);
    value = atan2(Direction().X(), Direction().Z());
    Type()->_compass.SetValue(_shape, level, value);
    Type()->_compass2.SetValue(_shape, level, value);
    Type()->_watch.SetTime(_shape, level, Glob.clock);
    Type()->_watch2.SetTime(_shape, level, Glob.clock);

    // vario
    {
        Vector3Val dir = Type()->_varioDirection[level];
        Matrix3 rot(MDirection, dir, VUp);
        Matrix3 invRot(MInverseRotation, rot);

        Vector3 up = InvTransform().DirectionUp();
        up[2] = -up[2];

        up = invRot * up;
        Matrix3 orient(MUpAndDirection, up, VForward);
        orient = rot * orient;

        Matrix4 trans;
        trans.SetPosition(VZero);
        trans.SetOrientation(orient);
        Type()->_vario.Apply(_shape, trans, level);
    }

    base::Animate(level);
}

void Airplane::Deanimate(int level)
{
    Type()->_lFlap.Restore(_shape, level);
    Type()->_rFlap.Restore(_shape, level);
    Type()->_lElevator.Restore(_shape, level);
    Type()->_rElevator.Restore(_shape, level);
    Type()->_lAileronT.Restore(_shape, level);
    Type()->_rAileronT.Restore(_shape, level);
    Type()->_lAileronB.Restore(_shape, level);
    Type()->_rAileronB.Restore(_shape, level);
    Type()->_lRudder.Restore(_shape, level);
    Type()->_rRudder.Restore(_shape, level);
    for (int i = 0; i < Type()->MaxRotors; i++)
    {
        Type()->_rotors[i].Restore(_shape, level);
    }

    Type()->_rotorStill.Unhide(_shape, level);
    Type()->_rotorMove.Unhide(_shape, level);

    Type()->_fWheel.Restore(_shape, level);
    Type()->_lWheel.Restore(_shape, level);
    Type()->_rWheel.Restore(_shape, level);
    for (int i = 0; i < Type()->_nA1Gear; i++)
    {
        Type()->_a1Gear[i].Restore(_shape, level);
    }
    for (int i = 0; i < Type()->_nA1Hatch; i++)
        Type()->_a1Hatch[i].Restore(_shape, level);
    for (const auto& part : Type()->_a1CfgGear)
        if (part.sel.GetSelection(level) >= 0)
            part.sel.Restore(_shape, level);
    base::Deanimate(level);
}

AirplaneAuto::AirplaneAuto(VehicleType* name, Person* pilot)
    : Airplane(name, pilot), _pilotHeading(0), _pilotSpeed(0), _pilotHeight(0), _defPilotHeight(100),

      _pilotAvoidHigh(TIME_MIN), _pilotAvoidHighHeight(0), _pilotAvoidLow(TIME_MIN), _pilotAvoidLowHeight(100000),

      _dirCompensate(0.5), _state(AutopilotNear), _pressedForward(false), _pressedBack(false), _pilotBank(0),
      _pilotDive(0), _pilotHelperHeight(true), _pilotHelperDir(true), _pilotHelperThrust(true),
      _pilotHelperBankDive(true), _forceDive(1), _pilotHeadingSet(false), _pilotDiveSet(false),

      _targetOutOfAim(false), _planeState(TaxiIn) // get ready for take-off
{
}

void AirplaneAuto::Simulate(float deltaT, SimulationImportance prec)
{
    SimulateUnits(deltaT);

    if (!_isDead)
    {
        if (PilotUnit() && PilotUnit()->GetLifeState() == AIUnit::LSAlive)
        {
            if (_planeState == Flight && _landContact && DirectionUp().Y() > 0.5)
            {
                if (!QIsManual())
                {
                    _planeState = TaxiOff;
                }
                else
                {
                    _planeState = Takeoff;
                }
            }

            float surfaceY = GLOB_LAND->SurfaceYAboveWater(Position().X(), Position().Z());

            {
                bool setControls = _pilotHelperBankDive;

                float aoa = CalculateAOA(ModelSpeed());
                float height = Position().Y() - surfaceY;

                Vector3 ilsPos, ilsDir;
                GWorld->GetILS(ilsPos, ilsDir, _targetSide, Airport());
                if (_pilotHelperThrust)
                {
#define EST_DELTA 2.0f
                    float relSpeed = ModelSpeed().Z();
                    float speedWanted = _pilotSpeed;
                    Vector3 accel = DirectionWorldToModel(_acceleration);
                    float changeAccel = (speedWanted - relSpeed) * (1 / EST_DELTA) - accel[2];

                    if (_reverse > 0)
                    {
                        // (OP) backing (AirplaneType::_taxiReverse): the wheel brake off, or it holds the plane
                        // still against the push back (and zeroes its speed below 0.7 m/s)
                        _thrustWanted = 0;
                        _pilotBrake = 0;
                    }
                    else if (fabs(speedWanted) < 2)
                    {
                        _thrustWanted = 0;
                        _pilotBrake = 1;
                    }
                    else if (relSpeed - speedWanted > 5)
                    {
                        _thrustWanted = 0;
                        _pilotBrake = (relSpeed - speedWanted) * 0.1f;
                        saturate(_pilotBrake, 0, 1);
                    }
                    else
                    {
                        _thrustWanted = changeAccel * 0.1f + _thrust;
                        _pilotBrake = 0;
                    }
                }

                Matrix3Val orientation = Orientation();

                const float dirEstT = _dirCompensate;
                Matrix3Val derOrientation = _angVelocity.Tilda() * orientation;
                Matrix3Val estOrientation = orientation + derOrientation * dirEstT;
                Vector3Val estDirection = estOrientation.Direction().Normalized();

                float curHeading = atan2(estDirection[0], estDirection[2]);
                float changeHeading = AngleDifference(_pilotHeading, curHeading);

                const float estT = 2.0f;
                const int nSamples = 4;
                Vector3 step = _speed * 0.5f;

                Vector3 estPos = Position() + _speed * estT + _acceleration * estT * estT * 0.5;

                float estSurfY = GLOB_LAND->SurfaceYAboveWater(estPos.X(), estPos.Z());
                float maxSurfaceY = estSurfY;

                Vector3 tPos = Position();
                for (int s = nSamples; --s >= 0;)
                {
                    const float surfY = GLOB_LAND->SurfaceYAboveWater(tPos.X(), tPos.Z());
                    saturateMax(maxSurfaceY, surfY);
                    tPos += step;
                }
                // (OP) a fast jet sees the ground further ahead (2026-11-05, Arma 1 Su-34 at 950 km/h and AV-8B at
                // 640 km/h flew into Sara's central ridge -- the ground climbs 280 m in 300 m -- seconds after a FLY
                // start, while CWA's Su-25 and A-10 on the very same tracks cleared it): the two seconds above are
                // 300 m at CWA's cruise but the pull-up a jet needs grows with the square of its speed. Above
                // 150 m/s (540 km/h, faster than any CWA plane cruises) the ground is looked at further along the
                // flight path, up to 8 s; the estimated position itself stays two seconds ahead, so the height loop
                // is CWA's -- it just climbs early for a ridge it would not clear. At CWA speeds nothing changes.
                {
                    const float terrainT = floatMin(estT + (ModelSpeed().Z() - 150.0f) * 0.04f, 8.0f);
                    for (float t = estT + 0.5f; t <= terrainT; t += 0.5f)
                    {
                        const Vector3 aPos = Position() + _speed * t;
                        saturateMax(maxSurfaceY, GLOB_LAND->SurfaceYAboveWater(aPos.X(), aPos.Z()));
                    }
                }

                float estHeight = estPos.Y() - maxSurfaceY;

                float minHeight = ModelSpeed()[2] * 0.5f + 10;
                saturateMin(minHeight, 20);
                saturateMax(_pilotHeight, minHeight);
                float diveWanted = 0;
                bool diveWantedSet = false;

                // landing speed: 200 km/h for 600 km/h max (A10)
                // landing speed: 100 km/h for 300 km/h max and less (Cessna)

                float landingSpeed = Type()->_landingSpeed;
                float stallSpeed = Type()->_stallSpeed;

                // The landing pattern was written for runways that run north-south (every
                // OFP/CWA island): its offsets were +X and its "off the centreline" tests
                // read the X components. Measure them across the runway instead. For a
                // north-south runway (ilsDir = 0,y,-1) runwaySide is +X, so those islands
                // behave exactly as before; an east-west runway (Sahrani's Paraiso) now works.
                Vector3 runwaySide(-ilsDir.Z(), 0, ilsDir.X());
                if (runwaySide.SquareSize() > 1e-6f)
                {
                    runwaySide.Normalize();
                }
                else
                {
                    runwaySide = Vector3(1, 0, 0);
                }
                const float dirAcrossRunway = Direction() * runwaySide;
                // The pattern heights (100 m, 92 m on final) are above the ground under the
                // plane. That only works when the runway sits near sea level: Paraiso is
                // 140 m up a cliff with its whole approach over the sea, so a plane 100 m
                // over the water was 200-280 m under the approach points it had to reach
                // within 200/500 m -- it circled them for ever -- and on final it would
                // have been below the runway. Hold at least that height above the runway
                // instead; over ground at runway level this is the same as before.
                const float runwayAboveGround = ilsPos.Y() - surfaceY;
                auto patternHeight = [runwayAboveGround](float h) { return floatMax(h, h + runwayAboveGround); };

                bool elevatorSet = false;
                if (_planeState == Marshall)
                {
                    Vector3 approachPos = ilsPos + ilsDir * 3000 + runwaySide * 650;
                    Vector3 relPos = approachPos - Position();
                    _pilotHeading = atan2(relPos.X(), relPos.Z());
                    changeHeading = AngleDifference(_pilotHeading, curHeading);
                    Limit(changeHeading, -0.7f, +0.7f);
                    _pilotHeight = patternHeight(100);
                    _pilotSpeed = landingSpeed * 2;
                    // horizontal distance: the height is the height controller's job
                    if (relPos.SquareSizeXZ() < Square(500))
                    {
                        _planeState = Approach;
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == Approach)
                {
                    Vector3 approachPos = ilsPos + ilsDir * 2000 + runwaySide * 90;
                    Vector3 relPos = approachPos - Position();
                    _pilotHeading = atan2(relPos.X(), relPos.Z());
                    changeHeading = AngleDifference(_pilotHeading, curHeading);
                    Limit(changeHeading, -0.7f, +0.7f);
                    _pilotHeight = patternHeight(100);
                    _pilotSpeed = landingSpeed * 1.5f;
                    if (relPos.SquareSizeXZ() < Square(500))
                    {
                        _pilotSpeed = landingSpeed * 1.2f;
                    }
                    if (relPos.SquareSizeXZ() < Square(200))
                    {
                        _planeState = Final;
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == Final)
                {
                    Vector3 finalPos = ilsPos + ilsDir * 1000;
                    Vector3 relPos = finalPos - Position();
                    _pilotHeading = atan2(relPos.X(), relPos.Z());
                    changeHeading = AngleDifference(_pilotHeading, curHeading);
                    Limit(changeHeading, -0.5f, +0.5f);
                    _pilotHeight = patternHeight(92);

                    _pilotSpeed = landingSpeed * 1.0f;
                    if (relPos.SquareSizeXZ() < Square(200))
                    {
                        if (ModelSpeed()[2] < landingSpeed * 1.5f && fabs(dirAcrossRunway) < H_PI / 4)
                        {
                            _planeState = Landing;
                        }
                        else
                        {
                            _planeState = Marshall;
                        }
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == Landing || _planeState == Touchdown)
                {
                    _pilotHelperHeight = false;
                    _pilotHelperThrust = true;
                    _pilotHelperBankDive = true;
                    _pilotFlaps = 2;
                    _pilotGear = true;
                    _pilotSpeed = landingSpeed;
                    if (!_landContact)
                    {
                        float distance = (Position() - ilsPos) * ilsDir; //.Distance(ilsPos);
                        Vector3 ilsCPos = ilsPos + Vector3(0, 1.5f, 0) + ilsDir * distance;
                        Vector3 relPos = ilsPos - Position();
                        if (_planeState == Touchdown)
                        {
                            float y = ilsCPos[1];
                            ilsCPos = ilsPos - ilsDir * 500;
                            ilsCPos[1] = y;
                            relPos = ilsCPos - Position();
                        }
                        _pilotHeading = atan2(relPos.X(), relPos.Z());
                        changeHeading = AngleDifference(_pilotHeading, curHeading);
                        Limit(changeHeading, -0.2f, +0.2f);
                        float touchdownY = ilsPos[1];
                        float ilsY = ilsCPos.Y() - touchdownY;
                        saturateMin(ilsY, 100);
                        ilsY += touchdownY;
                        float above = Position().Y() - ilsY - 2.0f;
                        if (distance < 200)
                        {
                            if (Position().Y() - touchdownY > 40)
                            {
                                _planeState = WaveOff;
                                LOG_DEBUG(Physics, "WaveOff far: too high {:.1f}", Position().Y() - touchdownY);
                            }
                            else if (fabs(relPos * runwaySide > 25) || fabs(dirAcrossRunway) > 0.15f)
                            {
                                _planeState = WaveOff;
                                LOG_DEBUG(Physics, "WaveOff far: pos.x {:.1f}, dir.x {:.4f}", relPos * runwaySide,
                                          dirAcrossRunway);
                            }
                            else if (_planeState != Touchdown && Position().Y() - touchdownY < 15)
                            {
                                if (fabs(relPos * runwaySide < 13) && fabs(dirAcrossRunway) < 0.06)
                                {
                                    _planeState = Touchdown;
                                }
                                else
                                {
                                    _planeState = WaveOff;
                                    LOG_DEBUG(Physics, "WaveOff: pos.x {:.1f}, dir.x {:.4f}", relPos * runwaySide,
                                              dirAcrossRunway);
                                }
                            }
                        }
                        const float estT = 3.0f;
                        float estDescent = -_speed[1] - _acceleration[1] * estT;
                        const float landDescent = ilsDir[1] * _speed.SizeXZ();
                        float descent = landDescent + above * 0.5f;
                        float aoaWanted = Type()->_landingAoa;
                        _thrustWanted = _thrust + (aoa - aoaWanted) * 6.0f;
                        diveWanted = 6.5f * (H_PI / 180);
                        diveWantedSet = true;
                        float maxDescent = landDescent * 1.25f;
                        if (_planeState == Touchdown)
                        {
                            const float normDescent = ilsDir[1] * landingSpeed;
                            Limit(descent, normDescent * 0.25f, normDescent * 0.5f);
                            Limit(changeHeading, -0.05f, +0.05f);
                        }
                        else
                        {
                            Limit(descent, 0, maxDescent);
                        }
                        float dive = Direction().Y();
                        diveWanted = dive - (descent - estDescent) * 0.05f;
                        saturate(diveWanted, -0.2f, +0.15f);
#if _DEBUG
                        GlobalShowMessage(100, "dive %.2f->%.2f, descent %.2f, est %.2f", dive, diveWanted, descent,
                                          estDescent);
#endif
                        if (_planeState == Touchdown && Position().Y() - touchdownY < 4)
                        {
                            _thrustWanted = -1;
                        }
                        if (_thrustWanted < 0)
                        {
                            _pilotBrake = -_thrustWanted;
                        }
                        else
                        {
                            _pilotBrake = 0;
                        }
                    }
                    else
                    {
                        Vector3 ilsCPos = ilsPos - ilsDir * 700;
                        Vector3 relPos = ilsCPos - Position();
                        _pilotHeading = atan2(relPos.X(), relPos.Z());
                        changeHeading = AngleDifference(_pilotHeading, curHeading);
                        Limit(changeHeading, -0.2, +0.2);
                        _thrustWanted = 0;
                        _pilotSpeed = 0;
                        _pilotBrake = 1;
                        diveWanted = 0;
                        diveWantedSet = true;
                        if (fabs(ModelSpeed()[2] < 20))
                        {
                            _pilotFlaps = 0;
                            _planeState = TaxiOff;
                        }
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == WaveOff)
                {
                    _pilotHeight = fabs(ModelSpeed()[2]) * 1.5 - 30;
                    saturateMax(_pilotHeight, 10);
                    _pilotSpeed = 50;
                    Vector3 ilsCPos = ilsPos - ilsDir * 700;
                    Vector3 relPos = ilsCPos - Position();
                    _pilotHeading = atan2(relPos.X(), relPos.Z());
                    changeHeading = AngleDifference(_pilotHeading, curHeading);
                    Limit(changeHeading, -0.5, +0.5);
                    if (relPos * ilsDir > 0)
                    {
                        _planeState = Marshall;
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == TaxiOff)
                {
                    if (!_landContact && ModelSpeed()[2] > 60)
                    {
                        _planeState = Flight;
                    }
                    else
                    {
                        if (TaxiOffAutopilot())
                        {
                            EngineOff();
                            _planeState = TaxiIn;
                        }

                        changeHeading = AngleDifference(_pilotHeading, curHeading);
                        Limit(changeHeading, -0.4, +0.4);
                        _elevatorWanted = 0;
                        elevatorSet = true;
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }
                else if (_planeState == TaxiIn)
                {
                    if (!_landContact && ModelSpeed()[2] > 60)
                    {
                        _planeState = Flight;
                    }
                    else
                    {
                        if (TaxiInAutopilot())
                        {
                            _planeState = Takeoff;
                        }

                        changeHeading = AngleDifference(_pilotHeading, curHeading);
                        Limit(changeHeading, -0.4, +0.4);
                        elevatorSet = true;
                    }
                    setControls = true;
                    _rudderWanted = 0;
                }

                saturateMin(_pilotSpeed, GetType()->GetMaxSpeedMs() * 1.5f);

                float bankWanted = 0;
                if (_pilotHelperDir)
                {
                    float bankFactor = 1;
                    if (ModelSpeed().Z() < landingSpeed * 2)
                    {
                        float slow = (landingSpeed * 2 - ModelSpeed().Z()) / landingSpeed;
                        // slow is 0 at zSpeed == landingSpeed*2
                        // slow is 1 at zSpeed == landingSpeed
                        saturate(slow, 0, 1);
                        bankFactor = 1 + slow;
                    }
                    bankWanted = -changeHeading * 4 * bankFactor;
                    if (!QIsManual() && _sweepTarget)
                    {
                        const float bankTurningWell = 0.5f;
                        if (fabs(bankWanted) < bankTurningWell)
                        {
                            float changeFactor = floatMin(10, fabs(changeHeading) * 300 + 1);
                            bankWanted *= changeFactor;
                            saturate(bankWanted, -bankTurningWell, +bankTurningWell);
                        }
                    }
                }
                else
                {
                    bankWanted = _pilotBank;
                }
                if (_pilotHelperHeight)
                {
                    if (ModelSpeed().Z() < stallSpeed * 2)
                    {
                        float fast = (ModelSpeed().Z() - stallSpeed) / stallSpeed;
                        saturate(fast, 0, 1);
                        float maxBank = fast * 0.5 + 0.4;
                        saturate(bankWanted, -maxBank, +maxBank);
                    }
                }
                saturate(bankWanted, -0.9, 0.9);

                float bank = estOrientation.DirectionAside().Y();
                float dive = estOrientation.Direction().Y();

                float maxAilerons = 1;

                if (_planeState == Takeoff)
                {
                    if (!_pilotHelperDir)
                    {
                        if (!_landContact)
                        {
                            if (!QIsManual() || height >= 2)
                            {
                                _planeState = Flight;
                            }
                        }
                    }
                    if (!QIsManual())
                    {
                        const float takeOffSpeed = Type()->_takeOffSpeed;
                        float actDive = Direction().Y();
                        if (ModelSpeed()[2] >= takeOffSpeed)
                        {
                            float diveWanted = 9 * H_PI / 180;
                            elevatorSet = true;
                            _elevatorWanted = (actDive - diveWanted) * 10;
                            if (!_landContact && height >= 10)
                            {
                                maxAilerons = 0.3f;
                            }
                            else
                            {
                                maxAilerons = 0;
                            }
                        }
                        else if (ModelSpeed()[2] >= takeOffSpeed * 0.66f)
                        {
                            float diveWanted = 0 * H_PI / 180;
                            if (ModelSpeed()[2] >= takeOffSpeed * 0.8f)
                            {
                                diveWanted = 7 * H_PI / 180;
                            }
                            elevatorSet = true;
                            _elevatorWanted = (actDive - diveWanted) * 10;
                            maxAilerons = 0;
                        }
                        else
                        {
                            elevatorSet = true;
                            _elevatorWanted = 0;
                        }
                    }

                    if (!_landContact && height >= 10)
                    {
                        _pilotGear = false;
                        if (!_landContact && height >= 30)
                        {
                            _planeState = Flight;
                            if (!QIsManual())
                            {
                                _pilotHeight = height + 5;
                                _pilotFlaps = 0;
                            }
                        }
                    }
                }

                float flapEff = ModelSpeed()[2] * (1.0 / 40);
                saturate(flapEff, 0.1, 1);
                float invFlapEff = 1 / flapEff;

                if (setControls)
                {
                    if (_pilotHelperDir)
                    {
                        _rudderWanted = -changeHeading * invFlapEff;
                    }
                    if (fabs(changeHeading) > H_PI / 4 && ModelSpeed().Z() < _pilotSpeed + 20)
                    {
                        _pilotBrake = 0;
                    }
                }

                if (setControls && !elevatorSet)
                {
                    if (!diveWantedSet)
                    {
                        if (fabs(_forceDive) < 0.99)
                        {
                            diveWanted = _forceDive;
                        }
                        else
                        {
                            if (_pilotHelperHeight)
                            {
                                float diveChange = _pilotHeight - estHeight;

                                float diveFactor = 0.5f;
                                if (ModelSpeed().Z() > 1)
                                {
                                    diveFactor /= ModelSpeed().Z();
                                }

                                diveWanted = dive + diveChange * diveFactor;

                                float limitDive = floatMin(fabs(bank) * 1.4 - 1, 0);
                                saturateMax(diveWanted, limitDive);

                                float zSpeed = ModelSpeed().Z();
                                if (zSpeed < landingSpeed * 1.15)
                                {
                                    _pilotFlaps = 2;
                                }
                                else if (zSpeed > landingSpeed * 1.2 && zSpeed < landingSpeed * 1.4)
                                {
                                    _pilotFlaps = 1;
                                }
                                else if (zSpeed > landingSpeed * 1.5)
                                {
                                    _pilotFlaps = 0;
                                    _pilotGear = false;
                                }

                                if (!_landContact && !_waterContact && !_objectContact)
                                {
                                    float stall = 0;
                                    const float maxNormalAoa = 5 * H_PI / 180;
                                    const float maxStallAoa = 30 * H_PI / 180;
                                    if (aoa > maxNormalAoa)
                                    {
                                        saturateMax(stall, (aoa - maxNormalAoa) * (1.0 / (maxStallAoa - maxNormalAoa)));
                                    }
                                    if (ModelSpeed().Z() < stallSpeed * 2)
                                    {
                                        saturateMax(stall, (stallSpeed * 2 - ModelSpeed().Z()) / stallSpeed);
                                    }
                                    saturate(stall, 0, 1);
                                    if (_planeState != Final)
                                    {
                                        saturateMax(_thrustWanted, stall);
                                    }
                                    float maxBank = 0.7f * (1 - stall) + 0.2f;
                                    if (GetType()->GetMaxSpeed() < 450 && !_sweepTarget)
                                    {
                                        saturateMin(maxBank, 0.7f);
                                    }
                                    float maxDive = 0.7f * (1 - stall);
                                    Limit(bankWanted, -maxBank, +maxBank);
                                    Limit(diveWanted, -0.7f, maxDive);

                                    if (stall > 0.3f)
                                    {
                                        _pilotBrake = 0;
                                    }
                                }
                            }
                            else
                            {
                                diveWanted = _pilotDive;
                            }
                        }
                        Limit(diveWanted, -0.7, +0.7);
                    }
                    float bankElevator = floatMax(0, fabs(bank) - 0.4);
                    float elevChange = (diveWanted - dive) * invFlapEff * 4;
                    if (!QIsManual() && _sweepTarget)
                    {
                        const float diveEnhancerMax = 0.1f;
                        if (fabs(elevChange) < diveEnhancerMax)
                        {
                            float factor = floatMin(10, fabs(elevChange) * 300 + 1);
                            elevChange *= factor;
                            saturate(elevChange, -diveEnhancerMax, +diveEnhancerMax);
                        }
                    }

                    _elevatorWanted = -elevChange - bankElevator;
                } // pilot helper full
                if (setControls)
                {
                    if (_pilotHelperHeight)
                    {
                        const float loSafeHeight = _defPilotHeight;
                        const float hiSafeHeight = _defPilotHeight + 100;
                        const float loSafeFactor = 10;
                        const float hiSafeFactor = 40;
                        float heightScale = loSafeFactor;
                        if (height > hiSafeHeight)
                        {
                            heightScale = hiSafeFactor;
                        }
                        else if (height < loSafeHeight)
                        {
                            heightScale = loSafeFactor;
                        }
                        else
                        {
                            float factor = (height - loSafeFactor) * 1 / (hiSafeFactor - loSafeFactor);
                            heightScale = factor * hiSafeFactor + loSafeFactor - factor * loSafeFactor;
                        }
                        float lowWarning = (_pilotHeight - height) / heightScale;
                        float heightSafe = 1 - lowWarning * 0.5f;
                        saturate(heightSafe, 0.1f, 1);
                        Limit(bankWanted, -0.9f * heightSafe, +0.9f * heightSafe);
                    }
                    _aileronWanted = +(bankWanted - bank) * 2;

                    if (_angVelocity.SquareSize() >= 10 * 10)
                    { // if we are spinning fast, leave all controls in neutral position
                        _rudderWanted = 0;
                        _aileronWanted = 0;
                        _elevatorWanted = 0;
                        _thrustWanted = 0.5;
                    }
                }
                Limit(_aileronWanted, -maxAilerons, +maxAilerons);

                // Diagnostic (2026-11-05, Arma 1 Su-34 and AV-8B fall out of the sky seconds after a FLY start
                // while CWA's Su-25 and the A-10 fly on; OP_PLANE_DIAG=1): the AI pilot's height loop, 5x a second
                {
                    static const bool planeDiag = [] {
                        const char* e = getenv("OP_PLANE_DIAG");
                        return e && *e == '1';
                    }();
                    if (planeDiag && !QIsManual())
                    {
                        if (!_planeDiagHead)
                        {
                            _planeDiagHead = true;
                            const Matrix3 invI = InvInertia();
                            LOG_INFO(Physics,
                                     "PLANEDIAG {} type: mass {:.0f} invInertia {:.6f} {:.6f} {:.6f} radius {:.1f} maxSpeed "
                                     "{:.0f} landing {:.0f} stall {:.0f} km/h elevSens {:.2f} ailSens {:.2f} noseDown {:.2f} "
                                     "defHeight {:.0f} com {:.2f} {:.2f} {:.2f}",
                                     (const char*)GetDebugName(), GetMass(), invI(0, 0), invI(1, 1), invI(2, 2),
                                     GetRadius(), GetType()->GetMaxSpeedMs() * 3.6f, landingSpeed * 3.6f,
                                     stallSpeed * 3.6f, Type()->_elevatorSensitivity, Type()->_aileronSensitivity,
                                     Type()->_noseDownCoef, _defPilotHeight, GetCenterOfMass().X(),
                                     GetCenterOfMass().Y(), GetCenterOfMass().Z());
                        }
                        _planeDiagT -= deltaT;
                        if (_planeDiagT <= 0)
                        {
                            _planeDiagT = 0.2f;
                            const Vector3 angModel = DirectionWorldToModel(_angVelocity);
                            LOG_INFO(Physics,
                                     "PLANEDIAG {} state {} h {:.1f} est {:.1f} want {:.1f} spd {:.0f} {:.1f} {:.1f} acc "
                                     "{:.1f} {:.1f} {:.1f} dive {:.3f} want {:.3f} bank {:.3f} want {:.3f} elev {:.3f} "
                                     "want {:.3f} ail {:.3f} ang {:.2f} {:.2f} {:.2f} aoa {:.3f} thrust {:.2f} flaps {:.1f} "
                                     "gear {:.2f}",
                                     (const char*)GetDebugName(), int(_planeState), height, estHeight, _pilotHeight,
                                     ModelSpeed().Z() * 3.6f, ModelSpeed().Y(), ModelSpeed().X(), _acceleration.X(),
                                     _acceleration.Y(), _acceleration.Z(), dive, diveWanted, bank, bankWanted,
                                     _elevator, _elevatorWanted, _aileron, angModel.X(), angModel.Y(), angModel.Z(), aoa,
                                     _thrust, _flaps, _gearsUp);
                        }
                    }
                }

#if _ENABLE_CHEATS
                if (CHECK_DIAG(DECombat) && GLOB_WORLD->CameraOn() == this)
                {
                    const char* state = "???";
                    switch (_planeState)
                    {
                        case Flight:
                            state = "Flight";
                            break;
                        case Takeoff:
                            state = "Takeoff";
                            break;
                        case TaxiIn:
                            state = "TaxiIn";
                            break;
                        case Marshall:
                            state = "Marshall";
                            break;
                        case Approach:
                            state = "Approach";
                            break;
                        case Final:
                            state = "Final";
                            break;
                        case Landing:
                            state = "Landing";
                            break;
                        case Touchdown:
                            state = "Touchdown";
                            break;
                        case WaveOff:
                            state = "WaveOff";
                            break;
                        case TaxiOff:
                            state = "TaxiOff";
                            break;
                    }
                    /*
                    GlobalShowMessage
                    (
                        100,
                        "%s: AoA %.1f, v=%.0f, dive=%.2f->%.2f, thr %.2f->%.2f, bank %.2f->%.2f",
                        state,aoa*(180/H_PI),ModelSpeed()[2]*3.6,
                        dive,diveWanted,
                        _thrust,_thrustWanted,bank,bankWanted
                    );
                    */
                    GlobalShowMessage(100, "AoA %.1f, dive=%.2f->%.2f, elev %.2f->%.2f, thr %.2f, height %.2f",
                                      aoa * (180 / H_PI), dive, diveWanted, _elevator, _elevatorWanted, _thrust,
                                      _pilotHeight);
                }
#endif
            }
        }
        else
        {
            _rudderWanted = 0.1;
            _aileronWanted = 0.1;
            _elevatorWanted = 0;
            _thrustWanted = 0.3;
        }
    }

    saturate(_thrustWanted, 0, 1);

    MoveWeapons(deltaT);

    base::Simulate(deltaT, prec);
}

} // namespace Poseidon
