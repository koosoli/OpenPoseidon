#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Dev/Diag/OpDiag.hpp> // DIAG-001 hooks, empty unless POSEIDON_DIAG
#include <Poseidon/AI/AISight.hpp>
#include <Poseidon/AI/AIDangerList.hpp> // AI-XRAY-004: typed dangers
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/World/Entities/Weapons/A3ShotLayers.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Graphics/Rendering/Effects/MuzzleBurst.hpp>
#include <algorithm>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AIRadio.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/SimVehicleCost.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Entities/Weapons/RecoilTuning.hpp>
#include <Poseidon/World/Entities/Weapons/FireCadence.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Audio/Core/WaveLifecycle.hpp>
#include <float.h>
#include <limits.h>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Containers/BankArray.hpp>
#include <Poseidon/Foundation/Containers/StaticArray.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <cstdlib>
#include <map>
#include <string>
#include <cstdio>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathDefs.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#include <Poseidon/Foundation/Types/LLinks.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/Types/RemoveLinks.hpp>
#include <Poseidon/Foundation/platform.hpp>
#include <Random/randomGen.hpp>
#include <Poseidon/Foundation/Strings/Bstring.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Thing.hpp>
#include <Poseidon/Game/OperMap.hpp>
#include <Poseidon/World/Simulation/FrameInv.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Dev/Diag/DiagModes.hpp>
#include <Poseidon/Dev/Debug/DebugCheats.hpp>
#include <Poseidon/Graphics/Rendering/Draw/SpecLods.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/World/Entities/Infantry/MoveActions.hpp>
#include <Poseidon/World/Detection/Detector.hpp>
#include <Poseidon/Foundation/Enums/EnumNames.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Foundation/Strings/Mbcs.hpp>
#include <Poseidon/World/Entities/Weapons/Ballistics.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/VehicleSmoke.hpp>

extern void SDLGamepad_PlayRamp(float beg, float end, float dur);

namespace Poseidon
{
using namespace Foundation;
using Foundation::EnumName;
extern void SDLGamepad_SetEngine(float mag);

using namespace Dev;

static BankArray<RecoilFunction> RecoilFunctions;

inline float CalcHitDammage(float distance2, float valRange2)
{
    if (distance2 <= valRange2)
    {
        return 1;
    }
    else
    {
        return valRange2 * valRange2 / (distance2 * distance2);
    }
}

float EntityAI::DirectLocalHit(int component, float val)
{
    if (!_allowDammage)
    {
        return 0;
    }
    if (component < 0)
    {
        return 1;
    }
    // scan for corresponding hitpoint
    const HitPointList& hitpoints = GetType()->GetHitPoints();
    for (int i = 0; i < hitpoints.Size(); i++)
    {
        const HitPoint& hit = *hitpoints[i];
        if (!hit.IsConnectedCC(component))
        {
            continue;
        }

        float hitVal = val * hit.GetInvArmor();

        float oldHit = _hit[i];
        float newHit = oldHit + hitVal;
        saturateMin(newHit, 1);
        _hit[i] = newHit;

        return hit.GetPassThrough();
    }
    return 1;
}

void EntityAI::ChangeHit(int i, float newHit)
{
    float oldHit = _hit[i];
    saturateMin(newHit, 1);
    _hit[i] = newHit;
    if ((oldHit < 0.5 && newHit >= 0.5) || (oldHit < 0.7 && newHit >= 0.7) || (oldHit < 0.9 && newHit >= 0.9))
    {
        ShowDammage(i);
    }
}

float EntityAI::LocalHit(Vector3Par pos, float val, float valRange)
{
    if (!_allowDammage)
    {
        return 0;
    }
    // scan all hitpoints and dammage them
    Shape* hitShape = _shape->HitpointsLevel();
    if (!hitShape)
    {
        return 1;
    }

    Animate(_shape->FindHitpoints());

    if (valRange < 0)
    {
        // note: this change of local dammage model was done
        // to improve hit locality for soldiers
        // time showed in is suitable for all vehicles
        valRange *= 0.25; // smaller area around direct hit
                          // val *= 2; // but stronger effect
    }

    float valRange2 = Square(valRange);
    const HitPointList& hitpoints = GetType()->GetHitPoints();
    for (int i = 0; i < hitpoints.Size(); i++)
    {
        const HitPoint& hit = *hitpoints[i];
        int index = hit.GetSelection();
        if (index >= 0)
        {
            const NamedSelection& sel = hitShape->NamedSel(index);
            for (int j = 0; j < sel.Size(); j++)
            {
                int pIndex = sel[j];
                Vector3Val hitPt = hitShape->Pos(pIndex);
                float distance2 = hitPt.Distance2(pos);
                float dammage = val * CalcHitDammage(distance2, valRange2);
                if (dammage > 1e-4)
                {
                    float hitVal = dammage / hit.GetArmor();
                    ChangeHit(i, _hit[i] + hitVal);
                }
            }
        }
    }
    Deanimate(_shape->FindHitpoints());
    return GetType()->GetStructuralDammageCoef();
}

static bool FindCeaseFireInRadio(RadioChannel& radio, AIUnit* to)
{
    // check radio channel
    int index = INT_MAX;
    while (true)
    {
        RadioMessage* msg = radio.FindPrevMessage(RMTCeaseFire, index);
        if (!msg)
        {
            break;
        }
        AI_ERROR(dynamic_cast<RadioMessageCeaseFire*>(msg));
        RadioMessageCeaseFire* msgTyped = static_cast<RadioMessageCeaseFire*>(msg);
        AI_ERROR(msgTyped);
        if (msgTyped->GetTo() == to)
        {
            return true;
        }
    }

    {
        RadioMessage* msg = radio.GetActualMessage();
        if (msg && msg->GetType() == RMTCeaseFire)
        {
            AI_ERROR(dynamic_cast<RadioMessageCeaseFire*>(msg));
            RadioMessageCeaseFire* msgTyped = static_cast<RadioMessageCeaseFire*>(msg);
            AI_ERROR(msgTyped);
            if (msgTyped->GetTo() == to)
            {
                return true;
            }
        }
    }

    return false;
}

void EntityAI::ShowDammage(int part)
{
    if (part < 0 || part >= _hit.Size())
    {
        return;
    }
    RString name = HitpointName(part);
    OnEvent(EEDammaged, name, _hit[part]);
}

void EntityAI::HitBy(EntityAI* killer, float howMuch, RString ammo)
{
    if (IsLocal() && howMuch >= 0.05 && killer && !_isDead)
    {
        GStats.OnVehicleDamaged(this, killer, howMuch, ammo);
        GetNetworkManager().OnVehicleDamaged(this, killer, howMuch, ammo);
    }
    if (IsLocal() && howMuch >= 0.05 && !_isDead)
    {
        OnEvent(EEHit, killer, howMuch);
    }
    base::HitBy(killer, howMuch, ammo);
    AIGroup* g = GetGroup();
    // AI-XRAY-004: the victim notes where the shooter is, squadmates near him that he was hit or killed
    if ((DangerList::Enabled() || DangerList::BadCoverEnabled()) && howMuch > 0.01f)
    {
        AIUnit* me = CommanderUnit();
        AICenter* myCenter = g ? g->GetCenter() : nullptr;
        // only an enemy's fire: not a friend's stray round, a fall, a friendly truck, his own grenade
        const bool hostile = me && killer && killer != this && myCenter && !myCenter->IsFriendly(killer->GetTargetSide());
        // AI-XRAY-006: hit by the enemy while hiding behind something: that cover is bad for his side
        if (hostile && me->IsFreeSoldier() && DangerList::BadCoverEnabled())
        {
            const Object* cover = GetHideBehind();
            if (cover && Position().DistanceXZ(cover->Position()) < cover->CollisionSize() + CollisionSize() + 4.0f)
            {
                DangerList::NoteBadCover(myCenter, Position());
                // and he moves on himself (X-Ray): drop this cover and look again now (HideThink keeps a soldier
                // behind his cover otherwise); the new search skips the bad spot
                _hideBehind = nullptr;
                _hideRefreshTime = Glob.time - 10;
            }
        }
        if (hostile && me->IsFreeSoldier()) // a soldier on foot (not a hit vehicle's commander)
        {
            // where it came from is a guess, as the stock reaction's +-100 m reveal of the killer is
            const float dist = killer->Position().Distance(Position());
            DangerList::Note(me, DangerList::Type::Hit, killer->Position(), dist * 0.1f);
        }
        if (hostile && g && me->IsFreeSoldier()) // a soldier on foot (a hit vehicle is not a squadmate down)
        {
            const DangerList::Type what =
                IsDammageDestroyed() ? DangerList::Type::SquadmateDied : DangerList::Type::SquadmateHit;
            for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            {
                AIUnit* mate = g->UnitWithID(id);
                if (mate && mate != me)
                {
                    DangerList::Note(mate, what, Position());
                }
            }
        }
    }
    if (g && killer)
    {
        AIUnit* killerUnit = killer->CommanderUnit();
        if (!killerUnit)
        {
            return;
        }
        AIGroup* killerGroup = killerUnit->GetGroup();
        // if we are dammaged by other unit of the same group,  do not react
        if (!killerGroup)
        {
            return;
        }
        AICenter* killerCenter = killerGroup->GetCenter();
        if (!killerCenter)
        {
            return;
        }
        if (killerGroup == g &&
            (!CommanderUnit() || CommanderUnit()->GetPerson()->GetExperience() >= ExperienceRenegadeLimit))
        {
            AIUnit* sender = CommanderUnit();
            if (howMuch >= 0.05 && killer != this && killerUnit->GetVehicleIn() != this &&
                (!sender || sender->GetVehicleIn() != killer))
            {
                Log("Friendly fire (in group): %s by %s (%s)", (const char*)GetDebugName(),
                    (const char*)killer->GetDebugName(), (const char*)killer->GetType()->GetName());
                RadioChannel& radio = g->GetRadio();
                if (!FindCeaseFireInRadio(radio, killerUnit))
                {
                    if (!sender || sender->GetPerson()->IsDammageDestroyed())
                    {
                        sender = g->Leader();
                    }
                    if (sender && !sender->GetPerson()->IsDammageDestroyed() && !sender->IsAnyPlayer())
                    {
                        radio.Transmit(new RadioMessageCeaseFire(sender, killerUnit, true),
                                       killerCenter->GetLanguage());
                    }
                }
            }
            return;
        }
        // reveal killer (at random position around us)
        Vector3 pos = Position() + Vector3(GRandGen.RandomValue() * 200 - 100, GRandGen.RandomValue() * 20 - 10,
                                           GRandGen.RandomValue() * 200 - 100);
        float accuracy = 0.1;
        float sideAcc = 1.5;
        float delay = 0.8f * GetInvAbility();
        float delayOtherUnits = 15;
        // reveal side of killer
        // reporting units knows almost immediatelly about the target
        // other units will notice it after a short delay
        g->AddTarget(killer, accuracy, sideAcc, delayOtherUnits, &pos, CommanderUnit(), delay);

        // do not disclose when killer is friendly
        AICenter* gCenter = g->GetCenter();
        if (!gCenter)
        {
            return;
        }
        if (gCenter->IsEnemy(killerCenter->GetSide()))
        {
            AIUnit* vehBrain = CommanderUnit();
            if (vehBrain)
            {
                vehBrain->Disclose();
                if (PilotUnit() && PilotUnit() != vehBrain)
                {
                    PilotUnit()->Disclose();
                }
                if (GunnerUnit() && GunnerUnit() != vehBrain)
                {
                    GunnerUnit()->Disclose();
                }
            }
        }
        else if (gCenter == killerCenter &&
                 (!CommanderUnit() || CommanderUnit()->GetPerson()->GetExperience() >= ExperienceRenegadeLimit))
        {
            AIUnit* sender = CommanderUnit();
            if (howMuch >= 0.05 && killer != this && killerUnit->GetVehicleIn() != this &&
                (!sender || sender->GetVehicleIn() != killer))
            {
                Log("Friendly fire: %s by %s (%s), dist %.1f", (const char*)GetDebugName(),
                    (const char*)killer->GetDebugName(), (const char*)killer->GetType()->GetName(),
                    killer->Position().Distance(Position()));
                RadioChannel& radio = gCenter->GetRadio();
                if (!FindCeaseFireInRadio(radio, killerUnit))
                {
                    if (!sender || sender->GetPerson()->IsDammageDestroyed())
                    {
                        sender = g->Leader();
                    }
                    if (sender && !sender->GetPerson()->IsDammageDestroyed() && !sender->IsAnyPlayer())
                    {
                        radio.Transmit(new RadioMessageCeaseFire(sender, killerUnit, false),
                                       killerCenter->GetLanguage());
                    }
                }
            }
        }
    }
}

void EntityAI::DoDammage(EntityAI* owner, Vector3Par pos, float val, float valRange, RString ammo)
{
    if (owner)
    {
        _lastDammage = owner;
        _lastDammageTime = Glob.time;
    }

    base::DoDammage(owner, pos, val, valRange, ammo);
}

bool EntityAI::IsDammageDestroyed() const
{
    if (_isDead)
    {
        return true;
    }
    return base::IsDammageDestroyed();
}

void EntityAI::Repair(float ammount)
{
    {
        // repair all hitpoints
        for (int i = 0; i < _hit.Size(); i++)
        {
            _hit[i] = 0;
        }
    }
    base::Repair(ammount);
}

void EntityAI::SetDammage(float dammage)
{
    if (!_allowDammage && dammage > GetTotalDammage())
    {
        return;
    }

    for (int i = 0; i < _hit.Size(); i++)
    {
        _hit[i] = dammage;
    }
    bool doDammage = GetTotalDammage() > dammage;
    base::SetDammage(dammage);
    if (doDammage)
    {
        ReactToDammage();
    }
    _isDead = false;
    _isDead = IsDammageDestroyed();
}

void EntityAI::ReactToDammage() {}

void EntityAI::Destroy(EntityAI* killer, float overkill, float minExp, float maxExp)
{
#if POSEIDON_DIAG
    Dev::OpDiag::OnDeath(this, killer); // DIAG-001
#endif
    if (IsLocal())
    {
        Arma1Compat::LogArmaDeath(this, killer); // Arma 2/3 test runs only
        OnEvent(EEKilled, killer);
        GStats.OnVehicleDestroyed(this, killer);
        GetNetworkManager().OnVehicleDestroyed(this, killer);
    }
    base::Destroy(killer, overkill, minExp, maxExp);
    if (killer)
    {
        // use Entity member to get original target side
        // all dead bodies are considered civilian
        TargetSide origSide = Entity::GetTargetSide();

        // increase killer's experience
        AIUnit* kBrain = killer->CommanderUnit();
        if (kBrain)
        {
            kBrain->IncreaseExperience(*GetType(), origSide);
            // send radio message
            AIGroup* killerGroup = kBrain->GetGroup();
            if (killerGroup && killerGroup->GetCenter()->IsEnemy(origSide))
            {
                // find corresponding target
                Target* tar = killerGroup->FindTargetAll(this);
                if (tar)
                {
                    // mark killer
                    // when destroyed will be set, it will be marked for reporting
                    tar->idKiller = killer;
                }
            }
        }
        if (killer->GunnerUnit() && killer->GunnerUnit() != kBrain)
        {
            killer->GunnerUnit()->IncreaseExperience(*GetType(), origSide);
        }
        if (killer->PilotUnit() && killer->PilotUnit() != kBrain)
        {
            killer->PilotUnit()->IncreaseExperience(*GetType(), origSide);
        }
    }
}

/*!
\param creator player id of client where magazine was created
\param id unique id of magazine on given client
\return pointer to magazine or nullptr when not found
*/
const Magazine* EntityAI::FindMagazine(int creator, int id) const
{
    for (int i = 0; i < NMagazines(); i++)
    {
        const Magazine* magazine = GetMagazine(i);
        if (!magazine)
        {
            continue;
        }
        if (magazine->_creator == creator && magazine->_id == id)
        {
            return magazine;
        }
    }
    return nullptr;
}

const Magazine* EntityAI::FindMagazine(RString name) const
{
    Ref<MagazineType> type = MagazineTypes.New(name);
    const Magazine* magazine = nullptr;
    int ammo = 0;
    for (int i = 0; i < NMagazines(); i++)
    {
        const Magazine* m = GetMagazine(i);
        if (!m)
        {
            continue;
        }
        if (m->_type != type)
        {
            continue;
        }
        if (m->_ammo > ammo && !IsMagazineUsed(m))
        {
            magazine = m;
            ammo = m->_ammo;
        }
    }
    return magazine;
}

/*!
\param magazine checked magazine
\return true if magazine is used (loaded) in some weapon
*/
bool EntityAI::IsMagazineUsed(const Magazine* magazine) const
{
    if (magazine->_ammo <= 0)
    {
        return false;
    }

    for (int i = 0; i < NMagazineSlots(); i++)
    {
        if (GetMagazineSlot(i)._magazine == magazine)
        {
            return true;
        }
    }
    return false;
}

/*!
\param s index of slot reload to
\param m index of reloading magazine
\param afterAnimation true if reload immediatelly (no delay)
*/
bool EntityAI::ReloadMagazineTimed(int s, int m, bool afterAnimation)
{
    if (m >= NMagazines() || s >= NMagazineSlots())
    {
        return false;
    }

    Magazine* magazine = GetMagazine(m);
    if (!magazine)
    {
        return false;
    }

    MagazineSlot& slot = _magazineSlots[s];
    Magazine* oldMagazine = slot._magazine;
    if (oldMagazine == magazine)
    {
        // FIX: do not reload magazine with itself
        return false;
    }

    const MuzzleType* muzzle = slot._muzzle;
    if (!muzzle->CanUse(magazine->_type))
    {
        RptF("Cannot use magazine %s in muzzle %s", (const char*)magazine->_type->GetName(),
             (const char*)muzzle->GetName());
        return false;
    }

    if (muzzle->_a3Modes.Size() > 0 ? magazine->_type->_modes.Size() == 0 : magazine->_type->_modes.Size() != muzzle->_nModes)
    {
        LOG_ERROR(AI, "Error: Reload magazine {} into {} {}", (const char*)magazine->_type->GetName(),
                  (const char*)slot._weapon->GetName(), (const char*)muzzle->GetName());
        return false;
    }

    if (!muzzle->Mode(magazine->_type, slot._mode))
    {
        return false;
    }

    // destroy empty magazine
    if (oldMagazine && oldMagazine->_ammo == 0)
    {
        RemoveMagazine(oldMagazine);
    }

    // prepare magazine
    magazine->_reloadMagazine =
        afterAnimation ? 0 : muzzle->_magazineReloadTime * GetInvAbility() * GRandGen.PlusMinus(1, 0.2);
    const WeaponModeType* mode = muzzle->Mode(magazine->_type, slot._mode);

    // vary reload time depending on skill in range 0..2

    float reloadAbility = (GetInvAbility() - 1) * 0.25 + 1;
    // compress reload ability to range 1..2

    magazine->_reload = mode->_reloadTime * reloadAbility * GRandGen.PlusMinus(1, 0.1);

    // change in all slots with curent muzzle
    for (int j = 0; j < _magazineSlots.Size(); j++)
    {
        MagazineSlot& slot = _magazineSlots[j];
        if (slot._muzzle == muzzle)
        {
            slot._magazine = magazine;
        }
    }
    return true;
}

/*!
\param muzzle reloaded muzzle
\param oldMagazineType prefered magazine type
\return index of magazine if found, otherwise -1
*/
int EntityAI::FindMagazineByType(const MuzzleType* muzzle, const MagazineType* oldMagazineType)
{
    // search for reserve magazine
    // first search the same type as old magazine
    if (oldMagazineType)
    {
        int ammoMax = 0;
        int jBest = -1;
        for (int j = 0; j < NMagazines(); j++)
        {
            Magazine* magazine = GetMagazine(j);
            if (magazine && magazine->_type == oldMagazineType && magazine->_ammo > ammoMax)
            {
                ammoMax = magazine->_ammo;
                jBest = j;
            }
        }
        if (jBest >= 0)
        {
            return jBest;
        }
    }
    // then other magazines fits into muzzle
    for (int i = 0; i < muzzle->_magazines.Size(); i++)
    {
        const MagazineType* type = muzzle->_magazines[i];
        if (type == oldMagazineType)
        {
            continue;
        }
        int ammoMax = 0;
        int jBest = -1;
        for (int j = 0; j < NMagazines(); j++)
        {
            Magazine* magazine = GetMagazine(j);
            if (magazine && magazine->_type == type && magazine->_ammo > ammoMax)
            {
                ammoMax = magazine->_ammo;
                jBest = j;
            }
        }
        if (jBest >= 0)
        {
            return jBest;
        }
    }
    return -1;
}

static Vector3 GetWeaponSoundPos(EntityAI* veh, int weapon)
{
    return veh->GetHierachyParent() ? veh->WorldTransform().FastTransform(veh->GetWeaponPoint(weapon))
                                   : veh->PositionModelToWorld(veh->GetWeaponPoint(weapon));
}

Vector3 EntityAI::AttachedPointSpeed(Vector3Par point) const
{
    const auto* parent = dyn_cast<Entity>(GetHierachyParent());
    if (!parent)
        return WorldSpeed();
    const Vector3 centre = parent->WorldTransform().FastTransform(parent->GetCenterOfMass());
    return Ballistics::CarrierPointVelocity(parent->WorldSpeed(), parent->AngVelocity(), point - centre);
}

/*!
\param slotIndex magazine slot to reload
*/
bool EntityAI::ReloadMagazine(int slotIndex)
{
    if (slotIndex < 0 || slotIndex >= NMagazineSlots())
    {
        return false;
    }

    const MagazineSlot& slot = GetMagazineSlot(slotIndex);
    const MuzzleType* muzzle = slot._muzzle;
    Magazine* oldMagazine = slot._magazine;

    const MagazineType* oldMagazineType = oldMagazine ? oldMagazine->_type : nullptr;

    int iMagazine = FindMagazineByType(muzzle, oldMagazineType);

    if (iMagazine < 0)
    {
        return false;
    }

    return ReloadMagazine(slotIndex, iMagazine);
}

/*!
\param slotIndex magazine slot to reload
\param iMagazine index of reloading magazine
*/
bool EntityAI::ReloadMagazine(int slotIndex, int iMagazine)
{
    return ReloadMagazineTimed(slotIndex, iMagazine, false);
}

/*!
\param weapon magazine slot index
\param muzzle reloading muzzle
*/
void EntityAI::PlayReloadMagazineSound(int weapon, const MuzzleType* muzzle)
{
    // make sound when reloaded
    const SoundPars& pars = muzzle->_reloadMagazineSound;
    if (pars.name.GetLength() > 0)
    {
        float rndFreq = GRandGen.RandomValue() * 0.1 + 0.95;
        IWave* wave = GSoundScene->OpenAndPlayOnce(pars.name, GetWeaponSoundPos(this, weapon), GetHierachyParent() ? WorldSpeed() : Speed(), pars.vol,
                                                   pars.freq * rndFreq);
        if (wave)
        {
            GSoundScene->SimulateSpeedOfSound(wave);
            GSoundScene->AddSound(wave);
            _reloadMagazineSound = wave;
        }
        if (A3SoundLog())
            LOG_INFO(Audio, "A3RELOAD {} vol={:.4f}", (const char*)pars.name, pars.vol);
    }
}

bool EntityAI::WeaponSoundCacheStale(IWave* wave)
{
    // audio-invariants A-13: route cache-validity checks through the
    // single named helper so future FSM extensions (LoadError as a
    // distinct state, hardware-loss-revives-to-Created, etc.) don't
    // require chasing every call site.
    return audio::IsCacheStale(wave);
}

void EntityAI::PlayEmptyMagazineSound(int weapon)
{
    const MuzzleType* muzzle = _magazineSlots[weapon]._muzzle;
    const SoundPars& sound = muzzle->_sound;

    if (sound.name.GetLength() > 0)
    {
        float rndFreq = 1;
        float volume = sound.vol;
        float freq = sound.freq * rndFreq;
        _weaponFired.Access(weapon); // playing sound of the weapon
        IWave* wave = _weaponFired[weapon];
        if (WeaponSoundCacheStale(wave))
        {
            _weaponFired[weapon] = nullptr;
            wave = nullptr;
        }
        if (wave)
        {
            // tell sound it should stop
            wave->LastLoop();
            _weaponFired[weapon] = nullptr;
        }
        _weaponFiredTime.Access(weapon);
        _weaponFiredTime[weapon] = Glob.time;
        IWave* newWave =
            GSoundScene->OpenAndPlayOnce(sound.name, GetWeaponSoundPos(this, weapon), GetHierachyParent() ? WorldSpeed() : Speed(), volume, freq);
        if (A3SoundLog())
            LOG_INFO(Audio, "A3DRY {} vol={:.4f}", (const char*)sound.name, volume);
        if (newWave)
        {
            GSoundScene->SimulateSpeedOfSound(newWave);
            GSoundScene->AddSound(newWave);
            _weaponFired[weapon] = newWave;
        }
    }
}

void EntityAI::PlaceOnSurface(Matrix4& trans)
{
    base::PlaceOnSurface(trans);
}

bool EntityAI::AutoReload(int weapon)
{
    // this should be called whenever when:
    // slot is empty
    // there is some magazine that fits into the slot
    // such cases are:
    //   FireWeapon
    //   AddMagazine ????
    //   AddWeapon ????

    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return false;
    }

    const MagazineSlot& slot = GetMagazineSlot(weapon);
    const MuzzleType* muzzle = slot._muzzle;
    if (muzzle->_autoReload || !GWorld->PlayerOn() || !GWorld->PlayerOn()->Brain() ||
        GWorld->PlayerOn()->Brain() != CommanderUnit())
    {
        return ReloadMagazine(weapon);
    }
    return false;
}

int EntityAI::AutoReloadAll()
{
    int ret = -1;
    for (int s = 0; s < NMagazineSlots();)
    {
        const MagazineSlot& slot = GetMagazineSlot(s);
        if (!slot._magazine && slot._muzzle)
        {
            if (AutoReload(s) && ret < 0)
            {
                ret = s;
            }
        }
        if (slot._muzzle)
        {
            s += slot._muzzle->_nModes;
        }
        else
        {
            s++;
        }
    }
    return ret;
}

void EntityAI::Draw(int level, ClipFlags clipFlags, const FrameBase& pos)
{
    base::Draw(level, clipFlags, pos);

    RString text;
    if (CommanderUnit())
    {
        text = CommanderUnit()->GetPerson()->GetInfo()._squadTitle;
    }

    if (text.GetLength() > 0)
    {
        GetType()->_squadTitles.Draw(level, clipFlags, pos, text);
    }
}

bool EntityAI::AimWeaponForceFire(int weapon)
{
    Vector3 dir = Direction();
    dir[1] = 3;
    dir.Normalize();
    return AimWeapon(_currentWeapon, dir);
}

void EntityAI::SimulateWeaponActivity(float deltaT, SimulationImportance prec)
{
    // reload all muzzles
    const Magazine* lastMag = nullptr;
    for (int i = 0; i < NMagazineSlots(); i++)
    {
        const MagazineSlot& slot = GetMagazineSlot(i);
        const MuzzleType* muzzle = slot._muzzle;
        Magazine* magazine = slot._magazine;
        if (magazine && magazine->_ammo > 0)
        {
            // reload each magazine once
            if (lastMag == magazine)
            {
                // same magazine in two magazine slots
                continue;
            }
#if 1
            bool found = false;
            for (int j = 0; j < i; j++)
            {
                if (GetMagazineSlot(j)._magazine == magazine)
                {
                    found = true;
                    Fail("Bad double magazine detection");
                    break;
                }
            }
            if (found)
            {
                continue;
            }
#endif
            lastMag = magazine;
            if (magazine->_reloadMagazine > 0)
            {
                magazine->_reloadMagazine -= deltaT;
                if (magazine->_reloadMagazine <= muzzle->_reloadMagazineSoundDuration && !_reloadMagazineSound)
                {
                    // make sound when reloaded
                    PlayReloadMagazineSound(i, muzzle);
                    saturateMax(magazine->_reloadMagazine, 0);
                }
            }
            else if (magazine->_reload > -FireCadence::MaxCatchUpSeconds)
            {
                // Runs on below zero: how far is how long the round has been due, which the shot keeps (FireCadence).
                const bool counting = magazine->_reload > 0;
                magazine->_reload -= deltaT;
                saturateMax(magazine->_reload, -FireCadence::MaxCatchUpSeconds);
                if (counting && magazine->_reload <= muzzle->_reloadSoundDuration && !_reloadSound)
                {
                    // make sound when reloaded
                    const SoundPars& pars = muzzle->_reloadSound;
                    if (pars.name.GetLength() > 0)
                    {
                        float rndFreq = GRandGen.RandomValue() * 0.1 + 0.95;
                        IWave* wave =
                            GSoundScene->OpenAndPlayOnce(pars.name, Position(), Speed(), pars.vol, pars.freq * rndFreq);
                        if (wave)
                        {
                            GSoundScene->SimulateSpeedOfSound(wave);
                            GSoundScene->AddSound(wave);
                            _reloadSound = wave;
                        }
                    }
                }
            }
        }
    }

    // simulate shooting visibility
    _shootTimeRest -= deltaT;
    if (_shootTimeRest < 0)
    {
        // return to default
        _shootTimeRest = 1e10;
        _shootVisible = 0;
        _shootAudible = 0;
    }

    if (_forceFireWeapon >= 0 && !_isDead)
    {
        // OP_FORCEFIRE_LOG=1: why a scripted `fire` does or does not go off, twice a second
        // per unit (selected weapon, loaded, weapon elevation, aimed).
        static const bool forceFireLog = [] {
            const char* e = std::getenv("OP_FORCEFIRE_LOG");
            return e && *e == '1';
        }();
        static std::map<const EntityAI*, float> forceFireLogged;
        bool logNow = false;
        if (forceFireLog)
        {
            float& last = forceFireLogged[this];
            logNow = Glob.time.toFloat() - last >= 0.5f || Glob.time.toFloat() < last;
            if (logNow)
                last = Glob.time.toFloat();
        }
        if (logNow)
        {
            const int w = _currentWeapon;
            LOG_INFO(AI, "force fire {}: wanted {} selected {} loaded {} dirY {:.2f}",
                     (const char*)GetDebugName(), _forceFireWeapon, w,
                     w >= 0 && w < NMagazineSlots() ? (GetWeaponLoaded(w) ? 1 : 0) : -1,
                     w >= 0 && w < NMagazineSlots() ? GetWeaponDirection(w).Y() : 0.0f);
        }
        if (_forceFireWeapon == SelectedWeapon())
        {
            // The player's own unit aims where the player aims: a scripted `fire` on it
            // (player fire "M16") goes off in that direction instead of waiting for an AI
            // aim the player's input never lets settle -- it never fired before.
            bool aimed = QIsManual() ? true : AimWeaponForceFire(_currentWeapon);
            if (logNow)
                LOG_INFO(AI, "force fire {}: aimed {}", (const char*)GetDebugName(), aimed ? 1 : 0);
            if (GetWeaponLoaded(_currentWeapon) && (GetWeaponDirection(_currentWeapon).Y() >= 0.7 || aimed))
            {
                const WeaponModeType* mode = GetWeaponMode(_currentWeapon);
                if (mode && mode->_useAction)
                {
                    UIAction action;
                    action.type = ATUseWeapon;
                    action.target = this;
                    action.param = _currentWeapon;
                    action.param2 = 0;
                    action.priority = 0;
                    action.showWindow = false;
                    action.hideOnUse = false;
                    StartActionProcessing(action, GunnerUnit());
                    _forceFireWeapon = -1;
                }
                else
                {
                    const bool fired = FireWeapon(_currentWeapon, nullptr);
                    if (logNow)
                        LOG_INFO(AI, "force fire {}: FireWeapon {}", (const char*)GetDebugName(), fired ? 1 : 0);
                    if (fired)
                    {
                        _forceFireWeapon = -1;
                    }
                }
            }
        }
    }

    AIUnit* unit = GWorld->FocusOn();
    if (unit && unit == CommanderUnit() && !unit->IsInCargo() && !GWorld->GetCameraEffect())
    {
        if (InputSubsystem::Instance().GetActionToDo(UAHeadlights))
        {
            _pilotLight = !_pilotLight;
        }
    }

    // reflectors
    for (int i = 0; i < _reflectors.Size(); i++)
    {
        Light* light = _reflectors[i];
        const ReflectorInfo& info = GetType()->_reflectors[i];
        bool on = _pilotLight && GetHit(info.hitPoint) < 0.9;
        light->Switch(on);
    }
    UpdateAutoVehicleLights(); // LGT-AUTO-001

    // advance time for all looping weapon sounds
    for (int i = 0; i < _weaponFired.Size(); i++)
    {
        IWave* wave = _weaponFired[i];
        if (wave)
        {
            if (WeaponSoundCacheStale(wave))
            {
                _weaponFired[i] = nullptr;
                continue;
            }
            float time = Glob.time - _weaponFiredTime[i];
            wave->SetStopValue(time);
            // send termination request when wave is no longer needed
            // this is difficult, beacause only Link is stored here
        }
    }
}

void EntityAI::IsMoved()
{
    // move condition detected
    _lastMovement = Glob.time;
    CancelStop();
}
void EntityAI::StopDetected()
{
    // stop condition detected
    if (Glob.time > _lastMovement + TimeToStop())
    {
        Stop();
        _speed = VZero;
        _angMomentum = VZero;
    }
}

void EntityAI::SwitchLight(bool on)
{
    for (int i = 0; i < _reflectors.Size(); i++)
    {
        Light* light = _reflectors[i];
        light->Switch(on);
    }
}

void EntityAI::Sound(bool inside, float deltaT)
{
    for (int i = 0; i < _weaponFired.Size(); i++)
    {
        IWave* wave = _weaponFired[i];
        if (WeaponSoundCacheStale(wave))
        {
            _weaponFired[i] = nullptr;
            continue;
        }
        wave->SetPosition(GetWeaponSoundPos(this, i), GetHierachyParent() ? WorldSpeed() : Speed());
    }
}

void EntityAI::UnloadSound()
{
    // reset all sounds
    _weaponFired.Clear();
    _weaponFiredTime.Clear();
}

void EntityAI::StartRecoilFF()
{
    if (_recoil)
    {
        RecoilFFRamp ramp;
        _recoil->GetFFRamp(_recoilFFIndex, ramp);

        float ffCoef = 10;
        float begMag = ramp._begAmplitude * _recoilFactor * ffCoef;
        float endMag = ramp._endAmplitude * _recoilFactor * ffCoef;
        SDLGamepad_PlayRamp(begMag, endMag, ramp._duration);
    }
    else
    {
        SDLGamepad_PlayRamp(0, 0, 0);
    }
}

void EntityAI::OnRecoilAbort() {}

float EntityAI::GetRecoilFactor() const
{
    return 0.5f;
}

void EntityAI::OnAddImpulse(Vector3Par force, Vector3Par torque)
{
    // construct artificial recoil effect based on impulse
    // offset is based on force?
    // angle on torque?
    float factor = fabs(force.Z() * GetInvMass()) * 0.4f;

    static RStringB impulse = "impulse";
    Ref<RecoilFunction> recoil = RecoilFunctions.New(impulse);
    saturate(factor, 0, 1);
    StartRecoil(recoil, factor * GetRecoilFactor());
}

// PIM-RECOIL: PhysicalInventory 17's recoil model (inspiration/CWR-Physical Inventory), ported
// 2026-10-22 on a tester's report that the Recoil page was missing. Tuned live from the
// inventory edit menu's Recoil page (RecoilTuning.hpp).
// Recoil tuning, applied to every weapon in the game at the one point _recoilFactor is
// assigned.
// Scales the authored curve, which contributes the shove back along the bore (its rotation is
// discarded - see ApplyRecoil's translationOnly). Half strength, matching PhysicalInventory 17.
static const float& kRecoilScale = GRecoilTune.scale;

// Arma 3's CfgRecoils muzzleOuter[] = {x, y, a, b} - x/y are the ellipse CENTRE, a/b its
// magnitudes. Bohemia's documented sample is {0.3, 1.0, 0.3, 0.2}: vertical centre 1.0
// against a horizontal magnitude of only 0.3, so the kick is overwhelmingly UP and merely
// wanders a little to the sides. Ratio of up-bias to sideways spread is 3.3 : 1.
//
// The values below had that ratio at 0.5 : 1 - nearly SEVEN times too wide horizontally,
// which is why the M16 waggled side to side. Corrected to Bohemia's proportions, with one
// deliberate departure: the horizontal CENTRE is 0 rather than 0.3, because ReDiS's whole
// premise is that vanilla's fixed "up and right to the Moon" drift is wrong and recoil
// should be symmetric and random. So: climbs, wanders evenly either side, no systematic
// pull in one direction.
static const float kRecoilBiasRight = 0.00f;  // ellipse centre (x) - 0.3 in vanilla Arma 3
// Vertically centred too, so muzzle RISE is gone for every weapon, not just belt-feds.
// With the centre at (0,0) the impulse direction is drawn uniformly around the ellipse and
// is zero-mean on both axes: the muzzle shakes but does not drift anywhere, and sustained
// fire no longer parks it above the aim point. Was 1.00, which put dy in [0.75, 1.25] -
// always positive, so every single shot kicked upward. Pair this with kRecoilPermanent = 0
// below; either one alone leaves rise behind (see the note there).
static const float& kRecoilBiasUp = GRecoilTune.biasUp;   // ellipse centre (y)
static const float kRecoilSpreadX = 0.45f;    // ellipse horizontal magnitude (a)
static const float kRecoilSpreadY = 0.25f;    // ellipse vertical magnitude (b)
// The kick is a spring-damper rather than a keyframed curve, which is what gives the
// rubber-band feel: a shot adds an impulse to the VELOCITY, so acceleration is highest at
// the instant of firing and then falls away along the spring's own curve as it settles.
// Because the impulse lands on whatever displacement is already there, rounds in a burst
// compound smoothly instead of each one restarting the animation from zero - that restart
// was the jerkiness.
// Peak displacement of a critically damped spring is v0 / (w * e), where w is the natural
// frequency 2*pi/period and e is 2.718. At a 0.45 s period that is w = 13.96, so the
// divisor is ~37.9: an impulse of 0.5 rad/s peaks at 0.013 rad, a bit under a degree.
// That is the "slight wiggle at the muzzle" target - use the same arithmetic to retune
// rather than guessing, since the two constants interact.
// Permanent climb per shot, in radians, before the recoil factor scales it. Arma 3 calls
// this `permanent` in CfgRecoils and pairs it with `temporary`; 0.0025 rad is ~0.14 deg a
// round, so a 30-round burst walked the muzzle about 4 degrees up and left it there.
//
// Zero: no weapon accumulates climb any more. Note this is only HALF of removing rise -
// zeroing it alone still left a residual, because the temporary spring was fed an impulse
// that always pointed up, so during sustained fire it settled at a non-zero mean ABOVE the
// aim point (measured: 3.5 deg of the 14.8 deg total on a 100-round belt). Re-centring the
// impulse ellipse via kRecoilBiasUp = 0 above is the other half.
static const float& kRecoilPermanent = GRecoilTune.permanent;
// Peak rotation of CfgRecoils::riffleSingle, the reference every other weapon is measured
// against for per-weapon strength.
static const float kRecoilReferenceRotX = 0.04f;
// Arma 3's kickVisual: camera-only kick, in rad/s. Larger than the aim impulse on purpose
// - the view absorbs the shot so the aim does not have to.
static const float& kRecoilKickVisual = GRecoilTune.kickVisual;
static const float& kRecoilCamPeriod = GRecoilTune.camPeriod;    // settles faster than the aim
static const float& kRecoilCamDamping = GRecoilTune.camDamping;  // and bounces more
static const float& kRecoilImpulse = GRecoilTune.impulse;        // rad/s per unit recoil factor
static const float& kRecoilSpringPeriod = GRecoilTune.springPeriod;  // one natural oscillation
// Exact update for a damped harmonic oscillator, x'' + 2*z*w*x' + w^2*x = 0, advanced by dt.
//
// Closed form rather than stepped explicit integration, whose accuracy depends on the step
// size and therefore on the FRAME RATE. Measured on the aim spring under the old stepped
// scheme (maxStep = period*0.1): the same impulse peaked at 0.0107 rad at 30 fps against
// 0.0281 at 144 fps - recoil strength literally depended on how fast the machine ran. This
// form is exact for any dt and needs no sub-stepping.
//
// Because exact integration no longer loses energy, the impulse defaults are scaled to match
// what v17 ACTUALLY produced at 60 fps (see RecoilTuning.hpp): 0.672x for the aim spring,
// 0.519x for the camera. The feel is v17's, without drifting with frame rate.
static void SpringStepExact(float& x, float& v, float period, float damping, float dt)
{
    const float w = 2.0f * H_PI / period;
    const float z = damping;
    const float e = exp(-z * w * dt);
    if (z < 1.0f)
    {
        const float wd = w * sqrt(1.0f - z * z);
        const float c1 = x;
        const float c2 = (v + z * w * x) / wd;
        const float cs = cos(wd * dt);
        const float sn = sin(wd * dt);
        const float xn = e * (c1 * cs + c2 * sn);
        v = e * (-z * w * (c1 * cs + c2 * sn) + wd * (c2 * cs - c1 * sn));
        x = xn;
    }
    else
    {
        // Critically damped (and a safe stand-in if anyone tunes damping past 1).
        const float c2 = v + w * x;
        const float xn = e * (x + c2 * dt);
        v = e * (c2 - w * (x + c2 * dt));
        x = xn;
    }
}

static const float& kRecoilDamping = GRecoilTune.springDamping;

void EntityAI::StartRecoil(RecoilFunction* recoil, float recoilFactor)
{
    if (recoil->GetTerminated(0))
    {
        // no need to start recoil that has already been terminated
        return;
    }
    // Does this shot take over the authored CURVE? Only the curve is subject to "a stronger
    // recoil is already playing - prefer it"; the per-shot impulses below are NOT, and that
    // separation is the fix for shots that silently produced no recoil at all.
    //
    // The player's manual-fire floor is 0.05 s (kManualFireFloor) and every curve in
    // CfgRecoils is longer than that - riffleSingle 0.10 s, sniperSingle 0.37 s - so on
    // rapid fire a curve is ALWAYS still playing and this test ALWAYS runs. It used to
    // compare the incoming recoilFactor against _recoilFactor, which is the curve SCALE
    // (kRecoilScale, a constant 0.5), not a factor: prone aimPrecision is 0.3, so every
    // follow-up shot taken while lying down lost the comparison and returned early, throwing
    // away its spring impulse, permanent climb, camera kick and force feedback. Comparing
    // against the factor the playing curve was actually started with restores the intended
    // meaning, and moving the impulses out from under the early return means no shot can be
    // dropped even when the curve legitimately keeps playing.
    const bool takeCurve = !_recoil || recoilFactor >= _recoilFactorAsked;
    if (takeCurve)
    {
        if (_recoil)
        {
            OnRecoilAbort();
        }
        _recoil = recoil;
        _recoilTime = 0;
        // KICKBACK - the authored curve's shove back along the bore, plus the force-feedback
        // ramps. Deliberately NOT scaled by the incoming recoilFactor: that carries the
        // animation's aim precision, which drops when prone, and the shove a round gives your
        // shoulder does not care what stance you are in. Constant, so it feels the same
        // standing, crouched or prone.
        _recoilFactor = kRecoilScale;
        _recoilFactorAsked = recoilFactor;
    }
    // Per-weapon strength, standing in for Arma 3's per-weapon muzzleOuter. The authored
    // OFP curve already says how hard this weapon kicks, so its peak rotation is measured
    // against a reference rifle and everything below scales by the ratio - an MG or a LAW
    // hits harder than an M16 without a line of new config anywhere.
    float weaponScale = recoil->GetPeakRotX() / kRecoilReferenceRotX;
    saturate(weaponScale, 0.25f, 4.0f);

    // Belt-fed weapons take the MG multipliers from RecoilTuning.hpp. All default to 1.00, so
    // this is a no-op until one is dragged.
    const float mgWander = IsMachineGunFire() ? GRecoilTune.mgWander : 1.0f;

    // Belt-fed weapons take the machine-gun profile from Recoil.hpp: less wander, and a harder
    // shove (applied to the kickback impulse further down).
    // NOTE the kickback multiplier is deliberately NOT folded into _recoilFactor below.
    // _recoilFactor is what the "current recoil is stronger - prefer it" test above compares
    // the incoming factor against, so inflating it would make a burst's own later shots lose
    // that comparison and get their recoil skipped entirely.

    // Kick this shot in a random direction. A point is drawn uniformly inside the
    // muzzleOuter ellipse (sqrt on the radius keeps it area-uniform rather than clumping
    // at the centre) and becomes the direction of a velocity impulse. Added to the
    // existing velocity, never assigned - that is what makes a burst compound rather than
    // restart, and it is why the direction can be fully random without feeling jerky.
    {
        const float t = GRandGen.RandomValue() * (2.0f * H_PI);
        const float r = sqrt(GRandGen.RandomValue());
        // A belt-fed weapon re-centres the ellipse vertically, so the direction is zero-mean
        // and sustained fire does not park the muzzle above the aim point. See Recoil.hpp.
        const float dx = kRecoilBiasRight + kRecoilSpreadX * r * cos(t);   // sideways
        const float dy = kRecoilBiasUp + kRecoilSpreadY * r * sin(t);      // upward
        const float len = sqrt(dx * dx + dy * dy);
        if (len > 1e-6f)
        {
            const float ux = dy / len;   // pitch component of the direction
            const float uy = dx / len;   // yaw component

            // TEMPORARY: an impulse into the spring, which pulls it back to zero. This is
            // the shake - it settles on its own and costs the player nothing.
            //
            // The ANGULAR kick scales with the incoming recoilFactor, so a braced stance
            // still settles the muzzle - only the kickback above is held constant.
            const float mag = kRecoilImpulse * recoilFactor * kRecoilScale * weaponScale * mgWander;
            _recoilKickVX += mag * ux;
            _recoilKickVY += mag * uy;

            // PERMANENT: a small displacement that does NOT come back. Accumulated here
            // and handed to the UI, which applies it to the aim itself, so the muzzle
            // climbs through a burst and STAYS climbed until the player pulls down. This
            // is the piece the engine never had and the single biggest reason sustained
            // fire felt nothing like Arma 3 - without it every shot is self-correcting and
            // holding the trigger costs you nothing.
            const float perm = kRecoilPermanent * recoilFactor * kRecoilScale * weaponScale;
            _recoilPermPitch += perm * ux;
            _recoilPermYaw += perm * uy;

            // VISUAL: Arma 3's kickVisual - a camera-only punch. Bigger and faster than
            // the aim kick, because the view taking the hit is most of what makes a shot
            // feel like it went off, and it costs nothing in accuracy since it never
            // touches where the weapon points.
            const float cam = kRecoilKickVisual * recoilFactor * weaponScale * mgWander;
            _recoilCamVX += cam * ux;
            _recoilCamVY += cam * uy;
        }
    }

    // Force feedback replays the CURVE's ramps, so it restarts only when the curve did.
    // Rewinding it while an older, stronger curve is still running would desync the two.
    if (takeCurve)
    {
        _recoilFFIndex = 0;
        if (this == GWorld->CameraOn())
        {
            StartRecoilFF();
        }
    }
}

namespace
{
// POSEIDON_SIM_VEHICLE_COST=1: where EntityAI::Simulate spends its time, by section, logged
// every 3000 calls of men (ms per call, average and slowest). MP_Detector's 431 Arma 2
// soldiers spend most of Man::Simulate in its `base` section, which is this. Off: one test.
struct EntityAISimProbe
{
    static constexpr int N = 6;
    struct Accum
    {
        double ms[N] = {};
        double maxMs[N] = {};
        long long calls = 0;
    };
    static Accum& Totals()
    {
        static Accum a;
        return a;
    }
    bool on;
    std::uint64_t last = 0;
    explicit EntityAISimProbe(bool man) : on(man && SimVehCost::Enabled())
    {
        if (on)
            last = SimVehCost::NowNs();
    }
    void Mark(int i)
    {
        if (!on)
            return;
        const std::uint64_t now = SimVehCost::NowNs();
        const double ms = static_cast<double>(now - last) * 1.0e-6;
        last = now;
        Accum& a = Totals();
        a.ms[i] += ms;
        if (ms > a.maxMs[i])
            a.maxMs[i] = ms;
    }
    ~EntityAISimProbe()
    {
        if (!on)
            return;
        Accum& a = Totals();
        if (++a.calls < 3000)
            return;
        static const char* const names[N] = {"lock", "weapons", "flag", "burst", "recoil", "laser"};
        const double inv = 1.0 / static_cast<double>(a.calls);
        std::string line;
        char part[64];
        for (int i = 0; i < N; i++)
        {
            std::snprintf(part, sizeof(part), " %s=%.3f/%.1f", names[i], a.ms[i] * inv, a.maxMs[i]);
            line += part;
        }
        LOG_INFO(World, "EntityAI::Simulate (men) ms/call (avg/max) over {} calls:{}", a.calls, line);
        a = Accum();
    }
};
} // namespace

void EntityAI::Simulate(float deltaT, SimulationImportance prec)
{
    EntityAISimProbe probe(SimVehCost::Enabled() && GetType() && GetType()->IsKindOf(GWorld->Preloaded(VTypeMan)));
    if (_shape && !_static) // do not lock buildings
    {
        if (HasGeometry() && (_isStopped || _speed.SquareSize() < Square(1.5)) &&
            (!Airborne() || // lock for vehicle that are not airborne
                            // lock also for low static airborne vehicle
             Position().Y() < GLandscape->SurfaceYAboveWater(Position().X(), Position().Z()) + 15))
        {
            LockPosition();
        }
        else
        {
            UnlockPosition();
        }
    }
    float delta;
    delta = _avoidAsideWanted - _avoidAside;
    if (fabs(_avoidAsideWanted) > fabs(_avoidAside))
    {
        saturate(delta, -20 * deltaT, +20 * deltaT);
    }
    else
    {
        saturate(delta, -0.2 * deltaT, +0.2 * deltaT);
    }
    _avoidAside += delta;
    probe.Mark(0);

    SimulateWeaponActivity(deltaT, prec);
    probe.Mark(1);

    // simulate flag
    Texture* texture = GetShownFlagTexture();
    if (texture)
    {
        Shape* sShape = _shape->LevelOpaque(0);
        if (sShape)
        {
            for (int i = 0; i < sShape->NProxies(); i++)
            {
                const ProxyObject& proxy = sShape->Proxy(i);
                Entity* veh = dyn_cast<Entity>(proxy.obj.GetRef());
                if (veh)
                {
                    LODShapeWithShadow* lodShape = veh->GetShape();
                    if (strnicmp(lodShape->Name(), "data3d\\flag_", 12) == 0)
                    {
                        Matrix4 proxyTransform = AnimateProxyMatrix(0, proxy);

                        Matrix4Val pTransform = Transform() * proxyTransform;

                        Vector3 speed(VZero);
                        if (_flag)
                        {
                            speed = (1.0 / deltaT) * (pTransform.Position() - _flag->Position());
                        }
                        else
                        {
                            _flag = dyn_cast<Flag>(NewNonAIVehicle(veh->GetNonAIType()->GetName(), lodShape->Name()));
                            _flag->Init(pTransform);
                        }
                        // proxy may be animation
                        _flag->SetTransform(pTransform);
                        _flag->SetSpeed(speed);
                        _flag->FlagSimulate(pTransform, deltaT, prec);
                    }
                }
            }
        }
    }
    else
    {
        if (_flag)
        {
            _flag = nullptr;
        }
    }

    probe.Mark(2);
    // simulate burst fire
    if (IsLocal())
    {
        int weapon = _currentWeapon;
        if (weapon >= 0 && weapon < NMagazineSlots())
        {
            const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
            if (magazine && magazine->_burstLeft > 0)
            {
                // fire on same target as before
                FireWeapon(weapon, _shootTarget);
            }
        }
    }

    probe.Mark(3);
    // Integrate the recoil spring. OUTSIDE the _recoil test on purpose: the displacement
    // has to keep settling after the shot's own curve has finished, and that tail is the
    // whole point of the spring.
    //
    // Advanced by the CLOSED FORM rather than stepped explicitly. The stepped version's
    // accuracy depended on the step size and so on the frame rate: the same impulse peaked at
    // 0.0107 rad at 30 fps against 0.0281 at 144 fps, i.e. recoil strength varied with how
    // fast the machine ran. The impulse defaults are scaled to match what that scheme actually
    // produced at 60 fps, so the feel is unchanged and only the frame-rate drift is gone.
    if (_recoilKickX != 0 || _recoilKickY != 0 || _recoilKickVX != 0 || _recoilKickVY != 0)
    {
        SpringStepExact(_recoilKickX, _recoilKickVX, kRecoilSpringPeriod, kRecoilDamping, deltaT);
        SpringStepExact(_recoilKickY, _recoilKickVY, kRecoilSpringPeriod, kRecoilDamping, deltaT);
        // Park it once it is visually at rest, so it stops costing anything.
        if (fabs(_recoilKickX) < 1e-5f && fabs(_recoilKickY) < 1e-5f && fabs(_recoilKickVX) < 1e-4f &&
            fabs(_recoilKickVY) < 1e-4f)
        {
            _recoilKickX = _recoilKickY = _recoilKickVX = _recoilKickVY = 0;
        }
    }

    // ...and the camera spring, on its own faster, bouncier constants.
    if (_recoilCamX != 0 || _recoilCamY != 0 || _recoilCamVX != 0 || _recoilCamVY != 0)
    {
        SpringStepExact(_recoilCamX, _recoilCamVX, kRecoilCamPeriod, kRecoilCamDamping, deltaT);
        SpringStepExact(_recoilCamY, _recoilCamVY, kRecoilCamPeriod, kRecoilCamDamping, deltaT);
        if (fabs(_recoilCamX) < 1e-5f && fabs(_recoilCamY) < 1e-5f && fabs(_recoilCamVX) < 1e-4f &&
            fabs(_recoilCamVY) < 1e-4f)
        {
            _recoilCamX = _recoilCamY = _recoilCamVX = _recoilCamVY = 0;
        }
    }

    if (_recoil)
    {
        _recoilTime += deltaT;

        if (this == GWorld->CameraOn())
        {
            // force feedback simulation is necessary
            RecoilFFRamp ramp;
            _recoil->GetFFRamp(_recoilFFIndex, ramp);
            // check if we need to advance recoil index
            if (_recoilTime >= ramp._startTime + ramp._duration)
            {
                _recoilFFIndex++;
                StartRecoilFF();
            }
        }
        if (_recoil->GetTerminated(_recoilTime))
        {
            _recoil.Free();
            if (this == GWorld->CameraOn())
            {
                StartRecoilFF();
            }
        }
    }
    probe.Mark(4);
    if (IsLocal())
    {
        if (!_laserTargetOn)
        {
            StopLaser();
        }
        else
        {
            TrackLaser(_currentWeapon);
        }
    }
    probe.Mark(5);
}

void EntityAI::AddDefaultWeapons() {}

void EntityAI::Init(Matrix4Par pos)
{
    // called before vehicle is placed
    if (_flag)
    {
        Matrix4 trans = pos * _flag->Transform();
        _flag->Init(trans);
    }
    OnEvent(EEInit);
}

void EntityAI::InitUnits()
{
    // called atfer vehicle is placed in landscape
    // unit are setup and initialized
}

/*\deprecated Currently not used*/

Texture* EntityAI::GetSideSign() const
{
    if (_targetSide == TEast)
    {
        return GLOB_SCENE->Preloaded(SignSideE);
    }
    else if (_targetSide == TWest)
    {
        return GLOB_SCENE->Preloaded(SignSideW);
    }
    else if (_targetSide == TGuerrila)
    {
        return GLOB_SCENE->Preloaded(SignSideG);
    }
    return nullptr; // neutral, guerilla .. etc
}

// all vehicles are supposed to be animated unless explicitly overridden
bool EntityAI::IsAnimated(int level) const
{
    return true;
}
bool EntityAI::IsAnimatedShadow(int level) const
{
    return true;
}

void EntityAI::Animate(int level)
{
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    base::Animate(level);
    const EntityAIType* type = GetType();
    Texture* tex;

    if (CommanderUnit())
    {
        tex = CommanderUnit()->GetPerson()->GetInfo()._squadPicture;
    }
    else
    {
        tex = nullptr;
    }
    if (tex != _squadTexture)
    {
        // ?? unregister _squadTexture ??
        if (tex)
        {
            _shape->RegisterTexture(tex, type->_clan);
        }
        _squadTexture = tex;
    }
    type->_clan.SetTexture(_shape, level, tex);
    if (tex)
    {
        type->_clan.Unhide(_shape, level);
    }
    else
    {
        type->_clan.Hide(_shape, level);
    }

    if (_pilotLight)
    {
        type->_backLights.Unhide(_shape, level);
    }
    else
    {
        type->_backLights.Hide(_shape, level);
    }
    // VEH-LAMP-GLOW: the lamp glass itself glows while the light (L) is on, for every vehicle.
    type->_backLights.SetLampLit(_shape, level, _pilotLight);

    // reflectors
    for (int i = 0; i < _reflectors.Size(); i++)
    {
        const ReflectorInfo& info = type->_reflectors[i];
        bool on = _pilotLight && GetHit(info.hitPoint) < 0.9;
        if (on)
        {
            info.selection.Unhide(_shape, level);
        }
        else
        {
            info.selection.Hide(_shape, level);
        }
        info.selection.SetLampLit(_shape, level, on); // VEH-LAMP-GLOW
    }

    AnimateHiddenSelections(level);

    // reload animations
    if (_currentWeapon >= 0 && _currentWeapon < NMagazineSlots())
    {
        const MagazineSlot& s = GetMagazineSlot(_currentWeapon);
        const WeaponType* weapon = s._weapon;
        const Magazine* magazine = s._magazine;
        const MagazineType* magazineType = magazine ? magazine->_type : nullptr;
        if (weapon && magazineType && magazineType->_modes.Size() > 0)
        {
            AnimationType* animation = nullptr;
            float multiplier = 0;
            for (int i = 0; i < type->_reloadAnimations.Size(); i++)
            {
                if (type->_reloadAnimations[i].weapon == weapon)
                {
                    animation = type->_reloadAnimations[i].animation;
                    multiplier = type->_reloadAnimations[i].multiplier;
                    break;
                }
            }
            if (animation && animation->GetSelection(level) >= 0)
            {
                float reload = magazine->_reload / magazineType->_modes[0]->_reloadTime;
                saturate(reload, 0, 1);
                float coef = (magazine->_ammo + reload) / magazineType->_maxAmmo;
                Matrix4 baseAnim = MIdentity;
                AnimateMatrix(baseAnim, level, animation->GetSelection(level));
                animation->Animate(_shape, level, fastFmod(multiplier * coef, 1), baseAnim);
            }
        }
    }
}

void EntityAI::Deanimate(int level)
{
    Shape* shape = _shape->Level(level);
    if (!shape)
    {
        return;
    }
    const EntityAIType* type = GetType();
    type->_unitNumber.SetTexture(_shape, level, nullptr);
    type->_groupSign.SetTexture(_shape, level, nullptr);
    type->_sectorSign.SetTexture(_shape, level, nullptr);
    type->_clan.SetTexture(_shape, level, nullptr);

    DeanimateHiddenSelections(level);

    base::Deanimate(level);
}

bool EntityAI::HasHiddenSelections() const
{
    return GetType()->_hiddenSelections.Size() > 0;
}

void EntityAI::AnimateHiddenSelections(int level)
{
    const EntityAIType* type = GetType();
    for (int i = 0; i < type->_hiddenSelections.Size() && i < _hiddenSelectionsTextures.Size(); i++)
    {
        if (_hiddenSelectionsTextures[i])
        {
            type->_hiddenSelections[i].Unhide(_shape, level);
            type->_hiddenSelections[i].SetTexture(_shape, level, _hiddenSelectionsTextures[i]);
            if (i < _hiddenSelectionsMaterials.Size() && _hiddenSelectionsMaterials[i])
                type->_hiddenSelections[i].SetMaterial(_shape, level, _hiddenSelectionsMaterials[i],
                                                       _hiddenSelectionsSavedMaterials);
            else
                // MAT-LEGACY-RVMAT-SKINNED: the new texture brings its own CfgTextureToMaterial .rvmat
                // (an addon eye switched by setObjectTexture glows with ray_auge_an, not with the
                // material of whatever texture the model was saved with).
                type->_hiddenSelections[i].SyncTextureRvMaterial(_shape, level, _hiddenSelectionsTextures[i],
                                                                 _hiddenSelectionsSavedMaterials);
        }
        else
        {
            type->_hiddenSelections[i].Hide(_shape, level);
        }
    }
}

void EntityAI::DeanimateHiddenSelections(int level)
{
    const EntityAIType* type = GetType();
    for (int i = 0; i < type->_hiddenSelections.Size(); i++)
    {
        type->_hiddenSelections[i].Unhide(_shape, level);
    }
    // The shape is shared: give the next instance its sections' own materials back.
    AnimationSection::RestoreMaterials(_shape, level, _hiddenSelectionsSavedMaterials);
}

// --arma1 diagnostic: why a gunner of an Arma 1 vehicle (generated A1x_ class) holds fire --
// the HMMWV M2 and UAZ DShKM gunners never fired at known enemies (a1gunfire), CWA's own
// JeepMG with the same crew did. At most one line per vehicle every 2 s.
static bool A1AimDiagDue(const EntityAI* self)
{
    if (!Arma1Compat::Active() || self->GetType()->IsKindOf(GWorld->Preloaded(VTypeMan)))
        return false;
    const char* name = self->GetType()->GetName();
    if (!name || _strnicmp(name, "A1x_", 4) != 0)
        return false;
    static std::map<const void*, float> last;
    float& t = last[self];
    if (t > 0 && Glob.time.toFloat() - t < 2.0f)
        return false;
    t = Glob.time.toFloat();
    return true;
}

float EntityAI::GetAimed(int weapon, Target* target) const
{
    const auto why = [&](const char* reason) {
        if (A1AimDiagDue(this))
            LOG_INFO(AI, "A1 aim {}: weapon {} holds fire: {}", (const char*)GetType()->GetName(), weapon, reason);
    };
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        why("no such weapon slot");
        return 0;
    }
    if (!target)
    {
        why("no target");
        return 0;
    }
    if (!target->idExact)
    {
        why("target not identified");
        return 0;
    }
    if (target->lastSeen < Glob.time - 5)
    {
        why("target not seen for 5 s");
        return 0;
    }

    float visible = _visTracker.Value(this, _currentWeapon, target->idExact, 0.9);
    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    const MagazineType* aInfo = magazine ? magazine->_type : nullptr;
    const WeaponModeType* mode = GetWeaponMode(weapon);

    const AmmoType* ammo = mode ? mode->_ammo : nullptr;
    if (!ammo)
    {
        return 1;
    }
    if (target->posError.SquareSize() > Square(ammo->indirectHitRange * 2))
    {
        why("target position error too large");
        return 0;
    }

    // decrease landscape occlussion significance
    visible = 1 - (1 - visible) * 0.3f;

    Vector3 ap = target->AimingPosition();
    if (ammo && ammo->_simulation != AmmoShotMissile)
    {
        // predict shot result
        float dist = ap.Distance(Position());
        float time = dist * aInfo->_invInitSpeed;
        float predFall = G_CONST * time * time * 0.5f;
        // Drag-correct flight time and drop for the hit PREDICTION. This decides whether the AI
        // believes its current aim will connect, so a wrong flight model here does not just miss --
        // it makes the unit hold fire when it would hit, or fire when it cannot. Same solve as the
        // aiming sites, so prediction and aim agree; declines to the original vacuum form for
        // anything it cannot describe.
        Poseidon::Ballistics::SolveAimForAmmo(ammo, aInfo->_initSpeed, dist, time, predFall);
        Vector3 estPos = ap + target->speed * time;
        Vector3 wDir = GetWeaponDirection(weapon);
        Vector3 wPos = PositionModelToWorld(GetWeaponPoint(weapon));
        float eDist = wPos.Distance(estPos);
        Vector3 hit = wPos + wDir * eDist;
        hit[1] -= predFall;
        Vector3 hError = hit - estPos;
        hError[1] *= 2;
        float error = hError.Size() * 0.5;

        float tgtSize = target->idExact->GetShape()->GeometrySphere();
        float maxError = tgtSize * 0.7 + mode->_ammo->indirectHitRange * 0.3;
        maxError += dist * mode->_dispersion;

        if (mode->_ammo->_simulation != AmmoShotBullet)
        {
            maxError *= 2;
        }

#if _ENABLE_CHEATS
        if ((Object*)this == GWorld->CameraOn() && CHECK_DIAG(DECombat))
        {
            GlobalShowMessage(2000, "Error %.1f, tgtSize %.1f, maxError %.1f", error, tgtSize, maxError);
        }
#endif
        if (A1AimDiagDue(this))
            LOG_INFO(AI,
                     "A1 aim {}: weapon {} error {:.2f} max {:.2f} visible {:.2f} dist {:.0f} wPos {:.1f} {:.1f} {:.1f} "
                     "wDir {:.2f} {:.2f} {:.2f} target {:.1f} {:.1f} {:.1f}",
                     (const char*)GetType()->GetName(), weapon, error, maxError, visible, dist, wPos.X(), wPos.Y(),
                     wPos.Z(), wDir.X(), wDir.Y(), wDir.Z(), estPos.X(), estPos.Y(), estPos.Z());
        return (error < maxError) * visible;
    }
    else
    {
        Vector3 relPos = ap - PositionModelToWorld(GetWeaponPoint(weapon));
        // check if target is in front of us
        if (relPos.SquareSize() <= Square(30))
        {
            return 0; // missile fire impossible
        }
        // check if target position is withing missile lock cone
        Vector3 wDir = GetWeaponDirection(weapon);
        float wepCos = relPos.CosAngle(wDir);
        float wepAimed = 1 - (1 - wepCos) * 30;
        saturateMax(wepAimed, 0);
        return visible * wepAimed;
    }
}

typedef StaticArrayAuto<OLink<EntityAI>> EntityAIList;

static void CheckNearFriendlies(EntityAIList& res, const EntityAI* from, const EntityAI* target, Vector3Par dir,
                                Vector3Par fromPos, float maxDistance, float maxAside)
{
    // check all near friendly troops
    // do not check myself and target
    // collect information about near troops
    int xMin, xMax, zMin, zMax;
    ObjRadiusRectangle(xMin, xMax, zMin, zMax, fromPos, fromPos, maxDistance);
    AIGroup* grp = from->GetGroup();
    if (!grp)
    {
        return;
    }
    AICenter* center = grp->GetCenter();
    if (!center)
    {
        return;
    }

    for (int z = zMin; z <= zMax; z++)
    {
        for (int x = xMin; x <= xMax; x++)
        {
            const ObjectList& list = GLandscape->GetObjects(z, x);
            for (int oi = 0; oi < list.Size(); oi++)
            {
                Object* obj = list[oi];
                Vector3Val tgtPos = obj->Position();
                if (tgtPos.Distance2(fromPos) > Square(maxDistance))
                {
                    continue;
                }
                EntityAI* tgt = dyn_cast<EntityAI>(obj);
                if (!tgt)
                {
                    continue;
                }
                if (tgt == target || tgt == from)
                {
                    continue;
                }
                TargetSide side = tgt->GetTargetSide();
                if (!center->IsFriendly(side))
                {
                    continue;
                }
                if (tgt->IsDammageDestroyed())
                {
                    continue;
                }

                // calculate asside distance
                // this is distance of tgt from line fromPos,dir

                Vector3 tgtAimPos = tgt->AimingPosition();
                // find nearest point on line fromPos,dir to tgtAimPos
                float t = dir * (tgtAimPos - fromPos);
                // t is front-back distance from fromPos to tgtAimPos
                Vector3 nearest = fromPos + dir * t;
                if (t < -maxAside * 0.5f)
                {
                    continue;
                }
                if (nearest.Distance2(tgtAimPos) > Square(maxAside))
                {
                    continue;
                }
                res.Add(tgt);
            }
        }
    }
}

bool EntityAI::CheckFriendlyFire(int weapon, Target* target) const
{
    const WeaponModeType* mode = GetWeaponMode(weapon);
    // if we have no ammo, we can safely fire, we can do no harm
    if (!mode)
    {
        return true;
    }
    const AmmoType* ammo = mode->_ammo;
    if (!ammo)
    {
        return true;
    }

    switch (ammo->_simulation)
    {
        case AmmoShotBullet:
        {
            AUTO_STATIC_ARRAY(OLink<EntityAI>, nearFriendlies, 32);
            // check near part of bullet trajectory
            Vector3Par dir = GetWeaponDirection(weapon);
            // A passenger fires from the rifle, not the seat centre inside the
            // carrier. The separate cargo gate still checks barrel/body contacts.
            const Vector3 origin = GetHierachyParent() ? WorldTransform().FastTransform(GetWeaponPoint(weapon)) : Position();
            float distToTarget = target->AimingPosition().Distance(origin);
            // if target is very near, be less carefull about friendly fire
            float radius = 2.0f;
            float maxDist = 50;
            if (distToTarget < maxDist)
            {
                maxDist = distToTarget;
                radius = 1.0f;
                if (distToTarget < 25)
                {
                    radius = 0.5f;
                }
            }
            CheckNearFriendlies(nearFriendlies, this, target->idExact, dir, origin, maxDist, radius);
            if (nearFriendlies.Size() > 0)
            {
                // some friendly unit blocks fire - we have to wait
                return false;
            }
        }
    }

    // default: unknown weapon - assume it is safe to fire
    return true;
}

float EntityAI::GetFormationTime() const
{
    return GetType()->GetFormationTime();
}
float EntityAI::GetInvFormationTime() const
{
    return GetType()->GetInvFormationTime();
}

/*!
Armored vehicles do not care much for collisions, but
for soft vehicles, air vehicles or men collision can do much dammage
or it can be even critical.
*/

float EntityAI::AfraidOfCollision(VehicleKind with) const
{
    switch (GetType()->GetKind())
    {
        case VArmor:
            return 1;
        case VSoft:
            if (with == VSoft)
            {
                return 1;
            }
            return 2;
        default:
            return 4; // be very carefull
    }
}

/*!
    For most entities this is very low (0-5 m),
    as land vehicles or men move on the ground.
    This is significant for aerial vehicles.
*/

float EntityAI::GetCombatHeight() const
{
    return -_shape->Min()[1];
}
float EntityAI::GetMinCombatHeight() const
{
    return -_shape->Min()[1];
}

float EntityAI::GetMaxCombatHeight() const
{
    return -_shape->Min()[1];
}

void EntityAI::AimWeaponManDir(int weapon, Vector3Par direction)
{
    AimWeapon(weapon, direction);
}

bool EntityAI::AimWeapon(int weapon, Target* target)
{
    Vector3 dir;
    bool ret = CalculateAimWeapon(weapon, dir, target);
    if (!ret)
    {
        return false;
    }
    return AimWeapon(weapon, dir);
}

bool EntityAI::AimObserver(Target* target)
{
    Vector3 dir;
    bool ret = CalculateAimObserver(dir, target);
    if (!ret)
    {
        return false;
    }
    return AimObserver(dir);
}

/*!
This functions is used for manual units when UI is reporting cursor position
when using mouse controls.
*/

void EntityAI::AimDriver(Vector3Par direction) {}

/*!
This function is used for manual units
to adjust weapon depending on current field of view.
Example of such weapon is M21 sniper rifle.
*/

void EntityAI::AdjustWeapon(int weapon, CameraType camType, float fov, Vector3& camDir)
{
    // default is no adjustment
}

// if necessary, ask server to aim weapon
void EntityAI::AskForAimWeapon(int weapon, Vector3Val dir)
{
    if (weapon < 0)
    {
        return;
    }
    if (_aimWeaponAsked.Size() <= weapon)
    {
        int oldSize = _aimWeaponAsked.Size();
        _aimWeaponAsked.Access(weapon);
        for (int i = oldSize; i < _aimWeaponAsked.Size(); i++)
        {
            _aimWeaponAsked[i] = VZero;
        }
    }
    Vector3& lastRequest = _aimWeaponAsked[weapon];
    if (dir.Distance2(lastRequest) > Square(0.01))
    {
        lastRequest = dir;
        GetNetworkManager().AskForAimWeapon(this, weapon, dir);
    }
}

// if necessary, ask server to aim observer
void EntityAI::AskForAimObserver(Vector3Val dir)
{
    if (dir.Distance2(_aimObserverAsked) > Square(0.01))
    {
        _aimObserverAsked = dir;
        GetNetworkManager().AskForAimObserver(this, dir);
    }
}

Vector3 EntityAI::GetEyeDirectionWanted() const
{
    return GetEyeDirection();
}

Vector3 EntityAI::GetWeaponDirectionWanted(int weapon) const
{
    return GetWeaponDirection(weapon);
}

/*!
\return
This direction returned is typical the head (eye) direction
or direction of observer turret when appropriate.
*/

Vector3 EntityAI::GetEyeDirection() const
{
    if (NWeaponSystems() <= 0)
    {
        return Direction();
    }
    return GetWeaponDirection(0);
}

Vector3 EntityAI::GetWeaponDirection(int weapon) const
{
    // in world coordinates
    return Direction();
}

Vector3 EntityAI::GetWeaponCenter(int weapon) const
{
    // in model coordinates
    return VZero;
}

void EntityAI::ArmaVehicleMuzzleBurst(Vector3Par muzzleModel, Vector3Par dirModel, const WeaponModeType* mode)
{
    if (!mode || !mode->_ammo || !GetType() || !GetType()->_par)
        return;
    const ParamEntry* want = GetType()->_par->FindEntry("a1MuzzleFlash");
    if (!want || want->IsClass() || want->IsArray() || (int)*want == 0)
        return;
    const Vector3 muzzle = GetHierachyParent() ? WorldTransform().FastTransform(muzzleModel) : PositionModelToWorld(muzzleModel);
    Vector3 dir = GetHierachyParent() ? WorldTransform().Rotate(dirModel) : DirectionModelToWorld(dirModel);
    if (dir.SquareSize() < 1e-6f)
        dir = Direction();
    static std::uint32_t shots = 0;
    const Vector3 carrier = WorldSpeed();
    Poseidon::render::MuzzleBurstShot shot;
    shot.muzzle = {muzzle.X(), muzzle.Y(), muzzle.Z()};
    shot.forward = {dir.X(), dir.Y(), dir.Z()};
    shot.carrier = {carrier.X(), carrier.Y(), carrier.Z()};
    shot.birthMs = Glob.time.toInt();
    shot.size = std::clamp(std::sqrt(std::max(mode->_ammo->hit, 1.0f) / 8.0f), 0.55f, 1.8f);
    shot.seed = ++shots * 2654435761u ^ std::uint32_t(reinterpret_cast<std::uintptr_t>(this) >> 4) ^
                std::uint32_t(shot.birthMs);
    Poseidon::render::RecordMuzzleBurst(shot);
}

Vector3 EntityAI::GetWeaponPoint(int weapon) const
{
    return GetWeaponCenter(weapon);
}

bool EntityAI::GetWeaponCartridgePos(int weapon, Matrix4& pos, Vector3& vel) const
{
    if (weapon >= 0 && weapon < NMagazineSlots())
    {
        const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle;

        if (muzzle->_cartridgeOutPosIndex < 0 || muzzle->_cartridgeOutEndIndex < 0)
        {
            return false;
        }
        int memLevel = _shape->FindMemoryLevel();

        Vector3 cPos = AnimatePoint(memLevel, muzzle->_cartridgeOutPosIndex);
        Vector3 cEnd = AnimatePoint(memLevel, muzzle->_cartridgeOutEndIndex);

        Vector3Val cDir = GetWeaponDirection(weapon);

        PositionModelToWorld(cPos, cPos);
        PositionModelToWorld(cEnd, cEnd);

        vel = (cEnd - cPos) * 3;

        // create matrix for cartridge position
        pos.SetDirectionAndUp(cDir, VUp);
        pos.SetPosition(cPos);

        return true;
    }
    // convert neutral gun position

    pos = MIdentity;
    vel = VZero;

    return false;
}

bool EntityAI::GetWeaponLoaded(int weapon) const
{
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return true; // bad weapon. Invalid weapon index
    }

    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    if (!magazine)
    {
        return true; // no ammo
    }
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode)
    {
        return true; // bad weapon
    }
    if (!mode->_ammo)
    {
        return true; // no ammo
    }
    if (mode->_ammo->_simulation == AmmoNone)
    {
        return true; // no ammo
    }
    if (magazine->_reload > 0)
    {
        return false; // not loaded
    }
    if (magazine->_reloadMagazine > 0)
    {
        return false; // not loaded
    }
    if (IsActionInProgress(MFReload))
    {
        return false; // not loaded
    }

    if (magazine->_ammo <= 0)
    {
        return false; // no ammo
    }
    return true;
}

bool EntityAI::GetWeaponReady(int weapon, Target* target) const
{
    const WeaponModeType* mode = GetWeaponMode(weapon);
    if (!mode)
    {
        return false;
    }
    if (!target)
    {
        return true;
    }
    float timeFromLastShot = Glob.time - _lastShotTime;
    float rateOfFire = mode->_aiRateOfFire;
    if (timeFromLastShot > rateOfFire)
    {
        return true;
    }
    float dist2 = target->AimingPosition().Distance2(GetHierachyParent() ? WorldTransform().Position() : Position());
    float maxDist2 = Square(mode->_aiRateOfFireDistance);
    if (dist2 < maxDist2)
    {
        return Square(timeFromLastShot) * maxDist2 > Square(rateOfFire) * dist2;
    }
    else
    {
        return timeFromLastShot > rateOfFire;
    }
}

bool EntityAI::FireMissile(int weapon, Vector3Par offset, Vector3Par direction, Vector3Par initSpeed,
                           TargetType* target)
{
    if (_isDead || _isUpsideDown)
    {
        return false;
    }
    const WeaponModeType* mode = GetWeaponMode(weapon);
    const AmmoType* type = mode ? mode->_ammo : nullptr;

    _fire._nextWeaponSwitch = Glob.time + GetInvAbility() * 0.5;

    if (!EffectiveGunnerUnit()->GetPerson()->IsLocal())
    {
        // remote vehicles do not shot
        return true;
    }

    bool incomingSent = false;
    if (target && target->IsEventHandler(EEIncomingMissile))
    {
        target->OnEvent(EEIncomingMissile, type->GetName(), this);
        if (target->HasScriptEventHandler(EEIncomingMissile)) // (not for the diag event log alone)
        {
            GetNetworkManager().OnIncomingMissile(target, type->GetName(), this);
            incomingSent = true;
        }
    }
    // WP4: the target's AI throws flares at a heat seeker, smoke at a guided missile (VehicleSmoke.cpp)
    if (target && type)
    {
        NotifyIncomingMissile(target, type, this, incomingSent);
    }

    Entity* shot = NewShot(this, type, target);
    Vector3 wDirection(NoInit);
    DirectionModelToWorld(wDirection, direction.Normalized());
    shot->SetOrient(wDirection, VUp);
    shot->SetSpeed(_speed + DirectionModelToWorld(initSpeed));
    shot->SetPosition(PositionModelToWorld(offset));
    GLOB_WORLD->AddFastVehicle(shot);

    if (GWorld->GetMode() == GModeNetware)
    {
        // shot created
        GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
    }
#if _ENABLE_CHEATS
    if (this == GWorld->CameraOn() && CHECK_DIAG(DECombat))
    {
        GWorld->SwitchCameraTo(shot, CamInternal);
    }
#endif

    AIUnit* unit = CommanderUnit();
    Target* assigned = unit ? unit->GetTargetAssigned() : nullptr;
    if (assigned && target == assigned->idExact)
    {
        _lastShotAtAssignedTarget = Glob.time;
    }
    _lastShot = shot;

    return true;
}

bool EntityAI::FireShell(int weapon, Vector3Par offset, Vector3Par direction, TargetType* target)
{
    // fire
    if (_isDead || _isUpsideDown)
    {
        return false;
    }

    _fire._nextWeaponSwitch = Glob.time + GetInvAbility() * 0.5;

    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return false;
    }

    const Magazine* magazine = GetMagazineSlot(weapon)._magazine;
    if (!magazine)
    {
        return false;
    }
    const MagazineType* aInfo = magazine->_type;
    const WeaponModeType* mode = GetWeaponMode(weapon);
    AI_ERROR(mode);
    const AmmoType* type = mode->_ammo;
    if (!type)
    {
        return false;
    }

    if (!EffectiveGunnerUnit()->GetPerson()->IsLocal())
    {
        // remote vehicles do not shot
        return true;
    }

    Entity* shot = NewShot(this, type, nullptr);
    Vector3 wDirection(NoInit);
    DirectionModelToWorld(wDirection, direction);
    shot->SetOrient(wDirection, VUp);
    // do random dispersion of projectiles
    const int gausPassNum = 4;
    float gaussX = 0, gaussY = 0;
    for (int c = gausPassNum; --c >= 0;)
    {
        gaussX += GRandGen.RandomValue();
        gaussY += GRandGen.RandomValue();
    }
    gaussX *= 2.0 / gausPassNum;
    gaussY *= 2.0 / gausPassNum;

    float randomX = (gaussX - 1) * mode->_dispersion;
    float randomY = (gaussY - 1) * mode->_dispersion;

    // AI-RANGE (AI_SIGHT_ENV): an AI crew lays an unguided shell by a range estimate; the 2001 code aimed it
    // perfectly and left only the barrel's dispersion, so a still tank at 1.4 km died to the first round.
    if (!QIsManual() && target && AISight::EnvEnabled())
    {
        float ex = 0, ey = 0;
        for (int c = gausPassNum; --c >= 0;)
        {
            ex += GRandGen.RandomValue();
            ey += GRandGen.RandomValue();
        }
        // a sum of 4 uniforms, centred, has sigma 0.289 after the 2/4 scaling
        ex = (ex * (2.0f / gausPassNum) - 1) * (1.0f / 0.289f);
        ey = (ey * (2.0f / gausPassNum) - 1) * (1.0f / 0.289f);
        const float sigma = AISight::ShellAimSigma(target->Position().Distance(Position()));
        randomX += ex * sigma * 0.5f;
        randomY += ey * sigma;
    }

    if (QIsManual())
    {
        // IF_FADE block removed - was always dead code with _DISABLE_CRC_PROTECTION=1
    }

    Vector3 dir(randomX, randomY, 1);
    shot->DirectionModelToWorld(dir, dir);
    shot->SetOrient(dir, shot->DirectionUp());
    // final speed and position
    shot->SetSpeed(_speed + shot->Direction() * SlotInitSpeed(aInfo, GetMagazineSlot(weapon)._muzzle));
    shot->SetPosition(PositionModelToWorld(offset));
    GLOB_WORLD->AddFastVehicle(shot);

    if (GWorld->GetMode() == GModeNetware)
    {
        // shot created
        GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
    }

    AIUnit* unit = CommanderUnit();
    Target* assigned = unit ? unit->GetTargetAssigned() : nullptr;
    if (assigned && target == assigned->idExact)
    {
        _lastShotAtAssignedTarget = Glob.time;
    }
    _lastShot = shot;

    return true;
}

bool EntityAI::FireMGun(int weapon, Vector3Par offset, Vector3Par direction, TargetType* target)
{
    if (_isDead || _isUpsideDown)
    {
        return false;
    }

    // fire
    if (weapon < 0 || weapon >= NMagazineSlots())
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
    const WeaponModeType* mode = aInfo ? SlotMode(aInfo, slot._muzzle, slot._mode) : nullptr;
    if (!mode)
    {
        return false;
    }
    const AmmoType* type = mode->_ammo;
    if (!type)
    {
        return false;
    }
    const MuzzleType& info = *slot._muzzle;

    if (!EffectiveGunnerUnit()->GetPerson()->IsLocal())
    {
        // remote vehicles do not shot
        return true;
    }

    Entity* shell = NewShot(this, type, nullptr);
    // Crew are rendered through an animated seat proxy. Their independent
    // transform/speed is not the muzzle's world frame while inside a vehicle.
    const bool attached = GetHierachyParent() != nullptr;
    const Matrix4 shotFrame = attached ? WorldTransform() : Transform();
    Vector3 wDirection(NoInit);
    if (attached)
        wDirection = shotFrame.Rotate(direction);
    else
        DirectionModelToWorld(wDirection, direction);
    shell->SetOrient(wDirection, VUp);
    // do random dispersion of projectiles
    const int gausPassNum = 4;
    float gaussX = 0, gaussY = 0;
    for (int c = gausPassNum; --c >= 0;)
    {
        gaussX += GRandGen.RandomValue();
        gaussY += GRandGen.RandomValue();
    }
    gaussX *= 2.0 / gausPassNum;
    gaussY *= 2.0 / gausPassNum;
    float randomX = (gaussX - 1) * (mode->_dispersion);
    float randomY = (gaussY - 1) * (mode->_dispersion);
    if (!QIsManual())
    {
        randomX *= info._aiDispersionCoefX;
        randomY *= info._aiDispersionCoefY;
        // CWR fork: suppressed gunners shoot wider (up to 3x at full suppression)
        if (AIUnit* gunner = EffectiveGunnerUnit())
        {
            const float suppressed = 1 + 2 * gunner->GetSuppression();
            randomX *= suppressed;
            randomY *= suppressed;
        }
    }
    else
    {
        // IF_FADE block removed - was always dead code with _DISABLE_CRC_PROTECTION=1
    }

    _fire._nextWeaponSwitch = Glob.time + GetInvAbility() * 0.5;

    Vector3 dir(randomX, randomY, 1);
    shell->DirectionModelToWorld(dir, dir);
    shell->SetOrient(dir, shell->DirectionUp());
    // final speed and position
    const Vector3 shotPosition = attached ? shotFrame.FastTransform(offset) : PositionModelToWorld(offset);
    shell->SetSpeed((attached ? AttachedPointSpeed(shotPosition) : _speed) + dir * info.InitSpeed(aInfo));
    shell->SetPosition(shotPosition);
    GLOB_WORLD->AddFastVehicle(shell);
    // (OP) the shot's momentum back on the vehicle firing it (config opRecoil, N s a shot): the A-10's cannon slows it
    if (aInfo->_opRecoil > 0 && !attached)
    {
        AddImpulseNetAware(-dir.Normalized() * aInfo->_opRecoil, VZero);
    }

    if (GWorld->GetMode() == GModeNetware)
    {
        // shot created
        GetNetworkManager().CreateVehicle(shell, VLTFast, "", -1);
    }

    AIUnit* unit = CommanderUnit();
    Target* assigned = unit ? unit->GetTargetAssigned() : nullptr;
    if (assigned && target == assigned->idExact)
    {
        _lastShotAtAssignedTarget = Glob.time;
    }
    _lastShot = shell;

    return true;
}

bool EntityAI::CalculateLaser(Vector3& pos, Vector3& dir, int weapon) const
{
    dir = GetWeaponDirection(weapon);
    dir.Normalize();
    Vector3 weaponPos = PositionModelToWorld(GetWeaponPoint(weapon));

    // calculate intersection with land
    // between Position() and position
    float maxDist = ENGINE_CONFIG.horizontZ;

    float t = GLandscape->IntersectWithGroundOrSea(&pos, weaponPos, dir, 0, maxDist * 1.1);
    bool found = false;
    if (t <= maxDist)
    {
        // some intersection with land found
        found = true;
        pos[1] = GLandscape->SurfaceY(pos[0], pos[2]);
        pos[1] += 0.05f;
    }
    else
    {
        t = maxDist;
        pos = weaponPos + maxDist * dir;
    }

    // try to find some intersection with object

    CollisionBuffer collision;
    GLandscape->ObjectCollision(collision, _laserTarget, const_cast<EntityAI*>(this), weaponPos, pos, 0.2f);
    if (collision.Size() > 0)
    {
        // check first non-glass collision
        float minT = FLT_MAX;
        int minI = -1;

        Texture* glass = GPreloadedTextures.New(TextureBlack);
        for (int i = 0; i < collision.Size(); i++)
        {
            // info.pos is relative to object
            CollisionInfo& info = collision[i];
            // we can go through some textures

            if (info.texture == glass)
            {
                continue;
            }
            if (info.object)
            {
                if (minT > info.under)
                {
                    minT = info.under, minI = i;
                }
            }
        }
        if (minI >= 0)
        {
            CollisionInfo& info = collision[minI];
            pos = info.object->PositionModelToTop(info.pos);
            // make point a little bit off-surface to make sure it is visible
            pos -= dir * 0.07f;
            found = true;
        }
    }

    return found;
}

void EntityAI::StopLaser()
{
    if (_laserTarget)
    {
        _laserTarget->SetDelete();
    }
}

void EntityAI::TrackLaser(int weapon)
{
    // create a new laser target
    Vector3 pos, dir;
    if (CalculateLaser(pos, dir, weapon))
    {
        if (!_laserTarget)
        {
            TargetSide side = GetGroup()->GetCenter()->GetSide();
            const char* laserName = "LaserTargetC";
            if (side == TEast)
            {
                laserName = "LaserTargetE";
            }
            else if (side == TWest)
            {
                laserName = "LaserTargetW";
            }
            EntityAI* ltgt = NewVehicle(laserName, "");

            if (ltgt)
            {
                // laser target is oriented to face target
                // its forward direction goes away from laser source
                if (dir.Distance2(VUp) > Square(0.2))
                {
                    ltgt->SetDirectionAndUp(dir, VUp);
                }
                else
                {
                    ltgt->SetDirectionAndAside(dir, VAside);
                }
                ltgt->SetPosition(pos);
                ltgt->Init(*ltgt);

                GWorld->AddVehicle(ltgt);
                GetNetworkManager().CreateVehicle(ltgt, VLTVehicle, "", -1);

                _laserTarget = ltgt;
            }
        }
        else
        {
            _laserTarget->Move(pos);
        }
    }
    // when we do not call move, target is not activated
    // it stops shining
    // and after some time is autodestroys
}

void EntityAI::FireLaser(int weapon, TargetType* target)
{
    _laserTargetOn = !_laserTargetOn;
}

RString EntityAI::GetCurrentMove() const
{
    // normal vehicle cannot play any motion capture moves
    return RString();
}

void EntityAI::PlayMove(RStringB move, ActionContextBase* context)
{
    // normal vehicle cannot play any motion capture moves
}

void EntityAI::SwitchMove(RStringB move, ActionContextBase* context)
{
    // normal vehicle cannot play any motion capture moves
}

const float DeadAbility = 0.2; // private

float EntityAI::GetAbility() const
{
    // returns from 1 (able) to 0.5 (unable)
    AIUnit* brain = CommanderUnit();
    if (!brain)
    {
        return DeadAbility;
    }
    return brain->GetAbility();
}

float EntityAI::GetInvAbility() const
{
    // returns from 1 (able) to 2 (unable)
    AIUnit* brain = CommanderUnit();
    if (!brain)
    {
        return 1 / DeadAbility;
    }
    return brain->GetInvAbility();
}

float EntityAI::GetTypeCost(OperItemType type) const
{
    static const float costs[] = {
        1.0, // OITNormal,
        3.0,
        3.0,
        3.0,              // OITAvoidBush, OITAvoidTree, OITAvoid
        SET_UNACCESSIBLE, // OITWater,
        SET_UNACCESSIBLE, // OITSpaceRoad
        0.5,              //  OITRoad
        SET_UNACCESSIBLE, // OITSpaceBush
        SET_UNACCESSIBLE, // OITSpaceTree
        SET_UNACCESSIBLE, // OITSpace
        0.5               // OITRoadForced
    };
    AI_ERROR(sizeof(costs) / sizeof(*costs) == NOperItemType);
    return costs[type];
}

void EntityAI::FireWeaponEffects(int weapon, const Magazine* magazine, EntityAI* target)
{
    if (weapon < 0 || weapon >= NMagazineSlots())
    {
        return;
    }
    const MagazineSlot& slot = GetMagazineSlot(weapon);
    if (slot._magazine != magazine)
    {
        return;
    }

    const MuzzleType* muzzle = slot._muzzle;
    const SoundPars* sound = &muzzle->_sound;
    const MagazineType* mType = magazine ? magazine->_type : nullptr;
    const WeaponModeType* mode = nullptr;
    bool continuous = muzzle ? muzzle->_soundContinuous : false;
    bool noSound = false;
    if (mType && (mode = SlotMode(mType, muzzle, slot._mode)) != nullptr)
    {
        // An Arma 2/3 weapon's own shot is one round, played for every round of a burst
        // (Arma 2: soundBurst=0); a CWA burst mode's sound is the whole burst, played once.
        const bool ownShot = muzzle && muzzle->_shotSound.name.GetLength() > 0;
        sound = ownShot ? &muzzle->_shotSound : &mode->_sound;
        // Arma 3: through a silencer its silenced shot (the snds rifles and any muzzle device with
        // soundTypeIndex=1 sounded unsuppressed)
        if (ownShot && muzzle->_shotSoundSilenced.name.GetLength() > 0 && A3WeaponSilenced(slot._weapon))
            sound = &muzzle->_shotSoundSilenced;
        continuous = ownShot ? false : mode->_soundContinuous;
        // sound only on first shot in burst
        if (magazine->_burstLeft > 0 && !ownShot)
        {
            noSound = true;
        }
    }
    // an Arma round's sound plays for every round, each its own voice: the M16A4's burst
    // sounded like one shot, the M249's and the M2's belts like a restarted or looped single
    // round (owner, 2026-10-27)
    const bool perRound =
        muzzle && muzzle->_shotPerRound && (sound == &muzzle->_shotSound || sound == &muzzle->_shotSoundSilenced);
    if (perRound)
    {
        noSound = false;
        continuous = false;
    }

    // Arma 3: the round as all its layers (close, mid, distant, tails by the land around the gun)
    // instead of the one close-shot file
    if (perRound && !noSound)
    {
        const bool silenced = sound == &muzzle->_shotSoundSilenced;
        const A3ShotLayers* layers = silenced ? muzzle->_a3LayersSilenced.get() : muzzle->_a3Layers.get();
        if (layers)
        {
            PlayA3ShotLayers(*layers, GetWeaponSoundPos(this, weapon), GetHierachyParent() ? WorldSpeed() : Speed());
            noSound = true;
        }
    }
    // play sound
    if (sound->name.GetLength() > 0 && !noSound)
    {
        float rndFreq = 1;
        float volume = sound->vol;
        float freq = sound->freq * rndFreq;
        _weaponFired.Access(weapon);     // playing sound of the weapon
        _weaponFiredTime.Access(weapon); // playing sound of the weapon
        IWave* wave = perRound ? nullptr : _weaponFired[weapon];
        if (!perRound && WeaponSoundCacheStale(wave))
        {
            _weaponFired[weapon] = nullptr;
            wave = nullptr;
        }
        if (!wave)
        {
            IWave* newWave =
                GSoundScene->OpenAndPlayOnce(sound->name, GetWeaponSoundPos(this, weapon), GetHierachyParent() ? WorldSpeed() : Speed(), volume, freq);
            if (newWave)
            {
                if (!continuous)
                {
                    GSoundScene->SimulateSpeedOfSound(newWave);
                }
                GSoundScene->AddSound(newWave);
                _weaponFired[weapon] = newWave;
                if (continuous)
                {
                    newWave->PlayUntilStopValue(newWave->GetLength());
                }
            }
            _weaponFiredTime[weapon] = Glob.time;
        }
        else
        {
            // sound may be single loop or repeated
            // if the soond is repeating, it should be marked
            // if not, it should be restarted
            if (!continuous)
            {
                wave->Restart();
            }
            else
            {
                _weaponFiredTime[weapon] = Glob.time;
                wave->PlayUntilStopValue(wave->GetLength());
            }
        }
    }

    const AmmoType* type = mode ? mode->_ammo : nullptr;
    if (type)
    {
        _shootVisible = type->visibleFire;
        _shootAudible = type->audibleFire;
        _shootTimeRest = type->visibleFireTime;
        _shootTarget = target;
// perform cartridge effects
#if 1
        if (type->_cartridgeType && EnableVisualEffects(SimulateVisibleNear))
        {
            Vector3 viewerPos = GScene->GetCamera()->Position();

            SimulationImportance importance = CalculateImportance(&viewerPos, 1);
            if (importance <= SimulateVisibleNear)
            {
                // check current muzzle catridge position / velocity
                // create a transformation from weapon direction
                Matrix4 pos;
                Vector3 vel;
                if (GetWeaponCartridgePos(weapon, pos, vel))
                {
                    if (GetHierachyParent())
                    {
                        const Matrix4 frame = WorldTransform();
                        pos = frame * pos;
                        vel = frame.Rotate(vel) + AttachedPointSpeed(pos.Position());
                    }
                    else
                    {
                        pos = Transform() * pos;
                        vel = Transform().Rotate(vel);
                    }

                    Entity* fx = CreateThing(type->_cartridgeType, pos, vel);
                    if (fx)
                    {
                        // any additional processing
                    }
                }
            }
        }
#endif
    }

    RStringB recoilName = mode->_recoilName;
    // an Arma 2 weapon kicks with its own curve, single or automatic, not its CWA magazine's
    if (const MuzzleType* muzzle = GetMagazineSlot(weapon)._muzzle)
    {
        const bool automatic = mode->_autoFire || mode->_burst > 1;
        const RStringB& own = automatic && muzzle->_a2RecoilAuto.GetLength() > 0 ? muzzle->_a2RecoilAuto : muzzle->_a2Recoil;
        if (own.GetLength() > 0)
            recoilName = own;
    }
    Ref<RecoilFunction> recoil = RecoilFunctions.New(recoilName);
    StartRecoil(recoil, GetRecoilFactor());

    if (IsEventHandler(EEFired))
    {
        GameValue value = GWorld->GetGameState()->CreateGameValue(GameArray);
        GameArrayType& arguments = value;
        const MagazineSlot& slot = GetMagazineSlot(weapon);
        RString weaponName = slot._weapon->GetName();
        RString muzzleName = slot._muzzle->GetName();
        RString modeName = mode ? mode->GetName() : "";
        RString ammoName = type ? type->GetName() : "";
        arguments.Add(GameValueExt(this));
        arguments.Add(weaponName);
        arguments.Add(muzzleName);
        arguments.Add(modeName);
        arguments.Add(ammoName);
        // Arma 2/3 add magazine, projectile and gunner (_this select 5..7). The subclass has created the round before
        // the base FireWeapon calls these effects, so _lastShot is this shot. Arma 3 missions track it (Showcase_Infantry
        // waits for its mortar round to land). Older scripts read only 0..4 and are not affected.
        arguments.Add(RString(magazine && magazine->_type ? magazine->_type->GetName() : RString("")));
        arguments.Add(GameValueExt(static_cast<Object*>(_lastShot.GetLink())));
        AIUnit* gunnerUnit = GunnerUnit();
        arguments.Add(GameValueExt(gunnerUnit ? dyn_cast<Object>(gunnerUnit->GetPerson()) : nullptr));
        OnEvent(EEFired, value);
    }
}

bool EntityAI::FireWeapon(int weapon, TargetType* target)
{
    if (weapon >= NMagazineSlots() || weapon < 0)
    {
        return false; // nothing to fire
    }

    _lastShotTime = Glob.time;

    const MagazineSlot& slot = GetMagazineSlot(weapon);
    Magazine* magazine = slot._magazine;

    FireWeaponEffects(weapon, magazine, target);
    GetNetworkManager().FireWeapon(this, weapon, magazine, target);

    if (!magazine)
    {
        return false;
    }

    const WeaponModeType* mode = nullptr;
    const MagazineType* type = magazine ? magazine->_type : nullptr;
    if (magazine)
    {
        if (type)
        {
            mode = SlotMode(type, slot._muzzle, slot._mode);
        }
    }

    // only last bullet in burst should be reloaded based on ability

    if (magazine->_burstLeft <= 0)
    {
        magazine->_burstLeft = mode->_burst;
        saturateMin(magazine->_burstLeft, magazine->_ammo / mode->_mult);
    }

    // Arma 3: a weapon fires at its own rate whoever holds the trigger; the AI's skill decides when it
    // pulls it (aiRateOfFire), not how fast the bolt cycles (measured 05.12.: AI MX at 307/min, twice
    // its 625/min reloadTime, from GetInvAbility() of about 2)
    const MuzzleType* firedMuzzle = GetMagazineSlot(weapon)._muzzle;
    const bool arma3Rate = firedMuzzle && firedMuzzle->_a3Modes.Size() > 0;
    if (!arma3Rate && (magazine->_burstLeft == 1 || mode->_burst == 0))
    {
        AIUnit* unit = GunnerUnit();
        if (!unit)
        {
            unit = CommanderUnit();
        }
        float invAbility = unit ? unit->GetInvAbility() : 1 / DeadAbility;
        magazine->_reload = FireCadence::ReloadAfterShot(mode->_reloadTime * invAbility * GRandGen.PlusMinus(1, 0.1),
                                                         magazine->_reload, FireCadence::FrameSeconds());
    }
    else
    {
        // the time the round was already due is kept, so the rate of fire does not depend on the frame rate
        magazine->_reload =
            FireCadence::ReloadAfterShot(mode->_reloadTime, magazine->_reload, FireCadence::FrameSeconds());
    }

    magazine->_burstLeft--; // count shots in burst

    int burst = mode->_mult;
    saturateMin(burst, magazine->_ammo);
    // Malprave aiCoverGrenades: the squad grenade interval is claimed when the throw starts (Man::FireWeapon,
    // AI-XRAY-001), not here at the release
    magazine->_ammo -= burst;
    // Infinite ammo cheat — refund the burst we just consumed.  Hook
    // lives here so it covers MGun / shell / missile firing through
    // the single ammo-decrement chokepoint, and stays inactive for AI
    // weapons (gated on GetRealPlayer() == this).
    if (DebugCheats::Cmd_InfiniteAmmo::IsActive() && GWorld && GWorld->GetRealPlayer() == this)
        magazine->_ammo += burst;
    if (!IsLocal())
    {
        GetNetworkManager().AskForAmmo(this, weapon, burst);
    }

    // remove magazine
    if (magazine->_ammo <= 0)
    {
        if (weapon != _currentWeapon)
        {
            RemoveMagazine(magazine);
        }
        // try to start auto-reloading
        AutoReload(weapon);
    }
    return true;
}

RefArray<Object> MapDiags;

#define DIAG_VEHICLE 0
#define DIAG_ROAD 0

template <>
const EnumName* Foundation::GetEnumNames(SimulationImportance dummy)
{
    static const EnumName SimulationImportanceNames[] = {EnumName(SimulateCamera, "Camera"),
                                                         EnumName(SimulateVisibleNear, "Near"),
                                                         EnumName(SimulateVisibleFar, "Far"),
                                                         EnumName(SimulateInvisibleNear, "InvisNear"),
                                                         EnumName(SimulateInvisibleFar, "InvisFar"),
                                                         EnumName(SimulateDefault, "Default"),
                                                         EnumName()};
    return SimulationImportanceNames;
}

RString EntityAI::DiagText() const
{
    AIUnit* unit = PilotUnit();
    BString<4096> buf;
    strcpy(buf, "");
    if (unit)
    {
        float pSpeed = 0;
        const Path& path = unit->GetPath();
        if (path.Size() >= 2)
        {
            float cost = path.CostAtPos(Position());
            pSpeed = path.SpeedAtCost(cost);
        }
        sprintf(buf, "Spd %.1f (path %d: v:%.1f, vMax:%.1f: t:%.2f%s)", ModelSpeed().Z() * 3.6, path.Size(),
                pSpeed * 3.6, _limitSpeed * 3.6, Glob.time - path.GetSearchTime(), path.GetOnRoad() ? " Road" : "");
    }
    if (GetStopped())
    {
        strcat(buf, " STOP");
    }
    strcat(buf, " ");
    strcat(buf, FindEnumName(_prec));

    if (!IsLocal())
    {
        if (Glob.time - _lastUpdateTime > 0.100)
        {
            BString<256> add;
            sprintf(add, " Last update %.3f", Glob.time - _lastUpdateTime);
            strcat(buf, add);
        }
        if (CheckPredictionFrozen())
        {
            strcat(buf, " Frozen");
        }
    }

    Shape* hitShape = _shape->HitpointsLevel();
    if (hitShape)
    {
        //  report dammages
#if _ENABLE_CHEATS
        if (CHECK_DIAG(DEDammage))
        {
            char hits[512];
            hits[0] = 0;
            if (GetRawTotalDammage() > 0)
            {
                sprintf(hits + strlen(hits), " Tot:%.2f", GetRawTotalDammage());
            }
            const HitPointList& hitpoints = GetType()->GetHitPoints();
            for (int i = 0; i < hitpoints.Size(); i++)
            {
                const HitPoint& hit = *hitpoints[i];
                int index = hit.GetSelection();
                if (index < 0)
                    continue;
                const NamedSelection& sel = hitShape->NamedSel(index);
                float hitVal = _hit[i];
                if (hitVal > 0.3)
                {
                    sprintf(hits + strlen(hits), " %s:%.2f", sel.Name(), hitVal);
                }
            }
            strcat(buf, hits);
        }
#endif
    }

    return (const char*)buf;
}

inline PackedColor CostToColor(float cost)
{
    static const float int1 = 1.0;
    static const float invint1 = (1.0 / int1);
    static const float int2 = 4.0;
    static const float invint2 = (1.0 / int2);
    static const float int12 = int1 + int2;

    static const float alpha = 0.5;
    static const Color colorR(1, 0.5f, 0, alpha);
    static const Color colorG(0, 1, 0, alpha);
    static const Color colorY(1, 1, 0, alpha);

    saturateMin(cost, int12);
    if (cost <= int1)
    {
        return PackedColor(colorY * (cost * invint1) + colorG * (1 - cost * invint1));
    }
    else
    {
        cost -= int1;
        return PackedColor(colorR * (cost * invint2) + colorY * (1 - cost * invint2));
    }
}

} // namespace Poseidon
