// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "EarthVectorTiles.hpp"
#include "EarthMvt.hpp"
#include <Poseidon/World/Terrain/EarthCredits.hpp>

#ifndef POSEIDON_EARTH_STANDALONE_TEST
#include <Poseidon/Foundation/Framework/Log.hpp>
#endif
#include <cjson/cJSON.h>
#include <curl/curl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <thread>

namespace Poseidon
{
namespace
{
constexpr double CellDegrees = 0.02; // EarthBuildingStream::CellDegrees
constexpr size_t MaxElements = 6000; // EarthContentSource::ValidCell / EarthFeatureStream::MaxElements
constexpr size_t MaxBytes = 4 * 1024 * 1024 - 4096;
constexpr size_t MaxLinePoints = 2000;   // EarthFeatureStream::MaxPoints is 2048
constexpr size_t MaxPolygonPoints = 255; // Water/Forest take at most 256 with the closing point

void Note(bool warning, const std::string& text)
{
#ifdef POSEIDON_EARTH_STANDALONE_TEST
    std::fprintf(stderr, "%s %s\n", warning ? "[WARN]" : "[INFO]", text.c_str());
#else
    if (warning)
        LOG_WARN(Graphics, "{}", text);
    else
        LOG_INFO(Graphics, "{}", text);
#endif
}

struct Geo
{
    double lat, lon;
};
struct Rect
{
    double south, west, north, east;
};
using Line = std::vector<Geo>;

// Liang-Barsky against the rectangle, per segment; consecutive inside pieces join into one part.
std::vector<Line> ClipLine(const Line& line, const Rect& r)
{
    std::vector<Line> parts;
    bool open = false;
    for (size_t i = 0; i + 1 < line.size(); ++i)
    {
        const Geo a = line[i], b = line[i + 1];
        double t0 = 0, t1 = 1;
        const double dx = b.lon - a.lon, dy = b.lat - a.lat;
        const double p[4] = {-dx, dx, -dy, dy};
        const double q[4] = {a.lon - r.west, r.east - a.lon, a.lat - r.south, r.north - a.lat};
        bool inside = true;
        for (int k = 0; k < 4 && inside; ++k)
        {
            if (p[k] == 0)
            {
                if (q[k] < 0)
                    inside = false;
                continue;
            }
            const double t = q[k] / p[k];
            if (p[k] < 0)
                t0 = std::max(t0, t);
            else
                t1 = std::min(t1, t);
            if (t0 > t1)
                inside = false;
        }
        if (!inside)
        {
            open = false;
            continue;
        }
        const Geo from{a.lat + dy * t0, a.lon + dx * t0}, to{a.lat + dy * t1, a.lon + dx * t1};
        if (!open || t0 > 0)
        {
            parts.push_back({from});
            open = true;
        }
        parts.back().push_back(to);
        if (t1 < 1)
            open = false;
    }
    return parts;
}

// Sutherland-Hodgman; the ring is open (no repeated first point).
Line ClipPolygon(Line ring, const Rect& r)
{
    const auto edge = [&](int side, const Geo& g)
    {
        switch (side)
        {
        case 0: return g.lon >= r.west;
        case 1: return g.lon <= r.east;
        case 2: return g.lat >= r.south;
        default: return g.lat <= r.north;
        }
    };
    const auto cross = [&](int side, const Geo& a, const Geo& b)
    {
        double t = 0;
        switch (side)
        {
        case 0: t = (r.west - a.lon) / (b.lon - a.lon); break;
        case 1: t = (r.east - a.lon) / (b.lon - a.lon); break;
        case 2: t = (r.south - a.lat) / (b.lat - a.lat); break;
        default: t = (r.north - a.lat) / (b.lat - a.lat); break;
        }
        Geo g{a.lat + (b.lat - a.lat) * t, a.lon + (b.lon - a.lon) * t};
        // exactly on the edge, so the pieces either side of a cell or tile border meet
        if (side == 0) g.lon = r.west;
        if (side == 1) g.lon = r.east;
        if (side == 2) g.lat = r.south;
        if (side == 3) g.lat = r.north;
        return g;
    };
    for (int side = 0; side < 4 && !ring.empty(); ++side)
    {
        Line out;
        for (size_t i = 0; i < ring.size(); ++i)
        {
            const Geo& a = ring[(i + ring.size() - 1) % ring.size()];
            const Geo& b = ring[i];
            const bool ina = edge(side, a), inb = edge(side, b);
            if (inb)
            {
                if (!ina)
                    out.push_back(cross(side, a, b));
                out.push_back(b);
            }
            else if (ina)
                out.push_back(cross(side, a, b));
        }
        ring = std::move(out);
    }
    return ring;
}

void Dedupe(Line& line)
{
    Line out;
    for (const auto& g : line)
        if (out.empty() || std::abs(g.lat - out.back().lat) >= 2e-7 || std::abs(g.lon - out.back().lon) >= 2e-7)
            out.push_back(g);
    line = std::move(out);
}

// Douglas-Peucker on an open polyline, in degrees scaled by cos(latitude) on longitude.
void Simplify(const Line& in, size_t a, size_t b, double tolerance, double kx, std::vector<bool>& keep)
{
    if (b <= a + 1)
        return;
    double worst = -1;
    size_t at = a;
    const double ax = in[a].lon * kx, ay = in[a].lat, bx = in[b].lon * kx, by = in[b].lat;
    const double dx = bx - ax, dy = by - ay, length = std::hypot(dx, dy);
    for (size_t i = a + 1; i < b; ++i)
    {
        const double px = in[i].lon * kx - ax, py = in[i].lat - ay;
        const double d = length > 0 ? std::abs(px * dy - py * dx) / length : std::hypot(px, py);
        if (d > worst)
        {
            worst = d;
            at = i;
        }
    }
    if (worst > tolerance)
    {
        keep[at] = true;
        Simplify(in, a, at, tolerance, kx, keep);
        Simplify(in, at, b, tolerance, kx, keep);
    }
}
// A ring (open) down to `limit` points, by Douglas-Peucker with a growing tolerance from 0.5 m.
Line Reduce(const Line& ring, size_t limit)
{
    if (ring.size() <= limit)
        return ring;
    const double kx = std::cos(ring[0].lat * 3.14159265358979323846 / 180.0);
    Line closed = ring;
    closed.push_back(ring.front());
    for (double tolerance = 0.5 / 111320.0; tolerance < 1.0; tolerance *= 1.6)
    {
        std::vector<bool> keep(closed.size(), false);
        keep.front() = keep.back() = true;
        keep[closed.size() / 2] = true; // a closed ring's ends coincide: split it so both halves keep their shape
        Simplify(closed, 0, closed.size() / 2, tolerance, kx, keep);
        Simplify(closed, closed.size() / 2, closed.size() - 1, tolerance, kx, keep);
        Line out;
        for (size_t i = 0; i + 1 < closed.size(); ++i)
            if (keep[i])
                out.push_back(closed[i]);
        if (out.size() <= limit)
            return out;
    }
    return {};
}

std::string Clean(std::string s)
{
    s.erase(std::remove_if(s.begin(), s.end(), [](char c) { return c == '"' || c == '\\' || uint8_t(c) < 32; }),
            s.end());
    return s.substr(0, 48);
}

uint64_t NumericId(const std::string& id)
{
    uint64_t h = 1469598103934665603ull; // FNV-1a
    for (const char c : id)
    {
        h ^= uint8_t(c);
        h *= 1099511628211ull;
    }
    h &= (uint64_t(1) << 53) - 1;
    return h ? h : 1;
}

enum Priority
{
    Roads,
    Waterways,
    Water,
    Forests,
    Cover,
    Use,
    PriorityCount
};
struct Element
{
    std::string json;
};

using Tags = std::vector<std::pair<std::string, std::string>>;

// OpenMapTiles `transportation` -> OSM highway tags, as the Overpass cells carry them. Empty: not a road we draw.
Tags RoadTags(const std::map<std::string, std::string>& a)
{
    const auto get = [&](const char* k) -> std::string
    {
        auto it = a.find(k);
        return it == a.end() ? std::string() : it->second;
    };
    const std::string cls = get("class"), sub = get("subclass");
    std::string highway;
    if (cls == "motorway" || cls == "trunk" || cls == "primary" || cls == "secondary" || cls == "tertiary")
        highway = get("ramp") == "1" && cls != "tertiary" ? cls + "_link" : cls;
    else if (cls == "minor")
        highway = "residential";
    else if (cls == "raceway")
        highway = "unclassified";
    else if (cls == "service" || cls == "busway")
        highway = "service";
    else if (cls == "track")
        highway = "track";
    else if (cls == "path")
    {
        if (sub == "platform" || sub == "corridor")
            return {};
        highway = sub == "footway" || sub == "cycleway" || sub == "bridleway" || sub == "steps" || sub == "pedestrian"
                      ? sub
                      : "path";
    }
    else
        return {}; // rail, transit, ferry, aerialway ...
    Tags tags{{"highway", highway}};
    const std::string brunnel = get("brunnel");
    if (brunnel == "bridge")
        tags.push_back({"bridge", "yes"});
    else if (brunnel == "tunnel")
        tags.push_back({"tunnel", "yes"});
    if (get("surface") == "unpaved")
        tags.push_back({"surface", "unpaved"});
    if (!get("layer").empty())
        tags.push_back({"layer", Clean(get("layer"))});
    if (get("oneway") == "1" || get("oneway") == "-1")
        tags.push_back({"oneway", get("oneway") == "1" ? "yes" : "-1"});
    if (!get("service").empty())
        tags.push_back({"service", Clean(get("service"))});
    return tags;
}

void Emit(std::vector<Element>& out, const std::string& key, const Tags& tags, const Line& points,
          const std::vector<Line>& holes = {})
{
    std::string json = "{\"type\":\"way\",\"id\":" + std::to_string(NumericId(key)) + ",\"tags\":{";
    for (size_t t = 0; t < tags.size(); ++t)
        json += (t ? ",\"" : "\"") + tags[t].first + "\":\"" + tags[t].second + "\"";
    json += "},\"geometry\":[";
    char buffer[64];
    for (size_t k = 0; k < points.size(); ++k)
    {
        std::snprintf(buffer, sizeof(buffer), "%s{\"lat\":%.7f,\"lon\":%.7f}", k ? "," : "", points[k].lat, points[k].lon);
        json += buffer;
    }
    json += "]";
    // inner rings (a clearing in a wood): an extension key the Overpass cells never carry, read by
    // EarthFeatureStream's forest placement (and ignored by every other reader)
    if (!holes.empty())
    {
        json += ",\"holes\":[";
        for (size_t h = 0; h < holes.size(); ++h)
        {
            json += h ? ",[" : "[";
            for (size_t k = 0; k < holes[h].size(); ++k)
            {
                std::snprintf(buffer, sizeof(buffer), "%s{\"lat\":%.7f,\"lon\":%.7f}", k ? "," : "", holes[h][k].lat,
                              holes[h][k].lon);
                json += buffer;
            }
            json += "]";
        }
        json += "]";
    }
    out.push_back({json + "}"});
}
} // namespace

bool EarthVectorTiles::Enabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("POSEIDON_EARTH_CONTENT_VECTOR");
        return v && *v && std::strcmp(v, "0") != 0;
    }();
    return on;
}

std::vector<std::pair<uint32_t, uint32_t>> EarthVectorTiles::TilesFor(int lat, int lon)
{
    std::vector<std::pair<uint32_t, uint32_t>> tiles;
    const double south = lat * CellDegrees, north = south + CellDegrees, west = lon * CellDegrees,
                 east = west + CellDegrees;
    if (std::abs(south) > 84.0 || std::abs(north) > 84.0)
        return tiles;
    const int n = 1 << Zoom;
    for (int ty = EarthMvt::TileY(Zoom, north - 1e-9); ty <= EarthMvt::TileY(Zoom, south); ++ty)
        for (int tx = EarthMvt::TileX(Zoom, west); tx <= EarthMvt::TileX(Zoom, east - 1e-9); ++tx)
            if (ty >= 0 && ty < n)
                tiles.push_back({uint32_t(((tx % n) + n) % n), uint32_t(ty)});
    return tiles;
}

std::string EarthVectorTiles::CellJson(const std::vector<Tile>& tiles, int lat, int lon, Counts* counts)
{
    Counts local;
    Counts& c = counts ? *counts : local;
    c = {};
    std::vector<Element> groups[PriorityCount];
    const Rect cell{lat * CellDegrees, lon * CellDegrees, (lat + 1) * CellDegrees, (lon + 1) * CellDegrees};
    for (const auto& tile : tiles)
    {
        // the tile without its buffer, intersected with the cell
        const auto nw = EarthMvt::ToGeo(Zoom, tile.x, tile.y, 1, 0, 0), se = EarthMvt::ToGeo(Zoom, tile.x, tile.y, 1, 1, 1);
        // a tile at the antimeridian wraps; the cell's own longitude decides which side it is on
        double west = nw.second, east = se.second;
        while (east < cell.west)
            west += 360, east += 360;
        while (west > cell.east)
            west -= 360, east -= 360;
        const Rect r{std::max(cell.south, se.first), std::max(cell.west, west), std::min(cell.north, nw.first),
                     std::min(cell.east, east)};
        if (!(r.south < r.north && r.west < r.east))
            continue;
        const double shift = west - nw.second;
        const std::string tileKey = std::to_string(tile.x) + "/" + std::to_string(tile.y) + "/";
        for (auto& layer : EarthMvt::Decode(tile.mvt, {"transportation", "waterway", "water", "landcover", "landuse"}))
        {
            size_t index = 0;
            for (const auto& f : layer.features)
            {
                const std::string featureKey = "omt/" + layer.name + "/" + tileKey + std::to_string(index++) + "/";
                const auto geo = [&](const EarthMvt::Ring& part)
                {
                    Line line;
                    line.reserve(part.size());
                    for (const auto& p : part)
                    {
                        const auto g = EarthMvt::ToGeo(Zoom, tile.x, tile.y, layer.extent, double(p.first), double(p.second));
                        line.push_back({g.first, g.second + shift});
                    }
                    return line;
                };
                const auto attr = [&](const char* k) -> std::string
                {
                    auto it = f.attributes.find(k);
                    return it == f.attributes.end() ? std::string() : it->second;
                };
                const auto lines = [&](Priority group, const Tags& tags, size_t& count)
                {
                    int piece = 0;
                    for (const auto& part : f.parts)
                        for (auto& clipped : ClipLine(geo(part), r))
                        {
                            Dedupe(clipped);
                            for (size_t at = 0; clipped.size() >= 2 && at + 1 < clipped.size(); at += MaxLinePoints - 1)
                            {
                                const size_t end = std::min(clipped.size(), at + MaxLinePoints);
                                Emit(groups[group], featureKey + std::to_string(piece++), tags,
                                     Line(clipped.begin() + long(at), clipped.begin() + long(end)));
                                ++count;
                            }
                        }
                };
                const auto polygons = [&](Priority group, const Tags& tags, size_t& count)
                {
                    int piece = 0;
                    const auto prepare = [&](Line ring)
                    {
                        if (ring.size() > 1 && std::abs(ring.front().lat - ring.back().lat) < 1e-12 &&
                            std::abs(ring.front().lon - ring.back().lon) < 1e-12)
                            ring.pop_back();
                        ring = ClipPolygon(std::move(ring), r);
                        Dedupe(ring);
                        if (ring.size() > 1 && std::abs(ring.front().lat - ring.back().lat) < 2e-7 &&
                            std::abs(ring.front().lon - ring.back().lon) < 2e-7)
                            ring.pop_back();
                        return ring.size() < 3 ? Line{} : Reduce(ring, MaxPolygonPoints);
                    };
                    for (size_t pi = 0; pi < f.parts.size(); ++pi)
                    {
                        const auto& part = f.parts[pi];
                        if (part.size() < 3 || EarthMvt::SignedArea(part) <= 0)
                            continue; // a hole: taken with its exterior ring below
                        // the holes that follow this exterior ring (MVT 2.1 order), clipped like it
                        std::vector<Line> holes;
                        for (size_t hi = pi + 1; hi < f.parts.size() && EarthMvt::SignedArea(f.parts[hi]) < 0; ++hi)
                            if (f.parts[hi].size() >= 3)
                                if (Line hole = prepare(geo(f.parts[hi])); hole.size() >= 3)
                                {
                                    hole.push_back(hole.front());
                                    holes.push_back(std::move(hole));
                                }
                        Line ring = geo(part);
                        if (ring.size() > 1 && std::abs(ring.front().lat - ring.back().lat) < 1e-12 &&
                            std::abs(ring.front().lon - ring.back().lon) < 1e-12)
                            ring.pop_back();
                        ring = ClipPolygon(std::move(ring), r);
                        Dedupe(ring);
                        if (ring.size() > 1 && std::abs(ring.front().lat - ring.back().lat) < 2e-7 &&
                            std::abs(ring.front().lon - ring.back().lon) < 2e-7)
                            ring.pop_back();
                        if (ring.size() < 3)
                            continue; // outside this cell or tile
                        ring = Reduce(ring, MaxPolygonPoints);
                        if (ring.size() < 3)
                        {
                            ++c.dropped; // could not be simplified to the builder's limit
                            continue;
                        }
                        ring.push_back(ring.front());
                        if (holes.size() > 64)
                            holes.resize(64);
                        Emit(groups[group], featureKey + std::to_string(piece++), tags, ring, holes);
                        ++count;
                    }
                };
                if (layer.name == "transportation" && f.type == 2)
                {
                    const auto tags = RoadTags(f.attributes);
                    if (!tags.empty())
                        lines(Roads, tags, c.roads);
                }
                else if (layer.name == "waterway" && f.type == 2)
                {
                    const std::string cls = attr("class");
                    if ((cls == "river" || cls == "stream" || cls == "canal" || cls == "drain" || cls == "ditch") &&
                        attr("brunnel") != "tunnel")
                        lines(Waterways, {{"waterway", cls}}, c.waterways);
                }
                else if (layer.name == "water" && f.type == 3)
                {
                    const std::string cls = attr("class");
                    if (cls == "ocean" || attr("brunnel") == "tunnel")
                        continue; // the sea is ours (Tidewater); culverts are not lakes
                    polygons(Water, cls == "river" ? Tags{{"waterway", "riverbank"}} : Tags{{"natural", "water"}},
                             c.water);
                }
                else if (layer.name == "landcover" && f.type == 3)
                {
                    const std::string cls = attr("class"), sub = attr("subclass");
                    if (cls == "wood")
                        polygons(Forests, {{"natural", "wood"}}, c.forests);
                    else if (!cls.empty())
                    {
                        Tags tags{{"landcover", Clean(cls)}};
                        if (!sub.empty())
                            tags.push_back({"landcover:subclass", Clean(sub)});
                        polygons(Cover, tags, c.landcover);
                    }
                }
                else if (layer.name == "landuse" && f.type == 3)
                {
                    const std::string cls = attr("class");
                    if (!cls.empty())
                        polygons(Use, {{"landuse", Clean(cls)}}, c.landuse);
                }
            }
        }
    }
    // the cell budget: roads first, land use last
    std::string json = "{\"source\":\"openfreemap\",\"attribution\":\"";
    json += Attribution;
    json += "\",\"elements\":[";
    size_t written = 0;
    for (auto& group : groups)
        for (auto& e : group)
        {
            if (written >= MaxElements || json.size() + e.json.size() + 4 > MaxBytes)
            {
                ++c.dropped;
                continue;
            }
            json += written++ ? "," : "";
            json += e.json;
        }
    return json + "]}";
}

namespace
{
size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& bytes = *static_cast<std::vector<uint8_t>*>(destination);
    const size_t n = size * count;
    if (bytes.size() + n > 16u * 1024 * 1024)
        return 0;
    bytes.insert(bytes.end(), data, data + n);
    return n;
}
int Progress(void* cancelled, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto& f = *static_cast<const std::function<bool()>*>(cancelled);
    return f && f() ? 1 : 0;
}
// One GET, three tries (this machine loses a share of TLS handshakes); 404/204 are answers, not failures.
bool Get(const std::string& url, std::vector<uint8_t>& bytes, long& status, const std::function<bool()>& cancelled,
         bool loopbackTest)
{
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        if (cancelled && cancelled())
            return false;
        bytes.clear();
        status = 0;
        std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
        if (!curl)
            return false;
        curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, loopbackTest ? "https,http" : "https");
        curl_easy_setopt(curl.get(), CURLOPT_REDIR_PROTOCOLS_STR, "https");
        curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_MAXREDIRS, 3L);
        curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 5000L);
        curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 20000L);
        curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl.get(), CURLOPT_USERAGENT,
                         "OpenPoseidon-EarthVector/1 (+https://github.com/koosoli/OpenPoseidon)");
        curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, Receive);
        curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &bytes);
        curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, Progress);
        curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &cancelled);
        const CURLcode result = curl_easy_perform(curl.get());
        curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
        if (result == CURLE_OK && (status == 200 || status == 204 || status == 404))
            return true;
        if (result == CURLE_OK && status >= 400 && status < 500 && status != 408 && status != 429)
            return false; // a refusal that retrying will not change
        if (attempt < 2)
            for (int waited = 0; waited < 400 * (attempt + 1); waited += 100)
            {
                if (cancelled && cancelled())
                    return false;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
    }
    return false;
}
bool ReadFile(const std::filesystem::path& path, std::vector<uint8_t>& bytes)
{
    std::ifstream input(path, std::ios::binary);
    if (!input)
        return false;
    bytes.assign(std::istreambuf_iterator<char>(input), {});
    return true;
}
void WriteFile(const std::filesystem::path& path, const void* data, size_t size)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    const auto temporary = path.string() + ".part";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        output.write(static_cast<const char*>(data), std::streamsize(size));
        if (!output)
        {
            output.close();
            std::filesystem::remove(temporary, ec);
            return;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec)
        std::filesystem::remove(temporary, ec);
}

std::mutex templateMutex;
std::string templateUrl; // OpenFreeMap's current planet build, {z}/{x}/{y}
bool templateRefreshed = false;
std::atomic<bool> warned{false}, announced{false};

// OpenFreeMap names the current planet build in a TileJSON document; tiles[0] is the template.
bool Template(const std::filesystem::path& cache, const std::function<bool()>& cancelled, bool loopbackTest,
              bool refresh, std::string& url)
{
    std::lock_guard lock(templateMutex);
    if (const char* v = std::getenv("POSEIDON_EARTH_VECTOR_URL"); v && *v)
    {
        url = v;
        return true;
    }
    const auto file = cache / "vector" / "tilejson.txt";
    std::error_code ec;
    if (!refresh && templateUrl.empty())
    {
        std::vector<uint8_t> text;
        if (ReadFile(file, text) && !text.empty() && text.size() < 1024)
        {
            const auto age = std::filesystem::file_time_type::clock::now() - std::filesystem::last_write_time(file, ec);
            if (!ec && age < std::chrono::hours(24 * 7))
                templateUrl.assign(text.begin(), text.end());
        }
    }
    if (refresh && templateRefreshed)
        refresh = false; // once a session
    if (!templateUrl.empty() && !refresh)
    {
        url = templateUrl;
        return true;
    }
    std::vector<uint8_t> bytes;
    long status = 0;
    if (!Get("https://tiles.openfreemap.org/planet", bytes, status, cancelled, loopbackTest) || status != 200)
        return false;
    std::unique_ptr<cJSON, decltype(&cJSON_Delete)> json(
        cJSON_ParseWithLength(reinterpret_cast<const char*>(bytes.data()), bytes.size()), cJSON_Delete);
    const cJSON* tiles = json ? cJSON_GetObjectItemCaseSensitive(json.get(), "tiles") : nullptr;
    const cJSON* first = cJSON_IsArray(tiles) ? cJSON_GetArrayItem(tiles, 0) : nullptr;
    if (!cJSON_IsString(first))
        return false;
    const std::string found = first->valuestring;
    if (found.size() > 512 || found.rfind("https://", 0) != 0 || found.find("{z}") == std::string::npos ||
        found.find("{x}") == std::string::npos || found.find("{y}") == std::string::npos)
        return false;
    templateUrl = found;
    templateRefreshed = templateRefreshed || refresh;
    WriteFile(file, templateUrl.data(), templateUrl.size());
    url = templateUrl;
    return true;
}
std::string Expand(std::string url, uint32_t x, uint32_t y)
{
    const auto replace = [&](const char* token, const std::string& value)
    {
        for (size_t at = url.find(token); at != std::string::npos; at = url.find(token, at + value.size()))
            url.replace(at, std::strlen(token), value);
    };
    replace("{z}", std::to_string(EarthVectorTiles::Zoom));
    replace("{x}", std::to_string(x));
    replace("{y}", std::to_string(y));
    return url;
}
} // namespace

bool EarthVectorTiles::Fetch(const std::filesystem::path& cache, int lat, int lon, const std::function<bool()>& cancelled,
                             std::string& json, bool* downloaded, bool loopbackTest)
{
    if (downloaded)
        *downloaded = false;
    const auto started = std::chrono::steady_clock::now();
    const auto ids = TilesFor(lat, lon);
    if (ids.empty())
        return false;
    std::vector<Tile> tiles(ids.size());
    std::vector<int> fetched(ids.size(), 0); // 0 cached, 1 downloaded, -1 failed
    std::string url;
    bool haveTemplate = false;
    const auto dir = cache / "vector" / std::to_string(Zoom);
    const auto load = [&](size_t i)
    {
        auto& t = tiles[i];
        t.x = ids[i].first;
        t.y = ids[i].second;
        const auto path = dir / (std::to_string(t.x) + "_" + std::to_string(t.y) + ".pbf");
        std::error_code ec;
        if (std::filesystem::exists(path.string() + ".none", ec))
            return;
        std::vector<uint8_t> packed;
        if (ReadFile(path, packed) && !packed.empty())
        {
            if (!EarthMvt::Gunzip(packed, t.mvt))
                t.mvt.clear();
            return;
        }
        fetched[i] = -1;
    };
    for (size_t i = 0; i < ids.size(); ++i)
        load(i);
    // the missing ones over the network, at most four at once
    std::vector<size_t> missing;
    for (size_t i = 0; i < ids.size(); ++i)
        if (fetched[i] == -1)
            missing.push_back(i);
    if (!missing.empty())
    {
        haveTemplate = Template(cache, cancelled, loopbackTest, false, url);
        if (!haveTemplate)
        {
            if (!warned.exchange(true))
                Note(true, "Earth vector tiles: OpenFreeMap is unreachable; roads and forests come from cached "
                           "cells only (tried again each minute per cell)");
            return false;
        }
        for (size_t begin = 0; begin < missing.size(); begin += 4)
        {
            std::vector<std::future<void>> work;
            for (size_t k = begin; k < std::min(missing.size(), begin + 4); ++k)
                work.push_back(std::async(std::launch::async,
                                          [&, i = missing[k]]
                                          {
                                              auto& t = tiles[i];
                                              const auto path =
                                                  dir / (std::to_string(t.x) + "_" + std::to_string(t.y) + ".pbf");
                                              std::vector<uint8_t> bytes;
                                              long status = 0;
                                              std::string u = url;
                                              bool ok = Get(Expand(u, t.x, t.y), bytes, status, cancelled, loopbackTest);
                                              if (ok && status == 404)
                                              {
                                                  // an old planet build is taken down: ask for the current one once
                                                  std::string fresh;
                                                  if (Template(cache, cancelled, loopbackTest, true, fresh) && fresh != u)
                                                      ok = Get(Expand(fresh, t.x, t.y), bytes, status, cancelled,
                                                               loopbackTest);
                                              }
                                              if (!ok)
                                                  return;
                                              if (status == 404 || status == 204 || bytes.empty())
                                              {
                                                  WriteFile(path.string() + ".none", "0", 1); // nothing mapped there
                                                  fetched[i] = 1;
                                                  return;
                                              }
                                              std::vector<uint8_t> mvt;
                                              if (!EarthMvt::Gunzip(bytes, mvt))
                                                  return;
                                              WriteFile(path, bytes.data(), bytes.size());
                                              t.mvt = std::move(mvt);
                                              fetched[i] = 1;
                                          }));
            for (auto& w : work)
                w.get();
            if (cancelled && cancelled())
                return false;
        }
        for (int f : fetched)
            if (f == -1)
            {
                if (!warned.exchange(true))
                    Note(true, "Earth vector tiles: a tile could not be fetched from OpenFreeMap (network); the cell "
                               "is tried again in a minute");
                return false;
            }
        if (downloaded)
            *downloaded = true;
    }
    Counts counts;
    json = CellJson(tiles, lat, lon, &counts);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    EarthStreaming::Credits().Set("1 content", "Roads, water: (c) OpenStreetMap contributors, OpenMapTiles, OpenFreeMap");
    if (!announced.exchange(true))
        Note(false, std::string("Earth vector tiles: OpenFreeMap (OpenMapTiles schema, zoom 14); ") + Attribution);
    char line[320];
    std::snprintf(line, sizeof(line),
                  "Earth vector cell [%d,%d]: %zu tiles (%zu fetched), %zu roads, %zu waterways, %zu water, %zu forests, "
                  "%zu landcover, %zu landuse, %zu dropped, %.0f ms",
                  lat, lon, tiles.size(), missing.size(), counts.roads, counts.waterways, counts.water, counts.forests,
                  counts.landcover, counts.landuse, counts.dropped, ms);
    Note(false, line);
    return true;
}
} // namespace Poseidon
