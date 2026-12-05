// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// VBS1R-THAW (WGR_SNOW_MELT): rain and warmth on lying snow -- uneven melt, slush, meltwater.
//
// Ported from VBS1 Remastered's thaw (World/Terrain/Thaw.cpp, commit 9eec9ef, GPL-3.0-or-later): the
// state is a handful of numbers eased over minutes; the terrain shader turns them into the look
// (terrain.wgsl `snow_melt_*`), and the melt also takes depth off the snow the engine walks in
// (SnowField::BaseDepthAt via meltLoss).
//
//   air        0 frost .. 1 a thaw (a few degrees above freezing). Automatic: liquid rain falling on lying
//              snow (the precipitation's rain share); or the mission's `time setThaw amount` (warmth
//              without rain; the precipitation then falls as rain); OP_THAW_AIR=0..1 pins it.
//   melt       0 fresh snow .. 1 all gone. Metres an hour off level open ground: a few centimetres in a
//              mild thaw, ~8 in a warm rain, more in a clear sun; counted in three of the cover's depths
//              (so a sun slope or a hollow is bare long before a north slope or a drift).
//              `time setSnowMelt amount` moves it over `time` seconds.
//   slush      how wet the lying snow is, 0 dry powder .. 1 slush (greyer, darker, glossy); soaks over
//              minutes in rain, dries again in frost.
//   meltwater  0..1, the water the melt sends into the hollows (standing water, the rain-flow source).
//
// Only a deposited snow cover (SnowField::enabled) melts; the permanent alpine snowline does not.
// WGR_SNOW_MELT=0 turns all of it off (the shader then sees zeros, exactly the old look).
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace Poseidon
{
class SnowMelt
{
public:
    static constexpr float Span = 3.0f; // the melt counted in the cover's depths

    static bool Enabled()
    {
        static const bool on = [] {
            const char* v = std::getenv("WGR_SNOW_MELT");
            return !(v != nullptr && v[0] == '0');
        }();
        return on;
    }
    static float Pin(const char* name)
    {
        const char* v = std::getenv(name);
        if (v == nullptr || v[0] == '\0')
            return -1.0f;
        const float f = static_cast<float>(std::atof(v));
        return std::isfinite(f) ? std::clamp(f, 0.0f, 1.0f) : -1.0f;
    }
    static float PinAir()
    {
        static const float p = Pin("OP_THAW_AIR");
        return p;
    }

    // a new mission: the snow fresh, nothing melted
    void Reset()
    {
        _air = _airWanted = _airSpeed = 0.0f;
        _scripted = false;
        _melt = _meltWanted = _meltTime = 0.0f;
        _slush = _water = 0.0f;
    }
    // `time setThaw amount`: the air eases to `amount` over `seconds`
    void SetAir(float amount, float seconds)
    {
        if (!Enabled() || !std::isfinite(amount))
            return;
        amount = std::clamp(amount, 0.0f, 1.0f);
        _scripted = true;
        _airWanted = amount;
        if (!(seconds > 0.01f))
            _air = amount, _airSpeed = 0.0f;
        else
            _airSpeed = std::fabs(amount - _air) / seconds;
    }
    // `time setSnowMelt amount`: the melt moves to `amount` over `seconds`, then goes on by itself
    void SetMelt(float amount, float seconds)
    {
        if (!Enabled() || !std::isfinite(amount))
            return;
        amount = std::clamp(amount, 0.0f, 1.0f);
        if (!(seconds > 0.01f))
        {
            _melt = _meltWanted = amount;
            _meltTime = 0.0f;
            if (_air > 0.05f && amount > 0.0f)
                _slush = std::max(_slush, std::min(0.30f + 0.40f * _air + 0.25f * _rain + 0.20f * amount, 1.0f));
        }
        else
            _meltWanted = amount, _meltTime = seconds;
    }
    // The air a scripted thaw asks for (the precipitation then falls as rain); < 0 = not scripted.
    float ScriptedAir() const
    {
        if (!Enabled())
            return -1.0f;
        if (PinAir() >= 0.0f)
            return PinAir();
        return _scripted ? _air : -1.0f;
    }

    // Once a frame: game seconds, the liquid rain falling (0..1), the overcast, the sun's height (0..1),
    // whether a deposited cover lies, its depth (m), and the season's rain share of the precipitation.
    void Update(float deltaT, float liquidRain, float overcast, float sunUp, bool snowLies, float depth,
                float rainShare)
    {
        if (!Enabled() || !(deltaT > 0.0f) || !std::isfinite(deltaT))
            return;
        _rain = std::clamp(std::isfinite(liquidRain) ? liquidRain : 0.0f, 0.0f, 1.0f);
        const float dt = std::min(deltaT, 5.0f);
        if (_airSpeed > 0.0f)
        {
            const float d = _airWanted - _air, step = _airSpeed * dt;
            _air = std::fabs(d) <= step ? _airWanted : _air + (d > 0.0f ? step : -step);
            if (_air == _airWanted)
                _airSpeed = 0.0f;
        }
        else if (!_scripted)
        {
            // automatic: rain (not snow) falling on the snow means the air is above freezing
            const float share = std::clamp(std::isfinite(rainShare) ? rainShare : 0.0f, 0.0f, 1.0f);
            _air = snowLies ? share * Smooth(0.02f, 0.15f, _rain) : 0.0f;
        }
        const float air = PinAir() >= 0.0f ? PinAir() : _air;
        _airNow = air;
        const float sun = std::min(std::max(sunUp, 0.0f) * 2.5f, 1.0f) * (1.0f - 0.8f * std::clamp(overcast, 0.0f, 1.0f));
        const float span = Span * std::max(depth, 0.03f);
        // the melt
        if (_meltTime > 0.0f)
        {
            _melt += (_meltWanted - _melt) * std::min(dt / _meltTime, 1.0f);
            _meltTime -= dt;
            if (_meltTime <= 0.0f)
                _melt = _meltWanted;
        }
        else if (snowLies && air > 0.01f && _melt < 1.0f)
            _melt += air * (0.022f + 0.055f * _rain + 0.045f * sun) / 3600.0f / span * dt;
        else if (snowLies && air < 0.3f && _rain > 0.05f && _melt > 0.0f)
            _melt -= _rain * 0.03f / 3600.0f / span * dt; // fresh snow on a melted field covers it again
        _melt = std::clamp(_melt, 0.0f, 1.0f);
        // the slush: soaks through over minutes in rain, slower in a dry thaw; frost dries it again
        {
            float target = 0.0f;
            if (snowLies && air > 0.05f)
                target = std::min(0.30f + 0.40f * air + 0.25f * _rain + 0.20f * _melt, 1.0f);
            const float tau = target > _slush ? 240.0f / (0.4f + _rain) : (_rain > 0.05f && air < 0.3f ? 300.0f : 900.0f);
            _slush = std::clamp(_slush + (target - _slush) * std::min(dt / tau, 1.0f), 0.0f, 1.0f);
        }
        // the water the melt sends down into the hollows
        {
            float target = 0.0f;
            if (snowLies && air > 0.05f && _melt < 0.999f)
                target = std::min(air * (0.40f + 0.35f * _rain + 0.35f * sun), 0.85f) * (1.0f - 0.6f * Smooth(0.85f, 1.0f, _melt));
            const float tau = target > _water ? 120.0f : 600.0f;
            _water = std::clamp(_water + (target - _water) * std::min(dt / tau, 1.0f), 0.0f, 1.0f);
        }
        if (!snowLies && _melt <= 0.0f)
            _slush = _water = 0.0f;
    }

    float Air() const { return Enabled() ? _airNow : 0.0f; }
    float Melt() const { return Enabled() ? _melt : 0.0f; }
    float Slush() const { return Enabled() ? _slush : 0.0f; }
    float Meltwater() const { return Enabled() ? _water : 0.0f; }
    // metres of snow gone from level open ground, for a cover of `depth`
    float MeltLoss(float depth) const { return Melt() * Span * std::max(depth, 0.0f); }
    // the snow the engine walks in at an undisturbed `h` metres (the shader's rule without its noise)
    float DepthAt(float h, float depth) const
    {
        const float loss = MeltLoss(depth), sl = Slush();
        if (loss <= 0.0f && sl <= 0.0f)
            return h;
        return std::max(h * (1.0f - 0.22f * sl) - loss, 0.0f);
    }

private:
    static float Smooth(float a, float b, float x)
    {
        const float k = std::clamp((x - a) / (b - a), 0.0f, 1.0f);
        return k * k * (3.0f - 2.0f * k);
    }
    float _air = 0.0f, _airWanted = 0.0f, _airSpeed = 0.0f, _airNow = 0.0f;
    bool _scripted = false;
    float _melt = 0.0f, _meltWanted = 0.0f, _meltTime = 0.0f;
    float _slush = 0.0f, _water = 0.0f, _rain = 0.0f;
};

inline SnowMelt& GSnowMelt()
{
    static SnowMelt melt;
    return melt;
}
} // namespace Poseidon
