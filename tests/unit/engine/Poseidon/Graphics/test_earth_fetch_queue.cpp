// SPDX-License-Identifier: GPL-3.0-or-later
// EarthImageryTiles' download queue (Want): the tile pyramid's downloads outlive plans. The defect it replaces
// (2026-11-20, fast flight over Lisbon): FetchTiles started a pool per plan and joined it, so a plan superseded
// every few metres began about one tile before its pool was torn down; 12,736 planned tiles never began in one run.
// Here a local file:// provider stands in for the tile server: every wanted tile arrives, a new list keeps what
// is still wanted, a tile that left the list unbegun is counted as abandoned, and stopping is prompt.
#include <WgpuRenderer/EarthImageryTiles.hpp>

#include <catch2/catch_test_macros.hpp>
#include <stb_image_write.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace Poseidon;

namespace
{
std::filesystem::path FreshDir(const char* name)
{
    const auto dir = std::filesystem::temp_directory_path() /
                     ("op-earth-queue-test-" + std::string(name) + "-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}
// A 256 x 256 PNG tile (z, x, y) under src/z/x-y.png; distinct content, never the flat grey placeholder.
void WriteTile(const std::filesystem::path& src, int z, int x, int y)
{
    std::vector<uint8_t> rgba(256 * 256 * 4);
    for (int j = 0; j < 256; ++j)
        for (int i = 0; i < 256; ++i)
        {
            uint8_t* p = &rgba[(size_t(j) * 256 + i) * 4];
            p[0] = uint8_t(i + x * 7);
            p[1] = uint8_t(j + y * 11);
            p[2] = uint8_t(40 + z * 9);
            p[3] = 255;
        }
    std::filesystem::create_directories(src / std::to_string(z));
    const auto path = (src / std::to_string(z) / (std::to_string(x) + "-" + std::to_string(y) + ".png")).string();
    REQUIRE(stbi_write_png(path.c_str(), 256, 256, 4, rgba.data(), 256 * 4) != 0);
}
std::string FileUrl(const std::filesystem::path& src)
{
    std::string s = src.generic_string();
    return "file:///" + (s.size() && s[0] == '/' ? s.substr(1) : s) + "/{z}/{x}-{y}.png";
}
template <class F> bool WaitFor(F done, int ms = 10000)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (!done())
    {
        if (std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}
struct NoFallback
{
    // a missing local tile must not send the test to the EOX fallback on the network
    NoFallback()
    {
#ifdef _WIN32
        _putenv_s("POSEIDON_EARTH_IMAGERY_FALLBACK", "0");
#else
        setenv("POSEIDON_EARTH_IMAGERY_FALLBACK", "0", 1);
#endif
    }
};
} // namespace

TEST_CASE("the fetch queue downloads every wanted tile across list changes", "[graphics][earth]")
{
    const NoFallback noFallback;
    const auto root = FreshDir("all");
    const auto src = root / "src";
    std::vector<std::tuple<int, int, int>> first, second;
    for (int x = 0; x < 6; ++x)
        for (int y = 0; y < 4; ++y)
        {
            WriteTile(src, 12, 2000 + x, 1400 + y);
            (x < 3 ? first : second).push_back({12, 2000 + x, 1400 + y});
        }
    EarthProviders::Source source;
    source.id = "queue-test";
    source.url = FileUrl(src);
    EarthImageryTiles tiles(root / "cache", source, "queue test");

    std::atomic<int> calls{0};
    tiles.Want(first, [&] { ++calls; });
    // a second list that keeps half of the first and adds new ground: the first's other half may be dropped, but
    // every tile of the second arrives
    std::vector<std::tuple<int, int, int>> both(first.begin() + 6, first.end());
    both.insert(both.end(), second.begin(), second.end());
    tiles.Want(both, [&] { ++calls; });
    auto remaining = both;
    CHECK(WaitFor([&] {
        for (auto it = remaining.begin(); it != remaining.end();)
        {
            std::vector<uint8_t> rgba;
            int size = 0;
            const auto [z, x, y] = *it;
            if (tiles.TakeTile(z, x, y, rgba, size))
            {
                CHECK(size == 256);
                it = remaining.erase(it);
            }
            else
                ++it;
        }
        return remaining.empty();
    }));
    CHECK(calls.load() >= int(both.size()));
    const auto q = tiles.Queue();
    CHECK(q.wanted == both.size());
    CHECK(q.started >= both.size());
    // what left the list unbegun is counted once, and never more than the tiles that left it
    CHECK(q.abandoned <= 6);
    CHECK(tiles.Snapshot().unstarted == q.abandoned);
    tiles.StopQueue();
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}

TEST_CASE("a missing tile is retried, not spun on, and stopping is prompt", "[graphics][earth]")
{
    const NoFallback noFallback;
    const auto root = FreshDir("missing");
    const auto src = root / "src";
    WriteTile(src, 10, 500, 300);
    EarthProviders::Source source;
    source.id = "queue-test";
    source.url = FileUrl(src);
    EarthImageryTiles tiles(root / "cache", source, "queue test");
    std::atomic<int> calls{0};
    tiles.Want({{10, 500, 300}, {10, 501, 300}}, [&] { ++calls; });
    CHECK(WaitFor([&] {
        std::vector<uint8_t> rgba;
        int size = 0;
        return tiles.TakeTile(10, 500, 300, rgba, size);
    }));
    // the missing one fails each attempt; its 2 s back-off keeps the pool from hammering it
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    const size_t started = tiles.Queue().started;
    CHECK(started <= 4);
    const auto t0 = std::chrono::steady_clock::now();
    tiles.StopQueue();
    CHECK(std::chrono::steady_clock::now() - t0 < std::chrono::seconds(5));
    // after a stop a new list is ignored
    tiles.Want({{10, 500, 300}}, {});
    CHECK(tiles.Queue().wanted == 0);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
}
