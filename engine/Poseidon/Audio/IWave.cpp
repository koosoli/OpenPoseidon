#include <Poseidon/Foundation/Common/Win.h>
#include <Poseidon/Audio/IAudioSystem.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/Foundation/Types/Pointers.hpp>

#include <atomic>

namespace Poseidon
{

namespace
{
std::atomic<int> s_liveWaves{0}; // waves made and not yet destroyed (POSEIDON_SOUND_COUNT_LOG)
}

int IWave::LiveCount()
{
    return s_liveWaves.load(std::memory_order_relaxed);
}

IWave::IWave(RString name) : _name(name), _sticky(false)
{
    s_liveWaves.fetch_add(1, std::memory_order_relaxed);
    _onTerminate = nullptr;
    _onPlay = nullptr;
}

IWave::~IWave()
{
    s_liveWaves.fetch_sub(1, std::memory_order_relaxed);
}

void IWave::OnTerminateOnce()
{
    if (!_onTerminate)
    {
        return;
    }
    _onTerminate(this, _onTerminateContext);
    _onTerminate = nullptr;
}

void IWave::OnPlayOnce()
{
    if (!_onPlay)
    {
        return;
    }
    _onPlay(this, _onPlayContext);
    _onPlay = nullptr;
}

} // namespace Poseidon
