// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
#pragma once
// FABLEFLIGHT WP3: Google Photorealistic 3D Tiles in the Whole World, stage 1 (stream, decode, draw over our
// world; no blending, no collision). Opt-in and keyed by the PLAYER: WGR_EARTH_PHOTO3D=1 and the player's own
// Google Map Tiles API key (POSEIDON_EARTH_PHOTO3D_KEY, or `photo3d_key = ...` in providers.cfg). No key: the
// feature is inactive and makes no request at all. The key is never logged, nor any URL that carries it.
// Nothing is cached on disk (Google's terms allow caching only within the responses' Cache-Control; memory
// only is the simple side of that). While any tile is drawn the on-screen credit line (EarthCredits.hpp)
// carries "Google" and the drawn tiles' copyright strings, as the Map Tiles API policy requires.
//
// Ported from FableFlight's tiles3d.rs / gmaps.rs (MIT): the tileset parsing with session passing
// (session_of, resolve, parse_node), the GLB decode (accessors, node matrices, glTF y-up to ECEF z-up), the
// WGS84 conversions, the oriented-box distance, screen-space-error refinement with REPLACE (children shown only
// when all are ready). Written in C++ against libcurl, cJSON and stb_image (already in the build) rather than
// vendoring the Rust with three new crates, and drawn through the ordinary Earth object path
// (EngineWgpu::SubmitEarthHorizon), so TAA/DLSS, fog and the G-buffer take the mesh as they take buildings.
// Vertices: ECEF -> WGS84 latitude, longitude, height -> our sphere's local frame (EarthFrame.hpp), on the
// worker, re-projected when the free-flight origin rebases.
#include "wgpu_renderer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <limits>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
class EarthPhoto3D
{
  public:
    // ---- pure parts (unit-tested: tests/unit/engine/WgpuRenderer/test_earth_photo3d.cpp)
    static bool Wanted();                                            // WGR_EARTH_PHOTO3D=1
    static std::string Key(const std::filesystem::path& cache);      // env, else providers.cfg photo3d_key
    static std::string SessionOf(const std::string& url);
    static std::string Resolve(const std::string& base, const std::string& uri, const std::string& session);
    static std::string WithKey(const std::string& path, const std::string& key);
    static void GeodeticToEcef(double latDeg, double lonDeg, double h, double out[3]);
    static void EcefToGeodetic(const double p[3], double& latDeg, double& lonDeg, double& h);
    struct Box
    {
        double c[3]{}, h[9]{}; // centre and three half-axis vectors (ECEF metres)
        double Distance(const double p[3]) const; // 0 inside
    };
    struct ParsedNode
    {
        Box box;
        double error = 0;
        std::string content; // resolved path and query on tile.googleapis.com; empty for a group
        bool json = false;   // the content is a subtree (tileset JSON), else a GLB
        std::vector<ParsedNode> children;
    };
    static bool ParseTileset(const std::string& json, const std::string& url, ParsedNode& root);
    struct Part
    {
        std::vector<double> ecef;  // xyz per vertex
        std::vector<float> uv;
        std::vector<uint32_t> indices;
        int width = 0, height = 0; // the base colour image (RGBA8), 1x1 grey when none
        std::vector<uint8_t> rgba;
    };
    struct Decoded
    {
        std::vector<Part> parts;
        std::string copyright; // glTF asset.copyright: the data providers to credit
    };
    static bool DecodeGlb(const uint8_t* data, size_t size, Decoded& out, std::string& error);
    // WP5 (FableFlight relight.rs `delight`): lift the photographed shadows out of an RGBA8 sRGB image in place,
    // per channel by the tile's own lit / shadow ratio; alpha becomes how lit each texel was (255 sun, 0 shadow).
    // Returns the share of texels at least half in shadow. WGR_EARTH_PHOTO3D_RELIGHT=1 applies it to the tiles.
    static float Delight(std::vector<uint8_t>& rgba, float lift[3] = nullptr);
    static bool RelightWanted();
    // WP4 datum (FableFlight tiles3d.rs update_datum): the vertical offset between the mesh and our ground, from
    // samples of (our ground height - mesh height): the densest metre of the upper half (the mesh's roofs and trees
    // stand above the ground; its streets lie on it). NaN with too few samples.
    static double Datum(std::vector<float> samples);
    // A part's vertices in our local frame for an origin: ECEF -> geodetic -> our sphere (EarthFrame.hpp).
    static void ToLocal(const Part& part, double originLat, double originLon, std::vector<WgrMeshVertex>& out);

    // ---- runtime
    struct Stats
    {
        uint64_t requests = 0, bytes = 0, tilesets = 0, failures = 0, resident = 0, drawn = 0, gpuBytes = 0;
    };
    EarthPhoto3D(std::string key, int detail = 1); // detail 0 low, 1 medium (default), 2 high
    ~EarthPhoto3D();
    struct Draw
    {
        WgrMesh mesh;
        uint32_t indices;
        WgrTexture texture;
    };
    // Each frame on the main thread: the origin, the camera in the local frame, the vertical pixels per radian.
    // Creates and frees GPU resources; returns the meshes to draw this frame.
    void Frame(WgrRenderer* renderer, double originLat, double originLon, uint64_t revision, double camX, double camY,
               double camZ, double pixelsPerRadian, std::vector<Draw>& out);
    Stats GetStats() const;
    void ReleaseAll(WgrRenderer* renderer); // every GPU resource, before the renderer or the world goes
    bool Disabled() const { return _disabled; }

  private:
    struct Job;
    struct Node;
    void Worker();
    void Release(WgrRenderer* renderer, Node& n);
    void Visit(WgrRenderer* renderer, uint32_t index, const double cam[3], double ppr, std::vector<uint32_t>& draw, int depth);
    bool Ready(const Node& n) const;
    void Request(uint32_t index);
    uint32_t Attach(const ParsedNode& parsed, uint32_t parent);

    std::string _key;
    double _ssePixels = 24, _zone = 6000;
    size_t _budget = 400u << 20, _fetches = 5;
    std::vector<std::unique_ptr<Node>> _nodes;
    std::vector<std::thread> _workers;
    mutable std::mutex _mutex;
    std::condition_variable _wake;
    std::deque<std::unique_ptr<Job>> _jobs, _done;
    bool _stop = false;
    std::atomic<bool> _disabled{false};
    size_t _inFlight = 0;
    uint64_t _frame = 0, _revision = 0;
    double _originLat = 0, _originLon = 0;
    Stats _stats;
    std::vector<float> _datumSamples;
    double _datum = std::numeric_limits<double>::quiet_NaN(), _datumLat = 0, _datumLon = 0;
    std::chrono::steady_clock::time_point _lastLog{};
};
} // namespace Poseidon
