// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Whole world imagery as a tile pyramid (the default; POSEIDON_EARTH_TILES=0 for the window atlases), in the manner of CesiumJS's
// QuadtreePrimitive: every web-mercator tile the view needs, coarse to fine, kept in one BC1 tile atlas
// on the GPU, and a small lookup table that says, per zoom level, which atlas slot holds which tile in a
// 16x16 window around the camera. The ground shader (shader3d.wgsl earth_tile_albedo) picks the zoom for
// each pixel from its ground footprint and falls back to the nearest loaded ancestor. A loaded tile only
// leaves the atlas when it is no longer wanted, so ground on screen is never dropped for a coarser
// picture while its replacement loads -- the reloads, flicker and near/far/globe seams of the window
// atlases (EarthSurfaceStream) cannot happen by construction. docs/earth-whole-world.md has the design.
#include "EarthBcCache.hpp"
#include "EarthImageryTiles.hpp"
#include "include/wgpu_renderer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <mutex>
#include <thread>
#include <tuple>
#include <vector>

namespace Poseidon
{
class EarthTileCache
{
  public:
    static bool Enabled(); // on unless POSEIDON_EARTH_TILES=0
    // The download queue (EarthImageryTiles::Want) instead of a pool per plan; on unless POSEIDON_EARTH_FETCH_QUEUE=0.
    static bool FetchQueue();
    // EARTH-MATERIAL-GROUND (round 4): the material ground is on unless WGR_EARTH_MATERIAL_GROUND=0; the photograph's
    // hue in it is WGR_EARTH_MATERIAL_TINT (0..1, default 0: pure materials). Both read on every call, so a launch A/Bs.
    // The menu's choice (providers.cfg "ground"), applied when the cache is built; the variables above override it.
    static void SetGroundChoice(const std::string& groundId);
    static bool MaterialGround();
    static float MaterialTint();
    // Whether anything draws the photograph below the globe's coarse levels: the material ground off, or tinted.
    // When not, the plan stops at PhotoFreeMaxZoom (the globe from orbit, where no land cover is resident).
    // WW-GROUND-AUTO (on unless WGR_EARTH_GROUND_AUTO=0, read on every call): with the material ground, the
    // photograph takes over by the camera's height above the ground -- none below AutoLow (50 m,
    // WGR_EARTH_GROUND_AUTO_LOW), all of it above AutoHigh (100 m, WGR_EARTH_GROUND_AUTO_HIGH), blended between.
    // Materials up close, the satellite photo from above, where it reads better and the material path costs more
    // (owner's measurement c73f0a4b: +0.4..0.9 ms from 350 m up).
    static bool GroundAuto();
    static float AutoLow();
    static float AutoHigh();
    // 0 materials only .. 1 the photograph only, by the camera's height above the ground at its last View.
    static float PhotoShare();
    static bool PhotoWanted() { return !MaterialGround() || MaterialTint() > 0.0f || GroundAuto(); }
    static constexpr int PhotoFreeMaxZoom = 5;

    // Atlas layout, shared with shader3d.wgsl (ET_* constants): 30 x 30 slots of 272 texels (a 256 tile
    // and an 8-texel border of its own edge, so the 3 mip levels sampled never reach a neighbour).
    static constexpr int AtlasSize = 8192, SlotTexels = 272, Border = 8, TileTexels = 256, SlotsPerRow = 30;
    static constexpr int Slots = SlotsPerRow * SlotsPerRow, Mips = 3;
    // Lookup table: per zoom level 0..19, one row with the window's origin tile and 16 rows of 16 entries.
    static constexpr int Levels = 20, Window = 16, LookupWidth = Window, LookupRowsPerLevel = Window + 1;
    static constexpr int MaxZoom = 19;
    // Night lights (NASA Black Marble, public domain), 128 slots at the end of the atlas; the tile pyramid has the rest.
    // The whole world at zoom 3 (8 x 8 tiles, for good: ET_NIGHT_BASE), and an 8 x 8 window of zoom 6 round the
    // camera (ET_NIGHT_FINE), addressed toroidally -- tile (x, y) lives in slot (y % 8) * 8 + x % 8 -- so a moving
    // window only replaces the tiles that left it. Which tile each fine slot holds is in the lookup's last 4 rows.
    static constexpr int NightLevel = 3, NightFineLevel = 6, NightTiles = 64;
    static constexpr int TileSlots = Slots - 2 * NightTiles, NightBase = TileSlots, NightFineBase = TileSlots + NightTiles;
    static constexpr int NightFineRow = Levels * LookupRowsPerLevel, LookupRows = NightFineRow + NightTiles / LookupWidth;

    EarthTileCache(WgrRenderer* renderer, const std::filesystem::path& cache);
    ~EarthTileCache();
    EarthTileCache(const EarthTileCache&) = delete;
    EarthTileCache& operator=(const EarthTileCache&) = delete;

    bool Ready() const { return _atlas != 0 && _lookup != 0; }
    WgrTexture Atlas() const { return _atlas; }
    WgrTexture Lookup() const { return _lookup; }

    // Main thread, every frame: where the camera is (degrees), its height over the ground (m) and the
    // angle one pixel spans (radians). The worker re-plans from it. `lead`: where the camera will be shortly
    // (EarthMotionLead); missing tiles of each level are then fetched nearest THAT point first. The plan's
    // set of tiles is still chosen from the camera, so only the order changes, never what is drawn.
    void View(double latitude, double longitude, double heightAboveGround, double pixelAngle, bool lead = false,
              double leadLatitude = 0, double leadLongitude = 0);
    // Main thread, every frame: finished tiles into the atlas (a budget per frame), and the lookup table.
    void Install();

    struct Stats
    {
        unsigned resident = 0, wanted = 0, uploadedThisFrame = 0, queued = 0;
    };
    Stats LastStats() const { return _stats; }

  private:
    using Key = std::tuple<int, int, int>; // z, x, y
    struct Op
    {
        int slot = -1;
        Key key{};
        bool evict = false;
        std::vector<uint8_t> mips[Mips]; // BC1 blocks per mip level
    };
    struct ViewState
    {
        double latitude = 0, longitude = 0, height = 1000, pixelAngle = 0.0013;
        bool lead = false;
        double leadLatitude = 0, leadLongitude = 0;
        uint64_t version = 0;
    };
    void Run();
    // The tiles a view needs, coarse first, each level nearest the lead point (else the camera) first; the set
    // (and which tiles a full atlas drops) is chosen by distance from the camera, so it never depends on the lead.
    static std::vector<Key> Plan(const ViewState& v);
    static void WindowOrigin(int level, double latitude, double longitude, int& ox, int& oy);
    // A 256-ish tile as one slot: bordered, its 3 mip levels as BC1 (EarthBc::EncodeSlot), timed.
    void EncodeSlot(const std::vector<uint8_t>& tile, int size, Op& op);
    // The slot for (z, x, y) of `source` from the BC disk cache, if its entry matches the bytes on disk.
    bool FromDisk(EarthImageryTiles& source, EarthBc::DiskCache* cache, int z, int x, int y, Op& op);
    // Takes a fetched tile out of `source`, encodes it, and stores the slot in `cache`.
    bool TakeAndEncode(EarthImageryTiles& source, EarthBc::DiskCache* cache, int z, int x, int y, Op& op);
    // The night-light tiles not yet in their slots: fetched, encoded and queued. Returns true when all are.
    bool LoadNight();
    // The zoom-6 window round (latitude, longitude): tiles not yet in their slots, fetched, encoded and queued.
    // Returns true when all are (or the provider has none).
    bool LoadNightFine(double latitude, double longitude);
    // OFP islands placed in the sea (EarthIslands): their ground image laid into the tiles they overlap, as the
    // window atlases do (feathered 100 m at the edge). Where the provider has no tile (open sea), a tile is made
    // from the island image over the sea's colour.
    struct IslandImage
    {
        std::vector<uint8_t> rgba;
        int width = 0, height = 0;
        double south = 0, west = 0, north = 0, east = 0;
        uint8_t sea[4] = {20, 40, 70, 255};
    };
    std::vector<IslandImage> _islands; // worker
    bool OverIsland(int z, int x, int y) const;
    void ApplyIslands(int z, int x, int y, std::vector<uint8_t>& rgba, int size) const;

    WgrRenderer* _renderer = nullptr;
    WgrTexture _atlas = 0, _lookup = 0;
    std::unique_ptr<EarthImageryTiles> _tiles;
    std::unique_ptr<EarthImageryTiles> _night; // worker
    bool _nightLoaded[NightTiles] = {};        // worker
    int _fineQueued[NightTiles][2];            // worker: the zoom-6 tile each fine slot was given (-1: none)
    int _fineInstalled[NightTiles][2];         // main: the zoom-6 tile each fine slot holds (-1: none)

    // worker side
    std::thread _thread;
    std::atomic<bool> _stop{false};
    std::mutex _mutex;
    std::condition_variable _wake;
    ViewState _view;              // guarded by _mutex
    bool _landed = false;         // guarded by _mutex: the download queue has a tile (wakes Run)
    std::deque<Op> _ops;          // guarded by _mutex: evictions and uploads, in order
    std::map<Key, int> _slotOf;   // worker: what each slot holds (planned, maybe not uploaded yet)
    std::vector<Key> _slotKey;    // worker
    std::vector<uint64_t> _slotUse;
    uint64_t _useClock = 0;
    // BC1 slots on disk (EarthBcCache.hpp), one per provider; null when off. Worker.
    std::unique_ptr<EarthBc::DiskCache> _bc, _nightBc;
    std::set<Key> _bcAbsent; // worker: pyramid keys with no entry (skips the stat on every re-plan)
    // worker counters, for the log: EncodeSlot time and slots, BC cache hits and stores
    std::atomic<uint64_t> _encodeMicros{0};
    std::atomic<unsigned> _encoded{0}, _bcHits{0}, _bcStores{0};
    std::atomic<uint64_t> _planDone{0}; // the last view version whose plan was fully queued (worker -> main)

    // main side
    std::map<Key, int> _installed; // uploaded into the atlas
    std::chrono::steady_clock::time_point _firstView{};
    bool _loadLogged = false;
    // POSEIDON_EARTH_TILE_PROBE=<tag>: how long after the camera passes over a point its sharpest tile arrives
    struct Probe
    {
        double latitude, longitude;
        int level;
        std::chrono::steady_clock::time_point at;
    };
    std::map<Key, std::chrono::steady_clock::time_point> _installedAt;
    std::vector<Probe> _probes;
    std::map<int, std::vector<double>> _probeDelays; // by level
    std::string _probeTag;
    uint64_t _probeArrivals = 0;                       // the pool's downloads when the tag began
    std::chrono::steady_clock::time_point _probeBegan{};
    std::chrono::steady_clock::time_point _probeLast{}, _probeLog{};
    double _probeAt[2] = {1000, 1000};
    void ProbeView(double latitude, double longitude, double height, double pixelAngle);
    void ProbeInstall();
    void ProbeReport(bool final);

    double _lastLatitude = 0, _lastLongitude = 0;
    bool _lookupDirty = true;
    int _origins[Levels][2] = {};
    Stats _stats;
};
} // namespace Poseidon
