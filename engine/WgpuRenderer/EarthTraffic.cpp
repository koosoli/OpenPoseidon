// SPDX-License-Identifier: GPL-3.0-or-later
// EARTH-TRAFFIC: see EarthTraffic.hpp. The car bodies are a reduced port of SmartImposter's `car` (src/city.rs,
// (c) 2026 SamG-Coder, MIT; THIRD_PARTY_NOTICES.md): a body prism with its ends rounded off, a raked glasshouse with a
// paint roof, lamps, bumpers and four wheels; six archetypes (compact, sedan, SUV, pickup, van, bus).
#include "RendererOwnerCheck.hpp" // thread-role check on direct wgr_* calls
#include "EarthTraffic.hpp"
#include "EngineWgpu.hpp"
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Frame/PresentationSnapshot.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <random>
#include <map>
#include <tuple>
#include <unordered_map>

namespace Poseidon
{
namespace
{
using namespace EarthRoads2;
constexpr int Kinds = 6, Paints = 8;
constexpr float Tick = 0.05f, DrawRange = 1000.f, SimRange = 1150.f, FillNear = 750.f;
// archetypes: length, width, height, glasshouse style (city.rs: 0 car, 1 SUV, 2 pickup, 3 van, 4 bus)
constexpr float Dims[Kinds][3] = {{4.0f, 1.75f, 1.45f}, {4.75f, 1.82f, 1.45f}, {4.85f, 1.95f, 1.75f},
                                  {5.6f, 2.0f, 1.85f},  {5.2f, 2.0f, 2.15f},   {12.0f, 2.55f, 3.1f}};
constexpr int Style[Kinds] = {0, 0, 1, 2, 3, 4};
// palette texels: 0..7 paints, 8 glass, 9 tyres and trim, 10 rims, 11 head lamp, 12 tail lamp
constexpr uint8_t PaletteRgba[16][4] = {
    {232, 233, 230, 255}, {168, 170, 174, 255}, {24, 25, 28, 255},  {72, 74, 78, 255},
    {32, 56, 108, 255},   {148, 26, 26, 255},   {36, 70, 52, 255},  {188, 174, 140, 255},
    {18, 22, 26, 255},    {20, 20, 21, 255},    {150, 152, 155, 255}, {250, 246, 225, 255},
    {210, 20, 16, 255},   {0, 0, 0, 255},       {0, 0, 0, 255},      {0, 0, 0, 255}};
// per class: car spacing per lane (m), speed (m/s)
float Spacing(Class c)
{
    switch (c)
    {
    case Motorway: return 55.f;
    case Trunk: return 65.f;
    case Primary: return 55.f;
    case Secondary: return 75.f;
    case Tertiary: return 110.f;
    case Unclassified: return 200.f;
    default: return 260.f;
    }
}
float Speed(Class c)
{
    switch (c)
    {
    case Motorway: return 33.f;
    case Trunk: return 25.f;
    case Primary: return 14.f;
    case Secondary: return 13.9f;
    case Tertiary: return 13.f;
    case Unclassified: return 11.f;
    default: return 8.3f;
    }
}

struct Builder
{
    std::vector<WgrMeshVertex> v;
    std::vector<uint32_t> i;
    static WgrVec2 Texel(int t) { return {(float(t) + .5f) / 16.f, .5f}; }
    void Tri(WgrVec3 a, WgrVec3 b, WgrVec3 c, int texel)
    {
        const float ux = b.x - a.x, uy = b.y - a.y, uz = b.z - a.z, vx = c.x - a.x, vy = c.y - a.y, vz = c.z - a.z;
        float nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const float l = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (l < 1e-9f)
            return;
        nx /= l, ny /= l, nz /= l;
        const auto base = uint32_t(v.size());
        for (const auto& p : {a, b, c})
        {
            WgrMeshVertex o{};
            o.pos = p;
            o.normal = {nx, ny, nz};
            o.uv = o.uv1 = Texel(texel);
            v.push_back(o);
        }
        i.insert(i.end(), {base, base + 1, base + 2});
    }
    void Quad(WgrVec3 a, WgrVec3 b, WgrVec3 c, WgrVec3 d, int texel)
    {
        Tri(a, b, c, texel);
        Tri(a, c, d, texel);
    }
    void Box(WgrVec3 lo, WgrVec3 hi, int texel, bool bottom = false)
    {
        const WgrVec3 p[8] = {{lo.x, lo.y, lo.z}, {hi.x, lo.y, lo.z}, {hi.x, lo.y, hi.z}, {lo.x, lo.y, hi.z},
                              {lo.x, hi.y, lo.z}, {hi.x, hi.y, lo.z}, {hi.x, hi.y, hi.z}, {lo.x, hi.y, hi.z}};
        Quad(p[4], p[7], p[6], p[5], texel); // top
        if (bottom)
            Quad(p[0], p[1], p[2], p[3], texel);
        Quad(p[0], p[4], p[5], p[1], texel);
        Quad(p[1], p[5], p[6], p[2], texel);
        Quad(p[2], p[6], p[7], p[3], texel);
        Quad(p[3], p[7], p[4], p[0], texel);
    }
    // a prism of the ring (x, z) from y0 to y1, with its top
    void Prism(const std::vector<std::array<float, 2>>& ring, float y0, float y1, int texel)
    {
        const size_t n = ring.size();
        for (size_t k = 0; k < n; ++k)
        {
            const auto& a = ring[k];
            const auto& b = ring[(k + 1) % n];
            Quad({a[0], y0, a[1]}, {b[0], y0, b[1]}, {b[0], y1, b[1]}, {a[0], y1, a[1]}, texel);
        }
        for (size_t k = 1; k + 1 < n; ++k)
            Tri({ring[0][0], y1, ring[0][1]}, {ring[k + 1][0], y1, ring[k + 1][1]}, {ring[k][0], y1, ring[k][1]}, texel);
    }
};
// city.rs `car`, reduced: x forward, y up, z across
void BuildCar(Builder& body, Builder& lamps, int kind, int paint)
{
    const float len = Dims[kind][0], wid = Dims[kind][1], hgt = Dims[kind][2];
    const int style = Style[kind];
    const float hl = len * .5f, hw = wid * .5f, sill = .32f, belt = style == 4 ? 1.1f : hgt * .58f;
    body.Prism({{-hl, -hw + .12f}, {-hl + .15f, -hw}, {hl - .3f, -hw}, {hl, -hw + .2f}, {hl, hw - .2f}, {hl - .3f, hw},
                {-hl + .15f, hw}, {-hl, hw - .12f}},
               sill, belt, paint);
    float x0, x1;
    switch (style)
    {
    case 0: x0 = -hl * .55f, x1 = hl * .25f; break;
    case 1: x0 = -hl * .8f, x1 = hl * .35f; break;
    case 2: x0 = -hl * .1f, x1 = hl * .4f; break;
    case 3: x0 = -hl * .95f, x1 = hl * .55f; break;
    default: x0 = -hl * .97f, x1 = hl * .97f; break;
    }
    const float top = hgt - .05f, inset = style == 4 ? .02f : .12f;
    const float rakes[5][3] = {{1.0f, .7f, .24f}, {.8f, .35f, .2f}, {.65f, .1f, .18f}, {.95f, .12f, .15f}, {.12f, .05f, .02f}};
    const float rf = rakes[style][0], rr = rakes[style][1], tumble = rakes[style][2];
    const float zb = hw - inset, zt = hw - inset - tumble, xa = x0 + rr, xb = x1 - rf;
    constexpr int Glass = 8;
    body.Quad({x1, belt, -zb}, {x1, belt, zb}, {xb, top, zt}, {xb, top, -zt}, Glass); // windscreen
    body.Quad({x0, belt, zb}, {x0, belt, -zb}, {xa, top, -zt}, {xa, top, zt}, Glass); // rear window
    body.Quad({x0, belt, -zb}, {x1, belt, -zb}, {xb, top, -zt}, {xa, top, -zt}, Glass);
    body.Quad({x1, belt, zb}, {x0, belt, zb}, {xa, top, zt}, {xb, top, zt}, Glass);
    body.Quad({xa, top, -zt}, {xb, top, -zt}, {xb, top, zt}, {xa, top, zt}, paint); // roof
    // a pickup's bed: dark, at its top
    if (style == 2)
        body.Box({-hl + .05f, belt - .06f, -hw + .08f}, {x0 - .1f, belt + .01f, hw - .08f}, 9);
    // bumpers
    body.Box({hl - .1f, sill - .05f, -hw + .15f}, {hl + .05f, sill + .18f, hw - .15f}, 9);
    body.Box({-hl - .05f, sill - .05f, -hw + .15f}, {-hl + .1f, sill + .18f, hw - .15f}, 9);
    // wheels: tyres a little proud of the body, a silver rim face
    const float r = style == 4 ? .5f : .34f;
    for (const float x : {-hl * .68f, hl * .62f})
        for (const float zs : {-1.f, 1.f})
        {
            const float z = zs * (hw - .12f);
            body.Box({x - r, 0.f, z - .13f}, {x + r, 2 * r, z + .13f}, 9);
            const float face = zs * (hw + .015f);
            body.Box({x - r * .6f, r * .4f, face - .01f}, {x + r * .6f, r * 1.6f, face + .01f}, 10);
        }
    // lamps: their own mesh, an emitter at night
    const float ly = belt - .22f;
    for (const float zs : {-1.f, 1.f})
    {
        const float z = zs * (hw - .4f);
        lamps.Box({hl - .05f, ly, z - .25f}, {hl + .03f, ly + .14f, z + .25f}, 11);
        lamps.Box({-hl - .03f, ly, z - .22f}, {-hl + .05f, ly + .16f, z + .22f}, 12);
    }
}

// --- the simulation (worker thread) ---------------------------------------------------------------------------------
struct Lane
{
    uint32_t way;
    int8_t dir;     // +1 along the way, -1 against
    uint8_t index;  // counted from the centre line (one way: from the right)
    float across;   // offset from the centre line (left +)
};
struct Car
{
    uint32_t lane;
    float p;   // progress along the lane (m)
    float v, vmax, length;
    uint8_t kind, paint;
};
struct Sim
{
    std::vector<TrafficWay> ways;
    std::vector<Lane> lanes;
    std::vector<uint32_t> firstLane;  // per way: its lanes, forward then backward
    std::vector<uint8_t> forward, backward;
    std::unordered_multimap<uint64_t, std::pair<uint32_t, bool>> ends; // node -> (way, at its start)
    std::vector<Car> cars;
    std::mt19937 rng{20261129};

    float Length(uint32_t w) const { return ways[w].s.back(); }
    void Lanes()
    {
        lanes.clear();
        firstLane.assign(ways.size(), 0);
        forward.assign(ways.size(), 0);
        backward.assign(ways.size(), 0);
        ends.clear();
        for (uint32_t w = 0; w < ways.size(); ++w)
        {
            const auto& way = ways[w];
            firstLane[w] = uint32_t(lanes.size());
            const int n = std::max<int>(1, way.lanes);
            const float hw = way.halfWidth;
            if (way.oneway)
            {
                const float lw = 2 * hw / n;
                for (int k = 0; k < n; ++k)
                    lanes.push_back({w, way.oneway, uint8_t(k), way.oneway > 0 ? -hw + lw * (k + .5f) : hw - lw * (k + .5f)});
                (way.oneway > 0 ? forward : backward)[w] = uint8_t(n);
            }
            else
            {
                const int nf = std::max(1, n / 2), nb = std::max(1, n - nf);
                const float lw = std::max(hw / std::max(nf, nb), 1.4f);
                for (int k = 0; k < nf; ++k)
                    lanes.push_back({w, 1, uint8_t(k), -std::min(lw * (k + .5f), hw - .9f)});
                for (int k = 0; k < nb; ++k)
                    lanes.push_back({w, -1, uint8_t(k), std::min(lw * (k + .5f), hw - .9f)});
                forward[w] = uint8_t(nf), backward[w] = uint8_t(nb);
            }
            if (way.startKey)
                ends.emplace(way.startKey, std::make_pair(w, true));
            if (way.endKey)
                ends.emplace(way.endKey, std::make_pair(w, false));
        }
    }
    // fill (EARTH-FLICKER, EarthBuildingStream::Hold): keep the cars within reach, add cars only to the lanes that
    // have none, and only where they are not yet drawn (beyond FillNear) -- the whole fleet used to be put down afresh,
    // every car on screen jumping or vanishing at once
    void Spawn(const float camera[3], bool fill = false)
    {
        std::vector<uint8_t> occupied(lanes.size(), 0);
        if (fill)
        {
            std::vector<Car> kept;
            kept.reserve(cars.size());
            for (const auto& c : cars)
            {
                EarthTraffic::Pose o;
                if (c.lane < lanes.size() && PoseOf(c, o) && std::hypot(o.x - camera[0], o.z - camera[2]) < SimRange)
                {
                    kept.push_back(c);
                    occupied[c.lane] = 1;
                }
            }
            cars = std::move(kept);
        }
        else
            cars.clear();
        std::uniform_real_distribution<float> u(0.f, 1.f);
        constexpr uint8_t KindOf[20] = {0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 4, 4, 5};
        constexpr uint8_t PaintOf[16] = {0, 0, 0, 1, 1, 1, 2, 2, 2, 3, 3, 4, 5, 6, 7, 4};
        for (uint32_t l = 0; l < lanes.size(); ++l)
        {
            if (occupied[l])
                continue;
            const auto& way = ways[lanes[l].way];
            const float L = way.s.back(), gap = Spacing(way.cls);
            // the cars only where they can be seen soon: within reach of the camera
            const float mx = way.x[way.x.size() / 2] - camera[0], mz = way.z[way.z.size() / 2] - camera[2];
            if (std::hypot(mx, mz) > SimRange + L * .5f)
                continue;
            for (float p = u(rng) * gap; p < L - 4.f; p += gap * (.5f + u(rng)))
            {
                Car c{};
                c.lane = l;
                c.p = p;
                c.kind = way.cls <= Secondary ? KindOf[std::min(19, int(u(rng) * 20))] : KindOf[std::min(18, int(u(rng) * 19))];
                c.paint = PaintOf[std::min(15, int(u(rng) * 16))];
                c.length = Dims[c.kind][0];
                c.vmax = Speed(way.cls) * (.85f + .3f * u(rng)) * (c.kind == 5 ? .8f : 1.f);
                c.v = c.vmax * (.5f + .5f * u(rng));
                EarthTraffic::Pose o;
                if (fill && (!PoseOf(c, o) || std::hypot(o.x - camera[0], o.z - camera[2]) < FillNear))
                    continue;
                cars.push_back(c);
            }
        }
    }
    // EARTH-FLICKER: a new lane graph (the feature worker rebuilds it for every near patch, ~200 m of travel) takes the
    // cars over from the old one: a way with the same end nodes, class and length is the same OSM way, and its cars
    // keep their lane and progress. False: none could be carried (the caller spawns afresh).
    bool Carry(const Sim& old)
    {
        const auto keyOf = [](const TrafficWay& w) {
            return std::tuple<uint64_t, uint64_t, int, int>(w.startKey, w.endKey, int(w.cls), int(std::lround(w.s.back() * 4)));
        };
        std::map<std::tuple<uint64_t, uint64_t, int, int>, uint32_t> byKey;
        for (uint32_t w = 0; w < ways.size(); ++w)
            if (ways[w].startKey && ways[w].endKey)
                byKey.emplace(keyOf(ways[w]), w);
        cars.clear();
        for (const auto& c : old.cars)
        {
            const Lane& ol = old.lanes[c.lane];
            const auto it = byKey.find(keyOf(old.ways[ol.way]));
            if (it == byKey.end())
                continue;
            const uint32_t w = it->second, offset = c.lane - old.firstLane[ol.way];
            if (offset >= uint32_t(forward[w] + backward[w]) || forward[w] != old.forward[ol.way] ||
                backward[w] != old.backward[ol.way])
                continue;
            Car n = c;
            n.lane = firstLane[w] + offset;
            n.p = std::min(c.p, Length(w) - .5f);
            cars.push_back(n);
        }
        return !cars.empty();
    }
    // the next lane at the end of `lane`; false: none (a dead end, or off the patch)
    bool Next(Car& c, float overshoot)
    {
        const Lane lane = lanes[c.lane];
        const auto& way = ways[lane.way];
        const uint64_t key = lane.dir > 0 ? way.endKey : way.startKey;
        std::pair<uint32_t, bool> options[8];
        int count = 0;
        if (key)
        {
            const auto range = ends.equal_range(key);
            for (auto it = range.first; it != range.second && count < 8; ++it)
            {
                const auto [w, atStart] = it->second;
                if (w == lane.way)
                    continue;
                if ((atStart ? forward[w] : backward[w]) == 0)
                    continue; // one way against us
                options[count++] = it->second;
            }
        }
        if (!count)
        {
            // a dead end: turn round where the way allows it
            const int back = lane.dir > 0 ? backward[lane.way] : forward[lane.way];
            if (!back || !key)
                return false;
            options[count++] = {lane.way, lane.dir < 0};
        }
        const auto [w, atStart] = options[std::uniform_int_distribution<int>(0, count - 1)(rng)];
        const int n = atStart ? forward[w] : backward[w];
        const uint32_t base = firstLane[w] + (atStart ? 0u : forward[w]);
        c.lane = base + uint32_t(std::min<int>(lanes[c.lane].index, n - 1));
        c.p = std::min(overshoot, Length(w) - 1.f);
        return true;
    }
    void Step(float dt)
    {
        // the cars of each lane, ordered by progress
        std::vector<uint32_t> order(cars.size());
        for (uint32_t k = 0; k < order.size(); ++k)
            order[k] = k;
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
            return cars[a].lane != cars[b].lane ? cars[a].lane < cars[b].lane : cars[a].p < cars[b].p;
        });
        for (size_t k = 0; k < order.size(); ++k)
        {
            Car& c = cars[order[k]];
            float gap = 1e9f, vl = c.vmax;
            if (k + 1 < order.size() && cars[order[k + 1]].lane == c.lane)
            {
                const Car& l = cars[order[k + 1]];
                gap = l.p - c.p - .5f * (l.length + c.length);
                vl = l.v;
            }
            // slow for the end of the way (a junction): to ~60 % over the last 25 m
            const float L = Length(lanes[c.lane].way);
            const float target = c.vmax * (L - c.p < 25.f ? .6f + .4f * std::max(0.f, (L - c.p) / 25.f) : 1.f);
            // IDM: a = a0 (1 - (v/v0)^4 - (s*/s)^2)
            constexpr float a0 = 1.4f, b = 2.5f, s0 = 2.5f, T = 1.3f;
            const float sStar = s0 + std::max(0.f, c.v * T + c.v * (c.v - vl) / (2.f * std::sqrt(a0 * b)));
            const float r = c.v / std::max(target, .5f);
            const float acc = a0 * (1.f - r * r * r * r - (gap < 1e8f ? (sStar / std::max(gap, .3f)) * (sStar / std::max(gap, .3f)) : 0.f));
            c.v = std::clamp(c.v + std::max(acc, -8.f) * dt, 0.f, c.vmax * 1.05f);
            c.p += c.v * dt;
        }
        // the lane changes at the ends; cars with nowhere to go come back elsewhere
        for (auto& c : cars)
        {
            const float L = Length(lanes[c.lane].way);
            if (c.p < L)
                continue;
            if (!Next(c, c.p - L))
            {
                c.lane = std::uniform_int_distribution<uint32_t>(0, uint32_t(lanes.size() - 1))(rng);
                c.p = 0;
                c.v = 0;
            }
        }
    }
    bool PoseOf(const Car& c, EarthTraffic::Pose& o) const
    {
        const Lane& lane = lanes[c.lane];
        const auto& way = ways[lane.way];
        const float L = way.s.back(), s = lane.dir > 0 ? c.p : L - c.p;
        const auto it = std::upper_bound(way.s.begin(), way.s.end(), s);
        const size_t k = size_t(std::clamp<ptrdiff_t>(it - way.s.begin(), 1, ptrdiff_t(way.s.size()) - 1));
        const float s0 = way.s[k - 1], s1 = way.s[k], t = s1 > s0 ? std::clamp((s - s0) / (s1 - s0), 0.f, 1.f) : 0.f;
        float dx = way.x[k] - way.x[k - 1], dy = way.y[k] - way.y[k - 1], dz = way.z[k] - way.z[k - 1];
        const float l = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (l < 1e-4f)
            return false;
        dx /= l, dy /= l, dz /= l;
        const float hl = std::sqrt(dx * dx + dz * dz);
        const float lx = -dz / std::max(hl, 1e-4f), lz = dx / std::max(hl, 1e-4f); // left of the way
        o.x = way.x[k - 1] + (way.x[k] - way.x[k - 1]) * t + lx * lane.across;
        o.y = way.y[k - 1] + (way.y[k] - way.y[k - 1]) * t + .02f;
        o.z = way.z[k - 1] + (way.z[k] - way.z[k - 1]) * t + lz * lane.across;
        const float sg = float(lane.dir);
        o.fx = dx * sg, o.fy = dy * sg, o.fz = dz * sg;
        o.v = c.v;
        o.kind = c.kind, o.paint = c.paint;
        return true;
    }
};
} // namespace

bool EarthTraffic::Armed() { return !(std::getenv("WGR_EARTH_TRAFFIC") && std::getenv("WGR_EARTH_TRAFFIC")[0] == '0'); } // default on (owner 2026-11-29)
bool EarthTraffic::On()
{
    const char* v = std::getenv("WGR_EARTH_TRAFFIC");
    return !(v && v[0] == '0');
}

EarthTraffic::EarthTraffic(EngineWgpu& engine, WgrRenderer* renderer) : _engine(engine), _renderer(renderer)
{
    _worker = std::thread(&EarthTraffic::Run, this);
}
EarthTraffic::~EarthTraffic()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _wake.notify_one();
    if (_worker.joinable())
        _worker.join();
    for (auto m : _bodies)
        if (m)
            wgr_mesh_destroy(WGR_OWNED(_renderer), m);
    for (auto m : _lamps)
        if (m)
            wgr_mesh_destroy(WGR_OWNED(_renderer), m);
    if (_palette)
        wgr_texture_destroy(WGR_OWNED(_renderer), _palette);
}
void EarthTraffic::SetWays(std::vector<EarthRoads2::TrafficWay> ways)
{
    std::lock_guard lock(_mutex);
    // EARTH-FLICKER: the drawn cars stay until the simulation publishes the next tick (same frame; the cars carry
    // over). A new origin (Clear, no ways) does drop them.
    if (ways.empty() || !EarthBuildingStream::Hold())
        _poses.clear();
    _incoming = std::move(ways);
    _hasIncoming = true;
    _wake.notify_one();
}
void EarthTraffic::Clear() { SetWays({}); }

void EarthTraffic::Run()
{
    Sim sim;
    auto next = std::chrono::steady_clock::now();
    int respawnTicks = 0;
    float spawnedAt[3] = {0, 0, 0};
    for (;;)
    {
        float camera[3];
        {
            std::unique_lock lock(_mutex);
            _wake.wait_until(lock, next, [&] { return _stop || _hasIncoming; });
            if (_stop)
                return;
            camera[0] = _camera[0], camera[1] = _camera[1], camera[2] = _camera[2];
            if (_hasIncoming)
            {
                // EARTH-FLICKER (EarthBuildingStream::Hold): the cars carry over onto the new graph, the empty lanes
                // are filled out of sight; a new origin (empty ways) or the old behaviour spawns afresh
                const bool carry = EarthBuildingStream::Hold() && !_incoming.empty() && !sim.cars.empty();
                Sim old;
                if (carry)
                {
                    old.ways = std::move(sim.ways);
                    old.lanes = std::move(sim.lanes);
                    old.firstLane = std::move(sim.firstLane);
                    old.forward = std::move(sim.forward);
                    old.backward = std::move(sim.backward);
                    old.cars = std::move(sim.cars);
                }
                sim.ways = std::move(_incoming);
                _incoming.clear();
                _hasIncoming = false;
                sim.Lanes();
                if (carry && sim.Carry(old))
                    sim.Spawn(camera, true);
                else
                {
                    sim.Spawn(camera);
                    std::copy(camera, camera + 3, spawnedAt);
                    respawnTicks = 0;
                }
                LOG_INFO(Graphics, "Earth traffic: {} roads, {} lanes, {} cars", sim.ways.size(), sim.lanes.size(), sim.cars.size());
            }
        }
        if (std::chrono::steady_clock::now() < next)
            continue;
        next += std::chrono::milliseconds(int(Tick * 1000));
        if (next < std::chrono::steady_clock::now())
            next = std::chrono::steady_clock::now() + std::chrono::milliseconds(int(Tick * 1000));
        if (sim.lanes.empty())
            continue;
        // the camera went far from where the cars were spawned: put them round it again (every 2 s at most)
        if (++respawnTicks > 40 && std::hypot(camera[0] - spawnedAt[0], camera[2] - spawnedAt[2]) > 500.f)
        {
            sim.Spawn(camera, EarthBuildingStream::Hold());
            std::copy(camera, camera + 3, spawnedAt);
            respawnTicks = 0;
        }
        sim.Step(Tick);
        std::vector<Pose> poses;
        poses.reserve(sim.cars.size());
        for (const auto& c : sim.cars)
        {
            Pose o;
            if (sim.PoseOf(c, o) && std::hypot(o.x - camera[0], o.z - camera[2]) < DrawRange + 60.f)
                poses.push_back(o);
        }
        std::lock_guard lock(_mutex);
        _poses = std::move(poses);
        _posesAt = std::chrono::steady_clock::now();
    }
}

void EarthTraffic::EnsureMeshes()
{
    if (_built)
        return;
    _built = true;
    _bodies.assign(size_t(Kinds) * Paints, 0);
    _bodyIndices.assign(_bodies.size(), 0);
    _lamps.assign(Kinds, 0);
    _lampIndices.assign(Kinds, 0);
    auto bodies = std::make_shared<std::vector<Builder>>(size_t(Kinds) * Paints);
    auto lamps = std::make_shared<std::vector<Builder>>(size_t(Kinds));
    for (int k = 0; k < Kinds; ++k)
        for (int p = 0; p < Paints; ++p)
        {
            Builder lamp;
            BuildCar((*bodies)[size_t(k) * Paints + p], lamp, k, p);
            if (p == 0)
                (*lamps)[size_t(k)] = std::move(lamp);
        }
    for (size_t i = 0; i < bodies->size(); ++i)
        _bodyIndices[i] = uint32_t((*bodies)[i].i.size());
    for (size_t i = 0; i < lamps->size(); ++i)
        _lampIndices[i] = uint32_t((*lamps)[i].i.size());
    _ready = std::make_shared<std::atomic<bool>>(false);
    // the handles land in this object's vectors (sized above, never resized after) before `ready` is set
    _engine.QueueRendererCallback([this, bodies, lamps, ready = _ready](WgrRenderer* r) {
        for (size_t i = 0; i < bodies->size(); ++i)
            _bodies[i] = wgr_mesh_create(r, WgrSlice<WgrMeshVertex>((*bodies)[i].v), WgrSlice<uint32_t>((*bodies)[i].i));
        for (size_t i = 0; i < lamps->size(); ++i)
            _lamps[i] = wgr_mesh_create(r, WgrSlice<WgrMeshVertex>((*lamps)[i].v), WgrSlice<uint32_t>((*lamps)[i].i));
        _palette = wgr_texture_create(r, 16, 1, WGR_TEXTURE_RGBA8, 1, 0, &PaletteRgba[0][0], uint32_t(sizeof(PaletteRgba)));
        ready->store(true, std::memory_order_release);
    });
}

void EarthTraffic::SetCamera(float cameraX, float cameraY, float cameraZ)
{
    std::lock_guard lock(_mutex);
    _camera[0] = cameraX, _camera[1] = cameraY, _camera[2] = cameraZ;
}

void EarthTraffic::Draw(float cameraX, float cameraY, float cameraZ)
{
    std::chrono::steady_clock::time_point at;
    {
        std::lock_guard lock(_mutex);
        _camera[0] = cameraX, _camera[1] = cameraY, _camera[2] = cameraZ;
        _draw = _poses;
        at = _posesAt;
    }
    if (_draw.empty())
        return;
    EnsureMeshes();
    if (!_ready || !_ready->load(std::memory_order_acquire) || !_palette)
        return;
    // extrapolated from the tick (at most two ticks ahead)
    const float dt = std::clamp(std::chrono::duration<float>(std::chrono::steady_clock::now() - at).count(), 0.f, 2 * Tick);
    // the lamps from dusk: the sun's height in the frame's light
    const auto& snap = render::frame::GPresentationSnapshot();
    const float sunUp = snap.hasMainLight ? -snap.sunDirection.Y() : 1.f;
    const float night = 1.f - std::clamp((sunUp + .02f) / .12f, 0.f, 1.f);
    for (const auto& c : _draw)
    {
        const float x = c.x + c.fx * c.v * dt, y = c.y + c.fy * c.v * dt, z = c.z + c.fz * c.v * dt;
        const float dx = x - cameraX, dy = y - cameraY, dz = z - cameraZ;
        if (dx * dx + dy * dy + dz * dz > DrawRange * DrawRange)
            continue;
        // the frame: x forward (the road's tangent, with its slope), y up, z = x cross y
        const float fx = c.fx, fy = c.fy, fz = c.fz;
        float zx = fy * 0 - fz * 1, zy = fz * 0 - fx * 0, zz = fx * 1 - fy * 0; // f x up
        const float zl = std::sqrt(zx * zx + zy * zy + zz * zz);
        if (zl < 1e-4f)
            continue;
        zx /= zl, zy /= zl, zz /= zl;
        // up = z x f
        const float ux = zy * fz - zz * fy, uy = zz * fx - zx * fz, uz = zx * fy - zy * fx;
        // the mesh's z = x cross y goes to forward cross up: a rotation, no mirror
        const float world[16] = {fx, fy, fz, 0, ux, uy, uz, 0, zx, zy, zz, 0, x, y, z, 1};
        const size_t slot = size_t(std::min<int>(c.kind, Kinds - 1)) * Paints + std::min<int>(c.paint, Paints - 1);
        if (_bodies[slot])
            _engine.SubmitDynamicMesh(_bodies[slot], _bodyIndices[slot], world, _palette, 0);
        const int k = std::min<int>(c.kind, Kinds - 1);
        if (_lamps[k])
            _engine.SubmitDynamicEmitter(_lamps[k], _lampIndices[k], world, _palette, .15f + .85f * night);
    }
}
} // namespace Poseidon
