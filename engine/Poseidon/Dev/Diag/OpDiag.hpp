#pragma once

// OpDiag - the diagnostics layer from Malprave / Open Malprave (Dec's GPL fork of the same Poseidon
// source, engine/Poseidon/Dev/Diag/MwDiag*; DIAG-001 2026-10-03, re-imported from open-malprave
// 86b60ef1f on 2026-11-30, DIAG-MP-01..06). Compiled only with POSEIDON_DIAG=1 (CMake option
// POSEIDON_ENABLE_DIAG, on in every non-Release build); every hook in the engine sits in an
// `#if POSEIDON_DIAG` block and costs a bool test when --diag is not given.
//
// Turned on at run time with --diag <folder> (also --diag-seed <n>, --diag-fixed-dt <s>, --diag-stuck-sec <s>):
//   <folder>/events.jsonl  one JSON object per line: boot, addon, script, shot, impact, shot_end,
//                          hit, melee, death, move, sound, frame_slow, perf, mark (see OpDiag.cpp)
//   <folder>/summary.json  written at exit: counts per event type, frame time stats
// --diag-cats a,b,c     limit the event types (default: all but "moveall")
// --diag-draw           draw shot paths, impacts, melee sweeps and watched-unit labels in 3D
//                       (ImGui background layer, so screenshots show them)
// --diag-slow-ms <ms>   frame time that counts as a slow frame (default 40)
// --diag-keep-going     in test mode, log script errors instead of aborting the mission
//
// Harness commands (diag_*): see OpDiagHarness.cpp.

#if POSEIDON_DIAG

#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace Poseidon
{
class Object;
class EntityAI;
class Shot;
class AmmoType;
class Man;
class Skeleton;
class LODShape;
class AIGroup;
} // namespace Poseidon

namespace Poseidon::Dev
{
class HarnessServer;

namespace OpDiag
{

// ---- lifetime ---------------------------------------------------------------------------------
//! from GameApplication once AppConfig is parsed; does nothing without --diag
void Init();
//! the writer alone (Init reads AppConfig and calls this; the unit tests call it directly).
//! false when the folder cannot be written.
bool Start(const std::string& dir, const std::string& cats = std::string(), bool draw = false, bool keepGoing = false,
           float slowMs = 40.0f);
//! writes summary.json and closes events.jsonl; safe to call twice
void Shutdown();
//! --diag given
bool Enabled();
//! event type enabled (--diag-cats); false when diag is off
bool On(const char* cat);
bool DrawEnabled();
void SetDraw(bool on);
bool KeepGoingOnScriptError();

// ---- event writer -----------------------------------------------------------------------------
//! One JSON line. Usage: { Ev e("hit"); e.Str("ammo", name); e.Num("delta", d); }  (written in ~Ev)
class Ev
{
  public:
    explicit Ev(const char* type);
    ~Ev();
    Ev& Str(const char* key, const char* value);
    Ev& Num(const char* key, double value);
    Ev& Int(const char* key, long long value);
    Ev& Bool(const char* key, bool value);
    Ev& Vec(const char* key, Vector3Par v);
    Ev& Obj(const char* key, const Object* obj); //!< {"name","cls","pos"} or null
    Ev& Raw(const char* key, const char* json);   //!< already-valid JSON value
    std::string& Buffer() { return _buf; }

  private:
    void Key(const char* key);
    std::string _buf;
    bool _active;
};

void AppendJsonString(std::string& out, const char* s);

// ---- (24 Nov 2026, debug idea 7) the engine-side event log (OpDiagEvents.cpp): every unit's script events as "eh"
//! a wanted EntityEvent (diag_events on, its kind chosen)
bool EntityEventsWanted(int event);
//! one event: the unit, its name, its arguments as script text
void LogEntityEvent(const Object* who, const char* name, const char* args);
//! diag_events: on/off and the kinds ("" all but AnimChanged, "all", or "Fired,Hit,...")
void SetEntityEvents(bool on, const char* kinds);
//! an EntityEvent's name ("Fired", "Hit", ...)
const char* EntityEventName(int event);
//! (debug idea 10) the mission overlay: triggers and waypoints (OpDiagOverlay.cpp) - diag_mission {on}
void SetMissionOverlay(bool on);
//! (debug ideas 12 / 17, OpDiagScriptProf.cpp) one run of an SQS script (Script::SimulateBody); the particles' step
//! the profiler is wanted: --diag, or armed by a first ScriptProfile() call (cheap; asked per SQS run)
bool ScriptProfilerOn();
void OnScriptRun(const char* name, int lines, int waits, double us, bool capped);
void OnCloudletsSimulated(int n, double us);
struct ScriptStat
{
    std::string name, flag; //!< flag "BUSY" (mostly stopped at the line cap) / "SLOW" (> 1 ms a second) / ""
    long long runs = 0;
    double linesPerS = 0, msPerS = 0, maxMs = 0, cappedFrac = 0, waitsPerS = 0;
};
void ScriptProfile(std::vector<ScriptStat>& out, double& windowS, bool reset);
void CloudletCost(int& n, double& msLast, double& msAvg);
void RegisterHarnessScriptProfile(HarnessServer& hs); //!< diag_script_profile, called by RegisterHarness
//! (debug idea 8) hit-zone overlay for watched units (OpDiagHitZones.cpp) - diag_hitzones {on}
void SetHitZoneOverlay(bool on);
//! (research item 3) diag_trace {on}: a "frame" event every frame with its CPU phases (perfetto_trace.py)
void SetFrameTrace(bool on);
//! (research item 4) the rewind recorder: every unit's state a few times a second, scrubbed in the dev panel
//! (OpDiagRewind.cpp); diag_rewind {on, seconds, at}
void RewindRecord();                      //!< every frame (OnFrameEnd)
void RewindPanel();                       //!< the dev panel's "Rewind" tab (ImGui)
void RegisterHarnessRewind(HarnessServer& hs);
//! (debug idea 9) faces coloured by their damage material class (EntityAI::GetMaterial) - diag_dmgmat {on}
bool DamageMaterialView();
void SetDamageMaterialView(bool on);
std::string ObjName(const Object* obj); //!< variable name, else debug name, else shape name

// ---- hooks (each is a no-op when diag or its event type is off) --------------------------------
//! errorLevel: GetMaxError() when the boot failed (2 = EMError); the event and the log line add the
//! problems recorded since start (addon classes not activated, script errors, sounds not opened)
void OnBoot(bool ok, const char* mission, int errorLevel);
void OnAddonMissing(const char* entry, const char* owner);
void OnScriptError(const char* position, const char* error);
void OnSoundMissing(const char* what, const char* name);
void OnDeath(EntityAI* victim, EntityAI* killer);
void OnMove(Man* man, const char* prevMove, const char* newMove);
void OnMoveTick(Man* man, int primaryMoveId); //!< Open Poseidon: every AdvanceMoveQueue tick; a change -> OnMove
//! a projectile simulation step (bullets, shells, missiles): records its path
void OnShotStep(Shot* shot);
//! Landscape::ExplosionDammage: a projectile (or explosion) hit something or the ground
void OnImpact(EntityAI* owner, Shot* shot, Object* directHit, Vector3Par pos, Vector3Par dir, const AmmoType* ammo);
//! a projectile ran out of time / was removed without an impact
void OnShotEnd(Shot* shot, const char* reason);
//! melee: one sweep and its outcome (Melee.cpp)
void OnMeleeSweep(Man* attacker, const AmmoType* ammo, Vector3Par beg, Vector3Par end, float radius, int candidates,
                  int hits);
void OnMeleeHit(Man* attacker, Object* target, const AmmoType* ammo, Vector3Par pos, bool coFPoints);
void OnMeleeNearMiss(Man* attacker, Object* target, const char* why);
//! end of World::Simulate: frame timing and counters
void OnFrameEnd(float totalMs, const float* phaseMs, int phaseCount, int drawCalls, int landDrawCalls, int smallCulled,
                float viewDistance);
void Mark(const char* text);

// ---- round 2 (OpDiag2.patch) --------------------------------------------------------------------
//! SoundScene::Open: every wave the engine opens ("sound_play"; rate-limited per file name)
void OnSoundOpen(const char* file, bool is3D, bool ok);
//! AnimationRT::Load: an RTM was read (or was missing: found = false, the engine plays an identity pose)
void OnAnimLoad(const char* file, bool found, int phases, int bones, Vector3Par step);
//! a motion type's skeleton was bound to a model: bones with no named selection in LOD 0 stay frozen
void OnSkeletonPrepare(const Skeleton* skel, const LODShape* shape);
//! a file load inside the frame (shape, texture, anim, sound); listed in the next "frame_slow" event
void NoteLoad(const char* kind, const char* name, double ms);
//! Scene: an object was drawn with this LOD this frame (recorded for watched objects only)
void OnObjectDrawn(const Object* obj, int lod);
//! (27 Nov 2026) diag_missing: an object the software occlusion hid this frame; the end-of-frame check of static
//! objects within 40 m well inside the view that were not drawn ("missing" events); on/off and its counts
void OnObjectOccluded(const Object* obj);
void OnObjectListed(const Object* obj, int lod, const char* whyInvisible, float distance2);
//! diag_motion: every watched unit's drawn place each frame ("motion" events)
void SetMotionLog(bool on);
void CheckMissingDrawn();
void SetMissingCheck(bool on);
//! diag_missing is running (--diag and switched on): the scene's per-object listing hook asks this first
bool MissingCheckOn();
void MissingStats(int& frames, int& checked, int& missing, int& occluded);
//! AICenter::UpdateGroup: one group's Think() took this long
void OnGroupThink(const AIGroup* grp, double ms);
//! last think of a group (mission s) and its average think cost (ms); false when never seen
bool GroupThinkInfo(const AIGroup* grp, double& lastThinkT, double& avgMs, int& thinks);
//! --diag-seed: called once the mission has booted
void OnMissionStarted();

//! damage bracket: snapshot in the constructor, "hit" event in the destructor (outermost scope only)
class DamageScope
{
  public:
    DamageScope(Object* target, EntityAI* owner, const char* ammo, Vector3Par worldPos, float val, float valRange);
    ~DamageScope();

  private:
    struct Impl;
    Impl* _impl;
};

// ---- watched units ------------------------------------------------------------------------------
bool Watching(const Object* obj);
void Watch(Object* obj, bool on);

// ---- time control -------------------------------------------------------------------------------
//! World::Simulate: 0 while paused, a fixed step while stepping, else deltaT unchanged
void Pause();
void Resume();
void Step(int ticks); //!< N fixed simulation ticks, one per frame, then paused
bool Paused();
bool BeginStepTick();          //!< World::Simulate: true lets one fixed tick through the pause
void EndStepTick(bool stepped); //!< ...and re-engages it

// ---- 3D overlay ---------------------------------------------------------------------------------
void DrawLine(Vector3Par a, Vector3Par b, uint32_t rgba, float ttlSec);
void DrawCross(Vector3Par p, float size, uint32_t rgba, float ttlSec);
void DrawLabel(Vector3Par p, const char* text, uint32_t rgba, float ttlSec);
//! DebugOverlay::Render, before ImGui::Render: projects and draws everything alive
void RenderOverlay();

// ---- harness --------------------------------------------------------------------------------------
void RegisterHarness(HarnessServer& hs);
void RegisterHarness2(HarnessServer& hs); //!< round 2 commands (OpDiagHarness2.cpp), called by RegisterHarness
void RegisterHarness7(HarnessServer& hs); //!< OpDiag7 commands (OpDiag7.cpp: diag_xray), called by RegisterHarness
void RegisterHarness9(HarnessServer& hs); //!< OpDiag9 commands (OpDiag9.cpp: diag_camera, diag_melee, diag_explode)
void RegisterHarnessSkeleton(HarnessServer& hs); //!< diag_skeleton_live (OpDiagSkeleton.cpp, 26 Nov 2026)
//! OpDiag7: the object is hidden by diag_xray (SceneDraw skips it; it still collides and paths)
bool XrayHidden(const Object* obj);
//! diag_xray {ground:false}: the terrain is not drawn (Landscape::Draw)
bool XrayHidesGround();

} // namespace OpDiag
} // namespace Poseidon::Dev

#endif // POSEIDON_DIAG
