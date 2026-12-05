// SPDX-License-Identifier: GPL-3.0-or-later
// FOREST-TREES: stock forest blocks rebuilt from generated trees (ForestBlock.hpp).

#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>
#include <Poseidon/Asset/Formats/Procedural/ForestBlock.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>
#include <utility>
#include <vector>

namespace Fmt = Poseidon::Asset::Formats;
namespace Tree = Poseidon::Asset::Formats::Procedural;

namespace
{
// A box component (8 points, 6 quads) at (x, z), from y0 to y1, appended to `lod` as ComponentNN.
void AddBox(Fmt::MLOD::WriteLod& lod, float x, float z, float y0, float y1, float r, int index)
{
    const auto base = static_cast<int32_t>(lod.points.size());
    for (int i = 0; i < 8; ++i)
    {
        Fmt::MLOD::WritePoint p;
        p.position = {x + ((i & 1) ? r : -r), (i & 2) ? y1 : y0, z + ((i & 4) ? r : -r)};
        lod.points.push_back(p);
    }
    const int quads[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
    Fmt::MLOD::WriteNamedSelection sel;
    sel.name = "Component" + std::string(index < 10 ? "0" : "") + std::to_string(index);
    for (int i = 0; i < 8; ++i)
        sel.points.push_back(base + i);
    for (const auto& q : quads)
    {
        Fmt::MLOD::WriteFace f;
        f.vertexCount = 4;
        for (int k = 0; k < 4; ++k)
            f.vertices[k].point = base + q[k];
        sel.faces.push_back(static_cast<int32_t>(lod.faces.size()));
        lod.faces.push_back(f);
    }
    lod.selections.push_back(sel);
}

// A "tree": one triangle per visual LOD, 1 m wide, 10 m tall, tagged by its texture name.
Fmt::MLOD::WriteModel OneTriangleTree(const std::string& name, const std::vector<float>& resolutions)
{
    Fmt::MLOD::WriteModel m;
    for (float res : resolutions)
    {
        Fmt::MLOD::WriteLod lod;
        lod.resolution = res;
        for (const Fmt::Vector3 p : {Fmt::Vector3{-0.5f, 0, 0}, Fmt::Vector3{0.5f, 0, 0}, Fmt::Vector3{0, 10, 0}})
        {
            Fmt::MLOD::WritePoint wp;
            wp.position = p;
            lod.points.push_back(wp);
        }
        lod.normals.push_back({0, 0, 1});
        Fmt::MLOD::WriteFace f;
        f.vertexCount = 3;
        for (int k = 0; k < 3; ++k)
        {
            f.vertices[k].point = k;
            f.vertices[k].normal = 0;
        }
        f.texture = name + "_" + std::to_string(static_cast<int>(res));
        lod.faces.push_back(f);
        m.lods.push_back(lod);
    }
    return m;
}

Fmt::MLOD::WriteModel StockBlock()
{
    Fmt::MLOD::WriteModel stock;
    Fmt::MLOD::WriteLod visual;
    visual.resolution = 2.0f; // replaced
    Fmt::MLOD::WriteLod geometry;
    geometry.resolution = 1e13f;
    geometry.properties.push_back({"class", "forest"});
    AddBox(geometry, -10.0f, 5.0f, -12.0f, 1.0f, 0.3f, 1);
    AddBox(geometry, 8.0f, -6.0f, -11.5f, 1.0f, 0.4f, 2);
    Fmt::MLOD::WriteLod view;
    view.resolution = 6e15f;
    stock.lods = {visual, geometry, view};
    return stock;
}
} // namespace

TEST_CASE("forest block: the trunks are the Geometry LOD's components", "[ptree][forestblock]")
{
    const auto stock = StockBlock();
    const auto trunks = Tree::FindForestTrunks(stock.lods[1]);
    REQUIRE(trunks.size() == 2);
    CHECK(trunks[0].x == Catch::Approx(-10.0f));
    CHECK(trunks[0].z == Catch::Approx(5.0f));
    CHECK(trunks[0].y0 == Catch::Approx(-12.0f));
    CHECK(trunks[1].y0 == Catch::Approx(-11.5f));
    CHECK(trunks[1].radius == Catch::Approx(0.4f * 1.41421356f).epsilon(0.01));
}

TEST_CASE("forest block: one tree per trunk, gameplay LODs kept, placed where the stock block stood",
          "[ptree][forestblock]")
{
    const auto stock = StockBlock();
    const auto tree = OneTriangleTree("t", {1.0f, 8.0f, 32.0f});
    Tree::ForestBlockOptions o;
    o.treeLods = {0, 2, 7}; // 7 clamps to the last
    o.resolutions = {2.0f, 6.0f, 12.0f};
    o.scaleMin = o.scaleMax = 1.0f;
    o.sink = 0.0f;
    Tree::ForestBlockReport report;
    const auto block = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, &report);

    CHECK(report.trunks == 2);
    CHECK(report.trees == 2);
    CHECK(report.ground == Catch::Approx(-12.0f));
    REQUIRE(block.lods.size() == 5); // 3 visual + Geometry + View; the stock visual LOD is gone
    CHECK(block.lods[0].resolution == 2.0f);
    CHECK(block.lods[2].resolution == 12.0f);
    CHECK(block.lods[3].resolution == 1e13f);
    CHECK(block.lods[4].resolution == 6e15f);
    CHECK(block.lods[0].faces.size() == 2);
    CHECK(block.lods[0].faces[0].texture == "t_1");
    CHECK(block.lods[1].faces[0].texture == "t_32");
    CHECK(block.lods[2].faces[1].texture == "t_32");
    CHECK(block.lods[0].faces[1].vertices[0].point == 3); // the second tree's points follow the first's

    // The geometry keeps its components and gains autocenter=0.
    CHECK(block.lods[3].selections.size() == 2);
    bool autocenter = false;
    for (const auto& p : block.lods[3].properties)
        autocenter = autocenter || (p.name == "autocenter" && p.value == "0");
    CHECK(autocenter);

    // x/z unchanged (the stock frame) and the lowest trunk base on y = 0, for the geometry and the trees alike.
    const auto trunks = Tree::FindForestTrunks(block.lods[3]);
    REQUIRE(trunks.size() == 2);
    CHECK(trunks[0].x == Catch::Approx(-10.0f));
    CHECK(trunks[0].z == Catch::Approx(5.0f));
    CHECK(trunks[0].y0 == Catch::Approx(0.0f));
    CHECK(trunks[1].y0 == Catch::Approx(0.5f));
    // each tree's base point sits on its trunk (the triangle's apex is 10 m above it)
    bool onFirst = false, onSecond = false;
    for (const auto& p : block.lods[0].points)
    {
        if (p.position.y == Catch::Approx(10.0f).margin(1e-3) &&
            p.position.x == Catch::Approx(-10.0f).margin(1e-3) && p.position.z == Catch::Approx(5.0f).margin(1e-3))
            onFirst = true;
        if (p.position.y == Catch::Approx(10.5f).margin(1e-3) &&
            p.position.x == Catch::Approx(8.0f).margin(1e-3) && p.position.z == Catch::Approx(-6.0f).margin(1e-3))
            onSecond = true;
    }
    CHECK(onFirst);
    CHECK(onSecond);

    // the half turn, where asked for, turns everything
    o.halfTurn = true;
    const auto turned = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, nullptr);
    const auto turnedTrunks = Tree::FindForestTrunks(turned.lods[3]);
    REQUIRE(turnedTrunks.size() == 2);
    CHECK(turnedTrunks[0].x == Catch::Approx(10.0f));
    CHECK(turnedTrunks[0].z == Catch::Approx(-5.0f));
    // writable as an MLOD
    CHECK_NOTHROW(Fmt::MLODWriter::writeToBuffer(block));
}

TEST_CASE("forest block: the same inputs grow the same block", "[ptree][forestblock]")
{
    const auto stock = StockBlock();
    const auto a = OneTriangleTree("a", {1.0f});
    const auto b = OneTriangleTree("b", {1.0f});
    Tree::ForestBlockOptions o;
    o.treeLods = {0};
    o.resolutions = {2.0f};
    o.extraTrees = 3;
    o.minSpacing = 2.0f;
    Tree::ForestBlockReport r1, r2;
    const auto x = Tree::BuildForestBlock(stock, {{&a, 1.0f, "a"}, {&b, 1.0f, "b"}}, o, &r1);
    const auto y = Tree::BuildForestBlock(stock, {{&a, 1.0f, "a"}, {&b, 1.0f, "b"}}, o, &r2);
    CHECK(r1.picks == r2.picks);
    REQUIRE(x.lods[0].points.size() == y.lods[0].points.size());
    for (size_t i = 0; i < x.lods[0].points.size(); ++i)
        CHECK(x.lods[0].points[i].position.x == y.lods[0].points[i].position.x);
    CHECK(r1.trees >= 2);
}

TEST_CASE("forest block: a stock model without components is refused", "[ptree][forestblock]")
{
    Fmt::MLOD::WriteModel stock;
    Fmt::MLOD::WriteLod geometry;
    geometry.resolution = 1e13f;
    stock.lods.push_back(geometry);
    const auto tree = OneTriangleTree("t", {1.0f});
    CHECK_THROWS(Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, {}));
}

TEST_CASE("forest block: one run per texture, facepairs on every visual LOD, shadowcoarser on the nearest",
          "[ptree][forestblock]")
{
    const auto stock = StockBlock();
    // a two-texture tree: its triangle twice, wood then leaves, as TreeGenerator writes it
    auto tree = OneTriangleTree("wood", {1.0f, 8.0f});
    for (auto& lod : tree.lods)
    {
        auto leaf = lod.faces[0];
        leaf.texture = "leaves";
        lod.faces.push_back(leaf);
    }
    Tree::ForestBlockOptions o;
    o.treeLods = {0, 1};
    o.resolutions = {2.0f, 6.0f};
    o.shadowCoarser = 1;
    const auto block = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, nullptr);
    // two trees: wood, leaves, wood, leaves -> wood, wood, leaves, leaves
    REQUIRE(block.lods[0].faces.size() == 4);
    CHECK(block.lods[0].faces[0].texture == "wood_1");
    CHECK(block.lods[0].faces[1].texture == "wood_1");
    CHECK(block.lods[0].faces[2].texture == "leaves");
    CHECK(block.lods[0].faces[3].texture == "leaves");
    CHECK(block.lods[0].faces[1].vertices[0].point == 3); // the second tree's wood, its points unmoved
    auto has = [](const Fmt::MLOD::WriteLod& lod, const char* name)
    {
        for (const auto& p : lod.properties)
            if (p.name == name && p.value == "1")
                return true;
        return false;
    };
    CHECK(has(block.lods[0], "facepairs"));
    CHECK(has(block.lods[1], "facepairs"));
    CHECK(has(block.lods[0], "shadowcoarser"));
    CHECK_FALSE(has(block.lods[1], "shadowcoarser")); // the last visual LOD has nothing coarser
    CHECK_FALSE(has(block.lods[2], "facepairs"));     // the Geometry LOD is the stock one

    o.groupByTexture = false;
    o.facePairs = false;
    const auto plain = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, nullptr);
    CHECK(plain.lods[0].faces[1].texture == "leaves");
    CHECK_FALSE(has(plain.lods[0], "facepairs"));
}

TEST_CASE("forest block: lodCells gathers the two nearest LODs by cell, then by texture", "[ptree][forestblock]")
{
    const auto stock = StockBlock(); // trunks at x -10 and +8: cells -1 and 0 at 12.5 m
    auto tree = OneTriangleTree("wood", {1.0f, 8.0f});
    for (auto& lod : tree.lods)
    {
        auto leaf = lod.faces[0];
        leaf.texture = "leaves";
        lod.faces.push_back(leaf);
    }
    Tree::ForestBlockOptions o;
    o.treeLods = {0, 1, 1};
    o.resolutions = {0.5f, 1.2f, 12.0f};
    o.lodCells = 12.5f;
    const auto block = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, nullptr);
    // LOD 0: one tree per cell -> the first tree's wood and leaves, then the second's
    REQUIRE(block.lods[0].faces.size() == 4);
    CHECK(block.lods[0].faces[0].texture == "wood_1");
    CHECK(block.lods[0].faces[1].texture == "leaves");
    CHECK(block.lods[0].faces[2].texture == "wood_1");
    CHECK(block.lods[0].faces[3].texture == "leaves");
    CHECK(block.lods[0].faces[0].vertices[0].point == 0);
    CHECK(block.lods[0].faces[2].vertices[0].point == 3);
    // LOD 1 by cells too; LOD 2 is not cut into cells: one run per texture
    REQUIRE(block.lods[1].faces.size() == 4);
    CHECK(block.lods[1].faces[1].texture == "leaves");
    CHECK(block.lods[1].faces[2].texture == "wood_8");
    REQUIRE(block.lods[2].faces.size() == 4);
    CHECK(block.lods[2].faces[1].texture == "wood_8");
    CHECK(block.lods[2].faces[2].texture == "leaves");
}

TEST_CASE("forest block: proxyTrees writes one proxy per tree, a vox level and the variants", "[ptree][forestblock]")
{
    const auto stock = StockBlock();
    const auto tree = OneTriangleTree("wood", {1.0f, 8.0f});
    Tree::ForestBlockOptions o;
    o.treeLods = {0, 1};
    o.resolutions = {0.5f, 1.2f};
    o.proxyTrees = true;
    o.variants = 2;
    o.scaleMin = o.scaleMax = 1.2f;
    std::vector<std::pair<std::string, Fmt::MLOD::WriteModel>> variants;
    const auto block = Tree::BuildForestBlock(stock, {{&tree, 1.0f, "t"}}, o, nullptr, &variants);
    REQUIRE(block.lods.size() == 4); // proxies, vox source, Geometry, View
    const auto& near = block.lods[0];
    CHECK(near.resolution == Catch::Approx(0.5f));
    REQUIRE(near.selections.size() == 2);
    REQUIRE(near.faces.size() == 2);
    CHECK(near.selections[0].name.rfind("proxy:op_forest_trees\\t_v", 0) == 0);
    CHECK(near.selections[0].name.substr(near.selections[0].name.size() - 3) == ".01");
    // the short edge is the scale, the next one twice it
    const auto& p = near.points;
    const auto len = [&](int a, int b)
    {
        const float dx = p[b].position.x - p[a].position.x, dy = p[b].position.y - p[a].position.y,
                    dz = p[b].position.z - p[a].position.z;
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    CHECK(len(0, 1) == Catch::Approx(1.2f));
    CHECK(len(0, 2) == Catch::Approx(2.4f));
    const auto has = [](const Fmt::MLOD::WriteLod& lod, const char* name)
    {
        for (const auto& q : lod.properties)
            if (q.name == name)
                return true;
        return false;
    };
    CHECK(has(near, "proxyonly"));
    CHECK(has(near, "proxyground"));
    CHECK(block.lods[1].resolution == Catch::Approx(8.75f));
    CHECK(has(block.lods[1], "voxsource"));
    CHECK(block.lods[1].faces.size() == 2); // every tree's coarsest variant LOD
    REQUIRE_FALSE(variants.empty());
    for (const auto& [name, m] : variants)
    {
        CHECK(name.rfind("t_v", 0) == 0);
        REQUIRE(m.lods.size() == 2);
        CHECK(has(m.lods[0], "autocenter"));
        CHECK(has(m.lods[0], "lodfade"));
        CHECK(has(m.lods[0], "forestcrowns"));
    }
}
