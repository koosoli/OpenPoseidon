
#include <Poseidon/Audio/Core/VoiceBudget.hpp>
#include <Poseidon/Audio/Shared/AudioMath.hpp>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>

#include <Poseidon/Foundation/Algorithms/Qsort.hpp>
#include <Poseidon/Foundation/Containers/StaticArray.hpp>
#include <Poseidon/Core/Application.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Math/Math3DP.hpp>
#include <Poseidon/Foundation/Math/MathOpt.hpp>
#include <Poseidon/Foundation/Types/RemoveLinks.hpp>

namespace Poseidon
{

namespace audio
{

namespace
{

// Internal classification helper used by ApplyVoiceBudget3D's ranking
// step.  Caches the listener-relative intensity / squared distance so
// the sort comparator runs without re-reading wave fields.
struct SortSound
{
    IWave* _wave;
    float _intensity;
    float _distance2;

    SortSound() = default;
    SortSound(IWave* wave, Vector3Val pos);
    IWave* operator->() const { return _wave; }
    operator IWave*() const { return _wave; }
    bool LouderThan(float accom, float v) const { return _intensity * accom >= v * _distance2; }
    float Loudness() const
    {
        if (_distance2 <= (_intensity * 100))
        {
            return 10.0f;
        }
        return (_intensity * 1000) / _distance2;
    }
};

} // namespace
} // namespace audio

namespace audio
{
namespace
{

SortSound::SortSound(IWave* wave, Vector3Val pos) : _wave(wave)
{
    _intensity = _wave->GetVolume();
    Vector3 wavePos = _wave->GetPosition();
    _distance2 = wavePos.Distance2(pos);
    // WGR_AUDIO_AIR_LOSS: rank and cull by what reaches the ear, air included (intensity is
    // power, so the amplitude gain goes in squared). A no-op with the switch off.
    if (AudioMath::AirLossEnabled())
    {
        const float air = AudioMath::AirGain(std::sqrt(_distance2));
        _intensity *= air * air;
    }
}

int CompareSounds(const SortSound* w0, const SortSound* w1)
{
    float diff = w0->_intensity * w1->_distance2 - w1->_intensity * w0->_distance2;
    if (diff > 0)
    {
        return -1;
    }
    if (diff < 0)
    {
        return +1;
    }
    return 0;
}

} // namespace

namespace
{
// Which gun / emitter a report belongs to: its file name without the extension and the variant
// number ("r556_close3.wav" -> "r556_close"), so the variants of one layer count as one family.
uint32_t FamilyKey(const char* name)
{
    if (!name)
        return 0;
    const char* end = name + strlen(name);
    if (const char* dot = strrchr(name, '.'))
        end = dot;
    while (end > name && end[-1] >= '0' && end[-1] <= '9')
        --end;
    uint32_t h = 2166136261u;
    for (const char* c = name; c < end; ++c)
        h = (h ^ static_cast<unsigned char>(*c)) * 16777619u;
    return h ? h : 1;
}

int VoicePoolSize()
{
    static const int n = []
    {
        const char* v = std::getenv("POSEIDON_VOICES");
        const int k = v && *v ? std::atoi(v) : kPooledVoiceBudget;
        return k > 0 ? k : kPooledVoiceBudget;
    }();
    return n;
}

// The pooled policy, ported from VBS1 Remastered (GPLv3) commit 7aa1038: a pool of 96, lasting
// sources (looping: engines, rotors) ranked +12 dB and held 12 dB lower before they are culled,
// one-shots culled at -44 dB at the ear (stock: -50), at most `perEmitterVoices` reports of one
// gun within 10 m (the oldest yields its voice, fading over 80 ms), evicted voices fade over
// 120 ms instead of being cut, and one gun's overlapping tails count as ONE source for the ear's
// accommodation (fifteen ringing tails of one machine gun shut the ear down as if fifteen guns
// fired, -12 dB on everything else).
VoiceBudget3DResult ApplyVoiceBudget3DPooled(LinkArray<IWave>& sounds, const VoiceBudget3DInput& in)
{
    VoiceBudget3DResult result;
    const int perGun = in.perEmitterVoices;
    const float fadeEvict = 0.12f; // a voice handed to a louder source
    const float fadeSteal = 0.08f; // an old report under a newer round of the same gun

    struct Cand
    {
        SortSound ss;
        uint32_t family;
        bool priority;
        float rank; // intensity / d^2, x16 (+12 dB) for lasting sources
    };
    AUTO_STATIC_ARRAY(Cand, cand, 128);

    const float floorOneShot = 4e-8f;
    const float floorPriority = floorOneShot / 16.0f;
    const float accom = in.earAccommodation * in.soundVolume;

    for (int i = 0; i < sounds.Size(); i++)
    {
        IWave* wave = sounds[i];
        PoseidonAssert(wave);
        if (!in.gamePaused || wave->GetSticky())
        {
            if (wave->IsTerminated() || wave->IsWaiting())
            {
                wave->Stop();
                wave->Skip(in.deltaT);
                continue;
            }
            Cand c;
            c.ss = SortSound(wave, in.listenerPos);
            c.priority = wave->IsLooping();
            if (!c.ss.LouderThan(accom, c.priority ? floorPriority : floorOneShot))
            {
                wave->StopFaded(fadeEvict, false);
                wave->Skip(in.deltaT);
                ++result.culledThisFrame;
                continue;
            }
            c.family = c.priority ? 0 : FamilyKey(wave->NameCStr());
            c.rank = c.ss._distance2 > 1e-6f ? c.ss._intensity / c.ss._distance2 : 1e30f;
            if (c.priority)
                c.rank *= 16.0f;
            cand.Add(c);
        }
        else
        {
            wave->Pause();
            ++result.pausedThisFrame;
        }
    }

    // Voice stealing: walk from the newest; past the first perGun reports of a family within
    // 10 m of each other, the older ones give their voice up for good.
    if (perGun > 0)
    {
        struct Fam
        {
            uint32_t key;
            Vector3 pos;
            int n;
        };
        AUTO_STATIC_ARRAY(Fam, fams, 32);
        for (int i = cand.Size() - 1; i >= 0; i--)
        {
            Cand& c = cand[i];
            if (!c.family)
                continue;
            const Vector3 p = c.ss._wave->GetPosition();
            int f = -1;
            for (int k = 0; k < fams.Size(); k++)
            {
                if (fams[k].key == c.family && fams[k].pos.Distance2(p) < 100.0f)
                {
                    f = k;
                    break;
                }
            }
            if (f < 0)
            {
                Fam nf;
                nf.key = c.family;
                nf.pos = p;
                nf.n = 0;
                fams.Add(nf);
                f = fams.Size() - 1;
            }
            if (++fams[f].n > perGun)
            {
                c.ss._wave->StopFaded(fadeSteal, true);
                ++result.stolenThisFrame;
                c.rank = -1.0f; // out
            }
        }
    }

    AUTO_STATIC_ARRAY(int, order, 128);
    for (int i = 0; i < cand.Size(); i++)
    {
        if (cand[i].rank >= 0.0f)
            order.Add(i);
    }
    std::sort(order.Data(), order.Data() + order.Size(), [&](int a, int b) { return cand[a].rank > cand[b].rank; });
    result.candidates = order.Size();

    int maxPlayed = std::max(VoicePoolSize(), in.maxAudibleBudget);
    if (maxPlayed < kMinAudibleBudget)
        maxPlayed = kMinAudibleBudget;
    result.budget = maxPlayed;
    const int played = order.Size() < maxPlayed ? order.Size() : maxPlayed;

    for (int j = played; j < order.Size(); j++)
    {
        IWave* wave = cand[order[j]].ss._wave;
        wave->StopFaded(fadeEvict, false);
        wave->Skip(in.deltaT);
        ++result.evictedThisFrame;
    }

    struct FamLoud
    {
        uint32_t key;
        float loud;
    };
    AUTO_STATIC_ARRAY(FamLoud, famLoud, 32);
    for (int j = 0; j < played; j++)
    {
        const Cand& c = cand[order[j]];
        IWave* wave = c.ss._wave;
        if (wave->AccommodationEnabled())
        {
            wave->SetAccommodation(accom);
            const float l = c.ss.Loudness();
            ++result.nLoud;
            if (c.family)
            {
                int k = 0;
                for (; k < famLoud.Size(); k++)
                {
                    if (famLoud[k].key == c.family)
                        break;
                }
                if (k == famLoud.Size())
                {
                    FamLoud fl;
                    fl.key = c.family;
                    fl.loud = l;
                    famLoud.Add(fl);
                }
                else if (l > famLoud[k].loud)
                {
                    famLoud[k].loud = l;
                }
            }
            else
            {
                result.totalLoudness += l;
            }
        }
        if (c.priority)
            ++result.priorityPlayed;
        wave->Play();
        if (wave->IsStopped())
            wave->Skip(in.deltaT);
    }
    for (int k = 0; k < famLoud.Size(); k++)
        result.totalLoudness += famLoud[k].loud;
    result.audibleCount = played;
    return result;
}
} // namespace

VoiceBudget3DResult ApplyVoiceBudget3D(LinkArray<IWave>& sounds, const VoiceBudget3DInput& in)
{
    if (in.perEmitterVoices > 0)
        return ApplyVoiceBudget3DPooled(sounds, in);
    VoiceBudget3DResult result;

    AUTO_STATIC_ARRAY(SortSound, sort, 128);

    // Classify every 3D wave: audible candidates go into sort, paused-
    // non-sticky take Pause() (audio-invariants A-10), everything else
    // takes Stop+Skip.
    for (int i = 0; i < sounds.Size(); i++)
    {
        IWave* wave = sounds[i];
        PoseidonAssert(wave);
        SortSound ss(wave, in.listenerPos);

        const bool pauseCheck = !in.gamePaused || wave->GetSticky();
        const bool louderCheck = ss.LouderThan(in.earAccommodation * in.soundVolume, 1e-8f);
        const bool waitCheck = !wave->IsWaiting();
        const bool termCheck = !wave->IsTerminated();

        if (pauseCheck && louderCheck && waitCheck && termCheck)
        {
            sort.Add(ss);
        }
        else if (!pauseCheck)
        {
            wave->Pause();
            ++result.pausedThisFrame;
        }
        else
        {
            wave->Stop();
            wave->Skip(in.deltaT);
        }
    }

    // Rank by loudness (intensity scaled by inverse-square distance).
    Poseidon::Foundation::QSort(sort.Data(), sort.Size(), CompareSounds);

    // Clamp to budget — audio-invariants A-11.
    int played = sort.Size();
    const int maxPlayed = in.maxAudibleBudget < kMinAudibleBudget ? kMinAudibleBudget : in.maxAudibleBudget;
    if (played > maxPlayed)
    {
        played = maxPlayed;
    }

    // Stop the overflow (waves outside the audible top-N) — audio-invariants
    // A-07: budget-eviction obeys the same replay contract as caller-Stop,
    // so the next AdvanceAll tick can re-promote them if their loudness/
    // distance changes.
    for (int i = played; i < sort.Size(); i++)
    {
        IWave* wave = sort[i];
        wave->Stop();
        wave->Skip(in.deltaT);
        ++result.evictedThisFrame;
    }

    // Play the audible top-N.  Accommodate where enabled (rolling-
    // loudness dynamic-range compression) and re-skip if Play()
    // couldn't get a channel.
    for (int i = 0; i < played; i++)
    {
        IWave* wave = sort[i];
        if (wave->AccommodationEnabled())
        {
            wave->SetAccommodation(in.earAccommodation * in.soundVolume);
            result.totalLoudness += sort[i].Loudness();
            ++result.nLoud;
        }
        wave->Play();
        if (wave->IsStopped())
        {
            wave->Skip(in.deltaT);
        }
    }
    result.audibleCount = played;
    return result;
}

Voice2DResult ApplyVoice2D(LinkArray<IWave>& sounds, const Voice2DInput& in)
{
    Voice2DResult result;

    // 2D path is uniform — no sort, no budget.  Every wave is either
    // Play+Advance (game running, or sticky) or Pause (game paused
    // and non-sticky).  Loudness from accommodation-eligible waves
    // contributes to the accommodation history.
    for (int i = 0; i < sounds.Size(); i++)
    {
        IWave* wave = sounds[i];
        // Mirror the 3D path's IsTerminated() guard.  Calling Pause() on a
        // wave that has naturally finished but whose terminated flag has
        // not yet propagated runs the pause-mid-playback path; the next
        // Play() then arms wantPlaying and DoPlay restarts the source from
        // _state.curPosition (= 0 because AL reset on natural stop).
        // User-visible symptom: any short sound that just finished
        // replays from the start on Esc-pause / Esc-unpause.
        //
        // Polling IsTerminated() here observes AL_STOPPED and sets the
        // engine flag, closing the race window for every 2D caller
        // (radio, unit voice, ambient, music).
        if (wave->IsTerminated())
            continue;
        if (wave->AccommodationEnabled())
        {
            wave->SetAccommodation(in.earAccommodation * in.soundVolume);
            const float loudness = wave->GetVolume() / Square(wave->Distance2D());
            result.totalLoudness += loudness;
        }
        if (!in.gamePaused || wave->GetSticky())
        {
            wave->Play();
            wave->Advance(in.deltaT);
            ++result.activeCount;
        }
        else
        {
            wave->Pause();
            ++result.pausedThisFrame;
        }
    }

    return result;
}

} // namespace audio

} // namespace Poseidon
