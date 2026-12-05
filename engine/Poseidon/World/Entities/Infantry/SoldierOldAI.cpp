#include <Poseidon/World/SimVehicleCost.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOldCommon.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierPathCost.hpp>
#include <Poseidon/AI/Path/CostLog.hpp>
#include <Poseidon/AI/Path/ArmaPathOptions.hpp>
#include <unordered_map>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/World/Entities/Infantry/InfantryObservation.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/World/Scene/CargoSurface.hpp>
#include <Poseidon/World/Scene/CargoInsertionCollision.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <cmath>
#include <cstdlib>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/LLinks.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/Types/RemoveLinks.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/World/Entities/Weapons/Ballistics.hpp>
#include <Poseidon/World/Entities/Weapons/GrenadeFuse.hpp>
#include <Poseidon/AI/InfantryCombat.hpp>
#include <Poseidon/AI/FriendlyFire.hpp>
#include <Poseidon/AI/AIHunt.hpp>
#include <Poseidon/AI/AICombatPace.hpp> // AI-AIM-001
#include <Poseidon/World/Weather/WindModel.hpp>
#include <Poseidon/Graphics/Rendering/Effects/MuzzleBurst.hpp>
#include <Poseidon/World/Entities/Weapons/RecoilTuning.hpp>

namespace Poseidon
{
using namespace Foundation;

const CargoWeaponSeat* Man::GetAvailableCargoWeaponSeat() const
{
    // Unsupported seats and multiplayer retain the original cargo path.
    AIUnit* unit = Brain();
    if (!GWorld || GWorld->GetMode() == GModeNetware || !IsLocal() || _isDead ||
        !unit || !GetHierachyParent())
        return nullptr;
    Transport* vehicle = unit->GetVehicleIn();
    if (!vehicle || GetHierachyParent() != vehicle || vehicle->IsDammageDestroyed())
        return nullptr;
    // GetInCargo binds the seat before its caller sets the AI InCargo state.
    // Actual membership permits entry animation selection at that boundary.
    for (int i = 0; i < vehicle->GetManCargo().Size(); ++i)
    {
        if (vehicle->GetManCargo()[i] != this)
            continue;
        const auto* seat = vehicle->Type()->GetCargoWeaponSeat(i);
        if (!unit->IsPlayer())
            return seat;
        // Reuse the package's common seated graph for otherwise unmapped cargo.
        // Absence of the package preserves original behaviour. No driver/gunner
        // role is converted into cargo and no NPC receives this fallback.
        const char* action = seat && seat->HasTransitions() ? (const char*)seat->action : "OPHeliAim";
        if (Type()->GetMoveId(action) == MoveIdNone)
            return nullptr;
        auto& playerSeat = _playerCargoWeaponSeat;
        if (playerSeat.cargoIndex != i || strcmpi(playerSeat.action, action) != 0)
        {
            if (seat && seat->HasTransitions())
                playerSeat = *seat;
            else
            {
                playerSeat = CargoWeaponSeat{};
                playerSeat.action = "OPHeliAim";
                playerSeat.idleAction = "OPHeliIdle";
                playerSeat.raiseAction = "OPHeliRaise";
                playerSeat.reloadAction = "OPHeliReload";
                playerSeat.lowerAction = "OPHeliLower";
                playerSeat.azimuth = 90;
            }
            playerSeat.cargoIndex = i;
            playerSeat.rifleFamily = true;
            playerSeat.playerFreeAim = true;
            playerSeat.halfAngle = 180;
            playerSeat.minElevation = -85;
            playerSeat.maxElevation = 85;
        }
        return &playerSeat;
    }
    return nullptr;
}

const CargoWeaponSeat* Man::GetConfiguredCargoWeaponSeat() const
{
    if (Brain() && Brain()->IsPlayer() && !_cargoWeaponRequested)
        return nullptr;
    return GetAvailableCargoWeaponSeat();
}

bool Man::SetCargoWeaponMode(bool enabled)
{
    const auto* seat = GetAvailableCargoWeaponSeat();
    if (!seat || !Brain()->IsPlayer() || !Brain()->IsInCargo() || IsActionInProgress(MFReload))
        return false;
    const auto action = Brain()->GetVehicleIn()->CargoAction(seat->cargoIndex);
    // Seat idles are not pending mission actions and must not be replayed when
    // switching between the original seat and its optional weapon stance.
    if (!_externalMove.context && (_externalMove.id == GetVehMove(action) ||
        (_externalMove.id >= 0 && seat->OwnsAction(Type()->GetMoveName(_externalMove.id)))))
        _externalMove = MotionPathItem(MoveId(MoveIdNone));
    _cargoWeaponRequested = enabled;
    SwitchVehicleAction(action);
    Transport* vehicle = Brain()->GetVehicleIn();
    if (!GWorld->GetCameraEffect() && (GWorld->CameraOn() == this || GWorld->CameraOn() == vehicle))
    {
        const CameraType camera = GWorld->GetCameraType();
        GWorld->SwitchCameraTo(vehicle, camera == CamGunner ? CamInternal : camera);
    }
    return true;
}

const CargoWeaponSeat* Man::GetActiveCargoWeaponSeat() const
{
    const auto* seat = GetConfiguredCargoWeaponSeat();
    if (!seat || !Brain()->IsInCargo() || !seat->OwnsAction(GetCurrentMove()) ||
        (!seat->HasTransitions() && WeaponsDisabled()))
        return nullptr;
    if (_primaryMove.id < 0 || !seat->OwnsAction(Type()->GetMoveName(_primaryMove.id)))
        return nullptr;
    return seat;
}

bool Man::IsCargoWeaponCandidate(int weapon) const
{
    const auto* seat = GetConfiguredCargoWeaponSeat();
    if (!seat || weapon < 0 || weapon >= NMagazineSlots()) return false;
    const auto& slot = GetMagazineSlot(weapon);
    const auto* mode = GetWeaponMode(weapon);
    if (!slot._weapon || !slot._muzzle || !mode || !mode->_ammo) return false;
    const int kind = slot._weapon->_weaponType;
    const bool primary = (kind & MaskSlotPrimary) != 0 &&
        (kind & (MaskSlotSecondary | MaskSlotHandGun | MaskSlotBinocular | MaskHardMounted)) == 0 &&
        !slot._weapon->_shotFromTurret;
    return seat->AcceptsWeapon(slot._weapon->GetName(), primary, mode->_ammo->_simulation == AmmoShotBullet);
}

bool Man::CargoWeaponLineClear(int weapon, bool modernInsertion) const
{
    const bool modernOwner = modernInsertion && GLandscape && GLandscape->ModernSimulationResidencyEnabled() && Foundation::IsMainThread();
    // The const clearance caller already supplies this same mutable identity to
    // the legacy trace. No Man state is changed: owner residency owns the query.
    auto& queryActor = *const_cast<Man*>(this);
    const auto invalidInsertion = [&] {
        ReleaseCargoInsertionInterest(modernOwner, false, [&] {
            GLandscape->ReleaseModernSimulationQuery(queryActor, Streaming::SimulationQueryPurpose::Fire);
        });
        return false;
    };
    const auto* seat = GetActiveCargoWeaponSeat();
    if (!seat || WeaponsDisabled() || _primaryFactor < .99f || strcmpi(Type()->GetMoveName(_primaryMove.id), seat->action) != 0 ||
        strcmpi(GetCurrentMove(), seat->action) != 0 || !GLandscape || weapon < 0 || weapon >= NMagazineSlots())
        return invalidInsertion();
    if (!IsCargoWeaponCandidate(weapon))
        return invalidInsertion();
    const auto* vehicle = Brain()->GetVehicleIn();
    if (Brain()->IsPlayer() && (!GWorld->UI() || InputSubsystem::Instance().IsLookAroundEnabled() ||
        !seat->ContainsDirection(vehicle->DirWorldToModel() * GWorld->UI()->GetCursorDirection())))
        return invalidInsertion();
    const Vector3 direction = GetWeaponDirection(weapon).Normalized();
    if (!seat->ContainsDirection(vehicle->DirWorldToModel() * direction))
        return invalidInsertion();
    Matrix4 frame;
    if (!vehicle->TryCargoWeaponFrame(this, seat->cargoIndex, frame))
        return invalidInsertion();
    // Player shots resolve insertion obstruction in CargoBulletOrigin rather
    // than suppressing the trigger. The carrier remains a projectile target.
    if (seat->playerFreeAim)
    {
        ReleaseCargoInsertionInterest(modernOwner, false, [&] {
            GLandscape->ReleaseModernSimulationQuery(queryActor, Streaming::SimulationQueryPurpose::Fire);
        });
        return true;
    }
    const Vector3 muzzle = frame.FastTransform(GetWeaponPoint(weapon));
    const Vector3 pivot = frame.FastTransform(GetWeaponCenter(weapon));
    const Vector3 end = muzzle + direction * 2.0f;
    CollisionBuffer hits;
    // Do not ignore the carrier: a muzzle outside a windscreen is not permission
    // to push the rifle through it. Check the pivot-to-muzzle segment as well.
    const bool aiInsertion = !Brain()->IsPlayer();
    ReleaseCargoInsertionInterest(modernOwner, aiInsertion, [&] {
        GLandscape->ReleaseModernSimulationQuery(queryActor, Streaming::SimulationQueryPurpose::Fire);
    });
    TraceCargoInsertion(modernOwner && aiInsertion, hits,
        [&] { return GLandscape->QueueModernSimulationQuery(queryActor, Streaming::SimulationQueryPurpose::Fire,
            pivot, muzzle, double(.02f)); },
        [&](CollisionBuffer& result) { return GLandscape->TryModernSimulationFireCollision(result, queryActor,
            &queryActor, nullptr, pivot, muzzle, .02f); },
        [&](CollisionBuffer& result) { GLandscape->ObjectCollision(result, &queryActor, nullptr,
            pivot, muzzle, .02f, ObjIntersectFire); });
    for (int i = 0; i < hits.Size(); ++i)
        if (hits[i].object != this) // Carrier intersection recurses into this seated shooter too.
            return false;
    // Manual shots must be allowed to hit nearby objects. Keep the insertion
    // check above; let the existing projectile collision handle what is ahead.
    if (Brain()->IsPlayer())
        return true;
    hits.Clear();
    GLandscape->ObjectCollision(hits, const_cast<Man*>(this), nullptr, muzzle, end, .02f, ObjIntersectFire);
    for (int i = 0; i < hits.Size(); ++i)
        if (hits[i].object != this)
            return false;
    return GLandscape->IntersectWithGround(nullptr, muzzle, direction, 0, 2.0f) >= 2.0f;
}

Vector3 Man::CargoBulletOrigin(int weapon) const
{
    const Vector3 muzzle = GetWeaponPoint(weapon);
    const auto* seat = GetActiveCargoWeaponSeat();
    if (!seat || !seat->playerFreeAim || !GLandscape)
        return muzzle;
    const Vector3 pivot = GetWeaponCenter(weapon);
    const Matrix4 frame = WorldTransform();
    CollisionBuffer hits;
    GLandscape->ObjectCollision(hits, const_cast<Man*>(this), nullptr,
        frame.FastTransform(pivot), frame.FastTransform(muzzle), .02f, ObjIntersectFire);
    Object* carrier = Brain()->GetVehicleIn();
    CollisionBuffer surface;
    if (IntersectCargoSurface(*carrier, surface, frame.FastTransform(pivot), frame.FastTransform(muzzle)))
    {
        for (int i = 0; i < hits.Size(); ++i)
            if (hits[i].object == carrier) hits[i].object = nullptr;
        for (int i = 0; i < surface.Size(); ++i) hits.Append() = surface[i];
    }
    float entry = 1.0f;
    for (int i = 0; i < hits.Size(); ++i)
        if (hits[i].object && hits[i].object != this && std::isfinite(hits[i].under))
            entry = std::min(entry, std::clamp(hits[i].under, 0.0f, 1.0f));
    if (entry >= 1.0f)
        return muzzle;
    const Vector3 barrel = muzzle - pivot;
    const float length = barrel.Size();
    // Start on the shooter's side; do not teleport through an obstructing wall.
    // A pivot already inside geometry conservatively starts there and hits it.
    return pivot + barrel * std::max(0.0f, entry - (length > .001f ? .02f / length : 0.0f));
}

void Man::AimHeadForward()
{
    _headYRotWanted = 0;
    _headXRotWanted = 0;
}

bool Man::AimObserver(Vector3Par direction)
{
    AimHead(direction);
    return false;
}

void Man::AimHead(Vector3Par direction)
{
    Vector3 relDir(VMultiply, DirWorldToModel(), direction);
    if (GetHierachyParent())
        relDir = WorldTransform().InverseRotation().Rotate(direction);
    // compensate for aiming (is applied before head)
    relDir = GunTransform().InverseRotation().Rotate(relDir);
    relDir = HeadAimBasis().InverseRotation().Rotate(relDir);

    float yRotWanted = -atan2(relDir.X(), relDir.Z());
    float sizeXZ = sqrt(Square(relDir.X()) + Square(relDir.Z()));
    float xRotWanted = atan2(relDir.Y(), sizeXZ);

    // limit with natural head limits
    // the more y rot, the less x rot enabled
    const float maxYRot = H_PI / 2;
    if (!QIsManual())
    {
        Limit(yRotWanted, Type()->_minHeadTurnAI, Type()->_maxHeadTurnAI);
    }
    Limit(yRotWanted, -maxYRot, +maxYRot);
    float yRotF = fabs(yRotWanted) * (1.0f / maxYRot);
    float maxXRot = (1 - yRotF) * H_PI / 4;
    Limit(xRotWanted, -maxXRot, +maxXRot);

    _headYRotWanted = yRotWanted;
    _headXRotWanted = xRotWanted;
}

void Man::AimHeadAI(Vector3Par direction, float deltaT)
{
    if (_lookTargetTimeLeft > 0)
    {
        AimHead(direction);
    }
    else
    {
        if (direction.Distance2(Direction()) < Square(0.05f))
        {
            // when nearly forward, shorten the forward-look phase
            _lookForwardTimeLeft -= 2 * deltaT;
        }
        AimHeadForward();
    }
}

const static Vector3 GrenadeDir = Vector3(0, 0.4f, 1).Normalized();
const float GrenadeAtan2 = atan2(GrenadeDir.Y(), GrenadeDir.SizeXZ());

void Man::AimWeaponAI(int weapon, Vector3Par direction, float deltaT)
{
    if (weapon < 0 || weapon >= NMagazineSlots())
        return;

    AimHeadAI(direction, deltaT);

    SelectWeapon(weapon);
    Vector3 relDir(VMultiply, DirWorldToModel(), direction);

    // Cargo's own transform is not its animated vehicle-seat frame.
    if (GetHierachyParent())
        relDir = WorldTransform().InverseRotation().Rotate(direction);

    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    if (!magazine)
    {
        return;
    }

    // calculate current gun direction
    // compensate for neutral gun position

    float inacc = RifleInaccuracy() * GetInvAbility();

    // calculate actual neutral rotation
    // for this: animate gun points as necessary
    float yRotWanted = -atan2(relDir.X(), relDir.Z());
    float sizeXZ = sqrt(Square(relDir.X()) + Square(relDir.Z()));
    float xRotWanted = atan2(relDir.Y(), sizeXZ);

    const WeaponModeType* mode = GetWeaponMode(weapon);
    const AmmoType* ammo = mode ? mode->_ammo : nullptr;
    const MagazineType* mag = magazine->_type;

    if (const auto* seat = GetActiveCargoWeaponSeat())
    {
        constexpr float radians = H_PI / 180.0f;
        yRotWanted = std::remainder(yRotWanted + seat->azimuth * radians, 2 * H_PI);
        Limit(yRotWanted, -seat->halfAngle * radians, seat->halfAngle * radians);
        Limit(xRotWanted, seat->minElevation * radians, seat->maxElevation * radians);
    }

    if (ammo->_simulation == AmmoShotShell && mag->_initSpeed < 30)
    {
        xRotWanted -= GrenadeAtan2;
    }

    float ability = GetAbility();
    float weaponDexterity = 1;

    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        const WeaponType* info = GetMagazineSlot(weapon)._weapon;
        if (info)
        {
            weaponDexterity = info->_dexterity;
        }
    }

    const auto* cargoSeat = GetActiveCargoWeaponSeat();
    // A fixed passenger cannot turn the whole body like an on-foot soldier.
    // Content can permit faster aim tracking, not stabilisation or less dispersion.
    const float trackingRate = cargoSeat ? cargoSeat->AITrackingRate() : 0.2f;
    float maxSpeed = ability * trackingRate * deltaT * weaponDexterity;
    float delta;

    float coef = 0.5f;
    xRotWanted += _aimInaccuracyX * coef;
    yRotWanted += _aimInaccuracyY * coef;

    Limit(xRotWanted, Type()->_minGunElev * 1.5f, Type()->_maxGunElev * 1.5f);
    Limit(yRotWanted, Type()->_minGunTurnAI * 1.5f, Type()->_maxGunTurnAI * 1.5f);

    delta = yRotWanted - _gunYRotWanted;
    saturate(delta, -maxSpeed, +maxSpeed);
    _gunYRotWanted += delta;

    delta = xRotWanted - _gunXRotWanted;
    saturate(delta, -maxSpeed, +maxSpeed);
    _gunXRotWanted += delta;

    if (IsFirePrepare())
    {
        // prepare mode skips _gunTrans recalc and keeps max error to avoid
        // accurate aiming that would break the transition to fire mode
        float maxAimInacc = floatMin(inacc, 0.2f);
        float maxDistIA = (GetInvAbility() - 1) * 0.1f;

        _aimInaccuracyX = maxAimInacc;
        _aimInaccuracyY = maxAimInacc;
        _aimInaccuracyDist = maxDistIA;
    }
    else
    {
        float iTime = Glob.time - _lastInaccuracyTime;
        saturateMin(iTime, 2);
        while ((iTime -= 0.1f) >= 0)
        {
            float maxAimInacc = floatMin(inacc, 0.2f);
            float randX = GRandGen.RandomValue() - 0.5f;
            float randY = GRandGen.RandomValue() - 0.5f;
            _aimInaccuracyX += randX * inacc * 2;
            _aimInaccuracyY += randY * inacc * 2;
            saturate(_aimInaccuracyX, -maxAimInacc, +maxAimInacc);
            saturate(_aimInaccuracyY, -maxAimInacc, +maxAimInacc);
            _lastInaccuracyTime = Glob.time;
        }

        float dTime = Glob.time - _lastInaccuracyDistTime;
        while ((dTime -= 1.0f) >= 0)
        {
            float maxDistIA = (GetInvAbility() - 1) * 0.1f;
            float randZ = GRandGen.RandomValue() - 0.5f;
            _aimInaccuracyDist += randZ * 0.25f;
            saturate(_aimInaccuracyDist, -maxDistIA, +maxDistIA);
            _lastInaccuracyDistTime = Glob.time;
        }
    }
}

void Man::AimWeaponAI(int weapon, Target* target, float deltaT)
{
    if (weapon < 0)
    {
        if (NMagazineSlots() <= 0)
        {
            return;
        }
        weapon = 0;
    }

    Vector3 dir;
    if (!CalculateAimWeapon(weapon, dir, target))
    {
        return;
    }
    _fire.SetTarget(CommanderUnit(), target);
    AimWeaponAI(weapon, dir, deltaT);
}

void Man::AimWeaponManDir(int weapon, Vector3Par direction)
{
    AimWeapon(weapon, direction);
}

void Man::SimulateHUD(CameraType camType, float deltaT) {}

void Man::AimWeaponManSpeed(int weapon, float moveX, float moveY) {}

bool Man::AimWeapon(int weapon, Vector3Par direction)
{
    AimHead(direction);

    if (QIsManual() && InputSubsystem::Instance().IsLookAroundEnabled())
    {
        // no weapon aiming when looking around
        return false;
    }
    SelectWeapon(weapon);
    Vector3 relDir(VMultiply, DirWorldToModel(), direction);
    if (GetHierachyParent())
        relDir = WorldTransform().InverseRotation().Rotate(direction);

    const WeaponModeType* mode = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponMode(weapon) : nullptr;
    const AmmoType* aType = mode ? mode->_ammo : nullptr;

    float inacc = RifleInaccuracy() * GetInvAbility();

    float yRotWanted = -atan2(relDir.X(), relDir.Z());
    float sizeXZ = sqrt(Square(relDir.X()) + Square(relDir.Z()));
    float xRotWanted = atan2(relDir.Y(), sizeXZ);

    const auto* cargoSeat = GetActiveCargoWeaponSeat();
    if (cargoSeat)
    {
        yRotWanted = std::remainder(yRotWanted + cargoSeat->azimuth * (H_PI / 180.0f), 2 * H_PI);
    }

    const float coef = 0.25f;
    const float invCoef = 1 / coef;

    float minInaccY = floatMin(0, (Type()->_minGunTurn - yRotWanted) * invCoef);
    float maxInaccY = floatMax(0, (Type()->_maxGunTurn - yRotWanted) * invCoef);

    saturate(_aimInaccuracyY, minInaccY, maxInaccY);

    float inaccX = _aimInaccuracyX * coef;
    float inaccY = _aimInaccuracyY * coef;

    _gunXRotWanted = xRotWanted + inaccX;
    _gunYRotWanted = yRotWanted + inaccY;
    if (cargoSeat)
    {
        constexpr float radians = H_PI / 180.0f;
        Limit(_gunYRotWanted, -cargoSeat->halfAngle * radians, cargoSeat->halfAngle * radians);
        Limit(_gunXRotWanted, cargoSeat->minElevation * radians, cargoSeat->maxElevation * radians);
    }

    float iTime = Glob.time - _lastInaccuracyTime;
    while ((iTime -= 0.2f) >= 0)
    {
        float randX = GRandGen.RandomValue() - 0.5f;
        float randY = GRandGen.RandomValue() - 0.5f;
        _aimInaccuracyX += randX * inacc;
        _aimInaccuracyY += randY * inacc;
        saturate(_aimInaccuracyX, -inacc, +inacc);
        saturate(_aimInaccuracyY, -inacc, +inacc);
        _lastInaccuracyTime = Glob.time;
    }
    _aimInaccuracyDist = 0;
    if (_forceFireWeapon >= 0)
    {
        // Note: create different function for forceFire path

        if (aType)
        {
            switch (aType->_simulation)
            {
                case AmmoShotPipeBomb:
                case AmmoShotTimeBomb:
                case AmmoShotMine:
                case AmmoShotLaser:
                    return true;
            }
        }
        float f = GetLimitGunMovement();
        Limit(_gunXRotWanted, Type()->_minGunElev * f, Type()->_maxGunElev * f);
        Limit(_gunYRotWanted, Type()->_minGunTurnAI * f, Type()->_maxGunTurnAI * f);
        return (fabs(_gunXRotWanted - _gunXRot) < 0.01f && fabs(_gunYRotWanted - _gunYRot) < 0.01f);
    }
    return true;
}

bool Man::AimWeaponForceFire(int weapon)
{
    Vector3 dir = Direction();
    dir[1] = 10;
    // different direction depending on weapon type
    const WeaponModeType* mode = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponMode(weapon) : nullptr;
    if (!mode)
    {
        return false;
    }
    const MagazineSlot& slot = GetMagazineSlot(weapon);
    const AmmoType* aType = mode->_ammo;
    const Magazine* magazine = slot._magazine;
    if (!magazine)
    {
        return false;
    }
    const MagazineType* aInfo = magazine->_type;
    if (aType)
    {
        switch (aType->_simulation)
        {
            case AmmoShotPipeBomb:
            case AmmoShotTimeBomb:
            case AmmoShotMine:
                return true;
            case AmmoShotLaser:
                return false;
            case AmmoShotShell:
                if (aInfo->_initSpeed < 30)
                {
                    dir[1] = 0.5f;
                }
                else
                {
                    dir[1] = 1;
                }
                break;
        }
    }
    dir.Normalize();
    return AimWeapon(_currentWeapon, dir);
}

bool Man::CalculateAimWeapon(int weapon, Vector3& dir, Target* target)
{
    if (weapon < 0 || weapon >= NMagazineSlots() || !target)
    {
        return false;
    }

    const MagazineSlot& slot = GetMagazineSlot(weapon);

    const Magazine* magazine = slot._magazine;
    if (!magazine)
    {
        return false;
    }
    const MagazineType* aInfo = magazine->_type;
    if (!aInfo)
    {
        return false;
    }
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode)
    {
        return false;
    }
    Vector3 tgtPos = target->LandAimingPosition() + CombatCoverAimOffset(weapon, target->idExact);
    const bool attached = GetHierachyParent() != nullptr;
    const Matrix4 aimFrame = attached ? WorldTransform() : Transform();
    float dist = tgtPos.Distance(attached ? aimFrame.Position() : Position());
    float distFactor = dist < 40 ? 0 : dist - 40;

    dist += _aimInaccuracyDist * distFactor;
    saturateMax(dist, 10);
    float time = dist * aInfo->_invInitSpeed;
    float balFactor = 0.5f * G_CONST;
    float leadFactor = 1;
    if (mode && mode->_ammo)
    {
        switch (mode->_ammo->_simulation)
        {
            case AmmoShotBullet:
                break;
            case AmmoShotShell:
                if (aInfo->_initSpeed < 30)
                {
                    time *= 1.3f;
                }
                else
                {
                    time *= 1.1f;
                }
                break;
            case AmmoShotMissile:
                time = dist / mode->_ammo->maxSpeed + 0.1f;
                balFactor *= 0.37f;
                leadFactor = 1.4f;
                break;
            default:
                time = 0;
                break;
        }
    }
    else
    {
        time = 0;
    }
    saturateMin(time, 4);
    Vector3 myPos = attached ? aimFrame.FastTransform(GetWeaponPoint(weapon))
                            : PositionModelToWorld(GetWeaponPoint(weapon));

    float fall = Square(time) * balFactor;

    // Drag-correct drop and flight time for the ordinary bullet case, replacing the vacuum
    // parabola above. Deliberately narrow:
    //
    //  * ONLY AmmoShotBullet. The shell and missile branches above carry hand-tuned fudge factors
    //    (time *= 1.3 for slow shells, balFactor *= 0.37 and leadFactor 1.4 for missiles) that
    //    encode more than ballistics -- launcher behaviour, gameplay feel. Replacing those with
    //    physics is a separate, evidence-backed decision, not a side effect of this one.
    //  * `dist` here has ALREADY had _aimInaccuracyDist folded in above, so the solve inherits the
    //    unit's ability-based range error exactly as the old formula did. AI skill is untouched.
    //  * `time` feeds the target-lead term below, so taking both numbers from one solve keeps
    //    drop and lead consistent -- with drag, a round is in the air LONGER than v0 suggests, so
    //    the old code under-led as well as under-elevated.
    if (Poseidon::Ballistics::DragCorrectAimEnabled() && mode && mode->_ammo &&
        mode->_ammo->_simulation == AmmoShotBullet && aInfo->_initSpeed > 0.0f)
    {
        const Poseidon::Ballistics::ShellParams shell = Poseidon::Ballistics::ShellParamsFor(*mode->_ammo);
        const Poseidon::Ballistics::LevelShot shot =
            Poseidon::Ballistics::SolveLevelShot(shell, aInfo->_initSpeed, dist);
        if (shot.valid)
        {
            fall = shot.drop;
            time = shot.time;
            saturateMin(time, 4);
        }
    }

    tgtPos[1] += fall;

    // Cargo fires from the current attached muzzle, not a walking position
    // predicted 0.2 seconds ahead. Match translation AND rotation inherited by
    // FireMGun, or fast vehicles introduce metres of systematic aim error.
    if (attached)
        myPos += AttachedPointSpeed(myPos) * time;
    else
        myPos += Speed() * 0.2f;

    Vector3 speedEst = target->speed;
    if (aInfo)
    {
        float maxLead = aInfo->_maxLeadSpeed * GetAbility();
        LimitLead(speedEst, maxLead);
        tgtPos += speedEst * time * leadFactor;
    }

    dir = tgtPos - myPos;
    return true;
}

bool Man::AimWeapon(int weapon, Target* target)
{
    Vector3 dir;
    if (!CalculateAimWeapon(weapon, dir, target))
    {
        return false;
    }
    _fire.SetTarget(CommanderUnit(), target);
    return AimWeapon(weapon, dir);
}

void Man::AdjustWeapon(int weapon, CameraType camType, float fov, Vector3& camDir)
{
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return;
    }

    const MagazineSlot& mag = GetMagazineSlot(weapon);
    const Magazine* magazine = mag._magazine;
    if (!magazine)
    {
        return;
    }
    const MagazineType* aInfo = magazine->_type;
    if (!aInfo)
    {
        return;
    }

    const MuzzleType* muzzle = mag._muzzle;

    float distance = Interpolativ(fov, muzzle->_opticsZoomMin, muzzle->_opticsZoomMax, muzzle->_distanceZoomMin,
                                  muzzle->_distanceZoomMax);

    // The PLAYER's sight zeroing: `distance` is what the sights are set for (derived from zoom),
    // and the barrel is raised by the round's drop over that distance.
    //
    // This used to be a vacuum parabola -- fall = 0.5 * g * (d/v0)^2, expressed per metre -- which
    // assumes the round still carries its muzzle velocity all the way out. It does not: these
    // rounds fly with drag (ShotShell::Simulate). So the sights under-elevated, and the further
    // the zeroing the worse, which is the player half of the same defect the AI had.
    const WeaponModeType* mode = GetWeaponMode(weapon);
    float fallPerM = 0.0f;
    bool solved = false;
    if (Poseidon::Ballistics::DragCorrectAimEnabled() && mode && mode->_ammo && distance > 0.0f)
    {
        const Poseidon::Ballistics::ShellParams shell = Poseidon::Ballistics::ShellParamsFor(*mode->_ammo);
        const Poseidon::Ballistics::LevelShot shot =
            Poseidon::Ballistics::SolveLevelShot(shell, aInfo->_initSpeed, distance);
        if (shot.valid)
        {
            // drop/distance is the slope to add to a unit direction's vertical component --
            // the same quantity the old `fallPerM` was, just measured rather than assumed.
            fallPerM = shot.drop / distance;
            solved = true;
        }
    }
    if (!solved)
    {
        // No ammo type, unreachable range, or the lever is off: the original closed form.
        const float time = distance * aInfo->_invInitSpeed;
        fallPerM = time * aInfo->_invInitSpeed * 0.5f * G_CONST;
    }

    Vector3 relDir = DirectionWorldToModel(camDir);
    relDir[1] += fallPerM;

    camDir = DirectionModelToWorld(relDir);
}

Vector3 Man::GetWeaponRelDirection(int weapon) const
{
    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        int weaponIndex = -1;
        const WeaponType* info = GetMagazineSlot(weapon)._weapon;
        if (info->_weaponType & MaskSlotPrimary)
        {
            weaponIndex = Type()->_priWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotSecondary)
        {
            weaponIndex = Type()->_secWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotHandGun)
        {
            weaponIndex = Type()->_handGunIndex;
        }
        if (weaponIndex >= 0)
        {
            Shape* proxyContainer = _shape->MemoryLevel();
            const ProxyObject& proxy = proxyContainer->Proxy(weaponIndex);

            const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;
            Vector3Val dir = muzzle->_muzzleDir;

            Matrix4Val animTrans = AnimateProxyMatrix(_shape->FindMemoryLevel(), proxy);
            return animTrans.Rotate(dir);
        }
        // check for hand grenades
        const WeaponModeType* mode = GetWeaponMode(weapon);
        const AmmoType* ammo = mode ? mode->_ammo : nullptr;
        if (ammo && ammo->_simulation == AmmoShotShell)
        {
            return GunTransform().Rotate(GrenadeDir);
        }
    }

    return GunTransform().Direction();
}

Matrix4 Man::GetWeaponRelTransform(int weapon) const
{
    // Arma 2 3D sights: from the weapon model's "eye" memory point along the barrel, with
    // the weapon placed exactly as the first-person LOD draws it, so the camera lines up
    // with the sights on screen. The proxy below is the memory LOD's placeholder, whose
    // "pilot" point no Arma weapon defines.
    if (weapon == _currentWeapon && Optics3DSelected())
    {
        const MagazineSlot& slot = GetMagazineSlot(weapon);
        Matrix4 held;
        const bool found = HeldWeaponTransform(Type()->_insideView, slot._weapon, held);
        // the muzzle's own camera point (an Arma 1 M203's "GL eye"), else the weapon's "eye"
        Vector3 eyePos = slot._muzzle->_hasArmaEye ? slot._muzzle->_armaEyePos : slot._weapon->_eyePos;
        // Arma 3: an optic on the top slot (ACO, Holo, RCO) is looked through, not the iron
        // sight it stands over
        if (!slot._muzzle->_hasArmaEye && Arma1Compat::Generation() >= 3)
            A3OpticEye(slot._weapon, eyePos);
        Vector3 dir = found ? held.Rotate(slot._muzzle->_muzzleDir) : VZero;
        const float len = dir.Size();
        // The first few per process: where the sights put the camera (T06's view through
        // the M4's EOTech came out black where C2B's, the same weapon, did not).
        static int logged = 0;
        if (logged < 3)
        {
            logged++;
            const Vector3 eye = found ? held.FastTransform(eyePos) : VZero;
            LOG_INFO(Graphics,
                     "A2 3D sights: proxy {} eye {:.3f},{:.3f},{:.3f} dir {:.3f},{:.3f},{:.3f} (|muzzle dir| {:.3f}) up "
                     "{:.3f},{:.3f},{:.3f} model eye {:.3f},{:.3f},{:.3f} move {}",
                     found ? "found" : "MISSING", eye.X(), eye.Y(), eye.Z(), dir.X(), dir.Y(), dir.Z(),
                     slot._muzzle->_muzzleDir.Size(), held.DirectionUp().X(), held.DirectionUp().Y(),
                     held.DirectionUp().Z(), slot._weapon->_eyePos.X(), slot._weapon->_eyePos.Y(),
                     slot._weapon->_eyePos.Z(), (const char*)Type()->GetMoveName(_primaryMove.id));
        }
        // A muzzle without its two memory points has no direction: aim along the weapon
        // proxy instead of building a camera from a zero vector.
        if (found && !(len > 1e-3f))
            dir = held.Direction(), dir.Normalize();
        else if (found)
            dir = dir * (1.0f / len);
        if (found && dir.SquareSize() > 0.5f)
        {
            Vector3 eye = held.FastTransform(eyePos);
            Vector3 up = held.DirectionUp();
            // On the move the camera follows the bobbing weapon with a short lag (0.15 s);
            // standing still it is the weapon's own line, unsmoothed, so the sights stay exact.
            const float now = Glob.time.toFloat();
            const float dt = _sightSmoothTime < 0 ? 1.0f : now - _sightSmoothTime;
            _sightSmoothTime = now;
            const float speed = Speed().Size();
            if (dt <= 0 && speed > 0.3f)
            {
                // asked again within the frame: the same smoothed camera
                eye = _sightEyeSmooth;
                dir = _sightDirSmooth;
                up = _sightUpSmooth;
            }
            else if (dt < 0.5f && speed > 0.3f)
            {
                const float tau = 0.15f * std::min(1.0f, (speed - 0.3f) / 1.0f);
                const float a = tau > 1e-3f ? 1.0f - std::exp(-dt / tau) : 1.0f;
                eye = _sightEyeSmooth + (eye - _sightEyeSmooth) * a;
                dir = (_sightDirSmooth + (dir - _sightDirSmooth) * a).Normalized();
                up = (_sightUpSmooth + (up - _sightUpSmooth) * a).Normalized();
            }
            _sightEyeSmooth = eye;
            _sightDirSmooth = dir;
            _sightUpSmooth = up;
            Matrix4 trans;
            trans.SetDirectionAndUp(dir, up);
            trans.SetPosition(eye);
            return trans;
        }
    }
    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        int weaponIndex = -1;
        const WeaponType* info = GetMagazineSlot(weapon)._weapon;
        if (info->_weaponType & MaskSlotPrimary)
        {
            weaponIndex = Type()->_priWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotSecondary)
        {
            weaponIndex = Type()->_secWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotHandGun)
        {
            weaponIndex = Type()->_handGunIndex;
        }
        if (weaponIndex >= 0)
        {
            Shape* proxyContainer = _shape->MemoryLevel();
            const ProxyObject& proxy = proxyContainer->Proxy(weaponIndex);

            const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;
            Vector3Val dir = muzzle->_muzzleDir;

            ProxyWeapon* weaponObj = dyn_cast<ProxyWeapon, Object>(proxy.obj);
            if (weaponObj)
            {
                Vector3Val pos = weaponObj->Type()->GetCameraPos();

                Matrix4Val animTrans = AnimateProxyMatrix(_shape->FindMemoryLevel(), proxy);
                Matrix4 trans;
                trans.SetDirectionAndUp(animTrans.Rotate(dir), animTrans.DirectionUp());
                trans.SetPosition(animTrans.FastTransform(pos));
                return trans;
            }
        }
    }

    // fall back to eye position (binoculars, etc.)
    int level = _shape->FindMemoryLevel();
    Vector3 pos;
    int selIndex = Type()->_pilotPoint;
    if (selIndex < 0)
    {
        pos = VZero;
    }
    else
    {
        const Selection& sel = _shape->LevelOpaque(level)->NamedSel(selIndex);
        pos = AnimatePoint(level, sel[0]);
    }

    Matrix4 trans;
    trans.SetPosition(pos);
    trans.SetOrientation(GunTransform().Orientation());
    return trans;
}

Matrix4 Man::HeadAimBasis() const
{
    if (!GetActiveCargoWeaponSeat())
        return MIdentity;
    Matrix4 head(MDirection, -VAside, VUp);
    AnimateMatrix(head, Type()->_headOnlyWeight);
    head.SetPosition(VZero);
    return head;
}

Vector3 Man::GetEyeDirection() const
{
    if (GetActiveCargoWeaponSeat())
    {
        // The authored seat turns the torso/head away from model-forward.
        // Match the head bone's RTM -> head -> aiming -> world composition,
        // rather than making a side-facing passenger observe through his back.
        const Matrix4 head = HeadAimBasis();
        return WorldTransform().Rotate(GunTransform().Rotate(_headTrans.Rotate(head.Direction()))).Normalized();
    }
    Vector3 dir = _headTrans.Direction();
    dir = GunTransform().Rotate(dir);
    if (GetHierachyParent())
        return WorldTransform().Rotate(dir);
    DirectionModelToWorld(dir, dir);
    return dir;
}

Matrix3 Man::GetHeadRelOrientation() const
{
    return GunTransform().Orientation();
}

Vector3 Man::GetWeaponDirection(int weapon) const
{
    Vector3 dir = GetWeaponRelDirection(weapon);
    if (GetHierachyParent())
        return WorldTransform().Rotate(dir);
    DirectionModelToWorld(dir, dir);
    return dir;
}

Vector3 Man::GetHeadCenter() const
{
    int sel = Type()->_headAxisPoint;
    if (sel < 0)
    {
        return VZero;
    }
    int level = _shape->FindMemoryLevel();
    if (level < 0)
    {
        return VZero;
    }
    return AnimatePoint(level, sel);
}

Vector3 Man::GetWeaponCenter(int weapon) const
{
    int sel = Type()->_aimingAxisPoint;
    if (sel < 0)
    {
        return VZero;
    }
    int level = _shape->FindMemoryLevel();
    if (level < 0)
    {
        return VZero;
    }
    return AnimatePoint(level, sel);
}

Vector3 Man::GetWeaponPoint(int weapon) const
{
    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        int weaponIndex = -1;
        const WeaponType* info = GetMagazineSlot(weapon)._weapon;
        if (info->_weaponType & MaskSlotPrimary)
        {
            weaponIndex = Type()->_priWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotSecondary)
        {
            weaponIndex = Type()->_secWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotHandGun)
        {
            weaponIndex = Type()->_handGunIndex;
        }
        if (weaponIndex >= 0)
        {
            Shape* proxyContainer = _shape->MemoryLevel();
            const ProxyObject& proxy = proxyContainer->Proxy(weaponIndex);
            Matrix4 animTrans = AnimateProxyMatrix(_shape->FindMemoryLevel(), proxy) *
                                HeldModelPointCorrection(proxy, info);

            const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;
            Vector3Val pos = muzzle->_muzzlePos;

            return animTrans.FastTransform(pos);
        }
    }
    return PositionWorldToModel(AimingPosition());
}

Vector3 Man::GetWeaponBarrelDirection(int weapon) const
{
    if (weapon < 0 || weapon >= NMagazineSlots()) return VZero;
    const WeaponType* info = GetMagazineSlot(weapon)._weapon;
    const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;
    if (!info || !muzzle) return VZero;
    int weaponIndex = -1;
    if (info->_weaponType & MaskSlotPrimary) weaponIndex = Type()->_priWeaponIndex;
    else if (info->_weaponType & MaskSlotSecondary) weaponIndex = Type()->_secWeaponIndex;
    else if (info->_weaponType & MaskSlotHandGun) weaponIndex = Type()->_handGunIndex;
    if (weaponIndex < 0) return VZero;
    Shape* proxyContainer = _shape->MemoryLevel();
    if (!proxyContainer) return VZero;
    const ProxyObject& proxy = proxyContainer->Proxy(weaponIndex);
    const Matrix4 animTrans = AnimateProxyMatrix(_shape->FindMemoryLevel(), proxy);
    Vector3 dir = animTrans.Rotate(muzzle->_muzzleDir);
    if (dir.SquareSize() < 1e-8f) return VZero;
    dir.Normalize();
    return dir;
}

bool Man::GetWeaponCartridgePos(int weapon, Matrix4& pos, Vector3& vel) const
{
    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        int weaponIndex = -1;
        const WeaponType* info = GetMagazineSlot(weapon)._weapon;
        if (info->_weaponType & MaskSlotPrimary)
        {
            weaponIndex = Type()->_priWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotSecondary)
        {
            weaponIndex = Type()->_secWeaponIndex;
        }
        else if (info->_weaponType & MaskSlotHandGun)
        {
            weaponIndex = Type()->_handGunIndex;
        }
        if (weaponIndex >= 0)
        {
            Shape* proxyContainer = _shape->MemoryLevel();
            const ProxyObject& proxy = proxyContainer->Proxy(weaponIndex);

            Matrix4 animTrans = AnimateProxyMatrix(_shape->FindMemoryLevel(), proxy) *
                                HeldModelPointCorrection(proxy, info);

            const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;

            if (muzzle->_cartridgeOutPosIndex < 0 || muzzle->_cartridgeOutEndIndex < 0)
            {
                return false;
            }

            Vector3Val cDir = muzzle->_muzzleDir;
            Vector3Val cPos = muzzle->_cartridgeOutPos;
            Vector3Val cVel = muzzle->_cartridgeOutVel;

            float randomSpd = GRandGen.RandomValue() * 0.5f + 0.75f;

            Matrix4 trans;
            trans.SetDirectionAndUp(cDir, VUp);
            trans.SetPosition(cPos);
            // Note: consider precalculating trans in MuzzleType

            pos = animTrans * trans;
            vel = animTrans.Rotate(cVel * randomSpd);

            return true;
        }
    }
    LOG_DEBUG(Physics, "cartridge pos from no known weapon");
    return base::GetWeaponCartridgePos(weapon, pos, vel);
}

void Man::SelectPrimaryWeapon()
{
    int index = FindWeaponType(MaskSlotPrimary);
    if (index >= 0)
    {
        const WeaponType* weapon = GetWeaponSystem(index);
        for (int i = 0; i < NMagazineSlots(); i++)
        {
            if (GetMagazineSlot(i)._weapon == weapon)
            {
                SelectWeapon(i);
                break;
            }
        }
    }
}

void Man::SelectHandGunWeapon()
{
    int index = FindWeaponType(MaskSlotHandGun);
    if (index >= 0)
    {
        const WeaponType* weapon = GetWeaponSystem(index);
        for (int i = 0; i < NMagazineSlots(); i++)
        {
            if (GetMagazineSlot(i)._weapon == weapon)
            {
                SelectWeapon(i);
                break;
            }
        }
    }
}

void Man::FireAttemptWhenNotPossible()
{
    ActionMap* map = Type()->GetActionMap(_primaryMove.id);
    MoveId moveWanted = map->GetAction(ManActFireNotPossible);
    if (moveWanted != MoveIdNone)
    {
        if (IsHandGunSelected() && !IsHandGunInMove())
        {
            if (GetActUpDegree() == ManPosStand)
            {
                moveWanted = map->GetAction(ManActHandGunOn);
            }
            else
            {
                SelectPrimaryWeapon();
            }
        }
        _forceMove = MotionPathItem(moveWanted, nullptr);
    }
}

bool Man::ImprovedAutonomousCombat() const
{
    return InfantryCombat::Improved() && GWorld && GWorld->GetMode() != GModeNetware &&
           IsLocal() && Brain() && !Brain()->IsPlayer() && !QIsManual() &&
           !GetHierachyParent() && _forceFireWeapon < 0;
}

bool Man::CombatExplosiveAreaSafe(Vector3Par point, float radius, float delay) const
{
    const AIGroup* group = GetGroup();
    const AICenter* center = group ? group->GetCenter() : nullptr;
    if (!GLandscape || !center || !std::isfinite(radius) || radius < 0 || radius > 250 ||
        !std::isfinite(delay) || delay < 0 || delay > 8)
        return false;
    // Existing damage broad phase reaches 4*indirectHitRange plus body radius.
    // No assumed wall immunity. Include thrower, player and allied other groups.
    if (Position().Distance(point) <= radius + GetRadius() + Speed().Size() * delay)
        return false;
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, point, point, radius + 50 + 150 * delay);
    for (int z = zMin; z <= zMax; ++z)
        for (int x = xMin; x <= xMax; ++x)
        {
            const ObjectListFull* list = GLandscape->GetObjects(z, x).GetList();
            if (!list) continue;
            for (int i = 0; i < list->GetTypeVehicleCount(); ++i)
            {
                const EntityAI* ally = dyn_cast<EntityAI>(list->GetTypeVehicle(i));
                if (!ally || ally == this || ally->IsDammageDestroyed() || !center->IsFriendly(ally->GetTargetSide()))
                    continue;
                const float reach = ally->Speed().Size() * delay;
                if (ally->Position().Distance(point) <= radius + ally->GetRadius() + reach)
                    return false;
            }
        }
    return true;
}

bool Man::CombatBulletPathSafe(int weapon, Vector3Par origin, Vector3Par direction, unsigned* blockers) const
{
    if (blockers) *blockers = ~0u;
    if (!GLandscape || weapon < 0 || weapon >= NMagazineSlots()) return false;
    const auto& slot = GetMagazineSlot(weapon);
    const Magazine* magazine = slot._magazine;
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!magazine || !magazine->_type || !slot._muzzle || !mode || !mode->_ammo ||
        mode->_ammo->_simulation != AmmoShotBullet) return false;
    const AmmoType* ammo = mode->_ammo;
        const AIGroup* group = GetGroup();
        const AICenter* center = group ? group->GetCenter() : nullptr;
        if (!center) return false;
        const auto shell = Ballistics::ShellParamsFor(*ammo);
        const float dx = mode->_dispersion * slot._muzzle->_aiDispersionCoefX;
        const float dy = mode->_dispersion * slot._muzzle->_aiDispersionCoefY;
        const float spreadSpeed = magazine->_type->_initSpeed * std::sqrt(dx * dx + dy * dy);
        Vector3 wind = VZero;
        if (WindModel::BallisticsEnabled())
        {
            const auto& sample = GWind.Sample();
            wind = Vector3(sample.velocityX, 0, sample.velocityZ);
        }
        // Retain allocation only, never a previous safety result/body snapshot.
        // The simulation thread completes this query without callbacks/re-entry.
        thread_local InfantryCombat::BulletEnvelope path;
        path.Clear();
        const bool supported = InfantryCombat::BulletPathSafe(origin, Speed() + direction * magazine->_type->_initSpeed,
            shell, spreadSpeed, wind, [&](Vector3Par from, Vector3Par to, float time, float envelope) {
                path.Add(from, to, time, envelope);
                if (to.Y() + envelope < GLandscape->SurfaceYAboveWater(to.X(), to.Z()))
                    return InfantryCombat::PathDecision::Ground;
                return InfantryCombat::PathDecision::Continue;
            });
        if (!supported) return false;
        if (blockers) *blockers = 0;
        // Scan the actor population once rather than the same terrain cells at
        // every flight step. This excludes decals and has no radius/speed cutoff
        // that could omit a moving ally. Blocks reject off-path bodies cheaply.
        for (int i = 0, count = GWorld->NVehicles(); i < count; ++i)
        {
            const EntityAI* ally = dyn_cast<EntityAI>(GWorld->GetVehicle(i));
            if (!ally || ally == this || ally->IsDammageDestroyed() || !center->IsFriendly(ally->GetTargetSide()))
                continue;
            // GeometrySphere belongs to GeometryCenter, not the aiming point.
            const auto* shape = ally->GetShape();
            const Vector3 body = shape ? ally->PositionModelToWorld(shape->GeometryCenter()) : ally->Position();
            const float extent = shape ? floatMax(shape->GeometrySphere(), ally->GetRadius()) : ally->GetRadius();
            if (path.Intersects(body, extent, ally->Speed().Size()))
            {
                if (!blockers) return false;
                ++*blockers;
            }
        }
        return !blockers || *blockers == 0;
}

bool Man::FindCombatFiringPosition(Target* target, Vector3& position)
{
    AIUnit* unit = Brain();
    if (!ImprovedAutonomousCombat() || !target || !target->idExact || !unit ||
        !unit->IsFireEnabled(target) || (unit->GetAIDisabled() & AIUnit::DAMove) ||
        unit->GetState() == AIUnit::Stopped || unit->GetState() == AIUnit::Stopping ||
        _externalMove.id != MoveIdNone || !target->IsKnownBy(unit) || target->lastSeen < Glob.time - 2 ||
        !_combatLaneWait.ShouldYield(Glob.time.toFloat(), target->idExact.GetLink()) ||
        Glob.time.toFloat() < _combatRepositionAfter) return false;
    _combatRepositionAfter = Glob.time.toFloat() + 1.5f +
        0.07f * (static_cast<unsigned>(fabs(Position().X()) + fabs(Position().Z())) % 17);
    const int weapon = _fire._fireMode;
    const WeaponModeType* mode = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponMode(weapon) : nullptr;
    if (!mode || !mode->_ammo || mode->_ammo->_simulation != AmmoShotBullet) return false;
    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    if (!magazine || !magazine->_type) return false;
    // Bound planning work globally as well as per soldier; dense missions must
    // not evaluate hundreds of full trajectories on a single simulation tick.
    static float budgetTime = -1;
    static int candidates = 0;
    const float now = Glob.time.toFloat();
    if (budgetTime != now) { budgetTime = now; candidates = 0; }
    if (candidates >= 4) return false;
    ++candidates;
    ++_combatRepositionProbes;
    const Vector3 targetPos = target->LandAimingPosition();
    Vector3 forward = targetPos - Position();
    forward[1] = 0;
    if (forward.SquareSize() < 4) return false;
    forward.Normalize();
    const Vector3 right(forward.Z(), 0, -forward.X());
    const unsigned probe = _combatRepositionCandidate++ % 12;
    const float sign = ((probe + unit->ID()) & 1) ? 1.0f : -1.0f;
    const float radius = 8.0f + 8.0f * (probe / 2);
    position = Position() + right * (sign * radius) - forward * (radius * 0.25f);
    if (probe >= 8)
    {
        const float advance = floatMin(16.0f + 16.0f * ((probe - 8) / 2),
            floatMax(0.0f, std::sqrt((targetPos - Position()).SquareSizeXZ()) - 8.0f));
        position = Position() + forward * advance + right * (sign * 8.0f);
    }
    const Vector3 proposed = position;
    if (!unit->FindNearestEmpty(position) || position.Distance2(proposed) > Square(3.0f)) return false;
    position[1] = GLandscape->RoadSurfaceYAboveWater(position.X(), position.Z());
    // Infantry GetCombatHeight() is a legacy zero-valued range hint, not a
    // muzzle height. Translate the actual current weapon point to the candidate.
    const Vector3 origin = position + PositionModelToWorld(GetWeaponPoint(weapon)) - Position();
    if (GLandscape->Visible(origin, this, target->idExact, 0.9f, ObjIntersectFire) < 0.63f) return false;
    Vector3 direction = targetPos - origin;
    const auto shot = Ballistics::SolveLevelShot(Ballistics::ShellParamsFor(*mode->_ammo),
        magazine->_type->_initSpeed, direction.Size());
    if (!shot.valid) return false;
    direction[1] += shot.drop;
    direction.Normalize();
    unsigned candidateBlockers;
    if (!CombatBulletPathSafe(weapon, origin, direction, &candidateBlockers))
    {
        if (candidateBlockers == ~0u) return false;
        // A crowded ring may have no immediately safe destination. Permit a
        // step that reduces obstruction, keeping the real emission gate closed
        // until the whole trajectory is safe. Otherwise every soldier waits
        // for a perfect opening that nobody is making room for.
        const Vector3 currentOrigin = PositionModelToWorld(GetWeaponPoint(weapon));
        Vector3 currentDirection = targetPos - currentOrigin;
        const auto currentShot = Ballistics::SolveLevelShot(Ballistics::ShellParamsFor(*mode->_ammo),
            magazine->_type->_initSpeed, currentDirection.Size());
        if (!currentShot.valid) return false;
        currentDirection[1] += currentShot.drop;
        currentDirection.Normalize();
        unsigned currentBlockers;
        CombatBulletPathSafe(weapon, currentOrigin, currentDirection, &currentBlockers);
        if (currentBlockers == ~0u || candidateBlockers >= currentBlockers) return false;
    }
    // The caller issues an ordinary autonomous move through the existing
    // group/path planner. This grants neither a teleport nor permission to fire.
    _combatRepositionAfter = now + 8;
    _combatMoveGoal = position;
    _combatMoveTarget = target->idExact.GetLink();
    _combatMoveUntil = now + 10;
    _fireState = FireDone;
    _fireStateDelay = Glob.time + 3;
    ++_combatRepositions;
    return true;
}

float Man::UpdateCombatCoverAim(int weapon, EntityAI* target, Vector3Par muzzle, float visible) const
{
    for (int i = _combatCoverAims.Size() - 1; i >= 0; --i)
        if (_combatCoverAims[i].until <= Glob.time.toFloat() ||
            (_combatCoverAims[i].target == target && _combatCoverAims[i].weapon == weapon))
            _combatCoverAims.Delete(i);
    const auto* mode = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponMode(weapon) : nullptr;
    if (visible >= 0.63f || !ImprovedAutonomousCombat() || !target ||
        !dyn_cast<Man>(target) || !mode || !mode->_ammo || mode->_ammo->_simulation != AmmoShotBullet)
        return visible;
    // A single exposed upper-body sample, only after the normal torso ray fails.
    // Eyes must see it too: a clear muzzle alone must not grant target knowledge.
    Vector3 point = target->CameraPosition() - Vector3(0, 0.08f, 0);
    float eye = GLandscape->Visible(CameraPosition(), point, 0.08f, this, target, ObjIntersectView);
    if (eye < 0.63f) return visible;
    float fire = GLandscape->Visible(muzzle, point, 0.08f, this, target, ObjIntersectFire);
    if (fire < 0.63f) return visible;
    auto& aim = _combatCoverAims[_combatCoverAims.Add()];
    aim.target = target;
    aim.weapon = weapon;
    aim.until = Glob.time.toFloat() + 1.0f;
    return floatMin(eye, fire);
}

Vector3 Man::CombatCoverAimOffset(int weapon, const EntityAI* target) const
{
    if (target && ImprovedAutonomousCombat())
        for (int i = 0; i < _combatCoverAims.Size(); ++i)
        {
            const auto& aim = _combatCoverAims[i];
            if (aim.target == target && aim.weapon == weapon && Glob.time.toFloat() < aim.until)
                return target->CameraPosition() - Vector3(0, 0.08f, 0) - target->AimingPosition();
        }
    return VZero;
}

bool Man::CombatAttackPosition(Target* target, Vector3& position)
{
    if (!ImprovedAutonomousCombat() || !target || !target->idExact || !Brain() ||
        (Brain()->GetAIDisabled() & AIUnit::DAMove) || Brain()->GetState() == AIUnit::Stopped ||
        Brain()->GetState() == AIUnit::Stopping || !Brain()->IsFireEnabled(target) ||
        !target->IsKnownBy(Brain()) || Glob.time - target->lastSeen > 2.0f) return false;
    if (_combatMoveTarget == target->idExact.GetLink() && Glob.time.toFloat() < _combatMoveUntil &&
        Position().Distance2(_combatMoveGoal) > Square(2.0f))
    {
        position = _combatMoveGoal;
        return true;
    }
    return FindCombatFiringPosition(target, position);
}

bool Man::CombatShotSafe(int weapon, const Target* target) const
{
    if (!GLandscape || weapon < 0 || weapon >= NMagazineSlots()) return false;
    const auto& slot = GetMagazineSlot(weapon);
    const Magazine* magazine = slot._magazine;
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!magazine || !magazine->_type || !slot._muzzle || !mode || !mode->_ammo) return false;
    const AmmoType* ammo = mode->_ammo;
    const Vector3 origin = PositionModelToWorld(GetWeaponPoint(weapon));
    const Vector3 direction = GetWeaponDirection(weapon).Normalized();
    if (ammo->_simulation == AmmoShotBullet)
        return CombatBulletPathSafe(weapon, origin, direction);
    if (ammo->_simulation != AmmoShotShell || magazine->_type->_initSpeed >= 30 || ammo->indirectHit <= 0)
        return true;

    // Bounded forward flight using the same drag law. Obstructed throws are
    // withheld. Terrain bounces use the projectile's own bounce response;
    // uncertainty expands the final blast rather than trusting wall shielding.
    if (!target || !target->idExact) return false;
    const auto shell = Ballistics::ShellParamsFor(*ammo);
    const auto& fuseSettings = GrenadeFuse::Get();
    // the fuse the round will really have: stock hand grenades get one too now (AI-XRAY-003)
    const float fuse = GrenadeFuse::FuseSeconds(ammo->explosionTime, ammo->thrown);
    if (fuse > 8 || shell.initTime > 0) return false;
    Vector3 position = origin;
    Vector3 velocity = Speed() + direction * magazine->_type->_initSpeed;
    constexpr float dt = 1.0f / 60;
    float elapsed = 0;
    float uncertainty = 2 + target->posError.Size();
    bool atRest = false;
    for (int step = 0; step < 480; ++step)
    {
        if (atRest || (fuse > 0 && elapsed >= fuse))
            return CombatExplosiveAreaSafe(position,
                4 * ammo->indirectHitRange + uncertainty, floatMax(fuse, elapsed));
        const Vector3 next = position + velocity * dt;
        CollisionBuffer collisions;
        GLandscape->ObjectCollision(collisions, const_cast<Man*>(this), nullptr, position, next, 0, ObjIntersectFire);
        if (collisions.Size() > 0)
        {
            // A contact grenade can safely burst on the intended enemy. A
            // fused throw obstructed by an object remains withheld because its
            // rebound depends on geometry that this terrain predictor omits.
            if (fuse > 0) return false;
            Vector3 contact = next;
            float nearest = next.Distance2(position);
            for (int i = 0; i < collisions.Size(); ++i)
            {
                const auto& hit = collisions[i];
                if (!hit.object) return false;
                const Vector3 point = hit.object->PositionModelToTop(hit.pos);
                if (point.Distance2(position) <= nearest)
                {
                    nearest = point.Distance2(position);
                    contact = point;
                }
            }
            return CombatExplosiveAreaSafe(contact,
                4 * ammo->indirectHitRange + uncertainty, elapsed + dt);
        }
        elapsed += dt;
        float dX, dZ;
        const float ground = GLandscape->SurfaceYAboveWater(next.X(), next.Z(), &dX, &dZ);
        uncertainty += magazine->_type->_initSpeed * dt * mode->_dispersion * 2;
        if (next.Y() <= ground)
        {
            position = next;
            position[1] = ground;
            if (fuse <= 0)
                return CombatExplosiveAreaSafe(position, 4 * ammo->indirectHitRange + uncertainty, elapsed);
            const Vector3 normal = Vector3(-dX, 1, -dZ).Normalized();
            const auto bounce = GrenadeFuse::Bounce(velocity, normal, fuseSettings);
            velocity = bounce.speed;
            atRest = bounce.atRest;
            position += normal * 0.03f;
            uncertainty += 0.25f;
            continue;
        }
        position = next;
        const float drag = Ballistics::DragRetardation(shell.dragModel, shell.airFriction, shell.ballisticCoefficient, velocity.Size());
        const Vector3 acceleration = velocity * (velocity.Size() * drag) - VUp * (shell.coefGravity * G_CONST);
        velocity += acceleration * dt;
    }
    return false;
}

bool Soldier::FireWeapon(int weapon, TargetType* target)
{
    // Vehicle simulation follows the joined AI owner boundary. Unusual callers
    // are guarded rather than borrowing owner access from this method's name.
    const bool modernOwner = GLandscape && GLandscape->ModernSimulationResidencyEnabled() && Foundation::IsMainThread();
    const auto releaseInsertion = [&] {
        ReleaseCargoInsertionInterest(modernOwner, false, [&] {
            GLandscape->ReleaseModernSimulationQuery(*this, Streaming::SimulationQueryPurpose::Fire);
        });
    };
    if (!Brain() || !Brain()->IsInCargo()) releaseInsertion();
    if (GetNetworkManager().IsControlsPaused())
    {
        releaseInsertion();
        return false;
    }
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        releaseInsertion();
        return false;
    }
    if (!IsAbleToFire())
    {
        releaseInsertion();
        return false;
    }

    if (Brain() && Brain()->IsInCargo() && !CargoWeaponLineClear(weapon, true))
        return false;

    if (_waterContact)
    {
        float maxFireDepth = 0.9f;
        if (IsDown())
        {
            maxFireDepth = 0.2f;
        }
        if (_waterDepth > maxFireDepth)
        {
            return false;
        }
    }
    const MagazineSlot& slot = GetMagazineSlot(weapon);
    Magazine* magazine = slot._magazine;
    if (!magazine)
    {
        if (WeaponsDisabled())
        {
            return false;
        }
        if (slot._weapon)
        {
            LOG_DEBUG(Physics, "Fire weapon {}", (const char*)slot._weapon->GetName());
        }
        if (slot._muzzle)
        {
            LOG_DEBUG(Physics, "Fire muzzle {}", (const char*)slot._muzzle->GetName());
        }
        if (slot._mode)
        {
            const WeaponModeType* mode = GetWeaponMode(weapon);
            if (mode)
            {
                LOG_DEBUG(Physics, "Fire mode {} : {}", slot._mode, (const char*)mode->GetName());
            }
            else
            {
                LOG_DEBUG(Physics, "Fire mode {}", slot._mode);
            }
        }
        PlayEmptyMagazineSound(weapon);
        return false;
    }
    const MagazineType* aInfo = magazine ? magazine->_type : nullptr;
    PoseidonAssert(aInfo);
    const WeaponModeType* mode = GetWeaponMode(weapon);
    PoseidonAssert(mode);

    if (!GetWeaponLoaded(weapon))
    {
        if (WeaponsDisabled())
        {
            return false;
        }

        bool playSound = false;
        if (mode->_ammo && mode->_ammo->_simulation != AmmoNone)
        {
            playSound = magazine->_ammo <= 0 || magazine->_reloadMagazine > 0 || IsActionInProgress(MFReload);
        }

        if (playSound)
        {
            PlayEmptyMagazineSound(weapon);
        }
        return false;
    }

    bool fired = false;

    if (!mode->_ammo)
    {
        return false;
    }

    if (ImprovedAutonomousCombat())
    {
        if (!GetAIFireEnabled(GetFireTarget())) return false;
        if (mode->_ammo->_simulation == AmmoShotBullet && magazine->_burstLeft > 0)
        {
            // SimulateWeaponActivity continues bursts without passing AIFire's
            // aimed check. A turn/pose change between rounds must not authorize
            // a fresh shot in the new, unrelated direction. Reuse the existing
            // eligibility threshold; do not tighten accuracy or sample RNG.
            Target* fireTarget = GetFireTarget();
            if (!fireTarget || !fireTarget->idExact || fireTarget->destroyed || fireTarget->idExact != target)
            {
                magazine->_burstLeft = 0; // only un-emitted rounds; consumes no ammo
                _combatLastGate = "burst-target-changed";
                return false;
            }
            if (GetAimed(weapon, fireTarget) < 0.5f) return false;
        }
        if (!CombatShotSafe(weapon, GetFireTarget()))
        {
            if (mode->_ammo->_simulation == AmmoShotBullet) RecordCombatLaneBlocked(GetFireTarget());
            return false;
        }
    }

    switch (mode->_ammo->_simulation)
    {
        case AmmoShotMissile:
        {
            if (!EnableMissile())
            {
                // OP_FORCEFIRE_LOG=1 (see EntityAI::SimulateWeapons): a scripted launcher shot
                // waits here while the soldier's move does not allow a missile.
                static const bool forceFireLog = [] {
                    const char* e = std::getenv("OP_FORCEFIRE_LOG");
                    return e && *e == '1';
                }();
                if (forceFireLog && _forceFireWeapon >= 0)
                {
                    LOG_INFO(AI, "force fire {}: missile not enabled in move {} (factor {:.2f})",
                             (const char*)GetDebugName(), (const char*)Type()->GetMoveName(_primaryMove.id),
                             _primaryFactor);
                }
                return false;
            }
            // check relative missile direction
            // should be forward animated with GunTransform

            Vector3 dir = GetWeaponRelDirection(weapon);

            fired = FireMissile(weapon, GetWeaponPoint(weapon), dir, dir * SlotInitSpeed(aInfo, GetMagazineSlot(weapon)._muzzle), target);
        }
        break;
        case AmmoShotStroke:
            if (!IsActionInProgress(MFThrowGrenade))
            {
                MoveId moveWanted = MoveId(MoveIdNone);
                ActionMap* map = Type()->GetActionMap(_primaryMove.id);
                moveWanted = map->GetAction(ManActStrokeGun);
                if (moveWanted == MoveIdNone)
                {
                    moveWanted = map->GetAction(ManActStrokeFist);
                }
                if (moveWanted != MoveIdNone)
                {
                    Ref<ActionContextDefault> context = new ActionContextDefault;
                    context->function = MFThrowGrenade;
                    context->param = weapon;
                    _forceMove = MotionPathItem(moveWanted, context);
                }
            }
            break;

        case AmmoShotShell:
        case AmmoShotSmoke:
        case AmmoShotIlluminating:
        {
            if (WeaponsDisabled())
            {
                return false;
            }
            if (aInfo->_initSpeed < 30)
            {
                if (!IsActionInProgress(MFThrowGrenade))
                {
                    ActionMap* map = Type()->GetActionMap(_primaryMove.id);
                    // get which action is it (based on action map)
                    ManAction selAction = ManActThrowGrenade;
                    MoveId moveWanted = map->GetAction(selAction);
                    if (moveWanted != MoveIdNone)
                    {
                        // AI-XRAY-001: the squad grenade interval (AIHunt) is claimed when the throw starts. The
                        // grenade leaves the hand only when the animation ends (ThrowGrenadeAction), so recording
                        // it then let every squadmate who chose to throw in that 1-2 s through (Malprave job 23:
                        // four grenades in 1.6 s from one group). Not claimed when this pose has no throw.
                        AIUnit* thrower = Brain();
                        if (thrower && !thrower->IsAnyPlayer() && mode->_ammo->_simulation == AmmoShotShell)
                        {
                            if (!Hunt::GrenadeAllowed(thrower->GetGroup()))
                            {
                                return false;
                            }
                            Hunt::OnGrenadeThrown(thrower->GetGroup());
                        }
                        Ref<ActionContextDefault> context = new ActionContextDefault;
                        context->function = MFThrowGrenade;
                        context->param = weapon;
                        _forceMove = MotionPathItem(moveWanted, context);
                    }
                }
                break;
            }
            Matrix4Val shootTrans = GunTransform();
            fired = FireShell(weapon, GetWeaponPoint(weapon), shootTrans.Direction(), target);
        }
        break;
        case AmmoShotTimeBomb:
        case AmmoShotPipeBomb:
        case AmmoShotMine:
        {
            Vector3 pos = Position() + 0.5f * Direction() + VUp * 0.5f;
            pos[1] = GLandscape->RoadSurfaceY(pos);
            fired = FireShell(weapon, PositionWorldToModel(pos), Direction(), target);
            if (fired && mode->_ammo->_simulation == AmmoShotPipeBomb)
            {
                _pipeBombs.Add(_lastShot);
            }
        }
        break;
        case AmmoShotBullet:
        {
            if (DisableWeaponsLong())
            {
                FireAttemptWhenNotPossible();
                return false;
            }
            if (WeaponsDisabled())
            {
                return false;
            }
            const Vector3 pos = CargoBulletOrigin(weapon);
            Vector3 dir = GetWeaponRelDirection(weapon);

            if (QIsManual())
            {
                float fov = GScene->GetCamera()->Left();
                CameraType camType = GWorld->GetCameraType();
                AdjustWeapon(weapon, camType, fov, dir);
            }

            fired = FireMGun(weapon, pos, dir, target);
        }
        break;
        case AmmoNone:
            break;
        case AmmoShotLaser:
            FireLaser(weapon, target);
            break;
        default:
            Fail("Unknown ammo used.");
            break;
    }

    if (fired)
    {
        _combatLaneWait.Clear();
        _combatLastGate = "fired";
        base::FireWeapon(weapon, target);
        return true;
    }
    return false;
}

// PIM-RECOIL: a magazine this big or bigger means a belt-fed weapon rather than a rifle.
static const int kMgMagazineRounds = 100;
// STANDING or crouched, a belt-fed weapon is a handful: no bipod, all of that mass and rate of
// fire fighting the shooter's arms. This is how much of the unbraced recoil it keeps anyway
// (0 = steadies like a rifle, 1 = stance makes no difference at all).
static const float& kMgRecoilBracedKeep = GRecoilTune.mgBracedKeep;

// MG-vs-rifle is read off magazine capacity rather than the class name: belt-fed weapons in
// this game carry 100+ rounds where rifles carry 30, which is a config fact rather than a
// naming convention, so it survives addons.
bool Soldier::IsMachineGunFire() const
{
    const int w = SelectedWeapon();
    if (w < 0 || w >= NMagazineSlots())
    {
        return false;
    }
    const Magazine* mag = GetMagazineSlot(w)._magazine;
    return mag && mag->_type && mag->_type->_maxAmmo >= kMgMagazineRounds;
}

float Soldier::GetRecoilFactor() const
{
    float f = GetAimPrecision();

    // Machine guns gain LESS from going prone than a rifle does. A bipod steadies the gun,
    // but the mass and the rate of fire still move it, so an MG should not settle to a
    // rifle's prone steadiness. Pull the factor part of the way back toward unbraced.
    if (IsMachineGunFire())
    {
        f += (1.0f - f) * kMgRecoilBracedKeep;
        // Prone gets a further multiplier for the bipod. Applied ON TOP of the line above
        // rather than replacing it, so the default of 1.00 leaves the stock behaviour exactly
        // intact - below 1 a bipodded gun settles, above 1 it stays lively.
        if (IsDown())
        {
            f *= GRecoilTune.mgBipod;
        }
    }
    return f;
}


void Soldier::OnRecoilAbort()
{
    float rotX = _recoil->GetRecoilRotX(_recoilTime) * _recoilFactor;
    _gunXRot += rotX;
    _gunXRotWanted += rotX;
    // this does not happen very often
    RecalcGunTransform();
}

void Soldier::FireWeaponEffects(int weapon, const Magazine* magazine, EntityAI* target)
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

    const MagazineType* aInfo = magazine ? magazine->_type : nullptr;
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode)
    {
        return;
    }
    if (!mode->_ammo)
    {
        return;
    }

    switch (mode->_ammo->_simulation)
    {
        case AmmoShotMissile:
            break;
        case AmmoShotShell:
        case AmmoShotSmoke:
        case AmmoShotIlluminating:
            if (aInfo->_initSpeed < 30)
            {
                break;
            }
            _gunClouds.Start(0.1f);
            break;
        case AmmoShotBullet:
        {
            _mGunFireWeapon = slot._weapon;
            _mGunClouds.Start(0.1f);
            const Vector3 muzzleModel = GetWeaponPoint(weapon);
            const Vector3 muzzleWorld = GetHierachyParent() ? WorldTransform().FastTransform(muzzleModel)
                                                          : PositionModelToWorld(muzzleModel);
            _mGunFire.StartMuzzle(muzzleWorld);
            {
                // Cosmetic particle burst. Its seed is a private counter mixed with
                // the shooter and the clock -- never the gameplay RNG.
                static std::uint32_t shots = 0;
                // the barrel as the model holds it (owner, 2026-10-19: "are you sure the muzzle
                // fire is aligned with the rifle barrel?" -- the aim direction is not)
                Vector3 barrel = GetWeaponDirection(weapon);
                const Vector3 barrelModel = GetWeaponBarrelDirection(weapon);
                if (barrelModel.SquareSize() > 0.5f)
                    barrel = GetHierachyParent() ? WorldTransform().Rotate(barrelModel) : DirectionModelToWorld(barrelModel);
                const Vector3 carrier = WorldSpeed();
                Poseidon::render::MuzzleBurstShot shot;
                shot.muzzle = {muzzleWorld.X(), muzzleWorld.Y(), muzzleWorld.Z()};
                shot.forward = {barrel.X(), barrel.Y(), barrel.Z()};
                shot.carrier = {carrier.X(), carrier.Y(), carrier.Z()};
                shot.birthMs = Glob.time.toInt();
                // BOOM-005: the flash grows with the charge: a 5.56 rifle (hit ~8) = 1, a pistol
                // smaller, a 7.62 MG larger
                shot.size = std::clamp(std::sqrt(std::max(mode->_ammo->hit, 1.0f) / 8.0f), 0.55f, 1.8f);
                shot.seed = ++shots * 2654435761u ^ std::uint32_t(reinterpret_cast<std::uintptr_t>(this) >> 4) ^
                            std::uint32_t(shot.birthMs);
                Poseidon::render::RecordMuzzleBurst(shot);
            }
            _mGunFireFrames = 1;
            _mGunFireTime = Glob.uiTime;
            int newPhase;
            while ((newPhase = toIntFloor(GRandGen.RandomValue() * 3)) == _mGunFirePhase)
            {
                ;
            }
            _mGunFirePhase = newPhase;
        }
        break;
    }

    base::FireWeaponEffects(weapon, magazine, target);
}

DEFINE_CASTING(Soldier)

Soldier::Soldier(VehicleType* name, bool fullCreate) : base(name, fullCreate)
{
    _brain = new AIUnit(this);
}

Soldier::~Soldier() = default;

// The factors live in SoldierPathCost.hpp (pure, unit-tested, read by the OP_A2_COSTLOG diagnostics).
float Soldier::GetFieldCost(const GeographyInfo& info) const
{
    AIUnit* unit = Brain();
    int modeIndex = 0;
    if (unit)
    {
        modeIndex = unit->GetCombatMode() - CMSafe;
        saturate(modeIndex, 0, 3);
    }
    PoseidonAssert(info.u.howManyObjects <= 3);
    return SoldierFieldCostBreakdown(info, modeIndex).Total();
}

// seconds per metre for a swimmer, see GetCost; OperMap::GetFieldCost also
// takes it as the absolute cost of a water item (GetTypeCost(OITWater)).
// 3: a land route wins while it is under about twenty times as long as the
// swim. At 1 (seven times) soldiers took to the water whenever a bay or lake
// cut a corner, in Conquest's long marches (owner, 2026-10-27: "soldiers
// should try to avoid going for a swim"); with no land route they still swim.
static const float SoldierSwimCost = 3.0f;

float Soldier::GetCost(const GeographyInfo& geogr) const
{
    if (!(geogr.u.road || geogr.u.track))
    {
        if (geogr.u.full && !geogr.u.forestOuter)
        {
            return 1e30f;
        }
        if (geogr.u.waterDepth >= 2)
        {
            if (!CanSwim())
            {
                return 1e30f;
            }
            // swimming: the swim cycle makes about 1.35 m/s, so ~0.75 s a metre,
            // weighted up so that a land route is preferred while it is under
            // about twenty times as long as the swim (a sprint is 0.14 s/m)
            return geogr.u.waterDepth >= 3 ? SoldierSwimCost * 1.2f : SoldierSwimCost;
        }
    }
    float cost = InvFastRunSpeed;
    PoseidonAssert(geogr.u.howManyObjects <= 3);
    cost *= GradientPenalty(geogr.u.gradient);
    cost += (float)(int)geogr.u.waterDepth * 1.0f; // 1 m/s in water
    return cost;
}

float Soldier::GetCostTurn(int difDir) const
{
    if (difDir == 0)
    {
        return 0;
    }
    float aDir = fabs(difDir);
    float cost = aDir * 0.025f;
    if (difDir < 0)
    {
        return cost * 0.8f;
    }
    return cost;
}

float Soldier::GetTypeCost(OperItemType type) const
{
    switch (type)
    {
        case OITNormal:
        default:
            return 1;
        case OITSpaceBush:
            // 2; OP_A2_BUSH_COST=<1..2> sets it on OPRW (Arma 2/3) worlds only (ArmaPathOptions.hpp)
            return ArmaPath::SoldierBushTypeCost(ArmaPath::BushCostSetting(), ArmaPath::CurrentWorldIsOprw());
        case OITWater:
            // water deeper than 0.5 m: a man who can swim goes through it. This is not
            // a multiplier like the others: OperMap::GetFieldCost uses it as the cost
            // per metre on its own, because the 50 m square around the item may be
            // land (a shore) whose walking cost says nothing about swimming.
            return CanSwim() ? SoldierSwimCost : SET_UNACCESSIBLE;
        case OITSpaceTree:
        case OITSpace:
        case OITSpaceRoad:
            return SET_UNACCESSIBLE;
        case OITAvoidBush:
        case OITAvoidTree:
        case OITAvoid:
        {
            AIUnit* unit = Brain();
            if (unit)
            {
                int cmode = unit->GetCombatMode();
                PoseidonAssert(cmode >= CMCareless && cmode <= CMStealth);
                static const float costs[5] = {1.0, 1.0, 0.5, 0.25, 0.15};
                return costs[cmode - CMCareless];
            }
        }
    }
    return 1;
}

float Soldier::FireInRange(int weapon, float& timeToAim, const Target& target) const
{
    timeToAim = 0;
    if (const auto* seat = GetActiveCargoWeaponSeat())
    {
        if (weapon < 0 || weapon >= NMagazineSlots())
            return 0;
        if (!IsCargoWeaponCandidate(weapon))
            return 0;
        const auto* vehicle = Brain()->GetVehicleIn();
        const Vector3 direction = target.position - WorldTransform().FastTransform(GetWeaponPoint(weapon));
        return seat->ContainsDirection(vehicle->DirWorldToModel() * direction) ? 1.0f : 0.0f;
    }
    Vector3 relDir = PositionWorldToModel(target.position);
    return FireAngleInRange(weapon, relDir);
}

void Soldier::Simulate(float deltaT, SimulationImportance prec)
{
    // PERF-029: bisect the footprint effect. Both brackets are no-ops unless
    // POSEIDON_SIM_VEHICLE_COST=1, and they nest inside SimulateTimed's `man` row,
    // so the two must add up to it.
    const bool costOn = SimVehCost::Enabled();
    const std::uint64_t pilotT0 = costOn ? SimVehCost::NowNs() : 0;
    if (!_isDead)
    {
        if (!_ladderBuilding)
        {
            if (QIsManual())
            {
                if (GWorld->GetPlayerSuspended())
                {
                    SuspendedPilot(deltaT, prec);
                }
                else
                {
                    KeyboardPilot(deltaT, prec);
                }
            }
            else if (!IsLocal())
            {
                FakePilot(deltaT);
            }
            else if (Brain())
            {
                if (Brain()->GetAIDisabled() & AIUnit::DAAnim)
                {
                    DisabledPilot(deltaT, prec);
                }
                else
                {
                    AIPilot(deltaT, prec);
                }
            }
        }
    }
    else
    {
        // some actions are edge sensitive - must be executed
        if (_forceMove.id != MoveIdNone)
        {
            SetMoveQueue(MotionPathItem(_forceMove), prec <= SimulateVisibleFar);
        }
    }
    if (costOn)
    {
        SimVehCost::Costs().stageMs[static_cast<std::size_t>(SimVehCost::Stage::ManPilot)] +=
            static_cast<double>(SimVehCost::NowNs() - pilotT0) * 1.0e-6;
    }
    const std::uint64_t baseT0 = costOn ? SimVehCost::NowNs() : 0;
    base::Simulate(deltaT, prec);
    if (costOn)
    {
        SimVehCost::Costs().stageMs[static_cast<std::size_t>(SimVehCost::Stage::ManBase)] +=
            static_cast<double>(SimVehCost::NowNs() - baseT0) * 1.0e-6;
    }
}

void Man::RecordCombatLaneBlocked(const Target* target) const
{
    if (!target || !target->idExact) return;
    _combatLaneWait.Blocked(Glob.time.toFloat(), target->idExact.GetLink());
    _combatLastGate = "friendly-fire";
}

bool Man::CombatLaneBlocked() const
{
    const Target* target = GetFireTarget();
    return target && _combatLaneWait.Recent(Glob.time.toFloat(), target->idExact.GetLink());
}

float Man::GetAimed(int weapon, Target* target) const
{
    // Observe the naturally scheduled decision, without evaluating it twice.
    static const bool audit = [] { const char* v = std::getenv("POSEIDON_COMBAT_AUDIT"); return v && v[0] == '1'; }();
    const bool improved = ImprovedAutonomousCombat();
    const bool log = audit && strcmpi(GetVarName(), "auditShooter") == 0;
    if (!improved && !log) return GetAimed(weapon, target, nullptr);
    AimingDiagnostics diagnostics;
    const float result = GetAimed(weapon, target, &diagnostics);
    if (improved)
    {
        _combatLastGate = diagnostics.gate;
        const WeaponModeType* mode = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponMode(weapon) : nullptr;
        if (mode && mode->_ammo && mode->_ammo->_simulation == AmmoShotBullet &&
            strcmp(diagnostics.gate, "friendly-fire") == 0)
            RecordCombatLaneBlocked(target);
        // Ordinary aim sway is not evidence that an observed obstruction went
        // away. Keep recent blocked observations through other aim gates; they
        // expire after 0.75 s without another rejection, or a successful shot.
        // An accepted aim also must not erase emission-gate rejections.
    }
    if (log)
    {
        // AI-AIM-001: who he aims at, whether he is moving, and how far his body and his gun are turned off the
        // target (degrees)
        float bodyOff = 0, gunOff = 0;
        if (target && target->idExact)
        {
            Vector3 to = target->idExact->AimingPosition() - Position();
            to[1] = 0;
            Vector3 body = Direction();
            body[1] = 0;
            Vector3 gun = weapon >= 0 && weapon < NMagazineSlots() ? GetWeaponDirection(weapon) : Direction();
            gun[1] = 0;
            if (to.SquareSize() > 1e-4f && body.SquareSize() > 1e-4f && gun.SquareSize() > 1e-4f)
            {
                bodyOff = std::acos(std::clamp(body.Normalized() * to.Normalized(), -1.0f, 1.0f)) * 57.2958f;
                gunOff = std::acos(std::clamp(gun.Normalized() * to.Normalized(), -1.0f, 1.0f)) * 57.2958f;
            }
        }
        LOG_INFO(AI, "COMBAT-AUDIT t={} weapon={} current={} gate={} visibility={} miss={} tolerance={} aimed={} seenAge={} posError={} target={} speed={:.1f} bodyOff={:.0f} gunOff={:.0f} hide={} cmd={} move={}",
            Glob.time.toFloat(), weapon, _currentWeapon, diagnostics.gate,
            diagnostics.visibility, diagnostics.error, diagnostics.targetSize, result,
            target ? Glob.time - target->lastSeen : -1.0f, target ? target->posError.Size() : -1.0f,
            target && target->idExact ? (const char*)target->idExact->GetDebugName() : "-", Speed().Size(), bodyOff,
            gunOff, GetHideBehind() ? 1 : 0,
            Brain() && Brain()->GetSubgroup() && Brain()->GetSubgroup()->GetCommand()
                ? int(Brain()->GetSubgroup()->GetCommand()->_message)
                : -1,
            (const char*)GetPrimaryMoveName());
    }
    return result;
}

float Man::GetAimed(int weapon, Target* target, AimingDiagnostics* diagnostics) const
{
    if (diagnostics) *diagnostics = {};
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return 0;
    }
    if (!target)
    {
        return 0;
    }
    if (!target->idExact)
    {
        return 0;
    }
    if (WeaponsDisabled())
    {
        if (diagnostics) diagnostics->gate = "weapons-disabled";
        return 0;
    }
    float visible = _visTracker.Value(this, ImprovedAutonomousCombat() ? weapon : _currentWeapon, target->idExact, 0.9f);
    if (diagnostics) diagnostics->visibility = visible;
    if (visible < 0.3f)
    {
        if (diagnostics) diagnostics->gate = "muzzle-visibility";
        return 0;
    }

    if (target->lastSeen < Glob.time - 5)
    {
        if (diagnostics) diagnostics->gate = "last-seen";
        return 0;
    }

    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    const MagazineType* aInfo = magazine ? magazine->_type : nullptr;
    const WeaponModeType* mode = GetWeaponMode(weapon);
    const AmmoType* ammo = mode ? mode->_ammo : nullptr;

    if (target->posError.SquareSize() > Square(ammo->indirectHitRange * 2))
    {
        if (diagnostics) diagnostics->gate = "target-position-error";
        return 0;
    }

    if (diagnostics) diagnostics->gate = "special-weapon";
    Vector3 ap = target->AimingPosition() + CombatCoverAimOffset(weapon, target->idExact);
    if (ammo && (ammo->_simulation != AmmoShotMissile || ammo->maxControlRange < 10))
    {
        switch (mode->_ammo->_simulation)
        {
            case AmmoShotTimeBomb:
            case AmmoShotMine:
            case AmmoShotPipeBomb:
            {
                // check if we are in good range
                float dist = ap.Distance(Position());
                float rad = target->idExact ? target->idExact->GetRadius() * 0.5f : 5;
                float range = (mode->_ammo->midRange * 0.7f + mode->_ammo->maxRange * 0.3f);
                return (dist < range + rad) * visible;
            }
        }

        // 0.6 visibility means 0.8 unaimed
        visible = 1 - (1 - visible) * 0.5f;

        // predict shot result
        const bool attached = GetHierachyParent() != nullptr;
        Vector3 wPos = attached ? WorldTransform().FastTransform(GetWeaponPoint(weapon))
                               : PositionModelToWorld(GetWeaponPoint(weapon));

        float dist = ap.Distance(wPos);
        float distFactor = dist < 40 ? 0 : dist - 40;
        dist += _aimInaccuracyDist * distFactor;
        saturateMax(dist, 20);

        float time = dist * aInfo->_invInitSpeed;
        float balFactor = 1;
        float leadFactor = 1;
        if (mode->_ammo->_simulation == AmmoShotMissile)
        {
            time = dist / mode->_ammo->maxSpeed + 0.1f;
            balFactor = 0.35f;
            leadFactor = 1.4f;
            if (mode->_ammo->maxControlRange > 10)
            {
                time += 0.3f;
            }
        }
        else if (mode->_ammo->_simulation == AmmoShotLaser)
        {
            balFactor = 0;
            leadFactor = 0;
            time = 0;
        }

        Vector3 leadSpeed = target->speed;
        float evaluatedDrop = 0.5f * G_CONST * balFactor * time * time;
        if (ImprovedAutonomousCombat() && mode->_ammo->_simulation == AmmoShotBullet)
            Ballistics::SolveAimForAmmo(mode->_ammo, aInfo->_initSpeed, dist, time, evaluatedDrop);
        LimitLead(leadSpeed, aInfo->_maxLeadSpeed * GetAbility());
        Vector3 estPos = ap + leadSpeed * time * leadFactor;

        Vector3 wDir = GetWeaponDirection(weapon);

        float eDist = estPos.Distance(wPos);

        Vector3 hit = wPos + wDir * eDist;
        if (attached)
            hit += AttachedPointSpeed(wPos) * time;
        hit[1] -= evaluatedDrop;

        Vector3 norm = (hit - wPos);
        hit = norm.Normalized() * eDist + wPos;

#if _ENABLE_CHEATS
        float distHit = hit.Distance(wPos);
#endif

        Vector3 hError = hit - estPos;

        if (aInfo && mode->_ammo->_simulation == AmmoShotShell)
        {
            if (aInfo->_initSpeed >= 30)
            {
                // grenade launcher - mistake in y-axis may have fatal results
                hError[1] *= 4;
            }
        }
        float error = hError.Size();
        float aimPrecision = (GetInvAbility() - 1) * 1.5f + 1;

        if (eDist < 70)
        {
            // when target is very near, increase ability
            float distAcc = 1 + floatMax(eDist * 1.0f / 70, 0.2f);
            // LOG_DEBUG(Physics, "aimPrecision {:.3f}, distAcc {:.3f}",aimPrecision,distAcc);
            saturateMin(aimPrecision, distAcc);
        }

        if (aInfo && mode->_ammo->_simulation == AmmoShotShell)
        {
            if (aInfo->_initSpeed < 30)
            {
                // hand grenade
                error *= 0.5f;
                // we are not able to throw grenade very precisely
                saturateMax(aimPrecision, 5);
            }
            // grenade launcher
        }
        else if (mode->_ammo->_simulation == AmmoShotMissile)
        {
            error *= 2;
        }
        else
        {
            error *= 0.75f;
        }

        float tgtSize = target->idExact->VisibleSize() * aimPrecision * 0.25f;
        const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;
        float dCoef = floatMax(muzzle->_aiDispersionCoefX, muzzle->_aiDispersionCoefY);
        tgtSize += dist * mode->_dispersion * dCoef * aimPrecision * 0.5f;

        if (diagnostics)
        {
            diagnostics->error = error;
            diagnostics->targetSize = tgtSize;
            diagnostics->gate = "aim-error";
        }

#if _ENABLE_CHEATS
        if ((Object*)this == GWorld->CameraOn() && CHECK_DIAG(DECombat))
        {
            GlobalShowMessage(2000,
                              "Error %.1f, tgtSize %.1f, time %.2f, "
                              "ePos %.1f,%.1f,%.1f, distErr %.1f",
                              error, tgtSize, time, hError[0], hError[1], hError[2], distHit - eDist);
        }
#endif

        if (error >= tgtSize * 2)
        {
            return 0;
        }
        if (!CheckFriendlyFire(weapon, target))
        {
            if (diagnostics) diagnostics->gate = "friendly-fire";
            return 0;
        }
        if (diagnostics) diagnostics->gate = "accepted";
        if (error <= tgtSize)
        {
            return visible;
        }
        return (2 * tgtSize - error) / tgtSize * visible;
    }
    else
    {
        if (visible < 0.6f)
        {
            return 0;
        }

        // 0.6 visibility means 0.8 unaimed
        visible = 1 - (1 - visible) * 0.5f;
        Vector3 relPos = ap - Position();
        if (relPos.SquareSize() <= Square(30))
        {
            return 0; // minimum safe arming distance
        }
        Vector3Val wDir = GetWeaponDirection(weapon);

        float wepCos = relPos.CosAngle(wDir);
        float misAlignCoef = 30;
        float wepAimed = 1 - (1 - wepCos) * misAlignCoef;
        saturateMax(wepAimed, 0);

#if _ENABLE_CHEATS
        if ((Object*)this == GWorld->CameraOn() && CHECK_DIAG(DECombat))
        {
            GlobalShowMessage(2000, "AT visible %.3f, aimed %.3f", visible, wepAimed);
        }
#endif

        if (!CheckFriendlyFire(weapon, target))
        {
            return 0;
        }
        return visible * wepAimed;
    }
}

int Soldier::MissileIndex() const
{
    for (int i = 0; i < NMagazineSlots(); i++)
    {
        const WeaponModeType* mode = GetWeaponMode(i);
        const AmmoType* ammo = mode ? mode->_ammo : nullptr;
        if (ammo && ammo->_simulation == AmmoShotMissile)
        {
            return i;
        }
    }
    return -1;
}

void Soldier::AIFire(float deltaT)
{
#if _ENABLE_CHEATS
    extern bool disableUnitAI;
    if (disableUnitAI)
        return;
#endif
    AIUnit* unit = Brain();
    if (!unit)
    {
        return;
    }

    if (_lookTargetTimeLeft > 0)
    {
        _lookTargetTimeLeft -= deltaT;
    }
    else
    {
        _lookForwardTimeLeft -= deltaT;
        if (_lookForwardTimeLeft <= 0)
        {
            if (BinocularSelected())
            {
                _lookTargetTimeLeft = 4 + GRandGen.RandomValue() * 4;
                _lookForwardTimeLeft = 30 + GRandGen.RandomValue() * 5;
            }
            else if (unit->GetCombatMode() <= CMSafe || FindWeaponType(MaskSlotPrimary) < 0)
            {
                if (fabs(_walkSpeedWanted) < 0.1f)
                {
                    // safe and static - almost no need to look forward
                    _lookTargetTimeLeft = 4 + GRandGen.RandomValue() * 8;
                    _lookForwardTimeLeft = 2 + GRandGen.RandomValue() * 3;
                }
                else
                {
                    // safe, but walking - look forward often
                    _lookTargetTimeLeft = 4 + GRandGen.RandomValue() * 8;
                    _lookForwardTimeLeft = 3 + GRandGen.RandomValue() * 5;
                }
            }
            else
            {
                _lookTargetTimeLeft = 1 + GRandGen.RandomValue() * 2;
                _lookForwardTimeLeft = 15 + GRandGen.RandomValue() * 5;
            }
        }
    }

    SelectFireWeapon();
    if (!GetFireTarget() || !GetFireTarget()->idExact)
    {
        if (_forceFireWeapon < 0)
        {
            _gunXRotWanted = 0;
            _gunYRotWanted = 0;
            Vector3Val dir = unit->GetWatchHeadDirection();

            if (dir.SquareSize() > 0.1f)
            {
                AimHeadAI(dir, deltaT);
            }
            else
            {
                _headXRotWanted = 0;
                _headYRotWanted = 0;
            }
        }
        _laserTargetOn = false;
        return;
    }
    SelectWeapon(_fire._fireMode);
    AimWeaponAI(_fire._fireMode, GetFireTarget(), deltaT);
    if (_fire._fireMode >= 0)
    {
        if (_fire._fireMode >= NMagazineSlots())
        {
            LOG_ERROR(Physics, "{}: Bad weapon selected ({} of {})", (const char*)GetDebugName(), _fire._fireMode,
                      NMagazineSlots());
            _fire._fireMode = -1;
        }
        if (_fire._firePrepareOnly)
        {
            return;
        }
        if (GetWeaponLoaded(_fire._fireMode) && GetWeaponReady(_fire._fireMode, GetFireTarget()) &&
            GetAimed(_fire._fireMode, GetFireTarget()) >= 0.5f && !WeaponsDisabled())
        {
            if (!GetAIFireEnabled(GetFireTarget()))
            {
                ReportFireReady();
            }
            else
            {
                const WeaponModeType* mode = GetWeaponMode(_fire._fireMode);
                if (mode && mode->_useAction)
                {
                    UIAction action;
                    action.type = ATUseWeapon;
                    action.target = this;
                    action.param = _fire._fireMode;
                    action.param2 = 0;
                    action.priority = 0;
                    action.showWindow = false;
                    action.hideOnUse = false;
                    Ref<ActionContextUIAction> context = new ActionContextUIAction(action);
                    PlayAction(ManActPutDown, context);
                }
                else if (mode->_ammo && mode->_ammo->_simulation == AmmoShotLaser)
                {
                    Target* target = GetFireTarget();
                    if (!target->destroyed)
                    {
                        if (!_laserTargetOn)
                        {
                            FireWeapon(_fire._fireMode, target->idExact);
                        }
                        return;
                    }
                }
                else
                {
                    FireWeapon(_fire._fireMode, GetFireTarget()->idExact);
                }
            }
        }
    }
    _laserTargetOn = false;
}

bool RandomDecision(AIUnit* unit, float period, float ratio)
{
    int seed = unit->ID() * 2568;
    float timeMod = fastFmod(Glob.time.toFloat() + seed, period);
    return timeMod < ratio * period;
}

float SoldierStealthStanceExposure(AIGroup* group, bool holdingFire, int x, int z)
{
    AICenter* center = group ? group->GetCenter() : nullptr;
    if (!center)
        return 0.0f;
    return holdingFire ? center->GetExposurePessimistic(x, z) : center->GetExposureOptimistic(x, z);
}

#define DIAG_FIRE 0

void Soldier::DisabledPilot(float deltaT, SimulationImportance prec)
{
    _turnWanted = 0;
    _walkSpeedWanted = 0;

    AdvanceExternalQueue();

    if (_externalMove.id != MoveIdNone)
    {
        SetMoveQueue(_externalMove, prec <= SimulateVisibleFar);
    }
}

void Soldier::AIPilot(float deltaT, SimulationImportance prec)
{
    AdvanceExternalQueue();
    if (_externalMove.id != MoveIdNone)
    {
        _turnWanted = 0;
        _walkSpeedWanted = 0;
        SetMoveQueue(_externalMove, prec <= SimulateVisibleFar);
        return;
    }

#if _ENABLE_CHEATS
    if (this == GWorld->CameraOn())
    {
        __nop();
    }
    extern bool disableUnitAI;
    if (disableUnitAI)
        return;
#endif

    AIUnit* unit = Brain();
    if (!unit)
        return;
    if (!unit->GetSubgroup())
        return;
    bool isLeader = unit->IsSubgroupLeader();

    // Vector3Val speed=ModelSpeed();

    float headChange = 0;
    float speedWanted = 0;
    float turnPredict = 0;

    if (!_isDead)
    {
        AIFire(deltaT);
    }

    if (!_fire._fireTarget || _fire.GetTargetFinished(unit))
    {
        _fire._fireMode = -1;
        _fire._fireTarget = nullptr;
    }

#if DIAG_FIRE
    LOG_DEBUG(Physics, "Fire {} state {} prepare {}", _fireMode, _fireState, _firePrepareOnly);
#endif

    if (ImprovedAutonomousCombat())
    {
        const Target* target = GetFireTarget();
        const auto state = unit->GetState();
        const Path& path = unit->GetPath();
        // Resume an existing route instead of inventing a sidestep through
        // terrain/obstacles. Never override stopped orders or disabled movement.
        if (target && (_fireState == FireAim || _fireState == FireAimed) &&
            (state == AIUnit::Busy || state == AIUnit::Init || state == AIUnit::Replan) &&
            !(unit->GetAIDisabled() & AIUnit::DAMove) && path.Size() > 0 &&
            path.End().Distance2(Position()) > Square(2.0f) &&
            _combatLaneWait.ShouldYield(Glob.time.toFloat(), target->idExact.GetLink()))
        {
            _fireState = FireDone;
            _fireStateDelay = Glob.time + 2.0f;
            _combatLaneWait.Clear();
            ++_combatLaneYields;
        }
    }
    else _combatLaneWait.Clear();

    // AI-AIM-001 (CfgAIFork shootFirst): for a few seconds after taking a target he can see, and while nobody is
    // shooting at him, he aims at once and stays up (AICombatPace.hpp); after that, stock: down, then cover
    bool shootFirst = false;
    if (CombatPace::ShootFirstEnabled() && !unit->IsPlayer() && IsLocal() && !QIsManual())
    {
        const Target* t = _fire._fireTarget;
        if (t != _shootFirstTarget)
        {
            _shootFirstTarget = t;
            _shootFirstSince = Glob.time;
        }
        shootFirst = t && t->idExact && !t->idExact->IsDammageDestroyed() && t->lastSeen >= Glob.time - 1.0f &&
                     Glob.time - _shootFirstSince < CombatPace::kShootFirstWindow && !unit->IsDanger() &&
                     !unit->IsPinnedDown() && unit->GetSuppression() <= 0.05f;
    }

    if (unit->GetState() == AIUnit::Stopping)
    {
        unit->SendAnswer(AI::StepCompleted);
        unit = Brain();
        speedWanted = 0;
        return;
    }
    else if (unit->GetState() == AIUnit::Stopped)
    {
        speedWanted = 0;
    }
    else if (_fire._fireMode >= 0 && _fire._fireMode < NMagazineSlots() &&
             (!_fire._firePrepareOnly || !unit->IsKeepingFormation()) &&
             _fireState != FireDone && _fire._fireTarget && _fire._fireTarget->IsKnownBy(unit) &&
             _fire._fireTarget->idExact && // ???
             unit->IsFireEnabled(_fire._fireTarget) && GetMagazineSlot(_fire._fireMode)._magazine &&
             GetMagazineSlot(_fire._fireMode)._magazine->_reloadMagazine <= 1)
    {
        // we must fire - stop
        // check if we can aim when we stop
        const WeaponModeType* mode = GetWeaponMode(_fire._fireMode);
        if (mode && mode->_ammo)
        {
            switch (mode->_ammo->_simulation)
            {
                case AmmoShotTimeBomb:
                case AmmoShotPipeBomb:
                    goto NormalMove;
            }
        }
        if (_fireState == FireInit)
        {
            // AI-AIM-001: in a firing window, no wait (moving on meanwhile) before aiming
            if (Glob.time > _fireStateDelay || shootFirst)
            {
                float maxDist = 1000;
                if (mode && mode->_ammo)
                {
                    maxDist = mode->_ammo->midRange * 0.4f + mode->_ammo->maxRange * 0.6f;
                }
                float visVal = _visTracker.Value(this, _currentWeapon, _fire._fireTarget->idExact, 0.9f);
                if (visVal >= 0.5f && (Position() - _fire._fireTarget->AimingPosition()).SquareSize() < Square(maxDist))
                {
                    _fireState = FireAim;
                    _fireStateDelay = Glob.time + 20;
                    // LOG_DEBUG(Physics, "{}:    aim: visVal {:.3f}",(const char *)GetDebugName(),visVal);
                }
                else
                {
                    // retry init phase after some time
                    _fireStateDelay = Glob.time + 0.5;
                    // LOG_DEBUG(Physics, "{}: no aim: visVal {:.3f}",(const char *)GetDebugName(),visVal);
                    //_firePrepareOnly=true;
                }
            }
            goto NormalMove;
        }
        else if (_fireState == FireAim)
        {
            Vector3 aimDir = PositionWorldToModel(_fire._fireTarget->LandAimingPosition());
            headChange = atan2(aimDir.X(), aimDir.Z());
            speedWanted = 0;
            if (fabs(headChange) <= 0.05f)
            {
                float reloadTime = 10;
                if (_fire._fireMode >= 0 && mode)
                {
                    reloadTime = mode->_reloadTime;
                }
                _fireState = FireAimed, _fireStateDelay = Glob.time + reloadTime * 3 + 10;
                // LOG_DEBUG(Physics, "{}: Aimed",(const char *)GetDebugName());
            }
            else if (Glob.time > _fireStateDelay)
            {
                // fail
                _fireState = FireDone;
                _fireStateDelay = Glob.time + 10; // delay before next fire pause
                                                  // LOG_DEBUG(Physics, "{}: FireDone",(const char *)GetDebugName());
            }
        }
        else if (_fireState == FireAimed)
        {
            Vector3 aimDir = PositionWorldToModel(_fire._fireTarget->LandAimingPosition());
            headChange = atan2(aimDir.X(), aimDir.Z());
            speedWanted = 0;
            if (Glob.time > _fireStateDelay)
            {
#if DIAG_FIRE
                LOG_DEBUG(Physics, "{:x}: FireDone", (uintptr_t)this);
#endif
                _fireState = FireDone;
                _fireStateDelay = Glob.time + 5; // delay before next fire pause
                                                 // LOG_DEBUG(Physics, "{}: FireDone",(const char *)GetDebugName());
            }
        }
        else
        {
            Fail("FireState");
            goto NormalMove;
        }
        // if stopped and not aimed, continue
    }
    else
    {
        _fireState = FireDone;
    NormalMove:
        if (!isLeader)
        {
            FormationPilot(speedWanted, headChange, turnPredict);
        }
        else
        {
            LeaderPilot(speedWanted, headChange, turnPredict);
        }
        const Path& path = unit->GetPath();
        if (path.Size() > 0)
        {
            bool building = false;
            for (int i = 0; i < path.Size(); i++)
            {
                if (path[i]._house)
                {
                    building = true;
                    break;
                }
            }
            _inBuilding = building;
        }
    }

    const float pilotSpeedWanted = speedWanted, pilotHeadChange = headChange;
    AvoidCollision(deltaT, speedWanted, headChange);
    // OP_A3_PILOTLOG=1: a soldier whose wanted speed changes sign (back and forth on the spot) -- what asked for it
    static const bool pilotLog = [] {
        const char* e = std::getenv("OP_A3_PILOTLOG");
        return e && *e == '1';
    }();
    if (pilotLog && !isLeader && speedWanted * _walkSpeedWanted < -0.01f)
    {
        static int logged = 0;
        if (logged < 150)
        {
            ++logged;
            const Vector3 form = unit->GetFormationAbsolute();
            LOG_INFO(AI,
                     "A3 soldier pilot {}: speed {:.2f} -> {:.2f} (pilot {:.2f}, head {:.2f} -> {:.2f}) inForm {} "
                     "formXZ {:.2f} formY {:.2f} wanted {} path n={} building {}",
                     (const char*)GetDebugName(), _walkSpeedWanted, speedWanted, pilotSpeedWanted, pilotHeadChange,
                     headChange, _inFormation, sqrtf((form - Position()).SquareSizeXZ()), form.Y() - Position().Y(),
                     static_cast<int>(unit->GetPlanningMode()), unit->GetPath().Size(), _inBuilding);
        }
    }

    const float avoidSpeedWanted = speedWanted;
    {
        float maxSpeed = Type()->GetMaxSpeedMs();
        float limitSpeed = Interpolativ(fabs(headChange), 0, H_PI / 4, maxSpeed, 0);
        saturate(speedWanted, -limitSpeed, +limitSpeed);
    }
    const float turnSpeedWanted = speedWanted;

    float turnWanted = headChange * 3;
    float delta = turnWanted - _turnWanted;
    saturate(delta, -5 * deltaT, +5 * deltaT);

    _turnWanted += delta;
    saturate(_turnWanted, -5, +5);
    if (_swimming)
    {
        // Sinkhole W3 (Malprave swimTurn): the swim action maps turn at most turnSpeed (1.2 rad/s), but the
        // request above winds up to 5. Once the heading was right it took a second to wind back down, the
        // swimmer overshot, was more than 45 deg off again (speed 0 above) and turned again: AI swimmers
        // spun in place whenever they needed a big turn. Keep the request within what the swim moves can do.
        const ActionMap* swimMap = Type()->GetActionMap(_primaryMove.id);
        const float swimTurn = swimMap ? swimMap->GetTurnSpeed() : 0;
        if (swimTurn > 0)
        {
            saturate(_turnWanted, -swimTurn, +swimTurn);
        }
    }

    ManPos minPos = ManPosLying;
    ManPos maxPos = ManPosStand;

    AIGroup* g = GetGroup();
    AISubgroup* sg = unit->GetSubgroup();

    float delay = 0.5f;

    if (IsLaunchDown())
    {
        delay = 3;
    }

    if (sg && sg->GetMode() == AISubgroup::DirectGo)
    {
        minPos = ManPosCombat; // disable lying - force run
    }
    else if (g && g->GetFlee())
    {
        minPos = ManPosCombat; // disable lying - force run
    }
    else if (LauncherFire())
    {
        // if RPG soldier is ready to fire, force weapon activation
        minPos = ManPosWeapon;
        maxPos = ManPosWeapon;
    }
    else if (_forceFireWeapon >= 0 && _forceFireWeapon == _currentWeapon && LauncherSelected() && LauncherReady())
    {
        // A scripted `fire` of a launcher (unit fire "LAWLauncher"): raise it as an AT soldier
        // in combat would. Without this a soldier out of combat stayed in his rifle move,
        // where FireWeapon refuses a missile, and the shot never left (CWA and Arma alike).
        minPos = ManPosWeapon;
        maxPos = ManPosWeapon;
    }
    else if (LauncherSelected() && LauncherReady() && fabs(speedWanted) < 0.5f && unit->GetCombatMode() >= CMCombat &&
             LauncherWanted())
    {
        // check if we should have launcher prepared
        delay = 2;
        // then delay before giving it up
        minPos = ManPosWeapon;
        maxPos = ManPosWeapon;
    }
    else if (_unitPos == UPAuto)
    {
        if (shootFirst && !IsDown())
        {
            minPos = maxPos = ManPosCombat; // AI-AIM-001: up and firing first; he lies down after the window
        }
        else if ((unit->IsDanger() || unit->IsPinnedDown()) && !_inBuilding)
        {
            maxPos = ManPosLying; // force lying (in danger, or pinned down by incoming fire)
        }
        else if (_hideBehind)
        {
            const Path& path = unit->GetPath();
            // check distance from target
            if (path.Size() >= 2)
            {
                float distance2 = path.End().Distance2(Position());
                if (distance2 > Square(5))
                {
                    if (distance2 > Square(30))
                    {
                        minPos = ManPosCombat;
                    }
                    maxPos = ManPosCombat; // enable lying, but do not force
                }
                else
                {
                    maxPos = ManPosLying; // force lying
                }
            }
            else if (speedWanted < 1.0f)
            {
                if (!IsDown() && RandomDecision(unit, 30, 0.7f))
                {
                    maxPos = ManPosCrouch;
                }
                else
                {
                    maxPos = ManPosLying;
                }
            }
        }
        else if (unit->GetCombatMode() == CMAware)
        {
            minPos = ManPosCombat;
            maxPos = ManPosCombat;
        }
        else if (unit->GetCombatMode() <= CMSafe)
        {
            minPos = ManPosStand;
            maxPos = ManPosStand;
        }
        else if (unit->GetCombatMode() == CMCombat)
        {
            // check speed wanted
            if (speedWanted < 2.0f && !_inBuilding)
            {
                // if we are not lying yet, consider crouching
                if (!IsDown() && RandomDecision(unit, 30, 0.3f))
                {
                    maxPos = ManPosCrouch;
                }
                else
                {
                    maxPos = ManPosLying;
                }
            }
            else
            {
                minPos = maxPos = ManPosCombat;
            }
        }
        else if (unit->GetCombatMode() == CMStealth)
        {
            // if there is no enemy known or expected, do not lay down

            int x = toIntFloor(Position().X() * InvLandGrid);
            int z = toIntFloor(Position().Z() * InvLandGrid);

            float exposure = SoldierStealthStanceExposure(GetGroup(), unit->IsHoldingFire(), x, z);

            if (exposure < 400 && speedWanted > 2.0f)
            {
                minPos = maxPos = ManPosCombat;
            }
            else
            {
                minPos = maxPos = ManPosLying;
            }
        }
    } // if (auto lay down)
    else if (_unitPos == UPUp)
    {
        minPos = ManPosCombat;
    }
    else if (_unitPos == UPDown)
    {
        maxPos = ManPosLying;
    }

    // check if we would like to use binocular

    if (maxPos == ManPosLying)
    {
        // LOG_DEBUG(Physics, "{}: force down",(const char *)GetDebugName());
        if (_fire._fireTarget && !_fire._firePrepareOnly)
        {
            // from some reason we are forced to lay down
            // we are aiming to some very near target - do not force lying down
            float dist2 = _fire._fireTarget->AimingPosition().Distance2(Position());
            if (dist2 < Square(60))
            {
                // we might crouch
                if (!_inBuilding && RandomDecision(unit, 60, 0.8f))
                {
                    maxPos = ManPosCrouch;
                }
                else
                {
                    maxPos = ManPosCombat;
                }
                // LOG_DEBUG(Physics, "  enable up");
            }
        }
    }

    bool forceStand = false;
    float slope = LandSlope(forceStand);
    if (!IsAbleToStand() || (!forceStand && !CanStand(slope)))
    {
        if (LauncherSelected())
        {
            minPos = ManPosWeapon;
        }
        else
        {
            minPos = ManPosLying;
        }
        maxPos = ManPosLying;
    }

    ActionMap* map = Type()->GetActionMap(_primaryMove.id);

    ManAction selAction = ManActN;

    int upDegree = map ? map->GetUpDegree() : ManPosStand;
    // (OP) an AWARE soldier standing still plays the combat map's relaxed stop/turn (rifle lowered). With the Arma
    // move sets that move belongs to the lowered-rifle map, whose upDegree is ManPosStand, so the posture check below
    // raised the rifle again (ManActCombat), the stop picked the relaxed move again, and the soldier raised and
    // lowered his weapon over and over. Standing in the combat map's own relaxed move counts as the combat posture.
    if (_posWanted == ManPosCombat && unit->GetCombatMode() == CMAware && upDegree != ManPosCombat)
    {
        for (ManAction relaxed : {ManActStopRelaxed, ManActTurnLRelaxed, ManActTurnRRelaxed})
        {
            const MoveId m = Type()->GetMove(ManPosCombat, relaxed);
            if (m != MoveIdNone && _primaryMove.id == m)
            {
                upDegree = ManPosCombat;
                break;
            }
        }
    }
    if (_posWanted < minPos || _posWantedTime > Glob.time + 30)
    {
        _posWanted = minPos;
        _posWantedTime = Glob.time + (GetInvAbility() * delay + delay * 0.5f) * GRandGen.RandomValue();
    }
    else if (_posWanted > maxPos)
    {
        _posWanted = maxPos;
        _posWantedTime = Glob.time + (GetInvAbility() * delay + delay * 0.5f) * GRandGen.RandomValue();
    }

    int primaryIndex = FindWeaponType(MaskSlotPrimary);
    int handGunIndex = FindWeaponType(MaskSlotHandGun);

    bool isWeapon = primaryIndex >= 0 || handGunIndex >= 0;
    if (!isWeapon)
    {
        if (_posWanted == ManPosCombat || _posWanted == ManPosStand)
        {
            _posWanted = ManPosNoWeapon;
            Time maxTime = Glob.time;
            if (_posWantedTime > maxTime)
            {
                _posWantedTime = maxTime;
            }
        }
        else if (_posWanted == ManPosLying)
        {
            _posWanted = ManPosLyingNoWeapon;
            Time maxTime = Glob.time;
            if (_posWantedTime > maxTime)
            {
                _posWantedTime = maxTime;
            }
        }
    }

    // LOG_DEBUG(Physics, "_posWanted {}",_posWanted);

    if (_posWanted == ManPosWeapon && _posWantedTime <= Glob.time)
    {
        selAction = ManActWeaponOn;
        // LOG_DEBUG(Physics, "{}: action weapon",(const char *)GetDebugName());
    }
    else if (CanObserveWithBinoculars(BinocularSelected(), _lookTargetTimeLeft, speedWanted))
    {
        selAction = ManActBinocOn;
    }
    else if (IsBinocularInMove())
    {
        selAction = ManActBinocOff;
    }
    else if (IsHandGunSelected() && IsPrimaryWeaponInMove())
    {
        selAction = ManActHandGunOn; // use hand gun
    }
    else if (!IsHandGunSelected() && IsHandGunInMove())
    {
        int actPos = GetActUpDegree();
        if (actPos == ManPosHandGunCrouch)
        {
            if (primaryIndex < 0)
            {
                selAction = ManActCivil;
            }
            else
            {
                selAction = ManActCrouch;
            }
        }
        else if (actPos == ManPosHandGunLying)
        {
            if (primaryIndex < 0)
            {
                selAction = ManActCivilLying;
            }
            else
            {
                selAction = ManActLying;
            }
        }
        else
        {
            PoseidonAssert(actPos == ManPosHandGunStand);
            if (primaryIndex < 0)
            {
                selAction = ManActCivil;
            }
            else
            {
                selAction = ManActCombat;
            }
        }
    }
    else if (upDegree != _posWanted && _posWantedTime <= Glob.time)
    {
        //_posWantedTime = TIME_MAX; // cancel request
        if (upDegree == ManPosWeapon)
        {
            if (_posWanted != ManPosWeapon)
            {
                selAction = IsHandGunSelected() ? ManActHandGunOn : ManActWeaponOff;
            }
            else
            {
                selAction = ManActWeaponOn;
            }
        }
        else if (_posWanted < ManPosNormalMin)
        {
        }
        else
        {
            if (_posWanted == ManPosLying)
            {
                if (upDegree != ManPosHandGunLying)
                {
                    if (IsHandGunSelected())
                    {
                        if (upDegree == ManPosHandGunCrouch || upDegree == ManPosHandGunStand)
                        {
                            selAction = ManActDown;
                        }
                        else
                        {
                            selAction = ManActHandGunOn;
                        }
                    }
                    else
                    {
                        selAction = ManActLying;
                    }
                }
            }
            else if (_posWanted == ManPosCrouch)
            {
                if (upDegree != ManPosWeapon && upDegree != ManPosHandGunCrouch)
                {
                    if (IsHandGunSelected())
                    {
                        if (upDegree == ManPosHandGunLying || upDegree == ManPosHandGunStand)
                        {
                            selAction = ManActDown;
                        }
                        else
                        {
                            selAction = ManActHandGunOn;
                        }
                    }
                    else
                    {
                        selAction = ManActCrouch;
                    }
                }
            }
            else if (_posWanted == ManPosCombat)
            {
                // note: some upDegrees may be valid
                if (upDegree != ManPosWeapon && upDegree != ManPosHandGunStand)
                {
                    if (IsHandGunSelected())
                    {
                        if (upDegree == ManPosHandGunLying)
                        {
                            selAction = ManActDown;
                        }
                        else if (upDegree == ManPosHandGunCrouch || upDegree == ManPosHandGunStand)
                        {
                            selAction = ManActUp;
                        }
                        else
                        {
                            selAction = ManActHandGunOn;
                        }
                    }
                    else
                    {
                        selAction = ManActCombat;
                    }
                }
            }
            else if (_posWanted == ManPosStand)
            {
                selAction = ManActStand;
            }
            else if (_posWanted == ManPosNoWeapon)
            {
                selAction = ManActCivil;
            }
            else if (_posWanted == ManPosLyingNoWeapon)
            {
                selAction = ManActCivilLying;
            }
            // LOG_DEBUG(Physics, "{}: action ch,   {}->{}",DNAME(),upDegree,_posWanted);
        }
    }
    if (_swimming)
    {
        // Sinkhole W3 (Malprave swimBoatsAI): no stances or weapon changes in the water -- the swim action
        // maps turn every such action into treading water, which kept the AI from ever choosing a move.
        // Always pick by speed instead.
        selAction = ManActN;
    }
    if (selAction == ManActN)
    {
        selAction = ManActStop;
        // normal movement - check speedWanted (maybe also speedAside?)
        float limitFast = map ? map->GetLimitFast() : 5;
        float limitSlow = map ? map->GetLimitFast() * 0.6f : 1;

        if (!_canMoveFast || !CanSprint(slope) && !IsDown())
        {
            limitFast = 100; // never true
        }
        if (!CanRun(slope) && !IsDown())
        {
            limitSlow = 100; // never true
        }
        if (speedWanted > limitFast)
        {
            selAction = ManActFastF;
        }
        else if (speedWanted > limitSlow)
        {
            selAction = ManActSlowF;
        }
        else if (speedWanted > 0.1f)
        {
            selAction = ManActWalkF;
        }
        else if (speedWanted < -0.1f)
        {
            selAction = ManActWalkB;
        }
        else if (speedWanted < -limitSlow)
        {
            selAction = ManActSlowB;
        }
        if (speedWanted < -limitFast)
        {
            selAction = ManActFastB;
        }

        if (unit->GetCombatMode() == CMAware)
        {
            // when in aware, do not use walking - looks to much combat'ish
            if (selAction == ManActWalkF)
            {
                selAction = ManActSlowF;
            }
            if (selAction == ManActWalkB)
            {
                selAction = ManActSlowB;
            }
        }
    }

    if (selAction == ManActStop)
    {
        if (fabs(_turnWanted) > 0.5f)
        {
            selAction = _turnWanted < 0 ? ManActTurnL : ManActTurnR;
            if (unit->GetCombatMode() == CMAware)
            {
                ManAction relAction = _turnWanted < 0 ? ManActTurnLRelaxed : ManActTurnRRelaxed;
                if (map->GetAction(relAction) != MoveIdNone)
                {
                    selAction = relAction;
                }
            }
        }
        else if (unit->GetCombatMode() == CMAware)
        {
            if (map->GetAction(ManActStopRelaxed) != MoveIdNone)
            {
                selAction = ManActStopRelaxed;
            }
        }
    }

    MoveId moveWanted = map ? map->GetAction(selAction) : GetDefaultMove();

    if (_forceMove.id != MoveIdNone)
    {
        SetMoveQueue(_forceMove, prec <= SimulateVisibleFar);
    }
    else
    {
        SetMoveQueue(MotionPathItem(moveWanted), prec <= SimulateVisibleFar);
    }

    // OP_A2_COSTLOG=1 (diagnostics only, off by default): every change of the move a soldier picks (stop, walk,
    // run, sprint) and the first stage that took the wanted speed under the run threshold. The stages, in order:
    // the path's own speed at this point (Path::SpeedAtCost -- the planned cost per metre), the pilot (leader or
    // formation pilot: _limitSpeed, speed mode, DirectGo, convoy wait), AvoidCollision, the turn limit
    // (headChange), then the slope gates of the move choice (CanRun / CanSprint, _canMoveFast).
    if (CostLogEnabled() && unit->GetPath().Size() >= 2)
    {
        static std::unordered_map<const Soldier*, int> lastAction; // diagnostics only, main thread
        const int act = static_cast<int>(selAction);
        auto [it, fresh] = lastAction.try_emplace(this, act);
        static int logged = 0;
        if ((fresh || it->second != act) && logged < 4000)
        {
            it->second = act;
            ++logged;
            const float limitFast = map ? map->GetLimitFast() : 5;
            const float limitSlow = map ? map->GetLimitFast() * 0.6f : 1;
            const float pathSpeed = PilotSpeed();
            const char* cause = "-";
            if (pathSpeed <= limitSlow)
                cause = "SpeedAtCost (path cost)";
            else if (pilotSpeedWanted <= limitSlow)
                cause = "pilot limit";
            else if (avoidSpeedWanted <= limitSlow)
                cause = "AvoidCollision";
            else if (turnSpeedWanted <= limitSlow)
                cause = "turn limit";
            else if (!CanRun(slope) && !IsDown())
                cause = "slope (CanRun)";
            else if (speedWanted > limitSlow && (!_canMoveFast || (!CanSprint(slope) && !IsDown())))
                cause = "no sprint (slope or _canMoveFast)";
            const AISubgroup* subgrp = unit->GetSubgroup();
            LOG_INFO(AI,
                     "A2 cost speed {}: action {} pos {:.0f} {:.0f} | path {:.2f} pilot {:.2f} avoid {:.2f} turn {:.2f} "
                     "final {:.2f} m/s | limitSlow {:.2f} limitFast {:.2f} slope {:.2f} canRun {} canSprint {} "
                     "moveFast {} limitSpeed {:.2f} | combat {} speedMode {} leader {} | cause: {}",
                     (const char*)GetDebugName(), act, Position().X(), Position().Z(), pathSpeed, pilotSpeedWanted,
                     avoidSpeedWanted, turnSpeedWanted, speedWanted, limitSlow, limitFast, slope, CanRun(slope) ? 1 : 0,
                     CanSprint(slope) ? 1 : 0, _canMoveFast ? 1 : 0, _limitSpeed, static_cast<int>(unit->GetCombatMode()),
                     subgrp ? static_cast<int>(subgrp->GetSpeedMode()) : -1, isLeader ? 1 : 0, cause);
        }
    }

    _walkSpeedWanted = speedWanted;
}

void Man::RestoreCargoStateAfterLoad()
{
    // Old saves and taking control of an AI passenger must not opt the player
    // into the weapon stance merely because an FFV animation was already active.
    if (Brain() && Brain()->IsPlayer() && !_cargoWeaponRequested && !IsActionInProgress(MFReload))
        if (const auto* seat = GetAvailableCargoWeaponSeat(); seat && _primaryMove.id >= 0 &&
            seat->OwnsAction(Type()->GetMoveName(_primaryMove.id)))
            _restoreMissingCargoPose = true;
    if (_restoreMissingCargoPose)
    {
        _restoreMissingCargoPose = false;
        AIUnit* unit = Brain();
        Transport* vehicle = unit ? unit->GetVehicleIn() : nullptr;
        if (IsLocal() && !_isDead && unit && unit->IsInCargo() && vehicle &&
            GetHierachyParent() == vehicle && !vehicle->IsDammageDestroyed())
        {
            for (int i = 0; i < vehicle->GetManCargo().Size(); ++i)
            {
                if (vehicle->GetManCargo()[i] != this)
                    continue;
                // Missing addon animation must not turn a seated passenger into
                // standing infantry. Resolve the actual seat after all load passes.
                SwitchVehicleAction(vehicle->CargoAction(i));
                _cargoReloadAfterLoad = MotionPathItem(MoveId(MoveIdNone));
                LOG_INFO(AI, "Restored cargo seat pose: optional animation unavailable or not requested");
                break;
            }
        }
    }
    if (_cargoReloadAfterLoad.id == MoveIdNone)
        return;
    const MotionPathItem pending = _cargoReloadAfterLoad;
    _cargoReloadAfterLoad = MotionPathItem(MoveId(MoveIdNone));
    const auto* seat = GetConfiguredCargoWeaponSeat();
    const auto* context = static_cast<const ActionContextDefault*>(pending.context.GetRef());
    bool validMuzzle = false;
    if (seat && seat->HasTransitions() && Brain()->IsInCargo() && context &&
        seat->OwnsAction(Type()->GetMoveName(_primaryMove.id)) &&
        strcmpi(Type()->GetMoveName(pending.id), seat->reloadAction) == 0 &&
        FindMagazine(context->param, context->param2))
    {
        for (int i = 0; i < NMagazineSlots(); ++i)
        {
            const auto& slot = GetMagazineSlot(i);
            if (IsCargoWeaponCandidate(i) &&
                slot._weapon->GetName() + RString("|") + slot._muzzle->GetName() == context->param3)
                validMuzzle = true;
        }
    }
    if (!validMuzzle)
    {
        LOG_WARN(AI, "Cargo reload save no longer matches a supported seat/magazine; ignoring action");
        return;
    }
    if (_primaryMove.id == pending.id)
    {
        _primaryMove.context = pending.context;
        _externalMove = pending;
        _externalMoveFinished = false;
    }
    else
        _externalQueue.Add(pending);
}

LSError Man::Serialize(ParamArchive& ar)
{
    // The diagnostic hold has no savegame or network representation.
    if (!_automaticCorpsePose || (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst)) ClearCorpsePose();
    if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst)
    {
        _combatLaneWait.Clear();
        _combatLastGate = "not-evaluated";
        _combatLaneYields = 0;
        _combatRepositionAfter = 0;
        _combatRepositionCandidate = _combatRepositions = 0;
        _combatMoveTarget = nullptr;
        _combatMoveUntil = 0;
        _combatCoverAims.Clear();
    }
    if (ar.IsSaving() && _automaticCorpsePose && !_automaticCorpsePose->frozen)
    {
        // An unsupported airborne corpse cannot be saved as a frozen pose. The
        // ordinary entity save must retain real falling motion for its authored
        // load fallback rather than the active controller's bookkeeping zero.
        _speed = _automaticCorpsePose->lastSpeed;
        _angVelocity = _automaticCorpsePose->lastAngularVelocity;
    }
    PARAM_CHECK(base::Serialize(ar))

    PARAM_CHECK(SerializeAutomaticCorpsePose(ar))

    if (!IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        PARAM_CHECK(ar.Serialize("cargoWeaponRequested", _cargoWeaponRequested, 1, false))
        if (ar.IsSaving())
        {
            RString name = _primaryMove.id == MoveIdNone ? "" : Type()->GetMoveName(_primaryMove.id);
            PARAM_CHECK(ar.Serialize("primaryMove", name, 1, ""))
            name = _secondaryMove.id == MoveIdNone ? "" : Type()->GetMoveName(_secondaryMove.id);
            PARAM_CHECK(ar.Serialize("secondaryMove", name, 1, ""))
        }
        else if (ar.GetPass() == ParamArchive::PassFirst)
        {
            _cargoReloadAfterLoad = MotionPathItem(MoveId(MoveIdNone));
            _restoreMissingCargoPose = false;
            RString name;
            PARAM_CHECK(ar.Serialize("primaryMove", name, 1, ""))
            if (name.GetLength() == 0)
            {
                _primaryMove = MotionPathItem(MoveId(MoveIdNone));
            }
            else
            {
                _primaryMove = MotionPathItem(Type()->GetMoveId(name));
                _restoreMissingCargoPose = _primaryMove.id == MoveIdNone;
            }
            PARAM_CHECK(ar.Serialize("secondaryMove", name, 1, ""))
            if (name.GetLength() == 0)
            {
                _secondaryMove = MotionPathItem(MoveId(MoveIdNone));
            }
            else
            {
                _secondaryMove = MotionPathItem(Type()->GetMoveId(name));
            }
        }

        PARAM_CHECK(ar.Serialize("primaryFactor", _primaryFactor, 1, 1))
        PARAM_CHECK(ar.Serialize("moveTime", _primaryTime, 1, 1))
        PARAM_CHECK(ar.Serialize("secMoveTime", _secondaryTime, 1, 1))
        // Preserve the pending fix if a script saves again before simulation.
        bool missingCargoPose = ar.IsSaving() && _restoreMissingCargoPose;
        PARAM_CHECK(ar.Serialize("opRestoreCargoPose", missingCargoPose, 1, false))
        if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassFirst)
            _restoreMissingCargoPose = _restoreMissingCargoPose || missingCargoPose;

        // Legacy saves retain pose/time but not action contexts. Preserve only
        // this explicitly supported cargo reload; do not replay other actions.
        RString cargoReloadMove, cargoReloadMuzzle;
        int cargoReloadCreator = -1, cargoReloadId = -1;
        if (ar.IsSaving())
        {
            const auto* seat = GetActiveCargoWeaponSeat();
            if (seat && seat->HasTransitions())
            {
                const MotionPathItem* pending = nullptr;
                const auto isReload = [&](const MotionPathItem& item) {
                    return item.id != MoveIdNone && item.context && item.context->function == MFReload &&
                           strcmpi(Type()->GetMoveName(item.id), seat->reloadAction) == 0;
                };
                if (isReload(_cargoReloadAfterLoad)) pending = &_cargoReloadAfterLoad;
                else if (isReload(_primaryMove)) pending = &_primaryMove;
                else if (isReload(_externalMove)) pending = &_externalMove;
                else for (int i = 0; i < _externalQueue.Size(); ++i)
                    if (isReload(_externalQueue[i])) { pending = &_externalQueue[i]; break; }
                if (pending)
                {
                    const auto* context = static_cast<const ActionContextDefault*>(pending->context.GetRef());
                    cargoReloadMove = seat->reloadAction;
                    cargoReloadCreator = context->param;
                    cargoReloadId = context->param2;
                    cargoReloadMuzzle = context->param3;
                }
            }
        }
        // Scalars normally load only in PassFirst. These locals must be read
        // again after references resolve, without changing the surrounding pass.
        const bool resolvedPass = ar.IsLoading() && ar.GetPass() == ParamArchive::PassSecond;
        if (resolvedPass) ar.FirstPass();
        const LSError cargoReloadError = [&]() -> LSError {
            PARAM_CHECK(ar.Serialize("opCargoReloadMove", cargoReloadMove, 1, ""))
            PARAM_CHECK(ar.Serialize("opCargoReloadCreator", cargoReloadCreator, 1, -1))
            PARAM_CHECK(ar.Serialize("opCargoReloadId", cargoReloadId, 1, -1))
            PARAM_CHECK(ar.Serialize("opCargoReloadMuzzle", cargoReloadMuzzle, 1, ""))
            return LSOK;
        }();
        if (resolvedPass) ar.SecondPass();
        PARAM_CHECK(cargoReloadError)
        if (ar.IsLoading() && ar.GetPass() == ParamArchive::PassSecond && cargoReloadMove.GetLength() > 0)
        {
            const MoveId reloadMove = Type()->GetMoveId(cargoReloadMove);
            if (reloadMove != MoveIdNone)
            {
                Ref<ActionContextDefault> context = new ActionContextDefault;
                context->function = MFReload;
                context->param = cargoReloadCreator;
                context->param2 = cargoReloadId;
                context->param3 = cargoReloadMuzzle;
                // Other entities' second passes and the attachment hierarchy
                // are not yet complete. Validate once simulation resumes.
                _cargoReloadAfterLoad = MotionPathItem(reloadMove, context);
            }
            else
                LOG_WARN(AI, "Cargo reload animation is absent; ignoring saved action");
        }

        PARAM_CHECK(ar.Serialize("walkSpeedWanted", _walkSpeedWanted, 1, 0))

        PARAM_CHECK(ar.Serialize("whenScreamed", _whenScreamed, 1, TIME_MAX))

        PARAM_CHECK(ar.Serialize("tired", _tired, 1, 0))
        PARAM_CHECK(ar.Serialize("hideBody", _hideBody, 1, 0))
        PARAM_CHECK(ar.Serialize("hideBodyWanted", _hideBodyWanted, 1, 0))
        PARAM_CHECK(ar.SerializeEnum("unitPos", _unitPos, 1, (UnitPosition)UPAuto))

        PARAM_CHECK(ar.SerializeRef("flagCarrier", _flagCarrier, 1))
        PARAM_CHECK(ar.SerializeRef("laserTarget", _laserTarget, 1))
        PARAM_CHECK(ar.Serialize("laserTargetOn", _laserTargetOn, 1, false))

        PARAM_CHECK(ar.SerializeRef("ladderBuilding", _ladderBuilding, 1))
        PARAM_CHECK(ar.Serialize("ladderIndex", _ladderIndex, 1, -1))
        PARAM_CHECK(ar.Serialize("ladderPosition", _ladderPosition, 1, -1))

        PARAM_CHECK(ar.SerializeRefs("pipeBombs", _pipeBombs, 1))

        PARAM_CHECK(ar.Serialize("handGun", _handGun, 1, false))

        if (ar.IsLoading())
        {
            ScanNVG();
        }

        if (ar.IsLoading())
        {
            RecalcGunTransform();
            if (IsInLandscape())
            {
                RecalcPositions(*this);
            }
            else
            {
                _aimingPositionWorld = VZero;
                _cameraPositionWorld = VZero;
            }
        }
    }
    return LSOK;
}

NetworkMessageType Man::GetNMType(NetworkMessageClass cls) const
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            return NMTUpdateMan;
        case NMCUpdatePosition:
            return NMTUpdatePositionMan;
        default:
            return base::GetNMType(cls);
    }
}

class IndicesUpdateMan : public IndicesUpdateVehicleBrain
{
    typedef IndicesUpdateVehicleBrain base;

  public:
    int hideBodyWanted;
    int tired;
    int walkSpeedWanted;
    int unitPos;
    int flagCarrier;
    int nvg;
    int ladderBuilding;
    int ladderIndex;
    int ladderPosition;

    IndicesUpdateMan();
    NetworkMessageIndices* Clone() const override { return new IndicesUpdateMan; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesUpdateMan::IndicesUpdateMan()
{
    hideBodyWanted = -1;
    tired = -1;
    walkSpeedWanted = -1;
    unitPos = -1;
    flagCarrier = -1;
    nvg = -1;
    ladderBuilding = -1;
    ladderIndex = -1;
    ladderPosition = -1;
}

void IndicesUpdateMan::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(hideBodyWanted)
    SCAN(tired)
    SCAN(walkSpeedWanted)
    SCAN(unitPos)
    SCAN(flagCarrier)
    SCAN(nvg)
    SCAN(ladderBuilding);
    SCAN(ladderIndex);
    SCAN(ladderPosition);
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdateMan()
{
    using namespace Poseidon;
    return new IndicesUpdateMan();
}
namespace Poseidon
{

class IndicesUpdatePositionMan : public IndicesUpdatePositionVehicle
{
    typedef IndicesUpdatePositionVehicle base;

  public:
    int manUpdPos;
    int move;

    IndicesUpdatePositionMan();
    NetworkMessageIndices* Clone() const override { return new IndicesUpdatePositionMan; }
    void Scan(NetworkMessageFormatBase* format) override;
};

IndicesUpdatePositionMan::IndicesUpdatePositionMan()
{
    manUpdPos = -1;
    move = -1;
}

void IndicesUpdatePositionMan::Scan(NetworkMessageFormatBase* format)
{
    base::Scan(format);

    SCAN(manUpdPos)
    SCAN(move)
}

} // namespace Poseidon
NetworkMessageIndices* GetIndicesUpdatePositionMan()
{
    using namespace Poseidon;
    return new IndicesUpdatePositionMan();
}
namespace Poseidon
{

NetworkMessageFormat& Man::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    switch (cls)
    {
        case NMCUpdateGeneric:
            base::CreateFormat(cls, format);

            format.Add("hideBodyWanted", NDTFloat, NCTFloat0To1, DEFVALUE(float, 0),
                       DOC_MSG("Wanted state of body (1 .. fully hidden)"), ET_ABS_DIF, ERR_COEF_VALUE_MINOR);

            format.Add("tired", NDTFloat, NCTFloat0To1, DEFVALUE(float, 0), DOC_MSG("How man is tired"));
            format.Add("walkSpeedWanted", NDTFloat, NCTNone, DEFVALUE(float, 0), DOC_MSG("Wanted speed"));
            format.Add("unitPos", NDTInteger, NCTSmallUnsigned, DEFVALUE(int, UPAuto), DOC_MSG("Up / down state"));
            format.Add("flagCarrier", NDTRef, NCTNone, DEFVALUENULL, DOC_MSG("Carried flag"), ET_NOT_EQUAL,
                       ERR_COEF_MODE);
            format.Add("nvg", NDTBool, NCTNone, DEFVALUE(bool, false), DOC_MSG("Night vision is active"), ET_ABS_DIF,
                       ERR_COEF_VALUE_MAJOR);

            format.Add("ladderBuilding", NDTRef, NCTNone, DEFVALUENULL, DOC_MSG("Ladder ID"), ET_NOT_EQUAL,
                       ERR_COEF_MODE);
            format.Add("ladderIndex", NDTInteger, NCTSmallSigned, DEFVALUE(int, -1), DOC_MSG("Ladder ID"), ET_NOT_EQUAL,
                       ERR_COEF_VALUE_MAJOR);
            format.Add("ladderPosition", NDTFloat, NCTFloat0To1, DEFVALUE(float, 0), DOC_MSG("Position on ladder"),
                       ET_ABS_DIF, ERR_COEF_VALUE_MAJOR);

            break;
        case NMCUpdatePosition:
            base::CreateFormat(cls, format);
            format.Add("manUpdPos", NDTRawData, NCTNone, DEFVALUERAWDATA, DOC_MSG("Encoded position"), ET_UPD_MAN_POS,
                       1);
            format.Add("move", NDTString, NCTStringMove, DEFVALUE(RString, "Stand"), DOC_MSG("Current animation"),
                       ET_NOT_EQUAL, ERR_COEF_MODE);
            break;
        default:
            base::CreateFormat(cls, format);
            break;
    }
    return format;
}

TMError Man::TransferMsg(NetworkMessageContext& ctx)
{
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
            TMCHECK(base::TransferMsg(ctx))
            {
                PoseidonAssert(dynamic_cast<const IndicesUpdateMan*>(ctx.GetIndices()))
                    const IndicesUpdateMan* indices = static_cast<const IndicesUpdateMan*>(ctx.GetIndices());

                ITRANSF(hideBodyWanted)
                ITRANSF(tired)
                ITRANSF(walkSpeedWanted)
                ITRANSF_ENUM(unitPos)
#if LOG_FLAG_CHANGES
                if (!ctx.IsSending())
                {
                    EntityAI* veh = _flagCarrier;
                    ITRANSF_REF(flagCarrier);
                    if (_flagCarrier != veh)
                        RptF("Flags: Remote %s: set flag carrier to %s", (const char*)GetDebugName(),
                             _flagCarrier ? (const char*)_flagCarrier->GetDebugName() : "nullptr");
                }
                else
                    ITRANSF_REF(flagCarrier);
#else
                ITRANSF_REF(flagCarrier)
#endif
                ITRANSF(nvg)
                ITRANSF_REF(ladderBuilding)
                ITRANSF(ladderIndex)
                ITRANSF(ladderPosition)
            }
            break;
        case NMCUpdatePosition:
            TMCHECK(base::TransferMsg(ctx))
            {
                PoseidonAssert(dynamic_cast<const IndicesUpdatePositionMan*>(ctx.GetIndices()))
                    const IndicesUpdatePositionMan* indices =
                        static_cast<const IndicesUpdatePositionMan*>(ctx.GetIndices());

                if (ctx.IsSending())
                {
                    NetworkUpdManPos pos;
                    pos.gunXRotWantedC = EncodeRot8b(_gunXRotWanted);
                    pos.gunYRotWantedC = EncodeRot8b(_gunYRotWanted);
                    pos.headXRotWantedC = EncodeRot8b(_headXRotWanted);
                    pos.headYRotWantedC = EncodeRot8b(_headYRotWanted);
                    TMCHECK(ctx.IdxSendRaw(indices->manUpdPos, &pos, sizeof(pos)));
                }
                else
                {
                    void* data;
                    int size;
                    TMCHECK(ctx.IdxGetRaw(indices->manUpdPos, data, size));
                    if (size == sizeof(NetworkUpdManPos))
                    {
                        const NetworkUpdManPos& pos = *(NetworkUpdManPos*)data;
                        _gunXRotWanted = DecodeRot8b(pos.gunXRotWantedC);
                        _gunYRotWanted = DecodeRot8b(pos.gunYRotWantedC);
                        _headXRotWanted = DecodeRot8b(pos.headXRotWantedC);
                        _headYRotWanted = DecodeRot8b(pos.headYRotWantedC);
                    }
                    else
                    {
                        Fail("Bad size of NetworkUpdManPos field");
                    }
                }

                if (ctx.IsSending())
                {
                    int n = _queueMove.Size();
                    MoveId id = (n == 0 ? _primaryMove.id : _queueMove[n - 1].id);
                    RString name = id < 0 ? "" : Type()->GetMoveName(id);
                    TMCHECK(ctx.IdxTransfer(indices->move, name))
                }
                else
                {
                    if (IsInLandscape())
                    {
                        RString name;
                        TMCHECK(ctx.IdxTransfer(indices->move, name))
                        if (name.GetLength() > 0)
                        {
                            ChangeMoveQueue(MotionPathItem(Type()->GetMoveId(name)));
                        }

                        RecalcPositions(*this);
                    }
                    else
                    {
                        _aimingPositionWorld = VZero;
                        _cameraPositionWorld = VZero;
                    }
                }
            }
            break;
        default:
            return base::TransferMsg(ctx);
    }
    return TMOK;
}

float Man::CalculateError(NetworkMessageContext& ctx)
{
    float error = 0;
    switch (ctx.GetClass())
    {
        case NMCUpdateGeneric:
        {
            error += base::CalculateError(ctx);

            PoseidonAssert(dynamic_cast<const IndicesUpdateMan*>(ctx.GetIndices())) const IndicesUpdateMan* indices =
                static_cast<const IndicesUpdateMan*>(ctx.GetIndices());

            ICALCERR_NEQREF(EntityAI, flagCarrier, ERR_COEF_MODE)
            ICALCERR_NEQREF(EntityAI, ladderBuilding, ERR_COEF_MODE)
            ICALCERRE_NEQ(int, ladderIndex, _ladderIndex, ERR_COEF_VALUE_MAJOR);
            ICALCERRE_NEQ(float, ladderPosition, _ladderPosition, ERR_COEF_VALUE_MAJOR);
        }
        break;
        case NMCUpdatePosition:
        {
            error += base::CalculateError(ctx);

            PoseidonAssert(dynamic_cast<const IndicesUpdatePositionMan*>(ctx.GetIndices()))
                const IndicesUpdatePositionMan* indices =
                    static_cast<const IndicesUpdatePositionMan*>(ctx.GetIndices());

            int n = _queueMove.Size();
            MoveId id = (n == 0 ? _primaryMove.id : _queueMove[n - 1].id);
            RString name = id < 0 ? "" : Type()->GetMoveName(id);
            ICALCERRE_NEQSTR(move, name, ERR_COEF_STRUCTURE)

            {
                AutoArray<char> temp;
                if (ctx.IdxTransfer(indices->manUpdPos, temp) == TMOK && temp.Size() == sizeof(NetworkUpdManPos))
                {
                    NetworkUpdManPos& d = *(NetworkUpdManPos*)temp.Data();
                    error += fabs(DecodeRot8b(d.headXRotWantedC) - _headXRotWanted) * ERR_COEF_VALUE_MINOR;
                    error += fabs(DecodeRot8b(d.headYRotWantedC) - _headYRotWanted) * ERR_COEF_VALUE_MINOR;
                    error += fabs(DecodeRot8b(d.gunXRotWantedC) - _gunXRotWanted) * ERR_COEF_VALUE_MINOR;
                    error += fabs(DecodeRot8b(d.gunYRotWantedC) - _gunYRotWanted) * ERR_COEF_VALUE_MINOR;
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

void Man::SetFlagCarrier(EntityAI* veh)
{
    _flagCarrier = veh;

#if LOG_FLAG_CHANGES
    RptF("Flags: Local %s: set flag carrier to %s", (const char*)GetDebugName(),
         veh ? (const char*)veh->GetDebugName() : "nullptr");
#endif
}

void Man::ProcessGetIn()
{
    Fail("obsolete");
}

MovesTypeBank MovesTypes;
} // namespace Poseidon

namespace Poseidon::Foundation
{
template class Link<MovesType>;
template class Link<BlendAnimType>;
template class Ref<NetworkObject>;
} // namespace Poseidon::Foundation
