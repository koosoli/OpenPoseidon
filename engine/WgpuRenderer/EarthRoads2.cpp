// EARTH-ROADS2: OSM roads as cross-sectioned ribbons (EarthRoads2.hpp). Built on the feature worker.
#include "EarthRoads2.hpp"
#include <Poseidon/World/Terrain/EarthFrame.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace Poseidon::EarthRoads2
{
namespace
{
// per class: lane width, default lanes, carriageway height over the ground (bigger roads on top where they overlap,
// so a junction never fights), paint (1 edge lines, 2 centre line, 4 lane lines), sidewalks by default
struct Info
{
    float laneWidth;
    uint8_t lanes;
    float lift;
    uint8_t marks;
    bool walks;
};
constexpr Info Infos[ClassCount] = {
    {3.75f, 2, .13f, 1 | 4, false},     // motorway (one carriageway a way)
    {3.5f, 2, .12f, 1 | 2 | 4, false},  // trunk
    {3.25f, 2, .11f, 1 | 2 | 4, false}, // primary
    {3.25f, 2, .10f, 1 | 2 | 4, false}, // secondary
    {3.0f, 2, .09f, 2 | 4, false},      // tertiary
    {2.75f, 2, .085f, 0, false},        // unclassified
    {2.75f, 2, .08f, 0, true},          // residential, living street
    {3.0f, 1, .07f, 0, false},          // service
    {1.25f, 1, .05f, 0, false},         // footway (half width)
    {1.25f, 1, .06f, 0, false},         // track (half width)
};
constexpr float KerbHeight = .12f, FadeLift = .025f, DropLift = .035f;
// Surface kinds the shader tells apart (binormal.z = kind + 8 inner + 64 lanes + 1024 marks)
enum Kind : uint32_t
{
    Asphalt = 0,
    Kerb = 1,
    Paving = 2,
    Unpaved = 3,
    Fade = 4,
    Pavers = 5
};

bool Yes(const char* v) { return !std::strcmp(v, "yes") || !std::strcmp(v, "1") || !std::strcmp(v, "true"); }
double Number(const char* v, double fallback, double low, double high)
{
    char* end = nullptr;
    const double n = std::strtod(v, &end);
    while (end && *end == ' ')
        ++end;
    return end && end != v && (!*end || std::string(end) == "m") && std::isfinite(n) && n >= low && n <= high ? n
                                                                                                           : fallback;
}
// 0 none, 1 kerb only, 2 sidewalk; -1 unknown
int Walk(const char* v)
{
    if (!*v)
        return -1;
    if (!std::strcmp(v, "separate"))
        return 1;
    if (!std::strcmp(v, "no") || !std::strcmp(v, "none"))
        return 0;
    return 2;
}

float Height(const EarthBuildingStream::Ground& g, double px, double pz)
{
    const double x = (px - g.x) / g.grid, z = (pz - g.z) / g.grid;
    if (x < 0 || z < 0 || x > 256 || z > 256)
        throw std::out_of_range("outside resident ground");
    const int ix = std::min(255, int(x)), iz = std::min(255, int(z));
    const float a = g.heights[iz * 257 + ix], b = g.heights[iz * 257 + ix + 1], c = g.heights[(iz + 1) * 257 + ix],
                d = g.heights[(iz + 1) * 257 + ix + 1];
    const double fx = x - ix, fz = z - iz;
    // the resident terrain's own triangles ({a,c,b,b,c,d}), as EarthFeatureStream's ribbons
    const float y = float(fx + fz <= 1 ? a + (b - a) * fx + (c - a) * fz : d + (c - d) * (1 - fx) + (b - d) * (1 - fz));
    if (!std::isfinite(y))
        throw std::out_of_range("invalid ground");
    return y;
}
float Smooth(float e0, float e1, float x)
{
    const float t = std::clamp((x - e0) / (e1 - e0), 0.f, 1.f);
    return t * t * (3 - 2 * t);
}
struct Node
{
    int carDegree = 0, footDegree = 0;
    float carRadius = 0, footRadius = 0;
};
struct Junction
{
    double s;
    float radius;
    bool car;
};
} // namespace

// default on (owner 2026-11-29); =0 switches off
bool Armed() { return !(std::getenv("WGR_EARTH_ROADS2") && std::getenv("WGR_EARTH_ROADS2")[0] == '0') || !(std::getenv("WGR_EARTH_TRAFFIC") && std::getenv("WGR_EARTH_TRAFFIC")[0] == '0'); }
bool On()
{
    const char* v = std::getenv("WGR_EARTH_ROADS2");
    return !(v && v[0] == '0');
}
uint64_t NodeKey(double latitude, double longitude)
{
    const auto a = uint64_t(uint32_t(int32_t(std::llround(latitude * 1e7))));
    const auto b = uint64_t(uint32_t(int32_t(std::llround(longitude * 1e7))));
    return (a << 32) | b;
}

bool Classify(const std::function<const char*(const char*)>& tag, Pending& out)
{
    const std::string h = tag("highway"), surface = tag("surface");
    const bool dirt = surface == "unpaved" || surface == "gravel" || surface == "dirt" || surface == "ground" ||
                      surface == "sand" || surface == "grass" || surface == "earth" || surface == "fine_gravel" ||
                      surface == "compacted" || surface == "mud" || surface == "woodchips";
    const bool link = h.size() > 5 && h.compare(h.size() - 5, 5, "_link") == 0;
    const std::string base = link ? h.substr(0, h.size() - 5) : h;
    Class c;
    if (base == "motorway") c = Motorway;
    else if (base == "trunk") c = Trunk;
    else if (base == "primary") c = Primary;
    else if (base == "secondary") c = Secondary;
    else if (base == "tertiary") c = Tertiary;
    else if (base == "unclassified" || base == "road") c = Unclassified;
    else if (base == "residential" || base == "living_street") c = Residential;
    else if (base == "service" || base == "busway") c = Service;
    else if (base == "footway" || base == "pedestrian" || base == "cycleway") c = dirt ? Track : Footway;
    else if (base == "path") c = (!dirt && *tag("surface")) ? Footway : Track;
    else if (base == "track" || base == "bridleway") c = Track;
    else return false;
    if (CarClass(c) && dirt)
        c = Track;
    out.cls = c;
    const auto& info = Infos[c];
    const std::string oneway = tag("oneway"), junction = tag("junction");
    out.oneway = Yes(oneway.c_str()) ? 1 : oneway == "-1" ? -1 : 0;
    if (oneway != "no" && (base == "motorway" || (link && c <= Trunk) || junction == "roundabout" || junction == "circular"))
        out.oneway = out.oneway ? out.oneway : 1;
    if (!CarClass(c))
    {
        out.lanes = 1;
        out.oneway = 0;
        const double fallback = base == "pedestrian" ? 6.0 : c == Footway ? 2.5 : base == "track" ? 3.0 : 2.0;
        out.halfWidth = float(Number(tag("width"), fallback, .8, 20) * .5);
        out.kerb[0] = out.kerb[1] = 0;
        return true;
    }
    int lanes = int(Number(tag("lanes"), 0, 1, 8));
    if (!lanes)
        lanes = link ? 1 : out.oneway ? (c <= Primary ? 2 : 1) : info.lanes;
    out.lanes = uint8_t(lanes);
    const double width = Number(tag("width"), 0, 2, 40);
    out.halfWidth = float(width > 0 ? width * .5 : lanes * info.laneWidth * .5);
    if (c == Service && width <= 0)
        out.halfWidth = std::min(out.halfWidth, 1.6f);
    // sidewalks: sidewalk=both/left/right/no/separate, sidewalk:both / :left / :right
    int left = -1, right = -1;
    const std::string all = tag("sidewalk");
    if (all == "both" || all == "yes") left = right = 2;
    else if (all == "left") left = 2, right = 0;
    else if (all == "right") right = 2, left = 0;
    else if (all == "separate") left = right = 1;
    else if (all == "no" || all == "none") left = right = 0;
    if (const int b = Walk(tag("sidewalk:both")); b >= 0) left = right = b;
    if (const int l = Walk(tag("sidewalk:left")); l >= 0) left = l;
    if (const int r = Walk(tag("sidewalk:right")); r >= 0) right = r;
    const int fallback = info.walks ? 2 : 0;
    const bool none = c <= Trunk || c == Service;
    out.kerb[0] = uint8_t(none ? 0 : left >= 0 ? left : fallback);
    out.kerb[1] = uint8_t(none ? 0 : right >= 0 ? right : fallback);
    const char* sw = tag("sidewalk:width");
    out.walk = float(Number(*sw ? sw : tag("sidewalk:both:width"), 2.0, 1.0, 5.0));
    return true;
}

void Build(const std::vector<Pending>& ways, const EarthBuildingStream::Ground& g, Output& out,
           const std::function<bool()>& cancelled)
{
    out = {};
    out.built = true;
    if (g.heights.size() != 257 * 257 || !(g.grid > 0))
        return;
    // the junctions: nodes shared by roads (an end counts once, a node inside a way twice)
    std::unordered_map<uint64_t, Node> nodes;
    nodes.reserve(ways.size() * 8);
    for (const auto& w : ways)
    {
        const float reach = w.halfWidth + (w.kerb[0] || w.kerb[1] ? w.walk : 0.f) + 1.f;
        for (size_t i = 0; i < w.keys.size(); ++i)
        {
            const int degree = i == 0 || i + 1 == w.keys.size() ? 1 : 2;
            auto& n = nodes[w.keys[i]];
            if (CarClass(w.cls))
            {
                n.carDegree += degree;
                n.carRadius = std::max(n.carRadius, reach);
            }
            else if (w.cls == Footway)
            {
                n.footDegree += degree;
                n.footRadius = std::max(n.footRadius, w.halfWidth + .5f);
            }
        }
    }
    // the origin's zoom-19 tile, as TerrainWgpu::BuildEarthMeshes and EngineWgpu::SubmitEarthRoads2 take it
    constexpr double Scale = double(1 << 19);
    const auto mercator = [](double latitude, double longitude, double& mx, double& my) {
        const double lat = std::clamp(latitude, -85.0511287798066, 85.0511287798066) * Earth::Pi / 180.0;
        mx = (longitude + 180.0) / 360.0;
        my = (1.0 - std::asinh(std::tan(lat)) / Earth::Pi) * 0.5;
    };
    const double originLongitude = Earth::WrapLongitude(g.longitude);
    double ox, oy;
    mercator(g.latitude, originLongitude, ox, oy);
    const double refX = std::floor(ox * Scale), refY = std::floor(oy * Scale);
    const auto uvAt = [&](double x, double z) -> WgrVec2 {
        const auto c = Earth::FromLocal(g.latitude, g.longitude, x, z);
        double mx, my;
        mercator(c.latitude, originLongitude + Earth::WrapLongitude(c.longitude - originLongitude), mx, my);
        return {float(mx * Scale - refX), float(my * Scale - refY)};
    };
    auto& V = out.vertices;
    auto& I = out.indices;
    V.reserve(1 << 18);
    I.reserve(1 << 19);
    const double step = std::min(8.0, double(g.grid));

    for (const auto& w : ways)
    {
        if (cancelled && (&w - ways.data()) % 64 == 0 && cancelled())
            return;
        if (I.size() / 3 >= MaxTriangles)
            break;
        const size_t n = w.x.size();
        if (n < 2)
            continue;
        const Info& info = Infos[w.cls];
        const bool car = CarClass(w.cls);
        const float hw = w.halfWidth, lift = info.lift;
        // arc length at the nodes, and the junctions along this way
        std::vector<double> sn(n, 0.0);
        for (size_t i = 1; i < n; ++i)
            sn[i] = sn[i - 1] + std::hypot(w.x[i] - w.x[i - 1], w.z[i] - w.z[i - 1]);
        std::vector<Junction> junctions;
        for (size_t i = 0; i < n; ++i)
        {
            const auto it = nodes.find(w.keys[i]);
            if (it == nodes.end())
                continue;
            if (it->second.carDegree >= 3)
                junctions.push_back({sn[i], it->second.carRadius, true});
            else if (car && it->second.carDegree >= 1 && it->second.footDegree >= 1)
                junctions.push_back({sn[i], it->second.footRadius, false}); // a footway crossing: the kerb drops
        }
        const auto nearJunction = [&](double s) {
            double d = 1e9;
            for (const auto& j : junctions)
                d = std::min(d, std::abs(s - j.s) - j.radius);
            return d;
        };
        // samples: every node, then every `step` metres, every 2 m within reach of a junction
        struct Sample
        {
            double x, z, s, ox, oz; // centre, arc length, offset direction (left, miter-scaled)
            float jCar, jKerb;
        };
        std::vector<Sample> samples;
        samples.reserve(n * 2);
        for (size_t i = 0; i + 1 < n; ++i)
        {
            const double dx = w.x[i + 1] - w.x[i], dz = w.z[i + 1] - w.z[i], length = std::hypot(dx, dz);
            if (length < .05)
                continue;
            const double nx = -dz / length, nz = dx / length; // left of the way
            double t = 0;
            while (t < length - 1e-3)
            {
                Sample a{w.x[i] + dx * t / length, w.z[i] + dz * t / length, sn[i] + t, nx, nz, 0, 0};
                if (t == 0 && i > 0)
                {
                    // the miter at an inner node: the mean of the two normals, scaled so the edges stay parallel
                    const double px = w.x[i] - w.x[i - 1], pz = w.z[i] - w.z[i - 1], pl = std::hypot(px, pz);
                    if (pl > .05)
                    {
                        double mx = nx - pz / pl, mz = nz + px / pl;
                        const double ml = std::hypot(mx, mz);
                        if (ml > 1e-6)
                        {
                            mx /= ml, mz /= ml;
                            const double k = 1.0 / std::max(mx * nx + mz * nz, .5);
                            a.ox = mx * k, a.oz = mz * k;
                        }
                    }
                }
                samples.push_back(a);
                const double near = nearJunction(sn[i] + t);
                t += near < 6.0 ? 2.0 : step;
            }
        }
        {
            const double dx = w.x[n - 1] - w.x[n - 2], dz = w.z[n - 1] - w.z[n - 2], l = std::max(std::hypot(dx, dz), 1e-6);
            samples.push_back({w.x[n - 1], w.z[n - 1], sn[n - 1], -dz / l, dx / l, 0, 0});
        }
        for (auto& a : samples)
            for (const auto& j : junctions)
            {
                const float k = 1.f - Smooth(j.radius, j.radius + 4.f, float(std::abs(a.s - j.s)));
                if (j.car)
                    a.jCar = std::max(a.jCar, k);
                a.jKerb = std::max(a.jKerb, j.car ? k : 1.f - Smooth(j.radius, j.radius + 1.5f, float(std::abs(a.s - j.s))));
            }

        // the cross-section, left (+) then right (-)
        const uint32_t marks = car ? info.marks | (w.oneway ? 8u : 0u) : 0u;
        const uint32_t base = w.cls == Footway ? Pavers : w.cls == Track ? Unpaved : Asphalt;
        const auto code = [&](uint32_t kind, uint32_t inner) { return float(kind + 8 * inner + 64 * w.lanes + 1024 * marks); };
        const float fadeWidth = car ? 1.0f : .6f;
        // a strip: two vertices per sample (a0 at height h0, a1 at h1 across), quads between samples
        struct Strip
        {
            float a0, a1;     // nominal across positions
            int heightMode0, heightMode1; // 0 carriageway, 1 sidewalk top, 2 fade outer, 3 fade inner
            float w0, w1;     // the fade weight
            uint32_t kind, inner;
            bool face;        // a vertical kerb face (normal horizontal)
        };
        std::vector<Strip> strips;
        strips.push_back({hw, -hw, 0, 0, 0, 0, base, base, false});
        for (int side = 0; side < 2; ++side)
        {
            const float sg = side == 0 ? 1.f : -1.f;
            const uint8_t kerb = w.kerb[side];
            float edge = hw;
            uint32_t inner = base;
            if (kerb)
            {
                const float top = kerb == 2 ? w.walk : .3f;
                strips.push_back({sg * hw, sg * hw, 0, 1, 0, 0, Kerb, Kerb, true});
                strips.push_back({sg * hw, sg * (hw + top), 1, 1, 0, 0, kerb == 2 ? Paving : Kerb, Kerb, false});
                edge = hw + top;
                inner = kerb == 2 ? Paving : Kerb;
            }
            strips.push_back({sg * edge, sg * (edge + fadeWidth), kerb ? 1 : 3, 2, 0, 1, Fade, inner, false});
        }
        // the vertices, run by run of samples on the resident ground
        const size_t first = V.size();
        std::vector<uint8_t> valid(samples.size(), 1);
        std::vector<std::array<float, 3>> normals(samples.size(), {0, 1, 0});
        for (size_t k = 0; k < samples.size(); ++k)
        {
            const auto& a = samples[k];
            try
            {
                const float hx = Height(g, a.x + 1, a.z) - Height(g, a.x - 1, a.z);
                const float hz = Height(g, a.x, a.z + 1) - Height(g, a.x, a.z - 1);
                const float l = std::sqrt(hx * hx + 4 + hz * hz);
                normals[k] = {-hx / l, 2 / l, -hz / l};
            }
            catch (const std::out_of_range&)
            {
                valid[k] = 0;
            }
        }
        const auto heightOf = [&](const Sample& a, int mode) {
            switch (mode)
            {
            case 0: return lift;
            case 1: return lift + KerbHeight + (DropLift - lift - KerbHeight) * a.jKerb;
            case 2: return FadeLift;
            default: return lift + (DropLift - lift) * a.jKerb;
            }
        };
        bool emitted = false;
        for (const auto& st : strips)
        {
            uint32_t previous = UINT32_MAX;
            for (size_t k = 0; k < samples.size(); ++k)
            {
                const auto& a = samples[k];
                uint32_t here = UINT32_MAX;
                if (valid[k])
                {
                    try
                    {
                        WgrMeshVertex v[2]{};
                        for (int e = 0; e < 2; ++e)
                        {
                            const float across = e ? st.a1 : st.a0;
                            const double px = a.x + a.ox * across, pz = a.z + a.oz * across;
                            const float y = Height(g, px, pz) + heightOf(a, e ? st.heightMode1 : st.heightMode0);
                            auto& o = v[e];
                            o.pos = {float(px), y, float(pz)};
                            if (st.face)
                            {
                                // the step faces the carriageway: toward the centre line
                                const float sg = across >= 0 ? -1.f : 1.f, l = float(std::hypot(a.ox, a.oz));
                                o.normal = {float(a.ox) * sg / l, 0.f, float(a.oz) * sg / l};
                            }
                            else
                                o.normal = {normals[k][0], normals[k][1], normals[k][2]};
                            o.uv = uvAt(px, pz);
                            o.uv1 = o.uv;
                            o.tangent = {across, float(a.s), a.jCar};
                            o.binormal = {hw, e ? st.w1 : st.w0, code(st.kind, st.inner)};
                        }
                        here = uint32_t(V.size());
                        V.push_back(v[0]);
                        V.push_back(v[1]);
                    }
                    catch (const std::out_of_range&)
                    {
                    }
                }
                if (here != UINT32_MAX && previous != UINT32_MAX)
                {
                    I.insert(I.end(), {previous, here, previous + 1, previous + 1, here, here + 1});
                    emitted = true;
                }
                previous = here;
            }
        }
        if (emitted)
            ++out.ways;
        else
            V.resize(first);
        // the lane graph for the traffic: paved car roads, a way per run of valid samples
        if (car && w.cls != Service)
        {
            TrafficWay t;
            const auto flush = [&](bool atStart, bool atEnd) {
                if (t.x.size() >= 2)
                {
                    t.halfWidth = hw, t.lanes = w.lanes, t.oneway = w.oneway, t.cls = w.cls;
                    t.startKey = atStart ? w.keys.front() : 0;
                    t.endKey = atEnd ? w.keys.back() : 0;
                    out.traffic.push_back(std::move(t));
                }
                t = TrafficWay{};
            };
            bool fromStart = true;
            for (size_t k = 0; k < samples.size(); ++k)
            {
                float y = 0;
                bool ok = valid[k] != 0;
                if (ok)
                {
                    try
                    {
                        y = Height(g, samples[k].x, samples[k].z) + lift;
                    }
                    catch (const std::out_of_range&)
                    {
                        ok = false;
                    }
                }
                if (!ok)
                {
                    flush(fromStart, false);
                    fromStart = false;
                    continue;
                }
                t.x.push_back(float(samples[k].x));
                t.y.push_back(y);
                t.z.push_back(float(samples[k].z));
                t.s.push_back(t.s.empty() ? 0.f
                                          : t.s.back() + float(std::hypot(samples[k].x - samples[k - 1].x,
                                                                          samples[k].z - samples[k - 1].z)));
            }
            flush(fromStart, true);
        }
    }
}
} // namespace Poseidon::EarthRoads2
