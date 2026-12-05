// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthMvt.hpp"

#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace Poseidon::EarthMvt
{
namespace
{
constexpr double Pi = 3.14159265358979323846;
constexpr size_t MaxInflated = 64u * 1024 * 1024;
} // namespace

uint64_t Reader::Varint()
{
    uint64_t v = 0;
    for (int shift = 0; shift < 64; shift += 7)
    {
        if (p >= end)
        {
            ok = false;
            return 0;
        }
        const uint8_t b = *p++;
        v |= uint64_t(b & 0x7f) << shift;
        if (!(b & 0x80))
            return v;
    }
    ok = false;
    return 0;
}

bool Reader::Field(uint32_t& number, uint32_t& wire, Reader& sub, uint64_t& value)
{
    const uint64_t key = Varint();
    number = uint32_t(key >> 3);
    wire = uint32_t(key & 7);
    switch (wire)
    {
    case 0: value = Varint(); break;
    case 1:
        if (end - p < 8)
        {
            ok = false;
            return false;
        }
        std::memcpy(&value, p, 8);
        p += 8;
        break;
    case 2:
    {
        const uint64_t n = Varint();
        if (!ok || uint64_t(end - p) < n)
        {
            ok = false;
            return false;
        }
        sub = {p, p + n};
        p += n;
        break;
    }
    case 5:
    {
        uint32_t v32 = 0;
        if (end - p < 4)
        {
            ok = false;
            return false;
        }
        std::memcpy(&v32, p, 4);
        value = v32;
        p += 4;
        break;
    }
    default: ok = false; return false;
    }
    return ok;
}

bool Gunzip(const std::vector<uint8_t>& in, std::vector<uint8_t>& out)
{
    if (in.size() < 18 || in[0] != 0x1f || in[1] != 0x8b || in[2] != 8)
    {
        out = in; // not gzip'd
        return true;
    }
    z_stream z{};
    if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK)
        return false;
    out.clear();
    z.next_in = const_cast<Bytef*>(in.data());
    z.avail_in = uInt(in.size());
    int status = Z_OK;
    uint8_t chunk[65536];
    while (status == Z_OK)
    {
        z.next_out = chunk;
        z.avail_out = sizeof(chunk);
        status = inflate(&z, Z_NO_FLUSH);
        if (status != Z_OK && status != Z_STREAM_END)
            break;
        out.insert(out.end(), chunk, chunk + (sizeof(chunk) - z.avail_out));
        if (out.size() > MaxInflated)
        {
            status = Z_MEM_ERROR;
            break;
        }
        if (status == Z_OK && z.avail_in == 0 && z.avail_out != 0)
            break; // truncated stream
    }
    inflateEnd(&z);
    return status == Z_STREAM_END;
}

std::vector<Layer> Decode(const std::vector<uint8_t>& mvt, const std::vector<std::string>& wanted)
{
    std::vector<Layer> result;
    Reader tile{mvt.data(), mvt.data() + mvt.size()};
    while (tile.More())
    {
        uint32_t number, wire;
        Reader layer{nullptr, nullptr};
        uint64_t value = 0;
        if (!tile.Field(number, wire, layer, value))
            break;
        if (number != 3 || wire != 2)
            continue;
        // the layer: its name, keys and values first (they may follow the features), then the features
        Layer out;
        std::vector<std::string> keys, values;
        std::vector<Reader> features;
        while (layer.More())
        {
            Reader sub{nullptr, nullptr};
            if (!layer.Field(number, wire, sub, value))
                break;
            if (number == 1 && wire == 2)
                out.name.assign(reinterpret_cast<const char*>(sub.p), size_t(sub.end - sub.p));
            else if (number == 2 && wire == 2)
                features.push_back(sub);
            else if (number == 3 && wire == 2)
                keys.emplace_back(reinterpret_cast<const char*>(sub.p), size_t(sub.end - sub.p));
            else if (number == 4 && wire == 2)
            {
                std::string text;
                while (sub.More())
                {
                    uint32_t vn, vw;
                    Reader s{nullptr, nullptr};
                    uint64_t v = 0;
                    if (!sub.Field(vn, vw, s, v))
                        break;
                    char buffer[48];
                    switch (vn)
                    {
                    case 1: text.assign(reinterpret_cast<const char*>(s.p), size_t(s.end - s.p)); break;
                    case 2:
                    {
                        float f;
                        uint32_t b = uint32_t(v);
                        std::memcpy(&f, &b, 4);
                        std::snprintf(buffer, sizeof(buffer), "%g", f);
                        text = buffer;
                        break;
                    }
                    case 3:
                    {
                        double d;
                        std::memcpy(&d, &v, 8);
                        std::snprintf(buffer, sizeof(buffer), "%g", d);
                        text = buffer;
                        break;
                    }
                    case 4:
                    case 5:
                        std::snprintf(buffer, sizeof(buffer), "%lld", (long long)v);
                        text = buffer;
                        break;
                    case 6:
                        std::snprintf(buffer, sizeof(buffer), "%lld", (long long)Zigzag(v));
                        text = buffer;
                        break;
                    case 7: text = v ? "true" : "false"; break;
                    default: break;
                    }
                }
                values.push_back(std::move(text));
            }
            else if (number == 5 && wire == 0)
                out.extent = double(std::max<uint64_t>(value, 1));
        }
        if (!wanted.empty() && std::find(wanted.begin(), wanted.end(), out.name) == wanted.end())
            continue;
        out.features.reserve(features.size());
        for (Reader feature : features)
        {
            Feature f;
            std::vector<uint64_t> tags, geometry;
            while (feature.More())
            {
                Reader sub{nullptr, nullptr};
                if (!feature.Field(number, wire, sub, value))
                    break;
                if ((number == 2 || number == 4) && wire == 2)
                    while (sub.More())
                        (number == 2 ? tags : geometry).push_back(sub.Varint());
                else if (number == 3 && wire == 0)
                    f.type = uint32_t(value);
                else if (number == 1 && wire == 0)
                    f.id = value;
            }
            for (size_t i = 0; i + 1 < tags.size(); i += 2)
                if (tags[i] < keys.size() && tags[i + 1] < values.size())
                    f.attributes[keys[tags[i]]] = values[tags[i + 1]];
            int64_t x = 0, y = 0;
            for (size_t i = 0; i < geometry.size();)
            {
                const uint32_t command = uint32_t(geometry[i] & 7), count = uint32_t(geometry[i] >> 3);
                ++i;
                if (command == 1 || command == 2)
                {
                    for (uint32_t k = 0; k < count && i + 1 < geometry.size(); ++k, i += 2)
                    {
                        x += Zigzag(geometry[i]);
                        y += Zigzag(geometry[i + 1]);
                        if (command == 1)
                            f.parts.emplace_back();
                        if (!f.parts.empty())
                            f.parts.back().push_back({x, y});
                    }
                }
                else if (command != 7)
                    break;
            }
            out.features.push_back(std::move(f));
        }
        result.push_back(std::move(out));
    }
    return result;
}

double SignedArea(const Ring& ring)
{
    double area = 0;
    for (size_t i = 0; i < ring.size(); ++i)
    {
        const auto& a = ring[i];
        const auto& b = ring[(i + 1) % ring.size()];
        area += double(a.first) * double(b.second) - double(b.first) * double(a.second);
    }
    return area * .5;
}

std::pair<double, double> ToGeo(int z, uint32_t x, uint32_t y, double extent, double px, double py)
{
    const double n = double(1u << z);
    const double mx = (x + px / extent) / n, my = (y + py / extent) / n;
    return {std::atan(std::sinh(Pi * (1.0 - 2.0 * my))) * 180.0 / Pi, mx * 360.0 - 180.0};
}
int TileX(int z, double longitude)
{
    const double n = double(1 << z);
    return int(std::floor((longitude + 180.0) / 360.0 * n));
}
int TileY(int z, double latitude)
{
    const double n = double(1 << z);
    const double r = latitude * Pi / 180.0;
    return int(std::floor((1.0 - std::asinh(std::tan(r)) / Pi) * 0.5 * n));
}
} // namespace Poseidon::EarthMvt
