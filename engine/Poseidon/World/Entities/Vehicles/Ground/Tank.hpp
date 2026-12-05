#pragma once

#include <Poseidon/World/Entities/Vehicles/TankOrCar.hpp>
#include <Poseidon/World/Weather/MudWheelTrail.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>
#include <Poseidon/World/Entities/Vehicles/MudClods.hpp>
#include <Poseidon/World/Weather/MudCoat.hpp>
#include <Poseidon/World/Weather/MudVehiclePrototype.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/GroundUnstick.hpp>
#include <Poseidon/World/Weather/MudWheelTrail.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>

namespace Poseidon
{
class TankType: public TankOrCarType
{
	typedef TankOrCarType base;
	friend class Tank;
	friend class TankWithAI;

	protected:
	Point3 _leftLightPos,_rightLightPos;
	Vector3 _leftLightDir,_rightLightDir;
	
	Point3 _gunnerPilotPos; // camera position - gunner view

	Point3 _missilePos,_missileDir; // missile position and direction
	//Point3 _shellPos,_shellDir; // shell position and direction
	Point3 _gunPos,_gunDir; // to do: gun position and direction

	Vector3 _cargoLightPos;	// light in cargo

	TurretType _mainTurret;
	TurretType _comTurret;

	Indicator _radarIndicator;
	Indicator _turretIndicator;
	IndicatorWatch _watch;
	

	// some tanks have observer turret mounted on the main turret
	// while some not
	bool _comTurretOnMainTurret;

	AnimationUV _leftOffset,_rightOffset;
	//Ref<Texture> _trackStill,_trackMove;
	//Animation _hatch, _hatch2;
	Hatch _hatchDriver, _hatchCommander, _hatchGunner;

	AnimationAnimatedTexture _animFire;

	// wheels movement animation
	// some wheels move up/down
	// all rotate around the X-axis
	AutoArray<AnimationWithCenter> _wheelsRotL;
	AutoArray<AnimationWithCenter> _wheelsRotR;
	AutoArray<AnimationWithCenter> _wheelsUpDownL;
	AutoArray<AnimationWithCenter> _wheelsUpDownR;
	AutoArray<AnimationWithCenter> _tracksUpDownL;
	AutoArray<AnimationWithCenter> _tracksUpDownR;
	// (OP) wheels with no track selection under them (podkolo*): the radius they feel the ground at, from below their
	// centre (TankType::InitShape: the first up/down wheel's height in the first level that has it)
	float _wheelRadius = 0.0f;
	// (OP) config opWheelDroop: how far a road wheel may hang below its rest (metres; the retail 5 cm). With the hull
	// carried up by an obstacle under one wheel the others hang towards the ground, and the track with them; held at
	// 5 cm they stayed up with the hull and the track stayed flat (owner, 2026-10-31). Arma 3's MBT_02: maxDroop 0.18.
	float _wheelDroop = 0.05f;
	// (OP) config opWheelLift: how far a road wheel may rise above its rest (the retail 30 cm): on a block higher
	// than that the wheel sank into it
	float _wheelRise = 0.3f;
	// (OP) config opTrackRowAbove: the height of a road wheel's track piece (podkolo) above the ground at rest (the
	// retail 10 cm; @OP_Tanks' band, 6 cm thick, 4 cm)
	float _trackRowAbove = 0.1f;

	// (OP) config opSuspension: the hull rides on its road wheels, each a spring and a damper of its own (Arma 3's
	// tanks: PhysX wheels with springStrength/springDamperRate), instead of on the land contact's stiff points.
	// opSuspensionSag: how far a wheel's spring is pressed in with the tank at rest (the stiffness follows: the
	// tank's weight shared by its wheels over this); opSuspensionDamping: the damper's share of critical damping.
	// opClimbHeight: what lies lower than this over the track's bottom the tracks climb rather than hit (a T-72:
	// 0.85 m). Off (0), the retail land contact.
	bool _suspension = false;
	// (OP) config opDriverOutGunElev (degrees): the gun's elevation while the driver is turned out (Tank::MoveWeapons;
	// 0, the retail level gun)
	float _driverOutGunElev = 0.0f;
	float _driverOutTurretTurn = 0.0f; // (OP) config opDriverOutTurretTurn (degrees): and the turret turned this far aside
	float _suspSag = 0.12f;
	float _suspDamping = 0.3f;
	float _climbHeight = 0.85f;
	// (OP) config opAISpeedCoef (optional, 0.3-1.5): the AI driver's wanted speed is scaled by it (TankWithAI::AIPilot);
	// 1, CWA's driver. Written for Arma 2 tanks by Arma1Config's VehicleHandlingText.
	float _aiSpeedCoef = 1.0f;
	// (OP) config opRoadPathCost=1: a road path costs only the road's object penalty, as
	// Car::GetPathCost does (TankWithAI::GetPathCost); 0, CWA's tank (the field's full price).
	bool _roadPathCost = false;
	// each up/down wheel's contact with the ground at rest, model space (the land contact's point under it), in the
	// order of _wheelsUpDownL/R; and the points of the tracks' front and rear runs that climb a step (op_track_l/r_###
	// off the bottom run, ahead of the first wheel and behind the last)
	AutoArray<Vector3> _suspContact[2];
	AutoArray<Vector3> _climbPoints;

	// (OP) a track modelled as links rather than a scrolling strip (@OP_Tanks): every point of selection op_track_l/r
	// rides its side's centre line (memory points op_track_l_000 ..., in the order a ground point moves as the tank
	// drives ahead), its bottom run lifted with the wheels over the ground and what lies on it
	struct TrackBand
	{
		Animation sel;
		AutoArray<Vector3> path; // model space, closed
		AutoArray<float> along;  // the path's length up to each point
		float length = 0.0f;
		// a point of the track: its piece (a link, a pin: what hangs together) and where it sits off the piece's place
		// on the line, along it (u) and off it (h)
		struct Point
		{
			int index, piece;
			float u, h;
		};
		// a piece's place on the line, and the line's heading there: the piece rides the line rigidly
		struct Piece
		{
			float s, angle;
		};
		mutable AutoArray<Point> points[MAX_LOD_LEVELS];
		mutable AutoArray<Piece> pieces[MAX_LOD_LEVELS];
		mutable bool bound[MAX_LOD_LEVELS] = {};
	};
	TrackBand _bands[2]; // left (op_track_l), right (op_track_r)
	bool HasTrackBands() const {return _bands[0].length > 0 || _bands[1].length > 0;}

	HitPoint _hullHit;
	HitPoint _trackLHit,_trackRHit;
	HitPoint _turretHit,_gunHit;

	public:
	
	TankType( const ParamEntry *param );
	void Load(const ParamEntry &par) override;
	void InitShape() override;
};

class Tank: public TankOrCar
{
	typedef TankOrCar base;
	// basic catterpillar vehicle (tank/APC) simulation
	protected:
	
	float _randFrequency;

	bool _forwardUsedAsBrake:1;
	bool _backwardUsedAsBrake:1;
	bool _parkingBrake:1;

	bool _doGearSound:1;

	WaterSource _leftWater,_rightWater;
	DustSource _fireDust;
	float _invFireDustTimeTotal;
	float _fireDustTimeLeft;
		
	WeaponFireSource _gunFire;
	WeaponCloudsSource _gunClouds;

	WeaponLightSource _mGunFire;
	int _mGunFireFrames;
	Foundation::UITime _mGunFireTime;
	int _mGunFirePhase;
	WeaponCloudsSource _mGunClouds;

	float _phaseL,_phaseR; // texture animation
	float _bandL = 0, _bandR = 0; // (OP) metres the tracks have run round their lines (TankType::TrackBand)
	float _wheelLift[2][16] = {}; // (OP) each up/down wheel's lift off its rest, the last animated frame's
	// (OP) TankType::_suspension: each road wheel's travel off its rest (+ up), set by the simulation, which the wheels
	// and the track rows under them are drawn at; valid while _suspActive (the complete simulation ran last)
	float _suspX[2][16] = {};
	bool _suspActive = false;
	
	TrackOptimized _track;

	Turret _mainTurret;
	Turret _comTurret;

	Ref<LightPointOnVehicle> _cargoLight;

	// thrust is relative, in range (-1.0,1.0)
	float _thrustLWanted,_thrustRWanted; // accelerate (left), accelerate (right)
	GroundUnstick _unstick; // getting free of a wall: TankWithAI::AIPilot had no back-off at all
	float _thrustL,_thrustR; // accelerate (left), accelerate (right)

	// Mud (same model as Car, MudTraction.hpp), per track where it matters:
	// 0 = left, 1 = right. Grip/spin/soft are carried from the previous step.
	MudWheelTrail _mudTracks[2];
	MudClodEmitter _mudClods[2];
	MudCoat _mudCoat;              // running gear ("wheels") and hull ("body")
	float _mudGrip = 1.0f;
	float _mudSpin = 0.0f;
	float _mudSoft = 0.0f;
	const EntityType* _mudFamilyType = nullptr;
	bool _mudTracked = false;      // a Tank-family class (tanks and APCs)

	public:
	Tank( VehicleType *name, Person *driver );

	const TankType *Type() const
	{
		return static_cast<const TankType *>(GetType());
	}

	void SimulateSuspension(Frame& moveTrans, Vector3Par wCenter, float deltaT, Vector3& torque, Vector3& friction,
		Vector3& torqueFriction, Vector3& totForce, bool brakeFriction, Vector3Par fSpeed, Vector3Par speed,
		Texture*& texture, float& maxUnder);
	void ObjectContact
	(
		Frame &moveTrans,
		Vector3Par wCenter,
		float deltaT,
		Vector3 &torque, Vector3 &friction, Vector3 &torqueFriction,
		Vector3 &totForce, float &crash

	);
	void LandFriction
	(
		Vector3 &friction, Vector3 &torqueFriction,
		Vector3 &torque,
		bool brakeFriction, Vector3Par fSpeed, Vector3Par speed,
		Vector3Par pCenter,
		float coefNPoints, Texture *texture
	);

	
	Vector3 Friction( Vector3Par speed );

	void MoveWeapons(float deltaT);

	bool IsAbleToMove() const override;
	bool IsAbleToFire() const override;
	bool IsPossibleToGetIn() const override;

	void StabilizeTurrets
	(
		Matrix3Val oldTrans, Matrix3Val newTrans,
		Matrix3Val oldTurretTrans
	);

	bool UseSimpleSimulation(SimulationImportance prec) const;

	void SimulateOptimized( float deltaT, SimulationImportance prec ) override;
	void PlaceOnSurface(Matrix4 &trans) override;
	void Simulate( float deltaT, SimulationImportance prec ) override;
	bool GetMudCoat(float& encoded, float& planeD, float& upPacked) const override;

	float GetEngineVol( float &freq ) const override;
	float GetEnvironVol( float &freq ) const override;

	void PerformFF( FFEffects &effects ) override;

	float GetHitForDisplay(int kind) const override;

	void Sound( bool inside, float deltaT ) override;
	void UnloadSound() override;

	bool IsTurret( CameraType camType ) const override;
	bool HasFlares( CameraType camType ) const override;

	void InitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;
	void LimitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;
	void LimitCursorHard(CameraType camType, Vector3 &dir) const override;

	float OutsideCameraDistance( CameraType camType ) const override {return 25;}
	Matrix4 TurretTransform() const;
	Matrix4 GunTurretTransform() const;
	Matrix4 ObsTransform() const;
	Matrix4 ObsGunTurretTransform() const;

	bool AnimateTexture
	(
		int level,
		float phaseL, float phaseR, float speedL, float speedR
	);
	bool IsAnimated( int level ) const override; // appearence changed with Animate
	bool IsAnimatedShadow( int level ) const override; // shadow changed with Animate
	void Animate( int level ) override;
	void Deanimate( int level ) override;
	void AnimateTrackBands(int level); // (OP) the link tracks round their lines (TankType::TrackBand)

	Vector3 AnimatePoint( int level, int index ) const override;
	void AnimateMatrix(Matrix4 &mat, int level, int selection) const override;

	RString DiagText() const override;

	void Draw( int level, ClipFlags clipFlags, const FrameBase &pos ) override;
	#if ALPHA_SPLIT
	void DrawAlpha( int level, ClipFlags clipFlags, const FrameBase &pos );
	#endif

	float Thrust() const override {return (fabs(_thrustL)+fabs(_thrustR))*0.5;}
	float ThrustWanted() const override {return (fabs(_thrustLWanted)+fabs(_thrustRWanted))*0.5;}

	float TrackingSpeed() const override {return 80;}

	// all tank weapons are linked
	// special case is guided missile, which is linked, but have weapon lock
	bool CalculateAimWeapon( int weapon, Vector3 &dir, Target *target ) override;
	bool AimWeapon(int weapon, Vector3Par direction) override;
	bool AimWeapon(int weapon, Target *target) override;
	bool CalculateAimObserver(Vector3 &dir, Target *target) override;
	bool AimObserver(Vector3Val dir) override;

	float GetAimed( int weapon, Target *target ) const override;
	Vector3 GetWeaponDirection( int weapon ) const override;
	Vector3 GetWeaponCenter( int weapon ) const override;

	Vector3 GetEyeDirection() const override;

	Vector3 GetWeaponDirectionWanted( int weapon ) const override;
	Vector3 GetEyeDirectionWanted() const override;

	Vector3P GetTurretAbsDirection() const;

	bool FireWeapon( int weapon, TargetType *target ) override;
	void FireWeaponEffects(int weapon, const Magazine *magazine,EntityAI *target) override;

	void Eject(AIUnit *unit) override;
	void JoystickPilot( float deltaT );
	void SuspendedPilot(AIUnit *unit, float deltaT ) override;
	void KeyboardPilot(AIUnit *unit, float deltaT ) override;
	void FakePilot( float deltaT ) override;
	void AIPilot(AIUnit *unit, float deltaT ) override{}

	bool HasHUD() const override {return true;}

	// its own class id: without one dyn_cast<Tank> answers yes for every object of its base
	USE_CASTING(base)
};

class TankWithAI: public Tank
{
	typedef Tank base;

	public:
	TankWithAI( VehicleType *name, Person *driver );
	~TankWithAI() override;

	float GetFieldCost( const GeographyInfo &info ) const override;
	float GetPathCost( const GeographyInfo &info, float dist ) const override;
	float GetCost( const GeographyInfo &info ) const override;
	float GetCostTurn( int difDir ) const override;
	float GetTypeCost(OperItemType type) const override;

	float FireAngleInRange( int weapon, Vector3Par rel ) const override;
	float FireInRange( int weapon, float &timeToAim, const Target &target ) const override;

	void Simulate( float deltaT, SimulationImportance prec ) override;
	void AIPilot(AIUnit *unit, float deltaT ) override;
	void AIGunner(AIUnit *unit, float deltaT ) override;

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
