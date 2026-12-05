// LOAD-PREPARSE v2 (2026-11-28): OFP world load parses and converts its MLOD models on the task pool.
//
// Why. Landscape::LoadOptimized's object loop loads every distinct model on the main thread as its
// first placement asks for it. On OFP Everon with the Grove trees that was ~9.4 s of an 18 s
// Landscape::LoadData (98 "Slow sync shape load" rows: parse 5.1 s, adapt 4.3 s; one Grove tree
// MLOD is 140 k triangles, ~90 ms to parse and ~35 ms to convert).
//
// The first version (1232c573c) was switched off on 2026-11-18 for "254x FastAlloc chunk header
// corrupted" per Everon load. The cause was not the allocator (FastAlloc locks per pool and its
// registry is locked since 2026-08-31): Grove's forest blocks are MLODs whose `proxy:` selections
// name the Grove trees, and the MLOD conversion runs LODShape::ScanProxies, which calls
// NewProxyObject -> Shapes.New -> NewObject. On a worker that is the ShapeBank, the object
// factory and the config banks entered from many threads at once -- the same tree was
// "Slow sync shape load"-ed twice within 2 ms in those logs. Here such a model is never converted
// on a worker: its children are prefetched first, and it is converted on the main thread from its
// pre-parsed IR, where ScanProxies finds every child resident.
//
// What runs where (the same split as the native Reforger load's ConvertModelsOnPool and the
// streamed admission): the file read, the bank tables and the install are main thread; the parse
// (ModelCache::LoadOwnedBytes) and the tables-mode conversion (convertToLODShape, finishTail=false)
// run on workers. The read of chunk k+1 overlaps the parse of chunk k.
#include <Poseidon/World/Terrain/LoadPreparse.hpp>

#include <Poseidon/Core/TaskPool.hpp>
#include <Poseidon/Foundation/Logging/Logging.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp> // BankReadRequest: a bank member a worker can read // GetShapeName: the name ScanProxies' NewProxyObject loads
#include <Poseidon/World/Model/Model.hpp>
#include <Poseidon/World/Model/ModelCache.hpp>
#include <Poseidon/World/Model/ShapeAdapter.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace Poseidon
{
namespace
{
using Clock = std::chrono::steady_clock;
double Ms(Clock::time_point a, Clock::time_point b) { return std::chrono::duration<double, std::milli>(b - a).count(); }

struct Job
{
    std::string name;
    std::string path;
    // How the worker gets the bytes: a loose file, a captured bank member, or already read here (`bytes`).
    enum class Source : uint8_t { Bytes, Loose, Bank } source = Source::Bytes;
    BankReadRequest bankRead;
    uint32_t decodedBytes = 0; // Cprs member: its decoded size (0 = stored)
    std::vector<char> bytes;
    std::vector<char> verifyBytes; // POSEIDON_LOAD_PREPARSE_WORKER_READ=verify: the main-thread read, compared
    int8_t verified = -1;          // -1 not checked, 0 differs, 1 identical
    std::shared_ptr<Model::Model> model;
    Model::ShapeAdapter::AdapterBankTables tables;
    LODShapeWithShadow* shape = nullptr;
    bool convert = false;
};

struct Stats
{
    size_t readBytes = 0, mlod = 0, leaves = 0, parents = 0, installed = 0, children = 0, workerReads = 0, mainReads = 0;
    size_t verifiedSame = 0, verifiedDiff = 0;
    double readMs = 0, parseWaitMs = 0, tablesMs = 0, convertMs = 0, installMs = 0, parentMs = 0;
};

// The bank's key for `name`: what ShapeBank::NewFromModel names the shape from (sourcePath).
std::string BankLow(const std::string& name)
{
    std::string low = name.substr(0, 127);
    for (char& c : low)
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    return low;
}

bool AllSp3x(const Model::Model& model)
{
    for (const auto& lod : model.lodLevels)
        if (lod.sourceEncoding != "SP3X")
            return false;
    return true;
}

// The models LODShape::ScanProxies would load for this IR: one per `proxy:` selection, named the
// way NewProxyObject names it. Only a prefetch list -- a name that differs from what ScanProxies
// asks for just loads the ordinary way, inside the parent's conversion.
bool ProxyChildren(const Model::Model& model, std::vector<std::string>& out)
{
    bool any = false;
    for (const auto& lod : model.lodLevels)
    {
        for (const auto& sel : lod.mesh.selections)
        {
            if (sel.name.size() <= 6 || std::strncmp(sel.name.c_str(), "proxy:", 6) != 0)
                continue;
            any = true;
            std::string shapeName = sel.name.substr(6);
            const size_t dot = shapeName.find('.');
            if (dot != std::string::npos)
                shapeName.resize(dot);
            if (!shapeName.empty())
                out.emplace_back(static_cast<const char*>(GetShapeName(RString(shapeName.c_str()))));
        }
        any = any || !lod.mesh.proxies.empty();
    }
    return any;
}

// A fire-and-forget batch on the pool that the main thread can wait for while doing other work.
struct Latch
{
    std::mutex m;
    std::condition_variable cv;
    size_t pending = 0;
    void Done()
    {
        std::lock_guard<std::mutex> lock(m);
        if (--pending == 0)
            cv.notify_all();
    }
    void Wait()
    {
        std::unique_lock<std::mutex> lock(m);
        cv.wait(lock, [&] { return pending == 0; });
    }
};

void SubmitParse(TaskPool& pool, std::vector<Job>& jobs, Latch& latch)
{
    {
        std::lock_guard<std::mutex> lock(latch.m);
        latch.pending = jobs.size();
    }
    for (Job& job : jobs)
    {
        Job* j = &job;
        Latch* l = &latch;
        pool.Submit(
            [j, l]
            {
                std::string error;
                try
                {
                    bool ok = j->source == Job::Source::Bytes;
                    if (j->source == Job::Source::Bank)
                        ok = DecodeBankMember(j->bankRead, j->decodedBytes, j->bytes);
                    else if (j->source == Job::Source::Loose)
                    {
                        std::ifstream in(j->path, std::ios::binary | std::ios::ate);
                        const std::streamoff length = in ? std::streamoff(in.tellg()) : std::streamoff(0);
                        if (length > 8)
                        {
                            j->bytes.resize(static_cast<size_t>(length));
                            in.seekg(0);
                            ok = bool(in.read(j->bytes.data(), length));
                        }
                    }
                    if (ok && !j->verifyBytes.empty())
                    {
                        j->verified = j->verifyBytes == j->bytes ? 1 : 0;
                        std::vector<char>().swap(j->verifyBytes);
                    }
                    // MLOD only (ODOL and anything else load in the loop exactly as before)
                    if (ok && j->bytes.size() >= 8 && std::memcmp(j->bytes.data(), "MLOD", 4) == 0)
                        j->model = ModelCache::LoadOwnedBytes(j->bytes.data(), j->bytes.size(), j->path, error);
                }
                catch (...)
                {
                    j->model.reset();
                }
                std::vector<char>().swap(j->bytes);
                l->Done();
            });
    }
}

// Where the source bytes of names[from, to) come from, decided on this thread (ModelCache::CaptureSourceRead: a
// loose file or an uncompressed bank member, read by the worker); anything else is read here, as before, and
// skipped unless it is an MLOD (ODOL carries a source birth only the main-thread read can take).
std::vector<Job> ReadChunk(const std::vector<std::string>& names, size_t from, size_t to, Stats& st)
{
    static const char* const workerReadMode = std::getenv("POSEIDON_LOAD_PREPARSE_WORKER_READ");
    static const bool workerReads = !(workerReadMode && workerReadMode[0] == '0');
    static const bool verifyReads = workerReadMode && std::strcmp(workerReadMode, "verify") == 0;
    std::vector<Job> jobs;
    for (size_t n = from; n < to; ++n)
    {
        if (Shapes.Find(names[n].c_str(), false, true) != nullptr)
            continue;
        Job job;
        job.name = names[n];
        bool loose = false;
        if (workerReads && ModelCache::CaptureSourceRead(job.name, job.path, loose, job.bankRead, job.decodedBytes))
        {
            job.source = loose ? Job::Source::Loose : Job::Source::Bank;
            if (verifyReads)
            {
                std::string unused;
                ModelCache::ReadSourceBytes(job.name, job.verifyBytes, unused);
                if (job.verifyBytes.empty())
                    job.verifyBytes.push_back(0); // "no main-thread answer" still compares as a difference
            }
            st.readBytes += loose ? 0 : (job.decodedBytes ? job.decodedBytes : job.bankRead.bytes);
            ++st.workerReads;
        }
        else
        {
            if (!ModelCache::ReadSourceBytes(job.name, job.bytes, job.path) || job.bytes.size() < 8 ||
                std::memcmp(job.bytes.data(), "MLOD", 4) != 0)
                continue;
            st.readBytes += job.bytes.size();
            ++st.mainReads;
        }
        jobs.push_back(std::move(job));
    }
    return jobs;
}

struct Parent
{
    std::string name;
    std::shared_ptr<Model::Model> model;
};

// One pass over `names`: leaves are converted on the pool and installed; parents (proxy owners) are kept with
// their IR for the caller, their proxy children appended to `children`.
void RunPass(TaskPool& pool, const std::vector<std::string>& names, Stats& st, std::vector<Parent>& parents,
             std::vector<std::string>& children)
{
    constexpr size_t kChunk = 32; // a Grove tree MLOD is 20-60 MB: a few dozen alive at once, not the world
    if (names.empty())
        return;
    auto tRead = Clock::now();
    std::vector<Job> cur = ReadChunk(names, 0, std::min(kChunk, names.size()), st);
    st.readMs += Ms(tRead, Clock::now());
    for (size_t chunk = 0; chunk < names.size(); chunk += kChunk)
    {
        Latch latch;
        SubmitParse(pool, cur, latch);
        // The next chunk's read overlaps this chunk's parse. (Its Shapes.Find runs before this chunk is
        // installed: a name in both chunks is impossible -- `names` is distinct.)
        std::vector<Job> next;
        tRead = Clock::now();
        if (chunk + kChunk < names.size())
            next = ReadChunk(names, chunk + kChunk, std::min(chunk + 2 * kChunk, names.size()), st);
        const auto tReadEnd = Clock::now();
        st.readMs += Ms(tRead, tReadEnd);
        latch.Wait();
        const auto tParsed = Clock::now();
        st.parseWaitMs += Ms(tReadEnd, tParsed);

        for (Job& job : cur)
        {
            if (job.verified == 1)
                ++st.verifiedSame;
            else if (job.verified == 0)
            {
                ++st.verifiedDiff;
                LOG_WARN(World, "LOAD-PREPARSE verify: worker read of {} differs from the main-thread read", job.name);
            }
            Model::Model* model = job.model.get();
            st.mlod += model != nullptr;
            if (!model || model->sourceFormat != "MLOD" || model->lodLevels.empty() || AllSp3x(*model))
            {
                job.model.reset(); // the legacy loader (or the ordinary path) reads it itself, as before
                continue;
            }
            model->sourcePath = BankLow(job.name);
            if (ProxyChildren(*model, children))
            {
                parents.push_back({job.name, std::move(job.model)});
                ++st.parents;
                continue;
            }
            Model::ShapeAdapter::BuildAdapterBankTables(*model, job.tables);
            job.convert = true;
            ++st.leaves;
        }
        const auto tTables = Clock::now();
        st.tablesMs += Ms(tParsed, tTables);
        pool.ParallelFor(static_cast<uint32_t>(cur.size()),
                         [&](uint32_t start, uint32_t end)
                         {
                             for (uint32_t i = start; i < end; ++i)
                             {
                                 if (!cur[i].convert)
                                     continue;
                                 try
                                 {
                                     cur[i].shape = Model::ShapeAdapter::convertToLODShape(
                                         *cur[i].model, false, &cur[i].tables, /*finishTail=*/false);
                                 }
                                 catch (...)
                                 {
                                     cur[i].shape = nullptr;
                                 }
                             }
                         });
        const auto tConvert = Clock::now();
        st.convertMs += Ms(tTables, tConvert);
        for (Job& job : cur)
        {
            if (!job.convert || job.shape == nullptr)
                continue; // the loop loads it the ordinary way
            if (Shapes.NewFromModel(job.name.c_str(), false, true, std::move(job.model), nullptr, job.shape))
                ++st.installed;
            job.shape = nullptr; // ownership moved to the bank
        }
        st.installMs += Ms(tConvert, Clock::now());
        cur = std::move(next);
    }
}
} // namespace

bool PreparseWorldModels(const std::vector<std::string>& names)
{
    static const bool on = []
    {
        const char* v = std::getenv("POSEIDON_LOAD_PREPARSE");
        return !(v && v[0] == '0');
    }();
    TaskPool* pool = GetGlobalTaskPool();
    if (!on || pool == nullptr || names.empty())
        return false;
    const auto t0 = Clock::now();
    Stats st;
    std::vector<Parent> parents;
    std::vector<std::string> children;
    RunPass(*pool, names, st, parents, children);

    // The proxy children (Grove trees of the forest blocks), then their own children, two levels deep; any
    // deeper nesting loads inside its parent's conversion as before.
    std::vector<Parent> nested;
    {
        std::unordered_set<std::string> seen(names.begin(), names.end());
        std::vector<std::string> todo;
        for (std::string& c : children)
            if (seen.insert(c).second && Shapes.Find(c.c_str(), false, true) == nullptr)
                todo.push_back(std::move(c));
        st.children = todo.size();
        std::vector<std::string> grandChildren;
        RunPass(*pool, todo, st, nested, grandChildren);
    }

    // Parents last, deepest first, on this thread from their IR: ScanProxies now finds every child resident.
    const auto tParents = Clock::now();
    for (std::vector<Parent>* list : {&nested, &parents})
    {
        for (Parent& p : *list)
        {
            if (Shapes.Find(p.name.c_str(), false, true) != nullptr)
                continue;
            if (Shapes.NewFromModel(p.name.c_str(), false, true, std::move(p.model), nullptr, nullptr))
                ++st.installed;
        }
    }
    st.parentMs = Ms(tParents, Clock::now());
    LOG_INFO(World,
             "LOAD-PREPARSE: {} MLOD models of {} distinct cold names (+{} proxy children): {} read on workers, {} here "
             "({:.0f} MB banked; capture/read here {:.0f} ms), read+parse wait {:.0f} ms, tables {:.0f} ms, convert {:.0f} ms "
             "({} on the pool), install {:.0f} ms, {} proxy owners on this thread {:.0f} ms; {} installed "
             "(POSEIDON_LOAD_PREPARSE=0 = off, POSEIDON_LOAD_PREPARSE_WORKER_READ=0 = reads here)",
             st.mlod, names.size(), st.children, st.workerReads, st.mainReads, double(st.readBytes) / (1024.0 * 1024.0),
             st.readMs, st.parseWaitMs,
             st.tablesMs, st.convertMs, st.leaves, st.installMs, st.parents, st.parentMs, st.installed);
    if (st.verifiedSame + st.verifiedDiff)
        LOG_INFO(World, "LOAD-PREPARSE verify: {} worker reads byte-identical to the main-thread read, {} differ",
                 st.verifiedSame, st.verifiedDiff);
    LOG_INFO(World, "LOAD-PREPARSE: total {:.0f} ms", Ms(t0, Clock::now()));
    return true;
}

// --- AsyncModelPreload (EARTH-LOAD-TREES) ---------------------------------------------------------------------
struct AsyncModelPreload::Item
{
    enum Stage : int
    {
        Parsing = 0,    // read + parse on the pool
        Parsed = 1,     // the pool is done: tables next (main thread)
        Converting = 2, // tables-mode conversion on the pool
        Converted = 3,  // ready to install
        Ordinary = 4,   // load it the ordinary way (Shapes.New) on the main thread
        Finished = 5,
        Queued = 6,     // waits for a free pool slot (at most kPreloadInFlight parses or conversions at once)
    };
    Job job;
    std::atomic<int> stage{Queued};
    Clock::time_point requested = Clock::now();
    double tablesMs = 0.0; // the bank tables, built on the main thread
    ~Item()
    {
        delete job.shape; // a conversion nobody installed (the preload went away first)
    }
};

namespace
{
// A Grove tree MLOD is 20-60 MB and its parse allocates heavily: 14 at once on 16 workers slowed the main thread's
// own registration of the models already converted (2026-11-30 measurement), so a few at a time.
constexpr size_t kPreloadInFlight = 3;
} // namespace

AsyncModelPreload::AsyncModelPreload() = default;
AsyncModelPreload::~AsyncModelPreload() = default;

void AsyncModelPreload::Request(const std::vector<std::string>& names)
{
    static const bool on = []
    {
        const char* v = std::getenv("POSEIDON_LOAD_PREPARSE");
        return !(v && v[0] == '0');
    }();
    TaskPool* pool = on ? GetGlobalTaskPool() : nullptr;
    Stats st;
    for (const std::string& name : names)
    {
        if (Shapes.Find(name.c_str(), false, true) != nullptr)
            continue;
        bool queued = false;
        for (const auto& item : _items)
            queued = queued || (item->job.name == name && item->stage.load() != Item::Finished);
        if (queued)
            continue;
        auto item = std::make_shared<Item>();
        std::vector<Job> jobs = pool ? ReadChunk({name}, 0, 1, st) : std::vector<Job>{};
        if (jobs.empty())
        {
            // not an MLOD we can read here (ODOL, missing) or no pool: the ordinary load, one a frame
            item->job.name = name;
            item->stage = Item::Ordinary;
        }
        else
            item->job = std::move(jobs.front());
        _items.push_back(std::move(item));
    }
}

size_t AsyncModelPreload::Pump(size_t maxInstalls)
{
    TaskPool* pool = GetGlobalTaskPool();
    size_t done = 0;
    const auto t0 = Clock::now();
    // 1. install what is converted (at most maxInstalls a call)
    for (auto& item : _items)
    {
        if (done >= maxInstalls)
            break;
        const int stage = item->stage.load(std::memory_order_acquire);
        if (stage != Item::Converted && stage != Item::Ordinary)
            continue;
        const auto began = Clock::now();
        const char* name = item->job.name.c_str();
        if (Shapes.Find(name, false, true) == nullptr)
        {
            ShapeBank::WorldModelScope worldModel(Shapes);
            if (stage == Item::Converted && item->job.shape)
            {
                LODShapeWithShadow* shape = item->job.shape;
                item->job.shape = nullptr; // ownership moves to the bank
                if (Shapes.NewFromModel(name, false, true, std::move(item->job.model), nullptr, shape))
                    ++_installed;
            }
            else
            {
                Ref<LODShapeWithShadow> shape = Shapes.New(name, false, true);
                ++_ordinary;
            }
        }
        item->job.model.reset();
        item->stage = Item::Finished;
        const double ms = Ms(began, Clock::now());
        _worstMs = std::max(_worstMs, ms);
        LOG_INFO(World, "ASYNC-PRELOAD: {} {} in {:.1f} ms on this thread (+{:.1f} ms bank tables in an earlier frame), {:.0f} ms "
                        "after its request", name,
                 stage == Item::Converted ? "installed (parsed and converted on the pool)" : "loaded the ordinary way", ms,
                 item->tablesMs, Ms(item->requested, Clock::now()));
        ++done;
    }
    // 2. in a frame without an install: one parsed model's bank tables (main thread), its conversion to the pool
    size_t inFlight = 0;
    for (auto& item : _items)
    {
        const int stage = item->stage.load(std::memory_order_acquire);
        inFlight += stage == Item::Parsing || stage == Item::Converting;
    }
    for (auto& item : _items)
    {
        if (done)
            break;
        if (item->stage.load(std::memory_order_acquire) != Item::Parsed)
            continue;
        Model::Model* model = item->job.model.get();
        std::vector<std::string> children;
        if (!pool || !model || model->sourceFormat != "MLOD" || model->lodLevels.empty() || AllSp3x(*model) ||
            ProxyChildren(*model, children))
        {
            // the ordinary load reads it itself (a proxy owner's conversion loads other models: never on a worker)
            item->job.model.reset();
            item->stage = Item::Ordinary;
            continue;
        }
        model->sourcePath = BankLow(item->job.name);
        const auto tablesStart = Clock::now();
        Model::ShapeAdapter::BuildAdapterBankTables(*model, item->job.tables);
        item->tablesMs = Ms(tablesStart, Clock::now());
        item->stage = Item::Converting;
        ++inFlight;
        Item* raw = item.get();
        std::shared_ptr<Item> keep = item;
        pool->Submit(
            [raw, keep]
            {
                try
                {
                    raw->job.shape = Model::ShapeAdapter::convertToLODShape(*raw->job.model, false, &raw->job.tables,
                                                                            /*finishTail=*/false);
                }
                catch (...)
                {
                    raw->job.shape = nullptr;
                }
                raw->stage.store(Item::Converted, std::memory_order_release);
            });
        break;
    }
    // 3. start reads and parses while fewer than kPreloadInFlight are on the pool
    for (auto& item : _items)
    {
        if (inFlight >= kPreloadInFlight || !pool)
            break;
        if (item->stage.load(std::memory_order_acquire) != Item::Queued)
            continue;
        item->stage = Item::Parsing;
        ++inFlight;
        Item* raw = item.get();
        std::shared_ptr<Item> keep = item;
        pool->Submit(
            [raw, keep]
            {
                Job& j = raw->job;
                std::string error;
                try
                {
                    bool ok = j.source == Job::Source::Bytes;
                    if (j.source == Job::Source::Bank)
                        ok = DecodeBankMember(j.bankRead, j.decodedBytes, j.bytes);
                    else if (j.source == Job::Source::Loose)
                    {
                        std::ifstream in(j.path, std::ios::binary | std::ios::ate);
                        const std::streamoff length = in ? std::streamoff(in.tellg()) : std::streamoff(0);
                        if (length > 8)
                        {
                            j.bytes.resize(static_cast<size_t>(length));
                            in.seekg(0);
                            ok = bool(in.read(j.bytes.data(), length));
                        }
                    }
                    if (ok && j.bytes.size() >= 8 && std::memcmp(j.bytes.data(), "MLOD", 4) == 0)
                        j.model = ModelCache::LoadOwnedBytes(j.bytes.data(), j.bytes.size(), j.path, error);
                }
                catch (...)
                {
                    j.model.reset();
                }
                std::vector<char>().swap(j.bytes);
                raw->stage.store(Item::Parsed, std::memory_order_release);
            });
    }
    _mainMs += Ms(t0, Clock::now());
    if (done && Idle())
    {
        LOG_INFO(World, "ASYNC-PRELOAD: all {} models resident ({} converted on the pool, {} the ordinary way); main thread "
                        "{:.0f} ms over frames, worst frame {:.0f} ms",
                 _items.size(), _installed, _ordinary, _mainMs, _worstMs);
        _items.clear();
    }
    return done;
}

bool AsyncModelPreload::InstallReady() const
{
    for (const auto& item : _items)
    {
        const int stage = item->stage.load(std::memory_order_acquire);
        if (stage == Item::Converted || stage == Item::Ordinary)
            return true;
    }
    return false;
}

bool AsyncModelPreload::Idle() const
{
    return Pending() == 0;
}

size_t AsyncModelPreload::Pending() const
{
    size_t n = 0;
    for (const auto& item : _items)
        n += item->stage.load(std::memory_order_acquire) != Item::Finished;
    return n;
}
} // namespace Poseidon
