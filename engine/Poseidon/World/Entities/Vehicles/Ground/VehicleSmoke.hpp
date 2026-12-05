// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Smoke grenade launchers and flare dispensers on a vehicle (work package 4, FABLE-AUDIT-SI-VBS1R-20261130).
//
// The design is the VBS1R fork's (TankSmoke.{hpp,cpp}, Decoys.cpp: D:\OPRef\vbs1-remastered, GPLv3, same licence); the
// code is this engine's: it hangs on Transport, so tanks, wheeled vehicles, boats and aircraft all have it, and it
// reads the vehicle's config instead of a CfgVBS1RSmoke:
//
//   vehicle class (or CfgOpSmoke >> <class>, found along the base chain):
//     opSmokeSalvos = 2;              // salvos carried; 0: no launchers. (An Arma 1/2/3 vehicle's SmokeLauncher
//                                     // weapon and the count of its SmokeLauncherMag give this: Arma1Config.cpp)
//     opSmokePoints[] = {"smoke_l", "smoke_r"};   // memory points of the launcher clusters (optional)
//     opSmokePerPoint = 3;            // grenades from each cluster in a salvo
//     opSmokeFan[] = {10, 50};        // degrees off the gun, outwards, the first and the last grenade of a cluster
//     opSmokeElevation = 22;          // degrees
//     opSmokeSpeed = 22;              // m/s off the tube (the tank's speed is added)
//     opSmokeMagazine = "SmokeShell"; // its ammo is what flies (a CfgMagazines class)
//     opSmokeReload = 3;              // s before the next salvo
//     opSmokeAiDamage = 0.03;         // the AI commander fires after a hit raising the damage by this much
//     opFlares = 60;                  // flare cartridges carried; 0: no dispenser (an Arma CMFlareLauncher gives it)
//     opFlarePerProgram = 6;  opFlareInterval = 0.22;
//
// Without memory points the clusters sit on either side of the model's top, over its middle (a stock tank's turret).
// The stock tanks and helicopters of the 2001 game get defaults below (CfgOpSmoke overrides them, opSmokeSalvos = 0 /
// opFlares = 0 takes them away). POSEIDON_VEHICLE_SMOKE=0 switches the whole thing off.
//
// Network: the crewman's machine throws the grenades (they are network shots) and sends one FireWeapon message with
// the reserved weapon index Countermeasures::kNetSmokeSalvo; every other machine plays the launch and counts the
// salvo. A flare program (count, interval, a seed) is one message too (kNetFlareBase - seed): every machine flies the
// same flares from the seed, and the machine simulating a missile decides whether a flare takes its seeker
// (Decoys.cpp). Nothing here is a new message type.

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Core/Types.hpp>
#include <Poseidon/AI/EntityAIType.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/World/Entities/Weapons/Countermeasures.hpp>

#include <memory>
#include <string>

// (UIAction and UIActions live in the global namespace)
class UIAction;
class UIActions;

namespace Poseidon
{
class Transport;
class AIUnit;
class LODShape;
class Person;
class AmmoType;
class EntityAI;

//! What a vehicle class declares (TransportType::_countermeasures); loaded once with the class.
class CountermeasureType
{
  public:
    Countermeasures::SmokeSpec smoke;
    int smokeSalvos = 0;
    std::string smokeMagazine = "SmokeShell";
    int nPoints = 0;
    std::string pointName[4];
    bool pointFound[4] = {};
    Vector3 pointPos[4];
    Countermeasures::FlareSpec flare;
    bool flareMemory = false;   // the model has flare_l / flare_r memory points
    Vector3 flarePos[2];        // model space: [0] left, [1] right
    Vector3 flareDir[2];        // the way the cartridge is thrown

    bool HasSmoke() const { return smokeSalvos > 0; }
    bool HasFlares() const { return flare.cartridges > 0; }
    bool Any() const { return HasSmoke() || HasFlares(); }

    void Load(const ParamEntry& vehiclePar);
    void InitShape(LODShape* shape);
};

//! Whether the vehicle countermeasures are enabled (POSEIDON_VEHICLE_SMOKE=0 turns them off).
bool VehicleSmokeEnabled();
//! POSEIDON_VEHICLE_SMOKE_LOG=1: salvos, programs, the AI's reasons
bool VehicleSmokeLogEnabled();

//! One vehicle's launchers and dispenser: what is left, a salvo or a program in progress, the AI.
class VehicleSmoke
{
  public:
    explicit VehicleSmoke(Transport* vehicle);
    ~VehicleSmoke();

    const CountermeasureType& Type() const;
    bool HasSmoke() const { return Type().HasSmoke(); }
    bool HasFlares() const { return Type().HasFlares(); }
    int SmokeLeft() const { return _smokeLeft; }
    int SalvosLeft() const { return Countermeasures::SalvosLeft(Type().smoke, _smokeLeft); }
    int FlaresLeft() const { return _flaresLeft; }
    int ProgramsLeft() const;
    bool SmokeReady() const { return _pending <= 0 && _wait <= 0; }
    bool FlaresReady() const { return _flareWait <= 0; }

    //! fire a salvo from this machine (the crewman's); false: none left, not ready, dead
    bool FireSmoke(const char* who);
    //! drop a flare program from this machine; false: none left, not ready, dead
    bool DropFlares(const char* who);
    //! the other machines (FireWeapon message): count it, play it
    void OnNetSmokeSalvo();
    void OnNetFlares(int seed);
    //! the AI's reaction to a missile launched at this vehicle (from FireMissile and the IncomingMissile message):
    //! a heat seeker -> flares, a guided anti-tank missile -> a screen. Local, AI-commanded vehicles only.
    void OnIncomingMissile(bool heatSeeker, bool guided);
    //! setVehicleAmmo: refill to `fraction` of the full load
    void Rearm(float fraction);

    void Simulate(float deltaT);

    void GetActions(UIActions& actions, AIUnit* unit);
    bool PerformAction(const UIAction& action, AIUnit* unit);
    bool ActionName(const UIAction& action, RString& name) const;

  private:
    bool MayFire(const Person* p, bool flares) const;
    void LaunchOne(int k);
    void PlayLaunch(Vector3Par wPos);
    int RollSeed() const;

    Transport* _vehicle;
    int _smokeLeft = 0;
    int _flaresLeft = 0;
    int _pending = 0;        // grenades of the salvo still to go
    bool _local = false;     // the salvo was fired here (shots are made here); else only its sound
    int _fired = 0;
    float _next = 0;
    float _wait = 0;         // s until the next salvo may go
    float _flareWait = 0;
    float _aiCool = 0;
    float _lastDamage = -1;
    // the AI's pending reactions: seconds until it acts, <0 none
    float _aiSmokeIn = -1;
    float _aiFlareIn = -1;
    int _aiFlareProgramsLeft = 0;
    Ref<Magazine> _netMagazine; // identity the FireWeapon message needs (the receiver does not look at it)
};

//! the FireWeapon message from another machine carried a reserved index (Countermeasures::IsNetCountermeasure)
void VehicleSmokeNetMessage(EntityAI* vehicle, int weapon);
//! a missile of `ammo` was launched at `target` (EntityAI::FireMissile, on the shooter's machine): the target's
//! owner is told (the IncomingMissile message, unless `alreadySent`) and its AI reacts
void NotifyIncomingMissile(EntityAI* target, const AmmoType* ammo, EntityAI* shooter, bool alreadySent);
//! the IncomingMissile message arrived (any machine): the target's AI reacts if this machine owns it
void NotifyIncomingMissileNamed(EntityAI* target, const RString& ammoName);
} // namespace Poseidon
