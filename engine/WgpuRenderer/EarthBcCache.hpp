// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The tile pyramid's BC1 slot encoder (EarthTileCache) and an on-disk cache of what it produces.
//
// Why a cache: a slot is a 256-texel tile bordered to 272 and encoded as 3 BC1 mip levels with stb_dxt, on the one
// EarthTileCache worker thread. Measured 2026-11-20 over 900 real Esri tiles: 2.66 ms a slot, 2.4 s for a full fill
// (plus 0.87 ms a tile of stb_image decode on the download pool), in every session. The idea is SmartImposter's
// (MIT; src/textures.rs BC7_CACHE, src/atlas.rs): keep the encoded blocks on disk, keyed on the source, the
// settings and the encoder, so a later session skips the decode and the encode.
//
// The rule this cache lives by: it never changes a texel. An entry records the hash and length of the exact source
// bytes it was encoded from (the provider's tile file), and it is used only when the file the uncached path would
// decode hashes the same -- so a hit is byte-identical to a fresh encode of that file by construction
// (test_earth_bc_cache.cpp checks it). Anything else is a miss and takes the normal path.
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Poseidon::EarthBc
{
// Slot layout (EarthTileCache and shader3d.wgsl ET_* share it).
constexpr int SlotTexels = 272, Border = 8, TileTexels = 256, Mips = 3;
using Slot = std::vector<uint8_t>[Mips]; // BC1 blocks per mip level

// One mip level (size x size RGBA, size a multiple of 4) as BC1 blocks.
std::vector<uint8_t> EncodeMip(const std::vector<uint8_t>& rgba, int size);
// A tile (size x size RGBA) as one slot: bordered with its own edge, then 2 box-filtered levels, all BC1.
void EncodeSlot(const std::vector<uint8_t>& tile, int size, Slot& mips);
// The BC1 bytes of mip `m` of a slot.
constexpr size_t MipBytes(int m) { return size_t((SlotTexels >> m) / 4) * size_t((SlotTexels >> m) / 4) * 8; }

// 64-bit FNV-1a.
uint64_t Hash(const void* data, size_t size, uint64_t seed = 0xcbf29ce484222325ull);
inline uint64_t Hash(const std::string& s, uint64_t seed = 0xcbf29ce484222325ull) { return Hash(s.data(), s.size(), seed); }
// Everything about the encoder that changes its output. Bump the version with any change to EncodeSlot.
std::string EncoderTag();

class DiskCache
{
  public:
    // On unless POSEIDON_EARTH_BC_CACHE=0.
    static bool Enabled();
    // POSEIDON_EARTH_BC_CACHE_DIR, else %LOCALAPPDATA%/OpenPoseidon/earth-bc-cache (XDG cache dir elsewhere).
    static std::filesystem::path DefaultRoot();
    // POSEIDON_EARTH_BC_CACHE_MB, else 1024 MB (~21k slots of ~48 KB).
    static uint64_t DefaultCap();

    // `provider` names the source: its id and URL template (two providers never share entries).
    DiskCache(std::filesystem::path root, std::string provider, uint64_t capBytes, std::string encoder = EncoderTag());

    // Where tile (z, x, y) lives: <root>/<provider id>-<hash of provider and encoder>/<z>/<x>-<y>.bc1
    std::filesystem::path PathOf(int z, int x, int y) const;
    // The entry for (z, x, y) if it was encoded from source bytes with this hash and length; touches it (LRU).
    bool Load(int z, int x, int y, uint64_t sourceHash, uint64_t sourceLength, Slot& mips);
    // Writes the entry atomically (a .tmp beside it, then a rename). Trims to the cap every so often.
    bool Store(int z, int x, int y, uint64_t sourceHash, uint64_t sourceLength, const Slot& mips);
    // Is there an entry file at all (a cheap stat before hashing the source)?
    bool Has(int z, int x, int y) const;
    // Least recently used entries out until the whole root is under 90% of the cap. Returns bytes removed.
    uint64_t Trim();

    const std::filesystem::path& Directory() const { return _dir; }

  private:
    uint64_t KeyHash(int z, int x, int y) const;
    std::filesystem::path _root, _dir;
    uint64_t _providerHash = 0, _cap = 0;
    unsigned _storesSinceTrim = 0;
};
} // namespace Poseidon::EarthBc
