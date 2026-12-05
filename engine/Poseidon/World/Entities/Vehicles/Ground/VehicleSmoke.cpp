// SPDX-License-Identifier: GPL-3.0-or-later
// Smoke grenade launchers and flare dispensers on a vehicle - see VehicleSmoke.hpp.
// The design is the VBS1R fork's TankSmoke.cpp (GPLv3); the config, the network and the AI are this engine's.

#include <Poseidon/World/Entities/Vehicles/Ground/VehicleSmoke.hpp>

#include <Poseidon/AI/AI.hpp>
#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Game/UiActions.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Weapons/Decoys.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/World.hpp>
#include <Random/randomGen.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace Poseidon
{
using namespace Countermeasures;

bool VehicleSmokeEnabled()
{
    static const bool on = [] {
        for (const char* name : {"POSEIDON_VEHICLE_SMOKE", "OP_VEHICLE_SMOKE"})
            if (const char* v = std::getenv(name); v && *v == '0')
                return false;
        return true;
    }();
    return on;
}

bool VehicleSmokeLogEnabled()
{
    static const bool on = [] {
        const char* v = std::getenv("POSEIDON_VEHICLE_SMOKE_LOG");
        return v && *v && *v != '0';
    }();
    return on;
}

// ------------------------------------------------------------------------------------------------------- type

namespace
{
//! the CfgOpSmoke class for the vehicle class or the nearest base class that has one
const ParamEntry* FindOpSmokeClass(const ParamEntry& vehiclePar)
{
    const ParamEntry* cfg = Pars.FindEntry("CfgOpSmoke");
    if (!cfg || !cfg->IsClass())
        return nullptr;
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamClass* cur = vehiclePar.GetClassInterface();
    for (int guard = 0; cur && guard < 32; guard++)
    {
        const ParamEntry* e = cfg->FindEntryNoInheritance(cur->GetName());
        if (e && e->IsClass())
            return e;
        const char* base = cur->GetBaseName();
        if (!base || !vehicles)
            break;
        const ParamEntry* be = vehicles->FindEntry(base);
        cur = be ? be->GetClassInterface() : nullptr;
    }
    return nullptr;
}

//! the stock vehicles of the 2001 game and what they carry when their config says nothing: tank classes (salvos),
//! helicopters and jets (flare cartridges). A class derived from one inherits it.
struct StockEntry
{
    const char* name;
    int smokeSalvos;
    int flares;
};
const StockEntry kStock[] = {
    {"M1Abrams", 2, 0}, {"T72", 2, 0}, {"M60", 2, 0}, {"T80", 2, 0},
    {"UH60", 0, 30},    {"Mi24", 0, 60}, {"Mi17", 0, 30}, {"Ka50", 0, 60}, {"AH1W", 0, 60},
    {"A10", 0, 60},     {"Su25", 0, 60}, {"AV8B", 0, 60},  {"Su34", 0, 60},
};

const StockEntry* FindStock(const ParamEntry& vehiclePar)
{
    const ParamEntry* vehicles = Pars.FindEntry("CfgVehicles");
    const ParamClass* cur = vehiclePar.GetClassInterface();
    for (int guard = 0; cur && guard < 32; guard++)
    {
        for (const StockEntry& s : kStock)
            if (_stricmp(cur->GetName(), s.name) == 0)
                return &s;
        const char* base = cur->GetBaseName();
        if (!base || !vehicles)
            break;
        const ParamEntry* be = vehicles->FindEntry(base);
        cur = be ? be->GetClassInterface() : nullptr;
    }
    return nullptr;
}

//! `key` from the vehicle class (it inherits), else from the CfgOpSmoke class
const ParamEntry* Key(const ParamEntry& vehicle, const ParamEntry* cfg, const char* key)
{
    if (const ParamEntry* e = vehicle.FindEntry(key))
        return e;
    return cfg ? cfg->FindEntry(key) : nullptr;
}

float Num(const ParamEntry& vehicle, const ParamEntry* cfg, const char* key, float def)
{
    const ParamEntry* e = Key(vehicle, cfg, key);
    return e && !e->IsClass() && !e->IsArray() ? (float)*e : def;
}
} // namespace

void CountermeasureType::Load(const ParamEntry& par)
{
    *this = CountermeasureType();
    if (!VehicleSmokeEnabled())
        return;
    const ParamEntry* cfg = FindOpSmokeClass(par);
    const StockEntry* stock = FindStock(par);

    smokeSalvos = (int)Num(par, cfg, "opSmokeSalvos", stock ? float(stock->smokeSalvos) : 0.0f);
    flare.cartridges = (int)Num(par, cfg, "opFlares", stock ? float(stock->flares) : 0.0f);
    smokeSalvos = std::clamp(smokeSalvos, 0, 12);
    flare.cartridges = std::clamp(flare.cartridges, 0, 480);
    if (!Any())
        return;

    SmokeSpec& s = smoke;
    s.grenadesPerPoint = std::max(1, (int)Num(par, cfg, "opSmokePerPoint", (float)s.grenadesPerPoint));
    if (const ParamEntry* fan = Key(par, cfg, "opSmokeFan"); fan && fan->IsArray() && fan->GetSize() >= 2)
    {
        s.fanFromDeg = (float)(*fan)[0];
        s.fanToDeg = (float)(*fan)[1];
    }
    s.elevationDeg = std::clamp(Num(par, cfg, "opSmokeElevation", s.elevationDeg), 0.0f, 80.0f);
    s.speed = std::clamp(Num(par, cfg, "opSmokeSpeed", s.speed), 1.0f, 80.0f);
    s.reload = std::max(Num(par, cfg, "opSmokeReload", s.reload), 0.0f);
    s.interval = std::max(Num(par, cfg, "opSmokeInterval", s.interval), 0.0f);
    s.aiDamage = Num(par, cfg, "opSmokeAiDamage", s.aiDamage);
    s.aiCooldown = Num(par, cfg, "opSmokeAiCooldown", s.aiCooldown);
    if (const ParamEntry* m = Key(par, cfg, "opSmokeMagazine"); m && !m->IsClass() && !m->IsArray())
        smokeMagazine = (const char*)m->GetValue();
    if (const ParamEntry* p = Key(par, cfg, "opSmokePoints"); p && p->IsArray())
        for (int i = 0; i < p->GetSize() && nPoints < 4; i++)
            pointName[nPoints++] = (const char*)(RStringB)(*p)[i];
    if (nPoints > 0)
        s.points = nPoints;

    flare.perProgram = std::max(1, (int)Num(par, cfg, "opFlarePerProgram", (float)flare.perProgram));
    flare.interval = std::max(Num(par, cfg, "opFlareInterval", flare.interval), 0.02f);

    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "countermeasures: {} {} salvos of {}, {} flares{}", (const char*)par.GetName(), smokeSalvos,
                 s.points * s.grenadesPerPoint, flare.cartridges, stock && !cfg ? " (stock defaults)" : "");
}

void CountermeasureType::InitShape(LODShape* shape)
{
    if (!shape || !Any())
        return;
    const Vector3 mn = shape->Min(), mx = shape->Max();
    // launcher clusters: the config's memory points, else either side of the model's top over its middle
    int found = 0;
    for (int i = 0; i < nPoints; i++)
    {
        pointFound[i] = shape->MemoryPointExists(pointName[i].c_str());
        if (pointFound[i])
        {
            pointPos[i] = shape->MemoryPoint(pointName[i].c_str());
            found++;
        }
    }
    if (found < nPoints || nPoints == 0)
    {
        nPoints = 2;
        smoke.points = 2;
        const float w = 0.18f * (mx.X() - mn.X());
        const float y = mn.Y() + 0.82f * (mx.Y() - mn.Y());
        const float z = mn.Z() + 0.55f * (mx.Z() - mn.Z());
        pointPos[0] = Vector3(-w, y, z);
        pointPos[1] = Vector3(+w, y, z);
        pointFound[0] = pointFound[1] = false;
    }
    // the dispenser: flare_l / flare_r (+ _dir) when the model has them, else the airframe's sides behind the middle
    flareMemory = shape->MemoryPointExists("flare_l") && shape->MemoryPointExists("flare_r");
    for (int side = 0; side < 2; side++)
    {
        const char* name = side ? "flare_r" : "flare_l";
        char dirName[32];
        std::snprintf(dirName, sizeof(dirName), "%s_dir", name);
        const float sx = side ? 1.0f : -1.0f;
        if (shape->MemoryPointExists(name))
        {
            flarePos[side] = shape->MemoryPoint(name);
            flareDir[side] = shape->MemoryPointExists(dirName) ? Vector3(shape->MemoryPoint(dirName) - flarePos[side])
                                                               : Vector3(sx, -0.7f, -0.25f);
        }
        else
        {
            flarePos[side] = Vector3(sx * 0.22f * (mx.X() - mn.X()), mn.Y() + 0.3f * (mx.Y() - mn.Y()),
                                     mn.Z() + 0.3f * (mx.Z() - mn.Z()));
            flareDir[side] = Vector3(sx, -0.7f, -0.25f);
        }
    }
}

// ------------------------------------------------------------------------------------------------------- runtime

VehicleSmoke::VehicleSmoke(Transport* vehicle) : _vehicle(vehicle)
{
    const CountermeasureType& t = Type();
    _smokeLeft = t.smokeSalvos * PerSalvo(t.smoke);
    _flaresLeft = t.flare.cartridges;
}

VehicleSmoke::~VehicleSmoke() = default;

const CountermeasureType& VehicleSmoke::Type() const
{
    return _vehicle->Type()->GetCountermeasures();
}

int VehicleSmoke::ProgramsLeft() const
{
    FlareSpec f = Type().flare;
    f.cartridges = _flaresLeft;
    return Countermeasures::ProgramsLeft(f);
}

void VehicleSmoke::Rearm(float fraction)
{
    fraction = std::clamp(fraction, 0.0f, 1.0f);
    const CountermeasureType& t = Type();
    _smokeLeft = int(float(t.smokeSalvos * PerSalvo(t.smoke)) * fraction + 0.5f);
    _flaresLeft = int(float(t.flare.cartridges) * fraction + 0.5f);
}

bool VehicleSmoke::MayFire(const Person* p, bool flares) const
{
    if (!p || p->IsDammageDestroyed())
        return false;
    if (p == _vehicle->Commander() || p == _vehicle->Gunner())
        return true;
    if (flares && p == _vehicle->Driver())
        return true;
    const AIUnit* cmd = _vehicle->CommanderUnit();
    return cmd && cmd->GetPerson() == p;
}

int VehicleSmoke::RollSeed() const
{
    return int(GRandGen.RandomValue() * float(kFlareSeedMask)) & kFlareSeedMask;
}

namespace
{
//! a magazine to carry the FireWeapon message (the receiver of a reserved index never reads it)
Magazine* NetToken(Ref<Magazine>& token, const std::string& smokeMagazine, EntityAI* vehicle)
{
    if (token)
        return token;
    Ref<MagazineType> type = MagazineTypes.New(RStringB(smokeMagazine.c_str()));
    if (!type && vehicle->NMagazines() > 0 && vehicle->GetMagazine(0))
        type = vehicle->GetMagazine(0)->_type;
    if (type)
        token = new Magazine(type);
    return token;
}

bool NetGame()
{
    return GWorld && GWorld->GetMode() == GModeNetware;
}
} // namespace

bool VehicleSmoke::FireSmoke(const char* who)
{
    const CountermeasureType& t = Type();
    if (!t.HasSmoke() || !SmokeReady() || _vehicle->IsDammageDestroyed())
        return false;
    const int n = SalvoSize(t.smoke, _smokeLeft);
    if (n <= 0)
        return false;
    _pending = n;
    _local = true;
    _fired = 0;
    _next = 0;
    _wait = t.smoke.reload + float(n) * t.smoke.interval;
    _smokeLeft -= n;
    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "smoke: {} fires a salvo of {} ({}), {} grenades left", (const char*)_vehicle->GetDebugName(),
                 n, who, _smokeLeft);
    // the other machines hear it and count it
    if (NetGame())
        if (Magazine* token = NetToken(_netMagazine, t.smokeMagazine, _vehicle))
            GetNetworkManager().FireWeapon(_vehicle, kNetSmokeSalvo, token, nullptr);
    return true;
}

void VehicleSmoke::OnNetSmokeSalvo()
{
    const CountermeasureType& t = Type();
    if (!t.HasSmoke())
        return;
    const int n = SalvoSize(t.smoke, _smokeLeft);
    _smokeLeft -= n;
    if (n <= 0 || _pending > 0)
        return;
    _pending = n;
    _local = false; // its shots come over the network; here only the sound
    _fired = 0;
    _next = 0;
    _wait = t.smoke.reload + float(n) * t.smoke.interval;
    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "smoke: {} salvo from the network, {} grenades left", (const char*)_vehicle->GetDebugName(),
                 _smokeLeft);
}

bool VehicleSmoke::DropFlares(const char* who)
{
    const CountermeasureType& t = Type();
    if (!t.HasFlares() || !FlaresReady() || _flaresLeft <= 0 || _vehicle->IsDammageDestroyed())
        return false;
    FlareSpec f = t.flare;
    f.cartridges = _flaresLeft;
    const int n = ProgramSize(f);
    const int seed = RollSeed();
    _flaresLeft -= n;
    _flareWait = 0.6f + float(n) * t.flare.interval;
    Decoys::Mount mount;
    for (int s = 0; s < 2; s++)
    {
        mount.pos[s] = t.flarePos[s];
        mount.dir[s] = t.flareDir[s];
    }
    Decoys::Release(_vehicle, mount, n, t.flare.interval, seed);
    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "flares: {} drops a program of {} ({}), {} left", (const char*)_vehicle->GetDebugName(), n, who,
                 _flaresLeft);
    if (NetGame())
        if (Magazine* token = NetToken(_netMagazine, t.smokeMagazine, _vehicle))
            GetNetworkManager().FireWeapon(_vehicle, NetFlareIndex(seed), token, nullptr);
    return true;
}

void VehicleSmoke::OnNetFlares(int seed)
{
    const CountermeasureType& t = Type();
    if (!t.HasFlares())
        return;
    FlareSpec f = t.flare;
    f.cartridges = _flaresLeft;
    const int n = ProgramSize(f);
    _flaresLeft -= n;
    _flareWait = 0.6f + float(n) * t.flare.interval;
    if (n <= 0)
        return;
    Decoys::Mount mount;
    for (int s = 0; s < 2; s++)
    {
        mount.pos[s] = t.flarePos[s];
        mount.dir[s] = t.flareDir[s];
    }
    Decoys::Release(_vehicle, mount, n, t.flare.interval, seed);
}

void VehicleSmoke::PlayLaunch(Vector3Par wPos)
{
    if (!GSoundScene)
        return;
    Ref<MagazineType> mag = MagazineTypes.New(RStringB(Type().smokeMagazine.c_str()));
    if (!mag || mag->_modes.Size() == 0)
        return;
    const WeaponModeType* mode = mag->_modes[0];
    if (mode->_sound.name.GetLength() > 0)
    {
        IWave* wave = GSoundScene->OpenAndPlayOnce(mode->_sound.name, wPos, _vehicle->Speed(), mode->_sound.vol,
                                                   mode->_sound.freq);
        if (wave)
        {
            GSoundScene->SimulateSpeedOfSound(wave);
            GSoundScene->AddSound(wave);
        }
    }
}

void VehicleSmoke::LaunchOne(int k)
{
    const CountermeasureType& t = Type();
    const int np = std::max(1, t.nPoints);
    const int i = k % np;
    // the gun's heading, flattened: the fan opens around it
    Vector3 gun = _vehicle->NMagazineSlots() > 0 ? _vehicle->GetWeaponDirection(0) : _vehicle->Direction();
    gun[1] = 0;
    if (gun.SquareSize() < 1e-6f)
    {
        gun = _vehicle->Direction();
        gun[1] = 0;
    }
    gun.Normalize();
    const Vector3 up(0, 1, 0);
    const Vector3 left = gun.CrossProduct(up);
    const float side = t.pointPos[i].X() < 0 ? 1.0f : -1.0f; // the cluster on the left fans left
    const Launch l = SalvoGrenade(t.smoke, k, side, {gun.X(), gun.Y(), gun.Z()}, {left.X(), left.Y(), left.Z()},
                                  {0, 1, 0});
    const Vector3 wDir(l.direction.x, l.direction.y, l.direction.z);
    const Vector3 wPos = _vehicle->PositionModelToWorld(t.pointPos[i]) + wDir * 0.15f;
    PlayLaunch(wPos);
    if (!_local)
        return;
    Ref<MagazineType> mag = MagazineTypes.New(RStringB(t.smokeMagazine.c_str()));
    if (!mag || mag->_modes.Size() == 0 || !mag->_modes[0]->_ammo)
        return;
    Shot* shot = NewShot(_vehicle, mag->_modes[0]->_ammo, nullptr);
    if (!shot)
        return;
    const float v = t.smoke.speed * (1.0f + t.smoke.speedRandom * (2.0f * GRandGen.RandomValue() - 1.0f));
    shot->SetOrient(wDir, VUp);
    shot->SetSpeed(_vehicle->Speed() + wDir * v);
    shot->SetPosition(wPos);
    GLOB_WORLD->AddFastVehicle(shot);
    if (NetGame())
        GetNetworkManager().CreateVehicle(shot, VLTFast, "", -1);
    if (VehicleSmokeLogEnabled())
        LOG_INFO(World, "smoke: {} grenade {} az {:.0f} el {:.0f} at {:.1f} m/s", (const char*)_vehicle->GetDebugName(),
                 k, l.azimuthDeg, t.smoke.elevationDeg, v);
}

void VehicleSmoke::OnIncomingMissile(bool heatSeeker, bool guided)
{
    if (!_vehicle->IsLocal() || _vehicle->IsDammageDestroyed())
        return;
    AIUnit* cmd = _vehicle->CommanderUnit();
    AIUnit* pilot = _vehicle->PilotUnit();
    const bool human = (cmd && cmd->IsAnyPlayer()) || (pilot && pilot->IsAnyPlayer());
    if (human || !cmd)
        return; // a player decides for himself
    const float ability = cmd->GetAbility();
    if (heatSeeker && HasFlares() && _flaresLeft > 0 && _aiFlareIn < 0 && _aiFlareProgramsLeft <= 0)
    {
        _aiFlareIn = AiFlareReactionDelay(ability, Type().flare.aiDelayBase);
        _aiFlareProgramsLeft = 2;
        if (VehicleSmokeLogEnabled())
            LOG_INFO(World, "flares: {} (AI) sees a heat seeker coming, reacts in {:.1f} s",
                     (const char*)_vehicle->GetDebugName(), _aiFlareIn);
    }
    else if (guided && !heatSeeker && HasSmoke() && _smokeLeft > 0 && _aiSmokeIn < 0 && _aiCool <= 0)
    {
        _aiSmokeIn = AiSmokeReactionDelay(ability);
        if (VehicleSmokeLogEnabled())
            LOG_INFO(World, "smoke: {} (AI) sees a missile coming, reacts in {:.1f} s",
                     (const char*)_vehicle->GetDebugName(), _aiSmokeIn);
    }
}

void VehicleSmoke::Simulate(float deltaT)
{
    const CountermeasureType& t = Type();
    _wait = std::max(_wait - deltaT, 0.0f);
    _flareWait = std::max(_flareWait - deltaT, 0.0f);
    _aiCool = std::max(_aiCool - deltaT, 0.0f);
    if (_pending > 0)
    {
        _next -= deltaT;
        while (_pending > 0 && _next <= 0)
        {
            LaunchOne(_fired);
            _fired++;
            _pending--;
            _next += t.smoke.interval;
            if (t.smoke.interval <= 0)
                _next = 0;
        }
    }
    // the AI: only a vehicle this machine owns, with no player commanding
    if (!_vehicle->IsLocal() || _vehicle->IsDammageDestroyed())
    {
        _lastDamage = -1;
        return;
    }
    AIUnit* cmd = _vehicle->CommanderUnit();
    const bool ai = cmd && !cmd->IsAnyPlayer();
    if (_aiFlareIn >= 0)
    {
        _aiFlareIn -= deltaT;
        if (_aiFlareIn <= 0)
        {
            if (ai && DropFlares("the AI"))
                _aiFlareProgramsLeft--;
            else
                _aiFlareProgramsLeft = 0;
            _aiFlareIn = _aiFlareProgramsLeft > 0 ? 1.8f : -1.0f;
        }
    }
    if (_aiSmokeIn >= 0)
    {
        _aiSmokeIn -= deltaT;
        if (_aiSmokeIn <= 0)
        {
            _aiSmokeIn = -1;
            if (ai && SmokeReady() && FireSmoke("the AI commander: a missile on its way"))
                _aiCool = t.smoke.aiCooldown;
        }
    }
    if (!t.HasSmoke())
        return;
    // a hit the tank survives -> a screen, then back off
    const float dmg = _vehicle->GetTotalDammage();
    if (_lastDamage < 0)
        _lastDamage = dmg;
    if (ai && AiSmokeAfterHit(t.smoke, _lastDamage, dmg, _aiCool, SmokeReady(), _smokeLeft))
    {
        char why[64];
        std::snprintf(why, sizeof(why), "the AI commander: hit, damage %.2f -> %.2f", _lastDamage, dmg);
        if (FireSmoke(why))
            _aiCool = t.smoke.aiCooldown;
    }
    _lastDamage = dmg;
}

// ------------------------------------------------------------------------------------------------------- actions

void VehicleSmoke::GetActions(UIActions& actions, AIUnit* unit)
{
    if (!unit || unit->GetVehicleIn() != _vehicle || !unit->IsPlayer() || _vehicle->IsDammageDestroyed())
        return;
    if (HasSmoke() && _smokeLeft > 0 && MayFire(unit->GetPerson(), false))
        actions.Add(ATManualFire, _vehicle, 0.57f, kSmokeActionParam);
    if (HasFlares() && _flaresLeft > 0 && MayFire(unit->GetPerson(), true))
        actions.Add(ATManualFire, _vehicle, 0.56f, kFlareActionParam);
}

bool VehicleSmoke::PerformAction(const UIAction& action, AIUnit* unit)
{
    if (action.type != ATManualFire || (action.param != kSmokeActionParam && action.param != kFlareActionParam))
        return false;
    if (unit && unit->GetPerson())
    {
        const bool flares = action.param == kFlareActionParam;
        if (MayFire(unit->GetPerson(), flares))
        {
            const Person* p = unit->GetPerson();
            const char* who = p == _vehicle->Gunner() ? "the gunner" : (p == _vehicle->Driver() ? "the pilot" : "the commander");
            if (flares)
                DropFlares(who);
            else
                FireSmoke(who);
        }
    }
    return true;
}

bool VehicleSmoke::ActionName(const UIAction& action, RString& name) const
{
    if (action.type != ATManualFire)
        return false;
    char b[96];
    if (action.param == kSmokeActionParam && HasSmoke())
    {
        const int s = SalvosLeft();
        if (!SmokeReady())
            std::snprintf(b, sizeof(b), "Smoke launchers (reloading, %d salvo%s left)", s, s == 1 ? "" : "s");
        else
            std::snprintf(b, sizeof(b), "Fire smoke launchers (%d salvo%s left)", s, s == 1 ? "" : "s");
    }
    else if (action.param == kFlareActionParam && HasFlares())
    {
        std::snprintf(b, sizeof(b), "Drop flares (%d left)", _flaresLeft);
    }
    else
        return false;
    name = RString(b);
    return true;
}

// ------------------------------------------------------------------------------------------------------- the network and the AI hooks

void VehicleSmokeNetMessage(EntityAI* vehicle, int weapon)
{
    if (!IsNetCountermeasure(weapon))
        return;
    Transport* t = vehicle ? dyn_cast<Transport>(vehicle) : nullptr;
    VehicleSmoke* cm = t ? t->CountermeasureKit() : nullptr;
    if (!cm)
        return;
    if (weapon == kNetSmokeSalvo)
        cm->OnNetSmokeSalvo();
    else
        cm->OnNetFlares(NetFlareSeed(weapon));
}

void NotifyIncomingMissile(EntityAI* target, const AmmoType* ammo, EntityAI* shooter, bool alreadySent)
{
    Transport* t = target ? dyn_cast<Transport>(target) : nullptr;
    VehicleSmoke* cm = t ? t->CountermeasureKit() : nullptr;
    if (!cm || !ammo)
        return;
    const bool heat = ammo->irLock;
    const bool guided = ammo->maxControlRange > 1.0f && !ammo->laserLock;
    if (!heat && !guided)
        return;
    if (t->IsLocal())
        cm->OnIncomingMissile(heat, guided);
    else if (NetGame() && !alreadySent)
        GetNetworkManager().OnIncomingMissile(target, ammo->GetName(), shooter);
}

void NotifyIncomingMissileNamed(EntityAI* target, const RString& ammoName)
{
    Transport* t = target ? dyn_cast<Transport>(target) : nullptr;
    VehicleSmoke* cm = t ? t->CountermeasureKit() : nullptr;
    if (!cm)
        return;
    const ParamEntry* ammos = Pars.FindEntry("CfgAmmo");
    const ParamEntry* a = ammos ? ammos->FindEntry(ammoName) : nullptr;
    if (!a || !a->IsClass())
        return;
    const auto flag = [&](const char* key) {
        const ParamEntry* e = a->FindEntry(key);
        return e && !e->IsClass() && !e->IsArray() ? (float)*e : 0.0f;
    };
    const bool heat = flag("irLock") != 0.0f;
    const bool guided = flag("maxControlRange") > 1.0f && flag("laserLock") == 0.0f;
    if (heat || guided)
        cm->OnIncomingMissile(heat, guided);
}
} // namespace Poseidon
