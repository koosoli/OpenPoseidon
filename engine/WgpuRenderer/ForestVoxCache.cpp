// SPDX-License-Identifier: GPL-3.0-or-later
#include "ForestVoxCache.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <system_error>

namespace Poseidon::ForestVoxCache
{
namespace
{
constexpr uint32_t Magic = 0x42565846u; // "FXVB"
struct Header
{
    uint32_t magic, version;
    uint64_t key;
    uint32_t words, filled;
    float bounds[6];
    float material[6];
};
} // namespace

bool Enabled()
{
    const char* v = std::getenv("WGR_VOX_CACHE");
    return !(v && v[0] == '0');
}

std::filesystem::path DefaultRoot()
{
    if (const char* v = std::getenv("WGR_SI_CACHE_DIR"); v && *v)
        return std::filesystem::u8path(v);
#ifdef _WIN32
    if (const char* v = std::getenv("LOCALAPPDATA"); v && *v)
        return std::filesystem::u8path(v) / "OpenPoseidon" / "far-tree-cache";
#else
    if (const char* v = std::getenv("XDG_CACHE_HOME"); v && *v)
        return std::filesystem::u8path(v) / "OpenPoseidon" / "far-tree-cache";
    if (const char* v = std::getenv("HOME"); v && *v)
        return std::filesystem::u8path(v) / ".cache" / "OpenPoseidon" / "far-tree-cache";
#endif
    return {};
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

std::filesystem::path PathOf(const std::filesystem::path& root, uint64_t key)
{
    char name[40];
    std::snprintf(name, sizeof(name), "%016llx.fvb", static_cast<unsigned long long>(key));
    return root / name;
}

bool Load(const std::filesystem::path& root, uint64_t key, Brick& out)
{
    if (root.empty())
        return false;
    std::ifstream f(PathOf(root, key), std::ios::binary);
    if (!f)
        return false;
    Header h{};
    if (!f.read(reinterpret_cast<char*>(&h), sizeof(h)) || h.magic != Magic || h.version != Version || h.key != key ||
        h.words == 0 || h.words > (1u << 22))
        return false;
    std::vector<uint32_t> texels(h.words);
    if (!f.read(reinterpret_cast<char*>(texels.data()), std::streamsize(h.words) * 4))
        return false;
    char extra;
    if (f.read(&extra, 1)) // trailing bytes: not our file
        return false;
    std::memcpy(out.bounds, h.bounds, sizeof(out.bounds));
    std::memcpy(out.material, h.material, sizeof(out.material));
    out.filled = h.filled;
    out.texels = std::move(texels);
    return true;
}

bool Store(const std::filesystem::path& root, uint64_t key, const Brick& brick)
{
    if (root.empty() || brick.texels.empty())
        return false;
    std::error_code ec;
    std::filesystem::create_directories(root, ec);
    const auto path = PathOf(root, key);
    auto tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
            return false;
        Header h{};
        h.magic = Magic;
        h.version = Version;
        h.key = key;
        h.words = static_cast<uint32_t>(brick.texels.size());
        h.filled = brick.filled;
        std::memcpy(h.bounds, brick.bounds, sizeof(h.bounds));
        std::memcpy(h.material, brick.material, sizeof(h.material));
        f.write(reinterpret_cast<const char*>(&h), sizeof(h));
        f.write(reinterpret_cast<const char*>(brick.texels.data()), std::streamsize(brick.texels.size()) * 4);
        if (!f)
            return false;
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::filesystem::remove(tmp, ec);
        return false;
    }
    return true;
}
} // namespace Poseidon::ForestVoxCache
