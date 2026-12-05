// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
#pragma once
// EARTH-FACADES (WGR_EARTH_FACADES=1, default off): SmartImposter PR 12's facade kit (src/city.rs `volume`: curtain
// walls with fins and floor bands, glass ribbons between spandrels, punched windows in their reveals with small
// balconies, set-back balcony towers, open parking decks, shop fronts under a canopy, parapets and roof plant) built
// on the REAL Overture / OSM outlines of EarthBuildingStream instead of its fixed archetypes. The kind of facade
// comes from the building's OSM tag, height and levels.
//
// Near the camera a building is drawn as its facade version, further away as today's extrusion. Buildings are
// grouped in chunks of ChunkMetres; a chunk switches to its facades inside NearMetres of the camera and back past
// NearMetres + HysteresisMetres, so a chunk on the boundary never flickers. Facades are built (on the stream's
// worker) only for buildings within BuildMetres of the camera at the request: the camera can move well inside the
// 3 x 3 cell window before the next request rebuilds it. The main thread uploads the chunks a few at a time
// (on the render thread, EarthQueued: no producer-window wait) and keeps drawing the old set until the new one is complete.
#include "EarthBuildingStream.hpp"
#include "EarthQueuedMesh.hpp"

#include <array>
#include <chrono>
#include <functional>
#include <future>
#include <memory>
#include <string>
#include <vector>

namespace Poseidon
{
namespace EarthFacades
{
bool Enabled(); // WGR_EARTH_FACADES=1 (read once)
bool SiBuildings(); // WGR_EARTH_SI_BUILDINGS (read every frame: a launch A/Bs it by triSetEnv); the buildings' shading and the towers' crowns
float NearMetres(); // WGR_EARTH_FACADES_NEAR, default 1000 (1500 cost +1.1-1.8 ms GPU), read every frame (triSetEnv ...=0: the extrusions only)
constexpr float HysteresisMetres = 300.0f;
constexpr float BuildMetres = 3600.0f;
constexpr float ChunkMetres = 500.0f;
constexpr size_t MaxKitTriangles = 4000000;
constexpr double UploadBudgetMs = 1.0;
constexpr size_t MeshIndices = 3 * 3000;
constexpr size_t MeshesPerFrame = 8; // queued for the render thread a frame

struct P2
{
    double x, z;
};

// One building's facade version (counter-clockwise outline in x / z, as EarthBuildingStream's Triangulate leaves
// it), appended to mesh.kitVertices / kitIndices: its walls from `bottom` (under the ground) to `wallTop`, storeys
// counted from `ground`, and on a flat roof (`flat`) a parapet and roof plant at `wallTop`. Its roof itself is the
// extrusion's (EarthBuildingStream copies those triangles). `wallTone`: the building's Palette wall colour.
void Build(EarthBuildingStream::Mesh& mesh, const std::vector<P2>& outline, float bottom, float ground, float wallTop,
           bool flat, const std::string& building, double levels, uint64_t variant, int wallTone);

// Group the buildings into chunks and split each chunk's extrusion and facade version by material (worker).
void SplitChunks(EarthBuildingStream::Mesh& mesh, uint32_t textured);

// The main thread's side: chunk meshes, uploaded a few a frame, and which version each chunk draws.
class Chunks
{
  public:
    Chunks(EngineWgpu& engine, WgrRenderer* renderer) : _engine(engine), _renderer(renderer) {}
    ~Chunks();
    Chunks(const Chunks&) = delete;
    Chunks& operator=(const Chunks&) = delete;
    // A new building set (already split, SplitChunks): uploaded over the next frames, then it replaces the live one.
    void Take(std::unique_ptr<EarthBuildingStream::Mesh> mesh);
    // The same for a set not split yet, or split for other textures (the first arrives before the house textures are
    // tried): split on a thread of its own, never on the main thread, then taken.
    void TakeUnsplit(std::unique_ptr<EarthBuildingStream::Mesh> mesh, uint32_t textured);
    // Every frame: uploads within the budget, and the near / far choice per chunk (camera x, z in the mesh's frame).
    void Update(float cameraX, float cameraZ);
    // The live set's draws: submit(mesh, index count, material).
    void Draw(const std::function<void(WgrMesh, uint32_t, uint32_t)>& submit) const;
    void Clear();
    bool Live() const { return !_live.empty(); }
    // the window-cell texture of a FacadeWindows material (made on first use)
    WgrTexture WindowTexture(uint32_t material);
    bool Busy() const { return _source != nullptr; }
    bool Splitting() const { return _splitting.valid(); }
    uint64_t Revision() const { return _liveRevision; }

  private:
    struct Gpu
    {
        bool kit = false, nearNow = false;
        int cx = 0, cz = 0; // the chunk's cell (EARTH-FLICKER: its near / far state carries over a set swap)
        float x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        // per material its meshes and index counts: a part is cut into meshes of at most MeshIndices indices, so
        // one upload never takes long (a dense chunk's facades are several hundred thousand triangles)
        std::array<std::vector<std::pair<WgrMesh, uint32_t>>, EarthBuildingStream::MaterialCount> base, facade;
    };
    // `now`: free the meshes at once (inside the producer window); else on the render thread at its next drain
    void Destroy(std::vector<Gpu>& set, bool now = false);
    EngineWgpu& _engine;
    WgrRenderer* _renderer;
    // the pending set's meshes, made on the render thread (EarthQueued): chunk, material, facade version, mesh; and
    // meshes of sets replaced before they were complete, freed once made
    struct Queued
    {
        size_t chunk;
        uint32_t material;
        bool facade;
        std::shared_ptr<EarthQueued::Mesh> mesh;
    };
    std::vector<Queued> _queued;
    std::vector<std::shared_ptr<EarthQueued::Mesh>> _orphans;
    std::array<WgrTexture, EarthBuildingStream::FacadeWindowMaterials> _windows{};
    std::vector<Gpu> _live, _pending;
    uint64_t _liveRevision = 0, _pendingRevision = 0;
    std::unique_ptr<EarthBuildingStream::Mesh> _source;
    std::future<std::unique_ptr<EarthBuildingStream::Mesh>> _splitting;
    size_t _cursor = 0; // pending upload position: chunk * 2 * MaterialCount + part
    size_t _offset = 0; // ... and the next index of that part
    // statistics for the log
    int _uploadFrames = 0;
    double _uploadMaxMs = 0, _uploadMs = 0;
    std::chrono::steady_clock::time_point _uploadStart{}, _statsAt{};
    size_t _drawsLast = 0, _nearLast = 0;
};
} // namespace EarthFacades
} // namespace Poseidon
