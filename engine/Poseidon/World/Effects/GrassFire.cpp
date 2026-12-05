// SPDX-License-Identifier: GPL-3.0-or-later
#include "GrassFire.hpp"

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Graphics/Rendering/Effects/Smokes.hpp>
#include <Poseidon/Graphics/Textures/TextureBank.hpp>
#include <Poseidon/World/Effects/FireVolumes.hpp>
#include <Poseidon/World/Scene/Scene.hpp>
#include <Poseidon/World/Terrain/CraterField.hpp>
#include <Poseidon/World/Terrain/Landscape.hpp>
#include <Poseidon/World/Terrain/Roads.hpp>
#include <Poseidon/World/Weather/SnowField.hpp>
#include <Random/randomGen.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <memory>
#include <unordered_map>
#include <vector>

namespace Poseidon
{
namespace
{
constexpr float kCell = 2.0f;        // m
constexpr float kPatch = 10.0f;      // m: the flames are reported per patch
constexpr float kStep = 0.25f;       // s: the spread runs at 4 Hz
constexpr float kScorchEvery = 0.5f; // s: the burnt ground is written in batches (each re-uploads it)
// A burning cell sets a fuelled neighbour two metres off alight at this rate (1/s) in calm air on
// ordinary grass: ~0.25 m/s across a field, two or three times that downwind in a breeze, crawling
// upwind. (At 0.35/s and 20 s a cell, a barrage's field was 16,000 m2 alight at once 45 s on and the
// front ran 80 m to the camera: a wall of flame, not a grass fire.)
constexpr float kSpreadRate = 0.12f;
constexpr float kBurnSeconds = 8.0f; // how long a cell of ordinary grass burns: a front a few metres deep
constexpr size_t kMaxBurning = 1500;
constexpr int kFlameSlots = 3; // sprite flames per 10 m patch
constexpr size_t kMaxCells = 200000;

enum class CellState : uint8_t
{
    NoFuel,
    Fuel,
    Burning,
    Burnt,
};

struct Cell
{
    CellState state = CellState::NoFuel;
    float fuel = 0;  // 1 = ordinary grass
    float left = 0;  // s of burning left
};

struct State
{
    std::unordered_map<uint64_t, Cell> cells;
    std::vector<uint64_t> burning;
    struct Scorch
    {
        uint64_t cell;
        float amount;
        bool burning; //!< the glowing front on it (CraterField fire), until it burns out
    };
    std::vector<Scorch> scorch; // written in the next batch
    float stepClock = 0;
    float scorchClock = 0;
    //! per 10 m patch: kFlameSlots sprite flames, then one pale smoke source
    std::unordered_map<uint64_t, std::array<std::unique_ptr<WeaponCloudsSource>, 4>> sprites;
};

State& S()
{
    static State s;
    return s;
}

uint64_t Key(int ix, int iz) { return (uint64_t(uint32_t(ix)) << 32) | uint32_t(iz); }
int KeyX(uint64_t k) { return int(int32_t(uint32_t(k >> 32))); }
int KeyZ(uint64_t k) { return int(int32_t(uint32_t(k & 0xFFFFFFFFu))); }

bool Contains(const char* s, const char* what)
{
    if (!s) return false;
    for (const char* p = s; *p; ++p)
    {
        const char* a = p;
        const char* b = what;
        while (*a && *b && std::tolower(static_cast<unsigned char>(*a)) == *b) { ++a; ++b; }
        if (!*b) return true;
    }
    return false;
}

// How much a cell burns (0: it does not): the surface the map calls grass, dry.
float FuelAt(int ix, int iz)
{
    if (!GLandscape) return 0.0f;
    const float x = (ix + 0.5f) * kCell, z = (iz + 0.5f) * kCell;
    // rain puts it out and keeps it from catching; so does lying snow
    if (GLandscape->GetRainDensity() > 0.05f) return 0.0f;
    const SnowField& snow = GSnow();
    if (snow.CoverActive() && snow.BaseDepthAt(x, z) > 0.01f) return 0.0f;
    const SurfaceInfo& surface = GLandscape->SurfaceAt(x, z);
    const char* cls = surface._class.Data();
    float fuel = 0.0f;
    if (surface._class.GetLength() > 0)
    {
        // Operation Flashpoint's three grass classes (TerrainWgpu IsGrassSurfaceClass), and the
        // Arma generations' grass-named ones
        if (Contains(cls, "grasshigh")) fuel = 1.3f;
        else if (Contains(cls, "grassabel")) fuel = 0.9f;
        else if (Contains(cls, "grass") || Contains(cls, "trava") || Contains(cls, "meadow")) fuel = 1.0f;
    }
    else if (Contains(surface._name.Data(), "grass") || Contains(surface._name.Data(), "trava") ||
             Contains(surface._name.Data(), "louka"))
    {
        fuel = 1.0f;
    }
    if (fuel <= 0.0f) return 0.0f;
    // a road or a track is a firebreak
    if (GRoadNet && GRoadNet->IsOnRoad(Vector3(x, GLandscape->SurfaceY(x, z), z), kCell * 0.5f) != nullptr)
        return 0.0f;
    if (GLandscape->SurfaceY(x, z) < GLandscape->GetSeaLevel() + 0.3f) return 0.0f;
    return fuel;
}

Cell& CellAt(int ix, int iz)
{
    State& s = S();
    const uint64_t k = Key(ix, iz);
    auto it = s.cells.find(k);
    if (it != s.cells.end()) return it->second;
    Cell c;
    c.fuel = s.cells.size() < kMaxCells ? FuelAt(ix, iz) : 0.0f;
    c.state = c.fuel > 0.0f ? CellState::Fuel : CellState::NoFuel;
    return s.cells.emplace(k, c).first->second;
}

void Ignite(uint64_t k, Cell& c)
{
    State& s = S();
    c.state = CellState::Burning;
    c.left = kBurnSeconds * c.fuel * (0.7f + 0.6f * GRandGen.RandomValue());
    s.burning.push_back(k);
    // the flames are on it: the grass under them goes (the rest of the scorch when it is out)
    s.scorch.push_back({k, 0.45f, true});
}

const void* PatchOwner(uint64_t patchKey)
{
    // a stable fake address per patch: FireVolumes keys its reports by owner
    return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(0x6A00000000000000ull ^ (patchKey * 0x9E3779B97F4A7C15ull)) | 1u);
}
} // namespace

bool GrassFireEnabled()
{
    static const bool on = []
    {
        const char* v = std::getenv("POSEIDON_GRASS_FIRE");
        return v && v[0] == '1';
    }();
    return on;
}

bool IgniteGrass(Vector3Par pos, float radius, float chance)
{
    if (!GrassFireEnabled() || !GLandscape || !std::isfinite(pos.X()) || !std::isfinite(pos.Z()))
        return false;
    State& s = S();
    const float r = std::max(radius, kCell * 0.5f);
    const int ix0 = int(std::floor((pos.X() - r) / kCell)), ix1 = int(std::floor((pos.X() + r) / kCell));
    const int iz0 = int(std::floor((pos.Z() - r) / kCell)), iz1 = int(std::floor((pos.Z() + r) / kCell));
    bool any = false;
    for (int iz = iz0; iz <= iz1; ++iz)
        for (int ix = ix0; ix <= ix1; ++ix)
        {
            const float dx = (ix + 0.5f) * kCell - pos.X(), dz = (iz + 0.5f) * kCell - pos.Z();
            if (dx * dx + dz * dz > r * r || s.burning.size() >= kMaxBurning) continue;
            Cell& c = CellAt(ix, iz);
            if (c.state != CellState::Fuel || GRandGen.RandomValue() > chance) continue;
            Ignite(Key(ix, iz), c);
            any = true;
        }
    if (any)
    {
        LOG_INFO(World, "Grass fire: caught at {:.0f} {:.0f} ({} cells burning)", pos.X(), pos.Z(), s.burning.size());
    }
    else
    {
        // why not: the surface there (the first few times)
        static int told = 0;
        if (told++ < 6)
        {
            const SurfaceInfo& surface = GLandscape->SurfaceAt(pos.X(), pos.Z());
            LOG_INFO(World, "Grass fire: nothing caught at {:.0f} {:.0f} (surface class '{}' name '{}', rain {:.2f})",
                     pos.X(), pos.Z(), surface._class.Data(), surface._name.Data(), GLandscape->GetRainDensity());
        }
    }
    return any;
}

void ResetGrassFire()
{
    State& s = S();
    s.cells.clear();
    s.burning.clear();
    s.scorch.clear();
    s.sprites.clear();
    s.stepClock = s.scorchClock = 0;
}

int GrassFireBurning() { return int(S().burning.size()); }

void SimulateGrassFire(float deltaT)
{
    State& s = S();
    if (!GrassFireEnabled() || !GLandscape || (s.burning.empty() && s.scorch.empty()))
        return;
    const float dt = std::clamp(deltaT, 0.0f, 0.25f);

    // the spread and the burning out, at 4 Hz
    s.stepClock += dt;
    if (s.stepClock >= kStep)
    {
        const float step = s.stepClock;
        s.stepClock = 0;
        const Vector3 wind = GLandscape->GetWind();
        const bool raining = GLandscape->GetRainDensity() > 0.05f;
        std::vector<uint64_t> still;
        still.reserve(s.burning.size());
        const size_t n = s.burning.size();
        for (size_t b = 0; b < n; ++b)
        {
            const uint64_t k = s.burning[b];
            Cell& c = s.cells[k];
            c.left -= step * (raining ? 3.0f : 1.0f);
            if (!raining)
            {
                const int ix = KeyX(k), iz = KeyZ(k);
                for (int dz = -1; dz <= 1; ++dz)
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        if ((dx == 0 && dz == 0) || s.burning.size() >= kMaxBurning) continue;
                        Cell& nb = CellAt(ix + dx, iz + dz);
                        if (nb.state != CellState::Fuel) continue;
                        const float len = (dx != 0 && dz != 0) ? 1.41421356f : 1.0f;
                        // downwind it leans over the next grass and catches it; upwind it crawls
                        const float along = (dx * wind.X() + dz * wind.Z()) / len;
                        const float rate = kSpreadRate * nb.fuel * std::exp(std::clamp(0.28f * along, -2.0f, 2.5f)) / len;
                        if (GRandGen.RandomValue() < 1.0f - std::exp(-rate * step))
                            Ignite(Key(ix + dx, iz + dz), nb);
                    }
            }
            if (c.left > 0.0f)
            {
                still.push_back(k);
            }
            else
            {
                c.state = CellState::Burnt;
                s.scorch.push_back({k, 0.9f, false});
            }
        }
        // what caught this step was appended past `n`
        for (size_t b = n; b < s.burning.size(); ++b)
            still.push_back(s.burning[b]);
        s.burning.swap(still);
    }

    // the burnt ground, in batches
    s.scorchClock += dt;
    if (s.scorchClock >= kScorchEvery && !s.scorch.empty())
    {
        s.scorchClock = 0;
        for (const auto& [k, amount, burning] : s.scorch)
            GCraters().Burn(KeyX(k) * kCell, KeyZ(k) * kCell, kCell, amount, uint32_t(k * 2654435761u),
                            burning ? 1.0f : 0.0f);
        s.scorch.clear();
    }

    // the flames: one bed per 10 m patch of the burning front
    struct Patch
    {
        int n = 0;
        std::array<uint64_t, 4> pick{}; // a few of its burning cells, drawn evenly
    };
    std::unordered_map<uint64_t, Patch> patches;
    for (const uint64_t k : s.burning)
    {
        const float x = (KeyX(k) + 0.5f) * kCell, z = (KeyZ(k) + 0.5f) * kCell;
        Patch& p = patches[Key(int(std::floor(x / kPatch)), int(std::floor(z / kPatch)))];
        // reservoir sampling: each slot ends up a uniformly drawn burning cell of the patch
        p.n++;
        for (uint64_t& slot : p.pick)
            if (p.n == 1 || GRandGen.RandomValue() * p.n < 1.0f)
                slot = k;
    }
    for (auto& [pk, p] : patches)
    {
        // the patch's centre: a report that moves re-probes the solids round it every time
        const float cx = (KeyX(pk) + 0.5f) * kPatch, cz = (KeyZ(pk) + 0.5f) * kPatch;
        const float ground = GLandscape->SurfaceY(cx, cz);
        // a grass fire is a low line of flame, a metre or two high: small, modest beds (a 4 m bed
        // at full intensity was a bonfire)
        const float radius = std::clamp(0.25f * std::sqrt(float(p.n)) * kCell, 0.7f, 1.6f);
        const float intensity = std::clamp(0.25f + p.n / 40.0f, 0.0f, 0.65f);
        const void* owner = PatchOwner(pk);
        ReportFireVolume(owner, Vector3(cx, ground, cz), radius, intensity, 0.55f, FireKindBed);
        // beyond the volumetric fire's nearest boxes, the old sprite flames: small flames at a few
        // of the patch's burning cells (one flame at the patch's middle read as a lone bonfire, not
        // a front), and pale grass smoke over them
        auto& slots = s.sprites[pk];
        const bool sprites = !FireVolumeDrawn(owner);
        const int flames = sprites ? std::clamp(p.n / 5, 1, kFlameSlots) : 0;
        for (int i = 0; i <= kFlameSlots; ++i)
        {
            const bool smoke = i == kFlameSlots;
            // the volumetric bed brings its own smoke; only the sprite patches get this one
            if (smoke ? !sprites : i >= flames)
                continue;
            auto& src = slots[i];
            if (!src)
            {
                if (smoke)
                {
                    src = std::make_unique<WeaponCloudsSource>(GLOB_SCENE->Preloaded(CloudletBasic), 0.35f);
                    src->SetColor(Color(0.52f, 0.5f, 0.47f, 0.35f));
                    src->SetSize(1.6f, 2.6f);
                    src->SetClimbRate(+0.5f, +0.4f, +1.6f);
                    src->SetFades(1.0f, 0.3f, 3.0f);
                    src->SetTimes(5.0f, 1.0f);
                }
                else
                {
                    src = std::make_unique<WeaponCloudsSource>(GLOB_SCENE->Preloaded(CloudletFire), 0.12f);
                    src->SetSize(0.6f, 0.9f);
                    src->SetClimbRate(+0.6f, +0.2f, +0.9f);
                    src->SetFades(0.2f, 0.01f, 0.4f);
                    src->SetTimes(0.35f, 1.0f);
                }
            }
            src->Start(1.0f);
            const uint64_t at = p.pick[i];
            const float x = (KeyX(at) + GRandGen.RandomValue()) * kCell, z = (KeyZ(at) + GRandGen.RandomValue()) * kCell;
            src->Simulate(Vector3(x, GLandscape->SurfaceY(x, z) + (smoke ? 1.2f : 0.25f), z), VZero,
                          smoke ? std::min(1.0f, p.n / 15.0f) : 1.0f, dt);
        }
    }
    for (auto it = s.sprites.begin(); it != s.sprites.end();)
        it = patches.count(it->first) ? std::next(it) : s.sprites.erase(it);

    static float nextLog = 0;
    if (Glob.time.toFloat() >= nextLog)
    {
        nextLog = Glob.time.toFloat() + 5.0f;
        LOG_INFO(World, "Grass fire: {} cells burning in {} patches, {} cells known", s.burning.size(), patches.size(),
                 s.cells.size());
    }
}
} // namespace Poseidon
