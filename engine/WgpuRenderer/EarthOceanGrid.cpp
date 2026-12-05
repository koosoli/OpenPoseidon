// SPDX-License-Identifier: GPL-3.0-or-later
// EarthOcean's grid work, without the network (so the unit tests compile it in): parsing NCEI's OPeNDAP response,
// the ocean flood fill, the signed distance transform, the queries.
#include "EarthOcean.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>

namespace Poseidon
{
namespace
{
uint32_t BigU32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | uint32_t(p[3]); }

// Squared distance transform of one line (Felzenszwalb & Huttenlocher 2012): d[q] = min_p (q - p)^2 + f[p].
// SmartImposter's tiles.rs `edt`, in C++.
void Edt(const double* f, double* d, int n, std::vector<int>& v, std::vector<double>& z)
{
    v.resize(size_t(n));
    z.resize(size_t(n) + 1);
    int k = 0;
    v[0] = 0;
    z[0] = -std::numeric_limits<double>::infinity();
    z[1] = std::numeric_limits<double>::infinity();
    const auto sect = [&](int q, int p) { return ((f[q] + double(q) * q) - (f[p] + double(p) * p)) / (2.0 * (q - p)); };
    for (int q = 1; q < n; ++q)
    {
        double s = sect(q, v[size_t(k)]);
        while (s <= z[size_t(k)])
        {
            --k;
            s = sect(q, v[size_t(k)]);
        }
        ++k;
        v[size_t(k)] = q;
        z[size_t(k)] = s;
        z[size_t(k) + 1] = std::numeric_limits<double>::infinity();
    }
    k = 0;
    for (int q = 0; q < n; ++q)
    {
        while (z[size_t(k) + 1] < q)
            ++k;
        const double dq = double(q - v[size_t(k)]);
        d[q] = dq * dq + f[v[size_t(k)]];
    }
}

// Squared distance of every cell to the nearest cell where `target(mask)` holds.
std::vector<double> SquaredDistance(const std::vector<uint8_t>& mask, int width, int height, bool target, bool wrap)
{
    const double inf = 1e12;
    // the columns wrap: each row is transformed with `pad` cells of the other end on either side
    const int pad = wrap ? std::min(width, 256) : 0;
    const int w = width + 2 * pad;
    std::vector<double> f(size_t(width) * height);
    std::vector<int> v;
    std::vector<double> z, line(size_t(std::max(w, height))), out(size_t(std::max(w, height)));
    for (int y = 0; y < height; ++y)
    {
        for (int i = 0; i < w; ++i)
        {
            const int x = ((i - pad) % width + width) % width;
            line[size_t(i)] = (mask[size_t(y) * width + x] != 0) == target ? 0.0 : inf;
        }
        Edt(line.data(), out.data(), w, v, z);
        for (int x = 0; x < width; ++x)
            f[size_t(y) * width + x] = out[size_t(x + pad)];
    }
    for (int x = 0; x < width; ++x)
    {
        for (int y = 0; y < height; ++y)
            line[size_t(y)] = f[size_t(y) * width + x];
        Edt(line.data(), out.data(), height, v, z);
        for (int y = 0; y < height; ++y)
            f[size_t(y) * width + x] = out[size_t(y)];
    }
    // (a row's wrap pad holds only a transform of that row, so a shore across the seam but rows away is reached
    // by the column pass from the padded row result -- exact for pad >= the distances that matter, 32 cells here)
    return f;
}

double Wrap(double longitude)
{
    double lon = std::fmod(longitude + 180.0, 360.0);
    if (lon < 0)
        lon += 360.0;
    return lon - 180.0;
}
} // namespace

bool EarthOcean::ParseDods(const std::vector<uint8_t>& bytes, size_t expected, std::vector<float>& values)
{
    static const char marker[] = "\nData:\n";
    const auto it = std::search(bytes.begin(), bytes.end(), marker, marker + 7);
    if (it == bytes.end())
        return false;
    const size_t at = size_t(it - bytes.begin()) + 7;
    if (bytes.size() < at + 8 + expected * 4)
        return false;
    const uint32_t n0 = BigU32(&bytes[at]), n1 = BigU32(&bytes[at + 4]);
    if (n0 != expected || n1 != expected)
        return false;
    values.resize(expected);
    const uint8_t* p = &bytes[at + 8];
    for (size_t i = 0; i < expected; ++i, p += 4)
    {
        const uint32_t u = BigU32(p);
        float f;
        std::memcpy(&f, &u, 4);
        values[i] = f;
    }
    return true;
}

std::vector<uint8_t> EarthOcean::FloodOcean(const std::vector<float>& elevation, int width, int height, float seed)
{
    std::vector<uint8_t> ocean(elevation.size(), 0);
    std::deque<int> open;
    for (int i = 0; i < width * height; ++i)
        if (elevation[size_t(i)] < seed)
        {
            ocean[size_t(i)] = 1;
            open.push_back(i);
        }
    while (!open.empty())
    {
        const int i = open.front();
        open.pop_front();
        const int x = i % width, y = i / width;
        const int next[4] = {y * width + (x + 1) % width, y * width + (x + width - 1) % width,
                             y > 0 ? i - width : -1, y + 1 < height ? i + width : -1};
        for (const int j : next)
            if (j >= 0 && !ocean[size_t(j)] && elevation[size_t(j)] < 0.0f)
            {
                ocean[size_t(j)] = 1;
                open.push_back(j);
            }
    }
    return ocean;
}

std::vector<float> EarthOcean::SignedDistance(const std::vector<uint8_t>& mask, int width, int height, bool wrap)
{
    std::vector<float> sd(mask.size());
    bool any = false, all = true;
    for (const uint8_t m : mask)
    {
        any = any || m;
        all = all && m;
    }
    if (!any || all)
    {
        std::fill(sd.begin(), sd.end(), all ? -1e6f : 1e6f);
        return sd;
    }
    const auto toInside = SquaredDistance(mask, width, height, true, wrap);
    const auto toOutside = SquaredDistance(mask, width, height, false, wrap);
    for (size_t i = 0; i < mask.size(); ++i)
        sd[i] = mask[i] ? -float(std::sqrt(toOutside[i]) - 0.5) : float(std::sqrt(toInside[i]) - 0.5);
    return sd;
}

bool EarthOcean::Build(const std::vector<float>& elevation)
{
    if (elevation.size() != size_t(Width) * Height)
        return false;
    // NCEI's grid runs south to north; ours (and the texture's) north to south
    std::vector<float> north(elevation.size());
    for (int y = 0; y < Height; ++y)
        std::memcpy(&north[size_t(y) * Width], &elevation[size_t(Height - 1 - y) * Width], size_t(Width) * sizeof(float));
    _ocean = FloodOcean(north, Width, Height);
    const auto sd = SignedDistance(_ocean, Width, Height, true);
    _elevation.resize(north.size());
    _coast.resize(north.size());
    _texture.resize(north.size() * 4);
    for (size_t i = 0; i < north.size(); ++i)
    {
        const int e = std::clamp(int(std::lround(north[i])), -32768, 32767);
        _elevation[i] = int16_t(e);
        _coast[i] = int8_t(std::clamp(int(std::lround(sd[i])), -127, 127));
        const int u = e + 32768;
        _texture[i * 4 + 0] = uint8_t(u >> 8);
        _texture[i * 4 + 1] = uint8_t(u & 255);
        _texture[i * 4 + 2] = uint8_t(std::clamp(int(std::lround(128.0f + sd[i] * float(Scale))), 0, 255));
        _texture[i * 4 + 3] = _ocean[i] ? 255 : 0;
    }
    return true;
}

namespace
{
// The grid position of a place: cell centres at (i + 0.5) / 12 degrees from the west and the north.
void GridAt(double latitude, double longitude, double& gx, double& gy)
{
    gx = (Wrap(longitude) + 180.0) * (EarthOcean::Width / 360.0) - 0.5;
    gy = (90.0 - std::clamp(latitude, -90.0, 90.0)) * (EarthOcean::Height / 180.0) - 0.5;
}
} // namespace

bool EarthOcean::Ocean(double latitude, double longitude) const
{
    if (!Ready())
        return false;
    double gx, gy;
    GridAt(latitude, longitude, gx, gy);
    const int x = (int(std::lround(gx)) % Width + Width) % Width;
    const int y = std::clamp(int(std::lround(gy)), 0, Height - 1);
    return _ocean[size_t(y) * Width + x] != 0;
}

float EarthOcean::CoastCells(double latitude, double longitude) const
{
    if (!Ready())
        return 1e6f;
    double gx, gy;
    GridAt(latitude, longitude, gx, gy);
    const int x0 = int(std::floor(gx)), y0 = std::clamp(int(std::floor(gy)), 0, Height - 2);
    const float fx = float(gx - x0), fy = float(std::clamp(gy - y0, 0.0, 1.0));
    const auto at = [&](int x, int y) { return float(_coast[size_t(y) * Width + size_t((x % Width + Width) % Width)]); };
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
}

float EarthOcean::Elevation(double latitude, double longitude) const
{
    if (!Ready())
        return 0.0f;
    double gx, gy;
    GridAt(latitude, longitude, gx, gy);
    const int x0 = int(std::floor(gx)), y0 = std::clamp(int(std::floor(gy)), 0, Height - 2);
    const float fx = float(gx - x0), fy = float(std::clamp(gy - y0, 0.0, 1.0));
    const auto at = [&](int x, int y) { return float(_elevation[size_t(y) * Width + size_t((x % Width + Width) % Width)]); };
    return (at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx) * (1 - fy) + (at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx) * fy;
}
} // namespace Poseidon
