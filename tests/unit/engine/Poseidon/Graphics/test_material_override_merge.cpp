// SPDX-License-Identifier: GPL-3.0-or-later
// PACK-MATERIAL-EXTRAS: a pack's materials-extra.json is merged over the base materials.json by `source`.
#include <WgpuRenderer/MaterialOverrideMerge.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace Poseidon::MaterialOverride;

namespace
{
Material M(const char* albedo)
{
    return Material{albedo, "n_nohq.paa", "Dta/Data.pbo"};
}
}

TEST_CASE("Material extras: no extra entries leave the base catalogue untouched", "[graphics][material]")
{
    Catalogue base{{"data/a.pac", M("base_a_co.paa")}, {"data/b.pac", M("base_b_co.paa")}};
    REQUIRE(MergeExtra(base, {}) == 0);
    REQUIRE(base.size() == 2);
    REQUIRE(base.at("data/a.pac").albedo == "base_a_co.paa");
}

TEST_CASE("Material extras: new sources are added, same source replaces the base entry", "[graphics][material]")
{
    Catalogue base{{"data/a.pac", M("base_a_co.paa")}, {"data/b.pac", M("base_b_co.paa")}};
    const size_t replaced = MergeExtra(base, {{"data/a.pac", M("hd_a_co.paa")}, {"data/c.pac", M("hd_c_co.paa")}});
    REQUIRE(replaced == 1);
    REQUIRE(base.size() == 3);
    REQUIRE(base.at("data/a.pac").albedo == "hd_a_co.paa");
    REQUIRE(base.at("data/b.pac").albedo == "base_b_co.paa");
    REQUIRE(base.at("data/c.pac").albedo == "hd_c_co.paa");
}

TEST_CASE("Material extras: later pack wins, and prefix order is deterministic", "[graphics][material]")
{
    std::vector<std::string> prefixes{"op_zzz/materials-extra.json", "OP_Retail_HD/materials-extra.json",
                                      "op_aaa/materials-extra.json"};
    SortPrefixes(prefixes);
    REQUIRE(prefixes[0] == "op_aaa/materials-extra.json");
    REQUIRE(prefixes[1] == "OP_Retail_HD/materials-extra.json");
    REQUIRE(prefixes[2] == "op_zzz/materials-extra.json");

    Catalogue base{{"data/a.pac", M("base_a_co.paa")}};
    MergeExtra(base, {{"data/a.pac", M("first_co.paa")}});
    MergeExtra(base, {{"data/a.pac", M("second_co.paa")}});
    REQUIRE(base.at("data/a.pac").albedo == "second_co.paa");
}
