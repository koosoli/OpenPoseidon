// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/dem.rs, etopo.rs); see THIRD_PARTY_NOTICES.md
#pragma once
// EARTH-DEM: the pure parts of the Copernicus GLO-30 / ETOPO 2022 elevation provider (EarthDem), kept apart so the
// unit tests can compile them without the renderer:
//  - the compact block format, after SmartImposter's src/globe/dem.rs (github.com/SamG-Coder/SmartImposter, MIT):
//    an 8-byte magic "SIDEM2\0\0", u32 width, height, latitude, longitude (little-endian), then zlib-deflated int16
//    residuals of the gradient predictor left + up - up-left over half-metre heights. ~4.5x smaller than the
//    published float32 GeoTIFF, and exact to the half metre (both sources are delivered rounded far coarser than
//    their own error: GLO-30's absolute vertical accuracy is ~4 m).
//  - the classic little-endian TIFF reader for the cloud-optimised GeoTIFFs both publish (every image of the file:
//    the full resolution, then its overviews), and one float32 deflate block decoded with the floating-point
//    predictor (TIFF predictor 3).
//  - the grid geometry: GLO-30's columns per latitude band, and Catmull-Rom.
#include <cstddef>
#include <cstdint>
#include <vector>

namespace Poseidon::EarthDemFormat
{
// Half metres, rounded and clamped to int16 (+-16383.5 m). NoData is reserved.
constexpr int16_t NoData = INT16_MIN;
int16_t ToHalfMetres(float metres);
inline float FromHalfMetres(int16_t v) { return float(v) * 0.5f; }

// The compact block: header + deflated residuals. Encode never fails; Decode returns false on anything malformed.
std::vector<uint8_t> Encode(const std::vector<int16_t>& halfMetres, int width, int height, int latitude, int longitude);
bool Decode(const uint8_t* bytes, size_t size, std::vector<int16_t>& halfMetres, int& width, int& height);

struct TiffImage
{
    int width = 0, height = 0, tileW = 0, tileH = 0, bits = 0, compression = 0, predictor = 1, format = 1;
    std::vector<uint64_t> offsets, sizes;
    int Across() const { return tileW > 0 ? (width + tileW - 1) / tileW : 0; }
};
struct Tiff
{
    std::vector<TiffImage> images; // [0] the full resolution, then the overviews, each smaller
    double scaleX = 0, scaleY = 0; // degrees a pixel (ModelPixelScale)
    double west = 0, north = 0;    // the tie point of pixel (0, 0) (ModelTiepoint)
    int rasterType = 1;            // GTRasterTypeGeoKey: 1 PixelIsArea (ETOPO 2022), 2 PixelIsPoint (GLO-30)
    bool hasNoData = false;
    double noData = 0;
};
enum class Parse
{
    Ok,
    NeedMore, // the bytes end before the headers do: fetch a longer prefix
    Bad,      // not a classic little-endian tiled float32 deflate TIFF
};
// Every IFD of a prefix of the file (a COG keeps them all at its start).
Parse ParseTiff(const uint8_t* bytes, size_t size, Tiff& out);
// One deflate-compressed float32 block of tileW x tileH, predictor 1 (none) or 3 (floating point), into `out`.
bool DecodeFloatBlock(const uint8_t* data, size_t size, int tileW, int tileH, int predictor, std::vector<float>& out);

// Columns of the GLO-30 tile whose south edge is at `latitude` (rows are always 3600).
int Glo30Columns(int latitude);

inline float CatmullRom(float p0, float p1, float p2, float p3, float t)
{
    return p1 + 0.5f * t * (p2 - p0 + t * (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3 + t * (3.0f * (p1 - p2) + p3 - p0)));
}
} // namespace Poseidon::EarthDemFormat
