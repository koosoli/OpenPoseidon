// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/World/Effects/ImpactDebris.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>

namespace Poseidon::ImpactDebris
{
namespace
{
std::mutex s_mutex;
std::vector<Burst>& s_queue = *new std::vector<Burst>;
std::atomic<int64_t> s_lastTakeMs{-1000000};
constexpr size_t MaxQueued = 1024;

int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool Contains(const std::string& s, const char* key) { return s.find(key) != std::string::npos; }

float Lerp(float a, float b, float t) { return a + (b - a) * t; }
} // namespace

bool Enabled()
{
    static const bool on = [] {
        const char* v = std::getenv("WGR_DEBRIS");
        return !(v && v[0] == '0');
    }();
    return on;
}

Material ClassifySurface(const char* textureName)
{
    if (!textureName || !*textureName) return Material::Masonry;
    std::string n(textureName);
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    // keep only the file name: folder names ("buildings\...") say nothing about the face
    const size_t slash = n.find_last_of("\\/");
    if (slash != std::string::npos) n = n.substr(slash + 1);
    if (Contains(n, "sklo") || Contains(n, "glass") || Contains(n, "okno") || Contains(n, "window")) return Material::Glass;
    if (Contains(n, "kov") || Contains(n, "metal") || Contains(n, "plech") || Contains(n, "zelez") ||
        Contains(n, "steel") || Contains(n, "iron") || Contains(n, "rez") || Contains(n, "rust") || Contains(n, "vlnit"))
        return Material::Metal;
    if (Contains(n, "drev") || Contains(n, "wood") || Contains(n, "plank") || Contains(n, "prkn") ||
        Contains(n, "board") || Contains(n, "tram_") || Contains(n, "kmen"))
        return Material::Wood;
    if (Contains(n, "cihl") || Contains(n, "brick")) return Material::Brick;
    if (Contains(n, "dlazd") || Contains(n, "obklad") || Contains(n, "tile") || Contains(n, "kachl")) return Material::Tile;
    if (Contains(n, "beton") || Contains(n, "concrete") || Contains(n, "panel")) return Material::Concrete;
    if (Contains(n, "omit") || Contains(n, "fasad") || Contains(n, "plaster") || Contains(n, "stucco") ||
        Contains(n, "omitk"))
        return Material::Plaster;
    return Material::Masonry;
}

Material ClassifyGround(const char* surfaceClass, const char* textureName)
{
    std::string n = std::string(surfaceClass ? surfaceClass : "") + " " + std::string(textureName ? textureName : "");
    for (char& c : n) c = char(std::tolower(static_cast<unsigned char>(c)));
    if (Contains(n, "sand") || Contains(n, "pisek") || Contains(n, "beach") || Contains(n, "plaz") || Contains(n, "desert") ||
        Contains(n, "poust"))
        return Material::Sand;
    if (Contains(n, "rock") || Contains(n, "skal") || Contains(n, "kamen") || Contains(n, "stone") || Contains(n, "gravel") ||
        Contains(n, "sterk") || Contains(n, "asfalt") || Contains(n, "asphalt") || Contains(n, "concrete") || Contains(n, "beton"))
        return Material::Rock;
    return Material::Soil;
}

const char* MaterialName(Material m)
{
    switch (m)
    {
    case Material::Plaster: return "plaster";
    case Material::Brick: return "brick";
    case Material::Tile: return "tile";
    case Material::Concrete: return "concrete";
    case Material::Wood: return "wood";
    case Material::Metal: return "metal";
    case Material::Glass: return "glass";
    case Material::Soil: return "soil";
    case Material::Sand: return "sand";
    case Material::Rock: return "rock";
    default: return "masonry";
    }
}

const char* TierName(Tier t)
{
    switch (t)
    {
    case Tier::Pistol: return "pistol";
    case Tier::Rifle: return "rifle";
    case Tier::FullPower: return "full-power";
    case Tier::Heavy: return "heavy";
    case Tier::SmallBlast: return "small-blast";
    default: return "big-blast";
    }
}

Impact ModelImpact(const Round& round, Material material)
{
    Impact r;
    const float hit = std::isfinite(round.hit) ? std::max(round.hit, 0.0f) : 0.0f;
    const float ind = std::isfinite(round.indirectHit) ? std::max(round.indirectHit, 0.0f) : 0.0f;
    // The 2001 configs carry no calibre and no mass; `hit` is what they rank rounds by (pistol ~5,
    // M16 8, PK/M60 10-12, KPV/M2 class 20+). A round arrives with less than it left with: the
    // energy goes with the square of the speed, against a rifle's ~800 m/s reference.
    float speedScale = 1.0f;
    if (round.speed > 1.0f && std::isfinite(round.speed))
        speedScale = std::clamp((round.speed / 800.0f) * (round.speed / 800.0f), 0.25f, 1.6f);
    r.energy = hit * speedScale;

    // tier: base values for masonry, then the material reshapes them
    struct Base { float mark, pieces, size, speed, spread, dust; };
    static constexpr Base base[6] = {
        // SMOKE-LESS (MrDudeX, 2026-11-15: "bei Einschuessen mit einem Gewehr oder Pistole ... weniger Rauch,
        // nur bei einer Explosion soll es Rauch geben"; the reference's small-arms hits are sparks and
        // chips, no cloud): no dust from small arms, a wisp from a heavy round. Was 1 / 2 / 3 / 5.
        {0.020f, 8.0f, 0.008f, 4.0f, 0.45f, 0.0f},   // pistol
        {0.035f, 18.0f, 0.014f, 6.0f, 0.50f, 0.0f},  // rifle
        {0.055f, 30.0f, 0.022f, 7.0f, 0.55f, 0.0f},  // full power
        {0.110f, 60.0f, 0.045f, 9.0f, 0.60f, 1.0f},  // heavy
        {0.240f, 140.0f, 0.060f, 12.0f, 0.75f, 7.0f}, // small blast
        {0.000f, 380.0f, 0.100f, 16.0f, 0.85f, 0.0f}, // big blast (the hole is BuildingBreach's; its blocks are Box3D's)
    };
    if (round.explosive && ind > 0.0f)
        r.tier = ind >= 40.0f ? Tier::BigBlast : Tier::SmallBlast;
    else if (r.energy < 7.0f)
        r.tier = Tier::Pistol;
    // IMPACT-004: the bounds sit between the classes, not on them -- an M60's 10 came out as a rifle
    // or as a machine gun by its speed at the wall, and a 12.7's 18 was never "heavy" at all
    else if (r.energy < 9.5f)
        r.tier = Tier::Rifle;
    else if (r.energy < 15.0f)
        r.tier = Tier::FullPower;
    else
        r.tier = Tier::Heavy;
    const Base& b = base[int(r.tier)];
    r.markRadius = b.mark;
    r.pieces = b.pieces;
    r.maxPiece = b.size;
    r.launchSpeed = b.speed;
    r.spread = b.spread;
    r.dustPuffs = b.dust;
    // IMPACT-004 (owner, 2026-11-12: "a .50 should loosen a bigger piece, but there should still be
    // several"): the lumps out of the crater, a few and of a size with it. A blast's are Box3D's.
    struct Lumps { float count, size; };
    static constexpr Lumps lumps[6] = {{2.0f, 0.009f}, {3.0f, 0.015f}, {5.0f, 0.026f}, {7.0f, 0.045f}, {0, 0}, {0, 0}};
    r.lumps = lumps[int(r.tier)].count;
    r.lumpSize = lumps[int(r.tier)].size;
    // within a tier, a little more for a harder hit (a heavy 30 mm AP is not a 12.7)
    if (r.tier == Tier::Heavy)
    {
        const float k = std::clamp(r.energy / 18.0f, 1.0f, 3.0f);
        r.markRadius *= std::sqrt(k);
        r.pieces *= k;
        r.maxPiece *= std::sqrt(k);
        r.lumps *= std::sqrt(k);
        r.lumpSize *= std::sqrt(k);
    }
    if (r.tier == Tier::SmallBlast || r.tier == Tier::BigBlast)
    {
        // a blast scales with the charge: the cube root of indirectHit x range, as the craters do
        const float k = std::clamp(std::cbrt(std::max(ind * std::max(round.indirectHitRange, 1.0f), 1.0f) / 60.0f), 0.6f, 3.0f);
        r.markRadius *= k;
        r.pieces *= k;
        r.maxPiece *= std::min(std::sqrt(k), 1.3f);
        r.launchSpeed *= std::sqrt(k);
    }

    // the material
    float wear = 0, hole = 0;
    switch (material)
    {
    case Material::Plaster:
        r.pieces *= 1.25f; r.flatness = 0.35f; r.elongation = 1.2f; r.restitution = 0.22f; wear = 120; hole = 0.24f;
        r.lumps *= 1.3f; // plaster comes off in plates
        break;
    case Material::Brick:
        r.flatness = 0.75f; r.restitution = 0.25f; wear = 180; hole = 0.26f;
        break;
    case Material::Tile:
        r.maxPiece *= 1.15f; r.flatness = 0.25f; r.elongation = 1.3f; r.restitution = 0.38f; wear = 150; hole = 0.24f;
        break;
    case Material::Concrete:
        r.pieces *= 0.9f; r.maxPiece *= 0.8f; r.markRadius *= 0.85f; r.flatness = 0.7f; r.restitution = 0.3f;
        r.lumpSize *= 0.8f;
        wear = 300; hole = 0.22f;
        break;
    case Material::Wood:
        r.pieces *= 0.8f; r.elongation = 3.0f; r.flatness = 0.35f; r.restitution = 0.18f; r.dustPuffs *= 0.4f;
        wear = 70; hole = 0.2f;
        break;
    case Material::Metal:
        // a dent, a bright scar and sparks; the plate keeps its pieces
        r.pieces *= 0.3f; r.maxPiece *= 0.4f; r.markRadius *= 0.6f; r.sparks = 0.85f; r.restitution = 0.5f;
        r.dustPuffs = 0.0f; r.launchSpeed *= 1.6f; wear = 0; hole = 0; r.lumps = 0;
        break;
    case Material::Glass:
        // shards of a pane: thin, small, many
        r.flatness = 0.15f; r.elongation = 1.4f; r.restitution = 0.4f; r.dustPuffs = 0.0f; wear = 0; hole = 0;
        r.maxPiece = std::min(r.maxPiece, 0.02f); r.pieces *= 1.3f; r.lumps = 0;
        break;
    case Material::Soil:
        // clods thrown up out of a small crater, most of them falling back near it
        r.maxPiece *= 0.8f; r.flatness = 0.8f; r.restitution = 0.08f; r.spread = std::max(r.spread, 0.55f); wear = 0; hole = 0;
        break;
    case Material::Sand:
        r.pieces *= 1.5f; r.maxPiece *= 0.45f; r.flatness = 0.9f; r.restitution = 0.03f; r.spread = std::max(r.spread, 0.65f);
        wear = 0; hole = 0; r.lumps = 0;
        break;
    case Material::Rock:
        r.maxPiece *= 0.7f; r.flatness = 0.6f; r.restitution = 0.35f; r.sparks = 0.12f; wear = 0; hole = 0;
        break;
    default:
        r.flatness = 0.65f; wear = 200; hole = 0.25f;
        break;
    }
    // a blast's hot fragments
    // (reference: a rocket on a wall throws a shower of orange sparks)
    if (r.tier == Tier::SmallBlast || r.tier == Tier::BigBlast) r.sparks = std::max(r.sparks, 0.38f); // was 0.22 (owner's frames, 2026-11-15: a rain of them)
    // DUST-001: a jacketed round on stone strikes a spark or two (reference: a few orange sparks a hit)
    if (r.tier <= Tier::Heavy && (material == Material::Masonry || material == Material::Brick ||
                                   material == Material::Concrete || material == Material::Tile))
        r.sparks = std::max(r.sparks, 0.2f); // was 0.07: with the dust gone the sparks are what shows a hit
    // walls are worn through by bullets only; blasts make their own holes (BuildingBreach)
    const bool bullet = r.tier <= Tier::Heavy;
    r.wearThreshold = bullet ? wear : 0.0f;
    r.wearHoleRadius = bullet ? Lerp(hole, hole * 1.4f, r.tier == Tier::Heavy ? 1.0f : 0.0f) : 0.0f;
    return r;
}

float DistanceDetail(float distance)
{
    if (!std::isfinite(distance) || distance > 300.0f) return 0.0f;
    if (distance <= 40.0f) return 1.0f;
    return std::pow(40.0f / distance, 1.3f);
}

void Report(const Burst& burst)
{
    if (!Enabled() || !Consumed()) return;
    // Owner, 2026-11-15: "ich finde die Raucheffekte zu extrem, mache sie weniger". Every bush of dust
    // is 55 % of what it was; POSEIDON_DUST_SCALE sets another share (1 = as before, 0 = none).
    static const float dustScale = []
    {
        const char* v = std::getenv("POSEIDON_DUST_SCALE");
        const float s = v && *v ? float(std::atof(v)) : 0.55f;
        return std::isfinite(s) ? std::clamp(s, 0.0f, 2.0f) : 0.55f;
    }();
    std::lock_guard<std::mutex> lock(s_mutex);
    if (s_queue.size() >= MaxQueued) return;
    s_queue.push_back(burst);
    s_queue.back().dust *= dustScale;
}

void Take(std::vector<Burst>& out)
{
    out.clear();
    s_lastTakeMs.store(NowMs(), std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(s_mutex);
    out.swap(s_queue);
}

bool Consumed()
{
    return Enabled() && NowMs() - s_lastTakeMs.load(std::memory_order_relaxed) < 1000;
}

bool MakeBurst(const Round& round, Material material, Vector3Par pos, Vector3Par normal, Vector3Par dir,
               const float srgb[3], float cameraDistance, Burst& out)
{
    const float detail = DistanceDetail(cameraDistance);
    if (detail <= 0.0f) return false;
    const Impact m = ModelImpact(round, material);
    float pieces = m.pieces * detail;
    // far away only the larger pieces remain worth drawing: fewer, but the same size range
    if (pieces < 3.0f)
    {
        if (cameraDistance > 150.0f) return false;
        pieces = 3.0f;
    }
    out.pos = pos;
    out.normal = normal;
    out.dir = dir;
    out.pieces = std::round(pieces);
    out.speed = m.launchSpeed;
    out.spread = m.spread;
    // IMPACT-002 (first look, 2026-11-11): a texture's average colour of a pale facade is near white, and the
    // chips read as paper on the asphalt. Broken masonry is mid-toned: the colour is kept, its brightness
    // held to what plaster, brick and concrete really reflect (about 0.25-0.45 in sRGB, ~0.05-0.17 linear).
    for (int i = 0; i < 3; ++i) out.color[i] = srgb[i];
    {
        const float luma = 0.2126f * srgb[0] + 0.7152f * srgb[1] + 0.0722f * srgb[2];
        // DUST-001 (reference clips, frame by frame): the chips are DARKER than the wall they came out of --
        // the pale part of a hit is its dust, not its spall.
        const float target = std::clamp(luma * 0.7f, 0.14f, 0.32f);
        const float k = luma > 1e-3f ? target / luma : 1.0f;
        for (int i = 0; i < 3; ++i) out.color[i] = std::clamp(srgb[i] * k, 0.0f, 0.75f);
    }
    if (material == Material::Glass)
    {
        // a pane's shards: dark, with the sky in them, not the frame's paint
        out.color[0] = 0.12f; out.color[1] = 0.14f; out.color[2] = 0.15f;
    }
    out.maxPiece = m.maxPiece;
    out.elongation = m.elongation;
    out.flatness = m.flatness;
    out.sparks = m.sparks;
    out.restitution = m.restitution;
    out.jitter = std::max(0.01f, m.markRadius * 0.6f);
    out.lifeScale = 1.0f;
    out.dust = m.dustPuffs;
    // a breach's own dust: the wall's core pulverised (the billboard path leaves it to the smoke volume)
    if (m.tier == Tier::BigBlast) out.dust = 32.0f; // a bush three to four metres across (reference: rocket on a wall)
    out.detail = detail;
    return true;
}

bool MakeLumps(const Round& round, Material material, float cameraDistance, const Burst& chips, Burst& out)
{
    const Impact m = ModelImpact(round, material);
    if (m.lumps < 1.0f || m.lumpSize <= 0.0f || cameraDistance > 200.0f) return false;
    out = chips;
    // the lumps are what is still seen from across a street: they thin later than the chips do
    const float detail = std::clamp(DistanceDetail(cameraDistance * 0.5f), 0.0f, 1.0f);
    out.pieces = std::max(2.0f, std::round(m.lumps * detail));
    out.maxPiece = m.lumpSize;
    out.lumps = true;
    // heavy for what threw them: they tumble out of the crater and drop at the foot of the wall
    out.speed = m.launchSpeed * 0.4f;
    out.spread = std::max(m.spread, 0.6f);
    out.sparks = 0.0f;
    out.dust = 0.0f;
    out.jitter = std::max(0.01f, m.markRadius * 0.5f);
    if (material != Material::Wood)
    {
        out.elongation = 1.25f;
        out.flatness = std::max(m.flatness, 0.55f);
    }
    return true;
}
} // namespace Poseidon::ImpactDebris
