// GraphicsConfig — system-global graphics settings persistence.
// Mirrors test_audioConfig + test_displayConfig case structure plus
// new cases for the tier-table write-through behaviour and the
// RAM-bucket autodetect helper.

#include <catch2/catch_test_macros.hpp>

#include <Poseidon/UI/Settings/GraphicsConfig.hpp>
#include <Poseidon/UI/Settings/GraphicsApply.hpp>
#include <Poseidon/World/Model/TreeSets.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <initializer_list>

using Poseidon::GraphicsConfig;

namespace
{
std::string TmpPath(const char* leaf)
{
    static std::random_device rd;
    static std::mt19937 rng(rd());
    std::uniform_int_distribution<unsigned> dist;
    auto root = std::filesystem::temp_directory_path() / ("graphicscfg_test_" + std::to_string(dist(rng)));
    std::filesystem::create_directories(root);
    return (root / leaf).string();
}

struct FakeEnvironment : GraphicsConfig::Environment
{
    int ramMB = 16 * 1024; // default to "Ultra-class" so Normalize doesn't trip on Preset
    int GetSystemRamMB() const override { return ramMB; }
};
} // namespace

TEST_CASE("GraphicsConfig: factory defaults match spec", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.LoadDefaults();

    CHECK(c.qualityPreset == GraphicsConfig::PresetUltra);
    CHECK(c.terrainDetail == GraphicsConfig::TierUltra);
    CHECK(c.objectLod == GraphicsConfig::TierUltra);
    // GFX-001: Ultra across the board. These two rows are ON/OFF ONLY at the engine
    // (GraphicsApply.cpp), so raising them is honest labelling rather than added quality --
    // asserted here anyway, because a default that silently drifts is how a "Custom" preset
    // appears in the UI for a player who never touched a slider.
    CHECK(c.shadowQuality == GraphicsConfig::TierUltra);
    CHECK(c.particlesQuality == GraphicsConfig::TierUltra);
    CHECK(c.vsync == GraphicsConfig::VsyncOn);
    CHECK(c.fpsCap == 0); // Unlimited
    CHECK(c.brightness == 1.6f);
    CHECK(c.gamma == 1.2f);
    CHECK(c.version == GraphicsConfig::kVersion);
}

// Migrate only touches a version-0 file whose gamma is still the stamped 1.0.
TEST_CASE("GraphicsConfig: Migrate lifts an untouched gamma once", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.version = 0;
    c.gamma = 1.0f;

    REQUIRE(c.Migrate(60));
    CHECK(c.gamma == 1.2f);
    CHECK(c.version == GraphicsConfig::kVersion);

    CHECK_FALSE(c.Migrate(60));
    CHECK(c.gamma == 1.2f);
}

TEST_CASE("GraphicsConfig: Migrate keeps a gamma the user chose", "[Settings][GraphicsConfig]")
{
    for (float chosen : {0.5f, 0.9f, 1.1f, 1.4f, 2.3f})
    {
        GraphicsConfig c;
        c.version = 0;
        c.gamma = chosen;

        CHECK(c.Migrate(60));
        CHECK(c.gamma == chosen);
        CHECK(c.version == GraphicsConfig::kVersion);
    }
}

TEST_CASE("GraphicsConfig: a versioned file is never migrated", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.version = GraphicsConfig::kVersion;
    c.gamma = 1.0f;

    CHECK_FALSE(c.Migrate(60));
    CHECK(c.gamma == 1.0f);
}

TEST_CASE("GraphicsConfig: a v1 gamma of 1.0 is the user's own", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.version = 1;
    c.gamma = 1.0f;

    REQUIRE(c.Migrate(60));
    CHECK(c.gamma == 1.0f);
    CHECK(c.version == GraphicsConfig::kVersion);
}

TEST_CASE("GraphicsConfig: a pre-v3 file carries forward the forced Ultra bundle", "[Settings][GraphicsConfig]")
{
    // Until v3, LoadAndApplyGraphicsConfig overwrote the tier rows with the Ultra
    // bundle on every boot, so a pre-v3 file's tier values were never what the player
    // saw.  Migration stamps what they DID see, so honouring the file from v3 on is
    // not a silent downgrade.
    GraphicsConfig c;
    c.version = 2;
    c.terrainDetail = GraphicsConfig::TierLow;
    c.objectLod = GraphicsConfig::TierLow;
    c.grassQuality = GraphicsConfig::TierOff;
    c.msaaSamples = 0;

    REQUIRE(c.Migrate(60));
    CHECK(c.version == GraphicsConfig::kVersion);
    CHECK(c.terrainDetail == GraphicsConfig::TierUltra);
    CHECK(c.objectLod == GraphicsConfig::TierUltra);
    CHECK(c.grassQuality == GraphicsConfig::TierUltra);
    CHECK(c.msaaSamples == 4);
}

TEST_CASE("GraphicsConfig: a v3 file keeps the tiers it was saved with", "[Settings][GraphicsConfig]")
{
    // The whole point of v3: from here on the Graphics page is authoritative.
    GraphicsConfig c;
    c.version = GraphicsConfig::kVersion;
    c.grassQuality = GraphicsConfig::TierOff;
    c.terrainDetail = GraphicsConfig::TierMedium;

    CHECK_FALSE(c.Migrate(60));
    CHECK(c.grassQuality == GraphicsConfig::TierOff);
    CHECK(c.terrainDetail == GraphicsConfig::TierMedium);
}

TEST_CASE("GraphicsConfig: a v2 Unlimited FPS cap survives the v3 bump", "[Settings][GraphicsConfig]")
{
    // fpsCap == 0 means "never set" only below v2.  The rule was unguarded while
    // kVersion was 2 (unreachable for a v2 file); bumping to 3 made it reachable, and
    // unguarded it would convert every deliberate Unlimited into a cap.
    GraphicsConfig c;
    c.version = 2;
    c.fpsCap = 0;

    REQUIRE(c.Migrate(60));
    CHECK(c.fpsCap == 0);
}

TEST_CASE("GraphicsConfig: a grass tier round-trips through the file", "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_grass_cfg.cfg").string();
    std::filesystem::remove(path);

    GraphicsConfig saved;
    saved.grassQuality = GraphicsConfig::TierLow;
    REQUIRE(saved.Save(path));

    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.grassQuality == GraphicsConfig::TierLow);

    std::filesystem::remove(path);
}

TEST_CASE("GraphicsConfig: the FPS cap rounds up to an allowed rate", "[Settings][GraphicsConfig]")
{
    CHECK(GraphicsConfig::FpsCapForRefreshRate(30) == 30);
    CHECK(GraphicsConfig::FpsCapForRefreshRate(60) == 60);
    CHECK(GraphicsConfig::FpsCapForRefreshRate(144) == 144);

    SECTION("a rate between two rows takes the higher one")
    {
        CHECK(GraphicsConfig::FpsCapForRefreshRate(75) == 90);
        CHECK(GraphicsConfig::FpsCapForRefreshRate(165) == 240);
        CHECK(GraphicsConfig::FpsCapForRefreshRate(50) == 60);
    }

    SECTION("an unreadable or very fast display still gets a bound")
    {
        CHECK(GraphicsConfig::FpsCapForRefreshRate(0) == 144);
        CHECK(GraphicsConfig::FpsCapForRefreshRate(-1) == 144);
        CHECK(GraphicsConfig::FpsCapForRefreshRate(360) == 240);
    }
}

TEST_CASE("GraphicsConfig: Migrate bounds a cap that was left Unlimited", "[Settings][GraphicsConfig]")
{
    for (int version : {0, 1})
    {
        INFO("from version " << version);
        GraphicsConfig c;
        c.version = version;
        c.fpsCap = 0;

        REQUIRE(c.Migrate(144));
        CHECK(c.fpsCap == 144);
        CHECK(c.version == GraphicsConfig::kVersion);
    }
}

TEST_CASE("GraphicsConfig: Migrate keeps an FPS cap the user chose", "[Settings][GraphicsConfig]")
{
    for (int chosen : {30, 60, 90, 120, 144, 240})
    {
        GraphicsConfig c;
        c.version = 0;
        c.fpsCap = chosen;

        REQUIRE(c.Migrate(60));
        CHECK(c.fpsCap == chosen);
    }
}

TEST_CASE("GraphicsConfig: Unlimited survives once the file is current", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.version = GraphicsConfig::kVersion;
    c.fpsCap = 0;

    CHECK_FALSE(c.Migrate(144));
    CHECK(c.fpsCap == 0);
}

TEST_CASE("GraphicsConfig: a file without a version reloads as version 0", "[Settings][GraphicsConfig]")
{
    const std::string path = TmpPath("graphics.cfg");
    GraphicsConfig saved;
    saved.LoadDefaults();
    REQUIRE(saved.Save(path));

    std::string text;
    {
        std::ifstream in(path);
        text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    }
    const std::string::size_type at = text.find("version=");
    REQUIRE(at != std::string::npos);
    text.erase(at, text.find('\n', at) - at + 1);
    {
        std::ofstream out(path, std::ios::trunc);
        out << text;
    }

    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.version == 0);
}

TEST_CASE("GraphicsConfig: Save then Load round-trips every field", "[Settings][GraphicsConfig]")
{
    const std::string path = TmpPath("roundtrip.cfg");
    std::filesystem::remove(path);

    GraphicsConfig src;
    src.qualityPreset = GraphicsConfig::PresetMedium;
    src.terrainDetail = GraphicsConfig::TierMedium;
    src.objectLod = GraphicsConfig::TierMedium;
    src.shadowQuality = GraphicsConfig::TierLow;
    src.particlesQuality = GraphicsConfig::TierLow;
    src.vsync = GraphicsConfig::VsyncAdaptive;
    src.fpsCap = 144;
    src.msaaSamples = 4;
    src.renderScale = 1.5f;
    src.alphaToCoverage = false;
    src.multitexturing = false;
    src.brightness = 1.2f;
    src.gamma = 0.9f;
    REQUIRE(src.Save(path));

    GraphicsConfig dst;
    REQUIRE(dst.Load(path));
    CHECK(dst.qualityPreset == src.qualityPreset);
    CHECK(dst.terrainDetail == src.terrainDetail);
    CHECK(dst.objectLod == src.objectLod);
    CHECK(dst.shadowQuality == src.shadowQuality);
    CHECK(dst.particlesQuality == src.particlesQuality);
    CHECK(dst.vsync == src.vsync);
    CHECK(dst.fpsCap == src.fpsCap);
    CHECK(dst.msaaSamples == src.msaaSamples);
    CHECK(dst.renderScale == src.renderScale);
    CHECK(dst.alphaToCoverage == src.alphaToCoverage);
    CHECK(dst.multitexturing == src.multitexturing);
    CHECK(dst.brightness == src.brightness);
    CHECK(dst.gamma == src.gamma);
}

// The dev panel's Foliage tab persists the tree version and the forest-floor / bark switches here,
// and GameApplication seeds them into the environment at boot (TreeSets::EnvFor). -1 = no override.
TEST_CASE("GraphicsConfig: the Foliage tab's restart switches round-trip", "[Settings][GraphicsConfig][dev]")
{
    GraphicsConfig fresh;
    CHECK(fresh.treeSet == -1);
    CHECK(fresh.forestGround == -1);
    CHECK(fresh.barkPom == -1);

    const std::string path = TmpPath("treeset.cfg");
    std::filesystem::remove(path);
    GraphicsConfig src;
    src.treeSet = Poseidon::TreeSets::kForestBlocks;
    src.forestGround = 0;
    src.undergrowth = 1;
    src.fabForest = 0;
    src.barkPom = 0;
    src.groveSingles = 0;
    REQUIRE(src.Save(path));
    GraphicsConfig dst;
    REQUIRE(dst.Load(path));
    CHECK(dst.treeSet == Poseidon::TreeSets::kForestBlocks);
    CHECK(dst.forestGround == 0);
    CHECK(dst.undergrowth == 1);
    CHECK(dst.fabForest == 0);
    CHECK(dst.barkPom == 0);
    CHECK(dst.groveSingles == 0);
    CHECK(fresh.groveSingles == -1);
}

TEST_CASE("TreeSets: every version pins a consistent environment", "[Settings][dev][trees]")
{
    using namespace Poseidon::TreeSets;
    EnvPin pins[4];
    CHECK(EnvFor(kPackDefault, pins) == 0);
    CHECK(EnvFor(kCount, pins) == 0);
    for (int set = 0; set < kCount; ++set)
    {
        INFO("set " << set << " " << Label(set));
        const int n = EnvFor(set, pins);
        REQUIRE(n > 0);
        REQUIRE(n <= 4);
        // the environment a set pins must read back as that set
        const auto value = [&](const char* name, bool fallback) {
            for (int i = 0; i < n; ++i)
                if (std::string(pins[i].name) == name)
                    return pins[i].value[0] == '1';
            return fallback;
        };
        const bool redirectsOff = [&] {
            for (int i = 0; i < n; ++i)
                if (std::string(pins[i].name) == "OP_HEDGES")
                    return pins[i].value[0] == '0';
            return false;
        }();
        CHECK(FromFlags(redirectsOff, value("OP_TREES", true), value("OP_FOREST_TREES", false),
                        value("OP_FAB_TREES", false), value("OP_GROVE_TREES", true)) == set);
    }
}

TEST_CASE("GraphicsConfig: Load on missing file returns false, leaves instance untouched", "[Settings][GraphicsConfig]")
{
    const std::string path = TmpPath("nope.cfg");
    std::filesystem::remove(path);
    GraphicsConfig c;
    c.fpsCap = 240;
    CHECK_FALSE(c.Load(path));
    CHECK(c.fpsCap == 240);
}

TEST_CASE("GraphicsConfig: PickPresetFromRam buckets correctly", "[Settings][GraphicsConfig]")
{
    // GFX-001: Ultra is the default, and autodetect only steps DOWN for a machine that
    // genuinely cannot hold the working set. The old ladder had a High band between 8 and
    // 16 GB and sent an unreadable RAM figure to High as well; both are gone deliberately,
    // so these two lines are the change and not a regression.
    using G = GraphicsConfig;
    CHECK(G::PickPresetFromRam(0) == G::PresetUltra);           // unknown → the default
    CHECK(G::PickPresetFromRam(2 * 1024) == G::PresetLow);      // 2 GB
    CHECK(G::PickPresetFromRam(4 * 1024 - 1) == G::PresetLow);  // just under 4 GB
    CHECK(G::PickPresetFromRam(4 * 1024) == G::PresetMedium);   // exact 4 GB
    CHECK(G::PickPresetFromRam(8 * 1024 - 1) == G::PresetMedium); // just under 8 GB
    CHECK(G::PickPresetFromRam(8 * 1024) == G::PresetUltra);    // exact 8 GB — no High band now
    CHECK(G::PickPresetFromRam(16 * 1024) == G::PresetUltra);   // exact 16 GB
    CHECK(G::PickPresetFromRam(32 * 1024) == G::PresetUltra);   // 32 GB
}

TEST_CASE("GraphicsConfig: ApplyPresetToTiers stamps tier rows from bundle", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    // Knock the tiers off-default so ApplyPreset has work to do.
    c.terrainDetail = GraphicsConfig::TierLow;
    c.shadowQuality = GraphicsConfig::TierOff;

    c.ApplyPresetToTiers(GraphicsConfig::PresetHigh);
    CHECK(c.terrainDetail == GraphicsConfig::TierHigh);
    CHECK(c.objectLod == GraphicsConfig::TierHigh);
    CHECK(c.shadowQuality == GraphicsConfig::TierMedium);
    CHECK(c.particlesQuality == GraphicsConfig::TierLow);
}

TEST_CASE("GraphicsConfig: ApplyPresetToTiers does NOT touch per-user knobs", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.vsync = GraphicsConfig::VsyncAdaptive;
    c.fpsCap = 60;
    c.brightness = 1.4f;
    c.gamma = 0.7f;

    c.ApplyPresetToTiers(GraphicsConfig::PresetLow);

    CHECK(c.vsync == GraphicsConfig::VsyncAdaptive);
    CHECK(c.fpsCap == 60);
    CHECK(c.brightness == 1.4f);
    CHECK(c.gamma == 0.7f);
}

TEST_CASE("GraphicsConfig: DerivePresetFromTiers returns matching preset", "[Settings][GraphicsConfig]")
{
    GraphicsConfig c;
    c.LoadDefaults();
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetUltra);

    c.ApplyPresetToTiers(GraphicsConfig::PresetLow);
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetLow);

    c.ApplyPresetToTiers(GraphicsConfig::PresetMedium);
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetMedium);
}

TEST_CASE("GraphicsConfig: DerivePresetFromTiers returns Custom when tiers diverge", "[Settings][GraphicsConfig]")
{
    // Touching one tier row should make the preset Custom.  This is
    // what drives the UI's "preset display drops to Custom on any
    // tier-row change" behaviour — it derives, doesn't snap.
    GraphicsConfig c;
    c.ApplyPresetToTiers(GraphicsConfig::PresetHigh);
    c.objectLod = GraphicsConfig::TierLow; // High preset has objectLod=High; mismatch
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetCustom);
}

TEST_CASE("GraphicsConfig: the manual terrain tier stays outside every preset", "[Settings][GraphicsConfig]")
{
    constexpr auto manualTerrainTier = GraphicsConfig::TierExtreme;
    FakeEnvironment env;
    GraphicsConfig c;

    c.terrainDetail = manualTerrainTier;
    CHECK_FALSE(c.Normalize(env));
    CHECK(c.terrainDetail == manualTerrainTier);
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetCustom);

    for (int value = GraphicsConfig::PresetLow; value <= GraphicsConfig::PresetUltra; ++value)
    {
        c.ApplyPresetToTiers(static_cast<GraphicsConfig::Preset>(value));
        CHECK(c.terrainDetail != manualTerrainTier);
    }

    c.objectLod = manualTerrainTier;
    c.shadowQuality = manualTerrainTier;
    c.particlesQuality = manualTerrainTier;
    REQUIRE(c.Normalize(env));
    CHECK(c.objectLod == GraphicsConfig::TierUltra);
    CHECK(c.shadowQuality == GraphicsConfig::TierHigh);
    CHECK(c.particlesQuality == GraphicsConfig::TierHigh);
    CHECK(Poseidon::TerrainGridForTier(manualTerrainTier) == 3.125f);
}

TEST_CASE("GraphicsConfig: Normalize is a no-op when every field is valid", "[Settings][GraphicsConfig]")
{
    FakeEnvironment env;
    GraphicsConfig c;
    c.LoadDefaults();
    CHECK_FALSE(c.Normalize(env));
}

TEST_CASE("GraphicsConfig: Normalize clamps out-of-range volumes / fps to allowed values", "[Settings][GraphicsConfig]")
{
    FakeEnvironment env;
    GraphicsConfig c;
    c.brightness = 5.0f; // far above 1.8
    c.gamma = 0.1f;      // below 0.5
    c.fpsCap = 75;       // not in {0,30,60,90,120,144,240}
    CHECK(c.Normalize(env));
    CHECK(c.brightness == 1.8f);
    CHECK(c.gamma == 0.5f);
    CHECK(c.fpsCap == 60); // 75 → nearest allowed = 60
}

TEST_CASE("GraphicsConfig: Normalize resets unknown tier values to per-row defaults", "[Settings][GraphicsConfig]")
{
    FakeEnvironment env;
    GraphicsConfig c;
    // Hand-edited file with bogus values.
    c.terrainDetail = static_cast<GraphicsConfig::Tier>(99);
    c.shadowQuality = static_cast<GraphicsConfig::Tier>(99);
    c.objectLod = static_cast<GraphicsConfig::Tier>(99);
    c.particlesQuality = static_cast<GraphicsConfig::Tier>(99);
    CHECK(c.Normalize(env));
    CHECK(c.terrainDetail == GraphicsConfig::TierUltra);
    CHECK(c.objectLod == GraphicsConfig::TierUltra);
    CHECK(c.shadowQuality == GraphicsConfig::TierHigh);
    CHECK(c.particlesQuality == GraphicsConfig::TierHigh);
}

TEST_CASE("GraphicsConfig: Off is valid for Shadow and Particles, NOT for Terrain or Object LOD",
          "[Settings][GraphicsConfig]")
{
    // Field invariant: "Off" is a meaningful state for Shadow /
    // Particles (those features can be entirely disabled) but not for
    // Terrain (the world has to render at some grid) or Object LOD
    // (entities have to render at some bias).  The Low preset's
    // bundle reflects this: shadows + particles Off, terrain Low,
    // objectLod Low.
    FakeEnvironment env;
    GraphicsConfig c;
    c.terrainDetail = GraphicsConfig::TierOff;
    c.objectLod = GraphicsConfig::TierOff;
    c.shadowQuality = GraphicsConfig::TierOff;    // legal
    c.particlesQuality = GraphicsConfig::TierOff; // legal
    CHECK(c.Normalize(env));
    CHECK(c.terrainDetail != GraphicsConfig::TierOff);
    CHECK(c.objectLod != GraphicsConfig::TierOff);
    CHECK(c.shadowQuality == GraphicsConfig::TierOff);
    CHECK(c.particlesQuality == GraphicsConfig::TierOff);
}

TEST_CASE("GraphicsConfig: Normalize on already-normalized values reports no change", "[Settings][GraphicsConfig]")
{
    FakeEnvironment env;
    GraphicsConfig c;
    c.fpsCap = 75;  // first Normalize snaps to 60
    c.gamma = 0.3f; // first Normalize clamps to 0.5
    c.Normalize(env);
    CHECK_FALSE(c.Normalize(env));
}

TEST_CASE("GraphicsConfig: Allowed FPS cap values pass through unchanged", "[Settings][GraphicsConfig]")
{
    // Iterate the allowed set explicitly so the snap-to-nearest logic
    // can't silently corrupt a legal value.
    FakeEnvironment env;
    for (int allowed : {0, 30, 60, 90, 120, 144, 240})
    {
        GraphicsConfig c;
        c.fpsCap = allowed;
        c.Normalize(env);
        CHECK(c.fpsCap == allowed);
    }
}

// REFLECT-001 R.5: the reflections tier.
TEST_CASE("GraphicsConfig: a reflections tier round-trips and joins the preset bundles", "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_reflect_cfg.cfg").string();
    std::filesystem::remove(path);

    GraphicsConfig saved;
    saved.reflectionQuality = GraphicsConfig::TierMedium;
    REQUIRE(saved.Save(path));
    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.reflectionQuality == GraphicsConfig::TierMedium);
    std::filesystem::remove(path);

    GraphicsConfig c;
    c.ApplyPresetToTiers(GraphicsConfig::PresetLow);
    CHECK(c.reflectionQuality == GraphicsConfig::TierLow);
    c.ApplyPresetToTiers(GraphicsConfig::PresetUltra);
    CHECK(c.reflectionQuality == GraphicsConfig::TierUltra);
    c.reflectionQuality = GraphicsConfig::TierOff;
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetCustom);
}

TEST_CASE("GraphicsConfig: a file without the reflections key takes its preset's value", "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_reflect_old_cfg.cfg").string();
    std::filesystem::remove(path);
    {
        // Written before the row existed: a High preset, no reflectionQuality key.
        std::ofstream f(path);
        f << "qualityPreset=2;\nversion=3;\n";
    }
    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.qualityPreset == GraphicsConfig::PresetHigh);
    CHECK(loaded.reflectionQuality == GraphicsConfig::TierHigh);
    std::filesystem::remove(path);
}

// PERF-EFFECTS: the screen-effects tier (Low or High).
TEST_CASE("GraphicsConfig: the effects tier round-trips, joins the preset bundles and accepts only Low/High",
          "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_effects_cfg.cfg").string();
    std::filesystem::remove(path);

    GraphicsConfig saved;
    saved.effectsQuality = GraphicsConfig::TierLow;
    REQUIRE(saved.Save(path));
    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.effectsQuality == GraphicsConfig::TierLow);
    std::filesystem::remove(path);

    GraphicsConfig c;
    CHECK(c.effectsQuality == GraphicsConfig::TierHigh);
    c.ApplyPresetToTiers(GraphicsConfig::PresetLow);
    CHECK(c.effectsQuality == GraphicsConfig::TierLow);
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetLow);
    c.ApplyPresetToTiers(GraphicsConfig::PresetMedium);
    CHECK(c.effectsQuality == GraphicsConfig::TierHigh);
    c.ApplyPresetToTiers(GraphicsConfig::PresetUltra);
    CHECK(c.effectsQuality == GraphicsConfig::TierHigh);
    c.effectsQuality = GraphicsConfig::TierLow;
    CHECK(c.DerivePresetFromTiers() == GraphicsConfig::PresetCustom);

    c.effectsQuality = GraphicsConfig::TierMedium;
    FakeEnvironment env;
    c.Normalize(env);
    CHECK(c.effectsQuality == GraphicsConfig::TierHigh);
}

TEST_CASE("GraphicsConfig: a file without the effects key takes its preset's value", "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_effects_old_cfg.cfg").string();
    std::filesystem::remove(path);
    {
        // Written before the row existed: the laptop's Low profile, no effectsQuality key.
        std::ofstream f(path);
        f << "qualityPreset=0;\nversion=3;\n";
    }
    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.qualityPreset == GraphicsConfig::PresetLow);
    CHECK(loaded.effectsQuality == GraphicsConfig::TierLow);
    std::filesystem::remove(path);
}

// DOF-GAMEPLAY: Cinematic by default (owner 2026-11-18), persisted, out-of-range values fall back to
// the default, not in the presets.
TEST_CASE("GraphicsConfig: depth of field defaults to cinematic and round-trips", "[Settings][GraphicsConfig]")
{
    const std::string path = (std::filesystem::temp_directory_path() / "poseidon_dof_cfg.cfg").string();
    std::filesystem::remove(path);
    GraphicsConfig c;
    CHECK(c.depthOfField == 2);
    c.LoadDefaults();
    CHECK(c.depthOfField == 2);
    c.depthOfField = 1;
    REQUIRE(c.Save(path));
    GraphicsConfig loaded;
    REQUIRE(loaded.Load(path));
    CHECK(loaded.depthOfField == 1);
    std::filesystem::remove(path);
    loaded.ApplyPresetToTiers(GraphicsConfig::PresetLow);
    CHECK(loaded.depthOfField == 1);
    loaded.depthOfField = 7;
    FakeEnvironment env;
    loaded.Normalize(env);
    CHECK(loaded.depthOfField == 2);
}

// v4: a v3 file's Off is the old default (Save writes every key), so it becomes Cinematic; a v3
// Subtle was chosen and stays; from v4 on a saved Off is honoured; a file without the key gets 2.
TEST_CASE("GraphicsConfig: Migrate to v4 makes cinematic depth of field the default", "[Settings][GraphicsConfig]")
{
    {
        GraphicsConfig c;
        c.version = 3;
        c.depthOfField = 0;
        c.grassQuality = GraphicsConfig::TierOff;
        REQUIRE(c.Migrate(60));
        CHECK(c.depthOfField == 2);
        CHECK(c.grassQuality == GraphicsConfig::TierOff); // v3 tiers are not touched
        CHECK(c.version == GraphicsConfig::kVersion);
    }
    {
        GraphicsConfig c;
        c.version = 3;
        c.depthOfField = 1;
        REQUIRE(c.Migrate(60));
        CHECK(c.depthOfField == 1);
    }
    {
        GraphicsConfig c;
        c.version = GraphicsConfig::kVersion;
        c.depthOfField = 0;
        CHECK_FALSE(c.Migrate(60));
        CHECK(c.depthOfField == 0);
    }
    {
        const std::string path = (std::filesystem::temp_directory_path() / "poseidon_dof_nokey.cfg").string();
        {
            std::ofstream f(path);
            f << "version=3;" << std::endl;
        }
        GraphicsConfig loaded;
        REQUIRE(loaded.Load(path));
        CHECK(loaded.depthOfField == 2);
        std::filesystem::remove(path);
    }
}

// UMBAU-E1: what the Shadow Quality row costs once POSEIDON_SHADOW_TIERS=1 gives it a meaning.
TEST_CASE("GraphicsApply: the shadow tiers keep the shipped look from High up and only get cheaper below",
          "[Settings][GraphicsConfig]")
{
    using Poseidon::ShadowCostForTier;
    // The Options row's highest label is High: High and Ultra must both be today's picture.
    for (const auto tier : {GraphicsConfig::TierHigh, GraphicsConfig::TierUltra})
    {
        CHECK(ShadowCostForTier(tier).distanceScale == 1.0f);
        CHECK(ShadowCostForTier(tier).resolution == 2048);
    }
    // Off never reaches the tuning (the scene switches shadows off): shipped values, like any unknown tier.
    CHECK(ShadowCostForTier(GraphicsConfig::TierOff).distanceScale == 1.0f);
    CHECK(ShadowCostForTier(GraphicsConfig::TierExtreme).distanceScale == 1.0f);
    // Below High the reach only shrinks and the map never grows.
    const auto medium = ShadowCostForTier(GraphicsConfig::TierMedium);
    const auto low = ShadowCostForTier(GraphicsConfig::TierLow);
    CHECK(medium.distanceScale < 1.0f);
    CHECK(low.distanceScale < medium.distanceScale);
    CHECK(low.distanceScale > 0.0f);
    CHECK(low.resolution <= medium.resolution);
    CHECK(medium.resolution <= 2048);
    // Sizes the renderer's Shadows tab offers.
    for (const auto tier : {GraphicsConfig::TierLow, GraphicsConfig::TierMedium, GraphicsConfig::TierHigh})
    {
        const int r = ShadowCostForTier(tier).resolution;
        CHECK((r == 512 || r == 1024 || r == 2048 || r == 4096));
    }
}
