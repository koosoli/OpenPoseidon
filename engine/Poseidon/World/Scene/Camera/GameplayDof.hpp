#pragma once

// DOF-GAMEPLAY: depth of field while playing, chosen per situation so it never hides what the
// player needs to see.
//
// The rule every preset below obeys: what the player SCANS stays sharp. The blur shape is a thin
// lens in dioptres (Engine::GameplayDepthOfField), so with the focus on anything farther than
// ~20 m every distant unit, tree line and ridge has a circle of confusion well under a pixel. The
// gameplay presets then cap the far blur at 0-2 px and spend the effect where it does no harm:
// the rifle, the grass at your feet, a cockpit frame, and the soft pull when you look at
// something close. Scopes and binoculars get none at all -- you put an optic up to see detail.
//
// Picture Mode (dev panel) is untouched and wins while it is enabled.

namespace Poseidon
{
enum class GameplayDofSituation : int
{
    None = 0,       // nothing to do (no camera, mode off)
    OnFoot = 1,     // first person, hip
    Aim = 2,        // first person through iron / 3D sights: target sharp, weapon softened slightly
    Optics = 3,     // a scope, binoculars, a vehicle gunner sight: OFF
    Vehicle = 4,    // first person inside a vehicle
    ThirdPerson = 5,// external / group camera: subject in focus, wide sharp band
    Menu = 6,       // map, briefing, a dialog over the world: background blur
    Cutscene = 7,   // a scripted camera: stronger, autofocus
    FreeCamera = 8, // the dev free-fly camera: like on foot
};

struct GameplayDofInputs
{
    bool cameraEffect = false; // a camCreate/cameraEffect camera is active
    bool manualCamera = false; // ...and it is the dev free-fly holder
    bool menu = false;         // map, options or a user dialog is open
    int camType = 0;           // CameraType
    bool onFoot = false;       // the camera vehicle is a soldier
    bool throughSights = false;// 3D sights (LooksThroughSights)
    bool opticsModel = false;  // a 2D optic overlay (scope / binoculars) is shown
    float fov = 0.7f;          // camera field of view (tan half-angle style, as the engine has it)
    float subjectDepth = -1;   // view-space depth of the followed subject, metres (third person)
    float focusU = 0.5f;       // the weapon cursor on screen, 0..1 (autofocus point)
    float focusV = 0.5f;
};

/// 0 = off, 1 = subtle, 2 = cinematic (Options -> Graphics -> Depth of Field).
/// POSEIDON_DOF_GAMEPLAY=<0|1|2> overrides it for captures.
void SetGameplayDofMode(int mode);
int GetGameplayDofMode();

/// The situation the last update chose (dev panel readout).
GameplayDofSituation LastGameplayDofSituation();
const char* GameplayDofSituationName(GameplayDofSituation s);

/// Called once per frame after the camera is final. POSEIDON_DOF_SITUATION=<n> forces the
/// situation (captures from the free camera of a pose that would otherwise be "free camera").
void UpdateGameplayDepthOfField(const GameplayDofInputs& in);
} // namespace Poseidon
