// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/snow.rs, shaders/snow.glsl); see THIRD_PARTY_NOTICES.md
#pragma once
// EARTH-SNOW (WGR_EARTH_SNOW, read on every call): where snow lies on the Whole World, from a climate -- the place's
// latitude, longitude and height and the time of year -- not from the mission. The ground shader has the same numbers
// (shader3d.wgsl es_climate_temp / es_snow_cover, KEEP THE TWO IN STEP) and lays the snow per pixel; here the CPU asks
// for the objects' snowline, the near trees (snow-laden conifers, bare broadleaves) and whether a winter mission's
// uniform deposit may stand.
//
// The zonal mean (27 C on the equator, falling to the poles as sin^2.2 of the latitude), a season that deepens with
// latitude (half as deep in the south, which is ocean), 5.6 K colder per kilometre up in the tropics and 6.5 K outside
// them, and the places far from their latitude's mean: Europe in the Gulf Stream's warmth, the mild Pacific coast of
// North America, the cold winters inside North America and Siberia, and the high plateaus.
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Poseidon::EarthClimateSnow
{
// On by default since PERF-EARTH-SNOW (2026-11-30: the weather cover maps it switches on are reused, the ground's snow
// noise lost its integer divisions); WGR_EARTH_SNOW=0 turns it off.
inline bool Enabled()
{
    const char* v = std::getenv("WGR_EARTH_SNOW");
    return !(v && v[0] == '0');
}

namespace Detail
{
inline float Smooth(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
inline float Blob(float lat, float lon, float clat, float clon, float rlat, float rlon)
{
    float dl = lon - clon;
    dl -= 360.0f * std::floor(dl / 360.0f + 0.5f);
    const float a = (lat - clat) / rlat, b = dl / rlon;
    return std::exp(-(a * a + b * b));
}
} // namespace Detail

// The time of year: 1 in the middle of the northern winter (20 January: the cold lags the sun by a month), -1 in
// the middle of its summer. `yearFraction`: 0 = 1 January (Glob.clock.GetTimeInYear()).
inline float WinterNorth(double yearFraction)
{
    const double day = yearFraction * 365.2425;
    return float(std::cos((day - 19.0) / 365.2425 * 6.283185307179586));
}

// K per metre up
inline float Lapse(double latitude)
{
    const float sl = std::fabs(std::sin(float(latitude) * 0.017453292f));
    return 0.0056f + 0.0009f * Detail::Smooth(0.2f, 0.6f, sl);
}
struct Temperature
{
    float now = 0;     // C, the mean air temperature at this time of year
    float warmest = 0; // C, in the warmest month
};
// Mean air temperature now and in the warmest month at a place (degrees, metres above the sea).
inline Temperature At(double latitude, double longitude, float elevation, float winterN)
{
    using Detail::Blob;
    const float lat = float(latitude), lon = float(longitude);
    const float sl = std::fabs(std::sin(lat * 0.017453292f));
    const float hemi = std::clamp(lat / 8.0f, -1.0f, 1.0f);
    const float winter = winterN * hemi;
    const float depth = (2.0f + 14.0f * std::pow(sl, 1.2f)) * (0.55f + 0.45f * (hemi * 0.5f + 0.5f));
    const float ann = 27.0f - 40.0f * std::pow(sl, 2.2f) + 7.0f * Blob(lat, lon, 55.0f, 5.0f, 16.0f, 35.0f) +
                      12.0f * Blob(lat, lon, 33.0f, 88.0f, 7.0f, 16.0f) + 8.0f * Blob(lat, lon, 40.0f, -110.0f, 9.0f, 9.0f) +
                      9.0f * Blob(lat, lon, -19.0f, -67.5f, 8.0f, 5.0f);
    const float dev = 9.0f * Blob(lat, lon, 54.0f, -2.0f, 12.0f, 16.0f) + 16.0f * Blob(lat, lon, 50.0f, -127.0f, 12.0f, 8.0f) -
                      8.0f * Blob(lat, lon, 50.0f, -98.0f, 14.0f, 26.0f) - 10.0f * Blob(lat, lon, 62.0f, 110.0f, 14.0f, 40.0f);
    const float lapse = Lapse(latitude) * std::max(elevation, 0.0f);
    return {ann - depth * winter + dev * std::max(winter, 0.0f) - lapse, ann + depth - lapse};
}
// How much of the ground lies under snow (0..1): where it is freezing now (the season's snow) and where even the
// warmest month cannot melt the winter's (the snow that stays).
inline float Cover(Temperature t)
{
    return std::max(Detail::Smooth(1.5f, -2.5f, t.now), Detail::Smooth(5.5f, 2.0f, t.warmest));
}
inline float Cover(double latitude, double longitude, float elevation, float winterN)
{
    return Cover(At(latitude, longitude, elevation, winterN));
}

// The objects' snowline at a place (EARTH-SNOW drives the engine's altitude snowline with it): the height where the
// cover starts and the metres over which it becomes whole. Below sea level start = 0 with a 1 m ramp (all of it).
struct Line
{
    float start = 0, range = 1;
};
inline Line SnowLine(double latitude, double longitude, float winterN)
{
    const Temperature sea = At(latitude, longitude, 0.0f, winterN);
    const float lapse = Lapse(latitude);
    // the season's snow: from now = 1.5 C (none) to -2.5 C (whole); the lasting snow: warmest 5.5 C to 2 C
    float start = (sea.now - 1.5f) / lapse, full = (sea.now + 2.5f) / lapse;
    const float startW = (sea.warmest - 5.5f) / lapse, fullW = (sea.warmest - 2.0f) / lapse;
    if (startW < start)
        start = startW, full = fullW;
    if (full <= 0.0f)
        return {0.0f, 1.0f};
    if (start < 0.0f)
        return {0.0f, full};
    return {start, std::max(full - start, 1.0f)};
}
} // namespace Poseidon::EarthClimateSnow
