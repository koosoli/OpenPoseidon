// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Foundation/Platform/AppConfig.hpp>
#include <Poseidon/Game/Compat/ArmaGame.hpp>
#include <Poseidon/Game/Compat/ArmaPathCanon.hpp>

#include <string>
#include <thread>
#include <vector>

// MENU-SWITCH-PATHS (P2-1): the pure path logic that will make Arma 1 and Arma 2 archive paths
// unique when both games are loaded. Nothing in the engine calls it yet. Test data: the 19 archive
// prefixes Arma 1 and Arma 2 both declare (audit 2026-11-29, docs/handover/MENU-SWITCH-PATHS.md).
using namespace Poseidon::Compat;

namespace
{
const char* const kSharedPrefixes[] = {
    "ca",           "ca\\a10",       "ca\\air",        "ca\\air3",     "ca\\animals",
    "ca\\anims",    "ca\\buildings", "ca\\characters", "ca\\language", "ca\\misc",
    "ca\\missions", "ca\\sounds",    "ca\\tracked",    "ca\\ui",       "ca\\uifonts",
    "ca\\water",    "ca\\weapons",   "ca\\wheeled",    "ca\\wheeled3",
};

ArmaPrefixDirectory MakeDirectory()
{
    ArmaPrefixDirectory dir;
    for (const char* p : kSharedPrefixes)
    {
        dir.Add(ArmaGame::Arma1, p);
        dir.Add(ArmaGame::Arma2, p);
    }
    dir.Add(ArmaGame::Arma1, "dbe1");
    dir.Add(ArmaGame::Arma1, "warfare");
    dir.Add(ArmaGame::Arma2, "corepatch_a2");
    dir.Add(ArmaGame::Arma3, "a3\\weapons_f");
    dir.Add(ArmaGame::Arma3, "a3\\map_stratis\\data");
    dir.Add(ArmaGame::Arma3, "a3\\map_stratis\\data\\layers");
    dir.Add(ArmaGame::Cwa, "data3d");
    return dir;
}
} // namespace

TEST_CASE("menu switch: ArmaGame helpers", "[menuswitch][paths]")
{
    STATIC_REQUIRE(static_cast<int>(ArmaGame::Cwa) == 0);
    STATIC_REQUIRE(static_cast<int>(ArmaGame::Arma3) == 3);
    CHECK(ArmaGameRootPrefix(ArmaGame::Arma1) == "arma1");
    CHECK(ArmaGameRootPrefix(ArmaGame::Arma2) == "arma2");
    CHECK(ArmaGameRootPrefix(ArmaGame::Arma3).empty());
    CHECK(ArmaGameRootPrefix(ArmaGame::Cwa).empty());
    CHECK(ArmaGameName(ArmaGame::Arma2) == "Arma 2");
    CHECK(ArmaGameFromGeneration(0) == ArmaGame::Cwa);
    CHECK(ArmaGameFromGeneration(2) == ArmaGame::Arma2);
    CHECK(ArmaGameFromGeneration(7) == ArmaGame::Cwa);
}

TEST_CASE("menu switch: prefix directory knows the 19 shared prefixes", "[menuswitch][paths]")
{
    const ArmaPrefixDirectory dir = MakeDirectory();
    const std::vector<std::string> shared = dir.SharedPrefixes(ArmaGame::Arma1, ArmaGame::Arma2);
    CHECK(shared.size() == 19);
    CHECK(dir.SharedPrefixes(ArmaGame::Arma1, ArmaGame::Arma3).empty());
    CHECK(dir.SharedPrefixes(ArmaGame::Cwa, ArmaGame::Arma2).empty());

    // Longest prefix wins, like AutoBank.
    CHECK(dir.Match(ArmaGame::Arma1, "ca\\a10\\a10.p3d") == "ca\\a10\\");
    CHECK(dir.Match(ArmaGame::Arma1, "ca\\config.bin") == "ca\\");
    CHECK(dir.Match(ArmaGame::Arma3, "a3\\map_stratis\\data\\layers\\00_00\\m_000_000_lca.paa") ==
          "a3\\map_stratis\\data\\layers\\");
    // A prefix only matches whole components.
    CHECK(dir.Match(ArmaGame::Arma1, "ca\\a10x\\foo.p3d") == "ca\\");
    CHECK(dir.Match(ArmaGame::Arma1, "cax\\foo.p3d").empty());

    CHECK(dir.GamesFor("ca\\weapons\\m16\\m16.p3d") == ((1u << 1) | (1u << 2)));
    CHECK(dir.GamesFor("a3\\weapons_f\\data\\x.paa") == (1u << 3));
    CHECK(dir.GamesFor("data3d\\tank.paa") == (1u << 0));
    CHECK(dir.GamesFor("dbe1\\x.p3d") == (1u << 1));

    // Duplicates and trailing separators collapse.
    ArmaPrefixDirectory dup;
    dup.Add(ArmaGame::Arma1, "CA\\A10\\");
    dup.Add(ArmaGame::Arma1, "/ca/a10");
    dup.Add(ArmaGame::Arma1, "");
    CHECK(dup.Count(ArmaGame::Arma1) == 1);
}

TEST_CASE("menu switch: CanonicalArmaPath roots shared paths per game", "[menuswitch][paths]")
{
    const ArmaPrefixDirectory dir = MakeDirectory();

    SECTION("same path, two games, two files")
    {
        CHECK(CanonicalArmaPath("ca\\a10\\a10.p3d", ArmaGame::Arma1, dir) == "arma1\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("ca\\a10\\a10.p3d", ArmaGame::Arma2, dir) == "arma2\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("ca\\weapons\\m16\\m16.p3d", ArmaGame::Arma1, dir) ==
              "arma1\\ca\\weapons\\m16\\m16.p3d");
        CHECK(CanonicalArmaPath("ca\\weapons\\m16\\m16.p3d", ArmaGame::Arma2, dir) ==
              "arma2\\ca\\weapons\\m16\\m16.p3d");
        CHECK(CanonicalArmaPath("ca\\characters\\data\\soldier_co.paa", ArmaGame::Arma1, dir) ==
              "arma1\\ca\\characters\\data\\soldier_co.paa");
        CHECK(CanonicalArmaPath("ca\\characters\\data\\soldier_co.paa", ArmaGame::Arma2, dir) ==
              "arma2\\ca\\characters\\data\\soldier_co.paa");
    }

    SECTION("every shared prefix is rooted for both games")
    {
        for (const char* p : kSharedPrefixes)
        {
            const std::string path = std::string(p) + "\\file.p3d";
            CHECK(CanonicalArmaPath(path, ArmaGame::Arma1, dir) == "arma1\\" + path);
            CHECK(CanonicalArmaPath(path, ArmaGame::Arma2, dir) == "arma2\\" + path);
        }
    }

    SECTION("leading separator, forward slashes and case like AutoBank")
    {
        CHECK(CanonicalArmaPath("\\ca\\a10\\a10.p3d", ArmaGame::Arma1, dir) == "\\arma1\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("/ca/a10/a10.p3d", ArmaGame::Arma2, dir) == "\\arma2\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("CA\\Weapons\\M16\\M16.p3d", ArmaGame::Arma1, dir) ==
              "arma1\\CA\\Weapons\\M16\\M16.p3d");
    }

    SECTION("CWA, Arma 3, rooted, empty and drive paths stay unchanged")
    {
        CHECK(CanonicalArmaPath("data3d\\tank.paa", ArmaGame::Cwa, dir) == "data3d\\tank.paa");
        CHECK(CanonicalArmaPath("ca\\a10\\a10.p3d", ArmaGame::Cwa, dir) == "ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("a3\\weapons_f\\data\\x.paa", ArmaGame::Arma3, dir) == "a3\\weapons_f\\data\\x.paa");
        CHECK(CanonicalArmaPath("\\a3\\weapons_f\\x.p3d", ArmaGame::Arma3, dir) == "\\a3\\weapons_f\\x.p3d");
        CHECK(CanonicalArmaPath("arma1\\ca\\a10\\a10.p3d", ArmaGame::Arma2, dir) == "arma1\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("\\ARMA2\\ca\\a10\\a10.p3d", ArmaGame::Arma1, dir) == "\\ARMA2\\ca\\a10\\a10.p3d");
        CHECK(CanonicalArmaPath("", ArmaGame::Arma1, dir).empty());
        CHECK(CanonicalArmaPath("C:\\temp\\x.p3d", ArmaGame::Arma1, dir) == "C:\\temp\\x.p3d");
        CHECK(IsGameRootedPath("arma1\\ca\\x"));
        CHECK_FALSE(IsGameRootedPath("arma1x\\ca\\x"));
        CHECK_FALSE(IsGameRootedPath("arma3\\missions\\x")); // Arma 3 has no game root
    }

    SECTION("a path outside its own game falls back unchanged and is counted")
    {
        ArmaPathStats stats;
        CHECK(CanonicalArmaPath("data3d\\tank.paa", ArmaGame::Arma1, dir, &stats) == "data3d\\tank.paa");
        CHECK(CanonicalArmaPath("dbe1\\x.p3d", ArmaGame::Arma2, dir, &stats) == "dbe1\\x.p3d");
        CHECK(CanonicalArmaPath("dbe1\\x.p3d", ArmaGame::Arma1, dir, &stats) == "arma1\\dbe1\\x.p3d");
        CHECK(stats.fallbacks.load() == 2);
        CHECK(stats.rooted.load() == 1);
        // CWA and Arma 3 never count.
        CHECK(CanonicalArmaPath("data3d\\tank.paa", ArmaGame::Cwa, dir, &stats) == "data3d\\tank.paa");
        CHECK(CanonicalArmaPath("x\\y.paa", ArmaGame::Arma3, dir, &stats) == "x\\y.paa");
        CHECK(stats.fallbacks.load() == 2);
    }
}

TEST_CASE("menu switch: CanonicalArmaPath reads the directory from several threads", "[menuswitch][paths][threads]")
{
    const ArmaPrefixDirectory dir = MakeDirectory();
    ArmaPathStats stats;
    constexpr int kThreads = 4;
    constexpr int kIterations = 2000;
    std::vector<std::thread> workers;
    std::vector<int> wrong(kThreads, 0);
    for (int t = 0; t < kThreads; ++t)
    {
        workers.emplace_back(
            [&, t]
            {
                const ArmaGame game = (t % 2) ? ArmaGame::Arma2 : ArmaGame::Arma1;
                const std::string expected = std::string(ArmaGameRootPrefix(game)) + "\\ca\\a10\\a10.p3d";
                for (int i = 0; i < kIterations; ++i)
                {
                    if (CanonicalArmaPath("ca\\a10\\a10.p3d", game, dir, &stats) != expected)
                        ++wrong[t];
                    CanonicalArmaPath("data3d\\x.paa", game, dir, &stats);
                }
            });
    }
    for (auto& w : workers)
        w.join();
    for (int t = 0; t < kThreads; ++t)
        CHECK(wrong[t] == 0);
    CHECK(stats.rooted.load() == std::uint64_t(kThreads) * kIterations);
    CHECK(stats.fallbacks.load() == std::uint64_t(kThreads) * kIterations);
}

TEST_CASE("menu switch: AppConfig per-game roots leave the legacy getters alone", "[menuswitch][paths]")
{
    // The test process passes no --arma* switch: every root is empty and the old getters agree.
    const auto& cfg = AppConfig::Instance();
    CHECK(cfg.GetArmaRootCount() == 0);
    CHECK(cfg.GetArmaGeneration() == 0);
    CHECK(cfg.GetArma1Root().empty());
    for (int g = 0; g <= 4; ++g)
        CHECK(cfg.GetArmaRootForGeneration(g).empty());
    CHECK(&cfg.GetArmaRootForGeneration(1) == &cfg.GetArma1OnlyRoot());
    CHECK(&cfg.GetArmaRootForGeneration(2) == &cfg.GetArma2OnlyRoot());
    CHECK(&cfg.GetArmaRootForGeneration(3) == &cfg.GetArma3OnlyRoot());
    // With one root the legacy getter returns that same root.
    CHECK(&cfg.GetArma1Root() == &cfg.GetArma1OnlyRoot());
}
