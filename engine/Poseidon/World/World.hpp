#pragma once

#include <map>
#include <vector>
#include <Poseidon/Core/Types.hpp>
#include <Poseidon/Core/Game/FixedStepAccumulator.hpp>
#include <Poseidon/World/Entities/Vehicles/Vehicle.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/UI/InGame/InGameUI.hpp>
#include <Poseidon/UI/OptionsUI.hpp>
#include <Poseidon/Input/InputContext.hpp>

namespace Poseidon { class Landscape; }
#include <Poseidon/Foundation/Types/LLinks.hpp>
#include <Poseidon/Game/Scripting/Scripts.hpp>
#include <Poseidon/IO/ParamFile/ParamFileCtx.hpp>
#include <Poseidon/Graphics/Cursor/ICursorOverlay.hpp>

class GameState;
struct MissionHeader;
class ControlsContainer;


namespace Poseidon
{
class Script;
struct InputContextResolution;

DEFINE_ENUM_BEG(CameraType)
	CamInternal,CamGunner,CamExternal,CamGroup,
	MaxCameraType
DEFINE_ENUM_END(CameraType)

typedef void (Entity::*VehicleSimulation)( float deltaT, SimulationImportance prec );

enum StartVehicle {StartSoldier,StartHelicopter,StartAPC,StartSeaGull};

extern StartVehicle PlayStart;

class HeliPilotWaypoints;
class SeaGullPilotCommander;
class TankPilotFollow;
class CarPilotFollow;
class SoldierPilotFollow;

class BMPPlayer;
class BMPWithAI;

class VehicleList: public RefArray<Entity>, public SerializeClass
{
	public:
	void Insert( Entity *object ) {RefArray<Entity>::Add(object);}
	void Add( Entity *object );

	LSError Serialize(ParamArchive &ar) override;
};

class Transport;
class SensorList;

enum PreloadedVType
{
	VTypeStatic,
	VTypeBuilding, // all static but fortreses
	VTypeStrategic, VTypeNonStrategic,
	VTypeObjective,VTypePrimaryObjective,VTypeSecondaryObjective,
	VTypeTarget,
	VTypeAllVehicles,
	VTypeAir,VTypePlane,
	VTypeShip,VTypeBigShip,
	VTypeAPC,VTypeTank,VTypeCar,
	VTypeMan,
	NPreloadedVTypes,
};

enum GameMode
{
	GModeNetware,
	GModeArcade,
	GModeIntro,
};

struct AnimationDescriptor;

class CameraEffect: public RefCountWithLinks
{
	protected:
	OLink<Object> _object; // effect base
	Matrix4 _transform;

	public:
	CameraEffect( Object *object ); // each camera effect is assinged to something
	~CameraEffect() override;
	
	Object *GetObject() const {return _object;}
	void SetObject( Object *obj ) {_object=obj;}

	virtual void Simulate( float deltaT ) {}
	virtual Matrix4 GetTransform() const {return _transform;} // get camera position
	virtual float GetFOV() const {return -1;} // set to default
	virtual bool IsInside() const {return false;} // set to default
	virtual void Draw() const; // draw anything
	virtual bool IsTerminated() const {return true;}

	virtual int GetType() const = 0;
	LSError Serialize(ParamArchive &ar);
	static CameraEffect *CreateObject(ParamArchive &ar);
};

DECL_ENUM(CamEffectPosition)
DECL_ENUM(CamEffectName)

class TitleEffect: public RefCountWithLinks
{
	public:
	virtual void Draw() {}
	virtual void Simulate( float deltaT ) {}
	virtual void Terminate() {}
	virtual void Prolong( float time ) {}

	virtual bool IsTerminated() const {return true;}
	virtual bool IsTransparent() const {return true;}
};

} // namespace Poseidon
// TitEffectName's enum is defined at global scope (TitEffects.hpp); forward-declare it
// globally here too — a Poseidon-scoped forward-decl is ambiguous with ::TitEffectName.
DECL_ENUM(TitEffectName)
namespace Poseidon
{
DECL_ENUM(EndMode)

class VehiclesDistributed : public SerializeClass
{
	friend class World;

	VehicleList _visibleNear;
	VehicleList _visibleFar;
	VehicleList _invisibleNear;
	VehicleList _invisibleFar;

	public:
	void Clear();

	void Add( Entity *vehicle ); // add to list and landscape
	void Insert( Entity *vehicle ); // add to list only

	void Delete( Entity *vehicle ); // delete from list and landscape
	void Remove( Entity *vehicle ); // delete from list only
	int Find( Entity *vehicle ) const;

	int Size() const;

	Entity *Get( int index ) const;

	LSError Serialize(ParamArchive &ar) override;
};



DEFINE_ENUM_BEG(VehicleListType)
	VLTVehicle,
	VLTAnimal,
	VLTBuilding,
	VLTCloudlet,
	VLTFast,
	VLTOut,
DEFINE_ENUM_END(VehicleListType)

struct GridInfo
{
	float zoomMax;
	RString format;
	RString formatX;
	RString formatY;
	float stepX;
	float stepY;
	float invStepX;
	float invStepY;

	GridInfo(float z, RString f, RString fX, RString fY, float sX, float sY)
	{
		zoomMax = z; format = f; formatX = fX; formatY = fY;
		stepX = sX; invStepX = sX == 0 ? 0 : 1.0f / sX; stepY = sY; invStepY = sY == 0 ? 0 : 1.0f / sY;
	}
	GridInfo()
	{
		zoomMax = 0;
		stepX = 0; invStepX = 0; stepY = 0; invStepY = 0;
	}
};


DECL_ENUM(AICenterMode)

/// The clock the renderer animates with (water, clouds, foliage sway): the simulation clock at the
/// DRAWN time, i.e. between the last two ticks by the same interpolation alpha the objects are
/// drawn with (REN-INTERP-001). Glob.time only moves on fixed 1/60 s ticks, so at 87 fps about
/// one frame in three saw no advance at all and every wave stepped unevenly ("as if it skipped
/// frames"). Equals Glob.time when paused or with POSEIDON_RENDER_INTERP=0.
float PresentationClockSeconds();

class World
{
	protected:
	Engine *_engine;
	SRef<AbstractUI> _ui;
	SRef<AbstractOptionsUI> _userDlg;
	SRef<AbstractOptionsUI> _options;
	SRef<AbstractOptionsUI> _channel;
	SRef<AbstractOptionsUI> _chat;
	SRef<AbstractOptionsUI> _voiceChat;
	SRef<ControlsContainer> _warningMessage;
	// Polymorphic cursor strategy — viewer mode installs a
	// ViewerCursorOverlay; in-game / menu modes leave this null and
	// rely on the existing ControlsContainer / DrawHUDNonAI cursor
	// machinery.  Set once at world init; null-checked at the draw
	// site, so there are no IsViewerMode() gates scattered around.
	SRef<::Poseidon::ICursorOverlay> _cursorOverlay;
	Scene _scene;
	SRef<AbstractOptionsUI> _map;
	SRef<SensorList> _sensorList;
	Ref<CameraEffect> _cameraEffect;
	Ref<TitleEffect> _titleEffect;
	Ref<TitleEffect> _cutEffect;
	// Arma 3's numbered cut layers ("10 cutText [...]"): one effect each, drawn in layer order
	// with _cutEffect as layer 0; SetCutEffect fills the layer SetCutLayer chose
	std::map<int, Ref<TitleEffect>> _cutLayers;
	int _cutLayer = 0;
	// A title / cut layer a script blacked the screen with (BLACK, BLACK OUT, BLACK FADED), and since
	// when: Arma 3 missions lift a stuck one (LiftStuckBlack).
	const TitleEffect* _blackEffect = nullptr;
	Poseidon::Foundation::UITime _blackSince;
	RefArray<Script> _scripts;
	LLink<Script> _cameraScript;

	Ref<VehicleType> _preloadedVType[NPreloadedVTypes];
	ParamOwnerList _activeAddons;

	GameMode _mode;
	
	float _acceleratedTime;
	bool _firstFrame;

	Foundation::UITime _channelChanged;

	RefArray<Entity> _cloudlets;

	VehicleList _fastVehicles;
	
	VehiclesDistributed _vehicles;
	VehiclesDistributed _animals;
	VehiclesDistributed _buildings;

	RefArray<Entity> _outVehicles; // soldiers in vehicles, or in transit between lists

	Foundation::Time _nearImportanceDistributionTime;
	Foundation::Time _farImportanceDistributionTime;
	void DistributeImportances
	(
		VehiclesDistributed &target, VehicleList &list,
		SimulationImportance prec, const Vector3 *viewerPos, int nViewers
	);

	void DistributeNearImportances( VehiclesDistributed &list );
	void DistributeFarImportances( VehiclesDistributed &list );

	void DistributeNearImportances();
	void DistributeFarImportances();

	void GetViewerList(StaticArrayAuto<Vector3> &viewers);

	FindArray< InitPtr<AttachedOnVehicle> > _attached;

	Ref<AICenter> _eastCenter,_westCenter,_guerrilaCenter,_civilianCenter,_logicCenter;

	OLink<Object> _cameraOn;
	Vector3 _lookFocus = VZero; // SetLookFocus
	bool _lookFocusOn = false;
	// The object queued at its inside (cockpit / first-person) LOD this frame, or null.
	// Scene's DrawSortObject routes ONLY this object as a cockpit draw. A plain pointer on purpose:
	// it is only ever COMPARED (never dereferenced) within the frame that set it. Held as an OLink it
	// crashed in LLink's constructor on the owner's mission (FIX-COCKPIT-001 follow-up).
	const Object* _drawInsideVehicle = nullptr;
	OLink<Person> _playerOn;
	OLink<Person> _realPlayer;
	OLinkArray<Person> _players;

	float _actualOvercast; // use for weather changes simulation
	float _wantedOvercast;
	float _speedOvercast; // speed of change

	float _actualFog;
	float _wantedFog;
	// FOG-HOLD: a fog the player set by hand (Weather tab "Fog amount", POSEIDON_TEST_FOG) stays
	// put -- the weather's random drift and the mission's forecast no longer move it. < 0 = not held.
	float _heldFog = -1.0f;
	// Every SetWeather call counts here; Whole World live weather (EarthLiveWeather) stands down once the
	// count moves past its own last call, so a mission or script that sets the weather wins.
	uint32_t _weatherSerial = 0;
	uint32_t _liveWeatherSerial = 0;
	bool _liveWeatherYielded = false;
	float _speedFog; // speed of change

	// geography latitude - positive is south
	float _latitude;
	// geography longitude - positive is east
	float _longitude;

	float _weatherTime;
	float _nextWeatherChange; // time when _wantedOvercast should be reached

	float _timeToSkip;

	// Debug: freeze the weather-change simulation (overcast/fog forecast) so scrubbing
	// the time-of-day in the dev panel doesn't roll new weather / shrink the view range.
	bool _freezeWeather = false;

	bool _playerManual;
	bool _playerSuspended;

	bool _editor = false; // world can be create in world editing or game playing mode
	bool _showMap = false;
	bool _showCompass = false;
	bool _showWatch = false;
	bool _noDisplay = false;
	bool _enableSimulation = false;
	bool _simulationFocus = false; // true when application should run and render
	bool _enableRadio = false;

	bool _cameraExternal = false;

	bool _endDialogEnabled = false;
	bool _endForced = false;

	bool _forceMap = false;

	int _userInputDisabled;

	float _camHeading[MaxCameraType];
	float _camHeadingWanted[MaxCameraType];
	float _camDive[MaxCameraType];
	float _camDiveWanted[MaxCameraType];
	float _camFOV[MaxCameraType];
	float _camFOVWanted[MaxCameraType];
	float _camNear[MaxCameraType]; // zoom by going near
	float _camMaxDist[MaxCameraType]; // smooth camera distance

	CameraType _camTypeMain;
	CameraType _camType;

	Link <RadioChannel> _channelVehicle;
	Link <RadioChannel> _channelGroup;
	Link <RadioChannel> _channelSide;
	SRef <RadioChannel> _radio;
	SRef<Speaker> _speaker;

	Foundation::UITime _missionEndExpired;
	EndMode _endMission;

	int _nextMagazineID;

	Vector3 _ilsPosEast; // east airports
	Vector3 _ilsDirEast;
	Vector3 _ilsPosWest; // west airports
	Vector3 _ilsDirWest;
	Vector3 _ilsPosCiv; // civilian airports
	Vector3 _ilsDirCiv;

	AutoArray<Vector3> _taxiInPathsEast;
	AutoArray<Vector3> _taxiOffPathsEast;
	AutoArray<Vector3> _taxiInPathsWest;
	AutoArray<Vector3> _taxiOffPathsWest;
	AutoArray<Vector3> _taxiInPathsCiv;
	AutoArray<Vector3> _taxiOffPathsCiv;

	// Every airport of the world: [0] the main one (ilsPosition / ilsDirection / ilsTaxiIn / ilsTaxiOff), then
	// each class of CfgWorlds >> world >> SecondaryAirports (Arma's convention; none = the main one only, as
	// before). An AI plane uses the nearest its side may use (AirplaneAuto::Airport).
	public:
	struct Airport
	{
		Vector3 pos, dir;
		AutoArray<Vector3> taxiIn, taxiOff;
		// the class name ("main" or the world's airportName for [0]); a mission's say (setAirportClosed,
		// setAirportSide): closed to all, or only for this side and its friends (-1: anyone)
		RString name;
		bool closed = false;
		int side = -1;
	};
	protected:
	std::vector<Airport> _airports;

	float _gridOffsetX;
	float _gridOffsetY;
	AutoArray<GridInfo> _gridInfo;

	protected:
	
	void BrowseCamera( int dir );
	void InitCameraPars();

	public:
	World( Engine *engine, bool editor=false );
	virtual ~World();

	void SetActiveChannels();

	private: // no copy possible
	World(); // no default constructor
	World( const World &src );
	void operator =( const World &src );

	public:
	void InsertSeaGulls();

	void InitGeneral(); // at the beginning of InitXX
	void InitGeneral( const ParamEntry &cfg );
	void InitGeneral( ArcadeIntel &intel );
	void InitClient();	// InitVehicles for multiplayer client
	void AdjustSubdivision(GameMode mode);
	void AdjustSubdivisionGrid(float grid);

	void InitCenter(AICenterMode mode, AICenter *cnt);
	bool InitVehicles( GameMode mode, ArcadeTemplate &t );
	void InitLandscape( Landscape *landscape );
	void InitEditor( Landscape *landscape, Entity *cursor );
	void InitFinish();

	int GetMagazineID() {return _nextMagazineID++;}

	void SetViewerPhase( float time );
	float GetViewerPhase() const;

	void ReloadViewer( void *buf, int len, const char *classDesc );
	void ReloadViewer( const char *filename, const char *classDesc );
	void ReloadViewerCore( LODShapeWithShadow *shape, const char *classDesc );

	void StartViewer( const char *modelPath, const char *animPath = "" );

	void SetViewerAnimation( const char *animPath );
	void ReloadViewerTextures();
	void ResetViewer();
	void DrawViewerSceneAddons();
	void TickViewerControls(float deltaT);
	Object* GetViewerObject() const;

	const ICursorOverlay* GetCursorOverlay() const { return _cursorOverlay; }
	ICursorOverlay*       GetCursorOverlay()       { return _cursorOverlay; }

	AbstractOptionsUI* GetOptions()   const { return _options; }
	AbstractOptionsUI* GetUserDlg()   const { return _userDlg; }
	AbstractOptionsUI* GetChannel()   const { return _channel; }
	AbstractOptionsUI* GetChat()      const { return _chat; }
	AbstractOptionsUI* GetVoiceChat() const { return _voiceChat; }
	ControlsContainer* GetWarningMessage() const { return _warningMessage; }

	AbstractUI* GetUI() const { return _ui; }

	bool GetILS( Vector3 &pos, Vector3 &dir, TargetSide side );

	const AutoArray<Vector3> GetTaxiInPath( TargetSide side );
	const AutoArray<Vector3> GetTaxiOffPath( TargetSide side );
	// The same for one of the world's airports (0 = the main one; out of range = the main one).
	int AirportCount() const { return static_cast<int>(_airports.size()); }
	int NearestAirport( Vector3Par pos ) const;
	// by number (0 = the main one) or name, case-insensitive; -1 when there is none
	int FindAirport( const char *name ) const;
	const Airport &GetAirport( int airport ) const {return _airports[airport];}
	void SetAirportClosed( int airport, bool closed ) {_airports[airport].closed = closed;}
	void SetAirportSide( int airport, int side ) {_airports[airport].side = side;}
	bool GetILS( Vector3 &pos, Vector3 &dir, TargetSide side, int airport );
	const AutoArray<Vector3> GetTaxiInPath( TargetSide side, int airport );
	const AutoArray<Vector3> GetTaxiOffPath( TargetSide side, int airport );

	float GetGridOffsetX() const {return _gridOffsetX;}
	float GetGridOffsetY() const {return _gridOffsetY;}
	const GridInfo *GetGridInfo(float zoom) const;
	void ParseCfgWorld();

	void CleanUpDeinit();
	void CleanUpInit();
	void CleanUp();
	void Clear();
	void Reset();
	
	bool MouseControlEnabled() const; // check if mouse can be used to control
	bool LookAroundEnabled() const;

	bool IsUserInputEnabled() const {return _userInputDisabled <= 0;}
	void DisableUserInput(bool disable = true);

	void SetCameraEffect( CameraEffect *effect );
	CameraEffect *GetCameraEffect() const {return _cameraEffect;}

	void SetCameraScript( Script *script );
	Script *GetCameraScript() const;

	void StartCameraScript( Script *script );
	void TerminateCameraScript();
	
	void SetTitleEffect( TitleEffect *effect );
	TitleEffect *GetTitleEffect() const {return _titleEffect;}

	void FreelookChange(bool active);

	bool IsEndDialogEnabled() const {return _endDialogEnabled;}
	void EnableEndDialog(bool enable = true) {_endDialogEnabled = enable;}

	bool IsEndForced() const {return _endForced;}
	void ForceEnd(bool force = true) {_endForced = force;}

	void SetCutEffect( TitleEffect *effect );
	TitleEffect *GetCutEffect() const {return _cutLayer == 0 ? _cutEffect.GetRef() : CutLayerEffect(_cutLayer);}
	void SetCutLayer(int layer) {_cutLayer = layer;}
	TitleEffect *CutLayerEffect(int layer) const {auto it = _cutLayers.find(layer); return it == _cutLayers.end() ? nullptr : it->second.GetRef();}
	// The effect just set by titleText / cutText holds the screen black (see _blackEffect).
	void NoteBlackEffect( const TitleEffect *effect );
	// Arma 3 (--arma3): a mission whose scripts went black and never come back (they wait on Arma 3
	// features this engine lacks) is shown after 30 s, with a log line, instead of staying black.
	void LiftStuckBlack();

	void AddScript(Script *script);
#if POSEIDON_DIAG
	// DIAG-001: diag_scripts
	int DiagNScripts() const {return _scripts.Size();}
	Script *DiagScript(int i) const {return _scripts[i];}
#endif
	void TerminateScript(Script *script);
	// ends every running script; returns how many there were
	int TerminateAllScripts();

	void AddAttachment( AttachedOnVehicle *attach );
	void RemoveAttachment( AttachedOnVehicle *attach );

	void DeleteAnyVehicle( Entity *vehicle );
	void RemoveAnyVehicle( Entity *vehicle );

	Entity *GetVehicle( int i ) const {return _vehicles.Get(i);}
	void CaptureRenderPrevFrames(); // REN-INTERP-001, before each fixed-step tick
	int NVehicles() const {return _vehicles.Size();}
	void AddVehicle( Entity *vehicle );
	void RemoveVehicle( Entity *vehicle );
	void InsertVehicle( Entity *vehicle );
	void DeleteVehicle( Entity *vehicle );

	Entity *GetAnimal( int i ) const {return _animals.Get(i);}
	int NAnimals() const {return _animals.Size();}
	void AddAnimal( Entity *vehicle ) {_animals.Add(vehicle);}
	void RemoveAnimal( Entity *vehicle ){_animals.Remove(vehicle);}
	void InsertAnimal( Entity *vehicle ){_animals.Insert(vehicle);}
	void DeleteAnimal( Entity *vehicle ){_animals.Delete(vehicle);}

	Entity *GetBuilding( int i ) const {return _buildings.Get(i);}
	int NBuildings() const {return _buildings.Size();}
	void AddBuilding( Entity *vehicle ) {_buildings.Add(vehicle);}
	void RemoveBuilding( Entity *vehicle ){_buildings.Remove(vehicle);}
	void InsertBuilding( Entity *vehicle ){_buildings.Insert(vehicle);}
	void DeleteBuilding( Entity *vehicle ){_buildings.Delete(vehicle);}

	Entity *GetFastVehicle( int i ) const {return _fastVehicles[i];}
	int NFastVehicles() const {return _fastVehicles.Size();}
	void AddFastVehicle( Entity *object ){_fastVehicles.Add(object);}
	void RemoveFastVehicle( Entity *object ) {_fastVehicles.Delete(object);}

	Entity *GetOutVehicle( int i ) const {return _outVehicles[i];}
	int NOutVehicles() const {return _outVehicles.Size();}
	void AddOutVehicle( Entity *object );
	void RemoveOutVehicle( Entity *object );

	bool ValidateOutVehicle(Entity *veh, bool complex=true) const;
	bool ValidateOutVehicles(bool complex=true) const;
	
	Entity *GetCloudlet( int i ) const {return _cloudlets[i];}
	int NCloudlets() const {return _cloudlets.Size();}
	void AddCloudlet( Entity *object ){_cloudlets.Add(object);}
	void RemoveCloudlet( Entity *object ){_cloudlets.Delete(object);}
	
	void PerformSound( VehiclesDistributed &list, Entity *inside, float deltaT );
	void PerformSound( VehicleList &list, Entity *inside, float deltaT );
	void PerformSound( Entity *inside, float deltaT );

	void UnloadSounds( VehiclesDistributed &list );
	void UnloadSounds( VehicleList &list );
	void UnloadSounds();
	
	void BackgroundSimulate
	(
		float deltaT, float noAccDeltaT, Entity *cameraVehicle, bool insideVehicle
	);
	InputContextResolution ResolveInputContextResolution() const;
	InputContext ResolveInputContext() const;
	void UpdateInputContext();
	// The simulation-only tail of a frame. Rendering remains in Simulate while
	// the outer game loop is converted to drive this at a fixed rate.
	void StepSimulation(float deltaT, float noAccDeltaT, Entity *cameraVehicle, bool updateVisibility);
	// SIM-815: env-gated (POSEIDON_TICK_HASH=1) per-tick state recorder -- folds
	// entity positions/velocities, the camera, the sequential RNG draw counter
	// and the resident-shape count into one log line per fixed step, so two
	// runs' logs diffed by tick name the first divergent tick and the field
	// class that moved. One branch per tick when the env var is unset.
	void RecordTickStateHash();
	// Paces StepSimulation. A MEMBER, not a function-local static: a static
	// outlives the World that filled it, so loading a new mission would inherit
	// the previous one's leftover fraction and could run a stray catch-up tick
	// on the first frame of the new world. Per-World it simply dies with the
	// world it belongs to.
	FixedStepAccumulator _simulationSteps;
	void Simulate( float deltaT, bool &enableDraw );
	void PerformAI( float deltaT, float noAccDeltaT );
	void ProcessNetwork();
	void SimulateAllVehicles
	(
		float deltaT, float noAccDeltaT, Entity *cameraVehicle
	);
	void SimulateLandscape( float deltaT );
	void SimulateScripts();
	void MoveOutAndDelete( VehicleList &vehicles, float deltaT, bool applyMove=false );
	void MoveOutAndDelete( VehiclesDistributed &vehicles, float deltaT, bool applyMove=false );
	void SimulateOnly
	(
		VehicleList &vehicles,
		float deltaT, VehicleSimulation simul, Entity *insideVehicle,
		SimulationImportance prec
	);
	void SimulateOnly
	(
		VehiclesDistributed &vehicles,
		float deltaT, VehicleSimulation simul, Entity *insideVehicle,
		SimulationImportance maxPrec
	);
	void SimulateVehicles
	(
		float deltaT, VehicleSimulation simul, Entity *insideVehicle
	);
	void SimulateBuildings( float deltaT, VehicleSimulation simul );

	void SimulateFastVehicles( float deltaT, VehicleSimulation simul );
	void SimulateCloudlets( float deltaT );
	void UpdatePrecipitationPhase(); // WINTER-SNOW (PrecipitationPhase.hpp)

	void PrimaryAllowSwitch( int ms );
	void SecondaryAllowSwitch();
	void SecondaryIsFinished();

	Transport *FindFreeVehicle( Person *driver ) const;

	void VehicleSwitched( Object *from, Object *to );

	void SwitchCameraTo( Object *vehicle, CameraType cam );
	void BrowseCamera( Object *vehicle );

	Object* CameraOn() const {return _cameraOn;}
	// A second place someone is looking at (Conquest's commander camera: what it follows or points at): the
	// simulation treats it as a viewer, so what is there runs at the near rate, not the 15 Hz far step.
	void SetLookFocus(const Vector3& at) {_lookFocus = at; _lookFocusOn = true;}
	void ClearLookFocus() {_lookFocusOn = false;}
	const Object* DrawInsideVehicle() const {return _drawInsideVehicle;}
	Person* PlayerOn() const;
	Person* GetRealPlayer() const;
	void SetRealPlayer(Person *veh);

	bool PlayerManual() const {return _playerManual;}
	void SetPlayerManual( bool manual ) {_playerManual=manual;}

	bool GetPlayerSuspended() const {return _playerSuspended;}
	void SetPlayerSuspended( bool susp ) {_playerSuspended=susp;}

	AIUnit *FocusOn() const;

	GameMode GetMode() const {return _mode;}
	EndMode GetEndMode() const {return _endMission;}
	void SetEndMode(EndMode m) {_endMission = m;}

	RadioChannel &GetRadio();
	const RadioChannel &GetRadio() const;
	Speaker *GetSpeaker() const {return _speaker;}
	void SetSpeaker(RString speaker, float pitch);

	const VehicleType *Preloaded( PreloadedVType type ) const
	{
		PoseidonAssert( type<=NPreloadedVTypes );
		return _preloadedVType[type];
	}

	void SwitchPlayerTo(Person *veh);

	float GetAcceleratedTime() const {return _acceleratedTime;}
	void SetAcceleratedTime( float time ) {_acceleratedTime=time;}
	
	void SkipTime(float time);

	// Debug: while set, SimulateLandscape does not advance the weather-change forecast
	// (overcast/fog), so dev-panel time scrubbing changes only the sun/sky.
	void SetFreezeWeather(bool freeze) {_freezeWeather = freeze;}
	bool IsWeatherFrozen() const {return _freezeWeather;}

	// The simulated (not the forecast) weather scalars. Read-only; SetWeather is
	// the way to change them, and it drives them through the normal transition.
	// The Weather dev tab needs the current values to seed its sliders and to
	// pass fog through unchanged when only overcast is being edited.
	float GetOvercast() const {return _actualOvercast;}
	float GetFog() const {return _actualFog;}


	AbstractUI *UI() const {return _ui;}
	AbstractOptionsUI *Options() const {return _options;}
	AbstractOptionsUI *UserDialog() const {return _userDlg;}
	AbstractOptionsUI *Map() const {return _map;}
	AbstractOptionsUI *ChatChannel() const {return _channel;}
	AbstractOptionsUI *Chat() const {return _chat;}
	AbstractOptionsUI *VoiceChat() const {return _voiceChat;}

	void OnChannelChanged();

	bool IsSimulationEnabled() const;
	void SetSimulationEnabled(bool val) { _enableSimulation = val; }
	bool IsDisplayEnabled() const;
	bool IsUIEnabled() const;
	bool HasOptions() const;
	bool HasMap() const {return (_showMap || _forceMap) && _map != nullptr;}
	bool IsCameraExternal() const {return _cameraExternal;}
	bool HasCompass() const;
	bool HasWatch() const;
	void ForceMap(bool force = true) {_forceMap = force;}
	void DestroyOptions(int exitCode);
	void DestroyMap(int exitCode);
	void DestroyChat(int exitCode);
	void DestroyVoiceChat(int exitCode);
	void HandleVoiceChatShortcuts();
	void CreateMainOptions();
	void CreateEndOptions(int mode);
	void CreateChat();
	void CreateVoiceChat(bool pushToTalk = false);
	void CreateMainMap();
	void CreateWarningMessage(RString text);
	bool SetUserDialog(AbstractOptionsUI *dlg)
	{
		if (_userDlg) return false;
		else
		{
			_userDlg = dlg;
			return true;
		}
	}
	void DestroyUserDialog() {if (_userDlg) _userDlg.Free();}

	void EnableRadio( bool val=true ) {_enableRadio = val;}
	bool IsRadioEnabled() const {return _enableRadio;}
	void SetSimulationFocus( bool val ) {_simulationFocus=val;}
	bool GetSimulationFocus() const {return _simulationFocus;}

	bool GetRenderingDisabled() const {return _noDisplay;}

	void StartIntro();
	void StopIntro();

	void StartLogo();
	void StopLogo();

	void DoKeyDown( unsigned nChar, unsigned nRepCnt, unsigned nFlags );
	void DoKeyUp( unsigned nChar, unsigned nRepCnt, unsigned nFlags );
	Poseidon::ControllerUiScene GetControllerUiScene() const;
	bool DoControllerUiAction(Poseidon::ControllerUiAction action);
	bool IsEditorControllerUiActive();
	void DoChar( unsigned nChar, unsigned nRepCnt, unsigned nFlags );
	void DoIMEChar( unsigned nChar, unsigned nRepCnt, unsigned nFlags );
	void DoIMEComposition( unsigned nChar, unsigned nFlags );

	CameraType GetCameraType() const {return _camType;}
	CameraType GetCameraTypeWanted() const {return _camTypeMain;}
	//! The Numpad-Enter person-view toggle (internal <-> external), callable
	//! without the key: the dev panel's Zeus tab offers it as a button, because
	//! the default binding is unreachable on a keyboard with no numpad and the
	//! difficulty gate in SetCamera still applies either way.
	void TogglePersonView();
	
	Scene *GetScene() {return &_scene;}
	Engine *GetEngine() const {return _engine;}
	void AddSensor( Person *vehicle );
	SensorList *GetSensorList() const {return _sensorList;}
	void RemoveSensor( Entity *vehicle );
	void RemoveTarget( Entity *vehicle );

	GameState *GetGameState() const {return &GGameState;}

	float Visibility( AIUnit *from, Object *to ) const;
	Foundation::Time VisibilityTime( AIUnit *from, Object *to ) const;

	AICenter *GetWestCenter() const {return _westCenter;}
	AICenter *GetEastCenter() const {return _eastCenter;}
	AICenter *GetGuerrilaCenter() const {return _guerrilaCenter;}
	AICenter *GetCivilianCenter() const {return _civilianCenter;}
	AICenter *GetLogicCenter() const {return _logicCenter;}
	AICenter *GetCenter(TargetSide side);
	AICenter *CreateCenter(TargetSide side);
	void DeleteCenter(TargetSide side);
	void AddCenter(AICenter *center);	// used in multiplayer
	void RemoveCenter(AICenter *center);	// used in multiplayer

	void ScanPlayers(StaticArrayAuto< OLink<Person> > &players); // used in multiplayers

	void SetWeather(float overcast, float fog, float time);
	// Arma 3 forceWeatherChange: overcast, fog and scripted rain are at their wanted values now.
	void ForceWeatherChange();
	// FOG-HOLD: set the fog now and keep it there until the next HoldFog (< 0 releases it).
	void HoldFog(float fog);
	bool FogHeld() const { return _heldFog >= 0.0f; }
	// Whole World live weather, once a frame from SimulateLandscape (EarthLiveWeather.hpp)
	void TickLiveWeather();
	void SetDate(int year, int month, int day, int hour, int minute);
	float GetLatitude() const {return _latitude;}
	float GetLongitude() const {return _longitude;}

	private:
	// load/save support
	LSError Serialize(ParamArchive &ar, int message);
	LSError SerializeVehicles(ParamArchive &ar);

	public:
	void SwitchLandscape( const char *name );
	void ActivateAddons(const FindArrayRStringCI &addons);
	bool CheckAddon(const ParamEntry &entry);

	LSError Load(const char *name, int message);
	LSError Save(const char *name, int message) const;

	bool LoadBin(const char *name, int message);
	bool SaveBin(const char *name, int message) const;

	void SaveCrash() const;

	void ResetIDs() const;
	void RemoveIDs() const;

	bool CheckVehicleStructure() const;
};

extern World *GWorld;

#define GLOB_WORLD ( GWorld )

// create AI vehicle
EntityAI *NewVehicle( VehicleType *type, RString shapeName=nullptr, bool fullCreate=true);

EntityAI *NewVehicle( RString typeName, RString shapeName=nullptr, bool fullCreate=true);

Entity *NewNonAIVehicle( RString typeName, RString shapeName=nullptr, bool fullCreate=true);

Object *NewObject( RString typeName );

}  // namespace Poseidon
