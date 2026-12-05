
#include <unordered_map>
#include <Poseidon/Game/Scripting/ScriptGame.hpp>
#include <algorithm>
#include <Poseidon/Core/Config/EngineConfig.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Core/Config/UserConfig.hpp>
#include <Poseidon/Core/Version.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/World/Detection/Detector.hpp>
#include <Poseidon/World/Scene/ObjectClasses.hpp>
#include <Poseidon/World/Scene/Fireplace.hpp>

#include <Poseidon/Game/Commands/GameStateExt.hpp>

#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/AI/AIRadio.hpp>
#include <Poseidon/UI/Map/UIMap.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Car.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>
#include <Poseidon/World/Entities/Vehicles/House.hpp>
#include <Poseidon/Audio/DynSound.hpp>
#include <Poseidon/World/Scene/Camera/CameraHold.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Core/resincl.hpp>

#include <Poseidon/Game/Chat.hpp>
#include <Poseidon/UI/Locale/StringtableExt.hpp>

#include <Poseidon/Game/UiActions.hpp>

#include <ctype.h>
#include <cmath>
#include <time.h>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Containers/Array.hpp>
#include <Poseidon/Foundation/Containers/BankArray.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <set>
#include <string>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>
#include <Poseidon/Foundation/platform.hpp>

using namespace Poseidon;
namespace Poseidon
{
} // namespace Poseidon

#ifdef _WIN32
#include <io.h>
#endif

#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/IO/PreprocC/Preproc.h>

#include <Poseidon/Foundation/Platform/VersionNo.h>

namespace
{
// The engine's muzzle name for the one a script names. An Arma 1/2 script says "M4AIM"
// for the weapon the import generated as A1x_M4AIM (Arma1Compat::ScriptWeaponMatches);
// identity without --arma1/--arma2 or when the unit has no such muzzle.
RString EngineMuzzleName(const EntityAI* ai, const RString& scriptName)
{
    if (!ai || !Poseidon::Arma1Compat::Active())
        return scriptName;
    for (int i = 0; i < ai->NMagazineSlots(); i++)
    {
        const MuzzleType* muzzle = ai->GetMagazineSlot(i)._muzzle;
        if (muzzle && Poseidon::Arma1Compat::ScriptWeaponMatches(muzzle->GetName(), scriptName))
            return muzzle->GetName();
    }
    // Arma 3: a muzzle of an Arma 3 weapon by its Arma 3 name (the Katiba GL's "EGLM" is the
    // carrier's GP25Muzzle, the MX 3GL's "GL_3GL_F" its M203Muzzle)
    for (int i = 0; i < ai->NMagazineSlots(); i++)
    {
        const WeaponType* weapon = ai->GetMagazineSlot(i)._weapon;
        if (!weapon)
            continue;
        const int index = Poseidon::Arma1Compat::Arma3MuzzleIndex(weapon->GetName(), scriptName);
        if (index >= 0 && index < weapon->_muzzles.Size() && weapon->_muzzles[index])
            return weapon->_muzzles[index]->GetName();
    }
    // Arma names the Throw/Put muzzles after their magazine plus "Muzzle" (HandGrenadeMuzzle,
    // SmokeShellRedMuzzle, PipeBombMuzzle). The CWA muzzle is the one named like the
    // magazine, else the one that takes the CWA magazine the Arma one resolves to.
    const int n = scriptName.GetLength();
    if (n > 6 && _stricmp(scriptName.Data() + n - 6, "Muzzle") == 0)
    {
        const RString base(scriptName.Data(), n - 6);
        const RString resolved = Poseidon::Arma1Compat::ResolveMagazineClass(base);
        const MagazineType* type = nullptr;
        Ref<MagazineType> typeRef;
        if ((Pars >> "CfgWeapons").FindEntry(resolved))
        {
            typeRef = MagazineTypes.New(resolved);
            type = typeRef;
        }
        for (int i = 0; i < ai->NMagazineSlots(); i++)
        {
            const MuzzleType* muzzle = ai->GetMagazineSlot(i)._muzzle;
            if (muzzle && (_stricmp(muzzle->GetName(), base) == 0 || _stricmp(muzzle->GetName(), resolved) == 0))
                return muzzle->GetName();
        }
        if (type)
            for (int i = 0; i < ai->NMagazineSlots(); i++)
            {
                const MuzzleType* muzzle = ai->GetMagazineSlot(i)._muzzle;
                if (muzzle && muzzle->CanUse(type))
                    return muzzle->GetName();
            }
    }
    // Arma 3 names a weapon's own muzzle after the weapon ("arifle_MX_GL_F" beside its "GL_3GL_F"):
    // a weapon of the unit's, by that name, stands for its first muzzle.
    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (weapon && weapon->_muzzles.Size() > 0 && weapon->_muzzles[0] &&
            Poseidon::Arma1Compat::ScriptWeaponMatches(weapon->GetName(), scriptName))
            return weapon->_muzzles[0]->GetName();
    }
    // Nothing matched: say once per name which muzzles the unit has, so a script's
    // weapon name the mapping misses shows up in the log instead of silently doing nothing.
    static std::set<std::string> reported;
    if (reported.insert(std::string(scriptName.Data())).second)
    {
        std::string muzzles;
        for (int i = 0; i < ai->NMagazineSlots(); i++)
            if (const MuzzleType* muzzle = ai->GetMagazineSlot(i)._muzzle)
                if (muzzles.find(std::string(muzzle->GetName()) + ",") == std::string::npos)
                    muzzles += std::string(muzzle->GetName()) + ",";
        LOG_WARN(Mission, "{}: no muzzle '{}' on '{}' (muzzles: {})", Poseidon::Arma1Compat::Label(), scriptName.Data(),
                 ai->GetType() ? (const char*)ai->GetType()->GetName() : "", muzzles);
    }
    return scriptName;
}

// The same for a weapon the unit carries.
RString EngineWeaponName(const EntityAI* ai, const RString& scriptName)
{
    if (!ai || !Poseidon::Arma1Compat::Active())
        return scriptName;
    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (weapon && Poseidon::Arma1Compat::ScriptWeaponMatches(weapon->GetName(), scriptName))
            return weapon->GetName();
    }
    return scriptName;
}
} // namespace

#include <Poseidon/Game/Commands/GameStateExtCommon.hpp>

GameValue ObjNull(const GameState* state)
{
    return OBJECT_NULL;
}

GameValue GrpNull(const GameState* state)
{
    return GROUP_NULL;
}

GameValue ObjIsNull(const GameState* state, GameValuePar oper1)
{
    if (oper1.GetType() == GameObject)
    {
        Object* obj = static_cast<GameDataObject*>(oper1.GetData())->GetObject();
        return !obj;
    }
    else
    {
        return true;
    }
}

GameValue GrpIsNull(const GameState* state, GameValuePar oper1)
{
    if (oper1.GetType() == GameGroup)
    {
        AIGroup* grp = static_cast<GameDataGroup*>(oper1.GetData())->GetGroup();
        return !grp;
    }
    else
    {
        return true;
    }
}

GameValue ObjAlive(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    return (!obj->IsDammageDestroyed());
}

// Arma 3: a game logic (side logic) is no soldier and is never "unable" to move or stand. Spawn
// AI's garbage collector kills every unit of allGroups that cannot (`setDamage 1`): answering
// false for logics killed every module and BIS_functions_mainscope ten seconds into a mission.
bool ArmaIsGameLogic(const Object* obj)
{
    const Entity* entity = obj ? dyn_cast<Entity>(const_cast<Object*>(obj)) : nullptr;
    return entity && ScriptDialectGame() >= 3 && entity->GetTargetSide() == TLogic &&
           !obj->IsDammageDestroyed();
}

GameValue ObjCanMove(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    if (ArmaIsGameLogic(obj))
    {
        return true;
    }
    if (obj->IsDammageDestroyed())
    {
        return false;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return false;
    }
    return ai->IsAbleToMove();
}

GameValue ObjCanFire(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    if (obj->IsDammageDestroyed())
    {
        return false;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return false;
    }
    return ai->IsAbleToFire();
}

GameValue ObjIsLocal(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    return obj->IsLocal();
}

GameValue ObjFlee(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    if (obj->IsDammageDestroyed())
    {
        return false;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return false;
    }
    AIGroup* grp = ai->GetGroup();
    if (!grp)
    {
        return false;
    }
    return grp->GetFlee();
}

GameValue ObjSetFuel(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }
    float maxFuel = ai->GetType()->GetFuelCapacity();
    float ammount = oper2;
    ai->Refuel(ammount * maxFuel - ai->GetFuel());
    return NOTHING;
}

GameValue ObjFuel(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return 0.0f;
    }
    if (obj->IsDammageDestroyed())
    {
        return 0.0f;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return 0.0f;
    }
    float maxFuel = ai->GetType()->GetFuelCapacity();
    float fuel = maxFuel <= 0 ? 1 : ai->GetFuel() / maxFuel;
    return fuel;
}

GameValue ObjSetFuelCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }
    float max = veh->GetType()->GetMaxFuelCargo();
    float current = veh->GetFuelCargo();
    float ammount = oper2;
    veh->LoadFuelCargo(ammount * max - current);
    return NOTHING;
}

GameValue ObjSetRepairCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }
    float max = veh->GetType()->GetMaxRepairCargo();
    float current = veh->GetRepairCargo();
    float ammount = oper2;
    veh->LoadRepairCargo(ammount * max - current);
    return NOTHING;
}

GameValue ObjSetAmmoCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }
    float max = veh->GetType()->GetMaxAmmoCargo();
    float current = veh->GetAmmoCargo();
    float ammount = oper2;
    veh->LoadAmmoCargo(ammount * max - current);
    return NOTHING;
}

GameValue ObjSetVehicleAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* vehicle = dyn_cast<EntityAI>(GetObject(oper1));
    float fraction = oper2;
    if (!vehicle || !vehicle->IsLocal() || vehicle->IsDammageDestroyed() || !std::isfinite(fraction))
        return NOTHING;
    saturate(fraction, 0.0f, 1.0f);
    // Refill existing magazines in place, including the one currently firing.
    // Replacing inventory from a Fired handler would invalidate the active slot.
    for (int i = 0; i < vehicle->NMagazines(); ++i)
    {
        Magazine* magazine = vehicle->GetMagazine(i);
        if (magazine && magazine->_type)
            magazine->_ammo = int(magazine->_type->_maxAmmo * fraction);
    }
    // WP4: the smoke launchers and the flare dispenser are part of the load
    if (Transport* transport = dyn_cast<Transport>(vehicle))
        if (VehicleSmoke* kit = transport->CountermeasureKit())
            kit->Rearm(fraction);
    return NOTHING;
}

GameValue ObjSetInfantryAmmoCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    return NOTHING;
}

GameValue ObjClearWeaponCargo(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }
    veh->ClearWeaponCargo();
    return NOTHING;
}

GameValue ObjClearMagazineCargo(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }
    veh->ClearMagazineCargo();
    return NOTHING;
}

GameValue ObjAddWeaponCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (array.Size() != 2)
    {
        return NOTHING;
    }
    if (array[0].GetType() != GameString || array[1].GetType() != GameScalar)
    {
        return NOTHING;
    }

    // Cargo of an Arma 1 mission names Arma 1 weapons: map them like addWeapon does, and skip a class
    // the config does not define -- constructing a type for it latches a config error that fails the
    // whole mission start (Arma 1's M02MinerConvoy fills its truck this way).
    RString name = Poseidon::Arma1Compat::ResolveWeaponClass(RString(array[0])); // identity unless --arma1
    if (const ParamEntry* weapons = Pars.FindEntry("CfgWeapons"); !weapons || !weapons->FindEntry(name))
    {
        return NOTHING;
    }
    Ref<WeaponType> weapon = WeaponTypes.New(name);
    if (!weapon)
    {
        return NOTHING;
    }
    int count = toInt((float)array[1]);
    veh->AddWeaponCargo(weapon, count, true);

    return NOTHING;
}

GameValue ObjAddMagazineCargo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    VehicleSupply* veh = dyn_cast<VehicleSupply>(obj);
    if (!veh)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (array.Size() != 2)
    {
        return NOTHING;
    }
    if (array[0].GetType() != GameString || array[1].GetType() != GameScalar)
    {
        return NOTHING;
    }

    RString name = Poseidon::Arma1Compat::ResolveMagazineClass(RString(array[0])); // as addWeaponCargo above
    if (const ParamEntry* weapons = Pars.FindEntry("CfgWeapons"); !weapons || !weapons->FindEntry(name))
    {
        return NOTHING;
    }
    Ref<MagazineType> magazine = MagazineTypes.New(name);
    if (!magazine)
    {
        return NOTHING;
    }
    int count = toInt((float)array[1]);
    veh->AddMagazineCargo(magazine, count, true);
    return NOTHING;
}

namespace
{
// [[names], [counts]] of a crate's or vehicle's cargo, one name per kind.
GameValue CargoList(const GameState* state, const AutoArray<RString>& names)
{
    GameValue kinds = state->CreateGameValue(GameArray);
    GameValue counts = state->CreateGameValue(GameArray);
    GameArrayType& k = kinds;
    GameArrayType& c = counts;
    for (int i = 0; i < names.Size(); i++)
    {
        int found = -1;
        for (int j = 0; j < k.Size(); j++)
        {
            const RString kind = k[j];
            if (stricmp(kind, names[i]) == 0)
                found = j;
        }
        if (found < 0)
        {
            k.Add(GameValue(names[i]));
            c.Add(GameValue(1.0f));
        }
        else
        {
            const float n = c[found];
            c[found] = GameValue(n + 1.0f);
        }
    }
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;
    array.Add(kinds);
    array.Add(counts);
    return value;
}
} // namespace

// Arma 1: reload unit -- loads every weapon of the unit that has no magazine in it.
GameValue A1Reload(const GameState* state, GameValuePar oper1)
{
    if (EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1)))
    {
        ai->AutoReloadAll();
    }
    return NOTHING;
}

// Arma 1: getWeaponCargo box -> [["M16A2", "M136"], [10, 4]] (Arma names of the weapons).
GameValue A1GetWeaponCargo(const GameState* state, GameValuePar oper1)
{
    AutoArray<RString> names;
    if (const VehicleSupply* veh = dyn_cast<VehicleSupply>(GetObject(oper1)))
        for (int i = 0; i < veh->GetWeaponCargoSize(); i++)
            if (const WeaponType* weapon = veh->GetWeaponCargo(i))
                names.Add(Poseidon::Arma1Compat::ScriptClassName(weapon->GetName()));
    return CargoList(state, names);
}

// Arma 1: getMagazineCargo box -> [["M16", "HandGrenade"], [40, 12]].
GameValue A1GetMagazineCargo(const GameState* state, GameValuePar oper1)
{
    AutoArray<RString> names;
    if (const VehicleSupply* veh = dyn_cast<VehicleSupply>(GetObject(oper1)))
        for (int i = 0; i < veh->GetMagazineCargoSize(); i++)
            if (const Magazine* magazine = veh->GetMagazineCargo(i); magazine && magazine->_type)
                names.Add(RString(magazine->_type->GetName()));
    return CargoList(state, names);
}

GameValue ObjSelectWeapon(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    EntityAI* veh = dyn_cast<EntityAI>(obj);
    if (!veh)
    {
        return NOTHING;
    }

    RString name = EngineMuzzleName(veh, oper2);
    for (int i = 0; i < veh->NMagazineSlots(); i++)
    {
        const MuzzleType* muzzle = veh->GetMagazineSlot(i)._muzzle;
        if (muzzle && stricmp(muzzle->GetName(), name) == 0)
        {
            veh->SelectWeapon(i);
            return NOTHING;
        }
    }
    return NOTHING;
}

GameValue ObjExperience(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return 0.0f;
    }
    if (obj->IsDammageDestroyed())
    {
        return 0.0f;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return 0.0f;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return 0.0f;
    }
    return unit->GetPerson()->GetExperience();
}

GameValue ObjGetSkill(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return 0.0f;
    }
    if (obj->IsDammageDestroyed())
    {
        return 0.0f;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return 0.0f;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return 0.0f;
    }
    return unit->GetAbility();
}

static bool A3IsBinocularClass(const RString& name);

GameValue ObjGetPrimaryWeapon(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return "";
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return "";
    }

    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (!weapon)
        {
            continue;
        }
        if ((weapon->_weaponType & MaskSlotPrimary) != 0)
        {
            return Poseidon::Arma1Compat::ScriptClassName(weapon->GetName());
        }
    }

    return "";
}

GameValue ObjGetSecondaryWeapon(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return "";
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return "";
    }

    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (!weapon)
        {
            continue;
        }
        if ((weapon->_weaponType & MaskSlotSecondary) != 0 && (weapon->_weaponType & MaskSlotPrimary) == 0)
        {
            const RString name = Poseidon::Arma1Compat::ScriptClassName(weapon->GetName());
            // Arma 3's laser designator rides a carrier with the secondary bit; it is binoculars there
            // (tests_arsenal_87504ff: secondaryWeapon answered "LaserDesignator")
            if (Poseidon::Arma1Compat::Generation() >= 3 && A3IsBinocularClass(name))
                continue;
            return name;
        }
    }

    return "";
}

GameValue ObjGetAllWeapons(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (!weapon)
        {
            continue;
        }
        if (weapon->_weaponType == 0)
        {
            continue;
        }
        array.Add(Poseidon::Arma1Compat::ScriptClassName(weapon->GetName()));
    }

    return value;
}

GameValue ObjGetAllMagazines(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    // Arma 1/2 units: the Arma names of their magazines (identity otherwise).
    const RString unitClass = ai->GetType() ? RString(ai->GetType()->GetName()) : RString();
    for (int i = 0; i < ai->NMagazines(); i++)
    {
        const Magazine* magazine = ai->GetMagazine(i);
        if (!magazine)
        {
            continue;
        }
        const MagazineType* type = magazine->_type;
        if (type)
        {
            array.Add(Poseidon::Arma1Compat::ScriptMagazineName(unitClass, type->GetName()));
        }
    }

    return value;
}

GameValue GetObject(const GameState* state, GameValuePar oper1)
{
    int id = toInt((float)oper1);
    Object* obj = GLandscape->ResolveObject(id);
    if (!obj)
    {
        return GameValueExt((Object*)nullptr);
    }
    if (obj->GetType() != Primary && obj->GetType() != Network)
    {
        return GameValueExt((Object*)nullptr);
    }
    return GameValueExt(obj);
}

GameValue ObjSetCaptive(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return NOTHING;
    }
    unit->SetCaptive(oper2);
    return NOTHING;
}

GameValue ObjCaptive(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    if (obj->IsDammageDestroyed())
    {
        return false;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return false;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return false;
    }
    return unit->GetCaptive();
}

GameValue ObjAddExperience(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return NOTHING;
    }
    float exp = oper2;
    unit->GetPerson()->GetInfo()._experience += exp;
    return NOTHING;
}

GameValue ObjSetSkill(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    if (obj->IsDammageDestroyed())
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return NOTHING;
    }
    float skill = oper2;
    saturate(skill, 0, 1);
    unit->SetAbility(skill);
    return NOTHING;
}

GameValue ObjAddScore(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return NOTHING;
    }
    int score = toInt((float)oper2);
    TargetSide playerSide = TSideUnknown;
    AIGroup* grp = unit->GetGroup();
    if (grp)
    {
        AICenter* center = grp->GetCenter();
        if (center)
        {
            playerSide = center->GetSide();
        }
    }
    GStats._mission.AddMPScore(unit->GetPerson()->GetInfo()._name, playerSide, score);
    return NOTHING;
}

GameValue ObjGetScore(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return 0.0f;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return 0.0f;
    }
    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return 0.0f;
    }
    RString name = unit->GetPerson()->GetInfo()._name;
    for (int i = 0; i < GStats._mission._tableMP.Size(); i++)
    {
        const AIStatsMPRow& row = GStats._mission._tableMP[i];
        if (stricmp(name, row.player) == 0)
        {
            return (float)row.killsTotal;
        }
    }
    return 0.0f;
}

GameValue ObjSomeAmmo(const GameState* state, GameValuePar oper1)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return false;
    }
    if (obj->IsDammageDestroyed())
    {
        return false;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return false;
    }
    for (int i = 0; i < ai->NMagazines(); i++)
    {
        Magazine* magazine = ai->GetMagazine(i);
        if (!magazine)
        {
            continue;
        }
        if (magazine->_ammo > 0)
        {
            return true;
        }
    }
    return false;
}

GameValue ObjDistance(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj1 = GetObject(oper1);
    Object* obj2 = GetObject(oper2);
    if (!obj1 || !obj2)
    {
        return 1e10f;
    }

    Vector3 pos1 = obj1->WorldPosition();
    Vector3 pos2 = obj2->WorldPosition();

    return pos1.Distance(pos2);
}

GameValue ObjListIn(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj1 = GetObject(oper1);
    if (!obj1)
    {
        return value;
    }

    Transport* trans = dyn_cast<Transport>(obj1);
    if (!trans)
    {
        array.Add(GameValueExt(obj1));
        return value;
    }
// add crew and cargo
#define ADD_MAN(man)                      \
    {                                     \
        Object* obj = man;                \
        if (obj)                          \
            array.Add(GameValueExt(obj)); \
    }
    ADD_MAN(trans->Driver());
    ADD_MAN(trans->Commander());
    ADD_MAN(trans->Gunner());
    const ManCargo& cargo = trans->GetManCargo();
    for (int i = 0; i < cargo.Size(); i++)
        ADD_MAN(cargo[i]);
#undef ADD_MAN

    return value;
}

GameValue ObjIn(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj1 = GetObject(oper1);
    Object* obj2 = GetObject(oper2);
    if (!obj1 || !obj2)
    {
        return false;
    }

    EntityAI* ai = dyn_cast<EntityAI>(obj1);
    EntityAI* trans = dyn_cast<EntityAI>(obj2);
    if (!ai || !trans)
    {
        return false;
    }

    AIUnit* unit = ai->CommanderUnit();
    if (!unit)
    {
        return false; // unit is dead - cannot be in
    }

    return (unit->GetVehicle() == trans);
}

GameValue ObjAmmo(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return 0.0f;
    }
    GameStringType weapon = EngineMuzzleName(ai, oper2);
    for (int i = 0; i < ai->NMagazineSlots(); i++)
    {
        const MagazineSlot& slot = ai->GetMagazineSlot(i);
        if (!slot._magazine)
        {
            continue;
        }
        if (strcmpi(slot._muzzle->GetName(), weapon) != 0)
        {
            continue;
        }
        return float(slot._magazine->_ammo);
    }
    // Arma 3: a vehicle runs on the CWA vehicle it stands in for, with that vehicle's
    // weapons, while the mission asks after its own ("missiles_DAGR", "LMG_Minigun").
    // Count the rounds of the CWA weapons that fire the same kind of shot -- the Arma
    // weapon's first magazine's ammo simulation -- so a mission that divides by them
    // (the helicopter showcase's ammo monitor) is not dividing by zero.
    if (Poseidon::Arma1Compat::Active() && ScriptDialectGame() >= 3 && !dyn_cast<Man>(ai))
    {
        const ParamEntry* armaWeapon = Poseidon::Arma1Compat::FindConfigClass("CfgWeapons", RString(oper2));
        const ParamEntry* mags = armaWeapon ? armaWeapon->FindEntry("magazines") : nullptr;
        const ParamEntry* mag = mags && mags->IsArray() && mags->GetSize() > 0
                                    ? Poseidon::Arma1Compat::FindConfigClass("CfgMagazines", (RStringB)(*mags)[0])
                                    : nullptr;
        const ParamEntry* ammoName = mag ? mag->FindEntry("ammo") : nullptr;
        const ParamEntry* ammo = ammoName && !ammoName->IsClass() && !ammoName->IsArray()
                                     ? Poseidon::Arma1Compat::FindConfigClass("CfgAmmo", (RStringB)*ammoName)
                                     : nullptr;
        const ParamEntry* sim = ammo ? ammo->FindEntry("simulation") : nullptr;
        if (sim && !sim->IsClass() && !sim->IsArray())
        {
            const RStringB simulation = *sim;
            // Arma's shotSubmunitions and shotCM have no CWA kind; rockets and missiles are one
            const AmmoSimulation kind = !strcmpi(simulation, "shotBullet") || !strcmpi(simulation, "shotSpread")
                                            ? AmmoShotBullet
                                        : !strcmpi(simulation, "shotShell") ? AmmoShotShell
                                        : !strcmpi(simulation, "shotMissile") || !strcmpi(simulation, "shotRocket")
                                            ? AmmoShotMissile
                                            : AmmoNone;
            float total = 0.0f;
            for (int i = 0; kind != AmmoNone && i < ai->NMagazineSlots(); i++)
            {
                const MagazineSlot& slot = ai->GetMagazineSlot(i);
                const Magazine* magazine = slot._magazine;
                if (!magazine || !magazine->_type || magazine->_type->_modes.Size() <= 0)
                    continue;
                const AmmoType* cwaAmmo = magazine->_type->_modes[0]->_ammo;
                if (!cwaAmmo)
                    continue;
                AmmoSimulation cwaKind = cwaAmmo->_simulation;
                if (cwaKind == AmmoShotRocket)
                    cwaKind = AmmoShotMissile;
                // a magazine shared by two muzzles is counted once
                bool seen = false;
                for (int j = 0; j < i && !seen; j++)
                    seen = ai->GetMagazineSlot(j)._magazine == magazine;
                if (cwaKind == kind && !seen)
                    total += float(magazine->_ammo);
            }
            return total;
        }
    }
    return 0.0f;
}

GameValue ObjMagazinesArray(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    for (int i = 0; i < ai->NMagazines(); i++)
    {
        const Magazine* magazine = ai->GetMagazine(i);
        if (!magazine)
        {
            continue;
        }
        const MagazineType* type = magazine->_type;
        if (type)
        {
            array.Add(type->GetName());
            array.Add(float(magazine->_ammo));
        }
    }

    return value;
}

// weaponState unit (Arma 3): [weapon, muzzle, fire mode, magazine, ammo, round reload, magazine reload] of the
// selected weapon, from its magazine slot; a unit without one answers the empty state.
GameValue A3WeaponState(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& a = value;
    RString weapon, muzzle, mode, magazine;
    float ammo = 0.0f, roundReload = 0.0f, magazineReload = 0.0f;
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    const int selected = ai ? ai->SelectedWeapon() : -1;
    if (ai && selected >= 0 && selected < ai->NMagazineSlots())
    {
        const MagazineSlot& slot = ai->GetMagazineSlot(selected);
        if (slot._weapon)
            weapon = Poseidon::Arma1Compat::ScriptClassName(slot._weapon->GetName());
        if (slot._muzzle)
        {
            muzzle = slot._weapon && strcmpi(slot._muzzle->GetName(), slot._weapon->GetName()) == 0
                         ? weapon
                         : Poseidon::Arma1Compat::ScriptClassName(slot._muzzle->GetName());
            // an Arma weapon fired through a CWA carrier names the carrier's muzzle ("M16Muzzle"); Arma 3 names
            // its primary muzzle ("this") after the weapon, and any other muzzle by its muzzles[] entry
            if (const ParamEntry* armaWeapon = Poseidon::Arma1Compat::FindConfigClass("CfgWeapons", weapon))
            {
                bool listed = false;
                if (const ParamEntry* muzzles = armaWeapon->FindEntry("muzzles"); muzzles && muzzles->IsArray())
                    for (int i = 0; i < muzzles->GetSize() && !listed; i++)
                    {
                        const RStringB m = (*muzzles)[i];
                        listed = strcmpi(m, "this") != 0 && strcmpi(m, muzzle) == 0;
                    }
                if (!listed)
                    muzzle = weapon;
            }
        }
        if (const Magazine* mag = slot._magazine)
        {
            const RString unitClass = ai->GetType() ? RString(ai->GetType()->GetName()) : RString();
            magazine = Poseidon::Arma1Compat::ScriptMagazineName(unitClass, mag->_type->GetName());
            ammo = static_cast<float>(mag->_ammo);
            roundReload = std::clamp(mag->_reload, 0.0f, 1.0f);
            magazineReload = std::clamp(mag->_reloadMagazine, 0.0f, 1.0f);
            if (const WeaponModeType* m = SlotMode(mag->_type, slot._muzzle, slot._mode))
                mode = m->GetName();
        }
    }
    a.Add(GameValue(weapon));
    a.Add(GameValue(muzzle));
    a.Add(GameValue(mode));
    a.Add(GameValue(magazine));
    a.Add(GameValue(ammo));
    a.Add(GameValue(roundReload));
    a.Add(GameValue(magazineReload));
    return value;
}

// weaponState [vehicle, turret path, muzzle]: the vehicle's selected weapon (one gunner position here, so the
// turret path and the muzzle are not told apart)
GameValue A3WeaponStateArray(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 1 || a[0].GetType() != GameObject)
    {
        GameValue empty = state->CreateGameValue(GameArray);
        GameArrayType& e = empty;
        for (int i = 0; i < 4; i++)
            e.Add(GameValue(RString("")));
        e.Add(GameValue(0.0f));
        return empty;
    }
    return A3WeaponState(state, a[0]);
}

// isDamageAllowed object (Arma 3): what allowDamage left
GameValue A3IsDamageAllowed(const GameState*, GameValuePar oper1)
{
    const EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    return GameValue(ai ? ai->GetAllowDammage() : true);
}

GameValue A3GetUnitLoadout(const GameState* state, GameValuePar unit, GameValuePar magazines); // GameStateExtA3.cpp

GameValue ObjUnitLoadout(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& loadout = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    GameValue weapons = state->CreateGameValue(GameArray);
    GameArrayType& weaponArray = weapons;
    for (int i = 0; i < ai->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = ai->GetWeaponSystem(i);
        if (!weapon || weapon->_weaponType == 0)
        {
            continue;
        }
        // Arma 1/2 units report their Arma names, as `weapons` does (identity otherwise).
        weaponArray.Add(Poseidon::Arma1Compat::ScriptClassName(weapon->GetName()));
    }

    GameValue magazines = state->CreateGameValue(GameArray);
    GameArrayType& magazineArray = magazines;
    const RString unitClass = ai->GetType() ? RString(ai->GetType()->GetName()) : RString();
    for (int i = 0; i < ai->NMagazines(); i++)
    {
        const Magazine* magazine = ai->GetMagazine(i);
        if (!magazine || !magazine->_type)
        {
            continue;
        }
        magazineArray.Add(Poseidon::Arma1Compat::ScriptMagazineName(unitClass, magazine->_type->GetName()));
        magazineArray.Add(static_cast<float>(magazine->_ammo));
    }

    RString selectedWeapon;
    const int selected = ai->SelectedWeapon();
    if (selected >= 0 && selected < ai->NMagazineSlots())
    {
        const MuzzleType* muzzle = ai->GetMagazineSlot(selected)._muzzle;
        if (muzzle)
        {
            selectedWeapon = muzzle->GetName();
        }
    }

    if (ScriptDialectGame() >= 3)
    {
        // Arma 3's ten-slot form, with each magazine as [class, ammo]
        GameValue pairs = state->CreateGameValue(GameArray);
        GameArrayType& pairArray = pairs;
        for (int i = 0; i + 1 < magazineArray.Size(); i += 2)
        {
            GameValue pair = state->CreateGameValue(GameArray);
            GameArrayType& p = pair;
            p.Add(magazineArray[i]);
            p.Add(magazineArray[i + 1]);
            pairArray.Add(pair);
        }
        return A3GetUnitLoadout(state, oper1, pairs);
    }

    loadout.Add(weapons);
    loadout.Add(magazines);
    loadout.Add(selectedWeapon);
    return value;
}

GameValue A3SetUnitLoadout(const GameState* state, GameValuePar oper1, GameValuePar oper2); // GameStateExtA3.cpp

GameValue ObjSetUnitLoadout(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }

    const GameArrayType& loadout = oper2;
    if (loadout.Size() >= 6 && ScriptDialectGame() >= 3)
        return A3SetUnitLoadout(state, oper1, oper2); // Arma 3's [primary, secondary, handgun, uniform, ...]
    if (loadout.Size() < 2)
    {
        state->SetError(EvalDim, loadout.Size(), 2);
        return NOTHING;
    }
    if (!CheckType(state, loadout[0], GameArray) || !CheckType(state, loadout[1], GameArray))
    {
        return NOTHING;
    }
    if (loadout.Size() >= 3 && loadout[2].GetType() != GameString)
    {
        state->TypeError(GameString, loadout[2].GetType());
        return NOTHING;
    }

    const GameArrayType& weapons = loadout[0];
    const GameArrayType& magazines = loadout[1];
    for (int i = 0; i < weapons.Size(); ++i)
    {
        if (!CheckType(state, weapons[i], GameString))
        {
            return NOTHING;
        }
    }
    if ((magazines.Size() % 2) != 0)
    {
        state->SetError(EvalDim, magazines.Size(), magazines.Size() + 1);
        return NOTHING;
    }
    for (int i = 0; i < magazines.Size(); i += 2)
    {
        if (!CheckType(state, magazines[i], GameString) || !CheckType(state, magazines[i + 1], GameScalar))
        {
            return NOTHING;
        }
    }

    ai->RemoveAllWeapons();
    ai->RemoveAllMagazines();

    for (int i = 0; i < magazines.Size(); i += 2)
    {
        // Names as addMagazine takes them: Arma 1/2 names resolve to their CWA carriers, and an
        // unknown class is skipped under the compat layer (its config reads would fail).
        GameStringType magazineName = Poseidon::Arma1Compat::ResolveMagazineClass(GameStringType(magazines[i]));
        if (Poseidon::Arma1Compat::Active() && !(Pars >> "CfgWeapons").FindEntry(magazineName))
            continue;
        const int ammo = toInt(static_cast<float>(magazines[i + 1]));
        Ref<MagazineType> magazineType = MagazineTypes.New(magazineName);
        if (!magazineType)
        {
            continue;
        }
        Ref<Magazine> magazine = new Magazine(magazineType);
        magazine->_ammo = ammo >= 0 ? ammo : magazineType->_maxAmmo;
        ai->AddMagazine(magazine, false);
    }

    for (int i = 0; i < weapons.Size(); ++i)
    {
        GameStringType weaponName = Poseidon::Arma1Compat::ResolveWeaponClass(GameStringType(weapons[i]));
        if (Poseidon::Arma1Compat::Active() && !(Pars >> "CfgWeapons").FindEntry(weaponName))
            continue;
        ai->AddWeapon(weaponName);
    }

    ai->AutoReloadAll();

    if (loadout.Size() >= 3)
    {
        GameStringType selectedWeapon = loadout[2];
        if (selectedWeapon.GetLength() > 0)
        {
            for (int i = 0; i < ai->NMagazineSlots(); i++)
            {
                const MuzzleType* muzzle = ai->GetMagazineSlot(i)._muzzle;
                if (muzzle && stricmp(muzzle->GetName(), selectedWeapon) == 0)
                {
                    ai->SelectWeapon(i);
                    break;
                }
            }
        }
    }

    return NOTHING;
}

GameValue ObjAmmoArray(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    GameStringType muzzle = EngineMuzzleName(ai, oper2);
    const MagazineSlot* pSlot = ai->GetmagazineSlotByMuzzle(muzzle);
    if (!pSlot)
    {
        return value;
    }

    const Magazine* magazine = pSlot->_magazine;
    if (!magazine)
    {
        return value;
    }
    const float round = magazine->_ammo;

    const MagazineType* type = magazine ? magazine->_type : nullptr;
    if (!type)
    {
        return value;
    }

    // Emit (magazine name, count) for each fire mode; count is a magazine attribute, so it repeats.

    const RStringB& magName = type->GetName();
    const int modeCnt = type->_modes.Size();
    array.Resize(2 * modeCnt);
    for (int modeIdx = 0; modeIdx < modeCnt; ++modeIdx)
    {
        array[modeIdx * 2] = magName;
        array[modeIdx * 2 + 1] = round;
    }
    return value;
}

GameValue ObjAddMagazinePrecise(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameString))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }

    GameStringType magName = array[0];
    const ParamEntry* ammoClass = (Pars >> "CfgWeapons").FindEntry(magName);
    if (!ammoClass)
    {
        return NOTHING;
    }

    int round = toInt((float)array[1]);
    if (round <= 0)
    {
        return NOTHING;
    }

    ai->AddMagazine(magName, false, round); // force is default value false
    ai->AutoReloadAll();

    return NOTHING;
}

GameValue ObjGetHitpointsNames(const GameState* state, GameValuePar oper1)
{
    GameValue value = state->CreateGameValue(GameArray);
    GameArrayType& array = value;

    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return value;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return value;
    }

    const int hitPointsCnt = ai->GetType()->GetHitPoints().Size();
    if (hitPointsCnt <= 0)
    {
        return value;
    }

    array.Resize(hitPointsCnt);
    for (int i = 0; i < hitPointsCnt; ++i)
    {
        array[i] = ai->HitpointName(i);
    }

    return value;
}

GameValue ObjGetSelectionDammage(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return 0.0f;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return 0.0f;
    }

    GameStringType name = oper2;

    const int hitPointsCnt = ai->GetType()->GetHitPoints().Size();
    if (hitPointsCnt <= 0)
    {
        return 0.0f;
    }

    for (int i = 0; i < hitPointsCnt; ++i)
    {
        if (stricmp(ai->HitpointName(i), name) == 0)
        {
            return ai->GetHitCont(*ai->GetType()->GetHitPoints()[i]);
        }
    }

    return 0.0f;
}

GameValue ObjSetSelectionDammage(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* ai = dyn_cast<EntityAI>(obj);
    if (!ai)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameString))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }

    GameStringType name = array[0];
    float hit = array[1];
    if (hit < 0.0 || hit > 1.0)
    {
        return NOTHING;
    }

    const int hitPointsCnt = ai->GetType()->GetHitPoints().Size();
    if (hitPointsCnt <= 0)
    {
        return NOTHING;
    }

    for (int i = 0; i < hitPointsCnt; ++i)
    {
        if (stricmp(ai->HitpointName(i), name) == 0)
        {
            ai->ChangeHit(i, hit);
            return NOTHING;
        }
    }

    return NOTHING;
}

GameValue DebugShow(const GameState* state, GameValuePar oper1)
{
    const GameArrayType& array = oper1;
    if (!CheckSize(state, array, 2))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[0], GameString))
    {
        return NOTHING;
    }
    if (!CheckType(state, array[1], GameScalar))
    {
        return NOTHING;
    }

    state->ShowDebug(array[0], toInt(float(array[1])));
    return NOTHING;
}

GameValue ObjHasWeapon(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* veh = dyn_cast<EntityAI>(GetObject(oper1));
    if (!veh)
    {
        return false;
    }

    GameStringType name = EngineWeaponName(veh, oper2);
    for (int i = 0; i < veh->NWeaponSystems(); i++)
    {
        const WeaponType* weapon = veh->GetWeaponSystem(i);
        if (!weapon)
        {
            continue;
        }
        if (stricmp(weapon->GetName(), name) == 0)
        {
            return true;
        }
    }
    return false;
}

// Arma 3 binoculars, rangefinders and laser designators (CfgWeapons type 4096, not night vision) are carried by
// CWA's Binocular, which several of them share, so weapons names the carrier's Arma class. The class a unit was
// given is kept here and binocular answers it while the unit carries such a device.
static std::unordered_map<const Object*, RString>& A3BinocularClasses()
{
    static std::unordered_map<const Object*, RString> classes;
    return classes;
}

static bool A3IsBinocularClass(const RString& name)
{
    const ParamEntry* cfg = Poseidon::Arma1Compat::FindConfigClass("CfgWeapons", name);
    const ParamEntry* type = cfg ? cfg->FindEntry("type") : nullptr;
    if (!type || type->IsClass() || type->IsArray() || static_cast<int>(*type) != 4096)
        return false;
    const ParamEntry* sim = cfg->FindEntry("simulation");
    return !(sim && !sim->IsClass() && !sim->IsArray() && strcmpi(RStringB(*sim), "NVGoggles") == 0);
}

GameValue A3Binocular(const GameState*, GameValuePar oper1)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
        return GameValue(RString());
    RString carried;
    for (int i = 0; i < ai->NWeaponSystems() && carried.GetLength() == 0; i++)
        if (const WeaponType* weapon = ai->GetWeaponSystem(i))
        {
            const RString name = Poseidon::Arma1Compat::ScriptClassName(weapon->GetName());
            if (A3IsBinocularClass(name))
                carried = name;
        }
    if (carried.GetLength() == 0)
        return GameValue(RString());
    const auto it = A3BinocularClasses().find(ai);
    return GameValue(it != A3BinocularClasses().end() ? it->second : carried);
}

GameValue ObjAddWeapon(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    GameStringType weapon = Poseidon::Arma1Compat::ResolveWeaponClass(oper2); // identity unless --arma1
    if (Poseidon::Arma1Compat::Active() && !(Pars >> "CfgWeapons").FindEntry(weapon))
    {
        return NOTHING; // unknown weapon (another game's class): its config reads would fail the mission
    }
    if (ai->AddWeapon(weapon) < 0 && Poseidon::Arma1Compat::Generation() >= 3)
    {
        // Arma 3 lets every man carry every kind of weapon: a civilian takes a machine gun or a
        // launcher (the Virtual Arsenal's unit is one). A unit's CWA slots refuse them (a civilian
        // carrier has no secondary slot; the machine-gun carrier takes primary and secondary), so
        // when the refusal is only the unit's slots -- no weapon of its own slots is held and it is
        // not held already -- it is added anyway.
        // "Its own slots" are Arma 3's: config type 1 rifle, 2 handgun, 4 launcher, 4096 binocular. The CWA
        // carriers' bits overlap where Arma 3's do not (the machine-gun carrier also takes the launcher slot).
        const auto a3Slot = [](const RString& name)
        {
            const ParamEntry* cfg = Poseidon::Arma1Compat::FindConfigClass("CfgWeapons", name);
            const ParamEntry* t = cfg ? cfg->FindEntry("type") : nullptr;
            return t && !t->IsClass() && !t->IsArray() ? static_cast<int>(*t) & (1 | 2 | 4 | 4096) : -1;
        };
        Ref<WeaponType> type = WeaponTypes.New(weapon);
        // the resolved name is the engine's (A1x_...); Arma 3's class is its script name
        const int slot = a3Slot(RString(Poseidon::Arma1Compat::ScriptClassName(RString(weapon))));
        bool occupied = ai->FindWeapon(type);
        std::string why = occupied ? "held already" : "";
        for (int i = 0; i < ai->NWeaponSystems() && !occupied; i++)
            if (const WeaponType* held = ai->GetWeaponSystem(i))
            {
                // a held weapon's engine name can be its carrier's; Arma 3's class is its script name
                const RString heldName = Poseidon::Arma1Compat::ScriptClassName(held->GetName());
                const int heldSlot = a3Slot(heldName);
                occupied = slot >= 0 && heldSlot >= 0 ? (slot & heldSlot) != 0
                                                      : (held->_weaponType & type->_weaponType & ~MaskSlotItem) != 0;
                if (occupied)
                    why = std::string((const char*)held->GetName()) + " (" + (const char*)heldName + ", slot " +
                          std::to_string(heldSlot) + ", bits " + std::to_string(held->_weaponType) + ")";
            }
        const int added = occupied ? -1 : ai->AddWeapon(type, true);
        static int reported = 0;
        if (occupied && reported < 40)
        {
            reported++;
            LOG_INFO(Script, "A3 addWeapon {}: refused by the unit's slots (slot {}, bits {}); {}",
                     (const char*)RString(weapon), slot, type->_weaponType,
                     occupied ? "occupied by " + why : "added anyway, index " + std::to_string(added));
        }
    }
    ai->AutoReloadAll();
    if (ScriptDialectGame() >= 3 && A3IsBinocularClass(RString(oper2)))
        A3BinocularClasses()[ai] = RString(oper2);
    return NOTHING;
}

GameValue ObjRemoveWeapon(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    GameStringType weapon = EngineWeaponName(ai, oper2);
    ai->RemoveWeapon(weapon);
    return NOTHING;
}

GameValue ObjRemoveAllWeapons(const GameState* state, GameValuePar oper1)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    ai->MinimalWeapons();
    return NOTHING;
}

GameValue ObjAddMagazine(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    GameStringType magazine = Poseidon::Arma1Compat::ResolveMagazineClass(oper2); // identity unless --arma1
    if (Poseidon::Arma1Compat::Active() && !(Pars >> "CfgWeapons").FindEntry(magazine))
    {
        return NOTHING;
    }
    ai->AddMagazine(magazine);
    ai->AutoReloadAll();
    return NOTHING;
}

GameValue ObjRemoveMagazine(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    GameStringType magazine = Poseidon::Arma1Compat::ResolveMagazineClass(oper2); // identity unless --arma1
    ai->RemoveMagazine(magazine);
    return NOTHING;
}

GameValue ObjRemoveMagazines(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    EntityAI* ai = dyn_cast<EntityAI>(GetObject(oper1));
    if (!ai)
    {
        return NOTHING;
    }
    GameStringType magazine = Poseidon::Arma1Compat::ResolveMagazineClass(oper2); // identity unless --arma1
    ai->RemoveMagazines(magazine);
    return NOTHING;
}

GameValue ObjFire(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* veh = dyn_cast<EntityAI>(obj);
    if (!veh)
    {
        return NOTHING;
    }

    GameStringType muzzle = EngineMuzzleName(veh, oper2);

    for (int i = 0; i < veh->NMagazineSlots(); i++)
    {
        const MagazineSlot& slot = veh->GetMagazineSlot(i);
        if (stricmp(slot._muzzle->GetName(), muzzle) != 0)
        {
            continue;
        }

        if (!slot._magazine)
        {
            return NOTHING;
        }
        if (slot._magazine->_type->_maxAmmo > 0 && slot._magazine->_ammo == 0)
        {
            return NOTHING;
        }

        veh->ForceFire(i);
        return NOTHING;
    }
    return NOTHING;
}

// return -1 if invalid
GameValue ObjMuzzleReloadTime(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return -1.0f;
    }
    EntityAI* veh = dyn_cast<EntityAI>(obj);
    if (!veh)
    {
        return -1.0f;
    }

    GameStringType muzzle = EngineMuzzleName(veh, oper2);

    const MagazineSlot* pSlot = veh->GetmagazineSlotByMuzzle(muzzle);
    if (!pSlot)
    {
        return -1.0f;
    }

    if (!pSlot->_magazine)
    {
        return -1.0f;
    }
    float reloadMag = pSlot->_magazine->_reloadMagazine;
    if (reloadMag < 0.0f)
    {
        reloadMag = 0.0f;
    }
    float reload = pSlot->_magazine->_reload;
    if (reload < 0.0f)
    {
        reload = 0.0f;
    }
    return reloadMag + reload;
}

GameValue ObjFireEx(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj = GetObject(oper1);
    if (!obj)
    {
        return NOTHING;
    }
    EntityAI* veh = dyn_cast<EntityAI>(obj);
    if (!veh)
    {
        return NOTHING;
    }

    const GameArrayType& array = oper2;
    GameStringType muzzle;
    GameStringType mode;
    GameStringType magazine;

    switch (array.Size())
    {
        case 3:
            if (array[2].GetType() != GameString)
            {
                return NOTHING;
            }
            magazine = Poseidon::Arma1Compat::ResolveMagazineClass(array[2]); // identity unless --arma1
            [[fallthrough]];
        case 2:
            if (array[0].GetType() != GameString)
            {
                return NOTHING;
            }
            muzzle = EngineMuzzleName(veh, array[0]);
            if (array[1].GetType() != GameString)
            {
                return NOTHING;
            }
            mode = array[1];
            break;
        default:
            return NOTHING;
    }

    // Arma 1/2: a mode name CWA's weapon does not have (FullAuto on an M4 that CWA's M16
    // fires Single/Burst, HandGrenadeMuzzle as the grenade's mode) fires the muzzle in
    // its first mode instead of not at all.
    int anyMode = -1;
    for (int i = 0; i < veh->NMagazineSlots(); i++)
    {
        const MagazineSlot& slot = veh->GetMagazineSlot(i);
        if (stricmp(slot._muzzle->GetName(), muzzle) != 0)
        {
            continue;
        }

        if (magazine.GetLength() > 0 &&
            (!Poseidon::Arma1Compat::Active() || (Pars >> "CfgWeapons").FindEntry(magazine)))
        {
            Ref<MagazineType> type = MagazineTypes.New(magazine);
            int best = veh->FindBestMagazine(type, 0);
            if (best >= 0)
            {
                veh->AttachMagazine(slot._muzzle, veh->GetMagazine(best));
            }
        }
        if (!slot._magazine)
        {
            return NOTHING;
        }

        // check mode
        const WeaponModeType* modeType = veh->GetWeaponMode(i);
        PoseidonAssert(modeType);
        if (!modeType || stricmp(modeType->GetName(), mode) != 0)
        {
            if (anyMode < 0)
            {
                anyMode = i;
            }
            continue;
        }

        if (slot._magazine->_type->_maxAmmo > 0 && slot._magazine->_ammo == 0)
        {
            return NOTHING;
        }

        veh->ForceFire(i);
        return NOTHING;
    }
    if (anyMode >= 0 && Poseidon::Arma1Compat::Active())
    {
        const MagazineSlot& slot = veh->GetMagazineSlot(anyMode);
        if (slot._magazine && !(slot._magazine->_type->_maxAmmo > 0 && slot._magazine->_ammo == 0))
        {
            veh->ForceFire(anyMode);
        }
    }
    return NOTHING;
}

GameValue ObjCmpE(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj1 = GetObject(oper1);
    Object* obj2 = GetObject(oper2);
    if (!obj1 || !obj2)
    {
        return false;
    }
    return obj1 == obj2;
}

GameValue ObjCmpNE(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    Object* obj1 = GetObject(oper1);
    Object* obj2 = GetObject(oper2);
    if (!obj1 || !obj2)
    {
        return true;
    }
    return obj1 != obj2;
}

GameValue GrpCmpE(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    AIGroup* obj1 = GetGroup(oper1);
    AIGroup* obj2 = GetGroup(oper2);
    if (!obj1 || !obj2)
    {
        return false;
    }
    return obj1 == obj2;
}

GameValue GrpCmpNE(const GameState* state, GameValuePar oper1, GameValuePar oper2)
{
    AIGroup* obj1 = GetGroup(oper1);
    AIGroup* obj2 = GetGroup(oper2);
    if (!obj1 || !obj2)
    {
        return true;
    }
    return obj1 != obj2;
}
