// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// EARTH-CITIES (WGR_EARTH_CITIES=1, default off): procedural towns on the Whole World ground, after SmartImposter
// PR 12's city plan (MIT; THIRD_PARTY_NOTICES.md 1.11). The plan itself is the renderer's (rust earth_city/plan.rs,
// and the ground shader's copy); this is its geography: ESA WorldCover round the camera (EarthLandCover, 10 m),
// sampled on a worker into the town mask the renderer takes (wgr_earth_city_mask) -- built-up here, the built-up
// share over ~600 m and ~3 km, land or water -- so streets and lots go only where the land cover says a town is,
// and the real coast, rivers, parks and fields shape it. Re-made when the camera has moved a quarter of the window,
// and again while WorldCover blocks are still arriving.
#include "include/wgpu_renderer.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace Poseidon
{
class EarthCities
{
  public:
    static bool Enabled(); // WGR_EARTH_CITIES=1
    explicit EarthCities(WgrRenderer* renderer);
    ~EarthCities();
    EarthCities(const EarthCities&) = delete;
    EarthCities& operator=(const EarthCities&) = delete;
    // Main thread, every frame the Earth ground is drawn: the camera's place (degrees).
    void Update(double latitude, double longitude);

    // the mask's geometry (zoom-19 tiles): its side in texels and a texel; defaults 1024 and 1/4 (a texel ~19 m at
    // the equator, ~12 m at 50 degrees; the window 12-20 km), WGR_EARTH_CITIES_TEXELS / WGR_EARTH_CITIES_TEXEL19
    struct Mask
    {
        double origin19[2] = {0, 0}, centre19[2] = {0, 0}, texel19 = 0.25;
        int n = 0;
        std::vector<uint8_t> rgba;
        double unknown = 1.0;               // the share of texels WorldCover has not given yet
        double peekMs = 0, blurMs = 0, ms = 0; // WorldCover lookups, the shares, the whole build
    };
    // Build the mask round a zoom-19 point (any thread; exposed for tests).
    static Mask Build(double centre19X, double centre19Y, int n, double texel19);

  private:
    void Run();

    WgrRenderer* _renderer;
    std::thread _worker;
    std::mutex _mutex;
    std::condition_variable _wake;
    bool _stop = false, _busy = false;
    double _job[2] = {0, 0};
    std::optional<Mask> _ready;
    // main thread
    bool _have = false;
    double _centre19[2] = {0, 0}, _unknown = 1.0;
    int _n = 1024;
    double _texel19 = 0.25;
    std::chrono::steady_clock::time_point _retryAt{}, _statsAt{};
    int _tries = 0;
    // the mask last handed over, sent again when the look switches change (triSetEnv WGR_EARTH_CITIES_STREETS /
    // _DEBUG: an A/B in one launch, same camera, same streaming)
    std::optional<Mask> _last;
    std::string _look;
};
} // namespace Poseidon
