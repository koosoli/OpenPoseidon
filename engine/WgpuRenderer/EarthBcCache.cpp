// SPDX-License-Identifier: GPL-3.0-or-later
#include "EarthBcCache.hpp"

#include <stb_dxt.h> // implemented in Poseidon (Graphics/Textures/Bc3Encoder.cpp)

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>

namespace Poseidon::EarthBc
{
std::vector<uint8_t> EncodeMip(const std::vector<uint8_t>& rgba, int size)
{
    const int blocks = size / 4;
    std::vector<uint8_t> out(size_t(blocks) * blocks * 8);
    uint8_t block[64];
    for (int by = 0; by < blocks; ++by)
        for (int bx = 0; bx < blocks; ++bx)
        {
            for (int y = 0; y < 4; ++y)
                std::memcpy(block + y * 16, &rgba[(size_t(by * 4 + y) * size + bx * 4) * 4], 16);
            stb_compress_dxt_block(&out[(size_t(by) * blocks + bx) * 8], block, 0, STB_DXT_NORMAL);
        }
    return out;
}

void EncodeSlot(const std::vector<uint8_t>& tile, int size, Slot& mips)
{
    std::vector<uint8_t> level0(size_t(SlotTexels) * SlotTexels * 4);
    for (int ty = 0; ty < SlotTexels; ++ty)
        for (int tx = 0; tx < SlotTexels; ++tx)
        {
            const int sx = std::clamp((tx - Border) * size / TileTexels, 0, size - 1);
            const int sy = std::clamp((ty - Border) * size / TileTexels, 0, size - 1);
            std::memcpy(&level0[(size_t(ty) * SlotTexels + tx) * 4], &tile[(size_t(sy) * size + sx) * 4], 4);
            level0[(size_t(ty) * SlotTexels + tx) * 4 + 3] = 255;
        }
    std::vector<uint8_t> current = std::move(level0);
    for (int m = 0; m < Mips; ++m)
    {
        const int s = SlotTexels >> m;
        mips[m] = EncodeMip(current, s);
        if (m + 1 < Mips)
        {
            const int h = s / 2;
            std::vector<uint8_t> next(size_t(h) * h * 4);
            for (int yy = 0; yy < h; ++yy)
                for (int xx = 0; xx < h; ++xx)
                    for (int c = 0; c < 4; ++c)
                    {
                        const auto at = [&](int px, int py) { return int(current[(size_t(py) * s + px) * 4 + c]); };
                        next[(size_t(yy) * h + xx) * 4 + c] =
                            uint8_t((at(2 * xx, 2 * yy) + at(2 * xx + 1, 2 * yy) + at(2 * xx, 2 * yy + 1) + at(2 * xx + 1, 2 * yy + 1) + 2) / 4);
                    }
            current = std::move(next);
        }
    }
}

uint64_t Hash(const void* data, size_t size, uint64_t seed)
{
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = seed;
    for (size_t i = 0; i < size; ++i)
    {
        h ^= p[i];
        h *= 0x100000001b3ull;
    }
    return h;
}

std::string EncoderTag()
{
    // v1: EncodeSlot as of 2026-11-20 (nearest-texel border, rounded 2x2 box mips, stb_dxt NORMAL, no dither).
    char tag[128];
    std::snprintf(tag, sizeof(tag), "bc1-slot-v1 slot=%d border=%d tile=%d mips=%d stb_dxt=%d", SlotTexels, Border,
                  TileTexels, Mips, int(STB_DXT_NORMAL));
    return tag;
}

namespace
{
// An entry: this header, then the 3 mips' BC1 bytes. Native little-endian (x64 only, like the rest of the cache).
struct Header
{
    char magic[4];
    uint32_t version;
    int32_t z, x, y;
    uint32_t mipBytes[Mips];
    uint64_t keyHash, sourceHash, sourceLength, payloadHash;
};
static_assert(sizeof(Header) == 64, "Header has no padding");
constexpr char Magic[4] = {'O', 'P', 'B', 'C'};
constexpr uint32_t Version = 1;

std::string Sanitized(const std::string& s)
{
    std::string out;
    for (char c : s)
        out += (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-') ? c : '_';
    return out.empty() ? std::string("provider") : out.substr(0, 32);
}
} // namespace

bool DiskCache::Enabled()
{
    const char* v = std::getenv("POSEIDON_EARTH_BC_CACHE");
    return !(v && v[0] == '0');
}

std::filesystem::path DiskCache::DefaultRoot()
{
    if (const char* v = std::getenv("POSEIDON_EARTH_BC_CACHE_DIR"); v && *v)
        return std::filesystem::u8path(v);
#ifdef _WIN32
    if (const char* v = std::getenv("LOCALAPPDATA"); v && *v)
        return std::filesystem::u8path(v) / "OpenPoseidon" / "earth-bc-cache";
#else
    if (const char* v = std::getenv("XDG_CACHE_HOME"); v && *v)
        return std::filesystem::u8path(v) / "OpenPoseidon" / "earth-bc-cache";
    if (const char* v = std::getenv("HOME"); v && *v)
        return std::filesystem::u8path(v) / ".cache" / "OpenPoseidon" / "earth-bc-cache";
#endif
    return {};
}

uint64_t DiskCache::DefaultCap()
{
    if (const char* v = std::getenv("POSEIDON_EARTH_BC_CACHE_MB"); v && *v)
        return uint64_t(std::max(std::atoll(v), 16ll)) << 20;
    return uint64_t(1024) << 20;
}

DiskCache::DiskCache(std::filesystem::path root, std::string provider, uint64_t capBytes, std::string encoder)
    : _root(std::move(root)), _cap(capBytes)
{
    // id|url names the provider; the encoder tag its settings: a change to either is a new directory.
    _providerHash = Hash(encoder, Hash(provider));
    const auto id = provider.substr(0, provider.find('|'));
    char hex[17];
    std::snprintf(hex, sizeof(hex), "%016llx", (unsigned long long)_providerHash);
    _dir = _root / (Sanitized(id) + "-" + std::string(hex, 8));
}

uint64_t DiskCache::KeyHash(int z, int x, int y) const
{
    const int32_t k[3] = {z, x, y};
    return Hash(k, sizeof(k), _providerHash);
}

std::filesystem::path DiskCache::PathOf(int z, int x, int y) const
{
    return _dir / std::to_string(z) / (std::to_string(x) + "-" + std::to_string(y) + ".bc1");
}

bool DiskCache::Has(int z, int x, int y) const
{
    std::error_code ec;
    return std::filesystem::is_regular_file(PathOf(z, x, y), ec);
}

bool DiskCache::Load(int z, int x, int y, uint64_t sourceHash, uint64_t sourceLength, Slot& mips)
{
    const auto path = PathOf(z, x, y);
    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    Header h{};
    if (!in.read(reinterpret_cast<char*>(&h), sizeof(h)) || std::memcmp(h.magic, Magic, 4) != 0 || h.version != Version ||
        h.z != z || h.x != x || h.y != y || h.keyHash != KeyHash(z, x, y) || h.sourceHash != sourceHash ||
        h.sourceLength != sourceLength)
        return false;
    for (int m = 0; m < Mips; ++m)
        if (h.mipBytes[m] != MipBytes(m))
            return false;
    uint64_t payload = 0xcbf29ce484222325ull;
    Slot loaded;
    for (int m = 0; m < Mips; ++m)
    {
        loaded[m].resize(MipBytes(m));
        if (!in.read(reinterpret_cast<char*>(loaded[m].data()), std::streamsize(loaded[m].size())))
            return false;
        payload = Hash(loaded[m].data(), loaded[m].size(), payload);
    }
    if (payload != h.payloadHash)
        return false; // damaged on disk: the normal path re-encodes and overwrites it
    in.close();
    for (int m = 0; m < Mips; ++m)
        mips[m] = std::move(loaded[m]);
    std::error_code ec;
    std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec); // used: LRU
    return true;
}

bool DiskCache::Store(int z, int x, int y, uint64_t sourceHash, uint64_t sourceLength, const Slot& mips)
{
    for (int m = 0; m < Mips; ++m)
        if (mips[m].size() != MipBytes(m))
            return false;
    Header h{};
    std::memcpy(h.magic, Magic, 4);
    h.version = Version;
    h.z = z;
    h.x = x;
    h.y = y;
    h.keyHash = KeyHash(z, x, y);
    h.sourceHash = sourceHash;
    h.sourceLength = sourceLength;
    uint64_t payload = 0xcbf29ce484222325ull;
    for (int m = 0; m < Mips; ++m)
    {
        h.mipBytes[m] = uint32_t(mips[m].size());
        payload = Hash(mips[m].data(), mips[m].size(), payload);
    }
    h.payloadHash = payload;
    const auto path = PathOf(z, x, y);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    auto temporary = path;
    temporary += ".tmp";
    {
        std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
        if (!out)
            return false;
        out.write(reinterpret_cast<const char*>(&h), sizeof(h));
        for (int m = 0; m < Mips; ++m)
            out.write(reinterpret_cast<const char*>(mips[m].data()), std::streamsize(mips[m].size()));
        if (!out.flush())
        {
            out.close();
            std::filesystem::remove(temporary, ec);
            return false;
        }
    }
    std::filesystem::rename(temporary, path, ec);
    if (ec)
    {
        std::filesystem::remove(temporary, ec);
        return false;
    }
    if (++_storesSinceTrim >= 512)
    {
        _storesSinceTrim = 0;
        Trim();
    }
    return true;
}

uint64_t DiskCache::Trim()
{
    struct Entry
    {
        std::filesystem::path path;
        std::filesystem::file_time_type time;
        uint64_t size;
    };
    std::vector<Entry> entries;
    uint64_t total = 0;
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(_root, ec), end; !ec && it != end; it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        const auto ext = it->path().extension();
        if (ext != ".bc1" && ext != ".tmp")
            continue;
        const uint64_t size = it->file_size(ec);
        const auto time = it->last_write_time(ec);
        if (ec)
        {
            ec.clear();
            continue;
        }
        entries.push_back({it->path(), time, size});
        total += size;
    }
    if (total <= _cap)
        return 0;
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return a.time < b.time; });
    const uint64_t target = _cap / 10 * 9;
    uint64_t removed = 0;
    for (const auto& e : entries)
    {
        if (total - removed <= target)
            break;
        if (std::filesystem::remove(e.path, ec))
            removed += e.size;
    }
    return removed;
}
} // namespace Poseidon::EarthBc
