// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// WINTER-SNOW (owner, 2026-11-17: "if a mission says rain during the winter months, it will not rain but
// snow"; winter = December to February). Which share of the precipitation the weather produces falls as
// snow. The precipitation AMOUNT stays Landscape::GetRainDensity() -- `rain`, setRain, the network and
// live weather keep meaning "how much comes down" -- and only its phase changes:
//
//   liquid  = rain * (1 - snowShare)  wets cloth, ground, puddles, splashes, plays the rain sound
//   snow    = rain * snowShare        falls as flakes and accumulates in SnowField (GSnow)
//
// The share comes from the date (OFP/CWA islands: the central-European year at the world's latitude):
//   1 December - end of February   snow (meteorological winter, the owner's definition)
//   16 - 30 November, 1 - 15 March sleet: a smooth rain/snow mix at sea level
// Higher ground runs colder (~0.65 K per 100 m), so the snow season widens by ~4 days per 100 m above
// sea level (camera height): a hill at 600 m sees wet snow from late October to late March. The southern
// hemisphere runs half a year apart, and within 30 degrees of the equator there is no snow at all
// (the same rule as SeasonFoliage::IsSnowMonth). Live weather (Earth) knows better: a METAR "SN" or a
// temperature replaces the date's guess (EarthLiveWeather::Report::snowShare).
//
// OP_WINTER_SNOW=1 turns it on (default off until the owner has seen the A/B). The date can be forced from
// the dev panel (Weather > Winter snow) or with OP_SEASON_DAY=<day 0..364 | jan..dec>, which is the
// same preview day the Grove seasonal trees read, so one override moves both.
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>

namespace Poseidon::PrecipitationPhase
{
inline bool EnvEnabled()
{
    // Default ON since 2026-11-18 (owner: "regen wird schnee im winter bitte default"); OP_WINTER_SNOW=0 = rain all year.
    const char* v = std::getenv("OP_WINTER_SNOW");
    return !(v != nullptr && v[0] == '0');
}

// Runtime switch (dev panel), initialised from OP_WINTER_SNOW.
inline std::atomic<bool>& EnabledRef()
{
    static std::atomic<bool> on{EnvEnabled()};
    return on;
}
inline bool Enabled() { return EnabledRef().load(std::memory_order_relaxed); }

// Day-of-year breakpoints (0 = 1 January, non-leap) at sea level, northern hemisphere.
inline constexpr float SleetStart = 319.0f; // 16 November: first wet flakes in the rain
inline constexpr float WinterStart = 334.0f; // 1 December: all snow
inline constexpr float WinterEnd = 59.0f;   // 1 March: still all snow
inline constexpr float SleetEnd = 74.0f;    // 16 March: all rain again
// The snow season widens by this many days at each end per 100 m above sea level.
inline constexpr float DaysPer100m = 4.0f;

inline float Smooth01(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Days from the middle of winter (15 January = day 14.5), -182.5 .. 182.5.
inline float DaysFromMidwinter(float day)
{
    float d = std::fmod(day - 14.5f, 365.0f);
    if (d < -182.5f)
        d += 365.0f;
    if (d > 182.5f)
        d -= 365.0f;
    return d;
}

// Snow share of the precipitation (0 = rain, 1 = snow) on `day` (0 = 1 January) at geographic latitude
// `latitudeDeg` (+ north) and `altitudeM` above sea level.
inline float SnowShare(float day, float latitudeDeg, float altitudeM)
{
    if (!std::isfinite(day) || !std::isfinite(latitudeDeg) || std::fabs(latitudeDeg) < 30.0f)
        return 0.0f;
    if (latitudeDeg < 0.0f)
        day += 182.5f;
    const float widen = DaysPer100m * std::clamp(std::isfinite(altitudeM) ? altitudeM : 0.0f, 0.0f, 3000.0f) / 100.0f;
    // Symmetric around mid-winter: before it the autumn edge, after it the spring edge.
    const float d = DaysFromMidwinter(day);
    const float full = d < 0.0f ? (14.5f + 365.0f - WinterStart) : (WinterEnd - 14.5f);
    const float none = d < 0.0f ? (14.5f + 365.0f - SleetStart) : (SleetEnd - 14.5f);
    const float a = std::fabs(d) - widen;
    if (a <= full)
        return 1.0f;
    if (a >= none)
        return 0.0f;
    return 1.0f - Smooth01((a - full) / (none - full));
}

// Calendar month 1..12 of `day` (0 = 1 January, non-leap, wrapped).
inline int MonthOfDay(float day)
{
    static const int start[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    float d = std::isfinite(day) ? std::fmod(day, 365.0f) : 0.0f;
    if (d < 0.0f)
        d += 365.0f;
    int m = 11;
    while (m > 0 && d < static_cast<float>(start[m]))
        --m;
    return m + 1;
}

// A live report's phase from its temperature: snow at or below +0.5 C, rain from +3 C, sleet between.
inline float SnowShareFromTemperature(float celsius)
{
    if (!std::isfinite(celsius))
        return -1.0f;
    return 1.0f - Smooth01((celsius - 0.5f) / 2.5f);
}

// The current share, written once per simulation step by World (SimulateCloudlets) and read by every
// consumer of liquid rain. 0 while the feature is off.
inline std::atomic<float>& CurrentShareRef()
{
    static std::atomic<float> share{0.0f};
    return share;
}
inline float CurrentSnowShare() { return Enabled() ? CurrentShareRef().load(std::memory_order_relaxed) : 0.0f; }

// Live weather's own phase (< 0: none, the date decides).
inline std::atomic<float>& LiveShareRef()
{
    static std::atomic<float> share{-1.0f};
    return share;
}

inline float Bounded(float rain) { return std::isfinite(rain) ? std::clamp(rain, 0.0f, 1.0f) : 0.0f; }
// The part of `rain` (Landscape::GetRainDensity) that falls as water.
inline float LiquidRain(float rain) { return Bounded(rain) * (1.0f - CurrentSnowShare()); }
// The part that falls as snow.
inline float Snowfall(float rain) { return Bounded(rain) * CurrentSnowShare(); }

// SnowField accumulation per minute at full precipitation (m). Real heavy snowfall is ~5 cm/h; the game
// runs it ~5x faster so a mission sees the ground turn white (~4 cm, full cover) in ~10 minutes of heavy
// snow and the first white within ~3 minutes. OP_WINTER_SNOW_RATE=<m/min> overrides.
inline float AccumulationPerMinute()
{
    static const float rate = [] {
        const char* v = std::getenv("OP_WINTER_SNOW_RATE");
        const float r = v != nullptr ? std::strtof(v, nullptr) : 0.0f;
        return std::isfinite(r) && r > 0.0f ? std::min(r, 1.0f) : 0.004f;
    }();
    return rate;
}
} // namespace Poseidon::PrecipitationPhase
