#pragma once

#include <Poseidon/World/Terrain/EarthFrame.hpp>
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace Poseidon::Earth
{
constexpr double MaxLatitude = 85.0511287798066;
constexpr int Zoom = 10;
constexpr int MaxZoom = 14;
constexpr int TilePixels = 256;
constexpr int GridSamples = 257;
constexpr float GridMetres = 100.0f;
constexpr float RecenterMetres = 3200.0f;
constexpr float HalfWindow = 128 * GridMetres;
constexpr int HorizonSamples = 257;
constexpr int HorizonInnerBegin = 96;
constexpr int HorizonInnerEnd = 160;

enum class NearDetail { Coarse, Fine, Ultra };
// Hysteresis keeps small altitude changes from rebuilding/downloading a patch.
// Every band retains 257 samples: detail spends coverage, not more vertices.
// Ultra (6.25 m grid, zoom 14, a 1.6 km window) is the ground-level band: below 1.5 km
// altitude, held until 2.5 km so a climb out of a valley does not flap between bands.
inline NearDetail SelectNearDetail(float altitude, NearDetail current)
{
    if (!std::isfinite(altitude)) return current;
    if (altitude <= 1500.0f) return NearDetail::Ultra;
    if (current == NearDetail::Ultra && altitude < 2500.0f) return NearDetail::Ultra;
    if (altitude <= 8000.0f) return NearDetail::Fine;
    if (altitude >= 12000.0f) return NearDetail::Coarse;
    return current == NearDetail::Ultra ? NearDetail::Fine : current;
}
constexpr float NearGrid(NearDetail detail)
{
    return detail == NearDetail::Ultra ? 6.25f : detail == NearDetail::Fine ? 25.0f : GridMetres;
}
constexpr int NearZoom(NearDetail detail)
{
    return detail == NearDetail::Ultra ? 14 : detail == NearDetail::Fine ? 12 : Zoom;
}
constexpr float NearHalfWindow(float grid) { return 128.0f * grid; }
constexpr float NearRecenter(float grid) { return 32.0f * grid; }
constexpr float NearBlendWidth(float grid) { return 40.0f * grid; }

// Stable spherical sagitta, in the fixed origin's tangent frame. The rational
// form avoids subtracting two Earth-sized numbers near the origin. This is a
// presentation projection, not a change to the finite simulation landscape.
inline double CurvatureDrop(double x, double z)
{
    const double dx = x - Anchor, dz = z - Anchor;
    const double r2 = dx * dx + dz * dz;
    return r2 / (Radius + std::sqrt(std::max(0.0, Radius * Radius - r2)));
}

inline float HorizonRadius(float altitude)
{
    if (!std::isfinite(altitude)) return 64000.0f;
    const double h = std::clamp(double(altitude), 0.0, 250000.0);
    const double reach = 1.25 * std::sqrt(h * (2.0 * Radius + h));
    float radius = 64000.0f;
    while (radius < reach && radius < 2048000.0f) radius *= 2.0f;
    return radius;
}

// A dense inner boundary exactly matches the near window. The outer samples are spaced
// geometrically: each step is a fixed fraction of its distance, so a vertex covers about the
// same screen size near and far (terrain LOD). With quadratic spacing the mesh was ~1.2 km
// apart 10 km out over a 512 km horizon and mountains past the near window read as flat.
inline float HorizonOffset(int i, float radius, float halfWindow = HalfWindow)
{
    if (i >= HorizonInnerBegin && i <= HorizonInnerEnd)
        return (i - 128) * (halfWindow / 32.0f);
    const bool left = i < HorizonInnerBegin;
    const float t = float(left ? HorizonInnerBegin - i : i - HorizonInnerEnd) / 96.0f;
    const float distance = t >= 1.0f || !(radius > halfWindow) ? radius
        : halfWindow * std::pow(radius / halfWindow, t);
    return left ? -distance : distance;
}
// The finest elevation zoom whose pixels are no smaller than `spacing` metres, within [coarsest, finest].
inline int SpacingZoom(double latitude, double spacing, int coarsest, int finest)
{
    const double metres = 156543.03392804097 * std::cos(std::clamp(latitude, -85.0, 85.0) * Pi / 180.0);
    int zoom = coarsest;
    while (zoom < finest && metres / double(1 << (zoom + 1)) >= spacing) ++zoom;
    return zoom;
}

inline int HorizonZoom(double latitude, float radius)
{
    // Roughly four source tiles span the whole far window. The inner seam uses
    // the selected near source separately; distant terrain never needs zoom 12.
    const double circumference = 2.0 * Pi * Radius * std::cos(latitude * Pi / 180.0);
    return std::clamp(int(std::floor(std::log2(circumference * 2.0 / radius))), 3, Zoom);
}

struct Pixel { double x, y; };

inline Pixel OverviewUv(double latitude,double longitude,double x,double z)
{
    // Keep longitude continuous across +/-180 inside a triangle. The imagery
    // sampler repeats U; wrapping each vertex would smear the whole map over
    // a single quad at the dateline.
    const auto c = FromLocal(latitude, longitude, x, z);
    return {(longitude+180.0+WrapLongitude(c.longitude-longitude))/360.0,
        (90.0-c.latitude)/180.0};
}

inline Pixel ToPixel(Coordinate c, int zoom = Zoom)
{
    if (!std::isfinite(c.latitude) || !std::isfinite(c.longitude) || std::abs(c.latitude) > MaxLatitude)
        throw std::out_of_range("Terrain Tiles polar coverage limit (85.051 degrees)");
    const double size = double(TilePixels * (1 << zoom));
    const double lat = c.latitude * Pi / 180.0;
    return {(WrapLongitude(c.longitude) + 180.0) / 360.0 * size,
        std::clamp((1.0 - std::asinh(std::tan(lat)) / Pi) * 0.5 * size, 0.0, size - 1.0)};
}

inline int WrapPixel(int pixel, int zoom = Zoom)
{
    const int size = TilePixels * (1 << zoom);
    return (pixel % size + size) % size;
}

inline float Terrarium(unsigned char r, unsigned char g, unsigned char b)
{
    return float(int(r) * 256 + int(g) - 32768) + float(b) / 256.0f;
}

inline int CenterCell(float coordinate, float stride = RecenterMetres) { return int(std::floor(coordinate / stride)); }
// The same cell with hysteresis: a camera keeps its current cell until it is a quarter stride past the cell's edge.
// Plain floor() flipped between two cells on every float wobble of a camera standing on a boundary -- the whole world
// starts exactly on one (CameraAnchor 6400 over a 200 m stride), and each flip rebuilt the near patch, its imagery,
// grass, trees and buildings every 2-5 s: the Earth's building flicker (2026-11-21).
inline int StickyCell(float coordinate, float stride, int current)
{
    const float margin = 0.25f * stride;
    if (coordinate >= float(current) * stride - margin && coordinate < float(current + 1) * stride + margin)
        return current;
    return CenterCell(coordinate, stride);
}
}
