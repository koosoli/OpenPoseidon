#include <Poseidon/World/Weather/LightningDirector.hpp>

#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Audio/Streaming/WaveStream.hpp>
#include <Poseidon/Audio/SoundScene.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Foundation/Platform/EnvOnce.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/Scene/Camera/Camera.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Weather/WindModel.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace Poseidon::Lightning
{
namespace
{
bool EnvOn(const char* v) { return !(v && v[0] == '0'); }
float EnvF(const char* v, float def) { return v ? std::strtof(v, nullptr) : def; }

bool BoltOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_BOLT")); }
bool CloudOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_CLOUD")); }
bool GroundOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_GROUND")); }
bool SynthOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_THUNDER_SYNTH")); }
bool BankOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_THUNDER_BANK")); }
bool CellsOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_CELLS")); }
bool RainOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_RAIN")); }
bool CloseOn() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_CLOSE")); }
bool LogOn()
{
    const char* v = POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_LOG");
    return v && v[0] == '1';
}
float TimeScale()
{
    static const float k = std::clamp(EnvF(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_TIMESCALE"), 1.0f), 1.0f, 100.0f);
    return k;
}
float RateScale()
{
    static const float k = std::clamp(EnvF(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_RATE"), 1.0f), 0.0f, 50.0f);
    return k;
}
float ThunderGain()
{
    static const float k = std::clamp(EnvF(POSEIDON_GETENV_ONCE("POSEIDON_THUNDER_GAIN"), 1.0f), 0.0f, 8.0f);
    return k;
}

struct TestStrike
{
    bool on = false;
    float x = 0, z = 0, t0 = 0, period = 10;
    int kind = 1;
};
const TestStrike& Test()
{
    static const TestStrike t = []
    {
        TestStrike s;
        if (const char* v = POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING_TEST"))
        {
            float k = 1.0f;
            const int n = std::sscanf(v, "%f,%f,%f,%f,%f", &s.x, &s.z, &s.t0, &s.period, &k);
            s.on = n >= 4 && s.period > 0.05f;
            s.kind = n >= 5 ? int(k) : 1;
        }
        return s;
    }();
    return t;
}

float HeightAt(void*, float x, float z)
{
    return GLandscape ? GLandscape->SurfaceY(x, z) : 0.0f;
}

uint64_t Splitmix(uint64_t& s)
{
    s += 0x9E3779B97F4A7C15ull;
    return Mix64(s);
}
float LocalU(uint64_t& s) { return float(Splitmix(s) >> 40) * (1.0f / 16777216.0f); }

constexpr int kSampleRate = 22050;
// The DX8 volume model: the reference distance is sqrt(volume) * 30 m and the gain falls as
// ref / d beyond it -- spherical spreading. 500 m: a strike inside it is at full level.
constexpr float kThunderRefDistance = 500.0f;

// THUNDER-SOUND: the recordings, CfgOPThunder in the @OP_Thunder pack (near[], mid[], far[] file
// names). Read on the main thread at the first flash; each recording is decoded once, on the
// synthesis worker, and kept (a dozen mono clips, ~10 MB).
struct ClipBank
{
    bool read = false;
    std::vector<std::string> files[kThunderBands];
    int last[kThunderBands] = {-1, -1, -1};
    std::mutex m;
    std::unordered_map<std::string, std::shared_ptr<const ThunderClip>> cache; // null: failed to decode
};
ClipBank& Bank()
{
    static ClipBank b;
    return b;
}

void ReadBank()
{
    ClipBank& b = Bank();
    if (b.read)
        return;
    b.read = true;
    const ParamEntry* cls = Pars.FindEntry("CfgOPThunder");
    if (!cls)
        return;
    const char* names[kThunderBands] = {"near", "mid", "far"};
    for (int band = 0; band < kThunderBands; ++band)
    {
        const ParamEntry* e = cls->FindEntry(names[band]);
        if (!e || !e->IsArray())
            continue;
        for (int i = 0; i < e->GetSize(); ++i)
        {
            const RString name = GetSoundName(RString((*e)[i]));
            if (name.GetLength() > 0)
                b.files[band].emplace_back(static_cast<const char*>(name));
        }
    }
}

std::shared_ptr<const ThunderClip> LoadClip(const std::string& file)
{
    ClipBank& b = Bank();
    {
        std::lock_guard<std::mutex> lk(b.m);
        if (auto it = b.cache.find(file); it != b.cache.end())
            return it->second;
    }
    std::shared_ptr<ThunderClip> clip;
    if (Ref<WaveStream> s = SoundLoadFile(file.c_str()))
    {
        auto c = std::make_shared<ThunderClip>();
        if (DecodeThunderClip(*s, *c))
            clip = std::move(c);
    }
    if (!clip)
        LOG_WARN(World, "Lightning: thunder recording {} could not be decoded; that one falls back to the synthesis",
                 file);
    std::lock_guard<std::mutex> lk(b.m);
    b.cache[file] = clip;
    return clip;
}
} // namespace

bool DecodeThunderClip(WaveStream& s, ThunderClip& out)
{
    WAVEFORMATEX fmt{};
    s.GetFormat(fmt);
    if (fmt.wBitsPerSample != 16 || fmt.nChannels < 1 || fmt.nSamplesPerSec < 8000)
        return false;
    const int ch = int(fmt.nChannels);
    const int total = s.GetUncompressedSize();
    if (total <= 0)
        return false;
    std::vector<int16_t> raw(size_t(total) / 2);
    const int got = s.GetData(raw.data(), 0, total);
    if (got <= 0)
        return false;
    const size_t frames = size_t(got) / 2 / size_t(ch);
    out.sampleRate = int(fmt.nSamplesPerSec);
    out.pcm.resize(frames);
    for (size_t i = 0; i < frames; ++i)
    {
        float v = 0.0f;
        for (int c = 0; c < ch; ++c)
            v += float(raw[i * size_t(ch) + size_t(c)]);
        out.pcm[i] = v / (32768.0f * float(ch));
    }
    return frames > 0;
}

std::vector<uint8_t> ThunderWav(const Flash& flash, LVec listener, const std::string& mainFile,
                                const std::string& layerFile)
{
    ThunderProfile p = Profile(flash, listener);
    if (p.nearest > kAudibleRange)
        return {};
    if (!mainFile.empty())
    {
        const std::shared_ptr<const ThunderClip> clip = LoadClip(mainFile);
        const std::shared_ptr<const ThunderClip> layer = layerFile.empty() ? nullptr : LoadClip(layerFile);
        if (clip)
        {
            int rate = 0;
            std::vector<int16_t> pcm = RenderThunderFromClips(flash, p, *clip, layer.get(), &rate);
            if (!pcm.empty())
                return WrapWav(pcm, rate);
        }
    }
    return WrapWav(SynthesizeThunder(flash, listener, kSampleRate, &p), kSampleRate);
}

bool BankAvailable()
{
    ReadBank();
    const ClipBank& b = Bank();
    return BankOn() && !b.files[0].empty() && !b.files[1].empty() && !b.files[2].empty();
}

bool Enabled() { return EnvOn(POSEIDON_GETENV_ONCE("POSEIDON_LIGHTNING")); }

struct Director::Live
{
    Flash flash;
    ThunderProfile profile;
    bool thunderWanted = false;
    bool thunderDone = false;
    double thunderDue = 0.0;
    std::future<std::vector<uint8_t>> wav;
    Ref<IWave> wave;
    LVec listener;
    std::string source; //!< the recording played, or "synthesised" (log)
};

Director& GLightning()
{
    static Director d;
    return d;
}

int Director::LiveFlashes() const { return int(_live.size()); }

void Director::Reset()
{
    for (Live* l : _live)
    {
        if (l->wav.valid())
            l->wav.wait();
        delete l;
    }
    _live.clear();
    _haveSlot = false;
    _nextLocal = _nextTest = -1.0;
    _rainPull = 0.0f;
}

void Director::Spawn(Flash&& f, float camX, float camY, float camZ)
{
    if (_live.size() >= 8)
        return; // a storm in a frame-rate collapse must not pile up thunder
    Live* l = new Live;
    l->flash = std::move(f);
    l->listener = {camX, camY, camZ};
    l->profile = Profile(l->flash, l->listener);
    l->thunderWanted = l->profile.nearest <= kAudibleRange && GSoundsys != nullptr;
    l->thunderDue = l->flash.start + (l->flash.kind == Kind::CloudToGround ? l->flash.leaderTime : 0.0f) +
                    l->profile.delay;
    if (l->thunderWanted && SynthOn())
    {
        // a recording from the bank, or the synthesis when there is none; either takes a few ms (the
        // first use of a recording decodes it) and runs while the sound is still on its way
        std::string mainFile, layerFile;
        if (BankAvailable())
        {
            ClipBank& b = Bank();
            const int band = int(BandFor(l->flash.kind, l->profile.nearest));
            const std::vector<std::string>& files = b.files[band];
            const int i = PickClip(l->flash.id, int(files.size()), b.last[band]);
            b.last[band] = i;
            mainFile = files[size_t(i)];
            const int j = PickClip(Mix64(l->flash.id + 1), int(files.size()), i);
            if (j != i)
                layerFile = files[size_t(j)];
        }
        const Flash copy = l->flash;
        const LVec lis = l->listener;
        l->wav = std::async(std::launch::async, [copy, lis, mainFile, layerFile]
                            { return ThunderWav(copy, lis, mainFile, layerFile); });
        l->source = mainFile.empty() ? "synthesised" : mainFile;
    }
    if (LogOn())
        LOG_INFO(World, "Lightning: flash {:016x} {} at ({:.0f}, {:.0f}) t={:.3f}{} strokes {} channel {:.0f} m, "
                        "nearest {:.0f} m, thunder due +{:.2f} s, rumble {:.1f} s{}",
                 l->flash.id, l->flash.kind == Kind::CloudToGround ? "CG" : "IC", l->flash.ground.x, l->flash.ground.z,
                 l->flash.start, l->flash.local ? " local" : "", l->flash.strokes.size(), l->flash.channelLength,
                 l->profile.nearest, l->thunderDue - l->flash.start, l->profile.rumble,
                 l->thunderWanted ? "" : " (too far to hear)");
    _live.push_back(l);
}

void Director::Update(float overcast, float rainCap)
{
    if (!GScene || !GScene->GetCamera() || !GLandscape)
        return;
    const Vector3 cam = GScene->GetCamera()->Position();
    const double now = double(Glob.NetTime().toInt()) * 1e-3;

    StormInputs in;
    in.netTimeSeconds = now;
    in.overcast = overcast;
    in.rainCap = rainCap;
    in.camera = {cam.X(), cam.Y(), cam.Z()};
    in.mapSize = float(GLandscape->GetLandRange()) * GLandscape->GetLandGrid();
    {
        const WindSample& w = GWindModel().Sample();
        in.windDirRad = w.meanDirectionRad;
        in.windSpeed = std::max(w.meanSpeed, 4.0f);
    }
    FlashSpawnContext ctx;
    ctx.cloudBase = 1200.0f;
    ctx.height = &HeightAt;

    const float intensity = StormIntensity(overcast, rainCap);
    _rainPull = RainOn() ? Lightning::RainPull(in) : 0.0f;

    // The shared schedule: every 100 ms slot since the last tick (no catch-up after a pause, a
    // load or a clock correction -- a burst of a hundred flashes helps nobody).
    const int64_t slot = int64_t(std::floor(now / kSlotSeconds));
    if (!_haveSlot || slot - _lastSlot > 50 || slot < _lastSlot)
    {
        _lastSlot = slot - 1;
        _haveSlot = true;
    }
    const float rate = RateScale();
    for (int64_t s = _lastSlot + 1; s <= slot; ++s)
    {
        if (intensity <= 0.0f || rate <= 0.0f)
            break;
        Flash f;
        if (CellsOn())
        {
            // the lever multiplies the chance per slot: a different hash stream per multiple
            int got = 0;
            const int reps = std::max(1, int(std::ceil(rate)));
            for (int k = 0; k < reps && !got; ++k)
            {
                StormInputs ki = in;
                ki.seed = in.seed + uint32_t(k) * 7919u;
                if (rate < 1.0f && Hash01(uint64_t(s) * 31ull + 5ull) > rate)
                    break;
                got = FlashesInSlot(s, ki, ctx, &f);
            }
            if (!got)
                continue;
        }
        else
        {
            // the 2001 placement: anywhere in a 3 km square round the camera, at least 300 m off
            const double p = double(FlashRatePerMinute(intensity)) * rate / 60.0 * kSlotSeconds;
            if (LocalU(_localSeed) >= p)
                continue;
            float dx = (LocalU(_localSeed) - 0.5f) * 3000.0f, dz = (LocalU(_localSeed) - 0.5f) * 3000.0f;
            const float d = std::sqrt(dx * dx + dz * dz);
            if (d < 300.0f)
            {
                const float k = 300.0f / std::max(d, 1.0f);
                dx *= k;
                dz *= k;
            }
            const Kind kind = LocalU(_localSeed) < kGroundStrikeShare ? Kind::CloudToGround : Kind::IntraCloud;
            f = MakeFlash(Splitmix(_localSeed), double(s) * kSlotSeconds, kind, {cam.X() + dx, 0.0f, cam.Z() + dz},
                          ctx);
            f.local = true;
        }
        Spawn(std::move(f), cam.X(), cam.Y(), cam.Z());
    }
    _lastSlot = slot;

    // The rare close strike: cosmetic, local, only under a storm cell (rain pull is the proxy for
    // "the cell is overhead"), about once in five minutes there.
    if (CloseOn() && intensity > 0.0f && CellsOn())
    {
        if (_nextLocal < 0.0)
            _nextLocal = now + 60.0 + 240.0 * LocalU(_localSeed);
        if (now >= _nextLocal)
        {
            _nextLocal = now + (120.0 + 360.0 * LocalU(_localSeed)) / std::max(0.2f, intensity);
            if (_rainPull > 0.25f || !RainOn())
            {
                const float ang = LocalU(_localSeed) * 6.2831853f, r = 150.0f + 300.0f * LocalU(_localSeed);
                Flash f = MakeFlash(Splitmix(_localSeed), now, Kind::CloudToGround,
                                    {cam.X() + r * std::cos(ang), 0.0f, cam.Z() + r * std::sin(ang)}, ctx);
                f.local = true;
                Spawn(std::move(f), cam.X(), cam.Y(), cam.Z());
            }
        }
    }

    // Dev: a strike at a fixed place on a fixed period, whatever the weather (captures).
    if (const TestStrike& t = Test(); t.on)
    {
        const double mission = double(Glob.time.toInt()) * 1e-3;
        if (_nextTest < 0.0)
            _nextTest = t.t0;
        if (mission >= _nextTest)
        {
            _nextTest += t.period;
            if (_nextTest < mission)
                _nextTest = mission + t.period;
            Flash f = MakeFlash(Mix64(uint64_t(mission * 1000.0) + 99u), now,
                                t.kind ? Kind::CloudToGround : Kind::IntraCloud, {t.x, 0.0f, t.z}, ctx);
            f.local = true;
            Spawn(std::move(f), cam.X(), cam.Y(), cam.Z());
        }
    }

    UpdateThunder(now);

    // retire flashes whose light has faded and whose thunder is done (or will never come)
    const float ts = TimeScale();
    for (size_t i = 0; i < _live.size();)
    {
        Live* l = _live[i];
        const bool lightDone = now > l->flash.start + double(l->flash.Duration() * ts);
        const bool soundDone = !l->thunderWanted || l->thunderDone;
        if (lightDone && soundDone && (!l->wave || l->wave->IsTerminated() || l->wave->IsStopped()))
        {
            if (l->wav.valid())
                l->wav.wait();
            delete l;
            _live.erase(_live.begin() + std::ptrdiff_t(i));
            continue;
        }
        ++i;
    }
}

void Director::UpdateThunder(double now)
{
    for (Live* l : _live)
    {
        if (!l->thunderWanted || l->thunderDone || now + 0.008 < l->thunderDue)
            continue;
        const float vol = kThunderRefDistance / 30.0f * (kThunderRefDistance / 30.0f);
        const Vector3 at(l->profile.nearestPoint.x, l->profile.nearestPoint.y, l->profile.nearestPoint.z);
        if (SynthOn())
        {
            if (!l->wav.valid())
            {
                l->thunderDone = true;
                continue;
            }
            if (l->wav.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                continue; // still synthesising: start it the moment it is ready
            const std::vector<uint8_t> bytes = l->wav.get();
            l->thunderDone = true;
            if (bytes.size() <= 44 || !GSoundsys)
                continue;
            if (const char* dir = POSEIDON_GETENV_ONCE("POSEIDON_THUNDER_DUMP"))
            {
                char name[512];
                std::snprintf(name, sizeof name, "%s/thunder_%s_%05.0fm_%016llx.wav", dir,
                              l->flash.kind == Kind::CloudToGround ? "cg" : "ic", l->profile.nearest,
                              (unsigned long long)l->flash.id);
                if (FILE* fp = std::fopen(name, "wb"))
                {
                    std::fwrite(bytes.data(), 1, bytes.size(), fp);
                    std::fclose(fp);
                }
            }
            IWave* wave = GSoundsys->CreateWaveFromMemory(bytes.data(), bytes.size(), ".wav", true);
            if (!wave)
                continue;
            l->wave = wave;
            wave->SetVolume(vol * ThunderGain() * ThunderGain(), 1.0f, true);
            wave->SetPosition(at, VZero, true);
            wave->Repeat(1);
            wave->Play();
        }
        else
        {
            l->thunderDone = true;
            if (!GSoundScene)
                continue;
            const bool heavy = l->flash.kind == Kind::CloudToGround;
            const ParamEntry& cfg = Pars >> "CfgEffects" >> (heavy ? "ThunderboltHeavy" : "ThunderboltNorm");
            SoundPars pars;
            GetValue(pars, cfg >> (l->profile.nearest > 1000.0f ? "soundFar" : "soundNear"));
            IWave* sound = GSoundScene->OpenAndPlayOnce(pars.name, at, VZero, pars.vol * ThunderGain(), pars.freq);
            if (sound)
            {
                GSoundScene->AddSound(sound);
                l->wave = sound;
            }
        }
        if (LogOn())
            LOG_INFO(World, "Lightning: thunder {:016x} started {:.3f} s after the flash (expected {:.3f} = {:.0f} m / "
                            "343 m/s{}), {}",
                     l->flash.id, now - l->flash.start, l->thunderDue - l->flash.start, l->profile.nearest,
                     l->flash.kind == Kind::CloudToGround ? " + leader" : "", SynthOn() ? l->source : std::string("sample"));
    }
}

void Director::CollectRender(std::vector<float>& out, float camX, float camY, float camZ)
{
    out.clear();
    if (_live.empty())
    {
        _lastCollect = -1.0;
        return;
    }
    const double now = double(Glob.NetTime().toInt()) * 1e-3;
    float frame = _lastCollect > 0.0 ? float(now - _lastCollect) : 1.0f / 60.0f;
    frame = std::clamp(frame, 1.0f / 240.0f, 1.0f / 20.0f);
    _lastCollect = now;
    const float ts = TimeScale();
    const bool bolt = BoltOn(), cloud = CloudOn(), ground = GroundOn();

    out.resize(12, 0.0f);
    float bestCloud = 0.0f, bestGround = 0.0f;
    bool any = false;
    for (const Live* l : _live)
    {
        const Flash& f = l->flash;
        const float t = float(now - f.start) / ts;
        if (t < 0.0f || t > f.Duration())
            continue;
        any = true;
        const Envelope e = Evaluate(f, t, frame / ts);
        const float dx = f.top.x - camX, dz = f.top.z - camZ;
        const float d2 = dx * dx + dz * dz;
        // the cloud light: the one that will look brightest from here
        const float cloudPower = e.light * (f.kind == Kind::CloudToGround ? 1.0f : 0.8f);
        const float cScore = cloudPower / (1.0f + d2 / (8000.0f * 8000.0f));
        if (cloud && cScore > bestCloud)
        {
            bestCloud = cScore;
            out[0] = f.cloudLight.x, out[1] = f.cloudLight.y, out[2] = f.cloudLight.z, out[3] = cloudPower;
            out[8] = f.cloudLightRadius;
        }
        // the ground light: a CG lights round its strike from low on the channel; an IC flash lights
        // the land broadly through the cloud base, much dimmer
        const float gPower = f.kind == Kind::CloudToGround ? e.light : 0.25f * e.light;
        const float gx = f.kind == Kind::CloudToGround ? f.ground.x : f.top.x;
        const float gz = f.kind == Kind::CloudToGround ? f.ground.z : f.top.z;
        const float gy = f.kind == Kind::CloudToGround ? f.ground.y + std::min(250.0f, 0.2f * (f.top.y - f.ground.y))
                                                       : 1100.0f;
        const float gdx = gx - camX, gdz = gz - camZ;
        const float gScore = gPower / (1.0f + (gdx * gdx + gdz * gdz) / (3000.0f * 3000.0f));
        if (ground && gScore > bestGround)
        {
            bestGround = gScore;
            out[4] = gx, out[5] = gy, out[6] = gz, out[7] = gPower;
            out[11] = f.kind == Kind::CloudToGround ? 1200.0f : 2000.0f;
        }
        if (!bolt || f.kind != Kind::CloudToGround)
            continue;
        for (const Segment& s : f.segments)
        {
            if (s.order == kHiddenOrder || s.leaderT > e.leaderFront + 1e-4f)
                continue;
            float b = s.order == 0 ? e.channel : e.branches * (s.order == 1 ? 1.0f : 0.6f);
            // the leader's growing tips are its brightest part
            if (e.leaderFront < 1.0f && s.leaderT > e.leaderFront - 0.06f)
                b *= 3.0f;
            if (b < 0.002f)
                continue;
            if (out.size() >= 12 + 8 * 4096)
                break;
            const float w[8] = {s.a.x, s.a.y, s.a.z, s.width, s.b.x, s.b.y, s.b.z, b};
            out.insert(out.end(), w, w + 8);
        }
    }
    if (!any)
    {
        out.clear();
        return;
    }
    out[9] = 1.0f; // hold the exposure: the eye does not adapt to a 0.3 s flash
    out[10] = GLandscape ? GLandscape->GetRainDensity() : 0.0f;
}

} // namespace Poseidon::Lightning
