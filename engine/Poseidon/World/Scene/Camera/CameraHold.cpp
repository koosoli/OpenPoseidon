
#include <Poseidon/World/Scene/Camera/CamRecord.hpp> // (from Open Malprave: the camera recorder)
#include <Poseidon/World/Scene/Camera/CameraHold.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Serialization/ParamArchive.hpp>
#include <Poseidon/Core/Global.hpp>
#include <stdio.h>
#include <string.h>
#include <cmath>
#include <cstdlib>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/platform.hpp>

#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Terrain/EarthStreamingMode.hpp>
#include <Poseidon/World/Terrain/EarthFreeFlight.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <SDL3/SDL_scancode.h>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <sys/types.h>
#include <sys/timeb.h>
#include <time.h>

namespace Poseidon
{
using namespace Foundation;

DEFINE_CASTING(CameraHolder)

CameraHolder::CameraHolder(LODShapeWithShadow* shape, const VehicleNonAIType* type, int id)
    : base(shape, type, id), _manual(false), _camPos(VZero), _camFov(0.7), _camFovMin(1.5), _camFovMax(0.07),
      _camDive(0), _camBank(0), _camHeading(0)
{
}
CameraHolder::~CameraHolder() = default;

void CameraHolder::Command(RString mode)
{
    // camera dependend special command
    if (!strcmpi(mode, "manual on"))
    {
        SetManual(true);
    }
    else if (!strcmpi(mode, "manual off"))
    {
        SetManual(false);
    }
}

Vector3 CameraTarget::GetPos() const
{
    if (_target)
    {
        return _target->CameraPosition();
    }
    else if (_pos.SquareSize() > 0.5)
    {
        return _pos;
    }
    else
    {
        return VZero;
    }
}

Vector3 CameraTarget::PositionAbsToRel(Vector3Val pos) const
{
    if (!_target)
    {
        return pos - _pos;
    }
    Matrix4 toAbs = _target->ModelToWorld();
    toAbs.SetDirectionAndUp(toAbs.Direction(), VUp);
    // make direction up pointing up
    return toAbs.InverseScaled().FastTransform(pos);
}

Vector3 CameraTarget::PositionRelToAbs(Vector3Val pos) const
{
    if (!_target)
    {
        return pos + _pos;
    }

    Matrix4 toAbs = _target->ModelToWorld();
    toAbs.SetDirectionAndUp(toAbs.Direction(), VUp);
    // make direction up pointing up
    return toAbs.FastTransform(pos);
}

LSError CameraTarget::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(ar.SerializeRef("target", _target, 1))
    PARAM_CHECK(ar.Serialize("pos", _pos, 1, VZero))
    return LSOK;
}

LSError CameraHolder::Serialize(ParamArchive& ar)
{
    PARAM_CHECK(base::Serialize(ar))
    PARAM_CHECK(_camTgt.Serialize(ar))
    PARAM_CHECK(ar.Serialize("camPos", _camPos, 1, VZero))
    PARAM_CHECK(ar.Serialize("camFov", _camFov, 1, 0))
    PARAM_CHECK(ar.Serialize("camFovMin", _camFovMin, 1, 0))
    PARAM_CHECK(ar.Serialize("camFovMax", _camFovMax, 1, 0))
    PARAM_CHECK(ar.Serialize("camDive", _camDive, 1, 0))
    PARAM_CHECK(ar.Serialize("camBank", _camBank, 1, 0))
    PARAM_CHECK(ar.Serialize("camHeading", _camHeading, 1, 0))
    PARAM_CHECK(ar.Serialize("manual", _manual, 1, false))
    return LSOK;
}

CameraVehicle::CameraVehicle()
    : base(nullptr, VehicleTypes.New("Camera"), -1), _inertia(false), // manual camera simulation
      _crossHairs(true), _altitudeSpeedScaling(false), _reportedWorldBounds(false), _mouseLookRequiresRightButton(false)
{
    // set all target properties to invalid values
    _movePos = VZero;
    _minFovT = _maxFovT = -1;
    // set all times to infinite future
    _movePosTime = TIME_MAX;
    _minMaxFovTime = TIME_MAX;
    _targetTime = TIME_MAX;
    _oldTargetTime = TIME_MAX;

    // all commited
    _timeCommitted = TIME_MIN;
    // set all actual properties to default values
    _minFov = 0.7, _maxFov = 0.7;
    _lastFov = 0.7;
    _lastTgtPos = VZero;
}

CameraVehicle::~CameraVehicle() = default;

// camera effect parameters
void CameraVehicle::DrawCameraCockpit()
{
    if (!_manual)
    {
        return; // nothing to draw
    }
    if (!_crossHairs)
    {
        return;
    }

    // check if we are drawing from inside
    // assume yes - we are manual

    {
        // draw circle around locked target
        Color lockColor(1, 1, 0, 1);
        Vector3 lockPos = _target._pos;
        if (_target._target)
        {
            lockColor = Color(1, 0, 0, 1);
            lockPos = _target._target->CameraPosition();
        }
        float ls2 = lockPos.SquareSize();
        if (ls2 > 0.5f && ls2 < 1e9f)
        {
            PackedColor color = PackedColor(lockColor);
            float w = GEngine->Width();
            float h = GEngine->Height();

            const Camera& camera = *GScene->GetCamera();
            Matrix4Val camInvTransform = camera.GetInvTransform();

            Point3 pos = camInvTransform.FastTransform(lockPos);
            if (pos.Z() >= 0)
            {
                float invZ = 1.0f / pos.Z();
                float cx = pos.X() * invZ * camera.InvLeft();
                float cy = -pos.Y() * invZ * camera.InvTop();

                float wScreen = toInt(w * 0.05f);
                float hScreen = toInt(h * (0.05f * 4 / 3));
                float xScreen = w * cx * 0.5f + w * 0.5f - wScreen * 0.5f;
                float yScreen = h * cy * 0.5f + h * 0.5f - hScreen * 0.5f;
                Texture* texture = GScene->Preloaded(CursorTarget);
                MipInfo mip = GLOB_ENGINE->TextBank()->UseMipmap(texture, 0, 0);
                GLOB_ENGINE->Draw2D(mip, PackedBlack, Rect2DAbs(xScreen + 1, yScreen + 1, wScreen, hScreen));
                GLOB_ENGINE->Draw2D(mip, color, Rect2DAbs(xScreen, yScreen, wScreen, hScreen));
            }
        }
    }
    {
        // draw 2D cursor in screen center
        float w = GEngine->Width();
        float h = GEngine->Height();

        float wScreen = toInt(w * 0.05f);
        float hScreen = toInt(h * (0.05f * 4 / 3));
        float xScreen = toInt(w * 0.5f) - wScreen * 0.5f;
        float yScreen = toInt(h * 0.5f) - hScreen * 0.5f;
        Texture* texture = GScene->Preloaded(CursorAim);
        MipInfo mip = GLOB_ENGINE->TextBank()->UseMipmap(texture, 0, 0);
        PackedColor color = PackedWhite;
        GLOB_ENGINE->Draw2D(mip, PackedBlack, Rect2DAbs(xScreen + 1, yScreen + 1, wScreen, hScreen));
        GLOB_ENGINE->Draw2D(mip, color, Rect2DAbs(xScreen, yScreen, wScreen, hScreen));
    }
}

void CameraVehicle::StartFrame() {}

Vector3 CameraVehicle::GetTarget() const
{
    if (GetManual())
    {
        return _target.GetPos();
    }
    Vector3 nTgt = _target.GetPos();
    Vector3 oTgt = _oldTarget.GetPos();
    if (oTgt.SquareSize() < 0.5)
    {
        return nTgt;
    }
    if (nTgt.SquareSize() < 0.5)
    {
        return oTgt;
    }
    // both targets - interpolate
    if (Glob.time >= _targetTime)
    {
        return nTgt;
    }
    Vector3 oRel = oTgt - Position();
    Vector3 nRel = nTgt - Position();
    Vector3 oDir = oRel.Normalized();
    Vector3 nDir = nRel.Normalized();
    float oDist = oDir * oRel;
    float nDist = nDir * nRel;

    float ipol = 1;
    if (_targetTime > _oldTargetTime)
    {
        ipol = (Glob.time - _oldTargetTime) / (_targetTime - _oldTargetTime);
    }
    saturate(ipol, 0, 1);
    // total time
    // interpolate distance and direction separately
    Vector3 iDir = nDir * ipol + oDir * (1 - ipol);
    float iDist = nDist * ipol + oDist * (1 - ipol);
    return iDir * iDist + Position();
}

float CameraVehicle::CamEffectFOV() const
{
    // transition between old and new target

    Vector3 tPos = GetTarget();

    if (tPos.SquareSize() >= 0.5)
    {
        _lastTgtPos = tPos;
    }

    // calculate FOV based on target
    if (_lastTgtPos.SquareSize() > 0.5)
    {
        Vector3 norm = _lastTgtPos - Position();
        Vector3 dir = norm.Normalized();

        // Earth free-flight levels against the physical radial up at the camera, not the frame's
        // world-up (wrong away from the origin on a curved Earth) and not its own previous up:
        // re-using its own up let every look-around while pitched, and every rebase, leave a little
        // roll that nothing removed, so the horizon drifted tilted. Straight up/down keeps its own up.
        Vector3 up = VUp;
        if (GetManual() && _altitudeSpeedScaling && EarthStreaming::Enabled())
        {
            const auto radial = EarthStreaming::FlightUpNear({Position()[0], Position()[1], Position()[2]});
            up = Vector3(float(radial.x), float(radial.y), float(radial.z));
            if (std::abs(dir.DotProduct(up)) > 0.999f)
                up = Orientation().DirectionUp();
        }
        const_cast<CameraVehicle*>(this)->SetDirectionAndUp(dir, up);

        float invDist = (_lastTgtPos - Position()).InvSize();
        float fov = invDist * 10;
        saturate(fov, _minFov, _maxFov);
        _lastFov = fov;
    }
    return _lastFov;
}

// Whole world: free flight between the Earth and the moon (EarthMoonFrame.hpp). Near the moon the world
// switches to a moon tangent frame -- in the Earth frame the moon is ~3.8e8 m out, where a float steps
// 32 m and the camera shook -- and across the moon it re-centres as the Earth frame does across the
// Earth. Returns true when `position` (and this camera's orientation and speed) moved to a new frame.
bool CameraVehicle::ReframeEarthMoon(Vector3& position, const EarthStreaming::Location& earthLocation)
{
    using namespace EarthStreaming;
    const auto sky = Celestial().Sky();
    D3 moon;
    if (!sky.valid || !MoonCentreEcef(sky, moon)) return false;
    Basis from;
    if (!WorldBasis(earthLocation.latitude, earthLocation.longitude, from)) return false;
    const D3 camera = ToEcef(from, position[0], position[1], position[2]);
    const double earthAltitude = Length(camera) - Earth::Radius;
    const double moonAltitude = Length(camera - moon) - MoonRadius;
    const bool inMoon = MoonFrameActive();
    Basis to;
    bool earthTarget = false;
    double latitude = 0, longitude = 0;
    if (!inMoon && moonAltitude < earthAltitude)
    {
        SelenographicOf(MoonFixedAxes(moon), camera - moon, latitude, longitude);
        to = MoonBasis(moon, latitude, longitude);
    }
    else if (inMoon && earthAltitude < moonAltitude)
    {
        const D3 up = Normalize(camera);
        latitude = std::asin(std::clamp(up.z, -1.0, 1.0)) * 180.0 / Earth::Pi;
        longitude = std::atan2(up.y, up.x) * 180.0 / Earth::Pi;
        if (!ValidateFlightLocation(latitude, longitude, earthAltitude)) return false;
        to = EarthBasis(latitude, longitude);
        earthTarget = true;
    }
    else if (inMoon)
    {
        const double dx = double(position[0]) - Earth::Anchor, dz = double(position[2]) - Earth::Anchor;
        const double recenter = Earth::RecenterDistance(std::max(double(position[1]), 0.0));
        if (dx * dx + dz * dz <= recenter * recenter) return false;
        SelenographicOf(MoonFixedAxes(moon), camera - moon, latitude, longitude);
        to = MoonBasis(moon, latitude, longitude);
    }
    else
        return false;
    const auto direction = [&](Vector3Val v) {
        const D3 d = DirToWorld(to, DirToEcef(from, {v[0], v[1], v[2]}));
        return Vector3(float(d.x), float(d.y), float(d.z));
    };
    const auto point = [&](Vector3Val v) {
        const D3 d = ToWorld(to, ToEcef(from, v[0], v[1], v[2]));
        return Vector3(float(d.x), float(d.y), float(d.z));
    };
    // Someone standing on the moon goes with a re-centre across it; switching between the bodies, the
    // player is carried along in local coordinates as the Earth frame always did.
    Person* player = GWorld ? GWorld->PlayerOn() : nullptr;
    const bool carryPlayer = inMoon && !earthTarget && player && player != static_cast<Object*>(this);
    // Arriving at the moon, the player left standing on the Earth keeps his local coordinates as on any
    // rebase; there he would drop from his Earth terrain height. Stand him on the moon's surface instead.
    const bool landPlayer = !inMoon && !earthTarget && player && player != static_cast<Object*>(this);
    const Vector3 playerPos = carryPlayer ? point(player->Position()) : Vector3();
    Matrix3 playerOrient;
    if (carryPlayer)
        playerOrient.SetDirectionAndUp(direction(player->Direction()), direction(player->DirectionUp()));
    Matrix3 orient;
    orient.SetDirectionAndUp(direction(Direction()), direction(Orientation().DirectionUp()));
    const Vector3 speed = direction(_speed);
    const Vector3 moved = point(position);
    if (earthTarget)
    {
        if (!Locations().Rebase(earthLocation.revision, latitude, longitude, earthAltitude)) return false;
        Celestial().LeaveMoon();
    }
    else
        Celestial().EnterMoon(latitude, longitude);
    SetOrientation(orient);
    _speed = speed;
    position = moved;
    if (carryPlayer)
    {
        player->SetOrientation(playerOrient);
        player->Move(playerPos);
    }
    if (landPlayer)
    {
        Vector3 standing = player->Position();
        if (const auto ground = QueryGround(standing.X(), standing.Z()))
            standing[1] = ground->height;
        player->Move(standing);
        player->SetSpeed(VZero);
    }
    // Same frame for sun, moon and camera (see the Earth rebase in Simulate).
    if (GScene && GScene->MainLight()) GScene->MainLight()->Recalculate(GWorld);
    LOG_INFO(Graphics, "Free flight frame: {} at [{:.4f},{:.4f}], camera at {:.0f} m",
             earthTarget ? "Earth" : (inMoon ? "moon re-centred" : "moon"), latitude, longitude, position[1]);
    return true;
}

void ClipboardSaveText(QOStream& stream);

void CameraVehicle::ResetTargets()
{
    Vector3 tPos = Position() + Direction() * 1e5; // virtual infinity
    _target = tPos;
    _oldTarget = nullptr;
    _lastTgtPos = _target._pos;
}

namespace
{
// Free-fly feathering: the manual camera eases its flight speed and its pan/tilt rate toward what the keys and
// the mouse ask, exponentially over these time constants (s), so a screen recording pans without the jerks of
// raw per-frame mouse deltas (owner, 2026-10-22: "just so that if i do screenrecording it looks a bit more
// professional"). The rate is smoothed, not the angle, so a mouse sweep still turns exactly as far.
// POSEIDON_FREEFLY_SMOOTH=0: the raw response. The harness drift and yaw (top of Simulate) never pass through it.
constexpr float FreeFlyMoveTime = 0.1f;
constexpr float FreeFlyLookTime = 0.06f;

bool FreeFlySmooth()
{
    static const bool on = [] {
        const char* value = std::getenv("POSEIDON_FREEFLY_SMOOTH");
        return !(value && value[0] == '0');
    }();
    return on;
}

// one step of an exponential follow over time constant tau, whatever the step length
float FreeFlyFollow(float deltaT, float tau)
{
    return 1.0f - std::exp(-deltaT / tau);
}
} // namespace

void CameraVehicle::Simulate(float deltaT, SimulationImportance prec)
{
    if (_attach)
    {
        // camAttach: the object's heading frame, its up kept up
        Matrix4 frame = _attach->ModelToWorld();
        if (std::abs(frame.Direction().Y()) < 0.99f)
            frame.SetDirectionAndUp(frame.Direction(), VUp);
        Move(frame.FastTransform(_attachRel));
        _movePos = VZero;
        // the speed of what it follows: REN-INTERP-001 draws the camera between ticks only while each tick's move is
        // within what its speed allows (Object::RenderTransform), and with no speed a camera on a plane moving 2 m a
        // tick snapped from tick to tick -- judder, where the plane itself was drawn smoothly
        _speed = _attach->ObjectSpeed();
        _target = frame.FastTransform(_attachAim);
        _oldTarget = nullptr;
        _lastTgtPos = _target._pos;
    }
    if (_harnessDrift.SquareSize() > 0.0f)
        Move(Position() + _harnessDrift * deltaT);
    if (_harnessYawRate != 0.0f)
    {
        // Rotate the look target about the camera's vertical; the direction follows it.
        const Vector3 rel = GetTarget() - Position();
        const float a = _harnessYawRate * deltaT, c = std::cos(a), s = std::sin(a);
        const Vector3 turned(rel.X() * c - rel.Z() * s, rel.Y(), rel.X() * s + rel.Z() * c);
        _target = Position() + turned;
        _oldTarget = nullptr;
        _lastTgtPos = _target._pos;
    }
    if (!GetManual())
    {
        if (_movePos.SquareSize() > 0.5)
        {
            if (Glob.time >= _movePosTime)
            {
                Move(_movePos);
                _speed = VZero;
                // TW-WATER W5c: arrived. Forget the target so a later setPos / setPosASL on the
                // camera is not snapped back to it every frame until the next camCommit.
                _movePos = VZero;
            }
            else
            {
                // smooth interpolation
                // control speed so that you are in position in time
                Vector3 offset = _movePos - Position();
                _speed = offset * (1 / (_movePosTime - Glob.time));

                Move(Position() + _speed * deltaT);
            }
        }
        if (_minFovT >= 0)
        {
            // interpolate minFov
            if (Glob.time < _minMaxFovTime)
            {
                float invTime = deltaT / (_minMaxFovTime - Glob.time);
                _minFov += (_minFovT - _minFov) * invTime;
                _maxFov += (_maxFovT - _maxFov) * invTime;
            }
            else
            {
                _minFov = _minFovT;
                _maxFov = _maxFovT;
            }
        }
    }
    else
    {
        if (_target.GetPos().SquareSize() < 0.5)
        {
            ResetTargets();
        }

        auto& input = InputSubsystem::Instance();
        // Manual cameras run in real time so they remain usable during time
        // acceleration. A paused or nearly-paused simulation must not turn
        // this conversion into an unbounded movement step.
        const float acceleratedTime = GWorld->GetAcceleratedTime();
        if (acceleratedTime > 0.01f)
        {
            deltaT /= acceleratedTime;
        }
        // manual controls
        // use basic controls to control movement

        float forward = (input.GetMoveForward() * 4 + input.GetMoveFastForward() * 16 + input.GetMoveBack() * -4);

        float aside =
            ((input.GetMoveRight() - input.GetMoveLeft()) * 16 + (input.GetTurnRight() - input.GetTurnLeft()) * 4);
        float up = (input.GetMoveUp() - input.GetMoveDown()) * 4;

        const float ZoomSpeed = 4;

        float expChange = input.GetKeyValue(SDL_SCANCODE_KP_MINUS) - input.GetKeyValue(SDL_SCANCODE_KP_PLUS);
        float change = pow(ZoomSpeed, expChange * deltaT);
        _lastFov *= change;
        saturate(_lastFov, 0.01, 2.0);
        _minFov = _maxFov = _lastFov; // force manual FOV

        // turn to follow camera direction
        // (i.e follow weapon)

        Matrix3 speedOrient;
        speedOrient.SetUpAndDirection(VUp, Direction());

        const bool earth = EarthStreaming::Enabled();
        const auto earthLocation = earth ? EarthStreaming::GetLocation() : EarthStreaming::Location{};
        const auto earthGround = earth ? EarthStreaming::Locations().Ground() : nullptr;
        const EarthStreaming::FlightPoint earthPrevious{Position()[0], Position()[1], Position()[2]};
        const bool moonFrame = earth && EarthStreaming::MoonFrameActive();
        float speedScale = 1.0f;
        if (_altitudeSpeedScaling)
        {
            // The curve steepens with altitude: precise placement close to the
            // ground, then rapidly increasing travel speed high above the map.
            const float altitude = earth ? 0.0f :
                fmax(Position()[1] - GLandscape->SurfaceYAboveWater(Position()[0],Position()[2]),0.0f);
            speedScale = earth ? EarthStreaming::FlightSpeedScale(earthPrevious, earthGround.get(), earthLocation.revision) :
                fmin(1.0f + altitude * 0.03f + altitude * altitude * 0.00002f, 64.0f);
            if (earth)
            {
                // Slow down approaching the moon as well as the Earth (EarthFreeFlight.hpp). In the moon
                // frame the Earth's resident ground means nothing; its clearance is the true altitude.
                if (moonFrame)
                    speedScale = float(EarthStreaming::ClearanceSpeedScale(EarthStreaming::EarthAltitude(earthPrevious)));
                speedScale = fmin(speedScale, float(EarthStreaming::ClearanceSpeedScale(EarthStreaming::MoonClearance(earthPrevious))));
            }

            // Shift is an absolute two-times multiplier for Zeus flight: it
            // accelerates sideways, vertical, and forward movement equally.
            if (input.IsKeyDown(SDL_SCANCODE_LSHIFT) || input.IsKeyDown(SDL_SCANCODE_RSHIFT))
            {
                speedScale *= 2.0f;
            }
        }

        Vector3 speedWanted = speedOrient * Vector3(aside, up, forward) * speedScale;
        if (earth)
        {
            // Ordinary Zeus flight keeps W/S parallel to the ground. Planet
            // exploration must instead approach the point we are looking at,
            // including a nearly vertical descent from orbit. Retain world-up
            // for the separate raise/lower controls, using physical radial up.
            const auto radial = EarthStreaming::FlightUpNear(earthPrevious);
            speedWanted=(Orientation()*Vector3(aside,0,forward)+Vector3(float(radial.x),float(radial.y),float(radial.z))*up)*speedScale;
        }
        if (_inertia)
        {
            // smooth changes
            speedWanted *= 4;

            Vector3 accel = speedWanted - _speed;
            saturate(accel[0], -5, +5);
            saturate(accel[1], -5, +5);
            saturate(accel[2], -10, +10);
            _speed += accel * deltaT;
        }
        else if (FreeFlySmooth() && deltaT > 0)
        {
            _speed += (speedWanted - _speed) * FreeFlyFollow(deltaT, FreeFlyMoveTime);
        }
        else
        {
            _speed = speedWanted;
        }

        Vector3 position = Position() + _speed * deltaT;
        if (earth)
        {
            if (!moonFrame)
            {
                const auto next = EarthStreaming::ConstrainFlight(earthPrevious,
                    {position[0],position[1],position[2]}, earthGround.get(), earthLocation.revision);
                if (next.x != position[0]) _speed[0] = 0;
                if (next.z != position[2]) _speed[2] = 0;
                if (next.y != position[1]) _speed[1] = 0;
                position = Vector3(next.x,next.y,next.z);
            }
            // Above the moon's surface: 100 m from the Earth frame (where the surface is not exact), a
            // standing eye height in the moon frame, where it is.
            auto outside = EarthStreaming::KeepOutsideMoon({position[0],position[1],position[2]}, moonFrame ? 1.6 : 100.0);
            if (moonFrame) outside = EarthStreaming::KeepNearMoon(outside);
            if (outside.x != position[0] || outside.y != position[1] || outside.z != position[2]) _speed = VZero;
            position = Vector3(outside.x,outside.y,outside.z);
            if (moonFrame)
            {
                // Follow the moon's curvature (EarthFreeFlight.hpp): level flight orbits it.
                const EarthStreaming::FlightPoint next{position[0],position[1],position[2]};
                const auto carry = [&](Vector3Val v) {
                    const auto r = EarthStreaming::MoonTransport(earthPrevious, next, {v[0],v[1],v[2]});
                    return Vector3(float(r.x),float(r.y),float(r.z));
                };
                Matrix3 orient;
                orient.SetDirectionAndUp(carry(Direction()), carry(Orientation().DirectionUp()));
                SetOrientation(orient);
                _speed = carry(_speed);
            }
        }
        if (_altitudeSpeedScaling)
        {
            // Zeus is a map-level camera. Its altitude speed boost makes it
            // easy to cross the landscape in seconds, but terrain sampling
            // only has valid coordinates inside the loaded world. Keep the
            // opt-in Zeus camera inside that domain instead of passing an
            // invalid frustum to Landscape::Draw.
            const float landSize = GLandscape->GetLandRange() * GLandscape->GetLandGrid();
            bool constrained = false;
            if (!position.IsFinite())
            {
                position = Vector3(landSize * 0.5f, 50.0f, landSize * 0.5f);
                _speed = VZero;
                constrained = true;
            }
            else
            {
                if (earth && ReframeEarthMoon(position, earthLocation))
                {
                    // Switched between the Earth frame and the moon frame, or rebased across the moon
                    // (EarthMoonFrame.hpp): `position`, the orientation and the speed are in the new frame.
                }
                else if (earth && !moonFrame)
                {
                    const Earth::Coordinate oldOrigin{earthLocation.latitude,earthLocation.longitude};
                    if (const auto next = Earth::CameraRebase(oldOrigin,position[0],position[1],position[2]))
                    {
                        const double altitude = std::clamp(next->altitude,double(EarthStreaming::FreeFlightAltitudeMinimum),double(EarthStreaming::FlightAltitudeLimit));
                        if (EarthStreaming::ValidateFlightLocation(next->origin.latitude,next->origin.longitude,altitude))
                        {
                            if (!EarthStreaming::Locations().Rebase(earthLocation.revision,
                                next->origin.latitude,next->origin.longitude,altitude))
                                return; // An explicit geographic Go superseded this movement.
                            const auto rotate = [&](Vector3Val v) {
                                const auto r = Earth::RotateFrame(oldOrigin,next->origin,{v[0],v[1],v[2]});
                                return Vector3(float(r.x),float(r.y),float(r.z));
                            };
                            const Vector3 direction = rotate(Direction()), upDirection = rotate(Orientation().DirectionUp());
                            Matrix3 orient;
                            orient.SetDirectionAndUp(direction,upDirection);
                            SetOrientation(orient);
                            _speed = rotate(_speed);
                            EarthStreaming::Locations().AddTravel(position[0] - EarthStreaming::CameraAnchor,
                                                                  position[2] - EarthStreaming::CameraAnchor);
                            position = Vector3(EarthStreaming::CameraAnchor,float(altitude),EarthStreaming::CameraAnchor);
                            // The sun and moon are in the origin's frame: recompute them now, in the frame the
                            // camera just moved to. The clock step (World::SimulateLandscape) runs before the
                            // camera, so it caught the rebase a frame late and the sun jumped for one frame on
                            // every rebase -- often, moving fast in space.
                            if (GScene && GScene->MainLight()) GScene->MainLight()->Recalculate(GWorld);
                        }
                        else
                        {
                            // Mercator data does not cover the poles. Keep the
                            // last valid camera frame rather than shift to an
                            // origin the terrain/feature providers cannot use.
                            position = Position();
                            _speed = VZero;
                            constrained = true;
                        }
                    }
                }
                const float oldX = position[0];
                const float oldZ = position[2];
                const float lower = earth ? -EarthStreaming::CoordinateLimit : 0.0f;
                const float upper = earth ? EarthStreaming::CoordinateLimit : landSize;
                saturate(position[0], lower, upper);
                saturate(position[2], lower, upper);
                if (position[0] != oldX)
                {
                    _speed[0] = 0.0f;
                    constrained = true;
                }
                if (position[2] != oldZ)
                {
                    _speed[2] = 0.0f;
                    constrained = true;
                }
            }

            if (constrained && !_reportedWorldBounds)
            {
                LOG_WARN(Input, "Zeus camera reached the terrain boundary; movement was constrained");
                _reportedWorldBounds = true;
            }
            else if (!constrained)
            {
                _reportedWorldBounds = false;
            }
        }
        // TW-WATER W5c: the free camera flies under the sea too (cut-scene authoring); it is held
        // above the ground / sea bed only. The clipboard export below keeps heights relative to
        // the sea surface, so an underwater shot exports as a negative camSetPos height.
        // Sinkhole W1 (Malprave terrainHole4): inside a terrain hole it may go down to the hole's floor.
        if (!earth)
        {
            Vector3 floorPos = position;
            const float surfY = GLandscape->CameraFloorY(floorPos, nullptr, false);
            saturateMax(position[1], surfY + 0.05);
        }
        Move(position);
        // The legacy manual camera aims at a point 100 km ahead. Orbital flight
        // can cross that point in one update, causing CamEffectFOV to turn the
        // camera around. Translate the virtual target with Earth free flight
        // so W/S retain their direction even at planetary travel speeds.
        if (earth) ResetTargets();

        // get mouse movement
        // or numeric keyboard

        float headSpeed = input.GetKeyValue(SDL_SCANCODE_KP_4) - input.GetKeyValue(SDL_SCANCODE_KP_6);
        float diveSpeed = input.GetKeyValue(SDL_SCANCODE_KP_2) - input.GetKeyValue(SDL_SCANCODE_KP_8);
        // Manual cameras are used by the debug Zeus mode as well as scripted
        // cut-scenes.  Match the viewer's mouse-look scale so a free camera
        // can be flown naturally without relying on the numeric keypad.
        constexpr float mouseLookScale = 0.005f;
        // Zeus/free-fly uses inverted mouse axes: move left to look right,
        // and move down to look up. Keyboard controls retain their normal
        // directions.
        const bool mouseLookActive = !_mouseLookRequiresRightButton || input.IsMouseRightDown();
        const float mouseX = mouseLookActive ? input.GetMouseDeltaX() : 0.0f;
        const float mouseY = mouseLookActive ? input.GetMouseDeltaY() : 0.0f;
        float headChange = headSpeed * 2 * deltaT * _lastFov - mouseX * mouseLookScale;
        float diveChange = diveSpeed * 2 * deltaT * _lastFov + mouseY * mouseLookScale;
        if (FreeFlySmooth() && deltaT > 1e-4f)
        {
            const float follow = FreeFlyFollow(deltaT, FreeFlyLookTime);
            _lookHeadRate += (headChange / deltaT - _lookHeadRate) * follow;
            _lookDiveRate += (diveChange / deltaT - _lookDiveRate) * follow;
            // settled: stop exactly, so a still camera stays still (and keeps its lock target)
            if (std::fabs(_lookHeadRate) < 1e-4f && headChange == 0)
                _lookHeadRate = 0;
            if (std::fabs(_lookDiveRate) < 1e-4f && diveChange == 0)
                _lookDiveRate = 0;
            headChange = _lookHeadRate * deltaT;
            diveChange = _lookDiveRate * deltaT;
        }
        Matrix3 orient = Orientation();
        if (headChange)
        {
            Matrix3 rotY(MRotationY, headChange);
            orient = rotY * orient;
        }
        if (diveChange)
        {
            Matrix3 rotX(MRotationX, diveChange);
            // neutralize heading
            Matrix3 head, invHead;
            head.SetDirectionAndUp(Direction(), VUp);
            invHead = head.InverseRotation();
            orient = head * rotX * invHead * orient;
            ResetTargets();
        }
        SetOrientation(orient);

        if (headChange || diveChange)
        {
            ResetTargets();
        }

        if (input.IsKeyDown(SDL_SCANCODE_KP_5))
        {
            // unlock camera
            ResetTargets();
        } // fire
        if (input.GetActionToDo(UAToggleWeapons) || input.IsKeyPressed(SDL_SCANCODE_KP_DIVIDE))
        {
            // lock camera
            // shoot probe ray
            // if nothing is hit, fix at ground point
            // try to find some lock
            CollisionBuffer retVal;
            GLandscape->ObjectCollision(retVal, this, nullptr, Position(), Position() + Direction() * 500, 2,
                                        ObjIntersectGeom);
            // find nearest intersection
            Object* minObj = nullptr;
            float minDist2 = 1e10;
            for (int i = 0; i < retVal.Size(); i++)
            {
                Object* obj = retVal[0].object;
                if (!dyn_cast<Vehicle>(obj))
                {
                    continue;
                }
                float dist2 = obj->Position().Distance2(Position());
                if (dist2 < minDist2)
                {
                    minDist2 = dist2;
                    minObj = obj;
                }
            }
            if (minObj)
            {
                _target = minObj;
            }
            else
            {
                Vector3 land = GLandscape->IntersectWithGroundOrSea(Position(), Direction());
                _target = land;
            }
        } // selectweapon
        if (input.IsKeyPressed(SDL_SCANCODE_DELETE))
        {
            _inertia = !_inertia;
        }
        if (input.GetActionToDo(UAHeadlights))
        {
            _crossHairs = !_crossHairs;
        }
        if (!_mouseLookRequiresRightButton && input.IsKeyPressed(SDL_SCANCODE_V))
        {
            SetDelete(); // vehicle should be removed
            input.ConsumeKeyPress(SDL_SCANCODE_V);
        }
        if (!_mouseLookRequiresRightButton && input.GetActionToDo(UAFire))
        {
            LOG_INFO(Input, "Camera: clipboard save triggered");
            // save text (preferably to clipboard)
            char buf[1024];
            QOFStream f;
            const char* myName = "_camera";

            {
                time_t tb;
                time(&tb);
                struct tm* lt = localtime(&tb);

                snprintf(buf, sizeof(buf), ";=== %d:%02d:%02d\r\n", lt->tm_hour, lt->tm_min, lt->tm_sec);
                f.write(buf, strlen(buf));
            }

            if (_target._target)
            {
                RString aiName = _target._target->GetVarName();
                if (aiName.GetLength() > 0)
                {
                    snprintf(buf, sizeof(buf), "%s camSetTarget %s\r\n", myName, (const char*)aiName);
                }
                else
                {
                    RString symName = _target._target->GetDebugName();
                    snprintf(buf, sizeof(buf), "%s camSetTarget '%s'\r\n", myName, (const char*)symName);
                }
                f.write(buf, strlen(buf));
            }
            else
            {
                if (_target._pos.SquareSize() > 0.5)
                {
                    float surfY = GLandscape->SurfaceYAboveWater(_target._pos[0], _target._pos[2]);
                    snprintf(buf, sizeof(buf), "%s camSetTarget [%.2f,%.2f,%.2f]\r\n", myName, _target._pos[0],
                             _target._pos[2], _target._pos[1] - surfY);
                    f.write(buf, strlen(buf));
                }
            }
            if (_target._target && input.IsKeyDown(SDL_SCANCODE_LSHIFT))
            {
                Vector3 relPos = _target.PositionAbsToRel(Position());
                snprintf(buf, sizeof(buf), "%s camSetRelPos [%.2f,%.2f,%.2f]\r\n", myName, relPos[0], relPos[2],
                         relPos[1]);
                f.write(buf, strlen(buf));
            }
            else
            {
                float surfY = GLandscape->SurfaceYAboveWater(Position()[0], Position()[2]);
                snprintf(buf, sizeof(buf), "%s camSetPos [%.2f,%.2f,%.2f]\r\n", myName, Position()[0], Position()[2],
                         Position()[1] - surfY);
                f.write(buf, strlen(buf));
            }
            {
                snprintf(buf, sizeof(buf), "%s camSetFOV %.3f\r\n", myName, _lastFov);
                f.write(buf, strlen(buf));
            }

            {
                snprintf(buf, sizeof(buf), "%s camCommit 0\r\n", myName);
                f.write(buf, strlen(buf));
            }
            // (from Open Malprave, debug idea 18) and as a test step in <game>\_mw\camrec.txt (CamRecord.cpp);
            // dev builds only (written only when the _mw folder exists)
#if POSEIDON_DIAG
            {
                Vector3 tgt = _target._target ? _target._target->Position()
                                              : (_target._pos.SquareSize() > 0.5 ? _target._pos
                                                                                 : Position() + Direction() * 10.0f);
                CamRecordWrite("camera tool", Position(), tgt, _lastFov);
            }
#endif

            {
                snprintf(buf, sizeof(buf), "@camCommitted _camera\r\n");
                f.write(buf, strlen(buf));
            }

            LOG_DEBUG(Input, "Camera: clipboard buffer size={}", f.pcount());
            f.export_clip("clipboard.txt");
            LOG_DEBUG(Input, "Camera: export_clip done");
        } // fire - save parameters
    }
}

void CameraVehicle::Command(RString mode)
{
    // camera dependend special command
    if (!strcmpi(mode, "inertia on"))
    {
        _inertia = true;
    }
    else if (!strcmpi(mode, "inertia off"))
    {
        _inertia = false;
    }
    else
    {
        base::Command(mode);
    }
}

void CameraVehicle::Commit(float time)
{
    Time cTime = Glob.time + time;
    // commit all settings
    if (_set._camPos)
    {
        _attach = nullptr; // (a camAttach ends where the script moves the camera itself)
        _movePos = _camPos;
        _movePosTime = cTime;
        _set._camPos = false;
    }
    if (_set._camTgt)
    {
        _oldTarget = _target;
        _target = _camTgt;
        _targetTime = cTime;
        _oldTargetTime = Glob.time;
        _set._camTgt = false;
    }
    if (_set._camFovMinMax)
    {
        _minFovT = _camFovMin;
        _maxFovT = _camFovMax;
        _minMaxFovTime = cTime;
    }

    if (cTime > _timeCommitted)
    {
        _timeCommitted = cTime;
    }
    if (time <= 0)
    {
        // commit immediatelly
        Simulate(0, SimulateVisibleNear);
    }
}

bool CameraVehicle::GetCommited() const
{
    // check if all times have been reached
    return Glob.time >= _timeCommitted;
}

} // namespace Poseidon
