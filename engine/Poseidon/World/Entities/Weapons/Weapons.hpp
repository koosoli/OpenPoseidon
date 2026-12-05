#pragma once

#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/ParamFile/LocalizedString.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Simulation/Animation/Animation.hpp>
#include <memory>
#include <vector>


namespace Poseidon
{
enum AmmoSimulation
{ // basic ammo types
	AmmoNone,
	AmmoShotShell,
	AmmoShotMissile,
	AmmoShotRocket,
	AmmoShotBullet,
	AmmoShotIlluminating,
	AmmoShotSmoke,
	AmmoShotTimeBomb,
	AmmoShotPipeBomb,
	AmmoShotMine,
	AmmoShotStroke,
	AmmoShotLaser,
};

struct SoundProbab: public SoundPars
{
	float _probability;
};

class RandomSound
{
	AutoArray<SoundProbab> _pars;

	public:
	void Load( const ParamEntry &base, const char *name );
	const SoundPars &SelectSound( float probab ) const;
	int Size() const {return _pars.Size();}
};

class AmmoType: public VehicleNonAIType
{
	typedef VehicleNonAIType base;

	public:
	float hit,indirectHit,indirectHitRange;
	float minRange,minRangeProbab;
	float midRange,midRangeProbab;
	float maxRange,maxRangeProbab;

	float invMidRangeMinusMinRange; // precalculated inverse
	float invMidRangeMinusMaxRange;

	float maxControlRange;
	float maneuvrability;
	float initTime;
	float thrustTime;
	float thrust;
	float sideAirFriction;

	float cost;
	float maxSpeed;
	float simulationStep;
	bool irLock;
	bool laserLock;
	bool airLock;
	bool manualControl;
	bool explosive;

	/// Fuse delay in seconds, or 0 for a round that detonates on contact.
	///
	/// ABSENT from stock CWA content: 2001 hand grenades explode the instant they
	/// touch anything, and no CfgAmmo class declares this. It therefore defaults to
	/// 0, and 0 IS the old behaviour -- a round only gains a fuse if its config
	/// asks for one. That keeps every existing mission and every upstream config
	/// working unchanged, which matters more here than a nicer default.
	float explosionTime;
	/// AI-XRAY-003: thrown by hand -- some magazine fires it slower than 30 m/s as a shell (the engine's
	/// hand-grenade test), set by MagazineType::Init. Such a round gets GrenadeFuse's hand-grenade fuse when
	/// it declares no explosionTime of its own.
	bool thrown = false;
	/// Arma 3 (config a3TypicalSpeed, written by the Arma 3 ammunition importer): the speed at
	/// which `hit` applies in full; a slower round hits by speed / a3TypicalSpeed (Arma 3's
	/// typicalSpeed). 0: always in full, as every CWA round.
	float a3TypicalSpeed = 0;

	Ref<Texture> _texture;
	AmmoSimulation _simulation;
	Ref<VehicleType> _cartridgeType;
	Ref<LODShapeWithShadow> _proxyShape; // proxy drawn on vehicle

	PackedColor _tracerColor;
	PackedColor _tracerColorR; // tracer color in realistic mode
	int _tracerEvery = 0; // CfgAmmo tracerEvery: one round in N is a tracer (0 = not set; see Shots.cpp)

	float audibleFire;
	float visibleFire;
	float visibleFireTime;

	RandomSound _hitGround;
	RandomSound _hitMan;
	RandomSound _hitArmor;
	RandomSound _hitBuilding;

	SoundPars _soundFly;
	SoundPars _soundEngine;
	// Arma 3: a round passing the listener -- the fly-by whoosh (a3FlyBy[]) and the supersonic
	// crack near and far (a3CrackNear[], a3CrackFar[]); empty for anything else (ShotBullet::Sound)
	RandomSound _a3FlyBy;
	RandomSound _a3HitGroundHard; // Arma 3: stone and gravel (a3HitGroundHard[])
	RandomSound _a3HitWood;       // Arma 3: a tree (a3HitWood[])
	SoundPars _a3CrackNear;
	SoundPars _a3CrackFar;
	
	RString _defaultMagazine;
	
	AmmoType( const ParamEntry *name );

	void InitShape() override;
	void DeinitShape() override;

	void Load(const ParamEntry &par) override;

	const ParamEntry &ParClass() const {return *_par;}
	const ParamEntry &ParClass( const char *name ) const
	{
		return (*_par)>>name;
	}
};

class WeaponModeType : public RefCount
{
public:
	InitPtr<const ParamEntry> _parClass;
	Ref<const AmmoType> _ammo;
	LocalizedString _displayName;
	int _mult;
	int _burst;
	SoundPars _sound;
	bool _soundContinuous = false;
	float _reloadTime;
	float _dispersion;
	int _ffCount;
	RStringB _recoilName;
	bool _autoFire = false;
	float _aiRateOfFire;
	float _aiRateOfFireDistance;

	bool _useAction = false;
	RString _useActionTitle;

public:
	WeaponModeType();
	void Init(const ParamEntry &cls);
	// Arma 3: a copy of `base` (its ammunition, sound, AI values) that fires with the rate,
	// spread and burst of the Arma 3 mode `own` (MuzzleType::_a3Modes)
	void InitA3(const WeaponModeType &base, const WeaponModeType &own);
	const RStringB &GetName() const {return _parClass->GetName();}
	RStringB GetDisplayName() const {return _displayName;}
};

DECL_ENUM(ManAction) // enum is defined as Poseidon::ManAction (ManActs.hpp); keep the fwd-decl in Poseidon
class MagazineType : public RefCount
{
public:
	InitPtr<const ParamEntry> _parClass;
	int _scope;
	LocalizedString _displayName;
	RStringB _picName;
	RStringB _shortName;
	RStringB _nameSound;
	int _magazineType;
	int _maxAmmo;
	float _maxLeadSpeed;
	float _initSpeed;
	float _invInitSpeed;
	// (OP) config opRecoil: the momentum (N s) each shot pushes the firing vehicle back by, along the shot (0: none).
	// The A-10's GAU-8 (owner, 2026-11-02: "does the board gun of the a10 work? if yes should it not slow down the
	// vehicle because of physics?"); EntityAI::FireMGun
	float _opRecoil = 0;
	float _value; // used in MP to decide which body to hide
	RefArray<WeaponModeType> _modes;

	ManAction _reloadAction;
	// VBS1R (M203): this magazine's own reload move, by name (vbs1rReloadMove) - the barrel slides open, a round in,
	// shut - played like the rifle magazine's on the upper body; empty = _reloadAction
	RString _vbs1rReloadMove;
	mutable Ref<LODShapeWithShadow> _model;
	mutable AnimationAnimatedTexture _animFire;
	mutable int _modelRefCount;

	mutable Ref<LODShapeWithShadow> _modelMagazine;
	mutable int _magazineShapeRef;

	bool _useAction;
	RString _useActionTitle;
	
public:
	MagazineType();
	void Init(const char *name);
	const RStringB &GetName() const {return _parClass->GetName();}
	RStringB GetPictureName() const;

	void InitShape() const;
	void DeinitShape() const;

	void AmmoAddRef() const;
	void AmmoRelease() const;

	void InitMagazineShape() const;
	void DeinitMagazineShape() const;

	void MagazineShapeAddRef() const;
	void MagazineShapeRelease() const;

	LSError Serialize(ParamArchive &ar);
	static MagazineType *CreateObject(ParamArchive &ar);


	RStringB GetDisplayName() const {return _displayName;}
	RStringB GetNameSound() const {return _nameSound;}
};

class WeaponType;
struct A3ShotLayers; // A3ShotLayers.hpp

class MuzzleType : public RefCount
{
public:
	InitPtr<const ParamEntry> _parClass;
	LocalizedString _displayName;
	float _magazineReloadTime;
	SoundPars _sound;
	// The shot of this weapon whatever magazine it fires (a3SoundShot[]): an Arma 3 weapon on a
	// CWA carrier fires the carrier's magazines, whose modes hold the CWA shot sound.
	SoundPars _shotSound;
	// Arma 3: its shot through a silencer (a3SoundShotSilenced), empty when it has none
	SoundPars _shotSoundSilenced;
	// Arma 3: every layer of that shot, plain and through a silencer (a3ShotLayers[] /
	// a3ShotLayersSilenced[], A3ShotLayers.hpp); null when the weapon has none
	std::shared_ptr<const A3ShotLayers> _a3Layers;
	std::shared_ptr<const A3ShotLayers> _a3LayersSilenced;
	// Arma's shot sounds are one round each and play for every round of a burst or a
	// belt, each its own voice (Arma 1's soundBurst=0, soundContinuous=0). CWA's burst and
	// MG samples hold the whole burst or loop, so CWA plays them once or loops one voice.
	bool _shotPerRound = false;
	// An Arma 2 weapon's own recoil curves (a2Recoil[]={single, auto}, CfgRecoils names): CWA
	// keeps recoil on the magazine's modes, which belong to the CWA carrier.
	RStringB _a2Recoil;
	RStringB _a2RecoilAuto;
	SoundPars _reloadSound;
	SoundPars _reloadMagazineSound;
	float _reloadSoundDuration;
	float _reloadMagazineSoundDuration;
	float _aiDispersionCoefX;
	float _aiDispersionCoefY;

	bool _soundContinuous;
	bool _enableAttack;
	bool _optics;
	bool _showEmpty;
	bool _autoReload;
	bool _backgroundReload;
	bool _opticsFlare;
	bool _forceOptics;
	// Arma 2 3D sights: the aiming view looks along the weapon from its model's "eye"
	// memory point (WeaponType::_eyePos) instead of over _opticsModel. `optics3D=1`,
	// written by the Arma 2 weapon importer; _opticsModel stays as the fallback.
	bool _optics3D = false;
	float _opticsZoomInit = -1.0f; // initial aiming field of view; <= 0 keeps the engine default
	// --arma1, a weapon of several muzzles: the Arma 1 muzzle's own sight. _armaOptics its 2D
	// modelOptics (the M4A1 M203 ACOG's rifle muzzle: optika_ACOG), _armaCamera the memory
	// point its 3D sight looks from (its M203: "GL eye"); both empty for every other weapon.
	RString _armaOptics;
	RString _armaCamera;
	mutable Vector3 _armaEyePos;
	mutable bool _hasArmaEye = false;

	int _canBeLocked;
	int _primary;

	float _opticsZoomMin,_opticsZoomMax;
	float _distanceZoomMin,_distanceZoomMax;

	Ref<LODShapeWithShadow> _opticsModel;
	Ref<Texture> _cursorTexture;
	Ref<Texture> _cursorAimTexture;

	AnimationAnimatedTexture _animFire;

	Vector3 _muzzlePos, _muzzleDir;
	Vector3 _cartridgeOutPos, _cartridgeOutVel;
	int _cartridgeOutPosIndex, _cartridgeOutEndIndex;

	int _nModes;
	// Arma 3 (OP_A3_FIREMODES=0 off): the weapon's own fire modes and muzzle velocity from its
	// generated class (OpA3Muzzle<index>). CWA keeps fire modes on the magazine, whose modes
	// belong to the CWA carrier; an Arma 3 magazine fits several weapons with different modes
	// (the MX and the MX SW share 6.5 mm magazines), so the muzzle carries them and Mode() lays
	// them over whatever magazine it fires. Empty for every other muzzle.
	RefArray<WeaponModeType> _a3Modes;
	// its muzzle velocity: > 0 metres a second whatever the magazine says, < 0 a factor on the
	// magazine's initSpeed, 0 the magazine's (Arma 3's CfgWeapons initSpeed)
	float _a3InitSpeed = 0;
	mutable std::vector<std::pair<const MagazineType *, RefArray<WeaponModeType>>> _a3ModeCache;
	RefArray<MagazineType> _magazines;
	Ref<MagazineType> _typicalMagazine;

public:
	MuzzleType();
	~MuzzleType() override;

	void Init(const ParamEntry &cls, const WeaponType *weapon);
	void InitShape(const WeaponType *weapon);
	void DeinitShape();

	bool CanUse(const MagazineType *type) const;
	// fire mode `mode` of this muzzle with a magazine of `type` (nullptr when out of range)
	const WeaponModeType *Mode(const MagazineType *type, int mode) const;
	// does `type` have a mode for every mode slot of this muzzle?
	bool ModesFit(const MagazineType *type) const;
	// muzzle velocity of a round of `type` fired from this muzzle
	float InitSpeed(const MagazineType *type) const;

	const RStringB &GetName() const {return _parClass->GetName();}
	RStringB GetDisplayName() const {return _displayName;}
};

#define MaskSlotPrimary			0x00000001	// primary weapons
#define MaskSlotSecondary		0x00000010	// secondary weapons
#define MaskSlotItem				0x00000F00	// items
#define MaskSlotBinocular		0x00003000	// binocular
#define MaskHardMounted			0x00010000	// hard mounted
#define MaskSlotHandGun			0x00000002	// hand gun
#define MaskSlotHandGunItem	0x000000E0	// hand gun magazines
// --arma1: eight more hand gun magazine slots on a man. Arma 1 carries eight pistol
// magazines (CWA four) and the three bits above hold seven; bit 0x4 is free in CWA (Arma 1's
// launcher bit, which the importer rewrites as CWA's 0x10). Never set on a magazine.
#define MaskSlotHandGunItemHigh	0x00000004

inline int GetItemSlotsCount(int slots)
{
	return (slots & MaskSlotItem) >> 8;	// =  / 0x0100 
}

inline int GetHandGunItemSlotsCount(int slots)
{
	return ((slots & MaskSlotHandGunItem) >> 5) + ((slots & MaskSlotHandGunItemHigh) ? 8 : 0);	// =  / 0x0020
}

class WeaponType : public RefCount
{
public:
	InitPtr<const ParamEntry> _parClass;
	int _scope;
	LocalizedString _displayName;
	RStringB _picName;
	Ref<Texture> _picture;
	int _weaponType;
	bool _shotFromTurret;
	bool _canDrop;
	float _dexterity;
	float _value; // used in MP to decide which body to hide
	RefArray<MuzzleType> _muzzles;

	mutable Ref<LODShapeWithShadow> _model;
	mutable AnimationAnimatedTexture _animFire;
	mutable int _shapeRef;
	// _model's "eye" memory point (Arma 2 weapons): where a 3D-sighted muzzle looks from
	mutable Vector3 _eyePos;
	mutable bool _hasEyePos = false;

	mutable AnimationRotation _revolving;

	// VBS1R weapon animations (ManAnimSets.hpp; ported from VBS1 Remastered): the soldier plays the
	// animation set named here (CfgVBS1RAnimSets) while this is his primary weapon, and a reload that
	// moves the magazine (bone "vbs1r_mag") draws _vbs1rMag on the bone while the model's own
	// "magazine" section is hidden. _reloadMove: the name of the move this weapon's reload plays
	// (vbs1rReloadMove, or an Arma 2/3 weapon's reloadAction / reloadGesture given as a move name)
	// instead of the magazine's reloadAction number; empty = the magazine's.
	RStringB _vbs1rAnimSet;
	RString _reloadMove;
	mutable Ref<LODShapeWithShadow> _vbs1rMag;
	mutable AnimationSection _magSection;
	// any weapon class loaded so far names an animation set: until one does, a soldier's moves
	// skip the set lookup altogether
	static bool s_anyAnimSet;

	// Arma 3: what the weapon wears on its slots (a3Attachments[] = {"slot proxy", "model", "item", ...},
	// its LinkedItems' optic, pointer, muzzle device and bipod), drawn at the model's slot proxies
	// (Man::DrawProxies). `proxy` is the tail of the proxy's name, lower case ("weapon_slots\top").
	struct A3Attachment
	{
		RString proxy;
		Ref<LODShapeWithShadow> shape;
		RString item; // its Arma 3 class (weaponAccessories)
	};
	mutable std::vector<A3Attachment> _a3Attachments;
	// Arma 3: the colours of this class on a model several classes share (MX and MX Black): every
	// hidden selection any class gives that model, with this class's hiddenSelectionsTextures[] entry
	// or else the model's own texture. Set before each draw (Man::DrawProxies), so one class's colour
	// does not stay on the next man's. Empty for a model no Arma 3 class colours.
	struct A3Colour
	{
		AnimationSection selection;
		Ref<Texture> texture;
	};
	mutable std::vector<A3Colour> _a3Colours;

public:
	WeaponType();
	void Init(const char *name);
	const RStringB &GetName() const {return _parClass->GetName();}
	bool IsBinocular() const;
	RStringB GetPictureName() const;
	Texture *GetPicture() const {return _picture;}

	RStringB GetDisplayName() const {return _displayName;}

	LSError Serialize(ParamArchive &ar);
	static WeaponType *CreateObject(ParamArchive &ar);

	void ShapeAddRef() const;
	void ShapeRelease() const;
	void InitShape() const;
	void DeinitShape() const;
};

const WeaponType *FindBinocularWeapon(const RefArray<WeaponType> &weapons);

typedef BankInitArray<MagazineType> MagazineTypeBank;
typedef BankInitArray<WeaponType> WeaponTypeBank;

extern MagazineTypeBank MagazineTypes;
extern WeaponTypeBank WeaponTypes;

// Every muzzle already built that takes `baseMagazine` also takes `magazine` from now on
// (--arma1: a generated A1x_ magazine of another round count on a CWA magazine).
void AddMagazineToMuzzlesTaking(const char* baseMagazine, const char* magazine);

// The fire mode a magazine slot fires with: the muzzle's (Arma 3) or the magazine's.
const WeaponModeType *SlotMode(const MagazineType *type, const MuzzleType *muzzle, int mode);
// The muzzle velocity a magazine slot fires with.
float SlotInitSpeed(const MagazineType *type, const MuzzleType *muzzle);

} // namespace Poseidon
namespace Poseidon::Foundation {
    template class Ref<WeaponModeType>;
    template class Ref<MuzzleType>;
    template class Ref<WeaponType>;
} // namespace Poseidon::Foundation

