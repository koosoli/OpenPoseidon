// SPDX-License-Identifier: GPL-3.0-or-later
// GROVE-INGAME-GEN: the forest recipe's block names (GrovePack.hpp GroveForestBlockPath) and the shipped recipe's
// blocks, mixes and trees agreeing with each other.

#include <Poseidon/Asset/Formats/Procedural/GrovePack.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cjson/cJSON.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <string>

namespace Proc = Poseidon::Asset::Formats::Procedural;

namespace
{
std::filesystem::path Recipe(const char* name)
{
    for (std::filesystem::path p = std::filesystem::path(__FILE__).parent_path(); !p.empty() && p != p.parent_path();
         p = p.parent_path())
        if (std::filesystem::exists(p / "content" / "grove" / "recipes" / name))
            return p / "content" / "grove" / "recipes" / name;
    return {};
}
} // namespace

TEST_CASE("Grove forest block names: Data3D bare, other archives by root", "[grove]")
{
    const Proc::GroveBlockPath cwa = Proc::GroveForestBlockPath("les ctverec pruchozi_t1");
    CHECK(cwa.archive == "data3d");
    CHECK(cwa.entry == "les ctverec pruchozi_t1.p3d");
    CHECK(cwa.stem == "les ctverec pruchozi_t1");
    CHECK(cwa.source == "data3d\\les ctverec pruchozi_t1.p3d");

    const Proc::GroveBlockPath nogova = Proc::GroveForestBlockPath("O\\tree\\les_nw_jehl_t1");
    CHECK(nogova.archive == "o");
    CHECK(nogova.entry == "tree\\les_nw_jehl_t1.p3d");
    CHECK(nogova.stem == "les_nw_jehl_t1");
    CHECK(nogova.source == "O\\tree\\les_nw_jehl_t1.p3d");
}

TEST_CASE("Grove forest recipe: every block's archive is known and every mix tree is grown", "[grove]")
{
    const std::filesystem::path path = Recipe("trees.json");
    if (path.empty())
        SKIP("content/grove/recipes/trees.json not found from " __FILE__);
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    cJSON* r = cJSON_Parse(ss.str().c_str());
    REQUIRE(r != nullptr);

    std::set<std::string> trees;
    const cJSON* t;
    cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(r, "trees"))
        trees.insert(cJSON_GetObjectItemCaseSensitive(t, "name")->valuestring);
    const cJSON* mixes = cJSON_GetObjectItemCaseSensitive(r, "mixes");
    const auto checkMix = [&](const char* mix)
    {
        const cJSON* m = cJSON_GetObjectItemCaseSensitive(mixes, mix);
        INFO("mix " << mix);
        REQUIRE(cJSON_GetArraySize(m) > 0);
        const cJSON* w;
        cJSON_ArrayForEach(w, m)
        {
            INFO("tree " << cJSON_GetArrayItem(w, 0)->valuestring);
            CHECK(trees.count(cJSON_GetArrayItem(w, 0)->valuestring) == 1);
            CHECK(cJSON_GetArrayItem(w, 1)->valuedouble > 0.0);
        }
    };

    std::set<std::string> stems, nogova;
    const cJSON* b;
    cJSON_ArrayForEach(b, cJSON_GetObjectItemCaseSensitive(r, "blocks"))
    {
        const std::string name = cJSON_GetObjectItemCaseSensitive(b, "name")->valuestring;
        const Proc::GroveBlockPath p = Proc::GroveForestBlockPath(name);
        INFO("block " << name);
        CHECK((p.archive == "data3d" || p.archive == "o"));
        CHECK(stems.insert(p.stem).second); // gb_<stem>.p3d must not collide
        if (p.archive == "o")
            nogova.insert(p.stem);
        checkMix(cJSON_GetObjectItemCaseSensitive(b, "mix")->valuestring);
        const cJSON* st;
        cJSON_ArrayForEach(st, cJSON_GetObjectItemCaseSensitive(b, "stands"))
            checkMix(cJSON_GetObjectItemCaseSensitive(st, "mix")->valuestring);
    }
    // Nogova's six placed blocks (noe.wrp census 2026-11-22: 4,138 placements)
    for (const char* s : {"les_nw_ctver_pruhozi_t1", "les_nw_ctver_pruhozi_t2", "les_nw_trojuhelnik", "les_nw_jehl_t1",
                          "les_nw_jehl_t2", "les_nw_jehl_trojuhelnik"})
    {
        INFO("Nogova block " << s);
        CHECK(nogova.count(s) == 1);
    }
    cJSON_Delete(r);
}
