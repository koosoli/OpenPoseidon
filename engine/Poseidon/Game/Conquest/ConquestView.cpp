// SPDX-License-Identifier: GPL-3.0-or-later
// The Conquest commander view: see ConquestView.hpp.
//
// This is a player-facing screen, not a dev tool: it keeps its own look (system typefaces,
// dark glass cards, side-coloured accents) instead of the dev panel's default ImGui style.

#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/platform.hpp>

// The PCH pulls in Logging.hpp, which #defines DebugLog() as a macro and
// collides with the ImGui::DebugLog() method. Same dance as DebugOverlay.cpp.
#ifdef DebugLog
#undef DebugLog
#endif

#include <imgui.h>
#include <SDL3/SDL.h>

#include <Poseidon/Game/Conquest/ConquestView.hpp>
#include <Poseidon/Game/Conquest/ConquestReferee.hpp>
#include <Poseidon/Game/Conquest/ConquestVoice.hpp>
#include <Poseidon/Input/InputSubsystem.hpp>
#include <Poseidon/Dev/NpcChat/NpcChat.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatUi.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatParadee.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSecrets.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSettings.hpp>
#include <Poseidon/Dev/NpcChat/NpcChatSapi.hpp>

#include <Poseidon/AI/AIGroup.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Modules/Modules.hpp>
#include <Poseidon/Game/Commands/GameStateExt.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/Entities/Infantry/Person.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Airplane.hpp>
#include <Poseidon/World/Entities/Vehicles/Air/Helicopter.hpp>
#include <Poseidon/World/Entities/Vehicles/Ground/Tank.hpp>
#include <Poseidon/UI/InGame/InGameUI.hpp>
#include <Poseidon/UI/OptionsUI.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/World/Entities/Vehicles/Misc/Ship.hpp>
#include <Poseidon/World/Entities/Vehicles/Transport.hpp>
#include <Poseidon/World/Scene/Camera/CamEffects.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Camera/CameraHold.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/World.hpp>
#include <Evaluator/express.hpp>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <array>
#include <string>
#include <vector>

// The cutscene letterbox state, defined at global scope in WorldSetup.cpp (see DebugOverlay.cpp).
extern bool showCinemaBorder;
void ShowCinemaBorder(bool show);

namespace Poseidon::Conquest::View
{
namespace
{
constexpr float Pi = 3.14159265f;
constexpr float PickPixels = 20.0f;
constexpr float MinDistance = 3.0f;       // down among the soldiers
constexpr float MaxDistance = 9000.0f; // the whole island (12.8 km) in view; owner 2026-10-26: "zoom out further"
constexpr float FollowMinDistance = 2.2f; // a followed soldier: close, never inside him
constexpr float EdgePanDelay = 0.35f;     // the pointer rests this long at a screen edge before the view pans
constexpr float MinPitch = 2.0f;          // degrees: the camera can come down to the ground
constexpr float MaxPitch = 88.0f;

// ---- look ----

constexpr ImU32 ColPanel = IM_COL32(13, 17, 24, 226);
constexpr ImU32 ColEdge = IM_COL32(255, 255, 255, 24);
constexpr ImU32 ColCard = IM_COL32(255, 255, 255, 10);
constexpr ImU32 ColCardHover = IM_COL32(255, 255, 255, 22);
constexpr ImU32 ColText = IM_COL32(236, 240, 246, 255);
constexpr ImU32 ColMuted = IM_COL32(146, 157, 173, 255);
constexpr ImU32 ColGood = IM_COL32(96, 214, 132, 255);
constexpr ImU32 ColWarn = IM_COL32(255, 186, 82, 255);
constexpr ImU32 ColBad = IM_COL32(240, 92, 82, 255);
constexpr ImU32 ColSelect = IM_COL32(110, 226, 255, 255);

struct Fonts
{
    bool tried = false;
    ImFont* body = nullptr;    // Segoe UI
    ImFont* bold = nullptr;    // Segoe UI Semibold
    ImFont* display = nullptr; // Bahnschrift: headings and numbers
};

Fonts& Font()
{
    static Fonts f;
    return f;
}

// System typefaces, read where the system keeps them (nothing is shipped); the default font
// stands in where they are missing.
void LoadFonts()
{
    Fonts& f = Font();
    if (f.tried || !ImGui::GetCurrentContext()) // no overlay (a headless run): nothing to load into
        return;
    f.tried = true;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    const auto load = [&](const char* path, float size) -> ImFont*
    {
        std::error_code ec;
        return std::filesystem::exists(path, ec) ? atlas->AddFontFromFileTTF(path, size) : nullptr;
    };
#ifdef _WIN32
    f.body = load("C:/Windows/Fonts/segoeui.ttf", 16.0f);
    f.bold = load("C:/Windows/Fonts/seguisb.ttf", 16.0f);
    f.display = load("C:/Windows/Fonts/bahnschrift.ttf", 22.0f);
#else
    f.body = load("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", 16.0f);
    f.bold = load("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", 16.0f);
#endif
    if (!f.bold)
        f.bold = f.body;
    if (!f.display)
        f.display = f.bold;
}

ImFont* Pick(ImFont* font)
{
    return font ? font : ImGui::GetFont();
}

ImVec2 Measure(ImFont* font, float size, const char* text)
{
    return Pick(font)->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
}

void Put(ImDrawList* draw, ImFont* font, float size, ImVec2 at, ImU32 colour, const char* text, bool shadow = false)
{
    if (shadow)
        draw->AddText(Pick(font), size, ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 170), text);
    draw->AddText(Pick(font), size, at, colour, text);
}

void Label(ImFont* font, float size, ImU32 colour, const char* text)
{
    ImGui::PushFont(Pick(font), size);
    ImGui::PushStyleColor(ImGuiCol_Text, colour);
    ImGui::TextUnformatted(text);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

ImU32 WithAlpha(ImU32 colour, float alpha)
{
    const int a = static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
    return (colour & 0x00FFFFFFu) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
}

std::string CallsignFull(int id)
{
    return Callsign(id);
}

// ---- state ----

struct ScreenPoint
{
    float x = 0.0f;
    float y = 0.0f;
};

struct Flash
{
    float x = 0.0f;
    float y = 0.0f;
    Uint64 ticks = 0;
};

struct State
{
    bool active = false;
    OLink<CameraVehicle> camera;
    bool prevCinema = true;
    bool prevGrab = true;
    float focusX = 0.0f;
    float focusY = 0.0f;
    float yaw = 0.0f;    // radians; 0 looks north
    float pitch = 55.0f; // degrees below the horizon
    float distance = 450.0f;
    std::vector<int> selected;
    OLink<Person> unit;      // the one soldier clicked, inside the selected squad
    OLink<EntityAI> follow;  // the camera keeps him (or his vehicle) centred
    bool dragPan = false;    // Ctrl + left drag moves the view
    float edgeHeld = 0.0f;   // seconds the pointer has rested at a screen edge (it pans after EdgePanDelay)
    bool targeting = false;  // the next left click places the mortar barrage
    bool targetAir = false;  // ... or the air strike
    bool targetCover = false; // ... the air strike's plane as air cover (with targetAir)
    bool targetEngage = false; // ... or the selected squads' target (Engage)
    bool targetGo = false;     // ... or the point the selected squads go to (Go to)
    int targetDuty = 0;        // ... or a standing order's point or squad: 1 seek and destroy, 2 patrol, 3 escort
    int baseInfo = -1;         // the base whose command tent was clicked: its card
    bool optionsOpen = false;
    bool deployOpen = true;  // the DEPLOY / SUPPORT panel (B, or the top bar's Deploy): open from the start (owner,
                             // 2026-10-28: "make the deploy settings visible on default")
    bool deployFolded = false; // ... folded to its header ("but make them also collapsible")
    bool shipSelected = false; // the side's warship is selected: right click sails it, or fires its guns
    float dive = 0.0f;         // metres the view has gone under the sea (tilted down past the lowest pitch)
    bool helpOpen = false;   // the controls row (H)
    bool squadsCollapsed = false; // the squad list folded to its header (and the squads in a firefight)
    bool voiceOpen = false;  // the AI & voice panel (HQ conversation, the LLM, voice in and out)
    std::vector<ImU32> miniColours; // the minimap's ground, MiniCells x MiniCells, north up
    int miniCells = 0;
    bool setupGrab = false;  // the setup screen freed the mouse
    bool endGrab = false;    // the end screen freed the mouse
    bool endClosed = false;  // ... and the player closed it to look on
    std::string setupStart = "soldier";
    bool boxDrag = false;
    float boxX0 = 0.0f;
    float boxY0 = 0.0f;
    bool rotating = false;
    bool consumeMouse = false;
    bool consumeKeyboard = false;
    Uint64 lastTicks = 0;
    std::string status;
    ImU32 statusColour = ColGood;
    Uint64 statusTicks = 0;
    std::vector<Flash> flashes;
    int deployBase = -1;
    int placeBase = -1; // a built structure: the next left click puts it up inside this base ...
    int placeKind = -1; // ... this structure (StructureTypes)
    bool buildOpen = false; // the soldier's build panel at a base's post (Ctrl+B) ...
    int buildBase = -1;     // ... of this base
    bool buildGrab = false; // ... which freed the mouse
    bool possessionToggle = true; // the HUD's "Allow taking control of soldiers"
};

State& St()
{
    static State s;
    return s;
}

// One of the player's squads as the view sees it this frame.
struct SquadDraw
{
    LiveGroup group;
    std::vector<ScreenPoint> members;
    std::vector<Person*> soldiers; // members[i] is soldiers[i]
    std::vector<ScreenPoint> vehicles;
    std::vector<const Transport*> vehicleObjects;
    ScreenPoint leader;
    bool leaderVisible = false;
    int men = 0;
    float worldX = 0.0f;
    float worldY = 0.0f;
};

// The Esc menu, a mission dialog or the end screen is over the game. Not GetOptions(): that is the
// whole menu stack (DisplayMain), set during play too. A menu over a single-player game pauses
// it, so the simulation being off is the signal.
bool MenuOpen()
{
    return GWorld && (!GWorld->IsSimulationEnabled() || GWorld->UserDialog());
}

void SetStatus(const std::string& text, ImU32 colour = ColGood)
{
    St().status = text;
    St().statusColour = colour;
    St().statusTicks = SDL_GetTicks();
}

void DrawNavalAim(ImDrawList* draw); // ConquestViewShip.inc
void DrawNavalTarget(ImDrawList* draw); // ConquestViewShip.inc

// ---- projection (framebuffer pixels, as Zeus does it) and ImGui coordinates ----

float PixelToUiX()
{
    return GEngine && GEngine->Width() > 0 ? ImGui::GetIO().DisplaySize.x / static_cast<float>(GEngine->Width()) : 1.0f;
}

float PixelToUiY()
{
    return GEngine && GEngine->Height() > 0 ? ImGui::GetIO().DisplaySize.y / static_cast<float>(GEngine->Height())
                                            : 1.0f;
}

bool Project(Vector3Par world, ScreenPoint& out)
{
    const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
    if (!camera)
        return false;
    const Vector3 projected = GScene->ScaledInvTransform() * world;
    if (projected.Z() < camera->Near())
        return false;
    const Matrix4& projection = camera->Projection();
    const float invZ = 1.0f / projected.Z();
    out.x = (projection(0, 2) + projection(0, 0) * projected[0] * invZ) * PixelToUiX();
    out.y = (projection(1, 2) + projection(1, 1) * projected[1] * invZ) * PixelToUiY();
    return true;
}

// The ground (or sea) under an ImGui-space point, by inverting Project.
bool GroundAt(float uiX, float uiY, float& worldX, float& worldY)
{
    CameraVehicle* cam = St().camera;
    const Camera* camera = GScene ? GScene->GetCamera() : nullptr;
    if (!cam || !camera || !GLandscape)
        return false;
    const Matrix4& projection = camera->Projection();
    if (projection(0, 0) == 0.0f || projection(1, 1) == 0.0f)
        return false;
    const float ndcX = (uiX / PixelToUiX() - projection(0, 2)) / projection(0, 0);
    const float ndcY = (uiY / PixelToUiY() - projection(1, 2)) / projection(1, 1);
    const Vector3 direction =
        (cam->Direction() + cam->DirectionAside() * ndcX * camera->Left() + cam->DirectionUp() * ndcY * camera->Top())
            .Normalized();
    Vector3 hit;
    if (GLandscape->IntersectWithGroundOrSea(&hit, cam->Position(), direction, 0.0f, 20000.0f) < 0.0f)
        return false;
    worldX = hit.X();
    worldY = hit.Z();
    return true;
}

float Ground(float x, float y)
{
    return GLandscape ? GLandscape->SurfaceYAboveWater(x, y) : 0.0f;
}

// Tilting the view by `degrees` (down: negative). Over the sea, tilting down past the lowest pitch takes the view
// under the surface, down to the bottom; tilting up brings it back to the surface first (owner, 2026-10-28: "make it
// possible in command view to go down into the water if one wishes").
void TiltOrDive(float degrees)
{
    State& s = St();
    const float depth = GLandscape ? GLandscape->GetSeaLevel() - GLandscape->SurfaceY(s.focusX, s.focusY) : 0.0f;
    if (degrees < 0.0f && s.pitch <= MinPitch + 0.01f && depth > 2.0f)
    {
        s.dive = std::min(s.dive - degrees * 0.6f, depth - 1.5f); // a degree of tilt, 0.6 m of depth
        return;
    }
    if (degrees > 0.0f && s.dive > 0.0f)
    {
        s.dive = std::max(0.0f, s.dive - degrees * 0.6f);
        return;
    }
    s.pitch = std::clamp(s.pitch + degrees, MinPitch, MaxPitch);
}

float WorldSize()
{
    return GLandscape ? (GLandscape->GetTerrainRange() - 1) * GLandscape->GetTerrainGrid() : 12800.0f;
}

// ---- the camera ----

// POSEIDON_CONQUEST_FOLLOW_TICKS=1: follow by tick position and let the camera be interpolated, as
// before 2026-10-26 (the A/B for the follow camera's smoothness; see FollowTrace).
bool FollowByTicks()
{
    static const bool on = std::getenv("POSEIDON_CONQUEST_FOLLOW_TICKS") != nullptr;
    return on;
}

// What the camera followed last frame, to tell a follow let go on purpose from one that went missing (diagnostic).
const EntityAI* s_followSeen = nullptr;

// The view lets go of what it followed, and says why in the log.
void LetGo(const char* why)
{
    if (St().follow)
        LOG_INFO(Mission, "Conquest: the camera lets go of what it followed ({})", why);
    St().follow = nullptr;
    s_followSeen = nullptr;
}

// What the camera follows, alive and still worth following.
EntityAI* Followed()
{
    State& s = St();
    EntityAI* target = s.follow;
    if (!target && s_followSeen)
        LOG_INFO(Mission, "Conquest: the camera lost what it followed (its link went empty)");
    s_followSeen = target;
    if (!target || target->IsDammageDestroyed())
    {
        s.follow = nullptr;
        s_followSeen = nullptr;
        return nullptr;
    }
    return target;
}

void ApplyCamera()
{
    State& s = St();
    CameraVehicle* cam = s.camera;
    if (!cam || !GLandscape)
        return;
    const float size = WorldSize();
    float focusHeight = 0.0f;
    if (EntityAI* target = Followed())
    {
        // Where it is DRAWN this frame (between simulation ticks), not its tick position: a driving
        // car followed by its tick position steps 60 times a second and judders against the scene.
        const Vector3 p = FollowByTicks() ? target->Position() : target->RenderWorldTransform().Position();
        s.focusX = p.X();
        s.focusY = p.Z();
        // Men are looked at chest-high, vehicles a little above their centre.
        focusHeight = p.Y() + (dyn_cast<Person>(target) ? 1.3f : 1.0f);
        s.distance = std::max(s.distance, std::max(FollowMinDistance, target->GetRadius() * 1.1f));
    }
    s.focusX = std::clamp(s.focusX, 0.0f, size);
    s.focusY = std::clamp(s.focusY, 0.0f, size);
    const float seaDepth = GLandscape->GetSeaLevel() - GLandscape->SurfaceY(s.focusX, s.focusY);
    if (s.dive > 0.0f && seaDepth <= 2.0f)
        s.dive = 0.0f; // moved off the sea: up on the land again
    if (!Followed())
        focusHeight = Ground(s.focusX, s.focusY) + std::min(1.5f, s.distance * 0.1f) - std::min(s.dive, std::max(0.0f, seaDepth - 1.5f));
    const float p = s.pitch * Pi / 180.0f;
    const Vector3 forward(std::sin(s.yaw), 0.0f, std::cos(s.yaw));
    const Vector3 focus(s.focusX, focusHeight, s.focusY);
    // What the commander looks at simulates at the near rate: a vehicle followed from more than 100 m away
    // stepped at the far rate (15 Hz) and judders until the view was zoomed in (owner, 2026-10-27).
    if (GWorld)
        GWorld->SetLookFocus(focus);
    Vector3 pos = focus - forward * (std::cos(p) * s.distance) + Vector3(0.0f, std::sin(p) * s.distance, 0.0f);
    // Never below the ground: tilted all the way down, the camera stands on it -- under the sea, on its bottom.
    const float floor = (s.dive > 0.0f ? GLandscape->SurfaceY(pos.X(), pos.Z()) : Ground(pos.X(), pos.Z())) + 0.6f;
    if (pos.Y() < floor)
        pos[1] = floor;
    cam->SetPosition(pos);
    cam->SetDirectionAndUp((focus - pos).Normalized(), VUp);
    cam->ResetTargets();
    // The camera is placed every rendered frame: drawing must not blend it with where it stood at
    // the last tick (REN-INTERP-001 interpolates every object between ticks).
    if (!FollowByTicks())
        cam->CaptureRenderPrev();
}

// POSEIDON_CONQUEST_FOLLOW_TRACE=1: where the followed unit is drawn on screen, once per frame. A
// smooth follow keeps it still; judder shows as frame-to-frame jumps.
void FollowTrace()
{
    static const bool on = std::getenv("POSEIDON_CONQUEST_FOLLOW_TRACE") != nullptr;
    EntityAI* target = on ? Followed() : nullptr;
    ScreenPoint p;
    if (target && Project(target->RenderWorldTransform().Position(), p))
        LOG_INFO(Mission, "Conquest follow trace: {:.2f} {:.2f} speed {:.1f}", p.x, p.y, target->Speed().Size());
}

void FocusOn(float x, float y)
{
    St().focusX = x;
    St().focusY = y;
    LetGo("the view was moved to a point");
}

int HomeBase()
{
    const Snapshot& snap = GetSnapshot();
    const int me = PlayerSide();
    for (int pass = 0; pass < 2; pass++)
        for (size_t o = 0; o < snap.war.defs.size(); o++)
            if (snap.war.states[o].owner == me && (pass == 1 || snap.war.defs[o].kind == ObjectiveKind::HQ))
                return static_cast<int>(o);
    return -1;
}

void InitialFocus()
{
    const Snapshot& snap = GetSnapshot();
    if (const int home = HomeBase(); home >= 0)
        FocusOn(snap.war.defs[home].x, snap.war.defs[home].y);
    else if (GWorld && GWorld->CameraOn())
        FocusOn(GWorld->CameraOn()->Position().X(), GWorld->CameraOn()->Position().Z());
}

// Metres of ground per screen pixel at the focus, for dragging the view.
float MetresPerPixel()
{
    const ImGuiIO& io = ImGui::GetIO();
    return io.DisplaySize.y > 0.0f ? St().distance * 1.25f / io.DisplaySize.y : 1.0f;
}

void Pan(float dt)
{
    State& s = St();
    const bool* keys = SDL_GetKeyboardState(nullptr);
    if (!keys)
        return;
    float ahead = 0.0f, aside = 0.0f, turn = 0.0f, tilt = 0.0f;
    if (keys[SDL_SCANCODE_W] || keys[SDL_SCANCODE_UP])
        ahead += 1.0f;
    if (keys[SDL_SCANCODE_S] || keys[SDL_SCANCODE_DOWN])
        ahead -= 1.0f;
    if (keys[SDL_SCANCODE_D] || keys[SDL_SCANCODE_RIGHT])
        aside += 1.0f;
    if (keys[SDL_SCANCODE_A] || keys[SDL_SCANCODE_LEFT])
        aside -= 1.0f;
    if (keys[SDL_SCANCODE_E])
        turn += 1.0f;
    if (keys[SDL_SCANCODE_Q])
        turn -= 1.0f;
    if (keys[SDL_SCANCODE_R])
        tilt += 1.0f;
    if (keys[SDL_SCANCODE_F])
        tilt -= 1.0f;
    const bool keyPan = ahead != 0.0f || aside != 0.0f;
    // The screen edge pans too, as in any strategy game (not while over a panel) -- once the pointer has rested there
    // a moment, and only inside the game's window. A pointer that brushed an edge, or left the window, let go of the
    // aircraft the view followed (owner, 2026-11-02: "if i select a plane, it does not really follow with the camera
    // that plane"; a 60 s follow probe lost its man after 21 s with nothing pressed).
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 mouse = io.MousePos;
    const float edge = 6.0f;
    float edgeAhead = 0.0f, edgeAside = 0.0f;
    if (!io.WantCaptureMouse && !s.boxDrag && !s.dragPan && SDL_GetMouseFocus() && mouse.x >= 0.0f && mouse.y >= 0.0f &&
        mouse.x <= io.DisplaySize.x && mouse.y <= io.DisplaySize.y)
    {
        if (mouse.x < edge)
            edgeAside -= 1.0f;
        if (mouse.x > io.DisplaySize.x - edge)
            edgeAside += 1.0f;
        if (mouse.y < edge)
            edgeAhead += 1.0f;
        if (mouse.y > io.DisplaySize.y - edge)
            edgeAhead -= 1.0f;
    }
    s.edgeHeld = (edgeAhead != 0.0f || edgeAside != 0.0f) ? s.edgeHeld + dt : 0.0f;
    if (s.edgeHeld >= EdgePanDelay)
    {
        ahead += edgeAhead;
        aside += edgeAside;
    }
    if ((ahead != 0.0f || aside != 0.0f) && !keyPan && s.follow)
        LOG_INFO(Mission, "Conquest: edge pan with the pointer at {:.0f}, {:.0f} of {:.0f} x {:.0f}", mouse.x, mouse.y, io.DisplaySize.x,
                 io.DisplaySize.y);
    if (ahead != 0.0f || aside != 0.0f)
        LetGo(keyPan ? "a pan key" : "the pointer at the screen's edge"); // moving the view lets go of the soldier it followed
    const float speed = std::max(s.distance, 20.0f) * 1.1f *
                        ((keys[SDL_SCANCODE_LSHIFT] || keys[SDL_SCANCODE_RSHIFT]) ? 2.5f : 1.0f);
    s.focusX += (std::sin(s.yaw) * ahead + std::cos(s.yaw) * aside) * speed * dt;
    s.focusY += (std::cos(s.yaw) * ahead - std::sin(s.yaw) * aside) * speed * dt;
    s.yaw += turn * 1.6f * dt;
    TiltOrDive(tilt * 45.0f * dt);
}

// ---- selection and orders ----

std::vector<SquadDraw> CollectSquads()
{
    std::vector<SquadDraw> out;
    const int me = PlayerSide();
    ForEachGroup(
        [&](const LiveGroup& g)
        {
            if (g.side != me)
                return;
            SquadDraw d;
            d.group = g;
            for (int id = 1; id <= MAX_UNITS_PER_GROUP; id++)
            {
                AIUnit* unit = g.group->UnitWithID(id);
                if (!unit || unit->GetLifeState() != AIUnit::LSAlive)
                    continue;
                d.men++;
                if (!unit->IsFreeSoldier())
                    continue; // inside a vehicle: the vehicle's symbol stands for him
                ScreenPoint p;
                if (Project(unit->Position() + Vector3(0.0f, 2.1f, 0.0f), p))
                {
                    d.members.push_back(p);
                    d.soldiers.push_back(unit->GetPerson());
                }
            }
            for (int v = 0; v < g.group->NVehicles(); v++)
            {
                const Transport* veh = g.group->GetVehicle(v);
                ScreenPoint p;
                if (veh && !veh->IsDammageDestroyed() && Project(veh->Position() + Vector3(0.0f, 3.2f, 0.0f), p))
                {
                    d.vehicles.push_back(p);
                    d.vehicleObjects.push_back(veh);
                }
            }
            const Vector3 lp = g.group->Leader()->Position();
            d.worldX = lp.X();
            d.worldY = lp.Z();
            d.leaderVisible = Project(lp + Vector3(0.0f, 3.0f, 0.0f), d.leader);
            out.push_back(d);
        });
    return out;
}

bool IsSelected(int id)
{
    const auto& sel = St().selected;
    return std::find(sel.begin(), sel.end(), id) != sel.end();
}

void ToggleSelected(int id)
{
    auto& sel = St().selected;
    const auto it = std::find(sel.begin(), sel.end(), id);
    if (it == sel.end())
        sel.push_back(id);
    else
        sel.erase(it);
}

// The living soldiers of squad `id`, its leader first: the selection bar's soldier buttons and Tab.
std::vector<Person*> SquadSoldiers(int id)
{
    std::vector<Person*> out;
    ForEachGroup(
        [&](const LiveGroup& g)
        {
            if (g.id != id || !g.group)
                return;
            AIUnit* leader = g.group->Leader();
            if (leader && leader->GetLifeState() == AIUnit::LSAlive && leader->GetPerson())
                out.push_back(leader->GetPerson());
            for (int u = 1; u <= MAX_UNITS_PER_GROUP; u++)
                if (AIUnit* unit = g.group->UnitWithID(u);
                    unit && unit != leader && unit->GetLifeState() == AIUnit::LSAlive && unit->GetPerson())
                    out.push_back(unit->GetPerson());
        });
    return out;
}

// One soldier in focus: "Take control" becomes him, and the camera follows him (or the vehicle he sits in).
void FocusSoldier(Person* soldier)
{
    State& s = St();
    s.unit = soldier;
    AIUnit* unit = soldier ? soldier->Brain() : nullptr;
    s.follow = unit && unit->GetVehicleIn() ? static_cast<EntityAI*>(unit->GetVehicleIn()) : static_cast<EntityAI*>(soldier);
    if (s.distance > 120.0f)
        s.distance = 120.0f;
}

// The attack plane's card: the camera follows the plane (owner, 2026-11-02: "camera is not yet following the plane";
// the card only moved the view to where the plane was), from far enough back to keep it in view at its speed.
void FollowPlane(EntityAI* plane, float x, float y)
{
    if (!plane)
    {
        FocusOn(x, y);
        return;
    }
    State& s = St();
    s.selected.clear();
    s.unit = nullptr;
    s.shipSelected = false;
    s.follow = plane;
    s.distance = std::clamp(s.distance, 60.0f, 250.0f);
}

// A squad clicked (on the map or its card): the camera goes to its leader and follows him (owner,
// 2026-10-26); Tab and the soldier buttons then reach the others.
void FocusLeader(int id)
{
    const std::vector<Person*> men = SquadSoldiers(id); // the leader first
    if (!men.empty())
        FocusSoldier(men.front());
}

// Tab: the next soldier of the (first) selected squad.
void NextSoldier()
{
    State& s = St();
    if (s.selected.empty())
        return;
    const std::vector<Person*> men = SquadSoldiers(s.selected.front());
    if (men.empty())
        return;
    const auto it = std::find(men.begin(), men.end(), static_cast<Person*>(s.unit));
    FocusSoldier(it == men.end() || it + 1 == men.end() ? men.front() : *(it + 1));
}

// A click selects the squad of the soldier (or vehicle) under the pointer, and the camera goes to what was
// clicked: that soldier, or that vehicle (a truck with its men aboard). Clicking a soldier focused his squad
// leader instead, so no other soldier could be picked from the view (owner, 2026-10-27).
bool PickShip(float x, float y); // the warship: its marker (DrawSquads), its selection
void SelectShip();

void ClickSelect(float x, float y, bool add)
{
    State& s = St();
    if (!add && PickShip(x, y))
        return;
    s.shipSelected = false;
    int best = 0;
    Person* bestSoldier = nullptr;
    const Transport* bestVehicle = nullptr;
    float bestD2 = PickPixels * PickPixels;
    for (const SquadDraw& d : CollectSquads())
    {
        for (size_t i = 0; i < d.members.size(); i++)
        {
            const float d2 = (d.members[i].x - x) * (d.members[i].x - x) + (d.members[i].y - y) * (d.members[i].y - y);
            if (d2 < bestD2)
            {
                bestD2 = d2;
                best = d.group.id;
                bestSoldier = i < d.soldiers.size() ? d.soldiers[i] : nullptr;
                bestVehicle = nullptr;
            }
        }
        for (size_t i = 0; i < d.vehicles.size(); i++)
        {
            const float d2 = (d.vehicles[i].x - x) * (d.vehicles[i].x - x) + (d.vehicles[i].y - y) * (d.vehicles[i].y - y);
            if (d2 < bestD2)
            {
                bestD2 = d2;
                best = d.group.id;
                bestSoldier = nullptr;
                bestVehicle = i < d.vehicleObjects.size() ? d.vehicleObjects[i] : nullptr;
            }
        }
    }
    if (!add)
        s.selected.clear();
    s.baseInfo = -1;
    if (!best)
    {
        // Not a soldier: a base's command tent opens its card (supplies, deploy, a supply truck).
        const Snapshot& snap = GetSnapshot();
        float bestBase = 30.0f * 30.0f;
        for (size_t o = 0; o < snap.war.defs.size(); o++)
        {
            const ObjectiveDef& d = snap.war.defs[o];
            ScreenPoint p;
            if (!Project(Vector3(d.x, Ground(d.x, d.y) + 1.5f, d.y), p))
                continue;
            const float d2 = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y);
            if (d2 < bestBase)
            {
                bestBase = d2;
                s.baseInfo = static_cast<int>(o);
            }
        }
        if (!add)
        {
            s.unit = nullptr;
            s.follow = nullptr;
        }
        return;
    }
    if (add)
        ToggleSelected(best);
    else
        s.selected.push_back(best);
    if (bestSoldier)
        FocusSoldier(bestSoldier);
    else if (bestVehicle)
    {
        s.follow = const_cast<Transport*>(bestVehicle);
        s.unit = nullptr;
    }
    else
        FocusLeader(best);
}

// The view on the player's own soldier (C, or the command bar's Me): centred and followed; the
// vehicle he sits in when he is in one. Moving the view lets go, as with any followed soldier.
void CenterOnMe()
{
    State& s = St();
    Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!me || me->IsDammageDestroyed())
    {
        SetStatus("You have no soldier on the ground.", ColWarn);
        return;
    }
    AIUnit* unit = me->Brain();
    s.follow = unit && unit->GetVehicleIn() ? static_cast<EntityAI*>(unit->GetVehicleIn()) : static_cast<EntityAI*>(me);
    // You, selected: Take control (or T) puts you in your own body (owner, 2026-10-28: "if I click on me and then
    // take control, it will be that character I control").
    s.selected.clear();
    s.shipSelected = false;
    s.unit = me;
    s.distance = std::min(s.distance, 120.0f);
    SetStatus("Following you. Take control (T) to play yourself; move the view to let go.");
}

void BoxSelect(float x0, float y0, float x1, float y1, bool add)
{
    const float left = std::min(x0, x1), right = std::max(x0, x1);
    const float top = std::min(y0, y1), bottom = std::max(y0, y1);
    if (!add)
        St().selected.clear();
    St().unit = nullptr;
    St().shipSelected = false;
    // A box round one soldier alone selects him (and his squad): Take control puts you in him (owner, 2026-10-28:
    // "lasso select a single unit or soldier and just click take control").
    int soldiers = 0;
    Person* single = nullptr;
    for (const SquadDraw& d : CollectSquads())
    {
        bool inside = false;
        for (size_t i = 0; i < d.members.size(); i++)
        {
            const ScreenPoint& p = d.members[i];
            if (p.x >= left && p.x <= right && p.y >= top && p.y <= bottom)
            {
                inside = true;
                soldiers++;
                single = i < d.soldiers.size() ? d.soldiers[i] : nullptr;
            }
        }
        for (const ScreenPoint& p : d.vehicles)
            inside = inside || (p.x >= left && p.x <= right && p.y >= top && p.y <= bottom);
        if (inside && !IsSelected(d.group.id))
            St().selected.push_back(d.group.id);
    }
    if (soldiers == 1 && single && St().selected.size() == 1 && !add)
    {
        FocusSoldier(single);
        SetStatus("One soldier selected: Take control (T) to play him.", ColSelect);
    }
    // The camera goes to what was lassoed (owner, 2026-10-28: "if I lasso select a unit I want camera focus to go
    // there, also for group transporters"): one squad, its leader followed (in his truck if he rides); several, the
    // middle of their leaders.
    else if (St().selected.size() == 1)
        FocusLeader(St().selected.front());
    else if (St().selected.size() > 1)
    {
        float sx = 0.0f, sy = 0.0f;
        int n = 0;
        for (const int id : St().selected)
            if (const std::vector<Person*> men = SquadSoldiers(id); !men.empty())
            {
                sx += men.front()->Position().X();
                sy += men.front()->Position().Z();
                n++;
            }
        if (n > 0)
            FocusOn(sx / static_cast<float>(n), sy / static_cast<float>(n));
    }
}

void OrderAt(float uiX, float uiY)
{
    State& s = St();
    if (s.shipSelected && s.selected.empty())
    {
        // The warship: open water sails her there, land within her guns' reach is their target.
        float x = 0.0f, y = 0.0f;
        if (!GroundAt(uiX, uiY, x, y))
            return;
        std::string err;
        const bool water = GLandscape && GLandscape->SurfaceY(x, y) < -6.0f;
        const bool ok = water ? SailNavy(x, y, &err) : AttackNavy(x, y, &err);
        if (ok)
        {
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus(water ? "Warship under way." : "Warship attacking: she sails into reach if she must, then her guns fire.", water ? ColGood : ColWarn);
        }
        else
            SetStatus(std::string(water ? "The warship cannot go there: " : "The warship cannot attack there: ") + err + ".", ColWarn);
        return;
    }
    if (s.selected.empty())
    {
        SetStatus("Select a squad first: click it, or drag a box around several.", ColWarn);
        return;
    }
    float x = 0.0f, y = 0.0f;
    // A known enemy under the cursor is the target; otherwise the ground there.
    bool onEnemy = false;
    float bestD2 = PickPixels * PickPixels;
    for (const Contact& c : KnownEnemies(PlayerSide()))
    {
        ScreenPoint p;
        if (!Project(Vector3(c.x, c.height + 1.0f, c.y), p))
            continue;
        const float d2 = (p.x - uiX) * (p.x - uiX) + (p.y - uiY) * (p.y - uiY);
        if (d2 < bestD2)
        {
            bestD2 = d2;
            x = c.x;
            y = c.y;
            onEnemy = true;
        }
    }
    if (!onEnemy && !GroundAt(uiX, uiY, x, y))
        return;
    const int n = OrderGroups(s.selected, x, y);
    if (n == 0)
        return;
    s.flashes.push_back({x, y, SDL_GetTicks()});
    const Snapshot& snap = GetSnapshot();
    std::string what = onEnemy ? "Engaging the enemy contact" : "Moving to the position";
    for (size_t o = 0; o < snap.war.defs.size(); o++)
        if (std::hypot(snap.war.defs[o].x - x, snap.war.defs[o].y - y) <= snap.war.defs[o].radius * 1.2f)
            what = (snap.war.states[o].owner == PlayerSide() ? "Holding " : "Attacking ") + snap.war.defs[o].name;
    SetStatus(what + (n == 1 ? "  -  1 squad" : "  -  " + std::to_string(n) + " squads"));
}

// The built structure the commander is placing goes up where he clicked, if it may stand there.
void PlaceAtPointer(float uiX, float uiY)
{
    State& s = St();
    float x = 0.0f, y = 0.0f;
    if (!GroundAt(uiX, uiY, x, y))
        return;
    const std::string why = PlaceAt(s.placeBase, s.placeKind, x, y);
    if (!why.empty())
    {
        SetStatus("Cannot build here: " + why + ". Right click cancels.", ColWarn);
        return;
    }
    const std::vector<StructureType> kinds = StructureTypes();
    SetStatus((s.placeKind < static_cast<int>(kinds.size()) ? kinds[s.placeKind].name : std::string("It")) + " stands.");
    s.flashes.push_back({x, y, SDL_GetTicks()});
    s.placeBase = s.placeKind = -1;
}

void FireBarrageAt(float uiX, float uiY)
{
    State& s = St();
    s.targeting = false;
    float x = 0.0f, y = 0.0f;
    if (!GroundAt(uiX, uiY, x, y))
        return;
    std::string why;
    if (s.targetDuty)
    {
        const int duty = s.targetDuty;
        s.targetDuty = 0;
        int of = 0;
        if (duty == 3)
        {
            // The squad to escort: the one whose soldier or vehicle is under the pointer.
            float bestD2 = PickPixels * PickPixels * 4.0f;
            for (const SquadDraw& d : CollectSquads())
                for (const std::vector<ScreenPoint>* points : {&d.members, &d.vehicles})
                    for (const ScreenPoint& p : *points)
                        if (const float d2 = (p.x - uiX) * (p.x - uiX) + (p.y - uiY) * (p.y - uiY); d2 < bestD2 && !IsSelected(d.group.id))
                        {
                            bestD2 = d2;
                            of = d.group.id;
                        }
        }
        std::string err;
        if (duty == 7) // the paradrop's drop zone
        {
            if (OrderParadrop(x, y, &err))
            {
                s.flashes.push_back({x, y, SDL_GetTicks()});
                SetStatus("Paradrop inbound: green light in about a minute.", ColGood);
            }
            else
                SetStatus("No paradrop: " + err + ".", ColWarn);
            return;
        }
        if (duty == 5 || duty == 6) // the warship: its guns, or a new station
        {
            const bool ok = duty == 5 ? AttackNavy(x, y, &err) : SailNavy(x, y, &err);
            if (ok)
            {
                s.flashes.push_back({x, y, SDL_GetTicks()});
                SetStatus(duty == 5 ? "Warship attacking: she sails into reach if she must, then her guns fire." : "Warship under way.",
                          duty == 5 ? ColWarn : ColGood);
            }
            else
                SetStatus("Not possible: " + err + ".", ColWarn);
            return;
        }
        err = duty == 4 ? StartOperations(s.selected, x, y) : GiveDuties(s.selected, duty, x, y, of);
        if (!err.empty())
            SetStatus("Not possible: " + err + ".", ColWarn);
        else
        {
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus(duty == 4   ? "Operation under way: recon, assembly, preparation fire, attack."
                      : duty == 1 ? "Seek and destroy round the point."
                      : duty == 2 ? "Patrolling round the point."
                                  : "Escorting " + CallsignFull(of) + ".");
        }
        return;
    }
    if (s.targetGo)
    {
        s.targetGo = false;
        if (const int n = OrderGroups(s.selected, x, y, true))
        {
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus("Going to the point and holding there  -  " + std::to_string(n) + (n == 1 ? " squad" : " squads"));
        }
        return;
    }
    if (s.targetEngage)
    {
        s.targetEngage = false;
        const std::string what = EngageAt(s.selected, x, y);
        if (what.empty())
            SetStatus("Nothing to engage there: they fire at will.", ColWarn);
        else
        {
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus("Engaging " + what + ".", ColWarn);
        }
        return;
    }
    if (s.targetAir)
    {
        s.targetAir = false;
        if (s.targetCover)
        {
            s.targetCover = false;
            if (!OrderAirCover(x, y, &why))
            {
                SetStatus("No air cover: " + why, ColWarn);
                return;
            }
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus("Air cover inbound: three minutes over the point with its gun, from about forty seconds.", ColWarn);
            return;
        }
        if (!OrderAirStrike(x, y, &why))
        {
            SetStatus("No air strike: " + why, ColWarn);
            return;
        }
        s.flashes.push_back({x, y, SDL_GetTicks()});
        SetStatus("Air support inbound. Bombs on target in about forty seconds.", ColWarn);
        return;
    }
    if (!OrderBarrage(x, y, &why))
    {
        SetStatus("No barrage: " + why, ColWarn);
        return;
    }
    s.flashes.push_back({x, y, SDL_GetTicks()});
    SetStatus("Mortars firing. Rounds land in about seven seconds.", ColWarn);
}

void TakeControl()
{
    State& s = St();
    std::string why;
    Person* soldier = s.unit;
    if (soldier && GWorld && soldier == GWorld->GetRealPlayer())
    {
        CommanderCaptive(false); // in the fight while you play yourself; command makes you captive again
        InputSubsystem::Instance().ForgetKeys(); // no key the view had down stays held for you
        SetActive(false);
        return;
    }
    const bool ok = soldier ? PossessUnit(soldier, &why) : !s.selected.empty() && Possess(s.selected.front(), &why);
    if (!ok)
    {
        if (!why.empty())
            SetStatus("Cannot take control: " + why, ColWarn);
        return;
    }
    SetActive(false);
}

// ---- the world overlay ----

const char* Task(const LiveGroup& g, const Snapshot& snap, std::string& buffer)
{
    if (g.playerLed)
        return "You are leading this squad";
    if (!g.doing.empty())
    {
        buffer = g.doing; // the referee's words: "Supply run to Figari (300)", "Engaging Zelt"
        return buffer.c_str();
    }
    if (g.stalled)
        return "Held up, finding another way";
    const bool onObjective = g.objective >= 0 && g.objective < static_cast<int>(snap.war.defs.size());
    switch (g.task)
    {
        case TaskKind::Attack:
            buffer = "Attacking " + (onObjective ? snap.war.defs[g.objective].name : std::string("the enemy"));
            return buffer.c_str();
        case TaskKind::Defend:
            buffer = "Holding " + (onObjective ? snap.war.defs[g.objective].name : std::string("position"));
            return buffer.c_str();
        case TaskKind::Move:
            return "Moving to position";
        case TaskKind::None:
            break;
    }
    return "Awaiting orders";
}

// 0 blue (WEST), 1 red (EAST), 2 green (resistance), -1 neutral grey.
int Family(int side)
{
    const Snapshot& snap = GetSnapshot();
    if (side < 0 || side >= static_cast<int>(snap.sideNames.size()))
        return -1;
    const std::string& n = snap.sideNames[side];
    return n == "WEST" ? 0 : n == "EAST" ? 1 : 2;
}

ImU32 SideColour(int side, float alpha = 1.0f)
{
    static const ImU32 base[] = {IM_COL32(74, 152, 255, 255), IM_COL32(236, 76, 64, 255), IM_COL32(86, 196, 98, 255)};
    const int f = Family(side);
    return WithAlpha(f < 0 ? IM_COL32(190, 196, 205, 255) : base[f], alpha);
}

// Every squad its own shade of its side's colour, so neighbouring squads read apart on the ground.
ImU32 SquadShade(int side, int id, float alpha = 1.0f)
{
    static const ImU32 shades[3][8] = {
        {IM_COL32(74, 152, 255, 255), IM_COL32(40, 104, 228, 255), IM_COL32(128, 186, 255, 255), IM_COL32(28, 74, 186, 255),
         IM_COL32(96, 214, 255, 255), IM_COL32(104, 128, 236, 255), IM_COL32(170, 208, 255, 255), IM_COL32(52, 140, 200, 255)},
        {IM_COL32(236, 76, 64, 255), IM_COL32(196, 34, 40, 255), IM_COL32(255, 126, 102, 255), IM_COL32(160, 26, 52, 255),
         IM_COL32(255, 96, 140, 255), IM_COL32(222, 108, 60, 255), IM_COL32(255, 164, 150, 255), IM_COL32(180, 60, 90, 255)},
        {IM_COL32(86, 196, 98, 255), IM_COL32(46, 148, 70, 255), IM_COL32(144, 222, 120, 255), IM_COL32(36, 118, 58, 255),
         IM_COL32(120, 210, 170, 255), IM_COL32(170, 200, 80, 255), IM_COL32(180, 236, 160, 255), IM_COL32(70, 160, 120, 255)}};
    const int f = Family(side);
    if (f < 0)
        return SideColour(side, alpha);
    return WithAlpha(shades[f][static_cast<size_t>(std::max(id, 1) - 1) % 8], alpha);
}

std::string SideTitle(int side)
{
    const Snapshot& snap = GetSnapshot();
    if (side < 0 || side >= static_cast<int>(snap.sideNames.size()))
        return "Neutral";
    const std::string& n = snap.sideNames[side];
    return n == "WEST" ? "BLUFOR" : n == "EAST" ? "OPFOR" : "INDEP";
}

void Pill(ImDrawList* draw, ImVec2 centre, ImFont* font, float size, const char* text, ImU32 fill, ImU32 colour)
{
    const ImVec2 t = Measure(font, size, text);
    const ImVec2 a(centre.x - t.x * 0.5f - 9.0f, centre.y - t.y * 0.5f - 3.0f);
    const ImVec2 b(centre.x + t.x * 0.5f + 9.0f, centre.y + t.y * 0.5f + 3.0f);
    draw->AddRectFilled(a, b, fill, (b.y - a.y) * 0.5f);
    Put(draw, font, size, ImVec2(centre.x - t.x * 0.5f, centre.y - t.y * 0.5f), colour, text);
}

// ---- military symbols (after APP-6 / MIL-STD-2525: a frame for the affiliation, a glyph for the arm) ----

enum class Arm
{
    Infantry,
    Motorised, // wheeled: cars, trucks
    Armour,    // tracked, no troops: tanks
    Mechanised, // tracked with troops: APCs and IFVs
    Rotary,    // helicopters
    FixedWing,
    Naval,
};

Arm ArmOf(const EntityAI* e)
{
    if (!e || dynamic_cast<const Person*>(e))
        return Arm::Infantry;
    if (dynamic_cast<const Helicopter*>(e))
        return Arm::Rotary;
    if (dynamic_cast<const Airplane*>(e))
        return Arm::FixedWing;
    if (dynamic_cast<const Ship*>(e))
        return Arm::Naval;
    if (const Tank* tank = dynamic_cast<const Tank*>(e))
        return tank->Type()->GetMaxManCargo() >= 4 ? Arm::Mechanised : Arm::Armour;
    return Arm::Motorised;
}

// A small symbol whose bottom edge sits at `foot`, so the soldier or vehicle under it stays in view.
// Friendly forces in a rectangle, hostile ones in a diamond.
void DrawSymbol(ImDrawList* draw, ImVec2 foot, float h, Arm arm, bool hostile, ImU32 colour, float alpha, bool selected)
{
    const float w = hostile ? h * 1.25f : h * 1.5f;
    const ImVec2 c(foot.x, foot.y - h * 0.5f - (hostile ? h * 0.15f : 0.0f));
    const ImU32 fill = WithAlpha(colour, 0.5f * alpha);
    const ImU32 edge = WithAlpha(colour, alpha);
    const ImU32 line = IM_COL32(255, 255, 255, static_cast<int>(230 * alpha));
    const float thick = h >= 9.0f ? 1.4f : 1.1f;
    float l, r, t, b; // where the glyph goes
    if (hostile)
    {
        const float hw = w * 0.5f, hh = h * 0.65f;
        draw->AddQuadFilled(ImVec2(c.x, c.y - hh), ImVec2(c.x + hw, c.y), ImVec2(c.x, c.y + hh), ImVec2(c.x - hw, c.y), fill);
        draw->AddQuad(ImVec2(c.x, c.y - hh), ImVec2(c.x + hw, c.y), ImVec2(c.x, c.y + hh), ImVec2(c.x - hw, c.y), edge, thick);
        l = c.x - hw * 0.5f, r = c.x + hw * 0.5f, t = c.y - hh * 0.5f, b = c.y + hh * 0.5f;
    }
    else
    {
        l = c.x - w * 0.5f, r = c.x + w * 0.5f, t = c.y - h * 0.5f, b = c.y + h * 0.5f;
        draw->AddRectFilled(ImVec2(l, t), ImVec2(r, b), fill, 1.0f);
        draw->AddRect(ImVec2(l, t), ImVec2(r, b), edge, 1.0f, 0, thick);
    }
    if (selected)
    {
        const float m = 3.0f;
        draw->AddRect(ImVec2(l - m - (hostile ? w * 0.25f : 0.0f), t - m - (hostile ? h * 0.15f : 0.0f)),
                      ImVec2(r + m + (hostile ? w * 0.25f : 0.0f), b + m + (hostile ? h * 0.15f : 0.0f)), ColSelect, 2.0f, 0, 1.5f);
    }
    const ImVec2 mid((l + r) * 0.5f, (t + b) * 0.5f);
    const auto cross = [&]()
    {
        draw->AddLine(ImVec2(l, t), ImVec2(r, b), line, 1.0f);
        draw->AddLine(ImVec2(l, b), ImVec2(r, t), line, 1.0f);
    };
    const auto track = [&]() { draw->AddEllipse(mid, ImVec2((r - l) * 0.34f, (b - t) * 0.3f), line, 0.0f, 16, 1.0f); };
    switch (arm)
    {
        case Arm::Infantry:
            cross();
            break;
        case Arm::Motorised:
            cross();
            draw->AddLine(ImVec2(mid.x, t), ImVec2(mid.x, b), line, 1.0f);
            break;
        case Arm::Armour:
            track();
            break;
        case Arm::Mechanised:
            cross();
            track();
            break;
        case Arm::Rotary:
            draw->AddTriangleFilled(ImVec2(l + 1.0f, t + 1.0f), ImVec2(l + 1.0f, b - 1.0f), mid, line);
            draw->AddTriangleFilled(ImVec2(r - 1.0f, t + 1.0f), ImVec2(r - 1.0f, b - 1.0f), mid, line);
            break;
        case Arm::FixedWing:
            draw->AddLine(ImVec2(l + 1.0f, mid.y), ImVec2(r - 1.0f, mid.y), line, 1.0f);
            draw->AddLine(ImVec2(mid.x, t + 1.0f), ImVec2(mid.x, b - 1.0f), line, 1.0f);
            break;
        case Arm::Naval:
            draw->AddCircle(mid, (b - t) * 0.3f, line, 10, 1.0f);
            break;
    }
}

// Symbols fade as the camera comes down among the men: up close the 3D soldier is the information.
float SymbolAlpha()
{
    const float d = St().distance;
    return d < 60.0f ? 0.35f + 0.65f * std::clamp((d - 8.0f) / 52.0f, 0.0f, 1.0f) : 1.0f;
}

// The shroud (Fog of war: Shroud): ground no soldier of the player's side has been near is black,
// with soft edges where explored and unexplored cells meet.
void DrawShroud(ImDrawList* draw)
{
    if (GetOptions().fog != FogMode::Shroud || !GLandscape)
        return;
    const State& s = St();
    // A map overlay, for the view from above: as the camera comes down towards the ground (and
    // first person) it fades out, and close to the ground it is not drawn at all (the minimap keeps it).
    const float fade = std::clamp((s.distance - 250.0f) / 300.0f, 0.0f, 1.0f) * std::clamp((s.pitch - 25.0f) / 20.0f, 0.0f, 1.0f);
    if (fade <= 0.0f)
        return;
    constexpr float cell = 100.0f;
    const float range = std::clamp(s.distance * 4.0f, 900.0f, 7000.0f);
    const int x0 = static_cast<int>(std::floor((s.focusX - range) / cell));
    const int y0 = static_cast<int>(std::floor((s.focusY - range) / cell));
    const int n = static_cast<int>(std::ceil(2.0f * range / cell)) + 1;
    const float size = WorldSize();
    // Corner values: how much of the four cells round a corner is unexplored (0..1), and where it projects.
    std::vector<float> dark(static_cast<size_t>(n + 1) * (n + 1));
    std::vector<ScreenPoint> at(dark.size());
    std::vector<uint8_t> ok(dark.size());
    const auto unexplored = [&](int cx, int cy)
    {
        const float x = (static_cast<float>(cx) + 0.5f) * cell, y = (static_cast<float>(cy) + 0.5f) * cell;
        if (x < 0.0f || y < 0.0f || x > size || y > size)
            return 1.0f;
        return Explored(x, y) ? 0.0f : 1.0f;
    };
    for (int j = 0; j <= n; j++)
        for (int i = 0; i <= n; i++)
        {
            const int cx = x0 + i, cy = y0 + j;
            const size_t k = static_cast<size_t>(j) * (n + 1) + i;
            dark[k] = 0.25f * (unexplored(cx - 1, cy - 1) + unexplored(cx, cy - 1) + unexplored(cx - 1, cy) + unexplored(cx, cy));
            if (dark[k] <= 0.0f)
                continue;
            const float x = static_cast<float>(cx) * cell, y = static_cast<float>(cy) * cell;
            ok[k] = Project(Vector3(x, Ground(x, y) + 0.3f, y), at[k]) ? 1 : 0;
        }
    const ImVec2 uv = ImGui::GetFontTexUvWhitePixel();
    for (int j = 0; j < n; j++)
        for (int i = 0; i < n; i++)
        {
            const size_t k[4] = {static_cast<size_t>(j) * (n + 1) + i, static_cast<size_t>(j) * (n + 1) + i + 1,
                                 static_cast<size_t>(j + 1) * (n + 1) + i + 1, static_cast<size_t>(j + 1) * (n + 1) + i};
            if (dark[k[0]] + dark[k[1]] + dark[k[2]] + dark[k[3]] <= 0.0f)
                continue;
            if (!ok[k[0]] || !ok[k[1]] || !ok[k[2]] || !ok[k[3]])
                continue;
            draw->PrimReserve(6, 4);
            const ImDrawIdx base = static_cast<ImDrawIdx>(draw->_VtxCurrentIdx);
            draw->PrimWriteIdx(base);
            draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 1));
            draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
            draw->PrimWriteIdx(base);
            draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 2));
            draw->PrimWriteIdx(static_cast<ImDrawIdx>(base + 3));
            for (size_t q : k)
                draw->PrimWriteVtx(ImVec2(at[q].x, at[q].y), uv, IM_COL32(4, 6, 9, static_cast<int>(245 * dark[q] * fade)));
        }
}

void DrawObjectives(ImDrawList* draw)
{
    const Snapshot& snap = GetSnapshot();
    const Fonts& f = Font();
    const auto ring = [&](const ObjectiveDef& d, float radius, ImU32 colour, float thickness, bool dashed)
    {
        ScreenPoint prev;
        bool prevOk = false;
        const int steps = radius > 60.0f ? 72 : 40;
        for (int i = 0; i <= steps; i++)
        {
            const float a = static_cast<float>(i) * (2.0f * Pi / static_cast<float>(steps));
            const float x = d.x + std::cos(a) * radius, y = d.y + std::sin(a) * radius;
            ScreenPoint p;
            const bool ok = Project(Vector3(x, Ground(x, y) + 0.4f, y), p);
            if (ok && prevOk && (!dashed || i % 2 == 0))
                draw->AddLine(ImVec2(prev.x, prev.y), ImVec2(p.x, p.y), colour, thickness);
            prev = p;
            prevOk = ok;
        }
    };
    for (size_t o = 0; o < snap.war.defs.size(); o++)
    {
        const ObjectiveDef& d = snap.war.defs[o];
        const ObjectiveState& st = snap.war.states[o];
        // The command post's small capture circle: only soldiers inside it count.
        ring(d, d.captureRadius, SideColour(st.owner, st.contested ? 0.6f : 0.95f), 3.0f, false);
        ScreenPoint c;
        if (!Project(Vector3(d.x, Ground(d.x, d.y) + 14.0f, d.y), c))
            continue;
        std::string name = d.name;
        if (d.kind == ObjectiveKind::HQ)
            name += "  HQ";
        Pill(draw, ImVec2(c.x, c.y), f.bold, 15.0f, name.c_str(), SideColour(st.owner, 0.88f), IM_COL32(255, 255, 255, 255));
        // A base of ours: its supplies (the HQ's are the side's) and what stands there, under its name.
        if (st.owner == PlayerSide() && st.owner != NoSide)
        {
            const float supplies = d.kind == ObjectiveKind::HQ ? snap.war.pool[st.owner] : st.stock;
            std::string badge = std::to_string(static_cast<int>(supplies)) + " supplies";
            static const char* shortName[] = {"Barracks", "Motor pool", "Helipad", "Sandbags", "MG", "Aid station"};
            std::string stands;
            int defences = 0;
            for (const StructureInfo& si : snap.structures)
                if (si.base == static_cast<int>(o) && (si.kind == 0 || si.kind == 1 || si.kind == 2 || si.kind == 5))
                    stands += (stands.empty() ? "" : ", ") + std::string(shortName[si.kind]);
                else if (si.base == static_cast<int>(o) && (si.kind == 3 || si.kind == 4))
                    defences++;
            if (defences > 0)
                stands += (stands.empty() ? "" : ", ") + std::to_string(defences) + " defences";
            if (!stands.empty())
                badge += "  |  " + stands;
            const ImU32 tone = supplies >= 300.0f ? ColGood : supplies >= 100.0f ? ColWarn : ColBad;
            Pill(draw, ImVec2(c.x, c.y - 22.0f), f.body, 12.0f, badge.c_str(), IM_COL32(16, 20, 26, 210), tone);
        }
        const bool moving = st.owner == NoSide ? st.level > 0.0f : (st.holder != st.owner || st.level < 1.0f);
        if (moving || st.contested)
        {
            const float w = 96.0f, h = 6.0f;
            const ImVec2 a(c.x - w * 0.5f, c.y + 15.0f), b(c.x + w * 0.5f, c.y + 15.0f + h);
            draw->AddRectFilled(a, b, IM_COL32(0, 0, 0, 160), 3.0f);
            draw->AddRectFilled(a, ImVec2(a.x + w * st.level, b.y), SideColour(st.holder), 3.0f);
            if (st.contested)
                Pill(draw, ImVec2(c.x, c.y + 34.0f), f.bold, 13.0f, "CONTESTED", IM_COL32(40, 30, 10, 220), ColWarn);
        }
    }
}

// Supply lines: each of our supply trucks on its way, a dashed line to the base it is bound for, with its
// load -- which base is being supplied, by whom, and how much is coming.
void DrawSupplyLines(ImDrawList* draw)
{
    const int me = PlayerSide();
    const Fonts& f = Font();
    ForEachGroup(
        [&](const LiveGroup& g)
        {
            if (g.side != me || g.role != "supply" || !g.hasDest || !g.group || !g.group->Leader())
                return;
            const Vector3 at = g.group->Leader()->Position();
            ScreenPoint a, b;
            if (!Project(at + Vector3(0.0f, 2.0f, 0.0f), a) || !Project(Vector3(g.destX, Ground(g.destX, g.destY) + 2.0f, g.destY), b))
                return;
            const float len = std::hypot(b.x - a.x, b.y - a.y);
            const int dashes = std::max(1, static_cast<int>(len / 14.0f));
            for (int i = 0; i < dashes; i += 2)
            {
                const float t0 = static_cast<float>(i) / static_cast<float>(dashes);
                const float t1 = std::min(1.0f, static_cast<float>(i + 1) / static_cast<float>(dashes));
                draw->AddLine(ImVec2(a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0), ImVec2(a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1),
                              WithAlpha(ColGood, 0.85f), 2.0f);
            }
            draw->AddCircleFilled(ImVec2(b.x, b.y), 4.0f, ColGood);
            // The run's later stops: fainter, the route it will drive after this one.
            ScreenPoint from = b;
            for (const auto& [sx, sy] : g.stops)
            {
                ScreenPoint to;
                if (!Project(Vector3(sx, Ground(sx, sy) + 2.0f, sy), to))
                    break;
                const float seg = std::hypot(to.x - from.x, to.y - from.y);
                const int n = std::max(1, static_cast<int>(seg / 10.0f));
                for (int i = 0; i < n; i += 2)
                {
                    const float t0 = static_cast<float>(i) / static_cast<float>(n);
                    const float t1 = std::min(1.0f, static_cast<float>(i + 1) / static_cast<float>(n));
                    draw->AddLine(ImVec2(from.x + (to.x - from.x) * t0, from.y + (to.y - from.y) * t0),
                                  ImVec2(from.x + (to.x - from.x) * t1, from.y + (to.y - from.y) * t1), WithAlpha(ColGood, 0.4f), 1.5f);
                }
                draw->AddCircleFilled(ImVec2(to.x, to.y), 3.0f, WithAlpha(ColGood, 0.6f));
                from = to;
            }
            if (!g.doing.empty())
                Pill(draw, ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f), f.body, 12.0f, g.doing.c_str(), IM_COL32(16, 20, 26, 200), ColGood);
        });
}

// A human player's mark over his soldier symbol: a white ring round a head, so the commander knows
// that squad answers to a person (orders to it are requests) and that soldier cannot be taken over.
void DrawPlayerBadge(ImDrawList* draw, ImVec2 c, float alpha)
{
    const ImU32 ring = IM_COL32(255, 255, 255, static_cast<int>(240 * alpha));
    draw->AddCircleFilled(c, 5.5f, IM_COL32(20, 24, 30, static_cast<int>(210 * alpha)), 14);
    draw->AddCircle(c, 5.5f, ring, 14, 1.4f);
    draw->AddCircleFilled(ImVec2(c.x, c.y - 1.2f), 1.7f, ring, 8);
    draw->AddLine(ImVec2(c.x - 2.6f, c.y + 3.0f), ImVec2(c.x + 2.6f, c.y + 3.0f), ring, 1.4f);
}

// The commander's mark: a small gold star, discreet, the "commander's uniform" his side can see.
void DrawCommanderMark(ImDrawList* draw, ImVec2 c, float r, float alpha)
{
    ImVec2 pts[10];
    for (int i = 0; i < 10; i++)
    {
        const float a = -1.5707963f + static_cast<float>(i) * 0.6283185f;
        const float rr = i % 2 == 0 ? r : r * 0.45f;
        pts[i] = ImVec2(c.x + std::cos(a) * rr, c.y + std::sin(a) * rr);
    }
    draw->AddConcavePolyFilled(pts, 10, IM_COL32(236, 196, 92, static_cast<int>(235 * alpha)));
    draw->AddPolyline(pts, 10, IM_COL32(40, 30, 10, static_cast<int>(200 * alpha)), ImDrawFlags_Closed, 1.0f);
}

// On the ground: his teammates see the star over their commander's soldier, close by only (300 m)
// and fading with distance, so it marks him without becoming a beacon.
void DrawCommanderOnGround()
{
    const int side = PlayerSide();
    const Person* commander = CommanderSoldier(side);
    Person* me = GWorld ? GWorld->GetRealPlayer() : nullptr;
    if (!commander || !me || commander == me || commander->IsDammageDestroyed())
        return;
    const float distance = commander->Position().Distance(me->Position());
    if (distance > 300.0f)
        return;
    ScreenPoint p;
    if (!Project(commander->RenderWorldTransform().Position() + Vector3(0.0f, 2.25f, 0.0f), p))
        return;
    const float alpha = std::clamp(1.0f - distance / 300.0f, 0.25f, 0.85f);
    DrawCommanderMark(ImGui::GetBackgroundDrawList(), ImVec2(p.x, p.y), distance < 60.0f ? 5.0f : 4.0f, alpha);
}

void DrawSquads(ImDrawList* draw, const std::vector<SquadDraw>& squads)
{
    const Snapshot& snap = GetSnapshot();
    const Fonts& f = Font();
    const State& s = St();
    const float alpha = SymbolAlpha();
    const Person* picked = s.unit;
    for (const SquadDraw& d : squads)
    {
        const bool sel = IsSelected(d.group.id);
        const ImU32 colour = SquadShade(d.group.side, d.group.id);
        if (sel && d.group.hasDest)
        {
            // Where it is going: a dashed line over the ground from the squad to its destination. Drawn
            // in steps, each projected on its own, so it shows even when one end is behind the camera or
            // off the screen (the old single line needed both ends in view and often drew nothing).
            const float x0 = d.worldX, y0 = d.worldY, x1 = d.group.destX, y1 = d.group.destY;
            const float length = std::hypot(x1 - x0, y1 - y0);
            const int steps = std::clamp(static_cast<int>(length / 25.0f), 1, 160);
            ScreenPoint prev;
            bool prevOk = false;
            for (int i = 0; i <= steps; i++)
            {
                const float t = static_cast<float>(i) / static_cast<float>(steps);
                const float x = x0 + (x1 - x0) * t, y = y0 + (y1 - y0) * t;
                ScreenPoint p;
                const bool ok = Project(Vector3(x, Ground(x, y) + 1.0f, y), p);
                if (ok && prevOk && i % 2 == 1)
                    draw->AddLine(ImVec2(prev.x, prev.y), ImVec2(p.x, p.y), WithAlpha(colour, 0.85f), 2.0f);
                prev = p;
                prevOk = ok;
            }
            ScreenPoint dest;
            if (Project(Vector3(x1, Ground(x1, y1) + 1.0f, y1), dest))
                draw->AddCircle(ImVec2(dest.x, dest.y), 7.0f, colour, 16, 2.0f);
        }
        for (size_t i = 0; i < d.vehicles.size(); i++)
            DrawSymbol(draw, ImVec2(d.vehicles[i].x, d.vehicles[i].y), 10.0f, ArmOf(d.vehicleObjects[i]), false, colour,
                       alpha, sel && !picked);
        bool humans = false;
        for (size_t i = 0; i < d.members.size(); i++)
        {
            DrawSymbol(draw, ImVec2(d.members[i].x, d.members[i].y), 7.0f, Arm::Infantry, false, colour, alpha,
                       sel && (!picked || d.soldiers[i] == picked));
            if (d.soldiers[i] && d.soldiers[i] == CommanderSoldier(d.group.side))
            {
                humans = true;
                DrawCommanderMark(draw, ImVec2(d.members[i].x, d.members[i].y - 14.0f), 6.0f, alpha);
            }
            else if (IsHumanPlayer(d.soldiers[i]))
            {
                humans = true;
                DrawPlayerBadge(draw, ImVec2(d.members[i].x, d.members[i].y - 14.0f), alpha);
            }
        }
        if (!d.leaderVisible)
            continue;
        // A callsign only where it helps: the selected squads, and the one under the pointer.
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        const bool hovered = std::hypot(mouse.x - d.leader.x, mouse.y - d.leader.y) < 36.0f;
        if (!sel && !hovered)
            continue;
        const std::string name = CallsignFull(d.group.id) + "  " + std::to_string(d.men) + (humans ? "  PLAYER" : "");
        const ImVec2 at(d.leader.x, d.leader.y - 24.0f);
        Pill(draw, at, f.bold, 13.0f, name.c_str(), sel ? IM_COL32(18, 60, 72, 235) : IM_COL32(12, 16, 22, 200),
             sel ? ColSelect : colour);
        if (sel)
        {
            std::string buffer;
            const char* task = Task(d.group, snap, buffer);
            const ImVec2 t = Measure(f.body, 13.0f, task);
            Put(draw, f.body, 13.0f, ImVec2(at.x - t.x * 0.5f, at.y - 26.0f), ColText, task, true);
        }
    }
    // The side's warship: a hull over it, the selection ring when it is selected (owner, 2026-10-28: "the commander
    // can command the battle ship").
    if (const NavalInfo n = Naval(); n.present && n.alive)
    {
        ScreenPoint p;
        if (Project(Vector3(n.x, 25.0f, n.y), p))
        {
            const ImVec2 c(p.x, p.y);
            const ImVec2 hull[5] = {ImVec2(c.x - 14.0f, c.y - 4.0f), ImVec2(c.x + 9.0f, c.y - 4.0f), ImVec2(c.x + 15.0f, c.y),
                                    ImVec2(c.x + 9.0f, c.y + 4.0f), ImVec2(c.x - 14.0f, c.y + 4.0f)};
            draw->AddConvexPolyFilled(hull, 5, SideColour(PlayerSide(), 0.95f * alpha));
            draw->AddRectFilled(ImVec2(c.x - 6.0f, c.y - 8.0f), ImVec2(c.x + 2.0f, c.y - 4.0f), SideColour(PlayerSide(), 0.95f * alpha));
            draw->AddPolyline(hull, 5, s.shipSelected ? ColSelect : IM_COL32(255, 255, 255, 220), ImDrawFlags_Closed, s.shipSelected ? 2.0f : 1.2f);
            const char* label = s.shipSelected ? "Warship (selected)" : "Warship";
            const ImVec2 t = Measure(f.bold, 13.0f, label);
            Put(draw, f.bold, 13.0f, ImVec2(c.x - t.x * 0.5f, c.y - 24.0f), s.shipSelected ? ColSelect : ColText, label, true);
        }
    }
}

// A click near the warship's marker selects it; true when it did.
bool PickShip(float x, float y)
{
    const NavalInfo n = Naval();
    ScreenPoint p;
    if (!n.present || !n.alive)
        return false;
    bool hit = Project(Vector3(n.x, 25.0f, n.y), p) && (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y) <= 30.0f * 30.0f;
    // or anywhere on her (owner, 2026-10-28: "I cannot click on it"): the point under the pointer within her length
    if (float wx = 0.0f, wy = 0.0f; !hit && GroundAt(x, y, wx, wy))
        hit = std::hypot(wx - n.x, wy - n.y) <= std::max(n.halfLength, 30.0f) + 10.0f;
    if (!hit)
        return false;
    SelectShip();
    return true;
}

// The enemy as the player's side knows it (both fog-of-war modes): fading with the age of the report.
void DrawContacts(ImDrawList* draw)
{
    const int me = PlayerSide();
    int enemy = NoSide;
    const Snapshot& snap = GetSnapshot();
    for (int s = 0; s < snap.war.sideCount; s++)
        if (s != me)
            enemy = s;
    const float alpha = SymbolAlpha();
    for (const Contact& c : KnownEnemies(me))
    {
        ScreenPoint p;
        if (!Project(Vector3(c.x, c.height + (c.vehicle ? 3.2f : 2.1f), c.y), p))
            continue;
        const float fresh = 1.0f - std::clamp(c.age / 120.0f, 0.0f, 0.75f);
        DrawSymbol(draw, ImVec2(p.x, p.y), c.vehicle ? 10.0f : 7.0f, c.vehicle ? Arm::Armour : Arm::Infantry, true,
                   SideColour(enemy), alpha * fresh, false);
    }
}

void DrawFlashes(ImDrawList* draw)
{
    auto& flashes = St().flashes;
    const Uint64 now = SDL_GetTicks();
    flashes.erase(std::remove_if(flashes.begin(), flashes.end(), [&](const Flash& f) { return now - f.ticks > 1200; }),
                  flashes.end());
    for (const Flash& f : flashes)
    {
        ScreenPoint p;
        if (!Project(Vector3(f.x, Ground(f.x, f.y) + 0.5f, f.y), p))
            continue;
        const float t = static_cast<float>(now - f.ticks) / 1200.0f;
        draw->AddCircle(ImVec2(p.x, p.y), 8.0f + 30.0f * t, WithAlpha(ColSelect, 1.0f - t), 32, 3.0f);
        draw->AddCircleFilled(ImVec2(p.x, p.y), 4.0f, WithAlpha(ColSelect, 1.0f - t));
    }
}

void DrawBox(ImDrawList* draw)
{
    const State& s = St();
    if (s.placeKind >= 0 && s.placeBase >= 0 && s.placeBase < static_cast<int>(GetSnapshot().war.defs.size()))
    {
        // Where the structure may stand: inside the base (its ring), under the pointer a square.
        const ObjectiveDef& d = GetSnapshot().war.defs[s.placeBase];
        const float reach = d.radius + 40.0f;
        ScreenPoint prev;
        bool prevOk = false;
        for (int i = 0; i <= 64; i++)
        {
            const float a = static_cast<float>(i) * (2.0f * Pi / 64.0f);
            const float px = d.x + std::cos(a) * reach, py = d.y + std::sin(a) * reach;
            ScreenPoint p;
            const bool ok = Project(Vector3(px, Ground(px, py) + 0.4f, py), p);
            if (ok && prevOk && i % 2 == 0)
                draw->AddLine(ImVec2(prev.x, prev.y), ImVec2(p.x, p.y), ColGood, 2.0f);
            prev = p;
            prevOk = ok;
        }
        const ImVec2 m = ImGui::GetIO().MousePos;
        float x = 0.0f, y = 0.0f;
        if (GroundAt(m.x, m.y, x, y))
        {
            // The referee's own test, so the preview never says yes where the click would be refused.
            const std::string why = PlacementCheck(s.placeBase, x, y);
            const bool inside = why.empty();
            const float h = 7.0f;
            ScreenPoint c[4];
            const float off[4][2] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}};
            bool all = true;
            for (int i = 0; i < 4; i++)
                all &= Project(Vector3(x + off[i][0], Ground(x + off[i][0], y + off[i][1]) + 0.4f, y + off[i][1]), c[i]);
            if (all)
                for (int i = 0; i < 4; i++)
                    draw->AddLine(ImVec2(c[i].x, c[i].y), ImVec2(c[(i + 1) % 4].x, c[(i + 1) % 4].y), inside ? ColGood : ColBad, 2.5f);
            Pill(draw, ImVec2(m.x, m.y + 30.0f), Font().body, 13.0f, inside ? "Click to build here" : why.c_str(),
                 IM_COL32(16, 20, 26, 220), inside ? ColGood : ColBad);
        }
    }
    DrawNavalTarget(draw); // a target the guns wait to fire on (ConquestViewShip.inc)
    if (s.targeting && s.targetDuty == 5)
    {
        DrawNavalAim(draw); // ConquestViewShip.inc
        return;
    }
    if (s.targeting && !s.targetGo && !s.targetDuty)
    {
        // The barrage's reach under the pointer.
        const ImVec2 m = ImGui::GetIO().MousePos;
        float x = 0.0f, y = 0.0f;
        if (GroundAt(m.x, m.y, x, y))
        {
            const float spread = s.targetAir ? std::max(15.0f, AirStrike().spread * AirStrike().bombs * 0.5f) : 35.0f;
            ScreenPoint prev;
            bool prevOk = false;
            for (int i = 0; i <= 40; i++)
            {
                const float a = static_cast<float>(i) * (2.0f * Pi / 40.0f);
                const float px = x + std::cos(a) * spread, py = y + std::sin(a) * spread;
                ScreenPoint p;
                const bool ok = Project(Vector3(px, Ground(px, py) + 0.4f, py), p);
                if (ok && prevOk)
                    draw->AddLine(ImVec2(prev.x, prev.y), ImVec2(p.x, p.y), ColWarn, 2.0f);
                prev = p;
                prevOk = ok;
            }
        }
        draw->AddLine(ImVec2(m.x - 10.0f, m.y), ImVec2(m.x + 10.0f, m.y), ColWarn, 1.5f);
        draw->AddLine(ImVec2(m.x, m.y - 10.0f), ImVec2(m.x, m.y + 10.0f), ColWarn, 1.5f);
        return;
    }
    if (!s.boxDrag)
        return;
    const ImVec2 m = ImGui::GetIO().MousePos;
    const ImVec2 a(std::min(s.boxX0, m.x), std::min(s.boxY0, m.y)), b(std::max(s.boxX0, m.x), std::max(s.boxY0, m.y));
    draw->AddRectFilled(a, b, WithAlpha(ColSelect, 0.12f), 4.0f);
    draw->AddRect(a, b, WithAlpha(ColSelect, 0.9f), 4.0f, 0, 1.5f);
}

// ---- the HUD ----

void PushTheme()
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 14.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(16.0f, 14.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(10.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 10.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ColPanel);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ColPanel);
    ImGui::PushStyleColor(ImGuiCol_Border, ColEdge);
    ImGui::PushStyleColor(ImGuiCol_Text, ColText);
    ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(40, 50, 66, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, IM_COL32(56, 72, 94, 255));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, IM_COL32(72, 94, 122, 255));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, IM_COL32(32, 40, 52, 255));
    ImGui::PushStyleColor(ImGuiCol_CheckMark, ColSelect);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Separator, ColEdge);
    ImGui::PushFont(Pick(Font().body), 16.0f);
}

void PopTheme()
{
    ImGui::PopFont();
    ImGui::PopStyleColor(11);
    ImGui::PopStyleVar(7);
}

// `scrollbar`: a panel taller than its room shows one (NoDecoration hides it: the assets list scrolled with the wheel
// alone, owner 2026-11-02: "for the moment it is not clear that i can scroll down").
bool BeginPanel(const char* name, ImVec2 pos, ImVec2 pivot, ImVec2 maxSize = ImVec2(0.0f, 0.0f), bool scrollbar = false)
{
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always, pivot);
    if (maxSize.x > 0.0f)
        ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), maxSize);
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize;
    if (scrollbar)
        flags &= ~ImGuiWindowFlags_NoScrollbar;
    return ImGui::Begin(name, nullptr, flags);
}

void Heading(const char* text, const char* right = nullptr)
{
    Label(Font().display, 15.0f, ColMuted, text);
    if (right)
    {
        ImGui::SameLine();
        const float w = Measure(Font().bold, 14.0f, right).x;
        ImGui::SetCursorPosX(ImGui::GetWindowContentRegionMax().x - w);
        Label(Font().bold, 14.0f, ColMuted, right);
    }
}

void Stat(const char* caption, const char* value, ImU32 colour = ColText)
{
    ImGui::BeginGroup();
    Label(Font().body, 12.0f, ColMuted, caption);
    Label(Font().display, 22.0f, colour, value);
    ImGui::EndGroup();
}

void DrawTopBar(const Snapshot& snap)
{
    const ImGuiIO& io = ImGui::GetIO();
    const int me = PlayerSide();
    if (BeginPanel("##conquest_top", ImVec2(io.DisplaySize.x * 0.5f, 12.0f), ImVec2(0.5f, 0.0f)))
    {
        // The side badge.
        const std::string side = SideTitle(me);
        const ImVec2 t = Measure(Font().display, 20.0f, side.c_str());
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(t.x + 26.0f, 44.0f));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(ImVec2(at.x, at.y + 4.0f), ImVec2(at.x + t.x + 26.0f, at.y + 40.0f), SideColour(me, 0.9f), 9.0f);
        Put(draw, Font().display, 20.0f, ImVec2(at.x + 13.0f, at.y + 22.0f - t.y * 0.5f), IM_COL32(255, 255, 255, 255),
            side.c_str());

        char buf[64];
        ImGui::SameLine(0.0f, 22.0f);
        // A civilian killed by the side's forces: the supplies flash red and the penalty stands beside them for
        // twelve seconds (owner, 2026-10-27: "a clear penalty indicator where the supplies are").
        const CivilianTollInfo toll = CivilianToll();
        const bool penalised = toll.secondsAgo < 12.0f;
        const float blink = 0.5f + 0.5f * std::sin(static_cast<float>(ImGui::GetTime()) * 8.0f);
        std::snprintf(buf, sizeof(buf), "%.0f", snap.war.pool[me]);
        Stat("SUPPLIES", buf, penalised ? WithAlpha(ColBad, 0.55f + 0.45f * blink) : ColText);
        // Where they went, under the pointer (owner, 2026-10-28: "those costs need to be transparent").
        if (ImGui::IsItemHovered())
        {
            ImGui::BeginTooltip();
            // All of them: a truck's load is not spent, it is moved to a base (owner, 2026-10-28)
            const SupplyHoldings h = Holdings();
            std::snprintf(buf, sizeof(buf), "Our supplies: %.0f in all", h.hq + h.bases + h.trucks);
            ImGui::TextUnformatted(buf);
            std::snprintf(buf, sizeof(buf), "  At the HQ (spent on what is bought there): %.0f", h.hq);
            ImGui::TextUnformatted(buf);
            std::snprintf(buf, sizeof(buf), "  In %d bases' stocks (spent on what is bought at each): %.0f", h.stocked, h.bases);
            ImGui::TextUnformatted(buf);
            std::snprintf(buf, sizeof(buf), "  On the road in supply trucks: %.0f", h.trucks);
            ImGui::TextUnformatted(buf);
            ImGui::Separator();
            ImGui::TextUnformatted("The last five minutes:");
            std::snprintf(buf, sizeof(buf), "  Income from held towns: +%.0f", IncomePerMinute(snap.war, me) * 5.0f);
            ImGui::TextUnformatted(buf);
            const std::vector<SupplyFlow> flows = SupplyLedger();
            for (const SupplyFlow& f : flows)
            {
                std::snprintf(buf, sizeof(buf), "  %s: %+.0f", f.cause.c_str(), f.amount);
                ImGui::TextColored(f.amount < 0.0f ? ImVec4(0.94f, 0.55f, 0.5f, 1.0f) : ImVec4(0.55f, 0.85f, 0.55f, 1.0f), "%s", buf);
            }
            if (flows.empty())
                ImGui::TextDisabled("  Nothing spent.");
            ImGui::EndTooltip();
        }
        ImGui::SameLine(0.0f, 4.0f);
        ImGui::BeginGroup();
        if (penalised)
        {
            std::snprintf(buf, sizeof(buf), "-%.0f civilian killed", toll.penalty);
            Label(Font().bold, 12.0f, ColBad, buf);
        }
        else if (toll.killed > 0)
        {
            std::snprintf(buf, sizeof(buf), "%d civilian%s killed", toll.killed, toll.killed == 1 ? "" : "s");
            Label(Font().body, 12.0f, WithAlpha(ColBad, 0.75f), buf);
        }
        else
            Label(Font().body, 12.0f, ColMuted, " ");
        std::snprintf(buf, sizeof(buf), "+%.0f/min", IncomePerMinute(snap.war, me));
        Label(Font().bold, 14.0f, ColGood, buf);
        if (const SupplyHoldings h = Holdings(); h.bases + h.trucks >= 1.0f)
        {
            std::snprintf(buf, sizeof(buf), "%.0f in all", h.hq + h.bases + h.trucks);
            Label(Font().body, 12.0f, ColMuted, buf);
        }
        ImGui::EndGroup();

        int owned = 0;
        for (const ObjectiveState& s : snap.war.states)
            if (s.owner == me)
                owned++;
        ImGui::SameLine(0.0f, 26.0f);
        std::snprintf(buf, sizeof(buf), "%d / %d", owned, static_cast<int>(snap.war.states.size()));
        Stat("OBJECTIVES", buf);
        ImGui::SameLine(0.0f, 26.0f);
        std::snprintf(buf, sizeof(buf), "%d / %d", snap.live[me], snap.cap);
        Stat("SOLDIERS", buf, snap.live[me] >= snap.cap ? ColWarn : ColText);

        // The war score of every side, as bars: when one empties, that side has lost.
        for (int s = 0; s < snap.war.sideCount; s++)
        {
            ImGui::SameLine(0.0f, 26.0f);
            ImGui::BeginGroup();
            std::snprintf(buf, sizeof(buf), "%s  %.0f", SideTitle(s).c_str(), snap.war.score[s]);
            Label(Font().body, 12.0f, ColMuted, buf);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::Dummy(ImVec2(120.0f, 22.0f));
            const float share = snap.tuning.startScore > 0.0f ? std::clamp(snap.war.score[s] / snap.tuning.startScore, 0.0f, 1.0f) : 0.0f;
            draw->AddRectFilled(ImVec2(p.x, p.y + 8.0f), ImVec2(p.x + 120.0f, p.y + 16.0f), IM_COL32(255, 255, 255, 26), 4.0f);
            draw->AddRectFilled(ImVec2(p.x, p.y + 8.0f), ImVec2(p.x + 120.0f * share, p.y + 16.0f), SideColour(s), 4.0f);
            ImGui::EndGroup();
        }

        // Under a time limit the clock counts down what is left of the war.
        const float left = TimeLeft();
        const int clock = static_cast<int>(left >= 0.0f ? left : snap.now);
        ImGui::SameLine(0.0f, 26.0f);
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d", clock / 3600, (clock / 60) % 60, clock % 60);
        Stat(left >= 0.0f ? "TIME LEFT" : "WAR TIME", buf);
        ImGui::SameLine(0.0f, 22.0f);
        ImGui::BeginGroup();
        Label(Font().body, 12.0f, ColMuted, " ");
        if (ImGui::Button(St().deployOpen ? "Close deploy" : "Deploy  B"))
            St().deployOpen = !St().deployOpen;
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button(St().optionsOpen ? "Close options" : "Options"))
            St().optionsOpen = !St().optionsOpen;
        ImGui::EndGroup();
    }
    ImGui::End();
}

// ---- the soldier's HUD (the commander view closed) ----

// War events worth a banner: captures, losses of ground, the end. Picked from the referee's log
// as it grows, so the soldier hears about the war without opening the map.
struct Banner
{
    std::string text;
    ImU32 colour = ColText;
    Uint64 ticks = 0;
};

Banner& LastBanner()
{
    static Banner b;
    return b;
}

void CatchBanners(const Snapshot& snap)
{
    static std::string lastSeen;
    if (snap.log.empty())
        return;
    if (lastSeen.empty())
    {
        lastSeen = snap.log.back(); // the war's history before the HUD first looked is not news
        return;
    }
    for (auto it = snap.log.rbegin(); it != snap.log.rend() && *it != lastSeen; ++it)
    {
        const std::string& line = *it;
        const bool capture = line.find(" captured ") != std::string::npos;
        const bool lost = line.find(" neutralised ") != std::string::npos;
        const bool end = line.find(" wins the war") != std::string::npos;
        if (!capture && !lost && !end)
            continue;
        // "12:34 WEST captured Montignac" -> "BLUFOR captured Montignac", in that side's colour.
        std::string text = line.size() > 6 ? line.substr(6) : line;
        int side = NoSide;
        for (int s = 0; s < static_cast<int>(snap.sideNames.size()); s++)
            if (text.rfind(snap.sideNames[s], 0) == 0)
            {
                side = s;
                text = SideTitle(s) + text.substr(snap.sideNames[s].size());
            }
        LastBanner() = {text, side == NoSide ? ColText : SideColour(side), SDL_GetTicks()};
        break; // the newest one wins
    }
    lastSeen = snap.log.back();
}

void Notify(const std::string& text);

// Where the player is: his vehicle's position when he rides (a man aboard keeps the place he got in at, so the capture
// bar and the order's distance stood still in a vehicle: tester, 2026-10-31).
Vector3 PlayerWhere(const Person* player)
{
    const AIUnit* brain = player ? player->Brain() : nullptr;
    if (brain && brain->GetVehicleIn())
        return brain->GetVehicleIn()->Position();
    return player ? player->Position() : VZero;
}

void DrawSoldierHud(const Snapshot& snap)
{
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const Fonts& f = Font();
    const int me = PlayerSide();
    // The keys on foot, once a war (a tester, 2026-10-31, missed them: "jump did not work; Space conflicts with
    // weapon change"; "G throws a grenade instead of the compass")
    static bool keysTold = false;
    if (!keysTold)
    {
        keysTold = true;
        Notify("On foot: Space jumps, Right Ctrl switches weapons, Q/E lean, G shows the compass.");
    }
    // At a base's command post: whether the soldier may build here, and how.
    if (const int here = SoldierBase(); here >= 0 && !St().buildOpen)
    {
        const bool may = here < static_cast<int>(snap.localBuild.size()) && snap.localBuild[here];
        const std::string hint = may ? "Ctrl+B: build at " + snap.war.defs[here].name
                                     : "Your commander has not allowed building at " + snap.war.defs[here].name;
        Pill(draw, ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 120.0f), f.body, 14.0f, hint.c_str(), IM_COL32(16, 20, 26, 210),
             may ? ColGood : ColMuted);
    }

    // A slim war bar at the top: both scores, objectives held, how to open the commander view.
    {
        char text[160];
        int owned = 0;
        for (const ObjectiveState& s : snap.war.states)
            if (s.owner == me)
                owned++;
        std::snprintf(text, sizeof(text), "Objectives %d / %d", owned, static_cast<int>(snap.war.states.size()));
        const float barW = 90.0f;
        const float width = 2.0f * (barW + 120.0f) + Measure(f.bold, 14.0f, text).x + 150.0f;
        const ImVec2 a(io.DisplaySize.x * 0.5f - width * 0.5f, 10.0f), b(io.DisplaySize.x * 0.5f + width * 0.5f, 44.0f);
        draw->AddRectFilled(a, b, WithAlpha(ColPanel, 0.82f), 17.0f);
        float x = a.x + 18.0f;
        for (int s = 0; s < snap.war.sideCount; s++)
        {
            char score[48];
            std::snprintf(score, sizeof(score), "%s %.0f", SideTitle(s).c_str(), snap.war.score[s]);
            Put(draw, f.bold, 14.0f, ImVec2(x, 19.0f), SideColour(s), score);
            x += Measure(f.bold, 14.0f, score).x + 10.0f;
            const float share = snap.tuning.startScore > 0.0f ? std::clamp(snap.war.score[s] / snap.tuning.startScore, 0.0f, 1.0f) : 0.0f;
            draw->AddRectFilled(ImVec2(x, 24.0f), ImVec2(x + barW, 30.0f), IM_COL32(255, 255, 255, 30), 3.0f);
            draw->AddRectFilled(ImVec2(x, 24.0f), ImVec2(x + barW * share, 30.0f), SideColour(s), 3.0f);
            x += barW + 20.0f;
        }
        Put(draw, f.bold, 14.0f, ImVec2(x, 19.0f), ColText, text);
        x += Measure(f.bold, 14.0f, text).x + 18.0f;
        Put(draw, f.body, 13.0f, ImVec2(x, 20.0f), ColMuted, "Ctrl+M  Command");
    }

    // HQ's order for the player's squad: what, where (bearing and distance).
    Person* player = GWorld ? GWorld->GetRealPlayer() : nullptr;
    // The squad the player is in, small, so an order on the radio is recognisably his (owner, 2026-10-27).
    {
        AIUnit* brain = player ? player->Brain() : nullptr;
        AIGroup* mine = brain ? brain->GetGroup() : nullptr;
        int squad = 0;
        ForEachGroup([&](const LiveGroup& g) { squad = mine && g.group == mine ? g.id : squad; });
        if (squad)
        {
            const std::string label = "Your squad: " + CallsignFull(squad);
            const bool ordered = CurrentPlayerOrder().valid;
            const ImVec2 at(16.0f, ordered ? 96.0f : 60.0f);
            draw->AddCircleFilled(ImVec2(at.x + 4.0f, at.y + 8.0f), 3.5f, SideColour(me));
            Put(draw, f.body, 13.0f, ImVec2(at.x + 13.0f, at.y), WithAlpha(ColText, 0.8f), label.c_str());
        }
    }
    if (const PlayerOrder order = CurrentPlayerOrder(); order.valid && player)
    {
        const Vector3 p = PlayerWhere(player);
        const float dx = order.x - p.X(), dy = order.y - p.Z();
        const float dist = std::hypot(dx, dy);
        float bearing = std::atan2(dx, dy) * 180.0f / Pi;
        if (bearing < 0.0f)
            bearing += 360.0f;
        static const char* compass[] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
        char where[64];
        if (dist < 1000.0f)
            std::snprintf(where, sizeof(where), "%.0f m %s", dist, compass[static_cast<int>((bearing + 22.5f) / 45.0f) % 8]);
        else
            std::snprintf(where, sizeof(where), "%.1f km %s", dist / 1000.0f, compass[static_cast<int>((bearing + 22.5f) / 45.0f) % 8]);
        const std::string line = "HQ:  " + order.text;
        const float w = Measure(f.bold, 15.0f, line.c_str()).x + Measure(f.body, 14.0f, where).x + 56.0f;
        const ImVec2 a(14.0f, 56.0f), b(14.0f + w, 90.0f);
        draw->AddRectFilled(a, b, WithAlpha(ColPanel, 0.82f), 12.0f);
        draw->AddRectFilled(ImVec2(a.x, a.y + 6.0f), ImVec2(a.x + 4.0f, b.y - 6.0f), SideColour(me), 2.0f);
        Put(draw, f.bold, 15.0f, ImVec2(a.x + 16.0f, a.y + 8.0f), ColText, line.c_str());
        Put(draw, f.body, 14.0f, ImVec2(b.x - Measure(f.body, 14.0f, where).x - 16.0f, a.y + 9.0f), ColMuted, where);
    }

    // Something that happened to the player (killed, carried on as another soldier).
    {
        static std::string notice;
        static Uint64 noticeTicks = 0;
        if (std::string fresh; TakeSoldierNotice(fresh))
        {
            notice = fresh;
            noticeTicks = SDL_GetTicks();
        }
        const Uint64 age = SDL_GetTicks() - noticeTicks;
        if (!notice.empty() && age < 6000)
        {
            const float alpha = age > 5200 ? 1.0f - static_cast<float>(age - 5200) / 800.0f : 1.0f;
            const ImVec2 t = Measure(f.display, 22.0f, notice.c_str());
            const ImVec2 c(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.38f);
            draw->AddRectFilled(ImVec2(c.x - t.x * 0.5f - 24.0f, c.y - 22.0f), ImVec2(c.x + t.x * 0.5f + 24.0f, c.y + 22.0f),
                                WithAlpha(ColPanel, 0.88f * alpha), 22.0f);
            Put(draw, f.display, 22.0f, ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), WithAlpha(ColWarn, alpha), notice.c_str());
        }
    }

    // At a command post: its capture bar, front and centre. In the town but outside the post's
    // circle: how far the post is, since only soldiers by it count.
    if (player)
    {
        const Vector3 p = PlayerWhere(player);
        for (size_t o = 0; o < snap.war.defs.size(); o++)
        {
            const ObjectiveDef& d = snap.war.defs[o];
            const float dist = std::hypot(p.X() - d.x, p.Z() - d.y);
            if (dist > d.radius)
                continue;
            if (dist > d.captureRadius)
            {
                char text[96];
                std::snprintf(text, sizeof(text), "%s command post  %.0f m", d.name.c_str(), dist - d.captureRadius);
                const ImVec2 t = Measure(f.bold, 15.0f, text);
                const ImVec2 a(io.DisplaySize.x * 0.5f - t.x * 0.5f - 18.0f, 56.0f);
                draw->AddRectFilled(a, ImVec2(a.x + t.x + 36.0f, a.y + 32.0f), WithAlpha(ColPanel, 0.82f), 16.0f);
                Put(draw, f.bold, 15.0f, ImVec2(a.x + 18.0f, a.y + 16.0f - t.y * 0.5f), SideColour(snap.war.states[o].owner), text);
                break;
            }
            const ObjectiveState& st = snap.war.states[o];
            const char* state = st.contested ? "CONTESTED"
                                : st.owner == me && st.holder == me && st.level >= 1.0f ? "SECURE"
                                : st.holder == me ? "CAPTURING"
                                : st.owner == NoSide && st.level <= 0.0f ? "NEUTRAL"
                                                                          : "LOSING GROUND";
            const ImU32 stateColour = st.contested ? ColWarn : st.holder == me ? ColGood : st.owner == NoSide ? ColMuted : ColBad;
            const float w = 340.0f;
            const ImVec2 a(io.DisplaySize.x * 0.5f - w * 0.5f, 56.0f), b(io.DisplaySize.x * 0.5f + w * 0.5f, 122.0f);
            draw->AddRectFilled(a, b, WithAlpha(ColPanel, 0.86f), 14.0f);
            draw->AddRect(a, b, WithAlpha(SideColour(st.owner), 0.7f), 14.0f, 0, 1.5f);
            Put(draw, f.display, 20.0f, ImVec2(a.x + 18.0f, a.y + 10.0f), ColText, d.name.c_str());
            const float sw = Measure(f.bold, 14.0f, state).x;
            Put(draw, f.bold, 14.0f, ImVec2(b.x - sw - 18.0f, a.y + 14.0f), stateColour, state);
            const ImVec2 ba(a.x + 18.0f, a.y + 44.0f), bb(b.x - 18.0f, a.y + 52.0f);
            draw->AddRectFilled(ba, bb, IM_COL32(255, 255, 255, 30), 4.0f);
            draw->AddRectFilled(ba, ImVec2(ba.x + (bb.x - ba.x) * st.level, bb.y), SideColour(st.holder), 4.0f);
            if (st.owner == me && st.holder == me && st.level >= 1.0f)
            {
                // The post's arsenal box (ConquestReferee UpdateArsenals): the inventory restocks from it.
                const ArsenalPrices prices = GetArsenalPrices();
                char priced[160];
                std::snprintf(priced, sizeof(priced), "Arsenal here: open your inventory to restock (weapon %.0f, magazine %.0f of %.0f supplies)",
                              prices.weapon, prices.magazine, snap.war.pool[me]);
                const char* hint = GWorld && GWorld->GetMode() == GModeNetware ? "Arsenal here: use the box's Gear action to restock"
                                                                                : priced;
                const ImVec2 t = Measure(f.body, 13.0f, hint);
                const ImVec2 ha(io.DisplaySize.x * 0.5f - t.x * 0.5f - 14.0f, b.y + 6.0f);
                draw->AddRectFilled(ha, ImVec2(ha.x + t.x + 28.0f, ha.y + 26.0f), WithAlpha(ColPanel, 0.8f), 13.0f);
                Put(draw, f.body, 13.0f, ImVec2(ha.x + 14.0f, ha.y + 13.0f - t.y * 0.5f), ColGood, hint);
            }
            break;
        }
    }

    // The latest capture, loss or ending: discreet, under the war bar, for three seconds (owner, 2026-10-27: "the
    // callouts that something has been taken should be more discreet").
    const Banner& banner = LastBanner();
    const Uint64 age = SDL_GetTicks() - banner.ticks;
    if (!banner.text.empty() && age < 3000)
    {
        const float alpha = age > 2400 ? 1.0f - static_cast<float>(age - 2400) / 600.0f : 1.0f;
        const ImVec2 t = Measure(f.body, 14.0f, banner.text.c_str());
        const ImVec2 c(io.DisplaySize.x * 0.5f, St().active ? 112.0f : 66.0f); // below the commander's top bar
        draw->AddRectFilled(ImVec2(c.x - t.x * 0.5f - 14.0f, c.y - 12.0f), ImVec2(c.x + t.x * 0.5f + 14.0f, c.y + 12.0f),
                            WithAlpha(ColPanel, 0.6f * alpha), 12.0f);
        Put(draw, f.body, 14.0f, ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), WithAlpha(banner.colour, 0.9f * alpha),
            banner.text.c_str());
    }
}

void DrawToast()
{
    const State& s = St();
    const Uint64 age = SDL_GetTicks() - s.statusTicks;
    // while a support or an order waits for its click on the map, what to click stays up (owner, 2026-11-02: "it is not
    // clear to me what naval guns button does, if i click it nothing happens": it faded after five seconds)
    if (s.status.empty() || (age > 5000 && !s.targeting))
        return;
    const float alpha = s.targeting || age <= 4200 ? 1.0f : 1.0f - static_cast<float>(age - 4200) / 800.0f;
    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList* draw = ImGui::GetForegroundDrawList();
    const ImVec2 t = Measure(Font().bold, 16.0f, s.status.c_str());
    const ImVec2 c(io.DisplaySize.x * 0.5f, 112.0f);
    const ImVec2 a(c.x - t.x * 0.5f - 20.0f, c.y - 18.0f), b(c.x + t.x * 0.5f + 20.0f, c.y + 18.0f);
    draw->AddRectFilled(a, b, WithAlpha(ColPanel, 0.9f * alpha), 18.0f);
    draw->AddRect(a, b, WithAlpha(s.statusColour, 0.6f * alpha), 18.0f, 0, 1.5f);
    Put(draw, Font().bold, 16.0f, ImVec2(c.x - t.x * 0.5f, c.y - t.y * 0.5f), WithAlpha(s.statusColour, alpha),
        s.status.c_str());
}

#include "ConquestViewRadio.inc"

Arm ArmOfRole(const std::string& role)
{
    if (role == "motorised" || role == "recon")
        return Arm::Motorised;
    if (role == "mechanised")
        return Arm::Mechanised;
    if (role == "armour")
        return Arm::Armour;
    if (role == "air" || role == "gunship")
        return Arm::Rotary;
    return Arm::Infantry;
}

// The warship selected (its card in the squad list, its marker on the map): no squad with it.
void SelectShip()
{
    State& s = St();
    s.selected.clear();
    s.unit = nullptr;
    s.shipSelected = true;
    SetStatus("Warship selected: right click water to sail there, right click land to attack it (she sails into reach first).", ColSelect);
}

#include "ConquestViewShip.inc"

#include "ConquestViewSquads.inc"

const char* RoleTransport(const std::string& role)
{
    if (role == "motorised")
        return "with transport";
    if (role == "mechanised")
        return "with an APC";
    if (role == "air")
        return "with a helicopter";
    return "on foot";
}

// Command & Conquer's clock: the part of a tile not yet built is shaded, a wedge that shrinks clockwise
// from twelve o'clock as the build is paid.
void DrawClock(ImDrawList* draw, ImVec2 a, ImVec2 b, float progress, ImU32 shade)
{
    progress = std::clamp(progress, 0.0f, 1.0f);
    if (progress >= 1.0f)
        return;
    const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
    const float radius = std::hypot(b.x - a.x, b.y - a.y);
    draw->PushClipRect(a, b, true);
    const float start = -Pi * 0.5f + progress * 2.0f * Pi, end = Pi * 1.5f;
    const int steps = std::max(2, static_cast<int>((end - start) / (2.0f * Pi) * 48.0f));
    for (int i = 0; i < steps; i++)
    {
        const float t0 = start + (end - start) * static_cast<float>(i) / static_cast<float>(steps);
        const float t1 = start + (end - start) * static_cast<float>(i + 1) / static_cast<float>(steps);
        draw->AddTriangleFilled(c, ImVec2(c.x + std::cos(t0) * radius, c.y + std::sin(t0) * radius),
                                ImVec2(c.x + std::cos(t1) * radius, c.y + std::sin(t1) * radius), shade);
    }
    draw->PopClipRect();
}

// What of one kind is in production at a base: how many, and the clock of the one being built.
struct Queued
{
    int count = 0;
    bool active = false;
    float progress = 0.0f;
    bool paused = false;
    bool placing = false;
    std::string why;
};

Queued QueuedAt(const Snapshot& snap, int base, int type, bool structure)
{
    Queued q;
    for (const BuildInfo& b : snap.builds)
    {
        if (b.base != base || b.type != type || b.structure != structure)
            continue;
        q.count++;
        q.placing |= b.placing;
        if (b.active)
        {
            q.active = true;
            q.progress = b.progress;
            q.paused = b.paused;
            q.why = b.why;
        }
    }
    return q;
}

// A tile's production: its clock, PAUSED when it waits for supplies, and how many more wait.
void DrawQueued(ImDrawList* draw, ImVec2 a, ImVec2 b, const Queued& q)
{
    if (q.count == 0)
        return;
    if (q.active)
    {
        DrawClock(draw, a, b, q.progress, IM_COL32(0, 0, 0, q.paused ? 170 : 130));
        draw->AddRect(a, b, q.paused ? ColWarn : ColSelect, 10.0f, 0, 2.0f);
        if (q.paused)
        {
            // What it waits for, in two words on the tile, in full under the pointer (the owner's design notes:
            // tell a cooldown from short supplies, a fight at the base, a missing structure, the cap).
            const std::string& w = q.why;
            const char* label = w.find("trucks") != std::string::npos           ? "TRUCKS FIRST"
                                : w.find("supplies") != std::string::npos       ? "NO SUPPLIES"
                                : w.rfind("paused:", 0) == 0                    ? "BASE IN A FIGHT"
                                : w.find("needs") != std::string::npos          ? "NEEDS A STRUCTURE"
                                : w.find("all the men") != std::string::npos    ? "MANPOWER CAP"
                                : w.rfind("ready, waiting", 0) == 0             ? "READY, WAITING"
                                : w.find("no place") != std::string::npos       ? "NO ROOM"
                                                                                : "PAUSED";
            // Short of supplies in red, plainly (owner, 2026-10-27: "if I cannot build because there are not
            // enough supplies this should be clearly marked"); the other waits in amber.
            const bool broke = w.find("supplies") != std::string::npos;
            if (broke)
                draw->AddRect(a, b, ColBad, 10.0f, 0, 3.0f);
            const ImVec2 t = Measure(Font().bold, 13.0f, label);
            Put(draw, Font().bold, 13.0f, ImVec2((a.x + b.x - t.x) * 0.5f, (a.y + b.y - t.y) * 0.5f), broke ? ColBad : ColWarn, label);
            if (!w.empty() && ImGui::IsMouseHoveringRect(a, b))
                ImGui::SetTooltip("%s", w.c_str());
        }
    }
    else
        DrawClock(draw, a, b, 0.0f, IM_COL32(0, 0, 0, 90)); // waiting its turn
    if (q.count > 1 || !q.active)
    {
        char n[16];
        std::snprintf(n, sizeof(n), "x%d", q.count);
        const ImVec2 t = Measure(Font().bold, 13.0f, n);
        draw->AddRectFilled(ImVec2(b.x - t.x - 12.0f, a.y + 4.0f), ImVec2(b.x - 4.0f, a.y + 8.0f + t.y), IM_COL32(20, 24, 30, 230), 5.0f);
        Put(draw, Font().bold, 13.0f, ImVec2(b.x - t.x - 8.0f, a.y + 6.0f), ColText, n);
    }
}

// The soldier's build panel at a base's command post (Ctrl+B): the base's structures, their clocks, Build, and
// "put it up in front of you" once built. No camera: the soldier sees what his own eyes see.
void DrawSoldierBuild(const Snapshot& snap)
{
    State& s = St();
    const int o = s.buildBase;
    if (o < 0 || o >= static_cast<int>(snap.war.defs.size()))
        return;
    const ImGuiIO& io = ImGui::GetIO();
    if (BeginPanel("##conquest_soldier_build", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImVec2(0.5f, 0.5f)))
    {
        const ObjectiveDef& d = snap.war.defs[o];
        Label(Font().bold, 16.0f, ColText, ("BUILD AT " + d.name).c_str());
        const float supplies = d.kind == ObjectiveKind::HQ ? snap.war.pool[PlayerSide()] : snap.war.states[o].stock;
        char line[160];
        std::snprintf(line, sizeof(line), "Supplies here: %.0f   (paid as it is built)", supplies);
        Label(Font().body, 13.0f, ColMuted, line);
        ImGui::Spacing();
        const std::vector<StructureType> kinds = StructureTypes();
        for (size_t k = 0; k < kinds.size(); k++)
        {
            const int kind = static_cast<int>(k);
            const Queued q = QueuedAt(snap, o, kind, true);
            const int standing = static_cast<int>(std::count_if(snap.structures.begin(), snap.structures.end(),
                                                                [&](const StructureInfo& st) { return st.base == o && st.kind == kind; }));
            ImGui::PushID(kind);
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = 420.0f, h = 40.0f;
            ImGui::Dummy(ImVec2(w, h));
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImVec2 b(at.x + w, at.y + h);
            draw->AddRectFilled(at, b, IM_COL32(38, 48, 64, 255), 8.0f);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 10.0f, at.y + 5.0f), ColText, kinds[k].name.c_str());
            std::snprintf(line, sizeof(line), "%.0f supplies, %.0f s%s", kinds[k].cost, kinds[k].seconds,
                          standing > 0 ? (kinds[k].defence ? ("  -  " + std::to_string(standing) + " here").c_str() : "  -  stands here") : "");
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 10.0f, at.y + 22.0f), ColMuted, line);
            DrawQueued(draw, at, b, q);
            ImGui::SameLine(0.0f, 8.0f);
            if (q.placing)
            {
                if (ImGui::Button("Put it up in front of me"))
                {
                    const std::string why = SoldierBuild(o, kind, true);
                    Notify(why.empty() ? kinds[k].name + " stands." : "Not here: " + why);
                }
            }
            else if (standing == 0 || kinds[k].defence)
            {
                if (ImGui::Button("Build"))
                {
                    const std::string why = SoldierBuild(o, kind, false);
                    Notify(why.empty() ? kinds[k].name + " under construction." : "Cannot build: " + why);
                }
            }
            if (q.active && q.paused)
            {
                ImGui::SameLine(0.0f, 6.0f);
                Label(Font().body, 12.0f, ColWarn, q.why.c_str());
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (ImGui::Button("Close  (Ctrl+B)"))
            s.buildOpen = false;
    }
    ImGui::End();
}

#include "ConquestViewSupport.inc"

void DrawDeploy(const Snapshot& snap)
{
    const ImGuiIO& io = ImGui::GetIO();
    const int me = PlayerSide();
    State& s = St();
    if (!s.deployOpen)
        return;
    if (s.deployBase < 0 || s.deployBase >= static_cast<int>(snap.war.defs.size()) || snap.war.states[s.deployBase].owner != me)
        s.deployBase = HomeBase();
    // a scrollbar when it is taller than the screen: at 1280x720 SUPPORT (the naval guns) is below its fold
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, IM_COL32(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, WithAlpha(ColSelect, 0.45f));
    if (BeginPanel("##conquest_deploy", ImVec2(io.DisplaySize.x - 14.0f, 96.0f), ImVec2(1.0f, 0.0f),
                   ImVec2(372.0f, io.DisplaySize.y - 220.0f), true))
    {
        {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("##deploy_head", ImVec2(s.deployFolded ? 200.0f : 320.0f, 22.0f)))
                s.deployFolded = !s.deployFolded;
            ImDrawList* draw = ImGui::GetWindowDrawList();
            if (ImGui::IsItemHovered())
            {
                draw->AddRectFilled(at, ImVec2(at.x + (s.deployFolded ? 200.0f : 320.0f), at.y + 22.0f), ColCardHover, 5.0f);
                ImGui::SetTooltip(s.deployFolded ? "Show deploy, structures and support" : "Fold the panel to its header");
            }
            Put(draw, Font().display, 15.0f, ImVec2(at.x + 2.0f, at.y + 2.0f), ColMuted,
                s.deployFolded ? "DEPLOY & SUPPORT  +" : "DEPLOY  -");
        }
        if (s.deployFolded)
        {
            ImGui::End();
            return;
        }
        ImGui::Spacing();
        // The bases this side may deploy at, as chips: green when ready, amber when not.
        float lineWidth = 0.0f;
        for (size_t o = 0; o < snap.war.defs.size(); o++)
        {
            if (snap.war.states[o].owner != me)
                continue;
            std::string why;
            const bool ready = CanBuy(static_cast<int>(o), 0, &why) || why == "not enough supplies" ||
                               why == "manpower cap reached";
            const std::string name = snap.war.defs[o].name;
            const ImVec2 t = Measure(Font().bold, 14.0f, name.c_str());
            const float w = t.x + 34.0f;
            if (lineWidth > 0.0f && lineWidth + w > 320.0f)
                lineWidth = 0.0f;
            else if (lineWidth > 0.0f)
                ImGui::SameLine(0.0f, 8.0f);
            lineWidth += w + 8.0f;
            ImGui::PushID(static_cast<int>(o));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::InvisibleButton("base", ImVec2(w, 30.0f)))
            {
                s.deployBase = static_cast<int>(o);
                FocusOn(snap.war.defs[o].x, snap.war.defs[o].y);
            }
            const bool chosen = s.deployBase == static_cast<int>(o);
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + 30.0f),
                                chosen ? WithAlpha(ColSelect, 0.2f) : ImGui::IsItemHovered() ? ColCardHover : ColCard, 15.0f);
            if (chosen)
                draw->AddRect(at, ImVec2(at.x + w, at.y + 30.0f), WithAlpha(ColSelect, 0.8f), 15.0f, 0, 1.5f);
            draw->AddCircleFilled(ImVec2(at.x + 15.0f, at.y + 15.0f), 4.5f, ready ? ColGood : ColWarn);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 25.0f, at.y + 15.0f - t.y * 0.5f), ColText, name.c_str());
            ImGui::PopID();
        }
        ImGui::Spacing();
        if (s.deployBase < 0)
        {
            Label(Font().body, 14.0f, ColMuted, "You hold no base to deploy at.");
            ImGui::End();
            return;
        }
        std::string why;
        const bool open = CanBuy(s.deployBase, 0, &why) || why == "not enough supplies" || why == "manpower cap reached";
        const std::string where = snap.war.defs[s.deployBase].name + (open ? "  -  ready" : "  -  " + why);
        Label(Font().body, 13.0f, open ? ColGood : ColWarn, where.c_str());
        // What deploying here spends: the side's pool at the HQ, this base's own stock elsewhere (supply trucks
        // bring it from the HQ).
        {
            const bool hq = snap.war.defs[s.deployBase].kind == ObjectiveKind::HQ;
            char line[128];
            if (hq)
                std::snprintf(line, sizeof(line), "HQ: spends the side's supplies (%.0f)", snap.war.pool[me]);
            else
                std::snprintf(line, sizeof(line), "Supplies at this base: %.0f  (supply trucks bring more from the HQ)",
                              snap.war.states[s.deployBase].stock);
            Label(Font().body, 12.0f, ColMuted, line);
        }
        ImGui::Spacing();

        // The squads, as tiles: a click puts one in this base's production queue, a right click takes the last
        // one out again. The one being built shows its clock, the others how many wait.
        const std::vector<SquadInfo> types = SquadTypes();
        const float tileW = 156.0f, tileH = 50.0f; // compact: the panel and its SUPPORT fit a 720p screen
        // What the base builds from: the side's pool at the HQ, its own stock elsewhere. A tile that costs more
        // has a red edge and price, and says how much is missing in place of its build time.
        const float funds = snap.war.defs[s.deployBase].kind == ObjectiveKind::HQ ? snap.war.pool[me] : snap.war.states[s.deployBase].stock;
        const auto shortOf = [&](ImDrawList* draw, ImVec2 a, ImVec2 b, float cost, const Queued& q)
        {
            if (funds >= cost || q.count > 0)
                return false;
            draw->AddRect(a, b, WithAlpha(ColBad, 0.85f), 10.0f, 0, 1.5f);
            char shortLine[48];
            std::snprintf(shortLine, sizeof(shortLine), "%.0f supplies short", cost - funds);
            draw->AddRectFilled(ImVec2(a.x + 8.0f, a.y + 26.0f), ImVec2(a.x + 104.0f, a.y + 43.0f), IM_COL32(70, 22, 22, 240), 3.0f); // a red badge over the build time
            Put(draw, Font().bold, 12.0f, ImVec2(a.x + 12.0f, a.y + 28.0f), ColBad, shortLine);
            return true;
        };
        for (size_t t = 0; t < types.size(); t++)
        {
            if (t % 2 == 1)
                ImGui::SameLine(0.0f, 10.0f);
            std::string reason;
            const bool can = CanBuy(s.deployBase, static_cast<int>(t), &reason); // could deploy right now
            const std::string missing = SquadMissing(s.deployBase, static_cast<int>(t));
            const Queued q = QueuedAt(snap, s.deployBase, static_cast<int>(t), false);
            ImGui::PushID(static_cast<int>(t));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const bool pressed = ImGui::InvisibleButton("tile", ImVec2(tileW, tileH), ImGuiButtonFlags_MouseButtonLeft |
                                                                                        ImGuiButtonFlags_MouseButtonRight);
            const bool right = pressed && io.MouseReleased[ImGuiMouseButton_Right];
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImVec2 b(at.x + tileW, at.y + tileH);
            const bool locked = !missing.empty();
            draw->AddRectFilled(at, b, !locked ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                               : IM_COL32(30, 34, 42, 200),
                                10.0f);
            const ImU32 text = !locked ? ColText : ColMuted;
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), text, types[t].name.c_str());
            char line[96];
            if (locked)
                std::snprintf(line, sizeof(line), "needs %s", missing.c_str());
            else
                std::snprintf(line, sizeof(line), "%d soldiers, %.0f s", types[t].size, SquadBuildSeconds(static_cast<int>(t)));
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
            std::snprintf(line, sizeof(line), "%.0f", types[t].cost);
            const ImVec2 ct = Measure(Font().display, 16.0f, line);
            const bool broke = !locked && types[t].cost > funds;
            Put(draw, Font().display, 16.0f, ImVec2(b.x - ct.x - 10.0f, b.y - ct.y - 6.0f), locked || broke ? ColBad : ColGood, line);
            if (!locked)
                shortOf(draw, at, b, types[t].cost, q);
            DrawQueued(draw, at, b, q);
            if (pressed && right)
            {
                if (q.count > 0 && CancelAt(s.deployBase, static_cast<int>(t), false))
                    SetStatus(types[t].name + " cancelled at " + snap.war.defs[s.deployBase].name + ": its supplies are back.", ColMuted);
            }
            else if (pressed)
            {
                const std::string why = QueueAt(s.deployBase, static_cast<int>(t), false);
                if (why.empty())
                    SetStatus(types[t].name + " in production at " + snap.war.defs[s.deployBase].name + "  -  right click cancels");
                else
                    SetStatus("Cannot build: " + why, ColWarn);
            }
            if (hovered)
            {
                ImGui::BeginTooltip();
                if (locked)
                    ImGui::TextUnformatted(("Needs " + missing + " at this base: build it under STRUCTURES.").c_str());
                else if (q.active && q.paused)
                    ImGui::TextUnformatted(("Paused: " + q.why + ". It goes on by itself.").c_str());
                else if (broke && q.count == 0)
                    ImGui::Text("Not enough supplies here: it costs %.0f, there are %.0f. It can be ordered: it is paid as it is "
                                "built, and waits while the supplies run short.", types[t].cost, funds);
                else if (!can && q.count == 0)
                    ImGui::TextUnformatted(("Click to build: paid as it is built. Now: " + reason + ".").c_str());
                else
                    ImGui::TextUnformatted("Click to build one more (paid as it is built); right click cancels the last.");
                ImGui::EndTooltip();
            }
            ImGui::PopID();
        }
        ImGui::Spacing();
        Heading("STRUCTURES");
        ImGui::Spacing();
        {
            const std::vector<StructureType> kinds = StructureTypes();
            for (size_t k = 0; k < kinds.size(); k++)
            {
                if (k % 2 == 1)
                    ImGui::SameLine(0.0f, 10.0f);
                const int kind = static_cast<int>(k);
                const int standing = static_cast<int>(std::count_if(snap.structures.begin(), snap.structures.end(),
                                                [&](const StructureInfo& st) { return st.base == s.deployBase && st.kind == kind; }));
                const bool stands = standing > 0 && !kinds[k].defence; // a defence: several, and always one more
                const Queued q = QueuedAt(snap, s.deployBase, kind, true);
                ImGui::PushID(100 + kind);
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const bool pressed = ImGui::InvisibleButton("structure", ImVec2(tileW, tileH),
                                                            ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
                const bool right = pressed && io.MouseReleased[ImGuiMouseButton_Right];
                const bool hovered = ImGui::IsItemHovered();
                ImDrawList* draw = ImGui::GetWindowDrawList();
                const ImVec2 b(at.x + tileW, at.y + tileH);
                const bool placingThis = s.placeBase == s.deployBase && s.placeKind == kind;
                draw->AddRectFilled(at, b,
                                    q.placing ? WithAlpha(ColGood, placingThis ? 0.45f : 0.25f)
                                    : stands  ? IM_COL32(30, 44, 36, 230)
                                              : (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255)),
                                    10.0f);
                Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ColText, kinds[k].name.c_str());
                char line[96];
                if (stands)
                    std::snprintf(line, sizeof(line), "stands here");
                else if (kinds[k].defence && standing > 0 && !q.placing)
                    std::snprintf(line, sizeof(line), "%d here, %.0f s", standing, kinds[k].seconds);
                else if (q.placing)
                    std::snprintf(line, sizeof(line), placingThis ? "click where it stands" : "READY: click to place");
                else
                    std::snprintf(line, sizeof(line), "%.0f s", kinds[k].seconds);
                Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), stands ? ColGood : q.placing ? ColText : ColMuted, line);
                if (!stands)
                {
                    std::snprintf(line, sizeof(line), "%.0f", kinds[k].cost);
                    const ImVec2 ct = Measure(Font().display, 16.0f, line);
                    Put(draw, Font().display, 16.0f, ImVec2(b.x - ct.x - 10.0f, b.y - ct.y - 6.0f),
                        kinds[k].cost > funds ? ColBad : ColGood, line);
                    shortOf(draw, at, b, kinds[k].cost, q);
                }
                if (!q.placing)
                    DrawQueued(draw, at, b, q);
                if (pressed && right)
                {
                    if (q.count > 0 && CancelAt(s.deployBase, kind, true))
                        SetStatus(kinds[k].name + " cancelled: its supplies are back.", ColMuted);
                    if (placingThis)
                        s.placeBase = s.placeKind = -1;
                }
                else if (pressed && q.placing)
                {
                    s.placeBase = s.deployBase;
                    s.placeKind = kind;
                    SetStatus("Click inside " + snap.war.defs[s.deployBase].name + " where the " + kinds[k].name +
                                  " stands. Right click cancels.",
                              ColWarn);
                }
                else if (pressed && !stands)
                {
                    const std::string why = QueueAt(s.deployBase, kind, true);
                    SetStatus(why.empty() ? kinds[k].name + " under construction at " + snap.war.defs[s.deployBase].name
                                          : "Cannot build: " + why,
                              why.empty() ? ColGood : ColWarn);
                }
                if (hovered)
                {
                    ImGui::BeginTooltip();
                    ImGui::TextUnformatted(("Lets this base build " + kinds[k].unlocks + ".").c_str());
                    if (q.active && q.paused)
                        ImGui::TextUnformatted(("Paused: " + q.why + ". It goes on by itself.").c_str());
                    ImGui::EndTooltip();
                }
                ImGui::PopID();
            }
        }
        ImGui::Spacing();
        Heading("SUPPORT");
        ImGui::Spacing();
        {
            const BarrageInfo b = Barrage();
            const bool ready = b.cooldownLeft <= 0.0f && snap.war.pool[me] >= b.cost;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = 156.0f, h = 50.0f;
            const bool pressed = ImGui::InvisibleButton("barrage", ImVec2(w, h));
            // the mortars' own aim (not the naval guns', a go or an engage order, which also wait for a click)
            const bool aiming = s.targeting && !s.targetAir && !s.targetDuty && !s.targetGo && !s.targetEngage;
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                                aiming  ? WithAlpha(ColWarn, 0.25f)
                                : ready ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                            : IM_COL32(30, 34, 42, 200),
                                10.0f);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ready ? ColText : ColMuted, "Mortars");
            char line[96];
            if (b.cooldownLeft > 0.0f)
                std::snprintf(line, sizeof(line), "reloading, %.0f s", b.cooldownLeft);
            else
                std::snprintf(line, sizeof(line), "%d rounds, %s", b.shells, aiming ? "aim" : "ready");
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
            std::snprintf(line, sizeof(line), "%.0f", b.cost);
            const ImVec2 ct = Measure(Font().display, 16.0f, line);
            Put(draw, Font().display, 16.0f, ImVec2(at.x + w - ct.x - 10.0f, at.y + h - ct.y - 6.0f),
                snap.war.pool[me] >= b.cost ? ColGood : ColBad, line);
            if (b.cooldownLeft > 0.0f && b.cooldown > 0.0f)
                DrawClock(draw, at, ImVec2(at.x + w, at.y + h), 1.0f - b.cooldownLeft / b.cooldown, IM_COL32(0, 0, 0, 130));
            if (pressed)
            {
                if (aiming)
                    s.targeting = false;
                else if (ready)
                {
                    s.targeting = true;
                    s.targetAir = s.targetCover = s.targetGo = s.targetEngage = false; // the one aim: the mortars'
                    s.targetDuty = 0;
                    SetStatus("Click where the mortars should land. Right click cancels.", ColWarn);
                }
                else
                    SetStatus(b.cooldownLeft > 0.0f ? "The mortars are reloading." : "Not enough supplies for a barrage.", ColWarn);
            }
        }
        ImGui::SameLine(0.0f, 10.0f);
        {
            // Air support: one plane, a tight stick of bombs exactly where it is called.
            const AirStrikeInfo a = AirStrike();
            const bool ready = a.cooldownLeft <= 0.0f && !a.inbound && snap.war.pool[me] >= a.cost;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = 156.0f, h = 50.0f;
            const bool pressed = ImGui::InvisibleButton("air", ImVec2(w, h));
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                                s.targeting && s.targetAir && !s.targetCover ? WithAlpha(ColWarn, 0.25f)
                                : ready ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                        : IM_COL32(30, 34, 42, 200),
                                10.0f);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ready ? ColText : ColMuted, "Air strike");
            char line[96];
            if (a.inbound)
                std::snprintf(line, sizeof(line), "plane inbound");
            else if (a.cooldownLeft > 0.0f)
                std::snprintf(line, sizeof(line), "rearming, %.0f s", a.cooldownLeft);
            else
                std::snprintf(line, sizeof(line), "%d bombs, %s", a.bombs, s.targeting && s.targetAir && !s.targetCover ? "aim" : "ready");
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
            std::snprintf(line, sizeof(line), "%.0f", a.cost);
            const ImVec2 ct = Measure(Font().display, 16.0f, line);
            Put(draw, Font().display, 16.0f, ImVec2(at.x + w - ct.x - 10.0f, at.y + h - ct.y - 6.0f),
                snap.war.pool[me] >= a.cost ? ColGood : ColBad, line);
            if (a.cooldownLeft > 0.0f && a.cooldown > 0.0f)
                DrawClock(draw, at, ImVec2(at.x + w, at.y + h), 1.0f - a.cooldownLeft / a.cooldown, IM_COL32(0, 0, 0, 130));
            if (pressed)
            {
                if (s.targeting && s.targetAir && !s.targetCover)
                    s.targeting = s.targetAir = false;
                else if (ready)
                {
                    s.targeting = true;
                    s.targetAir = true;
                    s.targetCover = s.targetGo = s.targetEngage = false;
                    s.targetDuty = 0;
                    SetStatus("Click the target for the bombs. Right click cancels.", ColWarn);
                }
                else
                    SetStatus(a.inbound ? "A plane is already on its way." : a.cooldownLeft > 0.0f ? "The plane is rearming."
                                                                                                 : "Not enough supplies for an air strike.",
                              ColWarn);
            }
        }
        // Air cover on the next row, under Air strike (owner, 2026-11-02: "the button ... is off screen ... it needs to go
        // under air strice"): the panel holds two buttons a row, a third on the row was drawn past its edge
        ImGui::Dummy(ImVec2(156.0f, 50.0f));
        ImGui::SameLine(0.0f, 10.0f);
        DrawAirCoverButton(snap, me); // ConquestViewSupport.inc
        // The warship: its guns (a click on the target within 3 km of it), sailing it, a new one when it is sunk.
        if (const NavalInfo n = Naval(); n.present)
        {
            const bool ready = n.alive && n.cooldownLeft <= 0.0f && snap.war.pool[me] >= n.cost;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = 156.0f, h = 50.0f;
            const bool pressed = ImGui::InvisibleButton("naval", ImVec2(w, h));
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                                s.targeting && s.targetDuty == 5 ? WithAlpha(ColWarn, 0.25f)
                                : ready ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                        : IM_COL32(30, 34, 42, 200),
                                10.0f);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ready ? ColText : ColMuted, "Naval guns");
            char line[96];
            if (!n.alive)
                std::snprintf(line, sizeof(line), n.rebuildLeft > 0.0f ? "being built, %.0f s" : "no warship", n.rebuildLeft);
            else if (n.attack && n.attackIn > 0.0f)
                std::snprintf(line, sizeof(line), "target set, fires in %.0f s", n.attackIn);
            else if (n.cooldownLeft > 0.0f)
                std::snprintf(line, sizeof(line), n.cooldownLeft > n.cooldown - 0.5f && n.cooldown > 240.5f ? "support in %.0f s" : "reloading, %.0f s",
                              n.cooldownLeft);
            else if (snap.war.pool[me] < n.cost)
                std::snprintf(line, sizeof(line), "%.0f supplies short", n.cost - snap.war.pool[me]);
            else
                std::snprintf(line, sizeof(line), "%s", s.targeting && s.targetDuty == 5 ? "click the target" : n.moving ? "under way" : "ready, 3 km reach");
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
            std::snprintf(line, sizeof(line), "%.0f", n.cost);
            const ImVec2 ct = Measure(Font().display, 16.0f, line);
            Put(draw, Font().display, 16.0f, ImVec2(at.x + w - ct.x - 10.0f, at.y + h - ct.y - 6.0f),
                snap.war.pool[me] >= n.cost ? ColGood : ColBad, line);
            if (n.alive && n.cooldownLeft > 0.0f)
                DrawClock(draw, at, ImVec2(at.x + w, at.y + h), 1.0f - n.cooldownLeft / n.cooldown, IM_COL32(0, 0, 0, 130));
            if (hovered)
                ImGui::SetTooltip("The warship's guns: a salvo on the point you click next, within 3 km of her (further, she\n"
                                  "sails into reach first). Costs %.0f supplies. Right click cancels the aim.",
                                  n.cost);
            if (pressed)
            {
                if (s.targeting && s.targetDuty == 5)
                {
                    s.targeting = false; // a second click on the button lets go of the aim, as the other supports do
                    s.targetDuty = 0;
                }
                else if (ready)
                {
                    s.targeting = true;
                    s.targetGo = s.targetEngage = s.targetAir = false;
                    s.targetDuty = 5;
                    s.targetAir = s.targetCover = false;
                    SetStatus("NAVAL GUNS: click the target on the map (the ring is their 3 km reach). Right click cancels.", ColWarn);
                }
                else
                    SetStatus(!n.alive ? "The warship is sunk." : n.cooldownLeft > 0.0f ? "The naval guns are reloading."
                                                                                       : "Not enough supplies for the naval guns.",
                              ColWarn);
            }
            ImGui::SameLine(0.0f, 10.0f);
            ImGui::BeginGroup();
            // Sailing her is an order like any squad's (owner, 2026-10-28: "make it just selectable and commanded like
            // any other unit"): select her, right click open water.
            if (n.alive && ImGui::SmallButton("Select the warship"))
            {
                SelectShip();
                FocusOn(n.x, n.y);
            }
            // the choice of warship (owner, 2026-10-28): one at a time; the first is on station at once, a new one
            // after a sinking is built for ten minutes
            if (n.choosing)
            {
                for (size_t k = 0; k < n.kinds.size(); k++)
                {
                    char label[96];
                    std::snprintf(label, sizeof(label), "Build %s (%.0f)", n.kinds[k].c_str(), n.rebuildCost);
                    if (ImGui::SmallButton(label))
                    {
                        std::string why;
                        SetStatus(RebuildNavy(&why, static_cast<int>(k)) ? "Warship ordered: " + n.kinds[k] + "."
                                                                         : "No warship: " + why + ".",
                                  why.empty() ? ColGood : ColWarn);
                    }
                }
            }
            else if (n.alive && !n.name.empty())
                ImGui::TextDisabled("%s", n.name.c_str());
            ImGui::EndGroup();
        }
        // The paradrop: a rifle squad by helicopter onto a point, two drops ready at the start (owner, 2026-10-28: "a first use right in the
        // beginning of the game": its clock starts full).
        {
            const ParadropInfo pd = Paradrop();
            const bool ready = pd.charges > 0 && snap.war.pool[me] >= pd.cost;
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const float w = 156.0f, h = 50.0f;
            const bool pressed = ImGui::InvisibleButton("paradrop", ImVec2(w, h));
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(at, ImVec2(at.x + w, at.y + h),
                                s.targeting && s.targetDuty == 7 ? WithAlpha(ColWarn, 0.25f)
                                : ready ? (hovered ? IM_COL32(60, 78, 102, 255) : IM_COL32(38, 48, 64, 255))
                                        : IM_COL32(30, 34, 42, 200),
                                10.0f);
            Put(draw, Font().bold, 14.0f, ImVec2(at.x + 12.0f, at.y + 7.0f), ready ? ColText : ColMuted, "Paradrop");
            char line[96];
            if (pd.charges > 0)
                std::snprintf(line, sizeof(line), "%d ready%s", pd.charges, pd.inbound ? ", one inbound" : "");
            else if (pd.inbound)
                std::snprintf(line, sizeof(line), "inbound, next in %.0f s", pd.cooldownLeft);
            else
                std::snprintf(line, sizeof(line), "next in %.0f s", pd.cooldownLeft);
            Put(draw, Font().body, 12.0f, ImVec2(at.x + 12.0f, at.y + 28.0f), ColMuted, line);
            std::snprintf(line, sizeof(line), "%.0f", pd.cost);
            const ImVec2 ct = Measure(Font().display, 16.0f, line);
            Put(draw, Font().display, 16.0f, ImVec2(at.x + w - ct.x - 10.0f, at.y + h - ct.y - 6.0f),
                snap.war.pool[me] >= pd.cost ? ColGood : ColBad, line);
            if (pd.charges == 0 && pd.cooldownLeft > 0.0f)
                DrawClock(draw, at, ImVec2(at.x + w, at.y + h), 1.0f - pd.cooldownLeft / pd.cooldown, IM_COL32(0, 0, 0, 130));
            if (pressed)
            {
                if (ready)
                {
                    s.targeting = true;
                    s.targetGo = s.targetEngage = s.targetAir = false;
                    s.targetDuty = 7;
                    SetStatus("Click the drop zone for the paradrop. Right click cancels.", ColWarn);
                }
                else
                    SetStatus(pd.charges == 0 ? "The next paradrop is not ready yet." : "Not enough supplies for a paradrop.", ColWarn);
            }
            if (hovered)
                ImGui::SetTooltip("A rifle squad by helicopter, jumping onto the point you click. Two drops are ready at the "
                                  "start; one used comes back after %.0f s. %.0f supplies each.",
                                  pd.cooldown, pd.cost);
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(2);
}

// ---- AI & voice: the player-facing face of NPC chat (the dev panel's NPC chat tab writes the same
// npcChat.json and the same key store: one settings struct, two views) ----

const char* LinkWord(const NpcChat::LinkStatus& status)
{
    switch (status.state)
    {
        case NpcChat::LinkState::Ok: return "connected";
        case NpcChat::LinkState::Failed: return "failed";
        case NpcChat::LinkState::Checking: return "checking...";
        case NpcChat::LinkState::Unknown: break;
    }
    return "not checked";
}

ImU32 LinkColour(const NpcChat::LinkStatus& status)
{
    return status.state == NpcChat::LinkState::Ok       ? ColGood
           : status.state == NpcChat::LinkState::Failed ? ColBad
                                                        : ColMuted;
}

template <typename Enum>
bool ProviderCombo(const char* label, Enum& value, const char* (*name)(Enum))
{
    bool changed = false;
    if (ImGui::BeginCombo(label, name(value)))
    {
        for (int i = 0; i < static_cast<int>(Enum::Count); i++)
        {
            const Enum e = static_cast<Enum>(i);
            if (ImGui::Selectable(name(e), e == value))
            {
                value = e;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

// One key field: typed keys are held for the session (and stored encrypted only with "Remember").
void KeyField(const char* id, const std::string& slot)
{
    if (slot.empty())
        return;
    static std::map<std::string, std::array<char, 256>> buffers;
    auto& buffer = buffers[slot];
    ImGui::PushID(id);
    const bool hasKey = NpcChat::HasPanelKey(slot) || NpcChat::HasEnvKey(slot);
    ImGui::SetNextItemWidth(250.0f);
    ImGui::InputTextWithHint("##key", hasKey ? "key set (type to replace)" : "paste your API key", buffer.data(),
                             buffer.size(), ImGuiInputTextFlags_Password);
    ImGui::SameLine();
    if (ImGui::Button("Use key") && buffer[0])
    {
        NpcChat::SetKey(slot, NpcChat::SanitizeKey(buffer.data()));
        buffer.fill(0);
        std::string error;
        NpcChat::PersistKeys(NpcChat::CurrentSettings().rememberKeys, error);
    }
    ImGui::PopID();
}

// A model chosen from the provider's own list (loaded by its Check), or typed. "" = the default.
bool ModelPicker(const char* id, std::string& value, const std::string& fallback,
                 const std::vector<NpcChat::ModelInfo>& offered, bool chatOnly)
{
    bool changed = false;
    ImGui::PushID(id);
    const std::string current = value.empty() ? fallback : value;
    ImGui::SetNextItemWidth(250.0f);
    // The provider's own list, from its API, with a filter (owner, 2026-10-28: "load AI models from the API ... if I
    // choose OpenRouter I still only see openai/gpt"): OpenRouter offers some 350.
    static std::map<std::string, std::array<char, 64>> filters;
    std::array<char, 64>& filter = filters[id];
    if (ImGui::BeginCombo("Model", current.empty() ? "(load the list: Check)" : current.c_str(), ImGuiComboFlags_HeightLarge))
    {
        if (offered.empty() && chatOnly && NpcChat::LlmStatus().state != NpcChat::LinkState::Checking)
            NpcChat::CheckLlm(); // opened before the list was loaded: load it
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##filter", "filter: free, claude, llama, gemini ...", filter.data(), filter.size());
        if (ImGui::Selectable(("Default: " + fallback).c_str(), value.empty()))
        {
            value.clear();
            changed = true;
        }
        for (const NpcChat::ModelInfo& m : NpcChat::FilterModels(offered, filter.data()))
        {
            if (chatOnly && !m.chat)
                continue;
            std::string label = m.id + (m.free ? "   [free]" : "");
            if (!m.name.empty() && m.name != m.id)
                label += "   " + m.name;
            if (ImGui::Selectable(label.c_str(), m.id == current))
            {
                value = m.id;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    ImGui::TextDisabled(offered.empty() ? "list not loaded" : "%zu offered", offered.size());
    ImGui::PopID();
    return changed;
}

void StatusRow(const char* id, const NpcChat::LinkStatus& status, void (*check)())
{
    if (ImGui::Button(id))
        check();
    ImGui::SameLine();
    Label(Font().body, 13.0f, LinkColour(status), LinkWord(status));
    if (status.state == NpcChat::LinkState::Failed && !status.message.empty())
        Label(Font().body, 12.0f, ColWarn, status.message.substr(0, 110).c_str());
}

void DrawVoicePanel()
{
    State& s = St();
    if (!s.voiceOpen)
        return;
    const ImGuiIO& io = ImGui::GetIO();
    NpcChat::Settings& cfg = NpcChat::CurrentSettings();
    bool changed = false;
    if (BeginPanel("##conquest_voice", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImVec2(0.5f, 0.5f)))
    {
        Label(Font().display, 22.0f, ColText, "AI & VOICE");
        Label(Font().body, 13.0f, ColMuted, "Talk to HQ and your squad, and let an AI model command a side.");
        if (GWorld && GWorld->GetMode() == GModeNetware)
            Label(Font().body, 13.0f, ColWarn, "Talking to HQ is single player only; the LLM commander runs on the server.");
        ImGui::Spacing();
        // The settings scroll; Close stays in view at any window height.
        ImGui::BeginChild("##voice_settings", ImVec2(560.0f, std::min(480.0f, io.DisplaySize.y - 190.0f)));

        const char* talk = SDL_GetScancodeName(static_cast<SDL_Scancode>(cfg.talkKey));
        const char* type = SDL_GetScancodeName(static_cast<SDL_Scancode>(cfg.chatKey));
        Heading("CONVERSATION");
        const std::string talkLine = std::string("Talk to HQ and the squad (") + type + ": type, hold " + talk + ": speak)";
        changed |= ImGui::Checkbox(talkLine.c_str(), &cfg.enabled);
        // The push-to-talk key, changeable here (owner, 2026-10-28: "a push to talk button that the user can
        // customise"); with squads selected in the command view it talks to them, else to HQ.
        {
            static bool wasArmed = false;
            const bool armed = NpcChat::KeyBindingArmed(&cfg.talkKey);
            Label(Font().body, 13.0f, ColText, (std::string("Push-to-talk key: ") + talk).c_str());
            ImGui::SameLine(0.0f, 10.0f);
            if (ImGui::SmallButton(armed ? "press a key... (Esc cancels)##talkkey" : "Change##talkkey"))
                NpcChat::ArmKeyBinding(&cfg.talkKey);
            changed |= wasArmed && !armed; // the new key is in: save it
            wasArmed = armed;
            Label(Font().body, 12.0f, ColMuted, "With squads selected in the command view, it talks to them: they answer and obey.");
        }

        // One free Google AI Studio key drives the model, voice input and the voices: set it once here.
        ImGui::Spacing();
        Heading("QUICK SETUP: ONE GOOGLE KEY FOR EVERYTHING");
        Label(Font().body, 12.0f, ColMuted, "A free key from aistudio.google.com/apikey runs the model, voice input and voices.");
        KeyField("googlekey", NpcChat::LlmKeySlot(NpcChat::LlmProvider::Gemini));
        const bool allGoogle = cfg.llm == NpcChat::LlmProvider::Gemini && cfg.stt == NpcChat::SttProvider::Gemini &&
                               cfg.tts == NpcChat::TtsProvider::Gemini;
        if (allGoogle)
            Label(Font().body, 12.0f, ColGood, "Model, voice input and voices all use this key.");
        else if (ImGui::Button("Use Google for the model, voice input and voices"))
        {
            cfg.llm = NpcChat::LlmProvider::Gemini;
            cfg.stt = NpcChat::SttProvider::Gemini;
            cfg.tts = NpcChat::TtsProvider::Gemini;
            cfg.llmModel.clear(); // each provider's own default, never another provider's model
            cfg.sttModel.clear();
            cfg.ttsModel.clear();
            cfg.ttsVoices.clear(); // Gemini's male voice pool
            cfg.squadVoices.clear();
            changed = true;
            NpcChat::CheckLlm();
            NpcChat::CheckStt();
            NpcChat::CheckTts();
        }

        ImGui::Spacing();
        Heading("LANGUAGE MODEL");
        ImGui::SetNextItemWidth(250.0f);
        if (ProviderCombo("Provider##llm", cfg.llm, NpcChat::LlmProviderName))
        {
            cfg.llmModel.clear(); // the new provider's models, loaded from its API
            changed = true;
            NpcChat::CheckLlm();
        }
        changed |= ModelPicker("llmmodel", cfg.llmModel, NpcChat::DefaultLlmModel(cfg.llm), NpcChat::Models(), true);
        if (cfg.llm == NpcChat::LlmProvider::Ollama || cfg.llm == NpcChat::LlmProvider::Custom)
        {
            static std::array<char, 256> url{};
            if (url[0] == 0)
                std::snprintf(url.data(), url.size(), "%s", cfg.llmBaseUrl.c_str());
            ImGui::SetNextItemWidth(250.0f);
            if (ImGui::InputTextWithHint("Address##llm", cfg.EffectiveLlmBaseUrl().c_str(), url.data(), url.size()))
            {
                cfg.llmBaseUrl = url.data();
                changed = true;
            }
        }
        if (cfg.llm != NpcChat::LlmProvider::Gemini)
            KeyField("llmkey", NpcChat::LlmKeySlot(cfg.llm));
        StatusRow("Check and load models##llm", NpcChat::LlmStatus(), &NpcChat::CheckLlm);

        ImGui::Spacing();
        Heading("VOICE INPUT (SPEECH TO TEXT)");
        ImGui::SetNextItemWidth(250.0f);
        if (ProviderCombo("Provider##stt", cfg.stt, NpcChat::SttProviderName))
        {
            cfg.sttModel.clear();
            changed = true;
            if (cfg.stt != NpcChat::SttProvider::Off)
                NpcChat::CheckStt();
        }
        if (cfg.stt != NpcChat::SttProvider::Off)
        {
            changed |= ModelPicker("sttmodel", cfg.sttModel, NpcChat::DefaultSttModel(cfg.stt), NpcChat::SttModels(), false);
            if (std::string(NpcChat::SttKeySlot(cfg.stt)) != NpcChat::LlmKeySlot(NpcChat::LlmProvider::Gemini))
                KeyField("sttkey", NpcChat::SttKeySlot(cfg.stt));
            StatusRow("Check##stt", NpcChat::SttStatus(), &NpcChat::CheckStt);
            const std::string hold = std::string("Hold ") + talk + " in game and speak; release to send.";
            Label(Font().body, 12.0f, ColMuted, hold.c_str());
        }

        ImGui::Spacing();
        Heading("RADIO VOICE");
        // The war's reports and the squad leaders on the radio (owner, 2026-11-01: Puck by default, Windows voices
        // still to be had).
        ImGui::SetNextItemWidth(250.0f);
        changed |= ProviderCombo("Radio##radiovoice", cfg.radioVoice, NpcChat::RadioVoiceName);
        if (cfg.radioVoice == NpcChat::RadioVoice::Paradee && !NpcChat::ParadeeInstalled())
            Label(Font().body, 12.0f, ColWarn, "The Paradee voice is not installed (assets/voice): Windows voices speak.");

        ImGui::Spacing();
        Heading("VOICE OUTPUT (TEXT TO SPEECH)");
        ImGui::SetNextItemWidth(250.0f);
        if (ProviderCombo("Provider##tts", cfg.tts, NpcChat::TtsProviderName))
        {
            // The new provider's own voices: its male pool, and each soldier picks again from it.
            cfg.ttsModel.clear();
            cfg.ttsVoices.clear();
            cfg.squadVoices.clear();
            changed = true;
            if (cfg.tts != NpcChat::TtsProvider::Off && cfg.tts != NpcChat::TtsProvider::WindowsSapi)
                NpcChat::CheckTts();
        }
        if (cfg.tts != NpcChat::TtsProvider::Off)
        {
            const std::string slot = NpcChat::TtsKeySlot(cfg.tts);
            const bool cloud = cfg.tts != NpcChat::TtsProvider::WindowsSapi && cfg.tts != NpcChat::TtsProvider::Custom &&
                               cfg.tts != NpcChat::TtsProvider::LocalParadee;
            if (cloud)
            {
                changed |= ModelPicker("ttsmodel", cfg.ttsModel, NpcChat::DefaultTtsModel(cfg.tts), NpcChat::TtsModels(), false);
                const std::string voices = "Voices: " + cfg.EffectiveTtsVoices();
                Label(Font().body, 12.0f, ColMuted, voices.substr(0, 110).c_str());
            }
            if (cloud && slot != NpcChat::LlmKeySlot(NpcChat::LlmProvider::Gemini))
                KeyField("ttskey", slot);
            // Why the PC's own voice is speaking: no key for this provider, or it refused (quota).
            const bool keyless = cloud && !slot.empty() && !NpcChat::HasPanelKey(slot) && !NpcChat::HasEnvKey(slot);
            if (keyless && cfg.tts == NpcChat::TtsProvider::Google &&
                (NpcChat::HasPanelKey("gemini") || NpcChat::HasEnvKey("gemini")))
                Label(Font().body, 12.0f, ColWarn,
                      "\"Google\" is Google Cloud and needs a Cloud key: pick Google Gemini voices for the AI Studio key.");
            else if (keyless)
                Label(Font().body, 12.0f, ColWarn, "No key for these voices yet: Windows voices speak until one is set.");
            else if (cloud && NpcChat::TtsStatus().state == NpcChat::LinkState::Failed)
                Label(Font().body, 12.0f, ColWarn, "These voices refused (see below): Windows voices speak meanwhile.");
            // Which Windows voice speaks when one does (owner, 2026-10-27): automatic -- a male voice for each
            // soldier -- or one the player picks from the voices installed.
            if (cfg.tts == NpcChat::TtsProvider::WindowsSapi || keyless || (cloud && NpcChat::TtsStatus().state == NpcChat::LinkState::Failed))
            {
                static std::vector<std::string> installed;
                static bool listed = false;
                if (!listed)
                {
                    listed = true;
                    installed = NpcChat::SapiVoices();
                }
                ImGui::SetNextItemWidth(360.0f);
                if (ImGui::BeginCombo("Windows voice", cfg.windowsVoice.empty() ? "Automatic: a voice for each soldier" : cfg.windowsVoice.c_str()))
                {
                    if (ImGui::Selectable("Automatic: a voice for each soldier", cfg.windowsVoice.empty()))
                    {
                        cfg.windowsVoice.clear();
                        changed = true;
                    }
                    for (const std::string& v : installed)
                        if (ImGui::Selectable(v.c_str(), cfg.windowsVoice == v))
                        {
                            cfg.windowsVoice = v;
                            changed = true;
                        }
                    ImGui::EndCombo();
                }
            }
            ImGui::SetNextItemWidth(250.0f);
            changed |= ImGui::SliderFloat("Volume##tts", &cfg.ttsVolume, 0.0f, 1.0f, "%.2f");
            changed |= ImGui::Checkbox("Radio voice when far away", &cfg.ttsRadioWhenFar);
            if (ImGui::Button("Test voice"))
                NpcChat::TestVoice();
            ImGui::SameLine();
            StatusRow("Check##tts", NpcChat::TtsStatus(), &NpcChat::CheckTts);
        }

        ImGui::Spacing();
        changed |= ImGui::Checkbox("Remember keys on this PC (encrypted for your Windows account)", &cfg.rememberKeys);
        if (!NpcChat::StatusLine().empty())
            Label(Font().body, 12.0f, ColMuted, NpcChat::StatusLine().substr(0, 100).c_str());
        ImGui::EndChild();
        ImGui::Spacing();
        if (ImGui::Button("Close"))
            s.voiceOpen = false;
    }
    ImGui::End();
    if (changed)
    {
        NpcChat::SaveSettings();
        std::string error;
        NpcChat::PersistKeys(cfg.rememberKeys, error);
    }
}

// How loud the music plays, 0 to 100 %: the setup screen's and the in-game Options' slider (owner, 2026-10-27:
// "mute the music or make it less loud with a slider"). Its far left is silence, as unticking the music is.
bool MusicSlider(Options& o)
{
    int percent = static_cast<int>(std::lround(o.musicVolume * 100.0f));
    ImGui::BeginDisabled(!o.music);
    ImGui::SetNextItemWidth(220.0f);
    const bool moved = ImGui::SliderInt("Music volume", &percent, 0, 100, percent == 0 ? "muted" : "%d %%");
    ImGui::EndDisabled();
    if (moved)
        o.musicVolume = static_cast<float>(percent) / 100.0f;
    return moved;
}

// The war's options, from the top bar's Options button.
void DrawOptions()
{
    State& s = St();
    if (!s.optionsOpen)
        return;
    const ImGuiIO& io = ImGui::GetIO();
    if (BeginPanel("##conquest_options", ImVec2(io.DisplaySize.x * 0.5f, 96.0f), ImVec2(0.5f, 0.0f)))
    {
        Heading("OPTIONS");
        ImGui::Spacing();
        Options o = GetOptions();
        bool changed = false;
        // The fog of war is chosen before the war (the setup screen), never during it: switching it
        // off mid-game would show what the side has not seen.
        Label(Font().body, 13.0f, ColMuted, o.fog == FogMode::Shroud ? "Fog of war: shroud (set before the war)"
                                                                     : "Fog of war: contacts (set before the war)");
        Label(Font().body, 13.0f, ColMuted, o.enemyMarkers ? "Enemy markers: on (set before the war)"
                                                           : "Enemy markers: off (set before the war)");
        ImGui::Spacing();
        changed |= ImGui::Checkbox("Taking control of soldiers", &o.possession);
        changed |= ImGui::Checkbox("HQ radios its orders when you are not in command", &o.hqRadio);
        changed |= ImGui::Checkbox("Operation Flashpoint music", &o.music);
        changed |= MusicSlider(o);
        if (changed)
            SetOptions(o);
        ImGui::Spacing();
        for (int side = 0; side < static_cast<int>(SideNames().size()); side++)
        {
            const std::string line = SideTitle(side) + " commander: " + (o.llmCommander[side] ? "LLM (Hybrid)" : "Standard AI") +
                                     " (set before the war)";
            Label(Font().body, 13.0f, ColMuted, line.c_str());
        }
        if (ImGui::Button("AI & voice..."))
            s.voiceOpen = true;
        ImGui::Spacing();
        if (ImGui::Button("Close"))
            s.optionsOpen = false;
    }
    ImGui::End();
}

// The mission's opening screen (CfgConquest setup = 1): which side, how to start, the options.
void DrawSetup()
{
    State& s = St();
    const ImGuiIO& io = ImGui::GetIO();
    ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0.0f, 0.0f), io.DisplaySize, IM_COL32(6, 9, 13, 170));
    static Options o;
    static bool initialised = false;
    if (!initialised)
    {
        o = GetOptions();
        initialised = true;
    }
    if (BeginPanel("##conquest_setup", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImVec2(0.5f, 0.5f)))
    {
        Label(Font().display, 30.0f, ColText, "CONQUEST");
        Label(Font().body, 14.0f, ColMuted, "Take the towns' command posts. The side whose war score runs out loses.");
        ImGui::Spacing();
        ImGui::Spacing();
        // Two columns, so the whole screen fits a 720p window: the side and the start on the left,
        // the options and the commanders on the right, the buttons underneath.
        ImGui::BeginGroup();
        Heading("YOUR SIDE");
        ImGui::Spacing();
        const std::vector<std::string> sides = SideNames();
        const int optional = OptionalSide();
        const auto takesPart = [&](size_t i) { return static_cast<int>(i) != optional || o.resistance; };
        if (!takesPart(static_cast<size_t>(o.side)))
            o.side = 0;
        for (size_t i = 0; i < sides.size(); i++)
        {
            if (!takesPart(i))
                continue;
            if (i)
                ImGui::SameLine(0.0f, 12.0f);
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec2 size(o.resistance && optional != NoSide ? 170.0f : 200.0f, 76.0f);
            if (ImGui::InvisibleButton("side", size))
                o.side = static_cast<int>(i);
            const bool chosen = o.side == static_cast<int>(i);
            const bool hovered = ImGui::IsItemHovered();
            ImDrawList* draw = ImGui::GetWindowDrawList();
            const ImU32 colour = SideColour(static_cast<int>(i));
            draw->AddRectFilled(at, ImVec2(at.x + size.x, at.y + size.y),
                                chosen ? WithAlpha(colour, 0.35f) : hovered ? ColCardHover : ColCard, 12.0f);
            draw->AddRect(at, ImVec2(at.x + size.x, at.y + size.y), WithAlpha(colour, chosen ? 1.0f : 0.4f), 12.0f, 0,
                          chosen ? 2.5f : 1.0f);
            const std::string title = SideTitle(static_cast<int>(i));
            Put(draw, Font().display, 24.0f, ImVec2(at.x + 16.0f, at.y + 12.0f), ColText, title.c_str());
            Put(draw, Font().body, 13.0f, ImVec2(at.x + 16.0f, at.y + 46.0f), ColMuted,
                sides[i] == "WEST" ? "US Army" : sides[i] == "EAST" ? "Soviet Army" : "Resistance");
            ImGui::PopID();
        }
        ImGui::Spacing();
        ImGui::Spacing();
        Heading("START");
        ImGui::Spacing();
        if (ImGui::RadioButton("As a squad leader on the ground", !o.startInCommand))
            o.startInCommand = false;
        if (ImGui::RadioButton("In command, from above", o.startInCommand && o.commanderView))
        {
            o.startInCommand = true;
            o.commanderView = true;
        }
        ImGui::Spacing();
        Heading("THE WAR");
        ImGui::Spacing();
        if (optional != NoSide)
            ImGui::Checkbox("The Resistance fights too (a third side, from its own base)", &o.resistance);
        if (optional != NoSide && o.resistance)
            ImGui::Checkbox("The Resistance fights with WEST (friendly to the US)", &o.resistanceAlly);
        ImGui::Checkbox("Civilians in the villages (they flee the fighting)", &o.civilians);
        ImGui::Checkbox("Warships off the coast (naval guns; can be sunk)", &o.navy);
        if (o.civilians)
            ImGui::Checkbox("A side pays 100 supplies for each civilian its forces kill", &o.civilianPenalty);
        if (optional != NoSide && !o.resistance)
        {
            ImGui::Checkbox("Rebels in the villages (irregulars: ambushes, rockets, mines; no base, no reinforcements)", &o.rebels);
            if (o.rebels)
                Label(Font().body, 12.0f, ColMuted, "Two squads of two in the villages neither army holds; fewer than either army.");
        }
        ImGui::SetNextItemWidth(260.0f);
        ImGui::SliderInt("Time limit", &o.timeLimit, 0, 240, o.timeLimit == 0 ? "off" : "%d min: then the higher score wins");
        o.timeLimit = (o.timeLimit + 7) / 15 * 15;
        ImGui::SetNextItemWidth(260.0f);
        ImGui::SliderInt("War score (tickets)", &o.tickets, 0, 3000, o.tickets == 0 ? "the mission's" : "%d each");
        o.tickets = (o.tickets + 50) / 100 * 100;
        ImGui::SetNextItemWidth(260.0f);
        static const char* drains[] = {"Off: only losses count", "Half", "Normal"};
        ImGui::Combo("Score drain for towns behind", &o.ticketDrain, drains, 3);
        const int towns = VictoryTownsMax(o.resistance);
        o.victoryTowns = std::clamp(o.victoryTowns, 0, towns);
        ImGui::SetNextItemWidth(260.0f);
        ImGui::SliderInt("Villages to win", &o.victoryTowns, 0, towns,
                         o.victoryTowns == 0 ? "off: the war score decides" : o.victoryTowns == towns ? "all %d" : "%d");
        for (size_t i = 0; i < sides.size(); i++)
        {
            if (!takesPart(i))
                continue;
            ImGui::PushID(static_cast<int>(i) + 200);
            ImGui::SetNextItemWidth(260.0f);
            const std::string label = SideTitle(static_cast<int>(i)) + " supplies";
            ImGui::SliderFloat(label.c_str(), &o.startPool[i], 0.0f, 5000.0f, "%.0f");
            o.startPool[i] = std::round(o.startPool[i] / 50.0f) * 50.0f;
            ImGui::PopID();
        }
        ImGui::EndGroup();
        ImGui::SameLine(0.0f, 40.0f);
        ImGui::BeginGroup();
        Heading("OPTIONS");
        ImGui::Spacing();
        if (ImGui::Checkbox("Commander view (Ctrl+M: the top-down strategy view)", &o.commanderView) && !o.commanderView)
            o.startInCommand = false;
        Label(Font().body, 13.0f, ColMuted, "Fog of war");
        if (ImGui::RadioButton("Contacts: enemies only as your side knows them", o.fog == FogMode::Contacts))
            o.fog = FogMode::Contacts;
        if (ImGui::RadioButton("Shroud: unexplored ground stays black (top-down view only)", o.fog == FogMode::Shroud))
            o.fog = FogMode::Shroud;
        ImGui::Checkbox("Enemy markers: symbols over the enemy your side knows of", &o.enemyMarkers);
        Label(Font().body, 13.0f, ColMuted, "AI soldiers");
        if (ImGui::RadioButton("Recruits", o.aiSkill == 0))
            o.aiSkill = 0;
        ImGui::SameLine();
        if (ImGui::RadioButton("Regulars", o.aiSkill == 1))
            o.aiSkill = 1;
        ImGui::SameLine();
        if (ImGui::RadioButton("Veterans", o.aiSkill == 2))
            o.aiSkill = 2;
        Label(Font().body, 13.0f, ColMuted, "Weather");
        {
            static const char* names[] = {"Mission's", "Clear", "Cloudy", "Overcast", "Rain", "Fog", "Changing"};
            for (int w = 0; w < 7; w++)
            {
                if (w != 0 && w != 4)
                    ImGui::SameLine();
                if (ImGui::RadioButton(names[w], o.weather == w))
                    o.weather = w;
            }
            if (o.weather == 6)
                Label(Font().body, 12.0f, ColMuted, "Changes slowly as the war goes: a step at a time, over twenty minutes.");
        }
        ImGui::Checkbox("Taking control of any of your soldiers", &o.possession);
        ImGui::Checkbox("HQ radios its orders", &o.hqRadio);
        ImGui::Checkbox("Operation Flashpoint music (off: silence)", &o.music);
        MusicSlider(o);
        ImGui::Spacing();
        Heading("COMMANDERS");
        Label(Font().body, 12.0f, ColMuted, "An LLM sets the priorities; the standard AI does the rest.");
        for (size_t i = 0; i < sides.size(); i++)
        {
            if (!takesPart(i))
                continue;
            ImGui::PushID(static_cast<int>(i) + 100);
            bool llm = o.llmCommander[i];
            const std::string label = SideTitle(static_cast<int>(i)) + ": LLM commander (Hybrid)";
            if (ImGui::Checkbox(label.c_str(), &llm))
                o.llmCommander[i] = llm;
            if (o.llmCommander[i])
            {
                // This side's own model, from the provider's list; empty: the AI & voice panel's.
                ModelPicker("sidemodel", o.llmModel[i], NpcChat::CurrentSettings().EffectiveLlmModel(), NpcChat::Models(), true);
            }
            ImGui::PopID();
        }
        ImGui::EndGroup();
        ImGui::Spacing();
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, SideColour(o.side, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, SideColour(o.side, 1.0f));
        ImGui::PushFont(Pick(Font().display), 20.0f);
        if (ImGui::Button("   Start the war   "))
        {
            if (BeginWar(o))
            {
                initialised = false;
                s.setupGrab = false;
                if (GEngine)
                    GEngine->SetMouseGrab(true);
                SDL_HideCursor();
            }
        }
        ImGui::PopFont();
        ImGui::PopStyleColor(2);
        ImGui::SameLine(0.0f, 16.0f);
        if (ImGui::Button("AI & voice..."))
            s.voiceOpen = true;
    }
    ImGui::End();
}

// Multiplayer: the side's vote on its commander, while it runs.
void DrawVote()
{
    const CommandSeat c = Seat();
    if (!c.multiplayer || !c.vote)
        return;
    const ImGuiIO& io = ImGui::GetIO();
    if (BeginPanel("##conquest_vote", ImVec2(io.DisplaySize.x * 0.5f, 72.0f), ImVec2(0.5f, 0.0f)))
    {
        const std::string q = c.voteCaller + " asks: remove " + c.voteTarget + " as commander?";
        Label(Font().bold, 15.0f, ColWarn, q.c_str());
        char line[160];
        std::snprintf(line, sizeof(line), "%.0f s left  -  yes %d, no %d, of %d players  -  Ctrl+Y yes, Ctrl+N no%s",
                      c.voteLeft, c.yes, c.no, c.electorate,
                      c.myVote > 0 ? "  (you: yes)" : c.myVote < 0 ? "  (you: no)" : "");
        Label(Font().body, 13.0f, ColMuted, line);
        if (St().active)
        {
            if (ImGui::Button("Yes, remove"))
                CastVote(true);
            ImGui::SameLine(0.0f, 10.0f);
            if (ImGui::Button("No, keep"))
                CastVote(false);
        }
    }
    ImGui::End();
}

void Notify(const std::string& text)
{
    if (St().active)
        SetStatus(text, ColWarn);
    else if (GWorld && GWorld->UI())
        GWorld->UI()->ShowHint(RString(text.c_str()));
}

// A base's card (its command tent clicked): who holds it, its supplies, and what can be done there.
void DrawBaseCard(const Snapshot& snap)
{
    State& s = St();
    const int o = s.baseInfo;
    if (o < 0 || o >= static_cast<int>(snap.war.defs.size()))
        return;
    const ImGuiIO& io = ImGui::GetIO();
    const ObjectiveDef& d = snap.war.defs[o];
    const ObjectiveState& st = snap.war.states[o];
    const int me = PlayerSide();
    if (BeginPanel("##conquest_base", ImVec2(io.DisplaySize.x - 16.0f, 100.0f), ImVec2(1.0f, 0.0f)))
    {
        const std::string title = d.name + (d.kind == ObjectiveKind::HQ ? "  HQ" : "");
        Label(Font().bold, 16.0f, st.owner == NoSide ? ColText : SideColour(st.owner), title.c_str());
        const std::string owner = st.owner == NoSide ? "Neutral" : SideTitle(st.owner);
        char line[160];
        std::snprintf(line, sizeof(line), "%s   -   income %.0f a minute", owner.c_str(), d.value);
        Label(Font().body, 13.0f, ColMuted, line);
        if (st.owner == me)
        {
            if (d.kind == ObjectiveKind::HQ)
                std::snprintf(line, sizeof(line), "Supplies: %.0f (the side's own; trucks load here)", snap.war.pool[me]);
            else
                std::snprintf(line, sizeof(line), "Supplies: %.0f   (deploying and the arsenal spend them)", st.stock);
            Label(Font().bold, 14.0f, ColText, line);
            // What stands here, what is being built, and who brings supplies.
            {
                const std::vector<StructureType> kinds = StructureTypes();
                std::string stands;
                for (const StructureInfo& si : snap.structures)
                    if (si.base == o && si.kind >= 0 && si.kind < static_cast<int>(kinds.size()))
                        stands += (stands.empty() ? "" : ", ") + kinds[si.kind].name;
                Label(Font().body, 13.0f, ColMuted, ("Stands here: " + (stands.empty() ? std::string("nothing yet (DEPLOY -> STRUCTURES)") : stands)).c_str());
                int building = 0;
                for (const BuildInfo& bi : snap.builds)
                    if (bi.base == o)
                        building++;
                if (building > 0)
                    Label(Font().body, 13.0f, ColMuted, ("In production: " + std::to_string(building)).c_str());
                std::string trucks;
                ForEachGroup(
                    [&](const LiveGroup& g)
                    {
                        if (g.side == me && g.role == "supply" && g.hasDest && std::hypot(g.destX - d.x, g.destY - d.y) < d.radius + 60.0f)
                            trucks += (trucks.empty() ? "" : "; ") + g.doing;
                    });
                Label(Font().body, 13.0f, trucks.empty() ? ColMuted : ColGood,
                      ("Supply line: " + (trucks.empty() ? std::string("no truck on its way") : trucks)).c_str());
            }
            {
                bool soldiers = o < static_cast<int>(snap.localBuild.size()) && snap.localBuild[o];
                if (ImGui::Checkbox("Soldiers may build here (at its command tent, Ctrl+B)", &soldiers))
                    AllowLocalBuild(o, soldiers);
            }
            // Where the supply trucks take the supplies: the commander's call (owner, 2026-10-28).
            if (d.kind == ObjectiveKind::HQ)
            {
                int mode = SupplyMode();
                Label(Font().body, 13.0f, ColText, "Supply trucks:");
                bool changed = ImGui::RadioButton("They decide##sm", &mode, 0);
                ImGui::SameLine();
                changed |= ImGui::RadioButton("Keep supplies at the HQ##sm", &mode, 1);
                ImGui::SameLine();
                changed |= ImGui::RadioButton("Only to the towns I choose##sm", &mode, 2);
                if (changed)
                    SetSupplyMode(mode);
            }
            else if (SupplyMode() == 2)
            {
                bool want = WantsSupplies(o);
                if (ImGui::Checkbox("Supply trucks bring supplies here", &want))
                    SetWantsSupplies(o, want);
            }
            else if (SupplyMode() == 1)
                Label(Font().body, 13.0f, ColMuted, "Supplies stay at the HQ: a truck comes here only when you send one.");
            if (ImGui::Button("Deploy here"))
            {
                s.deployOpen = true;
                s.deployBase = o;
            }
            if (d.kind != ObjectiveKind::HQ)
            {
                ImGui::SameLine(0.0f, 8.0f);
                if (ImGui::Button("Send a supply truck"))
                {
                    std::string why;
                    const std::string who = SendSupplyTo(o, &why);
                    SetStatus(who.empty() ? "No supply run: " + why : who + " brings the next load to " + d.name + ".",
                              who.empty() ? ColWarn : ColGood);
                }
            }
        }
        else if (st.owner != NoSide)
            Label(Font().body, 13.0f, ColMuted, "The enemy's: its supplies are not known.");
        ImGui::SameLine(0.0f, 8.0f);
        if (ImGui::Button("Close##base"))
            s.baseInfo = -1;
    }
    ImGui::End();
}

// After the war: who won and why; a new war, the menu, or a last look round.
void DrawEnd(const Snapshot& snap)
{
    State& s = St();
    if (snap.winner == NoSide)
    {
        s.endClosed = false;
        s.endGrab = false;
        return;
    }
    if (s.endClosed)
        return;
    if (!s.endGrab && GEngine)
    {
        GEngine->SetMouseGrab(false);
        SDL_ShowCursor();
        s.endGrab = true;
    }
    const ImGuiIO& io = ImGui::GetIO();
    if (BeginPanel("##conquest_end", ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.4f), ImVec2(0.5f, 0.5f)))
    {
        const bool won = snap.winner == PlayerSide();
        Label(Font().display, 34.0f, won ? ColGood : ColBad, won ? "VICTORY" : "DEFEAT");
        const std::string why = SideTitle(snap.winner) + " wins the war: " + snap.winReason + ".";
        Label(Font().body, 15.0f, ColText, why.c_str());
        ImGui::Spacing();
        for (int side = 0; side < snap.war.sideCount; side++)
        {
            char line[160];
            std::snprintf(line, sizeof(line), "%s: holds %d, lost %d men, war score %.0f", SideTitle(side).c_str(),
                          OwnedCount(snap.war, side), snap.losses[side], snap.war.score[side]);
            Label(Font().body, 13.0f, SideColour(side), line);
        }
        Label(Font().body, 12.0f, ColMuted, "The result is written to conquest-history.txt in your profile.");
        ImGui::Spacing();
        ImGui::Spacing();
        const bool single = !GWorld || GWorld->GetMode() != GModeNetware;
        if (single && ImGui::Button("   New war   "))
        {
            if (Active())
                SetActive(false);
            if (NewWar())
            {
                s.endClosed = false;
                s.endGrab = false;
                s.setupGrab = true; // the mouse is already free for the setup screen
            }
        }
        if (single)
            ImGui::SameLine(0.0f, 12.0f);
        if (ImGui::Button("   Main menu   "))
            EndMission();
        ImGui::SameLine(0.0f, 12.0f);
        if (ImGui::Button("Look round"))
        {
            s.endClosed = true;
            if (!s.active && GEngine)
            {
                GEngine->SetMouseGrab(true);
                SDL_HideCursor();
            }
        }
    }
    ImGui::End();
}

void KeyCap(ImDrawList* draw, const char* key, const char* what)
{
    const ImVec2 at = ImGui::GetCursorScreenPos();
    const ImVec2 kt = Measure(Font().bold, 12.5f, key);
    const ImVec2 wt = Measure(Font().body, 13.0f, what);
    ImGui::Dummy(ImVec2(kt.x + 14.0f + 8.0f + wt.x, 24.0f));
    draw->AddRectFilled(ImVec2(at.x, at.y + 2.0f), ImVec2(at.x + kt.x + 14.0f, at.y + 22.0f), IM_COL32(255, 255, 255, 30),
                        5.0f);
    Put(draw, Font().bold, 12.5f, ImVec2(at.x + 7.0f, at.y + 12.0f - kt.y * 0.5f), ColText, key);
    Put(draw, Font().body, 13.0f, ImVec2(at.x + kt.x + 22.0f, at.y + 12.0f - wt.y * 0.5f), ColMuted, what);
}

void DrawCommandBar(const std::vector<SquadDraw>& squads)
{
    const ImGuiIO& io = ImGui::GetIO();
    State& s = St();
    if (BeginPanel("##conquest_bar", ImVec2(io.DisplaySize.x * 0.5f + 120.0f, io.DisplaySize.y - 14.0f), ImVec2(0.5f, 1.0f)))
    {
        if (s.shipSelected && s.selected.empty())
            DrawShipBar();
        else if (s.selected.empty() && s.unit && GWorld && s.unit == GWorld->GetRealPlayer())
        {
            // You, from "Me": take control of your own body.
            Label(Font().bold, 15.0f, ColSelect, "You (the commander)");
            ImGui::SameLine(0.0f, 14.0f);
            if (ImGui::Button("Take control  T"))
                TakeControl();
            ImGui::SameLine(0.0f, 8.0f);
            if (ImGui::Button("Deselect"))
                s.unit = nullptr;
        }
        else if (!s.selected.empty())
        {
            std::string names;
            for (size_t i = 0; i < s.selected.size() && i < 4; i++)
                names += (i ? ", " : "") + CallsignFull(s.selected[i]);
            if (s.selected.size() > 4)
                names += " and " + std::to_string(s.selected.size() - 4) + " more";
            Label(Font().bold, 15.0f, ColSelect, names.c_str());
            ImGui::SameLine(0.0f, 14.0f);
            Label(Font().body, 13.0f, ColMuted, "Right click to order");
            if (PossessionAllowed())
            {
                ImGui::SameLine(0.0f, 14.0f);
                if (ImGui::Button(s.unit ? "Take control  T" : "Lead squad  T"))
                    TakeControl();
            }
            // Push-to-talk to the selection (owner, 2026-10-28: "a push to talk button ... click on a unit and talk
            // to that unit and give it orders"): hold the button, or the talk key, and speak.
            {
                ImGui::SameLine(0.0f, 14.0f);
                const NpcChat::Settings& chat = NpcChat::CurrentSettings();
                const bool talking = NpcChat::IsTalking();
                const std::string label = std::string(talking ? "Listening...  " : "Hold to talk  ") +
                                          SDL_GetScancodeName(static_cast<SDL_Scancode>(chat.talkKey)) + "##talk";
                if (talking)
                    ImGui::PushStyleColor(ImGuiCol_Button, WithAlpha(ColBad, 0.8f));
                ImGui::BeginDisabled(!chat.enabled);
                ImGui::Button(label.c_str());
                if (ImGui::IsItemActivated())
                    NpcChat::BeginTalk();
                if (ImGui::IsItemDeactivated() && NpcChat::IsTalking())
                    NpcChat::EndTalk();
                ImGui::EndDisabled();
                if (talking)
                    ImGui::PopStyleColor();
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                    ImGui::SetTooltip(chat.enabled ? "Hold and speak to the selected squads: \"attack Figari\", \"move to Le Moule\", "
                                                     "\"hold fire\", \"fall back\", \"report\"... Their leader answers on the radio. "
                                                     "The key is set in Options, AI & voice."
                                                   : "Switch on talking in Options, AI & voice first.");
            }
            // One squad: its soldiers, to focus on any of them (Tab steps through them) and take control of him.
            if (s.selected.size() == 1)
            {
                const std::vector<Person*> men = SquadSoldiers(s.selected.front());
                ImGui::SameLine(0.0f, 14.0f);
                Label(Font().body, 13.0f, ColMuted, "Soldiers (Tab):");
                for (size_t i = 0; i < men.size(); i++)
                {
                    ImGui::SameLine(0.0f, 4.0f);
                    const bool current = men[i] == static_cast<Person*>(s.unit);
                    if (current)
                        ImGui::PushStyleColor(ImGuiCol_Button, ColSelect);
                    const std::string label = (i == 0 ? std::string("L") : std::to_string(i + 1)) + "##soldier" + std::to_string(i);
                    if (ImGui::SmallButton(label.c_str()))
                        FocusSoldier(men[i]);
                    if (current)
                        ImGui::PopStyleColor();
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s%s", static_cast<const char*>(men[i]->GetDisplayName()),
                                          IsHumanPlayer(men[i]) ? " (a player)" : i == 0 ? " (leader)" : "");
                }
                // The soldier in focus leaves the squad as one of his own (a sniper on a hill, a man left to
                // watch a road); a detached man rejoins the squad he left.
                Person* man = s.unit;
                if (man && men.size() > 1 && man != men.front() && !IsHumanPlayer(man))
                {
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::SmallButton("Detach"))
                    {
                        std::string why;
                        const int id = DetachSoldier(man, &why);
                        if (id > 0)
                        {
                            s.selected = {id};
                            SetStatus(std::string(static_cast<const char*>(man->GetDisplayName())) + " detached as " + CallsignFull(id) + ".");
                        }
                        else
                            SetStatus(id < 0 ? "Detaching him..." : "He cannot be detached: " + why + ".", id < 0 ? ColGood : ColWarn);
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("He leaves the squad as a squad of his own, under your orders only");
                }
                int home = 0;
                ForEachGroup([&](const LiveGroup& g) { home = g.id == s.selected.front() ? g.detachedFrom : home; });
                if (home > 0)
                {
                    ImGui::SameLine(0.0f, 8.0f);
                    if (ImGui::SmallButton("Rejoin"))
                    {
                        const std::string why = MergeSquads({home, s.selected.front()});
                        SetStatus(why.empty() ? "Back to " + CallsignFull(home) + "." : "He cannot rejoin: " + why + ".",
                                  why.empty() ? ColGood : ColWarn);
                        if (why.empty())
                            s.selected = {home};
                    }
                }
            }
            // Two or more squads: merged into one.
            if (s.selected.size() >= 2)
            {
                ImGui::SameLine(0.0f, 14.0f);
                if (ImGui::SmallButton("Merge"))
                {
                    const std::string why = MergeSquads(s.selected);
                    SetStatus(why.empty() ? "Merged into one squad." : "Not merged: " + why + ".", why.empty() ? ColGood : ColWarn);
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Squads on foot join one (the one with vehicles, else the biggest); 12 soldiers at most");
            }
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::Button("Deselect"))
            {
                s.selected.clear();
                s.unit = nullptr;
            }
            // What these squads can be told now: only the commands that apply to them.
            const SelectionInfo sel = DescribeSelection(s.selected);
            std::vector<std::pair<SquadCommand, const char*>> commands{
                {SquadCommand::Engage, "Engage"}, {SquadCommand::HoldFire, "Hold fire"}, {SquadCommand::Stop, "Stop"}};
            if (sel.onFoot)
                commands.emplace_back(SquadCommand::Board, "Board");
            if (sel.aboard)
                commands.emplace_back(SquadCommand::GetOut, sel.helicopter ? "Land and unload" : "Get out");
            if (sel.airborne)
                commands.emplace_back(SquadCommand::Land, "Land");
            if (sel.canSupply)
                commands.emplace_back(SquadCommand::SupplyRuns, "Supply runs");
            if (sel.onSupply)
                commands.emplace_back(SquadCommand::Fight, "Fight");
            commands.emplace_back(SquadCommand::ToBase, "To base");
            // Go to: the next click is where they go and hold -- a point, even inside a town, where a right
            // click would make it attack or defend the town (owner, 2026-10-27).
            if (ImGui::SmallButton("Go to"))
            {
                s.targeting = s.targetGo = true;
                s.targetEngage = s.targetAir = false;
                s.targetDuty = 0;
                SetStatus("Click where they go. Right click cancels.", ColWarn);
            }
            // Standing orders: seek and destroy, patrol (a point), escort (a squad of ours).
            static const char* dutyNames[] = {"Seek & destroy", "Patrol", "Escort", "Operation"};
            static const char* dutyHints[] = {"Click the area to clear. Right click cancels.", "Click the point to patrol round. Right click cancels.",
                                              "Click the squad or vehicle to escort. Right click cancels.",
                                              "Click the town to take: recon, assembly, preparation fire, attack. Right click cancels."};
            for (int k = 0; k < 4; k++)
            {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton(dutyNames[k]))
                {
                    s.targeting = true;
                    s.targetGo = s.targetEngage = s.targetAir = false;
                    s.targetDuty = k + 1;
                    SetStatus(dutyHints[k], ColWarn);
                }
            }
            for (size_t i = 0; i < commands.size(); i++)
            {
                ImGui::SameLine(0.0f, 6.0f);
                if (ImGui::SmallButton(commands[i].second))
                {
                    const int n = CommandSquads(s.selected, commands[i].first);
                    SetStatus(std::string(commands[i].second) + (n == 1 ? "  -  1 squad" : "  -  " + std::to_string(n) + " squads"));
                    if (commands[i].first == SquadCommand::Engage && n)
                    {
                        // Then the target: a click on a building or vehicle (right click: just fire at will).
                        s.targeting = true;
                        s.targetEngage = true;
                        s.targetAir = false;
                        SetStatus("Fire at will. Click a building or vehicle to attack it; right click to skip.", ColWarn);
                    }
                }
            }
        }
        else
            Label(Font().body, 13.0f, ColMuted, "Click a squad, or drag a box.   H  controls");
        ImGui::SameLine(0.0f, 10.0f);
        if (ImGui::Button("Me  C"))
            CenterOnMe();
        if (s.helpOpen)
        {
            ImDrawList* draw = ImGui::GetWindowDrawList();
            KeyCap(draw, "LMB", "Select");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "RMB", "Order");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "WASD / Ctrl+drag", "Move");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "Wheel", "Zoom");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "Q E / R F", "Turn / tilt");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "B", "Deploy");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "C", "Me");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "Tab", "Next soldier");
            ImGui::SameLine(0.0f, 12.0f);
            KeyCap(draw, "Ctrl M", "Leave");
        }
    }
    ImGui::End();
    (void)squads;
}

// The minimap (bottom left, as in World in Conflict): the whole island north up, its objectives,
// your squads, the enemy you know of and what the camera sees. Left click or drag moves the view
// there; right click sends the selected squads.
constexpr int MiniCells = 72;
constexpr float MiniSize = 230.0f;

void PrepareMinimap()
{
    State& s = St();
    if (s.miniCells == MiniCells || !GLandscape)
        return;
    s.miniCells = MiniCells;
    s.miniColours.assign(static_cast<size_t>(MiniCells) * MiniCells, 0);
    const float size = WorldSize(), cell = size / static_cast<float>(MiniCells);
    for (int j = 0; j < MiniCells; j++)
        for (int i = 0; i < MiniCells; i++)
        {
            const float x = (static_cast<float>(i) + 0.5f) * cell, y = (static_cast<float>(j) + 0.5f) * cell;
            const float h = GLandscape->SurfaceY(x, y) - GLandscape->GetSeaLevel();
            const float slope = std::clamp((GLandscape->SurfaceY(x + cell * 0.5f, y) - GLandscape->SurfaceY(x - cell * 0.5f, y)) /
                                               (cell * 0.3f),
                                           -1.0f, 1.0f);
            ImU32 c;
            if (h < 0.0f)
            {
                const float deep = std::clamp(-h / 40.0f, 0.0f, 1.0f);
                c = IM_COL32(static_cast<int>(36 - 18 * deep), static_cast<int>(70 - 30 * deep), static_cast<int>(104 - 30 * deep), 255);
            }
            else
            {
                const float t = std::clamp(h / 220.0f, 0.0f, 1.0f), light = 1.0f + 0.25f * slope;
                const auto mix = [&](float a, float b) { return static_cast<int>(std::clamp((a + (b - a) * t) * light, 0.0f, 255.0f)); };
                c = IM_COL32(mix(58, 132), mix(82, 120), mix(52, 92), 255);
            }
            s.miniColours[static_cast<size_t>(MiniCells - 1 - j) * MiniCells + i] = c; // north up
        }
}

void DrawMinimap(const Snapshot& snap, const std::vector<SquadDraw>& squads)
{
    State& s = St();
    PrepareMinimap();
    if (s.miniCells == 0)
        return;
    const ImGuiIO& io = ImGui::GetIO();
    const float size = WorldSize();
    ImGui::SetNextWindowPos(ImVec2(14.0f, io.DisplaySize.y - 14.0f), ImGuiCond_Always, ImVec2(0.0f, 1.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    const bool open = ImGui::Begin("##conquest_minimap", nullptr,
                                   ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
                                       ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                       ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoBackground);
    ImGui::PopStyleVar(2);
    if (!open)
    {
        ImGui::End();
        return;
    }
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("map", ImVec2(MiniSize, MiniSize), ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const auto toMap = [&](float x, float y) { return ImVec2(at.x + x / size * MiniSize, at.y + (1.0f - y / size) * MiniSize); };
    const auto toWorld = [&](ImVec2 m, float& x, float& y)
    {
        x = std::clamp((m.x - at.x) / MiniSize, 0.0f, 1.0f) * size;
        y = std::clamp(1.0f - (m.y - at.y) / MiniSize, 0.0f, 1.0f) * size;
    };
    if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        float x, y;
        toWorld(io.MousePos, x, y);
        FocusOn(x, y);
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !s.selected.empty())
    {
        float x, y;
        toWorld(io.MousePos, x, y);
        if (const int n = OrderGroups(s.selected, x, y))
        {
            s.flashes.push_back({x, y, SDL_GetTicks()});
            SetStatus("Moving to the point on the map  -  " + std::to_string(n) + (n == 1 ? " squad" : " squads"));
        }
    }
    ImDrawList* draw = ImGui::GetWindowDrawList();
    const float cellPx = MiniSize / static_cast<float>(s.miniCells);
    for (int j = 0; j < s.miniCells; j++)
        for (int i = 0; i < s.miniCells; i++)
        {
            const ImVec2 a(at.x + i * cellPx, at.y + j * cellPx);
            draw->AddRectFilled(a, ImVec2(a.x + cellPx + 0.5f, a.y + cellPx + 0.5f), s.miniColours[static_cast<size_t>(j) * s.miniCells + i]);
        }
    // Shroud: what nobody of yours has seen.
    if (GetOptions().fog == FogMode::Shroud)
    {
        const float worldCell = size / static_cast<float>(s.miniCells);
        for (int j = 0; j < s.miniCells; j++)
            for (int i = 0; i < s.miniCells; i++)
                if (!Explored((static_cast<float>(i) + 0.5f) * worldCell, size - (static_cast<float>(j) + 0.5f) * worldCell))
                {
                    const ImVec2 a(at.x + i * cellPx, at.y + j * cellPx);
                    draw->AddRectFilled(a, ImVec2(a.x + cellPx + 0.5f, a.y + cellPx + 0.5f), IM_COL32(4, 6, 9, 235));
                }
    }
    // What the camera looks at: the ground under the screen's corners.
    {
        ImVec2 corners[4];
        int n = 0;
        const ImVec2 screen[4] = {ImVec2(0.0f, io.DisplaySize.y * 0.12f), ImVec2(io.DisplaySize.x, io.DisplaySize.y * 0.12f),
                                  ImVec2(io.DisplaySize.x, io.DisplaySize.y), ImVec2(0.0f, io.DisplaySize.y)};
        for (const ImVec2& c : screen)
        {
            float x, y;
            if (GroundAt(c.x, c.y, x, y))
                corners[n++] = toMap(x, y);
        }
        if (n == 4)
            draw->AddQuad(corners[0], corners[1], corners[2], corners[3], IM_COL32(255, 255, 255, 200), 1.2f);
        else
        {
            const ImVec2 c = toMap(s.focusX, s.focusY);
            draw->AddCircle(c, 6.0f, IM_COL32(255, 255, 255, 200), 12, 1.2f);
        }
    }
    for (size_t o = 0; o < snap.war.defs.size(); o++)
    {
        const ObjectiveDef& d = snap.war.defs[o];
        const ObjectiveState& st = snap.war.states[o];
        const ImVec2 c = toMap(d.x, d.y);
        const float r = d.kind == ObjectiveKind::HQ ? 6.0f : 4.5f;
        // A contested village blinks, its dot and a warning ring (owner, 2026-10-27: "flicker on and off to show
        // there is an issue").
        const bool dim = st.contested && static_cast<int>(ImGui::GetTime() * 2.5) % 2 == 1;
        draw->AddCircleFilled(c, r, SideColour(st.owner, dim ? 0.2f : 0.95f));
        if (st.contested)
            draw->AddCircle(c, r + 3.0f, WithAlpha(ColWarn, dim ? 0.25f : 1.0f), 16, 2.0f);
        else
            draw->AddCircle(c, r + 1.5f, IM_COL32(255, 255, 255, 180), 16, 1.2f);
    }
    // The side's warship: a hull with a bridge, big enough to find at a glance (owner, 2026-10-27: "where is the
    // battleship, can we not show it on the minimap"), and the reach of its guns faintly round it.
    if (const NavalInfo n = Naval(); n.present && n.alive)
    {
        const ImVec2 c = toMap(n.x, n.y);
        draw->AddCircle(c, n.range / size * MiniSize, WithAlpha(SideColour(PlayerSide(), 1.0f), 0.22f), 48, 1.0f);
        const ImVec2 hull[5] = {ImVec2(c.x - 9.0f, c.y - 2.5f), ImVec2(c.x + 6.0f, c.y - 2.5f), ImVec2(c.x + 10.0f, c.y),
                                ImVec2(c.x + 6.0f, c.y + 2.5f), ImVec2(c.x - 9.0f, c.y + 2.5f)};
        draw->AddConvexPolyFilled(hull, 5, SideColour(PlayerSide(), 0.95f));
        draw->AddRectFilled(ImVec2(c.x - 4.0f, c.y - 4.5f), ImVec2(c.x + 1.0f, c.y - 2.5f), SideColour(PlayerSide(), 0.95f));
        draw->AddPolyline(hull, 5, IM_COL32(255, 255, 255, 230), ImDrawFlags_Closed, 1.2f);
    }
    const int me = PlayerSide();
    int enemy = NoSide;
    for (int side = 0; side < snap.war.sideCount; side++)
        if (side != me)
            enemy = side;
    // The known enemy as dots: only with the setup's enemy markers option.
    if (GetOptions().enemyMarkers)
        for (const Contact& c : KnownEnemies(me))
        {
            const ImVec2 p = toMap(c.x, c.y);
            draw->AddRectFilled(ImVec2(p.x - 1.5f, p.y - 1.5f), ImVec2(p.x + 1.5f, p.y + 1.5f),
                                SideColour(enemy, 1.0f - std::clamp(c.age / 120.0f, 0.0f, 0.7f)));
        }
    // Squads in a firefight: a red ring pulsing out from the dot, as their card pulses in the list.
    const float t = static_cast<float>(ImGui::GetTime());
    for (const SquadDraw& d : squads)
        if (d.group.idle && !d.group.fighting) // idle: a slow yellow pulse
        {
            const float phase = std::fmod(t * 0.8f + static_cast<float>(d.group.id) * 0.37f, 1.0f);
            draw->AddCircle(toMap(d.worldX, d.worldY), 3.0f + 4.0f * phase, WithAlpha(ColWarn, 0.9f - 0.8f * phase), 14, 1.3f);
        }
    for (const SquadDraw& d : squads)
        if (d.group.fighting)
        {
            const float phase = std::fmod(t * 1.4f + static_cast<float>(d.group.id) * 0.37f, 1.0f);
            draw->AddCircle(toMap(d.worldX, d.worldY), 3.5f + 6.0f * phase, WithAlpha(ColBad, 1.0f - phase), 16, 1.6f);
        }
    for (const SquadDraw& d : squads)
    {
        const ImVec2 p = toMap(d.worldX, d.worldY);
        const bool sel = IsSelected(d.group.id);
        draw->AddCircleFilled(p, sel ? 3.2f : 2.4f, SquadShade(d.group.side, d.group.id));
        if (sel)
        {
            draw->AddCircle(p, 5.0f, ColSelect, 12, 1.2f);
            if (d.group.hasDest)
            {
                // ... and on the minimap, where it is going.
                const ImVec2 q = toMap(d.group.destX, d.group.destY);
                draw->AddLine(p, q, WithAlpha(ColSelect, 0.8f), 1.2f);
                draw->AddCircle(q, 3.0f, ColSelect, 10, 1.2f);
            }
        }
    }
    ImGui::End();
}
} // namespace

bool Active()
{
    return St().active;
}

std::vector<int> SelectedSquads()
{
    return St().selected;
}

void SelectWarship()
{
    SelectShip();
}

bool ShipSelected()
{
    return St().shipSelected && St().selected.empty();
}

void SetActive(bool active)
{
    State& s = St();
    if (active == s.active)
        return;
    if (active)
    {
        if (!GWorld || !GLandscape || !GEngine || PlayerSide() == NoSide || !GetOptions().commanderView)
            return;
        // Back from a soldier the player had taken over: that soldier returns to the AI; the commander's own body is
        // out of the fight again.
        if (Possessing())
            ReturnToCommander();
        CommanderCaptive(true);
        LoadFonts();
        s.possessionToggle = PossessionAllowed();
        InitialFocus();
        auto* camera = new CameraVehicle();
        s.camera = camera;
        camera->SetManual(false);
        camera->SetCrossHairs(false);
        GWorld->AddAnimal(camera);
        ApplyCamera();
        GWorld->SetCameraEffect(CreateCameraEffect(camera, "Internal", CamEffectTop, true));
        s.prevCinema = showCinemaBorder;
        ShowCinemaBorder(false);
        // The OS pointer, free: the HUD's buttons and the box selection need a real cursor.
        s.prevGrab = GEngine->IsMouseGrabbed();
        GEngine->SetMouseGrab(false);
        SDL_ShowCursor();
        s.lastTicks = SDL_GetTicks();
        s.active = true;
        SetHumanCommander(true);
        SetStatus("You have command. Select squads with the left mouse button, order them with the right.");
        LOG_INFO(Mission, "Conquest: commander view on");
        return;
    }
    if (GWorld)
    {
        GWorld->SetCameraEffect(nullptr);
        GWorld->ClearLookFocus();
    }
    ShowCinemaBorder(s.prevCinema);
    if (CameraVehicle* cam = s.camera)
        cam->SetDelete();
    s.camera = nullptr;
    if (GEngine)
        GEngine->SetMouseGrab(true);
    SDL_HideCursor();
    s.selected.clear();
    s.unit = nullptr;
    s.follow = nullptr;
    s.boxDrag = s.rotating = s.dragPan = s.targeting = false;
    s.optionsOpen = false;
    s.active = false;
    SetHumanCommander(false);
    LOG_INFO(Mission, "Conquest: commander view off");
}

bool ProcessEvent(const SDL_Event& event)
{
    State& s = St();
    s.consumeMouse = s.consumeKeyboard = false;
    // The HUD's typefaces, loaded between frames (here) rather than inside one.
    if (!Font().tried && PlayerSide() != NoSide)
        LoadFonts();
    // The setup screen: the mouse is the screen's, the keyboard too (Esc still opens the menu).
    if (SetupPending())
    {
        if (!Font().tried)
            LoadFonts();
        if (MenuOpen())
            return false;
        if ((event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) &&
            event.key.scancode == SDL_SCANCODE_ESCAPE)
            return false;
        switch (event.type)
        {
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                s.consumeKeyboard = true;
                return true;
            case SDL_EVENT_MOUSE_MOTION:
            case SDL_EVENT_MOUSE_WHEEL:
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                s.consumeMouse = true;
                return true;
            default:
                return false;
        }
    }
    // The soldier's build panel (Ctrl+B at a base's command post).
    if (!s.active && PlayerSide() != NoSide && !MenuOpen())
    {
        if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_B &&
            (event.key.mod & SDL_KMOD_CTRL) != 0)
        {
            const int here = SoldierBase();
            if (s.buildOpen)
                s.buildOpen = false;
            else if (here < 0)
                Notify("Go to the command post of one of your bases to build.");
            else if (!LocalBuild(here))
                Notify("Your commander has not allowed building here.");
            else
            {
                s.buildOpen = true;
                s.buildBase = here;
            }
            s.consumeKeyboard = true;
            return true;
        }
        if (s.buildOpen)
        {
            if (event.type == SDL_EVENT_KEY_DOWN && event.key.scancode == SDL_SCANCODE_ESCAPE)
            {
                s.buildOpen = false;
                s.consumeKeyboard = true;
                return true;
            }
            if (event.type == SDL_EVENT_MOUSE_MOTION || event.type == SDL_EVENT_MOUSE_WHEEL ||
                event.type == SDL_EVENT_MOUSE_BUTTON_DOWN || event.type == SDL_EVENT_MOUSE_BUTTON_UP)
            {
                s.consumeMouse = true;
                return true;
            }
        }
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_M &&
        (event.key.mod & SDL_KMOD_CTRL) != 0)
    {
        if (s.active || (PlayerSide() != NoSide && GetOptions().commanderView))
        {
            std::string why;
            if (!s.active && !CanTakeCommand(&why))
                Notify(why); // one commander per side
            else
                SetActive(!s.active);
            s.consumeKeyboard = true;
            return true;
        }
        if (PlayerSide() != NoSide)
        {
            // Said, rather than a key that silently does nothing (the test harnesses start wars this way too).
            Notify("The commander view is switched off for this war (setup: Commander view)");
            s.consumeKeyboard = true;
            return true;
        }
        return false;
    }
    if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && (event.key.mod & SDL_KMOD_CTRL) != 0 &&
        PlayerSide() != NoSide && Seat().multiplayer && !MenuOpen() &&
        (event.key.scancode == SDL_SCANCODE_V || event.key.scancode == SDL_SCANCODE_Y || event.key.scancode == SDL_SCANCODE_N))
    {
        if (event.key.scancode == SDL_SCANCODE_V)
        {
            std::string why;
            Notify(CallVote(&why) ? "You called a vote to replace the commander." : "No vote: " + why);
        }
        else if (CastVote(event.key.scancode == SDL_SCANCODE_Y))
            Notify(event.key.scancode == SDL_SCANCODE_Y ? "You voted to remove the commander." : "You voted to keep the commander.");
        s.consumeKeyboard = true;
        return true;
    }
    if (!s.active)
        return false;
    // The Esc menu (and mission dialogs) keep working over the commander view.
    if (MenuOpen())
        return false;
    const bool overHud = ImGui::GetIO().WantCaptureMouse;
    switch (event.type)
    {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP:
            // Voice chat's keys first: hold-to-talk (to the selected squads, ConquestVoice.hpp), the chat box and a
            // key being bound. The command view used to take every key, so the talk key never reached it here.
            if (NpcChat::ProcessEvent(event))
            {
                s.consumeKeyboard = true;
                return true;
            }
            if (event.key.scancode == SDL_SCANCODE_ESCAPE)
            {
                if (s.targeting && event.type == SDL_EVENT_KEY_DOWN)
                {
                    s.targeting = false; // Esc cancels the barrage before it opens the menu
                    s.consumeKeyboard = true;
                    return true;
                }
                return false;
            }
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_T &&
                (PossessionAllowed() || (s.unit && s.unit == GWorld->GetRealPlayer())) && (!s.selected.empty() || s.unit))
                TakeControl();
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_TAB)
                NextSoldier();
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_B)
                s.deployOpen = !s.deployOpen;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_H)
                s.helpOpen = !s.helpOpen;
            if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat && event.key.scancode == SDL_SCANCODE_C)
                CenterOnMe();
            s.consumeKeyboard = true;
            return true;
        case SDL_EVENT_MOUSE_MOTION:
            s.consumeMouse = true;
            if (s.rotating)
            {
                s.yaw += event.motion.xrel * 0.006f;
                TiltOrDive(-event.motion.yrel * 0.25f);
            }
            if (s.dragPan)
            {
                // The ground follows the pointer: drag forward and the view moves forward.
                const float k = MetresPerPixel();
                const float ahead = event.motion.yrel * k, aside = -event.motion.xrel * k;
                s.focusX += std::sin(s.yaw) * ahead + std::cos(s.yaw) * aside;
                s.focusY += std::cos(s.yaw) * ahead - std::sin(s.yaw) * aside;
                LetGo("the view was dragged");
            }
            return true;
        case SDL_EVENT_MOUSE_WHEEL:
            s.consumeMouse = true;
            if (!overHud && event.wheel.y != 0.0f)
            {
                const float steps = event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? -event.wheel.y : event.wheel.y;
                EntityAI* followed = s.follow;
                const float floor = followed ? std::max(FollowMinDistance, followed->GetRadius() * 1.1f) : MinDistance;
                const float before = s.distance;
                s.distance = std::clamp(s.distance * std::pow(0.85f, steps), floor, MaxDistance);
                // What the zoom closes in on: a selected soldier or squad first, while it is on screen (a followed
                // one stays centred); else where the cursor points. Only zooming IN moves the camera, and by at
                // most a third of its distance a step: zooming out (which slid the camera away from the cursor)
                // and a cursor near the horizon (ground kilometres off) or a selection long scrolled out of view
                // made the wheel move the camera rather than zoom (owner, 2026-10-26).
                float gx = 0.0f, gy = 0.0f;
                bool onSelection = false;
                if (!followed && !s.selected.empty())
                {
                    Vector3 at;
                    bool known = false;
                    if (Person* picked = s.unit)
                    {
                        at = picked->Position();
                        known = true;
                    }
                    else
                        ForEachGroup(
                            [&](const LiveGroup& g)
                            {
                                if (!known && g.id == s.selected.front() && g.group && g.group->Leader())
                                {
                                    at = g.group->Leader()->Position();
                                    known = true;
                                }
                            });
                    const ImGuiIO& io = ImGui::GetIO();
                    ScreenPoint p;
                    if (known && Project(at, p) && p.x >= 0.0f && p.y >= 0.0f && p.x <= io.DisplaySize.x &&
                        p.y <= io.DisplaySize.y)
                    {
                        gx = at.X();
                        gy = at.Z();
                        onSelection = true;
                    }
                }
                if (!followed && s.distance < before &&
                    (onSelection || GroundAt(event.wheel.mouse_x, event.wheel.mouse_y, gx, gy)))
                {
                    const float t = 1.0f - s.distance / before;
                    float dx = (gx - s.focusX) * t, dy = (gy - s.focusY) * t;
                    const float step = std::hypot(dx, dy), most = before / 3.0f;
                    if (step > most)
                    {
                        dx *= most / step;
                        dy *= most / step;
                    }
                    s.focusX += dx;
                    s.focusY += dy;
                }
            }
            return true;
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
            s.consumeMouse = true;
            if (overHud)
                return true;
            if (event.button.button == SDL_BUTTON_LEFT)
            {
                if (s.placeKind >= 0)
                    PlaceAtPointer(event.button.x, event.button.y);
                else if (s.targeting)
                    FireBarrageAt(event.button.x, event.button.y);
                else if ((SDL_GetModState() & SDL_KMOD_CTRL) != 0)
                    s.dragPan = true;
                else
                {
                    s.boxDrag = true;
                    s.boxX0 = event.button.x;
                    s.boxY0 = event.button.y;
                }
            }
            else if (event.button.button == SDL_BUTTON_MIDDLE)
            {
                // Ctrl + middle drag moves the view like Ctrl + left drag; the middle button alone turns and tilts it.
                if ((SDL_GetModState() & SDL_KMOD_CTRL) != 0)
                    s.dragPan = true;
                else
                    s.rotating = true;
            }
            else if (event.button.button == SDL_BUTTON_RIGHT)
            {
                if (s.placeKind >= 0)
                {
                    s.placeBase = s.placeKind = -1;
                    SetStatus("Not placed: it waits, ready, in DEPLOY -> STRUCTURES.", ColMuted);
                }
                else if (s.targeting)
                {
                    s.targeting = false;
                    SetStatus(s.targetGo || s.targetDuty ? "Order cancelled." : s.targetEngage ? "No target: they fire at will." : "Barrage cancelled.",
                              ColMuted);
                    s.targetEngage = s.targetGo = false;
                    s.targetDuty = 0;
                }
                else
                    OrderAt(event.button.x, event.button.y);
            }
            return true;
        case SDL_EVENT_MOUSE_BUTTON_UP:
            s.consumeMouse = true;
            if (event.button.button == SDL_BUTTON_LEFT && s.dragPan)
                s.dragPan = false;
            else if (event.button.button == SDL_BUTTON_LEFT && s.boxDrag)
            {
                const bool add = (SDL_GetModState() & SDL_KMOD_SHIFT) != 0;
                if (std::abs(event.button.x - s.boxX0) < 6.0f && std::abs(event.button.y - s.boxY0) < 6.0f)
                    ClickSelect(event.button.x, event.button.y, add);
                else
                    BoxSelect(s.boxX0, s.boxY0, event.button.x, event.button.y, add);
                s.boxDrag = false;
            }
            else if (event.button.button == SDL_BUTTON_MIDDLE)
            {
                s.rotating = false;
                s.dragPan = false;
            }
            return true;
        default:
            break;
    }
    return false;
}

void PrepareFonts()
{
    LoadFonts();
}

bool PlaceCamera(float x, float y, float distance, float pitch, float yawDegrees)
{
    State& s = St();
    if (!s.active)
        return false;
    FocusOn(x, y);
    s.distance = std::clamp(distance, MinDistance, MaxDistance);
    s.pitch = std::clamp(pitch, MinPitch, MaxPitch);
    s.yaw = yawDegrees * Pi / 180.0f;
    return true;
}

bool CameraState(float& x, float& y, float& distance, Person** focused)
{
    const State& s = St();
    if (!s.active)
        return false;
    x = s.focusX;
    y = s.focusY;
    distance = s.distance;
    if (focused)
        *focused = s.unit;
    return true;
}

bool FollowSquad(int groupId, float distance, float pitch)
{
    State& s = St();
    if (!s.active)
        return false;
    if (groupId == -1) // the attack plane, as its card in the assets list does
    {
        const AirStrikeInfo a = AirStrike();
        if (!a.plane)
            return false;
        FollowPlane(a.plane, a.planeX, a.planeY);
        s.distance = std::clamp(distance, FollowMinDistance, MaxDistance);
        s.pitch = std::clamp(pitch, MinPitch, MaxPitch);
        return true;
    }
    bool found = false;
    ForEachGroup(
        [&](const LiveGroup& g)
        {
            if (g.id != groupId || found || !g.group->Leader())
                return;
            found = true;
            s.selected = {groupId};
            s.unit = g.group->Leader()->GetPerson();
            AIUnit* leader = g.group->Leader();
            s.follow = leader->IsFreeSoldier() ? static_cast<EntityAI*>(leader->GetPerson()) : leader->GetVehicle();
        });
    s.distance = std::clamp(distance, FollowMinDistance, MaxDistance);
    s.pitch = std::clamp(pitch, MinPitch, MaxPitch);
    return found;
}

bool WantsMouse()
{
    // The soldier's build panel too: without it the game kept the mouse for looking round and the panel had no
    // cursor (owner, 2026-10-27).
    return (St().active || SetupPending() || St().buildOpen) && St().consumeMouse;
}

bool WantsKeyboard()
{
    return St().consumeKeyboard;
}

// Operation Flashpoint's music through the war (owner, 2026-10-27: "make it possible to play OFP music, but also
// to mute it"; "if one song finishes another will start unless muted"): a random track from CfgMusic, and when
// it ends another (never the same twice running) after a breath of a few seconds. Each player's own
// choice (the setup screen and the in-game Options); switched off, what is playing stops. Music the mission
// itself starts is left alone: only a track this started is stopped.
// The music's level at the slider's full: the slider's middle (its default) is 0.09, where the owner settled
// (2026-10-27: 0.35, then 0.18, still too loud: "half it one more time"; then "a slider to make it less loud").
constexpr float MusicLevelFull = 0.18f;

void StepMusic()
{
    static std::vector<RString> tracks;
    static bool listed = false;
    static bool ours = false;
    static float nextAt = 0.0f;
    static size_t last = static_cast<size_t>(-1);
    if (!GSoundScene || !GWorld)
        return;
    const float now = Glob.time - Foundation::Time(0);
    if (!GetOptions().music || PlayerSide() == NoSide)
    {
        if (ours && GSoundScene->MusicPlaying())
            GSoundScene->StopMusicTrack();
        ours = false;
        nextAt = now + 5.0f;
        return;
    }
    if (!listed)
    {
        listed = true;
        if (const ParamEntry* cls = Pars.FindEntry("CfgMusic"))
            for (int i = 0; i < cls->GetEntryCount(); i++)
                if (const ParamEntry& c = cls->GetEntry(i); c.IsClass() && c.FindEntry("name"))
                    tracks.push_back(c.GetName());
        LOG_INFO(Mission, "Conquest: {} music tracks", tracks.size());
    }
    // The slider moved while a track plays: at once, not from the next track.
    static float applied = -1.0f;
    const float level = MusicLevelFull * GetOptions().musicVolume;
    if (ours && GSoundScene->MusicPlaying() && level != applied)
    {
        GSoundScene->SetMusicVolume(level, 0.3f);
        applied = level;
    }
    if (tracks.empty() || GSoundScene->MusicPlaying())
        return;
    if (ours)
    {
        ours = false; // the track ended: the next after a breath
        nextAt = now + 2.0f + static_cast<float>(std::rand() % 4);
        return;
    }
    if (now < nextAt)
        return;
    size_t pick = static_cast<size_t>(std::rand()) % tracks.size();
    if (pick == last && tracks.size() > 1)
        pick = (pick + 1 + static_cast<size_t>(std::rand()) % (tracks.size() - 1)) % tracks.size();
    SoundPars sound;
    if (FindMusic(tracks[pick], sound))
    {
        // Under the war's sounds and the voices (owner, 2026-10-27: "music less loud compared to sound fx and
        // voices"): the mission's music level (fadeMusic's) at the slider's, the player's own music volume on top.
        GSoundScene->SetMusicVolume(level, 0.0f);
        applied = level;
        GSoundScene->StartMusicTrack(sound);
        ours = true;
        last = pick;
    }
    else
        nextAt = now + 5.0f; // a track that will not play: another in a moment
}

// The frame time over the last 120 frames, for the soak's measurement (conquestFrameMs).
float FrameMsRing(bool add)
{
    static std::array<float, 120> ring{};
    static size_t at = 0, filled = 0;
    static Uint64 last = 0;
    const Uint64 ticks = SDL_GetTicksNS();
    if (add)
    {
        if (last)
        {
            ring[at] = static_cast<float>(ticks - last) / 1.0e6f;
            at = (at + 1) % ring.size();
            filled = std::min(filled + 1, ring.size());
        }
        last = ticks;
        return 0.0f;
    }
    float sum = 0.0f;
    for (size_t i = 0; i < filled; i++)
        sum += ring[i];
    return filled ? sum / static_cast<float>(filled) : 0.0f;
}

// Owner, 2026-11-09: the desktop pointer showed over a normal mission. The setup screen, the end
// screen and the build panel each free the mouse (SetMouseGrab(false)) and only give it back
// from their own buttons; leaving by Abort, "Main menu" or loading another mission skipped that,
// so every later mission ran without relative mouse mode and with the OS arrow on screen.
bool TakeStaleMouseRelease()
{
    State& s = St();
    if (!s.setupGrab && !s.endGrab && !s.buildGrab)
        return false;
    if (SetupPending() || GetSnapshot().active)
        return false;
    s.setupGrab = false;
    s.endGrab = false;
    s.endClosed = false;
    s.buildGrab = false;
    s.buildOpen = false;
    return true;
}

void Frame()
{
    // Push-to-talk to the selected squads (ConquestVoice.hpp): what the talk key hears goes to them first.
    static const bool voiceHooked = (NpcChat::SetHeardHandler(&Voice::Heard), true);
    Voice::Poll(); // the language model's answer to the last words, carried out
    NpcChat::PrepareVoices(); // the radio's local voice loads before its first report
    (void)voiceHooked;
    State& s = St();
    FrameMsRing(true);
    if (!SetupPending())
        StepMusic();
    // The setup screen comes first: nothing of the war exists before its Start.
    if (SetupPending())
    {
        if (!Font().tried || MenuOpen())
            return;
        if (!s.setupGrab && GEngine)
        {
            GEngine->SetMouseGrab(false);
            SDL_ShowCursor();
            s.setupGrab = true;
        }
        PushTheme();
        DrawSetup();
        DrawVoicePanel();
        PopTheme();
        return;
    }
    // Voted out, or another player holds command: the view closes and says why.
    if (std::string lost; TakeCommandLoss(lost))
    {
        if (s.active)
            SetActive(false);
        Notify(lost);
    }
    // The war began in command, or the soldier the commander had taken over died: the view opens.
    if (std::string notice; TakeViewRequest(notice) && !s.active)
    {
        SetActive(true);
        if (!notice.empty())
            SetStatus(notice, notice.find("killed") != std::string::npos ? ColWarn : ColGood);
    }
    if (!s.active)
    {
        // The soldier's HUD: the war bar, HQ's order, the capture bar at a post, banners.
        const Snapshot& snap = GetSnapshot();
        if (snap.active && PlayerSide() != NoSide && Font().tried && !MenuOpen())
        {
            CatchBanners(snap);
            DrawSoldierHud(snap);
            DrawCommanderOnGround();
            PushTheme();
            DrawVote();
            DrawEnd(snap);
            // The build panel stays while the soldier stays at the post.
            if (s.buildOpen && SoldierBase() != s.buildBase)
                s.buildOpen = false;
            if (s.buildOpen)
            {
                if (!s.buildGrab && GEngine)
                {
                    GEngine->SetMouseGrab(false);
                    SDL_ShowCursor();
                    s.buildGrab = true;
                }
                DrawSoldierBuild(snap);
            }
            PopTheme();
        }
        if (!s.buildOpen && s.buildGrab)
        {
            if (GEngine)
                GEngine->SetMouseGrab(true);
            SDL_HideCursor();
            s.buildGrab = false;
        }
        return;
    }
    if (PlayerSide() == NoSide || !GLandscape || !s.camera)
    {
        SetActive(false);
        return;
    }
    const Uint64 now = SDL_GetTicks();
    const float dt = std::clamp(static_cast<float>(now - s.lastTicks) / 1000.0f, 0.0f, 0.1f);
    s.lastTicks = now;
    if (!MenuOpen())
        Pan(dt);
    ApplyCamera();
    FollowTrace();

    // Forget squads (and a picked soldier) that no longer exist.
    std::vector<SquadDraw> squads = CollectSquads();
    s.selected.erase(std::remove_if(s.selected.begin(), s.selected.end(),
                                    [&](int id)
                                    {
                                        return std::none_of(squads.begin(), squads.end(),
                                                            [id](const SquadDraw& d) { return d.group.id == id; });
                                    }),
                     s.selected.end());
    if (Person* picked = s.unit; picked && (!picked->Brain() || picked->Brain()->GetLifeState() != AIUnit::LSAlive))
        s.unit = nullptr;

    ImDrawList* draw = ImGui::GetBackgroundDrawList();
    DrawShroud(draw);
    DrawObjectives(draw);
    DrawSupplyLines(draw);
    // Enemy symbols only with the setup's option (off by default): otherwise the enemy is what the
    // commander sees of the real units.
    if (GetOptions().enemyMarkers)
        DrawContacts(draw);
    DrawSquads(draw, squads);
    DrawFlashes(draw);
    DrawBox(ImGui::GetForegroundDrawList());

    const Snapshot& snap = GetSnapshot();
    if (!snap.active)
        return;
    CatchBanners(snap);
    PushTheme();
    DrawTopBar(snap);
    DrawSquadList(snap, squads);
    DrawDeploy(snap);
    DrawCommandBar(squads);
    DrawMinimap(snap, squads);
    DrawOptions();
    DrawVoicePanel();
    DrawToast();
    DrawRadioFeed();
    DrawBaseCard(snap);
    DrawVote();
    DrawEnd(snap);
    PopTheme();
}
} // namespace Poseidon::Conquest::View

// conquestCommanderView true|false: open or close the commander view from a script (missions,
// the soak harness). The same as Ctrl+M.
static GameValue ConquestCommanderViewUnary(const GameState*, GameValuePar oper1)
{
    Poseidon::Conquest::View::SetActive(static_cast<bool>(oper1));
    return GameValue(Poseidon::Conquest::View::Active());
}

// conquestCamera [x, y, distance, pitch, yaw] or [groupId, distance, pitch]: place the commander
// view's camera, or follow a squad's leader -- group -1: the attack plane (captures, the feature test).
static GameValue ConquestCameraUnary(const GameState*, GameValuePar oper1)
{
    namespace V = Poseidon::Conquest::View;
    const GameArrayType& a = oper1;
    if (!V::Active() || a.Size() < 3)
        return GameValue(false);
    if (a.Size() >= 5)
        return GameValue(V::PlaceCamera(static_cast<float>(a[0]), static_cast<float>(a[1]), static_cast<float>(a[2]),
                                        static_cast<float>(a[3]), static_cast<float>(a[4])));
    return GameValue(V::FollowSquad(static_cast<int>(static_cast<float>(a[0])), static_cast<float>(a[1]),
                                    static_cast<float>(a[2])));
}

// conquestCameraState: [x, y, distance, soldier] of the commander view's camera and the soldier in focus
// (objNull for none), [] while the view is closed (tests).
// conquestHeard "words": as if the talk key heard them (tests, without a speech-to-text key): true when the
// selected squads took them (ConquestVoice.hpp).
static GameValue ConquestHeardUnary(const GameState*, GameValuePar oper1)
{
    return GameValue(Poseidon::Conquest::Voice::Heard(static_cast<const char*>(static_cast<RString>(oper1))));
}

static GameValue ConquestCameraStateNular(const GameState* gs)
{
    GameValue out = gs->CreateGameValue(GameArray);
    float x = 0.0f, y = 0.0f, distance = 0.0f;
    Person* focused = nullptr;
    if (Poseidon::Conquest::View::CameraState(x, y, distance, &focused))
    {
        GameArrayType& a = out;
        a.Add(GameValue(x));
        a.Add(GameValue(y));
        a.Add(GameValue(distance));
        a.Add(GameValueExt(static_cast<Object*>(focused)));
    }
    return out;
}

// conquestQueue [base, type, structure]: the deploy panel's click (base and type as indices); "" when queued.
static GameValue ConquestQueueUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("no base and type"));
    const bool structure = a.Size() > 2 && a[2].GetType() == GameBool && static_cast<bool>(a[2]);
    return GameValue(RString(Poseidon::Conquest::QueueAt(static_cast<int>(static_cast<float>(a[0])),
                                                         static_cast<int>(static_cast<float>(a[1])), structure).c_str()));
}

// conquestCancel [base, type, structure]: the deploy panel's right click; true when one was taken out.
static GameValue ConquestCancelUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(false);
    const bool structure = a.Size() > 2 && a[2].GetType() == GameBool && static_cast<bool>(a[2]);
    return GameValue(Poseidon::Conquest::CancelAt(static_cast<int>(static_cast<float>(a[0])), static_cast<int>(static_cast<float>(a[1])),
                                                  structure));
}

// conquestSoldierBuild [base, kind, place]: the soldier's build panel (Build, or put it up in front of him).
static GameValue ConquestSoldierBuildUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("no base and kind"));
    const bool place = a.Size() > 2 && a[2].GetType() == GameBool && static_cast<bool>(a[2]);
    return GameValue(RString(Poseidon::Conquest::SoldierBuild(static_cast<int>(static_cast<float>(a[0])),
                                                              static_cast<int>(static_cast<float>(a[1])), place).c_str()));
}

// conquestLocalBuild [base, on]: the commander's switch on a base.
static GameValue ConquestLocalBuildUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(false);
    Poseidon::Conquest::AllowLocalBuild(static_cast<int>(static_cast<float>(a[0])), static_cast<bool>(a[1]));
    return GameValue(true);
}

// conquestDetach [squad, n]: its n-th soldier (0: the leader) detached, as the bar's Detach. Returns the new
// squad's id, or why not.
static GameValue ConquestDetachUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 2)
        return GameValue(RString("usage: conquestDetach [squad, n]"));
    const int id = static_cast<int>(static_cast<float>(a[0])), n = static_cast<int>(static_cast<float>(a[1]));
    Person* man = nullptr;
    Poseidon::Conquest::ForEachGroup(
        [&](const Poseidon::Conquest::LiveGroup& g)
        {
            if (g.id != id || !g.group)
                return;
            int k = 0;
            for (int u = 1; u <= MAX_UNITS_PER_GROUP; u++)
                if (AIUnit* unit = g.group->UnitWithID(u); unit && unit != g.group->Leader() && unit->GetPerson() && ++k == n)
                    man = unit->GetPerson();
        });
    std::string why = "no such soldier";
    const int made = man ? Poseidon::Conquest::DetachSoldier(man, &why) : 0;
    return made != 0 ? GameValue(static_cast<float>(made)) : GameValue(RString(why.c_str()));
}

// conquestMerge [ids]: those squads merged into one, as the bar's Merge ("" when done, else why not).
static GameValue ConquestMergeUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    std::vector<int> ids;
    for (int i = 0; i < a.Size(); i++)
        if (a[i].GetType() == GameScalar)
            ids.push_back(static_cast<int>(static_cast<float>(a[i])));
    return GameValue(RString(Poseidon::Conquest::MergeSquads(ids).c_str()));
}

// conquestFrameMs: the mean frame time over the last 120 frames, in milliseconds (the soak's measurement).
static GameValue ConquestFrameMsNular(const GameState*)
{
    return GameValue(Poseidon::Conquest::View::FrameMsRing(false));
}

// conquestPlaceCheck [base, x, y]: whether a structure may stand there ("" when it may, else why not).
static GameValue ConquestPlaceCheckUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 3)
        return GameValue(RString("no base and point"));
    return GameValue(RString(Poseidon::Conquest::PlacementCheck(static_cast<int>(static_cast<float>(a[0])), static_cast<float>(a[1]),
                                                                static_cast<float>(a[2])).c_str()));
}

// conquestPlace [base, kind, x, y]: the commander's click for a built structure; "" when it stands.
static GameValue ConquestPlaceUnary(const GameState*, GameValuePar oper1)
{
    const GameArrayType& a = oper1;
    if (a.Size() < 4)
        return GameValue(RString("no base, kind and point"));
    return GameValue(RString(Poseidon::Conquest::PlaceAt(static_cast<int>(static_cast<float>(a[0])), static_cast<int>(static_cast<float>(a[1])),
                                                         static_cast<float>(a[2]), static_cast<float>(a[3])).c_str()));
}

// conquestBuilds: the player's side's production, [[base, type, structure, progress, paused, placing], ...].
static GameValue ConquestBuildsNular(const GameState* gs)
{
    GameValue out = gs->CreateGameValue(GameArray);
    GameArrayType& list = out;
    for (const Poseidon::Conquest::BuildInfo& b : Poseidon::Conquest::GetSnapshot().builds)
    {
        GameValue e = gs->CreateGameValue(GameArray);
        GameArrayType& ea = e;
        ea.Add(GameValue(static_cast<float>(b.base)));
        ea.Add(GameValue(static_cast<float>(b.type)));
        ea.Add(GameValue(b.structure));
        ea.Add(GameValue(b.progress));
        ea.Add(GameValue(b.paused));
        ea.Add(GameValue(b.placing));
        list.Add(e);
    }
    return out;
}

// conquestStructures: what stands at the bases, [[base, kind, x, y], ...].
static GameValue ConquestStructuresNular(const GameState* gs)
{
    GameValue out = gs->CreateGameValue(GameArray);
    GameArrayType& list = out;
    for (const Poseidon::Conquest::StructureInfo& st : Poseidon::Conquest::GetSnapshot().structures)
    {
        GameValue e = gs->CreateGameValue(GameArray);
        GameArrayType& ea = e;
        ea.Add(GameValue(static_cast<float>(st.base)));
        ea.Add(GameValue(static_cast<float>(st.kind)));
        ea.Add(GameValue(st.x));
        ea.Add(GameValue(st.y));
        list.Add(e);
    }
    return out;
}

INIT_MODULE(ConquestView, 3)
{
    GGameState.NewFunction(GameFunction(GameString, "conquestQueue", ConquestQueueUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "conquestPlace", ConquestPlaceUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "conquestCancel", ConquestCancelUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "conquestPlaceCheck", ConquestPlaceCheckUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "conquestSoldierBuild", ConquestSoldierBuildUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "conquestLocalBuild", ConquestLocalBuildUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameAny, "conquestDetach", ConquestDetachUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameString, "conquestMerge", ConquestMergeUnary, GameArray));
    GGameState.NewNularOp(GameNular(GameScalar, "conquestFrameMs", ConquestFrameMsNular));
    GGameState.NewNularOp(GameNular(GameArray, "conquestBuilds", ConquestBuildsNular));
    GGameState.NewNularOp(GameNular(GameArray, "conquestStructures", ConquestStructuresNular));
    GGameState.NewNularOp(GameNular(GameArray, "conquestCameraState", ConquestCameraStateNular));
    GGameState.NewFunction(GameFunction(GameBool, "conquestCamera", ConquestCameraUnary, GameArray));
    GGameState.NewFunction(GameFunction(GameBool, "conquestCommanderView", ConquestCommanderViewUnary, GameBool));
    GGameState.NewFunction(GameFunction(GameBool, "conquestHeard", ConquestHeardUnary, GameString));
};
