#pragma once

#include <vector>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Scene/Indicator.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>


namespace Poseidon
{
class AirplaneType: public TransportType
{
	typedef TransportType base;

	friend class Airplane;
	friend class AirplaneAuto;

	protected:
	Vector3 _pilotPos; // neutral neck and head positions
	Vector3 _gunnerPos; // current head position

	Vector3 _rocketLPos,_rocketRPos;

	Vector3 _gunPos,_gunDir; // gun position and direction

	Vector3 _ejectSpeed;

	AnimationAnimatedTexture _animFire;

	AnimationRotation _rFlap,_lFlap;
	AnimationRotation _rAileronT,_lAileronT;
	AnimationRotation _rAileronB,_lAileronB;
	AnimationRotation _rRudder,_lRudder;
	AnimationRotation _rElevator,_lElevator;

	enum {MaxRotors=8};
	AnimationRotation _rotors[MaxRotors];
	AnimationSection _rotorStill, _rotorMove;

	AnimationWithCenter _fWheel,_rWheel,_lWheel;
	// Arma 1 models name the gear by the model.cfg skeleton (gear_1..3 with gear_N_axis,
	// wheel_N, struts) instead of "predni kolo"/"levy kolo": every part of one leg turns
	// with that leg about its axis. _a1GearFront: the forward-most leg (the nose gear).
	enum {MaxA1GearParts=32};
	AnimationWithCenter _a1Gear[MaxA1GearParts];
	bool _a1GearFront[MaxA1GearParts];
	// A model stored with its gear RETRACTED (the AV-8B): each part swings down by its leg's
	// angle as the gear comes down, instead of up as it retracts. 0 for the usual model.
	float _a1GearDownAngle[MaxA1GearParts] = {};
	// an Arma 1 wheel ("wheel_*") spins about its own centre as the plane rolls
	bool _a1GearWheel[MaxA1GearParts] = {};
	Vector3 _a1GearWheelCentre[MaxA1GearParts];
	bool _a1GearRestUp = false;
	int _nA1Gear = 0;
	// Arma 1 gear doors ("gear_N_hatch_M" about "gear_N_hatch_M_axis" in the memory LOD): open
	// at rest with the gear down, they close as it retracts. The closing angle is not in the
	// data we read (model.cfg is binarized away), so it is the turn that lifts the door
	// highest and brings it towards its leg -- flush under the well.
	enum {MaxA1Hatches=16};
	AnimationRotation _a1Hatch[MaxA1Hatches];
	float _a1HatchAngle[MaxA1Hatches] = {};
	int _nA1Hatch = 0;
	// An Arma 1 plane whose binarised model.cfg drives its gear (source "gear"): every part of
	// the gear moves 1:1 by its own angle about its own axis, carried by its parent bone (leg ->
	// piston, damper, wheel; doors on their own). Replaces the estimated legs and doors above.
	struct A1CfgGearPart
	{
		Animation sel;                  // the bone's selection (may be absent: a pass-through bone)
		int parent = -1;                // index in _a1CfgGear, -1: the airframe
		bool animated = false;
		Vector3 centre = VZero, axis = VAside; // a point on the axis, its unit direction (our coordinates)
		float angle0 = 0, angle1 = 0;   // radians, signed for our axis direction
		float value0 = 0, value1 = 1;   // the gear phase over which it turns
		bool wheel = false;             // "wheel_*": also spins as the plane rolls
		Vector3 wheelCentre = VZero;
	};
	std::vector<A1CfgGearPart> _a1CfgGear;

	Indicator _altRadarIndicator;
	Indicator _altRadarIndicator2;
	Indicator _altBaroIndicator;
	Indicator _speedIndicator;
	Indicator _vertSpeedIndicator;
	Indicator _vertSpeedIndicator2;
	Indicator _rpmIndicator;
	Indicator _compass, _compass2;
	IndicatorWatch _watch, _watch2;
	AnimationWithCenter _vario;
	Vector3 _varioDirection[MAX_LOD_LEVELS];

	Vector3 _lDust,_rDust;

	float _minGunTurn,_maxGunTurn; // gun movement
	float _minGunElev,_maxGunElev;
	bool _gearRetracting;
	float _landingSpeed;
	float _takeOffSpeed;
	float _stallSpeed;
	float _aileronSensitivity;
	// (OP) config opAerobatic: on the keyboard a held roll or pitch key flies the ailerons and elevator directly --
	// rolls, loops, split-S -- instead of steering to a bank of at most 64 degrees (AirplaneAuto::KeyboardPilot)
	bool _aerobatic = false;
	// (OP) config opTaxiReverse: on the ground A/D steer the nose wheel too (the rudder keys X/C did alone), and the
	// brake key held at a standstill rolls the plane slowly back (AirplaneAuto::KeyboardPilot, Airplane::Simulate)
	bool _taxiReverse = false;
	// (OP) config opGearFrontAngle: how far the nose leg ("predni kolo") folds about its axis, in half turns (0.58 the
	// retail planes'; negative folds it the other way -- the Sketchfab A-10's long leg, hinged near the nose, folded
	// forward stuck out ahead of it, so it folds back into the fuselage)
	float _gearFrontAngle = 0.58f;
	// (OP) config opGearMainAngle, opGearMainShift[]: how far the main legs ("levy kolo", "pravy kolo") fold about their
	// axes, in half turns (0.45 the retail planes'), and how far (model space, m) they move once folded -- the Sketchfab
	// A-10's wheels, folded forward alone, hung under the front of their pods (owner, 2026-11-02: "the rear wheels of
	// the a10 are still not inside of the body"); folded and slid back and up, they sit in them
	float _gearMainAngle = 0.45f;
	Vector3 _gearMainShift = VZero;
	// (OP) config opGearHideUp: the legs and wheels gone once fully up -- collapsed onto their hinges, inside the
	// airframe. The Sketchfab A-10's 0.9 m main wheels are deeper than its pods: no fold keeps them in (owner,
	// 2026-11-02: "fix the tire for good, it is still a little in the wing")
	bool _gearHideUp = false;
	float _elevatorSensitivity;
	float _wheelSteeringSensitivity;
	float _noseDownCoef;
	float _landingAoa;
	float _flapsFrictionCoef;
	
	public:
	AirplaneType( const ParamEntry *param );
	void Load(const ParamEntry &par) override;
	void InitShape() override;
	//! _a1CfgGear from the model's binarised model.cfg (ModelBoneParents.hpp), if it drives the gear
	void BuildA1CfgGear();
};

class Airplane: public Transport
{
	typedef Transport base;

	protected:
	Ref<IWave> _servoSound;

	bool _pilotGear;

	bool _rocketLRToggle;
	bool _gearDammage;

	int _pilotFlaps;

	float _pilotBrake;

	float _rndFrequency; // volume control - low down hero sound
	float _servoVol;

	float _gunYRot,_gunYRotWanted;
	float _gunXRot,_gunXRotWanted;
	float _gunXSpeed,_gunYSpeed;

	float _rpm; // on/off
	float _thrust,_thrustWanted; // turning motor on/off
	float _reverse = 0; // (OP) AirplaneType::_taxiReverse: 1 while backing on the ground
	// (OP) planeRoll: a script's barrel roll, flown on full aileron like the aerobatic keys (the physics turn the
	// plane, nothing sets its orientation): until when, which way (+1 right, -1 left); after it, it rolls on to upright
	float _scriptRollUntil = -1.0f;
	float _scriptRollDir = 0.0f;
	int _gearLogCode = -1; // (OP) POSEIDON_PLANE_GEAR_LOG: the last state logged
	bool _crashFireball = false; // (OP) the crash's fireball has gone up (CrashFireball)
	void CrashFireball();
	float _rotorSpeed;
	float _rotorPosition;
	float _elevator,_elevatorWanted;
	float _rudder,_rudderWanted;
	float _aileron,_aileronWanted;

	float _flaps; // actual flap position
	float _gearsUp; // actual gear position
	float _a1WheelPhase = 0; // Arma 1 wheels: rolled angle, radians
	float _brake;

	DustSource _leftDust,_rightDust;

	Vector3 _lastAngVelocity; // helper for prediction

	enum SweepState {SweepDisengage,SweepTurn,SweepEngage,SweepFire};
	SweepState _sweepState;
	Foundation::Time _sweepDelay;
	LinkTarget _sweepTarget;
	Vector3 _sweepDir;

	WeaponLightSource _mGunFire;
	int _mGunFireFrames;
	Foundation::UITime _mGunFireTime;
	int _mGunFirePhase;
	WeaponCloudsSource _mGunClouds;

	public:
	Airplane( VehicleType *name, Person *pilot );
	~Airplane() override;
	// (OP) planeRoll: barrel rolls, so many turns (negative: to the left), flown by the plane itself; false on the ground
	bool ScriptRoll(float turns);
	// (OP) the AI's state is flying about, not landing or taxiing (AirplaneAuto); the gear stays up then (Simulate)
	virtual bool CruisingFlight() const {return false;}

	const AirplaneType *Type() const
	{
		return static_cast<const AirplaneType *>(GetType());
	}

	bool IsAnimated( int level ) const override;
	bool IsAnimatedShadow( int level ) const override;
	void Animate( int level ) override;
	void Deanimate( int level ) override;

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

	void Draw( int level, ClipFlags clipFlags, const FrameBase &pos ) override;

	float DetectStall() const;
	void PerformFF( FFEffects &effects ) override;
	void Simulate( float deltaT, SimulationImportance prec ) override;

	void Sound( bool inside, float deltaT ) override;
	void UnloadSound() override;

	float GetEngineVol( float &freq ) const override;
	float GetEnvironVol( float &freq ) const override;

	Matrix4 InsideCamera( CameraType camType ) const override;
	int InsideLOD( CameraType camType ) const override;
	void InitVirtual( CameraType camType, float &heading, float &dive, float &fov ) const override;
	void LimitVirtual( CameraType camType, float &heading, float &dive, float &fov ) const override;
	bool IsVirtual( CameraType camType ) const override {return true;}
	bool IsContinuous(CameraType camType ) const override;
	float TrackingSpeed() const override {return 200;}

	bool Airborne() const override;

	SimulationImportance WorstImportance() const override {return SimulateVisibleFar;}
	SimulationImportance BestImportance() const override {return SimulateCamera;}

  Vector3 GetEyeDirection() const override;

	bool HasHUD() const override {return true;}

	LSError Serialize(ParamArchive &ar) override;

	void RepairGear() { _gearDammage = false; }

	// (OP) JET-FX: the throttle 0..1 and the type's top speed in m/s (World/Effects/JetFx.cpp)
	float JetFxThrust() const {return _thrust;}
	float JetFxMaxSpeed() const {return GetType()->GetMaxSpeedMs();}

	// its own class id: without one dyn_cast<Airplane> answers yes for every object of its base
	USE_CASTING(base)
};

enum AirplaneState
{
	TaxiIn,
	Takeoff,Flight,Marshall,Approach,Final,Landing,Touchdown,WaveOff,
	TaxiOff,
};

class AirplaneAuto: public Airplane
{
	typedef Airplane base;

	protected:
	float _pilotSpeed;
	float _pilotHeading;
	float _pilotHeight;
	float _defPilotHeight;

	Foundation::Time _pilotAvoidHigh;
	float _pilotAvoidHighHeight;
	Foundation::Time _pilotAvoidLow;
	float _pilotAvoidLowHeight;
	// (OP) planeCeiling: the AI pilot flies no higher than this over the ground (0: as it likes) -- its attack runs
	// climb to 500 m between passes; Conquest's air cover holds it low (owner, 2026-11-02: "it should also fly
	// relativly low"). Terrain avoidance still lifts it over.
	float _heightCeiling = 0;
	// diagnostic (OP_PLANE_DIAG=1): time to the next pilot-helper log line, and whether the type was logged
	float _planeDiagT = 0;
	bool _planeDiagHead = false;

	float _pilotDive;
	float _pilotBank;

	float _dirCompensate;  // how much we compensate for estimated change

	bool _pilotHelperBankDive;
	bool _pilotHelperHeight;
	bool _pilotHelperDir;
	bool _pilotHelperThrust;

	bool _pilotHeadingSet;
	bool _pilotDiveSet;
	// (OP) AirplaneType::_aerobatic: 0 flown by the helper; else the keys fly the controls directly, or (released
	// upside down) the roll goes on in this direction (+1 / -1) until the plane is upright
	float _aerobaticRoll = 0;
	bool _aerobaticKeys = false;

	bool _pressedForward,_pressedBack;
	bool _targetOutOfAim;

	float _forceDive; // dive necessary for aiming

	AutopilotState _state;
	AirplaneState _planeState;
	// Which of the world's airports this plane uses. In the air: the nearest its side may use (not closed or given
	// to another side by the mission) and does not know to be held by the enemy, else the nearest it may use, else
	// the nearest. Re-checked every 2 s: in the pattern it diverts only away from a field turned hostile or closed
	// (going around first when on short final). On the ground: the field it is on. -1 = not chosen yet.
	int _airport = -1;
	Foundation::Time _airportCheckTime;
	int Airport();

	public:
	AirplaneAuto( VehicleType *name, Person *pilot );

	void Simulate( float deltaT, SimulationImportance prec ) override;
	void AvoidGround( float minHeight );

	void DrawDiags() override;

	bool IsStopped() const override;
	void DammageCrew(EntityAI *killer, float howMuch, RString ammo) override;
	void Eject(AIUnit *unit) override;
	void Land() override;
	void CancelLand() override;
	void SetFlyingHeight(float val) override;
	bool CruisingFlight() const override {return _planeState == Flight || _planeState == Marshall || _planeState == WaveOff;}

	bool IsAway( float factor=1 ) override;

	void EngineOn() override;
	void EngineOff() override;

	void GetActions(UIActions &actions, AIUnit *unit, bool now) override;
	RString GetActionName(const UIAction &action) override;
	void PerformAction(const UIAction &action, AIUnit *unit) override;

	bool FireWeapon( int weapon, TargetType *target ) override;
	void FireWeaponEffects(int weapon, const Magazine *magazine,EntityAI *target) override;

	void KeyboardAny(AIUnit *unit, float deltaT) override;

	void DetectControlMode() const override;
	void KeyboardPilot(AIUnit *unit, float deltaT ) override;
	void JoystickDirPilot( float deltaT );
	void JoystickThrustPilot( float deltaT );
	void FakePilot( float deltaT ) override;

	enum PathResult
	{
		PathFinished,
		PathAborted, // obstacle
		PathGoing,
	};

	PathResult PathAutopilot( const Vector3 *path, int nPath );

	bool TaxiOffAutopilot();
	bool TaxiInAutopilot();

	void Autopilot
	(
		Vector3Par target, Vector3Par tgtSpeed, // target
		Vector3Par direction, Vector3Par speed // wanted values
	);
	void ResetAutopilot();

	float MakeAirborne() override;

	RString DiagText() const override;

	// AI interface

	bool CalculateAimWeapon( int weapon, Vector3 &dir, Target *target ) override;
	bool AimWeapon( int weapon, Vector3Par direction ) override;
	bool AimWeapon( int weapon, Target *target ) override;
	// (OP) a scripted `fire` goes off along the nose: the base aims the weapon up first, which a plane's fixed gun never
	// does, so `plane fire "..."` never fired (Z-a10-recoil, 2026-11-02: OP_FORCEFIRE_LOG "aimed 0" every half second)
	bool AimWeaponForceFire(int weapon) override { return true; }
	void SetHeightCeiling(float metres) { _heightCeiling = metres; }
	Matrix4 GunTransform() const;
	Vector3 GetWeaponDirection( int weapon ) const override;
	void LimitCursor( CameraType camType, Vector3 &dir ) const override;
	float GetAimed( int weapon, Target *target ) const override;

	float GetFieldCost( const GeographyInfo &info ) const override;
	float GetCost( const GeographyInfo &info ) const override;
	float GetCostTurn( int difDir ) const override;

	float FireInRange( int weapon, float &timeToAim, const Target &target ) const override;

	void MoveWeapons( float deltaT );

	void AvoidCollision();
	void AIGunner(AIUnit *unit, float deltaT) override;
	void AIPilot(AIUnit *unit, float deltaT ) override;

	LSError Serialize(ParamArchive &ar) override;

	NetworkMessageType GetNMType(NetworkMessageClass cls) const override;
	static NetworkMessageFormat &CreateFormat
	(
		NetworkMessageClass cls,
		NetworkMessageFormat &format
	);
	TMError TransferMsg(NetworkMessageContext &ctx) override;
	float CalculateError(NetworkMessageContext &ctx) override;
};

}  // namespace Poseidon
