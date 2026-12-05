#pragma once
#include <Poseidon/AI/InfantryCombat.hpp>

#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Vehicles/CargoWeaponSeats.hpp>
#include <Poseidon/World/Simulation/Animation/Animation.hpp>
#include <Poseidon/AI/AI.hpp>
#include <Poseidon/World/Entities/Infantry/Head.hpp>

#include <Poseidon/Core/DynEnum.hpp>
#include <string>
#include <vector>

#include <Poseidon/World/Simulation/Animation/RtAnimation.hpp>
#include <Poseidon/World/Simulation/Animation/CorpsePose.hpp>
#include <Poseidon/World/Simulation/Animation/CorrectedCorpsePose.hpp>
#include <memory>
#include <Poseidon/World/Simulation/EnvTracker.hpp>
#include <Poseidon/World/Entities/Infantry/ManActs.hpp>
#include <Poseidon/World/Entities/Infantry/Wounds.hpp>
#include <Poseidon/World/Entities/Infantry/FootstepWater.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>

namespace Poseidon
{
DEFINE_ENUM_BEG(MoveId)
	MoveIdNone=-1
DEFINE_ENUM_END(MoveId)

class MotionType;
class AIGroup;
class Ship;
struct CargoWeaponSeat;

float SoldierStealthStanceExposure(AIGroup* group, bool holdingFire, int x, int z);


struct MotionPathItem
{
	MoveId id;
	Ref<ActionContextBase> context;

	MotionPathItem(MoveId i, ActionContextBase *c=nullptr)
	{id = i; context = c;}
};

class MotionPath: public AutoArray<MotionPathItem>
{
	public:
	MotionPath();
	~MotionPath();
};


struct ActionMapName
{
	const ParamEntry *entry;
	const MotionType *motion;
};

class ActionMap: public RefCount
{
	MoveId _actions[ManActN];
	ActionMapName _name;

	// min is most combat, max is most safe
	int _upDegree;
	float _turnSpeed;
	float _limitFast;

	public:
	ActionMap( const ActionMapName &name );
	const ActionMapName &GetName() const {return _name;}
	MoveId GetAction( ManAction act ) const {return _actions[act];}
	int GetUpDegree() const {return _upDegree;}
	float GetTurnSpeed() const {return _turnSpeed;}
	float GetLimitFast() const {return _limitFast;}

	USE_FAST_ALLOCATOR
};

class ActionVehMap
{
	AutoArray<MoveId> _actionMoves;

	public:
	ActionVehMap();
	void Load(const MotionType *motion, const ParamEntry &map);
	int GetMaxAction() const {return _actionMoves.Size();}
	MoveId GetAction( ManVehAction act ) const {return _actionMoves[act];}
};

template<>
struct BankTraits<ActionMap>
{
	typedef const ActionMapName &NameType;
	static int CompareNames( NameType n1, NameType n2 )
	{
		if (n1.entry!=n2.entry) return 1;
		if (n1.motion!=n2.motion) return 1;
		return 0;
	}
	typedef RefArray<ActionMap> ContainerType;
};

typedef Foundation::MemAllocSA BlendAnimSelectionsStorage;

class BlendAnimSelections: public StaticArrayAuto<BlendAnimInfo>
{
	public:
	BlendAnimSelections();
	void Load( Skeleton *skelet, const ParamEntry &cfg );
	void AddOther( const BlendAnimSelections &src, float factor );
};

struct BlendAnimTypeName
{
	const MotionType *motion;
	const ParamEntry *cfg;
};

class BlendAnimType: public RemoveLinks, public BlendAnimSelections
{
	BlendAnimTypeName _name;

	public:
	BlendAnimType(const BlendAnimTypeName &name);
	const BlendAnimTypeName &GetName() {return _name;}
};

template <>
struct BankTraits<BlendAnimType>
{
	typedef const BlendAnimTypeName &NameType;
	static int CompareNames( BlendAnimTypeName n1, BlendAnimTypeName n2 )
	{
		return n1.motion!=n2.motion || n1.cfg!=n2.cfg;
	}
	typedef LinkArray<BlendAnimType> ContainerType;
};

typedef BankArray<BlendAnimType> BlendAnimTypes;
extern BlendAnimTypes GBlendAnimTypes;

struct MoveVariant
{
	MoveId _move;
	float _probab;
};

class MoveInfo
{
	Ref<AnimationRT> _move;
	Ref<ActionMap> _actions;
	MotionType *_motion;
	bool _disableWeapons;
	bool _enableOptics;
	bool _disableWeaponsLong;
	bool _showWeaponAim;
	bool _onLandBeg,_onLandEnd; // copy surface direction
	bool _enableMissile;
	bool _enableBinocular;
	bool _enableFistStroke;
	bool _enableGunStroke;
	bool _showItemInHand;
	bool _showItemInRightHand;
	bool _showHandGun;
	bool _terminal;
	bool _onLadder;

	float _speed;
	float _duty;
	float _relSpeedMin,_relSpeedMax;
	float _interpolSpeed;
	float _visibleSize;
	float _aimPrecision;

	bool _soundEnabled;
	bool _interpolRestart;

	RStringB _soundOverride; // default - no override
	float _soundEdge1,_soundEdge2; // in what relative positions sound should start

	Ref<BlendAnimType> _aiming;
	Ref<BlendAnimType> _legs;
	Ref<BlendAnimType> _head;
	float _limitGunMovement;

	AutoArray<MoveVariant> _variantsPlayer; // random variants
	AutoArray<MoveVariant> _variantsAI;
	MoveId _equivalentTo;
	float _variantAfterMin; // how long should we wait before playing variant
	float _variantAfterMid;
	float _variantAfterMax;

	public:
	MoveInfo( MotionType *motion, const ParamEntry &entry );

	__forceinline operator AnimationRT *() const {return _move;}
	__forceinline AnimationRT *operator ->() const {return _move;}
	__forceinline ActionMap *GetActionMap() const {return _actions;}
	__forceinline bool WeaponsDisabled() const {return _disableWeapons;}	
	__forceinline bool EnableOptics() const {return _enableOptics;}
	__forceinline bool DisableWeaponsLong() const {return _disableWeaponsLong;}
	__forceinline bool ShowWeaponAim() const {return _showWeaponAim;}
	__forceinline bool MissileEnabled() const {return _enableMissile;}
	__forceinline bool EnableBinocular() const {return _enableBinocular;}
	__forceinline bool EnableGunStroke() const {return _enableGunStroke;}
	__forceinline bool EnableFistStroke() const {return _enableFistStroke;}
	__forceinline bool ShowItemInHand() const {return _showItemInHand;}
	__forceinline bool ShowItemInRightHand() const {return _showItemInRightHand;}
	__forceinline bool ShowHandGun() const {return _showHandGun;}

	__forceinline bool GetTerminal() const {return _terminal;}

	__forceinline bool OnLadder() const {return _onLadder;}
	
	__forceinline bool OnLandBeg() const {return _onLandBeg;}
	__forceinline bool OnLandEnd() const {return _onLandEnd;}
	float OnLand( float time ) const {return _onLandBeg*(1-time)+_onLandEnd*time;}
	__forceinline float GetSpeed() const {return _speed;}
	__forceinline float GetDuty() const {return _duty;}
	__forceinline float GetRelSpeedMin() const {return _relSpeedMin;}
	__forceinline float GetRelSpeedMax() const {return _relSpeedMax;}
	__forceinline bool GetSoundEnabled() const {return _soundEnabled;}

	__forceinline float GetSoundEdge1() const {return _soundEdge1;}
	__forceinline float GetSoundEdge2() const {return _soundEdge2;}
	__forceinline const RStringB &GetSoundOverride() const {return _soundOverride;}

	const BlendAnimSelections &GetAiming() const {return *_aiming;}
	const BlendAnimSelections &GetLegs() const {return *_legs;}
	const BlendAnimSelections &GetHead() const {return *_head;}

	__forceinline float GetInterpolSpeed() const {return _interpolSpeed;}
	__forceinline bool GetInterpolRestart() const {return _interpolRestart;}
	__forceinline float GetLimitGunMovement() const {return _limitGunMovement;}

	__forceinline float GetVisibleSize() const {return _visibleSize;}
	__forceinline float GetAimPrecision() const {return _aimPrecision;}

	const AutoArray<MoveVariant> GetVariantsPlayer() const {return _variantsPlayer;}
	const AutoArray<MoveVariant> GetVariantsAI() const {return _variantsAI;}

	MoveId RandomVariant( const AutoArray<MoveVariant> &vars, float rnd ) const;
	MoveId RandomVariantPlayer() const;
	MoveId RandomVariantAI() const;
	void LoadVariants
	(
		AutoArray<MoveVariant> &vars, AutoArray<MoveVariant> *defaultVars,
		const ParamEntry &cfg
	) const;

	MoveId GetEquivalentTo() const {return _equivalentTo;}

	float GetVariantAfter() const;

};

enum MotionEdgeType
{
	MEdgeNone,
	MEdgeSimple,
	MEdgeInterpol
};

struct MotionEdge
{
	short target;
	short cost; // <0 means infinity
	SizedEnum<MotionEdgeType,char> type;

	MotionEdge(){target=-1,cost=-1,type=MEdgeNone;}
	MotionEdge( int t, int c, MotionEdgeType p){target=t,cost=c,type=p;}
	float GetCost() const {return cost*(1.0f/50);}
};

typedef AutoArray<MotionEdge> MotionEdges;

class MotionType
{
	DynEnum _moveIds;
	BankArray<ActionMap> _actionMaps;
	BankArray<BlendAnimType> _blendAnimTypes;

	//SRef<MotionMatrix> _motionMatrix;
	AutoArray<MotionEdges> _vertex;
	Ref<Skeleton> _skeleton;

	ActionVehMap _actionVehMap;

	//
	Ref<ActionMap> _noActions; // always have some actions ready

	const ParamEntry *_entry;

	public:
	MotionType();
	~MotionType();
	const RStringB &GetEntryName() const {return _entry->GetName();}

	void Load( const ParamEntry &entry );
	void Unload();
	const ParamEntry &GetEntry() const {return *_entry;}

	const Foundation::EnumName *GetMoveIdNames() const {return _moveIds.GetEnumNames();}
	RStringB GetMoveName( MoveId id ) const;
	MoveId GetMoveId( RStringB name ) const;
	int MoveIdN() const {return _moveIds.FirstInvalidValue();}

	MoveId GetDefaultMove( int upDegree ) const;
	const ActionMap *ActionMapForDegree( int upDegree ) const;
	MoveId GetMove(int upDegree, ManAction action) const;

	void InitNoActions(const ParamEntry *cfg);

	const ActionVehMap &GetActionVehMap() const {return _actionVehMap;}
	ActionMap *NewActionMap(const ParamEntry *cfg);
	BlendAnimType *NewBlendAnimType(const ParamEntry &cfg);
	Skeleton *GetSkeleton() const {return _skeleton;}
	void AssignSkeleton( RStringB name );

	ActionMap *GetNoActions() const {return _noActions;}

	// Arma 3 builds every soldier class's moves from the one moves config: a class takes the
	// action maps and blend types of the class it shares its built moves with (MovesType)
	void ShareActionsFrom(const MotionType &donor)
	{
		_actionMaps = donor._actionMaps;
		_blendAnimTypes = donor._blendAnimTypes;
		_noActions = donor._noActions;
	}

	const MotionEdge &Edge( MoveId a, MoveId b ) const;
	void AddEdge(MoveId a, MoveId b, MotionEdgeType type, float cost);
	void DeleteEdge(MoveId a, MoveId b);

	bool FindPath(MotionPath &path, MoveId from, MotionPathItem to) const;

	private:
	// FindPath's shortest-path tree depends only on `from` and the (static) graph, so the
	// predecessor array of each start state is computed once and kept (PERF 2026-10-14).
	// Emptied whenever the graph changes (Load, Unload, AddEdge, DeleteEdge).
	const std::vector<int> &PredecessorsFrom(MoveId from) const;
	void ClearPathCache();
	mutable std::vector<std::vector<int>> _pathPredecessors;
};

struct MovesTypeName
{
	LODShapeWithShadow *shape;
	MotionType *motionType;
};

class MovesType: public RefCountWithLinks
{
	MovesTypeName _name;

	AutoArray<MoveInfo> _moves;
	Ref<WeightInfo> _weights;
	bool _anyAnimation = false;

	struct AnimSetCache
	{
		std::string name;                 // lower case
		std::vector<Ref<AnimationRT>> anims; // per move, null = stock
	};
	mutable std::vector<AnimSetCache> _animSets;
	int BuildAnimSet( RStringB animSet ) const;

	public:
	MovesType( const MovesTypeName &name );
	~MovesType() override;
	const MovesTypeName &GetName() const {return _name;}
	LODShapeWithShadow *GetShape() const {return _name.shape;}

	Skeleton *GetSkeleton() const {return _name.motionType->GetSkeleton();}

	WeightInfo &GetWeights() const {return *_weights;}
	AnimationRT *GetAnimation( MoveId move ) const;
	// VBS1R weapon animation sets (ManAnimSets.hpp): the move's animation from a weapon's set
	// (CfgVBS1RAnimSets >> set >> replace[] = {stock file, new file, ...}), the stock one where
	// the set has none or the set is empty
	AnimationRT *GetAnimation( MoveId move, RStringB animSet ) const;
	ActionMap *GetActionMap( MoveId move ) const;
	const MoveInfo *GetMoveInfo( MoveId move ) const;

	const ActionVehMap &GetActionVehMap() const {return _name.motionType->GetActionVehMap();}

	MoveId GetEquivalent( MoveId move ) const;
};

template <>
struct BankTraits<MovesType>
{
	typedef const MovesTypeName &NameType;
	static int CompareNames( NameType n1, NameType n2 )
	{
		return n1.shape!=n2.shape || n1.motionType!=n2.motionType;
	}
	typedef LinkArray<MovesType> ContainerType;
};

typedef BankArray<MovesType> MovesTypeBank;
extern MovesTypeBank MovesTypes;


class ManType: public EntityAIType, public MotionType
{
	typedef EntityAIType base;
	friend class Man;
	friend class Soldier;

	protected:

	Vector3 _lightPos,_lightDir;
	
	int _gunPosIndex,_gunEndIndex;

	bool _isMan; // horse-like non-infantry types don't use all Man properties
	int _gunMatIndex;
	int _rpgMatIndex;
	int _handMatIndex;
	int _rightHandMatIndex;
	int _headMatIndex = -1; // the head bone: an Arma 2 man's head model follows it

	int _stepLIndex,_stepRIndex; // index in memory LOD
	// Sinkhole W3: the bones the swim splashes come from (SoldierOldSwim.cpp): lruka, pruka, lprsty, pprsty;
	// and the head (hlava), whose chin the swimmer floats by.
	mutable bool _swimLimbsInit = false;
	mutable int _swimLimbBone[4] = {-1, -1, -1, -1};
	mutable int _swimHeadBone = -1;

	float _minGunElev,_maxGunElev;
	float _minGunTurn,_maxGunTurn;
	float _minGunTurnAI,_maxGunTurnAI;

	float _minHeadTurnAI,_maxHeadTurnAI;
	
	float _minTriedrElev,_maxTriedrElev;
	float _minTriedrTurn,_maxTriedrTurn;

	RandomSound _hitSound;
	SoundPars _addSound;

	bool _canHideBodies;
	bool _canDeactivateMines;
	bool _woman;
	
	float _sideStepSpeed;
	int _insideView;
	int _gunnerView;

	int _priWeaponIndex;
	int _secWeaponIndex;
	int _handGunIndex;

	int _pilotPoint;
	int _aimingAxisPoint;
	int _headAxisPoint;
	int _cameraPoint;

	int _nvGogglesProxyIndex[MAX_LOD_LEVELS];

	public:
	// Arma 3 dresses a man through placeholder proxies on his model: the identity's head
	// (the proxy model itself), the class's headgear, vest and backpack (a3Headgear, a3Vest,
	// a3Backpack, written by the Arma 3 import from linkedItems[] and backpack).
	enum A3GearSlot { A3GearHead, A3GearHeadgear, A3GearVest, A3GearBackpack, A3GearGoggles, A3GearNVG, A3GearN };
	struct A3GearColour
	{
		AnimationSection selection;
		Ref<Texture> texture;
	};
	int A3GearSlotOf(int level, int proxy) const
	{
		if (level < 0 || level >= MAX_LOD_LEVELS || proxy < 0 || proxy >= static_cast<int>(_a3GearProxySlot[level].size()))
			return -1;
		return _a3GearProxySlot[level][proxy];
	}
	protected:
	Ref<LODShapeWithShadow> _a3Gear[A3GearN];
	std::vector<A3GearColour> _a3GearColours[A3GearN];
	std::vector<signed char> _a3GearProxySlot[MAX_LOD_LEVELS];

	int _aimPoint;
	Vector3 _aimPoint0;
	Ref<MovesType> _moveType;

	AnimationRTWeight _headOnlyWeight;

	AnimationSection _headHide,_neckHide; // hiding in vehicle interior

	WoundTextureSelections _headWound;
	WoundTextureSelections _bodyWound;
	WoundTextureSelections _lArmWound;
	WoundTextureSelections _rArmWound;
	WoundTextureSelections _lLegWound;
	WoundTextureSelections _rLegWound;

	HitPoint _headHit;
	HitPoint _bodyHit,_handsHit;
	HitPoint _legsHit;

	HeadType _head;

	public:
	ManType( const ParamEntry *param );
	void Load(const ParamEntry &par) override;
	void InitShape() override;
	void DeinitShape() override;

	WeightInfo &GetWeights() const {return _moveType->GetWeights();}
	AnimationRT *GetAnimation( MoveId move ) const {return _moveType->GetAnimation(move);}
	AnimationRT *GetAnimation( MoveId move, RStringB animSet ) const {return _moveType->GetAnimation(move, animSet);}
	ActionMap *GetActionMap( MoveId move ) const;
	const MoveInfo *GetMoveInfo( MoveId move ) const {return _moveType->GetMoveInfo(move);}
	void FindSwimLimbs() const; // Sinkhole W3
};


struct ManAnimState
{
	MoveId anim;
	float time; // 0..1, may be looped or clamped depending on anim
};

enum ManPos
{
	ManPosDead,
	ManPosWeapon, // special weapon - AT
	ManPosBinocLying,
	ManPosLyingNoWeapon,
	ManPosLying,
	ManPosHandGunLying,
	ManPosCrouch,
	ManPosHandGunCrouch,
	ManPosCombat,
	ManPosHandGunStand,
	ManPosStand, // moves with weapon on the back
	ManPosNoWeapon, // civilian moves
	ManPosBinoc, // binocular position
	ManPosBinocStand, // binocular position (weapon on back)

	ManPosNormalMin = ManPosLyingNoWeapon,
	ManPosNormalMax = ManPosNoWeapon
};

typedef bool (MoveInfo::*TestEnable)() const;
typedef float (MoveInfo::*TestValue)() const;
typedef float (MoveInfo::*TestValueTimed)(float time) const;

//typedef bool (Man::CheckActionF)(void *context);

class Building;

class Man: public Person
{
	typedef Person base;
	protected:

	float _gunYRot,_gunYRotWanted;
	float _gunXRot,_gunXRotWanted;
	float _gunXSpeed,_gunYSpeed;

	float _headYRot,_headYRotWanted;
	float _headXRot,_headXRotWanted;
	//float _headXSpeed,_headYSpeed;

	float _lookForwardTimeLeft;
	float _lookTargetTimeLeft;

	float _correctBankSin;
	float _correctBankCos;
	Matrix4 _headTrans;
	Matrix4 _gunTrans;
	Matrix4 _legTrans;
	bool _headTransIdent,_gunTransIdent;
	// _gunTrans without the corner-peek lean: the collision (geometry) LOD stays upright, so a
	// lean into a wall is stopped by UpdateLeanReach instead of shoving the whole man sideways.
	Matrix4 _gunTransNoLean{MIdentity};
	bool _gunTransNoLeanIdent = true;

	Vector3 _aimingPositionWorld;
	Vector3 _cameraPositionWorld;

	float _manScale;

	float _hideBody, _hideBodyWanted;
	float _snowBodyStampTime = 0.0f; // Cosmetic contact cadence, not serialized AI state.
	float _snowWalkingX = 0.0f, _snowWalkingZ = 0.0f;
	bool _snowWalkingValid = false;

	void RecalcGunTransform(); // calculate _gunTrans from gunXRot ...

	// Corner peeking (SoldierOldLean.cpp)
	bool CanLean() const;
	void UpdateLeanInput();             // the player's Q/E
	bool MoveLean(float deltaT);        // eases _lean to the wanted, wall-limited value
	void UpdateLeanReach();
	Matrix4 LeanTransform(Vector3Par gunAxis, float lean) const;
	public:
	// (OP) setLean / jump from a script (owner, 2026-11-01: "show off ... leaning left and right, and maybe jumping"):
	// what the player's Q/E and jump key do, for any man -- the lean wanted (-1 left .. 1 right; MoveLean eases to it
	// and stops at walls), and a jump if he can
	void ScriptLean(float lean) {_leanWanted = lean < -1.0f ? -1.0f : lean > 1.0f ? 1.0f : lean;}
	bool ScriptJump() {return TryJump();}
	float GetLean() const {return _lean;}
	float GetLeanReach(int side) const {return _leanReach[side];}
	// How far a lean to `side` (0 left, 1 right) would get before the head or shoulder meets
	// something (0..1); `hitCount` gets the contacts found. Diagnostics and UpdateLeanReach.
	float ProbeLeanReach(int side, int* hitCount = nullptr) const;
	protected:

	Ref<WeaponType> _mGunFireWeapon;
	int _mGunFireFrames;
	Foundation::UITime _mGunFireTime;
	int _mGunFirePhase;
	WeaponLightSource _mGunFire;
	WeaponCloudsSource _mGunClouds;
	WeaponCloudsSource _gunClouds;

	Ref<IWave> _soundStep;
	Ref<IWave> _soundBreath;
	Ref<IWave> _soundEnv;

	OLink<EntityAI> _flagCarrier;

	OLinkArray<Vehicle> _pipeBombs;

	bool _doSoundStep;
	SoundStepSole _soundStepSole;
	bool _canMoveFast;

	bool _nvg;
	bool _hasNVG;
	bool _walkToggle;
	bool _inBuilding;

	// Corner peeking (SoldierOldLean.cpp). -1 full left .. +1 full right; folded into _gunTrans.
	float _lean = 0.0f, _leanWanted = 0.0f;
	float _leanReach[2] = {1.0f, 1.0f}; // how far a wall lets him lean left/right (0..1)
	Foundation::UITime _leanPressTime[2]; // wall-clock: a tap is the player's, not the simulation's
	bool _leanHeld[2] = {false, false};
	bool _leanBlocked[2] = {false, false}; // pressed while the key still meant something else
	bool _leanTapClears[2] = {false, false};
	int _leanLatched = 0; // a tap latches the lean on that side; -1/0/+1
	
	bool _handGun;

	float _tired;

	RStringB _soundStepOverride;
	Foundation::Time _freeFallUntil;

	float _aimInaccuracyX,_aimInaccuracyY;
	Foundation::Time _lastInaccuracyTime;
	float _aimInaccuracyDist;
	Foundation::Time _lastInaccuracyDistTime;

	float _waterDepth;
	float _hydroWaterDepth;
	bool _waterBuoyancyContact;
	// Sinkhole W1b: the handheld flashlight (SoldierOldFlashlight.cpp), switched by _pilotLight
	Ref<LightReflectorOnVehicle> _flashlight;
	bool _flashlightLogged = false;
	// Sinkhole W3: swimming (SoldierOldSwim.cpp)
	bool _swimming = false;
	mutable bool _swimMovesInit = false;
	mutable MoveId _swimMoves[4]; // Swim, SwimF, SwimFastF, SwimDead
	mutable MoveId _swimOut;
	float _swimVy = 0; // vertical speed riding the swell
	float _swimPrevTarget = 0;
	bool _swimTargetValid = false;
	float _swimChin = 0; // the chin's height in the moves (smoothed)
	bool _swimChinValid = false;
	Vector3 _swimUp = VUp; // the body's (smoothed) up, leaning with the wave face
	bool _swimLimbValid = false;
	float _swimLimbRel[4] = {}; // limb height over the water last frame
	Vector3 _swimLimbPos[4];
	float _swimLimbCool[4] = {};
	float _swimEntrySoft = 0; // seconds of the soft heave after falling in: the body plunges, then bobs up
	// Sinkhole W4: diving (SoldierOldSwim.cpp), with the swim pack's SwimDive / SwimUnder / SwimUnderIdle / SwimSurface
	mutable MoveId _swimDiveMove = MoveIdNone;
	mutable MoveId _swimUnderIdleMove = MoveIdNone;
	mutable MoveId _swimSurfaceMove = MoveIdNone;
	bool _diving = false;      // under the water (from the dive until surfacing)
	float _diveVy = 0;         // vertical speed under water (m/s)
	float _swimVertWanted = 0; // the player's up (+) / down (-) keys while swimming
	bool _diveRequest = false;    // move down was pressed at the surface (latched: a tap must not be missed)
	bool _surfaceRequest = false; // move up was tapped under water: rise until surfaced (move down cancels)
	float _breath = -1;        // seconds of breath left (< 0: not set yet, i.e. full)
	Vector3 _diveOffset = VZero; // added to the position so the dive pitch turns the body about its middle
	// Sinkhole W3: falling (SoldierOldSwim.cpp), with the swim pack's Fall / FallLand / SwimIn moves
	mutable MoveId _fallMove = MoveIdNone;
	mutable MoveId _fallLandMove = MoveIdNone;
	mutable MoveId _swimInMove = MoveIdNone;
	bool _falling = false;     // in the Fall move, held upright
	bool _fallLanding = false; // playing FallLand
	float _airTime = 0;        // seconds without ground or object contact
	float _fallSpeed = 0;      // the fastest drop of this fall (m/s, positive down)
	float _fallTumble = 0;     // seconds left of free tumbling after a blast or a hit
	// Jumping (SoldierOldJump.cpp), with the swim pack's Jump / JumpAir moves
	mutable MoveId _jumpMove = MoveIdNone;
	mutable MoveId _jumpAirMove = MoveIdNone;
	bool _jumping = false;          // launched and not landed yet
	float _jumpTime = 0;            // seconds since the launch
	float _sinceJumpLanded = 10.0f; // seconds since the last jump landed
	bool CanJump() const;
	bool TryJump();                 // the player's jump key: launch if he can
	bool JumpLiftingOff() const;    // just launched: ground contact does not count yet
	void KeepJumpMoves();           // airborne in a jump: the take-off, then the in-air pose
	void PlayJumpSound(float loudness); // the surface's step sound, for a push-off or a landing
	// VBS1R weapon animations (ManAnimSets.hpp): the animation of a move as this soldier plays it - from
	// the primary weapon's animation set (WeaponType::_vbs1rAnimSet) where it has one, else the stock one
	AnimationRT *MoveAnimation(MoveId move) const;
	RStringB CurrentAnimSet() const;
	// a reload animation that may carry the magazine bone is playing (the upper-body layer or a reload move)
	bool ReloadAnimating() const;
	// the magazine bone ("vbs1r_mag") of the current pose, relative to the weapon bone (zbran), both in the
	// skeleton's space: where the loose magazine is against the rifle. `state`: ManAnimSets::MagBoneState
	// `weaponBone`: the bone the weapon is on (the rifle's zbran, a launcher's roura), -1 = the rifle's
	bool MagazineBoneRelative(Matrix4& rel, int& state, int weaponBone = -1) const;
	// The landing layer (SoldierOldUpperBody.cpp): a soft touchdown bends the knees and dips the hips for a moment
	mutable MoveId _jumpLandMove = MoveIdNone;
	float _landAge = -1;  // seconds since the touchdown, < 0: none
	float _landPeak = 0;  // how far toward the absorb pose at most (0..1)
	void StartLandingLayer(float touchdownSpeed);
	float LandingWeight() const;
	void ApplyLandingLayer(Matrix4Array& matrices) const;
	// The upper-body action layer (SoldierOldUpperBody.cpp): an action's move on the trunk and arms over the legs'
	MoveId _upperMove = MoveIdNone;
	float _upperTime = 0;   // 0..1 through the action's move
	float _upperFactor = 0; // its blend weight
	Ref<ActionContextBase> _upperContext;
	mutable std::vector<Matrix4> _upperPalette;
	mutable float _upperPaletteKey[6] = {};
	mutable MoveId _upperPaletteMoves[2] = {MoveIdNone, MoveIdNone};
	mutable bool _upperPaletteValid = false;
	bool StartUpperBodyAction(MoveId move, ActionContextBase* context);
	// RELOAD-LAYER: the player's reload on the upper body (standing or crouched, not swimming), so he
	// can move while he reloads. `requireMoving` keeps the first rule (only when already moving).
	// `weapon` (may be null) is the weapon being reloaded: one that names its own reload move (WeaponType::_reloadMove)
	// plays that instead of the magazine's reloadAction
	bool StartReloadOnUpperBody(const MagazineType* type, ActionContextBase* context, bool requireMoving, bool moving,
	                            const WeaponType* weapon = nullptr);
	void SimulateUpperBodyAction(float deltaT);
	bool UpperBodyLayerActive() const {return _upperMove != MoveIdNone && _upperFactor > 0.001f;}
	bool PoseLayersActive() const {return UpperBodyLayerActive() || _landAge >= 0;}
	void ApplyUpperBodyLayer(Matrix4Array& matrices) const;
	const std::vector<Matrix4>* UpperBodyPalette() const;
	bool UpperBodyPoint(int level, int index, Vector3& res) const;
	bool UpperBodyMatrix(Matrix4& mat, const AnimationRTWeight& wgt) const;

	Foundation::Time _whenKilled;
	// the death move function (MFDead) leaves at most one blood pool per death: with Arma 3 move sets the dead
	// man re-queues his die move every step and the function ran each time (153 130 pools in Showcase_Combined_Arms)
	bool _deathBloodDone = false;
	Foundation::Time _lastMovementTime;
	Foundation::Time _lastObjectContactTime;
	Foundation::Time _whenScreamed;
	Vector3 _grassTrailAt = VZero; // where this man last pressed a trail into the grass (AI men; the player's is the renderer's)
	MoveId _stillMoveQueueEnd;
	Foundation::Time _variantTime;

	MotionPathItem _primaryMove;
	MotionPathItem _secondaryMove;
    MotionPathItem _cargoReloadAfterLoad{MoveId(MoveIdNone)};
    bool _restoreMissingCargoPose = false;
    void RestoreCargoStateAfterLoad();

	MotionPathItem _forceMove; // do not do anything else until this move is completed

	MotionPath _externalQueue;
	MotionPathItem _externalMove; // some external move is forced

	bool _externalMoveFinished;
	bool _showPrimaryWeapon;
	bool _showSecondaryWeapon;
	bool _showHead;
	// a move that played to its end last step: its AnimDone handlers run at the next one (not in
	// the middle of the move queue they may change)
	RStringB _animDonePending;

	// Arma 3: what a script dressed this man in (addHeadgear, addVest, addBackpack and the removes),
	// in place of his class's (ManType::_a3Gear) where set; no shape is the item taken off.
	Ref<LODShapeWithShadow> _a3GearShape[ManType::A3GearN];
	std::vector<ManType::A3GearColour> _a3GearColour[ManType::A3GearN];
	RString _a3GearClass[ManType::A3GearN];
	bool _a3GearSet[ManType::A3GearN] = {};
	// Arma 3: the uniform a script put him in (forceAddUniform; removeUniform, his class's
	// nakedUniform): its body model, skinned to his skeleton and drawn in place of his own
	// (DrawReplacedBody), and the colours of its class. No model keeps his own body.
	Ref<LODShapeWithShadow> _a3Uniform;
	Ref<WeightInfo> _a3UniformWeights;
	std::vector<ManType::A3GearColour> _a3UniformColour;
	RString _a3UniformClass;
	bool _a3UniformSet = false;
	// Arma 3: his assigned small items (map, compass, watch, radio, GPS / terminal) where a script
	// changed them (linkItem, unlinkItem); else his class's linkedItems
	std::vector<RString> _a3Items;
	bool _a3ItemsSet = false;
	// Arma 3: the items a script put on or took off his weapons (addPrimaryWeaponItem and the
	// others), per kind (0 rifle, 1 launcher, 2 handgun): the weapon they were set for and what
	// it wears now, in place of that weapon's LinkedItems (WeaponType::_a3Attachments)
	struct A3WeaponItems
	{
		const WeaponType* weapon = nullptr;
		std::vector<WeaponType::A3Attachment> items;
	};
	A3WeaponItems _a3WeaponItems[3];
	
	OLink<Building> _ladderBuilding;
	// the boat whose deck (roadway LOD) he stands on: it carries him as it moves (Ship::CarryRiders)
	OLink<Vehicle> _platform;
	int _ladderIndex;
	float _ladderPosition; // 0..1 on ladder, 0 = bottom
	int _ladderAIDir;

	int GetActUpDegree() const;

	Foundation::Time _upDegreeChangeTime;
	int _upDegreeStable;

	ManPos _posWanted;
	Foundation::Time _posWantedTime;

	MotionPath _queueMove; // shortest path to desired move; desired move is last element
    bool _cargoWeaponRequested = false;
    mutable InfantryCombat::FireLaneWait _combatLaneWait;
    // AI-AIM-001 (CfgAIFork shootFirst): the fire target the current firing window belongs to (compared only, never
    // dereferenced) and when it opened
    const void* _shootFirstTarget = nullptr;
    Foundation::Time _shootFirstSince;
    mutable const char* _combatLastGate = "not-evaluated";
    unsigned _combatLaneYields = 0;
    float _combatRepositionAfter = 0;
    unsigned _combatRepositionCandidate = 0;
    unsigned _combatRepositions = 0;
    unsigned _combatRepositionProbes = 0;
    Vector3 _combatMoveGoal = VZero;
    const void* _combatMoveTarget = nullptr;
    float _combatMoveUntil = 0;
    struct CombatCoverAim {
        OLink<EntityAI> target;
        int weapon = -1;
        float until = 0;
    };
    mutable AutoArray<CombatCoverAim> _combatCoverAims;
    void RecordCombatLaneBlocked(const Target* target) const;

    mutable CargoWeaponSeat _playerCargoWeaponSeat;
	float _primaryFactor; // blend weight between primary and secondary animation
	float _primaryTime,_secondaryTime;

    // PHY-040 dev proof. Owned by this corpse; absent during ordinary gameplay.
    mutable AffinePhasePose _corpsePosePrimary, _corpsePoseSecondary;
    mutable CorpsePoseLease _corpsePoseLease;
    mutable Ref<LODShapeWithShadow> _corpsePoseModel;
    mutable Ref<Skeleton> _corpsePoseSkeleton;
    mutable Ref<WeightInfo> _corpsePoseWeights;
    mutable Ref<AnimationRT> _corpsePosePrimaryAnimation, _corpsePoseSecondaryAnimation;
    mutable bool _corpsePoseBypass = false;
    mutable std::unique_ptr<struct CorpseArticulation> _corpseArticulation;
    mutable std::unique_ptr<CorrectedCorpsePose> _automaticCorpsePose;
    mutable bool _automaticCorpseMoving = false;
    bool _automaticDeathEligible = false;
    void QueueAutomaticRagdoll();
    bool BeginAutomaticRagdoll(RString& refusal);
    bool WakeAutomaticRagdoll(RString& refusal);
    void TransferAutomaticRagdollImpulse();
    static void PrepareAutomaticInfantryTerrain();
    bool UpdateAutomaticRagdoll(float deltaT);
    bool CaptureCorrectedCorpsePose(RString& refusal);
    bool FreezeAutomaticRagdoll();
    bool AutomaticRagdollSupported() const;
    bool FallBackAutomaticRagdoll(const char* reason);
    LSError SerializeAutomaticCorpsePose(ParamArchive& ar);
    bool StartCorpseArticulation(RString& refusal, bool anatomicalHinges = false);
    bool UpdateCorpseArticulation() const;
    bool CorpseArticulationBounds(Vector3* minMax, float& radius) const;
    const char* CorpsePoseRefusal() const;
    bool CaptureCorpsePose(RString& refusal);
    bool UseCorpsePose() const;
    void PrepareBasePose(Matrix4Array& matrices) const;
    void PrepareCorrectedPose(int level, Matrix4Array& matrices) const;
    RString CompareCorpsePose() const;
    bool InspectCorpsePose(CorpsePoseDiagnostic& result, RString& refusal, bool hingeEndpoints = false) const;

	void SetPrimaryMove(MotionPathItem item);
	bool ChangeMoveQueue(MotionPathItem item);
	bool SetMoveQueue(MotionPathItem item, bool enableVariants);
	void RefreshMoveQueue(bool enableVariants);

	void NextExternalQueue();
	void AdvanceExternalQueue();
	void GetRelSpeedRange( float &speedZ, float &minSpd, float &maxSpd );
	// return true if anything has changed
	bool AdvanceMoveQueue
	(
		float deltaT, float adjustSpeed, float &moveX, float &moveZ,
		SimulationImportance prec
	);

	float _walkSpeedWanted;

	float _turnWanted;
	float _turnToDo; // how much turn is reqired from mouse movement

	mutable SurroundTracker _surround;

	UnitPosition _unitPos;

	Head _head;
	// --arma2: the head model (CfgHeads, by face) Arma 2 draws where the body carries only
	// its "heads\bysta" placeholder, and its face section
	Ref<LODShapeWithShadow> _a2Head;
	AnimationSection _a2HeadFace;
	Ref<WeightInfo> _a2HeadWeights; // its skinning against the man's skeleton
	// --arma2: his glasses (CfgGlasses >> model), modelled like the head in the body's source
	// coordinates and carried by the head bone
	Ref<LODShapeWithShadow> _a2Glasses;
	// --arma2: the face animation of his head for his behaviour (CfgHeads >> Grimaces), its mode
	Ref<AnimationRT> _a2Grimace;
	RStringB _a2GrimaceMode;
	float _a2LidUp = 0.0f, _a2LidDown = 0.0f; // Arma 2 eyelids open by (radians), see Arma2HeadEyelids
	Ref<AnimationRT> _a2Visemes[8]; // Arma 2 lip sync face RTMs, by .lip value
	int _a2VisemeCount = -1;          // -1: not looked up yet
	// Arma 3: the face clip _a2Grimace plays (CfgHeads >> Grimaces >> <mode>Face >> anims[] / animsAI[]),
	// started at _a3FaceStart, lasting _a3FaceLength seconds; then the next one is drawn
	Foundation::Time _a3FaceStart;
	float _a3FaceLength = 0.0f;
	// arma3Head: an Arma 3 man's head, drawn skinned from his head proxy; false when it is left to the rigid proxy
	bool DrawArma2Head(int level, const Matrix4 &transform, float dist2, float z2, const LightList &lights,
	                   bool arma3Head = false);
	// --arma2: the backpack his class carries (Arrowhead), skinned to his skeleton
	Ref<LODShapeWithShadow> _a2Backpack;
	Ref<WeightInfo> _a2BackpackWeights;
	bool _a2BackpackLooked = false;
	void DrawArma2Backpack(int level, const Matrix4 &transform, float dist2, float z2, const LightList &lights);

	public:
	Man(VehicleType *name, bool fullCreate=true);
	~Man() override;

    void ClearCorpsePose() const;
    static RString CorpsePoseProbe(const char* command);
    static bool AutomaticInfantryDeathsEnabled();
    // Controls NEW admission only; existing active/frozen owners retain their pose.
    static void SetAutomaticInfantryDeathsEnabled(bool enabled);
    static bool GetCorpsePoseDiagnostic(CorpsePoseDiagnostic& result, RString& refusal);

	
	const ManType *Type() const
	{
		return static_cast<const ManType *>(GetType());
	}

	float GetCombatHeight() const override {return 0;}
	int GetFaceAnimation() const {return _head.GetFaceAnimation();}
	void SetFaceAnimation(int phase) {_head.SetFaceAnimation(phase);}
	RString GetFaceTextureName() const {return _head.GetFaceTextureName();}
	void SetFace(RString name, RString player = "") override;
	void SetFace(RString name, const PlayerIdentityKey &player) override;
	void BindArma2Eyes();
	void SetGlasses(RString name) override;
	void SetMimic(RStringB name) {_head.SetForceMimic(name);}

	bool IsWoman() const override {return Type()->_woman;}

	void AttachWave(IWave *wave, float freq = 1.0f) override;
	void SetRandomLip(bool set = true) override; 
	float GetSpeaking() const override;

	void HideBody() override {ClearCorpsePose(); _hideBodyWanted = 1;}
	void ScanNVG();
	int getNvgIdx() const; // First configured or stock night-vision weapon.

	void AddDefaultWeapons() override;
	void MinimalWeapons() override;

	void OnWeaponAdded() override;
	void OnWeaponRemoved() override;
	void OnWeaponChanged() override;
	void OnDanger() override;

	void Init( Matrix4Par pos ) override;

	void DrawDiags() override;
	RString DiagText() const override;
	int GetAutoUpDegree() const; // based on unit combat mode
	MoveId GetDefaultMove() const; // based on unit combat mode
	MoveId GetDefaultMove(ManAction action) const; // based on unit combat mode
	MoveId GetMove(ManAction action) const; // based on actual move
	MoveId GetVehMove(ManVehAction action) const; // based on actual move

	Texture *GetCursorTexture(Person *person) override;
	Texture *GetCursorAimTexture(Person *person) override;
	Texture *GetFlagTexture() override;
	EntityAI *GetFlagCarrier() override {return _flagCarrier;}
	void SetFlagCarrier(EntityAI *veh) override;
	void SetFlagOwner(Person *veh) override;

	RString GetActionName(const UIAction &action) override;
	void PerformAction(const UIAction &action, AIUnit *unit) override;
	void GetActions(UIActions &actions, AIUnit *unit, bool now) override;

	bool Supply(EntityAI *vehicle, UIActionType action, int param, int param2, RString param3) override;

	void ThrowGrenadeAction(int weapon);
	bool ImprovedAutonomousCombat() const;
    float UpdateCombatCoverAim(int weapon, EntityAI* target, Vector3Par muzzle, float visible) const;
    Vector3 CombatCoverAimOffset(int weapon, const EntityAI* target) const;
	bool CombatShotSafe(int weapon, const Target* target) const;
    bool CombatBulletPathSafe(int weapon, Vector3Par origin, Vector3Par direction, unsigned* blockers = nullptr) const;
    bool FindCombatFiringPosition(Target* target, Vector3& position);
    bool CombatAttackPosition(Target* target, Vector3& position);
	bool CombatExplosiveAreaSafe(Vector3Par point, float radius, float delay) const;
	void ProcessUIAction(const UIAction &action);

	void ProcessMoveFunction( ActionContextBase *context );

	bool IsNVEnabled() const override;
	bool IsNVWanted() const override;
	void SetNVWanted(bool set = true) override;

	bool IsHandGunSelected() const override {return _handGun;}
	void SelectHandGun(bool set = true) override {_handGun = set;}

	bool CastProxyShadow(int level, int index) const override;
	int GetProxyComplexity
	(
		int level, const FrameBase &pos, float dist2
	) const override;
	void DrawProxies
	(
		int level, ClipFlags clipFlags,
		const Matrix4 &transform, const Matrix4 &invTransform,
		float dist2, float z2, const LightList &lights
	) override;
	Object *GetProxy
	(
		LODShapeWithShadow *&shape,
		int level,
		Matrix4 &transform, Matrix4 &invTransform,
		const FrameBase &parentPos, int i
	) const override;

	void DrawNVOptics() override;
	void DrawCameraCockpit() override;

	int PassNum( int lod ) override;
	void Draw( int level, ClipFlags clipFlags, const FrameBase &pos ) override;
	void EmitGroundBootContact(bool left, SimulationImportance prec);
	#if ALPHA_SPLIT
	void DrawAlpha( int level, ClipFlags clipFlags, const FrameBase &pos );
	#endif

	bool IsAnimated( int level ) const override;
	bool IsAnimatedShadow( int level ) const override;
	void Animate( int level ) override;
	void Deanimate( int level ) override;

	void AnimatedMinMax( int level, Vector3 *minMax ) override;
	void AnimatedBSphere( int level, Vector3 &bCenter, float &bRadius, bool isAnimated ) override;

	void RequestFaceCpuPose( int level ); // FACE-001
	void BasicAnimation( int level );
	void BasicDeanimation( int level );

	void WoundsAnimation( int level );
	void WoundsDeanimation( int level );

	float LandSlope(bool &forceStand) const;
	bool IsAbleToStand() const;
	bool IsAbleToFire() const override;
    const CargoWeaponSeat* GetConfiguredCargoWeaponSeat() const;
    const CargoWeaponSeat* GetAvailableCargoWeaponSeat() const;
    bool SetCargoWeaponMode(bool enabled);
    void ResetCargoWeaponMode() { _cargoWeaponRequested = false; }
    bool IsCargoWeaponCandidate(int weapon) const;
    Vector3 CargoBulletOrigin(int weapon) const;
    const CargoWeaponSeat* GetActiveCargoWeaponSeat() const;
	// Only real firing attempts opt into owner residency. Read-only probes keep
	// the original evaluation and neither acquire nor release query interest.
	bool CargoWeaponLineClear(int weapon, bool modernInsertion = false) const;

	float GetHandsHit() const {return GetHit(Type()->_handsHit);}

	bool GetForceOptics(Person *person) const override;
	LODShapeWithShadow *GetOpticsModel(Person *person) override;
	bool LooksThroughSights(Person *person) const override;
	//! The current weapon has 3D sights (MuzzleType::_optics3D) and its model the "eye"
	//! point to look through them from
	bool Optics3DSelected() const;
	// The 3D sight's camera, smoothed while he moves (owner, 2026-10-27: the iron sight shook
	// hard on the move): the held weapon bobs with every step, the eye follows it gently.
	mutable Vector3 _sightEyeSmooth = VZero, _sightDirSmooth = VForward, _sightUpSmooth = VUp;
	mutable float _sightSmoothTime = -1;
	//! Man-space transform `weapon`'s model is drawn with at `level` (DrawProxies' chain
	//! without the world transform); false when that LOD holds no proxy for it
	bool HeldWeaponTransform(int level, const WeaponType *weapon, Matrix4 &out) const;
	//! What DrawProxies adds after AnimateProxyMatrix for `weapon` drawn on `proxy`, applied
	//! to a point of the weapon's memory LOD (the muzzle, the ejection port): identity for
	//! every OFP/CWA model, the source-origin shift for an Arma model
	Matrix4 HeldModelPointCorrection(const ProxyObject &proxy, const WeaponType *weapon) const;

	void ShowHead(int level, bool show = true) override;
	void ShowWeapons(bool showPrimary = true, bool showSecondary = true) override;

	protected:
	void SwitchMove(MoveId id, ActionContextBase *context);

	void SelectPrimaryWeapon();
	void SelectHandGunWeapon();

	public:

	RString GetCurrentMove() const override;
#if POSEIDON_DIAG
	// DIAG-001: read by the diag_* harness commands and the --diag log (Dev/Diag/OpDiagHarness.cpp)
	std::string DiagMoveName() const;
	void DiagInspect(std::string &json) const;
	void DiagAnimInfo(std::string &json) const;
	bool DiagSetPose(const char *move, float time); // diag_pose
	//! diag_skeleton_live (Open Malprave's OpDiagSkeleton): the bone matrices of the pose being drawn
	void DiagPoseMatrices(int level, Matrix4Array &matrices) const {PrepareCorrectedPose(level, matrices);}
#endif
    RString GetPrimaryMoveName() const;
    RString GetExternalMoveName() const;
	void PlayMove(RStringB move, ActionContextBase *context=nullptr) override;
	void SwitchMove(RStringB move, ActionContextBase *context=nullptr) override;

	bool PlayAction(ManAction action, ActionContextBase *context=nullptr) override;
	bool SwitchAction(ManAction action, ActionContextBase *context=nullptr) override;
	void SwitchVehicleAction(ManVehAction action) override;

	bool CheckActionProcessing(UIActionType action, AIUnit *unit) const override;
	void StartActionProcessing(const UIAction &action, AIUnit *unit) override;

	// some EntityAI interface implementations
	bool IsActionInProgress(MoveFinishF action) const override;
	bool EnableWeaponManipulation() const override;
	bool EnableViewThroughOptics() const override;

	bool ReloadMagazine(int slotIndex, int iMagazine) override;

	// more functions
	void ApplyAnimation( int level, RStringB move, float time ) override;
	void ApplyDeanimation( int level ) override;
	float GetAnimSpeed(RStringB move) override;

	Vector3 GetPilotPosition(CameraType camType) const override;

	UnitPosition GetUnitPosition() const override;
	void SetUnitPosition(UnitPosition status) override;

	void Destroy( EntityAI *owner, float overkill, float minExp, float maxExp ) override;
	void HitBy(EntityAI *owner, float howMuch, RString ammo) override;
	void Scream(EntityAI *killer);
	void ShowDammage(int part) override;

	void KilledBy( EntityAI *owner ) override;
	void SetDammage(float dammage) override;
	void ReactToDammage() override;

	float NeedsAmbulance() const override;
	float NeedsRepair() const override;
	float NeedsRefuel() const override;
	float NeedsInfantryRearm() const override;

	void ResetLauncher();
	const WeaponModeType *GetCurrentWeaponMode() const;
	bool LauncherReady() const;
	bool LauncherSelected() const;
	bool LauncherWanted() const;
	bool LaserSelected() const;
	bool BinocularSelected() const;
	bool LauncherFire() const;
	void Simulate( float deltaT, SimulationImportance prec ) override;
	void BasicSimulationCore( float deltaT, SimulationImportance prec ); // also inside vehicle
	void BasicSimulation( float deltaT, SimulationImportance prec, float speedFactor ) override; // also inside vehicle
	float GetLegPhase() const override;

	bool SimulateAnimations
	(
		float &turn, float &moveX, float &moveZ, float deltaT,
		SimulationImportance prec
	);

	void PlaceOnSurface(Matrix4 &trans) override;

	bool VerifyStructure() const override;

	// perform actual catch/drop ladder
	void SimLadderMovement(float deltaT, SimulationImportance prec);

	void CatchLadder(Building *obj, int ladder, bool up) override;
	void DropLadder(Building *obj, int ladder) override;
	bool IsOnLadder(Building *obj, int ladder) const override;

	void AutoGuide( float deltaT, bool brake=true, bool avoid=true ); // avoid obstacles

	void Sound( bool inside, float deltaT ) override;
	void UnloadSound() override;

	float Rigid() const override;
	bool HasGeometry() const override;
	bool OcclusionView() const override {return false;}

	Matrix4Val LegTransform() const {return _legTrans;}
	Matrix4Val GunTransform() const {return _gunTrans;}
	
	void RecalcPositions(const Frame &pos);
  bool MoveHead(float deltaT);
	void MoveWeapons( float deltaT, bool forceRecalcMatrix );
	void OnPositionChanged() override;
    void OnAddImpulse(Vector3Par force, Vector3Par torque) override;

	float FireAngleInRange( int weapon, Vector3Par rel ) const override;

	bool AimObserver(Vector3Par direction) override;
	void AimHead(Vector3Par direction);
	void AimHeadForward();

	void AimHeadAI(Vector3Par direction, float deltaT);

	void AimWeaponAI( int weapon, Vector3Par direction, float deltaT );
	void AimWeaponAI( int weapon, Target *target, float deltaT );
	bool AimWeaponForceFire(int weapon) override;

	bool CalculateAimWeapon( int weapon, Vector3 &dir, Target *target ) override;	
	bool AimWeapon( int weapon, Vector3Par direction ) override;
	bool AimWeapon( int weapon, Target *target ) override;

	void SimulateHUD(CameraType camType, float deltaT) override;
	void AimWeaponManDir( int weapon, Vector3Par direction ) override;
	void AimWeaponManSpeed( int weapon, float moveX, float moveY );

	void AdjustWeapon
	(
		int weapon, CameraType camType, float fov, Vector3 &camDir
	) override;

	Vector3 GetWeaponRelDirection( int weapon ) const;
	Matrix4 GetWeaponRelTransform( int weapon ) const;
	Vector3 GetWeaponDirection( int weapon ) const override;
	Vector3 GetWeaponCenter( int weapon ) const override;
	Vector3 GetHeadCenter() const;
	Matrix4 HeadAimBasis() const;
	Vector3 GetEyeDirection() const override;
	// Sinkhole W1b: handheld flashlight (SoldierOldFlashlight.cpp)
	// Malprave aiExposed (SoldierOldExposed.cpp)
	float ExposedVisibility(Vector3Par sensorPos, const Object *sensor, float objectSize, int isect) override;
	void UpdateFlashlight();
	bool LeftHandFrame(Matrix4& modelSpace) const;
	// Sinkhole W3: swimming (SoldierOldSwim.cpp)
	void BlendToMove(MoveId id);
	void InitSwimMoves() const;
	bool CanSwim() const;
	// the swim moves are loaded and the swim simulation is on (not POSEIDON_SWIM=0)
	bool SwimSystemActive() const;
	bool IsSwimMove(MoveId id) const;
	bool IsSwimming() const override {return _swimming;}
	bool IsDiving() const {return _swimming && _diving;}
	void SetSwimVerticalWanted(float v);
	bool UpdateSwimming();
	// standing on a moving deck: register with its boat, or leave it (SoldierOldSim.cpp)
	void UpdatePlatform();
	// the boat moved by delta with him on its deck; false once he no longer rides it
	bool CarryOnPlatform(Ship* ship, const Matrix4& delta);
	bool OnPlatform() const {return _platform.GetLink() != nullptr;}
	const Object *PlatformObject() const {return _platform.GetLink();}
	// out of the water over a boat's side onto its deck at `deck` (ATClimbAboard, SoldierOldSwim.cpp)
	void ClimbOntoDeck(Ship* ship, Vector3Par deck);
	void SimSwimMovement(float deltaT, SimulationImportance prec);
	void SimDive(float deltaT, float surface, Vector3& pos);
	void UpdateBreath(float deltaT, float headDepth);
	void EmitSwimSplashes(float deltaT);
	void UpdateFalling(float deltaT);
	float SwimGearLoad() const;
	Matrix3 GetHeadRelOrientation() const;
	Vector3 GetWeaponPoint( int weapon ) const override;
	// BOOM-005: the weapon model's own barrel axis (muzzleEnd -> muzzlePos), animated with the
	// weapon proxy, model space; VZero when the weapon has no proxy. The aiming direction
	// (GetWeaponRelDirection) is where the soldier looks, not where the barrel points.
	Vector3 GetWeaponBarrelDirection( int weapon ) const;
	bool GetWeaponCartridgePos
	(
		int weapon, Matrix4 &pos, Vector3 &vel
	) const override;

    bool CombatLaneBlocked() const;
    unsigned CombatLaneYields() const { return _combatLaneYields; }
    unsigned CombatRepositions() const { return _combatRepositions; }
    unsigned CombatRepositionProbes() const { return _combatRepositionProbes; }
    const char* CombatLastGate() const { return _combatLastGate; }
    int CombatPauseState() const { return static_cast<int>(_fireState); }
    float WalkSpeedWanted() const { return _walkSpeedWanted; }
	float GetAimed( int weapon, Target *target ) const override;
	struct AimingDiagnostics
	{
		const char* gate = "invalid-weapon-or-target";
		float visibility = 0;
		float error = 0;
		float targetSize = 0;
	};
	float GetAimed( int weapon, Target *target, AimingDiagnostics* diagnostics ) const;

	bool IsDead() const;
	bool ShadowPoseFrozen() const override;
	bool IsDown() const;
	// Arma 3's headgear / vest / backpack by item class ("" takes it off); the class worn
	void SetA3Gear(int slot, const RString& itemClass);
	// Arma 3: put an item on (add) or take it off one of his weapons (kind 0 rifle, 1 launcher,
	// 2 handgun); false when he has no such weapon or the item fits no slot
	bool SetA3WeaponItem(int kind, const RString& item, bool add);
	// what a weapon of his wears: a script's items where it set them, else its LinkedItems
	const std::vector<WeaponType::A3Attachment>& A3AttachmentsOf(const WeaponType* weapon) const;
	bool A3WeaponSilenced(const WeaponType* weapon) const override;
	// Arma 3: the model of the magazine loaded in this weapon, hung at its magazineslot proxy; null if none
	LODShapeWithShadow* A3LoadedMagazineShape(const WeaponType* weapon) const;
	// Arma 3: where the optic on a weapon's top slot is looked through from (its model's "eye"),
	// in the weapon model's coordinates; false without one
	bool A3OpticEye(const WeaponType* weapon, Vector3& eye) const;
	// the item class worn in a slot: a script's where it set one, else his class's
	RString A3GearClass(int slot) const;
	// Arma 3's uniform by item class (CfgWeapons, ItemInfo >> uniformClass names the body); ""
	// undresses him to his class's nakedUniform. The class worn, as A3GearClass.
	void SetA3Uniform(const RString& itemClass);
	RString A3UniformClass() const;
	// Open Poseidon's arsenal (UI/OPArsenal) and its self-test: whether what SetA3Gear /
	// SetA3Uniform put on found a model to draw (false for an empty slot, or a class without one)
	bool A3GearModelLoaded(int slot) const
	{
		return slot > ManType::A3GearHead && slot < ManType::A3GearN && _a3GearShape[slot].NotNull();
	}
	bool A3UniformModelLoaded() const { return _a3Uniform.NotNull(); }
	// Arma 3: the small items assigned to him (map, compass, watch, radio, GPS / terminal), his
	// class's linkedItems until a script changes them; A3SlotOfItem the slot of one (608 map, 609
	// compass, 610 watch, 611 radio, 612 GPS), -1 for anything else
	std::vector<RString> A3Items() const;
	static int A3SlotOfItem(const RString& item);
	// put one on (its slot's former item gives way) or take it off; false for no small item
	bool SetA3Item(const RString& item, bool add);
	// Arma 3: a soldier whose class wears no goggles gets a random pair of his identity's kind
	// (identityTypes "G_NATO_default" ..., weighted as CfgGlasses lists them), at Init
	void PickA3IdentityGoggles();
	bool DrawReplacedBody(int level, ClipFlags clipFlags, int special, const Matrix4& transform, float dist2,
	                      float z2, const LightList& lights) override;
	bool CastReplacedBodyShadow(int level, const Matrix4& transform, float dist2) override;
	// Arma 3: a vest or backpack skinned to his skeleton as the uniform is, instead of held rigidly on spine3
	// (straps follow the shoulders, belt pouches the hips); false where it cannot be (then drawn as a proxy)
	bool DrawSkinnedA3Gear(int gearSlot, LODShapeWithShadow* gear, int level, const Matrix4& transform, float dist2,
	                       float z2, const LightList& lights);
	// The current move's stance (ManPos), for the HUD's stance indicator
	int StanceUpDegree() const {return GetActUpDegree();}
	bool IsLaunchDown() const;

	bool IsBinocularInMove() const;
	bool IsHandGunInMove() const;
	bool IsPrimaryWeaponInMove() const;
	bool IsWeaponInMove() const;
	//bool IsOpticsInMove() const;

	bool DisableWeapons() const override;
	bool EnableMissile() const;

	void FireAttemptWhenNotPossible();

	bool EnableTest(TestEnable func) const;
	float ValueTest(TestValue func, float defValue = 0) const;
	float ValueTest(TestValueTimed func, float defValue = 0) const;
	

	#define MOVE_INFO_TEST(name) \
		bool name() const {return EnableTest(&MoveInfo::name);}
	#define MOVE_INFO_VALUE(name) \
		float name() const {return ValueTest(&MoveInfo::name);}
	#define MOVE_INFO_VALUE_DEF(name,def) \
		float name() const {return ValueTest(&MoveInfo::name,def);}

	MOVE_INFO_TEST(ShowItemInHand)
	MOVE_INFO_TEST(ShowItemInRightHand)
	MOVE_INFO_TEST(ShowHandGun)
	MOVE_INFO_TEST(EnableFistStroke)
	MOVE_INFO_TEST(EnableGunStroke)
	MOVE_INFO_TEST(EnableBinocular)
	MOVE_INFO_TEST(WeaponsDisabled)
	MOVE_INFO_TEST(EnableOptics)
	MOVE_INFO_TEST(DisableWeaponsLong)
	MOVE_INFO_TEST(ShowWeaponAim)

	MOVE_INFO_VALUE(GetAimPrecision)
	MOVE_INFO_VALUE(GetLimitGunMovement)
	MOVE_INFO_VALUE_DEF(GetInterpolSpeed,6)
	// more

	typedef const BlendAnimSelections &(MoveInfo::*BlendAnimFunc)() const;

	const BlendAnimSelections &GetBlendAnim( BlendAnimSelections &tgt, BlendAnimFunc func ) const;
	const BlendAnimSelections &GetAiming( BlendAnimSelections &tgt ) const;
	const BlendAnimSelections &GetLegs( BlendAnimSelections &tgt ) const;
	const BlendAnimSelections &GetHead( BlendAnimSelections &tgt ) const;

	float VisibleMovement() const override;
	float Audible() const override;
	float GetHidden() const override;

	float CollisionSize() const override;
	float VisibleSize() const override;
	Vector3 VisiblePosition() const override;
	Vector3 AimingPosition() const override;
	Vector3 CameraPosition() const override;

	Vector3 CalculateAimingPosition(Matrix4Par pos)const;
	Vector3 CalculateCameraPosition(Matrix4Par pos)const;

	float GetArmor() const override;
	float GetInvArmor() const override;

	void ResetMovement(float speed, int action = -1) override;

	const AnimationRTWeight &GetSelWeights( int level, int selection ) const;
	const AnimationRTWeight &GetProxyWeights( int level, const ProxyObject &proxy ) const;
	void AnimateMatrix( Matrix4 &mat, int level, int selection ) const override;

	void AnimateMatrix( Matrix4 &mat, const AnimationRTWeight &wgt ) const;
	void BlendMatrix(Matrix4 &mat,const Matrix4 &trans,float factor) const;

	Vector3 COMPosition() const override;
	Vector3 AnimatePoint( int level, int selIndex ) const override;
	Matrix4 InsideCamera( CameraType camType ) const override;
	Vector3 GetCameraDirection(CameraType cam) const override;
	Vector3 ExternalCameraPosition( CameraType camType ) const override;
	Vector3 GetSpeakerPosition() const override;

	bool HasFlares( CameraType camType ) const override;

	float TrackingSpeed() const override {return 150;}
	float OutsideCameraDistance( CameraType camType ) const override {return 10;}

	float RifleInaccuracy() const;

	bool IsVirtual( CameraType camType ) const override;
	bool IsVirtualX( CameraType camType ) const override;
	bool IsGunner( CameraType camType ) const override;
	CursorMode GetCursorRelMode(CameraType camType) const override;
	void LimitCursor( CameraType camType, Vector3 &dir ) const override;
	void OverrideCursor( CameraType camType, Vector3 &dir ) const override;
	
	bool IsCommander( CameraType camType ) const override;
	bool ShowAim( int weapon, CameraType camType ) const override;
	bool ShowCursor( int weapon, CameraType camType ) const override;

	int InsideLOD( CameraType camType ) const override;
	// A man's inside view is his own body seen from his own eyes -- outdoors,
	// under the full sky.  Never damp its ambient like a vehicle cabin's.
	bool InsideLODIsEnclosed() const override {return false;}
	void InitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;
	void LimitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;

	LSError Serialize(ParamArchive &ar) override;

	NetworkMessageType GetNMType(NetworkMessageClass cls) const override;
	static NetworkMessageFormat &CreateFormat
	(
		NetworkMessageClass cls,
		NetworkMessageFormat &format
	);
	TMError TransferMsg(NetworkMessageContext &ctx) override;
	float CalculateError(NetworkMessageContext &ctx) override;

	void UnselectLauncher();
	void ProcessGetIn();

	USE_CASTING(base)
};

class Soldier: public Man
{
	typedef Man base;

	public:
	Soldier(VehicleType *name, bool fullCreate=true);
	~Soldier() override;

	float GetFieldCost( const GeographyInfo &info ) const override;
	float GetCost( const GeographyInfo &info ) const override;
	float GetCostTurn( int difDir ) const override;
	float GetTypeCost(OperItemType type) const override;
	float FireInRange( int weapon, float &timeToAim, const Target &target ) const override;

	int MissileIndex() const;

	void AIFire( float deltaT );
	void AIPilot(float deltaT, SimulationImportance prec);
	void DisabledPilot(float deltaT, SimulationImportance prec);

	void JoystickPilot( float deltaT );
	void KeyboardPilot( float deltaT, SimulationImportance prec);
	void SuspendedPilot( float deltaT, SimulationImportance prec);

	void FakePilot( float deltaT );
	bool FireWeapon( int weapon, TargetType *target ) override;
	void FireWeaponEffects(int weapon, const Magazine *magazine,EntityAI *target) override;

	void OnRecoilAbort() override;
	float GetRecoilFactor() const override;
	bool IsMachineGunFire() const override;

	void Simulate( float deltaT, SimulationImportance prec ) override;

	USE_CASTING(base)
};

}  // namespace Poseidon
