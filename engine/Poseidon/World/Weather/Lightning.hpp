#pragma once

// LIGHTNING-002: physically plausible thunderstorms.
//
// This header is the PURE half: no engine globals, no renderer, no audio device. It holds the
// physics every part of a storm is built from, so each can be unit-tested on its own:
//
//   * the storm: how strong it is (overcast, rain), how often it flashes, where its cells are;
//   * one flash: intra-cloud or cloud-to-ground, its stepped leader, 1-4 return strokes 40-80 ms
//     apart, the continuing-current glow, and the channel geometry (branching leader);
//   * its brightness over time, averaged over a frame so a 25 ms stroke between two frames is
//     never missed (the eye integrates it, so must the renderer);
//   * its thunder: the delay (distance / 343 m/s), and a synthesis that sums an N-wave from every
//     piece of the channel at its own distance, so the rumble lengthens with the channel and the
//     distance, a near strike starts with a crack, and a far one is low and long.
//
// MULTIPLAYER. The storm is a CLOSED FORM in (seed, network clock, overcast, rain), the same
// arrangement as WindModel: the flashes come from a hash of a 100 ms time slot, the cells from a
// hash of a 15-minute epoch, both anchored in WORLD coordinates. Two machines that agree on the
// clock and the weather therefore see the same flash at the same place without a byte of
// replication. Nothing here is simulation state: no damage, no AI stimulus, no RNG shared with the
// simulation. The one exception to the closed form is the rare close strike, which is placed near
// the LOCAL camera with a local RNG; it is flagged `local` and is cosmetic only.
//
// The engine glue (LightningDirector) owns the live flashes, schedules and plays the thunder and
// packs the render data for the WGPU renderer.

#include <cstdint>
#include <vector>

namespace Poseidon::Lightning
{

constexpr float kSpeedOfSound = 343.0f; //!< m/s, dry air at 20 C

struct LVec
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

/// Seconds the thunder from a point `distanceM` away takes to arrive.
inline float ThunderDelaySeconds(float distanceM)
{
    return (distanceM > 0.0f ? distanceM : 0.0f) / kSpeedOfSound;
}

enum class Kind : uint8_t
{
    IntraCloud = 0,    //!< inside the cloud (and cloud-to-cloud): the majority, seen as the cloud glowing
    CloudToGround = 1, //!< a visible channel from the cloud base to the ground
};

struct Stroke
{
    float start = 0.0f; //!< seconds after the flash began
    float peak = 1.0f;  //!< relative brightness
    float tail = 0.0f;  //!< continuing-current glow amplitude (0 = none)
};

//! Segment order of a channel that thunders but is not drawn (inside the cloud).
constexpr uint8_t kHiddenOrder = 3;

struct Segment
{
    LVec a, b;
    float leaderT = 0.0f; //!< 0..1: when the stepped leader reaches `b`, as a fraction of its descent
    uint8_t order = 0;    //!< 0 = main channel, 1 = branch, 2 = branch of a branch, 3 = hidden
    float width = 1.0f;   //!< relative channel width (main 1)
};

struct Flash
{
    uint64_t id = 0;
    Kind kind = Kind::IntraCloud;
    double start = 0.0; //!< network clock, seconds
    LVec ground;          //!< CG: the strike point; IC: the ground below the flash
    LVec top;             //!< CG: where the channel leaves the cloud base; IC: flash centre
    LVec cloudLight;      //!< the light inside the cloud volume
    float cloudLightRadius = 900.0f; //!< m, how far the glow spreads through the cloud
    float leaderTime = 0.0f;         //!< s, stepped-leader descent (0 for IC)
    std::vector<Stroke> strokes;
    //! CG: the visible channel and its branches. IC: the hidden channel inside the cloud, used for
    //! the thunder only (the renderer is never given it).
    std::vector<Segment> segments;
    float channelLength = 0.0f; //!< m, the main channel (plus branches) for the thunder
    bool local = false;         //!< the rare close strike: placed near the local camera, cosmetic
    float Duration() const;     //!< s, until the glow has faded
};

/// The flash's light at one moment, averaged over the frame that ends then.
struct Envelope
{
    float channel = 0.0f;     //!< main channel brightness (0..~1.3)
    float branches = 0.0f;    //!< branch brightness
    float leaderFront = 1.0f; //!< 0..1: how far down the leader has come (1 once it has struck)
    float light = 0.0f;       //!< the light it sheds (cloud and ground), relative
};

/// Brightness at time `t` (s after the flash began), averaged over [t - frame, t].
Envelope Evaluate(const Flash& flash, float t, float frame = 1.0f / 60.0f);

// ---- Storm -----------------------------------------------------------------------------------

/// 0 below the thunderstorm threshold, 1 at full overcast and full rain. OFP's own threshold:
/// a storm needs (overcast * 1.5 - 1) >= 0.4, i.e. overcast >= 0.93, and a set rain caps it.
float StormIntensity(float overcast, float rainCap);

/// Flashes per minute (all kinds) at a storm intensity. ~1 at the threshold, ~20 at full: a
/// strong single-cell storm.
float FlashRatePerMinute(float intensity);

/// Fraction of flashes that are cloud-to-ground (the rest stay in the cloud; IC:CG ~ 3:1).
constexpr float kGroundStrikeShare = 0.3f;

struct StormInputs
{
    double netTimeSeconds = 0.0;
    float overcast = 0.0f;
    float rainCap = 1.0f;       //!< a scripted rain caps the storm ("thunder follows the rain")
    float windDirRad = 0.4636f; //!< heading the wind blows TOWARD, atan2(z, x)
    float windSpeed = 6.0f;     //!< m/s, the steering wind the cells drift with
    float mapSize = 12800.0f;   //!< m; 0 or huge: cells follow a 20 km grid round the camera
    LVec camera;
    uint32_t seed = 1337u;
};

struct Cell
{
    LVec centre; //!< y unused
    float radius = 3000.0f;
    float weight = 0.0f; //!< 0..1 life cycle (grows, matures, dissipates)
};

/// The (at most two) storm cells alive at this moment. Returns how many.
int StormCells(const StormInputs& in, Cell out[2]);

/// How hard the cells pull the rain up at the camera: 0 (no cell near) .. 1 (under the core).
float RainPull(const StormInputs& in);

/// Terrain height at a world xz (the strike seeks the highest point of a small neighbourhood).
using HeightFn = float (*)(void* user, float x, float z);

struct FlashSpawnContext
{
    float cloudBase = 1200.0f; //!< m ASL
    HeightFn height = nullptr;
    void* heightUser = nullptr;
};

/// The flash of one time slot, built from its hash (deterministic).
Flash MakeFlash(uint64_t hash, double start, Kind kind, LVec at, const FlashSpawnContext& ctx);

/// The cloud-to-ground channel from `top` to `ground` (stepped leader walk, branches). Exposed for
/// the tests and the dev panel.
void BuildChannel(uint64_t hash, LVec top, LVec ground, std::vector<Segment>& out, float* length);

/// Slot length of the flash schedule.
constexpr double kSlotSeconds = 0.1;

/// The flashes that START in the time slot `slot` (0 or 1). Pure: depends on the slot, the inputs
/// and the context only.
int FlashesInSlot(int64_t slot, const StormInputs& in, const FlashSpawnContext& ctx, Flash* out);

// ---- Thunder ---------------------------------------------------------------------------------

struct ThunderProfile
{
    float nearest = 0.0f;  //!< m, closest piece of the channel
    float farthest = 0.0f; //!< m, farthest piece
    float delay = 0.0f;    //!< s, the first sound (nearest / 343)
    float rumble = 0.0f;   //!< s, arrival spread: (farthest - nearest) / 343
    LVec nearestPoint;
};

/// Pieces no longer than `maxPiece` metres, for the synthesis.
ThunderProfile Profile(const Flash& flash, LVec listener);

/// Beyond this the thunder is not heard (a distant flash with no sound: "heat lightning").
constexpr float kAudibleRange = 25000.0f;

/// The procedural thunder (the fallback when the @OP_Thunder recordings are missing, or with
/// POSEIDON_THUNDER_BANK=0): mono 16-bit PCM of this flash's thunder as heard at `listener`, starting at the arrival of the
/// nearest piece. `profile` (optional) receives the geometry used.
std::vector<int16_t> SynthesizeThunder(const Flash& flash, LVec listener, int sampleRate, ThunderProfile* profile);

/// A RIFF/WAVE file around mono 16-bit PCM.
std::vector<uint8_t> WrapWav(const std::vector<int16_t>& pcm, int sampleRate);

// ---- Recorded thunder (the default; the synthesis above is the fallback) ---------------------
//
// THUNDER-SOUND: the thunder heard in game is a real recording from a small bank (CC0 field
// recordings, the @OP_Thunder default content pack), chosen by distance:
//   Near  a sharp tearing crack, then a deep rolling rumble     (cloud-to-ground within ~1.2 km)
//   Mid   a clap or two and a rolling rumble                    (up to ~3 km)
//   Far   a soft, low, slow rumble, no crack                    (beyond)
// and varied per flash (which recording, pitch, level, a second roll layered in when the
// channel is long). The distance delay is unchanged (the nearest piece / 343 m/s), and the
// distance beyond the recording's own takes the highs off (air absorption) on top of the
// mixer's 3D attenuation.

enum class ThunderBand : uint8_t
{
    Near = 0,
    Mid = 1,
    Far = 2,
};
constexpr int kThunderBands = 3;

/// The bank a flash's thunder comes from. Only a ground strike is ever "near" (an in-cloud
/// flash has no crack: its channel is a kilometre up).
ThunderBand BandFor(Kind kind, float nearestM);

/// The distance (m) each band's recordings were made at, roughly: the air absorption added in
/// game is for the distance beyond it.
float BandNominalDistance(ThunderBand band);

/// One decoded recording, mono.
struct ThunderClip
{
    std::vector<float> pcm; //!< -1..1
    int sampleRate = 44100;
};

/// Which clip of `count` to play: from the flash's hash, never `avoid` (the last one played in
/// this band) when there is a choice.
int PickClip(uint64_t flashId, int count, int avoid);

/// Mono 16-bit PCM (at `clip.sampleRate`, returned in `rateOut`) of one flash's thunder from
/// recordings: `clip` from the start, `layer` (optional, may be null) a second roll mixed in later
/// when the channel is long. Varied by `flash.id`. Peak at most -6 dBFS: the 3D gain is up to 1 and
/// the mixer's reverb and other sounds need the headroom.
std::vector<int16_t> RenderThunderFromClips(const Flash& flash, const ThunderProfile& prof, const ThunderClip& clip,
                                            const ThunderClip* layer, int* rateOut);

/// Linear peak the synthesis and the bank are normalised to (-6 dBFS).
constexpr float kThunderPeak = 0.5f;

// ---- Hash helpers (shared with the tests) ----------------------------------------------------

uint64_t Mix64(uint64_t x);
inline double Hash01(uint64_t h)
{
    return double(Mix64(h) >> 11) * (1.0 / 9007199254740992.0);
}

} // namespace Poseidon::Lightning
