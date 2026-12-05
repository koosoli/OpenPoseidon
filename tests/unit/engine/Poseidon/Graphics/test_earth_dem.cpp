// SPDX-License-Identifier: GPL-3.0-or-later
// EARTH-DEM: the pure parts of the GLO-30 / ETOPO 2022 elevation provider (EarthDemFormat). The compact block format
// (SmartImposter's .dem: half metres, gradient predictor, deflate) must give back exactly what went in; the COG reader
// must find every image's block index in a header prefix, ask for more when the prefix is short, and undo the
// floating-point predictor bit for bit; the GLO-30 column bands and the Catmull-Rom kernel are the grid geometry.
#include <Poseidon/World/Terrain/EarthClimateWind.hpp>
#include <WgpuRenderer/EarthDemFormat.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <zlib.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <random>
#include <vector>

using namespace Poseidon;
using namespace Poseidon::EarthDemFormat;

namespace
{
// Alpine-like half-metre heights: a ridge, a slope, noise, and the extremes.
std::vector<int16_t> Terrain(int w, int h, uint32_t seed)
{
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> noise(-6, 6);
    std::vector<int16_t> q(size_t(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            q[size_t(y) * w + x] = int16_t(2 * (1500 + 900 * std::sin(x * 0.01) * std::cos(y * 0.013) + 3 * x - 2 * y) + noise(rng));
    q[0] = 32767;
    q[1] = -32767;
    q[2] = NoData;
    return q;
}

// The TIFF floating-point predictor's encoder (the inverse of what the decoder undoes): each value's bytes into
// four planes, most significant first, then byte differences along the row.
std::vector<uint8_t> PredictRow(const float* values, int w)
{
    std::vector<uint8_t> line(size_t(w) * 4);
    for (int i = 0; i < w; ++i)
    {
        uint32_t bits;
        std::memcpy(&bits, &values[i], 4);
        for (int b = 0; b < 4; ++b)
            line[size_t(b) * w + i] = uint8_t(bits >> (24 - 8 * b));
    }
    for (size_t k = line.size() - 1; k > 0; --k)
        line[k] = uint8_t(line[k] - line[k - 1]);
    return line;
}

std::vector<uint8_t> Deflate(const std::vector<uint8_t>& raw)
{
    uLongf size = compressBound(uLong(raw.size()));
    std::vector<uint8_t> out(size);
    REQUIRE(compress2(out.data(), &size, raw.data(), uLong(raw.size()), 6) == Z_OK);
    out.resize(size);
    return out;
}

// A minimal classic TIFF of two images (full and one overview), each one 16 x 16 tile per 16 x 16 pixels, with the
// GeoTIFF tags the provider reads. Block data is not included: the reader only needs the headers.
std::vector<uint8_t> MiniTiff(int width, int height, int overviewWidth, int overviewHeight)
{
    std::vector<uint8_t> b(8, 0);
    b[0] = b[1] = 'I';
    b[2] = 42;
    const auto u16 = [&](uint32_t v) { b.push_back(uint8_t(v)); b.push_back(uint8_t(v >> 8)); };
    const auto u32 = [&](uint32_t v) { for (int k = 0; k < 4; ++k) b.push_back(uint8_t(v >> (8 * k))); };
    const auto put32 = [&](size_t at, uint32_t v) { for (int k = 0; k < 4; ++k) b[at + k] = uint8_t(v >> (8 * k)); };
    const auto f64 = [&](double d) { uint8_t t[8]; std::memcpy(t, &d, 8); b.insert(b.end(), t, t + 8); };
    // out-of-line values first
    const uint32_t scaleAt = uint32_t(b.size());
    f64(1.0 / 3600);
    f64(1.0 / 3600);
    f64(0);
    const uint32_t tieAt = uint32_t(b.size());
    for (double d : {0.0, 0.0, 0.0, 8.0, 47.0, 0.0})
        f64(d);
    const uint32_t keysAt = uint32_t(b.size());
    for (uint32_t v : {1u, 1u, 0u, 2u, 1024u, 0u, 1u, 2u, 1025u, 0u, 1u, 2u})
        u16(v);
    const auto image = [&](int w, int h, bool first) -> size_t
    {
        const int across = (w + 15) / 16, down = (h + 15) / 16, n = across * down;
        const uint32_t offsetsAt = uint32_t(b.size());
        for (int k = 0; k < n; ++k)
            u32(100000 + 1000 * k);
        const uint32_t sizesAt = uint32_t(b.size());
        for (int k = 0; k < n; ++k)
            u32(500 + k);
        const size_t ifd = b.size();
        struct Tag { uint16_t tag, type; uint32_t count, value; };
        std::vector<Tag> tags = {{256, 3, 1, uint32_t(w)}, {257, 3, 1, uint32_t(h)}, {258, 3, 1, 32}, {259, 3, 1, 8},
                                 {317, 3, 1, 3}, {322, 3, 1, 16}, {323, 3, 1, 16},
                                 {324, 4, uint32_t(n), n == 1 ? 100000u : offsetsAt},
                                 {325, 4, uint32_t(n), n == 1 ? 500u : sizesAt}, {339, 3, 1, 3}};
        if (first)
        {
            tags.push_back({33550, 12, 3, scaleAt});
            tags.push_back({33922, 12, 6, tieAt});
            tags.push_back({34735, 3, 12, keysAt});
        }
        std::sort(tags.begin(), tags.end(), [](const Tag& a, const Tag& c) { return a.tag < c.tag; });
        u16(uint32_t(tags.size()));
        for (const auto& t : tags)
        {
            u16(t.tag);
            u16(t.type);
            u32(t.count);
            if (t.type == 3 && t.count == 1)
            {
                u16(t.value);
                u16(0);
            }
            else
                u32(t.value);
        }
        const size_t next = b.size();
        u32(0);
        return ifd | (next << 32);
    };
    const size_t a = image(width, height, true);
    put32(4, uint32_t(a & 0xffffffffu));
    const size_t c = image(overviewWidth, overviewHeight, false);
    put32(a >> 32, uint32_t(c & 0xffffffffu));
    return b;
}
} // namespace

TEST_CASE("EarthDem compact blocks round-trip exactly", "[graphics][earth][dem]")
{
    for (const auto [w, h] : {std::pair{1024, 1024}, std::pair{256, 256}, std::pair{45, 7}})
    {
        const auto q = Terrain(w, h, uint32_t(w * 7 + h));
        const auto packed = Encode(q, w, h, -46, 8);
        REQUIRE(packed.size() > 24);
        REQUIRE(std::memcmp(packed.data(), "SIDEM2\0\0", 8) == 0);
        if (w >= 256)
            CHECK(packed.size() < q.size() * 2 / 2); // the predictor makes smooth ground deflate well
        std::vector<int16_t> back;
        int bw = 0, bh = 0;
        REQUIRE(Decode(packed.data(), packed.size(), back, bw, bh));
        CHECK(bw == w);
        CHECK(bh == h);
        CHECK(back == q);
        // a damaged block is refused, not misread
        auto broken = packed;
        broken.resize(broken.size() / 2);
        CHECK_FALSE(Decode(broken.data(), broken.size(), back, bw, bh));
        broken = packed;
        broken[3] = 'X';
        CHECK_FALSE(Decode(broken.data(), broken.size(), back, bw, bh));
    }
}

TEST_CASE("EarthDem half metres round and clamp", "[graphics][earth][dem]")
{
    CHECK(ToHalfMetres(0.0f) == 0);
    CHECK(ToHalfMetres(0.24f) == 0);
    CHECK(ToHalfMetres(0.26f) == 1);
    CHECK(ToHalfMetres(-10935.3f) == -21871);
    CHECK(ToHalfMetres(8848.86f) == 17698);
    CHECK(ToHalfMetres(1e9f) == 32767);
    CHECK(ToHalfMetres(-1e9f) == -32767);
    CHECK(ToHalfMetres(std::nanf("")) == NoData);
    CHECK(FromHalfMetres(17698) == Catch::Approx(8849.0f));
}

TEST_CASE("EarthDem undoes the floating-point predictor bit for bit", "[graphics][earth][dem]")
{
    constexpr int W = 64, H = 32;
    std::mt19937 rng(7);
    std::uniform_real_distribution<float> u(-11000.0f, 8800.0f);
    std::vector<float> values(size_t(W) * H);
    for (auto& v : values)
        v = u(rng);
    values[5] = 0.0f;
    values[6] = -0.0f;
    std::vector<uint8_t> raw;
    for (int y = 0; y < H; ++y)
    {
        const auto line = PredictRow(&values[size_t(y) * W], W);
        raw.insert(raw.end(), line.begin(), line.end());
    }
    const auto packed = Deflate(raw);
    std::vector<float> out;
    REQUIRE(DecodeFloatBlock(packed.data(), packed.size(), W, H, 3, out));
    REQUIRE(out.size() == values.size());
    CHECK(std::memcmp(out.data(), values.data(), values.size() * 4) == 0);
    // predictor 1: the raw little-endian floats
    std::vector<uint8_t> plain(values.size() * 4);
    std::memcpy(plain.data(), values.data(), plain.size());
    const auto packedPlain = Deflate(plain);
    REQUIRE(DecodeFloatBlock(packedPlain.data(), packedPlain.size(), W, H, 1, out));
    CHECK(std::memcmp(out.data(), values.data(), values.size() * 4) == 0);
    // garbage is refused
    std::vector<uint8_t> junk(100, 0x5a);
    CHECK_FALSE(DecodeFloatBlock(junk.data(), junk.size(), W, H, 3, out));
}

TEST_CASE("EarthDem reads every image of a COG header and asks for more when it is cut", "[graphics][earth][dem]")
{
    const auto b = MiniTiff(36, 36, 18, 18);
    Tiff tiff;
    REQUIRE(ParseTiff(b.data(), b.size(), tiff) == Parse::Ok);
    REQUIRE(tiff.images.size() == 2);
    CHECK(tiff.images[0].width == 36);
    CHECK(tiff.images[0].Across() == 3);
    CHECK(tiff.images[0].offsets.size() == 9);
    CHECK(tiff.images[0].offsets[4] == 104000);
    CHECK(tiff.images[0].sizes[8] == 508);
    CHECK(tiff.images[0].predictor == 3);
    CHECK(tiff.images[1].width == 18);
    CHECK(tiff.images[1].offsets.size() == 4);
    CHECK(tiff.scaleX == Catch::Approx(1.0 / 3600));
    CHECK(tiff.west == Catch::Approx(8.0));
    CHECK(tiff.north == Catch::Approx(47.0));
    CHECK(tiff.rasterType == 2); // PixelIsPoint, as GLO-30
    // every prefix shorter than the headers asks for more, never misreads
    for (size_t n = 0; n < b.size(); n += 7)
        CHECK(ParseTiff(b.data(), n, tiff) == Parse::NeedMore);
    std::vector<uint8_t> big = b;
    big[0] = 'M';
    CHECK(ParseTiff(big.data(), big.size(), tiff) == Parse::Bad);
}

TEST_CASE("EarthDem GLO-30 columns per latitude band", "[graphics][earth][dem]")
{
    CHECK(Glo30Columns(46) == 3600);
    CHECK(Glo30Columns(-50) == 3600); // S50's tile spans -50..-49
    CHECK(Glo30Columns(49) == 3600);
    CHECK(Glo30Columns(50) == 2400);
    CHECK(Glo30Columns(-51) == 2400);
    CHECK(Glo30Columns(64) == 1800);
    CHECK(Glo30Columns(78) == 1200);
    CHECK(Glo30Columns(84) == 720);
    CHECK(Glo30Columns(85) == 360);
    // every band's overviews divide exactly (the sampler's 2", 4", 8" grids)
    for (int lat = -90; lat < 90; ++lat)
        CHECK(Glo30Columns(lat) % 8 == 0);
}

TEST_CASE("EarthDem Catmull-Rom meets the posts and keeps a slope straight", "[graphics][earth][dem]")
{
    CHECK(CatmullRom(1, 2, 7, 3, 0.0f) == Catch::Approx(2.0f));
    CHECK(CatmullRom(1, 2, 7, 3, 1.0f) == Catch::Approx(7.0f));
    for (float t = 0; t <= 1.0f; t += 0.125f)
        CHECK(CatmullRom(10, 20, 30, 40, t) == Catch::Approx(20.0f + 10.0f * t));
    CHECK(CatmullRom(0, 0, 0, 0, 0.37f) == 0.0f); // the sea's 0 m stays exactly 0 (the fill test relies on it)
}

TEST_CASE("EarthClimateWind blows the way the planet's wind bands do", "[graphics][earth][wind]")
{
    // the noise turns a band's bearing at most 35 degrees either way and scales its speed by 0.55..1.45
    for (double lon = -180; lon < 180; lon += 7.5)
    {
        const auto trades = EarthClimateWind::At(15.0, lon); // NE trades: from ~60
        CHECK(trades.fromDegrees > 20.0f);
        CHECK(trades.fromDegrees < 100.0f);
        const auto southTrades = EarthClimateWind::At(-15.0, lon); // SE trades: from ~120
        CHECK(southTrades.fromDegrees > 80.0f);
        CHECK(southTrades.fromDegrees < 160.0f);
        const auto westerlies = EarthClimateWind::At(50.0, lon); // W-SW: from ~250
        CHECK(westerlies.fromDegrees > 210.0f);
        CHECK(westerlies.fromDegrees < 290.0f);
        for (const double lat : {-80.0, -45.0, 0.0, 30.0, 70.0})
        {
            const auto w = EarthClimateWind::At(lat, lon);
            CHECK(w.speed >= 1.0f);
            CHECK(w.speed <= 20.0f);
            CHECK(w.fromDegrees >= 0.0f);
            CHECK(w.fromDegrees < 360.0f);
        }
    }
    // the Roaring Forties are windier than the North Atlantic on average, and both than the doldrums
    double south = 0, north = 0, calm = 0;
    for (double lon = -180; lon < 180; lon += 5)
    {
        south += EarthClimateWind::At(-50.0, lon).speed;
        north += EarthClimateWind::At(50.0, lon).speed;
        calm += EarthClimateWind::At(0.0, lon).speed;
    }
    CHECK(south > north);
    CHECK(north > calm);
    // stable: the same place gives the same wind
    CHECK(EarthClimateWind::At(54.18, 7.88).speed == EarthClimateWind::At(54.18, 7.88).speed);
}
