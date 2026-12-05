#pragma once
#include <chrono>
#include <memory>
#include <mutex>

#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Graphics/Core/ITerrainRenderer.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/World/Terrain/TerrainCdlod.hpp>
#include <Poseidon/World/Terrain/TerrainSurfaceCatalog.hpp>

#include <wgpu_renderer.hpp>
#include "TerrainPuddles.hpp"
#include "TerrainWgpuTidewaterGround.hpp"
#include "EarthTerrainStream.hpp"
#include "EarthBuildingStream.hpp"
#include "EarthFacades.hpp"
#include "EarthHorizonTrees.hpp"
#include "EarthSurfaceStream.hpp"
#include "EarthFeatureStream.hpp"
#include "EarthPhoto3D.hpp"
#include "EarthWorldgen.hpp"
#include "EarthMotionLead.hpp"

#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <future>
#include <string>
#include <Poseidon/IO/Streams/QBStream.hpp>

namespace Poseidon { class LODShapeWithShadow; class AsyncModelPreload; } // forward, in its own namespace: a global one clashes with `using ::Poseidon::LODShapeWithShadow`

namespace Poseidon
{
class EngineWgpu;
class Landscape;
class Camera;
class TextureWgpu;

// The grass geography word and clutter atlas geometry, shared by the two bakes
// that write it (the Arma-generation LCA mask bake in TerrainWgpu.cpp and the
// Enfusion surface bake in TerrainWgpuEnfusionClutter.cpp). The full bit layout
// is documented at the top of TerrainWgpu.cpp; it is mirrored by GEO_* in
// grass/grass.wgsl, so all three change together.
namespace GrassGeo
{
constexpr uint32_t TextureCell = 0x80000000u;
constexpr uint32_t AuthoredCell = 0x00008000u;
constexpr uint32_t CoverageShift = 16u;
constexpr uint32_t CoverageMask = 0x007f0000u;
constexpr uint32_t SurfaceShift = 23u;
constexpr uint32_t SurfaceMask = 0x0f800000u;
constexpr uint32_t RunCountShift = 28u;
constexpr uint32_t RunCountMask = 0x70000000u;
constexpr uint32_t AtlasLayers = 32;
// RFG-115: the count field is 3 bits, so a run holds at most 7. This was 8, and an
// 8-plant run packed as (8 << 28) & RunCountMask == 0 -- which the shader reads as
// "no run of its own" and answers with the GLOBAL mix (layers 0..8). Everon's two
// conifer floors are 8-plant surfaces: they grew Grass_03's meadow cards instead of
// needles, ferns and bilberry, and the forest floor looked like a sunlit meadow.
constexpr uint32_t AtlasMaxRun = 7;
static_assert(AtlasMaxRun <= (RunCountMask >> RunCountShift), "a run must fit the count field");
constexpr int AtlasSize = 512;
constexpr uint32_t BakedMask = TextureCell | AuthoredCell | CoverageMask | SurfaceMask | RunCountMask;
} // namespace GrassGeo

// Draws the terrain via wgpu: uploads the heightmap once per map, builds a CDLOD
// quadtree, and each frame emits the selected grid nodes as GPU instances.
class TerrainWgpu : public ITerrainRenderer
{
  public:
    TerrainWgpu(EngineWgpu& engine, WgrRenderer* renderer);
    ~TerrainWgpu() override;
    bool IsEarthStreaming() const { return bool(_earthStream); }

    void DrawTerrain(Scene& scene, int xBeg, int zBeg, int xEnd, int zEnd) override;
    bool GetDrawCoverage(TerrainDrawCoverage& out) const override;
    int GrassSurfaceCount() const;
    // True only for the source receipt emitted after this real heightmap upload.
    bool RainWaterSourceMatches(const WgrRainWaterSourceKey& key) const;
    // GRS-E: upload the game's photographed grass tuft for the mid LOD.
    // `worldKey` identifies what the atlas content is derived from; the upload is
    // skipped while it is unchanged, and repeated when it is not. See the call
    // site in UploadGeography for why this is a key and not a bool.
    void UploadGrassTuft(const std::string& worldKey);
    // GRS-F: upload eight opaque photo layers for the near blade geometry.
    void UploadGrassBladeAtlas(const std::string& worldKey);
    // RFG-089: the same eight layers cut from a natively loaded Reforger world's OWN blade
    // atlas -- the `PlantMat` of its commonest grass surface -- so the near ring draws
    // Enfusion's blades rather than the stock meadow photos. Returns false (and uploads
    // nothing) on any world that is not Enfusion, so the stock atlas still applies there.
    bool UploadEnfusionBladeAtlas(const Landscape& land);
    // RFG-090: true while the near ring's blade atlas is the world's own PlantMat, which
    // is when the near ring must draw blades rather than clutter cards.
    bool GrassNearBladesFromEnfusion() const { return _grassBladeAtlasWorld.rfind("enfusion:", 0) == 0; }
    // RFG-090: the PlantMat's authored `Height` (m) behind that atlas, 0 when none.
    float GrassEnfusionBladeHeight() const { return GrassNearBladesFromEnfusion() ? _enfusionBladeHeight : 0.0f; }
    // RFG-091: the ground colour the native blades lean towards, and by how much (0 = none).
    float GrassEnfusionBladeTint(float out[3]) const
    {
        for (int c = 0; c < 3; ++c)
            out[c] = _enfusionBladeTint[c];
        return GrassNearBladesFromEnfusion() ? _enfusionBladeTintLerp : 0.0f;
    }
    void SetEnfusionBladesEnabled(bool enabled);
    // Reports whether the photo-card atlas actually reached the renderer, so an
    // absent atlas and a switched-off opt-in stop looking identical in the log.
    void ReportPhotoClumpState() const;
    // Measurement only: logs the engine-side pixels-per-radian once, so the
    // reverted near-ring clamp can be re-derived against a number rather than
    // against an assumption. Drives nothing.
    void ReportGrassScreenMetric(Scene& scene) const;
    const char* GrassLoadedMapName() const { return _uploadedName.c_str(); }
    const char* GrassSurfaceName(int index) const;
    bool GrassSurfaceEnabled(int index) const;
    void SetGrassSurfaceEnabled(int index, bool enabled);
    // Eden/Everon ships legacy geography flags that can classify all normal
    // terrain as excluded. Keep this map-specific compatibility decision next
    // to the uploaded terrain data, not in UI state.
    bool GrassNeedsCompatibilityOverride() const { return _grassNeedsCompatibilityOverride; }
    // True once this world's OWN clutter (CfgSurfaces -> CfgSurfaceCharacters -> clutter
    // models) built a multi-layer atlas. Layer 0 is the loose primary card the builder
    // always reserves, so >1 means the map actually contributed plants. False on every
    // OFP world and on any world whose clutter did not resolve -- both keep the
    // procedural blades. Read by EngineWgpu to auto-enable the photo-tuft path.
    bool GrassHasMapClutterAtlas() const { return !_clutterAtlas.empty() && _clutterAtlasLayers > 1; }
    // ARMA-GRASS (2026-11-22): the map's clutter is Arma 1's (ODOL rev 40 models), whose cards
    // read as sparse pale tufts over bare ground; the procedural meadow is drawn instead.
    // OP_ARMA_PROC_GRASS=0 keeps the Arma 1 cards. Arma 2/3 clutter is unaffected.
    bool GrassMapClutterPrefersProcedural() const;
    // RFG-062: the native Enfusion clutter binding (TerrainWgpuEnfusionClutter.cpp).
    // `HasEnfusionSurfaces` is false on every world that is not a natively loaded
    // Reforger one, which is what the dev panel greys the checkbox on.
    bool HasEnfusionSurfaces() const { return _hasEnfusionSurfaces; }
    bool EnfusionClutterEnabled() const { return _enfusionClutterEnabled; }
    void SetEnfusionClutterEnabled(bool enabled);
    // In-process re-mount: the Landscape `_uploaded` points at has been freed and the config
    // replaced, so the next upload must take the new-map path and reload the detail layer.
    void ResetForRemount();
    // RFG-065: the native Enfusion GROUND material (TerrainWgpuEnfusionSurface.cpp) --
    // the `.emat`'s own ScaleUV tiling and its middle-distance map, instead of one
    // image stretched over each 12.5 m land cell. A per-frame uniform weight, so this
    // is a live A/B and 0 is bit-exact the legacy ground.
    bool EnfusionGroundEnabled() const { return _enfusionGroundEnabled; }
    void SetEnfusionGroundEnabled(bool enabled) { _enfusionGroundEnabled = enabled; }
    // Photographed clump families actually found on disk, in atlas-layer order
    // (index 0 = the primary clump). Discovered, never hardcoded, so dropping a
    // grass pack into assets/grass/more_grass is all it takes to get one.
    int GrassPhotoFamilyCount() const { return static_cast<int>(_grassPhotoFamilies.size()); }
    const char* GrassPhotoFamilyName(int index) const;

  private:
    void DrawEarthTerrain(Scene& scene, Camera& camera, const Landscape& land);
    std::unique_ptr<EarthTerrainStream> _earthStream;
    std::unique_ptr<EarthTerrainStream::Patch> _earthPatch;
    std::unique_ptr<EarthBuildingStream> _earthBuildings;
    std::unique_ptr<EarthSurfaceStream> _earthSurface;
    // The imagery as a tile pyramid (EarthTileCache; POSEIDON_EARTH_TILES=0 turns it off); the ground meshes then carry
    // web-mercator coordinates instead of window-atlas UVs.
    std::unique_ptr<class EarthTileCache> _earthTiles;
    // the ground from the elevation pyramid (POSEIDON_EARTH_HEIGHT_PYRAMID=1): in place of the near/horizon meshes
    std::unique_ptr<class EarthGroundNodes> _earthGround;
    bool EarthTilesOn() const;
    // Imagery prefetch along the flight (TerrainWgpu.cpp, EarthSurfaceStream::Prefetch): the camera's
    // smoothed velocity in the current origin's frame.
    Vector3 _earthPrefetchPos = VZero, _earthPrefetchVelocity = VZero;
    std::chrono::steady_clock::time_point _earthPrefetchAt{};
    uint64_t _earthPrefetchRevision = 0;
    // Prefetch along the motion for the tile pyramids (EarthTileCache, EarthHeightCache): the lead, once a frame.
    EarthMotionLead _earthLead;
    // A newer patch held back until its imagery is ready (or 12 s pass), so the textured ground stays up.
    std::unique_ptr<EarthTerrainStream::Patch> _earthPendingPatch;
    // A newer patch that arrived while the pending one's imagery was still being built; it goes next.
    std::unique_ptr<EarthTerrainStream::Patch> _earthNewestPatch;
    std::chrono::steady_clock::time_point _earthPendingAt{};
    std::string _earthImageryPath; // globe/overview image: POSEIDON_EARTH_IMAGERY or the provider overview
    std::unique_ptr<EarthFeatureStream> _earthFeatures;
    std::unique_ptr<EarthPhoto3D> _earthPhoto; // FABLEFLIGHT WP3: Google 3D tiles, player key only
    std::unique_ptr<EarthWorldgen> _earthWorldgen;
    std::unique_ptr<EarthWorldgen::Snapshot> _earthWorldgenSnapshot;
    std::unordered_set<std::string> _earthWorldgenAttemptedModels;
    std::unordered_set<std::string> _earthWorldgenFailedModels;
    size_t _earthWorldgenNext=0,_earthWorldgenCreated=0;
    uint64_t _earthWorldgenGeneration=0;
    std::array<WgrMesh,EarthFeatureStream::KindCount> _earthFeatureMeshes{};
    std::array<uint32_t,EarthFeatureStream::KindCount> _earthFeatureIndices{};
    std::array<WgrTexture,EarthFeatureStream::KindCount> _earthFeatureTextures{};
    uint64_t _earthFeatureGeneration=0,_earthFeatureRevision=UINT64_MAX;
    WgrMesh _earthNearMesh=0;
    uint32_t _earthNearIndices=0;
    WgrTexture _earthSurfaceTexture=0;
    WgrTexture _earthFarTexture=0;
    // The previous origin's textured ground, kept on screen through a free-flight rebase (drawn through
    // the frame transform) until the new origin has imagery of its own: every rebase used to drop the
    // ground to the bare globe and stream it again, every few seconds in fast flight.
    WgrMesh _earthPrevHorizonMesh=0,_earthPrevNearMesh=0;
    uint32_t _earthPrevHorizonIndices=0,_earthPrevNearIndices=0;
    WgrTexture _earthPrevSurfaceTexture=0,_earthPrevFarTexture=0;
    double _earthPrevLatitude=0,_earthPrevLongitude=0;
    EarthStreaming::Location _earthRelocatedFrom{}; // the origin the current ground was built in
    void DropEarthPrevious();
    std::unique_ptr<class FishSchools> _fish;
    std::unique_ptr<class BirdFlocks> _birds;
    std::unique_ptr<class ReefLife> _reef;
    std::unique_ptr<class BeachCritters> _crabs;
    std::unique_ptr<class BeachDebris> _debris;
    std::unique_ptr<class ProceduralTrees> _ezTrees;
    std::unique_ptr<class EarthTreeDetail> _earthTreeDetail;
    // EARTH-ROADS2 (EarthRoads2.hpp): the road ribbons in pieces, uploaded one piece a frame (the old set drawn until
    // the new one is complete); EARTH-TRAFFIC (EarthTraffic.hpp): the cars on them
    std::vector<WgrMesh> _earthRoads2Meshes;
    std::vector<uint32_t> _earthRoads2Indices;
    std::unique_ptr<EarthRoads2::Output> _earthRoads2Pending;
    size_t _earthRoads2Cursor = 0, _earthRoads2Queued = 0;
    // the pieces created on the render thread (EngineWgpu::QueueRendererCallback): the main thread never waits for the
    // producer window for them; `abandoned` makes a late piece destroy itself
    struct EarthRoads2Upload
    {
        std::mutex mutex;
        std::vector<WgrMesh> meshes;
        std::vector<uint32_t> counts;
        size_t done = 0;
        bool abandoned = false;
    };
    std::shared_ptr<EarthRoads2Upload> _earthRoads2Upload;
    void RetireEarthRoads2(std::vector<WgrMesh> meshes);
    std::unique_ptr<class EarthTraffic> _earthTraffic;
    void UploadEarthRoads2Piece();
    void ClearEarthRoads2();
    float _surfaceGrid = 0.0f; // RFG-PBR: metres per native surface-map texel, 0 = none
    bool _earthTreeModels = false; // the game's own tree models carry the trees (PlaceEarthTreeModels)
    bool PlaceEarthTreeModels(const std::vector<EarthFeatureStream::TreeInstance>& trees);
    // EARTH-LOAD-TREES (gap 2): the tree models parse and convert on the task pool (AsyncModelPreload); a placement
    // that needs one still on the way waits (draws nothing new) and is redone once they are all resident.
    std::unique_ptr<AsyncModelPreload> _earthTreePreload;
    bool _earthTreeModelsWaiting = false;
    std::chrono::steady_clock::time_point _earthTreePreloadAt{};
    int _earthTreePreloadBand = 0; // 1 Mediterranean, 2 north of 42 degrees (the set requested)
    std::future<void> _earthClusterPrefetch; // their cluster-LOD cache entries, read ahead (ClusterLodBuild PrefetchNamed)
    void PumpEarthTreePreload(double latitude);
    // EARTH-LOAD-TREES (gap 3): the near patch's canopy trees and grass mask from ESA WorldCover alone, built on a
    // worker as soon as WorldCover covers the patch, instead of waiting for the window's final imagery.
    struct EarthCoverPlacement
    {
        uint64_t generation = 0, revision = 0;
        bool ready = false; // WorldCover covered the patch (else: retry, or the imagery path)
        float known = 0.0f;
        std::vector<EarthFeatureStream::TreeInstance> trees;
        std::vector<uint32_t> grass; // 512 x 512 geography words (0x80000000 = grass), as UploadEarthGrass
        size_t grassCells = 0;
        double buildMs = 0.0;
    };
    static EarthCoverPlacement BuildEarthCoverPlacement(std::shared_ptr<const EarthTerrainStream::Patch> patch, uint64_t revision);
    std::future<EarthCoverPlacement> _earthCoverBuild;
    bool _earthCoverBuilding = false;
    uint64_t _earthCoverGeneration = ~0ull, _earthCoverRevision = ~0ull; // the patch the cover placement is for
    bool _earthCoverPlaced = false; // that patch's trees and grass came from WorldCover: the imagery path keeps them
    int _earthCoverTries = 0;
    float _earthCoverKnown = 0.0f; // the WorldCover share the standing cover placement knew
    std::chrono::steady_clock::time_point _earthCoverRetryAt{};
    std::chrono::steady_clock::time_point _earthCoverPatchAt{};
    uint64_t _earthImageryPlacedGeneration = ~0ull; // the patch whose trees and grass the final imagery placed
    void UpdateEarthCoverPlacement(uint64_t revision);
    // the model tier's two sources: the OSM features' trees and the forest canopy the satellite atlas
    // shows (EarthCanopyTrees); RefreshEarthTreeModels places their union
    std::vector<EarthFeatureStream::TreeInstance> _earthFeatureTreeSet, _earthForestTreeSet, _earthCanopyTrees;
    void RefreshEarthTreeModels();
    static std::vector<EarthFeatureStream::TreeInstance> EarthCanopyTrees(const EarthTerrainStream::Patch& patch,
        const EarthSurfaceStream::Window& window, const std::vector<uint8_t>& pixels);
    // one mesh per EarthBuildingStream::Material, drawn with the game's house texture (when it loads) or
    // the palette colour
    std::array<WgrMesh,EarthBuildingStream::MaterialCount> _earthBuildingMeshes{};
    std::array<uint32_t,EarthBuildingStream::MaterialCount> _earthBuildingIndices{};
    std::array<Ref<Texture>,EarthBuildingStream::MaterialCount> _earthBuildingTextures{};
    bool _earthBuildingTexturesTried=false;
    // the game's own road surfaces for the paved and unpaved OSM ways (null: the plain colour)
    std::array<Ref<Texture>,2> _earthRoadTextures{};
    bool _earthRoadTexturesTried=false;
    WgrTexture _earthBuildingTexture=0; // wall/roof colour palette (EarthBuildingStream::Palette)
    uint64_t _earthBuildingGeneration=0,_earthBuildingRevision=UINT64_MAX;
    // EARTH-FACADES (WGR_EARTH_FACADES=1): the buildings by chunks, facades near the camera (EarthFacades.hpp)
    std::unique_ptr<EarthFacades::Chunks> _earthFacades;
    // EARTH-HORIZON-TREES (WGR_EARTH_HORIZON_TREES=1): trees beyond the near patch, to the horizon
    std::unique_ptr<EarthHorizonTrees> _earthHorizonTrees;
    WgrMesh _earthHorizonMesh = 0;
    uint32_t _earthHorizonIndices = 0;
    WgrMesh _earthGlobeMesh = 0;
    WgrTexture _earthGlobeTexture = 0;
    uint32_t _earthGlobeIndices = 0;
    uint64_t _earthOriginRevision = 0;
    void UploadEarthGlobe(double latitude,double longitude);
    void UploadEarthHorizon(const EarthTerrainStream::Patch& patch,bool localUv=false);
    // Earth meshes built off the main thread (TerrainWgpu.cpp): the data, the build, the upload.
    struct EarthMeshData
    {
        std::vector<WgrMeshVertex> horizonVertices, nearVertices;
        std::vector<uint32_t> horizonIndices, nearIndices;
        uint64_t generation = 0, revision = 0;
        bool localUv = false, hasNear = false;
    };
    static EarthMeshData BuildEarthMeshes(const EarthTerrainStream::Patch& patch,bool localUv,bool surface,bool tiles=false);
    void UploadEarthMeshes(const EarthMeshData& data);
    void RequestEarthMeshes(const EarthTerrainStream::Patch& patch,bool localUv);
    std::future<EarthMeshData> _earthMeshBuild;
    bool _earthMeshBuilding = false;
    std::shared_ptr<const EarthTerrainStream::Patch> _earthMeshWant;
    bool _earthMeshWantLocalUv = false;
    std::unique_ptr<EarthSurfaceStream::Atlas> _earthAtlasWaiting; // waits for its window's meshes
    // Whole World grass: the near patch's heights and a grass mask read from its satellite atlas
    bool UploadEarthGrass(const EarthTerrainStream::Patch& patch,const struct EarthSurfaceStreamAtlasRef& atlas);
    // FABLEFLIGHT WP2: WorldCover over the near patch as ground-material layer weights (EngineWgpu::SetEarthGroundClasses)
    float UploadEarthGroundClasses(const EarthTerrainStream::Patch& patch); // the share WorldCover knew
    uint64_t _earthClassGeneration = 0, _earthClassFrames = 0;
    int _earthClassTries = 0;
    float _earthClassKnown = 0;
    bool _earthGrass=false;
    bool _earthMoonHeightmap=false; // the flat heightmap of the moon frame is uploaded
    uint64_t _earthFarFloorRevision=~0ull;float _earthFarFloorX=0,_earthFarFloorZ=0,_earthFarFloorCell=0; // last far sea floor sent
    bool _earthPatchHeightmap=false; // the installed heightmap is _earthPatch's (EarthGroundNodes takes its heights)
    // The atlas window whose UVs the horizon mesh carries (0: plain UVs): rebuilt once per window.
    uint64_t _earthHorizonUvGeneration=0,_earthHorizonUvRevision=0;
    // Imagery first: a final atlas has been installed since the last relocation (TerrainWgpu.cpp).
    bool _earthImageryFinal=false;
    std::chrono::steady_clock::time_point _earthDirectApplyAt{}; // last patch drawn without waiting for imagery
    std::chrono::steady_clock::time_point _earthRelocatedAt=std::chrono::steady_clock::now();

    // (Re)uploads and rebuilds the quadtree when the map changes; returns true if it did.
    bool UploadIfNeeded(const Landscape& land);
    void BuildQuadtree(const Landscape& land);
    // `activeMaterials == nullptr` is the eager legacy path. Modern OPRW worlds
    // pass a near-to-far camera working set and keep the remaining materials on
    // a shared coarse surface fallback.
    void UploadGroundTextures(const Landscape& land, const std::vector<int>* activeMaterials = nullptr);
    Ref<Texture> BuildAutomaticSatmap(const Landscape& land);
    // Tidewater's sand and soil baked into OFP's sand / field layers (TerrainWgpuTidewaterGround.hpp),
    // once per layer per world
    TidewaterGround _twGround;
    std::string _twGroundWorld;
    std::vector<std::pair<Texture*, Ref<Texture>>> _twGroundBaked;
    // ARMA-GROUND-POM (TerrainWgpuArmaRelief.hpp): per Arma 1 / Arma 2 / DayZ surface normal map, the image the
    // march reads instead (red inverted or integrated from the normal), null where the original is used.
    // Decided once per image; kept for the renderer's lifetime like the names it is keyed on.
    std::unordered_map<std::string, Ref<Texture>> _armaRelief;
    Texture* TidewaterGroundLayer(const Landscape& land, Texture* layer);
    // Tidewater's detail heights (TerrainWgpuTidewaterDetail.hpp), built once, bound as a ground
    // layer for the shader's sand and rock (TerrainMaterial.middle on those legacy layers)
    Ref<Texture> _twDetail;
    Ref<Texture> _automaticSatmap;
    void UpdateGroundTexturePages(const Landscape& land, const Camera& camera, bool force);
    void UploadIndexMap(const Landscape& land);
    void UploadGeography(const Landscape& land, bool reuseClutterDefinitions = false);
    // RFG-101: re-upload the geography when the landscape folded streamed objects into it
    // (Landscape::GeographyRevision), at most every couple of seconds.
    void RefreshGeographyIfChanged(const Landscape& land);
    uint32_t _geographyRevisionUploaded = 0;
    float _snowUploadTime = -1.0f;
    double _snowUploadWallTime = -1.0;
    bool _snowWasEnabled = false;
    // PERF-FIELD-EMPTY-SKIP: the last upload of each field was an empty window (no chunks), whose
    // content does not depend on where the window sits.
    bool _snowUploadedEmpty = false, _mudUploadedEmpty = false, _mudFarUploadedEmpty = false,
         _sandUploadedEmpty = false;
    float _snowUploadX = 0.0f, _snowUploadZ = 0.0f; // camera at the last snow upload
    uint64_t _mudRevision = 0;
    int _mudWindowX = 0, _mudWindowZ = 0;
    bool _mudUploaded = false;
    bool _mudWasEnabled = false;
    // Far mud view (MudField::SnapshotFar): distant ruts, refreshed a few times a second.
    uint64_t _mudFarRevision = 0;
    int _mudFarWindowX = 0, _mudFarWindowZ = 0;
    double _mudFarUploadWallTime = 0.0;
    bool _mudFarUploaded = false;
    // BOOM-001: explosion crater views (CraterField), near (0.25 m) and far (1 m), and the
    // grass placement's nearest-crater list. Re-sent on a new crater or a window move.
    uint64_t _craterNearRevision = 0, _craterFarRevision = 0, _grassCraterRevision = 0;
    int _craterNearX = 0, _craterNearZ = 0, _craterFarX = 0, _craterFarZ = 0, _grassCraterX = 0, _grassCraterZ = 0;
    bool _craterNearUploaded = false, _craterFarUploaded = false, _grassCraterUploaded = false;
    // BOOM-004: sharp snow bullet holes, re-picked on a new mark or an 8 m camera move.
    uint64_t _snowMarksRevision = 0;
    int _snowMarksX = 0, _snowMarksZ = 0;
    bool _snowMarksUploaded = false;
    // FOOTPRINT-POM: prints/tracks packed last frame (re-sent every frame while any live, once more to clear)
    int _groundDentsLast = 0;
    uint64_t _groundDentsRev = 0;
    float _groundDentsX = 0.0f, _groundDentsZ = 0.0f, _groundDentsT = -1.0e9f;
    uint64_t _sandRevision = 0;
    int _sandWindowX = 0, _sandWindowZ = 0;
    bool _sandUploaded = false;
    bool _sandWasEnabled = false;
    TerrainPuddles::Wetness _puddleWetness;
    double _geographyRefreshLastMs = 0.0;
    // Reads the map's own CfgSurfaces / CfgSurfaceCharacters / clutter out of the
    // Arma-generation `config.bin` files of the archives that own THIS world's
    // terrain textures. Only those archives: merging a whole modern config tree is
    // what TerrainSurfaceCatalog exists to avoid, and an Arma 3 install has 487.
    void BuildSurfaceCatalog(const Landscape& land);
    // Decodes each authored LCA mask once and writes the per-geography-cell
    // clutter answer (grass bit + coverage + surface id) into `geography`.
    // Returns false when the world has no authored terrain materials, in which
    // case the caller's legacy per-layer classification stands untouched.
    // `refreshSelection` re-derives the dev panel's per-material selection from
    // the authored surfaces; it is set only on a world change, so a live toggle
    // is not undone by the next re-upload.
    bool BakeAuthoredGrassMask(const Landscape& land, std::vector<uint32_t>& geography, bool refreshSelection);
    // RFG-062: the same per-cell answer for a NATIVELY loaded Enfusion world, which
    // has no LCA mask to decode but does carry one authored surface index per land
    // cell and the surface's `.emat` path per palette entry. Walks the map's own
    // ClutterConfig -> set -> collection -> plant chain out of the mounted `.pak`s
    // and builds the same contiguous-run atlas the Arma path builds. Returns false
    // -- and leaves `geography` untouched -- on every other world. Implemented in
    // TerrainWgpuEnfusionClutter.cpp.
    bool BakeEnfusionClutter(const Landscape& land, std::vector<uint32_t>& geography, bool refreshSelection,
                            bool reuseDefinitions);
    // RFG-107/109: hands the grass placement the native road segments and hard-object
    // footprints per land cell, so blades stop at a ribbon's or a building's edge rather
    // than at the 12.5 m cell. Incremental: only footprints streamed in since the last call
    // are binned. Returns true when the grass has the roads (the bake then leaves road cells
    // growing). Implemented in TerrainWgpuEnfusionClutter.cpp.
    bool UploadGrassRoadCells(const Landscape& land);
  public:
    // RFG-153: Reforger's clutter plants near the camera as their own meshes (GPU-driven
    // render-only instances); the cards yield inside the radius. Once per frame on the producer
    // side (EngineWgpu::UpdateNativeClutter). TerrainWgpuNativeClutterMeshes.cpp.
    void UpdateNativeClutterMeshes(const Landscape& land, const Vector3& camera);
    // Drops every near-clutter instance and, with `forgetModels`, the cached plant models too --
    // a world unload must not keep references to shapes from content that is going away.
    void ResetNativeClutterMeshes(bool forgetModels = false);
    // FLOOR-3D: small 3D pieces on the forest floor near the camera (twig bundles, moss and litter
    // mounds, pebble clusters; the packs' floor_clutter.json), GPU-driven render-only instances like
    // the native clutter above. TerrainWgpuFloorClutter.cpp; WGR_FLOOR_CLUTTER=1.
    void UpdateFloorClutter(const Landscape& land, const Vector3& camera);
    void ResetFloorClutter(bool forgetModels = false);
    // SNOW-ELEMENTS: snow-covered rocks and shrubs on open ground and drifts against buildings, near the camera
    // while snow lies (op_coast_rocks\snow_clutter.json). TerrainWgpuSnowClutter.cpp; WGR_SNOW_ELEMENTS=1.
    void UpdateSnowClutter(const Landscape& land, const Vector3& camera);
    void ResetSnowClutter(bool forgetModels = false);

  private:
    const Landscape* _grassRoadLand = nullptr;
    size_t _grassRoadSegments = 0;
    bool _grassRoadUploaded = false;
    std::vector<std::vector<uint32_t>> _grassShapeCells; // RFG-109: shape indices per land cell
    std::vector<float> _grassShapes;                     // 6 floats per shape (see the .cpp)
    size_t _grassFootprintsBinned = 0;
    bool _grassRoadsBinned = false;
    // PERF-GRASS-CELLS-INCREMENTAL: the flattened table kept between uploads -- new shapes go into
    // the shape table's spare capacity, a changed cell's list is appended at the tail and its
    // header word repointed, and only those ranges are sent.
    std::vector<uint32_t> _grassWords;
    size_t _grassShapeTable = 0;    // word offset of the shape table
    size_t _grassShapeCapacity = 0; // shapes it has room for
    size_t _grassTail = 0;          // first free word after the appended lists
    size_t _grassGarbage = 0;       // words of lists that were superseded by an append
    // RFG-065: reads each palette entry's `.emat` and builds the mipped detail/middle
    // ground textures it names. Cached per world; returns false and leaves the table
    // empty on every world that is not a natively loaded Reforger one. Implemented in
    // TerrainWgpuEnfusionSurface.cpp.
    bool BuildEnfusionGroundMaterials(const Landscape& land);
    // Builds the world's own clutter atlas: one layer per clutter class, the
    // classes of a surface consecutive so the shader selects within a run.
    // `surfaces` is (surface texture key, character) in the order the runs
    // should be laid down; `outRuns` maps the same key to (first, count).
    bool BuildClutterAtlas(const std::vector<std::pair<std::string, RStringB>>& surfaces,
                           std::unordered_map<std::string, std::pair<uint8_t, uint8_t>>& outRuns,
                           std::vector<uint8_t>& outLayers, uint32_t& outLayerCount);
    void UploadJitterMap(const Landscape& land);
    // Loads the global high-frequency detail noise texture (config-driven, once).
    void UploadDetailNoise();

    EngineWgpu& _engine;
    WgrRenderer* _renderer;
    // Identity of the last upload. GLandscape is a reused singleton whose data is
    // swapped in place on map switch, so the loaded terrain name is the signal
    // that a re-upload is needed.
    const Landscape* _uploaded = nullptr;
    int _uploadedRange = 0;
    uint64_t _uploadedHeightRevision = 0;
    WgrRainWaterSourceKey _rainWaterSource{};
    std::string _uploadedName;
    bool _detailNoiseTried = false;
    // Keeps the detail texture's GPU handle registered for the renderer's
    // lifetime (releasing the last Ref destroys the registry entry).
    Ref<Texture> _detailNoise;
    // OPRW25 TerrainSNX materials name extra LCA/base/overlay images outside
    // Landscape::_texture.  Keep references alive while their bindless handles
    // are resident in the renderer.
    std::vector<Ref<Texture>> _a3TerrainTextures;
    // Only terrain-page images (LCA/LCO and map layer plates) are eligible for
    // GPU eviction. Shared surface albedos stay resident because object models
    // may legitimately reference the same Texture object.
    std::vector<TextureWgpu*> _terrainPageTextures;
    // GROUND-WHITE: every image the current ground-layer bind samples, flagged TerrainBound so
    // the texture LRU and adaptive-mip passes leave it resident (see TextureWgpu::SetTerrainBound).
    std::vector<Ref<Texture>> _terrainBoundTextures;
    // PERF-PAGE-MEMO (WGR_TERRAIN_PAGE_MEMO=0 off): every ground re-centre recomputed each material's puddle
    // flags (25 name-token scans per surface name; Altis: 14,731 materials x up to 6 surfaces) although they
    // depend on the world alone. Kept from the first bind of a world, keyed on the landscape, its name and its
    // material count (and the Enfusion palette size, which feeds the same flags).
    std::vector<uint32_t> _pageMemoPuddleFlags;
    const void* _pageMemoLand = nullptr;
    std::string _pageMemoName;
    int _pageMemoCount = -1;
    size_t _pageMemoEnfusion = 0;
    bool _pagedGroundMaterials = false;
    // PERF-TERRAIN-TILE-PREP: page tiles (s_*_lco and friends) a re-centre needs that are not on the
    // GPU yet are read + LZO-decoded in the background instead of in the update; their layers use the
    // fallback until the batch is done, then the page is rebound once and takes the prepared chains.
    bool _terrainPageDeferUploads = false;
    bool _terrainPageRebindPending = false;
    std::unordered_set<std::string> _terrainTilePendingKeys;
    std::vector<std::pair<std::string, BankReadRequest>> _terrainTileBatch;
    std::vector<std::future<void>> _terrainTileTasks;
    // The deferred textures themselves: uploaded a few per update once decoded (each GPU texture
    // create is ~5-8 ms of the main thread), and the page rebound when they are all resident.
    std::vector<Ref<Texture>> _terrainTileTextures;
    // PERF-TERRAIN-QUEUED-BIND: an ordinary re-centre's bind runs on the render thread (queued), so
    // the pages it unbinds are evicted a few updates later, when the window is free.
    std::vector<Ref<Texture>> _terrainPendingEvict;
    uint32_t _terrainPendingEvictAge = 0;
    bool _terrainPageQueuedBindAllowed = false;
    bool _terrainPageCenterSet = false;
    bool QueueTerrainTilePrep(TextureWgpu* texture);
    void PrepareTerrainImagesParallel(const std::vector<Texture*>& textures); // PERF-TERRAIN-PARALLEL-PREP
    int _terrainPageCenterX = -0x3fffffff;
    int _terrainPageCenterZ = -0x3fffffff;
    int _terrainPageRadius = 64;
    uint32_t _terrainPageLayerBudget = 1024;
    uint32_t _terrainPageTestUpdate = 0;
    int _terrainPageTestPhase = -1;
    // Cadence counter for the tracked-residency memory row emitted beside the object
    // residency rows, so the working set's coverage and its cost read from one log.
    uint32_t _residencyMemoryLogTick = 0;

    std::vector<CdlodNode> _tree;
    int _rootIndex = -1;
    int _numLevels = 0;
    float _leafSize = 0.0f;
    std::vector<float> _ranges;

    // When extended (WGR_TERRAIN_EXTENT > 1), the tree is over-sized and map-centred so
    // land continues past the map edges (clamped edge heights) to complement the
    // infinite ocean; below-sea off-map areas are pruned (the water covers them). These
    // are the tree's world-xz bounds; _extended selects the extended vs. map-only paths.
    bool _extended = false;
    float _treeMin = 0.0f;
    float _treeMax = 0.0f;

    // LOD tuning, read from the environment once at construction.
    float _baseMult;
    float _lodRatio;
    float _morphRegion;
    // Land extent past the map as a multiple of the map size (1 = map only).
    float _extentFactor;
    bool _backgroundCoverage = true;
    TerrainDrawCoverage _drawCoverage;

    std::vector<WgrTerrainNode> _selected;

    // Terrain layers are map-specific.  The explicit selection is deliberately
    // kept outside GeographyInfo so the dev panel can reclassify a surface live.
    std::vector<std::string> _grassSurfaceNames;
    // What the currently resident atlases were built from. Empty = never built.
    // A world-scoped key rather than a "done" flag, so a second world in one
    // session cannot inherit the first world's clutter.
    std::string _grassTuftWorld;
    // Display names of the uploaded photo layers, index-aligned with the atlas.
    std::vector<std::string> _grassPhotoFamilies;
    std::string _grassBladeAtlasWorld;
    std::vector<bool> _grassSurfaceEnabled;
    bool _grassNeedsCompatibilityOverride = false;
    // RFG-062: set at upload from Landscape::GetEnfusionSurfaceCount(), so the dev
    // panel can say "this world has no Enfusion surfaces" rather than offering a
    // switch that does nothing. Default ON where the world IS Enfusion.
    bool _hasEnfusionSurfaces = false;
    bool _enfusionClutterEnabled = true;
    struct EnfusionClutterRun
    {
        float weight = 0.0f;
        uint8_t layerFirst = 0;
        uint8_t layerCount = 0;
        //! RFG-138: a PlantMat surface with no ClutterConfig (crop fields) -- one transparent layer
        //! so the cell carries a run for its blades; no cards. Weight follows the bake's reference.
        bool bladesOnly = false;
    };
    // Only geography-only refreshes reuse these; world/material/UI uploads rebuild.
    std::vector<EnfusionClutterRun> _enfusionClutterRuns;
    float _enfusionClutterMaxWeight = 0.0f;
    bool _enfusionBladesEnabled = true; // RFG-089
    float _enfusionBladeHeight = 0.0f;  // RFG-090
    float _enfusionBladeTint[3] = {0.0f, 0.0f, 0.0f}; // RFG-091: mean linear albedo of the surface
    float _enfusionBladeTintLerp = 0.0f;              // RFG-091: the PlantMat's SatMapLerp
    // The Landscape::EnfusionRoadClutterClear() value the last bake honoured, so the
    // per-frame SetEnfusionClutterEnabled call can notice the dev switch moved and
    // re-bake -- the switch lives on Landscape (a world fact), not in GrassSettings.
    bool _enfusionRoadClearBaked = true;
    // RFG-065. One record per palette entry; `detail == nullptr` means the entry
    // resolved no `.emat` colour and keeps the legacy route untouched.
    struct EnfusionGroundMaterial
    {
        Texture* detail = nullptr;  //!< BCRMap, mipped, tiled at `detailScale`
        Texture* middle = nullptr;  //!< BCRMiddleMap, or null
        Texture* normal = nullptr;  //!< NHOMap, raw RG normal channels, or null
        bool puddleEligible = false; //!< Semantic palette .emat leaf, never inherited BCR/dynamic texture.
        float detailScale = 0.0f;   //!< 1 / ScaleUV, repeats per world metre
        float middleScale = 0.0f;   //!< 1 / MiddleScaleUV
        float middleBlend = 0.0f;   //!< MiddleBCRBlend, clamped to 0..1
        float detailMax = 0.0f;     //!< DetailMaxDistance, m
        float detailFade = 0.0f;    //!< DetailBlendDistance, m (the band's WIDTH)
        //! MiddleColor: a LINEAR multiplier on the middle map (RFG-071's rule), 1 when
        //! the material declares none. Applied per fragment, not baked into the tile,
        //! because the tile is shared: Dirt_01_Middle_BCR serves 12 materials under 9
        //! different MiddleColors.
        float middleColor[3] = {1.0f, 1.0f, 1.0f};
        float satBlend = 0.0f; //!< SatMapBlend, 0..1: the supertexture's share past DetailMaxDistance
        float parallax = 0.0f; //!< RFG-110: ParallaxScale over the NHO height (B), detail-UV units
    };
    std::vector<EnfusionGroundMaterial> _enfusionGround;
    //! RFG-PBR: the world's supertexture pages composited into one image (see
    //! BuildEnfusionSatmap); null on every other world or when the pages are absent.
    Ref<Texture> _enfusionSatmap;
    float _enfusionSatmapExtent = 0.0f; //!< metres the image covers
    Ref<Texture> BuildEnfusionSatmap(const Landscape& land);
    //! Native worlds use their own HBAO radius/power (see TerrainWgpuEnfusionSurface.cpp).
    void ApplyEnfusionAmbientOcclusion(bool native);
    Engine::AoSettings _enfusionAoSaved{};
    bool _enfusionAoApplied = false;
    //! Keeps the built textures alive for as long as the world is loaded.
    std::vector<Ref<Texture>> _enfusionGroundTextures;
    std::string _enfusionGroundWorld;
    bool _enfusionGroundEnabled = true;

    // The map's own clutter definitions, rebuilt per world. Empty for every OFP
    // world by construction (that generation defines none of these classes) and
    // empty whenever the owning archive ships no readable config, which is why
    // every consumer below has a texture-name fallback.
    TerrainSurfaceCatalog _surfaceCatalog;
    std::string _surfaceCatalogWorld;
    // The baked per-cell answer (bit 31 / bit 15 / coverage / surface id only),
    // kept so the dev panel's per-material toggle re-applies the selection
    // without decoding every mask on the map again.
    std::vector<uint32_t> _grassAuthoredCells;
    std::string _grassAuthoredWorld;
    // The world's clutter atlas, built during the mask bake and uploaded by
    // UploadGrassTuft. Empty on every OFP world, which keeps the loose cards.
    std::vector<uint8_t> _clutterAtlas;
    uint32_t _clutterAtlasLayers = 0;
    //! Per clutter-atlas layer: the map's selection weight and max draw distance fraction (see
    //! wgr_grass_set_layer_pick). All 0 = uniform pick, no limit -- every map that gives none.
    float _clutterLayerWeight[32] = {};
    float _clutterLayerFar[32] = {};
    //! RFG-108: world size (m) of a layer's full square when it holds a rasterised plant
    //! (0 = a texture-sheet card, stock sizing), and the plant's MinScale..MaxScale as
    //! {mean, half spread / mean}. Sent with wgr_grass_set_layer_size.
    float _clutterLayerSize[32] = {};
    float _clutterLayerScale[32][2] = {};
    //! RFG-116: bit per atlas layer whose surface names no PlantMat (wgr_grass_set_blade_skip).
    uint32_t _clutterBladeSkip = 0;
    //! ARMA-GRASS: most of this world's clutter cards came from Arma 1 (ODOL rev <= 40) models.
    bool _clutterArma1 = false;
    //! RFG-138: bit per atlas layer whose run grows blades only (wgr_grass_set_blade_sets).
    uint32_t _clutterCardSkip = 0;
    //! RFG-143: bit per atlas layer whose cards are a crop field's distance card (full coverage).
    uint32_t _clutterCardFull = 0;
    //! RFG-153: the .xob each clutter-atlas layer was rasterised from ("" = a texture-sheet card
    //! or a crop distance card: no mesh), and the near-mesh ring built from them.
    std::string _clutterLayerModel[32];
    std::vector<uint32_t> _clutterGeoCopy; //!< the geography last sent to the grass (land cells)
    uint32_t _clutterMeshBakeEpoch = 0, _clutterMeshSeenBake = 0, _clutterMeshShapeEpoch = 0;
    struct ClutterMeshCell
    {
        std::vector<uint32_t> ids;
        float builtX = 0.0f, builtZ = 0.0f;
        uint32_t shapeEpoch = 0;
        bool partial = false;
    };
    std::unordered_map<int64_t, ClutterMeshCell> _clutterMeshCells;
    std::unordered_map<std::string, Ref<LODShapeWithShadow>> _clutterMeshShapes;
    std::unordered_set<std::string> _clutterMeshFailed;
    std::vector<uint32_t> _clutterMeshFreeIds;
    uint32_t _clutterMeshNextId = 0;
    float _clutterMeshRadiusSent = -1.0f;
    float _clutterMeshExclX = 1e30f, _clutterMeshExclZ = 1e30f;
    size_t _clutterMeshFootprintsSeen = 0;
    std::vector<float> _clutterMeshRoads, _clutterMeshBoxes;
    uint32_t _clutterMeshLogTick = 0;
    //! FLOOR-3D and UNDERGROWTH-RICH (TerrainWgpuFloorClutter.cpp): the pieces from the packs' manifests, the ring.
    struct FloorPiece
    {
        std::string model;
        float weight = 1.0f, scaleMin = 1.0f, scaleMax = 1.0f, sink = 0.0f, tilt = 1.0f, range = 20.0f;
        // UNDERGROWTH-RICH: species patches (`patch` m value noise, 0 = none, salted by `group`), and weight
        // multipliers under the canopy / at forest edges and clearings / on open ground just beyond the forest
        float patch = 0.0f, inner = 1.0f, edge = 1.0f, outside = 0.0f;
        uint32_t group = 0;
        // DEADWOOD layer: > 0 = this piece is placed by its own density (pieces of one group per m^2 of forest floor),
        // not drawn from the shared weight pool
        float perM2 = 0.0f;
        // ROUND 11: `clear` m = no plant within this distance of the piece (deadwood lies on bare litter); `thin` = the
        // share of this piece's plants dropped deep inside the forest. capA/capB/capR: the piece's lying axis in model
        // XZ (principal axis of its first level) and half-width, measured when the shape loads
        float clear = 0.0f, thin = 0.0f;
        float capA[2] = {0.0f, 0.0f}, capB[2] = {0.0f, 0.0f}, capR = 0.0f;
        Ref<LODShapeWithShadow> shape;
        bool failed = false;
    };
    struct FloorRing
    {
        const char* name = "";
        std::vector<FloorPiece> pieces;
        bool loaded = false, rich = false;
        float weightTotal = 0.0f, radius = 22.0f, spacing = 0.8f, density = 0.7f;
        struct DeadLayer
        {
            float perM2 = 0.0f, weightSum = 0.0f;
            std::vector<size_t> pieces;
        };
        std::vector<DeadLayer> dead;       // the deadwood groups (one layer per group)
        std::vector<uint32_t> placedPerPiece; // instances placed per piece since the start (the log's histogram)
        std::vector<float> ranges; // the pieces' ranges: cells near one thin by distance and follow the camera
        std::unordered_map<int64_t, ClutterMeshCell> cells;
        std::vector<uint32_t> freeIds;
        // the cell offsets of the ring, nearest first (the build budget goes to the cells round the camera first)
        std::vector<std::pair<int, int>> order;
        int orderReach = -1;
        uint32_t idBase = 0, nextId = 0, shapeEpoch = 0, logTick = 0, cellLogs = 0;
    };
    FloorRing _floorRing, _richRing;
    void UpdateFloorRing(FloorRing& ring, const Landscape& land, const Vector3& camera);
    void ResetFloorRing(FloorRing& ring, bool forgetModels);
    //! SNOW-ELEMENTS (TerrainWgpuSnowClutter.cpp): pieces (range = the lee-drift chance), drifts (range = length).
    std::vector<FloorPiece> _snowElemPieces, _snowElemDrifts;
    bool _snowElemLoaded = false;
    float _snowElemWeightTotal = 0.0f;
    std::unordered_map<int64_t, ClutterMeshCell> _snowElemCells;
    std::vector<uint32_t> _snowElemFreeIds;
    uint32_t _snowElemNextId = 0, _snowElemShapeEpoch = 0, _snowElemLogTick = 0;
    //! RFG-138: per-surface PlantMat blade sets. Set index per palette surface (-1 = names no
    //! PlantMat), the PlantMat per set (commonest ground first, at most 8), whether a set's
    //! surface is blades-only (crop: its authored Height in metres), and the per-set tuft
    //! parameters UploadEnfusionBladeAtlas measured, sent by SendEnfusionBladeSets.
    std::string _enfusionBladeSetKey; //!< the palette the sets below were resolved for
    std::vector<int> _enfusionBladeSetOfSurface;
    std::vector<std::string> _enfusionBladeSetPlantMats;
    std::vector<std::string> _enfusionBladeSetSurfaces;
    std::vector<bool> _enfusionBladeSetBladesOnly;
    bool _enfusionBladeSetParamsReady = false;
    float _enfusionBladeSetParams[64] = {};
    float _enfusionBladeSetAspect[64] = {};
    float _enfusionBladeSetScale[64] = {};
    void ResolveEnfusionBladeSets(const Landscape& land);
    void SendEnfusionBladeSets();

    // Terrain params UBO mirror. The static fields (grid/dims/range) are set at upload; the
    // coast wet-band fields (sea_level/time/swash/wet_*) are refreshed and pushed every frame.
    WgrTerrainParams _params{};
};

} // namespace Poseidon
