#include <map>
#include <set>
#include <Poseidon/Core/Application.hpp>

#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Entities/Weapons/Weapons.hpp>
#include <Poseidon/World/Entities/Weapons/A3ShotLayers.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/AI/VehicleAI.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/Network/Network.hpp>
#include <Poseidon/Foundation/Algorithms/Qsort.hpp>
#include <Poseidon/Foundation/Containers/BankArray.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Memory/FastAlloc.hpp>
#include <Poseidon/Foundation/platform.hpp>
#include <cctype>
#include <string>

using namespace Poseidon;
void RandomSound::Load(const ParamEntry& entry, const char* name)
{
    const ParamEntry& list = entry >> name;
    _pars.Realloc(list.GetSize() / 2);
    _pars.Resize(0);
    for (int i = 0; i < list.GetSize(); i += 2)
    {
        RString singleName = list[i];
        // load single sound parameter
        SoundProbab extPars;
        const ParamEntry& single = entry >> singleName;
        GetValue(extPars, single);
        extPars._probability = list[i + 1];
        _pars.Add(extPars);
    }
    _pars.Compact();
}

const SoundPars& RandomSound::SelectSound(float probab) const
{
    PoseidonAssert(_pars.Size() > 0);
    if (_pars.Size() <= 0)
    {
        static const SoundPars nil = {};
        return nil;
    }
    int i;
    for (i = 0; i < _pars.Size() - 1; i++)
    {
        probab -= _pars[i]._probability;
        if (probab <= 0)
        {
            return _pars[i];
        }
    }
    return _pars[i];
}

void AmmoType::InitShape()
{
    base::InitShape();
    RStringB cartridge = ParClass() >> "cartridge";
    if (cartridge.GetLength() > 0)
    {
        VehicleNonAIType* type = VehicleTypes.New(cartridge);
        VehicleType* typeAI = dynamic_cast<VehicleType*>(type);
        if (typeAI)
        {
            _cartridgeType = typeAI;
            _cartridgeType->VehicleAddRef(); // force loading shape
        }
    }
    RStringB proxyShape = ParClass() >> "proxyShape";
    if (proxyShape.GetLength() > 0)
    {
        LODShapeWithShadow* pshape = Shapes.New(::GetShapeName(proxyShape), false, false);
        _proxyShape = pshape;
    }
}

void AmmoType::DeinitShape()
{
    if (_cartridgeType)
    {
        _cartridgeType->VehicleRelease(); // allow releasing shape
        _cartridgeType.Free();
    }
    _proxyShape.Free();
    base::DeinitShape();
}

void AmmoType::Load(const ParamEntry& par)
{
    base::Load(par);

#define GET_PAR(x) x = ParClass(#x)
    GET_PAR(cost);
    GET_PAR(hit);
    GET_PAR(indirectHit);
    GET_PAR(indirectHitRange);
    GET_PAR(minRange), GET_PAR(minRangeProbab);
    GET_PAR(midRange), GET_PAR(midRangeProbab);
    GET_PAR(maxRange), GET_PAR(maxRangeProbab);
    GET_PAR(maxControlRange);
    GET_PAR(maneuvrability);
    GET_PAR(thrust);
    GET_PAR(thrustTime);
    GET_PAR(initTime);
    GET_PAR(maxSpeed);
    GET_PAR(sideAirFriction);

    GET_PAR(simulationStep);

    GET_PAR(visibleFire);
    GET_PAR(audibleFire);
    GET_PAR(visibleFireTime);

    GET_PAR(irLock);
    GET_PAR(laserLock);

    GET_PAR(airLock);
    GET_PAR(manualControl);
    GET_PAR(explosive);

    // NOT GET_PAR: that requires the entry to exist, and no stock class declares
    // a fuse. FindEntry lets absent mean zero, so unmodified content keeps
    // detonating on contact exactly as it did.
    explosionTime = 0.0f;
    if (const ParamEntry* fuse = par.FindEntry("explosionTime"))
    {
        explosionTime = *fuse;
    }

    a3TypicalSpeed = 0.0f;
    if (const ParamEntry* typical = par.FindEntry("a3TypicalSpeed"); typical && !typical->IsClass() && !typical->IsArray())
    {
        a3TypicalSpeed = std::max(0.0f, (float)*typical);
    }

    const ParamEntry* entry = par.FindEntry("defaultMagazine");
    if (entry)
    {
        _defaultMagazine = *entry;
    }

    invMidRangeMinusMinRange = 1 / (midRange - minRange);
    invMidRangeMinusMaxRange = 1 / (midRange - maxRange);

    // premultiply with probabilities
    invMidRangeMinusMinRange *= (midRangeProbab - minRangeProbab);
    invMidRangeMinusMaxRange *= (midRangeProbab - maxRangeProbab);

    // ammo is by default reversed
    _shapeReversed = true;

    _texture = nullptr;
    _hitGround.Load(ParClass(), "hitGround");
    _hitMan.Load(ParClass(), "hitMan");
    _hitArmor.Load(ParClass(), "hitArmor");
    _hitBuilding.Load(ParClass(), "hitBuilding");
    GetValue(_soundFly, ParClass("soundFly"));
    if (const ParamEntry* fly = ParClass().FindEntry("a3FlyBy"); fly && fly->IsArray())
        _a3FlyBy.Load(ParClass(), "a3FlyBy");
    if (const ParamEntry* hard = ParClass().FindEntry("a3HitGroundHard"); hard && hard->IsArray())
        _a3HitGroundHard.Load(ParClass(), "a3HitGroundHard");
    if (const ParamEntry* wood = ParClass().FindEntry("a3HitWood"); wood && wood->IsArray())
        _a3HitWood.Load(ParClass(), "a3HitWood");
    if (const ParamEntry* crack = ParClass().FindEntry("a3CrackNear"); crack && crack->IsArray())
        GetValue(_a3CrackNear, *crack);
    if (const ParamEntry* crack = ParClass().FindEntry("a3CrackFar"); crack && crack->IsArray())
        GetValue(_a3CrackFar, *crack);
    GetValue(_soundEngine, ParClass("soundEngine"));

    _tracerColor = GetPackedColor(ParClass("tracerColor"));
    _tracerColorR = GetPackedColor(ParClass("tracerColorR"));
    // tracerEvery (VBS1 Remastered 9419cf2): a mod's ammo may say one round in N is a tracer
    _tracerEvery = 0;
    if (const ParamEntry* every = ParClass().FindEntry("tracerEvery"))
    {
        const float n = *every;
        _tracerEvery = n >= 1.0f ? static_cast<int>(n) : 0;
    }

    RString simName = ParClass("simulation");
    _simulation = AmmoNone;
    if (!strcmpi(simName, "shotShell"))
    {
        _simulation = AmmoShotShell;
    }
    else if (!strcmpi(simName, "shotMissile"))
    {
        _simulation = AmmoShotMissile;
    }
    else if (!strcmpi(simName, "shotRocket"))
    {
        _simulation = AmmoShotMissile;
    }
    else if (!strcmpi(simName, "shotBullet"))
    {
        _simulation = AmmoShotBullet;
    }
    else if (!strcmpi(simName, "shotIlluminating"))
    {
        _simulation = AmmoShotIlluminating;
    }
    else if (!strcmpi(simName, "shotSmoke"))
    {
        _simulation = AmmoShotSmoke;
    }
    else if (!strcmpi(simName, "shotTimeBomb"))
    {
        _simulation = AmmoShotTimeBomb;
    }
    else if (!strcmpi(simName, "shotPipeBomb"))
    {
        _simulation = AmmoShotPipeBomb;
    }
    else if (!strcmpi(simName, "shotMine"))
    {
        _simulation = AmmoShotMine;
    }
    else if (!strcmpi(simName, "shotStroke"))
    {
        _simulation = AmmoShotStroke;
    }
    else if (!strcmpi(simName, "laserDesignate"))
    {
        _simulation = AmmoShotLaser;
    }
    else if (!strcmpi(simName, ""))
    {
        _simulation = AmmoNone;
    }
    else
    {
        LOG_ERROR(Physics, "{}: Bad ammo simulation {}", (const char*)GetName(), (const char*)simName);
    }
}

AmmoType::AmmoType(const ParamEntry* name) : VehicleNonAIType(name) {}

WeaponModeType::WeaponModeType() = default;

void WeaponModeType::Init(const ParamEntry& cls)
{
    _parClass = &cls;

    RStringB ammo = cls >> "ammo";
    if (ammo.GetLength() > 0)
    {
        VehicleNonAIType* type = VehicleTypes.New(ammo);
        if (!type)
        {
            LOG_ERROR(Physics, "No class {}", (const char*)ammo);
        }
        _ammo = dynamic_cast<AmmoType*>(type);
        if (!_ammo)
        {
            LOG_ERROR(Physics, "No ammo class {}", (const char*)ammo);
        }
    }
    else
    {
        _ammo = nullptr;
    }
    _displayName.Bind(cls >> "displayName");
    _mult = cls >> "multiplier";
    _burst = cls >> "burst";

    GetValue(_sound, cls >> "sound");
    _reloadTime = cls >> "reloadTime";
    _dispersion = cls >> "dispersion";
    _ffCount = cls >> "ffCount";
    _recoilName = cls >> "recoil";
    _autoFire = cls >> "autoFire";
    _aiRateOfFire = cls >> "aiRateOfFire";
    _aiRateOfFireDistance = cls >> "aiRateOfFireDistance";
    _soundContinuous = cls >> "soundContinuous";

    _useAction = cls >> "useAction";
    _useActionTitle = cls >> "useActionTitle";
}

void WeaponModeType::InitA3(const WeaponModeType& base, const WeaponModeType& own)
{
    _parClass = own._parClass; // its name: Single, FullAuto, Burst ...
    _ammo = base._ammo;
    _displayName = own._displayName;
    _mult = base._mult;
    _burst = own._burst;
    _sound = base._sound;
    _soundContinuous = base._soundContinuous;
    _reloadTime = own._reloadTime;
    _dispersion = own._dispersion;
    _ffCount = base._ffCount;
    _recoilName = base._recoilName;
    _autoFire = own._autoFire;
    // the AI keeps the CWA carrier's rhythm: Arma 3 lets its AI fire automatic modes with
    // aiRateOfFire 1e-6 and steers it through modes the player never sees
    _aiRateOfFire = base._aiRateOfFire;
    _aiRateOfFireDistance = base._aiRateOfFireDistance;
    _useAction = base._useAction;
    _useActionTitle = base._useActionTitle;
}

MagazineType::MagazineType()
{
    _modelRefCount = 0;
    _magazineShapeRef = 0;
}

void MagazineType::InitShape() const
{
    for (int i = 0; i < _modes.Size(); i++)
    {
        WeaponModeType* mode = _modes[i];
        const AmmoType* ammo = mode->_ammo;
        if (ammo)
        {
            ammo->VehicleAddRef();
        }
    }

    RStringB wModelName = (*_parClass) >> "modelSpecial";
    if (wModelName.GetLength() > 0)
    {
        _model = Shapes.New(GetShapeName(wModelName), false, false);
        if (_model)
        {
            _animFire.Init(_model, "zasleh", nullptr);
        }
    }
    else
    {
        _model.Free();
    }
}
void MagazineType::DeinitShape() const
{
    for (int i = 0; i < _modes.Size(); i++)
    {
        WeaponModeType* mode = _modes[i];
        const AmmoType* ammo = mode->_ammo;
        if (ammo)
        {
            ammo->VehicleRelease();
        }
    }
}

void MagazineType::AmmoAddRef() const
{
    if (_modelRefCount++ == 0)
    {
        InitShape();
    }
}

void MagazineType::AmmoRelease() const
{
    if (--_modelRefCount == 0)
    {
        DeinitShape();
    }
}

void MagazineType::InitMagazineShape() const
{
    RStringB wModelName = (*_parClass) >> "modelMagazine";
    if (wModelName.GetLength() > 0)
    {
        _modelMagazine = Shapes.New(GetShapeName(wModelName), false, false);
    }
    else
    {
        _modelMagazine.Free();
    }
}

void MagazineType::DeinitMagazineShape() const
{
    _modelMagazine.Free();
}

void MagazineType::MagazineShapeAddRef() const
{
    if (_magazineShapeRef++ == 0)
    {
        InitMagazineShape();
    }
}

void MagazineType::MagazineShapeRelease() const
{
    if (--_magazineShapeRef == 0)
    {
        DeinitMagazineShape();
    }
}

RStringB MagazineType::GetPictureName() const
{
    return _picName.GetLength() > 0 ? _picName : GetName();
}

void MagazineType::Init(const char* name)
{
    const ParamEntry& cls = Pars >> "CfgWeapons" >> name;

    _parClass = &cls;

    _picName = cls >> "picture";
    _scope = cls >> "scopeMagazine";
    _displayName.Bind(cls >> "displayNameMagazine");
    _shortName = cls >> "shortNameMagazine";
    _nameSound = cls >> "nameSound";
    _magazineType = cls >> "magazineType";
    _maxAmmo = cls >> "count";
    _maxLeadSpeed = cls >> "maxLeadSpeed";
    _initSpeed = cls >> "initSpeed";
    _invInitSpeed = 1.0 / _initSpeed;
    _opRecoil = 0;
    if (const ParamEntry* recoil = cls.FindEntry("opRecoil"))
        _opRecoil = *recoil;
    _reloadAction = ManAction(int(cls >> "reloadAction"));
    _vbs1rReloadMove = RString();
    if (const ParamEntry* move = cls.FindEntry("vbs1rReloadMove"); move && move->IsTextValue())
        _vbs1rReloadMove = RString((RStringB)*move);

    const ParamEntry* entry = cls.FindEntry("valueMagazine");
    if (entry)
    {
        _value = *entry;
    }
    else
    {
        _value = 1;
    }

    int n = (cls >> "modes").GetSize();
    _modes.Resize(n);
    for (int i = 0; i < n; i++)
    {
        _modes[i] = new WeaponModeType();
        RStringB mode = (cls >> "modes")[i];
        if (stricmp(mode, "this") == 0)
        {
            _modes[i]->Init(cls);
        }
        else
        {
            _modes[i]->Init(cls >> mode);
        }
    }
    // Arma 3: a generated magazine's own round (opModeAmmo) for every mode. The CWA carrier's
    // modes may name their own round (the M16's Single, Burst and FullAuto fire BulletSingleW,
    // BulletBurstW, BulletFullAutoW), which a generated magazine inherits along with the modes.
    if (const ParamEntry* own = cls.FindEntry("opModeAmmo"); own && !own->IsClass() && !own->IsArray())
    {
        const RStringB name = *own;
        if (AmmoType* ammo = name.GetLength() > 0 ? dynamic_cast<AmmoType*>(VehicleTypes.New(name)) : nullptr)
            for (int i = 0; i < n; i++)
                _modes[i]->_ammo = ammo;
    }
    // AI-XRAY-003: mark ammo thrown by hand (see AmmoType::thrown)
    for (int i = 0; i < n; i++)
    {
        const AmmoType* ammo = _modes[i]->_ammo;
        if (ammo && ammo->_simulation == AmmoShotShell && _initSpeed < 30)
        {
            const_cast<AmmoType*>(ammo)->thrown = true;
        }
    }

    entry = cls.FindEntry("useAction");
    if (entry)
    {
        _useAction = *entry;
    }
    else
    {
        _useAction = false;
    }

    entry = cls.FindEntry("useActionTitle");
    if (entry)
    {
        _useActionTitle = *entry;
    }
    else
    {
        _useActionTitle = RString();
    }
}

LSError MagazineType::Serialize(ParamArchive& ar)
{
    if (ar.IsSaving())
    {
        RString name = GetName();
        PARAM_CHECK(ar.Serialize("name", name, 1));
    }
    return LSOK;
}

MagazineType* MagazineType::CreateObject(ParamArchive& ar)
{
    RString name;
    if (ar.Serialize("name", name, 1) != LSOK)
    {
        return nullptr;
    }
    return MagazineTypes.New(name);
}

MuzzleType::MuzzleType() = default;

MuzzleType::~MuzzleType() = default;

void MuzzleType::Init(const ParamEntry& cls, const WeaponType* weapon)
{
    _parClass = &cls;

    _displayName.Bind(cls >> "displayName");
    _magazineReloadTime = cls >> "magazineReloadTime";
    GetValue(_sound, cls >> "drySound");
    // Arma 3: a weapon's other muzzle (its grenade launcher) is a class of the CWA carrier; its own
    // sounds come from the generated weapon's OpA3Sound<place in muzzles[]> (Arma2WeaponModelClass)
    const ParamEntry* a3Sound = nullptr;
    if (weapon && weapon->_parClass && stricmp(cls.GetName(), weapon->GetName()) != 0)
        if (const ParamEntry* muzzles = weapon->_parClass->FindEntry("muzzles"); muzzles && muzzles->IsArray())
            for (int i = 1; i < muzzles->GetSize() && !a3Sound; i++)
                if (stricmp(((RStringB)(*muzzles)[i]).Data(), cls.GetName()) == 0)
                {
                    char key[32];
                    std::snprintf(key, sizeof(key), "OpA3Sound%d", i);
                    if (const ParamEntry* own = weapon->_parClass->FindEntry(key); own && own->IsClass())
                        a3Sound = own;
                }
    const ParamEntry& soundCls = a3Sound ? *a3Sound : cls;
    if (a3Sound)
        if (const ParamEntry* dry = a3Sound->FindEntry("drySound"); dry && dry->IsArray())
            GetValue(_sound, *dry);
    if (const ParamEntry* shot = soundCls.FindEntry("a3SoundShot"); shot && shot->IsArray())
    {
        // an Arma 2/3 weapon's own shot is one round: each round its own voice, as Arma 1's
        GetValue(_shotSound, *shot);
        _shotPerRound = _shotSound.name.GetLength() > 0;
        if (const ParamEntry* quiet = soundCls.FindEntry("a3SoundShotSilenced"); quiet && quiet->IsArray())
            GetValue(_shotSoundSilenced, *quiet);
        if (const ParamEntry* layers = soundCls.FindEntry("a3ShotLayers"); layers && layers->IsArray())
            _a3Layers = ParseA3ShotLayers(*layers);
        if (const ParamEntry* layers = soundCls.FindEntry("a3ShotLayersSilenced"); layers && layers->IsArray())
            _a3LayersSilenced = ParseA3ShotLayers(*layers);
    }
    // --arma1: the Arma 1 weapon's own shot sound, for its main muzzle and its grenade launcher
    else if (weapon)
    {
        // which muzzle of the weapon this is: the weapon itself ("this") or its place in muzzles[]
        int muzzleIndex = stricmp(cls.GetName(), weapon->GetName()) == 0 ? 0 : -1;
        if (muzzleIndex < 0 && weapon->_parClass)
            if (const ParamEntry* muzzles = weapon->_parClass->FindEntry("muzzles"); muzzles && muzzles->IsArray())
                for (int i = 0; i < muzzles->GetSize() && muzzleIndex < 0; i++)
                    if (stricmp(((RStringB)(*muzzles)[i]).Data(), cls.GetName()) == 0)
                        muzzleIndex = i;
        if (const ParamEntry* shot = Arma1Compat::Arma1ShotSound(weapon->GetName(), muzzleIndex))
        {
            GetValue(_shotSound, *shot);
            _shotPerRound = true;
        }
    }
    // an Arma 1 vehicle gun (A1v_, generated on a CWA gun) carries its own round's sound
    if (const ParamEntry* perRound = cls.FindEntry("a1SoundPerRound"); perRound && !perRound->IsArray() && (int)*perRound)
    {
        if (const ParamEntry* shot = cls.FindEntry("sound"); shot && shot->IsArray() && _shotSound.name.GetLength() == 0)
            GetValue(_shotSound, *shot);
        _shotPerRound = _shotSound.name.GetLength() > 0;
    }
    if (const ParamEntry* recoil = cls.FindEntry("a2Recoil"); recoil && recoil->IsArray() && recoil->GetSize() >= 2)
    {
        _a2Recoil = (*recoil)[0];
        _a2RecoilAuto = (*recoil)[1];
    }
    _soundContinuous = cls >> "soundContinuous";
    GetValue(_reloadSound, cls >> "reloadSound");
    GetValue(_reloadMagazineSound, cls >> "reloadMagazineSound");
    if (a3Sound)
        if (const ParamEntry* reload = a3Sound->FindEntry("reloadMagazineSound"); reload && reload->IsArray())
            GetValue(_reloadMagazineSound, *reload);
    // --arma1: the Arma 1 muzzle's own magazine reload (M16_reload_v1, the M203's flare_reload,
    // which CWA's carrier muzzle had none of)
    if (weapon)
    {
        int muzzleIndex = stricmp(cls.GetName(), weapon->GetName()) == 0 ? 0 : -1;
        if (muzzleIndex < 0 && weapon->_parClass)
            if (const ParamEntry* muzzles = weapon->_parClass->FindEntry("muzzles"); muzzles && muzzles->IsArray())
                for (int i = 0; i < muzzles->GetSize() && muzzleIndex < 0; i++)
                    if (stricmp(((RStringB)(*muzzles)[i]).Data(), cls.GetName()) == 0)
                        muzzleIndex = i;
        if (const ParamEntry* reload = Arma1Compat::Arma1ReloadMagazineSound(weapon->GetName(), muzzleIndex))
            GetValue(_reloadMagazineSound, *reload);
    }
    _reloadSoundDuration = _reloadMagazineSoundDuration = 0;
    if (_reloadSound.name.GetLength() > 0 && GSoundsys)
    {
        _reloadSoundDuration = GSoundsys->GetWaveDuration(_reloadSound.name);
    }
    if (_reloadMagazineSound.name.GetLength() > 0 && GSoundsys)
    {
        _reloadMagazineSoundDuration = GSoundsys->GetWaveDuration(_reloadMagazineSound.name);
    }
    _aiDispersionCoefX = cls >> "aiDispersionCoefX";
    _aiDispersionCoefY = cls >> "aiDispersionCoefY";

    _canBeLocked = cls >> "canLock";
    _enableAttack = cls >> "enableAttack";
    _optics = cls >> "optics";
    _primary = cls >> "primary";
    _showEmpty = cls >> "showEmpty";
    _autoReload = cls >> "autoReload";
    _backgroundReload = cls >> "backgroundReload";

    _opticsZoomMin = cls >> "opticsZoomMin";
    _opticsZoomMax = cls >> "opticsZoomMax";
    _distanceZoomMin = cls >> "distanceZoomMin";
    _distanceZoomMax = cls >> "distanceZoomMax";

    _opticsFlare = cls >> "opticsFlare";
    _forceOptics = cls >> "forceOptics";
    {
        const ParamEntry* optics3D = cls.FindEntry("optics3D");
        _optics3D = optics3D && (int)*optics3D != 0;
        const ParamEntry* zoomInit = cls.FindEntry("opticsZoomInit");
        _opticsZoomInit = zoomInit ? (float)*zoomInit : -1.0f;
    }

    _muzzlePos = VZero;
    _muzzleDir = VForward;

    _cartridgeOutPosIndex = -1;
    _cartridgeOutEndIndex = -1;

    // Arma 3: the weapon's own fire modes and muzzle velocity (OpA3Muzzle<index> in the
    // generated A1x_ class, Arma1Compat::Arma2WeaponModelClass)
    _a3Modes.Clear();
    _a3InitSpeed = 0;
    _a3ModeCache.clear();
    if (weapon && weapon->_parClass)
    {
        int muzzleIndex = stricmp(cls.GetName(), weapon->GetName()) == 0 ? 0 : -1;
        if (muzzleIndex < 0)
            if (const ParamEntry* muzzles = weapon->_parClass->FindEntry("muzzles"); muzzles && muzzles->IsArray())
                for (int i = 0; i < muzzles->GetSize() && muzzleIndex < 0; i++)
                    if (stricmp(((RStringB)(*muzzles)[i]).Data(), cls.GetName()) == 0)
                        muzzleIndex = i;
        char key[32];
        std::snprintf(key, sizeof(key), "OpA3Muzzle%d", muzzleIndex);
        const ParamEntry* own = muzzleIndex >= 0 ? weapon->_parClass->FindEntry(key) : nullptr;
        if (own && own->IsClass())
        {
            if (const ParamEntry* speed = own->FindEntry("initSpeed"); speed && !speed->IsClass() && !speed->IsArray())
                _a3InitSpeed = *speed;
            // the AI's spread around its aim (Arma 3: MX 4/6, Zafir 19/23; the CWA carrier's otherwise)
            for (auto [key, coef] : {std::pair{"aiDispersionCoefX", &_aiDispersionCoefX},
                                     std::pair{"aiDispersionCoefY", &_aiDispersionCoefY}})
                if (const ParamEntry* e = own->FindEntry(key); e && !e->IsClass() && !e->IsArray() && (float)*e > 0.0f)
                    *coef = *e;
            if (const ParamEntry* modes = own->FindEntry("modes"); modes && modes->IsArray())
                for (int i = 0; i < modes->GetSize(); i++)
                {
                    const ParamEntry* m = own->FindEntry(((RStringB)(*modes)[i]).Data());
                    if (!m || !m->IsClass())
                        continue;
                    const auto number = [&](const char* name, float fallback) {
                        const ParamEntry* e = m->FindEntry(name);
                        return e && !e->IsClass() && !e->IsArray() ? (float)*e : fallback;
                    };
                    Ref<WeaponModeType> mode = new WeaponModeType();
                    mode->_parClass = m;
                    mode->_reloadTime = number("reloadTime", 0.1f);
                    mode->_dispersion = number("dispersion", 0.002f);
                    mode->_burst = std::max(1, static_cast<int>(number("burst", 1)));
                    mode->_autoFire = number("autoFire", 0) != 0;
                    mode->_mult = 1;
                    if (const ParamEntry* name = m->FindEntry("displayName"); name && !name->IsClass() && !name->IsArray())
                        mode->_displayName.Bind(*name);
                    _a3Modes.Add(mode);
                }
        }
    }

    int n = (cls >> "magazines").GetSize();
    _magazines.Resize(n);
    for (int i = 0; i < n; i++)
    {
        RStringB magazine = (cls >> "magazines")[i];
        if (stricmp(magazine, "this") == 0)
        {
            _magazines[i] = MagazineTypes.New(GetName());
        }
        else
        {
            _magazines[i] = MagazineTypes.New(magazine);
        }
    }
    // --arma1: the Arma 1 magazines generated on a CWA magazine this muzzle takes
    // (A1x_5Rnd_762x51_M24 on M21) fit it as well. Nothing without --arma1.
    for (int i = 0, listed = _magazines.Size(); i < listed; i++)
    {
        if (!_magazines[i])
        {
            continue;
        }
        for (const RString& extra : Arma1Compat::GeneratedMagazinesFor(_magazines[i]->GetName()))
        {
            if (weapon && !Arma1Compat::GeneratedMagazineFits(weapon->GetName(), extra))
            {
                continue;
            }
            bool present = false;
            for (int k = 0; k < _magazines.Size() && !present; k++)
            {
                present = _magazines[k] && stricmp(_magazines[k]->GetName(), extra) == 0;
            }
            if (!present)
            {
                _magazines.Add(MagazineTypes.New(extra));
            }
        }
    }
    // --arma1: the main muzzle of a generated A1x_ weapon takes the magazines its Arma 1
    // weapon lists, whatever CWA magazine they ride on (A1x_15Rnd_9x19_M9 on the Beretta,
    // whose muzzle takes BerettaMag). Other muzzles (M203) keep the carrier's list.
    // Arma 3: on a carrier with several muzzles the first one is the rifle (the Katiba GL on
    // AK74GrenadeLauncher takes its 6.5 mm mags, which ride on M16, through AK74's muzzle).
    bool mainMuzzle = weapon && stricmp(cls.GetName(), weapon->GetName()) == 0;
    if (!mainMuzzle && weapon && weapon->_parClass && Arma1Compat::Arma3OwnMagazines())
        if (const ParamEntry* muzzles = weapon->_parClass->FindEntry("muzzles");
            muzzles && muzzles->IsArray() && muzzles->GetSize() > 0)
            mainMuzzle = stricmp(((RStringB)(*muzzles)[0]).Data(), cls.GetName()) == 0;
    if (mainMuzzle)
    {
        for (const RString& extra : Arma1Compat::ListedGeneratedMagazines(weapon->GetName()))
        {
            bool present = false;
            for (int k = 0; k < _magazines.Size() && !present; k++)
            {
                present = _magazines[k] && stricmp(_magazines[k]->GetName(), extra) == 0;
            }
            if (present)
            {
                continue;
            }
            // a magazine needs a mode for every mode of the muzzle (a magazine on M16
            // rounds has two, CWA's G36a muzzle three): the slot would read none
            Ref<MagazineType> type = MagazineTypes.New(extra);
            if (type && (_a3Modes.Size() > 0 ? type->_modes.Size() > 0 : type->_modes.Size() >= (cls >> "modes").GetSize()))
            {
                _magazines.Add(type);
            }
        }
    }
    if (_magazines.Size() > 0)
    {
        _typicalMagazine = _magazines[0];
    }

    _nModes = _a3Modes.Size() > 0 ? _a3Modes.Size() : (cls >> "modes").GetSize();
}

void Poseidon::AddMagazineToMuzzlesTaking(const char* baseMagazine, const char* magazine)
{
    Ref<MagazineType> added;
    for (int w = 0; w < WeaponTypes.Size(); w++)
    {
        WeaponType* weapon = WeaponTypes.Get(w);
        if (!weapon)
        {
            continue;
        }
        for (int m = 0; m < weapon->_muzzles.Size(); m++)
        {
            MuzzleType* muzzle = weapon->_muzzles[m];
            if (!muzzle)
            {
                continue;
            }
            bool takesBase = false;
            bool takesNew = false;
            for (int k = 0; k < muzzle->_magazines.Size(); k++)
            {
                const MagazineType* type = muzzle->_magazines[k];
                if (!type)
                {
                    continue;
                }
                takesBase = takesBase || stricmp(type->GetName(), baseMagazine) == 0;
                takesNew = takesNew || stricmp(type->GetName(), magazine) == 0;
            }
            // the main muzzle of an A1x_ weapon also takes what its Arma 1 weapon lists
            const bool mainMuzzle = stricmp(muzzle->GetName(), weapon->GetName()) == 0 ||
                                    (m == 0 && Arma1Compat::Arma3OwnMagazines());
            const bool listed = !takesBase && mainMuzzle &&
                                Arma1Compat::WeaponListsGeneratedMagazine(weapon->GetName(), magazine);
            if ((takesBase || listed) && !takesNew && Arma1Compat::GeneratedMagazineFits(weapon->GetName(), magazine))
            {
                if (!added)
                {
                    added = MagazineTypes.New(magazine);
                }
                if (listed && (!added || !muzzle->ModesFit(added)))
                {
                    continue; // no mode for every slot of this muzzle
                }
                muzzle->_magazines.Add(added);
            }
        }
    }
}

void MuzzleType::InitShape(const WeaponType* weapon)
{
    const ParamEntry& cls = *_parClass;

    RStringB oModelName = _armaOptics.GetLength() > 0 ? RStringB(_armaOptics) : RStringB(cls >> "modelOptics");
    _opticsModel = oModelName.GetLength() > 0 ? Shapes.New(GetShapeName(oModelName), true, false) : nullptr;
    if (_opticsModel && _opticsModel->NLevels() > 0)
    {
        _opticsModel->LevelOpaque(0)->MakeCockpit();
        _opticsModel->OrSpecial(BestMipmap | NoDropdown);
        _animFire.Init(_opticsModel, "zasleh", nullptr);
        // diagnostic (2026-10-28): the Arma 1 TOW/Javelin optic draws as black slabs; record the
        // faces of each Arma 1 optic once so the 2D fit can be matched to its geometry
        if (_armaOptics.GetLength() > 0 || strnicmp((const char*)oModelName, "\\ca\\", 4) == 0 ||
            strnicmp((const char*)oModelName, "ca\\", 3) == 0)
        {
            static std::set<std::string> logged;
            const Shape* o = _opticsModel->Level(0);
            if (o && logged.insert((const char*)oModelName).second)
            {
                for (Offset f = o->BeginFaces(); f < o->EndFaces(); o->NextFace(f))
                {
                    const Poly& face = o->Face(f);
                    std::string pts;
                    for (int i = 0; i < face.N(); i++)
                    {
                        const Vector3 v = o->Pos(face.GetVertex(i));
                        pts += fmt::format(" ({:.3f},{:.3f},{:.3f} uv {:.2f},{:.2f})", v.X(), v.Y(), v.Z(),
                                           o->U(face.GetVertex(i)), o->V(face.GetVertex(i)));
                    }
                    const Texture* t = face.GetTexture();
                    LOG_INFO(Graphics, "Arma 1 optic {} face n={} tex={} special={:#x}:{}", (const char*)oModelName,
                             face.N(), t ? (const char*)t->GetName() : "-", face.Special(), pts);
                }
            }
        }
    }

    RStringB cursorName = cls >> "cursor";
    if (cursorName.GetLength() > 0)
    {
        _cursorTexture = GlobLoadTexture(GetPictureName(cursorName));
    }

    cursorName = cls >> "cursorAim";
    if (cursorName.GetLength() > 0)
    {
        _cursorAimTexture = GlobLoadTexture(GetPictureName(cursorName));
    }

    _muzzlePos = VZero;
    _muzzleDir = VForward;

    _cartridgeOutPosIndex = -1;
    _cartridgeOutEndIndex = -1;

    if (weapon->_model)
    {
        Shape* mem = weapon->_model->MemoryLevel();
        if (mem)
        {
            {
                RString pos = cls >> "muzzlePos";
                RString end = cls >> "muzzleEnd";
                _muzzlePos = mem->NamedPosition(pos);
                Vector3Val vEnd = mem->NamedPosition(end);
                _muzzleDir = (_muzzlePos - vEnd);
                _muzzleDir.Normalize();
            }
            {
                RString pos = cls >> "cartridgePos";
                RString end = cls >> "cartridgeVel";

                _cartridgeOutPosIndex = mem->PointIndex(pos);
                _cartridgeOutEndIndex = mem->PointIndex(end);

                _cartridgeOutPos = mem->NamedPosition(pos);
                Vector3 vEnd = mem->NamedPosition(end);
                _cartridgeOutVel = (vEnd - _cartridgeOutPos) * 50;
            }
            _hasArmaEye = _armaCamera.GetLength() > 0 && mem->FindNamedSel(_armaCamera) >= 0;
            if (_hasArmaEye)
                _armaEyePos = mem->NamedPosition(_armaCamera);
        }
    }
}

void MuzzleType::DeinitShape()
{
    _opticsModel.Free();
    _cursorTexture.Free();
    _cursorAimTexture.Free();
    _animFire.Deinit();
}

bool MuzzleType::ModesFit(const MagazineType* type) const
{
    if (!type)
        return false;
    return _a3Modes.Size() > 0 ? type->_modes.Size() > 0 : type->_modes.Size() >= _nModes;
}

const WeaponModeType* MuzzleType::Mode(const MagazineType* type, int mode) const
{
    if (!type || mode < 0)
        return nullptr;
    if (_a3Modes.Size() == 0)
        return mode < type->_modes.Size() ? type->_modes[mode].GetRef() : nullptr;
    if (mode >= _a3Modes.Size() || type->_modes.Size() == 0)
        return nullptr;
    for (const auto& [cached, modes] : _a3ModeCache)
        if (cached == type)
            return modes[mode];
    // built once per magazine fired from this muzzle: the magazine's mode of the same place
    // (its last one when it has fewer) carries the ammunition, the muzzle's the rhythm
    RefArray<WeaponModeType> modes;
    for (int i = 0; i < _a3Modes.Size(); i++)
    {
        const WeaponModeType* base = type->_modes[std::min(i, type->_modes.Size() - 1)];
        Ref<WeaponModeType> own = new WeaponModeType();
        own->InitA3(*base, *_a3Modes[i]);
        modes.Add(own);
    }
    _a3ModeCache.emplace_back(type, modes);
    return _a3ModeCache.back().second[mode];
}

float MuzzleType::InitSpeed(const MagazineType* type) const
{
    const float magazine = type ? type->_initSpeed : 0.0f;
    if (_a3InitSpeed > 0)
        return _a3InitSpeed;
    if (_a3InitSpeed < 0)
        return magazine * -_a3InitSpeed;
    return magazine;
}

const WeaponModeType* Poseidon::SlotMode(const MagazineType* type, const MuzzleType* muzzle, int mode)
{
    if (muzzle)
        return muzzle->Mode(type, mode);
    if (!type || mode < 0 || mode >= type->_modes.Size())
        return nullptr;
    return type->_modes[mode];
}

float Poseidon::SlotInitSpeed(const MagazineType* type, const MuzzleType* muzzle)
{
    if (muzzle)
        return muzzle->InitSpeed(type);
    return type ? type->_initSpeed : 0.0f;
}

bool MuzzleType::CanUse(const MagazineType* type) const
{
    for (int i = 0; i < _magazines.Size(); i++)
    {
        if (_magazines[i] == type)
        {
            return true;
        }
    }
    return false;
}

bool WeaponType::s_anyAnimSet = false;

WeaponType::WeaponType()
{
    _shapeRef = 0;
    _shotFromTurret = false;
}

void WeaponType::InitShape() const
{
    RStringB wModelName = (*_parClass) >> "model";

    if (wModelName.GetLength() > 0)
    {
        bool shadow = true;
        _model = Shapes.New(GetShapeName(wModelName), false, shadow);
        if (_model)
        {
            _model->SetAutoCenter(false);
            _model->CalculateMinMax();
            _animFire.Init(_model, "zasleh", nullptr);
            _magSection.Init(_model, "magazine", nullptr);
            _vbs1rMag = nullptr;
            if (const ParamEntry* mag = _parClass->FindEntry("vbs1rMagModel"))
            {
                RStringB magName = *mag;
                if (magName.GetLength() > 0)
                {
                    _vbs1rMag = Shapes.New(GetShapeName(magName), false, true);
                    if (_vbs1rMag)
                    {
                        _vbs1rMag->SetAutoCenter(false);
                        _vbs1rMag->CalculateMinMax();
                    }
                }
            }
            _hasEyePos = false;
            if (Shape* mem = _model->MemoryLevel(); mem && mem->FindNamedSel("eye") >= 0)
            {
                _eyePos = mem->NamedPosition("eye");
                _hasEyePos = true;
            }

            if (_parClass->FindEntry("revolving") && _parClass->FindEntry("revolvingAxis"))
            {
                RStringB selection = (*_parClass) >> "revolving";
                RStringB axis = (*_parClass) >> "revolvingAxis";
                _revolving.Init(_model, selection, nullptr, axis, nullptr, true);

                _model->AllowAnimation();
            }
        }
    }
    else
    {
        _model = nullptr;
    }
    // Arma 3: its colours (hiddenSelectionsTextures) on a model several classes share. The model's own
    // texture of each selection is noted the first time any class sets up that model -- before anything
    // has drawn it in another class's colour -- and given to classes that name no texture for it.
    _a3Colours.clear();
    if (_model && Arma1Compat::Generation() == 3)
    {
        const std::vector<std::string> names = Arma1Compat::Arma3ModelSelections(wModelName);
        const ParamEntry* a3 =
            names.empty() ? nullptr : Arma1Compat::FindConfigClass("CfgWeapons", Arma1Compat::ScriptClassName(GetName()));
        const ParamEntry* sels = a3 && a3->IsClass() ? a3->FindEntry("hiddenSelections") : nullptr;
        const ParamEntry* texs = a3 && a3->IsClass() ? a3->FindEntry("hiddenSelectionsTextures") : nullptr;
        // "model|selection" -> the model's texture; never destroyed, so no texture is released after the
        // renderer at exit
        static auto& ownTextures = *new std::map<std::string, Ref<Texture>>();
        std::string modelKey = (const char*)wModelName;
        for (char& c : modelKey)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        for (const std::string& name : names)
        {
            A3Colour colour;
            colour.selection.Init(_model, name.c_str(), nullptr);
            auto [own, first] = ownTextures.try_emplace(modelKey + "|" + name);
            if (first)
                own->second = colour.selection.GetTexture(_model);
            for (int i = 0; sels && sels->IsArray() && texs && texs->IsArray() && i < sels->GetSize() &&
                            i < texs->GetSize() && !colour.texture;
                 i++)
            {
                if (stricmp(((RStringB)(*sels)[i]).Data(), name.c_str()) != 0)
                    continue;
                const RStringB path = (*texs)[i];
                const char* p = path.Data();
                if (*p == '\\')
                    p++;
                RString lower = p;
                lower.Lower();
                if (lower.GetLength() > 0)
                    colour.texture = GlobLoadTexture(lower);
            }
            if (!colour.texture)
                colour.texture = own->second;
            if (colour.texture)
                _a3Colours.push_back(colour);
        }
    }
    // Arma 3: the models of what the weapon wears on its slots (optic, pointer, muzzle, bipod)
    _a3Attachments.clear();
    if (const ParamEntry* attachments = _parClass->FindEntry("a3Attachments"); _model && attachments && attachments->IsArray())
    {
        for (int i = 0; i + 2 < attachments->GetSize(); i += 3)
        {
            std::string proxy = (const char*)(RStringB)(*attachments)[i];
            const RStringB model = (*attachments)[i + 1];
            const RStringB item = (*attachments)[i + 2];
            for (char& c : proxy)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            // keep the last two parts of the name ("weapon_slots\top"): the model's proxy
            // names may come with or without the leading folders
            if (const size_t last = proxy.find_last_of('\\'); last != std::string::npos && last > 0)
                if (const size_t before = proxy.find_last_of('\\', last - 1); before != std::string::npos)
                    proxy = proxy.substr(before + 1);
            Ref<LODShapeWithShadow> shape = Shapes.New(GetShapeName(model), false, true);
            if (!shape || proxy.empty())
                continue;
            shape->SetAutoCenter(false);
            shape->CalculateMinMax();
            _a3Attachments.push_back({RString(proxy.c_str()), shape, RString(item)});
        }
    }
}

void WeaponType::DeinitShape() const
{
    _a3Attachments.clear();
    _a3Colours.clear();
    _model.Free();
    _animFire.Deinit();
    _revolving.Deinit();
    _magSection.Deinit();
    _vbs1rMag.Free();
}

void WeaponType::ShapeAddRef() const
{
    if (_shapeRef++ == 0)
    {
        InitShape();
        for (int j = 0; j < _muzzles.Size(); j++)
        {
            MuzzleType* muzzle = _muzzles[j];
            muzzle->InitShape(this);
        }
    }
}

void WeaponType::ShapeRelease() const
{
    if (--_shapeRef == 0)
    {
        DeinitShape();
        for (int j = 0; j < _muzzles.Size(); j++)
        {
            MuzzleType* muzzle = _muzzles[j];
            muzzle->DeinitShape();
        }
    }
}

RStringB WeaponType::GetPictureName() const
{
    return _picName.GetLength() > 0 ? _picName : GetName();
}

bool WeaponType::IsBinocular() const
{
    if ((_weaponType & MaskSlotBinocular) == 0)
        return false;

    // 2.01 feature. Allow assigning "isBinocular = 1" to define many binoculars
    {
        const ParamEntry* param = _parClass->FindEntry("isBinocular");
        if (param && (param->IsFloatValue() || param->IsIntValue()) && 1.0f == (float)*param)
            return true;
    }

    return stricmp(GetName(), "binocular") == 0;
}

// The hand proxies carry any item in the binocular slot. Several classes can
// occupy it at once, so the Binocular takes precedence over the others.
const WeaponType* Poseidon::FindBinocularWeapon(const RefArray<WeaponType>& weapons)
{
    const WeaponType* slotItem = nullptr;
    for (int i = 0; i < weapons.Size(); i++)
    {
        const WeaponType* weapon = weapons[i];
        if (!weapon || (weapon->_weaponType & MaskSlotBinocular) == 0)
        {
            continue;
        }
        if (weapon->IsBinocular())
        {
            return weapon;
        }
        if (!slotItem)
        {
            slotItem = weapon;
        }
    }
    return slotItem;
}

void WeaponType::Init(const char* name)
{
    const ParamEntry& cls = Pars >> "CfgWeapons" >> name;

    _parClass = &cls;

    _scope = cls >> "scopeWeapon";
    _displayName.Bind(cls >> "displayName");
    _weaponType = cls >> "weaponType";
    _picName = cls >> "picture";
    if (const ParamEntry* set = cls.FindEntry("vbs1rAnimSet"); set && !set->IsClass() && !set->IsArray())
    {
        _vbs1rAnimSet = *set;
        s_anyAnimSet = s_anyAnimSet || _vbs1rAnimSet.GetLength() > 0;
    }
    _reloadMove = RString();
    for (const char* key : {"vbs1rReloadMove", "reloadGesture", "reloadAction"})
    {
        // a move NAME: OFP's reloadAction is on the magazine and is a number, Arma 2/3 put a name on the weapon
        if (const ParamEntry* move = cls.FindEntry(key); move && move->IsTextValue())
        {
            _reloadMove = RString((RStringB)*move);
            if (_reloadMove.GetLength() > 0)
                break;
        }
    }

    const ParamEntry* entry = cls.FindEntry("shotFromTurret");
    if (entry)
    {
        _shotFromTurret = *entry;
    }
    else
    {
        _shotFromTurret = false;
    }

    RString picture;
    entry = cls.FindEntry("uiPicture");
    if (entry)
    {
        picture = *entry;
    }
    if (picture.GetLength() > 0)
    {
        _picture = GlobLoadTexture(::GetPictureName(picture));
    }

    entry = cls.FindEntry("canDrop");
    if (entry)
    {
        _canDrop = *entry;
    }
    else
    {
        _canDrop = true;
    }

    entry = cls.FindEntry("dexterity");
    if (entry)
    {
        _dexterity = *entry;
    }
    else
    {
        _dexterity = 1;
    }

    entry = cls.FindEntry("valueWeapon");
    if (entry)
    {
        _value = *entry;
    }
    else
    {
        _value = 1;
    }

    int n = (cls >> "muzzles").GetSize();
    _muzzles.Resize(n);
    for (int i = 0; i < n; i++)
    {
        _muzzles[i] = new MuzzleType();
        RStringB muzzle = (cls >> "muzzles")[i];
        if (stricmp(muzzle, "this") == 0)
        {
            _muzzles[i]->Init(cls, this);
        }
        else
        {
            _muzzles[i]->Init(cls >> muzzle, this);
        }
    }
    // An Arma 2 weapon on a CWA weapon with several muzzles (the M4A1 HWS GL on
    // M16GrenadeLauncher, C2B) declares its 3D sights on itself, where the inherited
    // muzzle classes do not see them: the first muzzle, the rifle, looks through them.
    if (n > 1 && stricmp((RStringB)(cls >> "muzzles")[0], "this") != 0)
        if (const ParamEntry* optics3D = cls.FindEntry("optics3D"); optics3D && (int)*optics3D != 0)
        {
            MuzzleType* rifle = _muzzles[0];
            rifle->_optics3D = true;
            const auto take = [&](const char* key, float& value) {
                if (const ParamEntry* e = cls.FindEntry(key); e && !e->IsClass() && !e->IsArray())
                    value = (float)*e;
            };
            take("opticsZoomMin", rifle->_opticsZoomMin);
            take("opticsZoomMax", rifle->_opticsZoomMax);
            take("opticsZoomInit", rifle->_opticsZoomInit);
            take("distanceZoomMin", rifle->_distanceZoomMin);
            take("distanceZoomMax", rifle->_distanceZoomMax);
        }
    // --arma1: each muzzle looks through the Arma 1 muzzle's own sight -- the ACOG rifles'
    // rifle muzzle through optika_ACOG (Arma 1's 2D scope; the M16A4 ACOG GL's view was
    // blocked by its own 3D model, the M4A1 M203 ACOG showed CWA's sight), the M203 from
    // "GL eye" along the weapon
    if (n > 1)
        for (int i = 0; i < n; i++)
        {
            const Arma1Compat::Arma1Sight sight = Arma1Compat::Arma1MuzzleSight(GetName(), i);
            if (!sight.valid)
                continue;
            MuzzleType* m = _muzzles[i];
            if (!sight.optics.empty())
            {
                m->_armaOptics = sight.optics.c_str();
                m->_optics3D = false;
            }
            else if (!sight.camera.empty())
            {
                m->_armaCamera = sight.camera.c_str();
                m->_optics3D = true;
            }
            if (sight.zoomInit > 0)
                m->_opticsZoomInit = sight.zoomInit;
            if (sight.zoomMin > 0)
                m->_opticsZoomMin = sight.zoomMin;
            if (sight.zoomMax > 0)
                m->_opticsZoomMax = sight.zoomMax;
        }
}

LSError WeaponType::Serialize(ParamArchive& ar)
{
    if (ar.IsSaving())
    {
        RString name = GetName();
        PARAM_CHECK(ar.Serialize("name", name, 1));
    }
    return LSOK;
}

WeaponType* WeaponType::CreateObject(ParamArchive& ar)
{
    RString name;
    if (ar.Serialize("name", name, 1) != LSOK)
    {
        return nullptr;
    }
    if (name.GetLength() == 0)
    {
        return nullptr;
    }
    return WeaponTypes.New(name);
}

DEFINE_FAST_ALLOCATOR(Magazine)

Magazine::Magazine(const MagazineType* type) : _type(const_cast<MagazineType*>(type))
{
    _ammo = 0;
    _reload = 0;
    _reloadMagazine = 0;
    _burstLeft = 0;

    _creator = GetNetworkManager().GetPlayer();
    _id = GWorld->GetMagazineID();
    if (_type)
    {
        _type->AmmoAddRef();
    }
}

Magazine::~Magazine()
{
    if (_type)
    {
        _type->AmmoRelease();
    }
}

Magazine* Magazine::CreateObject(ParamArchive& ar)
{
    MagazineType* type = nullptr;
    RString name;
    if (ar.Serialize("type", name, 1) != LSOK)
    {
        return nullptr;
    }
    if (name.GetLength() > 0)
    {
        type = MagazineTypes.New(name);
    }
    return new Magazine(type);
};

LSError Magazine::Serialize(ParamArchive& ar)
{
    if (ar.IsSaving())
    {
        RString name = _type ? _type->GetName() : "";
        PARAM_CHECK(ar.Serialize("type", name, 1));
    }
    {
        int ammo = _ammo;
        PARAM_CHECK(ar.Serialize("ammo", ammo, 1, 0));
        _ammo = ammo;
    }
    PARAM_CHECK(ar.Serialize("burstLeft", _burstLeft, 1, 0));
    PARAM_CHECK(ar.Serialize("reload", _reload, 1, 0));
    PARAM_CHECK(ar.Serialize("reloadMagazine", _reloadMagazine, 1, 0));
    if (!IS_UNIT_STATUS_BRANCH(ar.GetArVersion()))
    {
        // for SaveStatus / LoadStatus leave id unchanged (avoid collision with existing id)
        PARAM_CHECK(ar.Serialize("creator", _creator, 1, 0));
        PARAM_CHECK(ar.Serialize("id", _id, 1, 0));
    }
    return LSOK;
}

IndicesMagazine::IndicesMagazine()
{
    type = -1;
    ammo = -1;
    burstLeft = -1;
    reload = -1;
    reloadMagazine = -1;
    creator = -1;
    id = -1;
}

void IndicesMagazine::Scan(NetworkMessageFormatBase* format){SCAN(type) SCAN(ammo) SCAN(burstLeft) SCAN(reload)
                                                                 SCAN(reloadMagazine) SCAN(creator) SCAN(id)}

NetworkMessageIndices* GetIndicesMagazine()
{
    return new IndicesMagazine();
}

NetworkMessageFormat& Magazine::CreateFormat(NetworkMessageClass cls, NetworkMessageFormat& format)
{
    format.Add("type", NDTString, NCTDefault, DEFVALUE(RString, ""), DOC_MSG("Magazine type"));
    format.Add("ammo", NDTInteger, NCTSmallUnsigned, DEFVALUE(int, 0), DOC_MSG("Ammo count"));
    format.Add("burstLeft", NDTInteger, NCTSmallUnsigned, DEFVALUE(int, 0),
               DOC_MSG("How many shots are there in the burst (auto fired)"));
    format.Add("reload", NDTFloat, NCTNone, DEFVALUE(float, 0), DOC_MSG("Time rest to reload shot"));
    format.Add("reloadMagazine", NDTFloat, NCTNone, DEFVALUE(float, 0), DOC_MSG("Time rest to reload magazine"));
    format.Add("creator", NDTInteger, NCTNone, DEFVALUE(int, 0), DOC_MSG("Network ID of magazine"));
    format.Add("id", NDTInteger, NCTSmallUnsigned, DEFVALUE(int, 0), DOC_MSG("Network ID of magazine"));
    return format;
}

Magazine* Magazine::CreateObject(NetworkMessageContext& ctx)
{
    PoseidonAssert(dynamic_cast<const IndicesMagazine*>(ctx.GetIndices())) const IndicesMagazine* indices =
        static_cast<const IndicesMagazine*>(ctx.GetIndices());

    MagazineType* type = nullptr;
    RString name;
    if (ctx.IdxTransfer(indices->type, name) != TMOK)
    {
        return nullptr;
    }
    if (name.GetLength() > 0)
    {
        type = MagazineTypes.New(name);
    }
    return new Magazine(type);
}

TMError Magazine::TransferMsg(NetworkMessageContext& ctx)
{
    PoseidonAssert(dynamic_cast<const IndicesMagazine*>(ctx.GetIndices())) const IndicesMagazine* indices =
        static_cast<const IndicesMagazine*>(ctx.GetIndices());

    if (ctx.IsSending())
    {
        RString name = _type ? _type->GetName() : "";
        TMCHECK(ctx.IdxTransfer(indices->type, name))
    }
    int ammo = _ammo;
    TMCHECK(ctx.IdxTransfer(indices->ammo, ammo))
    _ammo = ammo;
    ITRANSF(burstLeft)
    ITRANSF(reload)
    ITRANSF(reloadMagazine)
    ITRANSF(creator)
    ITRANSF(id)
    return TMOK;
}

MagazineSlot::MagazineSlot()
{
    _mode = 0;
}

int EntityAIType::AddWeapon(RStringB name)
{
    Ref<WeaponType> weapon = WeaponTypes.New(name);
    return _weapons.Add(weapon);
}

int EntityAIType::AddMagazine(RStringB name)
{
    Ref<MagazineType> magazine = MagazineTypes.New(name);
    return _magazines.Add(magazine);
}

bool EntityAI::FindWeapon(int weapon, int& slot, int& mode) const
{
    slot = 0;
    mode = weapon;
    for (int i = 0; i < _weapons.Size(); i++)
    {
        const WeaponType* w = _weapons[i];
        for (int j = 0; j < w->_muzzles.Size(); j++)
        {
            int n = w->_muzzles[j]->_nModes;
            if (mode < n)
            {
                return true;
            }

            slot++;
            mode -= n;
        }
    }
    return false;
}

namespace Poseidon
{
MagazineTypeBank MagazineTypes;
WeaponTypeBank WeaponTypes;
} // namespace Poseidon
