// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// EARTH-COAST (on by default since 2026-11-21; WGR_EARTH_COAST=0 turns it off): a coarse global ocean mask, so
// the sea's colour from altitude is the renderer's and not the imagery's. Esri and EOX (and their zoom levels)
// disagree about the colour of the open sea, and above the Tidewater sea's ceiling (40 km) that showed as rings
// round the camera.
//
// The data is NOAA's ETOPO 2022 (60" surface elevation, public domain), read at every fifth sample -- a 5' grid,
// 4320 x 2160 cell centres -- through NCEI's OPeNDAP server, once, into <POSEIDON_EARTH_CACHE>/ocean (~37 MB).
// After SmartImposter (github.com/SamG-Coder/SmartImposter, MIT), which keeps the whole ETOPO grid on the GPU for
// per-pixel coastlines far away; ours is 5' and an RGBA8 texture of 36 MB:
//   R, G  elevation + 32768 (metres, big end first)
//   B     signed distance to the coast in cells, 128 + 4 x cells (clamped to +-32 cells; + land, - ocean)
//   A     255 where the cell is ocean: below sea level AND connected to the deep sea (a flood fill from cells under
//         500 m of water), so Death Valley or the Qattara depression are not painted as sea
// Row 0 is the north (89.958 N), column 0 the west (179.958 W).
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Poseidon
{
class EarthOcean
{
  public:
    static constexpr int Width = 4320, Height = 2160;
    static constexpr int Range = 32;  // cells of signed distance the texture carries
    static constexpr int Scale = 4;   // its steps a cell
    static constexpr const char* FileName = "etopo2022_60s_surface_stride5.dods";

    // On unless WGR_EARTH_COAST=0, read on every call; POSEIDON_EARTH_COAST=0/1 overrides it (triSetEnv A/B in one
    // launch).
    static bool Switch();
    // The process-wide instance over POSEIDON_EARTH_CACHE (null without one). Loading starts on the first call, on
    // its own thread; until Ready() every query answers "unknown".
    static EarthOcean* Get();
    // The instance if Get() has made it and it is Ready(), else null: never starts anything (the ground's bake).
    static const EarthOcean* Peek();

    explicit EarthOcean(std::filesystem::path cache);
    ~EarthOcean();
    EarthOcean(const EarthOcean&) = delete;
    EarthOcean& operator=(const EarthOcean&) = delete;

    bool Ready() const { return _ready.load(); }
    bool Failed() const { return _failed.load(); }
    // Any thread, once Ready(). The cell's flood-filled ocean flag (nearest cell), its signed coast distance in cells
    // (bilinear), its elevation in metres (bilinear).
    bool Ocean(double latitude, double longitude) const;
    float CoastCells(double latitude, double longitude) const;
    float Elevation(double latitude, double longitude) const;
    // The GPU texture's bytes (Width x Height RGBA8), once Ready().
    const std::vector<uint8_t>& Texture() const { return _texture; }

    // The parts, for tests: the grid from an OPeNDAP binary response (DAP2 .dods: the text DDS, "Data:\n", then XDR
    // arrays -- two big-endian counts, then the values), the flood fill and the distance transform.
    static bool ParseDods(const std::vector<uint8_t>& bytes, size_t expected, std::vector<float>& values);
    // Ocean cells of a width x height grid (row 0 north, the columns wrap round the world): below zero and
    // 4-connected to a cell below `seed` metres.
    static std::vector<uint8_t> FloodOcean(const std::vector<float>& elevation, int width, int height, float seed = -500.0f);
    // Signed distance (cells; + outside the mask, - inside, the zero line half way between cells) of a mask, exact
    // Euclidean on the grid (Felzenszwalb & Huttenlocher), the columns wrapping when `wrap`.
    static std::vector<float> SignedDistance(const std::vector<uint8_t>& mask, int width, int height, bool wrap);

  private:
    void Load();
    bool Build(const std::vector<float>& elevation);

    std::filesystem::path _dir;
    std::thread _thread;
    std::atomic<bool> _ready{false}, _failed{false}, _stop{false};
    std::vector<int16_t> _elevation;
    std::vector<uint8_t> _ocean;
    std::vector<int8_t> _coast; // cells, clamped to +-127
    std::vector<uint8_t> _texture;
};
} // namespace Poseidon
