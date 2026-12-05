#include <Poseidon/Core/Application.hpp>

#include <Poseidon/World/Entities/Vehicles/Misc/Ship.hpp>
#include <Poseidon/World/Entities/Vehicles/Misc/BoatWaterResponse.hpp>
#include <Poseidon/AI/AI.hpp>

#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Simulation/FrameInv.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Infantry/SwimView.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/Graphics/Rendering/Draw/SpecLods.hpp>
#include <Poseidon/Graphics/Rendering/WaterInteractionBridge.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>

#include <Poseidon/Network/Network.hpp>

#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <vector>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <cstdint>
#include <Poseidon/World/SeaSoundscape.hpp>
#include <Random/randomGen.hpp>

#pragma warning(disable : 4355)
#pragma warning(disable : 4065)

namespace Poseidon
{
using Foundation::EnumName;

#define ARROWS 0

namespace
{
// ships alive whose model has a deck (Ship::DeckShips); simulation is single-threaded
int GDeckShips = 0;
} // namespace

ShipType::ShipType(const ParamEntry* param) : base(param)
{
    _scopeLevel = 1;

    _pilotPos = VZero;
    _gunnerPilotPos = VZero;
    _commanderPilotPos = VZero;
}

void ShipType::Load(const ParamEntry& par)
{
    base::Load(par);

    _turret.Load(par >> "Turret");
    _turret.ArmaServoSound(par);
}

void ShipType::InitShape()
{
    _scopeLevel = 2;
    base::InitShape();

    const ParamEntry& par = *_par;

    int level;

    // driving wheel and indicators
    _drivingWheel.Init(_shape, "volant", nullptr, "osaVolantKon");
    _toWheelAxis.SetIdentity();
    _indicatorSpeed.Init(_shape, "ukaz_rychlo", nullptr, "osa_rychlo");

    // radar
    _radar.Init(_shape, "radar", nullptr, "osa radaru");
    _twWheel.Init(_shape, "tw_wheel", nullptr, "osa volantu");
    // Tidewater's ensign (generate_tidewater_boat.py): its own model, drawn at the hoist with the fabric flying aft
    _twEnsignType = RString();
    if (const ParamEntry* ensign = par.FindEntry("tidewaterEnsign"))
    {
        // Hung on the drawn flagstaff (selection "tw_ensign_staff" of the first LOD): its axis, at its top. The
        // memory point "tw_ensign" (the same place in the file) put the ensign ~0.3 m off the staff in game.
        bool found = false;
        Vector3 hoist;
        const Shape* visual = _shape->Level(0);
        const int staffSel = visual ? visual->FindNamedSel("tw_ensign_staff") : -1;
        if (staffSel >= 0 && visual->NamedSel(staffSel).Size() > 0)
        {
            const NamedSelection& staff = visual->NamedSel(staffSel);
            float x = 0, z = 0, top = -1e10f;
            for (int i = 0; i < staff.Size(); i++)
            {
                const Vector3& p = visual->Pos(staff[i]);
                x += p.X(), z += p.Z();
                saturateMax(top, p.Y());
            }
            hoist = Vector3(x / staff.Size(), top, z / staff.Size());
            found = true;
        }
        const Shape* memory = _shape->MemoryLevel();
        const int point = memory ? memory->PointIndex("tw_ensign") : -1;
        if (point >= 0)
        {
            const Vector3 m = memory->Pos(point);
            LOG_INFO(Graphics, "{}: ensign hoist staff {} ({:.3f},{:.3f},{:.3f}) memory ({:.3f},{:.3f},{:.3f})",
                     (const char*)GetName(), found ? "yes" : "no", hoist.X(), hoist.Y(), hoist.Z(), m.X(), m.Y(),
                     m.Z());
            if (!found)
                hoist = m, found = true;
        }
        if (found)
        {
            _twEnsignType = *ensign;
            // the fabric's z along the boat's +x (starboard) and its y up make its x the boat's aft (-z)
            _twEnsignFrame.SetDirectionAndUp(Vector3(1, 0, 0), Vector3(0, 1, 0));
            _twEnsignFrame.SetPosition(hoist);
        }
        else
        {
            LOG_WARN(Graphics, "{}: tidewaterEnsign without 'tw_ensign_staff' or 'tw_ensign'; no ensign is flown",
                     (const char*)GetName());
        }
    }

    // camera positions
    level = _shape->FindLevel(VIEW_PILOT);
    if (level >= 0)
    {
        Shape* cockpit = _shape->LevelOpaque(level);
        cockpit->MakeCockpit();

        _pilotPos = cockpit->NamedPosition("pilot");
        _commanderPilotPos = cockpit->NamedPosition("velitel");

        // driving wheel animation
        Vector3 wheelAxisBeg = cockpit->NamedPosition("osaVolantZac");
        Vector3 wheelAxisEnd = cockpit->NamedPosition("osaVolantKon");
        _drivingWheel.SetCenter(wheelAxisEnd);
        _toWheelAxis.SetDirectionAndUp(wheelAxisEnd - wheelAxisBeg, VUp);

        for_each_alpha
        {
            Shape* shape = _shape->Level(level);
            int index = _indicatorSpeed.GetSelection(level);
            if (index >= 0)
            { // tacho: usually right indicator
                // indicators animation
                const NamedSelection& sel = shape->NamedSel(index);
                if (sel.Faces().Size() > 0)
                {
                    const Poly& face = shape->FaceIndexed(sel.Faces()[0]);
                    _toIndicatorSpeedAxis.SetDirectionAndAside(face.GetNormal(*shape), VAside); // transformation
                    _toIndicatorSpeedAxis.SetPosition(VZero);
                }
            }
        }
    }

    level = _shape->FindLevel(VIEW_CARGO);
    if (level >= 0)
    {
        Shape* cockpit = _shape->LevelOpaque(level);
        cockpit->MakeCockpit();
    }

    level = _shape->FindLevel(VIEW_GUNNER);
    if (level >= 0)
    {
        Shape* cockpit = _shape->LevelOpaque(level);
        cockpit->MakeCockpit();

        _gunnerPilotPos = cockpit->NamedPosition("pilot");
    }

    InitBattery();

    // turret animations
    _turret.InitShape(par >> "Turret", _shape);
    _turret.ArmaGunPoints(par, _shape);

    _gunDir = _turret._dir;
    _gunPos = _turret._pos;

    _animFire.Init(_shape, "zasleh", nullptr);

    LoadTidewaterHull(par);
    SynthesizeDeck();
}

// (OP) Everything a deck gives a boat -- men on it carried as it moves (CarryRiders), stepping out onto it and
// changing seats under way, climbing aboard from the water -- keys off the model's roadway LOD, and only the
// generated Tidewater boat has one: the PBR and every 2001 boat have none, so nobody could stand on them under
// way. Their geometry LOD is a solid hull block whose top is the deck (plus blocks for a cabin or a gun tub):
// its level faces, as a roadway, are the deck to stand on (the roadway query takes the highest face under a man,
// so the hull's flat underside below the deck never wins). Made once per type, before any instance counts its
// deck (Ship::Ship). OP_SHIP_DECK=0 leaves such ships deckless.
void ShipType::SynthesizeDeck()
{
    static const bool enabled = []
    {
        const char* v = std::getenv("OP_SHIP_DECK");
        return !(v && v[0] == '0');
    }();
    if (!enabled || !_shape || _shape->FindRoadwayLevel() >= 0 || _shape->NLevels() >= MAX_LOD_LEVELS)
        return;
    const Shape* geometry = _shape->GeometryLevel();
    if (!geometry || geometry->NFaces() == 0 || geometry->NPos() == 0)
        return;
    Shape* road = new Shape(*geometry, false);
    // Only the TOPS: a roadway's lowest point is taken as the deck's sole (Ship::DeckPointNear), so the hull's flat
    // underside must not be in it. Which way a face looks is told from its own convex component (the faces joined
    // by shared points), not from its winding: a face looks away from its component's centre.
    const int nPos = road->NPos();
    std::vector<int> parent(nPos);
    for (int i = 0; i < nPos; i++)
        parent[i] = i;
    const auto find = [&](int i)
    {
        while (parent[i] != i)
            i = parent[i] = parent[parent[i]];
        return i;
    };
    for (Offset f = road->BeginFaces(), e = road->EndFaces(); f < e; road->NextFace(f))
    {
        const Poly& face = road->Face(f);
        for (int k = 1; k < face.N(); k++)
            parent[find(face.GetVertex(k))] = find(face.GetVertex(0));
    }
    std::vector<Vector3> centreSum(nPos, VZero);
    std::vector<int> centreCount(nPos, 0);
    for (int i = 0; i < nPos; i++)
    {
        centreSum[find(i)] += road->Pos(i);
        centreCount[find(i)]++;
    }
    std::vector<int> drop;
    float top = -1e10f;
    int fi = 0;
    for (Offset f = road->BeginFaces(), e = road->EndFaces(); f < e; road->NextFace(f), fi++)
    {
        const Poly& face = road->Face(f);
        bool up = false;
        if (face.N() >= 3)
        {
            const Vector3 p0 = road->Pos(face.GetVertex(0));
            Vector3 n = (road->Pos(face.GetVertex(1)) - p0).CrossProduct(road->Pos(face.GetVertex(2)) - p0);
            Vector3 c = VZero;
            for (int k = 0; k < face.N(); k++)
                c += road->Pos(face.GetVertex(k));
            c = c * (1.0f / face.N());
            const int comp = find(face.GetVertex(0));
            if (n.DotProduct(c - centreSum[comp] * (1.0f / centreCount[comp])) < 0)
                n = n * -1.0f;
            const float n2 = n.SquareSize();
            // a top within ~45 degrees of level
            up = n2 > 1e-10f && n.Y() > 0 && Square(n.Y()) > 0.5f * n2;
        }
        if (!up)
        {
            drop.push_back(fi);
            continue;
        }
        for (int k = 0; k < face.N(); k++)
            saturateMax(top, road->Pos(face.GetVertex(k)).Y());
    }
    if (drop.size() == size_t(fi))
    {
        delete road;
        return;
    }
    for (auto it = drop.rbegin(); it != drop.rend(); ++it)
        road->DeleteFace(*it);
    road->InvalidateNormals();
    _shape->AddShape(road, 3e15f);
    LOG_INFO(Physics, "{}: deck made from the geometry LOD: {} of {} faces level, highest at y {:.2f}",
             (const char*)GetName(), fi - int(drop.size()), fi, top);
}

// class TidewaterHull (generate_tidewater_boat.py): Tidewater's boat frame (+X port, +Z forward, +Y up, y = 0
// the design waterline) placed at the memory point "origin" names. OFP's model space is +X starboard.
void ShipType::LoadTidewaterHull(const ParamEntry& par)
{
    _twHull = TidewaterHull();
    const ParamEntry* hull = par.FindEntry("TidewaterHull");
    if (!hull || !hull->IsClass() || !_shape)
        return;
    const Shape* memory = _shape->MemoryLevel();
    const RString originName = (*hull) >> "origin";
    const int originIndex = memory ? memory->PointIndex(originName) : -1;
    if (originIndex < 0)
    {
        LOG_WARN(Physics, "{}: TidewaterHull has no memory point '{}'; the generic hull is used", (const char*)GetName(),
                 (const char*)originName);
        return;
    }
    const Vector3 origin = memory->Pos(originIndex);
    const auto toModel = [&](float x, float y, float z) { return origin + Vector3(-x, y, z); };
    const auto vec = [&](const char* name)
    {
        const ParamEntry& e = (*hull) >> name;
        return Vector3(float(e[0]), float(e[1]), float(e[2]));
    };
    TidewaterHull h;
    h.origin = origin;
    const ParamEntry& samples = (*hull) >> "samples";
    h.samples = std::min(samples.GetSize() / 4, TidewaterHull::MaxSamples);
    for (int i = 0; i < h.samples; ++i)
    {
        const float x = samples[i * 4], y = samples[i * 4 + 1], z = samples[i * 4 + 2];
        h.sample[i] = toModel(x, y, z);
        h.area[i] = samples[i * 4 + 3];
        h.depth[i] = std::max(-y, 0.05f);
    }
    h.inertia = vec("inertia");
    h.maxThrust = (*hull) >> "maxThrust";
    h.pitchSpeed = (*hull) >> "pitchSpeed";
    h.reverseFactor = (*hull) >> "reverseFactor";
    const Vector3 prop = vec("propeller"), rudder = vec("rudder");
    h.propeller = toModel(prop.X(), prop.Y(), prop.Z());
    h.rudder = toModel(rudder.X(), rudder.Y(), rudder.Z());
    const ParamEntry& stations = (*hull) >> "stations";
    h.stations = std::min(stations.GetSize() / 2, 8);
    for (int i = 0; i < h.stations; ++i)
    {
        h.stationZ[i] = origin.Z() + float(stations[i * 2]);
        h.stationArea[i] = stations[i * 2 + 1];
    }
    h.lateralY = origin.Y() + float((*hull) >> "lateralY");
    const ParamEntry& contacts = (*hull) >> "contacts";
    h.contacts = std::min(contacts.GetSize() / 3, 8);
    for (int i = 0; i < h.contacts; ++i)
        h.contact[i] = toModel(contacts[i * 3], contacts[i * 3 + 1], contacts[i * 3 + 2]);
    if (const ParamEntry* mask = hull->FindEntry("waterMask"); mask && mask->GetSize() >= 5)
    {
        h.waterMask = true;
        h.maskHalfBeam = (*mask)[0];
        h.maskStern = (*mask)[1];
        h.maskBow = (*mask)[2];
        h.maskSheerAft = (*mask)[3];
        h.maskSheerBow = (*mask)[4];
    }
    h.valid = h.samples >= 4 && h.inertia.X() > 0 && h.maxThrust > 0 && h.pitchSpeed > 0;
    _twHull = h;
    if (_twHull.valid)
        LOG_INFO(Physics, "{}: Tidewater hull, {} waterplane patches, waterline at model y {:.2f}", (const char*)GetName(),
                 h.samples, origin.Y());
}

Ship::Ship(VehicleType* name, Person* driver)
    : base(name, driver),

      // pilot controls
      _thrustL(0), _thrustR(0), _thrustLWanted(0), _thrustRWanted(0), _lastAngVelocity(VZero),

      _pilotBrake(false),

      _targetOutOfAim(false), _sink(0),

      _randFrequency(1 - GRandGen.RandomValue() * 0.05) // do not use same sound frequency
{
    _head.SetPars("Land");
    _head.Init(Type()->_pilotPos - Vector3(0, 0.2, 0), Type()->_pilotPos, this);

    _leftWater.SetFades(1.0, 0.5, 2.0);
    _rightWater.SetFades(1.0, 0.5, 2.0);
    _leftEngine.SetSize(0.12);
    _rightEngine.SetSize(0.12);
    _leftEngine.SetTimes(1.5, 1);
    _rightEngine.SetTimes(1.5, 1);

    _mGunClouds.Load((*Type()->_par) >> "MGunClouds");

    _mGunFireFrames = 0;
    _mGunFireTime = UITIME_MIN;
    _mGunFirePhase = 0;

    _hasDeck = GetShape() && GetShape()->FindRoadwayLevel() >= 0;
    if (_hasDeck)
        ++GDeckShips;
}

Ship::~Ship()
{
    if (_hasDeck)
        --GDeckShips;
}

int Ship::DeckShips()
{
    return GDeckShips;
}

void Ship::Sound(bool inside, float deltaT)
{
    _turret.Sound(Type()->_turret, inside, deltaT, *this, Speed());
    base::Sound(inside, deltaT);
    // (OP) Tidewater's hull sounds (SoundScape.js: lapping at rest, water rushing past with speed, chop slapping the
    // hull while running) and its diesel, for every small ship -- the ones that sail on Tidewater's hull model
    // (Ship::Simulate's smallShip), the PBR among them. Their only sound of their own was OFP's one generic ship
    // engine loop (SmallShip soundEngine, "Vehicles\GuardShip"), which these replace (owner, 2026-10-28).
    // OP_SHIP_TW_SOUNDS=0 keeps it for every boat but Tidewater's own.
    static const bool twSoundsForAll = []
    {
        const char* v = std::getenv("OP_SHIP_TW_SOUNDS");
        return !(v && v[0] == '0');
    }();
    const bool smallShip = GetMass() < 8584999.0f * 0.1f;
    if (Type()->GetTidewaterHull().valid || (twSoundsForAll && smallShip))
    {
        const auto smooth = [](float a, float b, float x)
        {
            const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
            return t * t * (3 - 2 * t);
        };
        const bool afloat = !_isDead && _sink <= 0.5f;
        const float sp = Speed().Size();
        // the engine: one recording of a marine diesel, pitched and opened up with rpm (Tidewater: -30 LUFS idle,
        // -22 at full rpm at the helm; spooling up in ~1/3 s, down in ~1 s) -- in place of OFP's ship engine
        // (GetEngineVol is 0 while this plays)
        const bool on = !_engineOff && !_isDead;
        _twEngineOn += ((on ? 1.0f : 0.0f) - _twEngineOn) * (1 - std::exp(-deltaT * (on ? 3.0f : 1.2f)));
        if (!_twEngine)
            _twEngine = OpenSeaLoop("boat_engine", Position());
        if (_twEngine)
        {
            const float rpm = std::clamp(_tw.rpm, 0.0f, 1.0f);
            const float db = (-30.0f + 8.0f * std::pow(rpm, 0.8f)) - (-22.0f); // relative to the full-rpm level
            _twEngine->SetVolume(SeaSoundVolume("boat_engine", std::pow(10.0f, db / 20.0f) * _twEngineOn),
                                 (0.8f + 0.85f * rpm) * (0.75f + 0.25f * _twEngineOn));
            _twEngine->SetPosition(Position(), Speed());
        }
        if (!_twLap)
            _twLap = OpenSeaLoop("boat_lap", Position());
        if (!_twRush)
            _twRush = OpenSeaLoop("boat_rush", Position());
        if (_twLap)
        {
            _twLap->SetVolume(afloat ? SeaSoundVolume("boat_lap", 1 - smooth(1.5f, 5.0f, sp)) : 0.0f, 1.0f);
            _twLap->SetPosition(Position(), Speed());
        }
        if (_twRush)
        {
            _twRush->SetVolume(afloat ? SeaSoundVolume("boat_rush", smooth(0.4f, 9.0f, sp)) : 0.0f,
                               0.85f + 0.02f * std::min(sp, 12.0f));
            _twRush->SetPosition(Position(), Speed());
        }
        if (afloat && sp > 1.2f)
        {
            _twSlapT -= deltaT;
            if (_twSlapT <= 0)
            {
                const float k = smooth(1.2f, 9.0f, sp);
                _twSlapT = 0.3f + GRandGen.RandomValue() * (2.2f - 1.6f * k);
                PlaySeaSound("hull_slap", Position(), Speed(), -14 + 8 * k + (GRandGen.RandomValue() - 0.5f) * 4,
                             0.85f + GRandGen.RandomValue() * 0.3f);
            }
        }
    }
}

void Ship::UnloadSound()
{
    base::UnloadSound();
    _turret.UnloadSound();
    _twLap.Free();
    _twRush.Free();
    _twEngine.Free();
}

float Ship::GetEngineVol(float& freq) const
{
    // (OP) Tidewater's boat runs its own diesel (Ship::Sound)
    if (_twEngine)
    {
        freq = 1;
        return 0;
    }
    float thrust = (fabs(_thrustL) + fabs(_thrustR)) * 0.5;
    freq = _randFrequency * 1.2 * (thrust * 0.7 + 0.5);
    return fabs(thrust) * 0.5 + 0.5;
}

float Ship::GetEnvironVol(float& freq) const
{
    freq = 1;
    return _speed.SquareSize() / Square(Type()->GetMaxSpeedMs());
}

Matrix4 Ship::InsideCamera(CameraType camType) const
{
    Matrix4 transf;
    if (camType == CamGunner && GetOpticsCamera(transf, camType))
    {
        return transf;
    }
    if (GetProxyCamera(transf, camType))
    {
        return transf;
    }

    if (camType == CamGunner)
    {
        return (GunTurretTransform() * Matrix4(MTranslation, Type()->_gunnerPilotPos));
    }
    else
    {
        Vector3 pos = Type()->_pilotPos;

        Matrix4 transform(MTranslation, pos);
        Vector3 up = _head.Position() - _head.Neck();
        up = up + Vector3(0, 3, 0);
        transform.SetUpAndAside(up, VAside);

        return transform;
    }
}

int Ship::InsideLOD(CameraType camType) const
{
    int level = -1;
    if (camType == CamGunner)
    {
        level = GetShape()->FindLevel(VIEW_GUNNER);
    }
    if (level < 0)
    {
        level = GetShape()->FindLevel(VIEW_PILOT);
    }
    return level;
}

bool Ship::IsVirtual(CameraType camType) const
{
    return true;
}

void Ship::LimitVirtual(CameraType camType, float& heading, float& dive, float& fov) const
{
    base::LimitVirtual(camType, heading, dive, fov);
}

void Ship::InitVirtual(CameraType camType, float& heading, float& dive, float& fov) const
{
    base::InitVirtual(camType, heading, dive, fov);
}

Vector3 Ship::DragFriction(Vector3Par speed)
{
    Vector3 friction;
    friction.Init();
    friction[1] = speed[1] * fabs(speed[1]) * 70 + speed[1] * 1100 + fSign(speed[1]) * 20;
    friction[0] = fSign(speed[0]) * 50;
    friction[2] = fSign(speed[2]) * 5;
    return friction * GetMass() * (1.0 / 60000);
}

Vector3 Ship::DragForce(Vector3Par speed)
{
    Vector3 friction;
    friction.Init();
    friction[0] = -speed[0] * fabs(speed[0]) * 3000 - speed[0] * 30000;
    friction[1] = 0;
    friction[2] = -speed[2] * fabs(speed[2]) * 70 - speed[2] * 50;
    return friction * GetMass() * (1.0 / 60000);
}

static const Color ShipLightColor(0.9, 0.8, 0.8);
static const Color ShipLightAmbient(0.1, 0.1, 0.1);

void Ship::MoveWeapons(float deltaT)
{
    // move turret
    AIUnit* unit = GunnerUnit();
    if (!unit)
    {
        _turret.Stop(Type()->_turret);
    }
    else
    {
        if (GetHit(Type()->_gunHit) > 0.9)
        {
            _turret.GunBroken(Type()->_turret);
        }
        else if (GetHit(Type()->_turretHit) > 0.9)
        {
            _turret.TurretBroken(Type()->_turret);
        }
        else
        {
            _turret._gunStabilized = true;
        }
        _turret.MoveWeapons(Type()->_turret, unit, deltaT);
    }
}

void Ship::Simulate(float deltaT, SimulationImportance prec)
{
    // (OP) a deck longer than the landscape's road search reaches: listed so men stand on all of it, not only the part
    // near her middle (the New Jersey's men fell through her foredeck)
    if (!_wideRoadway && GLandscape && GetShape() && GetShape()->RoadwayLevel() && GetShape()->BoundingSphere() > 25.0f)
    {
        GLandscape->AddWideRoadway(this);
        _wideRoadway = true;
        LOG_INFO(Physics, "Ship deck: {} ({:.0f} m across) is looked at by every road query", (const char*)GetDebugName(),
                 2.0f * GetShape()->BoundingSphere());
    }
    if (_isDead)
    {
        SmokeSourceVehicle* smoke = dyn_cast<SmokeSourceVehicle>(GetSmoke());
        if (smoke)
        {
            smoke->Explode();
        }
        NeverDestroy();
    }

    Vector3Val speed = ModelSpeed();
    float speedSize = fabs(speed.Z());
    static const bool boatDiag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
    if (boatDiag)
    {
        static std::unordered_map<uint32_t, float> nextReport;
        float& next = nextReport[RenderId()];
        if (Glob.time.toFloat() >= next)
        {
            next = Glob.time.toFloat() + 1.0f;
            LOG_INFO(Physics, "Boat response: t={:.1f} object={} pos={:.1f},{:.1f},{:.1f} forward={:.3f} thrust={:.2f},{:.2f} brake={} dead={} destroyed={} phase={} smoke={} canSmoke={} destr={} sink={:.2f}",
                     Glob.time.toFloat(), RenderId(), Position().X(), Position().Y(), Position().Z(), speed.Z(),
                     _thrustL, _thrustR, static_cast<bool>(_pilotBrake), _isDead, IsDestroyed(), GetDestroyed(),
                     GetSmoke() != nullptr, CanSmoke(), (int)GetDestructType(), _sink);
        }
    }

    float delta;

    MoveWeapons(deltaT);
    SimulateBattery(deltaT);

    if (_isDead || _isUpsideDown)
    {
        _engineOff = true;
    }
    if (_engineOff)
    {
        _pilotBrake = true;
    }
    if (_pilotBrake)
    {
        _thrustLWanted = _thrustRWanted = 0;
    }

    const float baseMass = 8584999;
    float sizeCoef = GetShape()->GeometrySphere() * (1.0 / 80);
    bool smallShip = GetMass() < baseMass * 0.1;

    // simulate left/right engine
    delta = _thrustLWanted - _thrustL;
    Limit(delta, -1 * deltaT, +1 * deltaT);
    _thrustL += delta;
    Limit(_thrustL, -1.0, 1.0);

    delta = _thrustRWanted - _thrustR;
    Limit(delta, -1 * deltaT, +1 * deltaT);
    _thrustR += delta;
    Limit(_thrustR, -1.0, 1.0);

    if (!CheckPredictionFrozen())
    {
        // Tidewater's boat model (ShipTidewater.cpp) owns the whole hull dynamics while the boat is
        // afloat; POSEIDON_BOAT_LEGACY=1 keeps the 2001 force model below. A beached hull, a sinking
        // wreck and a ship that is not small fall back to it as well.
        static const bool legacyModel = []
        {
            const char* v = std::getenv("POSEIDON_BOAT_LEGACY");
            return v && v[0] == '1';
        }();
        Frame moveTrans;
        const bool tidewater = !legacyModel && smallShip && !_isDead && _sink <= 0 && SimulateTidewater(deltaT, moveTrans);
        if (!tidewater)
        {
        // calculate all forces, frictions and torques
        Vector3 force(VZero), friction(VZero);
        Vector3 torque(VZero), torqueFriction(VZero);

        Vector3 pForce(VZero);  // partial force
        Vector3 pCenter(VZero); // partial force application point

        Vector3 wCenter(VFastTransform, ModelToWorld(), GetCenterOfMass());

        // fuel
        if (!_engineOff)
        {
            ConsumeFuel(deltaT * (0.01 + (fabs(_thrustR) + fabs(_thrustL)) * 0.01));
            if (_fuel <= 0)
            {
                _engineOff = true;
            }
        }

        // apply left/right thrust
        // (OP) The propeller drives only through water: the 2001 rule (any contact, land included) let a beached
        // boat motor across the sand -- a PBR on a dry beach made 28.7 m in 8 s, at 22 km/h. Afloat full power;
        // aground, it grows from none at half the hull's contacts in water to full with all of them, so a boat
        // with its stern in the water can still back off a beach and one up on the sand stays there.
        const float propellerGrip = !_waterContact  ? 0.0f
                                    : !_landContact ? 1.0f
                                                    : std::clamp((_waterShare - 0.5f) * 2.0f, 0.0f, 1.0f);
        if (!_engineOff)
        {
            if (propellerGrip > 0)
            {
                float power = Type()->GetMaxSpeed() * (1.0 / 50) * 0.13 * propellerGrip;
                //  water movement is much less efficient
                if (smallShip)
                {
                    power *= 3;
                }
                float lAccel = _thrustL * power;
                float rAccel = _thrustR * power;
                pForce = Vector3(0, 0, lAccel * GetMass());
                force += pForce;
                float turnSize = (smallShip ? 120 : 120) * sizeCoef;
                pCenter = Vector3(+turnSize, 0, 0); // relative to the center of mass
                torque += pCenter.CrossProduct(pForce);
#if ARROWS
                AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce * InvMass()),
                         Color(0, 1, 0, 0.5));
#endif

                pForce = Vector3(0, 0, rAccel * GetMass());
                force += pForce;
                pCenter = Vector3(-turnSize, 0, 0); // relative to the center of mass
                torque += pCenter.CrossProduct(pForce);
#if ARROWS
                AddForce(DirectionModelToWorld(pCenter) + wCenter, DirectionModelToWorld(pForce * InvMass()),
                         Color(0, 1, 0, 0.5));
#endif
            }
        }

        // convert forces to world coordinates
        DirectionModelToWorld(torque, torque);
        DirectionModelToWorld(force, force);

        // apply gravity
        pForce = Vector3(0, -G_CONST * GetMass(), 0);
        force += pForce;

#if ARROWS
        AddForce(wCenter, pForce * InvMass(), Color(0, 0, 1, 0.5));
#endif

        torqueFriction = _angMomentum * 0.5;

        if (_isDead && _waterContact && !_landContact)
        {
            // TW-WATER W6-pre: a sunk hull goes all the way to the sea bed and stays there. The
            // sink depth used to stop at 50 m and the wreck was deleted at twice its bounding
            // radius, so a boat vanished part-way down; the collision below now keeps the sea bed
            // where it is while the water level drops (see the GroundCollision call).
            _sink += deltaT * 0.33;
            saturateMin(_sink, 2000);
            if (_sink > 3)
            {
                // stop smoking - we are under water
                Vehicle* smoke = GetSmoke();
                if (smoke)
                {
                    smoke->SetDelete();
                }
            }
        }
        else if (!_isDead && _sink > 0)
        {
            _sink -= deltaT * 0.33;
            saturateMin(_sink, 0);
        }

        // simulate draconic force
        // (force which causes any movement energy to be transfered to front-back axis)
        // front-back component of friction

        DirectionModelToWorld(pForce, DragForce(speed));

        force += pForce;
#if ARROWS
        AddForce(wCenter, pForce * InvMass(), Color(1, 1, 0, 0.5));
#endif

        Matrix4 movePos;
        ApplySpeed(movePos, deltaT);
        moveTrans.SetTransform(movePos);

        // body air friction
        DirectionModelToWorld(friction, DragFriction(speed));
#if ARROWS
        AddForce(wCenter, friction * InvMass(), Color(1, 0, 0, 0.5));
#endif

        wCenter.SetFastTransform(moveTrans.ModelToWorld(), GetCenterOfMass());

        float soft = 0, dust = 0;
        if (deltaT > 0)
        {
            // check collision on new position
            Vector3 totForce(VZero);

            float crash = 0;
#if 1

            CollisionBuffer collision;
            GLOB_LAND->ObjectCollision(collision, this, moveTrans);
            _objectContact = false;
            if (collision.Size() > 0)
            {
#define MAX_IN 0.2
#define MAX_IN_FORCE 0.1
#define MAX_IN_FRICTION 0.2

                _objectContact = true;
                for (int i = 0; i < collision.Size(); i++)
                {
                    // info.pos is relative to object
                    CollisionInfo& info = collision[i];
                    // (OP) what the deck carries (the battleship's helicopter) does not push the hull about: a 6000 t
                    // ship was thrown 12 m astern and 7 m down by the helicopter parked on her quarterdeck
                    bool carried = false;
                    for (int r = 0; r < _riders.Size() && !carried; r++)
                        carried = info.object && _riders[r] && _riders[r].GetLink() == info.object;
                    for (int r = 0; r < _parked.Size() && !carried; r++)
                        carried = info.object && _parked[r].vehicle.GetLink() == info.object;
                    if (carried)
                        continue;
                    if (info.object)
                    {
                        if (info.object->GetMass() >= 100)
                        {
                            Point3 pos = info.object->PositionModelToWorld(info.pos);
                            Vector3 dirOut = info.object->DirectionModelToWorld(info.dirOut);
                            // create a force pushing "out" of the collision
                            float forceIn = floatMin(info.under, MAX_IN_FORCE);
                            Vector3 pForce = dirOut * GetMass() * 100 * forceIn;
                            // apply proportional part of force in place of impact
                            pCenter = pos - wCenter;
                            totForce += pForce;
                            torque += pCenter.CrossProduct(pForce) * 0.5;

                            // if info.under is bigger than MAX_IN, move out
                            if (info.under > MAX_IN)
                            {
                                Matrix4 transform = moveTrans.Transform();
                                Point3 newPos = transform.Position();
                                float moveOut = info.under - MAX_IN;
                                Vector3 move = dirOut * moveOut * 0.1;
                                newPos += move;
                                transform.SetPosition(newPos);
                                moveTrans.SetTransform(transform);
                                const float crashLimit = 0.3;
                                if (moveOut > crashLimit)
                                {
                                    crash += moveOut - crashLimit;
                                }

                                Vector3Val objSpeed = info.object->ObjectSpeed();
                                Vector3 colSpeed = _speed - objSpeed;

                                float potentialGain = move[1] * GetMass();
                                float oldKinetic = GetMass() * colSpeed.SquareSize() * 0.5; // E=0.5*m*v^2
                                // kinetic to potential conversion is not 100% effective
                                float crashFactor = (moveOut - crashLimit) * 4 + 1.5;
                                saturateMax(crashFactor, 2.5);
                                float newKinetic = oldKinetic - potentialGain * crashFactor;
                                float newSpeedSize2 = newKinetic * InvMass() * 2;
                                if (newSpeedSize2 <= 0 || oldKinetic <= 0)
                                {
                                    colSpeed = VZero;
                                }
                                else
                                {
                                    colSpeed *= sqrt(newSpeedSize2 * colSpeed.InvSquareSize());
                                }
                                // limit relative speed to object we crashed into
                                const float maxRelSpeed = 2;
                                if (colSpeed.SquareSize() > Square(maxRelSpeed))
                                {
                                    // adapt _speed to match criterion
                                    crash += (colSpeed.Size() - maxRelSpeed) * 0.3;
                                    colSpeed.Normalize();
                                    colSpeed *= maxRelSpeed;
                                }
                                _speed = objSpeed + colSpeed;
                            }

                            // second is "land friction" - causing little momentum
                            float frictionIn = floatMin(info.under, MAX_IN_FRICTION);
                            pForce[0] = fSign(speed[0]) * 10000;
                            pForce[1] = speed[1] * fabs(speed[1]) * 1000 + speed[1] * 8000 + fSign(speed[1]) * 10000;
                            pForce[2] = speed[2] * fabs(speed[2]) * 150 + speed[2] * 250 + fSign(speed[2]) * 2000;

                            pForce = DirectionModelToWorld(pForce) * GetMass() * (4.0 / 10000) * frictionIn;
#if ARROWS
                            AddForce(wCenter + pCenter, -pForce * InvMass(), Color(1, 1, 0, 0.5));
#endif
                            friction += pForce;
                            torqueFriction += _angMomentum * 0.3;
                        }
                    }
                }
            }
#endif

            {
                Vector3 upWanted = VUp;
                /**/
                if (smallShip)
                {
                    upWanted[2] = -speed[2] * 0.008;
                    saturate(upWanted[2], -0.3, 0.1);
                    Matrix3 orient;
                    orient.SetUpAndDirection(VUp, Direction());
                    upWanted = orient * upWanted.Normalized();
                }

                // predict direction up in some time
                float dirEstT = 1.0f;
                // Vector3Val angAcceleration=(_angVelocity-_lastAngVelocity)/deltaT;
                // Vector3Val avgAngVelocity=_angVelocity+angAcceleration*0.5*dirEstT;
                // Matrix3Val derOrientation=avgAngVelocity.Tilda()*orientation;
                const Matrix3& orientation = Orientation();
                Matrix3 derOrientation = _angVelocity.Tilda() * orientation;
                Matrix3Val estOrientation = orientation + derOrientation * dirEstT;

                Vector3Val estDirectionUp = estOrientation.DirectionUp().Normalized();
                // Vector3Val estDirectionUp=moveTrans.DirectionUp();

                Vector3 stabilize = upWanted - estDirectionUp;
                saturate(stabilize[0], -0.3, +0.3);
                saturate(stabilize[2], -0.3, +0.3);
                stabilize[1] = 0;

#if ARROWS
                //
                AddForce(wCenter + Vector3(0, 2, 0), upWanted * 10, Color(0, 0, 0, 0.5));
                AddForce(wCenter + Vector3(0, 2, 0), stabilize * 10, Color(0, 1, 1, 0.5));
#endif

                /**/
                GroundCollisionBuffer gCollision;
                // A sinking wreck sees the water surface `_sink` metres lower, which is what takes
                // it down. Only the WATER is lowered (TW-WATER W6-pre): passing -_sink as the
                // collision's `above` lowered the ground by the same amount, so the hull sank
                // through the sea bed and never touched it.
                GLandscape->GroundCollision(gCollision, this, moveTrans, 0, 1);
                if (_sink > 0)
                {
                    for (int i = 0; i < gCollision.Size(); i++)
                    {
                        if (gCollision[i].type == GroundWater)
                        {
                            gCollision[i].under -= _sink;
                            gCollision[i].underFlat -= _sink;
                        }
                    }
                }
                _landContact = false;
                _waterContact = false;
                int waterContacts = 0, landContacts = 0;
                if (gCollision.Size() > 0)
                {
#define MAX_UNDER 4.0
#define MAX_UNDER_FORCE 2.0

                    Vector3 gFriction(VZero);
                    float maxUnder = 0;
                    // W11d diagnostic (POSEIDON_BOAT_DIAG): what holds the hull at its height.
                    // Leave the normal per-contact path free of diagnostic accumulation.
                    static const bool buoyDiag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
                    int diagWaterN = 0;
                    float diagUnder = 0, diagUnderFlat = 0, diagLift = 0, diagGain = 0;
                    for (int i = 0; i < gCollision.Size(); i++)
                    {
                        // info.pos is world space
                        UndergroundInfo& info = gCollision[i];
                        // we consider two forces
                        if (info.under < 0)
                        {
                            continue;
                        }
                        if (info.type == GroundWater)
                        {
                            _waterContact = true;
                            ++waterContacts;
                            _waterShare = float(waterContacts) / float(waterContacts + landContacts);
                            // simulate swimming force
                            const float coefNPoints = 12.0 / 12.0;
                            // first is water is "pushing" everything up - causing some momentum
                            pForce = Vector3(0, (1200000 / baseMass) * GetMass() * info.under * coefNPoints, 0);
                            // W11b/W11e: the water drag below reads the depth the legacy lift would
                            // give: this point's depth less the extra the lower gain lets it sink
                            float planingDepthShift = 0.0f;
                            // DISPLACEMENT BUOYANCY (Tidewater's boat model, re-implemented on the CPU
                            // sea so servers and headless runs agree). The legacy lift multiplied each
                            // point's depth by 9-26 and turned the hull at a fifth of its lever arm,
                            // so a boat sat on the MEAN sea: in a trough it hung in the air, on a crest
                            // the wave washed over it, and it barely pitched or rolled with the swell
                            // (owner, 2026-10-10: "boat buoyancy is not right"). Here every hull point
                            // carries its share of the weight at the hull's rest draft, in proportion
                            // to its own depth under the WAVE surface, at its full lever arm, with
                            // heave damping on the point's own vertical speed. A fast small hull gets a
                            // bounded dynamic (planing) lift. POSEIDON_BOAT_LEGACY=1: the old model.
                            static const bool legacyBuoyancy = []
                            {
                                const char* v = std::getenv("POSEIDON_BOAT_LEGACY");
                                return v && v[0] == '1';
                            }();
                            if (!legacyBuoyancy)
                            {
                                // The lift itself comes from the hull-patch grid after this loop (these
                                // contacts are the hull LOD's vertices, keel to cabin roof, not equal
                                // areas of hull). Here only the drag: it keeps reading the depth the legacy
                                // lift would give at the same load, so top speed, acceleration and turning
                                // stay as tuned.
                                const float draft = smallShip ? 0.35f : Type()->_opDraft > 0.0f ? Type()->_opDraft : floatMax(1.0f, 4.0f * sizeCoef);
                                const float fwd = floatMax(speed[2], 0);
                                const float legacyGain = smallShip ? 20 + floatMin(fwd * 6, 100) : 1.0f;
                                const float legacyStiffness = (1200000 / baseMass) * GetMass() * legacyGain;
                                const float equivalentStiffness =
                                    GetMass() * G_CONST / (draft * float(std::max(gCollision.Size(), 1)));
                                planingDepthShift = floatMax(info.under, 0.0f) * (1.0f - equivalentStiffness / legacyStiffness);
                                if (buoyDiag)
                                {
                                    ++diagWaterN;
                                    diagUnder += info.under;
                                    diagUnderFlat += info.underFlat;
                                }
                                pCenter = info.pos - wCenter;
                            }
                            // TW-WATER W6a.2: a wreck does not plane. With the lift a boat killed
                            // at speed skimmed on for 150 m while it "sank" (twboats, 98aee494).
                            else if (smallShip && !_isDead)
                            {
                                // PLANING LIFT. A small hull gets up to 120x the static buoyancy
                                // as it picks up speed, which is the 2001 engine's stand-in for
                                // planing. That gain was written for a DEAD FLAT sea, where
                                // `under` barely moves; applied to a depth that now follows a real
                                // wave it multiplies the swell itself and the boat is thrown about
                                // (owner's players, 2026-08-29: "when boats move faster buoyancy is
                                // losing its marbles" -- fine at low speed, wild at speed).
                                //
                                // So the gain acts on the part of the submersion that is really
                                // about how the hull SITS -- the depth against the mean sea level,
                                // `underFlat` -- and the wave-induced difference keeps the static
                                // buoyancy it physically has. The boat still rides up as it planes
                                // and still rides the swell; it is no longer catapulted by it.
                                //
                                // On a flat sea underFlat == under, so this is bit-identical to
                                // the behaviour before wave buoyancy existed.
                                //
                                // W11b (owner, 2026-09-28: "the boats at flat out speed are sitting
                                // out the water"; approved fix): the legacy gain rose from 20x at rest
                                // to 120x at 17 m/s, and since the hull sinks until its buoyancy
                                // matches its weight, it floated at 1/6 of its resting depth at full
                                // speed -- keel on top of the water, with any backend. The gain now
                                // rises only from 20x to 26x (the hull keeps ~3/4 of its resting
                                // depth when flat out; W11c below lowers both). The water drag is computed from the depth the
                                // legacy lift gave (planingDepthShift), so top speed, acceleration and
                                // turning stay as they were. POSEIDON_BOAT_LEGACY_PLANING=1 restores
                                // the legacy lift.
                                static const bool legacyPlaning = []
                                {
                                    const char* v = std::getenv("POSEIDON_BOAT_LEGACY_PLANING");
                                    return v && v[0] == '1';
                                }();
                                const float fwd = floatMax(speed[2], 0);
                                const float legacyGain = 20 + floatMin(fwd * 6, 100);
                                // W11c: 20x at rest was itself the reason the hulls look perched on
                                // the water (the PBR drew 0.24 m, W11b captures: no visible change
                                // from W11b alone). 9x at rest (about 0.5 m for the PBR), 12x flat out.
                                const float gain = legacyPlaning ? legacyGain : 9 + floatMin(fwd * 0.2f, 3.0f);
                                // W11e: the hull sits deeper against the mean sea by flat * (1 - gain /
                                // legacyGain) (depth against the mean sea ~ 1 / gain); scaling the
                                // drag depth by the ratio (W11b) cost the PBR ~8 % of its speed
                                planingDepthShift = floatMax(info.underFlat, 0.0f) * (1.0f - gain / legacyGain);
                                if (buoyDiag) diagGain = gain;
                                const float flat = floatMax(info.underFlat, 0.0f);
                                const float wave = info.under - flat;
                                const float lift = (flat * gain + wave) * Inv(floatMax(info.under, 1e-3f));
                                pForce *= floatMax(lift, 1.0f);
                            }
                            if (legacyBuoyancy)
                            {
                                if (buoyDiag)
                                {
                                    ++diagWaterN;
                                    diagUnder += info.under;
                                    diagUnderFlat += info.underFlat;
                                    diagLift += pForce.Y();
                                }
                                pCenter = info.pos - wCenter;
                                torque += pCenter.CrossProduct(pForce * 0.2);
                                totForce += pForce;
                            }

#if ARROWS
                            AddForce(wCenter + pCenter, pForce * InvMass(), Color(1, 0, 1, 0.5));
#endif

                            // second is "water friction" - causing no momentum
                            static const bool waveDrag = []
                            {
                                const char* v = std::getenv("POSEIDON_BOAT_WAVE_DRAG");
                                return !(v && v[0] == '0');
                            }();
                            const float dUnder = floatMax(info.under - planingDepthShift, 0.0f);
                            const float dFlat = info.underFlat - planingDepthShift;
                            const float dragDepth = smallShip && waveDrag ? PlaningWaterDragDepth(dUnder, dFlat) : dUnder;
                            pForce[0] = speed[0] * fabs(speed[0]) * 0.50 * dragDepth + speed[0] * dragDepth * 4;
                            pForce[1] = speed[1] * fabs(speed[1]) * 40 + speed[1] * 30;
                            pForce[2] = (fabs(speed[2]) * 0.02 + 0.06) * speed[2] * dragDepth;

                            // (W6a.2) a flooding wreck brakes in the water like a stopped hull
                            if (_pilotBrake || _isDead)
                            {
                                pForce *= 8;
                            }
                            if (smallShip)
                            {
                                pForce[0] *= 8;
                                pForce *= 200;
                            }

                            pForce[0] *= dragDepth;
                            pForce[1] *= info.under; // Keep vertical wave damping and buoyancy unchanged.
                            // The hull-patch model damps heave itself; this vertical friction (about 25x
                            // the hull's mass per m/s over a typical contact set) made the boat lag every
                            // wave by seconds -- lifted 3x its weight on a crest it had not yet climbed.
                            if (!legacyBuoyancy)
                                pForce[1] = 0;
                            pForce[2] *= dragDepth;
                            pForce = DirectionModelToWorld(pForce) * GetMass() * (1.0 / 7000);
#if ARROWS
                            AddForce(wCenter + pCenter, -pForce * InvMass(), Color(1, 0, 1, 0.5));
#endif
                            friction += pForce * coefNPoints;
                            if (smallShip)
                            {
                                // Roll/pitch friction per wet point; lighter with hull-patch buoyancy so
                                // the hull can follow the swell (yaw keeps its own 5%).
                                Vector3 tf = _angMomentum * (legacyBuoyancy ? 0.7f : 0.15f) * info.under;
                                tf[1] *= legacyBuoyancy ? 0.05f : 0.2f;
                                torqueFriction += tf;
                            }
                            else
                            {
                                torqueFriction += _angMomentum * 0.001 * info.under;
                            }
                        }
                        else
                        {
                            _landContact = true;
                            ++landContacts;
                            _waterShare = float(waterContacts) / float(waterContacts + landContacts);
                            if (maxUnder < info.under)
                            {
                                maxUnder = info.under;
                            }
                            float under = floatMin(info.under, MAX_UNDER_FORCE);

                            // const float coefNPoints=12.0/4.0;
                            const float coefNPoints = 12.0 / 12.0;
                            // one is ground "pushing" everything out - causing some momentum
                            Vector3 dirOut = Vector3(0, info.dZ, 1).CrossProduct(Vector3(1, info.dX, 0)).Normalized();
                            pForce = dirOut * GetMass() * 40.0 * under * coefNPoints;
                            pCenter = info.pos - wCenter;
                            torque += pCenter.CrossProduct(pForce);
                            // to do: analyze ground reaction force
                            totForce += pForce;

#if ARROWS
                            AddForce(wCenter + pCenter, pForce * under * InvMass(), Color(1, 0, 1, 0.5));
#endif

                            // second is "land friction" - causing no momentum
                            pForce[0] = speed[0] * 10000 + fSign(speed[0]) * 15000;
                            pForce[1] = speed[1] * 8000 + fSign(speed[1]) * 5000;
                            pForce[2] = speed[2] * 500 + fSign(speed[2]) * 5000;
                            if (smallShip)
                            {
                                pForce *= 2;
                            }

                            pForce = DirectionModelToWorld(pForce) * GetMass() * (1.0 / 40000);
#if ARROWS
                            AddForce(wCenter + pCenter, -pForce * InvMass(), Color(1, 0, 1, 0.5));
#endif
                            friction += pForce * coefNPoints;
                            torqueFriction += _angMomentum * 4 * info.under;

                            // some friction is caused by moving the land aside
                            // this applies only to soft surfaces
                            if (info.texture)
                            {
                                soft = info.texture->Roughness() * 0.7;
                                dust = info.texture->Dustness() * 0.7;
                                saturateMin(soft, 1);
                                saturateMin(dust, 1);
                            }
                            float landMoved = info.under;
                            saturateMin(landMoved, 0.1);
                            pForce[0] = speed[0] * 6500 * landMoved * soft;
                            pForce[1] = 0;
                            pForce[2] = speed[2] * 1500 * landMoved * soft;
                            pForce = DirectionModelToWorld(pForce) * GetMass() * (1.0 / 1000);
#if ARROWS
                            AddForce(wCenter + pCenter, -pForce * InvMass(), Color(1, 0, 1, 0.5));
#endif
                            friction += pForce;
                        }
                    }
                    if (buoyDiag && diagWaterN > 0)
                    {
                        static std::unordered_map<uint32_t, float> nextBuoy;
                        float& next = nextBuoy[RenderId()];
                        if (Glob.time.toFloat() >= next)
                        {
                            next = Glob.time.toFloat() + 1.0f;
                            LOG_INFO(Physics, "Boat buoyancy: t={:.1f} object={} points={}/{} under sum={:.3f} mean={:.3f} flat mean={:.3f} gain={:.1f} lift/weight={:.3f} y={:.2f} sea={:.2f}",
                                     Glob.time.toFloat(), RenderId(), diagWaterN, gCollision.Size(), diagUnder,
                                     diagUnder / diagWaterN, diagUnderFlat / diagWaterN, diagGain,
                                     diagLift / floatMax(GetMass() * G_CONST, 1.0f), Position().Y(), GLandscape->GetSeaLevel());
                        }
                    }
                    if (_waterContact && _sink < 2)
                    {
                        const SurfaceInfo& info = GLandscape->GetWaterSurface();
                        soft = info._roughness * 2.5;
                        dust = info._dustness * 2.5;
                        saturateMin(soft, 1);
                        saturateMin(dust, 1);
                    }
                    if (maxUnder > MAX_UNDER)
                    {
                        // it is neccessary to move object immediatelly
                        Matrix4 transform = moveTrans.Transform();
                        Point3 newPos = transform.Position();
                        float moveUp = maxUnder - MAX_UNDER;
                        newPos[1] += moveUp;
                        transform.SetPosition(newPos);
                        moveTrans.SetTransform(transform);
                        // we move up - we have to maintain total energy
                        // what potential energy will gain, kinetic must loose
                        const float crashLimit = 0.3;
                        if (moveUp > crashLimit)
                        {
                            crash += moveUp - crashLimit;
                        }
                        float potentialGain = moveUp * GetMass();
                        float oldKinetic = GetMass() * _speed.SquareSize() * 0.5; // E=0.5*m*v^2
                        // kinetic to potential conversion is not 100% effective
                        float crashFactor = (moveUp - crashLimit) * 4 + 1.5;
                        saturateMax(crashFactor, 2.5);
                        float newKinetic = oldKinetic - potentialGain * crashFactor;
                        float newSpeedSize2 = newKinetic * InvMass() * 2;
                        if (newSpeedSize2 <= 0 || oldKinetic <= 0)
                        {
                            _speed = VZero;
                        }
                        else
                        {
                            _speed *= sqrt(newSpeedSize2 * _speed.InvSquareSize());
                        }
                    }
                }
                // HULL-PATCH BUOYANCY (Tidewater's boat model). A 5 x 3 grid over the hull's footprint
                // at keel level; each patch asks the wave surface above it (as drawn near the camera)
                // how deep its column is, and carries its share of the weight in proportion: the whole
                // hull's stiffness is weight / rest draft (a 0.35 m draft heaves at ~1.2 s, like a real
                // small boat), applied at the patch, so the hull pitches and rolls with the swell.
                // Critically damped heave on the patch's own vertical speed; a fast small hull gets a
                // bounded dynamic (planing) lift. POSEIDON_BOAT_LEGACY=1: the 2001 model above.
                static const bool legacyHull = []
                {
                    const char* v = std::getenv("POSEIDON_BOAT_LEGACY");
                    return v && v[0] == '1';
                }();
                if (!legacyHull && GLandscape)
                {
                    const LODShape* hull = GetShape();
                    const Vector3 lo = hull->Min(), hi = hull->Max();
                    // Centred on the centre of mass, not the bounding box: a hull trims until its centre
                    // of buoyancy sits under its weight, and BoatW's mass is well aft (engine, cabin) --
                    // a box-centred grid floated it bow up with the stern deck awash.
                    const Vector3 com = GetCenterOfMass();
                    const float halfX = floatMin(com.X() - lo.X(), hi.X() - com.X()) * 0.85f;
                    const float halfZ = floatMin(com.Z() - lo.Z(), hi.Z() - com.Z()) * 0.9f;
                    const float draft = smallShip ? 0.35f : Type()->_opDraft > 0.0f ? Type()->_opDraft : floatMax(1.0f, 4.0f * sizeCoef);
                    const float hullDepthCap = floatMax(draft * 4.0f, 1.0f);
                    constexpr int Along = 5, Across = 3;
                    constexpr float Patches = float(Along * Across);
                    const float fwd = floatMax(speed[2], 0);
                    const float planing = smallShip && !_isDead ? 1.0f + floatMin(fwd * 0.04f, 0.8f) : 1.0f;
                    const float patchStiffness = GetMass() * G_CONST / (draft * Patches) * planing;
                    const float omega = sqrtf(G_CONST / draft);
                    const float patchDamping = 2.0f * omega * GetMass() / Patches;
                    float lift = 0.0f, surfaceSum = 0.0f, keelSum = 0.0f;
                    int wet = 0, sampled = 0;
                    // (OP) A big hull rides the sea averaged over her length (owner, 2026-10-28: at the strongest wind
                    // the battleship "gets partially submerged ... they should be able to take that kind of waves"):
                    // waves taller than her draft left the patches over the troughs dry, the rest carried her, and
                    // she settled until the crests came over the deck. Each patch sees the mean sea along the hull
                    // and only part of its own departure from it; she still pitches and rolls with the swell.
                    Vector3 patchAt[Along * Across];
                    float patchSea[Along * Across];
                    bool patchWater[Along * Across];
                    float seaMean = 0.0f;
                    int seaCount = 0;
                    for (int a = 0; a < Along; ++a)
                    {
                        for (int c = 0; c < Across; ++c)
                        {
                            const int i = a * Across + c;
                            const float u = (a + 0.5f) / Along, w = (c + 0.5f) / Across;
                            // The footprint is a little inside the bounding box (bow and stern taper).
                            const Vector3 model(com.X() + halfX * (2.0f * w - 1.0f), lo.Y(),
                                                com.Z() + halfZ * (2.0f * u - 1.0f));
                            patchAt[i] = moveTrans.PositionModelToWorld(model);
                            patchWater[i] = GLandscape->SeaAt(patchAt[i].X(), patchAt[i].Z());
                            patchSea[i] = patchWater[i] ? SwimWaterSurfaceY(patchAt[i].X(), patchAt[i].Z()) : 0.0f;
                            if (patchWater[i])
                            {
                                seaMean += patchSea[i];
                                ++seaCount;
                            }
                        }
                    }
                    seaMean /= floatMax(float(seaCount), 1.0f);
                    const float seaFollow = smallShip ? 1.0f : 0.4f;
                    // ... and in time: the storm test's sea rose 11 m and fell 21 m under the battleship within 6 s
                    // near the shore; she was thrown clear of the water, fell into the trough and the next crest
                    // closed over her deck. A big hull answers the swell, not each steep wave (2.5 s).
                    if (!smallShip && Along * Across <= 15)
                    {
                        const float k = _seaFilterSet ? 1.0f - std::exp(-deltaT / 2.5f) : 1.0f;
                        for (int i = 0; i < Along * Across; ++i)
                        {
                            const float sea = patchWater[i] ? patchSea[i] : seaMean;
                            _seaFiltered[i] += (sea - _seaFiltered[i]) * k;
                            patchSea[i] = _seaFiltered[i];
                        }
                        float filteredMean = 0.0f;
                        for (int i = 0; i < Along * Across; ++i)
                            filteredMean += _seaFiltered[i];
                        seaMean = filteredMean / float(Along * Across);
                        _seaFilterSet = true;
                    }
                    for (int a = 0; a < Along; ++a)
                    {
                        for (int c = 0; c < Across; ++c)
                        {
                            const int i = a * Across + c;
                            const Vector3 world = patchAt[i];
                            if (!patchWater[i])
                                continue; // this patch is over land
                            const float surface = seaMean + (patchSea[i] - seaMean) * seaFollow + _sink * -1.0f;
                            const float depth = floatMin(surface - world.Y(), hullDepthCap);
                            surfaceSum += surface;
                            keelSum += world.Y();
                            ++sampled;
                            if (depth <= 0.0f)
                                continue;
                            ++wet;
                            const Vector3 lever = world - wCenter;
                            const Vector3 pointVelocity = _speed + _angVelocity.CrossProduct(lever);
                            const float wetShare = floatMin(depth / draft, 1.0f);
                            const Vector3 patchForce(0, patchStiffness * depth - patchDamping * wetShare * pointVelocity.Y(), 0);
                            torque += lever.CrossProduct(patchForce);
                            totForce += patchForce;
                            lift += patchForce.Y();
                        }
                    }
                    if (wet > 0)
                        _waterContact = true;
                    static const bool hullDiag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
                    if (hullDiag)
                    {
                        static std::unordered_map<uint32_t, float> nextHull;
                        float& next = nextHull[RenderId()];
                        if (Glob.time.toFloat() >= next)
                        {
                            next = Glob.time.toFloat() + 0.25f;
                            LOG_INFO(Physics, "Boat hull: t={:.1f} object={} wet patches={}/15 lift/weight={:.3f} planing={:.2f} y={:.2f} pitch-up={:.3f} vy={:.2f} surface={:.2f} keel={:.2f} sea={:.2f} keelOffset={:.2f}",
                                     Glob.time.toFloat(), RenderId(), wet, lift / floatMax(GetMass() * G_CONST, 1.0f), planing,
                                     Position().Y(), Direction().Y(), _speed.Y(), sampled ? surfaceSum / sampled : 0.0f,
                                     sampled ? keelSum / sampled : 0.0f, GLandscape->GetSeaLevel(), lo.Y());
                        }
                    }
                }
                if (_waterContact)
                {
                    // The 2001 "stay upright" torque; with real buoyancy torques it only needs to stop a
                    // capsize, not hold the deck level against the swell.
                    torque += Vector3(0, (legacyHull ? 800 : 400) * sizeCoef * GetMass(), 0).CrossProduct(stabilize);
                }
            }

            force += totForce;
            float crashTreshold = 30 * GetMass(); // 3G
            float forceCrash = 0;
            if (totForce.SquareSize() > Square(crashTreshold))
            {
                forceCrash = (totForce.Size() - crashTreshold) * InvMass() * (1.0 / 100);
            }
            crash += forceCrash;
            if (crash > 0.1)
            {
                // crash boom bang state - impact speed too high
                _doCrash = CrashWater;
                if (_objectContact)
                {
                    _doCrash = CrashObject;
                }
                else if (_landContact)
                {
                    _doCrash = CrashLand;
                }
                else
                {
                    crash *= 0.1;
                }
                _crashVolume = crash * 0.5;
            }
        }

        _lastAngVelocity = _angVelocity;

        // apply all forces
        ApplyForces(deltaT, force, torque, friction, torqueFriction);
        if (!smallShip && !_isDead && Driver() && _waterContact)
            SteerBigShip(deltaT);
        else
        {
            _helmSpeed = ModelSpeed().Z(); // a helmsman taking over starts from the way she has on
            _helmYaw = _angVelocity * VUp;
        }

        if (_pilotBrake)
        {
            if ((_landContact || _waterContact) && !_objectContact)
            {
                // apply static friction
                if (_speed.SquareSizeXZ() < 0.2)
                {
                    _speed[0] = _speed[2] = 0;
                }
            }
        }
        } // legacy force model

        // simulate track drawing
        if (EnableVisualEffects(prec) && DirectionUp().Y() >= 0.3)
        {
            if (_waterContact)
            {
                // Feed the renderer a stable moving hull emitter. The interaction owner
                // refreshes this record by id, so a ship consumes one of the fixed 48
                // slots instead of appending a new wake every simulation frame.
                Vector3Val worldSpeed = Speed();
                const float wakeSpeed = std::sqrt(worldSpeed.X() * worldSpeed.X() + worldSpeed.Z() * worldSpeed.Z());
                // A hull heaving against the water rings it too, not only one under way (owner: "it is not
                // causing ripples"): a bobbing boat emits from its middle, scaled by how fast it moves
                // against the surface (Tidewater model's heave, ShipTidewater.cpp).
                const float bob = std::fabs(_tw.heaveSpeed);
                if (wakeSpeed > 0.25f || bob > 0.12f)
                {
                    const bool underWay = wakeSpeed > 0.25f;
                    const float hullRadius = _shape->GeometrySphere();
                    const float sternOffset = underWay ? floatMin(floatMax(hullRadius * 0.55f, 2.0f), 25.0f) : 0.0f;
                    const Vector3 stern = PositionModelToWorld(Vector3(0, 0, -sternOffset) - _shape->BoundingCenter());
                    HydroWaterInteractionEvent event{};
                    event.positionRadius[0] = stern.X();
                    event.positionRadius[1] = stern.Z();
                    event.positionRadius[2] = floatMin(floatMax(hullRadius * 0.35f + wakeSpeed * 0.45f, 1.5f), 18.0f);
                    event.positionRadius[3] = floatMin(
                        floatMax(wakeSpeed * 0.045f + (std::fabs(_thrustL) + std::fabs(_thrustR)) * 0.04f + bob * 0.25f, 0.08f),
                        0.75f);
                    event.velocityKind[0] = worldSpeed.X();
                    event.velocityKind[1] = worldSpeed.Z();
                    event.velocityKind[3] = HydroWaterInteractionContinuous;
                    event.timeLifeFoamMass[1] = 0.25f;
                    event.timeLifeFoamMass[2] = floatMin(floatMax(0.12f + wakeSpeed * 0.03f, 0.12f), 0.70f);
                    // IEEE float exactly represents this 23-bit id. Reserve 0/1 for
                    // one-shot events and the local-player continuous emitter.
                    const uintptr_t wakeId = (reinterpret_cast<uintptr_t>(this) >> 4u) & 0x007fffffu;
                    event.timeLifeFoamMass[3] = static_cast<float>(wakeId + 2u);
                    event.directionDepthFlags[0] = underWay ? worldSpeed.X() / wakeSpeed : Direction().X();
                    event.directionDepthFlags[1] = underWay ? worldSpeed.Z() / wakeSpeed : Direction().Z();
                    event.directionDepthFlags[2] = floatMin(hullRadius * 0.15f, 6.0f);
                    event.directionDepthFlags[3] = HydroWaterInteractionPendingImpulse | HydroWaterInteractionCapsule |
                                                   HydroWaterInteractionLargeBody;
                    SubmitWaterInteraction(event);
                }

                float offset = speed[2];
                saturate(offset, -2, +2);
                Vector3 lPos = PositionModelToWorld(Vector3(+1.4, 0, offset) - _shape->BoundingCenter());
                Vector3 rPos = PositionModelToWorld(Vector3(-1.4, 0, offset) - _shape->BoundingCenter());
                Vector3 lEngPos = PositionModelToWorld(Vector3(+0.7, 0, -4.7) - _shape->BoundingCenter());
                Vector3 rEngPos = PositionModelToWorld(Vector3(-0.7, 0, -4.7) - _shape->BoundingCenter());
                float sea = GLOB_LAND->SeaLevelAt(Position().X(), Position().Z()) - 0.1; // sea level
                lPos[1] = rPos[1] = sea;
                lEngPos[1] = rEngPos[1] = sea;
                float dens = floatMin(speedSize * 0.1, 0.7);
                float size = floatMin(speedSize * 0.1, 0.7);
                float densEngL = fabs(_thrustL);
                float densEngR = fabs(_thrustR);
                float side = floatMax(0.1, speed[2] * 0.2);
                Vector3 sideV = DirectionAside() * side;
                Vector3 spdL = Speed() * 0.4 + sideV;
                Vector3 spdR = Speed() * 0.4 - sideV;
                Vector3 spdEngL = Direction() * (-3.0 * _thrustL) + Speed() * 0.2;
                Vector3 spdEngR = Direction() * (-3.0 * _thrustR) + Speed() * 0.2;
                // TW-WATER W6i.6: in the Tidewater water mode the boat's wake (WakeSim), its bow spray
                // (BoatSpray) and its propeller wash replace these legacy smoke-like water sprites,
                // which also wrote the depth the new spray is soft-faded against and so hid it.
                // WGR_TW_LEGACY_BOAT_FX=1 keeps them; the Current OP mode is unchanged.
                static const bool keepLegacy = []
                {
                    const char* v = std::getenv("WGR_TW_LEGACY_BOAT_FX");
                    return v != nullptr && v[0] == '1';
                }();
                static const int envBackend = []
                {
                    const char* v = std::getenv("WGR_WATER_BACKEND");
                    return (v != nullptr && (v[0] == '0' || v[0] == '1') && v[1] == '\0') ? v[0] - '0' : -1;
                }();
                const int backend = envBackend >= 0 ? envBackend
                                    : (GEngine != nullptr ? GEngine->GetWaterSettings().waterBackend : 0);
                if (backend == 1 && !keepLegacy)
                {
                    dens = 0.0f;
                    densEngL = densEngR = 0.0f;
                }
                if (dens > 0.1)
                {
                    _leftWater.SetSize(size, 0.1);
                    _rightWater.SetSize(size, 0.1);
                    _leftWater.Simulate(lPos, spdL, dens, deltaT);
                    _rightWater.Simulate(rPos, spdR, dens, deltaT);
                }
                if (densEngL > 0.1)
                {
                    _leftEngine.Simulate(lEngPos, spdEngL, densEngL, deltaT);
                }
                if (densEngR > 0.1)
                {
                    _rightEngine.Simulate(rEngPos, spdEngR, densEngR, deltaT);
                }
            }

            if (_mGunClouds.Active() || _mGunFire.Active())
            {
                Matrix4Val gunTransform = GunTurretTransform();
                Matrix4Val toWorld = Transform() * gunTransform;
                Vector3Val dir = toWorld.Direction();
                Vector3 gunPos(VFastTransform, toWorld, Type()->_gunPos);
                _mGunClouds.Simulate(gunPos, Speed() * 0.7 + dir * 5.0, 0.35, deltaT);
                _mGunFire.Simulate(gunPos, deltaT);
                CancelStop();
            }

            // simulate pilot's head movement
            if (prec <= SimulateCamera)
            {
                _head.Move(deltaT, moveTrans, *this);
            }
        }

        _turret.Stabilize(this, Type()->_turret, Transform().Orientation(), moveTrans.Orientation());

        const Matrix4 before = Transform();
        Move(moveTrans);
        CarryRiders(before);
        DirectionWorldToModel(_modelSpeed, _speed);
    } // if (!frozen)

    base::Simulate(deltaT, prec);
}

Matrix4 Ship::TurretTransform() const
{
    int memory = GetShape()->FindMemoryLevel();
    int sel = Type()->_turret._body.GetSelection(memory);
    if (sel >= 0)
    {
        Matrix4 mat = MIdentity;
        AnimateMatrix(mat, memory, sel);
        return mat;
    }
    return MIdentity;
}

Matrix4 Ship::GunTurretTransform() const
{
    int memory = GetShape()->FindMemoryLevel();
    int sel = Type()->_turret._gun.GetSelection(memory);
    if (sel >= 0)
    {
        Matrix4 mat = MIdentity;
        AnimateMatrix(mat, memory, sel);
        return mat;
    }
    return MIdentity;
}

// Flag cloth cost lines (OP_FLAG_CLOTH_STATS=1), Detector.cpp.
bool FlagClothStatsOn();
void FlagClothNoteDraw(double micros, bool posed);

void Ship::DrawProxies(int level, ClipFlags clipFlags, const Matrix4& transform, const Matrix4& invTransform,
                       float dist2, float z2, const LightList& lights)
{
    base::DrawProxies(level, clipFlags, transform, invTransform, dist2, z2, lights);
    if (Type()->_twEnsignType.GetLength() > 0)
    {
        DrawEnsign(transform, dist2, z2, lights);
    }
}

// Tidewater's ensign, flown as the engine's flags are (EntityAI::DrawProxies, Flag, ClothObject): the cloth is
// pinned at the hoist and blown by the wind the boat sails through -- the pole's own motion is in the cloth's
// velocities, so under way it streams aft. Its own small mesh, so posing it never touches the hull's ~46k vertices
// (the vertex flutter this replaces re-dirtied the whole hull every frame).
void Ship::DrawEnsign(const Matrix4& transform, float dist2, float z2, const LightList& lights)
{
    const Matrix4 frame = transform * Type()->_twEnsignFrame;
    if (!_twEnsign)
    {
        if (_twEnsignTried)
            return;
        _twEnsignTried = true;
        _twEnsign = dyn_cast<Flag>(NewNonAIVehicle(Type()->_twEnsignType));
        if (!_twEnsign || !_twEnsign->GetShape())
        {
            LOG_WARN(Graphics, "{}: ensign '{}' is not a flag; none is flown", (const char*)GetType()->GetName(),
                     (const char*)Type()->_twEnsignType);
            _twEnsign = nullptr;
            return;
        }
        _twEnsign->Init(frame);
    }
    LODShapeWithShadow* lodShape = _twEnsign->GetShape();
    const Matrix4 invFrame = frame.InverseScaled();
    const int level =
        GScene->LevelFromDistance2(lodShape, dist2, frame.Scale(), frame.Direction(), GScene->GetCamera()->Direction());
    if (level == LOD_INVISIBLE)
        return;
    const bool stats = FlagClothStatsOn();
    const auto t0 = stats ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    FrameWithInverse pFrame(frame, invFrame);
    const uint32_t revision = _twEnsign->FlagAnimate(pFrame, level);
    Shape* shape = lodShape->LevelOpaque(level);
    shape->PrepareTextures(z2, shape->Special());
    if (revision != 0)
    {
        GCurrentClothPose.owner = _twEnsign.GetRef();
        GCurrentClothPose.revision = revision;
    }
    shape->Draw(this, lights, ClipAll, shape->Special(), frame, invFrame);
    GCurrentClothPose = ClothPoseDraw();
    _twEnsign->FlagDeanimate(pFrame, level);
    if (stats)
        FlagClothNoteDraw(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count(),
                          revision != 0);
}

void Ship::Draw(int level, ClipFlags clipFlags, const FrameBase& pos)
{
    base::Draw(level, clipFlags, pos);
}

bool Ship::IsAnimated(int level) const
{
    return true;
}
bool Ship::IsAnimatedShadow(int level) const
{
    // a stopped (unsimulated) vehicle cannot change pose
    return !ShadowPoseFrozen();
}

void Ship::AnimateMatrix(Matrix4& mat, int level, int selection) const
{
    _turret.AnimateMatrix(Type()->_turret, mat, this, level, selection);
}

Vector3 Ship::AnimatePoint(int level, int index) const
{
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return VZero;
    }
    shape->SaveOriginalPos();

    Vector3 pos = shape->OrigPos(index);

    _turret.AnimatePoint(Type()->_turret, pos, this, level, index);

    return pos;
}

void Ship::Animate(int level)
{
    if (!_shape->Level(level))
    {
        return;
    }

    _turret.Animate(Type()->_turret, this, level);
    AnimateBattery(level);

    Shape* geom = _shape->GeometryLevel();
    geom->CalculateMinMax();

    // driving wheel
    if (Type()->_drivingWheel.GetSelection(level) >= 0)
    {
        float turn = _thrustR - _thrustL;
        Matrix4 turnTrans(MRotationZ, turn * 2);
        Type()->_drivingWheel.Apply(_shape, Type()->_toWheelAxis * turnTrans * Type()->_toWheelAxis.InverseRotation(),
                                    level);
    }

    if (Type()->_indicatorSpeed.GetSelection(level) >= 0)
    {
        Vector3Val speed = ModelSpeed();
        const float maxSpeed = 100 / 3.6;
        float relSpeedSize = fabs(speed[2]) * (1.0 / maxSpeed);
        float angle;
        const float spdFullAngle = HDegree(97);
        const float spdMaxAngle = HDegree(95);
        angle = relSpeedSize * (2 * spdFullAngle) - spdFullAngle;
        saturate(angle, -spdMaxAngle, +spdMaxAngle);
        Matrix4Val fromIndicatorSpeedAxis = Type()->_toIndicatorSpeedAxis.InverseRotation();
        Type()->_indicatorSpeed.Apply(
            _shape, Type()->_toIndicatorSpeedAxis * Matrix4(MRotationZ, angle) * fromIndicatorSpeedAxis, level);
    }

    // (Tidewater's radar turns at 24 rpm, BoatModel RADAR_RPM; OFP's at 0.5 rad/s looked stopped)
    const bool twHull = Type()->GetTidewaterHull().valid;
    Type()->_radar.Rotate(_shape, (twHull ? 2.513f : 0.5f) * Glob.time.toFloat(), level);
    // Tidewater's wheel: three quarters of a turn each way from the centre, with the rudder (BoatModel.setSteering)
    if (Type()->_twWheel.GetSelection(level) >= 0)
        Type()->_twWheel.Rotate(_shape, -_tw.rudder * 0.75f * 2.0f * H_PI, level);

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

    base::Animate(level);
}
void Ship::Deanimate(int level)
{
    if (!_shape->Level(level))
    {
        return;
    }

    base::Deanimate(level);

    _turret.Deanimate(Type()->_turret, _shape, level);
    DeanimateBattery(level);

    if (Type()->_drivingWheel.GetSelection(level) >= 0)
    {
        Type()->_drivingWheel.Restore(_shape, level);
    }

    if (Type()->_indicatorSpeed.GetSelection(level) >= 0)
    {
        Type()->_indicatorSpeed.Restore(_shape, level);
    }

    Type()->_radar.Restore(_shape, level);
    if (Type()->_twWheel.GetSelection(level) >= 0)
        Type()->_twWheel.Restore(_shape, level);
}

bool Ship::AnimateTexture(int level, float phaseL, float phaseR, float speedL, float speedR)
{
    return false; // no alpha change
}

void Ship::Eject(AIUnit* unit)
{
    base::Eject(unit);
}

// A swimmer reaches over the side: within 3 m of the deck's outline (the hull's flare and
// the walls' collision hold him ~1 m off it) and no more than 3.5 m below the sole (his
// origin hangs ~1.5 m under the surface, and a trough drops him another metre).
// The deck point is the sole straight inboard of him (the first spot, from the side toward the centre line, where
// the roadway under it is the sole and not the foredeck or the roof above it), so he comes over the gunwale where
// he is rather than at a door.
bool Ship::DeckPointNear(Vector3Par worldPos, Vector3& deck) const
{
    if (!_hasDeck || !GLandscape || !_shape || !_shape->RoadwayLevel())
        return false;
    // the deck's outline from the points its faces use (the LOD's cached box is not kept for a roadway, and a
    // deck made from a geometry LOD keeps that LOD's unused points, the keel's among them)
    const Shape* road = _shape->RoadwayLevel();
    if (road->NFaces() <= 0)
        return false;
    Vector3 lo(1e10f, 1e10f, 1e10f), hi(-1e10f, -1e10f, -1e10f);
    for (Offset f = road->BeginFaces(), e = road->EndFaces(); f < e; road->NextFace(f))
    {
        const Poly& face = road->Face(f);
        for (int k = 0; k < face.N(); ++k)
        {
            SaturateMin(lo, road->Pos(face.GetVertex(k)));
            SaturateMax(hi, road->Pos(face.GetVertex(k)));
        }
    }
    const Vector3 m = PositionWorldToModel(worldPos);
    static const bool diag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
    if (diag)
    {
        static float next = 0;
        if (Glob.time.toFloat() >= next)
        {
            next = Glob.time.toFloat() + 1.0f;
            LOG_INFO(Physics, "Deck reach: swimmer model {:.2f},{:.2f},{:.2f} deck box {:.2f},{:.2f},{:.2f} .. {:.2f},{:.2f},{:.2f}",
                     m.X(), m.Y(), m.Z(), lo.X(), lo.Y(), lo.Z(), hi.X(), hi.Y(), hi.Z());
        }
    }
    const float ox = std::max({lo.X() - m.X(), m.X() - hi.X(), 0.0f});
    const float oz = std::max({lo.Z() - m.Z(), m.Z() - hi.Z(), 0.0f});
    // (OP) a big ship (the battleships): from anywhere alongside, up her side however high it is, onto the main deck
    // straight inboard of him (owner, 2026-10-28: "if i swim to the ship that i can board it just no matter where i
    // am near to the ship"). Her deck stands 5-7 m over the sea, out of a boat's 3.5 m reach.
    if (_shape->BoundingSphere() > 25.0f)
    {
        if (diag)
        {
            static float nextBig = 0;
            if (Glob.time.toFloat() >= nextBig)
            {
                nextBig = Glob.time.toFloat() + 0.5f;
                LOG_INFO(Physics, "Deck reach (big): swimmer model {:.2f},{:.2f},{:.2f} off the deck {:.2f} m, {:.2f} m under it",
                         m.X(), m.Y(), m.Z(), std::sqrt(ox * ox + oz * oz), lo.Y() - m.Y());
            }
        }
        // (within 8 m of her deck's outline: a swimmer beside her is pushed off her side by the hull and the swell,
        // 3 to 5 m out in a few seconds)
        if (ox * ox + oz * oz > Square(8.0f) || m.Y() < lo.Y() - 12.0f || m.Y() > lo.Y() + 1.0f)
            return false;
        Ship* self = const_cast<Ship*>(this);
        const float cx = 0.5f * (lo.X() + hi.X());
        const float sx = std::clamp(m.X(), lo.X() + 0.4f, hi.X() - 0.4f);
        for (const float dz : {0.0f, -1.0f, 1.0f, -2.0f, 2.0f, -4.0f, 4.0f})
        {
            const float z = std::clamp(m.Z() + dz, lo.Z() + 0.4f, hi.Z() - 0.4f);
            for (const float s : {0.9f, 0.75f, 0.6f, 0.45f, 0.3f})
            {
                // the highest deck face under a point over her: the main deck, not a house's roof (within 4 m of
                // her lowest deck)
                const Vector3 over = PositionModelToWorld(Vector3(cx + (sx - cx) * s, hi.Y() + 1.0f, z));
                float y = 0.0f;
                if (self->DeckY(over, y) && PositionWorldToModel(Vector3(over.X(), y, over.Z())).Y() < lo.Y() + 4.0f)
                {
                    deck = Vector3(over.X(), y, over.Z());
                    return true;
                }
            }
        }
        return false;
    }
    if (ox * ox + oz * oz > Square(3.0f) || m.Y() < lo.Y() - 3.5f || m.Y() > lo.Y() + 1.0f)
        return false;
    const float cx = 0.5f * (lo.X() + hi.X());
    const float sx = std::clamp(m.X(), lo.X() + 0.4f, hi.X() - 0.4f);
    for (const float dz : {0.0f, -0.8f, 0.8f, -1.6f, -2.4f, 1.6f})
    {
        const float z = std::clamp(m.Z() + dz, lo.Z() + 0.4f, hi.Z() - 0.4f);
        for (const float s : {0.85f, 0.6f, 0.35f, 0.1f})
        {
            const Vector3 sole = PositionModelToWorld(Vector3(cx + (sx - cx) * s, lo.Y(), z));
            Object* support = nullptr;
            const float y = GLandscape->RoadSurfaceY(sole + VUp * 0.5f, nullptr, nullptr, nullptr, &support);
            if (support == this && std::fabs(y - sole.Y()) < 0.25f)
            {
                deck = Vector3(sole.X(), y, sole.Z());
                return true;
            }
        }
    }
    return false;
}

void Ship::GetActions(UIActions& actions, AIUnit* unit, bool now)
{
    base::GetActions(actions, unit, now);
    if (!now || !unit || !_hasDeck)
        return;
    // Aboard a boat with a deck, the seats and the deck are a step apart: the engine offers the seat changes and
    // getting out only to a stopped vehicle, and a boat in a swell is never stopped. Under way the helmsman
    // can take a passenger seat, a passenger the empty helm, and either can step out onto the deck.
    if (unit->GetVehicleIn() == this && (!unit->IsPlayer() || GetLock() != LSLocked))
    {
        // (stopped, the engine adds Get out itself, and the seat changes for a commander turned out)
        const bool stopped = IsStopped();
        const bool baseSeats = stopped && _effCommander && unit == _effCommander->Brain() &&
                               (IsPersonHidden(unit->GetPerson()) || unit->IsInCargo());
        if (!stopped)
            actions.Add(ATGetOut, this, 0.9f, 0, true);
        if (baseSeats)
            return;
        // between the helm, the gun and the passenger seats directly, every way (an empty seat): the gun boat's
        // gunner as well as the helmsman (owner, 2026-10-28: "swap position more or less seamlessly")
        const bool driver = unit == PilotUnit();
        const bool gunner = Gunner() && unit->GetPerson() == Gunner();
        const bool cargo = unit->IsInCargo();
        if ((driver || gunner) && GetManCargo().Size() > 0)
            actions.Add(ATMoveToCargo, this, 0.01f);
        if ((cargo || gunner) && Type()->HasDriver() && !PilotUnit())
            actions.Add(ATMoveToDriver, this, 0.04f);
        if ((cargo || driver) && Type()->HasGunner() && !Gunner())
            actions.Add(ATMoveToGunner, this, 0.03f);
        return;
    }
    if (!unit->IsFreeSoldier())
        return;
    Person* person = unit->GetPerson();
    Vector3 deck;
    if (person && person->IsSwimming() && DeckPointNear(person->WorldPosition(), deck))
        actions.Add(ATClimbAboard, this, 0.95f, 0, true, true);
}

// (OP) A ship flies its side's flag on its model's flag proxy (the PBR's mast, the LST's staff) -- the 2001 engine
// showed that proxy only for a captured flag a crewman carried, which still takes it. Crewed, the commander's side;
// empty, the side the type is built for; a wreck none (GetTargetSide is civilian). West the US flag, East the
// Soviet, Resistance its own. Drawing only: the flag game never sees it (GetFlagTexture). OP_SHIP_FLAG=0 restores
// the old rule.
RString FindPicture(RString name); // DisplayUI.hpp

Texture* Ship::GetShownFlagTexture()
{
    if (Texture* carried = GetFlagTexture())
        return carried;
    static const bool enabled = []
    {
        const char* v = std::getenv("OP_SHIP_FLAG");
        return !(v && v[0] == '0');
    }();
    if (!enabled || _isDead)
        return nullptr;
    const TargetSide side = CommanderUnit() ? GetTargetSide() : GetType()->GetTypicalSide();
    static const char* const names[] = {"usa_vlajka.pac", "rus_vlajka.pac", "guba_vlajka.pac"};
    // never destroyed: a static Ref<Texture> is released by the C runtime after the graphics
    // engine is gone, and GL33's texture destructor then crashed at exit (laptop run 52, 0xC0000005
    // in TextureGL33::ReleaseMemory from an atexit destructor, 10 missions with a ship)
    static Ref<Texture>* const flags = new Ref<Texture>[3];
    static bool loaded[3] = {false, false, false};
    const int i = side == TWest ? 0 : side == TEast ? 1 : side == TGuerrila ? 2 : -1;
    if (i < 0)
        return nullptr;
    if (!loaded[i])
    {
        loaded[i] = true;
        RString path = Poseidon::FindPicture(names[i]);
        if (path.GetLength() > 0)
        {
            path.Lower();
            flags[i] = GlobLoadTexture(path);
        }
    }
    return flags[i];
}

RString Ship::GetActionName(const UIAction& action)
{
    if (action.type == ATClimbAboard)
        return RString("Climb aboard");
    return base::GetActionName(action);
}

void Ship::PerformAction(const UIAction& action, AIUnit* unit)
{
    if (action.type != ATClimbAboard)
    {
        base::PerformAction(action, unit);
        return;
    }
    Man* man = unit ? dyn_cast<Man>(unit->GetPerson()) : nullptr;
    Vector3 deck;
    if (man && man->IsSwimming() && DeckPointNear(man->WorldPosition(), deck))
        man->ClimbOntoDeck(this, deck);
}

// (OP) A big ship's helm (the battleship: owner, 2026-10-28: "make that the gunship can be controlled by the player").
// The 2001 force model drives a ship by thrust on two lever arms; on a 6000 t hull that made 4 m and turned 3 degrees in
// 30 s at full throttle and rudder. Here the throttle sets the speed through the water (maxSpeed, gained at 0.25 m/s^2,
// lost a little faster) and the rudder the rate of turn (up to 3 degrees a second, less while she has little way on),
// both reached at a big ship's pace; buoyancy, pitch and roll stay with the force model.
void Ship::SteerBigShip(float deltaT)
{
    const float maxSpeed = GetType()->GetMaxSpeed() * (1.0f / 3.6f);
    const float throttle = (_thrustL + _thrustR) * 0.5f, rudder = (_thrustR - _thrustL) * 0.5f;
    const float speed = ModelSpeed().Z();
    const float wanted = _engineOff ? 0.0f : throttle * maxSpeed;
    // the helm keeps its own speed and rate of turn, reached at a big ship's pace, and holds the hull to them (an
    // increment per frame was eaten by the force model's water drag and angular damping: 2 degrees in 15 s)
    _helmSpeed += std::clamp(wanted - _helmSpeed, -0.35f * deltaT, 0.25f * deltaT);
    _speed += Direction() * (_helmSpeed - speed);
    // which way a turn about the up axis swings the bow, measured (the rudder to starboard turns her to starboard)
    const Vector3 dir = Direction();
    const Vector3 starboard(dir.Z(), 0.0f, -dir.X());
    const float sense = VUp.CrossProduct(dir) * starboard >= 0.0f ? 1.0f : -1.0f;
    const float way = std::clamp(0.3f + std::abs(_helmSpeed) / 5.0f, 0.0f, 1.0f);
    const float yawWanted = sense * rudder * 0.052f * way * (_helmSpeed < -0.5f ? -1.0f : 1.0f);
    const float yaw = _angVelocity * VUp;
    _helmYaw += std::clamp(yawWanted - _helmYaw, -0.02f * deltaT, 0.02f * deltaT);
    _angMomentum += _invAngInertia.InverseGeneral() * (VUp * (_helmYaw - yaw));
    _angVelocity = _invAngInertia * _angMomentum;
}

// (OP) What a ship carries does not sink her: the storm test's battleship was destroyed outright by the blast of the
// helicopter lashed to her own helipad (its blast, 35 times her armour, came from 70 m along her own deck), and the
// Kirov by her own Mi-17 crashing into her as it took off. A vehicle on her deck (parked or riding), or one that left it
// within the last 30 s, does a two-hundredth of its damage to her: a helicopter blowing up on the helipad costs her
// about a sixth.
void Ship::DoDammage(EntityAI* owner, Vector3Par pos, float val, float valRange, RString ammo)
{
    base::DoDammage(owner, pos, owner && Carries(owner) ? val * 0.005f : val, valRange, ammo);
}

bool Ship::Carries(const Object* obj) const
{
    for (int i = 0; i < _parked.Size(); i++)
        if (_parked[i].vehicle.GetLink() == obj)
            return true;
    for (int i = 0; i < _riders.Size(); i++)
        if (_riders[i] && _riders[i].GetLink() == obj)
            return true;
    if (Glob.time < _lostCargoAt + 30.0f) // (destroyed on her deck, or just lifted off it and crashed into her)
        for (int i = 0; i < _lostCargo.Size(); i++)
            if (_lostCargo[i] && _lostCargo[i].GetLink() == obj)
                return true;
    return false;
}

bool Ship::DeckY(Vector3Par pos, float& y)
{
    LODShape* lShape = GetShape();
    Shape* shape = lShape ? lShape->RoadwayLevel() : nullptr;
    if (!shape)
        return false;
    Vector3 modelPos = GetInvTransform().FastTransform(pos);
    const float top = modelPos.Y();
    bool found = false;
    float best = -1e10f;
    Animate(lShape->FindRoadwayLevel());
    shape->InitPlanes();
    shape->RecalculateNormalsAsNeeded();
    int fi = 0;
    for (Offset f = shape->BeginFaces(), e = shape->EndFaces(); f < e; shape->NextFace(f), fi++)
    {
        Vector3 p = modelPos;
        float pdX, pdZ;
        if (shape->Face(f).InsideFromTop(*shape, shape->GetPlane(fi), p, &p[1], &pdX, &pdZ) && p.Y() <= top && p.Y() > best)
        {
            best = p.Y();
            found = true;
        }
    }
    Deanimate(lShape->FindRoadwayLevel());
    if (found)
        y = PositionModelToWorld(Vector3(modelPos.X(), best, modelPos.Z())).Y();
    return found;
}

void Ship::LoseCargo(Vehicle* v)
{
    if (Glob.time > _lostCargoAt + 30.0f)
        _lostCargo.Clear();
    _lostCargo.Add(v);
    _lostCargoAt = Glob.time;
}

void Ship::MoveCarrying(const Matrix4& to)
{
    const Matrix4 before = Transform();
    MoveNetAware(to);
    CarryRiders(before);
}

void Ship::Park(Vehicle* vehicle, bool crewed)
{
    if (!vehicle)
        return;
    Parked p;
    p.vehicle = vehicle;
    p.local = GetInvTransform() * vehicle->Transform();
    p.crewed = crewed;
    _parked.Add(p);
}

void Ship::Unpark(Vehicle* vehicle)
{
    for (int i = 0; i < _parked.Size(); i++)
        if (_parked[i].vehicle.GetLink() == vehicle)
        {
            _parked.Delete(i);
            AddRider(vehicle);
            LoseCargo(vehicle); // a crash on its way off the deck is still the deck's
            return;
        }
}

void Ship::AddRider(Vehicle* rider)
{
    for (int i = 0; i < _riders.Size(); ++i)
        if (_riders[i] == rider)
            return;
    _riders.Add(rider);
}

void Ship::RemoveRider(Vehicle* rider)
{
    for (int i = 0; i < _riders.Size();)
    {
        if (!_riders[i] || _riders[i] == rider)
            _riders.Delete(i);
        else
            ++i;
    }
}

// Everyone standing on the deck moves with the hull: the same rigid move (the hull's new transform times the
// inverse of its old one) applied to each rider's position, and its turn about the vertical to his heading --
// he stays upright, his own simulation tilts him to the deck. Whichever of the two simulates first in a frame,
// he keeps his place on the deck: before his own step he is carried from where he stood, after it from where he
// walked to.
void Ship::CarryRiders(const Matrix4& before)
{
    for (int i = 0; i < _parked.Size();)
    {
        Vehicle* v = _parked[i].vehicle.GetLink();
        const Transport* t = v ? dyn_cast<const Transport>(v) : nullptr;
        // its crew starting up: unlashed once the engine has run long enough to lift off (a helicopter's rotor spins
        // up in about that time); a crew sitting in it with the engine off, or one held for orders, stays lashed
        const bool running = t && t->Driver() && t->EngineIsOn() && !_parked[i].crewed;
        if (!running)
            _parked[i].running = TIME_MAX;
        else if (_parked[i].running == TIME_MAX)
            _parked[i].running = Glob.time;
        if (!v || v->IsDammageDestroyed() || (running && Glob.time > _parked[i].running + 8.0f))
        {
            LOG_INFO(Physics, "Ship deck: {} unlashed ({})", v ? (const char*)v->GetDebugName() : "a vehicle",
                     !v ? "gone" : v->IsDammageDestroyed() ? "destroyed" : "its crew is taking off");
            if (v && !v->IsDammageDestroyed())
                AddRider(v);
            if (v)
                LoseCargo(v);
            _parked.Delete(i);
            continue;
        }
        v->Move(Transform() * _parked[i].local);
        v->SetSpeed(Speed());
        // lashed down, it does not crash against the deck it is moved with, nor in the sea washing over it (in the storm
        // test the waves wrecked the helicopter on the helipad); weapons still hit it
        v->DisableDammageUntil(Glob.time + 1.0f);
        ++i;
    }
    if (_riders.Size() == 0)
        return;
    const Matrix4 delta = Transform() * before.InverseGeneral();
    for (int i = 0; i < _riders.Size();)
    {
        Vehicle* rider = _riders[i] ? _riders[i].GetLink() : nullptr;
        Man* man = rider ? dyn_cast<Man>(rider) : nullptr;
        // (OP) a vehicle parked on the deck (the battleship's helicopter): carried while it still stands on this
        // deck, let go once it has lifted off or rolled off
        if (rider && !man)
        {
            const Vector3 at = rider->Position();
            const float base = at.Y() + (rider->GetShape() ? rider->GetShape()->Min().Y() : 0.0f);
            // her own deck, looked for from just over its skids (the landscape's road search missed the New Jersey's
            // helipad, 89 m from her middle: her helicopter was let go the moment it was unlashed and fell through her)
            float y = 0.0f;
            const bool onDeck = DeckY(Vector3(at.X(), base + 1.5f, at.Z()), y);
            if (!onDeck || std::abs(base - y) > 1.5f)
            {
                const Vector3 local = PositionWorldToModel(at);
                LOG_INFO(Physics, "Ship deck: {} let go ({}; its base {:.2f} m, the deck {:.2f} m, at {:.1f},{:.1f} on her)",
                         (const char*)rider->GetDebugName(), !onDeck ? "off her deck" : "lifted off", base, y,
                         local.X(), local.Z());
                LoseCargo(rider);
                _riders.Delete(i);
                continue;
            }
            Matrix4 moved = delta * rider->Transform();
            // stood on her deck: its own ground contact looks for her with the landscape's road search too, and far from
            // her middle finds only the sea under her (it sank through the New Jersey's helipad)
            if (base < y)
            {
                moved.SetPosition(moved.Position() + VUp * (y - base));
                Vector3 v = rider->Speed();
                if (v.Y() < Speed().Y())
                    rider->SetSpeed(Vector3(v.X(), Speed().Y(), v.Z()));
            }
            rider->Move(moved);
            rider->DisableDammageUntil(Glob.time + 1.0f);
            ++i;
            continue;
        }
        if (!man || !man->CarryOnPlatform(this, delta))
        {
            _riders.Delete(i);
            continue;
        }
        static const bool diag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
        if (diag)
        {
            static float next = 0;
            if (Glob.time.toFloat() >= next)
            {
                next = Glob.time.toFloat() + 1.0f;
                const Vector3 local = PositionWorldToModel(man->Position());
                LOG_INFO(Physics, "Boat deck: t={:.1f} riders={} rider model pos={:.2f},{:.2f},{:.2f} boat speed={:.1f} m/s pos={:.1f},{:.1f}",
                         Glob.time.toFloat(), _riders.Size(), local.X(), local.Y(), local.Z(), Speed().Size(),
                         Position().X(), Position().Z());
            }
        }
        ++i;
    }
}

// Where a crewman leaves the boat, or where someone climbs aboard. The classic rule
// takes the model's get-in memory point and, because soldiers could not enter deep
// water, pushes it to the nearest walkable field: in open water that is often 10 m
// or more away. Soldiers swim now, so in deep water the point is put just outside
// the hull instead: beside the door (the memory point) when getting out, and
// wherever the swimmer is touching the hull when getting in.
Vector3 Ship::PlaceGetInPos(Person* person, Vector3Par memPos, Vector3Par upos) const
{
    const float deepWater = SwimStopDepth; // a soldier stands up in anything shallower
    const float margin = 0.6f;      // a swimmer's shoulders from the hull side

    Man* man = person ? dyn_cast<Man>(person) : nullptr;
    bool swims = man && man->CanSwim();
    bool swimming = person && person->IsSwimming();
    static const bool doorDiag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
    if (doorDiag)
        LOG_INFO(Physics, "Boat door for {}: swimming {} in this boat {}", person ? (const char*)person->GetDebugName() : "-",
                 swimming, person && person->Brain() && person->Brain()->GetVehicleIn() == this);
    // A boat with a deck (a roadway LOD): whoever is not swimming boards from and steps out onto the deck
    // at the door, which moves with the boat; a swimmer still climbs in from where he is in the water.
    if (!swimming && GLandscape && _shape && _shape->FindRoadwayLevel() >= 0)
    {
        Object* deck = nullptr;
        const float y = GLandscape->RoadSurfaceY(Vector3(memPos) + VUp * 0.5f, nullptr, nullptr, nullptr, &deck);
        static const bool diag = std::getenv("POSEIDON_BOAT_DIAG") != nullptr;
        if (diag)
            LOG_INFO(Physics, "Boat door: {} at {:.2f},{:.2f},{:.2f} deck y {:.2f} support {} (this boat: {})",
                     person ? (const char*)person->GetDebugName() : "-", memPos.X(), memPos.Y(), memPos.Z(), y,
                     deck ? (const char*)deck->GetDebugName() : "none", deck == this);
        if (deck == this)
        {
            Vector3 pos = memPos;
            pos[1] = y;
            return pos;
        }
        // A 2001 boat's door (the PBR's) is over the water beside the hull, made for a boat nobody could stand
        // on: with a deck now (ShipType::SynthesizeDeck), step out onto the deck inboard of it instead.
        Vector3 inboard;
        if (DeckPointNear(memPos, inboard))
            return inboard;
    }
    if (swims && GLandscape && _shape)
    {
        // a swimmer boards where he is; anyone else leaves by the door
        Vector3 from = swimming ? Vector3(upos) : Vector3(memPos);
        float sea = SwimMeanWaterLevel(from.X(), from.Z());
        if (sea - GLandscape->SurfaceY(from.X(), from.Z()) >= deepWater)
        {
            Vector3 m = PositionWorldToModel(from);
            // the hull outline: the geometry LOD (the whole model's box also holds the
            // memory points, the get-in points among them, which sit metres off the side)
            const Shape* geom = _shape->GeometryLevel();
            Vector3 mn = geom ? geom->Min() : _shape->Min();
            Vector3 mx = geom ? geom->Max() : _shape->Max();
            float x = m.X(), z = m.Z();
            if (x > mn.X() && x < mx.X() && z > mn.Z() && z < mx.Z())
            {
                // inside the hull outline: out through the nearest side
                float dl = x - mn.X(), dr = mx.X() - x, db = z - mn.Z(), df = mx.Z() - z;
                float d = floatMin(floatMin(dl, dr), floatMin(db, df));
                if (d == dl) x = mn.X() - margin;
                else if (d == dr) x = mx.X() + margin;
                else if (d == db) z = mn.Z() - margin;
                else z = mx.Z() + margin;
            }
            else
            {
                // outside: the nearest point of the outline, a shoulder's width off it
                float cx = floatMax(mn.X(), floatMin(mx.X(), x));
                float cz = floatMax(mn.Z(), floatMin(mx.Z(), z));
                float ox = x - cx, oz = z - cz;
                float len = sqrtf(ox * ox + oz * oz);
                if (len > margin)
                {
                    x = cx + ox * (margin / len);
                    z = cz + oz * (margin / len);
                }
            }
            Vector3 pos = PositionModelToWorld(Vector3(x, m.Y(), z));
            float seaHere = SwimMeanWaterLevel(pos.X(), pos.Z());
            if (seaHere - GLandscape->SurfaceY(pos.X(), pos.Z()) >= deepWater)
            {
                pos[1] = GLandscape->RoadSurfaceYAboveWater(pos[0], pos[2]);
                return pos;
            }
            // the hull side is in the shallows: fall through to the walkable rule
        }
    }

    Vector3 pos = memPos;
    AIUnit::FindNearestEmpty(pos, true, person);
    pos[1] = GLandscape->RoadSurfaceYAboveWater(pos[0], pos[2]);
    return pos;
}

Vector3 Ship::GetDriverGetInPos(Person* person, Vector3Par upos) const
{
    return PlaceGetInPos(person, base::GetDriverGetInPos(person, upos), upos);
}

Vector3 Ship::GetCommanderGetInPos(Person* person, Vector3Par upos) const
{
    return PlaceGetInPos(person, base::GetCommanderGetInPos(person, upos), upos);
}

Vector3 Ship::GetGunnerGetInPos(Person* person, Vector3Par upos) const
{
    return PlaceGetInPos(person, base::GetGunnerGetInPos(person, upos), upos);
}

Vector3 Ship::GetCargoGetInPos(Person* person, Vector3Par upos) const
{
    return PlaceGetInPos(person, base::GetCargoGetInPos(person, upos), upos);
}

Vector3 Ship::GetCargoGetOutPos(Person* person) const
{
    Vector3 unitPos = person->WorldPosition();
    return GetCargoGetInPos(person, unitPos);
}

void Ship::FakePilot(float deltaT) {}

void Ship::SuspendedPilot(AIUnit* unit, float deltaT) {}

void Ship::KeyboardPilot(AIUnit* unit, float deltaT)
{
    CancelStop();

    auto& input = InputSubsystem::Instance();
    constexpr InputContext ctx = InputContext::ShipDriver;
    // (OP) a ship with a battery: the arrow keys lay the guns (HelmGunsInput), so they do not also steer her (by default
    // they are bound with W, S, A and D to the moves and turns); fire fires them
    const bool battery = Type()->BatteryTurrets() > 0;
    const bool arrowUp = battery && input.IsKeyDown(SDL_SCANCODE_UP) && !input.IsKeyDown(SDL_SCANCODE_W);
    const bool arrowDown = battery && input.IsKeyDown(SDL_SCANCODE_DOWN) && !input.IsKeyDown(SDL_SCANCODE_S);
    const bool arrowLeft = battery && input.IsKeyDown(SDL_SCANCODE_LEFT) && !input.IsKeyDown(SDL_SCANCODE_A);
    const bool arrowRight = battery && input.IsKeyDown(SDL_SCANCODE_RIGHT) && !input.IsKeyDown(SDL_SCANCODE_D);
    // fire: the Fire key (Left Ctrl) or a left click (owner, 2026-10-31: "be able to fire them with mouse click")
    if (battery)
        HelmGunsInput(deltaT, arrowLeft, arrowRight, arrowUp, arrowDown,
                      input.GetActionToDo(ctx, UAFire) || input.GetMouseLToDo());
    float forward = ((arrowUp ? 0.0f : input.GetMoveForward(ctx)) - (arrowDown ? 0.0f : input.GetAction(ctx, UAMoveBack))) * 0.75f;
    forward += arrowUp ? 0.0f : input.GetMoveFastForward(ctx);
    forward += input.GetAction(ctx, UAMoveSlowForward) * 0.33f;
    _thrustRWanted = _thrustLWanted = forward;

    bool internalCamera = IsGunner(GWorld->GetCameraType());
    bool mouseControl = internalCamera && input.IsMouseTurnActive() && !input.IsLookAroundEnabled();

    float turnWanted;
    if (mouseControl)
    {
        const float estT = 2;
        // estimate heading
        Matrix3Val orientation = Orientation();
        Matrix3Val derOrientation = _angVelocity.Tilda() * orientation;
        Matrix3Val estOrientation = orientation + derOrientation * estT;
        Vector3Val estDirection = estOrientation.Direction();

        float curHeading = atan2(Direction()[0], Direction()[2]);
        float estHeading = atan2(estDirection[0], estDirection[2]);

        Vector3 relDir(VMultiply, DirWorldToModel(), _mouseDirWanted);
        float mTurnWanted = atan2(relDir.X(), relDir.Z());

        turnWanted = AngleDifference(curHeading + mTurnWanted, estHeading);
    }
    else
    {
        turnWanted = (arrowRight ? 0.0f : input.GetAction(ctx, UATurnRight)) - (arrowLeft ? 0.0f : input.GetAction(ctx, UATurnLeft));
    }

    _thrustLWanted -= turnWanted;
    _thrustRWanted += turnWanted;
    Limit(_thrustLWanted, -0.5, 1);
    Limit(_thrustRWanted, -0.5, 1);

    if (fabs(_thrustLWanted) + fabs(_thrustRWanted) < 0.1 && fabs(_modelSpeed.Z()) < 4.0)
    {
        _pilotBrake = true;
    }
    else
    {
        _pilotBrake = false;
        CancelStop();
    }

    // The engine starts when the helmsman gives it throttle, as a car's does (Car::KeyboardPilot). It was started
    // here every frame whatever he did, so "Engine off" from the action menu was undone on the next frame (owner,
    // 2026-10-22: "turning tidewater boat engine off, does not turn it off").
    if (_engineOff && fabs(forward) > 0.05f)
    {
        EngineOn();
    }
}

void ShipWithAI::FindStopPosition()
{
    // found place near the cost instead of place with shallow water
    float seaLevel = GLandscape->GetSeaLevel();

    int x = toInt(Position().X() * InvTerrainGrid);
    int z = toInt(Position().Z() * InvTerrainGrid);
    float y = GLandscape->GetHeight(z, x);
    //	if (y >= yMin && y < yMax)
    if (y >= seaLevel)
    {
        _stopPosition = Position();
        return;
    }

    int maxRange = (int)floatMax(floatMax(x, TerrainRange - 1 - x), floatMax(z, TerrainRange - 1 - z));
    // limit search to near vincity
    if (maxRange * TerrainGrid > 500)
    {
        maxRange = (int)(500 / TerrainGrid);
        LOG_DEBUG(Physics, "Limit landing spot search range {}", maxRange);
    }

    for (int range = 1; range <= maxRange; range++)
    {
        for (int i = -range; i < range; i++)
        {
            int xx = x + i;
            int zz = z - range;
            float y = GLandscape->GetHeight(zz, xx);
            if (y >= seaLevel)
            {
                // last field in water
                zz++;
                if (i == -range)
                {
                    xx++;
                }

                _stopPosition[0] = xx * TerrainGrid;
                _stopPosition[2] = zz * TerrainGrid;
                _stopPosition[1] = Position().Y();
                return;
            }
            xx = x + range;
            zz = z + i;
            y = GLandscape->GetHeight(zz, xx);
            if (y >= seaLevel)
            {
                // last field in water
                xx--;
                if (i == -range)
                {
                    zz++;
                }

                _stopPosition[0] = xx * TerrainGrid;
                _stopPosition[2] = zz * TerrainGrid;
                _stopPosition[1] = Position().Y();
                return;
            }
            xx = x - i;
            zz = z + range;
            y = GLandscape->GetHeight(zz, xx);
            if (y >= seaLevel)
            {
                // last field in water
                zz--;
                if (i == -range)
                {
                    xx--;
                }

                _stopPosition[0] = xx * TerrainGrid;
                _stopPosition[2] = zz * TerrainGrid;
                _stopPosition[1] = Position().Y();
                return;
            }
            xx = x - range;
            zz = z - i;
            y = GLandscape->GetHeight(zz, xx);
            if (y >= seaLevel)
            {
                // last field in water
                xx++;
                if (i == -range)
                {
                    zz--;
                }

                _stopPosition[0] = xx * TerrainGrid;
                _stopPosition[2] = zz * TerrainGrid;
                _stopPosition[1] = Position().Y();
                return;
            }
        }
    }

    Fail("No stop position");
}

const float DriverReactionTime = 1.0;

void ShipWithAI::Autopilot(AIUnit* unit, float& speedWanted, float& headChange, float& turnPredict)
{
    switch (_stopState)
    {
        case SSNone:
        {
            Vector3 from = Position() + Speed() * DriverReactionTime;
            FindStopPosition();
            unit->SetWantedPosition(_stopPosition, AIUnit::VehiclePlanned, true);
            _stopState = SSFindPath;
            break;
        }
        case SSFindPath:
            // strategic planning
            {
                unit->CreateStrategicPath(AI::LevelOperative);
                const IAIPathPlanner& planner = unit->GetPlanner();
                if (!planner.IsSearching())
                {
                    unit->CopyPath(planner);
                    _stopState = SSMove;
                }
            }
            break;
        case SSMove:
        {
            // check path position
            const Path& path = unit->GetPath();
            if (path.Size() >= 2)
            {
                Vector3 steerPos = SteerPoint(GetSteerAheadSimul(), GetSteerAheadPlan());
                Vector3Val steerPredict = SteerPoint(GetPredictTurnSimul(), GetPredictTurnPlan());

                float hcOffset = 0;

                float spdFactor = ModelSpeed()[2] * (1.0 / 15);
                saturate(spdFactor, 0, 1);

                Vector3 steerWant;
                if (spdFactor > 0)
                {
                    steerWant = PositionWorldToModel(steerPos);

                    if (steerWant.Z() > 0)
                    {
                        hcOffset = steerWant.X() * 0.02;
                        saturate(hcOffset, -0.25, +0.25);
                    }
                }

                steerPos += DirectionAside() * _avoidAside;

                steerWant = PositionWorldToModel(steerPos);
                headChange = atan2(steerWant.X(), steerWant.Z()) + hcOffset * spdFactor;

                Vector3Val steerPredictRel = PositionWorldToModel(steerPredict);
                turnPredict = atan2(steerPredictRel.X(), steerPredictRel.Z());

                if (_moveMode == VMMBackward)
                {
                    headChange = atan2(-steerWant.X(), -steerWant.Z());
                }
                else
                {
                    headChange = atan2(steerWant.X(), steerWant.Z()) + hcOffset * spdFactor;
                }

                EngineOn();
                //_moveMode=gotoNormal;
                float cost = path.CostAtPos(Position());
                speedWanted = path.SpeedAtCost(cost);

                Vector3Val pos = path.PosAtCost(cost, Position());

                float distPath2 = (Position() - pos).SquareSizeXZ();
                float distEnd2 = (Position() - path.End()).SquareSizeXZ();

                float precision = GetPrecision();
                float tholdDist2 = Square(floatMax(precision * 0.9, 1));
                if (Position().Distance2(pos) > tholdDist2)
                {
                    saturateMax(speedWanted, GetType()->GetMaxSpeedMs() * 0.25);
                }

                if (distEnd2 < Square(precision))
                {
                    // HERE IS DIFFERENCE FROM FORMATION PILOT
                    _stopState = SSStop;
                }
                else if (distPath2 > Square(GetPrecision() * 2))
                {
                    // HERE IS DIFFERENCE FROM FORMATION PILOT
                    _stopState = SSNone;
                    return;
                }
                else if (path.GetMaxIndex() < path.Size())
                {
                    int lastValidIndex = path.GetMaxIndex() - 1;
                    PoseidonAssert(lastValidIndex >= 1);
                    // check if we are in valid region
                    if (cost > path[lastValidIndex]._cost)
                    {
                        // HERE IS DIFFERENCE FROM FORMATION PILOT
                        _stopState = SSNone;
                        return;
                    }
                }
            }
            else
            {
                float finalDist2 = (_stopPosition - Position()).SquareSizeXZ();
                float prec = GetPrecision();
                if (finalDist2 < Square(prec))
                {
                    _stopState = SSStop;
                }
                // path maybe was not planned yet
                else if (path.GetSearchTime() < Glob.time - 5)
                {
                    // HERE IS DIFFERENCE FROM FORMATION PILOT
                    _stopState = SSNone;
                    return;
                }
                speedWanted = 0;
                headChange = 0;
            }

            // strategic target known
            float finalDist2 = (_stopPosition - Position()).SquareSizeXZ();
            float prec = GetPrecision();
            float maxSpeed = GetType()->GetMaxSpeedMs();
            if (finalDist2 < Square(prec * 3))
            {
                if (finalDist2 < Square(prec * 1))
                {
                    speedWanted = 0;
                }
                else
                {
                    float minSpd = maxSpeed * 0.25;
                    saturateMax(minSpd, 1);
                    saturate(speedWanted, -minSpd, +minSpd);
                }
            }

            AIUnit* commander = CommanderUnit();
            if (commander && commander->IsSubgroupLeader())
            {
                AIGroup* group = commander->GetGroup();
                if (!group->GetFlee())
                {
                    saturateMin(speedWanted, _limitSpeed); // move max. by given speed
                }
            }

            if (Glob.time < _avoidSpeedTime)
            {
                saturate(speedWanted, -_avoidSpeed, +_avoidSpeed);
            }
        }
        break;
        case SSStop:
        {
            Vector3Val speed = ModelSpeed();
            if (fabs(speed[2]) < 1)
            {
                UpdateStopTimeout();
                unit->SendAnswer(AI::StepCompleted);
                _stopState = SSNone;
            }
            speedWanted = 0;
            headChange = 0;
        }
        break;
    }
}

void ShipWithAI::AIPilot(AIUnit* unit, float deltaT)
{
    PoseidonAssert(unit);
    PoseidonAssert(unit->GetSubgroup());
    AIUnit* leader = unit->GetSubgroup()->Leader();
    bool isLeaderVehicle = leader && leader->GetVehicleIn() == this;

    Vector3Val speed = ModelSpeed();

    float headChange = 0;
    float speedWanted = 0;
    float turnPredict = 0;

    if (unit->GetState() == AIUnit::Stopping)
    {
        // special handling of stop state
        Autopilot(unit, speedWanted, headChange, turnPredict);
    }
    else
    {
        _stopState = SSNone;
        if (unit->GetState() == AIUnit::Stopped)
        {
            // special handling of stop state
            speedWanted = 0;
            headChange = 0;
        }
        else if (!isLeaderVehicle)
        {
            FormationPilot(speedWanted, headChange, turnPredict);
        }
        else
        { // subgroup leader -
            // if we are near the target we have to operate more precisely
            LeaderPilot(speedWanted, headChange, turnPredict);
        }
    }

#if DIAG_SPEED
    if (this == GWorld->CameraOn())
    {
        LOG_DEBUG(Physics, "Pilot {:.1f}", speedWanted * 3.6);
    }
#endif

    AvoidCollision(deltaT, speedWanted, headChange);

#if DIAG_SPEED
    if (this == GWorld->CameraOn())
    {
        LOG_DEBUG(Physics, "AvoidCollision {:.1f}", speedWanted * 3.6);
    }
#endif

    float curHeading = atan2(Direction()[0], Direction()[2]);
    float wantedHeading = curHeading + headChange;

    float estDirT = 2.0;
    const Matrix3& orientation = Orientation();

    Vector3Val angAcceleration = (_angVelocity - _lastAngVelocity) * (1 / deltaT);
    Vector3Val avgAngVelocity = _angVelocity + angAcceleration * 0.5 * estDirT;
    Matrix3Val derOrientation = avgAngVelocity.Tilda() * orientation;
    Matrix3Val estOrientation = orientation + derOrientation * estDirT;

    Vector3Val estDirection = estOrientation.Direction().Normalized();

    float estHeading = atan2(estDirection[0], estDirection[2]);

    headChange = AngleDifference(wantedHeading, estHeading);

    {
        float maxSpeed = GetType()->GetMaxSpeedMs();
        float limitSpeed = Interpolativ(fabs(turnPredict), H_PI / 16, H_PI / 4, maxSpeed, 3);
        float limitSpeedC = Interpolativ(fabs(headChange), H_PI / 16, H_PI / 4, maxSpeed, 0);
#if DIAG_SPEED
        if (this == GWorld->CameraOn())
        {
            LOG_DEBUG(Physics, "Turn limit {:.1f} ({:.3f}, turn {:.3f})", limitSpeed, headChange, turnPredict);
        }
#endif

        saturate(speedWanted, -limitSpeed, +limitSpeed);
        saturate(speedWanted, -limitSpeedC, +limitSpeedC);
    }

    if (fabs(speedWanted) > 0.5)
    {
        EngineOn();
    }

    Vector3 relAccel = DirectionWorldToModel(_acceleration);
    float changeAccel = (speedWanted - speed.Z()) * (1 / 0.5) - relAccel.Z();
    // some thrust is needed to keep speed
    float isSlow = 1 - fabs(speed.Z()) * (1.0 / 17);
    saturate(isSlow, 0.2, 1);

    changeAccel *= isSlow;
    float thrustOld = (_thrustL + _thrustR) * 0.5f;
    float thrust = thrustOld + changeAccel * 0.33;
    Limit(thrust, -1, 1);

    const float rotCoef = 10;

    float rotOld = _thrustR - _thrustL;
    float rotNew = rotOld + headChange * rotCoef;
    _thrustLWanted = thrust - rotNew;
    _thrustRWanted = thrust + rotNew;
    Limit(_thrustLWanted, -0.5, 1);
    Limit(_thrustRWanted, -0.5, 1);

#if DIAG_SPEED
    if (this == GWorld->CameraOn())
    {
        LOG_DEBUG(Physics, "Thrust {:.1f} L {:.1f} R {:.1f}", thrust, _thrustLWanted, _thrustRWanted);
    }
#endif

    if (fabs(headChange) < 0.2 && fabs(speedWanted) < 0.5)
    {
        if (fabs(speed[2]) < 0.5)
        {
            _thrustLWanted = _thrustRWanted = 0;
        }
        _pilotBrake = true;
    }
    else if (fabs(speed[2]) < 5 && fabs(speedWanted) < 0.5 && fabs(headChange) < 0.5)
    {
        _pilotBrake = true;
    }
    else
    {
        _pilotBrake = false;
    }
}

float Ship::GetAimed(int weapon, Target* target) const
{
    // base::GetAimed is able to handle bullets, shells and guided missiles
    return base::GetAimed(weapon, target);
}

void ShipWithAI::AIGunner(AIUnit* unit, float deltaT)
{
    base::AIGunner(unit, deltaT);
}

float ShipWithAI::FireInRange(int weapon, float& timeToAim, const Target& target) const
{
    timeToAim = 0;
    Vector3 relDir = PositionWorldToModel(target.position);
    return FireAngleInRange(weapon, relDir);
}

void ShipWithAI::Simulate(float deltaT, SimulationImportance prec)
{
    // if dammaged or upside down, tank is dead
    _isUpsideDown = DirectionUp().Y() < 0.3;
    _isDead = IsDammageDestroyed();

    SimulateUnits(deltaT);

    base::Simulate(deltaT, prec);
}

ShipWithAI::ShipWithAI(VehicleType* name, Person* driver) : Ship(name, driver), _stopPosition(VZero)
{
    _stopState = SSNone;
}

ShipWithAI::~ShipWithAI() = default;

bool Ship::FireWeapon(int weapon, TargetType* target)
{
    if (GetNetworkManager().IsControlsPaused())
    {
        return false;
    }
    if (weapon >= NMagazineSlots())
    {
        return false;
    }
    if (!GetWeaponLoaded(weapon))
    {
        return false;
    }
    if (!IsFireEnabled())
    {
        return false;
    }

    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode || !mode->_ammo)
    {
        return false;
    }
    bool fired = false;
    switch (mode->_ammo->_simulation)
    {
        case AmmoShotBullet:
        {
            Matrix4Val shootTrans = GunTurretTransform();
            fired =
                FireMGun(weapon, shootTrans.FastTransform(Type()->_gunPos), shootTrans.Rotate(Type()->_gunDir), target);
        }
        break;
        case AmmoNone:
            break;
        default:
            Fail("Unknown ammo used.");
            break;
    }
    if (fired)
    {
        VehicleWithAI::FireWeapon(weapon, target);
        return true;
    }
    return false;
}

void Ship::FireWeaponEffects(int weapon, const Magazine* magazine, EntityAI* target)
{
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return;
    }

    const MagazineSlot& slot = GetMagazineSlot(weapon);
    if (!magazine || slot._magazine != magazine)
    {
        return;
    }

    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode)
    {
        return;
    }
    if (!mode->_ammo)
    {
        return;
    }

    if (EnableVisualEffects(SimulateVisibleNear))
    {
        switch (mode->_ammo->_simulation)
        {
            case AmmoShotBullet:
                _mGunClouds.Start(0.1);
                _mGunFire.Start(0.1, 0.4, true);
                _mGunFireFrames = 1;
                _mGunFireTime = Glob.uiTime;
                int newPhase;
                while ((newPhase = toIntFloor(GRandGen.RandomValue() * 3)) == _mGunFirePhase)
                {
                    ;
                }
                _mGunFirePhase = newPhase;
                break;
            case AmmoNone:
                break;
        }
    }

    base::FireWeaponEffects(weapon, magazine, target);
}

bool Ship::AimWeapon(int weapon, Vector3Par direction)
{
    if (weapon < 0)
    {
        if (NMagazineSlots() <= 0)
        {
            return false;
        }
        weapon = 0;
    }
    else if (weapon >= NMagazineSlots())
    {
        return false;
    }
    SelectWeapon(weapon);
    Vector3 relDir(VMultiply, DirWorldToModel(), direction);
    if (_turret.Aim(Type()->_turret, relDir))
    {
        CancelStop();
    }
    return true;
}

bool Ship::AimWeapon(int weapon, Target* target)
{
    if (weapon < 0)
    {
        if (NMagazineSlots() <= 0)
        {
            return false;
        }
        weapon = 0;
    }
    _fire.SetTarget(CommanderUnit(), target);
    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    const MagazineType* aInfo = magazine ? magazine->_type : nullptr;
    Vector3 weaponPos = Type()->_gunPos;
    Vector3 tgtPos = target->AimingPosition();
    // predict his and my movement
    float dist2 = tgtPos.Distance2(Position());
    float time2 = 0;
    if (aInfo)
    {
        time2 = dist2 * Square(aInfo->_invInitSpeed * 1.2);
    }

    float time = sqrt(time2);
    const float minPredTime = 0.25;
    float predTime = floatMax(time + 0.1, minPredTime);
    Vector3 myPos = PositionModelToWorld(weaponPos);
    myPos += Speed() * minPredTime;
    float fall = 0.5 * G_CONST * time2;
    // calculate balistics
    tgtPos[1] += fall; // consider balistics
    if (aInfo)
    {
        Vector3 speedEst = target->speed;
        const float maxSpeedEst = aInfo->_maxLeadSpeed;
        if (speedEst.SquareSize() > Square(maxSpeedEst))
        {
            speedEst = speedEst.Normalized() * maxSpeedEst;
        }
        tgtPos += speedEst * predTime;
    }
    return AimWeapon(weapon, tgtPos - myPos);
}

Vector3 Ship::GetWeaponDirection(int weapon) const
{
    Vector3 dir = Type()->_gunDir;
    return Transform().Rotate(GunTurretTransform().Rotate(dir));
}

Vector3 Ship::GetWeaponCenter(int weapon) const
{
    return _turret.GetCenter(Type()->_turret);
}

float ShipWithAI::GetFieldCost(const GeographyInfo& info) const
{
    return 1;
}

float ShipWithAI::GetCost(const GeographyInfo& geogr) const
{
    float cost = Type()->GetMinCost(); // basic speed is 13 m/s
    // avoid any water
    if (geogr.u.waterDepth < 3)
    {
        if (geogr.u.waterDepth < 2)
        {
            return 1e30;
        }
        cost *= 4; // near shore - be carefull
    }
    // penalty for objects
    cost *= 1 + geogr.u.howManyObjects * 2;
    return cost;
}

float ShipWithAI::GetCostTurn(int difDir) const
{ // in sec
    if (difDir == 0)
    {
        return 0;
    }
    float aDir = fabs(difDir);
    float cost = aDir * 10 + aDir * aDir * 0.5;
    if (difDir < 0)
    {
        return cost * 0.8;
    }
    return cost;
}

void Ship::ResetStatus()
{
    base::ResetStatus();
    _sink = 0;
}

LSError Ship::Serialize(ParamArchive& ar)
{
    SERIAL_BASE
    if (!IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        SERIAL_BITBOOL(pilotBrake, false)
        SERIAL_BITBOOL(targetOutOfAim, false)
        PARAM_CHECK(_turret.Serialize(ar))
        SERIAL_DEF(thrustL, 0)
        SERIAL_DEF(thrustLWanted, 0)
        SERIAL_DEF(thrustR, 0)
        SERIAL_DEF(thrustRWanted, 0)
        SERIAL_DEF(sink, 0)
    }
    return LSOK;
}

template <>
const EnumName* Foundation::GetEnumNames(ShipWithAI::StopState dummy)
{
    static const EnumName StopStateNames[] = {
        EnumName(ShipWithAI::SSNone, "NONE"), EnumName(ShipWithAI::SSFindPath, "FIND PATH"),
        EnumName(ShipWithAI::SSMove, "MOVE"), EnumName(ShipWithAI::SSStop, "STOP"), EnumName()};
    return StopStateNames;
}

LSError ShipWithAI::Serialize(ParamArchive& ar)
{
    SERIAL_BASE
    if (!IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        SERIAL_DEF(stopPosition, VZero)
        SERIAL_ENUM(stopState, SSNone)
    }
    return LSOK;
}

NetworkMessageType ShipWithAI::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            return NMTUpdateShip;
        case NMCUpdatePosition:
            return NMTUpdatePositionShip;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesUpdateShip : public IndicesUpdateTransport
{
    typedef IndicesUpdateTransport base;

  public:
    int pilotBrake;
    int targetOutOfAim;
    int thrustLWanted;
    int thrustRWanted;
    int stopPosition;
    int stopState;
    int sink;

    IndicesUpdateShip();
    NetworkMessageIndices* Clone() const override { return new IndicesUpdateShip; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesUpdateShip::IndicesUpdateShip()
{
    pilotBrake = -1;
    targetOutOfAim = -1;
    thrustLWanted = -1;
    thrustRWanted = -1;
    stopPosition = -1;
    stopState = -1;
    sink = -1;
}

void IndicesUpdateShip::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(pilotBrake)
    SCAN(targetOutOfAim)
    SCAN(thrustLWanted)
    SCAN(thrustRWanted)
    SCAN(stopPosition)
    SCAN(stopState)
    SCAN(sink)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdateShip()
{
    using namespace Poseidon;
    return new IndicesUpdateShip();
}
namespace Poseidon
{

class IndicesUpdatePositionShip : public IndicesUpdatePositionVehicle
{
    typedef IndicesUpdatePositionVehicle base;

  public:
    int turret;

    IndicesUpdatePositionShip();
    NetworkMessageIndices* Clone() const override { return new IndicesUpdatePositionShip; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesUpdatePositionShip::IndicesUpdatePositionShip()
{
    turret = -1;
}

void IndicesUpdatePositionShip::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);
    SCAN(turret)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdatePositionShip()
{
    using namespace Poseidon;
    return new IndicesUpdatePositionShip();
}
namespace Poseidon
{

NetworkMessageFormat& ShipWithAI::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            base::CreateFormat(cls, format);
            format.Add("pilotBrake", NDTBool, NCTNone, DEFVALUE(bool, false),
                       DOC_MSG("State of brake, wanted by player"));
            format.Add("targetOutOfAim", NDTBool, NCTNone, DEFVALUE(bool, false), DOC_MSG("Target is out of aim"));
            format.Add("thrustLWanted", NDTFloat, NCTFloatM1ToP1, DEFVALUE(float, 0),
                       DOC_MSG("Wanted thrust of left engine"));
            format.Add("thrustRWanted", NDTFloat, NCTFloatM1ToP1, DEFVALUE(float, 0),
                       DOC_MSG("Wanted thrust of right engine"));
            format.Add("stopPosition", NDTVector, NCTNone, DEFVALUE(Vector3, VZero), DOC_MSG("Anchor position"));
            format.Add("stopState", NDTInteger, NCTSmallUnsigned, DEFVALUE(int, SSNone), DOC_MSG("Anchor state"));
            format.Add("sink", NDTFloat, NCTNone, DEFVALUE(float, 0), DOC_MSG("Ship is sinked"), ET_ABS_DIF,
                       ERR_COEF_VALUE_MAJOR);
            break;
        case NMCUpdatePosition:
            base::CreateFormat(cls, format);
            format.Add("turret", NDTObject, NCTNone, DEFVALUE_MSG(NMTUpdateTurret), DOC_MSG("Turret object"),
                       ET_ABS_DIF, 1);
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError ShipWithAI::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
            TMCHECK(base::TransferMsg(ctx))
            {
                PoseidonAssert(dynamic_cast<const IndicesUpdateShip*>(ctx.GetIndices()))
                    const IndicesUpdateShip* indices = static_cast<const IndicesUpdateShip*>(ctx.GetIndices());

                ITRANSF_BITBOOL(pilotBrake)
                ITRANSF_BITBOOL(targetOutOfAim)
                ITRANSF(thrustLWanted)
                ITRANSF(thrustRWanted)
                ITRANSF(stopPosition)
                ITRANSF_ENUM(stopState)
                ITRANSF(sink)
            }
            break;
        case NMCUpdatePosition:
        {
            PoseidonAssert(dynamic_cast<const IndicesUpdatePositionShip*>(ctx.GetIndices()))
                const IndicesUpdatePositionShip* indices =
                    static_cast<const IndicesUpdatePositionShip*>(ctx.GetIndices());

            Matrix3 oldTrans = Orientation();
            // MP: a copy's first update places it (it was made facing north): no stabilisation
            // over that jump; the hull's real movement is stabilised BEFORE the owner's turret
            // angles, which are relative to the new hull (VBS1 Remastered 4e4ca8c)
            const bool legacyTurret = NetLegacyTurrets();
            const bool placement = !ctx.IsSending() && NetAwaitingPlacement() && !legacyTurret;
            TMCHECK(base::TransferMsg(ctx))
            if (!legacyTurret && !ctx.IsSending() && !placement)
                _turret.Stabilize(this, Type()->_turret, oldTrans, Orientation());
            if (ctx.IsSending() || !(GunnerUnit() && GunnerUnit()->GetPerson()->IsLocal()))
                TMCHECK(ctx.IdxTransferObject(indices->turret, _turret))
            if (legacyTurret)
                _turret.Stabilize(this, Type()->_turret, oldTrans, Orientation());
        }
        break;
        default:
            return base::TransferMsg(ctx);
    }
    return TMOK;
}

float ShipWithAI::CalculateError(NetworkMessageContext& ctx)
{
    float error = 0;
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
            error += base::CalculateError(ctx);
            {
            }
            break;
        case NMCUpdatePosition:
        {
            error += base::CalculateError(ctx);

            PoseidonAssert(dynamic_cast<const IndicesUpdatePositionShip*>(ctx.GetIndices()))
                const IndicesUpdatePositionShip* indices =
                    static_cast<const IndicesUpdatePositionShip*>(ctx.GetIndices());

            int index = indices->turret;
            if (index >= 0)
            {
                NetworkMessageFormatBase* format = const_cast<NetworkMessageFormatBase*>(ctx.GetFormat());
                NetworkMessageFormatItem& item = format->GetItem(index);
                CHECK_ASSIGN(typeVal, item.defValue, const RefNetworkDataTyped<int>);
                int type = typeVal.GetVal();
                NetworkMessageFormatBase* subformat = ctx.GetComponent()->GetFormat((NetworkMessageType)type);
                if (subformat)
                {
                    const RefNetworkData& val = ctx.GetMessage()->values[index];
                    CHECK_ASSIGN(msgVal, val, const RefNetworkDataTyped<NetworkMessage>);
                    NetworkMessage& submsg = msgVal.GetVal();
                    NetworkMessageContext subctx(&submsg, subformat, ctx);
                    error += _turret.CalculateError(subctx);
                }
            }
        }
        break;
        default:
            error += base::CalculateError(ctx);
            break;
    }
    return error;
}

} // namespace Poseidon
