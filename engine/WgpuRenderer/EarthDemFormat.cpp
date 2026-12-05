// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT (src/globe/dem.rs, etopo.rs); see THIRD_PARTY_NOTICES.md
#include "EarthDemFormat.hpp"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

namespace Poseidon::EarthDemFormat
{
namespace
{
constexpr uint8_t Magic[8] = {'S', 'I', 'D', 'E', 'M', '2', 0, 0};

// The gradient predictor from the already known neighbours (0 outside the block), as dem.rs `predict`.
inline int16_t Predict(const int16_t* q, int w, int x, int y)
{
    const int l = x > 0 ? q[size_t(y) * w + x - 1] : 0;
    const int u = y > 0 ? q[size_t(y - 1) * w + x] : 0;
    const int ul = x > 0 && y > 0 ? q[size_t(y - 1) * w + x - 1] : 0;
    return int16_t(l + u - ul);
}
void PutU32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int k = 0; k < 4; ++k)
        out.push_back(uint8_t(v >> (8 * k)));
}
uint32_t GetU32(const uint8_t* p) { return uint32_t(p[0]) | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 | uint32_t(p[3]) << 24; }
} // namespace

int16_t ToHalfMetres(float metres)
{
    if (!std::isfinite(metres))
        return NoData;
    return int16_t(std::clamp(std::lround(double(metres) * 2.0), -32767L, 32767L));
}

std::vector<uint8_t> Encode(const std::vector<int16_t>& q, int width, int height, int latitude, int longitude)
{
    std::vector<int16_t> deltas(size_t(width) * height);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
            deltas[size_t(y) * width + x] = int16_t(uint16_t(q[size_t(y) * width + x]) - uint16_t(Predict(q.data(), width, x, y)));
    uLongf packed = compressBound(uLong(deltas.size() * 2));
    std::vector<uint8_t> out;
    out.reserve(24 + packed);
    out.insert(out.end(), Magic, Magic + 8);
    PutU32(out, uint32_t(width));
    PutU32(out, uint32_t(height));
    PutU32(out, uint32_t(latitude));
    PutU32(out, uint32_t(longitude));
    const size_t head = out.size();
    out.resize(head + packed);
    // little-endian int16 on every platform we build for, as dem.rs's bytemuck cast
    if (compress2(out.data() + head, &packed, reinterpret_cast<const Bytef*>(deltas.data()), uLong(deltas.size() * 2), 6) != Z_OK)
        packed = 0;
    out.resize(head + packed);
    return out;
}

bool Decode(const uint8_t* bytes, size_t size, std::vector<int16_t>& q, int& width, int& height)
{
    if (size < 24 || std::memcmp(bytes, Magic, 8) != 0)
        return false;
    width = int(GetU32(bytes + 8));
    height = int(GetU32(bytes + 12));
    if (width <= 0 || height <= 0 || width > 16384 || height > 16384)
        return false;
    q.resize(size_t(width) * height);
    uLongf length = uLongf(q.size() * 2);
    if (uncompress(reinterpret_cast<Bytef*>(q.data()), &length, bytes + 24, uLong(size - 24)) != Z_OK || length != q.size() * 2)
        return false;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x)
        {
            int16_t& v = q[size_t(y) * width + x];
            v = int16_t(uint16_t(v) + uint16_t(Predict(q.data(), width, x, y)));
        }
    return true;
}

Parse ParseTiff(const uint8_t* b, size_t size, Tiff& out)
{
    out = Tiff{};
    const auto u16 = [&](uint64_t o) { return uint32_t(b[o] | b[o + 1] << 8); };
    const auto u32 = [&](uint64_t o) { return GetU32(b + o); };
    const auto f64 = [&](uint64_t o)
    {
        double d;
        std::memcpy(&d, b + o, 8);
        return d;
    };
    if (size < 8)
        return Parse::NeedMore;
    if (b[0] != 'I' || b[1] != 'I' || u16(2) != 42)
        return Parse::Bad;
    uint64_t ifd = u32(4);
    for (int image = 0; ifd != 0 && image < 16; ++image)
    {
        if (ifd + 2 > size)
            return Parse::NeedMore;
        const uint32_t count = u16(ifd);
        if (ifd + 2 + uint64_t(count) * 12 + 4 > size)
            return Parse::NeedMore;
        TiffImage img;
        for (uint32_t i = 0; i < count; ++i)
        {
            const uint64_t e = ifd + 2 + uint64_t(i) * 12;
            const uint32_t tag = u16(e), type = u16(e + 2), n = u32(e + 4);
            const uint32_t unit = type == 3 ? 2 : type == 4 ? 4 : type == 12 || type == 16 ? 8 : 1;
            const uint64_t bytes = uint64_t(n) * unit;
            const uint64_t at = bytes <= 4 ? e + 8 : u32(e + 8);
            const bool used = tag == 256 || tag == 257 || tag == 258 || tag == 259 || tag == 317 || tag == 322 || tag == 323 ||
                              tag == 324 || tag == 325 || tag == 339 || (image == 0 && (tag == 33550 || tag == 33922 ||
                                                                                       tag == 34735 || tag == 42113));
            if (!used)
                continue;
            if (at + bytes > size)
                return Parse::NeedMore;
            const auto value = [&](uint32_t k) -> uint64_t { return type == 3 ? u16(at + k * 2) : type == 4 ? u32(at + k * 4) : 0; };
            switch (tag)
            {
            case 256: img.width = int(value(0)); break;
            case 257: img.height = int(value(0)); break;
            case 258: img.bits = int(value(0)); break;
            case 259: img.compression = int(value(0)); break;
            case 317: img.predictor = int(value(0)); break;
            case 322: img.tileW = int(value(0)); break;
            case 323: img.tileH = int(value(0)); break;
            case 339: img.format = int(value(0)); break;
            case 324:
                img.offsets.resize(n);
                for (uint32_t k = 0; k < n; ++k)
                    img.offsets[k] = value(k);
                break;
            case 325:
                img.sizes.resize(n);
                for (uint32_t k = 0; k < n; ++k)
                    img.sizes[k] = value(k);
                break;
            case 33550:
                if (type == 12 && n >= 2)
                {
                    out.scaleX = f64(at);
                    out.scaleY = f64(at + 8);
                }
                break;
            case 33922:
                if (type == 12 && n >= 6)
                {
                    out.west = f64(at + 24);
                    out.north = f64(at + 32);
                }
                break;
            case 34735: // GeoKeyDirectory: header of 4 shorts, then 4 shorts a key
                if (type == 3 && n >= 4)
                    for (uint32_t k = 1; k <= value(3) && 4 * k + 3 < n; ++k)
                        if (value(4 * k) == 1025 && value(4 * k + 1) == 0)
                            out.rasterType = int(value(4 * k + 3));
                break;
            case 42113:
                if (type == 2 && n > 0)
                {
                    const std::string text(reinterpret_cast<const char*>(b + at), size_t(n));
                    char* end = nullptr;
                    const double v = std::strtod(text.c_str(), &end);
                    if (end != text.c_str())
                    {
                        out.hasNoData = true;
                        out.noData = v;
                    }
                }
                break;
            default: break;
            }
        }
        if (img.width <= 0 || img.height <= 0 || img.tileW <= 0 || img.tileH <= 0 || img.bits != 32 || img.format != 3 ||
            (img.compression != 8 && img.compression != 32946 && img.compression != 1) || img.offsets.empty() ||
            img.offsets.size() != img.sizes.size() ||
            img.offsets.size() != size_t(img.Across()) * size_t((img.height + img.tileH - 1) / img.tileH))
            return Parse::Bad;
        out.images.push_back(std::move(img));
        ifd = u32(ifd + 2 + uint64_t(count) * 12);
    }
    if (out.images.empty() || !(out.scaleX > 0) || !(out.scaleY > 0))
        return Parse::Bad;
    return Parse::Ok;
}

bool DecodeFloatBlock(const uint8_t* data, size_t size, int tileW, int tileH, int predictor, std::vector<float>& out)
{
    const size_t row = size_t(tileW) * 4;
    std::vector<uint8_t> raw(row * size_t(tileH));
    uLongf length = uLongf(raw.size());
    const int z = uncompress(raw.data(), &length, data, uLong(size));
    if ((z != Z_OK && z != Z_BUF_ERROR) || length != raw.size())
    {
        // a block stored uncompressed (compression 1) is the raw bytes themselves
        if (size != raw.size())
            return false;
        std::memcpy(raw.data(), data, size);
    }
    out.resize(size_t(tileW) * tileH);
    for (int y = 0; y < tileH; ++y)
    {
        uint8_t* line = &raw[size_t(y) * row];
        float* dst = &out[size_t(y) * tileW];
        if (predictor == 3)
        {
            // the floating-point predictor: byte differences along the row, the bytes of each value split into four
            // planes, most significant first
            for (size_t k = 1; k < row; ++k)
                line[k] = uint8_t(line[k] + line[k - 1]);
            for (int i = 0; i < tileW; ++i)
            {
                const uint32_t bits = uint32_t(line[i]) << 24 | uint32_t(line[tileW + i]) << 16 | uint32_t(line[2 * tileW + i]) << 8 |
                                      uint32_t(line[3 * tileW + i]);
                std::memcpy(&dst[i], &bits, 4);
            }
        }
        else if (predictor == 1)
            std::memcpy(dst, line, row);
        else
            return false;
    }
    return true;
}

int Glo30Columns(int latitude)
{
    // the band is set by the tile's latitude nearest the equator
    const int a = latitude >= 0 ? latitude : -latitude - 1;
    return a < 50 ? 3600 : a < 60 ? 2400 : a < 70 ? 1800 : a < 80 ? 1200 : a < 85 ? 720 : 360;
}
} // namespace Poseidon::EarthDemFormat
