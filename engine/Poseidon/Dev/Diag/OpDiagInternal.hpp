#pragma once

#include <Poseidon/Dev/Diag/OpDiag.hpp>

// Open Poseidon: Open Malprave feature reads that compile to a neutral value until the feature is brought across
#if OPDIAG_MALPRAVE_MONSTERS
#define OPDIAG_UNDEAD_CHASER(m) ((m)->Type()->_undeadChase)
#else
#define OPDIAG_UNDEAD_CHASER(m) false
#endif
#if OPDIAG_TRIGGER_HEIGHT
#define OPDIAG_TRIGGER_HEIGHT_OF(d) ((d)->GetHeight())
#else
#define OPDIAG_TRIGGER_HEIGHT_OF(d) 0.0
#endif

// OpDiag internals shared by OpDiag.cpp (core), OpDiag2.cpp (round 2 hooks and pollers) and the harness files.
// Compiled only with POSEIDON_DIAG=1.

#include <Poseidon/Dev/Diag/OpDiag.hpp>

#if POSEIDON_DIAG

#include <deque>
#include <string>
#include <vector>

namespace Poseidon::Dev::OpDiag::Internal
{
// ---- OpDiag.cpp -------------------------------------------------------------------------------------
double RealTimeNow();    //!< real seconds since the diag log started
double MissionTimeNow(); //!< mission time (s)
long long FrameNo();
void Num(std::string& out, double v, const char* fmt = "%.6g"); //!< JSON number (null when not finite)
void Vec(std::string& out, Vector3Par v);                       //!< [x, z, height] like getPos
std::string DirOut();                                           //!< --diag folder
std::vector<Object*> Watched();
//! overlay item: kind 0 line, 1 cross, 2 text
void AddDraw(int kind, Vector3Par a, Vector3Par b, float size, uint32_t rgba, float ttl, const char* text);

// ---- OpDiag2.cpp ------------------------------------------------------------------------------------
void InitRound2();
void ShutdownRound2();
void Tick2(double realNow);     //!< every frame (end of World::Simulate)
std::string TakeLoads();        //!< this frame's file loads as a JSON array; clears the list
void OnDeath2(EntityAI* victim); //!< start following the corpse
bool Corpse(const Object* obj); //!< a corpse still followed (its moves are logged)
float FixedDt();                //!< --diag-fixed-dt (0 = off)
//! last drawn frame and LOD of a watched object; false when not drawn since it was watched
bool LastDrawn(const Object* obj, long long& frame, int& lod);
//! view distance sweep (diag_vdsweep); results come as "vdsweep" events and from VdSweepResult()
bool StartVdSweep(float from, float to, float step, float hold, std::string& err);
std::string VdSweepResult();
//! seconds of stillness before a "stuck" event (diag_stuck)
void SetStuckSeconds(float sec);
//! (diag_pathstats) every AI unit's progress to where it was sent: a JSON object (OpDiag2.cpp)
std::string PathStats(int worst);
//! each frame's numbers for a running view distance sweep
void VdFrame(float ms, int draws, int landDraws);

// ---- OpDiag7.cpp ------------------------------------------------------------------------------------
void TickTrails(double realNow); //!< trail samples + "trail" events of watched men (every 0.25 s mission time)
const std::deque<Vector3>* TrailOf(const Object* obj); //!< last 10 s of a watched man, or nullptr

//! (26 Nov 2026) the live skeleton (OpDiagSkeleton.cpp, diag_skeleton_live): one bone, parent joint a -> joint b
//! (world), its bend at the parent joint and twist against the parent in degrees
struct SkelSeg
{
    Vector3 a, b;
    float bend = 0, twist = 0;
    float detach = 0;   //!< metres the joint's seam has opened (0 = closed)
    float bindBend = 0; //!< the bend in the bind pose (a fold only counts when the bind pose was not folded)
    bool hasBend = false, hasTwist = false;
    std::string bone;
};
bool LiveSkeletonOn();
bool LiveSkeletonLabels();
void LiveSkeleton(Man* m, std::vector<SkelSeg>& out);
void ForEachXray(void (*fn)(Object* obj, bool wire, void* ctx), void* ctx); //!< objects hidden by diag_xray
//! OpDiag9: hide objects whose footprint comes within radius of segment a-b (owner 0 diag_xray, 1 auto, 2 camera);
//! keep = an object never hidden; names (optional) collects a JSON list; returns how many were added
int XrayAddSegment(Vector3Par a, Vector3Par b, float radius, bool wire, int owner, const Object* keep, std::string* names);
void XrayClearOwner(int owner);
void XraySetAuto(bool on, float radius, bool wire);
// ---- OpDiag9.cpp ------------------------------------------------------------------------------------
void Tick9(double realNow); //!< diag_camera follow
//! (20 Nov 2026) a damaging hit, for diag_camera's hit readout (claw / overhead views): who hit whom, the zones line,
//! hit points taken (undead pool, or the damage share), whether it died
void NoteHit(const Object* by, const Object* target, const char* ammo, const char* zones, float lost, bool dead);
//! the camera's readout line (empty when none): move, hit window, the last hit (OpDiagOverlay draws it)
std::string CameraHud();

// ---- OpDiagRewind.cpp (24 Nov 2026, research list item 4) -----------------------------------------
struct RewindUnit
{
    std::string name, move, state; //!< state: a monster brain's state + focus, else ""
    Vector3 pos, dir, chase;       //!< chase: where a chasing man heads (hasChase)
    bool hasChase = false;
    float dmg = 0;
    std::vector<Vector3> bones; //!< watched men: stick-figure line ends, in pairs
};
struct RewindSnap
{
    double t = 0; //!< mission time
    std::vector<RewindUnit> units;
};
//! the moment shown (nullptr when not scrubbing); trail of a unit over [t0, t1]
const RewindSnap* RewindShown();
void RewindTrail(const std::string& name, double t0, double t1, std::vector<Vector3>& out);
} // namespace Poseidon::Dev::OpDiag::Internal

#endif // POSEIDON_DIAG
