// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
#pragma once
// EARTH-HORIZON-TREES (WGR_EARTH_HORIZON_TREES=1, default off): trees out towards the horizon beyond the near patch,
// after SmartImposter's tree tiles (src/globe/forest.rs, main): a quadtree of tree tiles, the finest (FineZoom) near
// the camera and coarser ones further out (a tile is used while it is more than Split of its edges away), every
// level the same candidates per tile, so a tile k levels coarser keeps 1 / 4^k of the trees at their true size;
// trees wherever ESA WorldCover says tree cover. Inside a tile the trees thin on smoothly with distance (each keeps
// itself while its rank is under the density its distance asks for), so the density meets the next level's at
// every tile edge: no density squares from the air. The canopy of the trees left out is the imagery under them,
// which is the forest's pixel average already (SmartImposter's terrain shader has to paint it; ours photographs it).
//
// Drawn in the Earth batch path (EngineWgpu::SubmitEarthHorizon, as the globe: the imagery atlas) as low crowns of
// 8 triangles (an impostor or card would need alpha the path does not have). A crown's colour is the satellite
// imagery's under it (CrownColour: the canopy's own, dark, averaged over ~3 x 30 m, from a mosaic the worker reads
// for the whole set), one texel per tree in a colour texture the crowns' UVs point into -- the shader's per-pixel
// tile lookup cost 2x the GPU frame in the Harz; this is one texel fetch. Its normal is bent to the sky, so it
// lights like the ground it stands on (and the Earth surface shader's snow applies to it as to the ground).
// Built on a worker; its meshes and colour texture are made on the render thread (EarthQueued), a few a frame, and
// the set replaces the live one when all are made.
#include "EarthBuildingStream.hpp"
#include "EarthImageryTiles.hpp"
#include "EarthQueuedMesh.hpp"
#include "EarthTerrainStream.hpp"
#include "include/wgpu_renderer.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace Poseidon
{
class EarthHorizonTrees
{
  public:
    static bool Enabled(); // WGR_EARTH_HORIZON_TREES=1 (read once)
    static constexpr int FineZoom = 16;          // ~380 m tiles at 52 degrees (SmartImposter's level 15, ~305 m)
    static constexpr int CoarseZoom = 9;         // ~48 km (its level 8, ~39 km)
    static constexpr double NearMetres = 3000.0; // every candidate of the finest tiles out to here
    static constexpr double Split = 3.0;         // further out a tile splits while it is nearer than this many edges
    static constexpr double RangeMetres = 30000.0;
    static constexpr int Candidates = 20;        // a tile's candidates are Candidates^2, on every level
    static constexpr size_t MaxTrees = 150000;
    static constexpr size_t TreesPerMesh = 3000;
    static constexpr size_t MeshesPerFrame = 6; // queued for the render thread a frame
    static constexpr uint32_t ColourWidth = 512; // the colour texture: one texel per tree, row by row
    static constexpr uint32_t ColourHeight = uint32_t((MaxTrees + ColourWidth - 1) / ColourWidth);
    static constexpr double ColourMetres = 30.0; // the imagery mosaic's ground resolution
    // A crown's colour (sRGB) from the imagery around its place: the canopy, a little darker than the photographed
    // ground (its shadowed sides); a dark forest green where the imagery is missing. One function, so a variant
    // (snow-laden crowns) can take it over.
    static std::array<uint8_t, 4> CrownColour(const EarthImageryTiles::Mosaic* imagery, double latitude, double longitude);

    EarthHorizonTrees(EngineWgpu& engine, WgrRenderer* renderer);
    ~EarthHorizonTrees();
    EarthHorizonTrees(const EarthHorizonTrees&) = delete;
    EarthHorizonTrees& operator=(const EarthHorizonTrees&) = delete;
    // Main thread, every frame the Earth ground is drawn: asks for a new set when the camera has moved enough or the
    // ground changed, uploads within the budget, swaps a complete set in.
    void Update(const EarthTerrainStream::Patch& patch, float cameraX, float cameraY, float cameraZ);
    // Each crown's UVs are its texel of `colours` (sampled nearest, clamped).
    void Draw(const std::function<void(WgrMesh, uint32_t, WgrTexture colours)>& submit) const;
    void Clear();
    bool Busy() const { return _pending != nullptr; }
    uint64_t Revision() const { return _liveRevision; }

  private:
    struct Set
    {
        uint64_t revision = 0;
        std::vector<std::vector<WgrMeshVertex>> vertices;
        std::vector<std::vector<uint32_t>> indices;
        std::vector<uint8_t> colours; // ColourWidth x ColourHeight RGBA
        size_t tiles = 0, trees = 0, candidates = 0, unknown = 0;
        double ms = 0, coverMs = 0, imageryMs = 0;
        unsigned imageryTiles = 0, imageryFailures = 0;
        float cameraX = 0, cameraZ = 0, cameraY = 0;
    };
    struct Job
    {
        EarthBuildingStream::Ground ground;
        float x0 = 0, z0 = 0, x1 = 0, z1 = 0; // the near patch: its own trees stand there
        float cameraX = 0, cameraY = 0, cameraZ = 0;
    };
    static std::unique_ptr<Set> Build(const Job& job, EarthImageryTiles* imagery, const FetchSignals& signals);
    void Run();
    void DestroyLive();

    EngineWgpu& _engine;
    WgrRenderer* _renderer;
    std::thread _worker;
    std::unique_ptr<EarthImageryTiles> _imagery; // worker thread
    std::atomic<bool> _stopping{false};
    std::mutex _mutex;
    std::condition_variable _wake;
    bool _stop = false, _jobWaiting = false, _working = false;
    Job _job;
    std::unique_ptr<Set> _built;
    // main thread
    std::unique_ptr<Set> _pending;
    std::vector<std::pair<WgrMesh, uint32_t>> _live;
    // the set being uploaded (made on the render thread, EarthQueued), and meshes of sets replaced before they were
    // complete: freed once made
    std::vector<std::shared_ptr<EarthQueued::Mesh>> _queued, _orphans;
    std::shared_ptr<EarthQueued::Texture> _queuedColours;
    std::vector<std::shared_ptr<EarthQueued::Texture>> _orphanColours;
    WgrTexture _liveColours = 0;
    uint64_t _liveRevision = 0;
    size_t _cursor = 0;
    float _askedX = 0, _askedY = -1e9f, _askedZ = 0;
    uint64_t _askedGeneration = 0, _askedRevision = 0;
    bool _asked = false, _retry = false;
    std::chrono::steady_clock::time_point _retryAt{}, _uploadStart{};
    double _uploadMaxMs = 0, _uploadMs = 0;
    int _uploadFrames = 0;
};
} // namespace Poseidon
