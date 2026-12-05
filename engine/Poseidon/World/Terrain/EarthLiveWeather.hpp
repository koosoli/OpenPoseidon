// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
#pragma once
// Whole World, off by default (POSEIDON_EARTH_LIVE_WEATHER=1, the Whole World menu's "Live weather" row, or the
// dev panel's Weather tab at runtime): the
// weather where the player is. The nearest METAR (aviationweather.gov, public domain) within 60 km gives
// cloud layers, visibility, wind, gusts, rain and thunderstorms; away from any airport Open-Meteo's model
// (CC-BY 4.0, free non-commercial tier) stands in. Looked up every 10 minutes or after 30 km on a worker
// thread; World eases into each report with SetWeather(overcast, fog, time) and SetRain(density, time), so
// scripts and multiplayer see ordinary weather changes. A mission that sets the weather itself afterwards
// wins: live weather stands down for the session (World::WeatherSerial).
//
// The request URLs, the METAR field handling (cover words, statute-mile visibility, CB/TCU/TS) and the
// Open-Meteo field list are ported from FableFlight's livewx.rs; the mapping onto OFP's overcast / fog /
// rain sliders is ours.
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

struct cJSON;

namespace Poseidon
{
class EarthLiveWeather
{
  public:
    static constexpr double RefreshSeconds = 600.0, MoveKilometres = 30.0, StationKilometres = 60.0;
    // the transition World is given for each new report (seconds)
    static constexpr float EaseSeconds = 60.0f;

    struct Report
    {
        float overcast = 0;  // OFP overcast 0..1 (sky cover; rain needs > 0.67)
        float fog = 0;       // OFP fog 0..1 from the visibility
        float rain = 0;      // rain density 0..1
        // WINTER-SNOW: how much of `rain` falls as snow, 0..1, from the reported weather (SN, RA, sleet) or
        // the temperature; < 0 = the report does not say (the date decides, PrecipitationPhase.hpp).
        float snowShare = -1;
        float windSpeed = 0; // m/s, 10 m mean
        std::optional<float> windFromDegrees; // none: variable
        float gustSpeed = 0; // m/s, 0 when none reported
        float visibilityKm = -1; // < 0: unlimited / not reported
        std::string station;     // "EDDV" or "Open-Meteo"
        std::string raw;         // the METAR itself
    };

    static bool Enabled(); // POSEIDON_EARTH_LIVE_WEATHER=1 at start, then SetEnabled
    // Runtime switch (dev panel). Turning it off leaves the last eased weather standing; turning it on asks
    // for a report at once.
    static void SetEnabled(bool on);

    // Pure: aviationweather.gov's JSON for one METAR, and Open-Meteo's /v1/forecast answer.
    static std::optional<Report> FromMetar(const cJSON* metar);
    static std::optional<Report> FromOpenMeteo(const cJSON* answer);
    // "6+", "1/2", "1 1/2" statute miles
    static std::optional<double> StatuteMiles(const std::string& text);
    // OFP fog for a visibility in km (unlimited: 0)
    static float FogFor(double visibilityKm, bool foggyWeather);
    static double DistanceKm(double lat0, double lon0, double lat1, double lon1);

    static EarthLiveWeather& Instance();
    ~EarthLiveWeather();
    // Each frame from World: where the weather is wanted. Returns a report that arrived since the last call.
    std::optional<Report> Poll(double latitude, double longitude);

  private:
    EarthLiveWeather() = default;
    void Run();
    std::mutex _mutex;
    std::condition_variable _wake;
    std::thread _worker;
    bool _stop = false, _started = false, _haveWant = false;
    double _wantLat = 0, _wantLon = 0;
    std::optional<Report> _ready;
};
} // namespace Poseidon
