// SPDX-License-Identifier: GPL-3.0-or-later
// EARTH-CITIES: the town mask from ESA WorldCover (EarthCities.hpp). The plan is SmartImposter PR 12's (MIT), in the
// renderer (rust earth_city/plan.rs); this file is ours.
#include "EarthCities.hpp"
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "EarthLandCover.hpp"

#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>

namespace Poseidon
{
namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr double Circumference = 40075016.68557849;
constexpr double Z19 = 524288.0;
// the camera may wander this share of the window from its middle before the mask is re-made
constexpr double Recentre = 0.2;
// the shares' radii (m): the town's fabric, and its size
constexpr double NearRadius = 300.0, WideRadius = 1500.0;

double EnvNumber(const char* name, double fallback, double lo, double hi)
{
    const char* v = std::getenv(name);
    if (!v || !*v)
        return fallback;
    char* end = nullptr;
    const double d = std::strtod(v, &end);
    return end != v && std::isfinite(d) ? std::clamp(d, lo, hi) : fallback;
}

void ToZ19(double latitude, double longitude, double& x, double& y)
{
    const double p = std::clamp(latitude, -85.0511, 85.0511) * Pi / 180.0;
    x = (longitude + 180.0) / 360.0 * Z19;
    y = (1.0 - std::asinh(std::tan(p)) / Pi) * 0.5 * Z19;
}
} // namespace

bool EarthCities::Enabled()
{
    const char* v = std::getenv("WGR_EARTH_CITIES");
    return v && std::string(v) == "1";
}

EarthCities::EarthCities(WgrRenderer* renderer) : _renderer(renderer)
{
    _n = int(EnvNumber("WGR_EARTH_CITIES_TEXELS", 1024, 128, 4096));
    _texel19 = EnvNumber("WGR_EARTH_CITIES_TEXEL19", 0.25, 1.0 / 32.0, 4.0);
    _worker = std::thread([this] { Run(); });
    LOG_INFO(Graphics, "Earth cities: on (WGR_EARTH_CITIES=1), mask {} x {} texels of {} zoom-19 tiles", _n, _n, _texel19);
}

EarthCities::~EarthCities()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _wake.notify_all();
    if (_worker.joinable())
        _worker.join();
    if (_renderer)
        wgr_earth_city_mask(WGR_OWNED(_renderer), 0, 0, 0, 0, 0, nullptr, 0);
}

void EarthCities::Run()
{
    for (;;)
    {
        double job[2];
        {
            std::unique_lock lock(_mutex);
            _wake.wait(lock, [&] { return _stop || _busy; });
            if (_stop)
                return;
            job[0] = _job[0];
            job[1] = _job[1];
        }
        Mask mask = Build(job[0], job[1], _n, _texel19);
        std::lock_guard lock(_mutex);
        _ready = std::move(mask);
        _busy = false;
    }
}

EarthCities::Mask EarthCities::Build(double centre19X, double centre19Y, int n, double texel19)
{
    const auto t0 = std::chrono::steady_clock::now();
    Mask m;
    m.n = n;
    m.texel19 = texel19;
    m.centre19[0] = centre19X;
    m.centre19[1] = centre19Y;
    m.origin19[0] = std::floor(centre19X - 0.5 * n * texel19);
    m.origin19[1] = std::floor(centre19Y - 0.5 * n * texel19);
    const size_t count = size_t(n) * size_t(n);
    std::vector<uint8_t> cls(count, EarthLandCover::Unknown);
    EarthLandCover* cover = EarthLandCover::Get();
    if (cover)
    {
        // a few rows at a time, so the lookup's lock is never held long (the terrain stream peeks under it too)
        constexpr int Rows = 16;
        std::vector<std::pair<double, double>> points;
        std::vector<EarthLandCover::Class> out;
        std::vector<double> longitudes(n);
        for (int u = 0; u < n; ++u)
            longitudes[u] = (m.origin19[0] + (u + 0.5) * texel19) / Z19 * 360.0 - 180.0;
        for (int v0 = 0; v0 < n; v0 += Rows)
        {
            points.clear();
            const int v1 = std::min(n, v0 + Rows);
            for (int v = v0; v < v1; ++v)
            {
                const double y = m.origin19[1] + (v + 0.5) * texel19;
                const double latitude = std::atan(std::sinh(Pi * (1.0 - 2.0 * y / Z19))) * 180.0 / Pi;
                for (int u = 0; u < n; ++u)
                    points.emplace_back(latitude, longitudes[u]);
            }
            cover->PeekMany(points, out);
            for (size_t k = 0; k < out.size(); ++k)
                cls[size_t(v0) * n + k] = uint8_t(out[k]);
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    // the shares over squares round each texel, from summed-area tables of built-up and of known land
    const double latitude = std::atan(std::sinh(Pi * (1.0 - 2.0 * centre19Y / Z19)));
    const double texelMetres = Circumference * std::cos(latitude) / Z19 * texel19;
    std::vector<uint32_t> satBuilt((n + 1) * size_t(n + 1), 0), satKnown((n + 1) * size_t(n + 1), 0);
    size_t unknown = 0;
    for (int v = 0; v < n; ++v)
    {
        uint32_t rowBuilt = 0, rowKnown = 0;
        for (int u = 0; u < n; ++u)
        {
            const uint8_t c = cls[size_t(v) * n + u];
            rowBuilt += c == EarthLandCover::BuiltUp;
            rowKnown += c != EarthLandCover::Unknown;
            unknown += c == EarthLandCover::Unknown;
            satBuilt[size_t(v + 1) * (n + 1) + u + 1] = satBuilt[size_t(v) * (n + 1) + u + 1] + rowBuilt;
            satKnown[size_t(v + 1) * (n + 1) + u + 1] = satKnown[size_t(v) * (n + 1) + u + 1] + rowKnown;
        }
    }
    auto share = [&](int u, int v, int r) {
        const int a = std::max(u - r, 0), b = std::max(v - r, 0), c = std::min(u + r + 1, n), d = std::min(v + r + 1, n);
        auto sum = [&](const std::vector<uint32_t>& s) {
            return double(s[size_t(d) * (n + 1) + c]) - s[size_t(b) * (n + 1) + c] - s[size_t(d) * (n + 1) + a] +
                   s[size_t(b) * (n + 1) + a];
        };
        const double known = sum(satKnown);
        return known > 0 ? sum(satBuilt) / known : 0.0;
    };
    const int rNear = std::max(1, int(std::lround(NearRadius / texelMetres)));
    const int rWide = std::max(1, int(std::lround(WideRadius / texelMetres)));
    m.rgba.resize(count * 4);
    for (int v = 0; v < n; ++v)
        for (int u = 0; u < n; ++u)
        {
            const size_t k = size_t(v) * n + u;
            const uint8_t c = cls[k];
            uint8_t* p = &m.rgba[k * 4];
            p[0] = c == EarthLandCover::BuiltUp ? 255 : 0;
            p[1] = uint8_t(std::lround(255.0 * share(u, v, rNear)));
            p[2] = uint8_t(std::lround(255.0 * share(u, v, rWide)));
            const bool wet = c == EarthLandCover::Water || c == EarthLandCover::Wetland || c == EarthLandCover::Mangroves;
            p[3] = c == EarthLandCover::Unknown ? 0 : wet ? 128 : 255;
        }
    const auto t2 = std::chrono::steady_clock::now();
    m.unknown = count ? double(unknown) / double(count) : 1.0;
    m.peekMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    m.blurMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
    m.ms = std::chrono::duration<double, std::milli>(t2 - t0).count();
    return m;
}

void EarthCities::Update(double latitude, double longitude)
{
    if (!_renderer || !std::isfinite(latitude) || !std::isfinite(longitude))
        return;
    const auto now = std::chrono::steady_clock::now();
    double cx, cy;
    ToZ19(latitude, longitude, cx, cy);
    std::optional<Mask> ready;
    bool busy;
    {
        std::lock_guard lock(_mutex);
        ready.swap(_ready);
        busy = _busy;
    }
    std::string look;
    for (const char* name : {"WGR_EARTH_CITIES_STREETS", "WGR_EARTH_CITIES_DEBUG"})
    {
        const char* v = std::getenv(name);
        look += v ? v : "-";
        look += ';';
    }
    if (!ready && _last && look != _look)
        ready.swap(_last);
    _look = look;
    if (ready)
    {
        const uint32_t taken = wgr_earth_city_mask(WGR_OWNED(_renderer), ready->origin19[0], ready->origin19[1], ready->texel19,
                                                   uint32_t(ready->n), uint32_t(ready->n), ready->rgba.data(),
                                                   uint32_t(ready->rgba.size()));
        _have = true;
        _centre19[0] = ready->centre19[0];
        _centre19[1] = ready->centre19[1];
        _unknown = ready->unknown;
        _retryAt = now + std::chrono::seconds(3);
        LOG_INFO(Graphics,
                 "Earth cities: mask {} x {} round {:.4f}, {:.4f} in {:.1f} ms (WorldCover {:.1f}, shares {:.1f}), {:.1f} % "
                 "not known yet{}",
                 ready->n, ready->n, latitude, longitude, ready->ms, ready->peekMs, ready->blurMs, 100.0 * ready->unknown,
                 taken ? "" : " -- the renderer has no towns compiled in");
        _last = std::move(ready);
    }
    const double span = _n * _texel19;
    const bool moved = !_have || std::abs(cx - _centre19[0]) > Recentre * span || std::abs(cy - _centre19[1]) > Recentre * span;
    // while WorldCover's blocks are still coming, again every 3 s (up to a minute of tries per place)
    const bool incomplete = _have && _unknown > 0.002 && now >= _retryAt && _tries < 20;
    if (!busy && (moved || incomplete))
    {
        _tries = moved ? 0 : _tries + 1;
        std::lock_guard lock(_mutex);
        _job[0] = cx;
        _job[1] = cy;
        _busy = true;
        _wake.notify_one();
    }
    if (now >= _statsAt)
    {
        _statsAt = now + std::chrono::seconds(10);
        double s[10] = {};
        if (wgr_earth_city_stats(s, 10) == 10 && s[0] > 0)
        {
            const uint64_t zones = uint64_t(s[5]);
            LOG_INFO(Graphics,
                     "Earth cities: {:.0f} plans; the last {:.0f} town blocks (houses {}, shops {}, blocks {}, towers {}), "
                     "{:.0f} lots; per plan {:.2f} ms (blocks {:.2f}, lots {:.2f}), upload {:.2f} ms",
                     s[0], s[3], zones & 0xFFFF, (zones >> 16) & 0xFFFF, (zones >> 32) & 0xFFFF, (zones >> 48) & 0xFFFF,
                     s[4], s[6] / s[0], s[7] / s[0], s[8] / s[0], s[9] / s[0]);
        }
    }
}
} // namespace Poseidon
