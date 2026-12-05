// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/Core/GroveCache.hpp>

#include <Poseidon/Asset/Formats/Procedural/GrovePack.hpp>
#include <Poseidon/Foundation/Algorithms/Sha256.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace Poseidon::GroveCache
{
namespace
{
namespace fs = std::filesystem;
namespace Proc = Poseidon::Asset::Formats::Procedural;

struct Pack
{
    const char* id;     // cache folder
    const char* folder; // mod folder
    const char* recipe; // recipes\<file>
};
constexpr Pack kPacks[] = {{"GroveTrees", "@OP_GroveTrees", "trees.json"},
                           {"GroveSingles", "@OP_GroveSingles", "singles.json"}};

fs::path ExeDir()
{
#ifdef _WIN32
    wchar_t buf[4096];
    const DWORD n = GetModuleFileNameW(nullptr, buf, 4096);
    if (n > 0 && n < 4096)
        return fs::path(std::wstring(buf, n)).parent_path();
#else
    std::error_code ec;
    const fs::path self = fs::read_symlink("/proc/self/exe", ec);
    if (!ec)
        return self.parent_path();
#endif
    return {};
}

/// assets\grove beside the exe (the deployed game, or dist\ run against a game folder), else in the game folder.
fs::path Inputs(const std::string& gameDir)
{
    if (const char* v = std::getenv("OP_GROVE_INPUTS"); v && *v) // PoseidonTools grove warm: the game folder's own
        return fs::path(v);
    std::error_code ec;
    const fs::path beside = ExeDir() / "assets" / "grove";
    if (!ExeDir().empty() && fs::is_directory(beside / "recipes", ec))
        return beside;
    return fs::path(gameDir) / "assets" / "grove";
}

fs::path GroveGen(const std::string& gameDir)
{
#ifdef _WIN32
    return Inputs(gameDir) / "grove-gen.exe";
#else
    return Inputs(gameDir) / "grove-gen";
#endif
}

fs::path CacheRoot()
{
    if (const char* v = std::getenv("OP_GROVE_CACHE"); v && *v) // tests: a cache outside the player's
        return fs::path(v);
#ifdef _WIN32
    if (const char* v = std::getenv("LOCALAPPDATA"); v && *v)
        return fs::path(v) / "OpenPoseidon" / "grove-cache";
#else
    if (const char* v = std::getenv("XDG_CACHE_HOME"); v && *v)
        return fs::path(v) / "OpenPoseidon" / "grove-cache";
    if (const char* h = std::getenv("HOME"); h && *h)
        return fs::path(h) / ".cache" / "OpenPoseidon" / "grove-cache";
#endif
    return fs::temp_directory_path() / "OpenPoseidon" / "grove-cache";
}

void HashFile(Foundation::Sha256& h, const fs::path& path, const std::string& name)
{
    h.Update(name.data(), name.size());
    std::ifstream f(path, std::ios::binary);
    char buf[1 << 16];
    while (f)
    {
        f.read(buf, sizeof(buf));
        if (f.gcount() > 0)
            h.Update(buf, static_cast<size_t>(f.gcount()));
    }
}

void HashTree(Foundation::Sha256& h, const fs::path& dir)
{
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::recursive_directory_iterator(dir, ec))
        if (e.is_regular_file())
            files.push_back(e.path());
    std::sort(files.begin(), files.end());
    for (const fs::path& f : files)
        HashFile(h, f, fs::relative(f, dir, ec).generic_string());
}

/// The key of one pack, or empty when its inputs are not shipped. Computed once per game folder and pack.
std::string Key(const std::string& gameDir, const Pack& pack)
{
    static std::mutex m;
    static std::map<std::string, std::string> memo;
    const std::string memoKey = gameDir + "|" + pack.id;
    std::lock_guard<std::mutex> lock(m);
    if (const auto it = memo.find(memoKey); it != memo.end())
        return it->second;
    std::string key;
    std::error_code ec;
    const fs::path in = Inputs(gameDir);
    if (fs::is_regular_file(GroveGen(gameDir), ec) && fs::is_regular_file(in / "recipes" / pack.recipe, ec))
    {
        Foundation::Sha256 h;
        h.Update(Proc::kGroveDriverRevision, std::strlen(Proc::kGroveDriverRevision));
        HashFile(h, GroveGen(gameDir), "grove-gen");
        HashFile(h, in / "recipes" / pack.recipe, "recipe");
        HashTree(h, in / "species");
        HashTree(h, in / "barks");
        for (const char* a : {"DTA/Data3D.pbo", "AddOns/O.pbo"})
        {
            const fs::path p = fs::path(gameDir) / a;
            const std::string s = std::string(a) + " " + std::to_string(fs::file_size(p, ec)) + " " +
                                  std::to_string(static_cast<long long>(fs::last_write_time(p, ec).time_since_epoch().count()));
            h.Update(s.data(), s.size());
        }
        key = h.Hex().substr(0, 16);
    }
    memo[memoKey] = key;
    return key;
}

const Pack* FindPack(const std::string& folder)
{
    for (const Pack& p : kPacks)
        if (std::equal(folder.begin(), folder.end(), p.folder, p.folder + std::strlen(p.folder), [](char a, char b)
                       { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); }))
            return &p;
    return nullptr;
}

bool Enabled()
{
    const char* v = std::getenv("OP_GROVE_GENERATE");
    return !(v && v[0] == '0');
}

int Jobs()
{
    int cpus = static_cast<int>(std::thread::hardware_concurrency());
    int jobs = std::max(1, std::min(6, cpus - 2));
#ifdef _WIN32
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms))
    {
        // one export peaks at 130-310 MB; keep 1.5 GB for the game that is starting (it waits on the progress screen)
        const long long freeMb = static_cast<long long>(ms.ullAvailPhys / (1024 * 1024)) - 1536;
        jobs = std::max(2, std::min(jobs, static_cast<int>(freeMb / 300)));
    }
#endif
    if (const char* v = std::getenv("OP_GROVE_JOBS"); v && std::atoi(v) > 0)
        jobs = std::atoi(v);
    return jobs;
}
} // namespace

std::string CompletePackDir(const std::string& gameDir, const std::string& folder)
{
    const Pack* pack = FindPack(folder);
    if (!pack)
        return {};
    const std::string key = Key(gameDir, *pack);
    if (key.empty())
        return {};
    const fs::path dir = CacheRoot() / pack->id / key;
    std::error_code ec;
    if (!fs::is_regular_file(dir / "COMPLETE", ec))
        return {};
    return (dir / pack->folder).string();
}

bool PackPending(const std::string& gameDir, const std::string& folder)
{
    const Pack* p = FindPack(folder);
    return p && Enabled() && !Key(gameDir, *p).empty() && CompletePackDir(gameDir, folder).empty();
}

std::string FallbackPackDir(const std::string& gameDir, const std::string& folder)
{
    std::error_code ec;
    for (const fs::path& d : {fs::path(gameDir) / "assets" / "Mods" / folder, fs::path(gameDir) / "Mods" / folder})
        if (fs::is_directory(d / "AddOns", ec))
            return d.string();
    return {};
}

std::vector<std::string> PendingFolders(const std::string& gameDir)
{
    std::vector<std::string> out;
    for (const Pack& p : kPacks)
        if (PackPending(gameDir, p.folder))
            out.emplace_back(p.folder);
    return out;
}

bool GenerationPending(const std::string& gameDir)
{
    if (!Enabled())
        return false;
    for (const Pack& p : kPacks)
        if (!Key(gameDir, p).empty() && CompletePackDir(gameDir, p.folder).empty())
            return true;
    return false;
}

std::vector<std::string> GenerateMissing(const std::string& gameDir, const Progress& progress)
{
    std::vector<std::string> done;
    if (!Enabled())
        return done;
    const fs::path in = Inputs(gameDir);
    const int jobs = Jobs();
    for (const Pack& pack : kPacks)
    {
        const std::string key = Key(gameDir, pack);
        if (key.empty() || !CompletePackDir(gameDir, pack.folder).empty())
            continue;
        const fs::path root = CacheRoot() / pack.id;
        const fs::path tmp = root / (key + ".tmp");
        const fs::path final = root / key;
        std::error_code ec;
        fs::remove_all(tmp, ec);
        fs::create_directories(tmp, ec);
        Proc::GrovePackInputs inputs;
        inputs.recipe = (in / "recipes" / pack.recipe).string();
        inputs.groveGen = GroveGen(gameDir).string();
        inputs.species = (in / "species").string();
        inputs.barks = (in / "barks").string();
        inputs.gameDir = gameDir;
        LOG_INFO(Core, "Grove: generating {} (key {}, {} jobs) into {}", pack.folder, key.c_str(), jobs,
                 tmp.string().c_str());

        std::mutex m;
        int stepDone = 0, stepTotal = 0;
        std::string stepWhat;
        std::atomic<bool> finished{false};
        bool ok = false;
        std::string error;
        Proc::GrovePackProgress p;
        p.step = [&](int d, int t, const std::string& what)
        {
            std::lock_guard<std::mutex> lock(m);
            stepDone = d;
            stepTotal = t;
            stepWhat = what;
        };
        p.cancelled = progress.cancelled;
        const auto t0 = std::chrono::steady_clock::now();
        std::thread worker(
            [&]
            {
                ok = Proc::BuildGrovePack(inputs, (tmp / pack.folder).string(), (tmp / "work").string(), jobs, p, error);
                finished = true;
            });
        int shown = -1;
        while (!finished)
        {
            {
                std::lock_guard<std::mutex> lock(m);
                if (stepDone != shown && progress.step)
                {
                    shown = stepDone;
                    progress.step(stepDone, stepTotal, std::string(pack.folder) + ": " + stepWhat);
                }
            }
            if (progress.idle)
                progress.idle();
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        worker.join();
        const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (!ok)
        {
            LOG_WARN(Core, "Grove: {} generation failed after {:.0f} s: {} (the staged pack or the stock trees stay)",
                     pack.folder, s, error.c_str());
            fs::remove_all(tmp, ec);
            continue;
        }
        fs::remove_all(final, ec);
        fs::rename(tmp, final, ec);
        if (ec)
        {
            LOG_WARN(Core, "Grove: cannot move {} into place: {}", tmp.string().c_str(), ec.message().c_str());
            continue;
        }
        std::ofstream(final / "COMPLETE") << key << " " << static_cast<int>(s) << " s\n";
        // Older keys of this pack: keep the newest OP_GROVE_CACHE_KEEP (default 3) complete ones besides this key.
        // Deleting every other key made agent builds and the owner's game evict each other's packs (2026-11-18:
        // the owner's 25-min warm was gone an hour later); unfinished ones (no COMPLETE) always go.
        int keep = 3;
        if (const char* v = std::getenv("OP_GROVE_CACHE_KEEP"); v && *v)
            keep = std::max(0, std::atoi(v));
        std::vector<std::pair<fs::file_time_type, fs::path>> older;
        std::vector<fs::path> stale;
        for (const auto& e : fs::directory_iterator(root, ec))
        {
            if (!e.is_directory() || e.path().filename() == key)
                continue;
            std::error_code tec;
            const fs::file_time_type t = fs::last_write_time(e.path() / "COMPLETE", tec);
            if (tec)
            {
                // unfinished: only when abandoned (another process may be generating it right now)
                std::error_code mec;
                const fs::file_time_type m = fs::last_write_time(e.path(), mec);
                if (!mec && fs::file_time_type::clock::now() - m > std::chrono::hours(3))
                    stale.push_back(e.path());
            }
            else
                older.emplace_back(t, e.path());
        }
        std::sort(older.begin(), older.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        for (size_t i = static_cast<size_t>(keep); i < older.size(); ++i)
            stale.push_back(older[i].second);
        for (const fs::path& d : stale)
            fs::remove_all(d, ec);
        LOG_INFO(Core, "Grove: {} generated in {:.0f} s", pack.folder, s);
        done.push_back((final / pack.folder).string());
    }
    return done;
}

} // namespace Poseidon::GroveCache
