// A3-ROADS: Arma 3 / Arma 2 Terrain Builder roads as generated road ways (RoadWays.cpp).
//
// An Arma 3 world does not place its roads as P3D pieces: Terrain Builder exports them as an
// ESRI shapefile (`<map>\data\roads\roads.shp` + `.dbf`) next to a `RoadsLib.cfg` that maps each
// polyline's `ID` to a road type (width, straight texture, end texture, RVMAT), and the engine
// drapes them over the terrain at run time. Stratis ships them in map_stratis_data.pbo; the WRP
// itself only carries the bridge and runway pieces in its road net. Nothing here read them, so an
// Arma 3 world had no roads at all.
//
// They are exactly what the `.ways` sidecar describes -- polylines with a width and a texture,
// draped on the terrain -- so they are converted to the same RoadWayDefinition records and go
// through the same ribbon, AI road-net and surface code. Coordinates: Terrain Builder writes
// eastings with its 200 000 m false origin (Stratis: x 201 712..206 601); the offset is taken off
// whenever the data lies outside the world and the shifted data inside it.
#include <Poseidon/World/Terrain/Roads.hpp>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
namespace
{
int32_t ReadI32BE(const unsigned char* p)
{
    return static_cast<int32_t>((uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3]);
}
int32_t ReadI32LE(const unsigned char* p)
{
    return static_cast<int32_t>(uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24));
}
double ReadF64LE(const unsigned char* p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i)
        v = (v << 8) | p[i];
    double d;
    std::memcpy(&d, &v, sizeof(d));
    return d;
}

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// RoadsLib.cfg is a plain config: `class Road0001 { width = 14; mainStrTex = "..."; ... };`. The type number is
// the class name's trailing digits. A hand reader, not the ParamFile: the file is loose text in the map's data
// folder and every key that matters is a plain `name = value;`.
std::map<int, ArmaRoadType> ReadRoadsLib(const std::string& text)
{
    std::map<int, ArmaRoadType> types;
    size_t pos = 0;
    while ((pos = text.find("class", pos)) != std::string::npos)
    {
        size_t p = pos + 5;
        while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p])))
            ++p;
        size_t nameEnd = p;
        while (nameEnd < text.size() && (std::isalnum(static_cast<unsigned char>(text[nameEnd])) || text[nameEnd] == '_'))
            ++nameEnd;
        const std::string name = text.substr(p, nameEnd - p);
        const size_t open = text.find('{', nameEnd);
        pos = nameEnd;
        if (open == std::string::npos)
            break;
        size_t digits = name.size();
        while (digits > 0 && std::isdigit(static_cast<unsigned char>(name[digits - 1])))
            --digits;
        if (digits == name.size())
            continue; // RoadTypesLibrary itself, or a class without a number
        const size_t close = text.find('}', open);
        if (close == std::string::npos)
            break;
        const std::string body = text.substr(open + 1, close - open - 1);
        ArmaRoadType type;
        const auto value = [&body](const char* key) -> std::string
        {
            const std::string lowered = Lower(body);
            size_t k = 0;
            const std::string needle = Lower(key);
            while ((k = lowered.find(needle, k)) != std::string::npos)
            {
                const bool startOk = k == 0 || !(std::isalnum(static_cast<unsigned char>(lowered[k - 1])) || lowered[k - 1] == '_');
                size_t e = k + needle.size();
                while (e < lowered.size() && std::isspace(static_cast<unsigned char>(lowered[e])))
                    ++e;
                if (startOk && e < lowered.size() && lowered[e] == '=')
                {
                    size_t v = e + 1;
                    while (v < body.size() && std::isspace(static_cast<unsigned char>(body[v])))
                        ++v;
                    size_t end = body.find(';', v);
                    std::string out = body.substr(v, end == std::string::npos ? std::string::npos : end - v);
                    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
                        out.pop_back();
                    if (out.size() >= 2 && out.front() == '"' && out.back() == '"')
                        out = out.substr(1, out.size() - 2);
                    return out;
                }
                k = e;
            }
            return {};
        };
        type.width = static_cast<float>(std::atof(value("width").c_str()));
        type.texture = value("mainStrTex");
        type.material = value("mainMat");
        if (type.width > 0.0f && !type.texture.empty())
            types[std::atoi(name.c_str() + digits)] = type;
        pos = close;
    }
    return types;
}

// The numeric `ID` column of a dBASE III table, one entry per record (-1 where it does not parse).
std::vector<int> ReadDbfIds(const std::string& dbf)
{
    std::vector<int> ids;
    if (dbf.size() < 32)
        return ids;
    const auto* b = reinterpret_cast<const unsigned char*>(dbf.data());
    const uint32_t records = uint32_t(b[4]) | (uint32_t(b[5]) << 8) | (uint32_t(b[6]) << 16) | (uint32_t(b[7]) << 24);
    const size_t headerLen = size_t(b[8]) | (size_t(b[9]) << 8);
    const size_t recordLen = size_t(b[10]) | (size_t(b[11]) << 8);
    size_t offset = 1; // the deletion flag
    size_t idOffset = 0, idLen = 0;
    for (size_t f = 32; f + 32 <= dbf.size() && b[f] != 0x0D && f < headerLen; f += 32)
    {
        char name[12] = {};
        std::memcpy(name, b + f, 11);
        const size_t len = b[f + 16];
        if (Lower(name) == "id")
        {
            idOffset = offset;
            idLen = len;
        }
        offset += len;
    }
    if (idLen == 0 || recordLen == 0)
        return ids;
    for (uint32_t r = 0; r < records; ++r)
    {
        const size_t at = headerLen + size_t(r) * recordLen;
        if (at + recordLen > dbf.size())
            break;
        const std::string field(dbf.data() + at + idOffset, idLen);
        char* end = nullptr;
        const long v = std::strtol(field.c_str(), &end, 10);
        ids.push_back(end != field.c_str() ? static_cast<int>(v) : -1);
    }
    return ids;
}
} // namespace

std::map<int, ArmaRoadType> ReadArmaRoadsLib(const std::string& text)
{
    return ReadRoadsLib(text);
}

bool ReadArmaRoadShapefile(const std::string& shp, const std::string& dbf, const std::string& roadsLib,
                           float worldSize, std::unordered_map<long long, Vector3>& nodes,
                           std::vector<RoadWayDefinition>& ways, ArmaRoadShapeStats& stats)
{
    stats = {};
    const std::map<int, ArmaRoadType> types = ReadRoadsLib(roadsLib);
    const std::vector<int> ids = ReadDbfIds(dbf);
    if (shp.size() < 100 || types.empty() || !(worldSize > 0.0f))
        return false;
    const auto* b = reinterpret_cast<const unsigned char*>(shp.data());
    if (ReadI32BE(b) != 9994)
        return false;
    const size_t fileLen = std::min(shp.size(), size_t(ReadI32BE(b + 24)) * 2);

    // Records first, so the false origin can be decided from all of them.
    struct Part
    {
        int type;
        std::vector<std::pair<double, double>> points;
    };
    std::vector<Part> parts;
    double minX = 1e300, maxX = -1e300, minZ = 1e300, maxZ = -1e300;
    size_t at = 100;
    int record = 0;
    while (at + 12 <= fileLen)
    {
        const size_t contentLen = size_t(ReadI32BE(b + at + 4)) * 2;
        const size_t content = at + 8;
        at = content + contentLen;
        if (at > fileLen)
            return false;
        const int index = record++;
        ++stats.records;
        const int32_t shapeType = ReadI32LE(b + content);
        if (shapeType == 0)
            continue; // null shape
        if (shapeType != 3 && shapeType != 13 && shapeType != 23)
        {
            ++stats.skipped; // only polylines are roads
            continue;
        }
        if (contentLen < 44)
            return false;
        const int32_t numParts = ReadI32LE(b + content + 36);
        const int32_t numPoints = ReadI32LE(b + content + 40);
        if (numParts < 1 || numPoints < 2 || numParts > numPoints ||
            44 + size_t(numParts) * 4 + size_t(numPoints) * 16 > contentLen)
            return false;
        const int id = index < static_cast<int>(ids.size()) ? ids[index] : -1;
        if (!types.count(id))
        {
            ++stats.skipped; // a road type RoadsLib does not define
            continue;
        }
        const unsigned char* partIndex = b + content + 44;
        const unsigned char* points = partIndex + size_t(numParts) * 4;
        for (int32_t p = 0; p < numParts; ++p)
        {
            const int32_t first = ReadI32LE(partIndex + 4 * p);
            const int32_t last = p + 1 < numParts ? ReadI32LE(partIndex + 4 * (p + 1)) : numPoints;
            if (first < 0 || last > numPoints || first >= last)
                return false;
            Part part{id, {}};
            for (int32_t k = first; k < last; ++k)
            {
                const double x = ReadF64LE(points + size_t(k) * 16), z = ReadF64LE(points + size_t(k) * 16 + 8);
                if (!std::isfinite(x) || !std::isfinite(z))
                    return false;
                minX = std::min(minX, x), maxX = std::max(maxX, x), minZ = std::min(minZ, z), maxZ = std::max(maxZ, z);
                part.points.emplace_back(x, z);
            }
            parts.push_back(std::move(part));
        }
    }
    if (parts.empty())
        return false;

    // Terrain Builder's false origin: 200 000 m on the easting by default.
    constexpr double kFalseOrigin = 200000.0;
    const auto originOf = [worldSize](double lo, double hi)
    {
        const bool inside = lo >= -1.0 && hi <= worldSize + 1.0;
        const bool shifted = lo - kFalseOrigin >= -1.0 && hi - kFalseOrigin <= worldSize + 1.0;
        return !inside && shifted ? kFalseOrigin : 0.0;
    };
    const double ox = originOf(minX, maxX), oz = originOf(minZ, maxZ);
    stats.originX = static_cast<float>(ox);
    stats.originZ = static_cast<float>(oz);

    // Shared nodes: coincident points (to 1 cm) are one node, so junctions connect.
    std::unordered_map<long long, long long> nodeOfSpot;
    long long nextNode = 1;
    const auto nodeAt = [&](float x, float z)
    {
        const long long key = (static_cast<long long>(std::llround(x * 100.0)) << 32) ^
                              static_cast<long long>(static_cast<uint32_t>(std::llround(z * 100.0)));
        auto it = nodeOfSpot.find(key);
        if (it != nodeOfSpot.end())
            return it->second;
        const long long id = nextNode++;
        nodeOfSpot.emplace(key, id);
        nodes.emplace(id, Vector3(x, 0, z));
        return id;
    };
    // Chunks the generator accepts (a way of <= 16 000 ribbon rows at 0.5 m, <= 4096 nodes).
    constexpr size_t kMaxNodes = 256;
    constexpr float kMaxLength = 2000.0f;
    for (const Part& part : parts)
    {
        const ArmaRoadType& type = types.at(part.type);
        RoadWayDefinition way;
        way.width = std::clamp(type.width, 0.5f, 50.0f);
        way.texture = type.texture;
        way.material = type.material;
        float length = 0.0f;
        float lastX = 0.0f, lastZ = 0.0f;
        const auto flush = [&](bool keepLast)
        {
            if (way.nodes.size() >= 2)
            {
                ways.push_back(way);
                ++stats.ways;
            }
            const long long tail = way.nodes.empty() ? 0 : way.nodes.back();
            way.nodes.clear();
            length = 0.0f;
            if (keepLast && tail != 0)
                way.nodes.push_back(tail);
        };
        for (const auto& point : part.points)
        {
            const float x = static_cast<float>(point.first - ox), z = static_cast<float>(point.second - oz);
            if (!(x >= 0.0f && z >= 0.0f && x < worldSize && z < worldSize))
            {
                ++stats.pointsOutside;
                flush(false); // the road leaves the map: end the way here
                continue;
            }
            if (!way.nodes.empty())
            {
                const float step = std::hypot(x - lastX, z - lastZ);
                if (step < 0.01f)
                    continue; // a repeated point
                if (way.nodes.size() >= kMaxNodes || length + step > kMaxLength)
                    flush(true);
                length += step;
            }
            way.nodes.push_back(nodeAt(x, z));
            lastX = x, lastZ = z;
        }
        flush(false);
    }
    stats.nodes = static_cast<int>(nodes.size());
    return !ways.empty();
}

} // namespace Poseidon
