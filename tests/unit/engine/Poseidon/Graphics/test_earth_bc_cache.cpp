// SPDX-License-Identifier: GPL-3.0-or-later
// EarthBcCache: the tile pyramid's BC1 slots kept on disk between sessions. The one rule it must never break is that
// it changes no texel: a slot read back from the cache is byte for byte what a fresh EncodeSlot of the same source
// produces, and an entry is used only for the exact source bytes (hash and length) it was encoded from. Also the key:
// provider, encoder settings and z/x/y each name a different entry. And the motion lead's limits (EarthMotionLead).
#include <WgpuRenderer/EarthBcCache.hpp>
#include <WgpuRenderer/EarthMotionLead.hpp>

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <vector>

using namespace Poseidon;

namespace
{
std::filesystem::path FreshDir(const char* name)
{
    const auto dir = std::filesystem::temp_directory_path() /
                     ("op-earth-bc-test-" + std::string(name) + "-" + std::to_string(std::random_device{}()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir);
    return dir;
}
// Imagery-like content: smooth gradients plus noise, so every BC1 block has real endpoints to choose.
std::vector<uint8_t> Tile(int size, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::vector<uint8_t> rgba(size_t(size) * size * 4);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            uint8_t* p = &rgba[(size_t(y) * size + x) * 4];
            p[0] = uint8_t((x * 255 / size + rng() % 40) & 255);
            p[1] = uint8_t((y * 255 / size + rng() % 40) & 255);
            p[2] = uint8_t(((x ^ y) + rng() % 64) & 255);
            p[3] = 255;
        }
    return rgba;
}
bool Same(const EarthBc::Slot& a, const EarthBc::Slot& b)
{
    for (int m = 0; m < EarthBc::Mips; ++m)
        if (a[m] != b[m])
            return false;
    return true;
}
} // namespace

TEST_CASE("a cached BC1 slot is byte-identical to a fresh encode", "[graphics][earth]")
{
    const auto root = FreshDir("identity");
    EarthBc::DiskCache cache(root, "esri|https://example/{z}/{y}/{x}", uint64_t(64) << 20);
    for (const int size : {256, 512})
    {
        const auto tile = Tile(size, uint32_t(size));
        const uint64_t sourceHash = EarthBc::Hash(tile.data(), 1000), sourceLength = 31337;
        EarthBc::Slot fresh;
        EarthBc::EncodeSlot(tile, size, fresh);
        for (int m = 0; m < EarthBc::Mips; ++m)
            REQUIRE(fresh[m].size() == EarthBc::MipBytes(m));

        REQUIRE(cache.Store(15, 17000 + size, 11000, sourceHash, sourceLength, fresh));
        EarthBc::Slot loaded;
        REQUIRE(cache.Load(15, 17000 + size, 11000, sourceHash, sourceLength, loaded));
        CHECK(Same(loaded, fresh));

        // and the same as encoding the same source again, in another "session"
        EarthBc::Slot again;
        EarthBc::EncodeSlot(tile, size, again);
        CHECK(Same(loaded, again));
    }
    // written atomically: no .tmp left beside the entries
    for (const auto& e : std::filesystem::recursive_directory_iterator(root))
        CHECK(e.path().extension() != ".tmp");
    std::filesystem::remove_all(root);
}

TEST_CASE("a BC1 cache entry is used only for the source bytes it was encoded from", "[graphics][earth]")
{
    const auto root = FreshDir("source");
    EarthBc::DiskCache cache(root, "esri|https://example/{z}/{y}/{x}", uint64_t(64) << 20);
    const auto tile = Tile(256, 7);
    EarthBc::Slot fresh, out;
    EarthBc::EncodeSlot(tile, 256, fresh);
    REQUIRE(cache.Store(12, 2100, 1400, 0x1234, 20000, fresh));
    CHECK(cache.Has(12, 2100, 1400));
    CHECK_FALSE(cache.Load(12, 2100, 1400, 0x1235, 20000, out)); // the provider's file changed
    CHECK_FALSE(cache.Load(12, 2100, 1400, 0x1234, 20001, out));
    CHECK_FALSE(cache.Load(12, 2100, 1401, 0x1234, 20000, out)); // another tile
    CHECK_FALSE(cache.Has(12, 2100, 1401));

    SECTION("a damaged entry is a miss, not wrong texels")
    {
        const auto path = cache.PathOf(12, 2100, 1400);
        {
            std::fstream f(path, std::ios::binary | std::ios::in | std::ios::out);
            f.seekp(64 + 100);
            const char flip = 0x55;
            f.write(&flip, 1);
        }
        CHECK_FALSE(cache.Load(12, 2100, 1400, 0x1234, 20000, out));
    }
    SECTION("a truncated entry is a miss")
    {
        std::filesystem::resize_file(cache.PathOf(12, 2100, 1400), 64 + 1000);
        CHECK_FALSE(cache.Load(12, 2100, 1400, 0x1234, 20000, out));
    }
    SECTION("an entry renamed onto another tile's path is a miss")
    {
        std::filesystem::create_directories(cache.PathOf(12, 2101, 1400).parent_path());
        std::filesystem::copy_file(cache.PathOf(12, 2100, 1400), cache.PathOf(12, 2101, 1400));
        CHECK_FALSE(cache.Load(12, 2101, 1400, 0x1234, 20000, out));
    }
    std::filesystem::remove_all(root);
}

TEST_CASE("the BC1 cache key: provider, encoder settings and z/x/y", "[graphics][earth]")
{
    const auto root = FreshDir("key");
    const EarthBc::DiskCache a(root, "esri|https://a/{z}/{y}/{x}", 1 << 30);
    const EarthBc::DiskCache a2(root, "esri|https://a/{z}/{y}/{x}", 1 << 30);
    const EarthBc::DiskCache otherUrl(root, "esri|https://b/{z}/{y}/{x}", 1 << 30);
    const EarthBc::DiskCache otherId(root, "eox|https://a/{z}/{y}/{x}", 1 << 30);
    const EarthBc::DiskCache otherEncoder(root, "esri|https://a/{z}/{y}/{x}", 1 << 30, EarthBc::EncoderTag() + " dither");

    // stable: the same provider and encoder name the same file in every session
    CHECK(a.PathOf(14, 8500, 5800) == a2.PathOf(14, 8500, 5800));
    // each part of the key is a different file
    CHECK(a.PathOf(14, 8500, 5800) != a.PathOf(15, 8500, 5800));
    CHECK(a.PathOf(14, 8500, 5800) != a.PathOf(14, 8501, 5800));
    CHECK(a.PathOf(14, 8500, 5800) != a.PathOf(14, 8500, 5801));
    CHECK(a.PathOf(1, 12, 3) != a.PathOf(1, 1, 23)); // no "x-y" concatenation collisions
    CHECK(a.Directory() != otherUrl.Directory());
    CHECK(a.Directory() != otherId.Directory());
    CHECK(a.Directory() != otherEncoder.Directory());
    CHECK(a.Directory().parent_path() == root);
    CHECK(a.Directory().filename().string().rfind("esri-", 0) == 0);
    // the encoder tag names what changes the encoder's output
    const auto tag = EarthBc::EncoderTag();
    CHECK(tag.find("slot=272") != std::string::npos);
    CHECK(tag.find("mips=3") != std::string::npos);

    // an entry written under one provider is not found under another, even for the same tile and source
    EarthBc::DiskCache writer(root, "esri|https://a/{z}/{y}/{x}", 1 << 30);
    EarthBc::DiskCache reader(root, "eox|https://a/{z}/{y}/{x}", 1 << 30);
    EarthBc::Slot fresh, out;
    EarthBc::EncodeSlot(Tile(256, 3), 256, fresh);
    REQUIRE(writer.Store(10, 500, 300, 99, 999, fresh));
    CHECK_FALSE(reader.Load(10, 500, 300, 99, 999, out));
    std::filesystem::remove_all(root);
}

TEST_CASE("the BC1 cache keeps under its cap, least recently used out first", "[graphics][earth]")
{
    const auto root = FreshDir("trim");
    const uint64_t entry = 64 + EarthBc::MipBytes(0) + EarthBc::MipBytes(1) + EarthBc::MipBytes(2);
    EarthBc::DiskCache cache(root, "esri|u", entry * 4); // room for four
    EarthBc::Slot fresh, out;
    EarthBc::EncodeSlot(Tile(256, 1), 256, fresh);
    const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(1);
    for (int i = 0; i < 6; ++i)
    {
        REQUIRE(cache.Store(10, i, 0, 1, 1, fresh));
        std::filesystem::last_write_time(cache.PathOf(10, i, 0), old + std::chrono::minutes(i));
    }
    // tile 0 is the oldest written, but used just now (a Load touches it)
    REQUIRE(cache.Load(10, 0, 0, 1, 1, out));
    CHECK(cache.Trim() > 0);
    CHECK(cache.Has(10, 0, 0));
    CHECK_FALSE(cache.Has(10, 1, 0));
    CHECK_FALSE(cache.Has(10, 2, 0));
    CHECK(cache.Has(10, 5, 0));
    uint64_t total = 0;
    for (const auto& e : std::filesystem::recursive_directory_iterator(root))
        if (e.is_regular_file())
            total += e.file_size();
    CHECK(total <= entry * 4);
    std::filesystem::remove_all(root);
}

TEST_CASE("the motion lead: 0.5 s ahead, none under 60 m, at most 15 km", "[graphics][earth]")
{
    double out[2];
    const double slow[2] = {100.0, 0.0}; // 50 m in 0.5 s: counts as still
    CHECK_FALSE(EarthMotionLead::LeadFor(slow, EarthMotionLead::LeadSeconds, out));
    CHECK(out[0] == 0.0);
    const double jet[2] = {0.0, -300.0};
    REQUIRE(EarthMotionLead::LeadFor(jet, EarthMotionLead::LeadSeconds, out));
    CHECK(std::abs(out[1] + 150.0) < 1e-9);
    const double rocket[2] = {30000.0, 40000.0}; // 25 km in 0.5 s
    REQUIRE(EarthMotionLead::LeadFor(rocket, EarthMotionLead::LeadSeconds, out));
    CHECK(std::abs(std::hypot(out[0], out[1]) - EarthMotionLead::MaxLead) < 1e-6);
    CHECK(std::abs(out[0] / out[1] - 0.75) < 1e-9); // the direction is kept

    // a camera stepped 75 m every 250 ms (a harness route) reads as ~300 m/s once smoothed
    EarthMotionLead lead;
    auto t = std::chrono::steady_clock::now();
    double x = 0, mean = 0;
    for (int frame = 0; frame < 600; ++frame)
    {
        t += std::chrono::microseconds(16667);
        if (frame % 15 == 0)
            x += 75.0;
        lead.Update(x, 0.0, t, 1);
        if (frame >= 540)
            mean += lead.velocity[0] / 60.0; // over the last second: the steps leave a ripple of ~+-70 m/s
    }
    CHECK(std::abs(mean - 300.0) < 15.0);
    CHECK(lead.active);
    // a new origin: the jump is not a velocity
    lead.Update(x + 50000.0, 0.0, t + std::chrono::milliseconds(16), 2);
    CHECK(lead.velocity[0] == 0.0);
    CHECK_FALSE(lead.active);
}
