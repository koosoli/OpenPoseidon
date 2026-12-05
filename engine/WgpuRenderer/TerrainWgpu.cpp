#include "TerrainWgpu.hpp"
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "TerrainGroundFallback.hpp"
#include <Poseidon/World/Terrain/EarthCredits.hpp>
#include <Poseidon/World/Terrain/EarthMoonFrame.hpp>
#include <Poseidon/World/Terrain/CraterField.hpp>
#include <Poseidon/World/Terrain/GroundDents.hpp>
#include <functional>
#include "TerrainWgpuTidewaterDetail.hpp"
#include "TerrainWgpuGroundPbr.hpp"
#include "TerrainWgpuArmaRelief.hpp"
#include "FishSchools.hpp"
#include "BirdFlocks.hpp"
#include "ReefLife.hpp"
#include "BeachCritters.hpp"
#include "BeachDebris.hpp"
#include "ProceduralTrees.hpp"
#include "EarthTreeDetail.hpp"
#include <Poseidon/World/Terrain/EarthClimateSnow.hpp>
#include "EarthTraffic.hpp"
#include "EarthTileCache.hpp"
#include "EarthGroundNodes.hpp"
#include <Poseidon/Dev/Diag/PhaseSplit.hpp>
#include <Poseidon/World/Weather/SnowField.hpp>
#include <Poseidon/World/Weather/SnowMelt.hpp> // VBS1R-THAW
#include <Poseidon/World/Weather/SnowShelter.hpp>
#include <Poseidon/World/Weather/MudField.hpp>
#include <Poseidon/World/Weather/MudGroundAdmission.hpp>
#include <Poseidon/World/Weather/SandField.hpp>
#include <Poseidon/World/Weather/SunlightDrying.hpp>
#include <Poseidon/World/Entities/Infantry/UniformWetness.hpp>
#include <Poseidon/World/Entities/Infantry/SoldierOld.hpp>
#include <Poseidon/AI/AIUnit.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/World/Terrain/TerrainSatmap.hpp>
#include <Poseidon/World/Terrain/EarthStreamingMode.hpp>

#include "CdlodDriver.hpp"
#include "RainWaterPublication.hpp"
#include "EarthRenderBathymetry.hpp"
#include "EarthLandCover.hpp"
#include "SandUploadReceipt.hpp"
#include "EngineWgpu.hpp"
#include "ClusterLodBuild.hpp" // EARTH-LOAD-TREES: the tree models' cluster-LOD entries read ahead
#include <Poseidon/World/Terrain/LoadPreparse.hpp> // EARTH-LOAD-TREES: AsyncModelPreload
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include "TextureWgpu.hpp"
#include "TextureBankWgpu.hpp"
#include "WaterWgpu.hpp"

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Rendering/Frame/PresentationSnapshot.hpp> // RenderSnapshot S1: the frame clock
#include <Poseidon/Asset/Formats/P3D/ODOLLoader.hpp>
#include <Poseidon/Core/TaskPool.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <stb_image.h>
#include <stb_image_resize2.h>
#include <Poseidon/Graphics/Textures/PAADecoder.hpp>
#include <Poseidon/Graphics/Textures/PreparedTextures.hpp>
#include <Poseidon/Foundation/Threads/PoThread.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/Graphics/Shared/PNGWriter.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Scene/Object.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <unordered_set>
#include <thread>
#include <optional>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
namespace
{
// OFP-SNOW-EARTH (WGR_OFP_SNOW_EARTH, bit 0) and OFP-GROUND-EARTH (WGR_OFP_GROUND_EARTH, bit 1): the Whole World's
// snow and ground rules on the island maps (terrain.wgsl ofp_rules), read EVERY frame so one launch can A/B them
// (triSetEnv). Snow default on (=0 the cover before, exactly); ground default OFF (=1 on: its A/B of 2026-11-29 was
// not clearly better). They ride TerrainParams' last padding lane.
float OfpEarthRuleBits()
{
    const auto on = [](const char* name, bool byDefault)
    {
        const char* v = std::getenv(name);
        return v == nullptr || v[0] == '\0' ? byDefault : v[0] != '0';
    };
    return float((on("WGR_OFP_SNOW_EARTH", true) ? 1u : 0u) | (on("WGR_OFP_GROUND_EARTH", false) ? 2u : 0u));
}
} // namespace
// Grid-mesh resolution per axis; must match GRID_N in terrain/mod.rs.
constexpr int TerrainGridN = 32;

namespace
{
// Whole world: what the Earth installs cost on the main thread this frame (patch, atlas textures, the
// grass/canopy/tree derivations, features, buildings, worldgen objects). Logged when they add up to 4 ms
// or more: a frame the camera had to wait for.
// Each stage's time, and within it the time spent waiting for the render thread to go idle before it could
// touch renderer state (AcquireProducerWindow): "patch 60.1 (wait 48.0)" is a slow render frame, not slow work.
struct EarthInstallTimes
{
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
    uint64_t lastWait = EngineWgpu::ProducerWaitMicros();
    std::string parts;
    double total = 0, waited = 0;
    void Skip()
    {
        last = std::chrono::steady_clock::now();
        lastWait = EngineWgpu::ProducerWaitMicros();
    }
    void Mark(const char* name)
    {
        const auto now = std::chrono::steady_clock::now();
        const double ms = std::chrono::duration<double, std::milli>(now - last).count();
        const uint64_t wait = EngineWgpu::ProducerWaitMicros();
        const double waitMs = double(wait - lastWait) / 1000.0;
        last = now;
        lastWait = wait;
        if (ms < 0.3)
            return;
        total += ms;
        waited += waitMs;
        char buffer[96];
        if (waitMs >= 0.3)
            std::snprintf(buffer, sizeof(buffer), "%s%s %.1f (wait %.1f)", parts.empty() ? "" : ", ", name, ms, waitMs);
        else
            std::snprintf(buffer, sizeof(buffer), "%s%s %.1f", parts.empty() ? "" : ", ", name, ms);
        parts += buffer;
    }
    ~EarthInstallTimes()
    {
        if (total >= 4.0)
            LOG_INFO(Graphics, "Earth main-thread installs: {:.1f} ms, {:.1f} of it waiting for the render thread ({})", total,
                     waited, parts);
    }
};
// PERF-PAGE-MEMO (2026-11-21, Altis): WGR_TERRAIN_PAGE_MEMO=0 = the per-re-centre recomputation before.
bool TerrainPageMemoEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("WGR_TERRAIN_PAGE_MEMO");
        return !(value && value[0] == '0');
    }();
    return enabled;
}

bool TerrainPageTimingsEnabled()
{
    static const bool enabled = [] {
        const char* value = std::getenv("WGR_TERRAIN_PAGE_TIMINGS");
        return value && value[0] == '1';
    }();
    return enabled;
}
using TerrainPageClock = std::chrono::steady_clock;
double TerrainPageElapsedMs(TerrainPageClock::time_point start)
{
    return std::chrono::duration<double, std::milli>(TerrainPageClock::now() - start).count();
}
} // namespace


// ---------------------------------------------------------------------------
// The geography word uploaded to the grass system (one R32Uint texel per land
// cell). Mirrored by GEO_* in grass/grass.wgsl -- change both together.
//
//   bits  0-14  GeographyInfo::packed, verbatim from Landscape (AITypes.hpp):
//               0-1 waterDepth, 2 full, 3 forestInner, 4 forestOuter, 5 road,
//               6 track, 7 slow, 8-9 howManyObjects, 10-11 howManyHardObjects,
//               12-14 gradient.
//   bit  15     GrassAuthoredCell -- this cell's clutter answer came from the
//               map's OWN per-texel LCA surface mask, so the two fields below
//               are meaningful. Clear on every OFP world and on any cell whose
//               material carries no authored mask; there the legacy per-layer
//               texture classification set bit 31 and these fields are 0.
//   bits 16-22  GrassCoverage, 0..127. The cell's authored clutter density,
//               scaled so the densest clutter character on this world is 127.
//               This is what makes Takistan's grass (character total 0.94) and
//               its desert (0.12) different fields rather than the same lawn.
//   bits 23-27  GrassSurfaceId, 0..30, with 31 = none/unclassified. A dense id
//               for the surface that dominates the cell. NOTHING consumes it
//               yet: it is what per-surface clutter VARIETY selects on, and it
//               costs nothing to carry now that the mask is being decoded.
//   bits 28-30  run count, 1..7 atlas layers from `first` (0 = no run: global mix).
//   bit  31     GrassTextureCell -- this cell can grow grass at all.
// ---------------------------------------------------------------------------
// Aliases: the values themselves live in TerrainWgpu.hpp so the Enfusion clutter
// bake in its own translation unit writes exactly the same word.
constexpr uint32_t GrassTextureCell = GrassGeo::TextureCell;
constexpr uint32_t GrassAuthoredCell = GrassGeo::AuthoredCell;
constexpr uint32_t GrassCoverageShift = GrassGeo::CoverageShift;
constexpr uint32_t GrassCoverageMask = GrassGeo::CoverageMask;
constexpr uint32_t GrassSurfaceShift = GrassGeo::SurfaceShift;
constexpr uint32_t GrassSurfaceMask = GrassGeo::SurfaceMask;
constexpr uint32_t GrassRunCountShift = GrassGeo::RunCountShift;
constexpr uint32_t GrassRunCountMask = GrassGeo::RunCountMask;

// The world's clutter atlas. 32 layers because a surface's clutter classes must
// occupy a CONTIGUOUS run -- that is what lets the shader select one with
// `first + hash*count` instead of walking a bitmask -- so the budget is the SUM
// of the per-surface lists, not their distinct union: Stratis needs 28 slots
// over 21 distinct classes, Takistan 25 over 10. 32 is also exactly what the
// 5-bit `first` field can address, and 7 what the 3-bit `count` field can
// (it said 8 until RFG-115: an 8-plant run packed to count 0, i.e. no run at all).
//
// 512 rather than 1024 square: this atlas feeds the MID ring only, the plates
// are 54-89% empty so a cropped sub-image carries what a whole 1024 plate did,
// and 32 layers at 512 is 42.7 MB against the 48 MB nine 1024 layers cost.
constexpr uint32_t GrassAtlasLayers = GrassGeo::AtlasLayers;
constexpr uint32_t GrassAtlasMaxRun = GrassGeo::AtlasMaxRun;
constexpr int GrassAtlasSize = GrassGeo::AtlasSize;
// Every bit this file writes on top of GeographyInfo, so a re-bake starts clean.
constexpr uint32_t GrassBakedMask =
    GrassTextureCell | GrassAuthoredCell | GrassCoverageMask | GrassSurfaceMask | GrassRunCountMask;

static bool ContainsNoCase(const char* text, const char* needle)
{
    if (text == nullptr || needle == nullptr || *needle == '\0')
    {
        return false;
    }
    const size_t needleLen = std::strlen(needle);
    for (const char* start = text; *start; ++start)
    {
        size_t i = 0;
        for (; i < needleLen && start[i]; ++i)
        {
            const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(start[i])));
            const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(needle[i])));
            if (a != b)
            {
                break;
            }
        }
        if (i == needleLen)
        {
            return true;
        }
    }
    return false;
}

// CWR/OFP terrain assets are mostly named in English or Czech.  Keep this
// strict: an unclassified texture must not grow procedural grass over desert,
// dirt, concrete, or rock.
//
// This is the LAST resort. Where the map's own CfgSurfaces is readable it is the
// authority (TerrainSurfaceCatalog); this only answers for data that names no
// surface class at all, and for Arma archives that ship no config we can parse.
static bool IsGrassSurfaceName(const char* name)
{
    return ContainsNoCase(name, "grass") || ContainsNoCase(name, "trava") || ContainsNoCase(name, "louka") ||
           ContainsNoCase(name, "meadow") || ContainsNoCase(name, "pasture");
}

static bool IsGrassTexture(const Texture* texture)
{
    if (texture == nullptr)
    {
        return false;
    }
    return IsGrassSurfaceName(texture->Name());
}

static bool EqualsNoCase(const char* a, const char* b)
{
    if (a == nullptr || b == nullptr)
    {
        return false;
    }
    for (; *a != '\0' && *b != '\0'; ++a, ++b)
    {
        if (tolower(static_cast<unsigned char>(*a)) != tolower(static_cast<unsigned char>(*b)))
        {
            return false;
        }
    }
    return *a == *b;
}

// Does this terrain texture resolve to a surface the GAME ITSELF calls grass?
//
// Operation Flashpoint's own CfgSurfaces answers this exactly, and names three
// grass classes and no others: Grass (`tn??????`), GrassAbel (`tt??????`) and
// GrassHigh (`tv??????`) -- measured over the retail CONFIG.BIN's 23 surface
// classes. Everon's terrain is pre-blended four-quadrant tiles of two-character
// codes, so `GetTextureQuadrants` gives a per-quadrant answer; a tile counts as
// grass-capable if any quadrant is one of the three.
//
// This exists because the name heuristic above matches NOTHING on Everon
// (`eden\tn`, `eden\pl`), which used to trip an "enable every layer" fallback and
// made sand, rock, forest floor and shore all grass-capable. `outResolved` reports
// whether the surface catalogue said anything at all about this texture, so that
// fallback can be kept for genuinely unclassifiable data instead of for data we
// simply were not reading.
static bool IsGrassSurfaceClass(const SurfaceInfo* const* quadrants, bool& outResolved)
{
    outResolved = false;
    if (quadrants == nullptr)
    {
        return false;
    }
    bool grass = false;
    for (int q = 0; q < 4; ++q)
    {
        const SurfaceInfo* surface = quadrants[q];
        if (surface == nullptr || surface->_class.GetLength() == 0)
        {
            continue;
        }
        outResolved = true;
        const char* cls = surface->_class.Data();
        if (EqualsNoCase(cls, "Grass") || EqualsNoCase(cls, "GrassAbel") || EqualsNoCase(cls, "GrassHigh"))
        {
            grass = true;
        }
    }
    return grass;
}

static float EnvFloat(const char* name, float fallback)
{
    const char* v = std::getenv(name);
    if (v == nullptr || *v == '\0')
    {
        return fallback;
    }
    return std::strtof(v, nullptr);
}

// The terrain's LCA mask is sampled once per land cell for grass placement. On
// Sahrani those cells are wide enough for a crisp 0-to-1 mask edge to read as a
// tiled lawn boundary. Keep the map's mask authoritative, but give the first
// ordinary-ground cell OUTSIDE an authored grass cell a sparse copy of its
// neighbour. The shader's stable coverage thinning turns that into a short,
// non-moving fringe rather than a new solid grass tile. Roads, water and hard
// object cells retain their exact exclusion, and we never fill a second cell.
//
// This is deliberately authored-mask-only: legacy worlds do not carry the
// surface/runs needed to preserve the correct local grass family.
static size_t FeatherAuthoredGrassEdges(std::vector<uint32_t>& geography, int width, float fraction)
{
    if (width < 3 || fraction <= 0.0f || geography.size() != static_cast<size_t>(width) * width)
    {
        return 0;
    }

    constexpr uint32_t HardExclusion = 0x00000c63u; // water, road/track and hard objects; mirrors grass.wgsl
    const std::vector<uint32_t> source = geography;
    size_t feathered = 0;
    for (int z = 1; z + 1 < width; ++z)
    {
        for (int x = 1; x + 1 < width; ++x)
        {
            const size_t index = static_cast<size_t>(z) * width + x;
            const uint32_t cell = source[index];
            if ((cell & GrassAuthoredCell) == 0 || (cell & HardExclusion) != 0)
            {
                continue;
            }

            // Fade the authored field's outermost full-density cell before
            // adding the sparse exterior fringe below. The two bands retain
            // the map's grass family but turn a 0/1 mask step into a visible
            // density ramp: dense field -> thinned edge -> sparse shoulder.
            if ((cell & GrassTextureCell) != 0)
            {
                bool atEdge = false;
                constexpr int dx[] = {-1, 1, 0, 0};
                constexpr int dz[] = {0, 0, -1, 1};
                for (int direction = 0; direction < 4; ++direction)
                {
                    const uint32_t neighbour = source[static_cast<size_t>(z + dz[direction]) * width + x + dx[direction]];
                    if ((neighbour & GrassTextureCell) == 0)
                    {
                        atEdge = true;
                        break;
                    }
                }
                if (atEdge)
                {
                    const uint32_t coverage = (cell & GrassCoverageMask) >> GrassCoverageShift;
                    const uint32_t softened = std::max(1u, static_cast<uint32_t>(std::lround(coverage * 0.68f)));
                    geography[index] = (cell & ~GrassCoverageMask) | ((softened << GrassCoverageShift) & GrassCoverageMask);
                    ++feathered;
                }
                continue;
            }

            uint32_t best = 0;
            uint32_t bestCoverage = 0;
            constexpr int dx[] = {-1, 1, 0, 0};
            constexpr int dz[] = {0, 0, -1, 1};
            for (int direction = 0; direction < 4; ++direction)
            {
                const uint32_t neighbour = source[static_cast<size_t>(z + dz[direction]) * width + x + dx[direction]];
                if ((neighbour & (GrassAuthoredCell | GrassTextureCell)) !=
                    (GrassAuthoredCell | GrassTextureCell))
                {
                    continue;
                }
                const uint32_t coverage = (neighbour & GrassCoverageMask) >> GrassCoverageShift;
                if (coverage > bestCoverage)
                {
                    best = neighbour;
                    bestCoverage = coverage;
                }
            }
            if (bestCoverage == 0)
            {
                continue;
            }

            const uint32_t coverage = std::max(1u, static_cast<uint32_t>(std::lround(bestCoverage * fraction)));
            uint32_t feather = cell & ~(GrassTextureCell | GrassCoverageMask | GrassSurfaceMask | GrassRunCountMask);
            feather |= GrassTextureCell;
            feather |= (coverage << GrassCoverageShift) & GrassCoverageMask;
            feather |= best & (GrassSurfaceMask | GrassRunCountMask);
            geography[index] = feather;
            ++feathered;
        }
    }
    return feathered;
}

// Modern worlds retain every authored placement even while their renderable
// Objects stream in around the camera. Roads therefore have a stable source
// before RoadNet/Object lists exist: the original placement rows and model
// table. Mark their hosting grass cells up front, so streamed `ca\\roads\\...`
// segments never receive blades. This is intentionally model-family-specific;
// it does not guess that ordinary hard scenery is a road.
static size_t ExcludeModernRoadPlacementsFromGrass(const Landscape& land, std::vector<uint32_t>& geography, int width,
                                                   size_t& roadPlacements)
{
    roadPlacements = 0;
    if (width < 1 || geography.size() != static_cast<size_t>(width) * width || land.GetLandGrid() <= 0.0f)
        return 0;

    const auto& models = land.ModernObjectModels();
    const auto& placements = land.ModernObjectPlacements();
    // Classify each model once, not the same path for every placement (over a
    // million on native Everon). Local to this upload, so no invalidation state.
    std::vector<bool> roadModels(models.size());
    for (size_t i = 0; i < models.size(); ++i)
        roadModels[i] = ContainsNoCase(models[i].Data(), "ca\\roads\\");
    if (std::none_of(roadModels.begin(), roadModels.end(), [](bool road) { return road; }))
        return 0;
    size_t excluded = 0;
    const float invGrid = land.GetInvLandGrid();
    for (const auto& placement : placements)
    {
        if (placement.modelIndex >= roadModels.size() || !roadModels[placement.modelIndex])
            continue;
        ++roadPlacements;
        const int x = std::clamp(static_cast<int>(std::floor(placement.rows[9] * invGrid)), 0, width - 1);
        const int z = std::clamp(static_cast<int>(std::floor(placement.rows[11] * invGrid)), 0, width - 1);
        uint32_t& cell = geography[static_cast<size_t>(z) * width + x];
        if ((cell & GrassTextureCell) != 0)
        {
            cell &= ~GrassTextureCell;
            ++excluded;
        }
    }
    return excluded;
}

static bool IsTerrainPageTextureName(const char* name)
{
    // These are world-tile assets, not general material textures. Restricting
    // eviction to this family avoids invalidating a retained object material
    // that happens to share a normal surface albedo with the ground.
    return ContainsNoCase(name, "\\layers\\") || ContainsNoCase(name, "/layers/") ||
           ContainsNoCase(name, "_lca.") || ContainsNoCase(name, "_lco.");
}

TerrainWgpu::TerrainWgpu(EngineWgpu& engine, WgrRenderer* renderer) : _engine(engine), _renderer(renderer)
{
    if (EarthStreaming::Enabled())
    {
        _earthStream = std::make_unique<EarthTerrainStream>();
        if(const char* manifest=std::getenv("POSEIDON_EARTH_WORLDGEN_MANIFEST");manifest&&*manifest)
            _earthWorldgen=std::make_unique<EarthWorldgen>(std::filesystem::u8path(manifest));
        const char* cache=std::getenv("POSEIDON_EARTH_CACHE");
        // A configured imagery provider (providers.cfg / env) streams detail everywhere and, when no
        // NASA overview is installed, supplies the globe image too.
        std::unique_ptr<EarthImageryTiles> provider;
        if(cache && *cache)
        {
            provider=std::make_unique<EarthImageryTiles>(std::filesystem::u8path(cache),
                EarthProviders::Load(std::filesystem::u8path(cache)).Imagery(),"globe overview");
            if(!provider->Enabled()) provider.reset();
        }
        if(const char* image=std::getenv("POSEIDON_EARTH_IMAGERY");image && *image && std::filesystem::exists(std::filesystem::u8path(image)))
            _earthImageryPath=image;
        else if(provider)
        {
            const auto overview=provider->Overview().u8string();
            _earthImageryPath.assign(overview.begin(),overview.end());
            // Incomplete this time (network): the NASA overview, when the launcher cached it, beats a plain globe.
            if(_earthImageryPath.empty())
            {
                const auto nasa=(std::filesystem::u8path(cache)/"blue-marble-june-5400.jpg").u8string();
                if(std::filesystem::exists(std::filesystem::u8path(cache)/"blue-marble-june-5400.jpg"))
                    _earthImageryPath.assign(nasa.begin(),nasa.end());
            }
            LOG_INFO(Graphics, "Earth imagery provider '{}': overview {}", provider->Source().id,
                     _earthImageryPath.empty() ? "unavailable (plain globe)" : _earthImageryPath.c_str());
            // the on-screen credit line (EarthCredits.hpp; FABLEFLIGHT WP3 brought it in for Google's tiles)
            if(!provider->Source().attribution.empty())
                EarthStreaming::Credits().Set("0 imagery", "Imagery: " + provider->Source().attribution);
        }
        const char* surface=std::getenv("POSEIDON_EARTH_SURFACE");
        if(cache && *cache && !_earthImageryPath.empty() && ((surface && std::strcmp(surface,"1")==0) || provider))
        {
            _earthSurface=std::make_unique<EarthSurfaceStream>(std::filesystem::u8path(cache),std::filesystem::u8path(_earthImageryPath));
            // The forest scan of the imagery (~200 ms) runs on the surface worker with each window's final
            // atlas; the main thread only places the trees it found.
            _earthSurface->SetDerive([](const EarthTerrainStream::Patch& patch,const EarthSurfaceStream::Window& window,
                                        const std::vector<uint8_t>& pixels){return std::any(EarthCanopyTrees(patch,window,pixels));});
            // Start fetching the start place's imagery now, while the mission is still loading: the window
            // a camera at the origin and the start altitude will ask for (Prefetch in the Earth draw names
            // it again, exactly, from the first frame on).
            const auto start = EarthStreaming::GetLocation();
            const auto detail = Earth::SelectNearDetail(start.altitude, Earth::NearDetail::Coarse);
            const float grid = Earth::NearGrid(detail), stride = Earth::NearRecenter(grid);
            EarthSurfaceStream::Window w;
            w.latitude = start.latitude;
            w.longitude = start.longitude;
            w.x = w.z = Earth::CenterCell(EarthStreaming::CameraAnchor, stride) * stride - Earth::NearHalfWindow(grid);
            w.span = 256.0f * grid;
            w.revision = start.revision;
            w.horizonRadius = Earth::HorizonRadius(start.altitude);
            _earthSurface->Prefetch({w});
        }
        if(cache && *cache && EarthTileCache::Enabled())
        {
            _earthTiles=std::make_unique<EarthTileCache>(_renderer,std::filesystem::u8path(cache));
            if(!_earthTiles->Ready()) _earthTiles.reset();
            else _engine.SetEarthTiles(_earthTiles->Atlas(),_earthTiles->Lookup());
            // the ground from the elevation pyramid (docs/earth-elevation-pyramid.md), on the tile pyramid's imagery
            if(_earthTiles && EarthGroundNodes::Enabled())
            {
                _earthGround=std::make_unique<EarthGroundNodes>(_engine,_renderer,std::filesystem::u8path(cache));
                if(!_earthGround->Ready()) _earthGround.reset();
            }
        }
        if(const char* buildings=std::getenv("POSEIDON_EARTH_BUILDINGS");buildings && std::strcmp(buildings,"1")==0)
        {
            if(const char* cache=std::getenv("POSEIDON_EARTH_CACHE");cache && *cache)
                _earthBuildings=std::make_unique<EarthBuildingStream>(std::filesystem::u8path(cache));
        }
        if(const char* features=std::getenv("POSEIDON_EARTH_FEATURES");features && std::strcmp(features,"1")==0)
        {
            if(const char* cache=std::getenv("POSEIDON_EARTH_CACHE");cache && *cache)
                _earthFeatures=std::make_unique<EarthFeatureStream>(std::filesystem::u8path(cache));
        }
        // FABLEFLIGHT WP3: Google Photorealistic 3D Tiles, only with WGR_EARTH_PHOTO3D=1 AND the player's own key
        // (POSEIDON_EARTH_PHOTO3D_KEY or providers.cfg photo3d_key); without a key: nothing, not one request.
        if(EarthPhoto3D::Wanted())
        {
            const char* cache=std::getenv("POSEIDON_EARTH_CACHE");
            const std::string key=EarthPhoto3D::Key(std::filesystem::u8path(cache?cache:""));
            if(key.empty())
                LOG_INFO(Graphics,"Earth photo 3D tiles: WGR_EARTH_PHOTO3D=1 but no Map Tiles API key (POSEIDON_EARTH_PHOTO3D_KEY or "
                                  "photo3d_key in providers.cfg); off");
            else
            {
                const char* detail=std::getenv("WGR_EARTH_PHOTO3D_DETAIL");
                _earthPhoto=std::make_unique<EarthPhoto3D>(key,detail?std::atoi(detail):1);
            }
        }
        LOG_INFO(Graphics, "Earth terrain prototype enabled: adaptive 6.4/25.6km resident ground plus curved horizon");
    }
    _baseMult = EnvFloat("WGR_TERRAIN_LOD_BASE", 4.0f);
    _lodRatio = EnvFloat("WGR_TERRAIN_LOD_RATIO", 2.0f);
    _morphRegion = std::clamp(EnvFloat("WGR_TERRAIN_MORPH", 0.50f), 0.05f, 1.0f);
    // >1 extends terrain past the map edges (clamped edge heights) to complement the
    // infinite ocean; 1 = map only. Defaults to match the water extent (WGR_WATER_EXTENT)
    // so seabed underlies the whole transparent ocean with no seam at the old map edge.
    _extentFactor = std::max(1.0f, EnvFloat("WGR_TERRAIN_EXTENT", 3.0f));
    // Startup-only A/B control. Infinite-far wgpu water already covers this tree;
    // opaque terrain must remain beneath it and behind visible distant objects.
    _backgroundCoverage = EnvFloat("WGR_TERRAIN_BACKGROUND", 1.0f) != 0.0f;
    _terrainPageRadius = std::max(8, static_cast<int>(EnvFloat("WGR_TERRAIN_PAGE_RADIUS_CELLS", 64.0f)));
    _terrainPageLayerBudget = static_cast<uint32_t>(std::clamp(
        static_cast<int>(EnvFloat("WGR_TERRAIN_PAGE_LAYERS", 1024.0f)), 64,
        static_cast<int>(WGR_TERRAIN_MAX_GROUND_LAYERS)));
}

// Whole-world trees as the game's own tree models: every OSM tree (and every tree scattered over an
// OSM forest) becomes a retained instance of an OFP tree from the player's install, chosen by the tree's
// geographic seed and its latitude (conifers toward the boreal belt, stone pines and figs in the
// Mediterranean), at its natural size give or take 15%. False (and nothing placed) when the models
// are unavailable -- Demo data, the GPU-driven path off, WGR_EARTH_TREE_MODELS=0 -- and the coarse
// batch with the procedural detail tier carries the trees instead.
// what UploadEarthGrass reads of a surface atlas (kept out of the header)
struct EarthSurfaceStreamAtlasRef
{
    const EarthSurfaceStream::Window& window;
    const std::vector<uint8_t>& pixels;
};

// Whole World grass. The grass stands on the near patch (its heights, its grid) and grows where the
// satellite atlas shows meadow: green dominant and neither the dark green of a forest canopy nor the
// grey of road, roof and rock, the blue of water or the white of snow; dry grass and stubble (yellow
// green) count too. Read per 3 m cell from the near atlas through its own chart (NearUv), so the mask
// lies exactly under the imagery the ground is drawn with. WGR_EARTH_GRASS=0 keeps the earth bare.
float TerrainWgpu::UploadEarthGroundClasses(const EarthTerrainStream::Patch& patch)
{
    constexpr uint32_t HmN = 257, N = 128;
    EarthLandCover* landCover = EarthLandCover::Get();
    if (!landCover || !_engine.EarthGroundMaterialsOn() || !(patch.gridMetres > 0))
        return 1.0f; // nothing to wait for
    const double span = patch.gridMetres * double(HmN - 1);
    std::vector<std::pair<double, double>> points(size_t(N) * N);
    for (uint32_t j = 0; j < N; ++j)
        for (uint32_t i = 0; i < N; ++i)
        {
            const auto geo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, patch.x + (i + 0.5) * span / N,
                                              patch.z + (j + 0.5) * span / N);
            points[size_t(j) * N + i] = {geo.latitude, geo.longitude};
        }
    std::vector<EarthLandCover::Class> cover;
    landCover->PeekMany(points, cover);
    // layer weights (grass, soil, paved, bare) per WorldCover class; water, snow and unknown stay zero (the
    // photo's own colour decides there)
    std::vector<uint8_t> rgba(size_t(N) * N * 4, 0);
    // EARTH-GROUND2 (WGR_EARTH_GROUND2 set at all): forest, cropland, built-up, grassland
    const bool ground2 = !(std::getenv("WGR_EARTH_GROUND2") && std::getenv("WGR_EARTH_GROUND2")[0] == '0'); // default on (owner 2026-11-29)
    std::vector<uint8_t> rgba2(ground2 ? size_t(N) * N * 4 : 0, 0);
    size_t known = 0;
    for (size_t k = 0; k < cover.size() && k < size_t(N) * N; ++k)
    {
        uint8_t w[4] = {0, 0, 0, 0};
        switch (cover[k])
        {
        case EarthLandCover::Trees: w[0] = 110; w[1] = 145; break; // forest floor: soil and some green
        case EarthLandCover::Shrubland: w[0] = 128; w[1] = 127; break;
        case EarthLandCover::Grassland: case EarthLandCover::Moss: w[0] = 255; break;
        case EarthLandCover::Cropland: w[0] = 70; w[1] = 185; break;
        case EarthLandCover::BuiltUp: w[2] = 200; w[1] = 55; break;
        case EarthLandCover::Bare: w[3] = 255; break;
        case EarthLandCover::Wetland: case EarthLandCover::Mangroves: w[0] = 170; w[1] = 85; break;
        default: break;
        }
        known += (w[0] | w[1] | w[2] | w[3]) != 0;
        std::memcpy(&rgba[k * 4], w, 4);
        if (ground2)
        {
            uint8_t* o = &rgba2[k * 4];
            switch (cover[k])
            {
            case EarthLandCover::Trees: o[0] = 255; break;
            case EarthLandCover::Cropland: o[1] = 255; break;
            case EarthLandCover::BuiltUp: o[2] = 255; break;
            case EarthLandCover::Grassland: case EarthLandCover::Moss: case EarthLandCover::Shrubland:
            case EarthLandCover::Wetland: case EarthLandCover::Mangroves: o[3] = 255; break;
            default: break;
            }
        }
    }
    // EARTH-GROUND3 (after SmartImposter's World::ground_mask, MIT; see THIRD_PARTY_NOTICES.md): the biome mask the
    // layer rules read -- R canopy cover (WorldCover trees, spread over ~2 cells: crowns overhang their 10 m pixel),
    // G water proximity (1 at open water, 0 from ~60 m), B curvature (0.5 flat, > 0.5 convex ridges, < 0.5 hollows;
    // from the patch heights over ~12 m), A wet soil (wetland, mangrove, moss and lichen). Always built while GROUND2
    // is, so the per-frame switch (WGR_EARTH_GROUND3) can A/B it in one launch.
    std::vector<uint8_t> rgba3(ground2 ? size_t(N) * N * 4 : 0, 0);
    if (ground2 && cover.size() >= size_t(N) * N)
    {
        const auto at = [&](int i, int j) { return cover[size_t(std::clamp(j, 0, int(N) - 1)) * N + size_t(std::clamp(i, 0, int(N) - 1))]; };
        // water distance in cells (two-pass chamfer)
        std::vector<float> dist(size_t(N) * N, 1e9f);
        for (uint32_t k = 0; k < N * N; ++k)
            if (cover[k] == EarthLandCover::Water)
                dist[k] = 0.0f;
        for (int pass = 0; pass < 2; ++pass)
            for (int jj = 0; jj < int(N); ++jj)
                for (int ii = 0; ii < int(N); ++ii)
                {
                    const int i = pass ? int(N) - 1 - ii : ii, j = pass ? int(N) - 1 - jj : jj, d = pass ? 1 : -1;
                    float& v = dist[size_t(j) * N + i];
                    if (i + d >= 0 && i + d < int(N)) v = std::min(v, dist[size_t(j) * N + i + d] + 1.0f);
                    if (j + d >= 0 && j + d < int(N)) v = std::min(v, dist[size_t(j + d) * N + i] + 1.0f);
                    if (i + d >= 0 && i + d < int(N) && j + d >= 0 && j + d < int(N))
                        v = std::min(v, dist[size_t(j + d) * N + i + d] + 1.4142f);
                }
        const double cellM = span / double(N);
        const bool heights = patch.heights.size() == size_t(HmN) * HmN;
        const auto hAt = [&](double fx, double fz) // fx, fz in heixels
        {
            const int i = std::clamp(int(std::lround(fx)), 0, int(HmN) - 1), j = std::clamp(int(std::lround(fz)), 0, int(HmN) - 1);
            return double(patch.heights[size_t(j) * HmN + i]);
        };
        for (uint32_t j = 0; j < N; ++j)
            for (uint32_t i = 0; i < N; ++i)
            {
                uint8_t* o = &rgba3[(size_t(j) * N + i) * 4];
                float trees = 0.0f, wsum = 0.0f;
                for (int dj = -2; dj <= 2; ++dj)
                    for (int di = -2; di <= 2; ++di)
                    {
                        const float w = 1.0f / (1.0f + float(di * di + dj * dj));
                        trees += w * (at(int(i) + di, int(j) + dj) == EarthLandCover::Trees ? 1.0f : 0.0f);
                        wsum += w;
                    }
                o[0] = uint8_t(std::lround(255.0f * trees / wsum));
                const float metres = dist[size_t(j) * N + i] * float(cellM);
                o[1] = uint8_t(std::lround(255.0f * std::clamp(1.0f - metres / 60.0f, 0.0f, 1.0f)));
                float curv = 0.0f;
                if (heights)
                {
                    // Laplacian over +-r heixels (~12 m): negative on ridges (convex)
                    const double r = std::max(1.0, 12.0 / double(patch.gridMetres));
                    const double cx = (i + 0.5) * double(HmN - 1) / N, cz = (j + 0.5) * double(HmN - 1) / N;
                    const double lap = hAt(cx + r, cz) + hAt(cx - r, cz) + hAt(cx, cz + r) + hAt(cx, cz - r) - 4.0 * hAt(cx, cz);
                    curv = float(-lap / (r * double(patch.gridMetres)) * 8.0); // ~0.5 m over 12 m saturates
                }
                o[2] = uint8_t(std::lround(255.0f * std::clamp(0.5f + 0.5f * curv, 0.0f, 1.0f)));
                const auto c = cover[size_t(j) * N + i];
                o[3] = (c == EarthLandCover::Wetland || c == EarthLandCover::Mangroves || c == EarthLandCover::Moss) ? 255 : 0;
            }
    }
    _engine.SetEarthGroundClasses(rgba.data(), N, float(patch.x), float(patch.z), float(span),
                                  ground2 ? rgba2.data() : nullptr, rgba3.empty() ? nullptr : rgba3.data());
    const double share = double(known) / double(cover.empty() ? 1 : cover.size());
    LOG_INFO(Graphics, "Earth ground classes: WorldCover known on {:.0f}% of the near patch ({:.1f} km)", 100.0 * share,
             span / 1000.0);
    return float(share);
}

bool TerrainWgpu::UploadEarthGrass(const EarthTerrainStream::Patch& patch, const EarthSurfaceStreamAtlasRef& atlas)
{
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_EARTH_GRASS");
        return !(v && v[0] == '0');
    }();
    constexpr uint32_t HmN = 257, GeoN = 512;
    const int size = EarthSurfaceStream::AtlasSize;
    if (!enabled || patch.heights.size() != size_t(HmN) * HmN || atlas.pixels.size() < size_t(size) * size * 4 ||
        !(patch.gridMetres > 0))
        return false;
    const float span = patch.gridMetres * float(HmN - 1), cell = span / float(GeoN);
    std::vector<uint32_t> geography(size_t(GeoN) * GeoN, 0);
    size_t grass = 0;
    // ESA WorldCover rules out what is certainly not meadow -- built-up, bare ground, snow, water -- where the
    // imagery's green reads roofs, tarmac, rock and shallow water as grass. A coarse grid (WorldCover is 10 m),
    // from disk only (Peek: a block not there yet is fetched for the next patch); unknown places keep the colour.
    constexpr uint32_t CoverN = 128;
    std::vector<EarthLandCover::Class> cover;
    if (EarthLandCover* landCover = EarthLandCover::Get())
    {
        std::vector<std::pair<double, double>> points(size_t(CoverN) * CoverN);
        for (uint32_t j = 0; j < CoverN; ++j)
            for (uint32_t i = 0; i < CoverN; ++i)
            {
                const auto geo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, patch.x + (i + 0.5) * span / CoverN,
                                                  patch.z + (j + 0.5) * span / CoverN);
                points[size_t(j) * CoverN + i] = {geo.latitude, geo.longitude};
            }
        landCover->PeekMany(points, cover);
    }
    size_t ruledOut = 0;
    for (uint32_t j = 0; j < GeoN; ++j)
        for (uint32_t i = 0; i < GeoN; ++i)
        {
            const double x = patch.x + (i + 0.5) * cell, z = patch.z + (j + 0.5) * cell;
            const auto uv = EarthSurfaceStream::NearUv(EarthSurfaceStream::LocalUv(atlas.window, x, z));
            if (!(uv.x >= 0 && uv.x < 1 && uv.y >= 0 && uv.y < 1))
                continue;
            const size_t k = (size_t(uv.y * size) * size + size_t(uv.x * size)) * 4;
            const float r = atlas.pixels[k] / 255.0f, g = atlas.pixels[k + 1] / 255.0f, b = atlas.pixels[k + 2] / 255.0f;
            const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
            const bool meadow = g >= r * 0.95f && g >= b * 1.12f && lum > 0.16f && lum < 0.75f;
            const bool dry = r >= g && g >= b * 1.15f && r - g < 0.12f && lum > 0.28f && lum < 0.75f;
            // diagnostic: WGR_EARTH_GRASS_ALL=1 grows grass on every cell, to tell the mask from the placement
            static const bool all = std::getenv("WGR_EARTH_GRASS_ALL") != nullptr;
            if (!all && !cover.empty())
            {
                const auto c = cover[size_t(j * CoverN / GeoN) * CoverN + i * CoverN / GeoN];
                if (c == EarthLandCover::BuiltUp || c == EarthLandCover::Bare || c == EarthLandCover::Snow ||
                    c == EarthLandCover::Water)
                {
                    ruledOut += meadow || dry;
                    continue;
                }
                // Under a closed canopy the imagery shows the crowns, and a leafless or dead stand (Riddagshausen's
                // Buchhorst, the Harz spruce) reads as meadow green: 85 % of a forested patch carried a full meadow
                // of blades through the wood (2026-11-29). On WorldCover's tree class only bright, plainly grassy
                // pixels -- clearings, rides, the sunny edge -- grow grass; the forest floor is the ground layer's.
                if (c == EarthLandCover::Trees && !(meadow && lum > 0.26f && g >= r * 1.08f))
                {
                    ruledOut += meadow || dry;
                    continue;
                }
            }
            if (meadow || dry || all)
            {
                geography[size_t(j) * GeoN + i] = 0x80000000u;
                ++grass;
            }
        }
    EngineWgpu::AcquireProducerWindow("Earth grass ground");
    wgr_grass_set_earth_ground(WGR_OWNED(_renderer), patch.x, patch.z, patch.gridMetres, HmN, patch.heights.data(), cell, GeoN,
                               geography.data(), 0.0f);
    const auto [lo, hi] = std::minmax_element(patch.heights.begin(), patch.heights.end());
    LOG_INFO(Graphics, "Earth grass: {:.0f}% of the near patch ({:.1f} km from {:.0f}, {:.0f}; {:.1f} m cells; ground {:.0f}..{:.0f} m) reads as meadow in the imagery; {:.0f}% more ruled out by WorldCover (built-up, bare, snow, water, closed canopy)",
             100.0 * double(grass) / double(geography.size()), span / 1000.0f, patch.x, patch.z, cell, *lo, *hi,
             100.0 * double(ruledOut) / double(geography.size()));
    return true;
}

// Forest where the satellite atlas shows it. OSM maps most big forests as multipolygon relations,
// which the cached ways do not carry, so whole wooded slopes stood bare; the near atlas shows every
// canopy. A tree every ~7 m (jittered by a geographic hash, so the stand is the same from any frame)
// where the pixel is canopy: dark, green over red and blue, not water. Cliffs steeper than 45 degrees
// stay bare. Nearest the patch centre first, at most MaxForestTrees.
std::vector<EarthFeatureStream::TreeInstance> TerrainWgpu::EarthCanopyTrees(const EarthTerrainStream::Patch& patch,
    const EarthSurfaceStream::Window& window, const std::vector<uint8_t>& pixels)
{
    std::vector<EarthFeatureStream::TreeInstance> trees;
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_EARTH_CANOPY_TREES");
        return !(v && v[0] == '0');
    }();
    constexpr int HmN = 257;
    const int size = EarthSurfaceStream::AtlasSize;
    if (!enabled || patch.heights.size() != size_t(HmN) * HmN || pixels.size() < size_t(size) * size * 4 ||
        !(patch.gridMetres > 0))
        return trees;
    const auto height = [&](double x, double z, double& slope)
    {
        const double fx = std::clamp((x - patch.x) / patch.gridMetres, 0.0, HmN - 1.001),
                     fz = std::clamp((z - patch.z) / patch.gridMetres, 0.0, HmN - 1.001);
        const int ix = int(fx), iz = int(fz);
        const double tx = fx - ix, tz = fz - iz;
        const auto at = [&](int i, int j) { return double(patch.heights[size_t(j) * HmN + i]); };
        const double a = at(ix, iz), b = at(ix + 1, iz), c = at(ix, iz + 1), d = at(ix + 1, iz + 1);
        slope = std::hypot((b - a) * (1 - tz) + (d - c) * tz, (c - a) * (1 - tx) + (d - b) * tx) / patch.gridMetres;
        return (a * (1 - tx) + b * tx) * (1 - tz) + (c * (1 - tx) + d * tx) * tz;
    };
    const double span = patch.gridMetres * (HmN - 1), step = EarthFeatureStream::ForestSpacing;
    const double cx = patch.x + span * 0.5, cz = patch.z + span * 0.5;
    // Where the forest is: ESA WorldCover's tree class (EarthLandCover) confirmed by the imagery when the land
    // cover can be had, else the imagery's colour alone, which also took dark water, dark grass and shadow for
    // forest (Helgoland, bare grass and cliffs, stood under a spruce forest). Shrubland gets a sparse fifth.
    EarthLandCover* cover = EarthLandCover::Get();
    unsigned fromCover = 0, fromColour = 0;
    for (double z = patch.z + step * 0.5; z < patch.z + span; z += step)
        for (double x = patch.x + step * 0.5; x < patch.x + span; x += step)
        {
            const auto geo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, x, z);
            const uint64_t cellSeed = EarthTrees::GeographicSeed(std::round(geo.latitude * 16000.0) / 16000.0,
                                                                 std::round(geo.longitude * 16000.0) / 16000.0);
            const double px = x + (double((cellSeed >> 8) & 0xffff) / 65535.0 - .5) * step * .8,
                         pz = z + (double((cellSeed >> 24) & 0xffff) / 65535.0 - .5) * step * .8;
            const auto uv = EarthSurfaceStream::NearUv(EarthSurfaceStream::LocalUv(window, px, pz));
            if (!(uv.x >= 0 && uv.x < 1 && uv.y >= 0 && uv.y < 1))
                continue;
            const auto pointGeo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, px, pz);
            const auto landClass = cover ? cover->At(pointGeo.latitude, pointGeo.longitude) : EarthLandCover::Unknown;
            const size_t k = (size_t(uv.y * size) * size + size_t(uv.x * size)) * 4;
            const float r = pixels[k] / 255.0f, g = pixels[k + 1] / 255.0f, b = pixels[k + 2] / 255.0f;
            const float lum = 0.299f * r + 0.587f * g + 0.114f * b;
            bool canopy = false;
            if (landClass != EarthLandCover::Unknown)
            {
                // WorldCover's tree class is a 10 m pixel with at least 10 % canopy: one garden tree marks it,
                // and a tree every 7 m there made a forest of Helgoland's town. The class says where trees can
                // be; the imagery, looking like vegetation (a looser test than below: autumn, shade, conifers
                // under snow), says whether this one is.
                const bool vegetation = lum > 0.03f && lum < 0.3f && g >= r * 0.9f && g >= b * 0.9f;
                canopy = vegetation && (landClass == EarthLandCover::Trees || landClass == EarthLandCover::Mangroves ||
                                        (landClass == EarthLandCover::Shrubland && (cellSeed >> 40) % 5 == 0));
                fromCover += canopy;
            }
            else
            {
                canopy = lum > 0.04f && lum < 0.2f && g >= r * 0.98f && g >= b * 0.98f && b < g * 1.05f;
                fromColour += canopy;
            }
            if (!canopy)
                continue;
            double slope = 0;
            const double y = height(px, pz, slope);
            if (slope > 1.0)
                continue;
            // Never in the sea: dark green water passes the colour test above. With the sea floor real
            // (EarthTerrainStream::WithSeaDepth) such trees stood on the bed and rose out of the water --
            // a spruce forest around Helgoland.
            if (y < -Earth::CurvatureDrop(px, pz) + 0.5)
                continue;
            const auto treeGeo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, px, pz);
            trees.push_back({float(px), float(y), float(pz), 9.0f, EarthTrees::GeographicSeed(treeGeo.latitude, treeGeo.longitude),
                             treeGeo.latitude});
        }
    std::sort(trees.begin(), trees.end(), [&](const auto& a, const auto& b)
              { return Square(a.x - cx) + Square(a.z - cz) < Square(b.x - cx) + Square(b.z - cz); });
    if (trees.size() > EarthFeatureStream::MaxForestTrees)
        trees.resize(EarthFeatureStream::MaxForestTrees);
    LOG_INFO(Graphics, "Earth canopy: {} trees on the near patch ({} from WorldCover land cover, {} from the imagery's colour)",
             trees.size(), fromCover, fromColour);
    return trees;
}

// The model tier's species, by the tree's geographic seed and its latitude (conifers toward the boreal belt, stone
// pines and figs in the Mediterranean).
static const char* const kEarthBroadleaf[] = {"data3d\\str buk.p3d", "data3d\\str dub.p3d", "data3d\\str lipa.p3d",
                                              "data3d\\str javor.p3d", "data3d\\str kastan.p3d", "data3d\\str briza.p3d",
                                              "data3d\\str habr.p3d", "data3d\\str dub jiny.p3d", "data3d\\str_topol.p3d"};
static const char* const kEarthConifer[] = {"data3d\\str smrk.p3d", "data3d\\str smrk vysoky.p3d", "data3d\\str jedle.p3d",
                                            "data3d\\str smrk dvoj.p3d", "data3d\\str borovice.p3d"};
static const char* const kEarthMediterranean[] = {"data3d\\str_pinie.p3d", "data3d\\str borovice.p3d",
                                                  "data3d\\str_fikovnik.p3d", "data3d\\str dub.p3d", "data3d\\str kastan.p3d"};
static const char* EarthTreeModelFor(const EarthFeatureStream::TreeInstance& t)
{
    const uint64_t s = t.seed;
    const float lat = float(std::fabs(t.latitude));
    const float conifers = std::clamp((lat - 38.0f) / 22.0f, 0.0f, 0.85f);
    const float pick = float((s >> 8) & 0xffff) / 65535.0f;
    if (lat < 42.0f)
        return kEarthMediterranean[(s >> 24) % std::size(kEarthMediterranean)];
    if (pick < conifers)
        return kEarthConifer[(s >> 24) % std::size(kEarthConifer)];
    return kEarthBroadleaf[(s >> 24) % std::size(kEarthBroadleaf)];
}

// EARTH-LOAD-TREES (gap 2): every model the latitude band can pick is requested from the task pool the moment the
// Whole World draws (north of 42 degrees always the same 14), and one is installed a frame.
// WGR_EARTH_TREE_PRELOAD=0: the old synchronous loads inside the placement.
void TerrainWgpu::PumpEarthTreePreload(double latitude)
{
    static const bool enabled = []
    {
        const char* models = std::getenv("WGR_EARTH_TREE_MODELS");
        const char* preload = std::getenv("WGR_EARTH_TREE_PRELOAD");
        return !(models && models[0] == '0') && !(preload && preload[0] == '0');
    }();
    if (!enabled)
        return;
    const int band = std::fabs(latitude) < 42.0 ? 1 : 2;
    if (!_earthTreePreload)
    {
        _earthTreePreload = std::make_unique<AsyncModelPreload>();
        _earthTreePreloadBand = 0;
    }
    if (band != _earthTreePreloadBand)
    {
        _earthTreePreloadBand = band;
        std::vector<std::string> names;
        const auto add = [&](const char* const* list, size_t n)
        {
            for (size_t i = 0; i < n; ++i)
                if (std::find(names.begin(), names.end(), std::string(list[i])) == names.end())
                    names.emplace_back(list[i]);
        };
        if (band == 1)
            add(kEarthMediterranean, std::size(kEarthMediterranean));
        else
        {
            add(kEarthBroadleaf, std::size(kEarthBroadleaf));
            add(kEarthConifer, std::size(kEarthConifer));
        }
        _earthTreePreload->Request(names);
        _earthTreePreloadAt = std::chrono::steady_clock::now();
        // their registration reads a 20-40 MB cluster-LOD entry each on this thread: read them ahead meanwhile
        if (!_earthClusterPrefetch.valid() ||
            _earthClusterPrefetch.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            _earthClusterPrefetch = std::async(std::launch::async, [names]
            {
                size_t n = 0;
                for (const auto& name : names)
                    n += render::cluster::PrefetchNamed(name) ? 1 : 0;
                LOG_INFO(Graphics, "Earth tree models: {} of {} cluster-LOD entries read ahead", n, names.size());
            });
        LOG_INFO(Graphics, "Earth tree models: {} requested from the task pool (latitude {:.1f})", names.size(), latitude);
    }
    if (_earthTreePreload->InstallReady())
        EngineWgpu::AcquireProducerWindow("Earth tree model"); // the install registers the model with the renderer
    const bool installed = _earthTreePreload->Pump(1) > 0;
    if (installed && _earthTreePreload->Idle())
        render::cluster::DropPrefetched(); // what no registration took (a model already resident) is not kept
    if (installed && _earthTreePreload->Idle() && _earthTreeModelsWaiting)
    {
        const auto began = std::chrono::steady_clock::now();
        RefreshEarthTreeModels();
        LOG_INFO(Graphics, "Earth tree models: the waiting placement went in once the models were resident ({:.1f} ms)",
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count());
    }
}

// EARTH-LOAD-TREES (gap 3): the near patch's canopy trees and grass from ESA WorldCover alone (after SmartImposter's
// forest.rs grow_tile, MIT: a candidate every few metres kept with the tree fraction around it). Run on a worker the
// moment WorldCover covers the patch -- 0.15 s after a warm relocation, against 4.4 s for the window's final
// imagery, which the trees and grass used to wait for. The imagery is not read, so nothing moves when it arrives.
// The candidates are EarthCanopyTrees' (the same 7 m jittered grid and seeds), so a forest keeps its trees.
TerrainWgpu::EarthCoverPlacement TerrainWgpu::BuildEarthCoverPlacement(std::shared_ptr<const EarthTerrainStream::Patch> patchPtr,
                                                                       uint64_t revision)
{
    const auto t0 = std::chrono::steady_clock::now();
    EarthCoverPlacement out;
    const EarthTerrainStream::Patch& patch = *patchPtr;
    out.generation = patch.generation;
    out.revision = revision;
    constexpr int HmN = 257, CN = 256, GeoN = 512;
    EarthLandCover* landCover = EarthLandCover::Get();
    if (!landCover || patch.heights.size() != size_t(HmN) * HmN || !(patch.gridMetres > 0))
        return out;
    const double span = patch.gridMetres * double(HmN - 1), cellC = span / CN;
    std::vector<std::pair<double, double>> points(size_t(CN) * CN);
    for (int j = 0; j < CN; ++j)
        for (int i = 0; i < CN; ++i)
        {
            const auto geo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, patch.x + (i + 0.5) * cellC,
                                              patch.z + (j + 0.5) * cellC);
            points[size_t(j) * CN + i] = {geo.latitude, geo.longitude};
        }
    std::vector<EarthLandCover::Class> cover;
    landCover->PeekMany(points, cover); // what is not on disk yet is fetched for the next try
    if (cover.size() != points.size())
        return out;
    size_t unknown = 0;
    for (const auto c : cover)
        unknown += c == EarthLandCover::Unknown;
    out.known = 1.0f - float(unknown) / float(cover.size());
    if (out.known < 0.6f)
        return out; // not yet: the imagery path, or the next try (a later try adds what arrived meanwhile)
    out.ready = true;
    const auto classAt = [&](int i, int j)
    { return cover[size_t(std::clamp(j, 0, CN - 1)) * CN + size_t(std::clamp(i, 0, CN - 1))]; };
    // the tree share of each cover cell's 5 x 5 neighbourhood (~31 m), as a summed-area table
    std::vector<uint32_t> sat(size_t(CN + 1) * (CN + 1), 0);
    for (int j = 0; j < CN; ++j)
        for (int i = 0; i < CN; ++i)
        {
            const auto c = cover[size_t(j) * CN + i];
            const uint32_t t = (c == EarthLandCover::Trees || c == EarthLandCover::Mangroves) ? 1u : 0u;
            sat[size_t(j + 1) * (CN + 1) + i + 1] =
                t + sat[size_t(j) * (CN + 1) + i + 1] + sat[size_t(j + 1) * (CN + 1) + i] - sat[size_t(j) * (CN + 1) + i];
        }
    const auto treeShare = [&](int i, int j)
    {
        const int x0 = std::max(i - 2, 0), x1 = std::min(i + 3, CN), y0 = std::max(j - 2, 0), y1 = std::min(j + 3, CN);
        const uint32_t n = sat[size_t(y1) * (CN + 1) + x1] - sat[size_t(y0) * (CN + 1) + x1] - sat[size_t(y1) * (CN + 1) + x0] +
                           sat[size_t(y0) * (CN + 1) + x0];
        return float(n) / float((x1 - x0) * (y1 - y0));
    };
    const auto height = [&](double x, double z, double& slope)
    {
        const double fx = std::clamp((x - patch.x) / patch.gridMetres, 0.0, HmN - 1.001),
                     fz = std::clamp((z - patch.z) / patch.gridMetres, 0.0, HmN - 1.001);
        const int ix = int(fx), iz = int(fz);
        const double tx = fx - ix, tz = fz - iz;
        const auto at = [&](int i, int j) { return double(patch.heights[size_t(j) * HmN + i]); };
        const double a = at(ix, iz), b = at(ix + 1, iz), c = at(ix, iz + 1), d = at(ix + 1, iz + 1);
        slope = std::hypot((b - a) * (1 - tz) + (d - c) * tz, (c - a) * (1 - tx) + (d - b) * tx) / patch.gridMetres;
        return (a * (1 - tx) + b * tx) * (1 - tz) + (c * (1 - tx) + d * tx) * tz;
    };
    static const bool canopyOn = []
    {
        const char* v = std::getenv("WGR_EARTH_CANOPY_TREES");
        return !(v && v[0] == '0');
    }();
    const double step = EarthFeatureStream::ForestSpacing;
    const double cx = patch.x + span * 0.5, cz = patch.z + span * 0.5;
    for (double z = patch.z + step * 0.5; canopyOn && z < patch.z + span; z += step)
        for (double x = patch.x + step * 0.5; x < patch.x + span; x += step)
        {
            const auto geo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, x, z);
            const uint64_t cellSeed = EarthTrees::GeographicSeed(std::round(geo.latitude * 16000.0) / 16000.0,
                                                                 std::round(geo.longitude * 16000.0) / 16000.0);
            const double px = x + (double((cellSeed >> 8) & 0xffff) / 65535.0 - .5) * step * .8,
                         pz = z + (double((cellSeed >> 24) & 0xffff) / 65535.0 - .5) * step * .8;
            const int ci = int((px - patch.x) / cellC), cj = int((pz - patch.z) / cellC);
            if (ci < 0 || cj < 0 || ci >= CN || cj >= CN)
                continue;
            const auto landClass = classAt(ci, cj);
            bool canopy = false;
            if (landClass == EarthLandCover::Trees || landClass == EarthLandCover::Mangroves)
            {
                // WorldCover's tree class is a 10 m pixel with at least 10 % canopy: one garden tree marks it. Kept
                // with the tree share around it (SI forest.rs), a closed forest is whole and a lone pixel in a town
                // gets a tree now and then, not a forest (the imagery test used to decide that).
                const float keep = std::min(1.0f, treeShare(ci, cj) / 0.8f);
                canopy = float((cellSeed >> 48) & 0xffff) / 65535.0f < keep;
            }
            else if (landClass == EarthLandCover::Shrubland)
                canopy = (cellSeed >> 40) % 5 == 0;
            if (!canopy)
                continue;
            double slope = 0;
            const double y = height(px, pz, slope);
            if (slope > 1.0 || y < -Earth::CurvatureDrop(px, pz) + 0.5)
                continue;
            const auto treeGeo = Earth::FromLocal(patch.originLatitude, patch.originLongitude, px, pz);
            out.trees.push_back({float(px), float(y), float(pz), 9.0f,
                                 EarthTrees::GeographicSeed(treeGeo.latitude, treeGeo.longitude), treeGeo.latitude});
        }
    std::sort(out.trees.begin(), out.trees.end(), [&](const auto& a, const auto& b)
              { return Square(a.x - cx) + Square(a.z - cz) < Square(b.x - cx) + Square(b.z - cz); });
    if (out.trees.size() > EarthFeatureStream::MaxForestTrees)
        out.trees.resize(EarthFeatureStream::MaxForestTrees);
    // Grass: open, vegetated cover (grassland, cropland, shrubland, wetland, moss). Each 3 m cell reads the cover a
    // hashed fraction of a cover cell off its centre, so class edges are ragged rather than the 6 m grid.
    out.grass.assign(size_t(GeoN) * GeoN, 0u);
    static const bool all = std::getenv("WGR_EARTH_GRASS_ALL") != nullptr;
    const double cell = span / GeoN;
    for (int j = 0; j < GeoN; ++j)
        for (int i = 0; i < GeoN; ++i)
        {
            const double x = patch.x + (i + 0.5) * cell, z = patch.z + (j + 0.5) * cell;
            uint64_t h = (uint64_t(int64_t(std::floor(x / cell))) * 0x9E3779B97F4A7C15ull) ^
                         (uint64_t(int64_t(std::floor(z / cell))) * 0xC2B2AE3D27D4EB4Full);
            h ^= h >> 29;
            h *= 0xBF58476D1CE4E5B9ull;
            h ^= h >> 32;
            const double jx = (double(h & 0xffff) / 65535.0 - 0.5) * 1.2 * cellC,
                         jz = (double((h >> 16) & 0xffff) / 65535.0 - 0.5) * 1.2 * cellC;
            const int ci = int((x + jx - patch.x) / cellC), cj = int((z + jz - patch.z) / cellC);
            const auto c = classAt(ci, cj);
            // A tree pixel among few others is a park or a garden (lawn under scattered crowns), not a forest floor:
            // it keeps the grass the imagery's meadow test gave it before.
            const bool parkTrees = c == EarthLandCover::Trees &&
                                   treeShare(std::clamp(ci, 0, CN - 1), std::clamp(cj, 0, CN - 1)) < 0.6f;
            const bool grass = all || parkTrees || c == EarthLandCover::Grassland || c == EarthLandCover::Cropland ||
                               c == EarthLandCover::Shrubland || c == EarthLandCover::Wetland || c == EarthLandCover::Moss ||
                               c == EarthLandCover::Mangroves;
            if (grass)
            {
                out.grass[size_t(j) * GeoN + i] = 0x80000000u;
                ++out.grassCells;
            }
        }
    out.buildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return out;
}

// Once a frame (main thread): start the cover placement for a new patch, and install a finished one. The window's final
// imagery then leaves the trees and grass alone (TerrainWgpu.cpp, the atlas install). WGR_EARTH_COVER_PLACEMENT=0: off.
void TerrainWgpu::UpdateEarthCoverPlacement(uint64_t revision)
{
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_EARTH_COVER_PLACEMENT");
        return !(v && v[0] == '0');
    }();
    if (!enabled || !_earthPatch)
        return;
    const auto now = std::chrono::steady_clock::now();
    if (_earthCoverBuilding && _earthCoverBuild.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        _earthCoverBuilding = false;
        EarthCoverPlacement result = _earthCoverBuild.get();
        if (result.generation == _earthPatch->generation && result.revision == revision &&
            result.generation == _earthCoverGeneration && result.revision == _earthCoverRevision)
        {
            // first placement, or more of WorldCover arrived (a refinement adds the trees of the newly known cells; the
            // ones standing keep their ids and do not move)
            if (result.ready && (!_earthCoverPlaced || result.known > _earthCoverKnown + 0.01f) &&
                _earthImageryPlacedGeneration != result.generation)
            {
                const auto began = std::chrono::steady_clock::now();
                static const bool grassOn = []
                {
                    const char* a = std::getenv("WGR_GRASS");
                    const char* b = std::getenv("WGR_EARTH_GRASS");
                    return !(a && a[0] == '0') && !(b && b[0] == '0');
                }();
                constexpr uint32_t HmN = 257, GeoN = 512;
                if (grassOn && _earthPatch->heights.size() == size_t(HmN) * HmN)
                {
                    const float span = _earthPatch->gridMetres * float(HmN - 1);
                    EngineWgpu::AcquireProducerWindow("Earth grass ground");
                    wgr_grass_set_earth_ground(WGR_OWNED(_renderer), _earthPatch->x, _earthPatch->z, _earthPatch->gridMetres, HmN,
                                               _earthPatch->heights.data(), span / float(GeoN), GeoN, result.grass.data(), 0.0f);
                    _earthGrass = true;
                }
                _earthCanopyTrees = std::move(result.trees);
                RefreshEarthTreeModels();
                _earthCoverPlaced = true;
                _earthCoverKnown = result.known;
                if (result.known < 0.995f)
                    _earthCoverRetryAt = now + std::chrono::milliseconds(1000);
                LOG_INFO(Graphics,
                         "Earth cover placement: {} canopy trees and grass on {:.0f}% of the near patch from WorldCover ({:.0f}% "
                         "known; built in {:.1f} ms on a worker, installed in {:.1f} ms), {:.2f} s after the patch; the imagery "
                         "will not move them",
                         _earthCanopyTrees.size(), 100.0 * double(result.grassCells) / double(GeoN * GeoN), 100.0 * result.known,
                         result.buildMs,
                         std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count(),
                         std::chrono::duration<double>(now - _earthCoverPatchAt).count());
            }
            else if (!result.ready || result.known < 0.995f)
                _earthCoverRetryAt = now + std::chrono::milliseconds(result.ready ? 1000 : 400);
        }
    }
    if (_earthCoverBuilding)
        return;
    if (_earthPatch->generation != _earthCoverGeneration || revision != _earthCoverRevision)
    {
        _earthCoverGeneration = _earthPatch->generation;
        _earthCoverRevision = revision;
        _earthCoverPlaced = false;
        _earthCoverKnown = 0.0f;
        _earthCoverTries = 0;
        _earthCoverRetryAt = now;
        _earthCoverPatchAt = now;
    }
    // once the imagery path has placed this patch, a later cover placement would move trees: it stays
    if ((_earthCoverPlaced && _earthCoverKnown >= 0.995f) || _earthImageryPlacedGeneration == _earthCoverGeneration ||
        now < _earthCoverRetryAt ||
        _earthCoverTries >= 75)
        return;
    ++_earthCoverTries;
    auto patch = std::make_shared<EarthTerrainStream::Patch>(*_earthPatch);
    patch->horizonHeights.clear();
    patch->horizonValid.clear();
    patch->farFloor.clear();
    _earthCoverBuild = std::async(std::launch::async, [patch, revision] { return BuildEarthCoverPlacement(patch, revision); });
    _earthCoverBuilding = true;
}

// The model tier's trees: single OSM trees always; the forest from the imagery when there is
// one, else OSM's own forests (dense) -- never both, or a mapped forest would be planted twice.
void TerrainWgpu::RefreshEarthTreeModels()
{
    std::vector<EarthFeatureStream::TreeInstance> placed;
    const bool canopy = !_earthCanopyTrees.empty();
    placed.reserve(_earthFeatureTreeSet.size() + (canopy ? _earthCanopyTrees.size() : _earthForestTreeSet.size()));
    for (const auto& t : _earthFeatureTreeSet)
        if (!t.forestSample || (!canopy && _earthForestTreeSet.empty()))
            placed.push_back(t);
    const auto& forest = canopy ? _earthCanopyTrees : _earthForestTreeSet;
    placed.insert(placed.end(), forest.begin(), forest.end());
    _earthTreeModels = PlaceEarthTreeModels(placed);
}

bool TerrainWgpu::PlaceEarthTreeModels(const std::vector<EarthFeatureStream::TreeInstance>& trees)
{
    static const bool enabled = []
    {
        const char* v = std::getenv("WGR_EARTH_TREE_MODELS");
        return !(v && v[0] == '0');
    }();
    if (!enabled || trees.empty())
    {
        _engine.ClearEarthTreeObjects();
        return false;
    }
    std::vector<const char*> models(trees.size());
    for (size_t i = 0; i < trees.size(); ++i)
        models[i] = EarthTreeModelFor(trees[i]);
    // EARTH-LOAD-TREES (gap 2): the models come from the task pool (PumpEarthTreePreload). While one this placement
    // needs is still on the way nothing is placed (the trees already standing stay), and the placement is redone
    // once the preload is idle: the trees appear together, as before, without the main thread loading the models.
    if (_earthTreePreload && !_earthTreePreload->Idle() &&
        std::chrono::steady_clock::now() - _earthTreePreloadAt < std::chrono::seconds(30))
    {
        std::vector<std::string> missing;
        for (const char* m : models)
            if (Shapes.Find(m, false, true) == nullptr &&
                std::find(missing.begin(), missing.end(), std::string(m)) == missing.end())
                missing.emplace_back(m);
        if (!missing.empty())
        {
            _earthTreePreload->Request(missing);
            if (!_earthTreeModelsWaiting)
                LOG_INFO(Graphics, "Earth tree models: {} trees wait for {} models still loading on the task pool",
                         trees.size(), missing.size());
            _earthTreeModelsWaiting = true;
            return true; // the models will carry the trees: no procedural stand-in in between
        }
    }
    _earthTreeModelsWaiting = false;
    // A tree's id is its geographic seed and its place (to 10 cm): the trees the last placement already stands
    // keep their objects, and only the ones that came or went are touched. Clearing and re-creating every one
    // (up to 40000) on each feature or canopy install was most of those installs' main-thread time.
    std::vector<uint64_t> ids(trees.size());
    for (size_t i = 0; i < trees.size(); ++i)
    {
        const auto& t = trees[i];
        uint64_t h = t.seed * 0x9E3779B97F4A7C15ull;
        for (const float v : {t.x, t.y, t.z})
            h = (h ^ uint64_t(int64_t(std::lround(v * 10.0f)))) * 0x100000001B3ull;
        ids[i] = h;
    }
    {
        std::vector<uint64_t> keep = ids;
        std::sort(keep.begin(), keep.end());
        _engine.KeepEarthTreeObjects(keep);
    }
    size_t placed = 0;
    for (size_t i = 0; i < trees.size(); ++i)
    {
        const auto& t = trees[i];
        const uint64_t s = t.seed;
        const char* model = models[i];
        const float yaw = float((s >> 32) & 0xffff) / 65535.0f * 6.2831853f;
        const float scale = 0.85f + 0.3f * float((s >> 48) & 0xffff) / 65535.0f;
        if (_engine.CreateEarthTreeObject(ids[i], model, t.x, t.y, t.z, yaw, scale))
            ++placed;
    }
    LOG_INFO(Graphics, "Earth tree models: {} of {} trees placed as the game's own trees", placed, trees.size());
    if (placed == 0)
        return false;
    return true;
}

void TerrainWgpu::BuildQuadtree(const Landscape& land)
{
    const int range = land.GetTerrainRange();
    const float grid = land.GetTerrainGrid();

    // Optionally over-size + centre the root so land continues past the map edges. At
    // extent 1 this is exactly the map-only root at origin 0 (byte-identical selection).
    _extended = _extentFactor > 1.0f;
    const int coverage = _extended ? std::max(range, static_cast<int>(std::lround(_extentFactor * range))) : range;
    const int rootTexels = CdlodRootTexels(coverage, TerrainGridN);
    const int originTexel = _extended ? CdlodCenteredOrigin(rootTexels, range, TerrainGridN) : 0;

    // Each leaf's world-height extent is scanned from the heightmap (same per-texel
    // min/max the CDLOD selection frustum-tests against). Off-map texels clamp to the
    // nearest edge height — the vertex shader samples the heightmap the same clamped
    // way, so the extended border is a flat continuation of the boundary terrain.
    // TERRAIN-SMOOTH (docs/handover/TERRAIN-SMOOTH.md, rust/src/terrain/smooth.rs): the drawn ground
    // is SurfaceY plus a bounded fillet of the land-grid creases, which a vertex every heightmap texel
    // (6.25 m on the stock islands) draws as a polyline. WGR_TERRAIN_SMOOTH=1 splits the leaf
    // 2^WGR_TERRAIN_SMOOTH_SUBDIV (default 2) times: 1.56 m vertices to ranges[0]. The finer levels
    // sample the same field, so the CDLOD morph stays crack-free; past them the ladder is unchanged.
    // Leaf bounds widen by the offset's bound (WGR_TERRAIN_SMOOTH_MAX + _MICRO) for the frustum test.
    // Default ON (=0 off), and only on a heightmap refined from a coarser land grid -- the rule of
    // terrain/smooth.rs world_weight; a native grid (Enfusion, Earth) has no land-grid facets.
    static const bool smoothEnv = [] {
        const char* v = std::getenv("WGR_TERRAIN_SMOOTH");
        return v != nullptr && v[0] != '\0' && std::strcmp(v, "0") != 0; // default OFF since TERRAIN-HIRES
    }();
    const bool smoothOn = smoothEnv && grid > 0.0f && land.GetLandGrid() / grid >= 1.5f;
    const int smoothSubdiv = smoothOn ? std::clamp(static_cast<int>(EnvFloat("WGR_TERRAIN_SMOOTH_SUBDIV", 2.0f)), 0, 4) : 0;
    const float smoothMargin = smoothOn
        ? std::max(0.0f, EnvFloat("WGR_TERRAIN_SMOOTH_MAX", 0.3f)) + std::max(0.0f, EnvFloat("WGR_TERRAIN_SMOOTH_MICRO", 0.0f))
        : 0.0f;
    const int leafTexels = std::max(1, TerrainGridN >> smoothSubdiv);
    auto leafBounds = [&](int ox, int oz, int span, float& mn, float& mx)
    {
        CdlodHeightBounds(ox,oz,span,range,false,
            [&](int z,int x) { return land.GetHeight(z,x); },mn,mx);
        mn -= smoothMargin;
        mx += smoothMargin;
    };
    BuildCdlodTree(rootTexels, originTexel, originTexel, grid, leafTexels, leafBounds, _tree, _rootIndex, _numLevels,
                   _leafSize);
    if (smoothOn)
        LOG_INFO(Graphics, "TERRAIN-SMOOTH: on -- CDLOD leaf {} texels ({} m vertices), {} levels, {} nodes, bound +-{} m",
                 leafTexels, _leafSize / TerrainGridN, _numLevels, _tree.size(), smoothMargin);
    else
        LOG_INFO(Graphics, "TERRAIN-SMOOTH: off -- {} (land grid {} m, heightmap {} m)",
                 !smoothEnv ? "WGR_TERRAIN_SMOOTH=0" : "the heightmap is not refined from a coarser land grid",
                 land.GetLandGrid(), grid);
    if (_rootIndex < 0)
    {
        return;
    }
    ComputeCdlodRanges(_leafSize * _baseMult, _lodRatio, _numLevels, _ranges);
    _treeMin = originTexel * grid;
    _treeMax = (originTexel + rootTexels) * grid;
}

bool TerrainWgpu::RainWaterSourceMatches(const WgrRainWaterSourceKey& key) const
{
    return _uploaded&&key.world_token==uint64_t(reinterpret_cast<uintptr_t>(_uploaded))&&
        _uploadedRange==int(key.terrain_range)&&_uploadedHeightRevision==key.height_revision&&
        _params.terrain_grid==key.terrain_spacing&&SameRainWaterSource(key,_rainWaterSource);
}

bool TerrainWgpu::UploadIfNeeded(const Landscape& land)
{
    const int range = land.GetTerrainRange();
    const char* name = land.GetName();
    const bool sameMap = _uploaded == &land && _uploadedRange == range && _uploadedName == name;
    const auto& rainWater=GRainWater();
    // New fine ownership/lifetime requires a REAL upload before its new source
    // receipt, even if a reused Landscape happened to retain the numeric key.
    const WgrRainWaterSourceKey requestedSource{uint64_t(reinterpret_cast<uintptr_t>(&land)),rainWater.Generation(),
        land.HeightRevision(),uint32_t(range),land.GetTerrainGrid()};
    // Coarse optics also require the actual world source, independently of fine ownership.
    const bool sourceEpochReady=SameRainWaterSource(_rainWaterSource,requestedSource);
    if (sameMap && _uploadedHeightRevision == land.HeightRevision()&&sourceEpochReady)
    {
        return false;
    }

    // Fill the static params (the coast wet-band fields are refreshed per frame in DrawTerrain).
    _params.world_origin = {0.0f, 0.0f};
    _params.land_grid = land.GetLandGrid();
    _params.terrain_grid = land.GetTerrainGrid();
    _params.hm_width = static_cast<uint32_t>(range);
    _params.hm_height = static_cast<uint32_t>(range);
    _params.land_range = static_cast<uint32_t>(land.GetLandRange());
    _params.data_scale = 1.0f;
    EngineWgpu::AcquireProducerWindow("terrain heightmap");
    // A proven new map invalidates source resources even if Landscape storage is reused.
    if (!sameMap) { const WgrRainWaterSourceKey emptySource{}; wgr_rain_water_set_source(WGR_OWNED(_renderer),&emptySource); }
    // The FFI consumes/copies this slice synchronously. Borrowing the existing
    // heightfield avoids a 256 MiB temporary (plus STL alignment) on 8192 grids.
    wgr_terrain_set_heightmap(WGR_OWNED(_renderer), land.HeightmapData(), &_params);
    _earthPatchHeightmap = false;
    LOG_INFO(Graphics, "Wgpu heightfield upload: {}x{} grid={}m data={}", range, range,
             land.GetTerrainGrid(), land.HeightmapData() != nullptr);
    _uploadedHeightRevision = land.HeightRevision();
    {
        _rainWaterSource={uint64_t(reinterpret_cast<uintptr_t>(&land)),rainWater.Generation(),
            _uploadedHeightRevision,uint32_t(range),land.GetTerrainGrid()};
        if(!land.HeightmapData())_rainWaterSource={};
        wgr_rain_water_set_source(WGR_OWNED(_renderer),&_rainWaterSource);
    }
    if (sameMap)
    {
        // Experimental deformation changes geometry, not the material/grass atlas.
        BuildQuadtree(land);
        return false;
    }

    // Legacy worlds have small, reusable tile sets and keep the eager path.
    // Modern worlds name thousands of per-region LCA/LCO pages; their first
    // working set is selected below once DrawTerrain has the camera.
    _pagedGroundMaterials = false;
    for (int i = 0; i < land.GetNTextures(); ++i)
    {
        if (const A3TerrainMaterial* source = land.GetA3TerrainMaterial(i);
            source != nullptr && source->surfaceCount != 0 && source->mask.GetLength() != 0)
        {
            _pagedGroundMaterials = true;
            break;
        }
    }
    _terrainPageCenterX = -0x3fffffff;
    _terrainPageCenterZ = -0x3fffffff;
    _terrainPageTestUpdate = 0;
    _terrainPageTestPhase = -1;
    if (!_pagedGroundMaterials)
    {
        UploadGroundTextures(land);
    }
    UploadIndexMap(land);
    UploadGeography(land);
    UploadJitterMap(land);
    UploadDetailNoise();

    BuildQuadtree(land);

    _uploaded = &land;
    _uploadedRange = range;
    _uploadedName = name;
    if (!sameMap) _puddleWetness.Reset();
    // Confirmed from the installed CWA world data: Eden is Everon. Its raw
    // GeographyInfo flags are not reliable grass exclusions, unlike the other
    // stock worlds, so the shader must rely on exact height/slope plus the
    // explicit surface controls for this map.
    _grassNeedsCompatibilityOverride = ContainsNoCase(name, "eden.wrp");
    if (_grassNeedsCompatibilityOverride)
    {
        LOG_WARN(Graphics, "Wgpu grass: enabling Everon/Eden legacy geography compatibility override");
    }
    return true;
}

// GROUND-PBR one-launch before/after (WGR_GROUND_PBR_SWITCHED_HIDDEN): the last uploaded materials and
// whether they went up with the switched kinds hidden
static std::vector<WgrTerrainMaterial> s_gpLastMaterials;
static bool s_gpLastHidden = false;

static void HideSwitchedGroundPbr(std::vector<WgrTerrainMaterial>& materials)
{
    const unsigned mask = GroundPbr::SwitchedKindMask();
    for (WgrTerrainMaterial& m : materials)
        if (m.surface_normals[0] != 0 && m.surface_normals[0] < 32 && ((mask >> m.surface_normals[0]) & 1u) != 0)
            m.surface_normals[0] = 0; // terrain.wgsl: no kind, no set
}

void TerrainWgpu::UploadGroundTextures(const Landscape& land, const std::vector<int>* activeMaterials)
{
    const bool timings = TerrainPageTimingsEnabled();
    const auto timingStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
    double loadMs = 0.0, ensureMs = 0.0;
    size_t loadCalls = 0, ensureCalls = 0;

    // A terrain material and a ground layer are different things. Modern worlds
    // can declare thousands of per-region material descriptors and page images;
    // only the camera working set receives its full authored composition. Every
    // other descriptor keeps a cheap shared surface albedo, so distant terrain
    // degrades to a plausible coarse material instead of white.
    const int materialCount = std::max(1, land.GetNTextures());
    const bool paged = activeMaterials != nullptr;
    const size_t layerLimit = paged ? _terrainPageLayerBudget : WGR_TERRAIN_MAX_GROUND_LAYERS;
    std::vector<TextureWgpu*> oldPageTextures = std::move(_terrainPageTextures);
    _terrainPageTextures.clear();

    std::vector<uint64_t> handles{0};
    std::vector<Texture*> boundTextures{nullptr};
    size_t dropped = 0;
    // PERF-PAGE-MEMO: the bound layers and page images by pointer -- a re-centre binds a fallback for every
    // material of the world, and each bind searched both lists linearly (Altis: 14,731 x ~300). Same indices.
    const bool pageMemo = TerrainPageMemoEnabled();
    std::unordered_map<Texture*, uint32_t> boundIndex;
    std::unordered_set<TextureWgpu*> pageSet;
    if (pageMemo)
    {
        boundIndex.reserve(layerLimit * 2);
        pageSet.reserve(layerLimit * 2);
    }
    const auto notePage = [&](TextureWgpu* page)
    {
        if (pageMemo)
        {
            if (pageSet.insert(page).second)
                _terrainPageTextures.push_back(page);
        }
        else if (std::find(_terrainPageTextures.begin(), _terrainPageTextures.end(), page) == _terrainPageTextures.end())
            _terrainPageTextures.push_back(page);
    };
    const auto bindLayer = [&](Texture* raw, bool terrainPage) -> uint32_t
    {
        if (raw == nullptr)
            return 0;
        if (pageMemo)
        {
            if (const auto hit = boundIndex.find(raw); hit != boundIndex.end())
            {
                if (terrainPage)
                    notePage(static_cast<TextureWgpu*>(raw));
                return hit->second;
            }
        }
        else if (const auto found = std::find(boundTextures.begin(), boundTextures.end(), raw);
                 found != boundTextures.end())
        {
            if (terrainPage)
                notePage(static_cast<TextureWgpu*>(raw));
            return static_cast<uint32_t>(found - boundTextures.begin());
        }
        if (handles.size() >= layerLimit)
        {
            ++dropped;
            return 0;
        }
        auto* texture = static_cast<TextureWgpu*>(raw);
        // Only a terrain PAGE (a satellite / mask tile, or a cell's own image) may wait for its
        // background decode: its material keeps a resident fallback meanwhile. A surface or
        // normal (terrainPage false) has nothing behind it -- deferring those left every
        // material of the window with surfaces 0 and legacy 0, i.e. the white pad (GROUND-WHITE).
        if (TerrainGroundFallback::MayDeferUpload(terrainPage || !TerrainGroundFallback::Enabled(), _terrainPageDeferUploads, texture->IsGpuResident()) &&
            QueueTerrainTilePrep(texture))
        {
            ++dropped;
            return 0; // fallback until its background decode is in and the page is rebound
        }
        const auto ensureStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
        const uint64_t handle = texture->EnsureUploaded();
        if (timings) { ensureMs += TerrainPageElapsedMs(ensureStart); ++ensureCalls; }
        if (handle == 0)
            return 0;
        boundTextures.push_back(raw);
        handles.push_back(handle);
        if (pageMemo)
            boundIndex.emplace(raw, static_cast<uint32_t>(boundTextures.size() - 1));
        if (terrainPage)
            notePage(texture);
        return static_cast<uint32_t>(handles.size() - 1);
    };

    std::vector<WgrTerrainMaterial> materials(static_cast<size_t>(materialCount));
    _a3TerrainTextures.clear();
    // PERF-TERRAIN-TILE-PREP: thousands of descriptors name the same few hundred images (a DayZ
    // re-centre made 20-40k GlobLoadTexture calls, 60 ms). One bank lookup per interned name.
    std::unordered_map<const char*, Ref<Texture>> loaded;
    loaded.reserve(4096);
    const auto bindTexture = [&](const RStringB& name, uint32_t fallback, bool& resolved,
                                 bool terrainPage) -> uint32_t
    {
        resolved = false;
        if (name.GetLength() == 0)
            return fallback;
        const auto loadStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
        Ref<Texture> texture;
        if (const auto hit = loaded.find(static_cast<const char*>(name)); hit != loaded.end())
            texture = hit->second;
        else
        {
            texture = GlobLoadTexture(name);
            loaded.emplace(static_cast<const char*>(name), texture);
        }
        if (timings) { loadMs += TerrainPageElapsedMs(loadStart); ++loadCalls; }
        Texture* raw = texture;
        if (raw == nullptr)
            return fallback;
        _a3TerrainTextures.push_back(texture);
        const uint32_t layer = bindLayer(raw, terrainPage);
        if (layer == 0)
            return fallback;
        resolved = true;
        return layer;
    };

    // ARMA-GROUND-POM: the replacement for a surface normal map whose red is no height (TerrainWgpuArmaRelief),
    // decided once per image from its own pixels; null = bind the map itself.
    const auto armaReliefFor = [&](const RStringB& name) -> Texture*
    {
        if (name.GetLength() == 0)
            return nullptr;
        const std::string key(static_cast<const char*>(name));
        auto hit = _armaRelief.find(key);
        if (hit == _armaRelief.end())
        {
            Ref<Texture> texture;
            if (const auto seen = loaded.find(static_cast<const char*>(name)); seen != loaded.end())
                texture = seen->second;
            else
            {
                texture = GlobLoadTexture(name);
                loaded.emplace(static_cast<const char*>(name), texture);
            }
            ArmaRelief::Verdict verdict = ArmaRelief::Verdict::Unreadable;
            float slope = 0.0f;
            const DecodedImage image = ArmaRelief::Prepare(texture.GetRef(), verdict, slope);
            Ref<Texture> replacement;
            if (image.valid())
                replacement = _engine.TextBank()->CreateDynamic(image.width, image.height, image.rgba.data(),
                                                                uint32_t(image.rgba.size()), true);
            LOG_INFO(Graphics, "Arma ground POM: {} {} (red x-slope vs normal r={:.2f}{})", key,
                     ArmaRelief::Name(verdict), slope, image.valid() && replacement.GetRef() == nullptr ? ", upload failed" : "");
            hit = _armaRelief.emplace(key, replacement).first;
        }
        return hit->second.GetRef();
    };

    // The eager compatibility path remains byte-for-byte in spirit: every
    // legacy tile enters the layer array. On modern worlds, bind only a small
    // set of distinct surface albedos as the far-field fallback.
    // RFG-065: on a natively loaded Enfusion world the palette entry's own `.emat` says
    // how its ground is tiled and what its middle-distance map is. Built once per world;
    // the table is empty everywhere else and the loop below is then unchanged.
    BuildEnfusionGroundMaterials(land);
    // Every actual terrain material receives ground puddles, independent of
    // source names or residency. Preserve semantic soft-soil metadata separately
    // for contact deformation; unknown soil is not promoted to soft mud.
    size_t puddleMaterials = 0;
    // PERF-PAGE-MEMO: the flags below depend on the world alone; a re-centre takes the first bind's.
    const bool puddleMemoHit = pageMemo && _pageMemoLand == &land && _pageMemoCount == materialCount &&
                               _pageMemoEnfusion == _enfusionGround.size() &&
                               _pageMemoName == (land.GetName() ? land.GetName() : "") &&
                               _pageMemoPuddleFlags.size() == static_cast<size_t>(materialCount);
    if (puddleMemoHit)
    {
        for (int i = 0; i < materialCount; ++i)
            materials[static_cast<size_t>(i)].puddle_flags = _pageMemoPuddleFlags[static_cast<size_t>(i)];
        puddleMaterials = static_cast<size_t>(materialCount);
    }
    else for (int i = 0; i < materialCount; ++i)
    {
        WgrTerrainMaterial& material = materials[static_cast<size_t>(i)];
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(i);
        if (source != nullptr && source->surfaceCount != 0)
        {
            for (uint32_t slot = 0; slot < std::min<uint32_t>(source->surfaceCount, WGR_TERRAIN_SURFACE_SLOTS); ++slot)
                if (TerrainPuddles::EligibleSurface(source->surfaces[slot].Data()))
                    material.puddle_flags |= 1u << (8u + slot);
        }
        else if (static_cast<size_t>(i) < _enfusionGround.size())
        {
            // Native palette .emat semantic identity was classified while loading;
            // a generic inherited BCRMap must never promote grass/unknown to mud.
            if (_enfusionGround[static_cast<size_t>(i)].puddleEligible)
                material.puddle_flags = TerrainPuddles::SoftSoil;
        }
        else
        {
            const SurfaceInfo* const* quadrants = land.GetTextureQuadrants(i);
            bool allMud = quadrants != nullptr;
            for (int q = 0; allMud && q < 4; ++q)
                allMud = quadrants[q] != nullptr &&
                    TerrainPuddles::EligibleLegacySurface(quadrants[q]->_class.Data(), quadrants[q]->_name.Data(),
                                                         quadrants[q]->_soundEnv.Data(), quadrants[q]->_character.Data());
            if (allMud) material.puddle_flags = TerrainPuddles::SoftSoil;
            const Texture* tile = land.GetTexture(i);
            bool cultivated = quadrants != nullptr && tile != nullptr;
            for (int q = 0; cultivated && q < 4; ++q)
                cultivated = quadrants[q] != nullptr && StockNogovaMudSoil(land.GetName(), tile->GetName().Data(),
                    quadrants[q]->_class.Data(), quadrants[q]->_name.Data(), quadrants[q]->_soundEnv.Data(),
                    quadrants[q]->_character.Data(), 0.5f, 0.5f);
            if (cultivated) material.puddle_flags |= 4u; // shader enforces the actual world-cell interior
        }
        material.puddle_flags |= TerrainPuddles::GroundReceiver;
        ++puddleMaterials;
    }
    if (pageMemo && !puddleMemoHit)
    {
        _pageMemoPuddleFlags.resize(static_cast<size_t>(materialCount));
        for (int i = 0; i < materialCount; ++i)
            _pageMemoPuddleFlags[static_cast<size_t>(i)] = materials[static_cast<size_t>(i)].puddle_flags;
        _pageMemoLand = &land;
        _pageMemoCount = materialCount;
        _pageMemoEnfusion = _enfusionGround.size();
        _pageMemoName = land.GetName() ? land.GetName() : "";
    }
    LOG_INFO(Graphics, "Wgpu terrain puddles: {} of {} source materials eligible (all ground; soft-soil metadata remains separate)",
             puddleMaterials, materialCount);
    // An opt-in installed-test fixture comes from this world's real material
    // grid. Pick a 3x3 ground patch, away from native road ribbons and the coast,
    // with the shader's exact central-difference flatness criterion. Only log a
    // pose; do not teleport the owner or change terrain/weather/profile state.
    if (!paged && puddleMaterials > 0 && EnvFloat("WGR_TERRAIN_PUDDLE_FIXTURE", 0.0f) > 0.5f)
    {
        const int range = land.GetLandRange();
        bool found = false;
        for (int z = 1; z + 1 < range && !found; ++z)
            for (int x = 1; x + 1 < range && !found; ++x)
            {
                bool patch = true;
                for (int dz = -1; patch && dz <= 1; ++dz)
                    for (int dx = -1; patch && dx <= 1; ++dx)
                    {
                        const int id = land.GetTexture(z + dz, x + dx);
                        patch = id >= 0 && id < materialCount &&
                            (materials[static_cast<size_t>(id)].puddle_flags & 1u) != 0u &&
                            !land.GetEnfusionRoadCell(z + dz, x + dx);
                    }
                if (!patch) continue;
                const float east = (x + 0.5f) * land.GetLandGrid();
                const float north = (z + 0.5f) * land.GetLandGrid();
                const float h = land.SurfaceY(east, north);
                const float step = land.GetTerrainGrid();
                const float dx = (land.SurfaceY(east + step, north) - land.SurfaceY(east - step, north)) / (2.0f * step);
                const float dz = (land.SurfaceY(east, north + step) - land.SurfaceY(east, north - step)) / (2.0f * step);
                if (h <= land.GetSeaLevel() + 4.5f || 1.0f / std::sqrt(1.0f + dx * dx + dz * dz) < 0.9995f)
                    continue;
                const int id = land.GetTexture(z, x);
                LOG_INFO(Graphics, "Wgpu terrain puddle fixture: freefly {:.2f} {:.2f} {:.2f} 0 -18; material={} "
                         "source={} (CPU candidate, visual acceptance pending)",
                         east, north - 12.0f, h + 5.0f, id, land.GetEnfusionSurface(id));
                found = true;
            }
        if (!found) LOG_INFO(Graphics, "Wgpu terrain puddle fixture: no fully eligible flat 3x3 patch found");
    }
    if (!paged)
    {
        int groundPbrLayers[16] = {};
        // GROUND-ALLMAPS: Nogova (CfgWorlds Noe, noe\noe.wrp) gets its own grass grade below
        const bool isNogova = [&]
        {
            std::string w = land.GetName() ? land.GetName() : "";
            std::transform(w.begin(), w.end(), w.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
            return w.find("noe.wrp") != std::string::npos;
        }();
        const bool isKolgujev = [&]
        {
            std::string w = land.GetName() ? land.GetName() : "";
            std::transform(w.begin(), w.end(), w.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
            return w.find("cain.wrp") != std::string::npos;
        }();
        // one ground-PBR set into a material's free authored-surface lanes (terrain.wgsl ground_pbr); false when its
        // base textures are missing. Shared by the layers' kinds and the snow cover's entry (GROUND-PBR-SNOW).
        const auto fillGroundPbr = [&](WgrTerrainMaterial& material, const GroundPbrSet& set, uint32_t kindLane) -> bool
        {
            const auto bind = [&](const std::string& path) -> uint32_t
            {
                if (path.empty())
                    return 0;
                bool resolved = false;
                return bindTexture(RStringB(path.c_str()), 0, resolved, false);
            };
            // one set's three layers, all or none
            const auto bindSet = [&](const GroundPbrTextures& t, uint32_t* out) -> bool
            {
                if (t.albedo.empty())
                    return false;
                const uint32_t c = bind(t.albedo), n = bind(t.normal), h = bind(t.arh);
                if (c == 0 || n == 0 || h == 0)
                    return false;
                out[0] = c;
                out[1] = n;
                out[2] = h;
                return true;
            };
            uint32_t base[3] = {}, var1[3] = {}, var2[3] = {};
            if (!bindSet(set.base, base))
                return false;
            const bool has1 = bindSet(set.variant, var1), has2 = bindSet(set.variant2, var2);
            // lanes (terrain.wgsl ground_pbr): surfaces[0..2] base, [3..5] variant,
            // surface_normals[1..3] variant2, surface_normals[0] the kind
            for (int k = 0; k < 3; ++k)
            {
                material.surfaces[k] = base[k];
                material.surfaces[3 + k] = var1[k];
                material.surface_normals[1 + k] = var2[k];
            }
            material.surface_normals[0] = kindLane;
            material.surface_uvs[0].u[0] = 1.0f / set.base.metres;
            material.surface_uvs[0].u[1] = has1 ? 1.0f / set.variant.metres : 0.0f;
            material.surface_uvs[0].u[2] = set.detailMetres > 0.0f ? 1.0f / set.detailMetres : 0.0f;
            material.surface_uvs[0].u[3] = set.nearMetres;
            material.surface_uvs[0].v[0] = has1 ? set.variant.amount : 0.0f;
            material.surface_uvs[0].v[1] = set.heightContrast;
            material.surface_uvs[0].v[2] = set.normalStrength;
            material.surface_uvs[0].v[3] = set.tone;
            material.surface_uvs[1].u[0] = set.aoStrength;
            material.surface_uvs[1].u[1] = has2 ? 1.0f / set.variant2.metres : 0.0f;
            material.surface_uvs[1].u[2] = has2 ? set.variant2.amount : 0.0f;
            material.surface_uvs[1].u[3] = set.hexRotation;
            material.surface_uvs[1].v[0] = set.farScale;
            material.surface_uvs[1].v[1] = set.macro;
            material.surface_uvs[1].v[2] = set.wetness;
            material.surface_uvs[2].u[0] = set.brightness;
            material.surface_uvs[2].u[1] = set.saturation;
            // GROUND-PBR-ROCK (terrain.wgsl ground_pbr, GROUND_PBR_HARD): the wet shore band and
            // the steep side projection
            material.surface_uvs[2].u[2] = set.shoreWet;
            material.surface_uvs[2].u[3] = set.steep;
            // GROUND-PBR grass/field: surface_uvs[3] is unused by a ground-PBR entry
            // (surface_count 0): u[0] = chroma, u[1] = tint (rock owns [2].u[2..3])
            material.surface_uvs[3].u[0] = set.chroma;
            material.surface_uvs[3].u[1] = set.tint;
            material.surface_uvs[3].u[2] = set.farContrast;
            // GROUND-ALLMAPS (WGR_GROUND_ALLMAPS=1) on Nogova: its t1 meadow is a dark, lush green. The shared grass
            // set's meadow grade (lime lush patches, pale dry turf) and its 0.6 chroma pull moved the island off it
            // (A/B 2026-11-18): there the grade is a third and the photo follows t1's colour closely.
            // surface_uvs[3].u[3] = the meadow-grade scale, 0 = the default 1 (terrain.wgsl gp_meadow_grade).
            material.surface_uvs[3].u[3] = 0.0f;
            if (GroundPbr::AllMaps() && kindLane == 3u && isNogova)
            {
                material.surface_uvs[3].u[0] = std::max(set.chroma, 0.9f);
                material.surface_uvs[3].u[3] = 0.33f;
            }
            // surface_uvs[3].v[0] = the parallax march's step cap (terrain.wgsl gp_pom, 0 = 48). GROUND-ALLMAPS
            // caps it at 20 on the islands it adds (cost target +0.3 ms): only the grazing views, past ~8 m, lose steps
            material.surface_uvs[3].v[0] = GroundPbr::AllMaps() && (isNogova || isKolgujev) ? 20.0f : 0.0f;
            // GROUND-POM (terrain.wgsl gp_pom): each set's relief depth, the fade distance
            material.surface_uvs[2].v[0] = set.base.pomDepth;
            material.surface_uvs[2].v[1] = has1 ? set.variant.pomDepth : 0.0f;
            material.surface_uvs[2].v[2] = has2 ? set.variant2.pomDepth : 0.0f;
            material.surface_uvs[2].v[3] = set.pomMetres;
            return true;
        };
        int groundPbrMissing = 0;
        int ownRelief = 0; // GROUND-POM-ALL: layers that march their own relief
        int retailArh = 0, retailNormal = 0; // OFP-GROUND-PBR: layers with a derived ARH / normal from @OP_RetailHD
        for (int i = 0; i < materialCount; ++i)
        {
            WgrTerrainMaterial& material = materials[static_cast<size_t>(i)];
            const EnfusionGroundMaterial* enf = static_cast<size_t>(i) < _enfusionGround.size()
                                                    ? &_enfusionGround[static_cast<size_t>(i)]
                                                    : nullptr;
            // The Enfusion detail image REPLACES the layer the loader bound, because that
            // one has a single mip level (CreateDynamic) and is unusable once the tiling
            // goes from the 12.5 m land cell to the authored few metres. It is still the
            // `legacy` slot, so with the dev switch off the ground is the same image at
            // the same UV as before -- only mipped.
            Texture* colour = enf != nullptr && enf->detail != nullptr ? enf->detail : land.GetTexture(i);
            // OFP's own image, for the enhancement lookups below (they go by its name)
            Texture* const source = colour;
            if (enf == nullptr && land.GetA3TerrainMaterial(i) == nullptr)
            {
                colour = TidewaterGroundLayer(land, colour);
                // Tidewater's sand per pixel (terrain.wgsl tw_beach_sand): its share is in the
                // layer's alpha -- written by the bake on a transition, 1 on a pure sand image
                const std::string base = source ? TidewaterGround::BaseName(source->Name()) : std::string();
                // terrain.wgsl tw_cell: the share is in alpha where the bake wrote it, and on a pure
                // layer (opaque: all of its one kind)
                const TidewaterGround::Plan plan = TidewaterGround::PlanFor(base);
                if (TidewaterGround::Enabled() && plan.kindA != 0 && (colour != source || plan.pure))
                {
                    if (_twDetail.GetRef() == nullptr)
                    {
                        const std::vector<uint8_t> detail = BuildTidewaterDetail();
                        _twDetail = _engine.TextBank()->CreateDynamic(TidewaterDetailSize, TidewaterDetailSize, detail.data(),
                                                                      uint32_t(detail.size()), true);
                    }
                    // Enfusion-only fields, free on a legacy layer: the detail layer and the rock's
                    // OFP brightness
                    material.middle = bindLayer(_twDetail.GetRef(), false);
                    material.puddle_flags |= (uint32_t(plan.kindA) << 16) | (uint32_t(plan.kindB) << 20);
                    const auto a = _twGround.AnchorLinear(plan.codeA);
                    const auto b = _twGround.AnchorLinear(plan.codeB);
                    for (int c = 0; c < 3; ++c)
                        material.middle_color[c] = a[size_t(c)];
                    material.detail_scale = b[0];
                    material.middle_scale = b[1];
                    material.middle_blend = b[2];
                    // GROUND-PBR (WGR_GROUND_PBR=1): a photographed set for one of this layer's kinds,
                    // in the authored-surface fields a legacy layer leaves free (surface_count stays 0,
                    // so the authored route never reads them): surfaces[0..2] the base set, [3..5]
                    // its variant, surface_normals[1..3] the second variant, surface_normals[0] the
                    // kind, surface_uvs[0..1] the tiling, blend and variation (terrain.wgsl ground_pbr).
                    if (GroundPbr::Enabled())
                        // two passes: a set for the layer's main kind first, then for its second (with
                        // grass and field sets beside the forest floor, a grass cell with a forest
                        // corner must carry the grass set, not whichever kind the catalog lists first)
                        for (size_t s = 0; s < 2 * GroundPbr::Catalog().size(); ++s)
                        {
                            const size_t catalogSize = GroundPbr::Catalog().size();
                            const GroundPbrSet& set = GroundPbr::Catalog()[s % catalogSize];
                            const int passKind = s < catalogSize ? plan.kindA : plan.kindB;
                            // WGR_GROUND_PBR_PROOF=1, a DIAGNOSTIC: the first set on every kind, so an
                            // open view across hundreds of metres shows whether the material repeats
                            // (the forest floor itself is always under a canopy)
                            // WGR_GROUND_PBR_PROOF=<kind name> (grass, field, dirt ...): that kind's set instead
                            static const int proofKind = []
                            {
                                const char* v = std::getenv("WGR_GROUND_PBR_PROOF");
                                return v == nullptr ? -1 : v[0] == '1' && v[1] == '\0' ? 0 : GroundPbr::KindFromName(v);
                            }();
                            const bool proof = proofKind >= 0;
                            if (set.minShare > 0.0f && set.kind == passKind)
                            {
                                // the share of the layer's corners (two-letter codes of an 8-letter base) in this kind
                                // (Kolgujev's l4 scree joins the rock kind but is not rock face: it keeps the plain set)
                                const auto counts = [&](const std::string& code)
                                { return TidewaterGround::KindOf(code) == set.kind && !(set.kind == 2 && code[0] != 's'); };
                                int inKind = 0, corners = 0;
                                if (base.size() == 8)
                                    for (size_t c = 0; c < 8; c += 2, ++corners)
                                        inKind += counts(base.substr(c, 2)) ? 1 : 0;
                                else
                                    corners = 1, inKind = counts(base) ? 1 : 0;
                                if (float(inKind) / float(corners) < set.minShare)
                                    continue;
                            }
                            if (set.kind != passKind && !(proof && s < catalogSize && (proofKind == 0 || set.kind == proofKind)))
                                continue;
                            if (!fillGroundPbr(material, set, uint32_t(proof && set.kind != plan.kindA && set.kind != plan.kindB ? plan.kindA : set.kind)))
                            {
                                ++groundPbrMissing;
                                break;
                            }
                            ++groundPbrLayers[size_t(set.kind) & 15u];
                            break;
                        }
                }
            }
            material.legacy = bindLayer(colour, false);
            material.satellite = material.legacy;
            if (colour != nullptr && enf == nullptr && land.GetA3TerrainMaterial(i) == nullptr)
            {
                auto* bank = static_cast<TextureBankWgpu*>(_engine.TextBank());
                Ref<Texture> normal = bank->LoadLegacyEnhancementNormal(source->Name());
                if (normal.GetRef() != nullptr)
                {
                    material.tile_normal = bindLayer(normal.GetRef(), false);
                    if (material.tile_normal != 0)
                    {
                        _a3TerrainTextures.push_back(normal);
                        LOG_INFO(Graphics, "Wgpu legacy terrain: {} enhanced by {}", (const char*)source->Name(),
                                 (const char*)normal->Name());
                        Ref<Texture> detail = bank->LoadLegacyTerrainDetailNormal(source->Name(), material.legacy_detail_scale);
                        if (detail.GetRef() != nullptr)
                        {
                            material.legacy_detail_normal = bindLayer(detail.GetRef(), false);
                            if (material.legacy_detail_normal != 0)
                            {
                                _a3TerrainTextures.push_back(detail);
                                LOG_INFO(Graphics, "Wgpu legacy terrain detail: {} -> {} repeats/metre={}",
                                         (const char*)source->Name(), (const char*)detail->Name(), material.legacy_detail_scale);
                            }
                        }
                    }
                }
            }
            // OFP-GROUND-PBR (2026-11-28, owner: make the retail ground textures themselves better): a retail OFP layer
            // takes the AO / roughness / height (ARH) and _nohq normal derived from its own image at deploy time
            // (bake_retail_ground_pbr.py, APL-SA, @OP_RetailHD only), keyed by its retail path: eden\plpltntn.pac ->
            // op_retail_hd\ground\eden_plpltntn_arh.paa. The ARH rides `mask`, a lane only the authored (surface_count
            // > 0) route reads; terrain.wgsl sample_authored_cell reads it on the legacy route (OFP_GROUND_ARH). The
            // normal fills tile_normal only where nothing else does. WGR_OFP_GROUND_PBR=0 = before (nothing bound).
            if (GroundPbr::RetailArh() && colour != nullptr && source != nullptr && enf == nullptr &&
                land.GetA3TerrainMaterial(i) == nullptr && material.surface_count == 0)
            {
                std::string key = source->Name() ? (const char*)source->Name() : "";
                for (char& c : key)
                    c = c == '/' || c == '\\' ? '_' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                if (const size_t dot = key.find_last_of('.'); dot != std::string::npos)
                    key.resize(dot);
                const auto packed = [](const std::string& path)
                {
                    QFBank* b = QIFStreamB::AutoBank(path.c_str());
                    return b != nullptr && b->FileExists(path.c_str() + b->GetPrefix().GetLength());
                };
                const std::string arh = "op_retail_hd\\ground\\" + key + "_arh.paa";
                if (!key.empty() && packed(arh))
                {
                    auto* bank = static_cast<TextureBankWgpu*>(_engine.TextBank());
                    Ref<Texture> arhTex = bank->Load(arh.c_str());
                    const uint32_t lane = arhTex.GetRef() != nullptr ? bindLayer(arhTex.GetRef(), false) : 0u;
                    if (lane != 0)
                    {
                        _a3TerrainTextures.push_back(arhTex);
                        material.mask = lane;
                        ++retailArh;
                        const std::string nohq = "op_retail_hd\\ground\\" + key + "_nohq.paa";
                        if (material.tile_normal == 0 && packed(nohq))
                        {
                            Ref<Texture> n = bank->Load(nohq.c_str());
                            if (n.GetRef() != nullptr && (material.tile_normal = bindLayer(n.GetRef(), false)) != 0)
                            {
                                _a3TerrainTextures.push_back(n);
                                ++retailNormal;
                            }
                        }
                    }
                }
            }
            // GROUND-POM-ALL: a layer with a part no photographed set covers (concrete, runways, pads, village ground,
            // snow) gets a relief derived from its own image; terrain.wgsl sample_authored_cell marches it. Lanes a
            // legacy layer leaves free: surface_normals[4] the relief, surface_uvs[4].u = depth (m), fade distance (m),
            // normal strength, the march's step cap. WGR_GROUND_POM_ALL_DEPTH / _NORMAL tune the first and third.
            if (GroundPbr::PomAll() && source != nullptr && enf == nullptr && land.GetA3TerrainMaterial(i) == nullptr)
            {
                const std::string base = TidewaterGround::BaseName(source->Name());
                if (TidewaterGround::HasOwnPart(base))
                {
                    const DecodedImage relief = _twGround.Relief(base, source);
                    Ref<Texture> tex;
                    if (relief.valid())
                        tex = _engine.TextBank()->CreateDynamic(relief.width, relief.height, relief.rgba.data(),
                                                                uint32_t(relief.rgba.size()), true);
                    const uint32_t lane = tex.GetRef() != nullptr ? bindLayer(tex.GetRef(), false) : 0u;
                    if (lane != 0)
                    {
                        static const float depth = []
                        {
                            const char* v = std::getenv("WGR_GROUND_POM_ALL_DEPTH");
                            return v != nullptr ? std::clamp(float(std::atof(v)), 0.0f, 0.3f) : 0.08f;
                        }();
                        static const float normal = []
                        {
                            const char* v = std::getenv("WGR_GROUND_POM_ALL_NORMAL");
                            return v != nullptr ? std::clamp(float(std::atof(v)), 0.0f, 16.0f) : 3.0f;
                        }();
                        _a3TerrainTextures.push_back(tex);
                        material.surface_normals[4] = lane;
                        material.surface_uvs[4].u[0] = depth;
                        material.surface_uvs[4].u[1] = 20.0f;
                        material.surface_uvs[4].u[2] = normal;
                        material.surface_uvs[4].u[3] = 16.0f;
                        ++ownRelief;
                    }
                }
            }
            if (enf != nullptr && enf->detail != nullptr)
            {
                material.enfusion = 1;
                material.detail_scale = enf->detailScale;
                material.middle_scale = enf->middleScale;
                material.middle_blend = enf->middleBlend;
                material.detail_max = enf->detailMax;
                material.detail_fade = enf->detailFade;
                for (int c = 0; c < 3; ++c)
                    material.middle_color[c] = enf->middleColor[c];
                if (enf->middle != nullptr)
                    material.middle = bindLayer(enf->middle, false);
                if (enf->normal != nullptr)
                {
                    material.tile_normal = bindLayer(enf->normal, false);
                    // RFG-110: an otherwise unused lane on native worlds (terrain.wgsl reads it
                    // only in the native branch, only with a tile_normal bound).
                    material.satellite_uv.v[3] = enf->parallax;
                }
                // RFG-PBR: the composited supertexture (terrain.wgsl, native branch). _pad0 = 2 marks
                // it; satellite_uv.u carries 1/extent and the material's SatMapBlend.
                if (_enfusionSatmap && _enfusionSatmapExtent > 0.0f)
                {
                    const uint32_t sat = bindLayer(_enfusionSatmap.GetRef(), false);
                    if (sat != 0)
                    {
                        material.satellite = sat;
                        material._pad0 = 2;
                        material.satellite_uv.u[0] = 1.0f / _enfusionSatmapExtent;
                        material.satellite_uv.u[1] = enf->satBlend;
                    }
                }
            }
        }
        // GROUND-PBR-SNOW (WGR_GROUND_PBR_SNOW=1, 2026-11-07): the snow cover's photographed set rides one extra
        // material past the layers (no cell names it); terrain.wgsl snow_pbr finds it as the LAST entry, by its kind
        // lane 10, and lays it wherever the dynamic snow cover lies (snowfall or the snowline), not on a terrain kind.
        // (kind 11, snowthin: the thin and pressed cover, the entry before it)
        if (GroundPbr::Enabled())
            for (const GroundPbrSet& set : GroundPbr::Catalog())
                if (set.kind == 11)
                {
                    WgrTerrainMaterial snowMaterial = materials.back();
                    for (int k = 0; k < 6; ++k)
                        snowMaterial.surfaces[k] = 0;
                    for (int k = 0; k < 4; ++k)
                        snowMaterial.surface_normals[k] = 0;
                    if (fillGroundPbr(snowMaterial, set, 11u))
                    {
                        materials.push_back(snowMaterial);
                        LOG_INFO(Graphics, "Ground PBR: thin-snow set {} bound as material {}", set.base.albedo,
                                 materials.size() - 1);
                    }
                    break;
                }
        if (GroundPbr::Enabled())
            for (const GroundPbrSet& set : GroundPbr::Catalog())
                if (set.kind == 10)
                {
                    WgrTerrainMaterial snowMaterial = materials.back();
                    for (int k = 0; k < 6; ++k)
                        snowMaterial.surfaces[k] = 0;
                    for (int k = 0; k < 4; ++k)
                        snowMaterial.surface_normals[k] = 0;
                    if (fillGroundPbr(snowMaterial, set, 10u))
                    {
                        materials.push_back(snowMaterial);
                        LOG_INFO(Graphics, "Ground PBR: snow set {} bound as material {}", set.base.albedo,
                                 materials.size() - 1);
                    }
                    break;
                }
        if (GroundPbr::Enabled())
            LOG_INFO(Graphics, "Ground PBR: layers per kind: grass {} forest {} gravel {} dirt {} field {} rock {} sand {}; "
                     "{} layers without their textures (the retail ground stays there)",
                     groundPbrLayers[3], groundPbrLayers[4], groundPbrLayers[5], groundPbrLayers[6], groundPbrLayers[7],
                     groundPbrLayers[2], groundPbrLayers[1], groundPbrMissing);
        // GROUND-POM-ALL: a layer carries ONE photographed set, its first kind's. Its second kind (the rock of a
        // grass-rock or sand-rock edge layer, the forest of a grass-forest one) found a set only where a neighbouring
        // cell carried it, within the cell blend -- inside the cell it fell back to Tidewater's flat procedural ground,
        // 5..12 % of each island's land (census 2026-11-19: Malden's mountain edges and scree, rock 2.6 %). The lane
        // surface_normals[4 + 1] names 1 + a material that carries the missing kind's set (terrain.wgsl tw_cell).
        int kindFallback = 0;
        if (GroundPbr::PomAll())
        {
            int carrier[16] = {};
            bool carrierPure[16] = {};
            for (int i = 0; i < materialCount; ++i)
            {
                const WgrTerrainMaterial& m = materials[size_t(i)];
                const uint32_t k = m.surface_normals[0];
                if (k == 0 || k >= 16 || m.surfaces[0] == 0)
                    continue;
                // a pure layer of the kind first: the set it carries is that kind's main one (not the cliff set)
                const bool pure = ((m.puddle_flags >> 20) & 15u) == 0u;
                if (carrier[k] == 0 || (pure && !carrierPure[k]))
                {
                    carrier[k] = i + 1;
                    carrierPure[k] = pure;
                }
            }
            for (int i = 0; i < materialCount; ++i)
            {
                WgrTerrainMaterial& m = materials[size_t(i)];
                const uint32_t ka = (m.puddle_flags >> 16) & 15u, kb = (m.puddle_flags >> 20) & 15u;
                const uint32_t own = m.surfaces[0] != 0 ? m.surface_normals[0] : 0u;
                const uint32_t missing = own != ka ? ka : (kb != 0 && kb != own ? kb : 0u);
                if (missing != 0 && missing < 16 && carrier[missing] != 0)
                {
                    m.surface_normals[5] = uint32_t(carrier[missing]);
                    ++kindFallback;
                }
            }
        }
        if (GroundPbr::RetailArh())
            LOG_INFO(Graphics, "OFP ground PBR: {} retail layers take a derived ARH, {} a derived normal (@OP_RetailHD, "
                     "WGR_OFP_GROUND_PBR)", retailArh, retailNormal);
        if (GroundPbr::PomAll())
            LOG_INFO(Graphics, "Ground POM all: {} OFP layers march their own relief, {} layers borrow their second kind's set "
                     "(WGR_GROUND_POM_ALL)", ownRelief, kindFallback);
        // Tidewater sand / rock (terrain.wgsl tw_beach_sand, tw_rock): how many layers, and where a
        // pure rock cell is, to aim a capture at
        if (_twDetail.GetRef() != nullptr)
        {
            int kinds[8] = {};
            for (int i = 0; i < materialCount; ++i)
                ++kinds[(materials[size_t(i)].puddle_flags >> 16) & 7u];
            const int sandLayers = kinds[1], rockLayers = kinds[2];
            const int range = land.GetLandRange();
            int rockX = -1, rockZ = -1;
            for (int z = 0; z < range && rockX < 0; ++z)
                for (int x = 0; x < range; ++x)
                {
                    const int id = land.GetTexture(z, x);
                    if (id < 0 || id >= materialCount || ((materials[size_t(id)].puddle_flags >> 16) & 15u) != 2u)
                        continue;
                    const std::string base = TidewaterGround::BaseName(land.GetTexture(id)->Name());
                    if (base.size() == 2)
                    {
                        rockX = x;
                        rockZ = z;
                        break;
                    }
                }
            // the pure field cell nearest the map's centre (capture aiming: mud, ruts)
            int fieldX = -1, fieldZ = -1;
            long best = -1;
            for (int z = 0; z < range; ++z)
                for (int x = 0; x < range; ++x)
                {
                    const int id = land.GetTexture(z, x);
                    if (id < 0 || id >= materialCount || TidewaterGround::BaseName(land.GetTexture(id)->Name()) != "pol")
                        continue;
                    const long d = long(x - range / 2) * (x - range / 2) + long(z - range / 2) * (z - range / 2);
                    if (best < 0 || d < best)
                    {
                        best = d;
                        fieldX = x;
                        fieldZ = z;
                    }
                }
            LOG_INFO(Graphics, "Tidewater ground: layers per pixel by first kind: sand {} rock {} grass {} forest {} gravel {} "
                     "dirt {} field {}, OFP image {}; first pure rock cell at {:.0f} {:.0f}; field cell nearest the centre at {:.0f} {:.0f}",
                     sandLayers, rockLayers, kinds[3], kinds[4], kinds[5], kinds[6], kinds[7], kinds[0],
                     (rockX + 0.5f) * land.GetLandGrid(), (rockZ + 0.5f) * land.GetLandGrid(),
                     (fieldX + 0.5f) * land.GetLandGrid(), (fieldZ + 0.5f) * land.GetLandGrid());
        }
    }
    else
    {
        for (int i = 0; i < materialCount; ++i)
        {
            const A3TerrainMaterial* source = land.GetA3TerrainMaterial(i);
            if (source == nullptr)
                continue;
            for (uint32_t slot = 0; slot < source->surfaceCount; ++slot)
            {
                if (source->surfaces[slot].GetLength() == 0)
                    continue;
                bool resolved = false;
                const uint32_t fallback = bindTexture(source->surfaces[slot], 0, resolved, false);
                if (resolved)
                {
                    materials[static_cast<size_t>(i)].legacy = fallback;
                    materials[static_cast<size_t>(i)].satellite = fallback;
                    break;
                }
            }
        }
    }

    std::vector<int> eagerIds;
    if (!paged)
    {
        eagerIds.resize(static_cast<size_t>(materialCount));
        for (int i = 0; i < materialCount; ++i)
            eagerIds[static_cast<size_t>(i)] = i;
    }
    const std::vector<int>& ids = paged ? *activeMaterials : eagerIds;
    size_t authored = 0;
    size_t complete = 0;
    // GROUND-WHITE: what the camera working set would sample instead of its authored image.
    // Layer 0 is the white pad; a satellite or mask that is not bound yet falls back to
    // another image. Counted so a flight can say "did not happen" instead of staying silent.
    size_t satelliteFallback = 0, maskFallback = 0, whiteColour = 0;
    // PERF-TERRAIN-PARALLEL-PREP: decode what the loop below binds synchronously, side by side, first. Pages
    // (satellite, mask, cell image) only when this bind does not defer them anyway.
    if (paged)
    {
        std::vector<Texture*> prep;
        const auto want = [&](const RStringB& name)
        {
            if (name.GetLength() == 0)
                return;
            auto hit = loaded.find(static_cast<const char*>(name));
            if (hit == loaded.end())
                hit = loaded.emplace(static_cast<const char*>(name), GlobLoadTexture(name)).first;
            if (Texture* raw = hit->second)
                prep.push_back(raw);
        };
        for (const int id : ids)
        {
            if (id < 0 || id >= materialCount)
                continue;
            const A3TerrainMaterial* source = land.GetA3TerrainMaterial(id);
            if (!_terrainPageDeferUploads)
                if (Texture* cell = land.GetTexture(id))
                    prep.push_back(cell);
            if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
                continue;
            if (!_terrainPageDeferUploads)
            {
                want(source->satellite);
                want(source->mask);
            }
            want(source->tileNormal);
            for (uint32_t slot = 0; slot < source->surfaceCount; ++slot)
            {
                want(source->surfaces[slot]);
                want(source->surfaceNormals[slot]);
            }
        }
        PrepareTerrainImagesParallel(prep);
    }
    for (const int id : ids)
    {
        if (id < 0 || id >= materialCount)
            continue;
        WgrTerrainMaterial& material = materials[static_cast<size_t>(id)];
        if (paged)
        {
            const uint32_t detailedFallback = bindLayer(land.GetTexture(id), true);
            if (detailedFallback != 0)
            {
                material.legacy = detailedFallback;
                material.satellite = detailedFallback;
            }
        }
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(id);
        if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
            continue;
        ++authored;
        const uint32_t fallback = material.legacy;
        bool satelliteResolved = false;
        bool maskResolved = false;
        material.satellite = bindTexture(source->satellite, fallback, satelliteResolved, paged);
        material.mask = bindTexture(source->mask, material.satellite, maskResolved, paged);
        bool normalResolved = false;
        material.tile_normal = bindTexture(source->tileNormal, 0, normalResolved, false);
        const auto setUvSource = [&](uint32_t slot, const A3TerrainUv& uv)
        {
            if (uv.worldPos)
                material.uv_source_mask |= 1u << slot;
        };
        setUvSource(0, source->satelliteUv);
        setUvSource(1, source->maskUv);
        std::copy(source->satelliteUv.u.begin(), source->satelliteUv.u.end(), material.satellite_uv.u);
        std::copy(source->satelliteUv.v.begin(), source->satelliteUv.v.end(), material.satellite_uv.v);
        std::copy(source->maskUv.u.begin(), source->maskUv.u.end(), material.mask_uv.u);
        std::copy(source->maskUv.v.begin(), source->maskUv.v.end(), material.mask_uv.v);
        material.surface_count = source->surfaceCount;
        // ARMA-GROUND-POM: the Arma 1 / Arma 2 / DayZ stacks take the shader's own depth (terrain.wgsl
        // arma_pom_depth) and, where a normal map's red is no height, the image that carries one.
        const bool armaPom = ArmaRelief::Enabled() && source->generation != 0 && source->generation != 3;
        if (armaPom)
            material.uv_source_mask |= WGR_TERRAIN_UV_ARMA_POM;
        bool anySurface = false;
        for (uint32_t slot = 0; slot < material.surface_count; ++slot)
        {
            bool surfaceResolved = false;
            material.surfaces[slot] = bindTexture(source->surfaces[slot], 0, surfaceResolved, false);
            Texture* relief = armaPom ? armaReliefFor(source->surfaceNormals[slot]) : nullptr;
            const uint32_t reliefLane = relief != nullptr ? bindLayer(relief, false) : 0u;
            material.surface_normals[slot] =
                reliefLane != 0 ? reliefLane : bindTexture(source->surfaceNormals[slot], 0, normalResolved, false);
            anySurface = anySurface || surfaceResolved;
            setUvSource(2 + slot, source->surfaceUvs[slot]);
            std::copy(source->surfaceUvs[slot].u.begin(), source->surfaceUvs[slot].u.end(),
                      material.surface_uvs[slot].u);
            std::copy(source->surfaceUvs[slot].v.begin(), source->surfaceUvs[slot].v.end(),
                      material.surface_uvs[slot].v);
        }
        satelliteFallback += !satelliteResolved && source->satellite.GetLength() != 0;
        maskFallback += !maskResolved;
        if (maskResolved && anySurface)
            ++complete;
    }

    // GROUND-WHITE: a material's colour must never be the white pad while it has ANY resident
    // image. The satellite is the authority and the legacy cell image its near/fallback twin, so
    // each stands in for the other; layer 0 only remains where neither resolved at all.
    for (const int id : ids)
    {
        if (id < 0 || id >= materialCount)
            continue;
        WgrTerrainMaterial& material = materials[static_cast<size_t>(id)];
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(id);
        const bool authoredStack = source != nullptr && source->surfaceCount != 0 && source->mask.GetLength() != 0;
        whiteColour += TerrainGroundFallback::ResolveWhiteFallback(material.legacy, material.satellite,
                                                                   authoredStack && TerrainGroundFallback::Enabled());
    }

    // RFG-PBR: the grass leans its native blades towards the same satellite (SatMapLerp).
    {
        uint64_t satHandle = 0;
        if (!paged && _enfusionSatmap && _enfusionSatmapExtent > 0.0f)
            satHandle = static_cast<TextureWgpu*>(_enfusionSatmap.GetRef())->EnsureUploaded();
        wgr_grass_set_satellite(WGR_OWNED(_renderer), satHandle);
    }
    Ref<Texture> previousSatmap = _automaticSatmap;
    if (!paged && authored == 0 && _enfusionGround.empty())
    {
        _automaticSatmap = BuildAutomaticSatmap(land);
        if (_automaticSatmap)
        {
            const uint32_t slot = bindLayer(_automaticSatmap, false);
            if (slot != 0)
                for (auto& material : materials)
                {
                    material.satellite = slot;
                    material._pad0 = 1; // Generated legacy far albedo, not an authored LCA.
                }
        }
    }
    else _automaticSatmap = nullptr;

    // GROUND-WHITE: hand the LRU the exact set this bind samples. Newly bound images are kept
    // resident; images the previous bind sampled and this one does not are released to it.
    {
        std::vector<Ref<Texture>> nowBound;
        nowBound.reserve(boundTextures.size());
        for (Texture* bound : boundTextures)
            if (bound != nullptr)
                nowBound.emplace_back(bound);
        for (const Ref<Texture>& old : _terrainBoundTextures)
            if (old && std::find(boundTextures.begin(), boundTextures.end(), old.GetRef()) == boundTextures.end())
                static_cast<TextureWgpu*>(old.GetRef())->SetTerrainBound(false);
        for (const Ref<Texture>& bound : nowBound)
            static_cast<TextureWgpu*>(bound.GetRef())->SetTerrainBound(TerrainGroundFallback::Enabled());
        _terrainBoundTextures = std::move(nowBound);
    }

    // Replace the terrain bind group before destroying pages referenced by the
    // previous group. Shared texture views then release cleanly on the Rust side.
    const double descriptorTotalMs = timings ? TerrainPageElapsedMs(timingStart) : 0.0;
    const auto acquireStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
    // PERF-TERRAIN-QUEUED-BIND (2026-10-20): a paged re-centre waited here for the render thread
    // (5-80 ms on DayZ). It now queues the bind to run on the render thread itself, in order with
    // the frame's resource operations, and evicts the unbound pages a few updates later, once the
    // queued bind has certainly run. The world-load build keeps the synchronous path.
    // POSEIDON_TERRAIN_QUEUED_BIND=0 = always synchronous.
    static const bool queuedBindEnabled = [] {
        const char* v = std::getenv("POSEIDON_TERRAIN_QUEUED_BIND");
        return !(v && v[0] == '0');
    }();
    const bool queuedBind = queuedBindEnabled && paged && _terrainPageQueuedBindAllowed;
    const size_t layerCount = handles.size(); // before a queued bind takes the array
    size_t evicted = 0;
    double acquireMs = 0.0, bindMs = 0.0;
    const auto evictionStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
    // the one-launch before/after capture (GroundPbr::SwitchedKindsHidden): keep the full set, upload
    // the switched kinds hidden while the flag is up; DrawTerrain re-uploads when it flips
    s_gpLastMaterials = materials;
    s_gpLastHidden = GroundPbr::SwitchedKindsHidden();
    if (s_gpLastHidden)
        HideSwitchedGroundPbr(materials);
    if (queuedBind)
    {
        _engine.QueueRendererCallback([handles = std::move(handles), materials = std::move(materials)](WgrRenderer* r)
        {
            wgr_terrain_set_ground_layers(r, handles.data(), static_cast<uint32_t>(handles.size()));
            wgr_terrain_set_materials(r, materials.data(), static_cast<uint32_t>(materials.size()));
        });
        for (TextureWgpu* old : oldPageTextures)
            if (old != nullptr && std::find(boundTextures.begin(), boundTextures.end(), old) == boundTextures.end() &&
                IsTerrainPageTextureName(old->Name()))
                _terrainPendingEvict.emplace_back(old);
        _terrainPendingEvictAge = 0;
    }
    else
    {
    EngineWgpu::AcquireProducerWindow("terrain ground layers");
    acquireMs = timings ? TerrainPageElapsedMs(acquireStart) : 0.0;
    const auto bindStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};
    wgr_terrain_set_ground_layers(WGR_OWNED(_renderer), handles.data(), static_cast<uint32_t>(handles.size()));
    wgr_terrain_set_materials(WGR_OWNED(_renderer), materials.data(), static_cast<uint32_t>(materials.size()));
    bindMs = timings ? TerrainPageElapsedMs(bindStart) : 0.0;
    for (TextureWgpu* old : oldPageTextures)
    {
        if (old != nullptr && std::find(boundTextures.begin(), boundTextures.end(), old) == boundTextures.end() &&
            IsTerrainPageTextureName(old->Name()))
        {
            old->EvictGpu();
            ++evicted;
        }
    }
    }

    if (timings)
    {
        const double evictionMs = TerrainPageElapsedMs(evictionStart);
        // Disjoint synchronous CPU phases; EnsureUploaded contains its own
        // reads/decodes/uploads and internal producer windows. acquireMs only
        // measures the explicit final terrain acquire, never GPU elapsed time.
        LOG_INFO(Graphics,
            "Wgpu terrain page timings: mode={} descriptors={} candidates={} layers={} evictions={} "
            "loadCalls={} ensureCalls={} descriptorMs={:.3f} loadOwnerMs={:.3f} ensureOwnerMs={:.3f} "
            "finalAcquireMs={:.3f} bindMs={:.3f} evictionMs={:.3f} uploadTotalMs={:.3f}",
            paged ? "paged" : "eager", materialCount, ids.size(), layerCount, evicted,
            loadCalls, ensureCalls, std::max(0.0, descriptorTotalMs - loadMs - ensureMs), loadMs, ensureMs,
            acquireMs, bindMs, evictionMs, TerrainPageElapsedMs(timingStart));
    }
    LOG_INFO(Graphics,
             "Wgpu terrain material pages: mode={} candidates={} authored={} complete={} layers={}/{} dropped={} "
             "evicted={} satelliteFallback={} maskFallback={} whiteColour={}",
             paged ? "paged" : "eager", ids.size(), authored, complete, layerCount, layerLimit, dropped,
             evicted, satelliteFallback, maskFallback, whiteColour);
}

void TerrainWgpu::UploadIndexMap(const Landscape& land)
{
    const int n = land.GetLandRange();
    if (n <= 0)
    {
        return;
    }
    // A cell names a terrain material, not a ground layer. The material array is a
    // storage buffer sized to the world's material count; the ground-layer cap
    // applies to the layer each material points at, which UploadGroundTextures
    // keeps in range. Clamping here to the layer cap silently collapsed every
    // material past it onto one texture -- on Takistan, 2,269 of 3,293.
    // CELL_LAYER_MASK reserves bit 15, so the material index must still fit 15 bits.
    const int maxMaterial = std::min(std::max(1, land.GetNTextures()), 0x8000) - 1;
    std::vector<uint16_t> indices(static_cast<size_t>(n) * n);
    for (int z = 0; z < n; z++)
    {
        for (int x = 0; x < n; x++)
        {
            // Same (col=x, row=z) orientation as the heightmap upload;
            // GetTexture(z, x) == GetTex(x, z) is the land cell's layer index.
            // Bit 15 marks non-simple (transition) textures, which map exactly
            // once onto their cell instead of tiling — the GL33 path's
            // ClampU|ClampV (see Landscape::ClampFlags).
            const int layer = std::clamp(land.GetTexture(z, x), 0, maxMaterial);
            uint16_t entry = static_cast<uint16_t>(layer);
            if (!land.TextureIsSimple(layer))
            {
                entry |= 0x8000;
            }
            indices[static_cast<size_t>(z) * n + x] = entry;
        }
    }
    EngineWgpu::AcquireProducerWindow("terrain index map");
    wgr_terrain_set_index_map(WGR_OWNED(_renderer), static_cast<uint32_t>(n), static_cast<uint32_t>(n), indices.data());
    // RFG-PBR: a native Reforger world's fine surface map for the blend (see terrain.wgsl
    // surface_grid); WGR_TERRAIN_SURFACE_MAP=0 keeps the land-cell index.
    {
        static const bool enabled = []
        {
            const char* v = std::getenv("WGR_TERRAIN_SURFACE_MAP");
            return !(v && v[0] == '0');
        }();
        int edge = 0;
        const std::vector<uint8_t>& map = land.GetEnfusionSurfaceMap(edge);
        _surfaceGrid = 0.0f;
        if (enabled && edge > 0 && map.size() == static_cast<size_t>(edge) * edge)
        {
            wgr_terrain_set_surface_map(WGR_OWNED(_renderer), static_cast<uint32_t>(edge), map.data());
            _surfaceGrid = land.GetLandGrid() * static_cast<float>(n) / static_cast<float>(edge);
            LOG_INFO(Graphics, "Wgpu terrain surface map: {}x{} native surface texels at {:.2f} m (land cells {:.2f} m)",
                     edge, edge, _surfaceGrid, land.GetLandGrid());
        }
        else
            wgr_terrain_set_surface_map(WGR_OWNED(_renderer), 0, nullptr);
    }
}

static bool StartsWithNoCase(const char* text, const char* prefix)
{
    if (text == nullptr || prefix == nullptr || *prefix == '\0')
    {
        return false;
    }
    for (; *prefix != '\0'; ++text, ++prefix)
    {
        if (*text == '\0')
        {
            return false;
        }
        char a = static_cast<char>(std::tolower(static_cast<unsigned char>(*text)));
        char b = static_cast<char>(std::tolower(static_cast<unsigned char>(*prefix)));
        // Archive prefixes and texture paths disagree about the separator often
        // enough that treating them as different characters loses whole banks.
        a = (a == '/') ? '\\' : a;
        b = (b == '/') ? '\\' : b;
        if (a != b)
        {
            return false;
        }
    }
    return true;
}

// Read one file out of the virtual filesystem (PBO or loose). Empty on failure;
// every caller here treats "absent" as a fallback, never as an error.
static std::vector<uint8_t> ReadVfsFile(const char* path)
{
    std::vector<uint8_t> bytes;
    QIFStreamB file;
    file.AutoOpen(path);
    if (file.fail() || file.rest() <= 0)
    {
        return bytes;
    }
    bytes.resize(static_cast<size_t>(file.rest()));
    file.read(bytes.data(), static_cast<int>(bytes.size()));
    return bytes;
}

namespace
{
constexpr int ObjectSatSize = 64;
struct ObjectSatView
{
    Vector3 lo = VZero, hi = VZero;
    std::vector<uint8_t> rgba;
    std::vector<float> height;
    std::array<float,4> average{};
};

// Temporary per-bake caches only. No extra GPU resources or per-frame object scan.
void BakeSatmapObjects(const Landscape& land, int size, std::vector<uint8_t>& pixels)
{
    const char* setting = std::getenv("WGR_OFP_SATMAP_OBJECTS");
    if (setting && std::strcmp(setting,"0") == 0) return;
    const auto started = std::chrono::steady_clock::now();
    std::unordered_map<const LODShapeWithShadow*,ObjectSatView> views;
    std::unordered_map<const Texture*,DecodedImage> textures;
    std::vector<float> top(size*size, -1e30f);
    constexpr size_t MaxModels = 2048, MaxTextures = 2048;
    const float metresPerPixel = land.GetLandGrid()*land.GetLandRange()/size;
    size_t stamped = 0, missing = 0, samples = 0;
    const auto textureImage = [&](Texture* texture) -> const DecodedImage* {
        if (!texture) return nullptr;
        if (const auto it = textures.find(texture); it != textures.end()) return &it->second;
        if (textures.size() >= MaxTextures) return nullptr;
        auto& dst = textures[texture];
        const char* source = static_cast<TextureWgpu*>(texture)->SourceName();
        const auto bytes = ReadVfsFile(source);
        if (bytes.empty()) return &dst;
        const auto src = DecodePAABuffer(bytes.data(),bytes.size(),!ContainsNoCase(source,".pac"));
        if (!src.valid()) return &dst;
        dst.width = dst.height = 64;
        dst.rgba.resize(64*64*4);
        if (!stbir_resize_uint8_linear(src.rgba.data(),src.width,src.height,src.width*4,
                                      dst.rgba.data(),64,64,64*4,STBIR_RGBA)) dst = {};
        return &dst;
    };
    // (PERF, 2026-10-14) Decode every texture the bake will meet up front, in parallel: the
    // serial decode of ~520 full PAA images was most of this bake's ~265 ms. Same models in the
    // same first-sight order and the same caps as the loop below, which then only finds them.
    {
        struct Job { Texture* texture; std::vector<uint8_t> bytes; bool pac; };
        std::vector<Job> jobs;
        std::unordered_set<const LODShapeWithShadow*> seenModels;
        for (int z=0; z<land.GetLandRange(); ++z) for (int x=0; x<land.GetLandRange(); ++x)
        {
            const auto& objects = land.GetObjects(z,x);
            for (int i=0; i<objects.Size(); ++i)
            {
                Object* object = objects[i];
                if (!object || (object->GetType() != Primary && object->GetType() != Network)) continue;
                auto* lod = object->GetShape();
                if (!lod || seenModels.count(lod) || seenModels.size() >= MaxModels) continue;
                seenModels.insert(lod);
                Shape* shape = nullptr;
                for (int l=0; l<lod->NLevels(); ++l)
                    if (lod->IsNormalLevel(l)) {shape=lod->Level(l); break;}
                if (!shape) continue;
                const float sx=shape->Max().X()-shape->Min().X(), sz=shape->Max().Z()-shape->Min().Z();
                if (!(sx>0.05f && sz>0.05f && sx<1000 && sz<1000 && shape->NFaces()<100000)) continue;
                for (Offset f=shape->BeginFaces(); f<shape->EndFaces(); shape->NextFace(f))
                {
                    Texture* texture = shape->Face(f).GetTexture();
                    if (!texture || textures.count(texture) || textures.size() >= MaxTextures) continue;
                    textures[texture]; // claimed; an unreadable file stays an empty image, as before
                    const char* source = static_cast<TextureWgpu*>(texture)->SourceName();
                    Job job{texture, ReadVfsFile(source), !ContainsNoCase(source,".pac")};
                    if (!job.bytes.empty()) jobs.push_back(std::move(job));
                }
            }
        }
        const unsigned threads = std::clamp(std::thread::hardware_concurrency(), 1u, 16u);
        std::vector<DecodedImage> decoded(jobs.size());
        std::vector<std::thread> pool;
        for (unsigned w = 0; w < threads; ++w)
            pool.emplace_back([&, w]
            {
                for (size_t j = w; j < jobs.size(); j += threads)
                {
                    const auto src = DecodePAABuffer(jobs[j].bytes.data(), jobs[j].bytes.size(), jobs[j].pac);
                    if (!src.valid()) continue;
                    DecodedImage dst;
                    dst.width = dst.height = 64;
                    dst.rgba.resize(64*64*4);
                    if (!stbir_resize_uint8_linear(src.rgba.data(),src.width,src.height,src.width*4,
                                                  dst.rgba.data(),64,64,64*4,STBIR_RGBA)) dst = {};
                    decoded[j] = std::move(dst);
                }
            });
        for (std::thread& t : pool) t.join();
        for (size_t j = 0; j < jobs.size(); ++j) textures[jobs[j].texture] = std::move(decoded[j]);
    }
    for (int z=0; z<land.GetLandRange(); ++z) for (int x=0; x<land.GetLandRange(); ++x)
    {
        const auto& objects = land.GetObjects(z,x);
        for (int i=0; i<objects.Size(); ++i)
        {
            Object* object = objects[i];
            if (!object || (object->GetType() != Primary && object->GetType() != Network)) continue;
            auto* lod = object->GetShape();
            if (!lod) continue;
            auto found = views.find(lod);
            if (found == views.end())
            {
                if (views.size() >= MaxModels) {++missing; continue;}
                auto& view = views[lod];
                Shape* shape = nullptr;
                for (int l=0; l<lod->NLevels(); ++l)
                    if (lod->IsNormalLevel(l)) {shape=lod->Level(l); break;}
                if (shape)
                {
                    view.lo=shape->Min(); view.hi=shape->Max();
                    const float sx=view.hi.X()-view.lo.X(), sz=view.hi.Z()-view.lo.Z();
                    if (sx>0.05f && sz>0.05f && sx<1000 && sz<1000 && shape->NFaces()<100000)
                    {
                        view.rgba.assign(ObjectSatSize*ObjectSatSize*4,0);
                        view.height.assign(ObjectSatSize*ObjectSatSize,-1e30f);
                        for (Offset f=shape->BeginFaces(); f<shape->EndFaces(); shape->NextFace(f))
                        {
                            const Poly& face=shape->Face(f);
                            const auto* image=textureImage(face.GetTexture());
                            if (!image || !image->valid()) continue;
                            for (int t=1; t+1<face.N(); ++t)
                            {
                                const int ids[3]={face.GetVertex(0),face.GetVertex(t),face.GetVertex(t+1)};
                                std::array<float,2> p[3]; float h[3]; UVPair uv[3];
                                for (int k=0;k<3;++k) {
                                    const auto& pos=shape->Pos(ids[k]);
                                    p[k]={(pos.X()-view.lo.X())/sx*ObjectSatSize,(pos.Z()-view.lo.Z())/sz*ObjectSatSize};
                                    h[k]=pos.Y(); uv[k]=shape->UV(ids[k]);
                                }
                                const int left=std::clamp(int(std::floor(std::min({p[0][0],p[1][0],p[2][0]}))),0,ObjectSatSize-1);
                                const int right=std::clamp(int(std::ceil(std::max({p[0][0],p[1][0],p[2][0]}))),0,ObjectSatSize-1);
                                const int low=std::clamp(int(std::floor(std::min({p[0][1],p[1][1],p[2][1]}))),0,ObjectSatSize-1);
                                const int high=std::clamp(int(std::ceil(std::max({p[0][1],p[1][1],p[2][1]}))),0,ObjectSatSize-1);
                                for(int v=low;v<=high;++v) for(int u=left;u<=right;++u) {
                                    std::array<float,3> w;
                                    if(!SatmapTriangleWeights(p[0],p[1],p[2],u+0.5f,v+0.5f,w)) continue;
                                    const int at=v*ObjectSatSize+u;
                                    const float height=w[0]*h[0]+w[1]*h[1]+w[2]*h[2];
                                    if(height<=view.height[at]) continue;
                                    float tu=0,tv=0;
                                    for(int k=0;k<3;++k){tu+=w[k]*uv[k].u;tv+=w[k]*uv[k].v;}
                                    if(!std::isfinite(tu)||!std::isfinite(tv)) continue;
                                    const int tx=std::clamp(int((tu-std::floor(tu))*64),0,63);
                                    const int ty=std::clamp(int((tv-std::floor(tv))*64),0,63);
                                    const auto* texel=&image->rgba[(ty*64+tx)*4];
                                    if(texel[3]<128) continue;
                                    std::copy_n(texel,3,&view.rgba[at*4]);
                                    view.rgba[at*4+3]=255; view.height[at]=height;
                                }
                            }
                        }
                        float covered=0;
                        for(size_t p=0;p<view.height.size();++p) if(view.rgba[p*4+3]) {
                            ++covered;
                            for(int c=0;c<3;++c)view.average[c]+=view.rgba[p*4+c];
                        }
                        if(covered>0)for(int c=0;c<3;++c)view.average[c]/=covered;
                        view.average[3]=covered/(ObjectSatSize*ObjectSatSize);
                    }
                }
                found=views.find(lod);
            }
            const auto& view=found->second;
            if(view.rgba.empty() || view.average[3]<=0){++missing;continue;}
            const Vector3 origin=object->PositionModelToWorld(VZero);
            const Vector3 ax=object->PositionModelToWorld(Vector3(1,0,0))-origin;
            const Vector3 az=object->PositionModelToWorld(Vector3(0,0,1))-origin;
            const float det=ax.X()*az.Z()-az.X()*ax.Z();
            if(std::abs(det)<0.01f)continue;
            float lx=1e30f,lz=1e30f,hx=-1e30f,hz=-1e30f;
            for(int c=0;c<4;++c){
                const auto p=object->PositionModelToWorld(Vector3(c&1?view.hi.X():view.lo.X(),0,c&2?view.hi.Z():view.lo.Z()));
                lx=std::min(lx,p.X()/metresPerPixel);hx=std::max(hx,p.X()/metresPerPixel);
                lz=std::min(lz,p.Z()/metresPerPixel);hz=std::max(hz,p.Z()/metresPerPixel);
            }
            if(hx<0||hz<0||lx>=size||lz>=size)continue;
            const bool tiny=(hx-lx<1.0f || hz-lz<1.0f);
            const int left=std::clamp(int(std::floor(lx)),0,size-1),right=std::clamp(int(std::floor(hx)),0,size-1);
            const int low=std::clamp(int(std::floor(lz)),0,size-1),high=std::clamp(int(std::floor(hz)),0,size-1);
            ++stamped;
            for(int py=low;py<=high;++py)for(int px=left;px<=right;++px){
                float alpha=1; std::array<float,3> rgb; float height=origin.Y()+view.hi.Y();
                if(tiny){
                    alpha=std::max(0.0f,std::min(float(px+1),hx)-std::max(float(px),lx))
                        *std::max(0.0f,std::min(float(py+1),hz)-std::max(float(py),lz))*view.average[3];
                    std::copy_n(view.average.begin(),3,rgb.begin());
                }else{
                    const float dx=(px+0.5f)*metresPerPixel-origin.X(),dz=(py+0.5f)*metresPerPixel-origin.Z();
                    const float u=((dx*az.Z()-dz*az.X())/det-view.lo.X())/(view.hi.X()-view.lo.X());
                    const float v=((dz*ax.X()-dx*ax.Z())/det-view.lo.Z())/(view.hi.Z()-view.lo.Z());
                    if(u<0||u>=1||v<0||v>=1)continue;
                    const int at=int(v*ObjectSatSize)*ObjectSatSize+int(u*ObjectSatSize);
                    if(!view.rgba[at*4+3])continue;
                    for(int c=0;c<3;++c)rgb[c]=view.rgba[at*4+c];
                    height=origin.Y()+view.height[at];
                }
                const int at=py*size+px;
                if(alpha<=0 || (!tiny && height<top[at]))continue;
                if(!tiny)top[at]=height;
                for(int c=0;c<3;++c)pixels[at*4+c]=uint8_t(std::clamp(pixels[at*4+c]*(1-alpha)+rgb[c]*alpha,0.0f,255.0f));
                ++samples;
            }
        }
    }
    LOG_INFO(Graphics,"OFP satmap objects: {} models, {} textures, {} instances, {} samples, {} skipped; {:.1f} ms",
             views.size(),textures.size(),stamped,samples,missing,
             std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count());
}
}

Texture* TerrainWgpu::TidewaterGroundLayer(const Landscape& land, Texture* layer)
{
    if (layer == nullptr || !TidewaterGround::Enabled())
        return layer;
    const std::string world = land.GetName() ? land.GetName() : "";
    if (world != _twGroundWorld)
    {
        _twGroundWorld = world;
        _twGroundBaked.clear();
    }
    for (const auto& [from, to] : _twGroundBaked)
        if (from == layer)
            return to.GetRef() != nullptr ? to.GetRef() : layer;
    _twGround.Prepare(land);
    _twGround.Precompute(land);
    EngineWgpu::AcquireProducerWindow("Tidewater ground layer");
    Ref<Texture> baked = _twGround.Bake(layer, _engine.TextBank());
    _twGroundBaked.emplace_back(layer, baked);
    if (baked.GetRef() != nullptr)
        LOG_INFO(Graphics, "Tidewater ground: {} recoloured", (const char*)layer->Name());
    return baked.GetRef() != nullptr ? baked.GetRef() : layer;
}

Ref<Texture> TerrainWgpu::BuildAutomaticSatmap(const Landscape& land)
{
    const char* enabled = std::getenv("WGR_OFP_SATMAP");
    const int count = land.GetNTextures(), range = land.GetLandRange();
    const int size = TerrainSatmapResolution(count, range);
    if ((enabled && std::strcmp(enabled,"0") == 0) || size == 0)
        return nullptr;
    const auto started = std::chrono::steady_clock::now();
    constexpr int tileSize = 16;
    using Tile = std::array<uint8_t,tileSize*tileSize*4>;
    std::vector<Tile> tiles(static_cast<size_t>(count));
    int decoded = 0;
    for (int i=0; i<count; ++i)
    {
        Texture* texture = land.GetTexture(i);
        if (!texture) return nullptr;
        const auto* wgpuTexture = static_cast<const TextureWgpu*>(texture);
        const char* sourceName = wgpuTexture->SourceName();
        const auto bytes = ReadVfsFile(sourceName);
        if (bytes.empty())
        {
            LOG_WARN(Graphics,"OFP automatic satmap skipped: missing source {}",texture->Name());
            return nullptr;
        }
        auto image = DecodePAABuffer(bytes.data(),bytes.size(),!ContainsNoCase(sourceName,".pac"));
        // Sinkhole W5: a world whose ground textures are loose PNG/JPG (the converted Forest island) decodes them
        // here too. Only reached when the PAA/PAC decode failed AND the source is a .png/.jpg, so the stock
        // worlds (all PAA/PAC) bake exactly as before.
        if (!image.valid() && (ContainsNoCase(sourceName,".png") || ContainsNoCase(sourceName,".jpg")))
        {
            int w=0,h=0,channels=0;
            if (stbi_uc* rgba = stbi_load_from_memory(bytes.data(),static_cast<int>(bytes.size()),&w,&h,&channels,4))
            {
                image.width=w; image.height=h;
                image.rgba.assign(rgba,rgba+static_cast<size_t>(w)*h*4);
                stbi_image_free(rgba);
            }
        }
        if (!image.valid())
        {
            LOG_WARN(Graphics,"OFP automatic satmap skipped: decode failed {}",texture->Name());
            return nullptr; // Never bake white missing tiles into a whole island.
        }
        // the far albedo agrees with the near ground: Tidewater's sand and soil here too
        if (TidewaterGround::Enabled())
        {
            _twGround.Prepare(land);
            _twGround.Precompute(land);
            const std::string base = TidewaterGround::BaseName(sourceName);
            DecodedImage cached;
            if (_twGround.Cached(base, cached) && cached.width == image.width && cached.height == image.height)
                image = std::move(cached);
            else
                _twGround.Recolour(base, image);
        }
        if (!stbir_resize_uint8_linear(image.rgba.data(),image.width,image.height,image.width*4,
                                      tiles[i].data(),tileSize,tileSize,tileSize*4,STBIR_RGBA)) return nullptr;
        ++decoded;
    }
    const auto sample = [&](int cx,int cz,float x,float z)
    {
        const int id = std::clamp(land.GetTexture(std::clamp(cz,0,range-1),std::clamp(cx,0,range-1)),0,count-1);
        const bool clampTile = land.ClampFlags(id) != NoClamp;
        float u = clampTile ? std::clamp(x-cx,0.0f,1.0f) : x-std::floor(x);
        float v = clampTile ? std::clamp(z-cz,0.0f,1.0f) : z-std::floor(z);
        const float px = u*tileSize-0.5f, pz = v*tileSize-0.5f;
        const int ix = static_cast<int>(std::floor(px)), iz = static_cast<int>(std::floor(pz));
        const float fx = px-ix, fz = pz-iz;
        std::array<float,3> color{};
        for (int j=0; j<2; ++j) for (int i=0; i<2; ++i)
        {
            const int tx = clampTile ? std::clamp(ix+i,0,tileSize-1) : (ix+i+tileSize)%tileSize;
            const int tz = clampTile ? std::clamp(iz+j,0,tileSize-1) : (iz+j+tileSize)%tileSize;
            const float weight = (i ? fx : 1-fx)*(j ? fz : 1-fz);
            for (int c=0; c<3; ++c) color[c] += tiles[id][(tz*tileSize+tx)*4+c]*weight;
        }
        return color;
    };
    std::vector<uint8_t> pixels(size*size*4);
    for (int z=0; z<size; ++z) for (int x=0; x<size; ++x)
    {
        const auto color = SampleTerrainSatmap((x+0.5f)*range/size,(z+0.5f)*range/size,sample);
        for (int c=0; c<3; ++c) pixels[(z*size+x)*4+c] = static_cast<uint8_t>(std::clamp(color[c]+0.5f,0.0f,255.0f));
        pixels[(z*size+x)*4+3] = 255;
    }
    BakeSatmapObjects(land,size,pixels);
    // Explicit diagnostic only: inspect the baked albedo without live 3D objects.
    if (const char* dump = std::getenv("WGR_OFP_SATMAP_DUMP"); dump && *dump)
    {
        const bool written = PNGWriter::WriteRGBA(dump,size,size,pixels.data());
        LOG_INFO(Graphics,"OFP satmap diagnostic {}: {}",written ? "written" : "failed",dump);
    }
    EngineWgpu::AcquireProducerWindow("automatic satellite albedo");
    Ref<Texture> result = _engine.TextBank()->CreateDynamic(size,size,pixels.data(),static_cast<uint32_t>(pixels.size()),true);
    LOG_INFO(Graphics,"OFP automatic satmap: {}x{} from {} tiles, {:.1f} ms, mipmapped ~{:.1f} MiB",size,size,decoded,
             std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-started).count(),
             double(size)*size*4*4/3/(1024*1024));
    return result;
}

void TerrainWgpu::BuildSurfaceCatalog(const Landscape& land)
{
    _surfaceCatalog = TerrainSurfaceCatalog{};

    // Which archives can possibly define THIS world's surfaces? The ones that own
    // its terrain images, and every mounted archive they nest inside. Offering
    // every mounted archive instead would parse 487 configs on an Arma 3 install.
    //
    // Measured against the retail installs, this is exactly the right net, and it
    // is the IMAGE PATHS that carry it -- follow the references, do not scan:
    //
    //   Stratis   surfaces  a3\map_stratis\data\layers\p_*.rvmat ->
    //                       a3\map_data\gdt_strdrygrass_co.paa
    //             mask      a3\map_stratis\data\layers\m_000_000_lca.paa
    //             CfgSurfaces + CfgSurfaceCharacters are in a3\map_data\config.bin
    //             the `class clutter` bodies are in a3\map_stratis\config.bin,
    //             which nothing but the MASK path reaches -- no surface texture
    //             lives under a3\map_stratis\.
    //   Takistan  surfaces  ca\takistan\data\tk_trava_co.paa, and that one
    //             archive's config.bin holds all three classes.
    //
    // Bank prefixes are stored with a trailing separator and nest, so a single
    // reference collects every ancestor that is actually mounted: `a3\`,
    // `a3\map_stratis\`, `a3\map_stratis\data\`, `a3\map_stratis\data\layers\`.
    // That is at most a handful of configs -- about 150 KB of raP on Stratis --
    // rather than the whole addon set.
    std::vector<std::string> owners;
    const auto note = [&](const RStringB& reference)
    {
        if (reference.GetLength() == 0)
        {
            return;
        }
        for (int b = 0; b < GFileBanks.Size(); ++b)
        {
            const RString prefix = GFileBanks[b].GetPrefix();
            if (prefix.GetLength() == 0 || !StartsWithNoCase(reference.Data(), prefix.Data()))
            {
                continue;
            }
            std::string owner(prefix.Data());
            if (std::find(owners.begin(), owners.end(), owner) == owners.end())
            {
                owners.push_back(std::move(owner));
            }
        }
    };
    const int materialCount = std::max(0, land.GetNTextures());
    for (int i = 0; i < materialCount; ++i)
    {
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(i);
        if (source == nullptr)
        {
            continue;
        }
        for (const RStringB& surface : source->surfaces)
        {
            note(surface);
        }
        // The mask, satellite and tile normal are the world's OWN images, so
        // they are what reaches the world's own addon -- which on Arma 3 is the
        // only archive carrying the `class clutter` bodies. Noting only the
        // surfaces found CfgSurfaces and missed every clutter model.
        note(source->mask);
        note(source->satellite);
        note(source->tileNormal);
    }
    // And the world by name, for a world mounted under its own addon rather than
    // loaded from a loose path.
    note(RStringB(land.GetName() ? land.GetName() : ""));

    // Escape hatch: point at extra configs without a rebuild when a world turns
    // out to declare its surfaces somewhere this rule does not reach.
    if (const char* extra = std::getenv("WGR_GRASS_SURFACE_CONFIGS"))
    {
        std::string list(extra);
        size_t start = 0;
        while (start <= list.size())
        {
            const size_t end = list.find(';', start);
            std::string one = list.substr(start, end == std::string::npos ? std::string::npos : end - start);
            if (!one.empty())
            {
                const std::vector<uint8_t> bytes = ReadVfsFile(one.c_str());
                if (!bytes.empty() && _surfaceCatalog.AddConfig(bytes))
                {
                    LOG_INFO(Graphics, "Wgpu grass surfaces: added config '{}' (WGR_GRASS_SURFACE_CONFIGS)", one);
                }
                else
                {
                    LOG_WARN(Graphics, "Wgpu grass surfaces: could not read config '{}'", one);
                }
            }
            if (end == std::string::npos)
            {
                break;
            }
            start = end + 1;
        }
    }

    // A world referencing an unbounded number of addons must not turn world load
    // into a config parse. Nothing observed comes close to this.
    constexpr size_t MaxSurfaceConfigs = 16;
    int offered = 0, accepted = 0;
    std::string parsedNames;
    for (const std::string& owner : owners)
    {
        if (static_cast<size_t>(offered) >= MaxSurfaceConfigs)
        {
            LOG_WARN(Graphics, "Wgpu grass surfaces: stopping at {} configs; {} archives were candidates",
                     MaxSurfaceConfigs, owners.size());
            break;
        }
        // `QFBank::GetPrefix()` already ends with the separator -- BankList::Load
        // mounts with `prefix + NATIVE_DIR_STR`, and `AutoBank` strips exactly
        // that length before looking the remainder up inside the archive. Adding
        // another one produced `a3\map_data\\config.bin`, whose remainder was
        // `\config.bin`, which is not an entry in any PBO. That is why every
        // Arma world reported "0 offered a config" and ran on the name heuristic.
        std::string path = owner;
        if (!path.empty() && path.back() != '\\' && path.back() != '/')
        {
            path += '\\';
        }
        path += "config.bin";
        const std::vector<uint8_t> bytes = ReadVfsFile(path.c_str());
        if (bytes.empty())
        {
            continue;
        }
        ++offered;
        if (_surfaceCatalog.AddConfig(bytes))
        {
            ++accepted;
            if (!parsedNames.empty())
            {
                parsedNames += ", ";
            }
            parsedNames += path;
        }
    }
    LOG_INFO(Graphics,
             "Wgpu grass surfaces: {} archive(s) own or contain this world's terrain images, {} offered a config, "
             "{} parsed -> {} surfaces, {} characters, {} clutter classes [{}]",
             owners.size(), offered, accepted, _surfaceCatalog.SurfaceCount(), _surfaceCatalog.CharacterCount(),
             _surfaceCatalog.ClutterCount(), parsedNames.empty() ? "none" : parsedNames);
}

namespace
{
// One clutter class's card: the plate it draws from, and the sub-rect of that
// plate its own geometry uses.
struct ClutterCard
{
    std::string plate;
    float u0 = 0.0f, v0 = 0.0f, u1 = 1.0f, v1 = 1.0f;
    int islands = 0; // >= 2: the plate is a sheet of plants and the card is one of them
    bool solid = false; // the model is a solid object (no `_ca` cut-out plate): not a card
    uint32_t odolVersion = 0;
    bool valid = false;
};

// Read a clutter p3d and take the plate it names plus the UV rect its faces
// occupy.
//
// The UVs are the AUTHORED answer and the reason this reads the model at all.
// A shared plate carries several classes -- `c_papaver_ca.paa` is one 2048
// square image serving three poppy models -- and each model uses only its own
// corner. Connected-component labelling on alpha was the cheap alternative and
// it is wrong here for a measurable reason: that plate is only 54.7% clear, so
// its sub-images sit close enough to merge, and a merged card draws two plants
// on one quad, which reads as a rendering bug nobody can attribute.
//
// Both generations load: Operation Arrowhead clutter is ODOL 49 and Arma 3's is
// ODOL 73, and the narrow readers cover both.
ClutterCard ReadClutterCard(const char* modelPath, const std::vector<uint8_t>& bytes)
{
    ClutterCard card;
    if (bytes.empty())
    {
        return card;
    }
    Poseidon::Model::Model model;
    try
    {
        model = Poseidon::Asset::Formats::ODOLLoader::loadFromBuffer(reinterpret_cast<const char*>(bytes.data()),
                                                                     static_cast<int>(bytes.size()), modelPath);
    }
    catch (const std::exception&)
    {
        return card;
    }

    // The most detailed VISUAL lod that carries faces. Geometry/memory/roadway
    // lods have no usable UVs and a clutter p3d ships several of them.
    const Poseidon::Model::LODLevel* best = nullptr;
    for (const Poseidon::Model::LODLevel& lod : model.lodLevels)
    {
        if (lod.purpose != Poseidon::Model::LodPurpose::Visual)
        {
            continue;
        }
        if (lod.mesh.triangles.empty() && lod.mesh.quads.empty())
        {
            continue;
        }
        if (best == nullptr || lod.resolution < best->resolution)
        {
            best = &lod;
        }
    }
    if (best == nullptr)
    {
        return card;
    }

    int material = -1;
    for (size_t i = 0; i < best->mesh.materials.size(); ++i)
    {
        const std::string& texture = best->mesh.materials[i].texturePath;
        if (texture.empty())
        {
            continue;
        }
        // `_ca` is the cut-out plate, which is the one that carries the plant.
        if (ContainsNoCase(texture.c_str(), "_ca."))
        {
            material = static_cast<int>(i);
            break;
        }
        if (material < 0)
        {
            material = static_cast<int>(i);
        }
    }
    if (material < 0)
    {
        return card;
    }
    card.plate = best->mesh.materials[static_cast<size_t>(material)].texturePath;
    card.odolVersion = model.sourceVersion;
    // A clutter model with no cut-out plate is a SOLID object: Sahrani's SmallRocks is
    // clutter_stone_small.p3d on an opaque `_co` stone texture. Stood up as a card it drew the
    // whole stone texture as an opaque grey square hanging over the meadow. A card cannot
    // stand in for a 3D object, so the class is left out (its surface keeps its plants, or
    // the primary card when it had none). OP_ARMA_CLUTTER_SOLID=1 = the old square.
    static const bool keepSolid = []
    {
        const char* v = std::getenv("OP_ARMA_CLUTTER_SOLID");
        return v != nullptr && v[0] == '1';
    }();
    if (!keepSolid && !ContainsNoCase(card.plate.c_str(), "_ca."))
    {
        card.solid = true;
        return card;
    }

    // Each face's own UV rect. The union of all of them is the card -- unless the plate is a
    // SHEET of whole plants that different faces pick from. Arma 1's clutter is authored that
    // way: clutter_grass_long_ca.paa is a 2x2 grid of four grass tufts, and one model's 112 faces
    // draw from all four. Its whole-plate box stood the grid upright on one quad, so the top
    // row of tufts hung half a card above the ground ("the grass is flying", owner, Sahrani
    // 2026-11-22). The faces' rects are therefore merged into islands (rects that overlap), and
    // when the plate splits into several islands of plant-sized pieces the card takes the one
    // the model draws most from. A plate whose faces form one island -- every OA/A3 plate
    // measured on Arma 1/2 -- comes out exactly as the union did. Arma 3 (`a3\`) plates keep the
    // union by default: several split into islands too, and nothing showed them floating, so they
    // are not changed unasked. OP_ARMA_CLUTTER_SUBRECT=0 = the union everywhere, =1 = islands on A3 too.
    struct Rect
    {
        float u0, v0, u1, v1, weight;
    };
    std::vector<Rect> faces;
    const auto faceRect = [&](const uint32_t* indices, int n)
    {
        Rect r{1e9f, 1e9f, -1e9f, -1e9f, 0.0f};
        for (int k = 0; k < n; ++k)
        {
            if (indices[k] >= best->mesh.vertices.size())
                return;
            const Poseidon::Model::Vector2& uv = best->mesh.vertices[indices[k]].uv;
            r.u0 = std::min(r.u0, uv.u);
            r.u1 = std::max(r.u1, uv.u);
            r.v0 = std::min(r.v0, uv.v);
            r.v1 = std::max(r.v1, uv.v);
        }
        r.weight = std::max(r.u1 - r.u0, 0.0f) * std::max(r.v1 - r.v0, 0.0f);
        faces.push_back(r);
    };
    for (const Poseidon::Model::Triangle& tri : best->mesh.triangles)
    {
        if (static_cast<int>(tri.materialIndex) != material)
            continue;
        const uint32_t idx[3] = {static_cast<uint32_t>(tri.indices[0]), static_cast<uint32_t>(tri.indices[1]),
                                 static_cast<uint32_t>(tri.indices[2])};
        faceRect(idx, 3);
    }
    for (const Poseidon::Model::Quad& quad : best->mesh.quads)
    {
        if (static_cast<int>(quad.materialIndex) != material)
            continue;
        const uint32_t idx[4] = {static_cast<uint32_t>(quad.indices[0]), static_cast<uint32_t>(quad.indices[1]),
                                 static_cast<uint32_t>(quad.indices[2]), static_cast<uint32_t>(quad.indices[3])};
        faceRect(idx, 4);
    }
    float u0 = 1e9f, v0 = 1e9f, u1 = -1e9f, v1 = -1e9f;
    for (const Rect& r : faces)
    {
        u0 = std::min(u0, r.u0);
        u1 = std::max(u1, r.u1);
        v0 = std::min(v0, r.v0);
        v1 = std::max(v1, r.v1);
    }
    static const int subRectMode = []
    {
        const char* v = std::getenv("OP_ARMA_CLUTTER_SUBRECT");
        return v == nullptr ? -1 : (v[0] == '0' ? 0 : 1);
    }();
    const bool subRects = subRectMode == 1 || (subRectMode < 0 && !StartsWithNoCase(modelPath, "a3\\"));
    if (subRects && faces.size() > 1)
    {
        // Islands: merge rects that overlap by more than a hairline (a texel's bleed between
        // neighbouring sheet cells must not join them), until nothing changes.
        std::vector<Rect> islands = faces;
        const float eps = 0.004f;
        bool merged = true;
        while (merged && islands.size() > 1)
        {
            merged = false;
            for (size_t i = 0; i < islands.size() && !merged; ++i)
            {
                for (size_t j = i + 1; j < islands.size(); ++j)
                {
                    Rect& a = islands[i];
                    const Rect& b = islands[j];
                    if (a.u0 < b.u1 - eps && b.u0 < a.u1 - eps && a.v0 < b.v1 - eps && b.v0 < a.v1 - eps)
                    {
                        a = Rect{std::min(a.u0, b.u0), std::min(a.v0, b.v0), std::max(a.u1, b.u1),
                                 std::max(a.v1, b.v1), a.weight + b.weight};
                        islands.erase(islands.begin() + static_cast<std::ptrdiff_t>(j));
                        merged = true;
                        break;
                    }
                }
            }
        }
        // A sheet of whole plants: several islands, each at least a fifth of the plate tall
        // (a leaf or stem piece of ONE plant laid out for UVs is smaller than that).
        int plantSized = 0;
        for (const Rect& r : islands)
            plantSized += (r.v1 - r.v0) >= 0.2f && (r.u1 - r.u0) >= 0.1f ? 1 : 0;
        if (islands.size() >= 2 && plantSized == static_cast<int>(islands.size()))
        {
            const Rect* pick = &islands[0];
            for (const Rect& r : islands)
                if (r.weight > pick->weight)
                    pick = &r;
            u0 = pick->u0;
            v0 = pick->v0;
            u1 = pick->u1;
            v1 = pick->v1;
            card.islands = static_cast<int>(islands.size());
        }
    }
    // A degenerate or out-of-range box means the model tiles or mirrors its
    // plate rather than taking a sub-rect; the whole plate is then the honest
    // answer, and it is what the previous whole-plate behaviour did anyway.
    if (u1 - u0 < 0.02f || v1 - v0 < 0.02f || u0 < -0.01f || v0 < -0.01f || u1 > 1.01f || v1 > 1.01f)
    {
        u0 = 0.0f;
        v0 = 0.0f;
        u1 = 1.0f;
        v1 = 1.0f;
    }
    card.u0 = std::clamp(u0, 0.0f, 1.0f);
    card.v0 = std::clamp(v0, 0.0f, 1.0f);
    card.u1 = std::clamp(u1, 0.0f, 1.0f);
    card.v1 = std::clamp(v1, 0.0f, 1.0f);
    card.valid = true;
    return card;
}

// One authored surface slot's contribution, resolved once per material.
struct SlotClutter
{
    float coverage = 0.0f;  // authored, unnormalised (see Coverage())
    uint8_t layerFirst = 0; // first atlas layer this surface's clutter occupies
    uint8_t layerCount = 0; // how many follow it; 0 = no clutter atlas run
    bool present = false;   // false for a hole: the slot has no surface
};

// The WLD-019 decode, on the CPU. The mask is an INDEXED selector, not a weight
// field: RGB is strictly one-hot and alpha takes three authored levels. The three
// levels are read as a partition of unity so a filtered texel between two of them
// crossfades instead of decoding as a level nobody painted.
inline void DecodeMaskWeights(const uint8_t* texel, float out[A3TerrainMaterial::MaxSurfaces])
{
    const float r = texel[0] * (1.0f / 255.0f);
    const float g = texel[1] * (1.0f / 255.0f);
    const float b = texel[2] * (1.0f / 255.0f);
    const float a = texel[3] * (1.0f / 255.0f);
    const float group = std::clamp((a - 0.5f) * 2.0f, 0.0f, 1.0f);   // alpha 1.0 -> RGB slots
    const float levelFour = 1.0f - std::abs(a - 0.5f) * 2.0f;        // alpha 0.5 -> slot 4
    const float levelFive = std::clamp(1.0f - a * 2.0f, 0.0f, 1.0f); // alpha 0.0 -> slot 5
    const float painted = std::min(r + g + b, 1.0f);
    out[0] = group * (1.0f - painted);
    out[1] = group * r;
    out[2] = group * g;
    out[3] = group * b;
    out[4] = levelFour;
    out[5] = levelFive;
}

// terrain.wgsl's `terrain_uv`, on the CPU: the transform is a basis, so u is the
// first component of aside/up/dir and v the second (WLD-019 bug 4).
inline void MaskUv(const A3TerrainUv& uv, float wx, float wy, float wz, float tileU, float tileV, float& outU,
                   float& outV)
{
    const float sx = uv.worldPos ? wx : tileU;
    const float sy = uv.worldPos ? wy : tileV;
    const float sz = uv.worldPos ? wz : 0.0f;
    outU = sx * uv.u[0] + sy * uv.u[1] + sz * uv.u[2] + uv.u[3];
    outV = sx * uv.v[0] + sy * uv.v[1] + sz * uv.v[2] + uv.v[3];
}

inline int WrapTexel(float coord, int dim)
{
    // The mask is sampled through a repeating sampler on the GPU.
    float f = coord - std::floor(coord);
    int t = static_cast<int>(f * static_cast<float>(dim));
    return std::clamp(t, 0, dim - 1);
}
} // namespace

// Build the world's clutter atlas: one 512-square layer per clutter class, the
// classes of a surface laid down consecutively so the shader can pick one with
// `first + hash*count`.
//
// Layer 0 is reserved for the loose primary photo card, so a surface that
// resolves nothing degrades to exactly today's look rather than to a hole.
bool TerrainWgpu::BuildClutterAtlas(const std::vector<std::pair<std::string, RStringB>>& surfaces,
                                    std::unordered_map<std::string, std::pair<uint8_t, uint8_t>>& outRuns,
                                    std::vector<uint8_t>& outLayers, uint32_t& outLayerCount)
{
    constexpr size_t LayerBytes = static_cast<size_t>(GrassAtlasSize) * GrassAtlasSize * 4u;
    outLayers.assign(LayerBytes * GrassAtlasLayers, 0u);
    outRuns.clear();
    outLayerCount = 1; // layer 0 is the loose primary, filled by the caller

    // Per generation, the alpha-weighted mean colour of the opaque texels we
    // actually put in the atlas. Arma 3's plates are authored a generation apart
    // from Operation Arrowhead's, and if one reads darker this is the number that
    // says so -- measured from the pixels in hand rather than assumed, because
    // both generations ship the same DXT5 `_ca` container and the format cannot
    // tell them apart.
    double toneSum[2][3] = {{0, 0, 0}, {0, 0, 0}};
    double toneWeight[2] = {0, 0};
    int cards = 0, missingModel = 0, missingPlate = 0, dropped = 0, solid = 0, arma1Cards = 0;
    std::string report;

    // ---- Phase 1: plan the atlas, serially ----------------------------------
    //
    // Model reads stay on the calling thread: QFBank is not MT-safe (MT_SAFE is 0
    // in QBStream.hpp), the same constraint the mask bake works under. Only the
    // decode, crop and rescale are parallel, and those are where the 715 ms
    // measured on Stratis actually goes.
    struct CardJob
    {
        uint32_t layer = 0;
        size_t plate = 0;
        ClutterCard card;
    };
    std::vector<CardJob> jobs;
    std::vector<std::string> platePaths;
    std::unordered_map<std::string, size_t> plateIds;
    _clutterBladeSkip = 0; // RFG-116: a native-world answer; Arma clutter keeps its blades

    for (const auto& [surfaceKey, character] : surfaces)
    {
        if (character.GetLength() == 0)
        {
            continue;
        }
        std::vector<TerrainSurfaceCatalog::Clutter> classes = _surfaceCatalog.ClutterFor(character.Data());
        // Highest probability first, so a run truncated by the run cap keeps
        // the plants that actually cover the ground.
        std::stable_sort(classes.begin(), classes.end(),
                         [](const TerrainSurfaceCatalog::Clutter& a, const TerrainSurfaceCatalog::Clutter& b)
                         { return a.probability > b.probability; });

        const uint32_t first = outLayerCount;
        uint32_t count = 0;
        for (const TerrainSurfaceCatalog::Clutter& entry : classes)
        {
            if (count >= GrassAtlasMaxRun || outLayerCount >= GrassAtlasLayers)
            {
                ++dropped;
                continue;
            }
            if (entry.model.GetLength() == 0)
            {
                // A class the config names but whose `class clutter` body we never
                // saw -- Stratis's StrGrassDryMediumgroup, at p<=0.35 not a rare
                // one. Skipped rather than substituted: putting a different plant
                // in its slot would be a silent wrong answer, and the surface
                // still has its other classes. A surface that loses ALL of them
                // falls back to layer 0 below.
                ++missingModel;
                continue;
            }
            const std::vector<uint8_t> modelBytes = ReadVfsFile(entry.model.Data());
            const ClutterCard card = ReadClutterCard(entry.model.Data(), modelBytes);
            if (card.solid)
            {
                ++solid;
                continue;
            }
            if (!card.valid || card.plate.empty())
            {
                ++missingModel;
                continue;
            }
            arma1Cards += card.odolVersion != 0 && card.odolVersion <= 40 ? 1 : 0;
            std::string plateKey = card.plate;
            std::transform(plateKey.begin(), plateKey.end(), plateKey.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            // One decode per PLATE, not per class: `c_papaver_ca.paa` serves three
            // classes and is 2048 square.
            auto plate = plateIds.find(plateKey);
            if (plate == plateIds.end())
            {
                plate = plateIds.emplace(plateKey, platePaths.size()).first;
                platePaths.push_back(card.plate);
            }
            jobs.push_back(CardJob{outLayerCount, plate->second, card});

            if (report.size() < 900)
            {
                char line[192];
                snprintf(line, sizeof(line), "%s%s@%u%s", report.empty() ? "" : ", ", entry.name.Data(), outLayerCount,
                         card.islands >= 2 ? "/sheet" : "");
                report += line;
            }
            ++outLayerCount;
            ++count;
            ++cards;
        }
        // No usable class: point the surface at the primary card rather than
        // leaving a run the shader would read as "no clutter" and then thin.
        outRuns[surfaceKey] = count > 0 ? std::make_pair(static_cast<uint8_t>(first), static_cast<uint8_t>(count))
                                        : std::make_pair(static_cast<uint8_t>(0), static_cast<uint8_t>(1));
    }

    // ---- Phase 2: read every distinct plate, serially -----------------------
    std::vector<std::vector<uint8_t>> plateBytes(platePaths.size());
    std::vector<std::vector<size_t>> jobsByPlate(platePaths.size());
    size_t plateTotal = 0;
    for (size_t i = 0; i < platePaths.size(); ++i)
    {
        plateBytes[i] = ReadVfsFile(platePaths[i].c_str());
        plateTotal += plateBytes[i].size();
    }
    for (size_t j = 0; j < jobs.size(); ++j)
    {
        jobsByPlate[jobs[j].plate].push_back(j);
    }

    // ---- Phase 3: decode, crop and rescale, in parallel over PLATES ---------
    //
    // Over plates rather than cards, because the decode is the cost and cards
    // sharing a plate must not decode it twice. Every job writes only its own
    // layer and the layers are disjoint, so no job can race another. Tone is
    // accumulated per plate and reduced afterwards rather than through an atomic.
    struct PlateTone
    {
        double sum[3] = {0.0, 0.0, 0.0};
        double weight = 0.0;
        int generation = 0;
        bool decoded = false;
    };
    std::vector<PlateTone> plateTone(platePaths.size());
    const auto runPlates = [&](uint32_t begin, uint32_t end)
    {
        for (uint32_t i = begin; i < end; ++i)
        {
            if (plateBytes[i].empty() || jobsByPlate[i].empty())
            {
                continue;
            }
            const DecodedImage image = DecodePAABuffer(plateBytes[i].data(), plateBytes[i].size(), /*isPaa=*/true);
            if (!image.valid())
            {
                continue;
            }
            plateTone[i].decoded = true;
            plateTone[i].generation = StartsWithNoCase(platePaths[i].c_str(), "a3\\") ? 1 : 0;
            for (size_t j : jobsByPlate[i])
            {
                const ClutterCard& card = jobs[j].card;
                const int x0 =
                    std::clamp(static_cast<int>(card.u0 * static_cast<float>(image.width)), 0, image.width - 1);
                const int x1 = std::clamp(static_cast<int>(std::ceil(card.u1 * static_cast<float>(image.width))),
                                          x0 + 1, image.width);
                const int y0 =
                    std::clamp(static_cast<int>(card.v0 * static_cast<float>(image.height)), 0, image.height - 1);
                const int y1 = std::clamp(static_cast<int>(std::ceil(card.v1 * static_cast<float>(image.height))),
                                          y0 + 1, image.height);
                const uint8_t* src = image.rgba.data() + (static_cast<size_t>(y0) * image.width + x0) * 4u;
                uint8_t* dst = outLayers.data() + static_cast<size_t>(jobs[j].layer) * LayerBytes;
                stbir_resize_uint8_linear(src, x1 - x0, y1 - y0, image.width * 4, dst, GrassAtlasSize, GrassAtlasSize,
                                          GrassAtlasSize * 4, STBIR_RGBA);
                for (size_t t = 0; t < LayerBytes; t += 4)
                {
                    const double a = dst[t + 3] / 255.0;
                    if (a <= 0.5)
                        continue;
                    plateTone[i].sum[0] += dst[t + 0] * a;
                    plateTone[i].sum[1] += dst[t + 1] * a;
                    plateTone[i].sum[2] += dst[t + 2] * a;
                    plateTone[i].weight += a;
                }
            }
        }
    };
    TaskPool* pool = GetGlobalTaskPool();
    if (pool != nullptr && platePaths.size() > 1)
    {
        pool->ParallelFor(static_cast<uint32_t>(platePaths.size()), runPlates);
    }
    else
    {
        runPlates(0, static_cast<uint32_t>(platePaths.size()));
    }

    // ---- Phase 4: reduce ----------------------------------------------------
    for (size_t i = 0; i < plateTone.size(); ++i)
    {
        if (!plateTone[i].decoded)
        {
            missingPlate += static_cast<int>(jobsByPlate[i].size());
            cards -= static_cast<int>(jobsByPlate[i].size());
            continue;
        }
        const int g = plateTone[i].generation;
        toneSum[g][0] += plateTone[i].sum[0];
        toneSum[g][1] += plateTone[i].sum[1];
        toneSum[g][2] += plateTone[i].sum[2];
        toneWeight[g] += plateTone[i].weight;
    }
    LOG_INFO(Graphics, "Wgpu grass clutter plates: {} distinct, {:.1f} MB read, decoded on {} thread(s)",
             platePaths.size(), plateTotal / (1024.0 * 1024.0), pool ? pool->ThreadCount() : 1u);

    for (int generation = 0; generation < 2; ++generation)
    {
        if (toneWeight[generation] <= 0.0)
            continue;
        LOG_INFO(Graphics,
                 "Wgpu grass clutter tone ({}): alpha-weighted mean of opaque texels = ({:.3f}, {:.3f}, {:.3f})",
                 generation == 1 ? "Arma 3" : "Arma 2/OA", toneSum[generation][0] / toneWeight[generation] / 255.0,
                 toneSum[generation][1] / toneWeight[generation] / 255.0,
                 toneSum[generation][2] / toneWeight[generation] / 255.0);
    }
    LOG_INFO(Graphics,
             "Wgpu grass clutter atlas: {} cards over {} layers of {} ({} classes had no model, {} no readable plate, "
             "{} solid objects left out, {} dropped at the {}-per-surface / {}-layer caps) [{}]",
             cards, outLayerCount, GrassAtlasLayers, missingModel, missingPlate, solid, dropped, GrassAtlasMaxRun,
             GrassAtlasLayers, report.empty() ? "none" : report);
    _clutterArma1 = cards > 0 && arma1Cards * 2 > cards;
    if (_clutterArma1)
        LOG_INFO(Graphics, "Wgpu grass clutter atlas: {} of {} cards are Arma 1 clutter -> procedural grass is drawn "
                           "instead ({}; OP_ARMA_PROC_GRASS=0 keeps the cards)",
                 arma1Cards, cards, GrassMapClutterPrefersProcedural() ? "on" : "OFF by OP_ARMA_PROC_GRASS");
    return cards > 0;
}

bool TerrainWgpu::GrassMapClutterPrefersProcedural() const
{
    static const bool enabled = []
    {
        const char* v = std::getenv("OP_ARMA_PROC_GRASS");
        return v == nullptr || v[0] != '0';
    }();
    return enabled && _clutterArma1 && GrassHasMapClutterAtlas();
}

// Taps per land-cell axis. 4x4 is the smallest grid that resolves a coverage
// FRACTION rather than a yes/no from one texel, which is what turns a mask edge
// into a thinning field instead of a new hard boundary one step finer than the
// old one. On Stratis a 4 m cell spans 4 mask texels, so this is a full cover.
constexpr int GrassMaskTapsPerAxis = 4;

bool TerrainWgpu::BakeAuthoredGrassMask(const Landscape& land, std::vector<uint32_t>& geography, bool refreshSelection)
{
    const int n = land.GetLandRange();
    const int materialCount = std::max(0, land.GetNTextures());
    if (n <= 0 || materialCount <= 0)
    {
        return false;
    }
    const size_t cells = static_cast<size_t>(n) * static_cast<size_t>(n);
    const std::string world = land.GetName() ? land.GetName() : "";

    // Applies the baked answer, filtered by the dev panel's per-material
    // selection. Separated from the bake itself so a live toggle costs a pass
    // over the cells rather than a decode of every mask on the map.
    const auto apply = [&]()
    {
        for (int z = 0; z < n; ++z)
        {
            for (int x = 0; x < n; ++x)
            {
                const size_t cell = static_cast<size_t>(z) * static_cast<size_t>(n) + static_cast<size_t>(x);
                const uint32_t baked = _grassAuthoredCells[cell];
                if ((baked & GrassAuthoredCell) == 0)
                {
                    continue; // no authored mask here: the legacy answer stands
                }
                const int material = land.GetTexture(z, x);
                const bool selected = material >= 0 && material < static_cast<int>(_grassSurfaceEnabled.size()) &&
                                      _grassSurfaceEnabled[static_cast<size_t>(material)];
                uint32_t word = (geography[cell] & ~GrassBakedMask) | baked;
                if (!selected)
                {
                    word &= ~GrassTextureCell;
                }
                geography[cell] = word;
            }
        }
    };

    // ---- Resolve every material's slots to a clutter coverage ---------------
    //
    // The catalogue is the authority where it answers. Where it does not -- an
    // OFP world, or an Arma archive whose config we could not read -- the slot's
    // own texture NAME is the fallback, which is still a per-texel answer and so
    // still strictly better than the per-material name match it replaces.
    std::vector<std::array<SlotClutter, A3TerrainMaterial::MaxSurfaces>> slots(static_cast<size_t>(materialCount));
    std::unordered_map<std::string, float> coverageCache;
    // Distinct clutter-bearing surfaces, in first-seen order, with the character
    // each resolved to. This is what the atlas runs are laid down from, so the
    // order is deterministic for a given world.
    std::vector<std::pair<std::string, RStringB>> clutterSurfaces;
    float maxCoverage = 0.0f;
    int authoredMaterials = 0;
    int byCatalogue = 0, byName = 0;
    // Every distinct surface, with the character and coverage it resolved to.
    // This is the line to read when the question is "is the map's own config
    // reaching us": a world running on the name fallback reports every surface
    // at exactly 1.00 with no character, and one reading its config reports the
    // authored spread. `models` is how many of the character's clutter classes
    // found a `model=`, which is zero when the world's own addon is not mounted
    // even though CfgSurfaceCharacters was.
    std::string surfaceReport;
    for (int m = 0; m < materialCount; ++m)
    {
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(m);
        if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
        {
            continue;
        }
        ++authoredMaterials;
        for (unsigned char s = 0; s < source->surfaceCount && s < A3TerrainMaterial::MaxSurfaces; ++s)
        {
            const RStringB& surface = source->surfaces[s];
            if (surface.GetLength() == 0)
            {
                continue; // a hole keeps its slot but grows nothing
            }
            SlotClutter& slot = slots[static_cast<size_t>(m)][s];
            slot.present = true;
            std::string key(surface.Data());
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const auto cached = coverageCache.find(key);
            if (cached != coverageCache.end())
            {
                slot.coverage = cached->second;
            }
            else
            {
                float coverage = 0.0f;
                size_t models = 0, clutterCount = 0;
                const RStringB character = _surfaceCatalog.Character(surface.Data());
                if (character.GetLength() != 0)
                {
                    coverage = _surfaceCatalog.Coverage(character.Data());
                    for (const TerrainSurfaceCatalog::Clutter& entry : _surfaceCatalog.ClutterFor(character.Data()))
                    {
                        ++clutterCount;
                        models += entry.model.GetLength() != 0 ? 1 : 0;
                    }
                    if (coverage > 0.0f)
                    {
                        ++byCatalogue;
                    }
                }
                const bool authoredAnswer = coverage > 0.0f;
                if (coverage <= 0.0f && !_surfaceCatalog.Declares(surface.Data()) && IsGrassSurfaceName(surface.Data()))
                {
                    // No authored probability to scale by; treat it as a full
                    // field so a config-less install still gets its meadows.
                    // Only when the catalogue said NOTHING about the surface: one
                    // the map itself declares as `character = "Empty"` grows
                    // nothing, and guessing from its name would put the grass
                    // straight back where the map says there is none.
                    coverage = 1.0f;
                    ++byName;
                }
                if (coverage > 0.0f)
                {
                    clutterSurfaces.emplace_back(key, character);
                    char line[192];
                    snprintf(line, sizeof(line), "%s%s -> %s %.2f (%zu/%zu models)", surfaceReport.empty() ? "" : ", ",
                             key.c_str(), authoredAnswer ? character.Data() : "<by name>", coverage, models,
                             clutterCount);
                    surfaceReport += line;
                }
                coverageCache.emplace(key, coverage);
                slot.coverage = coverage;
            }
            if (slot.coverage > 0.0f)
            {
                maxCoverage = std::max(maxCoverage, slot.coverage);
            }
        }
    }
    if (authoredMaterials == 0)
    {
        return false; // every OFP world takes this exit before touching anything
    }
    if (maxCoverage <= 0.0f)
    {
        LOG_WARN(Graphics,
                 "Wgpu grass: {} authored materials but no surface on this world grows clutter; keeping the legacy "
                 "per-layer classification",
                 authoredMaterials);
        return false;
    }

    // The map's own plants. Built once per world, from the same surface list the
    // coverage came from, so a surface's atlas run and its density are two
    // statements about one authored character rather than two guesses.
    std::unordered_map<std::string, std::pair<uint8_t, uint8_t>> atlasRuns;
    const auto atlasStarted = std::chrono::steady_clock::now();
    const bool haveAtlas = BuildClutterAtlas(clutterSurfaces, atlasRuns, _clutterAtlas, _clutterAtlasLayers);
    const double atlasMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - atlasStarted).count();
    if (!haveAtlas)
    {
        // Nothing usable: drop the buffer so UploadGrassTuft keeps the loose
        // photo cards rather than uploading 32 blank layers.
        _clutterAtlas.clear();
        _clutterAtlasLayers = 0;
    }
    LOG_INFO(Graphics, "Wgpu grass clutter atlas: {:.0f} ms", atlasMs);
    // Attach each slot to its surface's run.
    for (int m = 0; m < materialCount; ++m)
    {
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(m);
        if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
        {
            continue;
        }
        for (unsigned char s = 0; s < source->surfaceCount && s < A3TerrainMaterial::MaxSurfaces; ++s)
        {
            SlotClutter& slot = slots[static_cast<size_t>(m)][s];
            if (!slot.present || slot.coverage <= 0.0f)
            {
                continue;
            }
            std::string key(source->surfaces[s].Data());
            std::transform(key.begin(), key.end(), key.begin(),
                           [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
            const auto run = atlasRuns.find(key);
            if (run != atlasRuns.end())
            {
                slot.layerFirst = run->second.first;
                slot.layerCount = run->second.second;
            }
        }
    }

    // Re-derive the dev panel's per-material selection from the authored
    // surfaces. Before this it came from matching the material's slot-0 texture
    // NAME, which is the defect being fixed: 271 of Stratis's 479 materials read
    // as `gdt_strbeach` and grew nothing at all, whatever their mask painted.
    if (refreshSelection && static_cast<int>(_grassSurfaceEnabled.size()) == materialCount)
    {
        int selectable = 0;
        for (int m = 0; m < materialCount; ++m)
        {
            const A3TerrainMaterial* source = land.GetA3TerrainMaterial(m);
            if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
            {
                continue; // no authored mask: the legacy name/class answer stands
            }
            bool hasClutter = false;
            for (const SlotClutter& slot : slots[static_cast<size_t>(m)])
            {
                hasClutter = hasClutter || slot.coverage > 0.0f;
            }
            _grassSurfaceEnabled[static_cast<size_t>(m)] = hasClutter;
            selectable += hasClutter ? 1 : 0;
        }
        LOG_INFO(Graphics, "Wgpu grass surfaces: {} of {} authored materials carry a clutter-bearing surface",
                 selectable, materialCount);
    }

    // A live dev-panel toggle re-enters here with the same world; re-applying the
    // cached bake costs a pass over the cells instead of decoding every mask.
    if (_grassAuthoredWorld == world && _grassAuthoredCells.size() == cells)
    {
        apply();
        return true;
    }

    // ---- Group cells by the mask they resolve through -----------------------
    //
    // A mask serves every variant of its satellite tile -- Stratis has 479
    // materials over 64 masks, Takistan 3,293 over 220 -- so decoding per
    // material would decode each image seven to fifteen times over.
    std::unordered_map<std::string, int> maskIds;
    std::vector<std::string> maskPaths;
    std::vector<int> materialMask(static_cast<size_t>(materialCount), -1);
    for (int m = 0; m < materialCount; ++m)
    {
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(m);
        if (source == nullptr || source->surfaceCount == 0 || source->mask.GetLength() == 0)
        {
            continue;
        }
        std::string key(source->mask.Data());
        std::transform(key.begin(), key.end(), key.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        const auto found = maskIds.find(key);
        if (found != maskIds.end())
        {
            materialMask[static_cast<size_t>(m)] = found->second;
            continue;
        }
        const int id = static_cast<int>(maskPaths.size());
        maskIds.emplace(key, id);
        maskPaths.emplace_back(source->mask.Data());
        materialMask[static_cast<size_t>(m)] = id;
    }
    if (maskPaths.empty())
    {
        return false;
    }

    const size_t cellCount = cells;
    std::vector<uint32_t> cellsByMask(cellCount);
    std::vector<uint32_t> maskOffset(maskPaths.size() + 2, 0); // +1 for the "no mask" bucket
    {
        // Counting sort: one pass to count, one to place. 16 MB of indices on a
        // 2048-cell world, against 268 MB if every decoded mask were kept live.
        for (int z = 0; z < n; ++z)
        {
            for (int x = 0; x < n; ++x)
            {
                const int material = land.GetTexture(z, x);
                const int mask =
                    (material >= 0 && material < materialCount) ? materialMask[static_cast<size_t>(material)] : -1;
                ++maskOffset[static_cast<size_t>(mask + 1) + 1];
            }
        }
        for (size_t i = 1; i < maskOffset.size(); ++i)
        {
            maskOffset[i] += maskOffset[i - 1];
        }
        std::vector<uint32_t> cursor(maskOffset.begin(), maskOffset.end() - 1);
        for (int z = 0; z < n; ++z)
        {
            for (int x = 0; x < n; ++x)
            {
                const int material = land.GetTexture(z, x);
                const int mask =
                    (material >= 0 && material < materialCount) ? materialMask[static_cast<size_t>(material)] : -1;
                cellsByMask[cursor[static_cast<size_t>(mask + 1)]++] =
                    static_cast<uint32_t>(z) * static_cast<uint32_t>(n) + static_cast<uint32_t>(x);
            }
        }
    }

    // ---- Decode each mask once and answer its own cells ---------------------
    const float landGrid = land.GetLandGrid();
    const float originX = _params.world_origin.x;
    const float originZ = _params.world_origin.y;
    const float invMax = 1.0f / maxCoverage;
    std::atomic<uint32_t> decoded{0};
    std::atomic<uint32_t> missing{0};
    std::atomic<uint64_t> maskBytes{0};

    const auto processMask = [&](size_t maskIndex, const std::vector<uint8_t>& bytes)
    {
        const uint32_t begin = maskOffset[maskIndex + 1];
        const uint32_t end = maskOffset[maskIndex + 2];
        if (begin >= end)
        {
            return; // a mask nobody's cells use
        }
        const DecodedImage image = DecodePAABuffer(bytes.data(), bytes.size(), /*isPaa=*/true);
        if (!image.valid())
        {
            missing.fetch_add(1, std::memory_order_relaxed);
            return;
        }
        decoded.fetch_add(1, std::memory_order_relaxed);
        const int mw = image.width;
        const int mh = image.height;
        const uint8_t* pixels = image.rgba.data();
        constexpr float tapStep = 1.0f / static_cast<float>(GrassMaskTapsPerAxis);
        for (uint32_t c = begin; c < end; ++c)
        {
            const uint32_t cell = cellsByMask[c];
            const int x = static_cast<int>(cell % static_cast<uint32_t>(n));
            const int z = static_cast<int>(cell / static_cast<uint32_t>(n));
            const int material = land.GetTexture(z, x);
            if (material < 0 || material >= materialCount)
            {
                continue;
            }
            const A3TerrainMaterial* source = land.GetA3TerrainMaterial(material);
            if (source == nullptr)
            {
                continue;
            }
            const auto& slotTable = slots[static_cast<size_t>(material)];
            const float height = land.GetHeight(z, x);
            float coverageSum = 0.0f;
            int histogram[A3TerrainMaterial::MaxSurfaces] = {0, 0, 0, 0, 0, 0};
            for (int tz = 0; tz < GrassMaskTapsPerAxis; ++tz)
            {
                for (int tx = 0; tx < GrassMaskTapsPerAxis; ++tx)
                {
                    const float fx = static_cast<float>(x) + (static_cast<float>(tx) + 0.5f) * tapStep;
                    const float fz = static_cast<float>(z) + (static_cast<float>(tz) + 0.5f) * tapStep;
                    const float wx = originX + fx * landGrid;
                    const float wz = originZ + fz * landGrid;
                    float u = 0.0f, v = 0.0f;
                    MaskUv(source->maskUv, wx, height, wz, fx, fz, u, v);
                    const uint8_t* texel = pixels + (static_cast<size_t>(WrapTexel(v, mh)) * static_cast<size_t>(mw) +
                                                     static_cast<size_t>(WrapTexel(u, mw))) *
                                                        4u;
                    float weights[A3TerrainMaterial::MaxSurfaces];
                    DecodeMaskWeights(texel, weights);
                    // Argmax over the slots this material actually filled. A hole
                    // must not win: the source says there is no surface there, and
                    // handing its weight to a neighbour is exactly the renumbering
                    // bug WLD-019 records.
                    int best = -1;
                    float bestWeight = 0.0f;
                    for (unsigned char s = 0; s < source->surfaceCount && s < A3TerrainMaterial::MaxSurfaces; ++s)
                    {
                        if (!slotTable[s].present)
                        {
                            continue;
                        }
                        if (best < 0 || weights[s] > bestWeight)
                        {
                            best = s;
                            bestWeight = weights[s];
                        }
                    }
                    if (best < 0)
                    {
                        continue;
                    }
                    coverageSum += slotTable[static_cast<size_t>(best)].coverage;
                    ++histogram[best];
                }
            }
            constexpr float taps = static_cast<float>(GrassMaskTapsPerAxis * GrassMaskTapsPerAxis);
            const float normalised = std::clamp((coverageSum / taps) * invMax, 0.0f, 1.0f);
            const uint32_t quantised = static_cast<uint32_t>(std::lround(normalised * 127.0f));
            // The dominant CLUTTER-bearing surface, not the dominant surface. A
            // cell that is mostly beach with a corner of dry grass grows dry
            // grass, so that is the variety its id has to name; the beach's id
            // would say nothing about the blades actually standing there.
            int dominant = -1;
            for (int s = 0; s < static_cast<int>(A3TerrainMaterial::MaxSurfaces); ++s)
            {
                if (histogram[s] <= 0 || slotTable[static_cast<size_t>(s)].layerCount == 0)
                {
                    continue;
                }
                if (dominant < 0 || histogram[s] > histogram[dominant])
                {
                    dominant = s;
                }
            }
            // The cell grows the plants its dominant clutter-bearing surface
            // declares. The run is contiguous, so this is two small fields and
            // the shader needs no table: see the geography word layout above.
            const uint32_t runFirst = dominant >= 0 ? slotTable[static_cast<size_t>(dominant)].layerFirst : 0u;
            const uint32_t runCount = dominant >= 0 ? slotTable[static_cast<size_t>(dominant)].layerCount : 0u;
            uint32_t word = GrassAuthoredCell;
            word |= (quantised << GrassCoverageShift) & GrassCoverageMask;
            word |= (runFirst << GrassSurfaceShift) & GrassSurfaceMask;
            word |= (runCount << GrassRunCountShift) & GrassRunCountMask;
            if (quantised > 0)
            {
                word |= GrassTextureCell;
            }
            _grassAuthoredCells[cell] = word;
        }
    };

    // I/O stays on the calling thread (QFBank is not MT-safe -- MT_SAFE is 0 in
    // QBStream.hpp); only the decode and the gather are parallel. Batching keeps
    // the compressed masks resident for one batch instead of all at once.
    const auto started = std::chrono::steady_clock::now();
    _grassAuthoredCells.assign(cellCount, 0u);
    TaskPool* pool = GetGlobalTaskPool();
    const size_t batchSize = std::max<size_t>(1, (pool ? pool->ThreadCount() : 1) * 2u);
    std::vector<std::vector<uint8_t>> batch;
    batch.reserve(batchSize);
    for (size_t first = 0; first < maskPaths.size(); first += batchSize)
    {
        const size_t last = std::min(first + batchSize, maskPaths.size());
        batch.clear();
        for (size_t i = first; i < last; ++i)
        {
            batch.push_back(ReadVfsFile(maskPaths[i].c_str()));
            maskBytes.fetch_add(batch.back().size(), std::memory_order_relaxed);
            if (batch.back().empty())
            {
                missing.fetch_add(1, std::memory_order_relaxed);
            }
        }
        const auto run = [&](uint32_t begin, uint32_t end)
        {
            for (uint32_t i = begin; i < end; ++i)
            {
                if (!batch[i].empty())
                {
                    processMask(first + i, batch[i]);
                }
            }
        };
        if (pool != nullptr)
        {
            pool->ParallelFor(static_cast<uint32_t>(last - first), run);
        }
        else
        {
            run(0, static_cast<uint32_t>(last - first));
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();

    // Cells whose material carries no authored mask keep whatever the legacy
    // per-layer pass decided; they are reported so a partly-authored world is
    // visible as a number rather than as a look nobody can attribute.
    const uint32_t legacyCells = maskOffset[1];
    LOG_INFO(Graphics,
             "Wgpu grass mask bake: {} masks decoded ({} unreadable, {:.1f} MB read) for {} authored materials; "
             "{} surfaces grow clutter ({} from the map's config, {} by name), peak coverage {:.2f}; "
             "{} cells left on the legacy path; {:.0f} ms on {} thread(s)",
             decoded.load(), missing.load(), maskBytes.load() / (1024.0 * 1024.0), authoredMaterials,
             clutterSurfaces.size(), byCatalogue, byName, maxCoverage, legacyCells, ms,
             pool ? pool->ThreadCount() : 1u);
    LOG_INFO(Graphics, "Wgpu grass surface coverage: [{}]", surfaceReport.empty() ? "none" : surfaceReport);
    if (decoded.load() == 0)
    {
        // Nothing decoded: leave the legacy classification alone rather than
        // blanking a world's grass because its archives were not mounted.
        _grassAuthoredCells.clear();
        _grassAuthoredWorld.clear();
        return false;
    }
    _grassAuthoredWorld = world;
    apply();
    return true;
}

void TerrainWgpu::RefreshGeographyIfChanged(const Landscape& land)
{
    if (_uploaded != &land || land.GeographyRevision() == _geographyRevisionUploaded)
        return;
    const double nowMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (nowMs - _geographyRefreshLastMs < 2000.0)
        return;
    _geographyRefreshLastMs = nowMs;
    LOG_INFO(Graphics, "RFG-101 geography re-upload: revision {} -> {}", _geographyRevisionUploaded, land.GeographyRevision());
    UploadGeography(land, true);
}

void TerrainWgpu::UploadGeography(const Landscape& land, bool reuseClutterDefinitions)
{
    const int n = land.GetLandRange();
    if (n <= 0)
    {
        return;
    }
    const int layerCount = std::max(0, land.GetNTextures());
    // RFG-062: a natively loaded Enfusion world names its palette entries by `.emat`
    // path. Its Textures are CreateDynamic handles with no name at all, so both the
    // legacy signals below classify every one of Everon's 22 surfaces as not-grass
    // ("0 of 22 layers grass-capable ... 1 layers the surface catalogue recognised"),
    // and the whole-world fallback does not fire because that stray 1 keeps
    // resolvedLayers non-zero. The native bake answers this world instead.
    _hasEnfusionSurfaces = land.GetEnfusionSurfaceCount() == layerCount && layerCount > 0;
    // RFG-140: a native world's retained geometry reaches ~1.1 GB of vertices and ~256 MB of
    // indices at dense poses (Everon 5052/5312: 7,104 meshes, 1,089 MB). Growing the pool there
    // mid-flight keeps old + new alive beside ~5.3 GB of other allocations -- on an 8 GB card the
    // device was lost (TDR) in 1 of 2-3 runs. Reserve it once, now, while VRAM is nearly empty.
    // WGR_GEO_POOL_RESERVE_MB="vertMB,indexMB" (default 768,128; 0 = off). CPU-VB-STREAM (same day)
    // unblocked evictions that CPU buffers had pinned: live then peaked at 625/101 MB during the
    // load and settled at 150-420 MB over the same six poses, all inside a 634 MB prefix.
    // LOD-STREAM (2026-10-19): with unneeded LOD levels evicted the live set over six Everon poses
    // (Durras, forest, village, tree, the owner's two) peaked at 948 MB vertices / 148 MB indices,
    // packed (prefix = live). 1600/384 left ~640 MB reserved and never used while the owner's
    // process sat over the Windows budget. Growth past the reserve is now 1.25x (pool.rs).
    if (_hasEnfusionSurfaces && _renderer)
    {
        static bool reserved = false;
        if (!reserved)
        {
            reserved = true;
            double vertMb = 768.0, indexMb = 128.0;
            if (const char* env = std::getenv("WGR_GEO_POOL_RESERVE_MB"); env != nullptr && *env != '\0')
            {
                vertMb = std::atof(env);
                const char* comma = std::strchr(env, ',');
                indexMb = comma ? std::atof(comma + 1) : (vertMb > 0.0 ? indexMb : 0.0);
            }
            if (vertMb > 0.0 || indexMb > 0.0)
            {
                wgr_geo_pool_reserve(WGR_OWNED(_renderer), static_cast<uint64_t>(std::max(vertMb, 0.0) * 1048576.0),
                                     static_cast<uint64_t>(std::max(indexMb, 0.0) * 1048576.0));
                LOG_INFO(Graphics, "Wgpu: RFG-140 native world -- geometry pool reserved {:.0f} MB vertices, {:.0f} MB "
                                   "indices (WGR_GEO_POOL_RESERVE_MB)", vertMb, indexMb);
            }
        }
    }
    const auto layerName = [&](int i) -> std::string
    {
        if (_hasEnfusionSurfaces)
        {
            return land.GetEnfusionSurface(i);
        }
        return land.GetTexture(i) ? land.GetTexture(i)->Name() : "<null>";
    };
    bool layersChanged = static_cast<int>(_grassSurfaceNames.size()) != layerCount;
    if (!layersChanged)
    {
        for (int i = 0; i < layerCount; ++i)
        {
            if (_grassSurfaceNames[static_cast<size_t>(i)] != layerName(i))
            {
                layersChanged = true;
                break;
            }
        }
    }
    if (layersChanged && _hasEnfusionSurfaces)
    {
        // Every surface starts selectable; BakeEnfusionClutter narrows it to the ones
        // whose ClutterConfig actually resolved a plant.
        _grassSurfaceNames.clear();
        _grassSurfaceEnabled.assign(static_cast<size_t>(layerCount), true);
        for (int i = 0; i < layerCount; ++i)
        {
            _grassSurfaceNames.emplace_back(layerName(i));
        }
        LOG_INFO(Graphics, "Wgpu grass surfaces: {} native Enfusion surfaces; the legacy name/class classification is "
                           "skipped on this world",
                 layerCount);
    }
    else if (layersChanged)
    {
        _grassSurfaceNames.clear();
        _grassSurfaceEnabled.clear();
        _grassSurfaceNames.reserve(static_cast<size_t>(layerCount));
        _grassSurfaceEnabled.reserve(static_cast<size_t>(layerCount));
        // Two independent signals, because the generations classify differently.
        // The authored CfgSurfaces class is the authority wherever it resolves --
        // that is what covers OFP, whose texture names carry no semantics at all.
        // The name heuristic covers the Arma generations, whose surfaces resolve to
        // `Default` here (their own CfgSurfaces lives in a config.bin ParamFile
        // cannot parse) but whose texture names ARE semantic: Takistan's
        // `tk_trava_co` is matched by "trava".
        //
        // On an Arma-generation world both signals are only a SEED. They classify
        // a whole terrain material by the name of its slot-0 surface, which is
        // the cell's material for a whole land cell -- 32 m on Stratis. The
        // authored mask bake below replaces that answer per geography cell, and
        // re-derives this selection from the surfaces that actually grow clutter.
        int classGrass = 0, nameGrass = 0, resolvedLayers = 0;
        for (int i = 0; i < layerCount; ++i)
        {
            const Texture* texture = land.GetTexture(i);
            _grassSurfaceNames.emplace_back(texture ? texture->Name() : "<null>");
            bool resolved = false;
            const bool byClass = IsGrassSurfaceClass(land.GetTextureQuadrants(i), resolved);
            const bool byName = IsGrassTexture(texture);
            classGrass += byClass;
            nameGrass += byName;
            resolvedLayers += resolved;
            _grassSurfaceEnabled.push_back(byClass || byName);
        }

        // Fall back to every terrain layer ONLY when neither signal said anything
        // and the surface catalogue did not recognise a single layer -- i.e. data
        // we genuinely cannot classify. It used to fire on Everon, where the name
        // heuristic matches nothing, and made sand, rock, forest floor and shore
        // all grass-capable; the class signal now answers that world from its own
        // config instead. Water, roads, forests, cliffs and shore are still
        // rejected by the authoritative geography/slope checks in the grass
        // shader, and the Grass tab can still narrow the selection.
        const bool noneSelected = std::none_of(_grassSurfaceEnabled.begin(), _grassSurfaceEnabled.end(),
                                               [](bool enabled) { return enabled; });
        // ...and ALSO when the whole world is ONE terrain material. A converted Enfusion world
        // (Reforger's Everon) arrives as a single catch-all layer, which the catalogue happily
        // "recognises" as not-grass, so the guard above did not fire and the map grew nothing
        // at all (owner: "there is also no grass"; log: `0 of 1 layers grass-capable ... 1
        // layers the surface catalogue recognised`, `0 / 65536 surface cells`). One material
        // cannot say where the grass is; geography (water/road/forest/buildings) and slope in
        // the shader are the only per-cell signal left, and they still apply.
        const bool singleCatchAll = layerCount == 1;
        if (noneSelected && (resolvedLayers == 0 || singleCatchAll) && layerCount > 0)
        {
            std::fill(_grassSurfaceEnabled.begin(), _grassSurfaceEnabled.end(), true);
            LOG_INFO(Graphics,
                     "Wgpu grass: {} on this world; enabling all {} terrain layers",
                     singleCatchAll ? "a single catch-all terrain material" : "no surface class and no named grass",
                     layerCount);
        }
        LOG_INFO(Graphics,
                 "Wgpu grass surfaces: {} of {} layers grass-capable ({} by CfgSurfaces class, {} by name, {} layers "
                 "the surface catalogue recognised)",
                 std::count(_grassSurfaceEnabled.begin(), _grassSurfaceEnabled.end(), true), layerCount, classGrass,
                 nameGrass, resolvedLayers);
    }

    std::vector<bool> grassLayer(static_cast<size_t>(layerCount), false);
    std::string grassLayerNames;
    std::string allLayerNames;
    int grassLayerCount = 0;
    for (int i = 0; i < land.GetNTextures(); ++i)
    {
        if (!allLayerNames.empty())
        {
            allLayerNames += ", ";
        }
        allLayerNames += std::to_string(i);
        allLayerNames += ":";
        allLayerNames += land.GetTexture(i) ? land.GetTexture(i)->Name() : "<null>";
        grassLayer[static_cast<size_t>(i)] = _grassSurfaceEnabled[static_cast<size_t>(i)];
        if (grassLayer[static_cast<size_t>(i)])
        {
            if (!grassLayerNames.empty())
            {
                grassLayerNames += ", ";
            }
            // Null-guarded, unlike the original: a layer slot can carry no
            // texture at all, and the "no named grass" fallback above enables
            // every slot including those. On a world whose terrain materials do
            // not resolve, that made this line dereference null for layer 0 and
            // took the renderer down inside DrawGround. The same call is already
            // guarded where the names are first collected.
            grassLayerNames += land.GetTexture(i) ? land.GetTexture(i)->Name() : "<null>";
            ++grassLayerCount;
        }
    }

    _geographyRevisionUploaded = land.GeographyRevision(); // RFG-101
    std::vector<uint32_t> geography(static_cast<size_t>(n) * n);
    for (int z = 0; z < n; ++z)
    {
        for (int x = 0; x < n; ++x)
        {
            uint32_t cell = land.GetGeography(x, z).packed;
            const int layer = land.GetTexture(z, x);
            if (layer >= 0 && layer < static_cast<int>(grassLayer.size()) && grassLayer[static_cast<size_t>(layer)])
            {
                cell |= GrassTextureCell;
            }
            geography[static_cast<size_t>(z) * n + x] = cell;
        }
    }

    // The map's own answer, where the map has one. OFP worlds have no authored
    // terrain materials at all, so `BakeAuthoredGrassMask` returns false before
    // touching a byte and everything below runs on the array just built.
    //
    // The catalogue is skipped outright on those worlds rather than merely going
    // unused. An OFP `config.bin` is raP version 2 with a different layout from
    // the version-0 container `ArmaRapReader` reads, so offering one is at best a
    // wasted read and at worst a misparse; and this keeps the OFP path free of
    // any Arma config handling by construction instead of by luck.
    bool anyAuthored = false;
    for (int i = 0; i < layerCount && !anyAuthored; ++i)
    {
        const A3TerrainMaterial* source = land.GetA3TerrainMaterial(i);
        anyAuthored = source != nullptr && source->surfaceCount != 0 && source->mask.GetLength() != 0;
    }
    const std::string world = land.GetName() ? land.GetName() : "";
    if (anyAuthored && _surfaceCatalogWorld != world)
    {
        BuildSurfaceCatalog(land);
        _surfaceCatalogWorld = world;
    }
    // RFG-062: the native Enfusion answer first, because a natively loaded world has
    // no authored A3 materials at all and BakeAuthoredGrassMask would return false
    // for it -- which is exactly the state that left Everon bare.
    const bool nativeClutter = BakeEnfusionClutter(land, geography, layersChanged,
                                                  reuseClutterDefinitions && !layersChanged);
    const bool authored = nativeClutter || BakeAuthoredGrassMask(land, geography, layersChanged);
    if (!authored)
    {
        // THE hazard, and it lives here rather than in the upload: the atlas is a
        // member, so a session that loads Takistan and then Everon would still be
        // holding Takistan's clutter when UploadGrassTuft next runs, and OFP
        // terrain would grow Arma plants. A world that builds no atlas must drop
        // the previous world's.
        _clutterAtlas.clear();
        _clutterAtlasLayers = 0;
    }
    else
    {
        const float edgeFraction = std::clamp(EnvFloat("WGR_GRASS_EDGE_FEATHER", 0.22f), 0.0f, 0.50f);
        const size_t feathered = FeatherAuthoredGrassEdges(geography, n, edgeFraction);
        LOG_INFO(Graphics,
                 "Wgpu grass edge feather: {} sparse fringe cells at {:.0f}% of adjacent authored coverage "
                 "(WGR_GRASS_EDGE_FEATHER)",
                 feathered, edgeFraction * 100.0f);
    }

    size_t roadPlacements = 0;
    const size_t roadExcluded = ExcludeModernRoadPlacementsFromGrass(land, geography, n, roadPlacements);
    if (roadPlacements != 0)
    {
        LOG_INFO(Graphics, "Wgpu grass road placements: {} authored road segment(s), {} grass cell(s) excluded",
                 roadPlacements, roadExcluded);
    }

    // Match grass.wgsl: water, forests, roads/tracks and hard buildings are
    // excluded, but the legacy "full" flag is valid ordinary ground on Everon
    // and must remain grass-capable.
    size_t grassCellCount = 0;
    size_t grassRenderableCellCount = 0;
    for (uint32_t cell : geography)
    {
        if ((cell & GrassTextureCell) == 0)
        {
            continue;
        }
        ++grassCellCount;
        if ((cell & 0x00000c7bu) == 0)
        {
            ++grassRenderableCellCount;
        }
    }
    // Some legacy Everon WRP revisions mark a broad part of ordinary ground
    // as forest. If that leaves no possible grass anywhere, treat only that
    // blanket forest flag as invalid. Water, roads and tracks stay protected.
    // Real forest/builder exclusions remain intact whenever the source data
    // provides even one valid grass cell.
    if (grassCellCount > 0 && grassRenderableCellCount == 0)
    {
        for (uint32_t& cell : geography)
            cell &= ~0x00000018u; // forestInner | forestOuter
        for (uint32_t cell : geography)
        {
            if ((cell & GrassTextureCell) != 0 && (cell & 0x00000c7bu) == 0)
                ++grassRenderableCellCount;
        }
        LOG_WARN(Graphics,
                 "Wgpu grass: legacy geography had no usable grass cells; relaxed blanket forest flags -> {} cells",
                 grassRenderableCellCount);
    }
    // A handful of old WRP files also store hard-object density across entire
    // ground regions. Only as a final zero-candidate fallback do we relax it;
    // this is preferable to silently rendering no grass at all on the map.
    if (grassCellCount > 0 && grassRenderableCellCount == 0)
    {
        for (uint32_t& cell : geography)
            cell &= ~0x00000c00u; // howManyHardObjects
        for (uint32_t cell : geography)
        {
            if ((cell & GrassTextureCell) != 0 && (cell & 0x00000c7bu) == 0)
                ++grassRenderableCellCount;
        }
        LOG_WARN(
            Graphics,
            "Wgpu grass: legacy geography still had no usable cells; relaxed blanket hard-object flags -> {} cells",
            grassRenderableCellCount);
    }
    // What the shader will ACTUALLY place. grass.wgsl splits the mask: hard
    // exclusions (water/road/track/hard objects) always apply, forest only when
    // the compatibility override is off. `grassRenderableCellCount` above uses
    // the combined mask, so it under-reports whenever the override is active.
    size_t hardOnlyCells = 0;
    for (uint32_t cell : geography)
    {
        if ((cell & GrassTextureCell) != 0 && (cell & 0x00000c63u) == 0)
            ++hardOnlyCells;
    }
    LOG_INFO(Graphics,
             "Wgpu grass texture mask ({}): {} layer(s), {} / {} surface cells, {} renderable after geography, "
             "{} with forest relaxed (road/water/building always excluded) [{}]",
             authored ? "authored LCA surfaces" : "legacy per-layer", grassLayerCount, grassCellCount, geography.size(),
             grassRenderableCellCount, hardOnlyCells, grassLayerNames.empty() ? "none matched" : grassLayerNames);
    LOG_INFO(Graphics, "Wgpu terrain texture layers: [{}]", allLayerNames);
    _clutterGeoCopy = geography; // RFG-153: the near-mesh ring places from the same words
    EngineWgpu::AcquireProducerWindow("grass geography");
    wgr_grass_set_geography(WGR_OWNED(_renderer), static_cast<uint32_t>(n), static_cast<uint32_t>(n), geography.data());

    // The grass atlases are WORLD-scoped, not process-scoped.
    //
    // They used to be guarded by a plain `uploaded` bool on the single
    // EngineWgpu::_terrain, so the first world to load owned the atlas for the
    // rest of the session. That is harmless while the only content is our own
    // loose photo cards, and becomes a real defect the moment the atlas is built
    // from the MAP's clutter: load Takistan, then Everon, and OFP terrain grows
    // Arma clutter with no way to notice. Closing it now, before that content
    // exists, is the cheap ordering.
    //
    // The key is what the atlas content is derived FROM. An OFP world derives
    // nothing from the world, so every OFP world shares one key and rebuilds
    // never fire -- Everon keeps exactly the cards it has today at exactly
    // today's cost. An Arma world is keyed by name, so any Arma <-> OFP or
    // Arma <-> Arma transition rebuilds.
    const std::string atlasKey = anyAuthored ? ("arma:" + world) : std::string("loose");
    UploadGrassTuft(atlasKey);
    // RFG-089: a native Reforger world brings its own blades; everything else keeps the
    // stock meadow atlas.
    if (!(_enfusionBladesEnabled && UploadEnfusionBladeAtlas(land)))
    {
        // A native world never draws the stock meadow photo blades: they are not Reforger's
        // grass, and over Everon's fields they read as neon yellow-green tufts (mean sRGB of the
        // brightest layers ~145,163,39). Without its own PlantMat atlas it gets the built-in
        // procedural layers -- including when the photo atlas is still bound from the menu
        // world. WGR_NATIVE_STOCK_BLADES=1 restores the photo fallback.
        static const bool stockOnNative = [] {
            const char* value = std::getenv("WGR_NATIVE_STOCK_BLADES");
            return value && value[0] == '1';
        }();
        if (land.GetEnfusionSurfaceCount() > 0 && !stockOnNative)
        {
            if (_renderer && _grassBladeAtlasWorld != "native:procedural")
            {
                EngineWgpu::AcquireProducerWindow("grass blade atlas");
                wgr_grass_set_blade_atlas(WGR_OWNED(_renderer), 0, 0, 0, nullptr);
                _grassBladeAtlasWorld = "native:procedural";
                LOG_INFO(Graphics, "Wgpu grass: native world without its PlantMat blade atlas -- near blades use "
                         "the built-in layers, not the stock meadow photos (WGR_NATIVE_STOCK_BLADES=1 = photos)");
            }
        }
        else
            UploadGrassBladeAtlas(atlasKey);
    }
}

// GRS-E — upload an authored photographed grass clump for the mid LOD's crossed
// cards. Entirely OPTIONAL: its absence must change nothing except how the mid
// ring is drawn.
//
// If no texture is found, `have_tuft` stays false on the renderer side and the
// mid ring keeps its procedural crossed ribbons -- the long-standing look. That
// is the only fallback, deliberately. The game also ships a 2001 grass PAA
// (data/trava1_pmp2.pac), but its opaque texels average (0.322, 0.375, 0.334):
// blue level with red, i.e. grey-teal rather than green. Falling back to that
// would hand anyone without this asset a WORSE picture than no photo cards at
// all, so it is reachable only by pointing WGR_GRASS_TUFT at a converted copy.
namespace
{
// One discovered photographed grass family: a colour plate and the opacity plate
// that carries its cut-out.
struct PhotoGrassSource
{
    std::string name;
    std::string colour;
    std::string opacity;
};

// The shader indexes a fixed nine-layer array (primary + eight families), so
// this is the number of families the atlas can carry, not a list of which ones.
constexpr uint32_t MaxPhotoGrassFamilies = 8;

bool HasSuffixToken(const std::string& stem, std::string_view token)
{
    return stem.find(token) != std::string::npos;
}

// Scan assets/grass/more_grass for colour/opacity plate pairs.
//
// The convention is only that the two files sit in the same directory and that
// their names differ by a role token -- the shipped packs use albedo/opacity
// (Poliigon-style) and diff/alpha (Poly Haven-style), and both are matched by
// substituting the token. Anything following either convention works with no
// code change, which is the point: the families are whatever is installed.
std::vector<PhotoGrassSource> DiscoverPhotoGrassFamilies(uint32_t limit)
{
    namespace fs = std::filesystem;
    static constexpr std::string_view kColourTokens[] = {"albedo", "diff", "color", "colour", "basecolor"};
    static constexpr std::string_view kOpacityTokens[] = {"opacity", "alpha", "mask"};

    std::vector<PhotoGrassSource> found;
    std::error_code ec;
    const fs::path root{"assets/grass/more_grass"};
    if (!fs::is_directory(root, ec))
    {
        return found;
    }
    for (fs::recursive_directory_iterator it{root, fs::directory_options::skip_permission_denied, ec}, end;
         it != end && found.size() < limit; it.increment(ec))
    {
        if (ec)
        {
            break;
        }
        if (!it->is_regular_file(ec))
        {
            continue;
        }
        const fs::path& colour = it->path();
        std::string extension = colour.extension().string();
        std::transform(extension.begin(), extension.end(), extension.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (extension != ".jpg" && extension != ".jpeg" && extension != ".png" && extension != ".tga")
        {
            continue;
        }
        std::string stem = colour.stem().string();
        std::string lower = stem;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        // Never treat an opacity plate as a colour plate: "..._alpha_4k" also
        // contains no colour token, but "..._diff_alpha" style names could.
        bool isOpacity = false;
        for (std::string_view token : kOpacityTokens)
        {
            isOpacity = isOpacity || HasSuffixToken(lower, token);
        }
        if (isOpacity)
        {
            continue;
        }
        std::string_view matched;
        for (std::string_view token : kColourTokens)
        {
            if (HasSuffixToken(lower, token))
            {
                matched = token;
                break;
            }
        }
        if (matched.empty())
        {
            continue;
        }
        // Find the sibling opacity plate by swapping the role token, trying each
        // opacity spelling and each supported extension.
        const size_t at = lower.find(matched);
        PhotoGrassSource source;
        for (std::string_view replacement : kOpacityTokens)
        {
            std::string candidateStem = stem;
            candidateStem.replace(at, matched.size(), replacement);
            for (const char* candidateExt : {".png", ".jpg", ".jpeg", ".tga"})
            {
                fs::path candidate = colour.parent_path() / (candidateStem + candidateExt);
                if (fs::is_regular_file(candidate, ec))
                {
                    source.opacity = candidate.string();
                    break;
                }
            }
            if (!source.opacity.empty())
            {
                break;
            }
        }
        if (source.opacity.empty())
        {
            continue;
        }
        source.colour = colour.string();
        // Name the family after its own directory when that is descriptive (the
        // packs each ship in one), otherwise after the plate itself.
        std::string folder = colour.parent_path().filename().string();
        source.name = (folder == "textures" || folder.empty()) ? stem : folder;
        found.push_back(std::move(source));
    }
    // Directory iteration order is filesystem-defined; sorting keeps atlas layer
    // indices stable between runs, so a weight slider means the same family
    // every time and a saved setting is not silently reassigned.
    std::sort(found.begin(), found.end(),
              [](const PhotoGrassSource& a, const PhotoGrassSource& b) { return a.colour < b.colour; });
    return found;
}
} // namespace

const char* TerrainWgpu::GrassPhotoFamilyName(int index) const
{
    if (index < 0 || index >= static_cast<int>(_grassPhotoFamilies.size()))
    {
        return "";
    }
    return _grassPhotoFamilies[static_cast<size_t>(index)].c_str();
}

// Which of the two conditions behind the photo-card path is actually holding it
// off. They are indistinguishable from every other signal -- both end with the
// expensive procedural clump drawn -- and the vertex count is the only tell,
// which needs the GPU stats overlay to read. So it is reported here, permanently,
// every time the atlas is (re)uploaded.
//
//   have_photo_clumps = 0  the atlas never reached the renderer: missing asset,
//                          failed decode, or a world whose clutter resolved
//                          nothing. A renderer-side fact.
//   have_photo_clumps = 1  the atlas is resident, so anything still drawing the
//                          procedural clump is the `use_photo_tuft` opt-in that
//                          the game pushes with GrassSettings, which defaults off.
void TerrainWgpu::ReportPhotoClumpState() const
{
    if (_renderer == nullptr)
    {
        return;
    }
    EngineWgpu::AcquireProducerWindow("grass photo clumps");
    const bool resident = wgr_grass_have_photo_clumps(WGR_OWNED(_renderer)) != 0;
    LOG_INFO(Graphics,
             "Wgpu grass photo cards: atlas resident={}; when resident, the near/mid rings still draw the procedural "
             "clump unless the game's use_photo_tuft opt-in is set (360/108 vertices per instance against 12)",
             resident ? 1 : 0);
}

void TerrainWgpu::UploadGrassTuft(const std::string& worldKey)
{
    if (!_renderer || _grassTuftWorld == worldKey)
    {
        return;
    }
    // Read straight off disk rather than the VFS: the file sits beside the
    // binaries, not in a PBO. stb_image is already vendored for the JPEG loader.
    // The upload is a fixed nine-layer local texture array: primary A3 clump
    // plus every available user-local grass family.
    const char* overridePath = std::getenv("WGR_GRASS_TUFT");

    // The map's own plants, where the map has them. Layer 0 is still the loose
    // primary card -- the atlas builder reserved it -- so a surface whose clutter
    // did not resolve, and every OFP world, keep exactly the look they have now.
    if (!_clutterAtlas.empty() && _clutterAtlasLayers > 1)
    {
        constexpr size_t LayerBytes = static_cast<size_t>(GrassAtlasSize) * GrassAtlasSize * 4u;
        int w = 0, h = 0, channels = 0;
        uint8_t* pixels = nullptr;
        for (const char* candidate : {overridePath, "assets/grass/meadow-grass-clump-alpha-1024.png"})
        {
            if (candidate != nullptr && *candidate != '\0')
            {
                pixels = stbi_load(candidate, &w, &h, &channels, 4);
                if (pixels != nullptr)
                    break;
            }
        }
        if (pixels != nullptr)
        {
            stbir_resize_uint8_linear(pixels, w, h, w * 4, _clutterAtlas.data(), GrassAtlasSize, GrassAtlasSize,
                                      GrassAtlasSize * 4, STBIR_RGBA);
            stbi_image_free(pixels);
        }
        // Unused slots repeat layer 0 rather than sampling uninitialised memory.
        for (uint32_t layer = _clutterAtlasLayers; layer < GrassAtlasLayers; ++layer)
        {
            std::memcpy(_clutterAtlas.data() + static_cast<size_t>(layer) * LayerBytes, _clutterAtlas.data(),
                        LayerBytes);
        }
        // POSEIDON_ENFUSION_BLADES_DUMP=<dir> also writes the card layers: texture or shading?
        if (const char* dumpDir = std::getenv("POSEIDON_ENFUSION_BLADES_DUMP"); dumpDir != nullptr && *dumpDir != '\0')
        {
            for (uint32_t layer = 0; layer < _clutterAtlasLayers; ++layer)
            {
                char path[512];
                std::snprintf(path, sizeof(path), "%s/enfusion_card_%02u.png", dumpDir, layer);
                Poseidon::PNGWriter::WritePNG(path, GrassAtlasSize, GrassAtlasSize, 4,
                                              _clutterAtlas.data() + static_cast<size_t>(layer) * LayerBytes);
            }
        }
        _grassPhotoFamilies.clear();
        _grassPhotoFamilies.emplace_back("map clutter (per surface)");
        EngineWgpu::AcquireProducerWindow("grass tufts");
        wgr_grass_set_tufts(WGR_OWNED(_renderer), GrassAtlasSize, GrassAtlasSize, GrassAtlasLayers, _clutterAtlas.data());
        wgr_grass_set_layer_pick(WGR_OWNED(_renderer), _clutterLayerWeight, _clutterLayerFar, 32);
        {
            float sizes[32], spreads[32];
            for (int i = 0; i < 32; ++i)
            {
                sizes[i] = _clutterLayerSize[i] * _clutterLayerScale[i][0];
                spreads[i] = _clutterLayerScale[i][1];
            }
            wgr_grass_set_layer_size(WGR_OWNED(_renderer), sizes, spreads, 32);
        }
        wgr_grass_set_blade_skip(WGR_OWNED(_renderer), _clutterBladeSkip);
        SendEnfusionBladeSets(); // RFG-138: card-free (crop) layers and the per-layer blade sets
        _grassTuftWorld = worldKey;
        LOG_INFO(Graphics, "Wgpu grass: uploaded the map's clutter atlas ({} of {} layers used, {}x{}, {:.1f} MB)",
                 _clutterAtlasLayers, GrassAtlasLayers, GrassAtlasSize, GrassAtlasSize,
                 static_cast<double>(LayerBytes * GrassAtlasLayers) / (1024.0 * 1024.0));
        ReportPhotoClumpState();
        return;
    }

    const char* primary[] = {overridePath, "assets/grass/meadow-grass-clump-alpha-1024.png"};
    constexpr int TargetSize = 1024;
    std::vector<uint8_t> layers;
    const auto appendLayer = [&](const char* colourPath, const char* opacityPath) -> bool
    {
        int w = 0, h = 0, channels = 0;
        uint8_t* pixels = stbi_load(colourPath, &w, &h, &channels, 4);
        if (pixels == nullptr)
        {
            return false;
        }
        std::vector<uint8_t> resized(static_cast<size_t>(TargetSize) * TargetSize * 4u);
        stbir_resize_uint8_linear(pixels, w, h, w * 4, resized.data(), TargetSize, TargetSize, TargetSize * 4,
                                  STBIR_RGBA);
        stbi_image_free(pixels);
        if (opacityPath != nullptr)
        {
            int aw = 0, ah = 0, ac = 0;
            uint8_t* opacity = stbi_load(opacityPath, &aw, &ah, &ac, 4);
            if (opacity == nullptr)
                return false;
            std::vector<uint8_t> alpha(static_cast<size_t>(TargetSize) * TargetSize * 4u);
            stbir_resize_uint8_linear(opacity, aw, ah, aw * 4, alpha.data(), TargetSize, TargetSize, TargetSize * 4,
                                      STBIR_RGBA);
            stbi_image_free(opacity);
            for (size_t i = 0; i < resized.size() / 4u; ++i)
                resized[i * 4u + 3u] = alpha[i * 4u];
        }
        layers.insert(layers.end(), resized.begin(), resized.end());
        return true;
    };
    for (const char* authored : primary)
    {
        if (authored != nullptr && *authored != '\0' && appendLayer(authored, nullptr))
            break;
    }
    // GRASS-PLANTS (default on since 2026-11-07, WGR_GRASS_PLANTS=0 off): meadow plant cards behind the nine clump
    // layers (grass.wgsl vs_grass_plant, PLANT_LAYER0 = 9). They do not need the clump plate,
    // so without it the first plant stands in as the (unused, opt-in) primary layer.
    constexpr uint32_t PlantCards = 20; // grass.wgsl PLANT_CARD_COUNT, scripts/build_grass_plant_atlas.py
    const char* plantsEnv = std::getenv("WGR_GRASS_PLANTS");
    const bool plants = plantsEnv == nullptr || std::string_view(plantsEnv) != "0"; // default on
    // WGR_GRASS_PLANT_DIR=<dir> points at another folder (a worktree's dist for an A/B).
    const char* plantDirEnv = std::getenv("WGR_GRASS_PLANT_DIR");
    const std::filesystem::path plantDir =
        plantDirEnv != nullptr && *plantDirEnv != '\0' ? plantDirEnv : "assets/grass/plants";
    const auto plantPath = [&](uint32_t k) { return (plantDir / ("plant-" + std::to_string(k) + ".png")).string(); };
    if (plants && layers.empty())
    {
        appendLayer(plantPath(0).c_str(), nullptr);
    }
    if (!layers.empty())
    {
        _grassPhotoFamilies.clear();
        _grassPhotoFamilies.emplace_back("meadow-grass-clump (primary)");
        // Local families are DISCOVERED, not listed: anything dropped into
        // assets/grass/more_grass with a colour plate and a matching opacity
        // plate becomes a family. Hardcoding the eight that happened to be on one
        // machine meant the feature only worked on that machine.
        const size_t primaryBytes = static_cast<size_t>(TargetSize) * TargetSize * 4u;
        // Copy the primary layer out FIRST. Inserting a range that aliases the
        // same vector is undefined behaviour the moment the insert reallocates --
        // and it reallocates on every one of these appends. That fired precisely
        // when the optional `more_grass` sources are absent, i.e. for anyone who
        // has not installed the extra grass assets: the fallback path crashed.
        const std::vector<uint8_t> primaryLayer(layers.begin(), layers.begin() + primaryBytes);
        for (const PhotoGrassSource& variety : DiscoverPhotoGrassFamilies(MaxPhotoGrassFamilies))
        {
            if (appendLayer(variety.colour.c_str(), variety.opacity.c_str()))
            {
                _grassPhotoFamilies.push_back(variety.name);
            }
            else
            {
                LOG_WARN(Graphics, "Wgpu grass: photo family '{}' failed to decode; skipped", variety.name);
            }
        }
        // The shader's layer indices are fixed, so unfilled slots repeat the
        // primary clump rather than sampling uninitialised memory. They are not
        // named, so the Grass tab only ever offers families that really exist.
        const size_t named = _grassPhotoFamilies.size();
        while (layers.size() < (MaxPhotoGrassFamilies + 1u) * primaryBytes)
        {
            layers.insert(layers.end(), primaryLayer.begin(), primaryLayer.end());
        }
        uint32_t atlasLayers = MaxPhotoGrassFamilies + 1u;
        if (plants)
        {
            uint32_t loaded = 0;
            for (uint32_t k = 0; k < PlantCards; ++k)
            {
                const std::string path = plantPath(k);
                if (!appendLayer(path.c_str(), nullptr))
                    break;
                ++loaded;
            }
            if (loaded == PlantCards)
            {
                atlasLayers += PlantCards;
            }
            else
            {
                layers.resize(static_cast<size_t>(atlasLayers) * primaryBytes);
            }
            LOG_INFO(Graphics, "Wgpu grass plants: {} of {} plant cards loaded from {} ({})", loaded,
                     PlantCards, plantDir.string(), loaded == PlantCards ? "on" : "INCOMPLETE - plants off");
        }
        EngineWgpu::AcquireProducerWindow("grass tufts");
        wgr_grass_set_tufts(WGR_OWNED(_renderer), TargetSize, TargetSize, atlasLayers, layers.data());
        wgr_grass_set_layer_pick(WGR_OWNED(_renderer), nullptr, nullptr, 0);
        wgr_grass_set_layer_size(WGR_OWNED(_renderer), nullptr, nullptr, 0);
        wgr_grass_set_blade_skip(WGR_OWNED(_renderer), 0);
        _clutterCardSkip = 0; // RFG-138: no native runs on this world
        _clutterCardFull = 0;
        SendEnfusionBladeSets();
        _grassTuftWorld = worldKey;
        LOG_INFO(Graphics, "Wgpu grass: {} photographed clump families discovered ({} atlas layers)", named,
                 MaxPhotoGrassFamilies + 1u);
        ReportPhotoClumpState();
        return;
    }
    // Expected for anyone without the optional asset -- INFO, not a warning.
    LOG_INFO(Graphics, "Wgpu grass: no mid-LOD clump texture; mid ring uses procedural ribbons");
    ReportPhotoClumpState();
}

// GRS-F — replace only the near ribbon's procedural surface detail. The near
// grass keeps its existing per-blade geometry, density and wind; these are
// opaque texture layers, not alpha-cutout cards.
void TerrainWgpu::UploadGrassBladeAtlas(const std::string& worldKey)
{
    if (!_renderer || _grassBladeAtlasWorld == worldKey)
    {
        return;
    }
    constexpr std::array<const char*, 8> BladePaths = {
        "assets/grass/meadow-grass-blade-0.png", "assets/grass/meadow-grass-blade-1.png",
        "assets/grass/meadow-grass-blade-2.png", "assets/grass/meadow-grass-blade-3.png",
        "assets/grass/meadow-grass-blade-4.png", "assets/grass/meadow-grass-blade-5.png",
        "assets/grass/meadow-grass-blade-6.png", "assets/grass/meadow-grass-blade-7.png",
    };

    // GRASS-LOOK2 (default on since 2026-11-07, WGR_GRASS_LOOK2=0 off): the photographed CC0 Poly Haven blades
    // (scripts/build_grass_blade_atlas_look2.py) in assets/grass/look2/, same names and layout.
    // WGR_GRASS_BLADE_DIR=<dir> points at another directory (a worktree's dist for an A/B).
    // Missing files fall back to the stock layers below, never to nothing.
    std::string bladeDir = "assets/grass";
    if (const char* look2 = std::getenv("WGR_GRASS_LOOK2"); look2 == nullptr || std::string_view(look2) != "0")
    {
        bladeDir = "assets/grass/look2";
        if (const char* dir = std::getenv("WGR_GRASS_BLADE_DIR"); dir != nullptr && *dir != '\0')
        {
            bladeDir = dir;
        }
        bool complete = true;
        for (int i = 0; i < static_cast<int>(BladePaths.size()); ++i)
        {
            complete = complete && std::filesystem::exists(std::filesystem::path(bladeDir) / ("meadow-grass-blade-" + std::to_string(i) + ".png"));
        }
        LOG_INFO(Graphics, "Wgpu grass: look2 blade layers from {} ({})", bladeDir,
                 complete ? "complete" : "INCOMPLETE - stock layers used");
        if (!complete)
        {
            bladeDir = "assets/grass";
        }
    }

    int width = 0;
    int height = 0;
    std::vector<uint8_t> layers;
    for (size_t layer = 0; layer < BladePaths.size(); ++layer)
    {
        const std::string pathString =
            (std::filesystem::path(bladeDir) / ("meadow-grass-blade-" + std::to_string(layer) + ".png")).string();
        const char* path = bladeDir == "assets/grass" ? BladePaths[layer] : pathString.c_str();
        int w = 0;
        int h = 0;
        int channels = 0;
        uint8_t* pixels = stbi_load(path, &w, &h, &channels, 4); // force opaque RGBA upload
        if (pixels == nullptr || (width != 0 && (w != width || h != height)))
        {
            stbi_image_free(pixels);
            LOG_INFO(Graphics,
                     "Wgpu grass: no complete near-blade photo atlas; near ring uses procedural surface detail");
            return;
        }
        if (width == 0)
        {
            width = w;
            height = h;
            layers.reserve(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u * BladePaths.size());
        }
        layers.insert(layers.end(), pixels, pixels + static_cast<size_t>(width) * static_cast<size_t>(height) * 4u);
        stbi_image_free(pixels);
    }

    EngineWgpu::AcquireProducerWindow("grass blade atlas");
    wgr_grass_set_blade_atlas(WGR_OWNED(_renderer), static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                              static_cast<uint32_t>(BladePaths.size()), layers.data());
    wgr_grass_set_native_tufts(WGR_OWNED(_renderer), nullptr, nullptr, nullptr); // RFG-117: blades again
    _enfusionBladeSetParamsReady = false; // RFG-138: and one set
    SendEnfusionBladeSets();
    _grassBladeAtlasWorld = worldKey;
    LOG_INFO(Graphics, "Wgpu grass: near-LOD photo blade atlas uploaded ({} layers, {}x{})", BladePaths.size(), width,
             height);
}

int TerrainWgpu::GrassSurfaceCount() const
{
    return static_cast<int>(_grassSurfaceNames.size());
}

const char* TerrainWgpu::GrassSurfaceName(int index) const
{
    return index >= 0 && index < GrassSurfaceCount() ? _grassSurfaceNames[static_cast<size_t>(index)].c_str() : "";
}

bool TerrainWgpu::GrassSurfaceEnabled(int index) const
{
    return index >= 0 && index < static_cast<int>(_grassSurfaceEnabled.size()) &&
           _grassSurfaceEnabled[static_cast<size_t>(index)];
}

void TerrainWgpu::SetGrassSurfaceEnabled(int index, bool enabled)
{
    if (index < 0 || index >= static_cast<int>(_grassSurfaceEnabled.size()) ||
        _grassSurfaceEnabled[static_cast<size_t>(index)] == enabled)
    {
        return;
    }
    _grassSurfaceEnabled[static_cast<size_t>(index)] = enabled;
    if (_uploaded != nullptr)
    {
        UploadGeography(*_uploaded);
    }
}

void TerrainWgpu::UploadJitterMap(const Landscape& land)
{
    const int n = land.GetLandRange();
    if (n <= 0)
    {
        return;
    }
    // Per-grid-point random UV offsets (Landscape::_random). GetRandomColor
    // yields at most +-0.7 UV, so the snorm quantisation loses nothing next to
    // the source's own 0.1 granularity.
    std::vector<int8_t> offsets(2 * static_cast<size_t>(n) * n);
    for (int z = 0; z < n; z++)
    {
        for (int x = 0; x < n; x++)
        {
            float u = 0.0f;
            float v = 0.0f;
            land.GetRandomColor(x, z, u, v);
            const size_t at = 2 * (static_cast<size_t>(z) * n + x);
            offsets[at + 0] = static_cast<int8_t>(std::lround(u * 127.0f));
            offsets[at + 1] = static_cast<int8_t>(std::lround(v * 127.0f));
        }
    }
    EngineWgpu::AcquireProducerWindow("terrain jitter map");
    wgr_terrain_set_jitter_map(WGR_OWNED(_renderer), static_cast<uint32_t>(n), static_cast<uint32_t>(n), offsets.data());
}

void TerrainWgpu::ResetForRemount()
{
    // A Landscape reallocated at the same address with the same name would otherwise read as
    // sameMap and skip the upload, and `*_uploaded` is dangling until the next upload either way.
    _uploaded = nullptr;
    _uploadedName.clear();
    // The reload replaces CfgDetailTextures; a mod may name its own detail texture.
    _detailNoiseTried = false;
    // Raw pointers the next upload would dereference (EvictGpu on the old page set) or match
    // against new textures by address; the bank is about to release what they point at.
    _terrainPageTextures.clear();
    for (const Ref<Texture>& bound : _terrainBoundTextures)
        if (bound)
            static_cast<TextureWgpu*>(bound.GetRef())->SetTerrainBound(false);
    _terrainBoundTextures.clear();
    _twGroundBaked.clear();
    _twGroundWorld.clear();
    _twGround.Reset();
}

void TerrainWgpu::UploadDetailNoise()
{
    // Global config-driven texture; load once per content load (ResetForRemount re-arms it),
    // through the shared texture bank like any other texture.
    if (_detailNoiseTried)
    {
        return;
    }
    _detailNoiseTried = true;
    _engine.NoteDetailTextureLoad();

    const ParamEntry& names = Remaster >> "CfgDetailTextures";
    RStringB detailName = names >> "detail";
    _detailNoise = GlobLoadTexture(detailName);
    Texture* tex = _detailNoise;
    if (tex == nullptr)
    {
        return;
    }
    const uint64_t handle = static_cast<TextureWgpu*>(tex)->EnsureUploaded();
    if (handle != 0)
    {
        EngineWgpu::AcquireProducerWindow("terrain detail layer");
        wgr_terrain_set_detail_layer(WGR_OWNED(_renderer), handle);
    }
}

// MEASUREMENT ONLY -- changes nothing, drives nothing.
//
// The projected-size clamp on the grass near ring was reverted because the
// metric it was handed did not scale with the viewport. Reading the source
// settles half of that: `WgrCamera::proj` element 5 IS 1/tan(fov_y/2), by
// construction and not by assumption --
//
//   Camera.cpp:41            _projectionNormal(1,1) = _invCTop = 1 / cTop
//   MatrixConversion.cpp:63  mat._22 = src(1,1)            (flat index 5)
//   EngineWgpu.cpp:1705      ConvertProjectionMatrix(entry.proj, ProjectionNormal())
//   EngineWgpu.cpp:1716-17   only _33/_43 are rewritten for reversed-Z infinite far
//
// so the reversed-Z rebuild leaves the vertical-FOV term alone and the formula
// was structurally right. What that leaves is the HEIGHT term, and the engine's
// own viewport is the way to check it: if this line and the renderer-side value
// disagree, the disagreement is `config.height`, not the projection.
//
// cTop is the half-height of the view at unit distance, so pixels per radian is
// (render_height / 2) / cTop, and a blade of width w is one pixel wide at
// w * px_per_radian metres.
void TerrainWgpu::ReportGrassScreenMetric(Scene& scene) const
{
    static bool reported = false;
    if (reported || GEngine == nullptr)
    {
        return;
    }
    const Camera* camera = scene.GetCamera();
    if (camera == nullptr)
    {
        return;
    }
    const float cTop = static_cast<float>(camera->Top());
    const int height = GEngine->Height();
    const int width = GEngine->Width();
    if (cTop <= 0.0f || height <= 0)
    {
        return;
    }
    reported = true;
    const float pxPerRadian = (static_cast<float>(height) * 0.5f) / cTop;
    // The mean authored near-blade width (grass.wgsl: mix(0.016, 0.043) half-width).
    const float bladeWidth = 0.059f;
    LOG_INFO(Graphics,
             "Wgpu grass screen metric: engine viewport {}x{}, cTop={:.4f} (1/cTop={:.4f}), px_per_radian={:.1f}, "
             "one-pixel blade distance={:.1f} m",
             width, height, cTop, 1.0f / cTop, pxPerRadian, bladeWidth * pxPerRadian);
}

// PERF-TERRAIN-TILE-PREP: capture a non-resident page tile's PBO member (main thread) for the
// background batch. False = upload it in place, as before (not a plain member, store full, ...).
// Read + LZO-decode a batch of terrain images into the PreparedTextureStore (any thread). EnsureUploaded then
// takes the decoded chain (TextureWgpu: Take) and only the GPU upload is left -- the same bytes either way.
static void DecodeTerrainTileBatch(std::pair<std::string, BankReadRequest>* batch, size_t count, uint64_t generation)
{
    render::PreparedTextureStore& store = render::PreparedTextureStore::Instance();
    std::vector<char> bytes;
    for (size_t i = 0; i < count; ++i)
    {
        auto& [key, read] = batch[i];
        try
        {
            PAABlockChain chain;
            if (read.Read(bytes) &&
                ReadPAABlockChainBuffer(bytes.data(), bytes.size(), chain, nullptr, 64u * 1024 * 1024) &&
                chain.valid())
            {
                std::unique_ptr<render::PreparedAlphaFacts> facts;
                if (read.HasArchiveIdentity())
                    facts = render::PreparedTextureStore::BuildAlphaFacts(chain, read);
                const bool put = store.Put(key, std::move(chain), generation, std::move(facts));
                static const bool tileLog = [] { const char* v = std::getenv("WGR_TERRAIN_TILE_LOG"); return v && v[0] == '1'; }();
                static std::atomic<int> rows{0};
                if (tileLog && rows.fetch_add(1) < 12)
                    LOG_INFO(Graphics, "Terrain tile prep: {} put={}", key, put);
            }
        }
        catch (...)
        {
        }
    }
}

// The archive read of a terrain image that may be prepared off the main thread; false = not one (not a
// .paa/.pac in a bank, too big, or the store would not take it).
static bool CaptureTerrainTileRead(TextureWgpu* texture, std::string& key, std::optional<BankReadRequest>& read)
{
    key = render::PreparedTextureStore::Key(texture->SourceName());
    if (key.size() < 4 || (key.compare(key.size() - 4, 4, ".paa") != 0 && key.compare(key.size() - 4, 4, ".pac") != 0))
        return false;
    if (!render::PreparedTextureStore::Instance().ShouldPrepare(key))
        return false;
    QFBank* archive = QIFStreamB::AutoBank(key.c_str());
    if (!archive || archive->GetPrefix().GetLength() >= static_cast<int>(key.size()))
        return false;
    const char* member = key.c_str() + archive->GetPrefix().GetLength();
    auto captured = archive->CaptureReadRequest(member, true);
    if (!captured)
        captured = archive->CaptureReadRequest(member);
    if (!captured || captured->bytes == 0 || captured->bytes > 32u * 1024 * 1024)
        return false;
    read = std::move(*captured);
    return true;
}

bool TerrainWgpu::QueueTerrainTilePrep(TextureWgpu* texture)
{
    if (_terrainTilePendingKeys.count(render::PreparedTextureStore::Key(texture->SourceName())))
        return true;
    std::string key;
    std::optional<BankReadRequest> read;
    if (!CaptureTerrainTileRead(texture, key, read))
        return false;
    _terrainTilePendingKeys.insert(key);
    _terrainTileBatch.emplace_back(key, std::move(*read));
    _terrainTileTextures.emplace_back(texture);
    return true;
}

// PERF-TERRAIN-PARALLEL-PREP (2026-11-21, Altis; WGR_TERRAIN_PARALLEL_PREP=0 off): the images a re-centre must
// bind at once (each new tile's normal map, a surface or its _nopx seen for the first time) were read and
// decoded one after another on the main thread inside EnsureUploaded -- 60-160 ms per Altis re-centre, ~1.4 ms
// each. They are decoded here first, side by side on worker threads, and the binds that follow take the decoded
// chains. The main thread still waits for all of them: what is bound, and when, is unchanged.
void TerrainWgpu::PrepareTerrainImagesParallel(const std::vector<Texture*>& textures)
{
    static const bool enabled = [] {
        const char* v = std::getenv("WGR_TERRAIN_PARALLEL_PREP");
        return !(v && v[0] == '0');
    }();
    if (!enabled || textures.size() < 2 || !render::PreparedTextureStore::Enabled())
        return;
    std::vector<std::pair<std::string, BankReadRequest>> batch;
    std::unordered_set<std::string> keys;
    for (Texture* raw : textures)
    {
        auto* texture = static_cast<TextureWgpu*>(raw);
        if (texture == nullptr || texture->IsGpuResident())
            continue;
        std::string key;
        std::optional<BankReadRequest> read;
        if (!CaptureTerrainTileRead(texture, key, read) || _terrainTilePendingKeys.count(key) || !keys.insert(key).second)
            continue;
        batch.emplace_back(std::move(key), std::move(*read));
    }
    if (batch.size() < 2)
        return;
    const uint64_t generation = render::PreparedTextureStore::Instance().Generation();
    const size_t hw = std::max<size_t>(2, std::thread::hardware_concurrency() / 2);
    const size_t workers = std::min<size_t>(std::min<size_t>(hw, 8), batch.size());
    const size_t per = (batch.size() + workers - 1) / workers;
    std::vector<std::future<void>> tasks;
    tasks.reserve(workers);
    for (size_t begin = 0; begin < batch.size(); begin += per)
    {
        const size_t count = std::min(per, batch.size() - begin);
        tasks.push_back(std::async(std::launch::async, [&batch, begin, count, generation] {
            DecodeTerrainTileBatch(batch.data() + begin, count, generation);
        }));
    }
    for (auto& task : tasks)
        task.wait();
}

void TerrainWgpu::UpdateGroundTexturePages(const Landscape& land, const Camera& camera, bool force)
{
    if (!_pagedGroundMaterials)
        return;
    // PERF-TERRAIN-QUEUED-BIND: evict the pages the last queued bind dropped, once it has run (a few
    // updates later) and when the window is free -- or anyway after ~60 tries. A page that is bound
    // again by now is kept.
    if (!_terrainPendingEvict.empty() && ++_terrainPendingEvictAge >= 3 &&
        (EngineWgpu::TryAcquireProducerWindow() ||
         (_terrainPendingEvictAge >= 60 && (EngineWgpu::AcquireProducerWindow("terrain page eviction"), true))))
    {
        for (const Ref<Texture>& old : _terrainPendingEvict)
            if (auto* page = static_cast<TextureWgpu*>(old.GetRef());
                page && std::find(_terrainPageTextures.begin(), _terrainPageTextures.end(), page) == _terrainPageTextures.end())
                page->EvictGpu();
        _terrainPendingEvict.clear();
    }
    // PERF-TERRAIN-TILE-PREP: the deferred tiles are decoded -- rebind the page once to take them.
    if (_terrainPageRebindPending &&
        std::all_of(_terrainTileTasks.begin(), _terrainTileTasks.end(), [](const std::future<void>& f)
                    { return f.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }))
    {
        // Upload the decoded textures a few per update (POSEIDON_TERRAIN_TILE_UPLOAD_MS, default 3),
        // then rebind once -- by then every texture is resident and the rebind is cheap.
        static const double budgetMs = [] {
            const char* v = std::getenv("POSEIDON_TERRAIN_TILE_UPLOAD_MS");
            return v ? std::max(0.5, std::atof(v)) : 3.0;
        }();
        const auto began = std::chrono::steady_clock::now();
        while (!_terrainTileTextures.empty() &&
               std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count() < budgetMs)
        {
            if (auto* tile = static_cast<TextureWgpu*>(_terrainTileTextures.back().GetRef()))
                tile->EnsureUploaded();
            _terrainTileTextures.pop_back();
        }
        if (!_terrainTileTextures.empty())
            return; // more next update; the current page binding stays as it is
        _terrainTileTasks.clear();
        _terrainTilePendingKeys.clear();
        _terrainPageRebindPending = false;
        force = true; // every deferred texture is resident now
    }
    const float grid = std::max(land.GetLandGrid(), 0.001f);
    Vector3 pos = camera.Position();
    // Deterministic out-and-back page-cache diagnostic. The camera and final
    // screenshot remain fixed; only the material working-set centre moves.
    // Normal gameplay does not enter this path unless explicitly requested.
    if (const char* sweep = std::getenv("WGR_TERRAIN_PAGE_TEST_SWEEP_CELLS"))
    {
        const int range = std::max(1, land.GetLandRange());
        const int offsetCells = std::clamp(static_cast<int>(std::strtol(sweep, nullptr, 10)), 1, range);
        const int phase = _terrainPageTestUpdate < 180 ? 0 : (_terrainPageTestUpdate < 360 ? 1 : 2);
        ++_terrainPageTestUpdate;
        if (phase == 1)
        {
            pos[0] += offsetCells * grid;
            pos[2] += offsetCells * grid;
        }
        if (phase != _terrainPageTestPhase)
        {
            _terrainPageTestPhase = phase;
            LOG_INFO(Graphics, "Wgpu terrain page test sweep: phase={} offsetCells={}", phase,
                     phase == 1 ? offsetCells : 0);
        }
    }
    int centerX = static_cast<int>(std::floor(pos.X() / grid));
    int centerZ = static_cast<int>(std::floor(pos.Z() / grid));
    // An eight-cell hysteresis block avoids rebuilding descriptor arrays for
    // ordinary camera motion while still refreshing well before the player can
    // reach the edge of the 64-cell default working set.
    constexpr int QuantizeCells = 8;
    centerX = (centerX / QuantizeCells) * QuantizeCells;
    centerZ = (centerZ / QuantizeCells) * QuantizeCells;
    const int range = land.GetLandRange();
    // Sinkhole W5: a 4WVR world naming RVMATs (the converted Forest island: 1.7 m cells, 256 materials) keeps the
    // whole map resident -- a 64-cell window there is ~110 m and every tile past it shows its slot-0 surface. One
    // fixed window, built once per world, so the camera never re-pages. Every other world: unchanged.
    const bool wholeMap = land.HasRvmatCellMaterials();
    const int radius = wholeMap ? range : _terrainPageRadius;
    if (wholeMap)
        centerX = centerZ = 0;
    if (!force && centerX == _terrainPageCenterX && centerZ == _terrainPageCenterZ)
        return;
    _terrainPageCenterX = centerX;
    _terrainPageCenterZ = centerZ;
    const bool timings = TerrainPageTimingsEnabled();
    const auto timingStart = timings ? TerrainPageClock::now() : TerrainPageClock::time_point{};

    const int x0 = std::clamp(centerX - radius, 0, range);
    const int z0 = std::clamp(centerZ - radius, 0, range);
    const int x1 = std::clamp(centerX + radius + 1, 0, range);
    const int z1 = std::clamp(centerZ + radius + 1, 0, range);
    std::unordered_map<int, uint32_t> nearest;
    for (int z = z0; z < z1; ++z)
    {
        for (int x = x0; x < x1; ++x)
        {
            const int id = land.GetTexture(z, x);
            const int dx = x - centerX;
            const int dz = z - centerZ;
            const uint32_t d2 = static_cast<uint32_t>(dx * dx + dz * dz);
            const auto [it, inserted] = nearest.emplace(id, d2);
            if (!inserted)
                it->second = std::min(it->second, d2);
        }
    }
    std::vector<std::pair<int, uint32_t>> ordered(nearest.begin(), nearest.end());
    std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b)
              { return a.second < b.second || (a.second == b.second && a.first < b.first); });
    std::vector<int> materials;
    materials.reserve(ordered.size());
    for (const auto& [id, distance] : ordered)
    {
        (void)distance;
        materials.push_back(id);
    }
    const double candidateScanMs = timings ? TerrainPageElapsedMs(timingStart) : 0.0;
    // PERF-TERRAIN-TILE-PREP: an ordinary re-centre defers its new tiles; the world-load build and
    // the rebind after a deferred batch upload in place. POSEIDON_TERRAIN_TILE_PREP=0 = always in place.
    static const bool tilePrep = [] {
        const char* v = std::getenv("POSEIDON_TERRAIN_TILE_PREP");
        return !(v && v[0] == '0');
    }();
    _terrainPageDeferUploads = tilePrep && !force && render::PreparedTextureStore::Enabled();
    _terrainPageQueuedBindAllowed = _terrainPageCenterSet; // not the world-load build
    UploadGroundTextures(land, &materials);
    _terrainPageDeferUploads = false;
    _terrainPageQueuedBindAllowed = false;
    _terrainPageCenterSet = true;
    if (!_terrainTileBatch.empty())
    {
        const uint64_t generation = render::PreparedTextureStore::Instance().Generation();
        _terrainTileTasks.push_back(std::async(std::launch::async,
            [batch = std::move(_terrainTileBatch), generation]() mutable
        {
            Foundation::poSetMyPriority(-1);
            DecodeTerrainTileBatch(batch.data(), batch.size(), generation);
        }));
        _terrainTileBatch.clear();
        _terrainPageRebindPending = true;
    }
    if (timings)
        LOG_INFO(Graphics,
            "Wgpu terrain page update timings: centre=({}, {}) candidateCells={} candidates={} "
            "candidateScanSortMs={:.3f} updateTotalMs={:.3f}",
            centerX, centerZ, static_cast<uint64_t>(x1 - x0) * static_cast<uint64_t>(z1 - z0),
            materials.size(), candidateScanMs, TerrainPageElapsedMs(timingStart));
    LOG_INFO(Graphics, "Wgpu terrain page window: centre=({}, {}) radius={} cells candidateMaterials={}", centerX,
             centerZ, radius, materials.size());
}

TerrainWgpu::~TerrainWgpu()
{
    _earthSurface.reset();
    _earthBuildings.reset();
    if (_earthPhoto) _earthPhoto->ReleaseAll(_renderer);
    _earthPhoto.reset();
    _earthFeatures.reset();
    _earthWorldgen.reset();
    _engine.ClearEarthWorldgenObjects();
    _engine.ClearEarthTreeObjects();
    EarthStreaming::Locations().ClearGround();
    _earthStream.reset(); // Cancel HTTPS and join before any render-owned state disappears.
    // EngineWgpu releases TerrainWgpu after stopping its render thread, while
    // the renderer and texture bank are still alive.
    if (_earthHorizonMesh) wgr_mesh_destroy(WGR_OWNED(_renderer),_earthHorizonMesh);
    if (_earthGlobeMesh) wgr_mesh_destroy(WGR_OWNED(_renderer),_earthGlobeMesh);
    for (auto mesh : _earthBuildingMeshes) if (mesh) wgr_mesh_destroy(WGR_OWNED(_renderer),mesh);
    _earthFacades.reset();
    _earthHorizonTrees.reset();
    if (_earthBuildingTexture) wgr_texture_destroy(WGR_OWNED(_renderer),_earthBuildingTexture);
    if (_earthGlobeTexture) wgr_texture_destroy(WGR_OWNED(_renderer),_earthGlobeTexture);
    if (_earthNearMesh) wgr_mesh_destroy(WGR_OWNED(_renderer),_earthNearMesh);
    if (_earthSurfaceTexture) wgr_texture_destroy(WGR_OWNED(_renderer),_earthSurfaceTexture);
    if (_earthFarTexture) wgr_texture_destroy(WGR_OWNED(_renderer),_earthFarTexture);
    for(auto mesh:_earthFeatureMeshes)if(mesh)wgr_mesh_destroy(WGR_OWNED(_renderer),mesh);
    for(auto texture:_earthFeatureTextures)if(texture)wgr_texture_destroy(WGR_OWNED(_renderer),texture);
    // (the render thread has stopped: destroy directly)
    if(_earthRoads2Upload){std::lock_guard lock(_earthRoads2Upload->mutex);_earthRoads2Upload->abandoned=true;
        for(auto m:_earthRoads2Upload->meshes)if(m)wgr_mesh_destroy(WGR_OWNED(_renderer),m);_earthRoads2Upload->meshes.clear();}
    for(auto m:_earthRoads2Meshes)if(m)wgr_mesh_destroy(WGR_OWNED(_renderer),m);
    _earthRoads2Meshes.clear();
    _earthTraffic.reset();
}

// EARTH-ROADS2: one piece of the pending ribbons a frame (~12k quads, ~1.6 MB); the old set is drawn until the new one
// is complete, then swapped in whole.
void TerrainWgpu::UploadEarthRoads2Piece()
{
    if(!_earthRoads2Pending)return;
    auto& o=*_earthRoads2Pending;
    constexpr size_t PieceIndices=6*12000;
    if(!_earthRoads2Upload)_earthRoads2Upload=std::make_shared<EarthRoads2Upload>();
    // one piece a frame, its copy made here and its mesh created on the render thread at the next resource drain:
    // no producer-window wait on this thread (a window wait was 6-19 ms a piece under the render overlap)
    if(_earthRoads2Cursor<o.indices.size())
    {
        const size_t i0=_earthRoads2Cursor,i1=std::min(o.indices.size(),i0+PieceIndices);
        uint32_t lo=UINT32_MAX,hi=0;
        for(size_t i=i0;i<i1;++i){lo=std::min(lo,o.indices[i]);hi=std::max(hi,o.indices[i]);}
        _earthRoads2Cursor=i1;
        if(lo<=hi && hi<o.vertices.size())
        {
            std::vector<uint32_t> idx(i1-i0);
            for(size_t i=i0;i<i1;++i)idx[i-i0]=o.indices[i]-lo;
            std::vector<WgrMeshVertex> verts(o.vertices.begin()+lo,o.vertices.begin()+hi+1);
            ++_earthRoads2Queued;
            _engine.QueueRendererCallback([state=_earthRoads2Upload,verts=std::move(verts),idx=std::move(idx)](WgrRenderer* r) {
                const WgrMesh m=wgr_mesh_create(r,WgrSlice<WgrMeshVertex>(verts),WgrSlice<uint32_t>(idx));
                std::lock_guard lock(state->mutex);
                ++state->done;
                if(state->abandoned){if(m)wgr_mesh_destroy(r,m);return;}
                if(m){state->meshes.push_back(m);state->counts.push_back(uint32_t(idx.size()));}
            });
        }
    }
    if(_earthRoads2Cursor<o.indices.size())return;
    // all queued: swap in once the render thread has made every piece (the old set is drawn until then)
    std::vector<WgrMesh> meshes;std::vector<uint32_t> counts;
    {
        std::lock_guard lock(_earthRoads2Upload->mutex);
        if(_earthRoads2Upload->done<_earthRoads2Queued)return;
        meshes.swap(_earthRoads2Upload->meshes);counts.swap(_earthRoads2Upload->counts);
    }
    RetireEarthRoads2(std::move(_earthRoads2Meshes));
    _earthRoads2Meshes=std::move(meshes);_earthRoads2Indices=std::move(counts);
    LOG_INFO(Graphics,"Earth roads2: {} ways, {} triangles in {} pieces",o.ways,o.indices.size()/3,_earthRoads2Meshes.size());
    _earthRoads2Upload.reset();_earthRoads2Queued=0;
    _earthRoads2Pending.reset();
}
// the old pieces are destroyed on the render thread too, at the drain of the frame that no longer draws them
void TerrainWgpu::RetireEarthRoads2(std::vector<WgrMesh> meshes)
{
    if(meshes.empty())return;
    _engine.QueueRendererCallback([meshes=std::move(meshes)](WgrRenderer* r){for(auto m:meshes)if(m)wgr_mesh_destroy(r,m);});
}
void TerrainWgpu::ClearEarthRoads2()
{
    if(_earthRoads2Upload){std::lock_guard lock(_earthRoads2Upload->mutex);_earthRoads2Upload->abandoned=true;
        RetireEarthRoads2(std::move(_earthRoads2Upload->meshes));}
    _earthRoads2Upload.reset();_earthRoads2Queued=0;
    RetireEarthRoads2(std::move(_earthRoads2Meshes));
    _earthRoads2Meshes.clear();_earthRoads2Indices.clear();
    _earthRoads2Pending.reset();_earthRoads2Cursor=0;
}

void TerrainWgpu::UploadEarthGlobe(double latitude,double longitude)
{
    EngineWgpu::AcquireProducerWindow("Earth globe");
    constexpr int rows=256, cols=512; // ~0.7 degree facets: the limb stays round when the globe fills the view
    std::vector<WgrMeshVertex> vertices((rows+1)*(cols+1));
    std::vector<uint32_t> indices;
    indices.reserve(rows*cols*6);
    for (int y=0;y<=rows;++y)
    {
        for (int x=0;x<=cols;++x)
        {
            const auto n=Earth::GlobeNormal(latitude,longitude,90.0-y*180.0/rows,x*360.0/cols-180.0);
            auto& v=vertices[y*(cols+1)+x];
            // The overview is also an opaque sea background. Keep it below
            // wave troughs even when an exact globe vertex meets the origin.
            constexpr double overviewRadius=Earth::Radius-Earth::RenderOceanDepth;
            v.pos={float(Earth::Anchor+overviewRadius*n.x),float(overviewRadius*n.y-Earth::Radius),
                   float(Earth::Anchor+overviewRadius*n.z)};
            v.normal={float(n.x),float(n.y),float(n.z)};
            v.uv={float(x)/cols,float(y)/rows};
            if (x<cols && y<rows)
            {
                const uint32_t a=y*(cols+1)+x,b=a+1,c=a+cols+1,d=c+1;
                // Latitude decreases down the image: the outward winding is
                // opposite to the heightfield's north-increasing rows. Keep
                // the opaque depth prepass on the near hemisphere.
                indices.insert(indices.end(),{a,b,c,b,d,c});
            }
        }
    }
    const auto mesh=wgr_mesh_create(WGR_OWNED(_renderer),WgrSlice<WgrMeshVertex>(vertices),WgrSlice<uint32_t>(indices));
    if (!mesh) throw std::runtime_error("Earth globe mesh allocation failed");
    if (_earthGlobeMesh) wgr_mesh_destroy(WGR_OWNED(_renderer),_earthGlobeMesh);
    _earthGlobeMesh=mesh;
    _earthGlobeIndices=uint32_t(indices.size());
    // An external, optional local cache. Never reads or redistributes game assets.
    const char* imagePath=_earthImageryPath.empty() ? nullptr : _earthImageryPath.c_str();
    int width=0,height=0,channels=0;
    if (!_earthGlobeTexture && imagePath && stbi_info(imagePath,&width,&height,&channels) &&
        width>0 && height>0 && width<=8192 && height<=4096)
    {
        if (auto* rgba=stbi_load(imagePath,&width,&height,&channels,4))
        {
            constexpr int w=4096,h=2048;
            std::vector<uint8_t> pixels(w*h*4);
            stbir_resize_uint8_linear(rgba,width,height,width*4,pixels.data(),w,h,w*4,STBIR_RGBA);
            stbi_image_free(rgba);
            _earthGlobeTexture=wgr_texture_create(WGR_OWNED(_renderer),w,h,WGR_TEXTURE_RGBA8,1,
                WGR_TEXTURE_GEN_MIPS,pixels.data(),uint32_t(pixels.size()));
        }
    }
    LOG_INFO(Graphics,"Earth globe: {} triangles, imagery {} (4096x2048 with mipmaps), origin [{},{}]",
        _earthGlobeIndices/3,_earthGlobeTexture ? "local NASA Blue Marble" : "unavailable; plain fallback",latitude,longitude);
}

static WgrMeshVertex EarthNearPoint(const EarthTerrainStream::Patch& p,int x,int z)
{
    constexpr int size=Earth::GridSamples;
    WgrMeshVertex v{};
    v.pos = {p.x+x*p.gridMetres,p.heights[z*size+x],p.z+z*p.gridMetres};
    const int loX=std::max(0,x-1), hiX=std::min(size-1,x+1);
    const int loZ=std::max(0,z-1), hiZ=std::min(size-1,z+1);
    const float dx=(p.heights[z*size+hiX]-p.heights[z*size+loX])/((hiX-loX)*p.gridMetres);
    const float dz=(p.heights[hiZ*size+x]-p.heights[loZ*size+x])/((hiZ-loZ)*p.gridMetres);
    const float inv=1.0f/std::sqrt(dx*dx+dz*dz+1.0f);
    // Heights already include Earth's curvature, so this gradient follows
    // the spherical up direction rather than lighting every patch as flat.
    v.normal={-dx*inv,inv,-dz*inv};
    const auto uv=Earth::OverviewUv(p.originLatitude,p.originLongitude,v.pos.x,v.pos.z);
    v.uv={float(uv.x),float(uv.y)};
    return v;
}

// The horizon and near meshes of a patch, built from its data alone (any thread: in flight a new patch
// arrives several times a second and building these on the main thread was a 70-100 ms frame each).
bool TerrainWgpu::EarthTilesOn() const { return _earthTiles && _earthTiles->Ready(); }

TerrainWgpu::EarthMeshData TerrainWgpu::BuildEarthMeshes(const EarthTerrainStream::Patch& p,bool localUv,bool surface,bool tiles)
{
    EarthMeshData data;
    data.generation=p.generation;data.revision=p.originRevision;data.localUv=localUv;
    constexpr int n = Earth::HorizonSamples;
    std::vector<WgrMeshVertex> vertices(n*n);
    vertices.reserve(n*n + Earth::GridSamples*Earth::GridSamples + 4*256*4);
    const float halfWindow = Earth::NearHalfWindow(p.gridMetres);
    const float cx = p.x + halfWindow, cz = p.z + halfWindow;
    const auto geographicUv = [&](float x, float z) {
        // Always use the fixed geographic origin. Replacing its latitude with
        // a moving patch centre changes the longitude scale and swims imagery.
        const EarthSurfaceStream::Window window{p.originLatitude,p.originLongitude,p.x,p.z,256*p.gridMetres,p.originRevision,p.generation,p.horizonRadius};
        const auto uv=localUv?EarthSurfaceStream::FarUv(window,x,z):Earth::OverviewUv(p.originLatitude,p.originLongitude,x,z);
        return WgrVec2{float(uv.x),float(uv.y)};
    };
    for (int z = 0; z < n; ++z)
    {
        for (int x = 0; x < n; ++x)
        {
            auto& v = vertices[z*n+x];
            v.pos = {cx + Earth::HorizonOffset(x,p.horizonRadius,halfWindow),p.horizonHeights[z*n+x],
                     cz + Earth::HorizonOffset(z,p.horizonRadius,halfWindow)};
            const int loX = std::max(0,x-1), hiX = std::min(n-1,x+1);
            const int loZ = std::max(0,z-1), hiZ = std::min(n-1,z+1);
            const float dx = (p.horizonHeights[z*n+hiX] - p.horizonHeights[z*n+loX]) /
                (Earth::HorizonOffset(hiX,p.horizonRadius,halfWindow)-Earth::HorizonOffset(loX,p.horizonRadius,halfWindow));
            const float dz = (p.horizonHeights[hiZ*n+x] - p.horizonHeights[loZ*n+x]) /
                (Earth::HorizonOffset(hiZ,p.horizonRadius,halfWindow)-Earth::HorizonOffset(loZ,p.horizonRadius,halfWindow));
            const float inv = 1.0f / std::sqrt(dx*dx+dz*dz+1.0f);
            v.normal = {-dx*inv,inv,-dz*inv};
            v.uv=geographicUv(v.pos.x,v.pos.z);
        }
    }
    const auto point = [&](int x,int z) {return EarthNearPoint(p,x,z);};
    std::vector<uint32_t> indices;
    indices.reserve(((n-1)*(n-1) + 256*256 + 4*256)*6);
    constexpr int inBegin = Earth::HorizonInnerBegin, inEnd = Earth::HorizonInnerEnd;
    // A quad sharing an edge with the near square: that edge carries 4 near grid steps (T-junctions).
    const auto borderSide = [&](int x, int z) -> int
    {
        const bool alongX = x >= inBegin && x < inEnd, alongZ = z >= inBegin && z < inEnd;
        if (alongX && z == inBegin - 1) return 0; // edge on row inBegin
        if (alongX && z == inEnd) return 1;       // edge on row inEnd
        if (alongZ && x == inBegin - 1) return 2; // edge on column inBegin
        if (alongZ && x == inEnd) return 3;       // edge on column inEnd
        return -1;
    };
    std::vector<std::array<int, 2>> stitched;
    for (int z = 0; z < n-1; ++z)
    {
        for (int x = 0; x < n-1; ++x)
        {
            // Leave exactly the near terrain's rectangle open. Both regions
            // are published together and share the selected near-source heights.
            if (x >= inBegin && x < inEnd && z >= inBegin && z < inEnd) continue;
            const uint32_t a = z*n+x, b = a+1, c = a+n, d = c+1;
            if (!p.horizonValid[a] || !p.horizonValid[b] || !p.horizonValid[c] || !p.horizonValid[d]) continue;
            if (borderSide(x, z) >= 0) { stitched.push_back({x, z}); continue; }
            indices.insert(indices.end(),{a,c,b,b,c,d});
        }
    }
    // Stitch the near square's border: each border quad becomes a fan from its two outer vertices to the
    // 5 near-edge points of its inner side, so both meshes meet exactly. The old 300 m skirts hid the
    // T-junction gaps instead, and showed as walls wherever the ground beyond the edge was lower.
    const auto windingSign = [&](uint32_t i0, uint32_t i1, uint32_t i2)
    {
        const auto& p0 = vertices[i0].pos; const auto& p1 = vertices[i1].pos; const auto& p2 = vertices[i2].pos;
        return (p1.x - p0.x) * (p2.z - p0.z) - (p1.z - p0.z) * (p2.x - p0.x);
    };
    float reference = 0.0f; // the winding the regular quads use (a,c,b)
    for (size_t i = 0; i + 2 < indices.size() && reference == 0.0f; i += 6)
        reference = windingSign(indices[i], indices[i+1], indices[i+2]);
    const auto addTriangle = [&](uint32_t i0, uint32_t i1, uint32_t i2)
    {
        const float sign = windingSign(i0, i1, i2);
        if (sign == 0.0f) return;
        if ((sign > 0.0f) == (reference > 0.0f)) indices.insert(indices.end(), {i0, i1, i2});
        else indices.insert(indices.end(), {i0, i2, i1});
    };
    for (const auto& q : stitched)
    {
        const int x = q[0], z = q[1], side = borderSide(x, z);
        // Outer pair (o0 .. o1) and the inner edge's horizon indices in the same order along the edge.
        uint32_t o0, o1;
        int along0;
        bool rowEdge;
        int fixed;
        switch (side)
        {
            case 0: o0 = z*n+x; o1 = z*n+x+1; along0 = x; rowEdge = true; fixed = 0; break;
            case 1: o0 = (z+1)*n+x; o1 = (z+1)*n+x+1; along0 = x; rowEdge = true; fixed = 256; break;
            case 2: o0 = z*n+x; o1 = (z+1)*n+x; along0 = z; rowEdge = false; fixed = 0; break;
            default: o0 = z*n+x+1; o1 = (z+1)*n+x+1; along0 = z; rowEdge = false; fixed = 256; break;
        }
        uint32_t edge[5];
        for (int k = 0; k < 5; ++k)
        {
            const int along = (along0 - inBegin) * 4 + k;
            auto v = rowEdge ? point(along, fixed) : point(fixed, along);
            if (localUv) v.uv = geographicUv(v.pos.x, v.pos.z);
            edge[k] = uint32_t(vertices.size());
            vertices.push_back(v);
        }
        addTriangle(o0, edge[0], edge[1]);
        addTriangle(o0, edge[1], edge[2]);
        addTriangle(o0, edge[2], o1);
        addTriangle(o1, edge[2], edge[3]);
        addTriangle(o1, edge[3], edge[4]);
    }
    // The near mesh shares the far mesh's imagery and Earth material route.
    // Its 257² vertices are bounded at either resolution; no finite CWA ground
    // tile/cave material is drawn underneath the geographic terrain preview.
    if(!surface)
    {
        const uint32_t nearBase=uint32_t(vertices.size());
        for(int z=0;z<Earth::GridSamples;++z)
            for(int x=0;x<Earth::GridSamples;++x) vertices.push_back(point(x,z));
        for(int z=0;z<Earth::GridSamples-1;++z)
            for(int x=0;x<Earth::GridSamples-1;++x)
            {
                const uint32_t a=nearBase+z*Earth::GridSamples+x, b=a+1, c=a+Earth::GridSamples, d=c+1;
                indices.insert(indices.end(),{a,c,b,b,c,d});
            }
    }
    data.horizonVertices=std::move(vertices);
    data.horizonIndices=std::move(indices);
    if(surface)
    {
        constexpr int nn=Earth::GridSamples;
        auto& nv=data.nearVertices;auto& ni=data.nearIndices;
        nv.resize(nn*nn);ni.reserve(256*256*6);
        const EarthSurfaceStream::Window window{p.originLatitude,p.originLongitude,p.x,p.z,256*p.gridMetres,p.originRevision,p.generation};
        for(int z=0;z<nn;++z)for(int x=0;x<nn;++x)
        {
            auto& v=nv[z*nn+x];v=EarthNearPoint(p,x,z);
            if(localUv){const auto uv=EarthSurfaceStream::LocalUv(window,v.pos.x,v.pos.z);v.uv={float(uv.x),float(uv.y)};}
            if(x<nn-1 && z<nn-1){const uint32_t a=z*nn+x,b=a+1,c=a+nn,d=c+1;ni.insert(ni.end(),{a,c,b,b,c,d});}
        }
        data.hasNear=true;
    }
    if(tiles)
    {
        // Tile pyramid (EarthTileCache): every vertex carries its web-mercator position at zoom 19, in tiles,
        // relative to the origin's zoom-19 tile -- small numbers, exact in f32 to well under a texel -- and
        // the shader adds the reference tile (EngineWgpu::SubmitEarthHorizon, material reflect0) back.
        constexpr double Scale = double(1 << 19);
        const auto mercator = [](double latitude, double longitude, double& mx, double& my) {
            const double lat = std::clamp(latitude, -85.0511287798066, 85.0511287798066) * Earth::Pi / 180.0;
            mx = (longitude + 180.0) / 360.0;
            my = (1.0 - std::asinh(std::tan(lat)) / Earth::Pi) * 0.5;
        };
        const double originLongitude = Earth::WrapLongitude(p.originLongitude);
        double ox, oy;
        mercator(p.originLatitude, originLongitude, ox, oy);
        const double refX = std::floor(ox * Scale), refY = std::floor(oy * Scale);
        const auto retarget = [&](std::vector<WgrMeshVertex>& vertices) {
            for(auto& v:vertices)
            {
                const auto c = Earth::FromLocal(p.originLatitude, p.originLongitude, v.pos.x, v.pos.z);
                double mx, my;
                // longitude kept continuous with the origin's across the dateline
                mercator(c.latitude, originLongitude + Earth::WrapLongitude(c.longitude - originLongitude), mx, my);
                v.uv = {float(mx * Scale - refX), float(my * Scale - refY)};
            }
        };
        retarget(data.horizonVertices);
        retarget(data.nearVertices);
    }
    return data;
}

// The GPU half: hand built meshes over (main thread).
void TerrainWgpu::UploadEarthMeshes(const EarthMeshData& data)
{
    const WgrMesh replacement = wgr_mesh_create(WGR_OWNED(_renderer),WgrSlice<WgrMeshVertex>(data.horizonVertices),WgrSlice<uint32_t>(data.horizonIndices));
    if (!replacement) throw std::runtime_error("Earth horizon mesh allocation failed");
    if (_earthHorizonMesh) wgr_mesh_destroy(WGR_OWNED(_renderer),_earthHorizonMesh);
    _earthHorizonMesh = replacement;
    _earthHorizonIndices = uint32_t(data.horizonIndices.size());
    if(data.hasNear)
    {
        const auto mesh=wgr_mesh_create(WGR_OWNED(_renderer),WgrSlice<WgrMeshVertex>(data.nearVertices),WgrSlice<uint32_t>(data.nearIndices));
        if(!mesh)throw std::runtime_error("Earth near surface mesh allocation failed");
        if(_earthNearMesh)wgr_mesh_destroy(WGR_OWNED(_renderer),_earthNearMesh);
        _earthNearMesh=mesh;_earthNearIndices=uint32_t(data.nearIndices.size());
    }
    _earthHorizonUvGeneration=data.localUv?data.generation:0;
    _earthHorizonUvRevision=data.revision;
}

void TerrainWgpu::DropEarthPrevious()
{
    if(!_earthPrevHorizonMesh && !_earthPrevNearMesh && !_earthPrevSurfaceTexture && !_earthPrevFarTexture)return;
    EngineWgpu::AcquireProducerWindow("Earth previous ground");
    if(_earthPrevHorizonMesh)wgr_mesh_destroy(WGR_OWNED(_renderer),_earthPrevHorizonMesh);
    if(_earthPrevNearMesh)wgr_mesh_destroy(WGR_OWNED(_renderer),_earthPrevNearMesh);
    if(_earthPrevSurfaceTexture)wgr_texture_destroy(WGR_OWNED(_renderer),_earthPrevSurfaceTexture);
    if(_earthPrevFarTexture)wgr_texture_destroy(WGR_OWNED(_renderer),_earthPrevFarTexture);
    _earthPrevHorizonMesh=_earthPrevNearMesh=0;_earthPrevHorizonIndices=_earthPrevNearIndices=0;
    _earthPrevSurfaceTexture=_earthPrevFarTexture=0;
}

void TerrainWgpu::UploadEarthHorizon(const EarthTerrainStream::Patch& p,bool localUv)
{
    UploadEarthMeshes(BuildEarthMeshes(p,localUv,_earthSurface!=nullptr,EarthTilesOn()));
}

// Asks for a patch's meshes to be built off the main thread (the newest request wins; one build at a time,
// so no frame ever waits on a running build).
void TerrainWgpu::RequestEarthMeshes(const EarthTerrainStream::Patch& p,bool localUv)
{
    if(_earthGround)
    {
        // The ground is the elevation pyramid's: no meshes to build. The window's atlas, which waits for its
        // meshes' UVs (the derived grass and canopy come with it), may go in at once.
        if(localUv){_earthHorizonUvGeneration=p.generation;_earthHorizonUvRevision=p.originRevision;}
        return;
    }
    _earthMeshWant=std::make_shared<const EarthTerrainStream::Patch>(p);
    _earthMeshWantLocalUv=localUv;
}

bool TerrainWgpu::GetDrawCoverage(TerrainDrawCoverage& out) const
{
    if (!_uploaded || _uploaded != GLandscape) return false;
    out = _drawCoverage;
    return out.ready;
}

void TerrainWgpu::DrawEarthTerrain(Scene& scene, Camera& camera, const Landscape& land)
{
    // Classic upload supplies the one owned fixture's material bindings once;
    // its geometry, grass and finite-world water are not submitted in this mode.
    if (!_uploaded) UploadIfNeeded(land);
    const auto origin=EarthStreaming::GetLocation();
    const double worldgenAltitude=Earth::CameraAltitude(camera.Position().X(),camera.Position().Y(),camera.Position().Z());
    const bool worldgenNear=std::isfinite(worldgenAltitude)&&worldgenAltitude<12000;
    if(_earthWorldgen && !worldgenNear)
    {
        _earthWorldgen->Relocate();_earthWorldgenSnapshot.reset();_earthWorldgenGeneration=0;
        _engine.ClearEarthWorldgenObjects();
    }
    if (_earthOriginRevision!=origin.revision)
    {
        // No frame may mix a previous region's height patch with a new globe.
        // The overview stays visible while replacement elevation streams in.
        _earthStream->Relocate(origin);
        UploadEarthGlobe(origin.latitude,origin.longitude);
        _earthPatch.reset();
        _earthPendingPatch.reset();
        if(_earthSurface)_earthSurface->Relocate();
        if(_earthSurfaceTexture && _earthFarTexture && _earthHorizonMesh && !EarthStreaming::MoonFrameActive())
        {
            // Keep the textured ground on screen, in its own (old) frame, until the new origin has imagery.
            DropEarthPrevious();
            _earthPrevHorizonMesh=_earthHorizonMesh;_earthPrevHorizonIndices=_earthHorizonIndices;
            _earthPrevNearMesh=_earthNearMesh;_earthPrevNearIndices=_earthNearIndices;
            _earthPrevSurfaceTexture=_earthSurfaceTexture;_earthPrevFarTexture=_earthFarTexture;
            _earthPrevLatitude=_earthRelocatedFrom.latitude;_earthPrevLongitude=_earthRelocatedFrom.longitude;
            _earthHorizonMesh=_earthNearMesh=0;_earthHorizonIndices=_earthNearIndices=0;
            _earthSurfaceTexture=_earthFarTexture=0;
        }
        if(_earthSurfaceTexture){EngineWgpu::AcquireProducerWindow("Earth surface relocate");wgr_texture_destroy(WGR_OWNED(_renderer),_earthSurfaceTexture);_earthSurfaceTexture=0;}
        if(_earthFarTexture){EngineWgpu::AcquireProducerWindow("Earth far surface relocate");wgr_texture_destroy(WGR_OWNED(_renderer),_earthFarTexture);_earthFarTexture=0;}
        if(_earthFeatures)_earthFeatures->Relocate();
        if(_earthWorldgen)_earthWorldgen->Relocate();
        _earthWorldgenSnapshot.reset();_earthWorldgenGeneration=0;
        _engine.ClearEarthWorldgenObjects();
        if(_earthTreeDetail)_earthTreeDetail->Clear();
        _engine.ClearEarthTreeObjects();_earthTreeModels=false;
        _earthFeatureTreeSet.clear();_earthForestTreeSet.clear();_earthCanopyTrees.clear();
        _earthImageryPlacedGeneration=~0ull;_earthCoverPlaced=false;_earthCoverGeneration=~0ull; // EARTH-LOAD-TREES
        if(_earthGrass){EngineWgpu::AcquireProducerWindow("Earth grass relocate");wgr_grass_clear_earth_ground(WGR_OWNED(_renderer));_earthGrass=false;}
        for(size_t i=0;i<_earthFeatureMeshes.size();++i)if(_earthFeatureMeshes[i]){EngineWgpu::AcquireProducerWindow("Earth features relocate");wgr_mesh_destroy(WGR_OWNED(_renderer),_earthFeatureMeshes[i]);_earthFeatureMeshes[i]=0;_earthFeatureIndices[i]=0;}
        ClearEarthRoads2();
        if(_earthTraffic)_earthTraffic->Clear();

        if(_earthBuildings)_earthBuildings->Relocate();
        if(_earthFacades && (_earthFacades->Live() || _earthFacades->Busy())){EngineWgpu::AcquireProducerWindow("Earth facades relocate");_earthFacades->Clear();}
        if(_earthHorizonTrees){EngineWgpu::AcquireProducerWindow("Earth horizon trees relocate");_earthHorizonTrees->Clear();}
        for(size_t i=0;i<_earthBuildingMeshes.size();++i)if(_earthBuildingMeshes[i]){EngineWgpu::AcquireProducerWindow("Earth buildings relocate");wgr_mesh_destroy(WGR_OWNED(_renderer),_earthBuildingMeshes[i]);_earthBuildingMeshes[i]=0;_earthBuildingIndices[i]=0;}
        _earthOriginRevision=origin.revision;
        _earthRelocatedFrom=origin;
        _earthAtlasWaiting.reset();_earthMeshWant.reset(); // a running build's result is dropped by its revision
        _earthNewestPatch.reset();
        _earthImageryFinal=false;
        _earthRelocatedAt=std::chrono::steady_clock::now();
        LOG_INFO(Graphics,"Earth relocated: origin [{},{}], revision {}",origin.latitude,origin.longitude,origin.revision);
    }
    // Where the camera will be shortly (EarthMotionLead): both tile pyramids fetch the ground ahead first.
    _earthLead.Update(camera.Position().X(), camera.Position().Z(), std::chrono::steady_clock::now(), origin.revision);
    if (_earthTiles)
    {
        // The tile pyramid follows the camera (not at the moon: the globe keeps what it has).
        if (!EarthStreaming::MoonFrameActive())
        {
            const Vector3 cam = camera.Position();
            const auto where = Earth::FromLocal(origin.latitude, origin.longitude, cam.X(), cam.Z());
            const auto ground = EarthStreaming::QueryGround(cam.X(), cam.Z());
            const double above = ground ? double(cam.Y()) - ground->height : double(cam.Y());
            const auto ahead = Earth::FromLocal(origin.latitude, origin.longitude, cam.X() + _earthLead.lead[0],
                                                cam.Z() + _earthLead.lead[1]);
            // the angle one pixel spans: ~70 degrees over the screen height of a 1080-line view
            _earthTiles->View(where.latitude, where.longitude, above, 0.0012, _earthLead.active, ahead.latitude, ahead.longitude);
        }
        _earthTiles->Install();
    }
    if (EarthStreaming::MoonFrameActive())
    {
        // At the moon (EarthMoonFrame.hpp) the world is the moon frame: only the globe is drawn, through
        // the frame transform. The Earth's near ground (grass, trees, worldgen, water) is local to the
        // Earth origin and would otherwise appear on the moon's surface.
        if(_earthGrass){EngineWgpu::AcquireProducerWindow("Earth grass moon");wgr_grass_clear_earth_ground(WGR_OWNED(_renderer));_earthGrass=false;}
        _engine.ClearEarthTreeObjects();_earthTreeModels=false;
        _engine.ClearEarthWorldgenObjects();
        wgr_earth_shadow_input(WGR_OWNED(_renderer),0,0.0f,0.0f,0.0,0.0); // no Earth mountains to shade the moon
        // The object shaders' cave test compares every pixel with the terrain heightmap: the Earth patch
        // left in it (the Alps stand 4 km over the moon frame's surface) put the moon underground, and a
        // soldier there was lit as deep in a cave -- black. A flat heightmap far below takes it out; the
        // Earth's patch is dropped with it and streams again on the way home (the origin rebases).
        if(_earthPatch || !_earthMoonHeightmap)
        {
            _earthPatch.reset();
            _earthPendingPatch.reset();_earthNewestPatch.reset();
            _params.world_origin = {float(EarthStreaming::CameraAnchor) - 128000.0f, float(EarthStreaming::CameraAnchor) - 128000.0f};
            _params.terrain_grid = _params.land_grid = 1000.0f;
            _params.hm_width = _params.hm_height = Earth::GridSamples;
            _params.land_range = Earth::GridSamples;
            _params.sea_level = -12000.0f;
            _params.enfusion_ground = 0;
            const std::vector<float> below(size_t(Earth::GridSamples) * Earth::GridSamples, -100000.0f);
            EngineWgpu::AcquireProducerWindow("Earth moon heightmap");
            wgr_terrain_set_heightmap(WGR_OWNED(_renderer), below.data(), &_params);
            _earthMoonHeightmap = true;
            _earthPatchHeightmap = false;
        }
        _engine.SubmitEarthHorizon(_earthGlobeMesh,_earthGlobeIndices,_earthGlobeTexture,2,false,false,
            std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::quiet_NaN(),true);
        return;
    }
    _earthMoonHeightmap = false;
    _engine.SubmitEarthHorizon(_earthGlobeMesh,_earthGlobeIndices,_earthGlobeTexture,2,false,false,
            std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::quiet_NaN(),true);
    // The ground from the elevation pyramid: every frame, from the camera alone (no patch, no mesh to wait for).
    if(_earthGround)
    {
        const Vector3 cam=camera.Position();
        const auto ground=EarthStreaming::QueryGround(cam.X(),cam.Z());
        const double groundY=ground?double(ground->height):std::numeric_limits<double>::quiet_NaN();
        const double altitude=Earth::CameraAltitude(cam.X(),cam.Y(),cam.Z());
        _earthGround->Draw(cam.X(),cam.Y(),cam.Z(),groundY,origin.latitude,origin.longitude,
                           double(Earth::HorizonRadius(float(std::max(altitude-(std::isfinite(groundY)?groundY:0.0),0.0)))),
                           []{static const bool on=[]{const char* v=std::getenv("POSEIDON_EARTH_NEAR_BLEND");return !(v && v[0]=='0');}();return on;}() &&
                           _earthPatchHeightmap && _earthPatch && _earthPatch->originRevision==origin.revision,
                           [&]{
                               EarthGroundNodes::View v;
                               const Vector3 d=camera.Direction(),u=camera.DirectionUp(),a=camera.DirectionAside();
                               v.valid=camera.Left()>0 && camera.Top()>0 && camera.Left()<20 && camera.Top()<20;
                               v.forward[0]=d.X();v.forward[1]=d.Y();v.forward[2]=d.Z();
                               v.up[0]=u.X();v.up[1]=u.Y();v.up[2]=u.Z();
                               v.aside[0]=a.X();v.aside[1]=a.Y();v.aside[2]=a.Z();
                               v.tanX=camera.Left();v.tanY=camera.Top();
                               return v;
                           }(),_earthLead.lead[0],_earthLead.lead[1]);
    }
    // Orbit needs only the fixed global overview. Do not download finer terrain
    // that covers less than one pixel at this distance.
    if (camera.Position().Y()>500000.0f)
    {
        // Keep drawing the streamed ground already resident (its outer ring fades into the globe
        // image): dropping it at this line was a visible pop to the coarse globe in the climb.
        if(_earthPatch && !_earthGround)
        {
            _engine.SubmitEarthHorizon(_earthHorizonMesh,_earthHorizonIndices,_earthFarTexture?_earthFarTexture:_earthGlobeTexture,_earthFarTexture?3:2,true);
            if(_earthSurface)_engine.SubmitEarthHorizon(_earthNearMesh,_earthNearIndices,_earthSurfaceTexture?_earthSurfaceTexture:_earthGlobeTexture,_earthSurfaceTexture?3:2,true,_earthSurfaceTexture != 0);
        }
        return;
    }
    _earthStream->Request(camera.Position().X(), camera.Position().Z(),camera.Position().Y(),origin);
    if(_earthSurface)
    {
        // Imagery ahead of need (EarthSurfaceStream::Prefetch): the window under the camera -- fetched while
        // its elevation patch is still downloading, rather than after -- and, in flight, the window ~4 s
        // ahead along the camera's smoothed velocity. A window is a pure function of the position and
        // altitude band (the same snapping EarthTerrainStream::Request does), so it can be named early.
        const Vector3 pos = camera.Position();
        const auto now = std::chrono::steady_clock::now();
        if(origin.revision != _earthPrefetchRevision)
        {
            _earthPrefetchRevision = origin.revision;
            _earthPrefetchVelocity = VZero;
        }
        else
        {
            const float dt = std::chrono::duration<float>(now - _earthPrefetchAt).count();
            if(dt > 0.0f && dt < 0.5f)
                _earthPrefetchVelocity += ((pos - _earthPrefetchPos) / dt - _earthPrefetchVelocity) * std::min(dt / 0.5f, 1.0f);
        }
        _earthPrefetchPos = pos;
        _earthPrefetchAt = now;
        const float altitude = pos.Y();
        const auto current = !_earthPatch ? Earth::NearDetail::Coarse :
            _earthPatch->gridMetres <= 6.25f ? Earth::NearDetail::Ultra :
            _earthPatch->gridMetres <= 25.0f ? Earth::NearDetail::Fine : Earth::NearDetail::Coarse;
        // The window a camera at (x, altitude, z) asks for: the detail band (with the hysteresis the terrain
        // stream applies) sets its size and snapping.
        const auto windowAt = [&](float x, float z, float y)
        {
            const auto detail = Earth::SelectNearDetail(y, current);
            const float grid = Earth::NearGrid(detail), stride = Earth::NearRecenter(grid), half = Earth::NearHalfWindow(grid);
            EarthSurfaceStream::Window w;
            w.latitude = origin.latitude;
            w.longitude = origin.longitude;
            // the patch's own cell keeps its hysteresis here too (EarthTerrainStream::Request, Earth::StickyCell)
            const bool same = _earthPatch && _earthPatch->gridMetres == grid;
            const int cx = same ? Earth::StickyCell(x, stride, int(std::lround((_earthPatch->x + half) / stride)))
                                : Earth::CenterCell(x, stride);
            const int cz = same ? Earth::StickyCell(z, stride, int(std::lround((_earthPatch->z + half) / stride)))
                                : Earth::CenterCell(z, stride);
            w.x = float(cx) * stride - half;
            w.z = float(cz) * stride - half;
            w.span = 256.0f * grid;
            w.revision = origin.revision;
            w.horizonRadius = Earth::HorizonRadius(y);
            return w;
        };
        std::vector<EarthSurfaceStream::Window> ahead{windowAt(pos.X(), pos.Z(), altitude)};
        const auto add = [&](const EarthSurfaceStream::Window& w)
        {
            for (const auto& have : ahead)
                if (have.x == w.x && have.z == w.z && have.span == w.span && have.horizonRadius == w.horizonRadius)
                    return;
            ahead.push_back(w);
        };
        // Ahead along the flight: ~4 s and ~8 s out (fast flight crosses a window in a few seconds), at most
        // four windows away, at the altitude the climb or descent will have reached -- so a change of
        // detail band (which changes the window's size) is ready too.
        const float windowSpan = ahead[0].span;
        for (const float seconds : {4.0f, 8.0f})
        {
            Vector3 travel = _earthPrefetchVelocity * seconds;
            const float y = std::max(altitude + travel.Y(), 0.0f);
            travel[1] = 0.0f;
            const float reach = travel.Size(), limit = 4.0f * windowSpan;
            if (reach < 0.03f * windowSpan && std::abs(y - altitude) < 200.0f)
                continue;
            if (reach > limit) travel *= limit / reach;
            add(windowAt(pos.X() + travel.X(), pos.Z() + travel.Z(), y));
        }
        _earthSurface->Prefetch(ahead);
    }
    // Installs a patch as the drawn terrain (mesh, heightmap). Without an atlas for it yet, the draw
    // falls back to the globe image until one arrives.
    // horizon=false: the caller uploads the horizon itself right after (with the atlas window's UVs).
    const auto applyPatch = [&](std::unique_ptr<EarthTerrainStream::Patch> next, bool keepTextures, bool horizon = true)
    {
        _earthPatch = std::move(next);
        const auto& p = *_earthPatch;
        _params.world_origin = {p.x, p.z};
        _params.terrain_grid = p.gridMetres;
        _params.land_grid = p.gridMetres;
        _params.hm_width = _params.hm_height = Earth::GridSamples;
        _params.land_range = Earth::GridSamples;
        _params.sea_level = -12000.0f;
        _params.enfusion_ground = 0;
        EngineWgpu::AcquireProducerWindow("Earth terrain patch");
        if(horizon)
            RequestEarthMeshes(p,false); // built off the main thread, uploaded when ready (below)
        if(!keepTextures)
        {
            if(_earthSurfaceTexture)
                LOG_INFO(Graphics,"Earth terrain patch {} replaces the shown imagery (no atlas for it yet)",p.generation);
            if(_earthSurfaceTexture){wgr_texture_destroy(WGR_OWNED(_renderer),_earthSurfaceTexture);_earthSurfaceTexture=0;}
            if(_earthFarTexture){wgr_texture_destroy(WGR_OWNED(_renderer),_earthFarTexture);_earthFarTexture=0;}
        }
        wgr_terrain_set_heightmap(WGR_OWNED(_renderer), p.heights.data(), &_params);
        _earthPatchHeightmap = true;
        // Tidewater's sea floor beyond the window (its depth colour): again when the window has gone an eighth of the
        // far grid's span, or the origin moved
        static const bool farFloorOn=[]{const char* v=std::getenv("POSEIDON_EARTH_FAR_FLOOR");return !(v && v[0]=='0');}();
        if(farFloorOn && !p.farFloor.empty())
        {
            const float span=p.farCell*float(EarthTerrainStream::Patch::FarFloorSamples-1);
            if(p.originRevision!=_earthFarFloorRevision || std::abs(p.farX-_earthFarFloorX)>span/8 || std::abs(p.farZ-_earthFarFloorZ)>span/8 ||
               std::abs(p.farCell-_earthFarFloorCell)>0.01f*p.farCell)
            {
                wgr_water_set_far_floor(WGR_OWNED(_renderer),p.farFloor.data(),uint32_t(EarthTerrainStream::Patch::FarFloorSamples),p.farX,p.farZ,p.farCell);
                _earthFarFloorRevision=p.originRevision;_earthFarFloorX=p.farX;_earthFarFloorZ=p.farZ;_earthFarFloorCell=p.farCell;
            }
        }
        const auto extrema = std::minmax_element(p.heights.begin(),p.heights.end());
        LOG_INFO(Graphics, "Earth terrain patch {}: origin [{},{}], centre [{},{}], height {}..{}m, downloads {}, disk hits {}, worker {}s, geographic origin [{},{}], revision {}",
            p.generation,p.x,p.z,p.latitude,p.longitude,*extrema.first,*extrema.second,p.downloads,p.cacheHits,p.seconds,
            p.originLatitude,p.originLongitude,p.originRevision);
        LOG_INFO(Graphics, "Earth horizon: radius {}km, source zoom {}, {} triangles; curved tangent projection",
            p.horizonRadius/1000.0f,p.horizonZoom,(_earthHorizonIndices+_earthNearIndices)/3);
        LOG_INFO(Graphics, "Earth near detail: grid {}m, source zoom {}, window {}km, recenter {}m",
            p.gridMetres,p.sourceZoom,p.gridMetres*256.0f/1000.0f,Earth::NearRecenter(p.gridMetres));
    };
    EarthInstallTimes installTimes;
    auto takenPatch = _earthStream->TakeReady();
    installTimes.Mark("patch take");
    if (auto patch = std::move(takenPatch))
    {
        if (patch->originRevision!=origin.revision) return;
        // Gameplay gets the new ground at once; the picture may lag it by a moment.
        const auto& p = *patch;
        EarthStreaming::Locations().PublishGround({p.x,p.z,p.gridMetres,Earth::GridSamples,p.originRevision,p.generation,p.heights});
        installTimes.Mark("ground publish");
        // While textured terrain is showing, keep drawing it until the new patch's imagery is ready:
        // swapping first dropped the ground to the bare globe image on every altitude band change.
        // With no imagery to wait for (just after a relocation), the patch is drawn at once -- but at most
        // once a second: in low fast flight a new patch comes every ~0.3 s, and each heightmap upload
        // (sky visibility, shadow mask) is tens of ms on this thread. The newest waits as the pending one;
        // physics has its ground already (PublishGround above).
        const auto now = std::chrono::steady_clock::now();
        const bool showNow = !(_earthSurface && _earthSurfaceTexture && _earthPatch) &&
                             (!_earthPatch || now - _earthDirectApplyAt >= std::chrono::seconds(1));
        if(!showNow)
        {
            // Let the imagery build that is under way finish: in fast flight a new window came every ~0.5 s
            // and each one cancelled the half-built atlas of the last, so none was ever finished and the
            // ground stayed on the globe image. While a pending patch waits for its imagery, newer ones
            // queue behind it (only the newest is kept) and go next.
            if(_earthPendingPatch && _earthSurfaceTexture)
                _earthNewestPatch = std::move(patch);
            else
            {
                _earthPendingPatch = std::move(patch);
                _earthPendingAt = now;
            }
        }
        else
        {
            _earthPendingPatch.reset();_earthNewestPatch.reset();
            _earthDirectApplyAt = now;
            applyPatch(std::move(patch), false);
        }
        installTimes.Mark("patch apply");
    }
    // Imagery is not coming for the pending patch: show its geometry -- unless textured ground is showing.
    // Applied without imagery the patch takes the atlas down with it, and the ground under the camera fell
    // back to the globe image for the seconds until the next atlas (owner, 2026-10-24: "an already loaded
    // sat image deloads and flickers when I freefly around"; circling Lisbon at 300 m it did every lap).
    // The textured terrain stays until the pending window's imagery arrives; physics has the new ground.
    if (_earthPendingPatch && !_earthSurfaceTexture && std::chrono::steady_clock::now() - _earthPendingAt > std::chrono::seconds(12))
    {
        LOG_INFO(Graphics, "Earth terrain patch {} shown without imagery after 12 s", _earthPendingPatch->generation);
        applyPatch(std::move(_earthPendingPatch), false);
    }
    else if (_earthPendingPatch && !_earthSurfaceTexture &&
             std::chrono::steady_clock::now() - _earthDirectApplyAt >= std::chrono::seconds(1))
    {
        _earthDirectApplyAt = std::chrono::steady_clock::now(); // the newest of the patches held back above
        applyPatch(std::move(_earthPendingPatch), false);
    }
    installTimes.Mark("patch");
    if (!_earthPatch) return;
    if(_earthWorldgen && _earthWorldgenGeneration!=_earthPatch->generation)
    {
        _earthWorldgenSnapshot.reset();_earthWorldgenAttemptedModels.clear();_earthWorldgenFailedModels.clear();
        _engine.ClearEarthWorldgenObjects();_earthWorldgenGeneration=_earthPatch->generation;
    }
    // Retain the native heightmap for terrain/fog queries, but the geographic
    // surface itself is the bounded near/far Earth mesh with shared imagery.
    // Snow (whole world). DrawTerrain returns before its snow code in this mode, so the island's fixed
    // 645 m line and an empty track window were all the Earth terrain ever saw. A real-world snow line: the
    // permanent line falls from ~5,000 m at the equator to ~2,900 m in the Alps and ~1,700 m in Norway
    // (5000 cos(lat)^1.5), and outside the tropics winter brings it down by up to 600 m (Alps in December
    // ~2,300 m). 250 m ramp; 30 cm of cover above it, deep enough for footprints and tracks to press in.
    if (GSnow().EffSnowlineEnabled() && !SnowField::ResolveSnowlineOverride().active && EarthClimateSnow::Enabled())
    {
        // EARTH-SNOW (EarthClimateSnow.hpp, after SmartImposter): the line from the place's climate and the time of
        // year, so a January Harz or Finland is white to the valleys and a January Paris is not. The ground lays its
        // own per pixel from the same climate (shader3d es_*); this line is the objects' and the game's trees'.
        const auto line = EarthClimateSnow::SnowLine(origin.latitude, origin.longitude,
                                                     EarthClimateSnow::WinterNorth(Glob.clock.GetTimeInYear()));
        GSnow().snowlineHeight = line.start;
        GSnow().snowlineRange = line.range;
        GSnow().snowlineDepth = 0.3f;
        static auto nextLog = std::chrono::steady_clock::time_point{};
        if (std::chrono::steady_clock::now() >= nextLog)
        {
            nextLog = std::chrono::steady_clock::now() + std::chrono::seconds(20);
            const float w = EarthClimateSnow::WinterNorth(Glob.clock.GetTimeInYear());
            const auto t = EarthClimateSnow::At(origin.latitude, origin.longitude, 0.0f, w);
            LOG_INFO(Graphics, "Earth snow at {:.3f} {:.3f}: day {:.0f} (winter {:.2f}), sea-level air {:.1f} C now, {:.1f} C warmest; "
                     "snowline {:.0f} m + {:.0f} m", origin.latitude, origin.longitude, Glob.clock.GetTimeInYear() * 365.2425, w,
                     t.now, t.warmest, line.start, line.range);
        }
    }
    else if (GSnow().EffSnowlineEnabled() && !SnowField::ResolveSnowlineOverride().active)
    {
        const double lat = std::abs(origin.latitude);
        const double c = std::cos(lat * Earth::Pi / 180.0);
        const double permanent = 5000.0 * c * std::sqrt(std::max(c, 0.0));
        const double year = Glob.clock.GetTimeInYear(); // 0 = 1 January
        const double summerNorth = std::cos(2.0 * Earth::Pi * (year - 172.0 / 365.0)); // +1 on 21 June
        const double winter = 0.5 * (1.0 - (origin.latitude >= 0 ? summerNorth : -summerNorth));
        const double t = std::clamp((lat - 20.0) / 25.0, 0.0, 1.0);
        // Winter lowers it by at most 600 m (was 2,200 m: Alps in December down to ~700 m), so the cover
        // stays on the high ground: from a distance whole valley systems turned white (owner, 2026-10-22).
        GSnow().snowlineHeight = float(std::max(permanent - winter * 600.0 * t * t * (3.0 - 2.0 * t), 0.0));
        GSnow().snowlineRange = 250.0f;
        GSnow().snowlineDepth = 0.3f;
    }
    _params.snowline_height =
        GSnow().EffSnowlineEnabled() && GSnow().snowlineRange > 0.0f ? GSnow().EffSnowlineHeight() : -1.0f;
    _params.snowline_range = std::max(GSnow().snowlineRange, 0.0f);
    _params.snowline_depth = std::clamp(GSnow().snowlineDepth, 0.0f, 1.0f);
    // VBS1R-THAW (SnowMelt.hpp): the melt on the deposited snow (zeros without a thaw: the old look)
    {
        const SnowMelt& melt = GSnowMelt();
        const bool deposit = GSnow().enabled && GSnow().Depth() > 0.0f;
        _params.snow_melt = deposit ? std::clamp(melt.MeltLoss(GSnow().Depth()), 0.0f, 3.0f) : 0.0f;
        _params.snow_slush = deposit ? std::clamp(melt.Slush(), 0.0f, 1.0f) : 0.0f;
        _params.snow_meltwater = std::clamp(melt.Meltwater(), 0.0f, 1.0f);
    }
    _params._pad5 = OfpEarthRuleBits(); // OFP-SNOW-EARTH / OFP-GROUND-EARTH (terrain.wgsl ofp_rules)
    _engine.QueueTerrainParams(_params);
    {
        // The deficit window (footprints, wheel and rotor tracks) the snow shading reads.
        const auto& snow = GSnow();
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if ((snow.CoverActive() || _snowWasEnabled) &&
            (snow.CoverActive() != _snowWasEnabled || wall - _snowUploadWallTime >= 0.1))
        {
            _engine.QueueSnow(snow.Snapshot(camera.Position().X(), camera.Position().Z()));
            _snowUploadWallTime = wall;
            _snowWasEnabled = snow.CoverActive();
        }
    }
    installTimes.Skip();
    if(_earthSurface)
    {
        const EarthTerrainStream::Patch& wanted = _earthPendingPatch ? *_earthPendingPatch : *_earthPatch;
        _earthSurface->Request(wanted);
        if(auto atlas=_earthSurface->TakeReady();atlas && atlas->window.revision==origin.revision && atlas->window.generation==wanted.generation)
        {
            if(atlas->error.empty() && atlas->cellPresent)
            {
                // The pending patch and its imagery go in together: the patch (heightmap) now, its meshes with
                // the atlas window's UVs built off the main thread; the atlas waits for them and both go in in
                // one frame (EarthAtlasInstall below). A later atlas of the same window needs no new meshes.
                if(_earthPendingPatch) applyPatch(std::move(_earthPendingPatch), true, false);
                installTimes.Mark("pending patch");
                if(_earthHorizonUvGeneration!=atlas->window.generation || _earthHorizonUvRevision!=atlas->window.revision)
                    RequestEarthMeshes(*_earthPatch,true);
                _earthAtlasWaiting=std::move(atlas);
            }
            else
            {
                if(_earthPendingPatch) applyPatch(std::move(_earthPendingPatch), false);
                LOG_INFO(Graphics,"Earth local surface: NASA fallback, generation {}, revision {}, {}",
                    atlas->window.generation,atlas->window.revision,atlas->error.empty()?"outside prepared Luxembourg cell":atlas->error);
            }
        }
    }
    // Meshes built off the main thread: upload a finished build, start the newest wanted one.
    if(_earthMeshBuilding && _earthMeshBuild.wait_for(std::chrono::seconds(0))==std::future_status::ready)
    {
        _earthMeshBuilding=false;
        const auto data=_earthMeshBuild.get();
        if(data.revision==origin.revision && _earthPatch && data.generation==_earthPatch->generation)
        {
            EngineWgpu::AcquireProducerWindow("Earth terrain meshes");
            UploadEarthMeshes(data);
        }
        installTimes.Mark("mesh upload");
    }
    if(!_earthMeshBuilding && _earthMeshWant)
    {
        const auto want=std::move(_earthMeshWant);
        const bool localUv=_earthMeshWantLocalUv,surface=_earthSurface!=nullptr,tiles=EarthTilesOn();
        _earthMeshBuild=std::async(std::launch::async,[want,localUv,surface,tiles]{return BuildEarthMeshes(*want,localUv,surface,tiles);});
        _earthMeshBuilding=true;
    }
    // A waiting atlas goes in once its window's meshes are up.
    if(_earthAtlasWaiting && (_earthAtlasWaiting->window.revision!=origin.revision ||
                              (_earthPatch && _earthAtlasWaiting->window.generation!=_earthPatch->generation)))
        _earthAtlasWaiting.reset(); // superseded
    if(_earthAtlasWaiting && _earthHorizonUvGeneration==_earthAtlasWaiting->window.generation &&
       _earthHorizonUvRevision==_earthAtlasWaiting->window.revision)
    {
        const auto atlas=std::move(_earthAtlasWaiting);
        {
            {
                EngineWgpu::AcquireProducerWindow("Earth local surface atlas");
                // Mip chains come built (EarthSurfaceStream's worker): no CPU mip generation in this frame.
                // With the tile pyramid the ground samples the tile atlas (EngineWgpu::SubmitEarthHorizon) and the
                // window atlas serves only what is derived from it (grass, canopy): a 4x4 stand-in keeps the
                // "textured ground is showing" logic, without the 40-100 ms of creating 2048 + 4096 textures on
                // this thread at every window (owner, 2026-10-24: "when freeflying around on earth I have again
                // stuttering").
                static const uint8_t standIn[4*4*4]={};
                const bool tiles=EarthTilesOn();
                const auto texture=tiles?wgr_texture_create(WGR_OWNED(_renderer),4,4,WGR_TEXTURE_RGBA8,1,0,standIn,sizeof(standIn)):
                    wgr_texture_create(WGR_OWNED(_renderer),EarthSurfaceStream::AtlasSize,EarthSurfaceStream::AtlasSize,WGR_TEXTURE_RGBA8,
                    uint32_t(atlas->mipLevels),atlas->mipLevels>1?0:WGR_TEXTURE_GEN_MIPS,atlas->pixels.data(),uint32_t(atlas->pixels.size()));
                if(!texture)throw std::runtime_error("Earth surface atlas allocation failed");
                const auto farTexture=tiles?wgr_texture_create(WGR_OWNED(_renderer),4,4,WGR_TEXTURE_RGBA8,1,0,standIn,sizeof(standIn)):
                    wgr_texture_create(WGR_OWNED(_renderer),atlas->farSize,atlas->farSize,WGR_TEXTURE_RGBA8,
                    uint32_t(atlas->farMipLevels),atlas->farMipLevels>1?0:WGR_TEXTURE_GEN_MIPS,atlas->farPixels.data(),uint32_t(atlas->farPixels.size()));
                if(!farTexture){wgr_texture_destroy(WGR_OWNED(_renderer),texture);throw std::runtime_error("Earth far surface atlas allocation failed");}
                installTimes.Mark("atlas textures");
                if(_earthSurfaceTexture)wgr_texture_destroy(WGR_OWNED(_renderer),_earthSurfaceTexture);
                _earthSurfaceTexture=texture;
                // What is derived from the imagery waits for the window's final atlas (imagery first, then
                // grass and trees) and was computed on the worker where it could be.
                static const bool grassOn=[]{const char* v=std::getenv("WGR_GRASS");return !(v && v[0]=='0');}();
                if(atlas->final)
                {
                    _earthImageryFinal=true;
                    // EARTH-LOAD-TREES (gap 3): a patch whose trees and grass came from WorldCover keeps them; the
                    // imagery-derived ones are only the fallback where WorldCover could not be had in time
                    const bool coverPlaced=_earthCoverPlaced && _earthCoverGeneration==_earthPatch->generation &&
                                           _earthCoverRevision==origin.revision;
                    if(!coverPlaced)
                    {
                        _earthImageryPlacedGeneration=_earthPatch->generation;
                        if(grassOn)_earthGrass=UploadEarthGrass(*_earthPatch,EarthSurfaceStreamAtlasRef{atlas->window,atlas->pixels});
                        installTimes.Mark("grass");
                        if(const auto* canopy=std::any_cast<std::vector<EarthFeatureStream::TreeInstance>>(&atlas->derived))
                            _earthCanopyTrees=*canopy;
                        installTimes.Mark("canopy");
                        RefreshEarthTreeModels();
                        installTimes.Mark("tree models");
                    }
                }
                if(_earthFarTexture)wgr_texture_destroy(WGR_OWNED(_renderer),_earthFarTexture);
                _earthFarTexture=farTexture;
                LOG_INFO(Graphics,"Earth local surface: near 2048 / far {} (warped) atlases, generation {}, revision {}; {}",
                    atlas->farSize,atlas->window.generation,atlas->window.revision,atlas->sources);
            }
        }
    }
    installTimes.Mark("atlas other");
    // EARTH-LOAD-TREES: the tree models from the task pool, the near patch's trees and grass from WorldCover
    PumpEarthTreePreload(origin.latitude);
    installTimes.Mark("tree preload");
    UpdateEarthCoverPlacement(origin.revision);
    installTimes.Mark("cover placement");
    // The pending window got its imagery (or was dropped): the newest queued window is next.
    if(!_earthPendingPatch && _earthNewestPatch)
    {
        _earthPendingPatch = std::move(_earthNewestPatch);
        _earthPendingAt = std::chrono::steady_clock::now();
    }
    if(_earthPrevSurfaceTexture && _earthSurfaceTexture)
        DropEarthPrevious(); // the new origin has its own imagery now
    if(_earthGround)
    {
        // the ground is the pyramid's (drawn above): the window patches' meshes are not
    }
    else if(_earthPrevSurfaceTexture)
    {
        // Through a rebase: the previous origin's textured ground, placed in this frame. The new origin's
        // untextured patch is not drawn over it meanwhile.
        _engine.SubmitEarthHorizon(_earthPrevHorizonMesh,_earthPrevHorizonIndices,_earthPrevFarTexture,3,true,false,_earthPrevLatitude,_earthPrevLongitude);
        if(_earthPrevNearMesh)_engine.SubmitEarthHorizon(_earthPrevNearMesh,_earthPrevNearIndices,_earthPrevSurfaceTexture,3,true,true,_earthPrevLatitude,_earthPrevLongitude);
    }
    else
    {
        _engine.SubmitEarthHorizon(_earthHorizonMesh,_earthHorizonIndices,_earthFarTexture?_earthFarTexture:_earthGlobeTexture,_earthFarTexture?3:2,true);
        if(_earthSurface)_engine.SubmitEarthHorizon(_earthNearMesh,_earthNearIndices,_earthSurfaceTexture?_earthSurfaceTexture:_earthGlobeTexture,_earthSurfaceTexture?3:2,true,_earthSurfaceTexture != 0);
    }
    installTimes.Skip();
    // Imagery first (owner, 2026-10-23: "make it that satellite images load before buildings, trees and
    // streets"): roads, OSM forests, buildings and worldgen objects neither request nor install anything
    // until the ground has its final imagery -- they appeared on the bare globe image, and their downloads
    // competed with it. 20 s after a relocation they go ahead regardless (no imagery provider answering).
    const bool contentAllowed = !_earthSurface || _earthImageryFinal ||
        std::chrono::steady_clock::now() - _earthRelocatedAt > std::chrono::seconds(20);
    // EARTH-FLICKER trace (WGR_EARTH_FLICKER_TRACE=1): the indices of the buildings, roads and ribbons drawn this frame
    static const bool flickerTrace=std::getenv("WGR_EARTH_FLICKER_TRACE")!=nullptr;
    uint64_t flickerBuildings=0,flickerRoads=0,flickerRoads2=0;
    if(_earthFeatures && camera.Position().Y()<12000.0f && contentAllowed)
    {
        _earthFeatures->Request(*_earthPatch,camera.Position().X(),camera.Position().Z());
        // EARTH-FLICKER (EarthBuildingStream::Hold): a set built on an earlier patch of this origin is taken too -- it is
        // in the same frame, and in steady flight the patch moved on before most builds finished
        if(auto mesh=_earthFeatures->TakeReady();mesh && mesh->revision==origin.revision &&
           (EarthBuildingStream::Hold() || mesh->generation==_earthPatch->generation))
        {
            EngineWgpu::AcquireProducerWindow("Earth cached landscape features");
            constexpr uint8_t colors[EarthFeatureStream::KindCount][4]={{67,65,59,255},{116,97,69,255},{46,67,38,255},{184,178,153,255},{42,73,79,255}};
            std::vector<WgrMeshVertex> treeVertices;
            for(size_t kind=0;kind<EarthFeatureStream::KindCount;++kind)
            {
                auto& batch=mesh->batches[kind];
                std::vector<WgrMeshVertex> vertices=std::move(batch.draw); // converted on the worker
                if(vertices.size()!=batch.vertices.size())
                {
                    vertices.resize(batch.vertices.size());
                    for(size_t i=0;i<vertices.size();++i){const auto& v=batch.vertices[i];vertices[i].pos={v.x,v.y,v.z};vertices[i].normal={v.nx,v.ny,v.nz};vertices[i].uv={v.u,v.v};}
                }
                WgrMesh replacement=0;
                if(!batch.indices.empty())replacement=wgr_mesh_create(WGR_OWNED(_renderer),WgrSlice<WgrMeshVertex>(vertices),WgrSlice<uint32_t>(batch.indices));
                if(!batch.indices.empty() && !replacement)throw std::runtime_error("Earth feature mesh allocation failed");
                if(!_earthFeatureTextures[kind])
                {
                    if(kind==EarthFeatureStream::Trees)
                        _earthFeatureTextures[kind]=wgr_texture_create(WGR_OWNED(_renderer),EarthTrees::PaletteWidth,1,WGR_TEXTURE_RGBA8,1,0,
                            EarthTrees::PalettePixels.data(),uint32_t(EarthTrees::PalettePixels.size()));
                    else _earthFeatureTextures[kind]=wgr_texture_create(WGR_OWNED(_renderer),1,1,WGR_TEXTURE_RGBA8,1,0,colors[kind],4);
                }
                if(!_earthFeatureTextures[kind])throw std::runtime_error("Earth feature tint allocation failed");
                if(_earthFeatureMeshes[kind])wgr_mesh_destroy(WGR_OWNED(_renderer),_earthFeatureMeshes[kind]);
                _earthFeatureMeshes[kind]=replacement;_earthFeatureIndices[kind]=uint32_t(batch.indices.size());
                if(kind==EarthFeatureStream::Trees)treeVertices=std::move(vertices);
                LOG_INFO(Graphics,"Earth cached feature kind {}: {} features, {} triangles; OpenStreetMap contributors, ODbL",kind,batch.features,batch.indices.size()/3);
            }
            _earthFeatureGeneration=mesh->generation;_earthFeatureRevision=mesh->revision;
            // EARTH-ROADS2 / EARTH-TRAFFIC: built on the worker while armed; the ribbons go up a piece a frame
            if(mesh->roads2.built)
            {
                // a new set: pieces still being made for the previous one destroy themselves
                if(_earthRoads2Upload){std::lock_guard lock(_earthRoads2Upload->mutex);_earthRoads2Upload->abandoned=true;
                    RetireEarthRoads2(std::move(_earthRoads2Upload->meshes));}
                _earthRoads2Upload.reset();_earthRoads2Queued=0;_earthRoads2Cursor=0;
                if(EarthTraffic::Armed())
                {
                    if(!_earthTraffic)_earthTraffic=std::make_unique<EarthTraffic>(_engine,_renderer);
                    _earthTraffic->SetWays(std::move(mesh->roads2.traffic));
                }
                _earthRoads2Pending=std::make_unique<EarthRoads2::Output>(std::move(mesh->roads2));
            }
            if(!_earthTreeDetail)_earthTreeDetail=std::make_unique<EarthTreeDetail>(_engine,_renderer);
            _earthTreeDetail->SetTrees(mesh->trees,_earthFeatureMeshes[EarthFeatureStream::Trees],std::move(treeVertices));
            _earthFeatureTreeSet=mesh->trees;
            _earthForestTreeSet=mesh->forestTrees;
            RefreshEarthTreeModels();
            if(!mesh->error.empty())LOG_INFO(Graphics,"Earth cached features: {}",mesh->error);
        }
        // EARTH-FLICKER: drawn until replaced (Hold), not only while its own patch is the current one
        if(EarthBuildingStream::Hold()?_earthFeatureRevision==origin.revision:_earthFeatureGeneration==_earthPatch->generation)
        {
            // with the game's own tree models standing in for every tree, neither the coarse batch nor
            // the procedural detail tier draws
            // OSM roads in the game's own surfaces (WGR_EARTH_ROAD_TEXTURES=0: the plain colours)
            if(!_earthRoadTexturesTried)
            {
                _earthRoadTexturesTried=true;
                const char* off=std::getenv("WGR_EARTH_ROAD_TEXTURES");
                if(!(off && off[0]=='0'))
                {
                    _earthRoadTextures[0]=GlobLoadTexture("data\\silnice_top_hi.pac");
                    _earthRoadTextures[1]=GlobLoadTexture("data\\cesta.paa");
                }
                LOG_INFO(Graphics,"Earth roads: paved {}, unpaved {} from the game data",
                    _earthRoadTextures[0].NotNull()?"textured":"plain",_earthRoadTextures[1].NotNull()?"textured":"plain");
            }
            const auto lookStart=std::chrono::steady_clock::now();
            UploadEarthRoads2Piece();
            // EARTH-ROADS2 (WGR_EARTH_ROADS2=1, read every frame): the cross-sectioned ribbons stand in for the plain ones
            const bool roads2=EarthRoads2::On() && !_earthRoads2Meshes.empty();
            if(roads2)
                for(size_t k=0;k<_earthRoads2Meshes.size();++k)
                    {_engine.SubmitEarthRoads2(_earthRoads2Meshes[k],_earthRoads2Indices[k],_earthFeatureTextures[EarthFeatureStream::PavedRoad]);
                     flickerRoads2+=_earthRoads2Indices[k];}
            if(_earthTraffic && EarthTraffic::On())
                _earthTraffic->Draw(camera.Position().X(),camera.Position().Y(),camera.Position().Z());
            else if(_earthTraffic)
                _earthTraffic->SetCamera(camera.Position().X(),camera.Position().Y(),camera.Position().Z());
            {
                // EARTH-LOOK timing (WGR_EARTH_LOOK_TIMING=1): this main-thread work's worst frame, once a second on stderr
                static const bool timing=std::getenv("WGR_EARTH_LOOK_TIMING")!=nullptr;
                if(timing)
                {
                    static double worst=0;
                    static auto since=std::chrono::steady_clock::now();
                    const auto now=std::chrono::steady_clock::now();
                    worst=std::max(worst,std::chrono::duration<double,std::milli>(now-lookStart).count());
                    if(now-since>std::chrono::seconds(1))
                    {
                        std::fprintf(stderr,"EARTH_LOOK main_max=%.2f roads2=%d pieces=%zu traffic=%d\n",worst,roads2?1:0,
                                     _earthRoads2Meshes.size(),_earthTraffic && EarthTraffic::On()?1:0);
                        worst=0;since=now;
                    }
                }
            }
            for(size_t kind=0;kind<EarthFeatureStream::KindCount;++kind)
            {
                if(_earthTreeModels && kind==EarthFeatureStream::Trees)continue;
                if(roads2 && (kind==EarthFeatureStream::PavedRoad || kind==EarthFeatureStream::UnpavedRoad))continue;
                Texture* road=kind==EarthFeatureStream::PavedRoad?(Texture*)_earthRoadTextures[0]:
                              kind==EarthFeatureStream::UnpavedRoad?(Texture*)_earthRoadTextures[1]:nullptr;
                const WgrTexture roadTexture=road?static_cast<TextureWgpu*>(road)->EnsureUploaded():0;
                if(_earthFeatureMeshes[kind] && (kind==EarthFeatureStream::PavedRoad || kind==EarthFeatureStream::UnpavedRoad))
                    flickerRoads+=_earthFeatureIndices[kind];
                if(roadTexture)_engine.SubmitEarthHorizon(_earthFeatureMeshes[kind],_earthFeatureIndices[kind],roadTexture,0);
                else _engine.SubmitEarthHorizon(_earthFeatureMeshes[kind],_earthFeatureIndices[kind],_earthFeatureTextures[kind]);
                // EARTH-SNOW: roads are ploughed, lakes freeze (shader3d es_*)
                if(kind==EarthFeatureStream::PavedRoad || kind==EarthFeatureStream::UnpavedRoad)_engine.SetLastEarthSnowKind(1);
                else if(kind==EarthFeatureStream::InlandWater)_engine.SetLastEarthSnowKind(2);
            }
            // the trees near the camera in detail (Tidewater's technique; the batch keeps the far ones)
            if(_earthTreeDetail && !_earthTreeModels)_earthTreeDetail->Draw(camera.Position(),Glob.time.toFloat());
        }
    }
    installTimes.Mark("features");
    if(_earthBuildings && camera.Position().Y()<12000.0f && contentAllowed)
    {
        _earthBuildings->Request(*_earthPatch,camera.Position().X(),camera.Position().Z());
        if(auto mesh=_earthBuildings->TakeReady();mesh && mesh->revision==origin.revision &&
           (EarthBuildingStream::Hold() || mesh->generation==_earthPatch->generation))
        {
            // (EARTH-FACADES makes its meshes on the render thread: the window only for the textures, the first time)
            if(!EarthFacades::Enabled() || !_earthBuildingTexturesTried || !_earthBuildingTexture)
                EngineWgpu::AcquireProducerWindow("Earth cached buildings");
            // The game's own house textures (loaded from the player's install, never shipped): once, and only
            // those that resolve; WGR_EARTH_BUILDING_TEXTURES=0 keeps the plain colours.
            if(!_earthBuildingTexturesTried)
            {
                _earthBuildingTexturesTried=true;
                const char* off=std::getenv("WGR_EARTH_BUILDING_TEXTURES");
                int resolved=0;
                if(!(off && off[0]=='0'))
                    for(size_t m=0;m<EarthBuildingStream::MaterialCount;++m)
                        if(EarthBuildingStream::MaterialTextured[m])
                            {_earthBuildingTextures[m]=GlobLoadTexture(EarthBuildingStream::MaterialTexture[m]);if(_earthBuildingTextures[m].NotNull())++resolved;}
                LOG_INFO(Graphics,"Earth buildings: {} of {} house textures from the game data",resolved,size_t(EarthBuildingStream::MaterialCount));
                uint32_t mask=0;
                for(size_t m=0;m<EarthBuildingStream::MaterialCount;++m)if(_earthBuildingTextures[m].NotNull())mask|=1u<<m;
                _earthBuildings->SetTexturedMaterials(mask);
            }
            if(!_earthBuildingTexture)
                _earthBuildingTexture=wgr_texture_create(WGR_OWNED(_renderer),EarthBuildingStream::PaletteSize,1,WGR_TEXTURE_RGBA8,1,0,
                    &EarthBuildingStream::Palette[0][0],uint32_t(sizeof(EarthBuildingStream::Palette)));
            // Split by material: on the worker already when it knew which textures resolved (EarthBuildingStream::Split),
            // else here (the first mesh, which arrives before the textures are tried).
            uint32_t mask=0;
            for(size_t m=0;m<EarthBuildingStream::MaterialCount;++m)if(_earthBuildingTextures[m].NotNull())mask|=1u<<m;
            if(EarthFacades::Enabled())
            {
                // EARTH-FACADES: by chunks, uploaded over the next frames (EarthFacades::Chunks)
                LOG_INFO(Graphics,"Earth cached buildings: cell [{},{}], {} buildings, {} triangles ({} with facades, {} facade triangles), {} skipped; {}",
                    mesh->cell.latitude,mesh->cell.longitude,mesh->buildings,mesh->indices.size()/3,mesh->facades,mesh->kitIndices.size()/3,
                    mesh->skipped,mesh->error);
                if(!_earthFacades)_earthFacades=std::make_unique<EarthFacades::Chunks>(_engine,_renderer);
                if(!mesh->chunksReady || mesh->partsMask!=mask)_earthFacades->TakeUnsplit(std::move(mesh),mask);
                else _earthFacades->Take(std::move(mesh));
            }
            else {
            if(!mesh->partsReady || mesh->partsMask!=mask)EarthBuildingStream::Split(*mesh,mask);
            const auto& parts=mesh->parts;
            const auto& partIndices=mesh->partIndices;
            for(size_t m=0;m<parts.size();++m)
            {
                WgrMesh replacement=0;
                if(!partIndices[m].empty())replacement=wgr_mesh_create(WGR_OWNED(_renderer),WgrSlice<WgrMeshVertex>(parts[m]),WgrSlice<uint32_t>(partIndices[m]));
                if(_earthBuildingMeshes[m])wgr_mesh_destroy(WGR_OWNED(_renderer),_earthBuildingMeshes[m]);
                _earthBuildingMeshes[m]=replacement;_earthBuildingIndices[m]=replacement?uint32_t(partIndices[m].size()):0;
            }
            _earthBuildingGeneration=mesh->generation;_earthBuildingRevision=mesh->revision;
            LOG_INFO(Graphics,"Earth cached buildings: cell [{},{}], {} buildings, {} triangles, {} skipped, {} estimated heights; {}",
                mesh->cell.latitude,mesh->cell.longitude,mesh->buildings,mesh->indices.size()/3,mesh->skipped,mesh->estimatedHeights,mesh->error);
            }
        }
        if(_earthFacades)
        {
            // EARTH-FACADES: uploads within the budget, the near / far choice, and the draws (the set stays in its
            // origin's frame, so it is drawn through patch rebuilds until the next one replaces it)
            _earthFacades->Update(camera.Position().X(),camera.Position().Z());
            const bool siBuildings=EarthFacades::SiBuildings(); // EARTH-SI-BUILDINGS, read every frame
            const bool shaderFacades=EarthBuildingStream::ShaderFacades(); // WW-FACADES, read every frame
            if(_earthFacades->Revision()==origin.revision)
                _earthFacades->Draw([&](WgrMesh drawMesh,uint32_t count,uint32_t m) {
                    flickerBuildings+=count;
                    if(m>=EarthBuildingStream::FacadeWindows0)
                    {
                        _engine.SubmitEarthHorizon(drawMesh,count,_earthFacades->WindowTexture(m),0);
                        if(siBuildings)_engine.SetLastEarthBuilding();
                        return;
                    }
                    Texture* raw=_earthBuildingTextures[m];
                    const WgrTexture texture=raw?static_cast<TextureWgpu*>(raw)->EnsureUploaded():0;
                    if(texture)_engine.SubmitEarthHorizon(drawMesh,count,texture,0);
                    else _engine.SubmitEarthHorizon(drawMesh,count,_earthBuildingTexture);
                    if(siBuildings)_engine.SetLastEarthBuilding();
                    if(shaderFacades)_engine.SetLastEarthFacades(); // WW-FACADES: the extrusions' walls (the kit's carry none)
                });
        }
        else if(EarthBuildingStream::Hold()?_earthBuildingRevision==origin.revision:_earthBuildingGeneration==_earthPatch->generation)
            for(size_t m=0;m<_earthBuildingMeshes.size();++m)
            {
                Texture* raw=_earthBuildingTextures[m];
                const WgrTexture texture=raw?static_cast<TextureWgpu*>(raw)->EnsureUploaded():0;
                // a texture tiles (sampler 0, repeat); the palette is a strip (sampler 2)
                if(_earthBuildingMeshes[m])flickerBuildings+=_earthBuildingIndices[m];
                if(texture)_engine.SubmitEarthHorizon(_earthBuildingMeshes[m],_earthBuildingIndices[m],texture,0);
                else _engine.SubmitEarthHorizon(_earthBuildingMeshes[m],_earthBuildingIndices[m],_earthBuildingTexture);
                if(_earthBuildingMeshes[m] && EarthFacades::SiBuildings())_engine.SetLastEarthBuilding();
                if(_earthBuildingMeshes[m] && EarthBuildingStream::ShaderFacades())_engine.SetLastEarthFacades(); // WW-FACADES
            }
    }
    installTimes.Mark("buildings");
    if(flickerTrace)
    {
        static const auto t0=std::chrono::steady_clock::now();
        const auto c=camera.Position();
        std::fprintf(stderr,"EARTH_FLICKER t=%.3f cam=%.0f,%.0f,%.0f patch=%llu bld=%llu road=%llu roads2=%llu cars=%zu\n",
            std::chrono::duration<double>(std::chrono::steady_clock::now()-t0).count(),c.X(),c.Y(),c.Z(),
            (unsigned long long)(_earthPatch?_earthPatch->generation:0),(unsigned long long)flickerBuildings,
            (unsigned long long)flickerRoads,(unsigned long long)flickerRoads2,_earthTraffic && EarthTraffic::On()?_earthTraffic->Cars():size_t(0));
    }
    // EARTH-HORIZON-TREES: trees beyond the near patch out towards the horizon (EarthHorizonTrees.hpp)
    if(EarthHorizonTrees::Enabled() && _earthPatch && contentAllowed && camera.Position().Y()<20000.0f)
    {
        if(!_earthHorizonTrees)_earthHorizonTrees=std::make_unique<EarthHorizonTrees>(_engine,_renderer);
        _earthHorizonTrees->Update(*_earthPatch,camera.Position().X(),camera.Position().Y(),camera.Position().Z());
        // (WGR_EARTH_HORIZON_TREES_DRAW=0, read every frame: built but not drawn -- an A/B in one launch by triSetEnv)
        const char* drawTrees=std::getenv("WGR_EARTH_HORIZON_TREES_DRAW");
        if(_earthHorizonTrees->Revision()==origin.revision && !(drawTrees && drawTrees[0]=='0'))
            // each crown's colour is its texel (the imagery under it): nearest, clamped (sampler bits point|clampV|clampU)
            _earthHorizonTrees->Draw([&](WgrMesh treeMesh,uint32_t count,WgrTexture colours){_engine.SubmitEarthHorizon(treeMesh,count,colours,7);});
    }
    installTimes.Mark("horizon trees");
    // FABLEFLIGHT WP2: the near patch's WorldCover classes for the ground materials, once a patch (again a few
    // seconds later while WorldCover's blocks are still arriving)
    if(_earthPatch && (_earthPatch->generation!=_earthClassGeneration ||
                       (_earthClassKnown<0.5 && _earthClassTries<8 && (++_earthClassFrames%120)==0)))
    {
        if(_earthPatch->generation!=_earthClassGeneration)_earthClassTries=0;
        _earthClassGeneration=_earthPatch->generation;
        ++_earthClassTries;
        _earthClassKnown=UploadEarthGroundClasses(*_earthPatch);
    }
    if(_earthPhoto && !EarthStreaming::MoonFrameActive())
    {
        const auto location=EarthStreaming::GetLocation();
        const double tanTop=std::max(0.05,double(camera.Top()));
        const double ppr=720.0/(2.0*tanTop); // pixels per radian of a 720-line view (FableFlight's screen error)
        std::vector<EarthPhoto3D::Draw> photo;
        _earthPhoto->Frame(_renderer,location.latitude,location.longitude,location.revision,camera.Position().X(),
                           camera.Position().Y(),camera.Position().Z(),ppr,photo);
        for(const auto& d:photo)_engine.SubmitEarthHorizon(d.mesh,d.indices,d.texture,2);
    }
    if(_earthWorldgen && worldgenNear && contentAllowed)
    {
        _earthWorldgen->Request(*_earthPatch,camera.Position().X(),camera.Position().Z());
        if(auto snapshot=_earthWorldgen->TakeReady();snapshot && snapshot->revision==origin.revision && snapshot->generation==_earthPatch->generation)
        {
            _engine.ClearEarthWorldgenObjects();_earthWorldgenAttemptedModels.clear();_earthWorldgenFailedModels.clear();
            _earthWorldgenNext=0;_earthWorldgenCreated=0;
            LOG_INFO(Graphics,"Earth Worldgen publication: revision {} generation {} source {} covered {} selected {} modelLimitSkipped {} error {}",
                snapshot->revision,snapshot->generation,snapshot->sourceObjects,snapshot->coveredObjects,snapshot->objects.size(),snapshot->modelLimitSkipped,snapshot->error);
            LOG_INFO(Graphics,"Earth Worldgen upstream final validation: {}; asset presentation only",snapshot->sourceValidation);
            LOG_INFO(Graphics,"Earth Worldgen ground roads: fitted {} coverageSkipped {}; five resident samples, inferred prepared IDs",
                snapshot->groundRoadsFitted,snapshot->groundRoadCoverageSkipped);
            LOG_INFO(Graphics,"Earth Worldgen resident regions: {} IDs [{},{}] sourceBytes {} valueBytes {}; offline prepared index only",
                snapshot->regionIds.size(),snapshot->regionIds.empty()?0:snapshot->regionIds[0],snapshot->regionIds.size()>1?snapshot->regionIds[1]:0,
                snapshot->residentSourceBytes,snapshot->residentValueBytes);
            _earthWorldgenSnapshot=std::move(snapshot);
        }
        size_t attempted=0,newModels=0;
        while(_earthWorldgenSnapshot && _earthWorldgenNext<_earthWorldgenSnapshot->objects.size() && attempted<32)
        {
            const auto& object=_earthWorldgenSnapshot->objects[_earthWorldgenNext];
            if(!_earthWorldgenAttemptedModels.count(object.model))
            {
                if(newModels==2)break;
                ++newModels;_earthWorldgenAttemptedModels.insert(object.model);
            }
            const auto& m=object.matrix;
            Matrix4 matrix(m[0],m[3],m[6],m[9],m[1],m[4],m[7],m[10],m[2],m[5],m[8],m[11]);
            if(!_earthWorldgenFailedModels.count(object.model))
            {
                if(_engine.CreateEarthWorldgenObject(object.id,object.model.c_str(),matrix))++_earthWorldgenCreated;
                else _earthWorldgenFailedModels.insert(object.model);
            }
            ++_earthWorldgenNext;++attempted;
            if(_earthWorldgenNext==_earthWorldgenSnapshot->objects.size())
                LOG_INFO(Graphics,"Earth Worldgen installed assets: revision {} generation {} created {} attempted {} models {}; presentation only",
                    _earthWorldgenSnapshot->revision,_earthWorldgenSnapshot->generation,_earthWorldgenCreated,_earthWorldgenNext,_earthWorldgenAttemptedModels.size());
        }
    }
    installTimes.Mark("worldgen");
    // Water's scene-colour snapshot must include every opaque Earth draw.
    if(auto* water=static_cast<WaterWgpu*>(_engine.GetWaterRenderer()))
        water->DrawEarthWater(scene,_params.world_origin.x,_params.world_origin.y,_params.terrain_grid,_params.hm_width);
}

// PERF-030: the pieces of the WGPU terrain draw, which is the `ground` slot of land:gnd's
// breakdown (LandscapeRender.cpp). POSEIDON_TERRAIN_DRAW_SLOW_MS (default 10 ms, 0 = off).
namespace
{
enum TerrainDrawSlot : size_t
{
    TdUpload, TdPages, TdGrassMetric, TdParams, TdSnow, TdMud, TdCraters, TdSand, TdSelect, TdCoverage, TdSubmit,
    TdFish, TdBirds, TdReef, TdCrabs, TdDebris, TdTrees, TdSlotCount
};
Dev::PhaseSplit<TdSlotCount>& TerrainDrawSplit()
{
    static Dev::PhaseSplit<TdSlotCount> split(
        "terrain draw",
        {"upload", "pages", "grassMetric", "params", "snow", "mud", "craters", "sand", "select", "coverage", "submit",
         "fish", "birds", "reef", "crabs", "debris", "trees"},
        "POSEIDON_TERRAIN_DRAW_SLOW_MS", 10.0);
    return split;
}
struct TerrainDrawFrame
{
    TerrainDrawFrame() { TerrainDrawSplit().Start(); }
    ~TerrainDrawFrame()
    {
        std::string line;
        if (TerrainDrawSplit().EndFrame(line))
            LOG_INFO(Graphics, "{}", line);
    }
};
} // namespace

void TerrainWgpu::DrawTerrain(Scene& scene, int xBeg, int zBeg, int xEnd, int zEnd)
{
    TerrainDrawFrame perfFrame;
    auto& perf = TerrainDrawSplit();
    _drawCoverage = {};
    // GROUND-PBR one-launch before/after: the flag flipped since the last upload -> re-upload the materials
    if (!s_gpLastMaterials.empty() && GroundPbr::SwitchedKindsHidden() != s_gpLastHidden)
    {
        s_gpLastHidden = !s_gpLastHidden;
        std::vector<WgrTerrainMaterial> materials = s_gpLastMaterials;
        if (s_gpLastHidden)
            HideSwitchedGroundPbr(materials);
        _engine.QueueRendererCallback([materials = std::move(materials)](WgrRenderer* r)
                                      { wgr_terrain_set_materials(r, materials.data(), static_cast<uint32_t>(materials.size())); });
        LOG_INFO(Graphics, "Ground PBR: switched kinds {} (WGR_GROUND_PBR_SWITCHED_HIDDEN)", s_gpLastHidden ? "hidden" : "shown");
    }
    if (_renderer == nullptr || GLandscape == nullptr)
    {
        return;
    }
    const Landscape& land = *GLandscape;
    Camera* camera = scene.GetCamera();
    if (_earthStream)
    {
        if (camera)
        {
            DrawEarthTerrain(scene,*camera,land);
            // grass on the near patch where the imagery shows meadow (UploadEarthGrass)
            if (_earthGrass && camera->Position().Y() < 6000.0f)
            {
                _engine.SubmitGrass();
                static float nextLog = 0;
                Engine::GrassStatsOut stats;
                if (Glob.time.toFloat() >= nextLog && _engine.GetGrassStats(stats))
                {
                    nextLog = Glob.time.toFloat() + 30.0f;
                    LOG_INFO(Graphics, "Earth grass placed: near {} mid {} far {} (camera {:.0f}, {:.0f}, {:.0f})",
                             stats.nearInstances, stats.midInstances, stats.farInstances, camera->Position().X(),
                             camera->Position().Y(), camera->Position().Z());
                }
            }
            // Tidewater wildlife in whole-world mode (WildlifeWorld.hpp answers its sea and ground). Not at
            // the moon (EarthMoonFrame.hpp): there the ground away from the frame's anchor lies below 0, which
            // read as sea, and seabirds flew over the lunar surface. They are submitted per frame, so not
            // updating them is not drawing them.
            if (EarthStreaming::MoonFrameActive())
            {
                if (auto* water = static_cast<WaterWgpu*>(_engine.GetWaterRenderer()))
                    water->NoEarthWater();
                return;
            }
            if (!_fish)
                _fish = std::make_unique<FishSchools>(_engine, _renderer);
            _fish->Update(camera->Position(), Glob.time.toFloat());
            if (!_birds)
                _birds = std::make_unique<BirdFlocks>(_engine, _renderer);
            _birds->Update(camera->Position(), Glob.time.toFloat());
            if (!_crabs)
                _crabs = std::make_unique<BeachCritters>(_engine, _renderer);
            _crabs->Update(camera->Position(), Glob.time.toFloat());
        }
        return;
    }
    const bool uploaded = UploadIfNeeded(land);
    RefreshGeographyIfChanged(land); // RFG-101: streamed objects densify the geography
    perf.Lap(TdUpload);
    if (camera != nullptr)
    {
        // RenderSnapshot S4: the residency update -- a WORLD-STATE MUTATION -- no longer
        // runs from inside the terrain draw. World::SimulateAndDraw calls it on the
        // simulation side of the frame, which also stops object streaming from billing
        // its CPU cost to the land:gnd phase.
        UpdateGroundTexturePages(land, *camera, uploaded);
        // The object working set is a memory policy, so its cost has to be readable in the
        // same log as its counts -- otherwise "the world loads more now" is an unpriced claim.
        // Rate-limited to once every 128 terrain draws; the residency rows above are on a
        // similar cadence, so the two interleave without either drowning the other.
        if ((++_residencyMemoryLogTick % 128) == 0)
        {
            WgrMemoryStats memory{};
            if (EngineWgpu::LastMemoryStats(memory))
                LOG_INFO(Graphics,
                         "Wgpu tracked residency: {:.1f} MB tracked of {:.1f} MB budget; object textures={} "
                         "retired geometry={:.1f} MB",
                         memory.tracked_bytes / (1024.0 * 1024.0), memory.budget_bytes / (1024.0 * 1024.0),
                         memory.object_texture_count, memory.geometry_retired_bytes / (1024.0 * 1024.0));
        }
    }
    perf.Lap(TdPages);
    if (_rootIndex < 0)
    {
        return;
    }
    ReportGrassScreenMetric(scene);
    perf.Lap(TdGrassMetric);

    // Refresh the coast wet-band params every frame: the animated sea level + clock (+ the
    // live-tuned coast look) drive the damp intertidal band, keyed on the SAME sea level and
    // swash the water uses so the two register at one moving waterline.
    const Engine::WaterSettings& coast = _engine.WaterLook();
    _params.sea_level = land.GetSeaLevel();
    _params.time = render::frame::GPresentationSnapshot().timeSeconds;
    _params.swash_speed = coast.swashSpeed;
    _params.swash_amp = coast.swashAmp;
    _params.wet_height = coast.wetHeight;
    _params.wet_darken = coast.wetDarken;
    // RFG-065: the native Enfusion ground is a per-frame weight, so the dev panel's
    // checkbox is a live A/B with no re-upload. It reaches the shader as 0 on every
    // world whose materials do not set `enfusion`, so it is inert there by data.
    _params.enfusion_ground = _enfusionGroundEnabled ? 1.0f : 0.0f;
    _params._pad4 = _surfaceGrid; // RFG-PBR: terrain.wgsl surface_grid
    // Alpine snowline (dev weather tab): permanent cover above a height, pushed
    // per frame like the wet band so the slider is live. Off = -1.
    _params.snowline_height =
        GSnow().EffSnowlineEnabled() && GSnow().snowlineRange > 0.0f ? GSnow().EffSnowlineHeight() : -1.0f;
    _params.snowline_range = std::max(GSnow().snowlineRange, 0.0f);
    _params.snowline_depth = std::clamp(GSnow().snowlineDepth, 0.0f, 1.0f);
    // VBS1R-THAW (SnowMelt.hpp): the melt on the deposited snow (zeros without a thaw: the old look)
    {
        const SnowMelt& melt = GSnowMelt();
        const bool deposit = GSnow().enabled && GSnow().Depth() > 0.0f;
        _params.snow_melt = deposit ? std::clamp(melt.MeltLoss(GSnow().Depth()), 0.0f, 3.0f) : 0.0f;
        _params.snow_slush = deposit ? std::clamp(melt.Slush(), 0.0f, 1.0f) : 0.0f;
        _params.snow_meltwater = std::clamp(melt.Meltwater(), 0.0f, 1.0f);
    }
    _params._pad5 = OfpEarthRuleBits(); // OFP-SNOW-EARTH / OFP-GROUND-EARTH (terrain.wgsl ofp_rules)
    const auto& weather = render::frame::GPresentationSnapshot();
    _params._pad2 = UniformWettingDensity(weather.landscapeRainDensity, weather.rainEffectiveDensity,
                                        weather.rainParticleSnowflakes);
    const float solarDrying = SunlightDryingExposure(weather.sunDirection.Y(),
        weather.overcast, weather.nightEffect);
    _params._pad1 = _puddleWetness.Update(weather.timeSeconds, _params._pad2,
        solarDrying, weather.windSpeed / 20.0f);
    // Process-local diagnostic controls: isolate appearance without editing a
    // persistent weather/water profile. The wetness override still obeys ground,
    // slope, shore, roof and snow eligibility in the shader.
    static const float wetnessOverride = EnvFloat("WGR_TERRAIN_PUDDLE_WETNESS", -1.0f);
    static const bool puddlesEnabled = EnvFloat("WGR_TERRAIN_PUDDLES", 1.0f) > 0.5f;
    if (std::isfinite(wetnessOverride) && wetnessOverride >= 0.0f)
        _params._pad1 = std::clamp(wetnessOverride, 0.0f, 1.0f);
    if (!puddlesEnabled) { _params._pad1 = 0.0f; _params._pad2 = 0.0f; }
    // Diagnostic-only telemetry establishes that the installed weather snapshot
    // reaches accumulation. Duplicate/paused draws do not produce new samples.
    static const bool puddleDiagnostic = EnvFloat("WGR_TERRAIN_PUDDLE_FIXTURE", 0.0f) > 0.5f;
    static float lastPuddleDiagnosticTime = -1.0f;
    if (puddleDiagnostic && std::isfinite(weather.timeSeconds) &&
        (lastPuddleDiagnosticTime < 0.0f || weather.timeSeconds < lastPuddleDiagnosticTime ||
         weather.timeSeconds - lastPuddleDiagnosticTime >= 5.0f))
    {
        LOG_INFO(Graphics, "Wgpu terrain puddle weather: time={:.3f} rain={:.3f} accumulated={:.4f} uploaded={:.4f}",
                 weather.timeSeconds, _params._pad2,
                 _puddleWetness.value, _params._pad1);
        lastPuddleDiagnosticTime = weather.timeSeconds;
    }
    // Standing water in mud ruts (terrain.wgsl mud_water_level, one float after the mud views):
    // how full the ruts are, from the mud field's soil wetness. WGR_MUD_RUT_WATER=0 turns it off.
    static const bool rutWaterEnabled = EnvFloat("WGR_MUD_RUT_WATER", 1.0f) > 0.5f;
    // VBS1R-RUTS: dryness rides in the integer part (sixteenths), so the shader draws ruts in dry soil as dust.
    {
        const float water = rutWaterEnabled && GMud().enabled ? std::min(MudRutWaterLevel(GMud().Wetness()), 0.999f) : 0.0f;
        const float dry = GMud().enabled && GMud().dustEnabled ? std::floor(GMud().Dryness() * 16.0f + 0.5f) : 0.0f;
        _engine.QueueMudWater(dry + water);
    }
    _engine.QueueTerrainParams(_params); // REN-THR-013: queued, applied before wgr_render_frame
    perf.Lap(TdParams);
    const auto& snow = GSnow();
    // The GPU window is presentation state. Paused freefly, deposit commands
    // and roof edits must still refresh it without advancing retained snow.
    const double snowWallTime = std::chrono::duration<double>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    // PERF-FIELD-EMPTY-SKIP (2026-10-20). Snow, mud and sand re-took their 512x512 window every
    // 0.1 s (snow) or every 2 m the camera moved (mud, sand) even with nothing in them -- the
    // copies, the shelter mask and the allocations were ~7% of the main thread in Arma 2
    // Chernarus's frames (summer, snowline cover only; Nsight ns-a2). An empty mud/sand window
    // (no chunks) is all zeros wherever it sits: once one is uploaded it is not taken again until
    // the field gains chunks or changes state. An empty snow window still carries the roof
    // shelters of snowline cover, so it follows the camera -- but every 8 m or 1 s, not every
    // 0.1 s (the 64 m window keeps >= 24 m around the camera). WGR_FIELD_EMPTY_SKIP=0 = always.
    static const bool fieldEmptySkip = EnvFloat("WGR_FIELD_EMPTY_SKIP", 1.0f) > 0.5f;
    const bool snowEmptyHeld = fieldEmptySkip && camera && !uploaded && _snowUploadedEmpty && !snow.enabled &&
                               snow.Chunks() == 0 && snow.CoverActive() == _snowWasEnabled &&
                               snowWallTime - _snowUploadWallTime < 1.0 &&
                               std::abs(camera->Position().X() - _snowUploadX) < 8.0f &&
                               std::abs(camera->Position().Z() - _snowUploadZ) < 8.0f;
    if (camera && !snowEmptyHeld && (snow.CoverActive() || _snowWasEnabled || uploaded) &&
        (snow.CoverActive() != _snowWasEnabled || uploaded || _params.time < _snowUploadTime ||
         _params.time - _snowUploadTime >= 0.1f || snowWallTime - _snowUploadWallTime >= 0.1))
    {
        auto snapshot = snow.Snapshot(camera->Position().X(), camera->Position().Z());
        MaskSnowShelters(land, snapshot);
        _engine.QueueSnow(snapshot);
        _snowUploadedEmpty = !snow.enabled && snow.Chunks() == 0;
        _snowUploadX = camera->Position().X();
        _snowUploadZ = camera->Position().Z();
        _snowUploadTime = _params.time;
        _snowUploadWallTime = snowWallTime;
        _snowWasEnabled = snow.CoverActive();
    }
    perf.Lap(TdSnow);

    const auto& mud = GMud();
    if (camera && std::isfinite(camera->Position().X()) && std::isfinite(camera->Position().Z()))
    {
        // Chunk-aligned camera residency changes only the displayed window, never the store.
        // The window sits ahead of the camera (MudWindowCentre) so ruts reach further out.
        const MudViewCentre mudCentre = MudWindowCentre(camera->Position().X(), camera->Position().Z(),
                                                        camera->Direction().X(), camera->Direction().Z());
        const int mx = int(std::floor(mudCentre.x / 2.0f));
        const int mz = int(std::floor(mudCentre.z / 2.0f));
        const bool mudMoved = (mx != _mudWindowX || mz != _mudWindowZ) &&
                              !(fieldEmptySkip && _mudUploadedEmpty && mud.Chunks() == 0);
        if (!_mudUploaded || uploaded || _mudWasEnabled != mud.enabled || _mudRevision != mud.Revision() || mudMoved)
        {
            auto snapshot = mud.Snapshot(mudCentre.x, mudCentre.z);
            if (mud.Chunks() == 0) snapshot[3] = 0.0f;
            _engine.QueueMud(std::move(snapshot));
            _mudUploadedEmpty = mud.Chunks() == 0;
            _mudRevision = mud.Revision(); _mudWindowX = mx; _mudWindowZ = mz; _mudUploaded = true; _mudWasEnabled = mud.enabled;
        }
        // Far view for ruts beyond the 64 m window: 0.5 m cells over 256 m, same
        // centre. Rebuilt at most four times a second (it covers 16x the area).
        const int fx = int(std::floor(mudCentre.x / 8.0f));
        const int fz = int(std::floor(mudCentre.z / 8.0f));
        const double farWall = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const bool farMoved = (fx != _mudFarWindowX || fz != _mudFarWindowZ) &&
                              !(fieldEmptySkip && _mudFarUploadedEmpty && mud.Chunks() == 0);
        const bool farStale = !_mudFarUploaded || uploaded || farMoved || _mudFarRevision != mud.Revision();
        if (farStale && (!_mudFarUploaded || uploaded || farWall - _mudFarUploadWallTime >= 0.25))
        {
            auto farView = mud.SnapshotFar(mudCentre.x, mudCentre.z);
            if (mud.Chunks() == 0) farView[3] = 0.0f;
            _engine.QueueMudFar(std::move(farView));
            _mudFarUploadedEmpty = mud.Chunks() == 0;
            _mudFarRevision = mud.Revision(); _mudFarWindowX = fx; _mudFarWindowZ = fz;
            _mudFarUploadWallTime = farWall; _mudFarUploaded = true;
        }
    }
    perf.Lap(TdMud);
    // BOOM-001: crater views. Near: 128 m ahead-centred like the mud window, moved in 4 m chunk
    // steps; far: 512 m, moved in 16 m steps. Grass gets the 64 craters nearest the camera.
    const auto& craters = GCraters();
    if (camera && std::isfinite(camera->Position().X()) && std::isfinite(camera->Position().Z()))
    {
        const MudViewCentre centre = MudWindowCentre(camera->Position().X(), camera->Position().Z(),
                                                     camera->Direction().X(), camera->Direction().Z());
        const int nx = int(std::floor(centre.x / 4.0f)), nz = int(std::floor(centre.z / 4.0f));
        if (!_craterNearUploaded || uploaded || _craterNearRevision != craters.Revision() ||
            (craters.Chunks() > 0 && (nx != _craterNearX || nz != _craterNearZ)))
        {
            _engine.QueueCraters(craters.Snapshot(centre.x, centre.z, false), false);
            _craterNearRevision = craters.Revision(); _craterNearX = nx; _craterNearZ = nz; _craterNearUploaded = true;
        }
        const int fx = int(std::floor(centre.x / 16.0f)), fz = int(std::floor(centre.z / 16.0f));
        if (!_craterFarUploaded || uploaded || _craterFarRevision != craters.Revision() ||
            (craters.Chunks() > 0 && (fx != _craterFarX || fz != _craterFarZ)))
        {
            _engine.QueueCraters(craters.Snapshot(centre.x, centre.z, true), true);
            _craterFarRevision = craters.Revision(); _craterFarX = fx; _craterFarZ = fz; _craterFarUploaded = true;
        }
        const int gx = int(std::floor(camera->Position().X() / 16.0f)), gz = int(std::floor(camera->Position().Z() / 16.0f));
        if (!_grassCraterUploaded || _grassCraterRevision != craters.Revision() ||
            (craters.Craters() > 64 && (gx != _grassCraterX || gz != _grassCraterZ)))
        {
            _engine.QueueGrassCraters(craters.NearestDiscs(camera->Position().X(), camera->Position().Z(), 64));
            _grassCraterRevision = craters.Revision(); _grassCraterX = gx; _grassCraterZ = gz; _grassCraterUploaded = true;
        }
    }
    // BOOM-004: the 64 sharp snow bullet holes nearest the camera (80 m), re-picked on a new
    // mark or after an 8 m move. Origin snapped to 64 m keeps the packed offsets small.
    if (camera && std::isfinite(camera->Position().X()) && std::isfinite(camera->Position().Z()))
    {
        const auto& snowField = GSnow();
        const float cx = camera->Position().X(), cz = camera->Position().Z();
        const int mx = int(std::floor(cx / 8.0f)), mz = int(std::floor(cz / 8.0f));
        if (!_snowMarksUploaded || uploaded || _snowMarksRevision != snowField.BulletMarksRevision() ||
            (snowField.BulletMarks() > 0 && (mx != _snowMarksX || mz != _snowMarksZ)))
        {
            _engine.QueueSnowMarks(snowField.NearestBulletMarks(cx, cz, std::floor(cx / 64.0f) * 64.0f,
                                                                std::floor(cz / 64.0f) * 64.0f, 64, 80.0f));
            _snowMarksRevision = snowField.BulletMarksRevision(); _snowMarksX = mx; _snowMarksZ = mz;
            _snowMarksUploaded = true;
        }
    }
    // FOOTPRINT-POM: the live boot prints and track segments within 20 m, nearest first, for the parallax
    // march. Every frame while any live (their depth fades with the decal), once more to clear.
    if (camera && std::isfinite(camera->Position().X()) && std::isfinite(camera->Position().Z()) &&
        GroundDents::Compiled())
    {
        const bool on = GroundDents::Enabled();
        // FOOTPRINT-POM-LIFE: with prints living 10 min the set rarely empties, so it is packed again only
        // when a print came or went, the camera moved half a metre, or 1 s passed (the age fade)
        const float px = camera->Position().X(), pz = camera->Position().Z(), now = Glob.time.toFloat();
        const uint64_t rev = GGroundDents().Revision();
        const bool stale = !on || rev != _groundDentsRev || std::abs(px - _groundDentsX) > 0.5f ||
                           std::abs(pz - _groundDentsZ) > 0.5f || !(std::abs(now - _groundDentsT) < 1.0f);
        if (stale && ((on && GGroundDents().Size() > 0) || _groundDentsLast > 0))
        {
            _groundDentsRev = rev;
            _groundDentsX = px;
            _groundDentsZ = pz;
            _groundDentsT = now;
            int packed = 0;
            auto data = on ? GGroundDents().Pack(camera->Position().X(), camera->Position().Z(), Glob.time.toFloat(), &packed)
                           : std::vector<float>(GroundDents::PackedFloats, 0.0f);
            if (packed > 0 || _groundDentsLast > 0)
                _engine.QueueGroundDents(std::move(data));
            _groundDentsLast = packed;
        }
    }
    perf.Lap(TdCraters);
    const auto& sand = GSand();
    if (camera && std::isfinite(camera->Position().X()) && std::isfinite(camera->Position().Z()))
    {
        const int sx = int(std::floor(camera->Position().X() / 2.0f));
        const int sz = int(std::floor(camera->Position().Z() / 2.0f));
        const bool sandMoved = (sx != _sandWindowX || sz != _sandWindowZ) &&
                               !(fieldEmptySkip && _sandUploadedEmpty && sand.Chunks() == 0);
        if (!_sandUploaded || uploaded || _sandWasEnabled != sand.enabled || _sandRevision != sand.Revision() ||
            sandMoved)
        {
            auto snapshot = sand.Snapshot(camera->Position().X(), camera->Position().Z());
            if (sand.Chunks() == 0) snapshot[3] = 0.0f;
            _sandUploadedEmpty = sand.Chunks() == 0;
            static const bool sandUploadTrace=[] {
#ifdef _WIN32
                char* value=nullptr;size_t length=0;
                _dupenv_s(&value,&length,"WGR_SAND_UPLOAD_TRACE");
                const bool enabled=SandUploadTraceRequested(value);std::free(value);return enabled;
#else
                return SandUploadTraceRequested(std::getenv("WGR_SAND_UPLOAD_TRACE"));
#endif
            }();
            if (sandUploadTrace)
            {
                const auto receipt=InspectSandUpload(snapshot);
                const float minX=snapshot[0]+(float(receipt.minimumIndex%SandField::WindowSize)+.5f)*snapshot[2];
                const float minZ=snapshot[1]+(float(receipt.minimumIndex/SandField::WindowSize)+.5f)*snapshot[2];
                LOG_INFO(Graphics,"SAND_UPLOAD_QUEUED revision={} enabled={} chunks={} cameraX={:.5f} cameraZ={:.5f} originX={:.5f} originZ={:.5f} cell={:.5f} limit={:.5f} count={} finite={} negative={} positive={} min={:.8f} max={:.8f} minX={:.5f} minZ={:.5f} hash={:016x}",
                    sand.Revision(),sand.enabled,sand.Chunks(),camera->Position().X(),camera->Position().Z(),
                    snapshot[0],snapshot[1],snapshot[2],snapshot[3],snapshot.size(),receipt.finite,
                    receipt.negative,receipt.positive,receipt.minimum,receipt.maximum,minX,minZ,receipt.hash);
                static const auto sandSnapshotPaths=[] {
#ifdef _WIN32
                    char* fileValue=nullptr;char* rootValue=nullptr;size_t length=0;
                    _dupenv_s(&fileValue,&length,"WGR_SAND_SNAPSHOT_FILE");
                    _dupenv_s(&rootValue,&length,"WGR_SAND_SNAPSHOT_ROOT");
                    const std::array<std::filesystem::path,2> paths{fileValue?fileValue:"",rootValue?rootValue:""};
                    std::free(fileValue);std::free(rootValue);return paths;
#else
                    const char* fileValue=std::getenv("WGR_SAND_SNAPSHOT_FILE");
                    const char* rootValue=std::getenv("WGR_SAND_SNAPSHOT_ROOT");
                    return std::array<std::filesystem::path,2>{fileValue?fileValue:"",rootValue?rootValue:""};
#endif
                }();
                const auto& sandSnapshotFile=sandSnapshotPaths[0];
                if (!sandSnapshotFile.empty())
                {
                    const bool written=DumpSandUpload(snapshot,sandSnapshotFile,sandSnapshotPaths[1]);
                    LOG_INFO(Graphics,"SAND_UPLOAD_SNAPSHOT written={} time={:.5f} revision={} count={} hash={:016x} file={}",
                        written,_params.time,sand.Revision(),snapshot.size(),receipt.hash,sandSnapshotFile.string());
                }
            }
            _engine.QueueSand(std::move(snapshot));
            _sandRevision = sand.Revision(); _sandWindowX = sx; _sandWindowZ = sz;
            _sandUploaded = true; _sandWasEnabled = sand.enabled;
        }
    }
    perf.Lap(TdSand);
    if (camera == nullptr)
    {
        return;
    }
    // Preserve the old fog/view-distance rectangle for the startup A/B and witness.
    // It is not the infinite-far GPU frustum.
    const float landGrid = land.GetLandGrid();
    const int landRange = land.GetLandRange();
    float rx0, rz0, rx1, rz1;
    if (_extended)
    {
        rx0 = std::max(xBeg * landGrid, _treeMin);
        rz0 = std::max(zBeg * landGrid, _treeMin);
        rx1 = std::min(xEnd * landGrid, _treeMax);
        rz1 = std::min(zEnd * landGrid, _treeMax);
    }
    else
    {
        rx0 = std::max(xBeg, 0) * landGrid;
        rz0 = std::max(zBeg, 0) * landGrid;
        rx1 = std::min(xEnd, landRange) * landGrid;
        rz1 = std::min(zEnd, landRange) * landGrid;
    }
    const std::array<float, 4> legacyRect{rx0, rz0, rx1, rz1};
    if (_backgroundCoverage)
    {
        // One selection partitions the existing tree: no duplicate near/far draw.
        // Distance still chooses detail; texture residency/fallback stays unchanged.
        // Water covers this same tree with an infinite-far projection. Clipping
        // opaque ground to the old rectangle exposes sky through its dry-land mask,
        // with a hard edge whenever a whole CDLOD patch disappears.
        rx0 = rz0 = _extended ? _treeMin : std::max(_treeMin, 0.0f);
        rx1 = rz1 = _extended ? _treeMax : std::min(_treeMax, landRange * landGrid);
    }

    auto emitNode = [&](const CdlodSelection& s)
    {
        WgrTerrainNode node{};
        node.origin = {s.originX, s.originZ};
        node.size = s.size;
        node.lod = static_cast<uint32_t>(s.level);
        node.morph_start = s.morphStart;
        node.morph_end = s.morphEnd;
        _selected.push_back(node);
    };

    const Vector3 snowCamera = camera->Position();
    // Effective snow depth at the camera's ground: snowfall deposit or altitude
    // snowline cover, so the close-up relief also refines on permanent snowfields.
    const float snowEffDepth = std::max(snow.Depth(), snow.AltitudeDepthAt(snowCamera.X(), snowCamera.Z()));
    const bool refineSnow = snow.CoverActive() && snow.detailedGeometry && snowEffDepth > 0.002f &&
        std::abs(snowCamera.Y() - land.SurfaceY(snowCamera.X(), snowCamera.Z())) < 15.0f;
    const bool refineMud = mud.enabled && mud.Chunks() > 0 &&
        std::abs(snowCamera.Y() - land.SurfaceY(snowCamera.X(), snowCamera.Z())) < 15.0f;
    const bool refineSand = sand.enabled && sand.Chunks() > 0 &&
        std::abs(snowCamera.Y() - land.SurfaceY(snowCamera.X(), snowCamera.Z())) < 15.0f;
    // Same centre as the uploaded mud window, so the fine mesh stays inside it.
    const MudViewCentre mudRefineCentre = MudWindowCentre(snowCamera.X(), snowCamera.Z(),
                                                          camera->Direction().X(), camera->Direction().Z());
    std::array<CdlodContactFocus,2> reliefFocus{};
    size_t reliefFocusCount=0;
    if (refineSnow || refineMud || refineSand)
        reliefFocus[reliefFocusCount++]={snowCamera.X(),snowCamera.Z(),8.0f};
    // Main-thread Landscape::Draw: CameraOn is the actual controlled/spectated
    // soldier, not the offset external render camera. Keep the view's existing
    // focus and add only a near on-foot target with local stored contact relief.
    // Freefly/cutscene effects keep CameraOn on the player: exclude those.
    if (GWorld && !GWorld->GetCameraEffect() &&
        (GWorld->GetCameraType()==CamExternal || GWorld->GetCameraType()==CamGroup))
    {
        const Man* target=dyn_cast<Man>(GWorld->CameraOn());
        const bool onFoot=target && !target->IsDead() &&
            (!target->Brain() || !target->Brain()->GetVehicleIn());
        if (onFoot)
        {
            const Vector3 pos=target->Position();
            const bool finiteTarget=std::isfinite(pos.X()) && std::isfinite(pos.Y()) && std::isfinite(pos.Z()) &&
                std::abs(pos.X())<=1000000.0f && std::abs(pos.Y())<=1000000.0f && std::abs(pos.Z())<=1000000.0f;
            const float ground=finiteTarget ? land.SurfaceY(pos.X(),pos.Z()) : 0.0f;
            // First apply cheap range/height guards. Persistent stored relief
            // is the current local-contact proof, including pause/dry-down;
            // no new producer timestamp, synthetic stamp or field mutation.
            if (finiteTarget && CdlodContactFocusEligible(snowCamera.X(),snowCamera.Y(),snowCamera.Z(),
                    pos.X(),pos.Y(),pos.Z(),ground,true,true,true))
            {
                bool localRelief=false;
                for (int z=-4;z<=4 && !localRelief;++z)
                    for (int x=-4;x<=4 && !localRelief;++x)
                    {
                        const float fx=pos.X()+x*0.25f, fz=pos.Z()+z*0.25f;
                        localRelief=(mud.enabled && mud.Chunks()>0 && std::abs(mud.HeightOffsetAt(fx,fz))>0.001f) ||
                            (sand.enabled && sand.Chunks()>0 && sand.HeightOffsetAt(fx,fz)<-0.001f) ||
                            (snow.CoverActive() && snow.detailedGeometry && snow.BaseDepthAt(fx,fz)>0.002f &&
                                snow.DeficitAt(int(std::floor(fx/SnowField::CellSize)),
                                               int(std::floor(fz/SnowField::CellSize)))>0.001f);
                    }
                if (localRelief)
                    reliefFocus[reliefFocusCount++]={pos.X(),pos.Z(),8.0f};
            }
        }
    }
    auto emit = [&](const CdlodSelection& s)
    {
        // Mud ruts also get a wider, slightly coarser fine mesh so they stay visible
        // beyond the 8 m contact window (RefineCdlodContactWide).
        if (refineMud)
            RefineCdlodContactWide(s,reliefFocus,reliefFocusCount,mudRefineCentre.x,mudRefineCentre.z,
                                   CdlodWideReliefMaxRadius,emitNode);
        else if (reliefFocusCount>0)
            RefineCdlodContactUnion(s,reliefFocus,reliefFocusCount,emitNode);
        else
            emitNode(s);
    };

    // BOOM-001: the terrain mesh is only as fine as the heightmap (6.25 m on the stock islands), so
    // a crater a few metres across falls between its vertices -- its depth reached the physics and
    // the lighting but not the drawn ground. Patches over a crater near the camera are split
    // (children tile the parent exactly, as RefineCdlodSnow) down to 8 m (0.25 m vertices, the
    // CraterField cell) close by, coarser with distance. The crater's offset is zero at its
    // edge, so a refined patch meets its unrefined neighbour on the same heightmap plane.
    const std::vector<float> craterDiscs = GCraters().Chunks() > 0
        ? GCraters().NearestDiscs(snowCamera.X(), snowCamera.Z(), 64) : std::vector<float>{0.0f, 0, 0, 0};
    const int craterCount = int(craterDiscs[0]);
    std::function<void(const CdlodSelection&)> craterRefine = [&](const CdlodSelection& s)
    {
        bool hit = false;
        float nearest = 1e30f;
        for (int i = 0; i < craterCount; ++i)
        {
            const float cx = craterDiscs[4 + i * 4], cz = craterDiscs[5 + i * 4];
            const float r = craterDiscs[6 + i * 4] * 1.5f; // soil radius -> the whole bowl, lip and heap
            const float dx = std::max({s.originX - cx, 0.0f, cx - (s.originX + s.size)});
            const float dz = std::max({s.originZ - cz, 0.0f, cz - (s.originZ + s.size)});
            if (dx * dx + dz * dz < r * r)
            {
                hit = true;
                nearest = std::min(nearest, std::hypot(cx - snowCamera.X(), cz - snowCamera.Z()));
            }
        }
        // (owner: "higher poly crater") 4 m patches = 0.125 m vertices close by
        const float target = nearest < 60.0f ? 4.0f : nearest < 140.0f ? 8.0f : nearest < 280.0f ? 16.0f
                           : nearest < 450.0f ? 32.0f : 1e9f;
        if (!hit || s.size <= target)
        {
            emit(s);
            return;
        }
        for (int child = 0; child < 4; ++child)
        {
            auto patch = s;
            patch.size *= 0.5f;
            patch.originX += (child & 1) * patch.size;
            patch.originZ += (child >> 1) * patch.size;
            patch.morphStart = 1.0e10f; // finer than the LOD ladder: never snap back to its lattice
            patch.morphEnd = 2.0e10f;
            craterRefine(patch);
        }
    };

    _selected.clear();
    // Off-map terrain draws in full, seabed included — NOT just above-water land. The
    // water is transparent, so the seabed shows through it; pruning below-sea off-map
    // would leave a visible seam at the map edge where in-map water sits over seabed
    // but off-map water sits over the empty sky background. (Once the water look plan
    // makes deep water opaque, an occlusion prune of fully-submerged off-map terrain
    // can come back as a pure optimization — keep the terrain extent >= the water
    // extent so seabed always underlies the ocean.)
    SelectVisibleCdlod(
        _tree, _rootIndex, _numLevels, _ranges, _morphRegion, *camera, rx0, rz0, rx1, rz1,
        [](const CdlodNode&) { return true; }, craterRefine,
        (GCraters().Chunks() > 0 ? CraterField::MaxDepth : 0.0f) + (snow.CoverActive() ? snowEffDepth : 0.0f) + (mud.enabled && mud.Chunks() > 0 ? MudField::MaxDepth : 0.0f)
            + (sand.enabled && sand.Chunks() > 0 ? SandField::MaxDepth : 0.0f),
        _backgroundCoverage);
    perf.Lap(TdSelect);

    _drawCoverage.frame = GEngine ? static_cast<uint64_t>(GEngine->GetFrameCounter()) : 0;
    _drawCoverage.heightRevision = _uploadedHeightRevision;
    _drawCoverage.terrainRange = _uploadedRange;
    _drawCoverage.terrainGrid = land.GetTerrainGrid();
    _drawCoverage.ready = _uploaded == &land && _uploadedHeightRevision == land.HeightRevision() &&
        _rootIndex >= 0 && !_selected.empty();
    _drawCoverage.background = _backgroundCoverage;
    _drawCoverage.pagedMaterials = _pagedGroundMaterials;
    _drawCoverage.patches = static_cast<uint32_t>(_selected.size());
    const auto& cameraPos = camera->Position();
    _drawCoverage.camera = {cameraPos.X(), cameraPos.Y(), cameraPos.Z()};
    _drawCoverage.cameraFar = camera->Far();
    _drawCoverage.legacyRect = legacyRect;
    _drawCoverage.treeBounds = {_treeMin, _treeMax};
    for (const auto& patch : _selected)
    {
        ++_drawCoverage.levels[std::min<size_t>(patch.lod, _drawCoverage.levels.size() - 1)];
        CdlodNode node{};
        node.originX = patch.origin.x; node.originZ = patch.origin.y; node.size = patch.size;
        if (!CdlodIntersectsRect(node, legacyRect[0], legacyRect[1], legacyRect[2], legacyRect[3]))
            ++_drawCoverage.outsideLegacyRect;
        const float dx = std::max(std::abs(node.originX - cameraPos.X()),
            std::abs(node.originX + node.size - cameraPos.X()));
        const float dz = std::max(std::abs(node.originZ - cameraPos.Z()),
            std::abs(node.originZ + node.size - cameraPos.Z()));
        _drawCoverage.farthestPatch = std::max(_drawCoverage.farthestPatch, std::sqrt(dx * dx + dz * dz));
    }
    perf.Lap(TdCoverage);

    _engine.SubmitTerrain(_selected);
    // The procedural path must remain available on maps that use the modern GPU
    // terrain path (which can skip the legacy alpha overlay callback entirely).
    // SubmitGrass is frame-deduplicated by EngineWgpu; SetGrassParams below is an
    // additional legacy signal, not the only activation path.
    _engine.SubmitGrass();
    perf.Lap(TdSubmit);
    // Tidewater wildlife, stage 1: fish in the seas around the camera (WGR_FISH=0 turns them off).
    if (camera)
    {
        if (!_fish)
            _fish = std::make_unique<FishSchools>(_engine, _renderer);
        _fish->Update(camera->Position(), Glob.time.toFloat());
        perf.Lap(TdFish);
        if (!_birds)
            _birds = std::make_unique<BirdFlocks>(_engine, _renderer);
        _birds->Update(camera->Position(), Glob.time.toFloat());
        perf.Lap(TdBirds);
        if (!_reef)
            _reef = std::make_unique<ReefLife>(_engine, _renderer);
        _reef->Update(camera->Position(), Glob.time.toFloat());
        perf.Lap(TdReef);
        if (!_crabs)
            _crabs = std::make_unique<BeachCritters>(_engine, _renderer);
        _crabs->Update(camera->Position(), Glob.time.toFloat());
        perf.Lap(TdCrabs);
        if (!_debris)
            _debris = std::make_unique<BeachDebris>(_engine, _renderer);
        _debris->Update(camera->Position());
        perf.Lap(TdDebris);
        // the owner's ez-tree test (Map editor tab), inert while it is off
        if (!_ezTrees)
            _ezTrees = std::make_unique<ProceduralTrees>(_engine, _renderer);
        _ezTrees->Update(camera->Position());
        perf.Lap(TdTrees);
    }
}

} // namespace Poseidon
