// SPDX-License-Identifier: GPL-3.0-or-later
// PTREE-001: the procedural tree generator (TreeGenerator.hpp).

#include <Poseidon/Asset/Formats/P3D/MLODLoader.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>
#include <Poseidon/Asset/Formats/Procedural/TreeGenerator.hpp>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace Fmt = Poseidon::Asset::Formats;
namespace Tree = Poseidon::Asset::Formats::Procedural;

namespace
{
Tree::TreeParams Preset(const std::string& name)
{
    Tree::TreeParams p;
    std::string error;
    REQUIRE(Tree::LoadTreePreset(name, p, error));
    return p;
}

std::string Property(const Fmt::MLOD::WriteLod& lod, const std::string& name)
{
    for (const auto& p : lod.properties)
        if (p.name == name)
            return p.value;
    return {};
}

// A 64x64 sheet with a filled disc in the upper middle and a thin stem below it.
std::vector<uint8_t> DiscSheet(int size)
{
    std::vector<uint8_t> rgba(static_cast<size_t>(size) * size * 4, 0);
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            const float dx = (x + 0.5f) / size - 0.5f, dy = (y + 0.5f) / size - 0.4f;
            const bool disc = dx * dx + dy * dy < 0.3f * 0.3f;
            const bool stem = std::fabs(dx) < 0.02f && y > size / 2;
            uint8_t* px = &rgba[(static_cast<size_t>(y) * size + x) * 4];
            px[1] = 200;
            px[3] = (disc || stem) ? 255 : 0;
        }
    return rgba;
}

bool Inside(const std::vector<Tree::TreeVec3>& poly, float x, float y)
{
    for (size_t i = 0; i < poly.size(); ++i)
    {
        const auto& a = poly[i];
        const auto& b = poly[(i + 1) % poly.size()];
        if ((b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x) < -1e-5f)
            return false;
    }
    return true;
}

// The engine makes one section per run of equal texture in a LOD's face order (every .paa face is
// alpha-ordered, so it keeps that order), and every section is a draw: one run per texture.
void CheckOneRunPerTexture(const Fmt::MLOD::WriteLod& lod)
{
    std::vector<std::string> seen;
    size_t runs = 0;
    for (size_t i = 0; i < lod.faces.size(); ++i)
    {
        const std::string& t = lod.faces[i].texture;
        if (i == 0 || t != lod.faces[i - 1].texture)
            ++runs;
        if (std::find(seen.begin(), seen.end(), t) == seen.end())
            seen.push_back(t);
    }
    INFO("resolution " << lod.resolution);
    CHECK(runs == seen.size());
}
} // namespace

TEST_CASE("ez-tree RNG matches rng.js bit for bit", "[ptree]")
{
    // node: new RNG(seed).random() x n (JavaScript int32 wrap and arithmetic shifts)
    const auto a = Tree::EzTreeRngSequence(0, 2000);
    CHECK(a[0] == Catch::Approx(0.732297654).margin(1e-6));
    CHECK(a[1] == Catch::Approx(0.058062778).margin(1e-6));
    CHECK(a[1999] == Catch::Approx(0.256346334).margin(1e-6));
    const auto b = Tree::EzTreeRngSequence(35729, 2000);
    CHECK(b[0] == Catch::Approx(0.925737335).margin(1e-6));
    CHECK(b[1999] == Catch::Approx(0.457540432).margin(1e-6));
    const auto c = Tree::EzTreeRngSequence(4000000000u, 2000);
    CHECK(c[0] == Catch::Approx(0.394718786).margin(1e-6));
    CHECK(c[1999] == Catch::Approx(0.023340645).margin(1e-6));
}

TEST_CASE("every built-in preset grows a valid tree model", "[ptree]")
{
    const auto names = Tree::TreePresetNames();
    REQUIRE(names.size() >= 12);
    for (const std::string& name : names)
    {
        INFO(name);
        const Tree::TreeParams p = Preset(name);
        Tree::TreeBuildOptions o;
        o.leafTexture = "procedural\\trees\\leaves_ca.paa";
        o.barkTexture = "procedural\\trees\\bark_co.paa";
        Tree::TreeReport r;
        const auto model = Tree::BuildTreeModel(p, o, &r);
        REQUIRE(model.lods.size() == Tree::DefaultTreeLods().size() + 3);
        CHECK(r.height == Catch::Approx(p.targetHeight).epsilon(0.08));
        CHECK(r.leaves > 0);
        // visual LODs ascend and shrink
        for (size_t i = 1; i < r.lods.size(); ++i)
        {
            CHECK(r.lods[i].resolution > r.lods[i - 1].resolution);
            CHECK(r.lods[i].triangles <= r.lods[i - 1].triangles);
        }
        // the 2026-11-01 lesson: the distant LOD must be cheap
        CHECK(r.lods.back().triangles < 1200);
        // gameplay LODs
        const auto& geometry = model.lods[r.lods.size()];
        CHECK(geometry.resolution == 1.0e13f);
        REQUIRE(geometry.selections.size() == 1);
        CHECK(geometry.selections[0].name == "Component01");
        CHECK(geometry.selections[0].faces.size() >= 4);
        CHECK(geometry.mass.size() == geometry.points.size());
        CHECK(model.lods[r.lods.size() + 1].resolution == 6.0e15f);
        CHECK(model.lods[r.lods.size() + 2].resolution == 7.0e15f);
        for (size_t i = 0; i <= r.lods.size(); ++i)
        {
            CHECK(Property(model.lods[i], "map") == p.mapType);
            CHECK(Property(model.lods[i], "autocenter") == "0");
        }
        CHECK(Property(model.lods[0], "lodnoshadow") == "1");
        CHECK(Property(model.lods[2], "lodnoshadow").empty());
        for (size_t i = 0; i < r.lods.size(); ++i)
            CheckOneRunPerTexture(model.lods[i]);

        // the writer accepts it and the loader reads back the same LOD structure
        const std::vector<char> bytes = Fmt::MLODWriter::writeToBuffer(model);
        const auto loaded = Fmt::MLODLoader::loadFromBuffer(bytes.data(), static_cast<int>(bytes.size()), "memory");
        REQUIRE(loaded.lodLevels.size() == model.lods.size());
    }
}

TEST_CASE("tree generation is deterministic and seeds differ", "[ptree]")
{
    Tree::TreeParams p = Preset("oak_medium");
    Tree::TreeBuildOptions o;
    const auto a = Fmt::MLODWriter::writeToBuffer(Tree::BuildTreeModel(p, o));
    const auto b = Fmt::MLODWriter::writeToBuffer(Tree::BuildTreeModel(p, o));
    CHECK(a == b);
    p.seed += 7919;
    const auto c = Fmt::MLODWriter::writeToBuffer(Tree::BuildTreeModel(p, o));
    CHECK(a != c);
}

TEST_CASE("BRANCH-WIND lands in the second UV set's band", "[ptree]")
{
    const Tree::TreeParams p = Preset("ash_medium");
    const auto model = Tree::BuildTreeModel(p, {});
    const auto& lod = model.lods[0];
    REQUIRE(lod.secondUVChannel);
    float maxWeight = 0.0f;
    for (const auto& f : lod.faces)
        for (int k = 0; k < f.vertexCount; ++k)
        {
            const float v1 = f.vertices[k].v1;
            REQUIRE(v1 <= -3.0f);
            REQUIRE(v1 >= -5.0f);
            REQUIRE(f.vertices[k].u1 >= 0.0f);
            REQUIRE(f.vertices[k].u1 < 1.0f);
            maxWeight = std::max(maxWeight, -3.0f - v1);
        }
    // limbs carry weight; the trunk base is pinned (weight 0)
    CHECK(maxWeight > 1.0f);
    CHECK(lod.faces.front().vertices[0].v1 == -3.0f);
}

TEST_CASE("an evergreen crown is marked for the seasons, a deciduous one is not", "[ptree]")
{
    Tree::TreeBuildOptions o;
    o.leafTexture = "test\\leaves_ca.paa";
    o.barkTexture = "test\\bark_co.paa";
    for (const char* name : {"pine_small", "ash_small"})
    {
        const Tree::TreeParams p = Preset(name);
        const auto model = Tree::BuildTreeModel(p, o);
        int leafFaces = 0;
        for (const auto& lod : model.lods)
            for (const auto& f : lod.faces)
                for (int k = 0; k < f.vertexCount; ++k)
                {
                    const float u1 = f.vertices[k].u1;
                    if (f.texture == o.leafTexture)
                    {
                        ++leafFaces;
                        // evergreen: the phase plus the whole-number mark; deciduous: the bare phase
                        const float phase = p.evergreen ? u1 - Tree::kEvergreenPhaseMark : u1;
                        REQUIRE(phase >= 0.0f);
                        REQUIRE(phase < 1.0f);
                    }
                    else if (f.texture == o.barkTexture)
                        REQUIRE(u1 < 1.0f); // bark never carries the mark
                }
        CHECK(leafFaces > 0);
        CHECK(p.evergreen == (std::string(name) == "pine_small"));
    }
}

TEST_CASE("the fitted card outline encloses every covered texel and is smaller than the quad", "[ptree]")
{
    const int size = 64;
    const auto sheet = DiscSheet(size);
    for (int corners : {5, 6, 8})
    {
        INFO(corners);
        const auto poly = Tree::FitCardOutline(sheet, size, size, corners);
        REQUIRE(poly.size() >= 3);
        REQUIRE(static_cast<int>(poly.size()) <= corners);
        float area = 0.0f;
        for (size_t i = 0; i < poly.size(); ++i)
            area += poly[i].x * poly[(i + 1) % poly.size()].y - poly[(i + 1) % poly.size()].x * poly[i].y;
        area *= 0.5f;
        CHECK(area > 0.0f); // counter-clockwise
        CHECK(area < 0.85f);
        for (int y = 0; y < size; ++y)
            for (int x = 0; x < size; ++x)
                if (sheet[(static_cast<size_t>(y) * size + x) * 4 + 3] >= 128)
                {
                    const float cx = (x + 0.5f) / size, cy = 1.0f - (y + 0.5f) / size;
                    INFO("texel " << x << "," << y);
                    REQUIRE(Inside(poly, cx, cy));
                }
    }
    // nothing covered, or 4 corners asked for: the plain quad
    CHECK(Tree::FitCardOutline(std::vector<uint8_t>(64 * 64 * 4, 0), 64, 64, 6).size() == 4);
    CHECK(Tree::FitCardOutline(sheet, size, size, 4).size() == 4);
}

TEST_CASE("fitted outlines cut the alpha-tested card area", "[ptree]")
{
    const int size = 64;
    Tree::TreeBuildOptions o;
    o.leafRgba = DiscSheet(size);
    o.leafWidth = size;
    o.leafHeight = size;
    o.cardCorners = 6;
    Tree::TreeReport r;
    Tree::BuildTreeModel(Preset("oak_medium"), o, &r);
    CHECK(r.cardFill < 0.85f);
    CHECK(r.lods[0].leafCardArea < r.lods[0].leafQuadArea * 0.85f);
    // the two far LODs pay in triangles, not fill: their cards are quads (2 triangles per face),
    // the nearer ones keep the fitted outline (4 per face)
    const auto defaults = Tree::DefaultTreeLods();
    REQUIRE(r.lods.size() == defaults.size());
    for (size_t i = 0; i < r.lods.size(); ++i)
    {
        INFO("LOD " << i);
        const int perFace = defaults[i].cardCorners == 4 ? 2 : 4;
        CHECK(r.lods[i].triangles - r.lods[i].woodTriangles == r.lods[i].leafCards * 2 * perFace);
        if (defaults[i].cardCorners == 4)
            CHECK(r.lods[i].leafCardArea == Catch::Approx(r.lods[i].leafQuadArea));
    }
    CHECK(defaults.back().cardCorners == 4);
    CHECK(defaults.front().cardCorners == 0);
}

TEST_CASE("PrepareLeafTexture makes a hard cutout with dilated colour", "[ptree]")
{
    std::vector<uint8_t> rgba = {10, 200, 30, 200, /**/ 0, 0, 0, 100, /**/ 0, 0, 0, 0, /**/ 0, 0, 0, 0};
    Tree::PrepareLeafTexture(rgba, 4, 1);
    CHECK(rgba[3] == 255);
    CHECK(rgba[7] == 0);
    CHECK(rgba[5] == 200); // the clear texel next to the leaf took its colour
    CHECK(rgba[13] == 200);
}

TEST_CASE("ez-tree JSON loads with the engine block", "[ptree]")
{
    const std::string json = R"({"seed":42,"type":"evergreen","branch":{"levels":1,"children":{"0":30},
        "length":{"0":20,"1":5}},"leaves":{"billboard":"single","count":7},
        "engine":{"targetHeight":11.5,"goldenAngle":true,"mapType":"small tree"}})";
    Tree::TreeParams p;
    std::string error;
    REQUIRE(Tree::LoadTreeParamsJson(json, p, error));
    CHECK(p.seed == 42);
    CHECK(p.evergreen);
    CHECK(p.levels == 1);
    CHECK(p.level[0].children == 30);
    CHECK(p.level[1].length == 5.0f);
    CHECK_FALSE(p.leafDouble);
    CHECK(p.leafCount == 7);
    CHECK(p.targetHeight == 11.5f);
    CHECK(p.goldenAngle);
    CHECK(p.mapType == "small tree");
    CHECK_FALSE(Tree::LoadTreeParamsJson("[1,2]", p, error));
}

TEST_CASE("individual leaves: a leaf LOD in front of the card LODs, fitted, shadowless", "[ptree]")
{
    const int size = 64;
    Tree::TreeBuildOptions o;
    o.leafTexture = "procedural\\trees\\leaves_ca.paa";
    o.barkTexture = "procedural\\trees\\bark_co.paa";
    o.individualLeaves = true;
    o.singleLeafTexture = "procedural\\trees\\leaf_ca.paa";
    o.singleLeafRgba = DiscSheet(size);
    o.singleLeafWidth = size;
    o.singleLeafHeight = size;
    o.leavesPerSpray = 5;
    o.hybridCardShare = 0.3f; // the shipped hybrid: twigs, single leaves and spray cards in one LOD
    Tree::TreeReport r;
    const auto model = Tree::BuildTreeModel(Preset("oak_medium"), o, &r);
    REQUIRE(r.lods.size() == Tree::DefaultTreeLods().size() + 1);
    CHECK(r.lods[0].resolution == 1.0f);
    CHECK(r.lods[0].individualLeaves > 1000);
    CHECK(r.lods[1].individualLeaves == 0);
    CHECK(r.lods[1].resolution == 2.0f * Tree::DefaultTreeLods()[0].resolution);
    CHECK(Property(model.lods[0], "lodnoshadow") == "1");
    bool leafFaces = false;
    for (const auto& f : model.lods[0].faces)
        leafFaces = leafFaces || f.texture == o.singleLeafTexture;
    CHECK(leafFaces);
    // the 2026-11-06 finding: twig and leaves interleaved spray by spray -- 3,169 sections in one LOD
    for (size_t i = 0; i < r.lods.size(); ++i)
        CheckOneRunPerTexture(model.lods[i]);
    const std::vector<char> bytes = Fmt::MLODWriter::writeToBuffer(model);
    const auto loaded = Fmt::MLODLoader::loadFromBuffer(bytes.data(), static_cast<int>(bytes.size()), "memory");
    CHECK(loaded.lodLevels.size() == model.lods.size());
}
TEST_CASE("Solstice leaves: 8 triangles a side, the outline inside the blade, no spray cards", "[ptree]")
{
    // the profile: zero at stalk and tip, 0.5 at the widest, the birch's narrower toward the tip
    CHECK(Tree::SolsticeLeafHalfWidth(1, 0.0f) == 0.0f);
    CHECK(Tree::SolsticeLeafHalfWidth(1, 1.0f) == 0.0f);
    CHECK(Tree::SolsticeLeafHalfWidth(1, 0.6f / 1.5f) == Catch::Approx(0.5f).margin(1e-4));
    CHECK(Tree::SolsticeLeafHalfWidth(2, 0.8f) < Tree::SolsticeLeafHalfWidth(1, 0.8f));
    const int size = 64;
    Tree::TreeBuildOptions o;
    o.leafTexture = "procedural\\trees\\leaves_ca.paa";
    o.barkTexture = "procedural\\trees\\bark_co.paa";
    o.individualLeaves = true;
    o.singleLeafTexture = "procedural\\trees\\leaf_ca.paa";
    o.singleLeafRgba = DiscSheet(size);
    o.singleLeafWidth = size;
    o.singleLeafHeight = size;
    o.singleLeafToneTiles = 4;
    o.leavesPerSpray = 5;
    o.leafProfile = 1;
    Tree::TreeReport r;
    const auto model = Tree::BuildTreeModel(Preset("oak_medium"), o, &r);
    REQUIRE(r.lods[0].individualLeaves > 1000);
    CHECK(r.lods[0].leafCards == 0);
    int leafFaces = 0;
    for (const auto& f : model.lods[0].faces)
        if (f.texture == o.singleLeafTexture)
        {
            ++leafFaces;
            for (int k = 0; k < f.vertexCount; ++k)
            {
                // every corner inside its own tone tile, so no neighbour bleeds in; wind data kept
                const float u = f.vertices[k].u * 2.0f, v = f.vertices[k].v * 2.0f;
                CHECK(u - std::floor(u + 1e-4f) <= 0.5f + 0.45f + 1e-3f);
                CHECK(u - std::floor(u + 1e-4f) >= 0.5f - 0.45f - 1e-3f);
                CHECK(v >= -1e-4f);
                CHECK(v <= 2.0f + 1e-4f);
                CHECK(f.vertices[k].v1 < -2.9f);
            }
        }
    // two sides of 8 triangles per leaf
    CHECK(leafFaces == 16 * r.lods[0].individualLeaves);
    CheckOneRunPerTexture(model.lods[0]);
}
TEST_CASE("leaf thinning: halves the leaves per level, keeps their area, cards start beyond", "[ptree]")
{
    const int size = 64;
    Tree::TreeBuildOptions o;
    o.leafTexture = "procedural\\trees\\leaves_ca.paa";
    o.barkTexture = "procedural\\trees\\bark_co.paa";
    o.individualLeaves = true;
    o.singleLeafTexture = "procedural\\trees\\leaf_ca.paa";
    o.singleLeafRgba = DiscSheet(size);
    o.singleLeafWidth = size;
    o.singleLeafHeight = size;
    o.leavesPerSpray = 5;
    o.leafProfile = 1;
    o.leafThinLevels = 2;
    Tree::TreeReport r;
    const auto model = Tree::BuildTreeModel(Preset("oak_medium"), o, &r);
    REQUIRE(r.lods.size() >= 4);
    CHECK(r.lods[1].resolution == 2.0f);
    CHECK(r.lods[2].resolution == 4.0f);
    CHECK(r.lods[3].resolution > 4.0f);
    CHECK(r.lods[3].individualLeaves == 0);
    const double n0 = r.lods[0].individualLeaves, n1 = r.lods[1].individualLeaves, n2 = r.lods[2].individualLeaves;
    CHECK(n1 / n0 == Catch::Approx(0.5).margin(0.05));
    CHECK(n2 / n0 == Catch::Approx(0.25).margin(0.05));
    // the leaf area of each level stays the whole crown's (thin.rs: the survivors are enlarged)
    const auto leafArea = [&](const Fmt::MLOD::WriteLod& lod)
    {
        double a = 0.0;
        for (const auto& f : lod.faces)
            if (f.texture == o.singleLeafTexture)
            {
                const auto P = [&](int k)
                {
                    const auto& p = lod.points[static_cast<size_t>(f.vertices[k].point)].position;
                    return std::array<double, 3>{p.x, p.y, p.z};
                };
                const auto A = P(0), B = P(1), C = P(2);
                const double ux = B[0] - A[0], uy = B[1] - A[1], uz = B[2] - A[2];
                const double vx = C[0] - A[0], vy = C[1] - A[1], vz = C[2] - A[2];
                const double cx = uy * vz - uz * vy, cy = uz * vx - ux * vz, cz = ux * vy - uy * vx;
                a += 0.5 * std::sqrt(cx * cx + cy * cy + cz * cz);
            }
        return a;
    };
    const double a0 = leafArea(model.lods[0]);
    CHECK(leafArea(model.lods[1]) / a0 == Catch::Approx(1.0).margin(0.15));
    // a quarter: one row a leaf, whose outline cuts the profile's curve shorter
    CHECK(leafArea(model.lods[2]) / a0 == Catch::Approx(1.0).margin(0.3));
    for (size_t i = 0; i < 3; ++i)
        CheckOneRunPerTexture(model.lods[i]);
}
TEST_CASE("an outside skeleton is meshed instead of grown (FAB-TREES)", "[ptree]")
{
    // a 10 m trunk in three sections with one limb, and 40 sprays along the limb -- as
    // convert_fab_trees.py writes them from a tree's wind joints and twig placements
    std::string json = R"({"branches":[
        {"parent":-1,"level":0,"segments":8,"sections":[[0,0,0,0,1,0,0.3],[0,5,0,0,1,0,0.2],[0,10,0,0,1,0,0.05]]},
        {"parent":0,"level":1,"segments":5,"attach":0.5,"sections":[[0,5,0,1,1,0,0.08],[2,7,0,1,1,0,0.05],[4,8,0,1,0.3,0,0.02]]}],
        "leaves":[)";
    for (int i = 0; i < 40; ++i)
    {
        const float t = static_cast<float>(i) / 39.0f;
        json += (i ? "," : "") + std::string("[") + std::to_string(4.0f * t) + "," + std::to_string(5.0f + 3.0f * t) +
                ",0, 0.3,1,0.2, 0,0,1, 1.2, 1," + std::to_string(t) + "]";
    }
    json += "]}";
    Tree::TreeSkeletonInput in;
    std::string error;
    REQUIRE(Tree::LoadTreeSkeletonJson(json, in, error));
    REQUIRE(in.branches.size() == 2);
    REQUIRE(in.leaves.size() == 40);

    Tree::TreeParams p = Preset("oak_medium");
    p.targetHeight = 12.0f;
    Tree::TreeBuildOptions o;
    o.leafTexture = "l.paa";
    o.barkTexture = "b.paa";
    o.licence = "fab-standard";
    Tree::TreeReport r;
    const auto model = Tree::BuildTreeModel(p, o, &r, &in);
    CHECK(r.branches == 2);
    CHECK(r.leaves == 40);
    // scaled to the asked height, not grown: the tallest card's top is 12 m (LOD 0 keeps a share of
    // the cards, merged, so its own top may fall a little short of it)
    CHECK(r.height <= 12.01f);
    CHECK(r.height > 11.5f);
    REQUIRE(r.lods.size() == Tree::DefaultTreeLods().size());
    CHECK(r.lods.front().woodTriangles > 0);
    CHECK(r.lods.front().leafCards == static_cast<int>(std::lround(40 * Tree::DefaultTreeLods().front().leafShare)));
    // the cards stand where the sprays were: none below the limb's base
    for (const auto& pt : model.lods.front().points)
        CHECK(pt.position.y > -0.5f);
    // rule 1g: every visual and Geometry LOD carries the licence the tools refuse to export
    for (size_t i = 0; i < r.lods.size() + 1; ++i)
        CHECK(Property(model.lods[i], "op_licence") == "fab-standard");
    // the same input meshes the same model
    CHECK(Fmt::MLODWriter::writeToBuffer(model) ==
          Fmt::MLODWriter::writeToBuffer(Tree::BuildTreeModel(p, o, nullptr, &in)));

    // spread: x and z stretch about the trunk's foot, the height stays
    Tree::TreeSkeletonInput wide = in;
    wide.spread = 1.5f;
    Tree::TreeReport rw;
    Tree::BuildTreeModel(p, o, &rw, &wide);
    CHECK(rw.height == Catch::Approx(r.height).margin(0.3f));
    CHECK(rw.boundsMax.x > r.boundsMax.x * 1.25f);

    Tree::TreeSkeletonInput bad;
    CHECK_FALSE(Tree::LoadTreeSkeletonJson(R"({"branches":[]})", bad, error));
    CHECK_FALSE(Tree::LoadTreeSkeletonJson("not json", bad, error));
}
