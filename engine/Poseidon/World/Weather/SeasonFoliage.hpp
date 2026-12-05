// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// SEASON-LEAVES (owner, 2026-11-05: "vielleicht im herbst und winter sollen weniger blaetter auf den
// baeumen sein"): how much of a deciduous crown the season has taken, from the mission date.
//
// Only the generated trees (@OP_ForestUpgrade, PTREE-001) answer to it: their leaves carry a per-leaf
// key in the second UV set, and the renderer drops a leaf whose key falls under the loss
// (veg_sway.wgsl season_leaf_gone). Stock and SWV trees, forest blocks and conifers keep their crowns.
//
// The curve is a central-European deciduous year (the Malden/Everon/Nogova latitude): full crowns
// from mid-May to late September, falling through October and November, a bare-ish winter that
// keeps a fifth of the leaves (oak and beech hold dry ones), leaves coming back from mid-March.
// Smoothstep between, so a mission on 1 November and one on 2 November look almost alike.
//
// The leaves that stay turn yellow, orange, russet and brown through the autumn (LeafTurn, drawn in
// gpu_driven.wgsl fs_gpu) and come back green in spring.
//
// OP_TREE_SEASON overrides the date: summer, autumn, winter, spring, off (= summer, whatever the
// date), or a number 0..1 = the share of the leaves still on the trees (all green).
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <optional>

namespace Poseidon::SeasonFoliage
{
// Share of the leaves that stay in the depth of winter.
inline constexpr float WinterCover = 0.2f;
// Day-of-year breakpoints (0 = 1 January, non-leap).
inline constexpr float SpringStart = 73.0f;  // 15 March
inline constexpr float SpringFull = 130.0f;  // 10 May
inline constexpr float AutumnStart = 268.0f; // 25 September
inline constexpr float AutumnBare = 324.0f;  // 20 November

inline float Smooth(float a, float b, float x)
{
    const float t = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Share of the leaves on the trees (1 = the summer crown) on day `dayOfYear` (0 = 1 January).
inline float LeafCover(float dayOfYear)
{
    if (!(dayOfYear >= 0.0f))
        dayOfYear = 0.0f;
    dayOfYear = dayOfYear - 365.0f * static_cast<float>(static_cast<int>(dayOfYear / 365.0f));
    if (dayOfYear < SpringStart || dayOfYear >= AutumnBare)
        return WinterCover;
    if (dayOfYear < SpringFull)
        return WinterCover + (1.0f - WinterCover) * Smooth(SpringStart, SpringFull, dayOfYear);
    if (dayOfYear < AutumnStart)
        return 1.0f;
    return 1.0f - (1.0f - WinterCover) * Smooth(AutumnStart, AutumnBare, dayOfYear);
}

// How far the leaves still on the trees have turned (0 = summer green, 1 = every one yellow, orange,
// russet or dry brown). Rises from mid-September to the start of November and stays through winter
// (the leaves that hang on are dead ones); from mid-March to mid-April the new green replaces them,
// so a spring crown is green while it fills.
inline constexpr float TurnStart = 258.0f; // 15 September
inline constexpr float TurnFull = 305.0f;  // 1 November
inline constexpr float GreenAgain = 105.0f; // 15 April
inline float LeafTurn(float dayOfYear)
{
    if (!(dayOfYear >= 0.0f))
        dayOfYear = 0.0f;
    dayOfYear = dayOfYear - 365.0f * static_cast<float>(static_cast<int>(dayOfYear / 365.0f));
    if (dayOfYear >= TurnStart)
        return Smooth(TurnStart, TurnFull, dayOfYear);
    return 1.0f - Smooth(SpringStart, GreenAgain, dayOfYear);
}

// The renderer's two lanes. `loss` is the share of the leaves the season has TAKEN (0 = none) and
// `turn` how far the rest have coloured, both 0 in summer, so a zero-filled uniform is a summer crown.
struct Season
{
    float loss = 0.0f;
    float turn = 0.0f;
};

// OP_TREE_SEASON, or nothing when it is unset or not understood (then the date decides).
inline std::optional<Season> SeasonOverride(const char* value)
{
    if (value == nullptr || value[0] == '\0')
        return std::nullopt;
    const auto onDay = [](float day) { return Season{1.0f - LeafCover(day), LeafTurn(day)}; };
    if (std::strcmp(value, "summer") == 0 || std::strcmp(value, "off") == 0 || std::strcmp(value, "sommer") == 0)
        return Season{};
    if (std::strcmp(value, "autumn") == 0 || std::strcmp(value, "herbst") == 0)
        return onDay(300.0f); // 27 October
    if (std::strcmp(value, "winter") == 0)
        return onDay(15.0f); // mid January
    if (std::strcmp(value, "spring") == 0 || std::strcmp(value, "fruehling") == 0)
        return onDay(105.0f); // 15 April
    char* end = nullptr;
    const float v = std::strtof(value, &end);
    if (end == value || !(v >= 0.0f && v <= 1.0f))
        return std::nullopt;
    return Season{1.0f - v, 0.0f}; // a bare number: that share of green leaves
}

// `timeInYear` is Clock::GetTimeInYear() (1.0 = one year).
inline Season SeasonFor(float timeInYear, const char* overrideValue)
{
    if (const std::optional<Season> forced = SeasonOverride(overrideValue))
        return *forced;
    const float day = timeInYear * 365.0f;
    return Season{std::clamp(1.0f - LeafCover(day), 0.0f, 1.0f), std::clamp(LeafTurn(day), 0.0f, 1.0f)};
}

// ------------------------------------------------------------------------------------------------
// GROVE-SEASONS (owner, 2026-11-17: "make trees have fewer leaves in winter and fall ... depending on
// what period the game is played ... just make it realistic"). OP_GROVE_SEASONS=1 (or
// WGR_GROVE_SEASONS=1) forces it on; default ON since 2026-11-18, =0 turns it off. With it on, the two
// renderer lanes come from the curve below for BOTH the Grove trees and the generated (PTREE) trees,
// and the Grove sections carry a season kind (EngineWgpu GroveSeasonKind) the shaders read.
//
// The year of a central-European deciduous wood (45-50 N) (Everon / Malden / Nogova, 45-50 N):
//   bare            December - early April (beech, oak and hornbeam hold a few dry leaves)
//   bud burst       ~10 April, light sparse green through late April
//   full leaf       mid-May - early October
//   first yellowing early September, peak colour early-mid October
//   leaf fall       mid-October - November, mostly bare by the end of November
// The renderer turns this into per-tree timing (+-10 days, per species), so a wood does not change in
// lockstep (veg_sway.wgsl grove_season_loss).
//
// Lanes: loss = share of the leaves gone (0 summer .. 1 bare); turn = autumn colour 0..1, and in
// spring NEGATIVE: -1 .. 0 = how fresh (light yellow-green) the new leaves are. Both 0 in summer, so a
// summer frame is the summer crown exactly.
//
// Latitude: the world's geographic latitude (degrees, + north). The curve above is what a world at the
// OFP islands' configured latitude (40 N, the config default every OFP/CWA island carries; it stands for
// their central-European setting) gets. Further from the equator than that, Hopkins' bioclimatic law:
// spring ~4 days later per degree, autumn ~2.5 days earlier (and the reverse nearer it); the southern
// hemisphere runs half a year apart; below ~25 degrees the trees keep their leaves (the curve fades out).
inline constexpr float GroveRefLatitude = 40.0f;
inline constexpr float GroveBudBurst = 100.0f;   // 10 April: first green
inline constexpr float GroveLeafFull = 140.0f;   // 20 May: full crowns
inline constexpr float GroveFallStart = 283.0f;  // 10 October: leaves start to come down
inline constexpr float GroveFallBare = 334.0f;   // 30 November: bare
inline constexpr float GroveTurnStart = 245.0f;  // 2 September: first yellowing
inline constexpr float GroveTurnPeak = 292.0f;   // 19 October: every remaining leaf coloured
inline constexpr float GroveFreshFull = 115.0f;  // 25 April: the new leaves at their palest
inline constexpr float GroveFreshEnd = 165.0f;   // 14 June: summer green

// World::GetLatitude() (radians, BI convention: negative is NORTH) as geographic degrees (+ north). A world
// that sets no latitude (exactly 0) or a broken one reads as the OFP islands' GroveRefLatitude.
inline float GeoLatitudeDeg(float worldLatitudeRad)
{
    const float deg = -worldLatitudeRad * 57.29578f;
    if (!std::isfinite(deg) || std::fabs(deg) < 1e-3f || std::fabs(deg) > 90.0f)
        return GroveRefLatitude;
    return deg;
}

inline float WrapDay(float d)
{
    if (!std::isfinite(d))
        return 0.0f;
    d = std::fmod(d, 365.0f);
    return d < 0.0f ? d + 365.0f : d;
}

// The day of the REFERENCE (48 N) year a world at `latitudeDeg` is at on calendar day `day`; `spring`
// picks the spring shift (later further north), else the autumn one (earlier further north).
inline float PhenologyDay(float day, float latitudeDeg, bool spring)
{
    float d = day;
    float lat = latitudeDeg;
    if (lat < 0.0f)
    {
        d += 182.5f;
        lat = -lat;
    }
    const float dl = std::clamp(lat, 30.0f, 66.0f) - GroveRefLatitude;
    d += spring ? -4.0f * dl : 2.5f * dl;
    return WrapDay(d);
}

// How strongly the year shows at all (0 in the tropics, 1 from ~32 degrees).
inline float SeasonAmplitude(float latitudeDeg)
{
    return Smooth(20.0f, 32.0f, std::fabs(latitudeDeg));
}

inline Season GroveSeasonOnDay(float day, float latitudeDeg = GroveRefLatitude)
{
    const float amp = SeasonAmplitude(latitudeDeg);
    if (amp <= 0.0f)
        return Season{};
    const float ds = PhenologyDay(day, latitudeDeg, true);
    const float da = PhenologyDay(day, latitudeDeg, false);
    // The first half of the year runs on the spring shift, the second on the autumn one.
    const bool springHalf = WrapDay(day + (latitudeDeg < 0.0f ? 182.5f : 0.0f)) < 200.0f;
    float loss = 0.0f;
    float turn = 0.0f;
    if (springHalf)
    {
        const float d = ds;
        if (d < GroveBudBurst - 8.0f || d >= GroveFallBare)
        {
            loss = 1.0f;
            turn = 1.0f; // the few dry leaves that hang on
        }
        else
        {
            loss = 1.0f - Smooth(GroveBudBurst, GroveLeafFull, d);
            // the old dry leaves drop as the buds open; the new ones are pale, then darken to summer
            const float fresh = Smooth(GroveBudBurst - 8.0f, GroveFreshFull, d) * (1.0f - Smooth(GroveFreshFull, GroveFreshEnd, d));
            const float old = 1.0f - Smooth(GroveBudBurst - 8.0f, GroveBudBurst + 4.0f, d);
            turn = old > 0.0f ? old - (1.0f - old) * fresh : -fresh;
        }
    }
    else
    {
        const float d = da;
        loss = Smooth(GroveFallStart, GroveFallBare, d);
        turn = Smooth(GroveTurnStart, GroveTurnPeak, d);
    }
    return Season{std::clamp(loss * amp, 0.0f, 1.0f), std::clamp(turn * amp, -1.0f, 1.0f)};
}

inline bool GroveSeasonsEnvEnabled()
{
    for (const char* name : {"OP_GROVE_SEASONS", "WGR_GROVE_SEASONS"})
    {
        const char* v = std::getenv(name);
        if (v != nullptr && v[0] != '\0')
            return v[0] != '0';
    }
    return true; // default ON since 2026-11-18 (owner: "yes"); OP_GROVE_SEASONS=0 = off
}

// Read once (the section kinds are set when a model registers, so this cannot change mid-run).
inline bool GroveSeasonsEnabled()
{
    static const bool on = GroveSeasonsEnvEnabled();
    return on;
}

// Dev panel / harness preview: a day of the year (0 = 1 January .. 364) that replaces the mission's date,
// or < 0 for the date. OP_SEASON_DAY=<day> or a month name (jan..dec = the 15th) sets it at start.
inline std::optional<float> ParseSeasonDay(const char* v)
{
    if (v == nullptr || v[0] == '\0')
        return std::nullopt;
    static const char* const months[12] = {"jan", "feb", "mar", "apr", "may", "jun",
                                           "jul", "aug", "sep", "oct", "nov", "dec"};
    static const int startDay[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    for (int m = 0; m < 12; ++m)
    {
        if (std::strncmp(v, months[m], 3) == 0)
            return static_cast<float>(startDay[m] + 14);
    }
    char* end = nullptr;
    const float d = std::strtof(v, &end);
    if (end == v || !(d >= 0.0f && d < 366.0f))
        return std::nullopt;
    return d;
}

inline std::atomic<float>& SeasonPreviewDayRef()
{
    static std::atomic<float> day{ParseSeasonDay(std::getenv("OP_SEASON_DAY")).value_or(-1.0f)};
    return day;
}
inline float SeasonPreviewDay()
{
    return SeasonPreviewDayRef().load(std::memory_order_relaxed);
}
inline void SetSeasonPreviewDay(float day)
{
    SeasonPreviewDayRef().store(day, std::memory_order_relaxed);
}

// Winter on the ground (WorldInit's mission snow): December to February in the north, June to August in
// the south, none within 30 degrees of the equator. `month` 1..12.
inline bool IsSnowMonth(int month, float latitudeDeg = GroveRefLatitude)
{
    if (std::fabs(latitudeDeg) < 30.0f)
        return false;
    if (latitudeDeg < 0.0f)
        return month >= 6 && month <= 8;
    return month == 12 || month == 1 || month == 2;
}
} // namespace Poseidon::SeasonFoliage
