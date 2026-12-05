#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Weather/Lightning.hpp>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

using namespace Poseidon::Lightning;

namespace
{
float Flat(void*, float, float) { return 20.0f; }

FlashSpawnContext Ctx()
{
    FlashSpawnContext c;
    c.cloudBase = 1200.0f;
    c.height = &Flat;
    return c;
}

float Dist(LVec a, LVec b)
{
    const float dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// Average a flash's channel brightness the way a renderer at `fps` would sample it.
std::vector<float> Frames(const Flash& f, float fps, float seconds)
{
    std::vector<float> out;
    const float dt = 1.0f / fps;
    for (float t = dt; t < seconds; t += dt)
        out.push_back(Evaluate(f, t, dt).channel);
    return out;
}
} // namespace

TEST_CASE("Thunder delay is distance over the speed of sound", "[World][Weather][Lightning]")
{
    REQUIRE(ThunderDelaySeconds(0.0f) == 0.0f);
    REQUIRE(ThunderDelaySeconds(343.0f) == Catch::Approx(1.0f));
    // the old rule of thumb: three seconds a kilometre
    REQUIRE(ThunderDelaySeconds(1000.0f) == Catch::Approx(2.915f).margin(0.01f));
    REQUIRE(ThunderDelaySeconds(10000.0f) == Catch::Approx(29.15f).margin(0.05f));
    REQUIRE(ThunderDelaySeconds(-5.0f) == 0.0f);
}

TEST_CASE("The thunder profile starts at the nearest piece of the channel", "[World][Weather][Lightning]")
{
    const Flash f = MakeFlash(0x1234u, 0.0, Kind::CloudToGround, {5000.0f, 0.0f, 5000.0f}, Ctx());
    const LVec listener = {5000.0f, 20.0f, 8000.0f};
    const ThunderProfile p = Profile(f, listener);
    // no part of the channel is nearer than the nearest point
    for (const Segment& s : f.segments)
    {
        REQUIRE(Dist(s.a, listener) >= p.nearest - 1e-3f);
        REQUIRE(Dist(s.b, listener) <= p.farthest + 1e-3f);
    }
    REQUIRE(p.delay == Catch::Approx(p.nearest / 343.0f));
    REQUIRE(p.rumble == Catch::Approx((p.farthest - p.nearest) / 343.0f));
    // a ~1 km tall channel seen from 3 km rumbles for a while, not an instant
    REQUIRE(p.rumble > 0.3f);
}

TEST_CASE("A cloud-to-ground flash has a leader then 1-4 return strokes 40-80 ms apart", "[World][Weather][Lightning]")
{
    int counts[5] = {};
    for (uint64_t h = 1; h <= 400; ++h)
    {
        const Flash f = MakeFlash(h * 7919u, 0.0, Kind::CloudToGround, {1000.0f, 0.0f, 1000.0f}, Ctx());
        REQUIRE(f.strokes.size() >= 1);
        REQUIRE(f.strokes.size() <= 4);
        ++counts[f.strokes.size()];
        // the stepped leader comes first
        REQUIRE(f.leaderTime > 0.03f);
        REQUIRE(f.leaderTime < 0.1f);
        REQUIRE(f.strokes[0].start == Catch::Approx(f.leaderTime));
        REQUIRE(f.strokes[0].peak == 1.0f);
        for (size_t i = 1; i < f.strokes.size(); ++i)
        {
            const float gap = f.strokes[i].start - f.strokes[i - 1].start;
            REQUIRE(gap >= 0.04f - 1e-5f);
            REQUIRE(gap <= 0.08f + 1e-5f);
            REQUIRE(f.strokes[i].peak < 1.0f); // subsequent strokes are weaker
        }
        // the bolt stays visible ~0.2-0.5 s, then is gone
        REQUIRE(f.Duration() > 0.2f);
        REQUIRE(f.Duration() < 1.0f);
    }
    // every stroke count turns up, and multi-stroke flashes are the majority
    for (int n = 1; n <= 4; ++n)
        REQUIRE(counts[n] > 20);
    REQUIRE(counts[2] + counts[3] + counts[4] > counts[1]);
}

TEST_CASE("The channel flickers: each return stroke is a separate peak", "[World][Weather][Lightning]")
{
    // a four-stroke flash sampled at 120 fps shows four rises
    Flash f;
    f.kind = Kind::CloudToGround;
    f.leaderTime = 0.06f;
    f.strokes = {{0.06f, 1.0f, 0.0f}, {0.12f, 0.6f, 0.0f}, {0.19f, 0.5f, 0.0f}, {0.26f, 0.7f, 0.0f}};
    const std::vector<float> fr = Frames(f, 120.0f, 0.6f);
    int peaks = 0; // local maxima: one per stroke
    for (size_t i = 1; i + 1 < fr.size(); ++i)
        if (fr[i] > 0.1f && fr[i] > fr[i - 1] && fr[i] >= fr[i + 1])
            ++peaks;
    REQUIRE(peaks == 4);
    // and it has faded by its duration
    REQUIRE(Evaluate(f, f.Duration(), 1.0f / 60.0f).channel < 0.02f);
}

TEST_CASE("A stroke between two frames is not missed (the frame integrates it)", "[World][Weather][Lightning]")
{
    Flash f;
    f.kind = Kind::CloudToGround;
    f.leaderTime = 0.0f;
    f.strokes = {{0.0105f, 1.0f, 0.0f}};
    // a 30 fps frame [0, 33 ms] contains the stroke's peak: its mean is substantial
    const float mean = Evaluate(f, 1.0f / 30.0f, 1.0f / 30.0f).channel;
    REQUIRE(mean > 0.4f);
    // the integral over a long window is ~ the stroke's energy whatever the window
    const float e1 = Evaluate(f, 2.0f, 2.0f).channel * 2.0f;
    const float e2 = Evaluate(f, 1.0f, 1.0f).channel * 1.0f;
    REQUIRE(e1 == Catch::Approx(e2).epsilon(0.05));
}

TEST_CASE("The stepped leader grows down before the return stroke", "[World][Weather][Lightning]")
{
    const Flash f = MakeFlash(99u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    const Envelope early = Evaluate(f, f.leaderTime * 0.3f);
    const Envelope late = Evaluate(f, f.leaderTime * 0.9f);
    REQUIRE(early.leaderFront < late.leaderFront);
    REQUIRE(late.leaderFront < 1.0f);
    // the leader is faint against the stroke that follows
    REQUIRE(early.channel < 0.1f);
    const Envelope stroke = Evaluate(f, f.leaderTime + 0.01f, 0.01f);
    REQUIRE(stroke.leaderFront == 1.0f);
    REQUIRE(stroke.channel > 0.5f);
}

TEST_CASE("The channel runs from the cloud base to the ground and branches", "[World][Weather][Lightning]")
{
    const Flash f = MakeFlash(4242u, 0.0, Kind::CloudToGround, {3000.0f, 0.0f, 3000.0f}, Ctx());
    REQUIRE(!f.segments.empty());
    REQUIRE(f.top.y >= 1200.0f);
    REQUIRE(f.ground.y == Catch::Approx(20.0f));
    // main channel is connected and ends on the ground
    std::vector<Segment> main;
    int branches = 0;
    for (const Segment& s : f.segments)
    {
        if (s.order == 0)
            main.push_back(s);
        else if (s.order != kHiddenOrder)
            ++branches;
        REQUIRE(s.leaderT >= 0.0f);
        REQUIRE(s.leaderT <= 1.0f);
        REQUIRE(s.a.y >= f.ground.y - 1.0f);
    }
    REQUIRE(Dist(main.front().a, f.top) < 1e-3f);
    REQUIRE(Dist(main.back().b, f.ground) < 1e-3f);
    for (size_t i = 1; i < main.size(); ++i)
        REQUIRE(Dist(main[i].a, main[i - 1].b) < 1e-3f);
    REQUIRE(branches > 0);
    // tortuous: longer than the straight line, but not absurdly
    const float straight = Dist(f.top, f.ground);
    float mainLen = 0.0f;
    for (const Segment& s : main)
        mainLen += Dist(s.a, s.b);
    REQUIRE(mainLen > straight * 1.05f);
    REQUIRE(mainLen < straight * 2.5f);
    // deterministic
    const Flash g = MakeFlash(4242u, 0.0, Kind::CloudToGround, {3000.0f, 0.0f, 3000.0f}, Ctx());
    REQUIRE(g.segments.size() == f.segments.size());
    REQUIRE(g.segments.back().b.x == f.segments.back().b.x);
}

TEST_CASE("Storms start at OFP's threshold and the rate grows with intensity", "[World][Weather][Lightning]")
{
    REQUIRE(StormIntensity(0.5f, 1.0f) == 0.0f);
    REQUIRE(StormIntensity(0.9f, 1.0f) == 0.0f);
    REQUIRE(StormIntensity(0.95f, 1.0f) > 0.0f);
    REQUIRE(StormIntensity(1.0f, 1.0f) == Catch::Approx(1.0f));
    // a set rain caps the storm: no thunder from a dry overcast
    REQUIRE(StormIntensity(1.0f, 0.0f) == 0.0f);
    REQUIRE(StormIntensity(1.0f, 0.45f) < StormIntensity(1.0f, 1.0f));
    REQUIRE(FlashRatePerMinute(0.0f) == 0.0f);
    REQUIRE(FlashRatePerMinute(0.2f) < FlashRatePerMinute(0.6f));
    REQUIRE(FlashRatePerMinute(1.0f) == Catch::Approx(20.0f));
}

TEST_CASE("The flash schedule is a closed form: every machine sees the same strikes", "[World][Weather][Lightning]")
{
    StormInputs in;
    in.overcast = 1.0f;
    in.rainCap = 1.0f;
    in.mapSize = 12800.0f;
    in.camera = {6400.0f, 0.0f, 6400.0f};
    int flashes = 0, cg = 0;
    const int64_t s0 = 36000; // an hour in
    const int64_t slots = 6000; // ten minutes
    for (int64_t s = s0; s < s0 + slots; ++s)
    {
        Flash a, b;
        StormInputs other = in;
        other.camera = {100.0f, 0.0f, 12000.0f}; // another player, elsewhere on the map
        const int na = FlashesInSlot(s, in, Ctx(), &a);
        const int nb = FlashesInSlot(s, other, Ctx(), &b);
        REQUIRE(na == nb);
        if (na)
        {
            ++flashes;
            cg += a.kind == Kind::CloudToGround;
            REQUIRE(a.id == b.id);
            REQUIRE(a.ground.x == b.ground.x);
            REQUIRE(a.ground.z == b.ground.z);
            REQUIRE(a.start >= double(s) * kSlotSeconds);
            REQUIRE(a.start < double(s + 1) * kSlotSeconds);
        }
    }
    // ten minutes of a full storm: ~20 a minute if a cell is alive the whole time
    REQUIRE(flashes > 40);
    REQUIRE(flashes < 300);
    // most flashes stay in the cloud
    REQUIRE(cg > flashes / 8);
    REQUIRE(cg < flashes / 2);
}

TEST_CASE("Strikes cluster under the storm cells, not uniformly", "[World][Weather][Lightning]")
{
    StormInputs in;
    in.overcast = 1.0f;
    in.mapSize = 12800.0f;
    std::vector<float> nearCell;
    int total = 0;
    for (int64_t s = 0; s < 120000; ++s) // over three hours: many cells
    {
        Flash f;
        if (!FlashesInSlot(s, in, Ctx(), &f))
            continue;
        StormInputs at = in;
        at.netTimeSeconds = double(s) * kSlotSeconds;
        Cell cells[2];
        const int n = StormCells(at, cells);
        REQUIRE(n > 0);
        float best = 1e30f;
        for (int i = 0; i < n; ++i)
        {
            const float dx = f.ground.x - cells[i].centre.x, dz = f.ground.z - cells[i].centre.z;
            best = std::min(best, std::sqrt(dx * dx + dz * dz) / cells[i].radius);
        }
        nearCell.push_back(best);
        ++total;
    }
    REQUIRE(total > 500);
    // a Gaussian of sigma <= 0.45 radius: about 85% within one radius of a cell centre. A uniform
    // spread over the map would put well under half there.
    const auto within = std::count_if(nearCell.begin(), nearCell.end(), [](float d) { return d < 1.0f; });
    REQUIRE(double(within) / double(total) > 0.75);
}

TEST_CASE("Rain is pulled up under a cell and not far from one", "[World][Weather][Lightning]")
{
    StormInputs in;
    in.overcast = 1.0f;
    in.mapSize = 12800.0f;
    in.netTimeSeconds = 5000.0;
    Cell cells[2];
    const int n = StormCells(in, cells);
    REQUIRE(n > 0);
    int best = 0;
    for (int i = 1; i < n; ++i)
        if (cells[i].weight > cells[best].weight)
            best = i;
    in.camera = cells[best].centre;
    const float under = RainPull(in);
    in.camera = {cells[best].centre.x + 60000.0f, 0.0f, cells[best].centre.z};
    const float far = RainPull(in);
    REQUIRE(under > 0.2f);
    REQUIRE(far < 0.01f);
    in.overcast = 0.5f;
    REQUIRE(RainPull(in) == 0.0f);
}

TEST_CASE("Near thunder starts with a crack, far thunder is low and long", "[World][Weather][Lightning]")
{
    const Flash f = MakeFlash(777u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    const int sr = 22050;
    ThunderProfile pn, pf;
    const std::vector<int16_t> nearS = SynthesizeThunder(f, {f.ground.x + 300.0f, 20.0f, f.ground.z}, sr, &pn);
    const std::vector<int16_t> farS = SynthesizeThunder(f, {f.ground.x + 12000.0f, 20.0f, f.ground.z}, sr, &pf);
    REQUIRE(!nearS.empty());
    REQUIRE(!farS.empty());
    // seen from 300 m a ~1.2 km channel's pieces arrive over more than half a second
    REQUIRE(pn.rumble > 0.5f);
    // the first 150 ms of the near one hold its loudest part (the crack)
    auto peakIn = [](const std::vector<int16_t>& v, size_t a, size_t b)
    {
        int m = 0;
        for (size_t i = a; i < std::min(b, v.size()); ++i)
            m = std::max(m, std::abs(int(v[i])));
        return m;
    };
    REQUIRE(peakIn(nearS, 0, size_t(0.15 * sr)) > 10000);
    // high-frequency content: mean |first difference| relative to the mean |amplitude|. A crack
    // is sharp; far thunder is a low rumble.
    auto sharpness = [](const std::vector<int16_t>& v, size_t a, size_t b)
    {
        double d = 0.0, m = 0.0;
        for (size_t i = a + 1; i < std::min(b, v.size()); ++i)
        {
            d += std::abs(double(v[i]) - double(v[i - 1]));
            m += std::abs(double(v[i]));
        }
        return m > 0.0 ? d / m : 0.0;
    };
    const double sn = sharpness(nearS, 0, size_t(0.5 * sr));
    const double sf = sharpness(farS, 0, size_t(0.5 * sr));
    REQUIRE(sn > sf * 2.0);
    // too far: nothing at all (heat lightning)
    REQUIRE(SynthesizeThunder(f, {f.ground.x + 40000.0f, 20.0f, f.ground.z}, sr, nullptr).empty());
}

TEST_CASE("Thunder leaves the mixer headroom", "[World][Weather][Lightning]")
{
    // THUNDER-SOUND: the 3D gain of a strike inside 500 m is 1 and the mixer hard-clips at 0 dBFS
    // after the reverb and every other sound are added: the thunder itself peaks at -6 dBFS.
    const Flash f = MakeFlash(4242u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    for (float d : {300.0f, 1500.0f, 6000.0f})
    {
        const std::vector<int16_t> s = SynthesizeThunder(f, {f.ground.x + d, 20.0f, f.ground.z}, 22050, nullptr);
        REQUIRE(!s.empty());
        int peak = 0;
        for (int16_t v : s)
            peak = std::max(peak, std::abs(int(v)));
        REQUIRE(peak <= int(kThunderPeak * 32767.0f) + 1);
        REQUIRE(peak > int(kThunderPeak * 32767.0f * 0.9f));
    }
}

TEST_CASE("The thunder bank is chosen by distance and varied", "[World][Weather][Lightning]")
{
    REQUIRE(BandFor(Kind::CloudToGround, 400.0f) == ThunderBand::Near);
    REQUIRE(BandFor(Kind::CloudToGround, 2000.0f) == ThunderBand::Mid);
    REQUIRE(BandFor(Kind::CloudToGround, 6000.0f) == ThunderBand::Far);
    // a flash in the cloud has no crack, however close
    REQUIRE(BandFor(Kind::IntraCloud, 400.0f) == ThunderBand::Mid);

    // never the clip played last, and every clip comes up
    int seen[4] = {};
    int last = -1;
    for (uint64_t id = 1; id < 400; ++id)
    {
        const int i = PickClip(Mix64(id), 4, last);
        REQUIRE(i >= 0);
        REQUIRE(i < 4);
        REQUIRE(i != last);
        ++seen[i];
        last = i;
    }
    for (int n : seen)
        REQUIRE(n > 40);
    REQUIRE(PickClip(5u, 1, 0) == 0);
    REQUIRE(PickClip(5u, 0, -1) == -1);

    // a recording: 2 s of a 60 Hz roll at full scale
    ThunderClip clip;
    clip.sampleRate = 48000;
    clip.pcm.resize(96000);
    for (size_t i = 0; i < clip.pcm.size(); ++i)
        clip.pcm[i] = std::sin(2.0f * 3.14159265f * 60.0f * float(i) / 48000.0f);
    const Flash a = MakeFlash(11u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    const Flash b = MakeFlash(12u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    const ThunderProfile pa = Profile(a, {a.ground.x + 600.0f, 20.0f, a.ground.z});
    const ThunderProfile pb = Profile(b, {b.ground.x + 600.0f, 20.0f, b.ground.z});
    int rate = 0;
    const std::vector<int16_t> ra = RenderThunderFromClips(a, pa, clip, &clip, &rate);
    const std::vector<int16_t> rb = RenderThunderFromClips(b, pb, clip, nullptr, &rate);
    REQUIRE(rate == 48000);
    REQUIRE(!ra.empty());
    REQUIRE(!rb.empty());
    // pitch varies per flash, so the lengths differ (and the long channel adds a later roll)
    REQUIRE(ra.size() != rb.size());
    for (const auto* v : {&ra, &rb})
    {
        int peak = 0;
        for (int16_t s : *v)
            peak = std::max(peak, std::abs(int(s)));
        REQUIRE(peak <= int(kThunderPeak * 32767.0f) + 1);
    }
    // the distance beyond the recording's own takes the highs off: a 4 kHz tone loses far more at
    // 8 km than at the band's nominal distance
    ThunderClip hi = clip;
    for (size_t i = 0; i < hi.pcm.size(); ++i)
        hi.pcm[i] = 0.4f * std::sin(2.0f * 3.14159265f * 4000.0f * float(i) / 48000.0f);
    const Flash ic = MakeFlash(13u, 0.0, Kind::IntraCloud, {0.0f, 0.0f, 0.0f}, Ctx());
    ThunderProfile pn = Profile(ic, {0.0f, 20.0f, 0.0f}), pf = pn;
    pn.nearest = BandNominalDistance(ThunderBand::Far);
    pf.nearest = 8000.0f + BandNominalDistance(ThunderBand::Far);
    pn.rumble = pf.rumble = 0.0f;
    auto rms = [](const std::vector<int16_t>& v)
    {
        double e = 0.0;
        for (size_t i = v.size() / 4; i < v.size() / 2; ++i)
            e += double(v[i]) * double(v[i]);
        return std::sqrt(e / double(std::max<size_t>(1, v.size() / 4)));
    };
    const double near4k = rms(RenderThunderFromClips(ic, pn, hi, nullptr, nullptr));
    const double far4k = rms(RenderThunderFromClips(ic, pf, hi, nullptr, nullptr));
    REQUIRE(far4k < near4k * 0.1);
}

TEST_CASE("The rumble lengthens with the channel", "[World][Weather][Lightning]")
{
    // a ground flash's hidden in-cloud channel makes it roll on long after the crack
    const Flash cg = MakeFlash(31u, 0.0, Kind::CloudToGround, {0.0f, 0.0f, 0.0f}, Ctx());
    REQUIRE(Profile(cg, {2000.0f, 20.0f, 0.0f}).rumble > 3.0f);
    // an intra-cloud discharge runs kilometres sideways: from below it rolls far longer than a
    // short cloud-to-ground channel seen from the same distance
    const Flash ic = MakeFlash(31u, 0.0, Kind::IntraCloud, {0.0f, 0.0f, 0.0f}, Ctx());
    REQUIRE(ic.channelLength > 2900.0f);
    const ThunderProfile p = Profile(ic, {0.0f, 20.0f, 4000.0f});
    REQUIRE(p.rumble > 3.0f);
}

TEST_CASE("The WAV wrapper writes a valid RIFF header", "[World][Weather][Lightning]")
{
    const std::vector<int16_t> pcm(100, 7);
    const std::vector<uint8_t> w = WrapWav(pcm, 22050);
    REQUIRE(w.size() == 44 + 200);
    REQUIRE(std::string(w.begin(), w.begin() + 4) == "RIFF");
    REQUIRE(std::string(w.begin() + 8, w.begin() + 12) == "WAVE");
    REQUIRE(std::string(w.begin() + 36, w.begin() + 40) == "data");
}
