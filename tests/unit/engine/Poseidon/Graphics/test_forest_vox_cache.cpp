// SPDX-License-Identifier: GPL-3.0-or-later
// ForestVoxCache: the far forest baked bricks kept on disk. It must never change a voxel: a brick read back is
// byte for byte what was stored, and a key, version, truncation or trailing-byte mismatch is a miss.
#include <WgpuRenderer/ForestVoxCache.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>

using namespace Poseidon;

namespace
{
std::filesystem::path FreshDir()
{
    const auto dir = std::filesystem::temp_directory_path() / ("op-vox-cache-test-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}
ForestVoxCache::Brick MakeBrick(uint32_t seed, size_t words)
{
    std::mt19937 rng(seed);
    ForestVoxCache::Brick b;
    for (float& v : b.bounds)
        v = float(rng() % 1000) / 10.0f;
    for (float& v : b.material)
        v = float(rng() % 100) / 50.0f;
    b.filled = rng() % 100000;
    b.texels.resize(words);
    for (uint32_t& t : b.texels)
        t = rng();
    return b;
}
} // namespace

TEST_CASE("forest vox cache: a stored brick reads back byte for byte", "[forestvox][graphics]")
{
    const auto dir = FreshDir();
    const auto brick = MakeBrick(7, 64 * 32 * 64 + 64 * 32 * 64 / 4);
    REQUIRE(ForestVoxCache::Store(dir, 0x1234, brick));
    ForestVoxCache::Brick back;
    REQUIRE(ForestVoxCache::Load(dir, 0x1234, back));
    CHECK(back.texels == brick.texels);
    CHECK(back.filled == brick.filled);
    for (int i = 0; i < 6; ++i)
    {
        CHECK(back.bounds[i] == brick.bounds[i]);
        CHECK(back.material[i] == brick.material[i]);
    }
    std::filesystem::remove_all(dir);
}

TEST_CASE("forest vox cache: a different key, a truncated file and a stray byte are misses", "[forestvox][graphics]")
{
    const auto dir = FreshDir();
    const auto brick = MakeBrick(9, 4096);
    REQUIRE(ForestVoxCache::Store(dir, 42, brick));
    ForestVoxCache::Brick back;
    CHECK_FALSE(ForestVoxCache::Load(dir, 43, back));
    // a file under key 43 holding key 42 bytes is foreign
    std::filesystem::copy_file(ForestVoxCache::PathOf(dir, 42), ForestVoxCache::PathOf(dir, 43));
    CHECK_FALSE(ForestVoxCache::Load(dir, 43, back));
    // truncated
    const auto p = ForestVoxCache::PathOf(dir, 42);
    std::filesystem::resize_file(p, std::filesystem::file_size(p) - 8);
    CHECK_FALSE(ForestVoxCache::Load(dir, 42, back));
    // stray trailing byte
    REQUIRE(ForestVoxCache::Store(dir, 44, brick));
    {
        std::ofstream f(ForestVoxCache::PathOf(dir, 44), std::ios::binary | std::ios::app);
        f.put('x');
    }
    CHECK_FALSE(ForestVoxCache::Load(dir, 44, back));
    // an empty root is a miss, not a crash
    CHECK_FALSE(ForestVoxCache::Load({}, 1, back));
    std::filesystem::remove_all(dir);
}

TEST_CASE("forest vox cache: the hash tells inputs apart", "[forestvox][graphics]")
{
    const float a[3] = {1, 2, 3}, b[3] = {1, 2, 3.0001f};
    CHECK(ForestVoxCache::Hash(a, sizeof(a)) == ForestVoxCache::Hash(a, sizeof(a)));
    CHECK(ForestVoxCache::Hash(a, sizeof(a)) != ForestVoxCache::Hash(b, sizeof(b)));
}
