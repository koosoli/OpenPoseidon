// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/ocean.rs wind_at); see THIRD_PARTY_NOTICES.md
#pragma once
// EARTH-WIND: the Whole World's prevailing wind from climatology where no live report says otherwise
// (default on since 2026-11-21, POSEIDON_EARTH_CLIMATE_WIND=0 turns it off; never while live weather runs): the zonal bands -- doldrums,
// the NE trades (SE south of the equator), the horse latitudes, the westerlies (stronger in the Roaring Forties),
// the polar easterlies -- varied by stable "weather" a few hundred kilometres across, so neighbouring seas differ.
// The sea state follows the wind (WaterSurfaceQuery's windFromWeather), so the Atlantic at 50 N gets a westerly
// sea and the Caribbean an easterly trade-wind one instead of every ocean the mission's random wind.
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

namespace Poseidon::EarthClimateWind
{
inline bool Enabled()
{
    const char* v = std::getenv("POSEIDON_EARTH_CLIMATE_WIND");
    return !(v && v[0] == '0');
}

struct Wind
{
    float speed = 0;       // m/s, 10 m mean
    float fromDegrees = 0; // compass bearing the wind comes from (0 north, 90 east)
};

namespace Detail
{
inline double Smooth(double e0, double e1, double x)
{
    const double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
// value noise on a lattice, hashed as ocean.rs noise3
inline double Noise3(double x, double y, double z)
{
    const double cx = std::floor(x), cy = std::floor(y), cz = std::floor(z);
    const double fx = x - cx, fy = y - cy, fz = z - cz;
    const double ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy), uz = fz * fz * (3 - 2 * fz);
    const auto h = [&](double a, double b, double c)
    {
        const int64_t n = int64_t(uint64_t(int64_t(cx + a)) * 73856093u) ^ int64_t(uint64_t(int64_t(cy + b)) * 19349663u) ^
                          int64_t(uint64_t(int64_t(cz + c)) * 83492791u);
        uint64_t v = uint64_t(n);
        v ^= v >> 33;
        v *= 0xff51afd7ed558ccdull;
        v ^= v >> 33;
        return double(v >> 11) / double(uint64_t(1) << 53);
    };
    const auto l = [](double p, double q, double t) { return p + (q - p) * t; };
    return l(l(l(h(0, 0, 0), h(1, 0, 0), ux), l(h(0, 1, 0), h(1, 1, 0), ux), uy),
             l(l(h(0, 0, 1), h(1, 0, 1), ux), l(h(0, 1, 1), h(1, 1, 1), ux), uy), uz);
}
} // namespace Detail

// The climatological wind at a place (degrees).
inline Wind At(double latitude, double longitude)
{
    using Detail::Smooth;
    const double a = std::abs(latitude);
    const double doldrums = 1.0 - Smooth(3, 8, a);
    const double trades = Smooth(3, 8, a) * (1.0 - Smooth(26, 32, a));
    const double horse = Smooth(26, 32, a) * (1.0 - Smooth(34, 40, a));
    const double westerlies = Smooth(34, 40, a) * (1.0 - Smooth(60, 66, a));
    const double polar = Smooth(60, 66, a);
    const bool south = latitude < 0;
    double speed = doldrums * 3.0 + trades * 7.0 + horse * 4.5 + westerlies * (south ? 12.5 : 9.5) + polar * 7.0;
    double from = doldrums * 90.0 + trades * (south ? 120.0 : 60.0) + horse * 270.0 + westerlies * (south ? 280.0 : 250.0) + polar * 80.0;
    constexpr double Rad = 3.14159265358979323846 / 180.0;
    const double px = std::cos(latitude * Rad) * std::cos(longitude * Rad) * 6371.0 / 900.0;
    const double py = std::cos(latitude * Rad) * std::sin(longitude * Rad) * 6371.0 / 900.0;
    const double pz = std::sin(latitude * Rad) * 6371.0 / 900.0;
    const double n1 = Detail::Noise3(px, py, pz) - 0.5, n2 = Detail::Noise3(px + 17.3, py + 17.3, pz + 17.3) - 0.5;
    speed = std::clamp(speed * (1.0 + 0.9 * n1), 1.0, 20.0);
    from = std::fmod(from + 70.0 * n2 + 360.0, 360.0);
    return {float(speed), float(from)};
}
} // namespace Poseidon::EarthClimateWind
