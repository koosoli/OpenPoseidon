#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <Poseidon/Graphics/Rendering/Colors.hpp>
#include <Poseidon/Graphics/Rendering/ColorsFloat.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Material.hpp>
#include <Poseidon/Graphics/Rendering/Lighting/Lights.hpp>
#include <Poseidon/Input/KeyLights.hpp>

TEST_CASE("ColorP: construct from RGB floats", "[Rendering][Colors]")
{
    ColorP c(0.5f, 0.25f, 0.75f);
    REQUIRE(c.R() == Catch::Approx(0.5f));
    REQUIRE(c.G() == Catch::Approx(0.25f));
    REQUIRE(c.B() == Catch::Approx(0.75f));
    REQUIRE(c.A() == Catch::Approx(1.0f));
}

TEST_CASE("ColorP: construct from RGBA floats", "[Rendering][Colors]")
{
    ColorP c(1.0f, 0.0f, 0.0f, 0.5f);
    REQUIRE(c.R() == Catch::Approx(1.0f));
    REQUIRE(c.A() == Catch::Approx(0.5f));
}

TEST_CASE("ColorP: R8/G8/B8 return 0-255 range", "[Rendering][Colors]")
{
    ColorP c(1.0f, 0.0f, 0.5f);
    REQUIRE(c.R8() == 255);
    REQUIRE(c.G8() == 0);
    // 0.5 * 255 = 127.5 -> toInt rounds to nearest-even -> 128.  Regression
    // guard: Poseidon::toInt(int) once hid the global toInt(float) here,
    // making this truncate to 127 (see Core/Types.hpp `using ::toInt`).
    REQUIRE(c.B8() == 128);
}

TEST_CASE("ColorP: multiplication by scalar", "[Rendering][Colors]")
{
    ColorP c(1.0f, 0.5f, 0.25f);
    ColorP r = c * 0.5f;
    REQUIRE(r.R() == Catch::Approx(0.5f));
    REQUIRE(r.G() == Catch::Approx(0.25f));
    REQUIRE(r.B() == Catch::Approx(0.125f));
}

TEST_CASE("material.hpp compiles", "[Rendering][Material]")
{
    REQUIRE(true);
}

TEST_CASE("lights.hpp compiles", "[Rendering][Lights]")
{
    REQUIRE(true);
}

TEST_CASE("KeyLights.hpp compiles", "[Rendering][Lights]")
{
    REQUIRE(true);
}

// RFG-CRASH (2026-11-17): FindShapeSections::Perform asks the global material bank for every
// loaded shape, and shapes are converted on the asset task pool (native Enfusion load, object
// streaming). Before the bank had a lock, concurrent first lookups inserted into its memo map at
// once; on the native Reforger load that wedged world.load for good. Many threads, each with its
// own textures, all hitting the bank at the same time: every lookup must answer (no CfgTextureToMaterial
// here, so null) and the bank must survive it.
#include <Poseidon/Graphics/Dummy/TextureDummy.hpp>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

TEST_CASE("TexMaterialBank lookups are safe from many threads at once", "[Rendering][Material][threads]")
{
    constexpr int kThreads = 8;
    constexpr int kPerThread = 1500;
    std::vector<std::vector<Poseidon::Ref<Poseidon::Texture>>> textures(kThreads);
    for (int t = 0; t < kThreads; ++t)
        for (int i = 0; i < kPerThread; ++i)
        {
            Poseidon::Ref<Poseidon::Texture> tex = new Poseidon::TextureDummy;
            // half the names are shared between threads (the same texture reached by two shapes)
            const std::string name = (i % 2 ? "shared_" + std::to_string(i) : "t" + std::to_string(t) + "_" +
                                      std::to_string(i)) + ".paa";
            tex->SetName(name.c_str());
            textures[t].push_back(tex);
        }
    std::atomic<int> answered{0};
    std::atomic<int> nonNull{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t)
        workers.emplace_back(
            [&, t]
            {
                while (!go.load())
                    std::this_thread::yield();
                for (const auto& tex : textures[t])
                {
                    if (Poseidon::GTexMaterialBank.TextureToRvMaterial(tex.GetRef()) != nullptr)
                        nonNull.fetch_add(1);
                    if (Poseidon::GTexMaterialBank.TextureToMaterial(tex.GetRef()) != nullptr)
                        nonNull.fetch_add(1);
                    answered.fetch_add(1);
                }
            });
    go.store(true);
    for (auto& w : workers)
        w.join();
    REQUIRE(answered.load() == kThreads * kPerThread);
    REQUIRE(nonNull.load() == 0);
    // a second pass reads the memo the first one wrote
    for (const auto& tex : textures[0])
        REQUIRE(Poseidon::GTexMaterialBank.TextureToRvMaterial(tex.GetRef()) == nullptr);
    Poseidon::GTexMaterialBank.Clear();
}
