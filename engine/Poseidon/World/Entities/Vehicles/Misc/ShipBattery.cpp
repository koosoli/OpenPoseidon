// SPDX-License-Identifier: GPL-3.0-or-later
//
// (OP) A ship's battery of turrets that a script trains and fires: Conquest's warship (owner, 2026-10-28: "make sure
// the canons can rotate and fire"). The 2001 ship has one Turret for one gunner; the battleship of
// generate_battleship.py has four triple turrets, and nobody aboard. A script names a point; every turret that can bear
// on it trains round and elevates its guns for the range, at a battleship's pace; then each fires in turn -- flash,
// smoke, the report, the guns running back and out. The shells themselves are the script's (Conquest drops its barrage
// where they land), this only tells it when they left and how long they fly.
//
// The model: per turret N the selections "op_turret_N" (the house and its guns) and "op_guns_N" (the guns), turning
// about the memory axes "op_turret_N_axis" (upright) and "op_guns_N_axis" (the trunnions), and the memory points
// "op_muzzle_N_K" / "op_breech_N_K" of each gun. Config: batteryArc (degrees each way of rest), batterySound[].

#include <Poseidon/World/Entities/Vehicles/Misc/Ship.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Network/NetworkIface.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <algorithm>
#include <cmath>
#include <string>

namespace Poseidon
{
namespace
{
constexpr float TrainRate = 0.21f;   // radians a second (12 degrees)
constexpr float ElevateRate = 0.1f;  // radians a second (6 degrees)
constexpr float ShellSpeed = 300.0f; // m/s: the arc the guns are laid for (a visible elevation; the time of flight)
constexpr float RecoilLength = 1.4f; // metres the guns run back
constexpr float GunGravity = 9.81f;

float Wrap(float a)
{
    return std::remainder(a, 6.2831853f);
}

// The heading (about y from +z) of a model-space direction
float Heading(Vector3Par d)
{
    return std::atan2(d.X(), d.Z());
}
} // namespace

void ShipType::InitBattery()
{
    const ParamEntry& par = *_par;
    _batteryTurrets = 0;
    if (const ParamEntry* arc = par.FindEntry("batteryArc"))
        _batteryArc = static_cast<float>(*arc) * (3.14159265f / 180.0f);
    if (const ParamEntry* draft = par.FindEntry("opDraft"))
        _opDraft = static_cast<float>(*draft);
    if (const ParamEntry* sound = par.FindEntry("batterySound"))
        GetValue(_batterySound, *sound);
    if (const ParamEntry* ammo = par.FindEntry("batteryAmmo"))
        _batteryAmmo = *ammo;
    if (const ParamEntry* reload = par.FindEntry("batteryReload"))
        _batteryReload = std::max(static_cast<float>(*reload), 0.5f);
    Shape* memory = _shape ? _shape->MemoryLevel() : nullptr;
    if (!memory)
        return;
    _spinRadars = 0;
    for (int r = 0; r < MaxRadars; r++)
    {
        const std::string n = std::to_string(r + 1);
        if (memory->PointIndex(("op_radar_" + n + "_axis").c_str()) < 0)
            break;
        _spinRadar[r].Init(_shape, ("op_radar_" + n).c_str(), nullptr, ("op_radar_" + n + "_axis").c_str());
        _spinRadars = r + 1;
    }
    for (int t = 0; t < MaxBatteryTurrets; t++)
    {
        const std::string n = std::to_string(t + 1);
        BatteryTurret& turret = _battery[t];
        turret.nGuns = 0;
        for (int k = 0; k < MaxBatteryGuns; k++)
        {
            const std::string g = n + "_" + std::to_string(k + 1);
            const int muzzle = memory->PointIndex(("op_muzzle_" + g).c_str());
            const int breech = memory->PointIndex(("op_breech_" + g).c_str());
            if (muzzle < 0 || breech < 0)
                break;
            turret.muzzle[k] = memory->Pos(muzzle);
            turret.breech[k] = memory->Pos(breech);
            turret.nGuns++;
        }
        if (turret.nGuns == 0 || memory->PointIndex(("op_turret_" + n + "_axis").c_str()) < 0)
            break;
        turret.body.Init(_shape, ("op_turret_" + n).c_str(), nullptr, ("op_turret_" + n + "_axis").c_str());
        turret.guns.Init(_shape, ("op_guns_" + n).c_str(), nullptr, ("op_guns_" + n + "_axis").c_str());
        const Vector3 rest = turret.muzzle[0] - turret.breech[0];
        turret.restYaw = Heading(rest);
        // which way a positive animation angle turns the guns: measured, not assumed from the axes' point order
        Matrix4 m;
        turret.body.GetRotation(m, 0.1f, 0);
        turret.yawSign = Wrap(Heading(m.Rotate(rest)) - turret.restYaw) > 0 ? 1.0f : -1.0f;
        turret.guns.GetRotation(m, 0.1f, 0);
        turret.elevSign = m.Rotate(rest).Y() > rest.Y() ? 1.0f : -1.0f;
        _batteryTurrets = t + 1;
    }
    if (_batteryTurrets > 0)
        LOG_INFO(World, "Ship battery: {} turrets on {}", _batteryTurrets, (const char*)_shape->GetName());
}

bool Ship::BatteryWants(int t, float& yaw, float& elev) const
{
    const ShipType::BatteryTurret& turret = Type()->_battery[t];
    const Vector3 pivot = turret.body.Center();
    const Vector3 to = PositionWorldToModel(_batteryTarget) - pivot;
    const float range = std::sqrt(to.X() * to.X() + to.Z() * to.Z());
    const float off = Wrap(Heading(to) - turret.restYaw);
    const float arc = Type()->_batteryArc;
    yaw = std::clamp(off, -arc, arc);
    // laid for the range on the shells' arc, never under 1.5 degrees (a level gun at sea looks unloaded)
    elev = std::max(0.5f * std::asin(std::min(GunGravity * range / (ShellSpeed * ShellSpeed), 1.0f)), 0.026f);
    return std::abs(off) <= arc;
}

void Ship::BatteryMatrices(int t, int level, Matrix4& body, Matrix4& guns) const
{
    const ShipType::BatteryTurret& turret = Type()->_battery[t];
    turret.body.GetRotation(body, _batteryYaw[t] * turret.yawSign, level);
    Matrix4 elevate;
    turret.guns.GetRotation(elevate, _batteryElev[t] * turret.elevSign, level);
    // run back along the bore as fired, out again as it reloads
    const Vector3 bore = (turret.muzzle[0] - turret.breech[0]).Normalized();
    guns = body * elevate * Matrix4(MTranslation, bore * (-RecoilLength * _batteryRecoil[t]));
}

bool Ship::BatteryAim(Vector3Par target)
{
    if (Type()->BatteryTurrets() == 0)
        return false;
    _batteryTarget = target;
    _batteryAiming = true;
    return true;
}

void Ship::BatteryStand()
{
    _batteryAiming = false;
}

bool Ship::BatteryTrained() const
{
    if (!_batteryAiming)
        return false;
    for (int t = 0; t < Type()->BatteryTurrets(); t++)
    {
        float yaw = 0, elev = 0;
        if (BatteryWants(t, yaw, elev) &&
            (std::abs(_batteryYaw[t] - yaw) > 0.02f || std::abs(_batteryElev[t] - elev) > 0.01f))
            return false;
    }
    return true;
}

int Ship::BatterySalvo(Vector3* muzzles, float& flight)
{
    const int turrets = Type()->BatteryTurrets();
    if (!_batteryAiming || IsDammageDestroyed())
        return 0;
    const float now = Glob.time.toFloat();
    if (!_batteryEffects)
    {
        for (int i = 0; i < turrets * ShipType::MaxBatteryGuns; i++)
        {
            _batteryFire[i].Load((*Type()->_par) >> "GunFire");
            _batteryClouds[i].Load((*Type()->_par) >> "GunClouds");
        }
        _batteryEffects = true;
    }
    for (int i = 0; i < turrets; i++)
    {
        const int t = (_batteryNext + i) % turrets;
        float yaw = 0, elev = 0;
        if (now < _batteryLoaded[t] || !BatteryWants(t, yaw, elev) || std::abs(_batteryYaw[t] - yaw) > 0.05f ||
            std::abs(_batteryElev[t] - elev) > 0.03f)
            continue;
        const ShipType::BatteryTurret& turret = Type()->_battery[t];
        Matrix4 body, guns;
        BatteryMatrices(t, 0, body, guns);
        for (int k = 0; k < turret.nGuns; k++)
        {
            muzzles[k] = PositionModelToWorld(guns.FastTransform(turret.muzzle[k]));
            _batteryFire[t * ShipType::MaxBatteryGuns + k].Start(0.4f, 3.0f, false); // a fireball, not a rifle's wink
            _batteryClouds[t * ShipType::MaxBatteryGuns + k].Start(3.0f);
        }
        if (GSoundScene && Type()->_batterySound.name.GetLength() > 0)
        {
            const SoundPars& pars = Type()->_batterySound;
            GSoundScene->OpenAndPlayOnce(pars.name, muzzles[turret.nGuns / 2], Speed(), pars.vol, pars.freq);
        }
        LOG_INFO(World, "Ship battery: turret {} fires {} guns, training {:.1f} deg, elevation {:.1f} deg", t + 1,
                 turret.nGuns, _batteryYaw[t] * 57.29578f, _batteryElev[t] * 57.29578f);
        _batteryRecoil[t] = 1.0f;
        _batteryLoaded[t] = now + Type()->_batteryReload;
        _batteryNext = (t + 1) % turrets;
        flight = 2.0f * ShellSpeed * std::sin(_batteryElev[t]) / GunGravity;
        return turret.nGuns;
    }
    return 0;
}

void Ship::SimulateBattery(float deltaT)
{
    if (_scriptRounds > 0)
        StepScriptBarrage();
    if (!_helmRounds.empty())
        LandHelmRounds();
    const int turrets = Type()->BatteryTurrets();
    for (int t = 0; t < turrets; t++)
    {
        float yaw = 0, elev = 0;
        if (!_batteryAiming || IsDammageDestroyed() || !BatteryWants(t, yaw, elev))
            yaw = elev = 0; // back to rest, and a turret that cannot bear stays there
        _batteryYaw[t] += std::clamp(yaw - _batteryYaw[t], -TrainRate * deltaT, TrainRate * deltaT);
        _batteryElev[t] += std::clamp(elev - _batteryElev[t], -ElevateRate * deltaT, ElevateRate * deltaT);
        _batteryRecoil[t] = std::max(0.0f, _batteryRecoil[t] - deltaT * 0.7f);
        const ShipType::BatteryTurret& turret = Type()->_battery[t];
        Matrix4 body, guns;
        bool placed = false;
        for (int k = 0; k < turret.nGuns; k++)
        {
            WeaponFireSource& fire = _batteryFire[t * ShipType::MaxBatteryGuns + k];
            WeaponCloudsSource& clouds = _batteryClouds[t * ShipType::MaxBatteryGuns + k];
            if (!fire.Active() && !clouds.Active())
                continue;
            if (!placed)
            {
                BatteryMatrices(t, 0, body, guns);
                placed = true;
            }
            const Vector3 muzzle = PositionModelToWorld(guns.FastTransform(turret.muzzle[k]));
            const Vector3 dir = DirectionModelToWorld(guns.Rotate(turret.muzzle[k] - turret.breech[k])).Normalized();
            fire.Simulate(muzzle + dir * 1.5f, Speed() + dir * 30.0f, 1.0f, deltaT);
            clouds.Simulate(muzzle + dir * 3.0f, Speed() + dir * 12.0f, 1.0f, deltaT);
        }
    }
}

void Ship::AnimateBattery(int level)
{
    // the radars turn, each at its own rate (a big air search at ten turns a minute, the next one faster), and stop
    // with the ship
    const float now = IsDammageDestroyed() ? 0.0f : Glob.time.toFloat();
    for (int r = 0; r < Type()->_spinRadars; r++)
    {
        const AnimationRotation& radar = Type()->_spinRadar[r];
        if (radar.GetSelection(level) < 0)
            continue;
        Matrix4 turn;
        radar.GetRotation(turn, std::remainder(now * (1.05f + 0.6f * static_cast<float>(r)) + 1.7f * static_cast<float>(r),
                                               6.2831853f),
                          level);
        radar.Transform(_shape, turn, level);
    }
    const int turrets = Type()->BatteryTurrets();
    for (int t = 0; t < turrets; t++)
    {
        const ShipType::BatteryTurret& turret = Type()->_battery[t];
        if (turret.body.GetSelection(level) < 0)
            continue;
        Matrix4 body, guns;
        BatteryMatrices(t, level, body, guns);
        // the house first (it holds the guns), then the guns from where they were made (Transform works from the
        // model's original points)
        turret.body.Transform(_shape, body, level);
        turret.guns.Transform(_shape, guns, level);
    }
}

void Ship::DeanimateBattery(int level)
{
    for (int r = 0; r < Type()->_spinRadars; r++)
        if (Type()->_spinRadar[r].GetSelection(level) >= 0)
            Type()->_spinRadar[r].Restore(_shape, level);
    const int turrets = Type()->BatteryTurrets();
    for (int t = 0; t < turrets; t++)
    {
        const ShipType::BatteryTurret& turret = Type()->_battery[t];
        if (turret.body.GetSelection(level) >= 0)
            turret.body.Restore(_shape, level);
        if (turret.guns.GetSelection(level) >= 0)
            turret.guns.Restore(_shape, level);
    }
}

// (OP) The helm's own gunnery (owner, 2026-10-28: "i would like with the arrow key as driver to control the canons and
// be able to shoot manually, and indicator on the cursor shows where we shoot"). The helmsman lays the battery with the
// arrow keys -- left and right swing the bearing off the bow, up and down the range -- and the turrets train after it
// at their own pace; the fire key fires the next turret that bears and has reloaded. Each gun's round lands where it
// was laid, a little apart, after its time of flight, as Conquest's barrage does (a shell dropped steeply from above).
constexpr float HelmTurnRate = 0.35f;  // radians a second the laying swings
constexpr float HelmRangeRate = 0.6f;  // the range changes by this share of itself a second
constexpr float HelmRangeMin = 300.0f;
constexpr float HelmRangeMax = 8500.0f; // a little short of the shells' 9.2 km reach at 45 degrees
constexpr float HelmSpread = 0.015f;   // of the range: where one gun's round falls from the next
constexpr float HelmViewHold = 12.0f;  // seconds the third-person view stays on the laying after the last key
constexpr float HelmViewRate = 1.6f;   // radians a second the view swings

Vector3 Ship::HelmAimPoint() const
{
    const float heading = std::atan2(Direction().X(), Direction().Z()) + _helmBearing;
    Vector3 aim = Position() + Vector3(std::sin(heading), 0.0f, std::cos(heading)) * _helmRange;
    aim[1] = GLandscape ? GLandscape->SurfaceYAboveWater(aim.X(), aim.Z()) : aim.Y();
    return aim;
}

void Ship::HelmGunsInput(float deltaT, bool left, bool right, bool up, bool down, bool fire)
{
    if (Type()->BatteryTurrets() == 0 || IsDammageDestroyed())
        return;
    const float now = Glob.time.toFloat();
    if (left || right || up || down || fire)
    {
        _helmGuns = true;
        _helmLaid = now;
    }
    if (!_helmGuns)
        return;
    // the view swings round to the laying while the guns are worked, and back over the bow after (owner, 2026-10-31:
    // "i do not see where i shoot"): the aim marker, and the splashes, then are in it
    const float viewTo = (now - _helmLaid < HelmViewHold || !_helmRounds.empty()) ? _helmBearing : 0.0f;
    const float swing = Wrap(viewTo - _helmViewBearing);
    _helmViewBearing = Wrap(_helmViewBearing + std::clamp(swing, -HelmViewRate * deltaT, HelmViewRate * deltaT));
    _helmBearing = Wrap(_helmBearing + ((right ? 1.0f : 0.0f) - (left ? 1.0f : 0.0f)) * HelmTurnRate * deltaT);
    _helmRange = std::clamp(_helmRange * std::exp(((up ? 1.0f : 0.0f) - (down ? 1.0f : 0.0f)) * HelmRangeRate * deltaT),
                            HelmRangeMin, HelmRangeMax);
    const Vector3 aim = HelmAimPoint();
    BatteryAim(aim);
    if (!fire)
        return;
    Vector3 muzzles[ShipType::MaxBatteryGuns];
    float flight = 0.0f;
    const int guns = BatterySalvo(muzzles, flight);
    for (int k = 0; k < guns; k++)
    {
        // the guns' rounds a few tens of metres apart, about the laid point
        const float a = 2.3999632f * static_cast<float>(k + _helmRounds.size()); // the golden angle
        const float r = HelmSpread * _helmRange * (0.4f + 0.6f * static_cast<float>(k) / ShipType::MaxBatteryGuns);
        Vector3 at = aim + Vector3(std::cos(a) * r, 0.0f, std::sin(a) * r);
        at[1] = GLandscape ? GLandscape->SurfaceYAboveWater(at.X(), at.Z()) : aim.Y();
        // (a shell is dropped 90 m over the point and lands about 0.6 s after: LandHelmRounds)
        _helmRounds.push_back({now + std::max(flight - 0.6f, 0.5f), at});
    }
    if (guns > 0)
        LOG_INFO(World, "Ship battery: the helm fires {} guns at {:.0f} m, bearing {:.0f} deg, splash in {:.0f} s", guns,
                 _helmRange, _helmBearing * 57.29578f, flight);
}

void Ship::LandHelmRounds()
{
    const float now = Glob.time.toFloat();
    for (size_t i = 0; i < _helmRounds.size();)
    {
        if (_helmRounds[i].at > now)
        {
            i++;
            continue;
        }
        const Vector3 at = _helmRounds[i].pos;
        _helmRounds.erase(_helmRounds.begin() + static_cast<std::ptrdiff_t>(i));
        _helmLaid = now; // (the view stays on the fall of shot a while)
        const AmmoType* ammo = dynamic_cast<const AmmoType*>(VehicleTypes.New(Type()->_batteryAmmo));
        if (!ammo)
        {
            LOG_WARN(World, "Ship battery: batteryAmmo {} is not a CfgAmmo class", (const char*)Type()->_batteryAmmo);
            continue;
        }
        // falling steeply, a little off vertical (an orientation needs a direction that is not its up)
        const Vector3 speed(6.0f, -150.0f, 4.0f);
        Shot* shot = NewShot(this, ammo, nullptr);
        if (!shot)
            continue;
        shot->SetOrient(speed.Normalized(), VForward);
        shot->SetSpeed(speed);
        shot->SetPosition(Vector3(at.X() - 3.6f, at.Y() + 90.0f, at.Z() - 2.4f));
        GWorld->AddFastVehicle(shot);
        if (GWorld->GetMode() == GModeNetware)
            GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
    }
}

Vector3 Ship::GetCameraDirection(CameraType camType) const
{
    if (camType != CamExternal || !_helmGuns || std::abs(_helmViewBearing) < 1e-3f)
        return base::GetCameraDirection(camType);
    const float heading = std::atan2(Direction().X(), Direction().Z()) + _helmViewBearing;
    return Vector3(std::sin(heading), 0.0f, std::cos(heading));
}

bool Ship::HelmGunnery(Vector3& aim, float& range, float& flight, bool& ready, float& loading) const
{
    if (!_helmGuns || Type()->BatteryTurrets() == 0 || IsDammageDestroyed())
        return false;
    aim = HelmAimPoint();
    range = _helmRange;
    flight = 2.0f * ShellSpeed * std::sin(0.5f * std::asin(std::min(GunGravity * range / (ShellSpeed * ShellSpeed), 1.0f))) /
             GunGravity;
    ready = false;
    loading = 1e9f;
    const float now = Glob.time.toFloat();
    for (int t = 0; t < Type()->BatteryTurrets(); t++)
    {
        float yaw = 0, elev = 0;
        if (!BatteryWants(t, yaw, elev))
            continue;
        loading = std::min(loading, std::max(_batteryLoaded[t] - now, 0.0f));
        if (now >= _batteryLoaded[t] && std::abs(_batteryYaw[t] - yaw) <= 0.05f && std::abs(_batteryElev[t] - elev) <= 0.03f)
            ready = true;
    }
    if (loading > 1e8f)
        loading = 0.0f;
    return true;
}

bool Ship::ScriptBarrage(Vector3Par target, int rounds)
{
    if (Type()->BatteryTurrets() == 0 || IsDammageDestroyed() || rounds <= 0 || !BatteryAim(target))
        return false;
    _scriptAim = target;
    _scriptRounds = rounds;
    _scriptSince = _scriptNext = Glob.time.toFloat();
    LOG_INFO(World, "Ship battery: a script's barrage of {} rounds at {:.0f} m", rounds,
             (target - Position()).SizeXZ());
    return true;
}

void Ship::StepScriptBarrage()
{
    constexpr float TrainWait = 25.0f; // a turret still training after this fires as it is (Conquest's NavalTrainWait)
    constexpr float SalvoGap = 1.6f;   // seconds from one turret's salvo to the next
    const float now = Glob.time.toFloat();
    if (now < _scriptNext || (!BatteryTrained() && now - _scriptSince < TrainWait))
        return;
    Vector3 muzzles[ShipType::MaxBatteryGuns];
    float flight = 0.0f;
    const int guns = BatterySalvo(muzzles, flight);
    if (guns == 0)
    {
        if (now - _scriptSince > 2.0f * TrainWait) // nothing bears: the order lapses
        {
            _scriptRounds = 0;
            BatteryStand();
        }
        return;
    }
    // the guns' rounds a few tens of metres apart about the point, landing when their time of flight is up
    const float range = (_scriptAim - Position()).SizeXZ();
    for (int k = 0; k < guns; k++)
    {
        const float a = 2.3999632f * static_cast<float>(k + _helmRounds.size()); // the golden angle
        const float r = HelmSpread * range * (0.4f + 0.6f * static_cast<float>(k) / ShipType::MaxBatteryGuns);
        Vector3 at = _scriptAim + Vector3(std::cos(a) * r, 0.0f, std::sin(a) * r);
        at[1] = GLandscape ? GLandscape->SurfaceYAboveWater(at.X(), at.Z()) : _scriptAim.Y();
        _helmRounds.push_back({now + std::max(flight - 0.6f, 0.5f), at});
    }
    _scriptRounds -= guns;
    _scriptNext = now + SalvoGap;
    if (_scriptRounds <= 0)
        BatteryStand();
}

} // namespace Poseidon
