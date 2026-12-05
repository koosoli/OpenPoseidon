// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// FOREST-VOX-BC: an on-disk cache of the far forest voxel bricks (EngineWgpu BakeForestVoxBrick).
//
// A brick is the CPU rasterisation of a forest block LOD into a 64x32x64 voxel volume (plus the Grove season
// share): it runs at every model registration, every session. The cache keeps the result, so a warm load skips the
// bake. The rule: it never changes a voxel. An entry holds the raw bake output, and its key hashes everything the bake
// reads (the geometry, UVs, the decoded texture texels, the bake settings and a version), so a hit is byte-identical
// to a fresh bake by construction; anything else is a miss. The GPU atlas is BC3-compressed from the raw brick on
// upload (forest_vox/bc.rs), so the cache is independent of the compression switch.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Poseidon::ForestVoxCache
{
// Bump with any change to BakeForestVoxBrick's output.
constexpr uint32_t Version = 1;

struct Brick
{
    float bounds[6] = {};
    float material[6] = {1, 1, 1, 1, 1, 1};
    uint32_t filled = 0;
    std::vector<uint32_t> texels; // voxels (+ season words), as BakeForestVoxBrick produced them
};

// On unless WGR_VOX_CACHE=0.
bool Enabled();
// WGR_SI_CACHE_DIR (shared with the SI impostor cache), else %LOCALAPPDATA%/OpenPoseidon/far-tree-cache.
std::filesystem::path DefaultRoot();

uint64_t Hash(const void* data, size_t size, uint64_t seed = 0xcbf29ce484222325ull);
template <class T> uint64_t HashValue(const T& v, uint64_t seed) { return Hash(&v, sizeof(T), seed); }

std::filesystem::path PathOf(const std::filesystem::path& root, uint64_t key);
// The entry for `key` (a stale, truncated or foreign file is a miss).
bool Load(const std::filesystem::path& root, uint64_t key, Brick& out);
// Atomic: a .tmp beside it, then a rename.
bool Store(const std::filesystem::path& root, uint64_t key, const Brick& brick);
} // namespace Poseidon::ForestVoxCache
