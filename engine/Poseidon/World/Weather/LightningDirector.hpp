#pragma once

// LIGHTNING-002 engine glue: the live flashes, their thunder, and the renderer packet.
// The physics is in Lightning.hpp; see there for the multiplayer contract.
//
// Levers (environment, read once; every one defaults ON):
//   POSEIDON_LIGHTNING=0          the 2001 storm: the old bolt model, its sound, the old schedule
//   POSEIDON_LIGHTNING_BOLT=0     no procedural channel drawn (light and thunder stay)
//   POSEIDON_LIGHTNING_CLOUD=0    no light inside the cloud deck
//   POSEIDON_LIGHTNING_GROUND=0   no flash light on the ground and objects
//   POSEIDON_THUNDER_SYNTH=0      the game's own thunder samples (still delayed by distance)
//   POSEIDON_THUNDER_BANK=0       the procedural thunder instead of the recordings (@OP_Thunder,
//                                 CfgOPThunder); it is also the fallback when the pack is missing
//   POSEIDON_LIGHTNING_CELLS=0    strikes anywhere round the camera instead of under storm cells
//   POSEIDON_LIGHTNING_RAIN=0     the cells do not pull the rain up
//   POSEIDON_LIGHTNING_CLOSE=0    no rare close strike
// Dev only:
//   POSEIDON_LIGHTNING_LOG=1      one line per flash and per thunder (distance, delay, start)
//   POSEIDON_LIGHTNING_RATE=x     multiply the flash rate
//   POSEIDON_LIGHTNING_TEST=x,z,t0,period[,kind]  a strike at (x, z) every `period` s from mission
//                                 time t0 (kind 1 = to ground, 0 = in the cloud), whatever the weather
//   POSEIDON_LIGHTNING_TIMESCALE=k  play the flash's LIGHT k times slower (captures of a sequence)
//   POSEIDON_THUNDER_DUMP=<dir>   write every thunder played (recording or synthesis) as a WAV there
//   POSEIDON_THUNDER_GAIN=x       loudness multiplier

#include <Poseidon/World/Weather/Lightning.hpp>

#include <string>
#include <vector>

namespace Poseidon
{
class WaveStream;
}

namespace Poseidon::Lightning
{

bool Enabled(); //!< POSEIDON_LIGHTNING (default on)

/// Decode a recording (any format SoundLoadFile reads, 16-bit) to mono float.
bool DecodeThunderClip(WaveStream& stream, ThunderClip& out);

/// The thunder bank (CfgOPThunder: near[], mid[], far[]) is present and wanted.
bool BankAvailable();

/// The WAV file one flash's thunder plays: `mainFile` (and `layerFile`, may be empty) from the
/// bank, or the synthesis when `mainFile` is empty or does not decode. Any thread.
std::vector<uint8_t> ThunderWav(const Flash& flash, LVec listener, const std::string& mainFile,
                                const std::string& layerFile);

class Director
{
  public:
    /// One simulation tick (Weather::MoveClouds). `rainCap` is the scripted rain (1 when the rain
    /// is the overcast's own random walk).
    void Update(float overcast, float rainCap);

    /// 0..1: how hard the storm cells near the camera pull the rain up (0 with the lever off).
    float RainPull() const { return _rainPull; }

    /// The renderer packet for this frame: a 12-float header, then 8 floats per channel segment
    /// (see wgr_set_lightning). Empty when nothing is alive.
    void CollectRender(std::vector<float>& out, float camX, float camY, float camZ);

    /// Mission start / world unload.
    void Reset();

    int LiveFlashes() const;

  private:
    struct Live;
    std::vector<Live*> _live;
    int64_t _lastSlot = 0;
    bool _haveSlot = false;
    double _lastCollect = -1.0;
    double _nextLocal = -1.0;
    double _nextTest = -1.0;
    float _rainPull = 0.0f;
    uint64_t _localSeed = 0x1234567ull;
    void Spawn(Flash&& f, float camX, float camY, float camZ);
    void UpdateThunder(double now);
};

Director& GLightning();

} // namespace Poseidon::Lightning
