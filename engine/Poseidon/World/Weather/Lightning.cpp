#include <Poseidon/World/Weather/Lightning.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Poseidon::Lightning
{
namespace
{
constexpr float kPi = 3.14159265358979f;

// Return-stroke decay and the continuing-current glow. A return stroke's luminosity falls in tens of
// microseconds in reality, but the channel stays hot and visible for tens of milliseconds and the eye
// holds it longer still; 25 ms reads as one bright frame and a fading one at 60 fps. The tail is the
// continuing current some strokes carry for 100+ ms (the bolt that "hangs" in the sky).
constexpr float kStrokeTau = 0.025f;
constexpr float kTailTau = 0.12f;
constexpr float kResidualTau = 0.09f; // every stroke leaves a dimmer afterglow (heated channel)
constexpr float kResidual = 0.10f;
constexpr float kBranchTau = 0.02f;
constexpr float kLeaderGlow = 0.005f;

LVec Add(LVec a, LVec b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
LVec Sub(LVec a, LVec b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
LVec Mul(LVec a, float s) { return {a.x * s, a.y * s, a.z * s}; }
float Dot(LVec a, LVec b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
float Len(LVec a) { return std::sqrt(Dot(a, a)); }
LVec Norm(LVec a)
{
    const float l = Len(a);
    return l > 1e-6f ? Mul(a, 1.0f / l) : LVec{0.0f, -1.0f, 0.0f};
}
LVec Cross(LVec a, LVec b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }

// A small deterministic generator for everything derived from one hash.
struct Rng
{
    uint64_t s;
    explicit Rng(uint64_t seed) : s(Mix64(seed ^ 0x9E3779B97F4A7C15ull)) {}
    float U() // [0, 1)
    {
        s += 0x9E3779B97F4A7C15ull;
        return float(Mix64(s) >> 40) * (1.0f / 16777216.0f);
    }
    float Range(float a, float b) { return a + (b - a) * U(); }
    float Gauss()
    {
        const float u1 = std::max(U(), 1e-7f), u2 = U();
        return std::sqrt(-2.0f * std::log(u1)) * std::cos(2.0f * kPi * u2);
    }
    LVec Unit()
    {
        const float z = Range(-1.0f, 1.0f), a = Range(0.0f, 2.0f * kPi);
        const float r = std::sqrt(std::max(1.0f - z * z, 0.0f));
        return {r * std::cos(a), z, r * std::sin(a)};
    }
};

// Integral over [t0, t1] of A * exp(-(t - s) / tau) for t >= s.
float ExpIntegral(float a, float s, float tau, float t0, float t1)
{
    t0 = std::max(t0, s);
    if (t1 <= t0)
        return 0.0f;
    return a * tau * (std::exp(-(t0 - s) / tau) - std::exp(-(t1 - s) / tau));
}

float TerrainY(const FlashSpawnContext& ctx, float x, float z)
{
    return ctx.height ? ctx.height(ctx.heightUser, x, z) : 0.0f;
}
} // namespace

uint64_t Mix64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ull;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBull;
    x ^= x >> 31;
    return x;
}

float Flash::Duration() const
{
    float last = 0.0f;
    float tail = 0.0f;
    for (const Stroke& s : strokes)
    {
        last = std::max(last, s.start);
        tail = std::max(tail, s.tail > 0.0f ? kTailTau : 0.0f);
    }
    // until the glow has fallen below ~1% (the residual and the tail are the long terms)
    return last + std::max(kResidualTau, tail) * 4.0f + 0.05f;
}

Envelope Evaluate(const Flash& flash, float t, float frame)
{
    Envelope e;
    frame = std::max(frame, 1e-4f);
    const float t0 = t - frame, t1 = t;
    const float inv = 1.0f / frame;
    float channel = 0.0f, branches = 0.0f;
    for (size_t i = 0; i < flash.strokes.size(); ++i)
    {
        const Stroke& s = flash.strokes[i];
        channel += ExpIntegral(s.peak, s.start, kStrokeTau, t0, t1);
        channel += ExpIntegral(s.peak * kResidual, s.start, kResidualTau, t0, t1);
        if (s.tail > 0.0f)
            channel += ExpIntegral(s.tail, s.start, kTailTau, t0, t1);
        // only the FIRST return stroke lights the branches: later strokes follow a dart leader down
        // the main channel alone, which is why a multi-stroke flash flickers on one bright trunk
        if (i == 0)
            branches += ExpIntegral(s.peak * 0.45f, s.start, kBranchTau, t0, t1);
    }
    e.channel = channel * inv;
    e.branches = branches * inv;
    if (flash.kind == Kind::CloudToGround && flash.leaderTime > 0.0f && t < flash.leaderTime)
    {
        // the stepped leader: a faint channel creeping down (it is ~1000x fainter than the stroke;
        // a little brighter here so it reads at all), the whole tree growing at once
        e.leaderFront = std::clamp(t / flash.leaderTime, 0.0f, 1.0f);
        e.channel = std::max(e.channel, kLeaderGlow);
        e.branches = std::max(e.branches, kLeaderGlow * 0.8f);
    }
    else
    {
        e.leaderFront = t >= 0.0f ? 1.0f : 0.0f;
    }
    if (t < 0.0f)
    {
        e.channel = e.branches = 0.0f;
    }
    e.light = e.channel;
    return e;
}

float StormIntensity(float overcast, float rainCap)
{
    float maxRain = std::clamp(overcast, 0.0f, 1.0f) * 1.5f - 1.0f;
    maxRain = std::min(maxRain, std::clamp(rainCap, 0.0f, 1.0f));
    // OFP's (maxRain - 0.4) / 0.6 tops out at 0.17 -- maxRain is 0.5 at full overcast -- which is
    // why its storms were sparse. Normalised here so a full overcast IS a full storm.
    constexpr float thold = 0.4f, full = 0.5f;
    if (maxRain < thold)
        return 0.0f;
    return std::clamp((maxRain - thold) / (full - thold), 0.0f, 1.0f);
}

float FlashRatePerMinute(float intensity)
{
    if (intensity <= 0.0f)
        return 0.0f;
    return 1.0f + 19.0f * std::pow(std::clamp(intensity, 0.0f, 1.0f), 1.2f);
}

namespace
{
constexpr double kEpochSeconds = 900.0;

LVec MapCentre(const StormInputs& in, float& span)
{
    if (in.mapSize > 1000.0f && in.mapSize <= 40000.0f)
    {
        span = in.mapSize;
        return {in.mapSize * 0.5f, 0.0f, in.mapSize * 0.5f};
    }
    // Whole-world or unknown: a 20 km grid round the camera (shared by everyone in the same tile)
    span = 20000.0f;
    return {(std::floor(in.camera.x / 20000.0f) + 0.5f) * 20000.0f, 0.0f,
            (std::floor(in.camera.z / 20000.0f) + 0.5f) * 20000.0f};
}
} // namespace

int StormCells(const StormInputs& in, Cell out[2])
{
    float span = 0.0f;
    const LVec c = MapCentre(in, span);
    const LVec along = {std::cos(in.windDirRad), 0.0f, std::sin(in.windDirRad)};
    const LVec across = {-along.z, 0.0f, along.x};
    int n = 0;
    for (int track = 0; track < 2; ++track)
    {
        const double tt = in.netTimeSeconds + track * kEpochSeconds * 0.5;
        const double ep = std::floor(tt / kEpochSeconds);
        const float phase = float(tt / kEpochSeconds - ep);
        const uint64_t h = Mix64(uint64_t(in.seed) * 0x100000001B3ull ^ uint64_t(int64_t(ep)) * 0x9E37ull ^
                                 uint64_t(track + 1) * 0xC2B2AE3D27D4EB4Full);
        if (Hash01(h) > 0.85) // some epochs have no cell on this track
            continue;
        const float offA = float(Hash01(h + 1) - 0.5) * 0.7f * span;
        const float offB = float(Hash01(h + 2) - 0.5) * 0.3f * span;
        const float travel = std::min(std::max(in.windSpeed, 4.0f) * float(kEpochSeconds), 1.2f * span);
        const float s = (phase - 0.5f) * travel + offB;
        Cell cell;
        cell.centre = Add(c, Add(Mul(across, offA), Mul(along, s)));
        cell.radius = 2500.0f + 2000.0f * float(Hash01(h + 3));
        cell.weight = std::pow(std::sin(kPi * phase), 0.7f);
        out[n++] = cell;
    }
    return n;
}

float RainPull(const StormInputs& in)
{
    const float intensity = StormIntensity(in.overcast, in.rainCap);
    if (intensity <= 0.0f)
        return 0.0f;
    Cell cells[2];
    const int n = StormCells(in, cells);
    float pull = 0.0f;
    for (int i = 0; i < n; ++i)
    {
        const float dx = in.camera.x - cells[i].centre.x, dz = in.camera.z - cells[i].centre.z;
        const float q = (dx * dx + dz * dz) / (2.25f * cells[i].radius * cells[i].radius);
        pull = std::max(pull, cells[i].weight * std::exp(-q));
    }
    return std::clamp(pull * (0.5f + 0.5f * intensity), 0.0f, 1.0f);
}

void BuildChannel(uint64_t hash, LVec top, LVec ground, std::vector<Segment>& out, float* length)
{
    Rng r(hash);
    out.clear();
    const float height = std::max(top.y - ground.y, 50.0f);
    float total = 0.0f;

    // The stepped leader: steps of ~50 m (real leaders step ~50 m every ~50 us), each veering off the
    // line to the target by a random angle -- the tortuosity is what makes a channel look like one.
    struct Pt
    {
        LVec p;
        float t;
    };
    std::vector<Pt> main;
    main.push_back({top, 0.0f});
    LVec p = top;
    for (int guard = 0; guard < 400 && p.y > ground.y + 8.0f; ++guard)
    {
        const float remaining = p.y - ground.y;
        LVec to = Norm(Sub(ground, p));
        LVec d;
        if (remaining < 60.0f)
            d = to; // the attachment: the last step goes straight for the ground
        else
        {
            d = Norm(Add(to, Mul(r.Unit(), 0.75f)));
            if (d.y > -0.2f)
                d = Norm({d.x, -0.2f - 0.3f * r.U(), d.z});
        }
        const float step = std::min(r.Range(30.0f, 70.0f), remaining / std::max(-d.y, 0.2f));
        p = Add(p, Mul(d, step));
        if (p.y < ground.y)
            p = ground;
        main.push_back({p, std::clamp((top.y - p.y) / height, 0.0f, 1.0f)});
    }
    if (main.back().p.y > ground.y + 0.5f)
        main.push_back({ground, 1.0f});
    else
        main.back().p = ground;

    // Finer tortuosity: midpoint displacement, two levels (steps of ~12 m).
    auto subdivide = [&](std::vector<Pt>& pts, float amount)
    {
        std::vector<Pt> outPts;
        outPts.reserve(pts.size() * 2);
        for (size_t i = 0; i + 1 < pts.size(); ++i)
        {
            outPts.push_back(pts[i]);
            const LVec a = pts[i].p, b = pts[i + 1].p;
            const float l = Len(Sub(b, a));
            const LVec axis = Norm(Sub(b, a));
            LVec side = Cross(axis, r.Unit());
            side = Norm(side);
            const LVec mid = Add(Mul(Add(a, b), 0.5f), Mul(side, l * amount * r.Gauss()));
            outPts.push_back({mid, 0.5f * (pts[i].t + pts[i + 1].t)});
        }
        outPts.push_back(pts.back());
        pts.swap(outPts);
    };
    subdivide(main, 0.16f);
    subdivide(main, 0.12f);
    // keep the endpoints exact
    main.front().p = top;
    main.back().p = ground;

    for (size_t i = 0; i + 1 < main.size(); ++i)
    {
        Segment s;
        s.a = main[i].p;
        s.b = main[i + 1].p;
        s.leaderT = main[i + 1].t;
        s.order = 0;
        s.width = 1.0f;
        out.push_back(s);
        total += Len(Sub(s.b, s.a));
    }

    // Branches: the stepped leader forks as it goes; the forks that do not reach the ground stay
    // lit as branches for the first return stroke. More of them high up, few near the ground.
    std::vector<Pt> branch;
    auto growBranch = [&](LVec start, float t0, LVec dir, int steps, float stepLen, uint8_t order, float width,
                          auto& self) -> void
    {
        LVec q = start;
        float t = t0;
        const float dt = 1.0f / std::max(height / 50.0f, 4.0f);
        for (int k = 0; k < steps; ++k)
        {
            LVec d = Norm(Add(dir, Mul(r.Unit(), 0.6f)));
            if (d.y > -0.05f)
                d.y = -0.05f - 0.3f * r.U();
            d = Norm(d);
            const LVec next = Add(q, Mul(d, stepLen * r.Range(0.6f, 1.2f)));
            if (next.y < ground.y + 20.0f)
                break;
            Segment s;
            s.a = q;
            s.b = next;
            t = std::min(t + dt, 1.0f);
            s.leaderT = t;
            s.order = order;
            s.width = width * (1.0f - 0.6f * float(k) / float(std::max(steps, 1)));
            out.push_back(s);
            total += Len(Sub(next, q));
            if (order < 2 && r.U() < 0.12f)
            {
                const LVec nd = Norm(Add(d, Mul(r.Unit(), 0.9f)));
                self(next, t, nd, std::max(2, steps / 2), stepLen * 0.7f, uint8_t(order + 1), width * 0.6f, self);
            }
            dir = d;
            q = next;
        }
    };
    const size_t mainSegs = out.size();
    for (size_t i = 2; i + 4 < mainSegs; i += 2)
    {
        const Segment base = out[i];
        const float hFrac = (base.b.y - ground.y) / height; // 1 at the cloud base, 0 at the ground
        if (r.U() < 0.05f + 0.20f * hFrac)
        {
            const LVec axis = Norm(Sub(base.b, base.a));
            LVec out2 = Norm(Add(axis, Mul(r.Unit(), 1.3f)));
            const int steps = int(4 + r.U() * (8.0f + 14.0f * hFrac));
            growBranch(base.b, base.leaderT, out2, steps, r.Range(25.0f, 45.0f), 1, 0.5f, growBranch);
        }
    }
    if (length)
        *length = total;
}

Flash MakeFlash(uint64_t hash, double start, Kind kind, LVec at, const FlashSpawnContext& ctx)
{
    Rng r(hash);
    Flash f;
    f.id = hash;
    f.kind = kind;
    f.start = start;
    const float base = ctx.cloudBase;
    if (kind == Kind::CloudToGround)
    {
        // a strike seeks the highest of a few nearby points (hills, ridges), as OFP's did
        LVec best = {at.x, TerrainY(ctx, at.x, at.z), at.z};
        for (int i = 0; i < 4; ++i)
        {
            const float x = at.x + r.Range(-120.0f, 120.0f), z = at.z + r.Range(-120.0f, 120.0f);
            const float y = TerrainY(ctx, x, z);
            if (y > best.y)
                best = {x, y, z};
        }
        f.ground = best;
        const float topY = std::max(base, best.y + 500.0f);
        const float slant = r.Range(100.0f, 1200.0f), ang = r.Range(0.0f, 2.0f * kPi);
        f.top = {best.x + slant * std::cos(ang), topY, best.z + slant * std::sin(ang)};
        f.leaderTime = r.Range(0.045f, 0.09f);
        // 1-4 return strokes (most CG flashes have several), 40-80 ms apart
        const float u = r.U();
        const int strokes = u < 0.30f ? 1 : u < 0.60f ? 2 : u < 0.85f ? 3 : 4;
        float t = f.leaderTime;
        for (int i = 0; i < strokes; ++i)
        {
            Stroke s;
            s.start = t;
            s.peak = i == 0 ? 1.0f : r.Range(0.35f, 0.8f);
            t += r.Range(0.04f, 0.08f);
            f.strokes.push_back(s);
        }
        // about half the flashes carry a continuing current in their last stroke
        if (r.U() < 0.5f)
            f.strokes.back().tail = r.Range(0.15f, 0.3f);
        BuildChannel(Mix64(hash + 17), f.top, f.ground, f.segments, &f.channelLength);
        // Most of a ground flash's channel is never seen: above the cloud base it runs on for
        // kilometres through the charge region. It is not drawn (order 3), but it thunders -- that
        // hidden length is why a strike 2 km off rolls on for many seconds after the crack.
        {
            const float len = r.Range(2000.0f, 6000.0f);
            const float ang = r.Range(0.0f, 2.0f * kPi);
            LVec dir = {std::cos(ang), 0.0f, std::sin(ang)};
            LVec p = f.top;
            float walked = 0.0f;
            while (walked < len)
            {
                LVec d = Norm(Add(dir, Mul(r.Unit(), 0.5f)));
                d.y = std::fabs(d.y) * 0.4f; // up and sideways into the cloud
                d = Norm(d);
                const float step = r.Range(80.0f, 200.0f);
                Segment s;
                s.a = p;
                p = Add(p, Mul(d, step));
                s.b = p;
                s.leaderT = 1.0f;
                s.order = kHiddenOrder;
                f.segments.push_back(s);
                walked += step;
                f.channelLength += step;
            }
        }
        f.cloudLight = {f.top.x, f.top.y + 150.0f, f.top.z};
        f.cloudLightRadius = 1500.0f;
    }
    else
    {
        // inside the cloud, 1-3 km above its base: a series of pulses as the discharge spreads
        // (K-changes), lighting the cloud from within; the channel is hidden, but it still makes
        // thunder, long and rolling because it runs kilometres sideways
        const float y = base + r.Range(800.0f, 2500.0f);
        f.top = {at.x, y, at.z};
        f.ground = {at.x, TerrainY(ctx, at.x, at.z), at.z};
        const int pulses = 2 + int(r.U() * 5.0f);
        float t = 0.0f;
        for (int i = 0; i < pulses; ++i)
        {
            Stroke s;
            s.start = t;
            s.peak = r.Range(0.3f, 1.0f);
            if (i == pulses - 1 && r.U() < 0.4f)
                s.tail = r.Range(0.1f, 0.25f);
            t += r.Range(0.03f, 0.12f);
            f.strokes.push_back(s);
        }
        // the hidden channel: a tortuous horizontal walk of 3-10 km
        const float len = r.Range(3000.0f, 10000.0f);
        const float ang = r.Range(0.0f, 2.0f * kPi);
        LVec dir = {std::cos(ang), 0.0f, std::sin(ang)};
        LVec p = Sub(f.top, Mul(dir, len * 0.5f));
        float walked = 0.0f;
        while (walked < len)
        {
            LVec d = Norm(Add(dir, Mul(r.Unit(), 0.5f)));
            d.y *= 0.3f;
            d = Norm(d);
            const float step = r.Range(80.0f, 200.0f);
            Segment s;
            s.a = p;
            p = Add(p, Mul(d, step));
            s.b = p;
            s.leaderT = walked / len;
            s.order = 0;
            f.segments.push_back(s);
            walked += step;
        }
        f.channelLength = walked;
        f.cloudLight = f.top;
        f.cloudLightRadius = 2500.0f;
    }
    return f;
}

int FlashesInSlot(int64_t slot, const StormInputs& in, const FlashSpawnContext& ctx, Flash* out)
{
    const float intensity = StormIntensity(in.overcast, in.rainCap);
    if (intensity <= 0.0f)
        return 0;
    const double p = double(FlashRatePerMinute(intensity)) / 60.0 * kSlotSeconds;
    const uint64_t h = Mix64(uint64_t(in.seed) * 0xD6E8FEB86659FD93ull ^ uint64_t(slot) * 0x9E3779B97F4A7C15ull);
    if (Hash01(h) >= p)
        return 0;
    Cell cells[2];
    StormInputs at = in;
    at.netTimeSeconds = double(slot) * kSlotSeconds;
    const int n = StormCells(at, cells);
    float wsum = 0.0f;
    for (int i = 0; i < n; ++i)
        wsum += cells[i].weight;
    if (n == 0 || wsum <= 1e-3f)
        return 0;
    // pick a cell by weight, then a place under it (Gaussian round its core)
    float pick = float(Hash01(h + 1)) * wsum;
    int ci = 0;
    for (; ci < n - 1; ++ci)
    {
        if (pick < cells[ci].weight)
            break;
        pick -= cells[ci].weight;
    }
    const Cell& c = cells[ci];
    Rng r(h + 2);
    const Kind kind = Hash01(h + 3) < kGroundStrikeShare ? Kind::CloudToGround : Kind::IntraCloud;
    const float sigma = c.radius * (kind == Kind::CloudToGround ? 0.45f : 0.3f);
    const LVec pos = {c.centre.x + sigma * r.Gauss(), 0.0f, c.centre.z + sigma * r.Gauss()};
    const double start = double(slot) * kSlotSeconds + Hash01(h + 4) * kSlotSeconds;
    out[0] = MakeFlash(h, start, kind, pos, ctx);
    return 1;
}

ThunderProfile Profile(const Flash& flash, LVec listener)
{
    ThunderProfile p;
    p.nearest = 1e30f;
    p.farthest = 0.0f;
    for (const Segment& s : flash.segments)
    {
        for (int k = 0; k < 2; ++k)
        {
            const LVec q = k == 0 ? s.a : s.b;
            const float d = Len(Sub(q, listener));
            if (d < p.nearest)
            {
                p.nearest = d;
                p.nearestPoint = q;
            }
            p.farthest = std::max(p.farthest, d);
        }
    }
    if (flash.segments.empty())
    {
        p.nearest = p.farthest = Len(Sub(flash.top, listener));
        p.nearestPoint = flash.top;
    }
    p.delay = ThunderDelaySeconds(p.nearest);
    p.rumble = (p.farthest - p.nearest) / kSpeedOfSound;
    return p;
}

std::vector<int16_t> SynthesizeThunder(const Flash& flash, LVec listener, int sampleRate, ThunderProfile* profileOut)
{
    const ThunderProfile prof = Profile(flash, listener);
    if (profileOut)
        *profileOut = prof;
    if (prof.nearest > kAudibleRange || sampleRate <= 0)
        return {};
    const float sr = float(sampleRate);
    // The whole arrival spread plus the decay of the last pulse and some reverberant tail.
    const float duration = std::min(prof.rumble + 2.5f, 16.0f);
    const size_t n = size_t(duration * sr);
    std::vector<float> buf(n, 0.0f);
    Rng r(flash.id ^ 0xA5A5A5A5ull);

    // Every piece of the channel radiates an N-wave (Few 1969): a pressure jump, a linear fall, a
    // jump back. Its length grows slowly with the distance travelled (non-linear steepening), so near
    // pieces give a crack and far ones a thud. The tortuous channel's pieces are all at different
    // distances, so their pulses arrive spread over (farthest - nearest) / c -- that spread IS the
    // rumble, and it grows with the channel's length and with the distance. A piece radiates mostly
    // perpendicular to itself (a short line source), so the parts of the channel seen side-on are
    // loudest: the claps and peals in the rumble.
    //
    // THUNDER-SOUND (owner, 2026-11-22: "a distorted mess"). The first version cut every straight
    // segment into EQUAL 8 m pieces: along one segment the arrivals then come at a fixed interval,
    // a pulse train, i.e. a buzz at 40-300 Hz that changes pitch from segment to segment -- the
    // "distortion". Its N-waves also jumped from 0 to full in one sample at both ends (a click per
    // piece, thousands of them), and the bed under them was white noise. Now: pieces of random length
    // at jittered places (arrivals irregular), N-waves with smooth ends, a low-passed bed.
    for (const Segment& s : flash.segments)
    {
        const LVec ab = Sub(s.b, s.a);
        const float len = Len(ab);
        if (len < 1e-3f)
            continue;
        const LVec u = Mul(ab, 1.0f / len);
        const float orderGain = s.order == 0 ? 1.0f : s.order == kHiddenOrder ? 0.7f : s.order == 1 ? 0.45f : 0.25f;
        for (float along = 0.0f; along < len;)
        {
            const float pl = std::min(r.Range(3.0f, 12.0f), len - along);
            const LVec m = Add(s.a, Mul(u, along + pl * r.Range(0.2f, 0.8f)));
            along += std::max(pl, 0.5f);
            const LVec toL = Sub(listener, m);
            const float d = std::max(Len(toL), 1.0f);
            const LVec los = Mul(toL, 1.0f / d);
            const LVec c = Cross(u, los);
            const float sin2 = std::clamp(Dot(c, c), 0.0f, 1.0f);
            float amp = pl * (0.15f + 0.85f * sin2) * (prof.nearest / d) * orderGain;
            amp *= std::exp(0.45f * r.Gauss()); // log-normal: some pieces clap, most murmur
            const float tau = 0.004f * std::pow(1.0f + d / 100.0f, 0.25f) * r.Range(0.7f, 1.4f);
            const float arrive = (d - prof.nearest) / kSpeedOfSound;
            const long i0 = long(arrive * sr);
            const int len_s = std::max(4, int(tau * sr));
            if (i0 < 0 || size_t(i0) >= n)
                continue;
            // (1 - 2x) sin(pi x): the N-wave's shape with no jump at either end
            for (int j = 0; j < len_s && size_t(i0 + j) < n; ++j)
            {
                const float x = float(j) / float(len_s - 1);
                buf[size_t(i0 + j)] += amp * (1.0f - 2.0f * x) * std::sin(kPi * x);
            }
        }
    }

    // The crack: within a kilometre or so the nearest stretch of the channel -- the attachment
    // point and the last tens of metres of the leader -- arrives as one coherent, steep N-wave
    // before anything else, the tearing "crack" that precedes the rumble of a close strike. A
    // tearing sound, not one click: a few steep N-waves a few ms apart.
    if (prof.nearest < 1500.0f && n > 0)
    {
        float peak0 = 1e-9f;
        for (float v : buf)
            peak0 = std::max(peak0, std::fabs(v));
        const float k = 1.4f * peak0 * (1.0f - prof.nearest / 1500.0f);
        const int tears = 3 + int(r.U() * 4.0f);
        float t = 0.0f;
        for (int q = 0; q < tears; ++q)
        {
            const int len_s = std::max(4, int((0.0015f + prof.nearest * 2e-6f) * r.Range(0.7f, 1.5f) * sr));
            const long i0 = long(t * sr);
            const float kq = k * (q == 0 ? 1.0f : r.Range(0.25f, 0.7f));
            const int rise = std::max(1, len_s / 10);
            for (int j = 0; j < len_s && size_t(i0 + j) < n; ++j)
            {
                const float x = float(j) / float(len_s - 1);
                // a steep (but not one-sample) front, the linear fall, a soft return
                const float front = j < rise ? std::sin(kPi * 0.5f * float(j) / float(rise)) : 1.0f;
                const float back = x > 0.85f ? std::sin(kPi * 0.5f * (1.0f - x) / 0.15f) : 1.0f;
                buf[size_t(i0 + j)] += kq * (1.0f - 2.0f * x) * front * back;
            }
            t += r.Range(0.004f, 0.025f);
        }
    }

    // A rumble bed under the pulses: noise shaped by the pulse energy, so the gaps between the claps
    // are not dead silence (the real rumble is a continuum of arrivals from every scale of the
    // channel's tortuosity, finer than the pieces). Low-passed noise (~250 Hz), not white: the bed is
    // a murmur, never hiss.
    {
        float env = 0.0f, nz1 = 0.0f, nz2 = 0.0f;
        const float ae = 1.0f - std::exp(-1.0f / (0.08f * sr));
        const float an = 1.0f - std::exp(-2.0f * kPi * 250.0f / sr);
        std::vector<float> bed(n, 0.0f);
        for (size_t i = 0; i < n; ++i)
        {
            env += (std::fabs(buf[i]) - env) * ae;
            nz1 += (r.Gauss() - nz1) * an;
            nz2 += (nz1 - nz2) * an;
            bed[i] = env * nz2 * 2.5f;
        }
        for (size_t i = 0; i < n; ++i)
            buf[i] += bed[i];
    }

    // Air absorption and the scattering of the higher harmonics: a time-varying low-pass whose
    // corner falls as the arrivals come from farther away (t -> distance). Two cascaded one-poles.
    // A 20 Hz high-pass takes out the DC the sum of N-waves leaves.
    float lp1 = 0.0f, lp2 = 0.0f, hpIn = 0.0f, hpOut = 0.0f;
    const float hpA = std::exp(-2.0f * kPi * 20.0f / sr);
    for (size_t i = 0; i < n; ++i)
    {
        const float dist = prof.nearest + kSpeedOfSound * float(i) / sr;
        const float fc = std::clamp(4000.0f / (1.0f + dist / 700.0f), 60.0f, 0.45f * sr);
        const float a = 1.0f - std::exp(-2.0f * kPi * fc / sr);
        lp1 += (buf[i] - lp1) * a;
        lp2 += (lp1 - lp2) * a;
        const float x = lp2;
        hpOut = hpA * (hpOut + x - hpIn);
        hpIn = x;
        buf[i] = hpOut;
    }
    // fade the end, normalise the peak to -6 dBFS (headroom for the mixer, see kThunderPeak)
    const size_t fade = std::min(n, size_t(0.6f * sr));
    for (size_t i = 0; i < fade; ++i)
        buf[n - 1 - i] *= float(i) / float(fade);
    float peak = 1e-9f;
    for (float v : buf)
        peak = std::max(peak, std::fabs(v));
    std::vector<int16_t> pcm(n);
    const float g = kThunderPeak * 32767.0f / peak;
    for (size_t i = 0; i < n; ++i)
        pcm[i] = int16_t(std::clamp(buf[i] * g, -32767.0f, 32767.0f));
    return pcm;
}

ThunderBand BandFor(Kind kind, float nearestM)
{
    if (kind == Kind::CloudToGround && nearestM < 1200.0f)
        return ThunderBand::Near;
    return nearestM < 3000.0f ? ThunderBand::Mid : ThunderBand::Far;
}

float BandNominalDistance(ThunderBand band)
{
    switch (band)
    {
    case ThunderBand::Near:
        return 500.0f;
    case ThunderBand::Mid:
        return 1800.0f;
    default:
        return 5000.0f;
    }
}

int PickClip(uint64_t flashId, int count, int avoid)
{
    if (count <= 0)
        return -1;
    if (count == 1)
        return 0;
    const bool skip = avoid >= 0 && avoid < count;
    int i = int(Mix64(flashId ^ 0x7468756E646572ull) % uint64_t(skip ? count - 1 : count));
    if (skip && i >= avoid)
        ++i;
    return i;
}

namespace
{
// One recording resampled by `pitch` (linear interpolation; thunder has nothing near the top of the
// band, so the images are inaudible) and scaled, added into `out` from `at`.
void AddResampled(std::vector<float>& out, size_t at, const ThunderClip& c, float pitch, float gain, float rate)
{
    if (c.pcm.size() < 2 || pitch <= 0.0f)
        return;
    const double step = double(pitch) * double(c.sampleRate) / double(rate);
    const size_t len = size_t(double(c.pcm.size() - 1) / step);
    if (out.size() < at + len)
        out.resize(at + len, 0.0f);
    for (size_t i = 0; i < len; ++i)
    {
        const double x = double(i) * step;
        const size_t k = size_t(x);
        const float f = float(x - double(k));
        const float v = c.pcm[k] + (c.pcm[std::min(k + 1, c.pcm.size() - 1)] - c.pcm[k]) * f;
        out[at + i] += v * gain;
    }
}
} // namespace

std::vector<int16_t> RenderThunderFromClips(const Flash& flash, const ThunderProfile& prof, const ThunderClip& clip,
                                            const ThunderClip* layer, int* rateOut)
{
    if (clip.pcm.empty() || clip.sampleRate <= 0)
        return {};
    Rng r(flash.id ^ 0x5348554Eull);
    const float rate = float(clip.sampleRate);
    if (rateOut)
        *rateOut = clip.sampleRate;
    const ThunderBand band = BandFor(flash.kind, prof.nearest);

    // A deeper, slower roll the farther it comes from, within the band, and a random few % per flash.
    const float nominal = BandNominalDistance(band);
    const float distPitch = std::clamp(std::pow(nominal / std::max(prof.nearest, 50.0f), 0.04f), 0.92f, 1.04f);
    const float pitch = std::clamp(distPitch * std::exp(0.04f * r.Gauss()), 0.85f, 1.12f);
    std::vector<float> buf;
    AddResampled(buf, 0, clip, pitch, std::exp(0.12f * r.Gauss()), rate);

    // A long channel rolls on longer than one recording: a second roll from the same bank, later and
    // quieter, when the arrival spread says the thunder outlasts the first.
    if (layer && !layer->pcm.empty() && prof.rumble > 3.0f)
    {
        const float at = r.Range(0.8f, std::clamp(prof.rumble * 0.5f, 1.0f, 6.0f));
        const float p2 = std::clamp(distPitch * std::exp(0.05f * r.Gauss()), 0.85f, 1.12f);
        AddResampled(buf, size_t(at * rate), *layer, p2, r.Range(0.3f, 0.55f), rate);
    }
    if (buf.empty())
        return {};

    // Air absorption for the distance beyond the recording's own: two one-poles (12 dB/oct) at a
    // corner that falls with the extra distance (none at or inside the nominal distance). The 3D
    // mixer adds its own air absorption for the whole path on top.
    const float excess = std::max(0.0f, prof.nearest - nominal);
    if (excess > 1.0f)
    {
        const float fc = std::clamp(9000.0f / (1.0f + excess / 600.0f), 150.0f, 0.45f * rate);
        const float a = 1.0f - std::exp(-2.0f * kPi * fc / rate);
        float lp1 = 0.0f, lp2 = 0.0f;
        for (float& v : buf)
        {
            lp1 += (v - lp1) * a;
            lp2 += (lp1 - lp2) * a;
            v = lp2;
        }
    }

    // 3 ms fade in (the clips start on the onset), 0.5 s fade out, peak at most kThunderPeak
    const size_t n = buf.size();
    const size_t in = std::min(n, size_t(0.003f * rate));
    for (size_t i = 0; i < in; ++i)
        buf[i] *= float(i) / float(in);
    const size_t fade = std::min(n, size_t(0.5f * rate));
    for (size_t i = 0; i < fade; ++i)
        buf[n - 1 - i] *= float(i) / float(fade);
    float peak = 1e-9f;
    for (float v : buf)
        peak = std::max(peak, std::fabs(v));
    const float g = (peak > kThunderPeak ? kThunderPeak / peak : 1.0f) * 32767.0f;
    std::vector<int16_t> pcm(n);
    for (size_t i = 0; i < n; ++i)
        pcm[i] = int16_t(std::clamp(buf[i] * g, -32767.0f, 32767.0f));
    return pcm;
}

std::vector<uint8_t> WrapWav(const std::vector<int16_t>& pcm, int sampleRate)
{
    const uint32_t dataBytes = uint32_t(pcm.size() * 2);
    std::vector<uint8_t> w(44 + dataBytes);
    auto put32 = [&](size_t at, uint32_t v) { std::memcpy(&w[at], &v, 4); };
    auto put16 = [&](size_t at, uint16_t v) { std::memcpy(&w[at], &v, 2); };
    std::memcpy(&w[0], "RIFF", 4);
    put32(4, 36 + dataBytes);
    std::memcpy(&w[8], "WAVEfmt ", 8);
    put32(16, 16);
    put16(20, 1); // PCM
    put16(22, 1); // mono
    put32(24, uint32_t(sampleRate));
    put32(28, uint32_t(sampleRate * 2));
    put16(32, 2);
    put16(34, 16);
    std::memcpy(&w[36], "data", 4);
    put32(40, dataBytes);
    if (dataBytes)
        std::memcpy(&w[44], pcm.data(), dataBytes);
    return w;
}

} // namespace Poseidon::Lightning
