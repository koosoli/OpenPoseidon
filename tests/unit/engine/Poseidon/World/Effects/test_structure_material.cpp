// BREAK-MAT-1: the building material chain and the metal/calibre rule (StructureMaterial.hpp).
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Effects/StructureMaterial.hpp>
#include <Poseidon/World/Effects/StructureMaterialRuntime.hpp>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

using namespace Poseidon;
using namespace Poseidon::StructureMaterial;

namespace
{
/// A file of the repository, found from this source file's folder upwards, then from the working directory.
std::filesystem::path RepoFile(const std::filesystem::path& relative)
{
    for (std::filesystem::path start : {std::filesystem::path(__FILE__).parent_path(), std::filesystem::current_path()})
    {
        if (start.is_relative()) start = std::filesystem::current_path() / start;
        for (std::filesystem::path p = start; !p.empty(); p = p.parent_path())
        {
            if (std::filesystem::exists(p / relative)) return p / relative;
            if (p == p.parent_path()) break;
        }
    }
    return {};
}

std::string ReadAll(const std::filesystem::path& path)
{
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

Class NameClass(const char* texture)
{
    const RuleHit hit = MatchName(texture);
    REQUIRE(hit.found);
    return hit.cls;
}

Entry Make(Class c, Confidence conf = Confidence::High)
{
    Entry e;
    e.cls = c;
    e.confidence = conf;
    return e;
}
} // namespace

TEST_CASE("BREAK-MAT-1: name rules keep to word pieces", "[StructureMaterial]")
{
    // audit 2.3/2.4: the substrings that made sandstone, a quay and a camouflage net into metal
    CHECK(NameClass("data\\piskovec.pac") == Class::Stone);
    CHECK(NameClass("o\\hous\\nabrezi01.pac") != Class::SheetMetal);
    CHECK(NameClass("data\\maskovaci_sit_new.paa") == Class::None);
    CHECK(NameClass("data\\plech_zink_uni.pac") == Class::SheetMetal);
    CHECK(NameClass("data\\stodola_tramy.paa") == Class::Wood);
    CHECK(NameClass("data\\hospoda_okno.pac") != Class::Glass);
    CHECK(NameClass("data\\plot_beton_01_side.pac") == Class::Concrete);
    const RuleHit orez = MatchName("data\\sloup_bily_orez.pac");
    CHECK((!orez.found || orez.cls != Class::SheetMetal));
    CHECK_FALSE(MatchName("data\\xyz123.paa").found);
}

TEST_CASE("BREAK-MAT-1: the shared name-rule cases (also checked by the report script)", "[StructureMaterial]")
{
    const std::filesystem::path path = RepoFile("tests/fixtures/structure-material/name-rule-cases.tsv");
    if (path.empty()) SKIP("tests/fixtures/structure-material/name-rule-cases.tsv not found");
    std::istringstream in(ReadAll(path));
    std::string line;
    int cases = 0;
    while (std::getline(in, line))
    {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::istringstream cols(line);
        std::string texture, expected;
        std::getline(cols, texture, '\t');
        std::getline(cols, expected, '\t');
        INFO(texture << " expected " << expected);
        const RuleHit hit = MatchName(texture);
        ++cases;
        if (expected == "-")
            CHECK_FALSE(hit.found);
        else if (expected[0] == '!')
        {
            Class not_{};
            REQUIRE(ClassFromName(expected.substr(1), not_));
            CHECK((!hit.found || hit.cls != not_));
        }
        else
        {
            Class want{};
            REQUIRE(ClassFromName(expected, want));
            REQUIRE(hit.found);
            CHECK(ClassName(hit.cls) == std::string(ClassName(want)));
        }
    }
    CHECK(cases >= 30);
}

TEST_CASE("BREAK-MAT-1: the chain's order", "[StructureMaterial]")
{
    const std::string tex = "data\\stodola_tramy.paa"; // the name says wood
    const std::string model = "data3d\\plechbud.p3d";   // the model says sheet metal
    Tables t;
    t.textureConfig[Key(tex)] = Class::Tile;
    t.overrideTextures[Key(tex)] = Make(Class::Stone);
    t.overrideModels[Key(model)] = Make(Class::Glass);
    t.table[Key(tex)] = Make(Class::Concrete);

    Query q;
    q.texture = tex;
    q.model = model;
    q.objectClass = "Land_Barn";
    q.objectConfig = "steel";
    Info i = Resolve(q, &t);
    CHECK(i.source == Source::ObjectConfig);
    CHECK(i.cls == Class::Steel);

    q.objectConfig = "";
    i = Resolve(q, &t);
    CHECK(i.source == Source::TextureConfig);
    CHECK(i.cls == Class::Tile);

    t.textureConfig.clear();
    i = Resolve(q, &t);
    CHECK(i.source == Source::OverrideTexture);
    CHECK(i.cls == Class::Stone);

    t.overrideTextures.clear();
    i = Resolve(q, &t);
    CHECK(i.source == Source::OverrideModel);
    CHECK(i.cls == Class::Glass);

    t.overrideModels.clear();
    i = Resolve(q, &t);
    CHECK(i.source == Source::Table);
    CHECK(i.cls == Class::Concrete);
    CHECK(i.sure);

    t.table.clear();
    i = Resolve(q, &t);
    CHECK(i.source == Source::NameRule);
    CHECK(i.cls == Class::Wood);

    q.texture = "data\\xyz123.paa";
    i = Resolve(q, &t);
    CHECK(i.source == Source::ModelRule);
    CHECK(i.cls == Class::SheetMetal);
    CHECK_FALSE(i.sure);

    q.model = "data3d\\xyz.p3d";
    q.objectClass = "Land_Stodola_Big";
    i = Resolve(q, &t);
    CHECK(i.source == Source::ClassRule);
    CHECK(i.cls == Class::Wood);

    q.objectClass = "";
    q.hasColour = true;
    q.rgb[0] = 0.5f; q.rgb[1] = 0.5f; q.rgb[2] = 0.5f; // neutral grey
    i = Resolve(q, &t);
    CHECK(i.source == Source::Colour);
    CHECK(i.cls == Class::Concrete);

    q.hasColour = false;
    i = Resolve(q, &t);
    CHECK(i.source == Source::Default);
    CHECK(i.cls == Class::BrickPlastered);
    CHECK_FALSE(i.sure);
}

TEST_CASE("BREAK-MAT-1: no material stays unknown", "[StructureMaterial]")
{
    const Info nothing = Resolve(Query{}, nullptr);
    CHECK(nothing.cls == Class::BrickPlastered);
    CHECK(nothing.source == Source::Default);
    // the table's own "none, low" is its fallback, not an answer: the chain goes on
    Tables t;
    t.table[Key("data\\stodola_x.pac")] = Make(Class::None, Confidence::Low);
    Query q;
    q.texture = "data\\stodola_x.pac";
    const Info i = Resolve(q, &t);
    CHECK(i.source == Source::NameRule);
    CHECK(i.cls == Class::Wood);
    // a "none" the table is sure of stays
    t.table[Key("data\\stodola_x.pac")] = Make(Class::None, Confidence::High);
    CHECK(Resolve(q, &t).cls == Class::None);
}

TEST_CASE("BREAK-MAT-1: keys ignore case, separators, extension and the breach clone", "[StructureMaterial]")
{
    CHECK(Key("\\Data\\Piskovec.PAC") == "data\\piskovec");
    CHECK(Key("data/piskovec.paa") == "data\\piskovec");
    CHECK(Key("data3d\\dum.p3d#breach") == "data3d\\dum");
}

TEST_CASE("BREAK-MAT-1: atlas UV inside and outside the wall rectangles", "[StructureMaterial]")
{
    Tables t;
    Entry e = Make(Class::BrickPlastered);
    e.atlas = true;
    e.wallRects.push_back({0.0f, 0.0f, 0.5f, 1.0f});
    t.table[Key("data\\facade.pac")] = e;
    Query q;
    q.texture = "data\\facade.pac";
    q.u = 0.25f;
    q.v = 0.5f;
    CHECK(Resolve(q, &t).onWall);
    q.u = 0.75f;
    CHECK_FALSE(Resolve(q, &t).onWall);
    q.u = 1.25f; // tiled
    CHECK(Resolve(q, &t).onWall);
    q.u = -1.0f; // unknown
    CHECK(Resolve(q, &t).onWall);
}

TEST_CASE("BREAK-MAT-1: what breaks into pieces", "[StructureMaterial]")
{
    for (Class c : {Class::SheetMetal, Class::Steel, Class::ArmorSteel, Class::Earth, Class::Sandbag, Class::Glass,
                    Class::None})
        CHECK_FALSE(Fracturable(c));
    for (Class c : {Class::Concrete, Class::Brick, Class::BrickPlastered, Class::Plaster, Class::Stone, Class::Tile,
                    Class::RoofTile, Class::Wood})
        CHECK(Fracturable(c));
    CHECK(BreakOf(Class::Wood) == Break::Splintering);
    CHECK(BreakOf(Class::Tile) == Break::Brittle);
    CHECK(BreakOf(Class::SheetMetal) == Break::Bending);
    for (int i = 0; i < ClassCount; ++i)
    {
        Class back{};
        REQUIRE(ClassFromName(ClassName(Class(i)), back));
        CHECK(int(back) == i);
    }
}

TEST_CASE("BREAK-MAT-1: the colour never guesses metal", "[StructureMaterial]")
{
    for (float r = 0.0f; r <= 1.0f; r += 0.1f)
        for (float g = 0.0f; g <= 1.0f; g += 0.1f)
            for (float b = 0.0f; b <= 1.0f; b += 0.1f)
            {
                const float rgb[3] = {r, g, b};
                Class c{};
                if (ColourGuess(rgb, c)) CHECK(Fracturable(c));
            }
}

TEST_CASE("BREAK-MAT-1: metal against calibre", "[StructureMaterial]")
{
    // small arms: dents and bullet-sized punctures, never a torn hole
    for (const char* ammo : {"BulletSingle", "BulletSingleE", "BulletFullAutoG", "Bullet7_6", "Bullet7_6W", "BulletSniper"})
    {
        INFO(ammo);
        CHECK(BulletOnMetal(Class::SheetMetal, ammo, 9.0f).hit == MetalHit::Puncture);
        CHECK(BulletOnMetal(Class::Steel, ammo, 9.0f).hit == MetalHit::Dent);
        CHECK(BulletOnMetal(Class::ArmorSteel, ammo, 9.0f).hit == MetalHit::Dent);
    }
    // a pistol dents even sheet metal of 2 mm only at the limit, and never tears it
    CHECK(BulletOnMetal(Class::SheetMetal, "Bullet9x19", 5.0f).hit != MetalHit::Tear);
    // heavy machine guns tear sheet metal, punch through a girder, dent armour
    for (const char* ammo : {"Bullet12_7", "Bullet12_7W", "Bullet14_5"})
    {
        INFO(ammo);
        const MetalOutcome sheet = BulletOnMetal(Class::SheetMetal, ammo, 20.0f);
        CHECK(sheet.hit == MetalHit::Tear);
        CHECK(sheet.hitsToTear == 2);
        CHECK(sheet.holeRadius > 0.05f);
        CHECK(BulletOnMetal(Class::Steel, ammo, 20.0f).hit == MetalHit::Puncture);
        CHECK(BulletOnMetal(Class::ArmorSteel, ammo, 20.0f).hit == MetalHit::Dent);
    }
    // cannon: 30 mm tears a girder at once and gets through the thinner armour
    const MetalOutcome girder = BulletOnMetal(Class::Steel, "Bullet30", 40.0f);
    CHECK(girder.hit == MetalHit::Tear);
    CHECK(girder.hitsToTear == 1);
    CHECK(BulletOnMetal(Class::ArmorSteel, "Bullet30", 40.0f).hit == MetalHit::Puncture);
    CHECK(BulletOnMetal(Class::SheetMetal, "Bullet4x23", 30.0f).hit == MetalHit::Tear);
    // an addon's round by the calibre its name spells
    CHECK(BulletOnMetal(Class::SheetMetal, "Addon_Bullet12_7x108", 20.0f).hit == MetalHit::Tear);
    CHECK(BulletOnMetal(Class::SheetMetal, "Addon_Bullet5_56x45", 9.0f).hit == MetalHit::Puncture);
    // not a metal: no outcome
    CHECK(PlateMm(Class::Concrete) == 0.0f);
    // blasts: sheet metal always opens, solid steel and armour never
    CHECK(BlastOpens(Class::SheetMetal));
    CHECK(BlastOpens(Class::BrickPlastered));
    CHECK(BlastOpens(Class::Wood));
    CHECK_FALSE(BlastOpens(Class::Steel));
    CHECK_FALSE(BlastOpens(Class::ArmorSteel));
    CHECK_FALSE(BlastOpens(Class::Sandbag));
    CHECK(SmallBlastTearRadius(20.0f) > 0.1f);
    CHECK(SmallBlastTearRadius(0.0f) == 0.0f);
}

TEST_CASE("BREAK-MAT-1: the impact model's material of each class", "[StructureMaterial]")
{
    CHECK(ToImpact(Class::SheetMetal) == ImpactDebris::Material::Metal);
    CHECK(ToImpact(Class::Steel) == ImpactDebris::Material::Metal);
    CHECK(ToImpact(Class::ArmorSteel) == ImpactDebris::Material::Metal);
    CHECK(ToImpact(Class::Wood) == ImpactDebris::Material::Wood);
    CHECK(ToImpact(Class::Tile) == ImpactDebris::Material::Tile);
    CHECK(ToImpact(Class::Concrete) == ImpactDebris::Material::Concrete);
    CHECK(ToImpact(Class::Sandbag) == ImpactDebris::Material::Sand);
    CHECK(ToImpact(Class::BrickPlastered) == ImpactDebris::Material::Masonry);
    // metal never wears through in the impact model: the tear is BulletOnMetal's decision
    ImpactDebris::Round r;
    r.hit = 20.0f;
    CHECK(ImpactDebris::ModelImpact(r, ToImpact(Class::SheetMetal)).wearThreshold == 0.0f);
}

TEST_CASE("BREAK-MAT-1: the repository's tables read clean", "[StructureMaterial]")
{
    const std::filesystem::path oli = RepoFile("content/default-packs/visual/destruction-materials.json");
    const std::filesystem::path dudex = RepoFile("content/default-packs/visual/destruction-materials-mrdudex.json");
    if (oli.empty() || dudex.empty()) SKIP("content/default-packs/visual tables not found");
    Tables t;
    const LoadReport a = LoadTable(ReadAll(oli), t);
    const LoadReport b = LoadOverrides(ReadAll(dudex), t);
    REQUIRE(a.parsed);
    REQUIRE(b.parsed);
    CHECK(a.entries > 1000);
    CHECK(a.rejected == 0); // every class of Oli's table is a known one
    CHECK(b.rejected == 0);
    CHECK(b.entries > 50);
    // every correction names a texture of Oli's table (a typo would correct nothing)
    for (const auto& [key, entry] : t.overrideTextures)
    {
        INFO(key);
        CHECK(t.table.count(key) == 1);
    }
    // the corrections the audit asked for
    Query q;
    q.texture = "data\\piskovec.pac";
    CHECK(Resolve(q, &t).cls == Class::Stone);
    q.texture = "data\\plot_beton_01_side.pac";
    CHECK(Resolve(q, &t).cls == Class::Concrete);
    q.texture = "data\\pytle_front.pac";
    CHECK(Resolve(q, &t).cls == Class::Sandbag);
    q.texture = "data\\jezek_texture.pac";
    CHECK(Resolve(q, &t).cls == Class::Steel);
    q.texture = "data\\dum_mesto_kachl.pac";
    CHECK(Resolve(q, &t).cls == Class::Tile);
    // and Oli's own answers stand where nothing corrects them
    q.texture = "data\\hospoda_stena.pac";
    const Info cafe = Resolve(q, &t);
    CHECK(cafe.source == Source::Table);
    CHECK(cafe.cls == Class::BrickPlastered);
    q.texture = "data\\plechbud_side.pac";
    CHECK(Resolve(q, &t).cls == Class::SheetMetal);
}
