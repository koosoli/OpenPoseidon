#include <Poseidon/Audio/Dummy/WaveDummy.hpp>
#include <Poseidon/Foundation/Math/Math3D.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>

#include <chrono>
#include <cmath>
#include <cstdlib>

namespace Poseidon
{

namespace
{
// The dummy's clock: real seconds, monotonic (WaveOAL plays in real time too).
double DummyNow()
{
    using namespace std::chrono;
    return duration<double>(steady_clock::now().time_since_epoch()).count();
}

bool DummyTimed()
{
    static const bool timed = []
    {
        const char* e = std::getenv("POSEIDON_WAVEDUMMY_LEGACY");
        return !(e && *e && *e != '0');
    }();
    return timed;
}
} // namespace

WaveDummy::WaveDummy(RString name, float length)
    : IWave(name), _volume(1.0f), _length(length), _position(VZero), _velocity(VZero), _playing(false), _paused(false),
      _terminated(false), _everPlayed(false), _is3D(true), _kind(WaveEffect), _accommodation(1.0f),
      _accommodationEnabled(true), _timed(DummyTimed())
{
}

WaveDummy::~WaveDummy() = default;

void WaveDummy::CatchUp()
{
    if (!_timed || !_playing)
    {
        return;
    }
    const double now = DummyNow();
    _pos += float(now - _playClock);
    _playClock = now;
}

void WaveDummy::CheckEnd()
{
    if (!_timed || _terminated || _pos < _length)
    {
        return;
    }
    if (_looping && _length > 0)
    {
        _pos = std::fmod(_pos, _length);
        return;
    }
    // natural end of a one-shot (as WaveOAL: stopped, terminated, cursor at the end)
    _terminated = true;
    _playing = false;
    _paused = false;
    _pos = _length;
}

void WaveDummy::Play()
{
    if (_terminated)
    {
        return;
    }
    if (!_playing)
    {
        _playClock = DummyNow();
    }
    _playing = true;
    _paused = false;
    _everPlayed = true;
}

void WaveDummy::Stop()
{
    // Stop -> StoppedReplayable.  Terminal is reached only via
    // LastLoop / natural EOF — audio-invariants A-03.
    CatchUp(); // the cursor stays where it got to
    _playing = false;
    _paused = false;
    CheckEnd();
}

void WaveDummy::Pause()
{
    if (_terminated || !_playing)
    {
        return;
    }
    CatchUp();
    _playing = false;
    _paused = true;
    CheckEnd();
}

void WaveDummy::Resume()
{
    if (_terminated || !_paused)
    {
        return;
    }
    _playClock = DummyNow();
    _playing = true;
    _paused = false;
}

// As WaveOAL: Skip moves the cursor (a negative step is a start delay),
// Advance only while not playing.
void WaveDummy::Skip(float deltaT)
{
    if (!_timed || _terminated)
    {
        return;
    }
    CatchUp();
    _pos += deltaT;
    CheckEnd();
}

void WaveDummy::Advance(float deltaT)
{
    if (!_timed || _playing)
    {
        return;
    }
    Skip(deltaT);
}

bool WaveDummy::IsTerminated()
{
    CatchUp();
    CheckEnd();
    return _terminated;
}

void WaveDummy::PlayUntilStopValue(float time)
{
    // as WaveOAL: loop until SetStopValue passes the threshold
    _stopThreshold = time;
    _looping = true;
}

void WaveDummy::SetStopValue(float time)
{
    if (_timed && time > _stopThreshold)
    {
        _terminated = true;
        _playing = false;
        _paused = false;
    }
}

WaveState WaveDummy::State()
{
    CatchUp();
    CheckEnd();
    if (_terminated)
    {
        return WaveState::Terminal;
    }
    if (_paused)
    {
        return WaveState::Paused;
    }
    if (_playing)
    {
        return WaveState::Playing;
    }
    return _everPlayed ? WaveState::StoppedReplayable : WaveState::Created;
}

void WaveDummy::SetPosition(Vector3Par pos, Vector3Par vel, bool immediate)
{
    _position = pos;
    _velocity = vel;
}

} // namespace Poseidon
