#pragma once

#include <Poseidon/World/Model/Model.hpp>
#include <cstdint>
#include <string>
#include <map>
#include <memory>
#include <vector>

namespace Poseidon {

class ModelCompressedSourceBirth;
struct BankReadRequest;

namespace Model {
    struct Model;
}

class ModelCache {
public:
    ModelCache() = default;
    ~ModelCache() = default;

    ModelCache(const ModelCache&) = delete;
    ModelCache& operator=(const ModelCache&) = delete;

    // Optional receipt is published only for a selected cold FileServer buffer
    // that carried its own one-shot compressed archive birth through a fresh
    // parser run. Cache hits, loose files and ordinary model loads leave it empty.
    std::shared_ptr<Model::Model> load(
        const std::string& filePath,
        std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth = nullptr);

    // Read, parse and compile ONE LOOSE FILE (std::ifstream on `filePath` as given), and
    // nothing else: no ModelCache instance, no GFileServer, no PBO banks, no engine globals.
    //
    // This is the piece of `load` that is safe to call from a thread that is not the main
    // thread, and it is split out for exactly that reason (Landscape's asynchronous streamed
    // object admission, ObjectStreamPrepare.cpp). Everything it touches is std:: or the
    // header-only P3D readers (ODOLLoader / MLODLoader / P3DFormatDetector / Model::compile),
    // which hold no static state; the global heap is MemHeapLocked and spdlog is thread-safe.
    // GFileServer (FileServerST) and QFBank are NOT on that list -- FileCache keeps an unlocked
    // MRU array -- so a file that only exists inside a PBO is refused here (`*opened == false`)
    // and the caller must fall back to `load` on the main thread.
    //
    // Returns null on any failure; `*opened` says whether the file could be opened at all
    // (false = not a loose file, i.e. try the file server), `*error` names the parse failure.
    static std::shared_ptr<Model::Model> LoadLooseFile(const std::string& filePath, std::string* error,
                                                       bool* opened);

    // Pure parser entry for an owned worker read. Does not access the VFS or
    // mutable derived-cache statistics; sourcePath retains material resolution.
    static std::shared_ptr<Model::Model> LoadOwnedBytes(const char* data, size_t size,
                                                       const std::string& sourcePath, std::string& error);

    /// LOAD-PREPARSE: the bytes `load(name)` would parse, read the way it reads them -- the
    /// model redirect applied, a loose file first, else the file server -- and nothing parsed.
    /// MAIN THREAD ONLY (the file server is). `resolvedPath` is what `load` hands the parser as
    /// its source path. False when no file answers. Pair with LoadOwnedBytes on a worker.
    static bool ReadSourceBytes(const std::string& name, std::vector<char>& out, std::string& resolvedPath);

    /// LOAD-PREPARSE v2: where ReadSourceBytes would read `name` from, captured so a WORKER can read it
    /// (MAIN THREAD ONLY to call; the read itself is thread-safe). Same order as ReadSourceBytes: a loose
    /// file first (`looseFile` set, `bankRead` untouched), else an uncompressed member of the bank the
    /// file server would open (`bankRead` set, `decodedBytes` its Cprs size or 0; DecodeBankMember reads it,
    /// on any thread). False when neither applies (a patched or encrypted member, no bank): the caller
    /// reads it with ReadSourceBytes on the main thread, as before.
    static bool CaptureSourceRead(const std::string& name, std::string& resolvedPath, bool& looseFile,
                                  BankReadRequest& bankRead, uint32_t& decodedBytes);

    /// RFG-097: a loader for names no file or PBO answers -- a natively mounted Reforger
    /// `.xob`, built through the same converter the world loader uses. Installed by the
    /// native world loader while its archives are mounted; null otherwise. Consulted by
    /// `loadFromFile` only after the loose-file and PBO paths have both declined.
    using ExternalLoader = std::shared_ptr<Model::Model> (*)(const std::string& path, std::string& why);
    static void SetExternalLoader(ExternalLoader loader);
    static ExternalLoader GetExternalLoader();

    /// The visual pack's geometry variants of a redirected stock model (models.json "variants"):
    /// the name a placement at world (x, z) should load -- `name` itself for variant 0, else the
    /// name with `_op<k>` before its extension, which only the redirect answers. The choice is a
    /// hash of the position, so every machine (and every reload) picks the same variant. Returns
    /// `name` unchanged when the model has no variants or the redirects are off.
    static std::string VariantFor(const char* name, float x, float z);

    /// FOREST-MIX: the stock model a geometry variant name (`<stock>_op<k>`, from VariantFor) stands for, as the
    /// manifest spells it; `name` unchanged when it is no variant. For lookups keyed by the stock name (config
    /// classes) that a variant must still answer.
    static std::string StockNameOf(const char* name);

    /// True when `name` is answered by a pack's model redirect (models.json "model" or a "variants" entry) rather than
    /// by a file of its own. A geometry variant name (`<stock>_op<k>`) exists ONLY as a redirect, so a caller that
    /// opens `name` directly -- not through ModelCache::load -- must ask this first.
    static bool IsRedirected(const char* name);

    /// A pack's ground scatter around a stock model (models.json "scatter", @OP_ForestGround): small
    /// objects the world loader places on the terrain inside that model's footprint, each its own
    /// object with its own LODs (Landscape::PlaceGroundScatter, GroundScatter.cpp).
    ///
    /// One SET is `count` anchor pieces inside the footprint (minus `margin`), at least `spacing`
    /// metres from every other anchor of the same set (across owners too), plus `edgeCount` more
    /// along each side of the footprint that borders open ground (no forest model beyond it --
    /// a forest edge or a clearing), from `edgeBand` metres inside to `edgeOutside` metres outside.
    /// Roads (ScatterRole 2) are kept `roadClear` metres clear; `roadCount` more pieces per road
    /// segment crossing the footprint go between `roadClear` and `roadBand` metres beyond its edge.
    /// Interior pieces are picked by `weight`, edge/roadside ones by `edgeWeight` (blended by how
    /// close to the open side). An anchor with a cluster spawns satellites around it (the pieces
    /// carrying one of its cluster tags), so debris lies in groups: a log with rocks and branches.
    struct ScatterPiece
    {
        std::string model;
        float weight = 1.0f;
        float edgeWeight = 1.0f;
        float sink = 0.0f;
        float scaleMin = 1.0f;
        float scaleMax = 1.0f;
        float tilt = 1.0f; ///< 1 = lies on the slope, 0 = stands upright (plants)
        int clusterMin = 0;
        int clusterMax = 0;
        float clusterRadiusMin = 0.6f;
        float clusterRadiusMax = 2.5f;
        std::vector<std::string> clusterTags;
        std::vector<std::string> tags;
    };
    struct Scatter
    {
        int count = 0;
        int edgeCount = 0;
        int roadCount = 0;
        float spacing = 5.0f;
        float margin = 2.0f;
        float edgeBand = 8.0f;
        float edgeOutside = 3.0f;
        float roadClear = 0.0f;
        float roadBand = 0.0f;
        std::string name;
        std::vector<ScatterPiece> pieces;
    };
    /// The scatter sets for a stock model, or null (none, or its packs' opt-in variables are not set).
    /// Several packs scattering on one model add their sets up.
    static const std::vector<Scatter>* ScatterFor(const char* name);
    /// What a world object is to the scatter: 1 = forest (a footprint that is not open ground:
    /// the scatter owners and the manifests' "scatter_forest" models), 2 = road (a manifest's
    /// "scatter_roads" name fragments), 0 = neither.
    static int ScatterRole(const char* name);

    /// A models.json "optin" variable as the redirects resolve it: the environment's value when set
    /// ("1" = on), else the built-in default (OP_TREES, the forest ground: on; the rest: off).
    static bool OptInEnabled(const char* name);
    /// OP_HEDGES=0: every pack model redirect is off (stock OFP models throughout).
    static bool RedirectsDisabled();
    /// Whether a pack manifest (e.g. "op_fab_trees\models.json") is mounted, i.e. its pack is installed.
    static bool ManifestMounted(const char* manifest);
    /// GROVE-INGAME-GEN: forget the redirects read so far, so the next lookup reads every mounted manifest again
    /// (a pack mounted after start-up, e.g. the Grove trees generated on the first start). Models already loaded
    /// keep what they were loaded as.
    static void ReloadRedirects();

    bool isLoaded(const std::string& filePath) const;

    std::shared_ptr<Model::Model> get(const std::string& filePath) const;

    bool unload(const std::string& filePath);

    void clear();

    size_t size() const { return _cache.size(); }

    struct Stats {
        size_t totalLoads = 0;
        size_t cacheHits = 0;
        size_t cacheMisses = 0;
        size_t loadFailures = 0;
        size_t cachedModels = 0;
    };

    Stats getStats() const { return _stats; }
    void resetStats() { _stats = Stats{0, 0, 0, 0, _cache.size()}; }

    // Why the most recent load returned null. The readers throw messages that name
    // the exact constraint a file broke -- the revision, the field, the boundary it
    // missed -- and loadFromFile used to discard all of it in a catch(...), so every
    // failure reached the caller as an indistinguishable nullptr. Keeping it is what
    // makes an unsupported revision, a malformed file and a missing file three
    // different reports instead of one.
    const std::string& lastError() const { return _lastError; }

private:
    std::string normalizePath(const std::string& path) const;

    std::shared_ptr<Model::Model> loadFromFile(
        const std::string& filePath,
        std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth);

    std::shared_ptr<Model::Model> loadFromFileServer(
        const std::string& filePath,
        std::shared_ptr<const ModelCompressedSourceBirth>* sourceBirth);

    std::map<std::string, std::shared_ptr<Model::Model>> _cache;
    mutable Stats _stats;
    std::string _lastError;
};

} // namespace Poseidon

