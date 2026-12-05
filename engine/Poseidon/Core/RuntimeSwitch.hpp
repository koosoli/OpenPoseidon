#pragma once

// Live POSEIDON_* switches: an engine-side (C++) env switch that an A/B can flip inside ONE game run.
// `triRenderTune ["POSEIDON_X", v]` writes the process environment and bumps the generation below;
// a switch re-reads its variable only when the generation moved, so the hot path costs one relaxed
// atomic load. Without a triRenderTune call it reads the environment once, as a plain static would.

#include <atomic>
#include <cstdlib>
#include <cstring>

namespace Poseidon
{

inline std::atomic<unsigned> gRuntimeSwitchGeneration{1};

// Set (or with value == nullptr clear) a POSEIDON_* variable and make every live switch re-read.
inline void SetRuntimeSwitch(const char* name, const char* value)
{
#ifdef _WIN32
    _putenv_s(name, value ? value : "");
#else
    if (value)
        setenv(name, value, 1);
    else
        unsetenv(name);
#endif
    gRuntimeSwitchGeneration.fetch_add(1, std::memory_order_release);
}

// A boolean switch: "1" (or any value not starting with '0') = on, unset/empty = `defaultOn`.
class RuntimeFlag
{
  public:
    constexpr RuntimeFlag(const char* name, bool defaultOn) : _name(name), _default(defaultOn) {}

    bool On() const
    {
        const unsigned g = gRuntimeSwitchGeneration.load(std::memory_order_acquire);
        if (g != _gen.load(std::memory_order_relaxed))
        {
            const char* e = std::getenv(_name);
            _value.store((e && *e) ? *e != '0' : _default, std::memory_order_relaxed);
            _gen.store(g, std::memory_order_relaxed);
        }
        return _value.load(std::memory_order_relaxed);
    }

  private:
    const char* _name;
    bool _default;
    mutable std::atomic<unsigned> _gen{0};
    mutable std::atomic<bool> _value{false};
};

} // namespace Poseidon
