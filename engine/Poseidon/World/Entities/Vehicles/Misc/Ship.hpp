#pragma once

#include <vector>
#include <Poseidon/World/Entities/Vehicles/Tracks.hpp>
#include <Poseidon/World/Entities/Vehicles/GearBox.hpp>

#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Entities/Weapons/Shots.hpp>

#include <Poseidon/IO/ParamFile/ParamFile.hpp>

namespace Poseidon
{
class ShipType: public TransportType
{
	typedef TransportType base;
	friend class Ship;
	friend class ShipWithAI;

	protected:
	Point3 _pilotPos; // camera position	
	Point3 _gunnerPilotPos; // camera position - gunner view
	Point3 _commanderPilotPos;

	Point3 _gunPos,_gunDir;

	AnimationAnimatedTexture _animFire;
	TurretType _turret;

	Matrix4 _toWheelAxis; // transformation
	AnimationWithCenter _drivingWheel;

	Matrix4 _toIndicatorSpeedAxis; // transformation
	AnimationWithCenter _indicatorSpeed;

	AnimationRotation _radar;
	// Tidewater's helm wheel ("tw_wheel" about the memory axis "osa volantu"): the 2001 "volant" takes its axis from
	// points in the pilot-view LOD, which a generated model cannot keep (faceless points), and drew the wheel away
	AnimationRotation _twWheel;
	// (OP) Tidewater's ensign: a flag of its own (config tidewaterEnsign, a CfgNonAIVehicles class with simulation
	// "flag"), flown as cloth at the memory point "tw_ensign" -- its frame there, the fabric's x along the boat's aft
	RString _twEnsignType;
	Matrix4 _twEnsignFrame;

	HitPoint _turretHit,_gunHit;

	public:
	// A hull described in the config (class TidewaterHull, written by generate_tidewater_boat.py for
	// Tidewater's own boat): its waterplane patches, inertia, propeller, rudder and keel, in model space.
	// Without it ShipTidewater.cpp scales Tidewater's reference hull to the model's box.
	struct TidewaterHull
	{
		static constexpr int MaxSamples = 32;
		bool valid = false;
		int samples = 0;
		Vector3 sample[MaxSamples];
		float area[MaxSamples] = {};
		float depth[MaxSamples] = {}; // design depth under the waterline (Tidewater's -p.y)
		Vector3 origin;               // Tidewater's boat-frame origin (the design waterline) in the model
		Vector3 inertia;              // about x (pitch), y (yaw), z (roll)
		float maxThrust = 0, pitchSpeed = 0, reverseFactor = 0.45f;
		Vector3 propeller, rudder;
		int stations = 0;
		float stationZ[8] = {}, stationArea[8] = {};
		float lateralY = 0;
		int contacts = 0;
		Vector3 contact[8];
		// the hull's outline (waterMask[]: half beam at the sheer, stern and bow z, sheer height aft
		// and at the bow, Tidewater's frame): the water renderer draws no sea inside it
		bool waterMask = false;
		float maskHalfBeam = 0, maskStern = 0, maskBow = 0, maskSheerAft = 0, maskSheerBow = 0;
	};
	const TidewaterHull &GetTidewaterHull() const {return _twHull;}

	protected:
	TidewaterHull _twHull;
	void LoadTidewaterHull(const ParamEntry &par);
	// (OP) a roadway (deck) for a model that has none, from its geometry's level faces
	void SynthesizeDeck();

	public:
	// (OP) A battery of turrets a script trains and fires (Conquest's warship, generate_battleship.py; ShipBattery.cpp):
	// per turret N (1..4) the selections "op_turret_N" (the house with its guns) and "op_guns_N" turning about the
	// memory axes "op_turret_N_axis" / "op_guns_N_axis", and the guns' memory points "op_muzzle_N_K" / "op_breech_N_K".
	static constexpr int MaxBatteryTurrets = 4;
	static constexpr int MaxBatteryGuns = 3;
	struct BatteryTurret
	{
		AnimationRotation body, guns;
		float restYaw = 0;               // where the guns point at rest: radians about y from the model's +z
		float yawSign = 1, elevSign = 1; // which way an animation angle turns them (measured from the axes)
		int nGuns = 0;
		Vector3 muzzle[MaxBatteryGuns], breech[MaxBatteryGuns]; // model space, at rest
	};
	int BatteryTurrets() const {return _batteryTurrets;}
	// (OP) radar antennas that turn all the time (the battleships' masts): selection "op_radar_N" about the memory axis
	// "op_radar_N_axis" (owner, 2026-10-31: "make it that the radar of both battleships are spinning")
	static constexpr int MaxRadars = 4;
	AnimationRotation _spinRadar[MaxRadars];
	int _spinRadars = 0;

	protected:
	int _batteryTurrets = 0;
	BatteryTurret _battery[MaxBatteryTurrets];
	float _batteryArc = 2.6f; // radians each way of rest a turret may train (config batteryArc, degrees)
	SoundPars _batterySound;   // config batterySound[]
	RString _batteryAmmo = "Shell120"; // config batteryAmmo: what lands where the helm's rounds fall
	float _batteryReload = 3.0f; // config batteryReload: seconds a turret takes to load its next salvo
	// (OP) a big hull's rest draft, keel to waterline (config opDraft): the model's painted waterline. Without it the
	// big-ship float puts her keel 4 * GeometrySphere / 80 under the water.
	float _opDraft = 0.0f;
	void InitBattery();

	public:
	ShipType( const ParamEntry *param );
	void Load(const ParamEntry &par) override;
	void InitShape() override;
};

// The draft a hull of this length floats at in the Tidewater boat model (ShipTidewater.cpp); the wake
// simulation uses the same.
float ShipDesignDraft(float length);

class Ship: public Transport
{
	typedef Transport base;

	public:
	const Ship *AsShip() const override {return this;}
	protected:
	Vector3 _lastAngVelocity;
	float _randFrequency;

	bool _pilotBrake:1;
	bool _targetOutOfAim:1;

	Turret _turret;

	WeaponLightSource _mGunFire;
	int _mGunFireFrames;
	Foundation::UITime _mGunFireTime;
	int _mGunFirePhase;
	WeaponCloudsSource _mGunClouds;

	WaterSource _leftEngine,_rightEngine;
	WaterSource _leftWater,_rightWater;
		
	float _thrustLWanted,_thrustRWanted; // accelerate (left), accelerate (right)
	float _thrustL,_thrustR; // accelerate (left), accelerate (right)

	float _sink; // current sink status

	// Tidewater boat model (ShipTidewater.cpp): its own 120 Hz integrator and the water under each hull
	// sample from the previous frame (height, the water's vertical velocity, where it was asked, slope).
	static constexpr int TwSamples = 21; // the generic hull's 7 x 3 grid
	static constexpr int TwMaxSamples = ShipType::TidewaterHull::MaxSamples;
	struct TidewaterState
	{
		float acc = 0;
		bool hasWater = false;
		float rudder = 0, throttle = 0, rpm = 0;
		float waterH[TwMaxSamples] = {}, waterV[TwMaxSamples] = {}, qx[TwMaxSamples] = {}, qz[TwMaxSamples] = {},
			gx[TwMaxSamples] = {}, gz[TwMaxSamples] = {};
		float heaveSpeed = 0; // last hull vertical speed relative to the water (ripples)
		// (OP) the drawn sea from the renderer's queries (DrawnWaterQuery): the result set the samples'
		// anchors came from, when it arrived, and each sample's height in it
		bool fromQuery = false;
		uint32_t qVersion = 0;
		double qSeconds = 0;
		float anchorH[TwMaxSamples] = {};
		float switchOff[TwMaxSamples] = {}; // a source switch's height jump, fading out
		bool settled = false;             // past its first step (placed at its draft if it began afloat)
	} _tw;
	bool SimulateTidewater(float deltaT, Frame& moveTrans);

	// Men standing on this hull's roadway (decks): carried with every move the hull makes, so the deck
	// does not slide out from under them (Man::UpdatePlatform registers them).
	OLinkArray<Vehicle> _riders;
	void CarryRiders(const Matrix4& before);
	// (OP) vehicles lashed to the deck (the battleship's helicopter), each at its place in the model, held there until
	// a crew has had its engine running for a while (a crewed helicopter left loose on a heaving deck was lost); then it
	// is an ordinary rider, carried until it lifts off
	struct Parked
	{
		OLink<Vehicle> vehicle;
		Matrix4 local;
		bool crewed = false; // held even with a pilot in it, until Unpark (a crew waiting on deck for orders)
		Foundation::Time running = TIME_MAX; // its engine running since (a crew about to take off)
	};
	AutoArray<Parked> _parked;
	// what left the deck in the last 30 s (destroyed on it, or lifted off it): its crash and blast are still the deck's
	OLinkArray<Vehicle> _lostCargo;
	Foundation::Time _lostCargoAt = TIME_MIN;
	bool _wideRoadway = false; // listed in Landscape::AddWideRoadway
	void LoseCargo(Vehicle *v);
	bool Carries(const Object *obj) const;
	float _helmYaw = 0, _helmSpeed = 0; // the big-ship helm's rate of turn and speed (SteerBigShip)
	// (OP) the sea a big hull's buoyancy patches feel, smoothed in time (Simulate: a 6000 t hull is not thrown about by
	// one steep wave)
	float _seaFiltered[15] = {};
	bool _seaFilterSet = false;

	// (OP) Tidewater's boat sounds (SeaSoundscape.hpp): water lapping the hull at rest, rushing past it under way,
	// chop slapping it
	Ref<IWave> _twLap, _twRush, _twEngine;
	float _twSlapT = 0;
	float _twEngineOn = 0; // Tidewater's engine spool (0 off .. 1 running)
	// (OP) share of the hull's ground contacts in water at the last step (1 afloat, 0 wholly on land): the
	// propeller's grip (Ship::Simulate)
	float _waterShare = 1.0f;
	// (OP) Tidewater's ensign (ShipType::_twEnsignType), created at its first draw
	Ref<Flag> _twEnsign;
	bool _twEnsignTried = false;
	void DrawEnsign(const Matrix4 &transform, float dist2, float z2, const LightList &lights);

	bool _hasDeck = false; // its model has a roadway LOD (counted in DeckShips)

	// (OP) the battery (ShipBattery.cpp): each turret's training and elevation (radians from rest), its guns' recoil
	// (1 just fired .. 0 run out) and when it has reloaded; the point it is trained on, and each gun's flash and smoke
	static constexpr int BatteryGunCount = ShipType::MaxBatteryTurrets * ShipType::MaxBatteryGuns;
	float _batteryYaw[ShipType::MaxBatteryTurrets] = {}, _batteryElev[ShipType::MaxBatteryTurrets] = {};
	float _batteryRecoil[ShipType::MaxBatteryTurrets] = {}, _batteryLoaded[ShipType::MaxBatteryTurrets] = {};
	Vector3 _batteryTarget = VZero;
	bool _batteryAiming = false;
	int _batteryNext = 0; // the turret to fire next
	bool _batteryEffects = false; // the flashes and smoke loaded (at the first salvo: the type's shape may not be loaded
	                              // when the ship is made)
	WeaponFireSource _batteryFire[BatteryGunCount];
	WeaponCloudsSource _batteryClouds[BatteryGunCount];
	// (OP) the helm's own gunnery (ShipBattery.cpp): the arrow keys lay the battery -- a bearing off the bow and a
	// range -- the fire key fires the next turret that bears, and its rounds land where they were laid
	bool _helmGuns = false;   // the helmsman has taken the guns (an arrow key or fire), they follow his laying
	float _helmBearing = 0.0f; // radians off the bow, to starboard
	float _helmRange = 2000.0f;
	float _helmLaid = -1e9f;      // when the helm last laid or fired (Glob.time): the view follows the laying a while
	float _helmViewBearing = 0.0f; // the third-person view's bearing off the bow, swinging after the laying
	struct HelmRound
	{
		float at;
		Vector3 pos;
	};
	std::vector<HelmRound> _helmRounds;
	// (OP) a script's barrage (shipBarrage, in any mission: owner, 2026-11-01, "it should be anyways be accessible
	// outside of conquest"): the rounds still to fire on the point, when the next turret may, when it was ordered
	int _scriptRounds = 0;
	Vector3 _scriptAim = VZero;
	float _scriptNext = 0.0f, _scriptSince = 0.0f;
	void StepScriptBarrage();
	Vector3 HelmAimPoint() const;
	void HelmGunsInput(float deltaT, bool left, bool right, bool up, bool down, bool fire);
	void LandHelmRounds();
	// where turret t wants to be for the target: false when the target is beyond its arc
	bool BatteryWants(int t, float& yaw, float& elev) const;
	void BatteryMatrices(int t, int level, Matrix4& body, Matrix4& guns) const;
	void SimulateBattery(float deltaT);
	void AnimateBattery(int level);
	void DeanimateBattery(int level);

	public:
	// (OP) the battery: train on a point (world space; a script's order), whether every turret that can bear is on
	// it, and fire the next turret that bears and has reloaded -- its guns' muzzles (world) and the shells' time of
	// flight to the point; 0 guns when none is ready
	bool BatteryAim(Vector3Par target);
	void BatteryStand();
	bool BatteryTrained() const;
	int BatterySalvo(Vector3 *muzzles, float &flight);
	// a barrage of `rounds` on a point (world space) from a script, not Conquest: the turrets train, fire in turn as
	// each bears and has loaded, and the rounds land where they were laid (as the helm's do); false without a battery
	bool ScriptBarrage(Vector3Par target, int rounds);
	// the helm's laying, for the HUD's impact marker: where the rounds fall, the range, their time of flight and
	// whether a turret bears on it and is loaded; false when the helm has not taken the guns
	// and, when none is, the seconds until the next turret has loaded
	bool HelmGunnery(Vector3 &aim, float &range, float &flight, bool &ready, float &loading) const;

	void SteerBigShip(float deltaT);
	// moved by a script (Conquest's sailing order), carrying what stands on the deck with it
	void MoveCarrying(const Matrix4 &to);

	void AddRider(Vehicle *rider);
	void Park(Vehicle *vehicle, bool crewed = false);
	// let go of a vehicle lashed with `crewed`: an ordinary rider from now, carried until it lifts off
	void Unpark(Vehicle *vehicle);
	// her own roadway under a world point: the highest deck face at or below it (world y), or false if none (the
	// landscape's road search finds an object only within about 25 m of its middle: a 216 m hull's ends are beyond it)
	bool DeckY(Vector3Par pos, float &y);
	void RemoveRider(Vehicle *rider);
	// boats with a deck in the world: while there are none, no man looks for one under his feet
	static int DeckShips();
	protected:

	public:
	Ship( VehicleType *name, Person *driver );
	~Ship() override;

	const ShipType *Type() const
	{
		return static_cast<const ShipType *>(GetType());
	}
	
	Vector3 DragFriction( Vector3Par speed );
	Vector3 DragForce( Vector3Par speed );

	void MoveWeapons(float deltaT);
	float Rigid() const override {return 0.1;}

	void Simulate( float deltaT, SimulationImportance prec ) override;
	void DoDammage(EntityAI *owner, Vector3Par pos, float val, float valRange, RString ammo) override;

	float GetEngineVol( float &freq ) const override;
	// a boat with a deck keeps her lights as her helmsman left them when he steps out onto it or moves to a seat
	bool LightsStayUnmanned() const override {return _hasDeck;}
	float GetEnvironVol( float &freq ) const override;

	Matrix4 InsideCamera( CameraType camType ) const override;
	// the third-person view looks along the helm's laying while he lays and fires the guns (ShipBattery.cpp)
	Vector3 GetCameraDirection( CameraType camType ) const override;
	int InsideLOD( CameraType camType ) const override;
	bool IsVirtual( CameraType camType ) const override;
	void InitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;
	void LimitVirtual
	(
		CameraType camType, float &heading, float &dive, float &fov
	) const override;

	float OutsideCameraDistance( CameraType camType ) const override
	{
		return floatMax(20,GetShape()->GeometrySphere()*2);
	}
	Matrix4 TurretTransform() const;
	Matrix4 GunTurretTransform() const;

	void Draw( int level, ClipFlags clipFlags, const FrameBase &pos ) override;
	void DrawProxies
	(
		int level, ClipFlags clipFlags,
		const Matrix4 &transform, const Matrix4 &invTransform,
		float dist2, float z2, const LightList &lights
	) override;

	bool AnimateTexture
	(
		int level,
		float phaseL, float phaseR, float speedL, float speedR
	);
	bool IsAnimated( int level ) const override; // appearence changed with Animate
	bool IsAnimatedShadow( int level ) const override; // shadow changed with Animate
	void Animate( int level ) override;
	void Deanimate( int level ) override;

	Vector3 AnimatePoint( int level, int index ) const override;
	void AnimateMatrix(Matrix4 &mat, int level, int selection) const override;

	void Sound( bool inside, float deltaT ) override;
	void UnloadSound() override;

	float TrackingSpeed() const override {return 80;}

	// all tank weapons are linked
	// special case is guided missile, which is linked, but have weapon lock
	bool AimWeapon( int weapon, Vector3Par direction ) override;
	bool AimWeapon( int weapon, Target *target ) override;
	float GetAimed( int weapon, Target *target ) const override;
	Vector3 GetWeaponDirection( int weapon ) const override;
	Vector3 GetWeaponCenter( int weapon ) const override;
	
	bool FireWeapon( int weapon, TargetType *target ) override;
	void FireWeaponEffects(int weapon, const Magazine *magazine,EntityAI *target) override;

	void Eject(AIUnit *unit) override;

	// A boat with a deck: a swimmer within reach of its side climbs aboard (ATClimbAboard)
	void GetActions(UIActions &actions, AIUnit *unit, bool now) override;
	RString GetActionName(const UIAction &action) override;
	Texture *GetShownFlagTexture() override;
	void PerformAction(const UIAction &action, AIUnit *unit) override;
	// the point of the deck's lowest walkable level beside `worldPos`, if a swimmer there can reach it
	bool DeckPointNear(Vector3Par worldPos, Vector3 &deck) const;

	Vector3 GetDriverGetInPos(Person *person, Vector3Par pos) const override;
	Vector3 GetCommanderGetInPos(Person *person, Vector3Par pos) const override;
	Vector3 GetGunnerGetInPos(Person *person, Vector3Par pos) const override;
	Vector3 GetCargoGetInPos(Person *person, Vector3Par pos) const override;
	Vector3 GetCargoGetOutPos(Person *person) const override;
	// boats in deep water: board / leave right beside the hull (swimmers cannot drown)
	Vector3 PlaceGetInPos(Person *person, Vector3Par memPos, Vector3Par upos) const;

	void SuspendedPilot(AIUnit *unit, float deltaT ) override;
	void KeyboardPilot(AIUnit *unit, float deltaT ) override;
	void JoystickPilot( float deltaT );
	void FakePilot( float deltaT ) override;
	void AIPilot(AIUnit *unit, float deltaT ) override{}

	bool HasHUD() const override {return true;}

	void ResetStatus() override;

	LSError Serialize(ParamArchive &ar) override;

	// TW-WATER W6: the engines' thrust (0..1) for the renderer's wake (PresentationSnapshot)
	float WakeThrust() const {return 0.5f*(fabs(_thrustL)+fabs(_thrustR));}
};

class ShipWithAI: public Ship
{
	typedef Ship base;

public:
	enum StopState
	{
		SSNone,
		SSFindPath,
		SSMove,
		SSStop
	};

protected:
	Vector3 _stopPosition;
	StopState _stopState;

public:
	ShipWithAI( VehicleType *name, Person *driver );
	~ShipWithAI() override;

	float GetFieldCost( const GeographyInfo &info ) const override;
	float GetCost( const GeographyInfo &info ) const override;
	float GetCostTurn( int difDir ) const override;
	float FireInRange( int weapon, float &timeToAim, const Target &target ) const override;

	void Simulate( float deltaT, SimulationImportance prec ) override;
	void AIGunner(AIUnit *unit, float deltaT ) override;
	void AIPilot(AIUnit *unit, float deltaT ) override;

	Vector3 GetStopPosition() const override {return _stopPosition;}

	LSError Serialize(ParamArchive &ar) override;

	NetworkMessageType GetNMType(NetworkMessageClass cls) const override;
	static NetworkMessageFormat &CreateFormat
	(
		NetworkMessageClass cls,
		NetworkMessageFormat &format
	);
	TMError TransferMsg(NetworkMessageContext &ctx) override;
	float CalculateError(NetworkMessageContext &ctx) override;

protected:
	void FindStopPosition() override;
	void Autopilot(AIUnit *unit, float &speedWanted, float &headChange, float &turnPredict);
};

}  // namespace Poseidon
