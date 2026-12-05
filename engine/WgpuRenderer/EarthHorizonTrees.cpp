// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
// EARTH-HORIZON-TREES: SmartImposter main's tree tiles (src/globe/forest.rs: TREE_LEVEL / TREE_LEVEL_MIN, NEAR, SPLIT,
// `tiles_near`, `grow_tile`'s same-candidates-per-level thinning; rt.glsl `thinLevels`' smooth thinning) on the web
// mercator quadtree, drawn as low crowns in the Earth batch path. See EarthHorizonTrees.hpp.
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "EarthHorizonTrees.hpp"
#include "EarthCoordinates.hpp"
#include "EarthLandCover.hpp"
#include "EarthSiRefresh.hpp"
#include "EarthTreeMesh.hpp"
#include "EngineWgpu.hpp"

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace Poseidon
{
namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr double Circumference = 40075016.68557849;

double TileLatitude(int z, double y) { return std::atan(std::sinh(Pi * (1.0 - 2.0 * y / double(1 << z)))) * 180.0 / Pi; }
double TileLongitude(int z, double x) { return x / double(1 << z) * 360.0 - 180.0; }
uint64_t Hash(uint64_t a) { return EarthTrees::Mix(a); }
double Unit(uint64_t h) { return double(h >> 11) / 9007199254740992.0; }
} // namespace

bool EarthHorizonTrees::Enabled()
{
    static const bool on = [] {
        const char* v = std::getenv("WGR_EARTH_HORIZON_TREES");
        return v && std::strcmp(v, "1") == 0;
    }();
    return on;
}

EarthHorizonTrees::EarthHorizonTrees(EngineWgpu& engine, WgrRenderer* renderer) : _engine(engine), _renderer(renderer)
{
    _worker = std::thread([this] { Run(); });
    LOG_INFO(Graphics, "Earth horizon trees: on (WGR_EARTH_HORIZON_TREES=1), tiles z{}..z{}, {} m of every candidate, to {} km",
             FineZoom, CoarseZoom, NearMetres, RangeMetres / 1000.0);
}

EarthHorizonTrees::~EarthHorizonTrees()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _stopping = true; // (aborts an imagery fetch under way)
    _wake.notify_all();
    if (_worker.joinable())
        _worker.join();
    Clear();
    // (the render thread is stopped by now: what it made is freed directly, what it never made needs nothing)
    if (_renderer)
        for (auto& q : _orphans)
            if (q->done && q->mesh)
                wgr_mesh_destroy(WGR_OWNED(_renderer), q->mesh);
    _orphans.clear();
    if (_renderer)
        for (auto& q : _orphanColours)
            if (q->done && q->texture)
                wgr_texture_destroy(WGR_OWNED(_renderer), q->texture);
    _orphanColours.clear();
}

void EarthHorizonTrees::DestroyLive()
{
    for (auto& [mesh, count] : _live)
        if (mesh)
            wgr_mesh_destroy(WGR_OWNED(_renderer), mesh);
    _live.clear();
    if (_liveColours)
        wgr_texture_destroy(WGR_OWNED(_renderer), _liveColours);
    _liveColours = 0;
}

void EarthHorizonTrees::Clear()
{
    if (!_renderer)
        return;
    DestroyLive(); // (Clear runs inside the producer window: relocation, shutdown)
    _orphans.insert(_orphans.end(), _queued.begin(), _queued.end());
    _queued.clear();
    if (_queuedColours)
        _orphanColours.push_back(std::move(_queuedColours));
    _pending.reset();
    _cursor = 0;
    _asked = false;
    std::lock_guard lock(_mutex);
    _built.reset();
}

void EarthHorizonTrees::Run()
{
    for (;;)
    {
        Job job;
        {
            std::unique_lock lock(_mutex);
            _wake.wait(lock, [&] { return _stop || _jobWaiting; });
            if (_stop)
                return;
            job = _job;
            _jobWaiting = false;
            _working = true;
        }
        // the imagery the crowns take their colour from (the pyramid's provider and disk cache)
        if (!_imagery)
            if (const char* cache = std::getenv("POSEIDON_EARTH_CACHE"); cache && *cache)
            {
                const auto root = std::filesystem::u8path(cache);
                _imagery = std::make_unique<EarthImageryTiles>(root, EarthProviders::Load(root).Imagery(), "horizon trees");
            }
        FetchSignals signals;
        signals.stop = [this] { return _stopping.load(); };
        auto set = Build(job, _imagery && _imagery->Enabled() ? _imagery.get() : nullptr, signals);
        std::lock_guard lock(_mutex);
        _built = std::move(set);
        _working = false;
    }
}

std::array<uint8_t, 4> EarthHorizonTrees::CrownColour(const EarthImageryTiles::Mosaic* imagery, double latitude, double longitude)
{
    if (imagery && imagery->width > 2 && imagery->height > 2)
    {
        const double fx = (longitude - imagery->west) / (imagery->east - imagery->west) * imagery->width;
        const double fy = (imagery->north - latitude) / (imagery->north - imagery->south) * imagery->height;
        const int cx = int(std::floor(fx)), cy = int(std::floor(fy));
        double sum[3] = {0, 0, 0};
        int n = 0;
        for (int y = cy - 1; y <= cy + 1; ++y)
            for (int x = cx - 1; x <= cx + 1; ++x)
            {
                if (x < 0 || y < 0 || x >= imagery->width || y >= imagery->height)
                    continue;
                const uint8_t* p = &imagery->pixels[(size_t(y) * imagery->width + x) * 4];
                if (p[3] < 128)
                    continue;
                for (int k = 0; k < 3; ++k)
                    sum[k] += p[k];
                ++n;
            }
        if (n > 0)
        {
            // the crown's shadowed sides: a little under the photographed canopy, which already holds its shadows
            constexpr double Shade = 0.85;
            double c[3] = {sum[0] / n * Shade, sum[1] / n * Shade, sum[2] / n * Shade};
            // EARTH-MATERIAL-GROUND (the SmartImposter audit's gap 7): a canopy's colour, whatever the photograph's
            // season or cast -- its lightness kept to a forest's (sRGB 34..70) and its hue to a green's (each channel
            // within a band of the lightness), so the Harz's winter and deadwood tiles no longer make white or teal crowns
            const double l = std::max(0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2], 1.0);
            // (round 2: darker and less yellow -- the first clamp, 34..70 with red up to the lightness, drew olive crowns
            // brighter than the ground's canopy colour; SmartImposter's crowns are lit, their albedo is a dark green)
            const double target = std::clamp(l * 0.8, 26.0, 46.0);
            const double lo[3] = {0.68, 1.06, 0.42}, hi[3] = {0.86, 1.18, 0.70};
            double h[3], hl = 0;
            for (int k = 0; k < 3; ++k)
                h[k] = std::clamp(c[k] / l, lo[k], hi[k]);
            hl = 0.2126 * h[0] + 0.7152 * h[1] + 0.0722 * h[2];
            return {uint8_t(std::clamp(std::lround(h[0] / hl * target), 0L, 255L)),
                    uint8_t(std::clamp(std::lround(h[1] / hl * target), 0L, 255L)),
                    uint8_t(std::clamp(std::lround(h[2] / hl * target), 0L, 255L)), 255};
        }
    }
    return {38, 52, 30, 255}; // no imagery there: a dark forest green
}

std::unique_ptr<EarthHorizonTrees::Set> EarthHorizonTrees::Build(const Job& job, EarthImageryTiles* imagery,
                                                                 const FetchSignals& signals)
{
    const auto t0 = std::chrono::steady_clock::now();
    auto set = std::make_unique<Set>();
    set->revision = job.ground.revision;
    set->cameraX = job.cameraX;
    set->cameraY = job.cameraY;
    set->cameraZ = job.cameraZ;
    const auto& g = job.ground;
    const double lat0 = g.latitude, lon0 = g.longitude;
    Earth::Coordinate cam;
    try
    {
        cam = Earth::FromLocal(lat0, lon0, job.cameraX, job.cameraZ);
    }
    catch (...)
    {
        return set;
    }
    float groundY = 0;
    if (!EarthBuildingStream::GroundY(g, job.cameraX, job.cameraZ, groundY))
        groundY = 0;
    const double eye = std::max(2.0, double(job.cameraY) - groundY);
    // how far: the horizon for the eye's height plus a 1000 m ridge above it (forest.rs tree_range), within RangeMetres
    const double range = std::min(RangeMetres, std::sqrt(2 * Earth::Radius * eye + eye * eye) + std::sqrt(2 * Earth::Radius * 1000.0));

    // the tiles (forest.rs tiles_near, on web mercator): from CoarseZoom down, a tile splits while it is within NearMetres
    // or nearer than Split of its edges, to FineZoom
    struct Tile
    {
        int z, x, y;
    };
    std::vector<Tile> tiles;
    const auto local = [&](double lat, double lon) { return Earth::ToLocal(lat0, lon0, lat, lon); };
    const std::function<void(int, int, int)> visit = [&](int z, int x, int y) {
        const double n = double(1 << z);
        if (y < 0 || y >= int(n))
            return;
        const double latC = TileLatitude(z, y + .5), lonC = TileLongitude(z, x + .5);
        const auto c = local(latC, lonC);
        if (!c.visible)
            return;
        const double edge = Circumference * std::cos(latC * Pi / 180.0) / n;
        const double d = std::max(0.0, std::hypot(c.x - job.cameraX, c.z - job.cameraZ) - edge * .71);
        if (d > range)
            return;
        if (z < FineZoom && (d < NearMetres || d < Split * edge))
        {
            for (int k = 0; k < 4; ++k)
                visit(z + 1, x * 2 + (k & 1), y * 2 + (k >> 1));
            return;
        }
        tiles.push_back({z, x, y});
    };
    {
        const double n = double(1 << CoarseZoom);
        const double degLat = range / 111320.0, degLon = range / (111320.0 * std::max(.05, std::cos(cam.latitude * Pi / 180.0)));
        const auto tileX = [&](double lon) { return int(std::floor((lon + 180.0) / 360.0 * n)); };
        const auto tileY = [&](double lat) {
            const double p = std::clamp(lat, -85.05, 85.05) * Pi / 180.0;
            return int(std::floor((1.0 - std::asinh(std::tan(p)) / Pi) * .5 * n));
        };
        const int x0 = tileX(cam.longitude - degLon), x1 = tileX(cam.longitude + degLon);
        const int y0 = tileY(cam.latitude + degLat), y1 = tileY(cam.latitude - degLat);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                visit(CoarseZoom, ((x % int(n)) + int(n)) % int(n), y);
    }
    std::sort(tiles.begin(), tiles.end(), [&](const Tile& a, const Tile& b) { return a.z > b.z; }); // nearest (finest) first
    set->tiles = tiles.size();

    // the imagery under the whole set, once (disk cache, then the provider)
    EarthImageryTiles::Mosaic mosaic;
    bool haveMosaic = false;
    if (imagery && !tiles.empty())
    {
        const auto ti = std::chrono::steady_clock::now();
        const double degLat = range / 111320.0, degLon = range / (111320.0 * std::max(.05, std::cos(cam.latitude * Pi / 180.0)));
        haveMosaic = imagery->Build(cam.latitude - degLat, cam.longitude - degLon, cam.latitude + degLat, cam.longitude + degLon,
                                    ColourMetres, 2048, 96, mosaic, signals, true);
        set->imageryTiles = mosaic.tiles;
        set->imageryFailures = mosaic.failures;
        set->imageryMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - ti).count();
    }
    set->colours.assign(size_t(ColourWidth) * ColourHeight * 4, 0);

    // SI-REFRESH switches, read per set (so one launch can A/B them with triSetEnv)
    const auto on = [](const char* name) {
        const char* v = std::getenv(name);
        return !(v && v[0] == '0');
    };
    const bool sized = on("WGR_EARTH_HORIZON_SIZE"), grain = on("WGR_EARTH_HORIZON_GRAIN");
    // the crowns, in meshes of TreesPerMesh
    std::vector<WgrMeshVertex>* verts = nullptr;
    std::vector<uint32_t>* idx = nullptr;
    size_t inMesh = TreesPerMesh;
    const auto addTree = [&](double x, double y, double z, uint64_t h, double latitude, double longitude) {
        if (inMesh >= TreesPerMesh)
        {
            set->vertices.emplace_back();
            set->indices.emplace_back();
            verts = &set->vertices.back();
            idx = &set->indices.back();
            inMesh = 0;
        }
        ++inMesh;
        // SI-REFRESH (SmartImposter forest.rs): the stand's age and the tree's own share, a tenth of build, one in twenty
        // overtopping. WGR_EARTH_HORIZON_SIZE=0 keeps the old uniform 11..22 m crowns, for the A/B.
        double height = 11.0 + 11.0 * Unit(Hash(h + 1));
        if (sized)
        {
            const auto m = local(latitude, longitude);
            height = 16.5 * EarthSiRefresh::TreeScale(EarthSiRefresh::Stand(m.x, m.z), Unit(Hash(h + 5)), Unit(Hash(h + 6)),
                                                      Unit(Hash(h + 7)));
        }
        const bool conifer = Unit(Hash(h + 2)) < .45;
        const double r = height * (conifer ? .2 : .32) * (.85 + .3 * Unit(Hash(h + 3)));
        const double ring = height * (conifer ? .35 : .55);
        const double a = 2 * Pi * Unit(Hash(h + 4));
        const uint32_t base = uint32_t(verts->size());
        // its colour texel
        const auto colour = CrownColour(haveMosaic ? &mosaic : nullptr, latitude, longitude);
        std::memcpy(&set->colours[set->trees * 4], colour.data(), 4);
        const WgrVec2 texel = {(float(set->trees % ColourWidth) + .5f) / float(ColourWidth),
                               (float(set->trees / ColourWidth) + .5f) / float(ColourHeight)};
        const auto vertex = [&](double px, double py, double pz, double nx, double ny, double nz) {
            WgrMeshVertex v{};
            // bent towards the sky (a crown's averaged normal, SmartImposter's impostor lighting)
            const double bx = nx * .5, by = ny * .5 + .8, bz = nz * .5, l = std::sqrt(bx * bx + by * by + bz * bz);
            v.pos = {float(px), float(py), float(pz)};
            v.normal = {float(bx / l), float(by / l), float(bz / l)};
            v.uv = texel;
            v.uv1 = v.uv;
            verts->push_back(v);
        };
        vertex(x, y + height * .15, z, 0, -1, 0); // 0 bottom
        vertex(x, y + height, z, 0, 1, 0);        // 1 top
        for (int k = 0; k < 4; ++k)               // 2..5 the ring
        {
            const double ca = std::cos(a + k * Pi / 2), sa = std::sin(a + k * Pi / 2);
            vertex(x + ca * r, y + ring, z + sa * r, ca, 0, sa);
        }
        // eight faces, each wound so its outside is cross(p1 - p0, p2 - p0) (the depth prepass culls back faces)
        for (int k = 0; k < 4; ++k)
        {
            const uint32_t p = base + 2 + uint32_t(k), q = base + 2 + uint32_t((k + 1) % 4);
            for (const uint32_t apex : {base + 1, base})
            {
                const auto& A = (*verts)[apex].pos;
                const auto& P = (*verts)[p].pos;
                const auto& Q = (*verts)[q].pos;
                const double ux = P.x - A.x, uy = P.y - A.y, uz = P.z - A.z, vx = Q.x - A.x, vy = Q.y - A.y, vz = Q.z - A.z;
                const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
                const double ox = (A.x + P.x + Q.x) / 3 - x, oy = (A.y + P.y + Q.y) / 3 - (y + ring), oz = (A.z + P.z + Q.z) / 3 - z;
                if (cx * ox + cy * oy + cz * oz >= 0)
                    idx->insert(idx->end(), {apex, p, q});
                else
                    idx->insert(idx->end(), {apex, q, p});
            }
        }
        ++set->trees;
    };

    EarthLandCover* cover = EarthLandCover::Get();
    std::vector<std::pair<double, double>> points;
    std::vector<EarthLandCover::Class> classes;
    double coverMs = 0;
    for (const Tile& t : tiles)
    {
        if (set->trees >= MaxTrees)
            break;
        // the same candidates on every level (forest.rs grow_tile: a tile k levels coarser keeps 1 / 4^k of the trees)
        const int k = FineZoom - t.z;
        const double tileDensity = std::pow(.25, k);
        const uint64_t key = Hash((uint64_t(t.z) << 56) ^ (uint64_t(uint32_t(t.x)) << 28) ^ uint64_t(uint32_t(t.y)));
        points.clear();
        std::vector<uint64_t> seeds;
        for (int j = 0; j < Candidates; ++j)
            for (int i = 0; i < Candidates; ++i)
            {
                const uint64_t h = Hash(key ^ uint64_t(j * Candidates + i) * 0x9E3779B97F4A7C15ull);
                const double fx = (i + Unit(Hash(h + 11))) / Candidates, fy = (j + Unit(Hash(h + 12))) / Candidates;
                points.emplace_back(TileLatitude(t.z, t.y + fy), TileLongitude(t.z, t.x + fx));
                seeds.push_back(h);
            }
        set->candidates += points.size();
        const auto tc = std::chrono::steady_clock::now();
        // SI-REFRESH (forest.rs: a coarser tile's candidates read cover of that grain): a candidate stands for the
        // ground between it and its neighbours, so a coarse tile reads the overview whose pixel is about that spacing
        // (level 0 = the 10 m map, each level halves it), not the 10 m pixel under one point. WGR_EARTH_HORIZON_GRAIN=0 off.
        const double spacing = Circumference * std::cos(TileLatitude(t.z, t.y + .5) * Pi / 180.0) / double(1 << t.z) / Candidates;
        const int level = std::clamp(int(std::floor(std::log2(std::max(spacing, 1.0) / 10.0))), 0, 6);
        if (cover && grain && level > 0)
        {
            classes.assign(points.size(), EarthLandCover::Unknown);
            std::vector<EarthLandCover::Class> one;
            for (size_t c = 0; c < points.size(); ++c)
            {
                cover->PeekGrid({points[c].first}, {points[c].second}, level, one);
                if (!one.empty())
                    classes[c] = one[0];
            }
        }
        else if (cover)
            cover->PeekMany(points, classes);
        else
            classes.assign(points.size(), EarthLandCover::Unknown);
        coverMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - tc).count();
        for (size_t c = 0; c < points.size(); ++c)
        {
            if (classes[c] == EarthLandCover::Unknown)
            {
                ++set->unknown;
                continue;
            }
            if (classes[c] != EarthLandCover::Trees && classes[c] != EarthLandCover::Mangroves)
                continue;
            const auto p = local(points[c].first, points[c].second);
            if (!p.visible)
                continue;
            // the near patch has its own trees (TerrainWgpu::EarthCanopyTrees)
            if (p.x >= job.x0 && p.x < job.x1 && p.z >= job.z0 && p.z < job.z1)
                continue;
            // thinning on with distance inside the tile (rt.glsl thinLevels): the density its distance asks for, on
            // the same curve the tile levels step along, so neighbouring tiles of two levels meet at one density
            const double d = std::hypot(p.x - job.cameraX, p.z - job.cameraZ);
            const double want = std::min(1.0, (NearMetres / std::max(d, 1.0)) * (NearMetres / std::max(d, 1.0)));
            if (Unit(Hash(seeds[c] + 21)) >= std::min(1.0, want / tileDensity))
                continue;
            float y;
            if (!EarthBuildingStream::GroundY(g, p.x, p.z, y))
                continue;
            addTree(p.x, y - .3, p.z, seeds[c], points[c].first, points[c].second);
            if (set->trees >= MaxTrees)
                break;
        }
    }
    set->coverMs = coverMs;
    set->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    return set;
}

void EarthHorizonTrees::Update(const EarthTerrainStream::Patch& patch, float cameraX, float cameraY, float cameraZ)
{
    const auto now = std::chrono::steady_clock::now();
    // a finished build: upload it
    {
        std::lock_guard lock(_mutex);
        if (_built && _built->revision == patch.originRevision)
        {
            _orphans.insert(_orphans.end(), _queued.begin(), _queued.end());
            _queued.clear();
            if (_queuedColours)
                _orphanColours.push_back(std::move(_queuedColours));
            _pending = std::move(_built);
            _cursor = 0;
            _uploadFrames = 0;
            _uploadMaxMs = _uploadMs = 0;
            _uploadStart = now;
            _retry = _pending->candidates && double(_pending->unknown) > .02 * double(_pending->candidates);
            _retryAt = now + std::chrono::seconds(5);
            LOG_INFO(Graphics,
                     "Earth horizon trees: {} tiles, {} trees of {} candidates ({} not known yet) in {:.1f} ms (land cover {:.1f}, "
                     "imagery {:.1f}: {} tiles, {} missing)",
                     _pending->tiles, _pending->trees, _pending->candidates, _pending->unknown, _pending->ms, _pending->coverMs,
                     _pending->imageryMs, _pending->imageryTiles, _pending->imageryFailures);
        }
        else
            _built.reset();
    }
    // replaced sets' meshes, once the render thread has made them
    {
        std::vector<WgrMesh> free;
        std::erase_if(_orphans, [&](const std::shared_ptr<EarthQueued::Mesh>& q) {
            if (!q->done)
                return false;
            if (q->mesh)
                free.push_back(q->mesh);
            return true;
        });
        EarthQueued::Destroy(_engine, std::move(free));
        std::vector<WgrTexture> freeTextures;
        std::erase_if(_orphanColours, [&](const std::shared_ptr<EarthQueued::Texture>& q) {
            if (!q->done)
                return false;
            if (q->texture)
                freeTextures.push_back(q->texture);
            return true;
        });
        EarthQueued::DestroyTextures(_engine, std::move(freeTextures));
    }
    if (_pending)
    {
        // a few meshes queued for the render thread a frame (made at its drain, no wait here); the set replaces the
        // live one once every mesh is made
        const auto t0 = std::chrono::steady_clock::now();
        if (_cursor == 0 && !_queuedColours)
            _queuedColours = EarthQueued::CreateTexture(_engine, ColourWidth, ColourHeight, std::move(_pending->colours));
        for (size_t n = 0; n < MeshesPerFrame && _cursor < _pending->vertices.size(); ++n, ++_cursor)
            if (!_pending->indices[_cursor].empty())
                _queued.push_back(EarthQueued::Create(_engine, std::move(_pending->vertices[_cursor]), std::move(_pending->indices[_cursor])));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        ++_uploadFrames;
        _uploadMs += ms;
        _uploadMaxMs = std::max(_uploadMaxMs, ms);
        if (_cursor >= _pending->vertices.size() && _queuedColours && _queuedColours->done &&
            std::all_of(_queued.begin(), _queued.end(), [](const auto& q) { return q->done.load(); }))
        {
            if (_liveColours)
                EarthQueued::DestroyTextures(_engine, {_liveColours});
            _liveColours = _queuedColours->texture;
            _queuedColours.reset();
            std::vector<WgrMesh> old;
            for (auto& [mesh, count] : _live)
                if (mesh)
                    old.push_back(mesh);
            EarthQueued::Destroy(_engine, std::move(old));
            _live.clear();
            for (auto& q : _queued)
                if (q->mesh)
                    _live.push_back({q->mesh, q->count});
            _queued.clear();
            _liveRevision = _pending->revision;
            LOG_INFO(Graphics,
                     "Earth horizon trees: {} meshes made on the render thread over {} frames (main thread max {:.2f} ms a frame, "
                     "{:.1f} ms in all)",
                     _live.size(), _uploadFrames, _uploadMaxMs, _uploadMs);
            _pending.reset();
        }
    }
    // a new set when the camera has moved enough, the origin changed, or land cover was still arriving
    const float centreY = patch.heights.size() == 257 * 257 && std::isfinite(patch.heights[128 * 257 + 128])
                              ? patch.heights[128 * 257 + 128]
                              : 0.0f;
    const float eye = std::max(2.0f, cameraY - centreY);
    const float moveLimit = std::max(250.0f, eye * .2f);
    const bool moved = !_asked || std::hypot(cameraX - _askedX, cameraZ - _askedZ) > moveLimit ||
                       std::abs(cameraY - _askedY) > std::max(60.0f, eye * .3f) || patch.originRevision != _askedRevision;
    const bool retry = _retry && now >= _retryAt;
    bool busy;
    {
        std::lock_guard lock(_mutex);
        busy = _working || _jobWaiting;
    }
    if ((moved || retry) && !busy && !_pending && patch.heights.size() == 257 * 257)
    {
        Job job;
        job.ground = {patch.x, patch.z, patch.gridMetres, patch.originLatitude, patch.originLongitude, patch.originRevision,
                      patch.generation, patch.heights};
        const float half = Earth::NearHalfWindow(patch.gridMetres);
        job.ground.centreX = patch.x + half;
        job.ground.centreZ = patch.z + half;
        job.ground.horizonRadius = patch.horizonRadius;
        job.ground.horizonHeights = patch.horizonHeights;
        job.ground.horizonValid = patch.horizonValid;
        job.x0 = patch.x;
        job.z0 = patch.z;
        job.x1 = patch.x + 2 * half;
        job.z1 = patch.z + 2 * half;
        job.cameraX = cameraX;
        job.cameraY = cameraY;
        job.cameraZ = cameraZ;
        _askedX = cameraX;
        _askedY = cameraY;
        _askedZ = cameraZ;
        _askedRevision = patch.originRevision;
        _asked = true;
        _retry = false;
        std::lock_guard lock(_mutex);
        _job = std::move(job);
        _jobWaiting = true;
        _wake.notify_one();
    }
}

void EarthHorizonTrees::Draw(const std::function<void(WgrMesh, uint32_t, WgrTexture)>& submit) const
{
    if (!_liveColours)
        return;
    for (const auto& [mesh, count] : _live)
        submit(mesh, count, _liveColours);
}
} // namespace Poseidon
