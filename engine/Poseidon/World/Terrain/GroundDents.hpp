#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

namespace Poseidon
{
// FOOTPRINT-POM (2026-11-18). Owner: "footprints on all textures with parallax mapping could change their
// parallax mapping to make the footprints look like real indentations". The boot prints (Man::
// EmitGroundBootContact, where the footstep decal is made) and the finished track segments (TrackDraw::Update)
// are kept here as tapered capsules with the decal's own lifetime; TerrainWgpu packs those near the camera
// for the terrain shader, whose parallax march presses the relief down to their sole (terrain.wgsl gd_*).
// The decal is untouched: it still darkens the print. Ground that has real geometry for a print (wet mud,
// sand: MudField / SandField) is left to those fields and never registered here.
//
// Switch: WGR_FOOTPRINT_POM=1 (shader and upload; default off until the owner has seen the A/B), plus the
// dev panel tick (Weather > Ground prints) which stops the upload at run time.
class GroundDents
{
public:
    // FOOTPRINT-POM-LIFE (owner 2026-11-19: "keep the tyre imprints longer"): a dent outlives its decal
    // (Lifetime(), 10 min), so the ring holds the newest 16384 and the shader gets the nearest 1024
    static constexpr int Capacity = 16384;
    // the packed section: must match terrain/mod.rs GROUND_DENTS_* and terrain.wgsl GD_*
    static constexpr int Bins = 40;
    static constexpr int BinFloats = 8; // [n, i0..i6]
    static constexpr int BinSlots = BinFloats - 1;
    static constexpr int MaxPacked = 1024;
    static constexpr int Stride = 8;
    static constexpr float BinCell = 1.0f;
    // the march and its sun taps reach ~0.45 m from a pixel (terrain.wgsl gd_gather)
    static constexpr float BinMargin = 0.5f;
    static constexpr size_t PackedFloats = 4 + size_t(Bins) * Bins * BinFloats + size_t(MaxPacked) * Stride;
    // sole below the polygon plane, metres (the relief's mean height is the plane)
    static constexpr float BootDepth = 0.025f;
    static constexpr float TrackDepth = 0.045f;
    static constexpr float TyreDepth = 0.03f;
    // a boot: ~29 cm long, heel 8.4 cm and ball 10.6 cm wide (capsule ends)
    static constexpr float BootHalfSegment = 0.0975f;
    static constexpr float BootHeelRadius = 0.042f;
    static constexpr float BootToeRadius = 0.053f;

    struct Dent
    {
        float ax, az, bx, bz; // segment (boot: heel -> toe)
        float ra, rb;         // radius at a, at b
        float depth;
        float phase;          // < 0 a boot; >= 0 a belt/tyre, tread phase (m along the trail)
        float born, ttl;      // mission seconds
    };

    static bool Compiled()
    {
        static const bool on = [] {
            const char* v = std::getenv("WGR_FOOTPRINT_POM");
            return !(v != nullptr && std::strcmp(v, "0") == 0); // default ON since 2026-11-19 (owner); =0 off
        }();
        return on;
    }
    // the dev panel tick: stops/starts the upload (the prints are still recorded, so switching it back on in the
    // same run shows the same prints pressed: the in-run A/B)
    static std::atomic<bool>& RuntimeOn()
    {
        static std::atomic<bool> on{true};
        return on;
    }
    static bool Enabled() { return Compiled() && RuntimeOn().load(std::memory_order_relaxed); }
    // How long a print or rut stays pressed, seconds (its last third fades): OP_DENT_TTL, default 600. The
    // legacy decal keeps its own life (10 s boots, 60 s tracks); the dent is what lasts.
    static float Lifetime()
    {
        static const float ttl = [] {
            const char* v = std::getenv("OP_DENT_TTL");
            const float t = v != nullptr && *v ? std::strtof(v, nullptr) : 600.0f;
            return std::isfinite(t) && t > 0.0f ? std::min(t, 3600.0f) : 600.0f;
        }();
        return ttl;
    }
    // FOOTPRINT-POM-DECAL (owner: the 2001 track and boot decals compete with the dents): over a dent the
    // legacy decal is drawn at this fraction of its alpha, a light darkening under the dent's own shading.
    // OP_DENT_DECAL, default 0.3 (1 = as before, 0 = none). Only while the dents are on.
    static float DecalScale()
    {
        static const float k = [] {
            const char* v = std::getenv("OP_DENT_DECAL");
            const float s = v != nullptr && *v ? std::strtof(v, nullptr) : 0.3f;
            return std::isfinite(s) ? std::clamp(s, 0.0f, 1.0f) : 0.3f;
        }();
        return k;
    }
    // the alpha a legacy decal over a dent is drawn with
    static float DecalAlpha(float alpha, bool overDent) { return overDent && Enabled() ? alpha * DecalScale() : alpha; }
    uint64_t Revision() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _revision;
    }

    void AddBoot(float x, float z, float dirX, float dirZ, float now, float ttl)
    {
        if (!Compiled() || !std::isfinite(x) || !std::isfinite(z) || !(ttl > 0.0f)) return;
        float len = std::hypot(dirX, dirZ);
        if (!std::isfinite(len) || len < 1e-3f) { dirX = 0.0f; dirZ = 1.0f; len = 1.0f; }
        dirX /= len; dirZ /= len;
        Dent d{};
        d.ax = x - dirX * BootHalfSegment; d.az = z - dirZ * BootHalfSegment;
        d.bx = x + dirX * BootHalfSegment; d.bz = z + dirZ * BootHalfSegment;
        d.ra = BootHeelRadius; d.rb = BootToeRadius;
        d.depth = BootDepth; d.phase = -1.0f;
        d.born = now; d.ttl = ttl;
        Push(d);
    }
    // one finished track segment: centre line a -> b, half the belt (or tyre) width, the trail length at a
    void AddTrack(float ax, float az, float bx, float bz, float halfWidth, float phase, float now, float ttl)
    {
        if (!Compiled() || !std::isfinite(ax) || !std::isfinite(az) || !std::isfinite(bx) || !std::isfinite(bz) ||
            !std::isfinite(halfWidth) || halfWidth < 0.03f || !(ttl > 0.0f)) return;
        if (std::hypot(bx - ax, bz - az) > 25.0f) return; // a teleport, not a trail
        Dent d{};
        d.ax = ax; d.az = az; d.bx = bx; d.bz = bz;
        d.ra = d.rb = std::min(halfWidth, 0.6f);
        d.depth = halfWidth > 0.2f ? TrackDepth : TyreDepth;
        d.phase = std::isfinite(phase) ? std::fmod(std::max(phase, 0.0f), 600.0f) : 0.0f;
        d.born = now; d.ttl = ttl;
        Push(d);
    }
    void Reset()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _size = 0; _head = 0;
    }
    size_t Size() const { return size_t(_size); }

    // The section for the shader, PackedFloats long: the live dents nearest (cx, cz) inside the 40 m window,
    // their depth faded over the last third of their life (as the decal fades). count 0 when none.
    std::vector<float> Pack(float cx, float cz, float now, int* packedOut = nullptr) const
    {
        std::vector<float> out(PackedFloats, 0.0f);
        if (packedOut) *packedOut = 0;
        if (!std::isfinite(cx) || !std::isfinite(cz) || !std::isfinite(now)) return out;
        const float ox = std::floor(cx / BinCell) * BinCell - Bins * BinCell * 0.5f;
        const float oz = std::floor(cz / BinCell) * BinCell - Bins * BinCell * 0.5f;
        const float span = Bins * BinCell;
        struct Pick { float dist2; Dent d; float w; };
        std::vector<Pick> picks;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            picks.reserve(size_t(_size));
            for (int i = 0; i < _size; ++i)
            {
                const Dent& d = _ring[size_t((_head - 1 - i + Capacity) % Capacity)];
                const float age = now - d.born;
                if (age < 0.0f || age >= d.ttl) continue;
                const float w = std::clamp(3.0f * (1.0f - age / d.ttl), 0.0f, 1.0f);
                if (w <= 0.0f) continue;
                const float r = std::max(d.ra, d.rb) + BinMargin;
                if (std::max(d.ax, d.bx) + r < ox || std::min(d.ax, d.bx) - r > ox + span ||
                    std::max(d.az, d.bz) + r < oz || std::min(d.az, d.bz) - r > oz + span) continue;
                const float mx = 0.5f * (d.ax + d.bx) - cx, mz = 0.5f * (d.az + d.bz) - cz;
                picks.push_back({mx * mx + mz * mz, d, w});
            }
        }
        if (picks.size() > size_t(MaxPacked))
        {
            std::nth_element(picks.begin(), picks.begin() + MaxPacked, picks.end(),
                             [](const Pick& a, const Pick& b) { return a.dist2 < b.dist2; });
            picks.resize(MaxPacked);
        }
        // nearest first, so a full bin keeps the prints nearest the camera
        std::sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) { return a.dist2 < b.dist2; });
        const int count = int(picks.size());
        out[0] = float(count); out[1] = ox; out[2] = oz; out[3] = BinCell;
        float* bins = out.data() + 4;
        float* recs = bins + size_t(Bins) * Bins * BinFloats;
        for (int i = 0; i < count; ++i)
        {
            const Dent& d = picks[size_t(i)].d;
            float* r = recs + size_t(i) * Stride;
            r[0] = d.ax - ox; r[1] = d.az - oz; r[2] = d.bx - ox; r[3] = d.bz - oz;
            r[4] = d.ra; r[5] = d.rb; r[6] = d.depth * picks[size_t(i)].w; r[7] = d.phase;
            const float m = std::max(d.ra, d.rb) + BinMargin;
            const int x0 = std::max(0, int(std::floor((std::min(r[0], r[2]) - m) / BinCell)));
            const int x1 = std::min(Bins - 1, int(std::floor((std::max(r[0], r[2]) + m) / BinCell)));
            const int z0 = std::max(0, int(std::floor((std::min(r[1], r[3]) - m) / BinCell)));
            const int z1 = std::min(Bins - 1, int(std::floor((std::max(r[1], r[3]) + m) / BinCell)));
            for (int bz = z0; bz <= z1; ++bz)
                for (int bx = x0; bx <= x1; ++bx)
                {
                    // the segment's distance to the bin (a diagonal track crosses few of its bbox cells)
                    const float cxm = (bx + 0.5f) * BinCell, czm = (bz + 0.5f) * BinCell;
                    if (SegmentDistance(cxm, czm, r[0], r[1], r[2], r[3]) > m + BinCell * 0.7072f) continue;
                    float* b = bins + (size_t(bz) * Bins + bx) * BinFloats;
                    const int n = int(b[0]);
                    if (n >= BinSlots) continue;
                    b[1 + n] = float(i);
                    b[0] = float(n + 1);
                }
        }
        if (packedOut) *packedOut = count;
        return out;
    }

private:
    static float SegmentDistance(float px, float pz, float ax, float az, float bx, float bz)
    {
        const float ex = bx - ax, ez = bz - az;
        const float l2 = ex * ex + ez * ez;
        const float t = l2 > 1e-8f ? std::clamp(((px - ax) * ex + (pz - az) * ez) / l2, 0.0f, 1.0f) : 0.0f;
        return std::hypot(px - ax - ex * t, pz - az - ez * t);
    }
    void Push(const Dent& d)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _ring[size_t(_head)] = d;
        _head = (_head + 1) % Capacity;
        _size = std::min(_size + 1, Capacity);
        ++_revision;
    }
    mutable std::mutex _mutex;
    std::array<Dent, Capacity> _ring{};
    int _head = 0;
    int _size = 0;
    uint64_t _revision = 0;
};

inline GroundDents& GGroundDents()
{
    static GroundDents dents;
    return dents;
}
} // namespace Poseidon
