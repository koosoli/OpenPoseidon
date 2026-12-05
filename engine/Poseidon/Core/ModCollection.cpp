#include <Poseidon/Core/ModCollection.hpp>
#include <Poseidon/Core/GroveCache.hpp>

#include <Poseidon/Foundation/Strings/LocaleCollate.hpp>
#include <Poseidon/IO/Filesystem/FileOps.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

namespace Poseidon
{
namespace
{
std::string LowerAscii(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// Read a top-level string field from <modDir>/mod.json, or "" if absent/unreadable.
std::string ReadModJsonString(const std::filesystem::path& modDir, const char* key)
{
    const std::filesystem::path metadata = modDir / "mod.json";
    std::error_code ec;
    if (!std::filesystem::exists(metadata, ec))
        return {};
    std::ifstream in(metadata, std::ios::binary);
    if (!in)
        return {};
    std::ostringstream buffer;
    buffer << in.rdbuf();
    cJSON* root = cJSON_Parse(buffer.str().c_str());
    std::string out;
    if (root != nullptr)
    {
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(root, key);
        if (cJSON_IsString(item) && item->valuestring != nullptr)
            out = item->valuestring;
        cJSON_Delete(root);
    }
    return out;
}

int64_t ReadModJsonInt64(const std::filesystem::path& modDir, const char* key, int64_t fallback)
{
    std::ifstream in(modDir / "mod.json", std::ios::binary);
    if (!in)
        return fallback;
    std::ostringstream buffer;
    buffer << in.rdbuf();
    cJSON* root = cJSON_Parse(buffer.str().c_str());
    int64_t out = fallback;
    if (root != nullptr)
    {
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(root, key);
        if (cJSON_IsNumber(item))
            out = static_cast<int64_t>(item->valuedouble);
        cJSON_Delete(root);
    }
    return out;
}

// Total size of every regular file under dir (recursive). Best-effort: I/O errors
// stop the walk and return what was summed so far.
int64_t DirSizeBytes(const std::filesystem::path& dir)
{
    std::error_code ec;
    int64_t total = 0;
    std::filesystem::recursive_directory_iterator it(dir, ec), end;
    for (; it != end; it.increment(ec))
    {
        if (ec)
            break;
        std::error_code fec;
        if (it->is_regular_file(fec))
            total += static_cast<int64_t>(it->file_size(fec));
    }
    return total;
}

// Display name: the mod.json "name" when present, else the folder name with a
// leading '@' (the OFP convention) trimmed for readability.
std::string ModDisplayName(const std::string& folder, const std::string& jsonName)
{
    if (!jsonName.empty())
        return jsonName;
    if (!folder.empty() && folder[0] == '@')
        return folder.substr(1);
    return folder;
}

// Last path component, verbatim (keeps the '@' and case). Handles both '/' and '\'
// regardless of host OS so a mount-path string round-trips identically everywhere
// (mount paths are native — '\' on Windows — but the unit tests pin both forms).
std::string FolderBasename(const std::string& path)
{
    std::string p = path;
    while (!p.empty() && (p.back() == '/' || p.back() == '\\'))
        p.pop_back();
    const std::size_t slash = p.find_last_of("/\\");
    return (slash == std::string::npos) ? p : p.substr(slash + 1);
}

std::string Trim(std::string s)
{
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
    s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
    return s;
}

std::string AbsoluteResolvedModPath(const std::filesystem::path& candidate)
{
    std::error_code ec;
    const std::string abs = std::filesystem::absolute(candidate, ec).string();

    char real[1024];
    if (ResolveFilePath(abs.c_str(), real, sizeof(real)) && LooksLikeMod(real))
        return real;

    if (LooksLikeMod(abs))
    {
        const std::filesystem::path canonical = std::filesystem::weakly_canonical(abs, ec);
        return canonical.empty() ? abs : canonical.string();
    }

    return {};
}

std::string JoinCandidatesForError(const std::vector<std::filesystem::path>& candidates)
{
    std::string out;
    std::error_code ec;
    for (const auto& candidate : candidates)
    {
        if (!out.empty())
            out += ", ";
        out += std::filesystem::absolute(candidate, ec).string();
    }
    return out;
}

bool ModMatchesToken(const Mod& mod, const std::string& token)
{
    const std::string key = LowerAscii(token);
    if (LowerAscii(mod.id) == key)
        return true;
    if (!mod.catalogId.empty() && LowerAscii(mod.catalogId) == key)
        return true;
    return ModId(mod.id) == ModId(token) || (!mod.catalogId.empty() && ModId(mod.catalogId) == ModId(token));
}

std::string ResolveFromRootByMetadata(const std::filesystem::path& root, const std::string& token)
{
    ModLoader loader;
    loader.AddRoot(root.string(), ModSource::Local);
    const ModCollection mods = loader.Load();
    const Mod* mod = mods.Find(token);
    return mod != nullptr ? mod->path : std::string();
}
} // namespace

bool LooksLikeMod(const std::string& dir)
{
    namespace fs = std::filesystem;
    // Classic engine roots plus the player-content roots the browsers scan additively; matched
    // case-insensitively, so the canonical names here recognize any casing on disk.
    constexpr const char* kModContentDirs[] = {"AddOns",     "Dta",       "Bin",         "Campaigns", "Missions",
                                               "MPMissions", "Templates", "SPTemplates", "Anims",     "Fonts"};
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; it != end; it.increment(ec))
    {
        if (ec)
            break;
        const std::string name = LowerAscii(it->path().filename().string());
        std::error_code mec;
        if (it->is_directory(mec))
        {
            for (const char* root : kModContentDirs)
            {
                if (name == LowerAscii(root))
                    return true;
            }
        }
        if (it->is_regular_file(mec) && name == "mod.json")
            return true;
    }
    return false;
}

AddonArchiveRootResolveResult ResolveAddonArchiveRootList(const std::string& archiveRoots,
                                                          const std::string& currentDir)
{
    namespace fs = std::filesystem;

    AddonArchiveRootResolveResult result;
    std::size_t start = 0;
    while (start <= archiveRoots.size())
    {
        const std::size_t end = archiveRoots.find(';', start);
        const std::string segment = Trim(archiveRoots.substr(start, end - start));
        if (segment.empty())
        {
            result.errors.emplace_back("empty --addon-root segment");
        }
        else
        {
            std::error_code ec;
            fs::path candidate(segment);
            if (candidate.is_relative())
                candidate = fs::path(currentDir) / candidate;
            candidate = fs::weakly_canonical(fs::absolute(candidate, ec), ec);

            bool hasPbo = false;
            if (fs::is_directory(candidate, ec))
            {
                for (fs::directory_iterator it(candidate, ec), finish; !ec && it != finish; it.increment(ec))
                {
                    std::error_code fileEc;
                    if (it->is_regular_file(fileEc) && LowerAscii(it->path().extension().string()) == ".pbo")
                    {
                        hasPbo = true;
                        break;
                    }
                }
            }

            if (!hasPbo)
                result.errors.emplace_back("'" + segment + "' is not a directory containing PBO archives");
            else
            {
                if (!result.mountPath.empty()) result.mountPath += ';';
                result.mountPath += candidate.string();
            }
        }

        if (end == std::string::npos) break;
        start = end + 1;
    }
    return result;
}

std::vector<Mod> ScanModsRoot(const std::string& root, ModSource source)
{
    namespace fs = std::filesystem;
    std::vector<Mod> mods;
    std::error_code ec;
    if (!fs::is_directory(root, ec))
        return mods;

    for (fs::directory_iterator it(root, ec), end; it != end; it.increment(ec))
    {
        if (ec)
            break;
        std::error_code dec;
        if (!it->is_directory(dec))
            continue;
        const std::string folder = it->path().filename().string();
        if (folder.empty() || !LooksLikeMod(it->path().string()))
            continue;

        Mod m;
        m.id = folder; // the folder name verbatim — any name, '@' optional
        m.catalogId = ReadModJsonString(it->path(), "modId");
        m.name = ModDisplayName(folder, ReadModJsonString(it->path(), "name"));
        m.version = ReadModJsonString(it->path(), "version");
        m.packageRevision = std::max<int64_t>(1, ReadModJsonInt64(it->path(), "packageRevision", 1));
        m.sha256 = ReadModJsonString(it->path(), "sha256");
        m.path = it->path().string();
        m.sizeBytes = DirSizeBytes(it->path());
        m.source = source;
        mods.push_back(std::move(m));
    }

    std::sort(mods.begin(), mods.end(),
              [](const Mod& a, const Mod& b) { return Foundation::CollateUtf8(a.name.c_str(), b.name.c_str()) < 0; });
    return mods;
}

void ModCollection::Add(Mod mod)
{
    _mods.push_back(std::move(mod));
}

bool ModCollection::Contains(const std::string& id) const
{
    return Find(id) != nullptr;
}

const Mod* ModCollection::Find(const std::string& id) const
{
    for (const Mod& m : _mods)
        if (ModMatchesToken(m, id))
            return &m;
    return nullptr;
}

std::string ModCollection::MountPath(const std::vector<std::string>& enabledIds) const
{
    std::string out;
    for (const std::string& id : enabledIds)
    {
        const Mod* m = Find(id);
        if (m == nullptr)
            continue;
        if (!out.empty())
            out += ';';
        out += m->path;
    }
    return out;
}

std::string ModCollection::MountPathForIds(const std::vector<ModId>& ids) const
{
    std::string out;
    for (const ModId& id : ids)
    {
        for (const Mod& m : _mods)
        {
            if (ModId(m.id) == id || (!m.catalogId.empty() && ModId(m.catalogId) == id))
            {
                if (!out.empty())
                    out += ';';
                out += m.path;
                break;
            }
        }
    }
    return out;
}

std::string ModCollection::FormatMountPath() const
{
    std::string out;
    for (const Mod& m : _mods)
    {
        if (!out.empty())
            out += ';';
        out += m.path;
    }
    return out;
}

std::string ModCollection::FormatNames() const
{
    std::string out;
    for (const Mod& m : _mods)
    {
        if (!out.empty())
            out += ';';
        out += !m.catalogId.empty() ? m.catalogId : m.id;
    }
    return out;
}

ModCollection ActiveModsFromMountPath(const std::string& mountPath)
{
    ModCollection col;
    std::stringstream ss(mountPath);
    std::string entry;
    while (std::getline(ss, entry, ';'))
    {
        if (entry.empty())
            continue;
        Mod m;
        m.id = FolderBasename(entry); // the folder name verbatim — the mod identity, 1:1
        m.catalogId = ReadModJsonString(std::filesystem::path(entry), "modId");
        m.name = ModDisplayName(m.id, ReadModJsonString(std::filesystem::path(entry), "name"));
        m.version = ReadModJsonString(std::filesystem::path(entry), "version");
        m.packageRevision = std::max<int64_t>(1, ReadModJsonInt64(std::filesystem::path(entry), "packageRevision", 1));
        m.sha256 = ReadModJsonString(std::filesystem::path(entry), "sha256");
        m.path = entry;
        col.Add(std::move(m));
    }
    return col;
}

DefaultContentResolveResult ResolveDefaultContentPacks(const std::string& gameDir,
                                                       const std::vector<std::string>& disabledIds,
                                                       const std::string& userMountPath)
{
    DefaultContentResolveResult result;
    struct Pack
    {
        const char* folder;
        const char* archive;
        // Engine feature content (materials, vehicle actions, swimming, Tidewater boat and
        // wildlife) lives in assets\Mods: the game is OpenPoseidon.exe + wgpu_renderer.dll + assets\
        // (owner, 2026-10-20). Maps stay in Mods. Each is still found in the other place, so an
        // install from before the move keeps working until the next deploy relocates it.
        bool feature;
    };
    static constexpr Pack packs[] = {{"@OP_VisualUpgrade", "op_ground_materials.pbo", true},
                                     {"@OP_VehicleActions", "op_jeep_actions.pbo", true},
                                     {"@OP_Swim", "swim.pbo", true}, // Sinkhole W3: swim moves (SWIM-W3-001)
                                     {"@OP_Conquest", "op_conquest.pbo", true}, // Conquest's wars (Game/Conquest)
                                     {"@OP_TidewaterBoat", "op_tidewater_boat.pbo", true}, // Tidewater's lobster boat
                                     {"@OP_TidewaterWildlife", "op_tidewater_wildlife.pbo", true}, // Tidewater's humpback
                                     {"@OP_ForestSound", "op_forest_sound.pbo", true}, // forest day ambience
                                     {"@OP_Thunder", "op_thunder.pbo", true}, // THUNDER-SOUND: real thunder recordings
                                     {"@OP_Battleship", "op_battleship.pbo", true}, // Conquest's warship
                                     {"@OP_Rifles", "op_rifles.pbo", true}, // better rifles, 3D iron sights
                                     {"@OP_Tanks", "op_tanks.pbo", true}, // better tank models, the retail levels kept
                                     {"@OP_Planes", "op_planes.pbo", true}, // better plane models, the retail levels kept
                                     // the F-16C (OP_F16) on the Su-25's levels, from our re-implementation of
                                     // SmartImposter's generator (MIT); WHOLE WORLD's jet start flies it
                                     {"@OP_Jet", "op_jet.pbo", true},
                                     // ROCKET-003 (MrDudeX): the VFX rocket launcher (OP_VFX_RocketLauncher), own
                                     // classes only; deployed since 2026-11-22 but not mounted without --mod until now
                                     {"@OP_VFXWeapons", "op_vfx_weapons.pbo", true},
                                     // W6 forest upgrade: own trees for the stock tree models, through its own
                                     // op_forest_upgrade\models.json (ModelCache ModelRedirect); entries opt-in
                                     {"@OP_ForestUpgrade", "op_forest_upgrade.pbo", true},
                                     // forest ground: Poly Haven's CC0 rocks, stumps and deadwood on the forest
                                     // floor, through op_forest_ground\models.json; entries on by default (OP_FOREST_GROUND=0 off)
                                     {"@OP_ForestGround", "op_forest_ground.pbo", true},
                                     // Quixel Megascans forest ground (Fab Standard License, compiled archive only,
                                     // content/fab-packs/fab-forest/LICENSE-FAB.md); entries on by default (OP_FAB_FOREST=0 off)
                                     {"@OP_FabForest", "op_fab_forest.pbo", true},
                                     // the Megaplants trees' form with our own leaf and bark (Fab Standard License,
                                     // compiled archive only, content/fab-packs/fab-trees/LICENSE-FAB.md); entries
                                     // opt-in (OP_FAB_TREES=1) until the owner has compared them
                                     {"@OP_FabTrees", "op_fab_trees.pbo", true},
                                     // FOREST-TREES: the forest blocks rebuilt from generated trees, through
                                     // op_forest_trees\models.json (loaded last, so it wins over the visual pack's
                                     // SW Vegetation blocks); entries on by default (OP_FOREST_TREES=0 off). It was
                                     // deployed but missing here until 2026-11-08, so it never mounted without --mod.
                                     {"@OP_ForestTrees", "op_forest_trees.pbo", true},
                                     // GROVE-TREES: the forest blocks as Grove Studio trees (generated outside the
                                     // repo, staged by scripts/Stage-GroveTrees.ps1); on by default since 2026-11-15
                                     // (OP_GROVE_TREES=0 off). Loaded after @OP_ForestTrees, so it wins for the blocks.
                                     {"@OP_GroveTrees", "op_grove_trees.pbo", true},
                                     // GROVE-SINGLES: the single trees and bushes as Grove Studio trees (a separate
                                     // pack, scripts/Stage-GroveSingles.ps1); on by default (OP_GROVE_SINGLES=0 off).
                                     {"@OP_GroveSingles", "op_grove_singles.pbo", true},
                                     // Megascans cliff, moor, peat and road surfaces (Fab Standard License, compiled archive
                                     // only, content/fab-packs/fab-ground/LICENSE-FAB.md); opt-in: WGR_FAB_GROUND=1 merges its
                                     // ground_pbr.json over the CC0 catalog, WGR_ROAD_PBR=2 takes its road textures
                                     {"@OP_FabGround", "op_fab_ground.pbo", true},
                                     // Megascans building textures (brick pier, ruin brickwork, clay roof, stone, planks, concrete,
                                     // plaster, corrugated metal) with normals + parallax; Fab Standard License, compiled archive only
                                     // (content/fab-packs/fab-buildings/LICENSE-FAB.md); default since 2026-11-24 (owner),
                                     // WGR_TEX_UPGRADE_BUILDINGS_FAB=0 keeps the retail textures
                                     {"@OP_FabBuildings", "op_fab_buildings.pbo", true},
                                     // ROOF-RELIEF: the retail roofs with relief derived from their own tile outlines
                                     // (APL-SA, built by Deploy.ps1 from the player's retail install; never shipped
                                     // in dist/assets); mounted when present (WGR_ROOF_RELIEF=0 keeps flat roofs)
                                     {"@OP_RetailHD", "op_retail_hd.pbo", true},
                                     {"@OP_Fusion", "fusion_ofp.pbo", false},
                                     {"@OP_Showcase", "showcase_lab.pbo", false},
                                     {"@OP_SizeProbe", "fusion_size_probe.pbo", false}};
    const ModCollection users = ActiveModsFromMountPath(userMountPath);
    for (const Pack& pack : packs)
    {
        const std::string id = pack.folder;
        const auto report = [&](const char* reason) { result.diagnostics.push_back(id + ": " + reason); };
        if (std::any_of(disabledIds.begin(), disabledIds.end(),
                        [&](const std::string& disabled) { return LowerAscii(disabled) == LowerAscii(id); }))
        {
            report("disabled; using original content");
            continue;
        }
        // Do not silently shadow an explicitly selected mod with the same identity.
        if (users.Contains(id))
        {
            report("explicit user mod owns this identity; automatic mount skipped");
            continue;
        }
        // Two content roots, in order: a feature pack's home is assets\Mods, a map's is Mods.
        // Never the obsolete game-root location.
        const std::filesystem::path assetsPath = std::filesystem::path(gameDir) / "assets" / "Mods" / pack.folder;
        const std::filesystem::path modsPath = std::filesystem::path(gameDir) / "Mods" / pack.folder;
        // GROVE-INGAME-GEN: a Grove pack the game generated (GroveCache, the player's cache) wins over a staged or
        // downloaded copy in assets\Mods, which stays the fallback.
        const std::string generated = GroveCache::CompletePackDir(gameDir, pack.folder);
        std::string path = generated.empty() ? std::string() : AbsoluteResolvedModPath(generated);
        if (!path.empty())
            report("generated by this game (Grove cache)");
        else if (GroveCache::PackPending(gameDir, pack.folder))
        {
            report("generated at the first loading screen, then mounted (a staged copy is the fallback)");
            continue;
        }
        if (path.empty())
            path = AbsoluteResolvedModPath(pack.feature ? assetsPath : modsPath);
        if (path.empty())
            path = AbsoluteResolvedModPath(pack.feature ? modsPath : assetsPath);
        if (path.empty())
        {
            report("not installed; using original content");
            continue;
        }
        if (ReadModJsonString(path, "defaultContentApi") != "1")
        {
            report("missing or incompatible defaultContentApi (expected string 1); using original content");
            continue;
        }
        if (ReadModJsonString(path, "version").empty())
        {
            report("missing package version; using original content");
            continue;
        }
        const auto candidate = std::filesystem::path(path) / "AddOns" / pack.archive;
        std::error_code ec;
        const std::string absolute = std::filesystem::absolute(candidate, ec).string();
        char resolved[4096];
        if (ec || !ResolveFilePath(absolute.c_str(), resolved, sizeof(resolved)) ||
            !std::filesystem::is_regular_file(resolved, ec) || ec ||
            std::filesystem::file_size(resolved, ec) == 0 || ec)
        {
            report("required archive missing or empty; using original content");
            continue;
        }
        if (!result.mountPath.empty())
            result.mountPath += ';';
        result.mountPath += path;
        report("compatible package found (archive contents still validated by the existing loader)");
    }
    return result;
}

ModPathResolveResult ResolveModPathList(const ModPathResolveRequest& request)
{
    ModPathResolveResult result;

    std::istringstream ss(request.modPaths);
    std::string segment;
    while (std::getline(ss, segment, ';'))
    {
        segment = Trim(segment);
        if (segment.empty())
            continue;

        const std::filesystem::path requested(segment);
        std::vector<std::filesystem::path> candidates;

        if (requested.is_absolute())
        {
            candidates.push_back(requested);
        }
        else if (!request.explicitModsDir.empty())
        {
            candidates.push_back(std::filesystem::path(request.explicitModsDir) / requested);
        }
        else
        {
            candidates.push_back(std::filesystem::path(request.currentDir.empty() ? "." : request.currentDir) /
                                 requested);
            if (!request.gameDir.empty())
                candidates.push_back(std::filesystem::path(request.gameDir) / requested);
            if (!request.managedModsDir.empty())
                candidates.push_back(std::filesystem::path(request.managedModsDir) / requested);
        }

        std::string resolved;
        for (const auto& candidate : candidates)
        {
            resolved = AbsoluteResolvedModPath(candidate);
            if (!resolved.empty())
                break;
        }

        if (resolved.empty() && !requested.is_absolute())
        {
            std::vector<std::filesystem::path> roots;
            if (!request.explicitModsDir.empty())
                roots.push_back(request.explicitModsDir);
            else
            {
                roots.push_back(request.currentDir.empty() ? "." : request.currentDir);
                if (!request.gameDir.empty())
                    roots.push_back(request.gameDir);
                if (!request.managedModsDir.empty())
                    roots.push_back(request.managedModsDir);
            }
            for (const auto& root : roots)
            {
                resolved = ResolveFromRootByMetadata(root, segment);
                if (!resolved.empty())
                    break;
            }
        }

        if (resolved.empty())
        {
            result.errors.push_back("Mod '" + segment + "' was not found or is not a valid mod. Checked: " +
                                    JoinCandidatesForError(candidates));
            continue;
        }

        if (!result.mountPath.empty())
            result.mountPath += ';';
        result.mountPath += resolved;
    }

    return result;
}

void ModLoader::AddRoot(std::string path, ModSource source)
{
    _roots.push_back({std::move(path), source});
}

ModCollection ModLoader::Load() const
{
    ModCollection col;
    for (const Root& r : _roots)
    {
        for (Mod& m : ScanModsRoot(r.path, r.source))
        {
            if (!col.Contains(m.id))
                col.Add(std::move(m));
        }
    }
    return col;
}
} // namespace Poseidon
