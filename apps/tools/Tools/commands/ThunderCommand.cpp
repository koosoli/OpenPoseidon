#include "ThunderCommand.hpp"

#include <Poseidon/Audio/Streaming/WaveStream.hpp>
#include <Poseidon/IO/FileServer.hpp>
#include <Poseidon/IO/FileServerMT.hpp>
#include <Poseidon/World/Weather/Lightning.hpp>
#include <Poseidon/World/Weather/LightningDirector.hpp>

#if defined(POSEIDON_TOOLS_STEAMAUDIO)
#include <PoseidonSteamAudio/EFXPresets.hpp>
#include <PoseidonSteamAudio/Mixer.hpp>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace PoseidonTools
{
namespace
{
namespace L = Poseidon::Lightning;
namespace fs = std::filesystem;

struct Options
{
    std::string bank;
    std::string out = ".";
    std::vector<float> distances = {500.0f, 1500.0f, 5000.0f};
    std::string kind = "cg";
    std::string input;
    uint64_t seed = 7;
    int count = 1;
    bool noReverb = false;
    bool headphones = false;
    bool synth = false;
};

std::vector<std::string> BankFiles(const std::string& dir, const char* prefix)
{
    std::vector<std::string> out;
    if (dir.empty() || !fs::is_directory(dir))
        return out;
    for (const auto& e : fs::directory_iterator(dir))
    {
        const std::string name = e.path().filename().string();
        if (e.is_regular_file() && name.rfind(prefix, 0) == 0 && e.path().extension() == ".ogg")
            out.push_back(fs::absolute(e.path()).string());
    }
    std::sort(out.begin(), out.end());
    return out;
}

// A flash whose nearest channel piece is `target` metres from `lis`.
L::Flash FlashAt(uint64_t id, L::Kind kind, float target, L::LVec lis, L::ThunderProfile& prof)
{
    L::FlashSpawnContext ctx;
    float d = target;
    L::Flash f;
    for (int it = 0; it < 6; ++it)
    {
        f = L::MakeFlash(id, 0.0, kind, {lis.x + d, 0.0f, lis.z}, ctx);
        prof = L::Profile(f, lis);
        if (std::fabs(prof.nearest - target) < 0.02f * target)
            break;
        d = std::max(10.0f, d + (target - prof.nearest));
    }
    return f;
}

bool WriteStereoWav(const std::string& path, const std::vector<float>& lr, int rate, float& peak, long& clipped)
{
    peak = 0.0f;
    clipped = 0;
    std::vector<int16_t> pcm(lr.size());
    for (size_t i = 0; i < lr.size(); ++i)
    {
        const float v = lr[i];
        peak = std::max(peak, std::fabs(v));
        if (std::fabs(v) >= 0.999f)
            ++clipped;
        pcm[i] = int16_t(std::lround(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
    }
    std::ofstream f(path, std::ios::binary);
    if (!f)
        return false;
    const uint32_t dataBytes = uint32_t(pcm.size() * 2);
    auto put32 = [&](uint32_t v) { f.write(reinterpret_cast<const char*>(&v), 4); };
    auto put16 = [&](uint16_t v) { f.write(reinterpret_cast<const char*>(&v), 2); };
    f.write("RIFF", 4);
    put32(36 + dataBytes);
    f.write("WAVEfmt ", 8);
    put32(16);
    put16(1);
    put16(2);
    put32(uint32_t(rate));
    put32(uint32_t(rate * 4));
    put16(4);
    put16(16);
    f.write("data", 4);
    put32(dataBytes);
    f.write(reinterpret_cast<const char*>(pcm.data()), std::streamsize(dataBytes));
    return bool(f);
}

#if defined(POSEIDON_TOOLS_STEAMAUDIO)
// The voice as WaveSteam sets it up for the thunder: 3D, gain = the effects adjust (1), the DX8
// reference distance sqrt(vol) * 30 with LightningDirector's vol, the outdoor reverb send.
bool MixThroughSteam(const std::vector<uint8_t>& wav, L::LVec at, L::LVec lis, const Options& o,
                     std::vector<float>& outLR)
{
    using namespace Poseidon::SteamAudio;
    Poseidon::Ref<Poseidon::WaveStream> s = Poseidon::SoundLoadMemory(wav.data(), wav.size(), ".wav");
    if (!s)
        return false;
    Poseidon::WAVEFORMATEX fmt{};
    s->GetFormat(fmt);
    const int total = s->GetUncompressedSize();
    auto pcm = std::make_shared<std::vector<uint8_t>>(size_t(std::max(total, 0)));
    if (total <= 0 || s->GetData(pcm->data(), 0, total) <= 0)
        return false;
    VoiceFormat vf;
    vf.channels = fmt.nChannels;
    vf.bitsPerSample = fmt.wBitsPerSample;
    vf.sampleRate = int(fmt.nSamplesPerSec);

    Mixer mixer;
    if (!o.noReverb)
    {
        // the outdoor reverb: EnvironmentReverb (SoundSystemSteam.cpp) for a plain at the classifier's size
        if (const EFX::PresetEntry* e = EFX::FindPreset("plain"))
        {
            EFXEAXREVERBPROPERTIES p = EFX::ScaledPreset(*e, 50.0f);
            p.flDecayTime = std::min(p.flDecayTime, 1.5f);
            p.flReflectionsGain *= 0.5f;
            p.flLateReverbGain *= 0.5f;
            mixer.SetReverb(&p);
        }
    }
    mixer.SetHeadphones(o.headphones);
    mixer.SetMasterGain(1.0f);
    const float lp[3] = {lis.x, lis.y, lis.z};
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    // facing the strike, so it is in front of the listener
    float dir[3] = {at.x - lis.x, 0.0f, at.z - lis.z};
    const float dl = std::sqrt(dir[0] * dir[0] + dir[2] * dir[2]);
    if (dl > 1e-3f)
        dir[0] /= dl, dir[2] /= dl;
    else
        dir[0] = 0.0f, dir[2] = 1.0f;
    const float up[3] = {0.0f, 1.0f, 0.0f};
    mixer.SetListener(lp, zero, dir, up);

    auto voice = std::make_shared<MixVoice>();
    voice->SetResident(pcm, vf);
    MixVoice::Params p;
    const float vol = (500.0f / 30.0f) * (500.0f / 30.0f);
    p.gain = 1.0f;
    p.is3D = true;
    p.pos[0] = at.x, p.pos[1] = at.y, p.pos[2] = at.z;
    p.refDist = std::sqrt(vol) * 30.0f;
    p.maxDist = p.refDist * 100.0f;
    p.rolloff = 1.0f;
    p.reverbSend = !o.noReverb;
    voice->SetParams(p);
    mixer.Add(voice);

    const int block = 4800;
    std::vector<float> buf(size_t(block) * 2);
    outLR.clear();
    int tail = 0;
    for (int guard = 0; guard < 600 && tail < 25; ++guard) // <= 60 s, then 2.5 s of reverb tail
    {
        mixer.RenderOffline(buf.data(), block);
        outLR.insert(outLR.end(), buf.begin(), buf.end());
        if (voice->Finished())
            ++tail;
    }
    mixer.Remove(voice.get(), true);
    return true;
}
#endif

int Render(const Options& o)
{
    std::error_code ec;
    fs::create_directories(o.out, ec);
    // SoundLoadFile (the bank's decode) reads through the file server
    if (!Poseidon::GFileServer)
        Poseidon::GFileServer = new Poseidon::FileServerST(0);
    const std::vector<std::string> bank[L::kThunderBands] = {BankFiles(o.bank, "near_"), BankFiles(o.bank, "mid_"),
                                                             BankFiles(o.bank, "far_")};
    const bool haveBank = !o.synth && !bank[0].empty() && !bank[1].empty() && !bank[2].empty();
    if (!o.synth && !haveBank && o.input.empty())
        std::cerr << "thunder: no near_/mid_/far_ *.ogg in --bank; rendering the synthesis\n";
    const L::LVec lis = {0.0f, 20.0f, 0.0f};
    for (float dist : o.distances)
    {
        for (int k = 0; k < std::max(1, o.count); ++k)
        {
            const uint64_t id = L::Mix64(o.seed * 1000003ull + uint64_t(k) * 7919ull + uint64_t(dist));
            const L::Kind kind = o.kind == "ic" ? L::Kind::IntraCloud : L::Kind::CloudToGround;
            L::ThunderProfile prof;
            const L::Flash f = FlashAt(id, kind, dist, lis, prof);
            std::vector<uint8_t> wav;
            std::string source;
            if (!o.input.empty())
            {
                std::ifstream in(o.input, std::ios::binary);
                wav.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
                source = o.input;
            }
            else
            {
                std::string mainFile, layerFile;
                if (haveBank)
                {
                    const int band = int(L::BandFor(f.kind, prof.nearest));
                    const auto& files = bank[band];
                    const int i = L::PickClip(f.id, int(files.size()), -1);
                    const int j = L::PickClip(L::Mix64(f.id + 1), int(files.size()), i);
                    mainFile = files[size_t(i)];
                    if (j != i)
                        layerFile = files[size_t(j)];
                }
                wav = L::ThunderWav(f, lis, mainFile, layerFile);
                source = mainFile.empty()
                             ? "synthesised"
                             : fs::path(mainFile).filename().string() +
                                   (layerFile.empty() ? "" : " + " + fs::path(layerFile).filename().string());
            }
            if (wav.size() <= 44)
            {
                std::cerr << "thunder: nothing to render at " << dist << " m\n";
                continue;
            }
            char stem[256];
            std::snprintf(stem, sizeof stem, "thunder_%s_%05.0fm_%d", f.kind == L::Kind::CloudToGround ? "cg" : "ic",
                          prof.nearest, k);
            const std::string srcPath = (fs::path(o.out) / (std::string(stem) + "_source.wav")).string();
            if (o.input.empty())
            {
                std::ofstream sf(srcPath, std::ios::binary);
                sf.write(reinterpret_cast<const char*>(wav.data()), std::streamsize(wav.size()));
            }
#if defined(POSEIDON_TOOLS_STEAMAUDIO)
            std::vector<float> lr;
            if (!MixThroughSteam(wav, prof.nearestPoint, lis, o, lr))
            {
                std::cerr << "thunder: the mixer could not read the WAV\n";
                return 1;
            }
            float peak = 0.0f;
            long clipped = 0;
            const std::string mixPath = (fs::path(o.out) / (std::string(stem) + "_mix.wav")).string();
            WriteStereoWav(mixPath, lr, Poseidon::SteamAudio::kSampleRate, peak, clipped);
            std::printf("%s  nearest %.0f m  delay %.2f s  rumble %.1f s  %s\n   mix peak %.1f dBFS, %ld clipped "
                        "samples -> %s\n",
                        stem, prof.nearest, prof.delay, prof.rumble, source.c_str(),
                        peak > 0.0f ? 20.0f * std::log10(peak) : -200.0f, clipped, mixPath.c_str());
#else
            std::printf("%s  nearest %.0f m  %s -> %s (no Steam Audio in this build: source only)\n", stem,
                        prof.nearest, source.c_str(), srcPath.c_str());
#endif
        }
    }
    return 0;
}
} // namespace

void ThunderCommand::Setup(CLI::App& app)
{
    auto* thunder = app.add_subcommand("thunder", "Lightning thunder (THUNDER-SOUND)");
    thunder->require_subcommand(1);
    auto* cmd = thunder->add_subcommand(
        "render",
        "Render a flash's thunder at given distances through the game's bank/synthesis and Steam Audio mixer");
    auto o = std::make_shared<Options>();
    cmd->add_option("--bank", o->bank, "Directory with near_*.ogg, mid_*.ogg, far_*.ogg (the @OP_Thunder sources)");
    cmd->add_option("--out", o->out, "Output directory");
    cmd->add_option("--distance", o->distances, "Nearest-channel distances in metres")->delimiter(',');
    cmd->add_option("--kind", o->kind, "cg (cloud-to-ground) or ic (in the cloud)");
    cmd->add_option("--input", o->input, "Mix this WAV instead (e.g. an old POSEIDON_THUNDER_DUMP)");
    cmd->add_option("--seed", o->seed, "Flash seed");
    cmd->add_option("--count", o->count, "Flashes per distance");
    cmd->add_flag("--no-reverb", o->noReverb, "Without the outdoor reverb send");
    cmd->add_flag("--headphones", o->headphones, "Binaural HRTF instead of speaker panning");
    cmd->add_flag("--synth", o->synth, "The synthesis even when a bank is given");
    cmd->callback([o] { std::exit(Render(*o)); });
}

} // namespace PoseidonTools
