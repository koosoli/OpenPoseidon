// SPDX-License-Identifier: GPL-3.0-or-later
//
// GROVE-INGAME-GEN: the Grove pack driver (see GrovePack.hpp). A line-for-line port of
// scripts/default-content/build_grove_trees.py (--twig-cards --near-leaves 150000) and build_grove_singles.py,
// with PoseidonTools' `tree forest-block` / `tree single` / `image convert` / `pbo pack` called in process. The
// bytes it writes are meant to equal the Python driver's (the accepted packs g6cm / s8): keep the orders, the
// number formats and the JSON layout (Python's json.dumps with indent, CRLF as Windows' write_text writes it).

#include "GrovePack.hpp"

#include <Poseidon/Asset/Formats/P3D/MLODLoader.hpp>
#include <Poseidon/Asset/Formats/P3D/MLODWriter.hpp>
#include <Poseidon/Asset/Formats/P3D/ODOLLoader.hpp>
#include <Poseidon/Asset/Formats/Procedural/ForestBlock.hpp>
#include <Poseidon/Foundation/Algorithms/Sha256.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Textures/Image.hpp>
#include <Poseidon/Graphics/Textures/PAAEncoder.hpp>
#include <Poseidon/Graphics/Textures/PixelFormat.hpp>
#include <Poseidon/IO/PackFiles.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>

#include <cjson/cJSON.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <fcntl.h>
extern char** environ;
#endif

namespace Poseidon::Asset::Formats::Procedural
{
namespace
{
namespace fs = std::filesystem;
namespace Fmt = Poseidon::Asset::Formats;

std::string Lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool ReadAll(const fs::path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream s;
    s << f.rdbuf();
    out = s.str();
    return true;
}

bool WriteAll(const fs::path& path, const std::string& data)
{
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(f);
}

/// Python's `write_text` on Windows: "\n" becomes "\r\n" (the accepted packs were built there).
std::string Crlf(const std::string& text)
{
    std::string out;
    out.reserve(text.size() + text.size() / 16);
    for (char c : text)
    {
        if (c == '\n')
            out += '\r';
        out += c;
    }
    return out;
}

// ---- Python json.dumps(..., indent=N) for cJSON trees (ensure_ascii, ", " / ": " separators) -----------------

void PyString(std::string& out, const char* s)
{
    out += '"';
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
    {
        const unsigned char c = *p;
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        default:
            if (c < 0x20 || c >= 0x7f)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
            else
                out += static_cast<char>(c);
        }
    }
    out += '"';
}

void PyNumber(std::string& out, double v)
{
    char buf[64];
    if (std::floor(v) == v && std::fabs(v) < 1e15)
        std::snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v));
    else
        std::snprintf(buf, sizeof(buf), "%.17g", v); // the recipes' manifests hold integers only
    out += buf;
}

void PyDump(std::string& out, const cJSON* v, int indent, int level)
{
    const std::string pad(static_cast<size_t>(indent * (level + 1)), ' ');
    const std::string close(static_cast<size_t>(indent * level), ' ');
    if (cJSON_IsObject(v) || cJSON_IsArray(v))
    {
        const bool obj = cJSON_IsObject(v);
        if (!v->child)
        {
            out += obj ? "{}" : "[]";
            return;
        }
        out += obj ? "{\n" : "[\n";
        for (const cJSON* c = v->child; c; c = c->next)
        {
            out += pad;
            if (obj)
            {
                PyString(out, c->string);
                out += ": ";
            }
            PyDump(out, c, indent, level + 1);
            if (c->next)
                out += ",";
            out += "\n";
        }
        out += close;
        out += obj ? "}" : "]";
    }
    else if (cJSON_IsString(v))
        PyString(out, v->valuestring);
    else if (cJSON_IsNumber(v))
        PyNumber(out, v->valuedouble);
    else if (cJSON_IsTrue(v))
        out += "true";
    else if (cJSON_IsFalse(v))
        out += "false";
    else
        out += "null";
}

std::string PyDumps(const cJSON* v, int indent)
{
    std::string out;
    PyDump(out, v, indent, 0);
    return out;
}

// ---- recipe helpers ---------------------------------------------------------------------------------------

struct Json
{
    cJSON* root = nullptr;
    ~Json() { cJSON_Delete(root); }
};

const cJSON* Get(const cJSON* o, const char* k) { return cJSON_GetObjectItemCaseSensitive(o, k); }
std::string Str(const cJSON* o, const char* k, const std::string& def = {})
{
    const cJSON* v = Get(o, k);
    return cJSON_IsString(v) ? std::string(v->valuestring) : def;
}
double Num(const cJSON* o, const char* k, double def = 0.0)
{
    const cJSON* v = Get(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}
std::vector<std::string> Strs(const cJSON* o, const char* k)
{
    std::vector<std::string> out;
    const cJSON* v;
    cJSON_ArrayForEach(v, Get(o, k))
        if (cJSON_IsString(v))
            out.emplace_back(v->valuestring);
    return out;
}
template <typename T> std::vector<T> Nums(const cJSON* o, const char* k)
{
    std::vector<T> out;
    const cJSON* v;
    cJSON_ArrayForEach(v, Get(o, k))
        if (cJSON_IsNumber(v))
            out.push_back(static_cast<T>(v->valuedouble));
    return out;
}

uint32_t Crc32(const std::string& s)
{
    uint32_t c = 0xFFFFFFFFu;
    for (unsigned char b : s)
    {
        c ^= b;
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// ---- child processes --------------------------------------------------------------------------------------

#ifdef _WIN32
std::wstring Widen(const std::string& s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// CommandLineToArgvW's quoting rules (what Rust's std::env::args reads).
void AppendQuoted(std::wstring& cmd, const std::wstring& arg)
{
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos)
    {
        cmd += arg;
        return;
    }
    cmd += L'"';
    for (size_t i = 0;; ++i)
    {
        size_t slashes = 0;
        while (i < arg.size() && arg[i] == L'\\')
        {
            ++i;
            ++slashes;
        }
        if (i == arg.size())
        {
            cmd.append(slashes * 2, L'\\');
            break;
        }
        if (arg[i] == L'"')
        {
            cmd.append(slashes * 2 + 1, L'\\');
            cmd += L'"';
        }
        else
        {
            cmd.append(slashes, L'\\');
            cmd += arg[i];
        }
    }
    cmd += L'"';
}
#endif

/// Runs `args[0]` with the rest as arguments and `env` added to (or replacing in) the environment, its output
/// discarded; the exit code (-1: it did not start).
int RunProcess(const std::vector<std::string>& args, const std::map<std::string, std::string>& env = {})
{
#ifdef _WIN32
    // every GROVE_* switch comes from the recipe only: the caller's own environment must not change the trees
    std::vector<wchar_t> block;
    {
        if (wchar_t* cur = GetEnvironmentStringsW())
        {
            for (const wchar_t* e = cur; *e; e += wcslen(e) + 1)
            {
                const std::wstring entry(e);
                const size_t eq = entry.find(L'=', 1);
                bool replaced = _wcsnicmp(entry.c_str(), L"GROVE_", 6) == 0;
                for (const auto& [k, v] : env)
                    replaced = replaced || (eq == k.size() && _wcsnicmp(entry.c_str(), Widen(k).c_str(), eq) == 0);
                if (!replaced)
                    block.insert(block.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
            }
            FreeEnvironmentStringsW(cur);
        }
        for (const auto& [k, v] : env)
        {
            const std::wstring entry = Widen(k + "=" + v);
            block.insert(block.end(), entry.c_str(), entry.c_str() + entry.size() + 1);
        }
        block.push_back(L'\0');
    }
    std::wstring cmd;
    for (size_t i = 0; i < args.size(); ++i)
    {
        if (i)
            cmd += L' ';
        AppendQuoted(cmd, Widen(args[i]));
    }
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = nullptr;
    si.hStdOutput = nul;
    si.hStdError = nul;
    PROCESS_INFORMATION pi{};
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(L'\0');
    const BOOL ok = CreateProcessW(nullptr, buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS | CREATE_UNICODE_ENVIRONMENT,
                                   block.empty() ? nullptr : block.data(), nullptr, &si, &pi);
    if (nul != INVALID_HANDLE_VALUE)
        CloseHandle(nul);
    if (!ok)
        return -1;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return static_cast<int>(code);
#else
    std::vector<char*> argv;
    for (const std::string& a : args)
        argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    std::vector<std::string> envStrings;
    for (char** e = environ; *e; ++e)
    {
        const std::string entry(*e);
        const size_t eq = entry.find('=');
        if (eq == std::string::npos || (!env.count(entry.substr(0, eq)) && entry.rfind("GROVE_", 0) != 0))
            envStrings.push_back(entry);
    }
    for (const auto& [k, v] : env)
        envStrings.push_back(k + "=" + v);
    std::vector<char*> envp;
    for (std::string& s : envStrings)
        envp.push_back(s.data());
    envp.push_back(nullptr);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t pid = 0;
    const int rc = posix_spawn(&pid, argv[0], &fa, nullptr, argv.data(), envp.data());
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0)
        return -1;
    int status = 0;
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

/// Runs `jobs` of `count` tasks at once; the first error wins and stops new tasks.
bool Parallel(size_t count, int jobs, const std::function<std::string(size_t)>& task,
              const std::function<void(size_t)>& finished, const GrovePackProgress& progress, std::string& error)
{
    std::atomic<size_t> next{0};
    std::mutex m;
    std::vector<size_t> done;
    std::string first;
    std::atomic<bool> stop{false};
    const auto worker = [&]
    {
        for (;;)
        {
            const size_t i = next++;
            if (i >= count || stop)
                return;
            std::string e;
            try
            {
                e = task(i);
            }
            catch (const std::exception& ex)
            {
                e = ex.what();
            }
            std::lock_guard<std::mutex> lock(m);
            if (!e.empty())
            {
                if (first.empty())
                    first = e;
                stop = true;
            }
            else
                done.push_back(i);
        }
    };
    std::vector<std::thread> pool;
    for (int k = 0; k < std::max(1, jobs); ++k)
        pool.emplace_back(worker);
    // report completions from this thread while the workers run
    size_t reported = 0;
    for (;;)
    {
        bool alive = false;
        {
            std::lock_guard<std::mutex> lock(m);
            for (; reported < done.size(); ++reported)
                finished(done[reported]);
            alive = next < count && !stop;
        }
        if (progress.cancelled && progress.cancelled())
        {
            std::lock_guard<std::mutex> lock(m);
            stop = true;
            if (first.empty())
                first = "cancelled";
        }
        if (!alive)
            break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    for (std::thread& t : pool)
        t.join();
    for (; reported < done.size(); ++reported)
        finished(done[reported]);
    if (!first.empty())
    {
        error = first;
        return false;
    }
    return true;
}

// ---- the steps --------------------------------------------------------------------------------------------

/// build_grove_trees.photo_bark: Grove's `<base>_bark_co.paa` (+ _nohq) replaced by the photo bark (DXT1 colour;
/// DXT5 normal in the engine's _nohq layout R 0, G y, B z, A x).
std::string PhotoBark(const fs::path& barks, const std::string& bark, const fs::path& dir, const std::string& base)
{
    const fs::path src = barks / bark;
    const Poseidon::Image color = Poseidon::Image::FromFile((src.string() + ".jpg"));
    if (!color.valid())
        return "cannot read " + src.string() + ".jpg";
    if (!Poseidon::PAAEncoder::WritePAA((dir / (base + "_bark_co.paa")).string(), color, Poseidon::PixelFormat::DXT1))
        return "cannot write " + base + "_bark_co.paa";
    const Poseidon::Image normal = Poseidon::Image::FromFile(src.string() + "_normal.jpg").ToRGBA();
    if (!normal.valid())
        return "cannot read " + src.string() + "_normal.jpg";
    std::vector<uint8_t> rgba = normal.data();
    for (size_t i = 0; i + 3 < rgba.size(); i += 4)
    {
        const uint8_t r = rgba[i];
        rgba[i] = 0;
        rgba[i + 3] = r;
    }
    const Poseidon::Image nohq = Poseidon::Image::FromRGBA(normal.width(), normal.height(), std::move(rgba));
    if (!Poseidon::PAAEncoder::WritePAA((dir / (base + "_bark_co_nohq.paa")).string(), nohq, Poseidon::PixelFormat::DXT5))
        return "cannot write " + base + "_bark_co_nohq.paa";
    return {};
}

/// build_grove_singles.drop_top_mip: the PAA without its largest mip (Grove's own mip chain kept below it).
void DropTopMip(const fs::path& path)
{
    std::string d;
    if (!ReadAll(path, d))
        return;
    auto u16 = [&](size_t at) { return static_cast<uint32_t>(static_cast<uint8_t>(d[at]) | static_cast<uint8_t>(d[at + 1]) << 8); };
    auto u24 = [&](size_t at) { return u16(at) | static_cast<uint32_t>(static_cast<uint8_t>(d[at + 2])) << 16; };
    size_t at = 2;
    while (at + 12 <= d.size() && d.compare(at, 4, "GGAT") == 0)
    {
        const uint32_t size = u16(at + 8) | u16(at + 10) << 16;
        at += 12 + size;
    }
    if (at + 2 > d.size())
        return;
    const uint32_t palette = u16(at);
    at += 2 + 3 * palette;
    if (at + 9 > d.size())
        return;
    const uint32_t w = u16(at);
    const uint32_t size = u24(at + 4);
    if (w < 1024 || at + 9 + size > d.size() || (d[at + 7 + size] == 0 && d[at + 8 + size] == 0))
        return;
    WriteAll(path, d.substr(0, at) + d.substr(at + 7 + size));
}

Poseidon::Model::Model LoadAnyP3D(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    char magic[4] = {};
    f.read(magic, 4);
    if (std::string(magic, 4) == "ODOL")
        return Fmt::ODOLLoader::load(path);
    return Fmt::MLODLoader::load(path);
}

/// One file of a game archive (`dir\name.pbo`) written to `out`.
std::string ExtractStock(const fs::path& archive, const std::string& entry, const fs::path& out)
{
    std::string bankName = archive.string();
    if (bankName.size() > 4 && Lower(bankName.substr(bankName.size() - 4)) == ".pbo")
        bankName.resize(bankName.size() - 4);
    QFBank bank;
    if (!bank.open(RString(bankName.c_str())))
        return "cannot open " + archive.string();
    bank.Lock();
    Ref<IFileBuffer> data = bank.Read(entry.c_str());
    bank.Unlock();
    if (!data || data->GetSize() <= 0)
        return entry + ": not found in " + archive.string();
    std::error_code ec;
    fs::create_directories(out.parent_path(), ec);
    if (!WriteAll(out, std::string(data->GetData(), static_cast<size_t>(data->GetSize()))))
        return "cannot write " + out.string();
    return {};
}

/// TreeCommand UpdateManifest: the entry for `source` replaced, every other entry kept.
void ManifestAdd(cJSON* manifest, const std::string& source, const std::string& model,
                 const std::vector<std::string>& variants, const std::string& optin)
{
    cJSON* models = cJSON_GetObjectItemCaseSensitive(manifest, "models");
    for (int i = cJSON_GetArraySize(models) - 1; i >= 0; --i)
    {
        const cJSON* s = Get(cJSON_GetArrayItem(models, i), "source");
        if (cJSON_IsString(s) && Lower(s->valuestring) == Lower(source))
            cJSON_DeleteItemFromArray(models, i);
    }
    cJSON* entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "source", source.c_str());
    cJSON_AddStringToObject(entry, "model", model.c_str());
    cJSON* list = cJSON_AddArrayToObject(entry, "variants");
    for (const std::string& v : variants)
        cJSON_AddItemToArray(list, cJSON_CreateString(v.c_str()));
    if (!optin.empty())
        cJSON_AddStringToObject(entry, "optin", optin.c_str());
    cJSON_AddItemToArray(models, entry);
}

/// The `<prefix>\...` names a model file holds (texture and proxy paths), lower case.
std::set<std::string> PrefixedNames(const std::string& data, const std::string& prefix)
{
    std::set<std::string> names;
    const std::string key = prefix + "\\";
    size_t at = 0;
    while ((at = data.find(key, at)) != std::string::npos)
    {
        const size_t end = data.find('\0', at);
        if (end == std::string::npos)
            break;
        names.insert(Lower(data.substr(at, end - at)));
        at = end;
    }
    return names;
}

std::vector<fs::path> SortedFiles(const fs::path& dir, const std::string& ext)
{
    std::vector<fs::path> files;
    std::error_code ec;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file() && Lower(e.path().extension().string()) == ext)
            files.push_back(e.path());
    // Python sorts WindowsPath case-insensitively
    std::sort(files.begin(), files.end(),
              [](const fs::path& a, const fs::path& b) { return Lower(a.string()) < Lower(b.string()); });
    return files;
}

/// The textures the staged models name, each with its _nohq, copied from the tree exports.
std::string CopyNamedTextures(const fs::path& stage, const fs::path& trees, const std::string& prefix)
{
    std::set<std::string> names;
    for (const fs::path& model : SortedFiles(stage, ".p3d"))
    {
        std::string data;
        ReadAll(model, data);
        for (const std::string& n : PrefixedNames(data, prefix))
            names.insert(n);
    }
    for (const std::string& tex : names)
    {
        if (tex.size() < 4 || tex.compare(tex.size() - 4, 4, ".paa") != 0)
            continue;
        for (const std::string& need : {tex, tex.substr(0, tex.size() - 4) + "_nohq.paa"})
        {
            const fs::path src = trees / need.substr(need.find('\\') + 1);
            std::error_code ec;
            if (!fs::is_regular_file(src, ec))
                return "a model names " + tex + ", but " + need + " was not exported";
            fs::copy_file(src, stage / src.filename(), fs::copy_options::overwrite_existing, ec);
            if (ec)
                return "cannot copy " + src.string();
        }
    }
    return {};
}

/// build_grove_singles.dedupe_textures: one copy of every texture (with its _nohq) several trees share by content,
/// as `d<NNN>_<kind>.paa`, and the models renamed to it. Returns the number of renamed textures.
size_t DedupeTextures(const fs::path& stage, const std::string& prefix)
{
    std::vector<fs::path> textures;
    for (const fs::path& f : SortedFiles(stage, ".paa"))
    {
        const std::string stem = Lower(f.stem().string());
        if (stem.size() < 5 || stem.compare(stem.size() - 5, 5, "_nohq") != 0)
            textures.push_back(f);
    }
    std::map<std::string, std::vector<fs::path>> groups;
    for (const fs::path& tex : textures)
    {
        const fs::path nohq = tex.parent_path() / (tex.stem().string() + "_nohq.paa");
        std::string a, b;
        ReadAll(tex, a);
        std::error_code ec;
        if (fs::is_regular_file(nohq, ec))
            ReadAll(nohq, b);
        Foundation::Sha256 h;
        h.Update(a.data(), a.size());
        h.Update("|", 1);
        h.Update(b.data(), b.size());
        groups[h.Hex()].push_back(tex);
    }
    std::vector<std::vector<fs::path>*> ordered;
    for (auto& [_, files] : groups)
        ordered.push_back(&files);
    std::stable_sort(ordered.begin(), ordered.end(), [](const auto* a, const auto* b)
                     { return Lower((*a)[0].filename().string()) < Lower((*b)[0].filename().string()); });
    std::map<std::string, std::string> rename;
    for (size_t i = 0; i < ordered.size(); ++i)
    {
        const std::vector<fs::path>& files = *ordered[i];
        if (files.size() < 2)
            continue;
        const fs::path& first = files[0];
        const std::string stem = Lower(first.stem().string());
        const size_t b = stem.rfind('_');
        const size_t a = b == std::string::npos || b == 0 ? std::string::npos : stem.rfind('_', b - 1);
        const std::string kind2 = a == std::string::npos ? stem.substr(0, b) : stem.substr(a + 1, b - a - 1);
        char name[64];
        std::snprintf(name, sizeof(name), "d%03zu", i);
        const std::string nu = std::string(name) + "_" + kind2 + "_" + stem.substr(b + 1);
        const fs::path firstNohq = first.parent_path() / (first.stem().string() + "_nohq.paa");
        std::string data;
        ReadAll(first, data);
        WriteAll(stage / (nu + ".paa"), data);
        std::error_code ec;
        if (fs::is_regular_file(firstNohq, ec))
        {
            ReadAll(firstNohq, data);
            WriteAll(stage / (nu + "_nohq.paa"), data);
        }
        for (const fs::path& f : files)
        {
            rename[Lower(prefix + "\\" + f.filename().string())] = prefix + "\\" + nu + ".paa";
            fs::remove(f, ec);
            fs::remove(f.parent_path() / (f.stem().string() + "_nohq.paa"), ec);
        }
    }
    for (const fs::path& model : SortedFiles(stage, ".p3d"))
    {
        std::string data;
        ReadAll(model, data);
        std::set<std::string> found;
        const std::string key = prefix + "\\";
        size_t at = 0;
        while ((at = data.find(key, at)) != std::string::npos)
        {
            const size_t end = data.find('\0', at);
            if (end == std::string::npos)
                break;
            found.insert(data.substr(at, end - at));
            at = end;
        }
        for (const std::string& n : found)
        {
            const auto it = rename.find(Lower(n));
            if (it == rename.end())
                continue;
            // one pass (a near level names its texture once per face: replacing in place is quadratic)
            const std::string from = n + std::string(1, '\0');
            const std::string to = it->second + std::string(1, '\0');
            std::string out;
            out.reserve(data.size());
            size_t last = 0;
            for (size_t p = data.find(from); p != std::string::npos; p = data.find(from, p + from.size()))
            {
                out.append(data, last, p - last);
                out += to;
                last = p + from.size();
            }
            out.append(data, last, std::string::npos);
            data.swap(out);
        }
        WriteAll(model, data);
    }
    return rename.size();
}

std::string WriteModJsonAndReadme(const cJSON* recipe, const fs::path& packDir)
{
    const cJSON* mod = Get(recipe, "mod");
    if (!cJSON_IsObject(mod))
        return "recipe has no mod";
    if (!WriteAll(packDir / "mod.json", Crlf(PyDumps(mod, 2) + "\n")))
        return "cannot write mod.json";
    if (!WriteAll(packDir / "README.md", Crlf(Str(recipe, "readme"))))
        return "cannot write README.md";
    return {};
}

std::string PackArchive(const fs::path& stage, const fs::path& packDir, const std::string& archive, const std::string& prefix)
{
    std::error_code ec;
    fs::create_directories(packDir / "AddOns", ec);
    const fs::path out = packDir / "AddOns" / archive;
    fs::remove(out, ec);
    Poseidon::QFProperty property;
    property.name = "prefix";
    property.value = prefix.c_str();
    FileBankManager mgr;
    if (mgr.Create(out.string().c_str(), stage.string().c_str(), true, true, nullptr, Poseidon::DefFileBankNoCompress,
                   &property, 1) != LSOK)
        return "cannot create " + out.string();
    return {};
}

/// grove-gen's arguments for one tree.
std::vector<std::string> GroveArgs(const GrovePackInputs& in, const std::string& preset, const std::string& speciesFile,
                                   uint32_t seed, const std::vector<std::string>& height, const std::string& prefix,
                                   const fs::path& out, const std::vector<std::string>& extra)
{
    std::vector<std::string> a = {in.groveGen, "--headless", "--preset", preset};
    if (!speciesFile.empty())
    {
        a.push_back("--species-file");
        a.push_back(speciesFile);
    }
    a.push_back("--seed");
    a.push_back(std::to_string(seed));
    a.insert(a.end(), height.begin(), height.end());
    for (const char* s : {"--lod", "game", "--prefix"})
        a.emplace_back(s);
    a.push_back(prefix);
    a.push_back("--out");
    a.push_back(out.string());
    a.insert(a.end(), extra.begin(), extra.end());
    return a;
}

// ---- the two packs ----------------------------------------------------------------------------------------

bool BuildForest(const GrovePackInputs& in, const cJSON* r, const fs::path& packDir, const fs::path& work, int jobs,
                 const GrovePackProgress& progress, std::string& error)
{
    const std::string prefix = Str(r, "prefix"), archive = Str(r, "archive"), optin = Str(r, "optin");
    const fs::path stage = work / "stage", trees = work / "trees", stock = work / "stock";
    for (const fs::path& d : {stage, trees, stock})
        fs::create_directories(d);

    struct Tree
    {
        std::string name, preset, species, bark;
        uint32_t seed = 0;
        std::vector<std::string> args;
    };
    std::vector<Tree> list;
    const cJSON* t;
    cJSON_ArrayForEach(t, Get(r, "trees"))
        list.push_back({Str(t, "name"), Str(t, "preset"), Str(t, "species"), Str(t, "photoBark"),
                        static_cast<uint32_t>(Num(t, "seed")), Strs(t, "args")});
    const cJSON* blocks = Get(r, "blocks");
    // FOREST-MIX: a block's "stands" are further builds of the same stock block from other mixes, written as its
    // geometry variants (`gb_<block>_op<k>.p3d`); the recipe's "stands" field picks one per placement at load time
    int standBuilds = 0;
    {
        const cJSON* b0;
        cJSON_ArrayForEach(b0, blocks)
            standBuilds += cJSON_GetArraySize(Get(b0, "stands"));
    }
    const int total = static_cast<int>(list.size()) + cJSON_GetArraySize(blocks) + standBuilds + 1;
    int done = 0;
    const auto step = [&](const std::string& what)
    {
        if (progress.step)
            progress.step(++done, total, what);
    };

    // the trees the blocks' mixes need (every recipe tree is in a mix today; grown in sorted name order)
    std::set<std::string> needed;
    const cJSON* b;
    cJSON_ArrayForEach(b, blocks)
    {
        const cJSON* w;
        cJSON_ArrayForEach(w, Get(Get(r, "mixes"), Str(b, "mix").c_str()))
            needed.insert(cJSON_GetArrayItem(w, 0)->valuestring);
        const cJSON* st;
        cJSON_ArrayForEach(st, Get(b, "stands"))
            cJSON_ArrayForEach(w, Get(Get(r, "mixes"), Str(st, "mix").c_str()))
                needed.insert(cJSON_GetArrayItem(w, 0)->valuestring);
    }
    list.erase(std::remove_if(list.begin(), list.end(), [&](const Tree& x) { return !needed.count(x.name); }), list.end());
    std::sort(list.begin(), list.end(), [](const Tree& a, const Tree& c) { return a.name < c.name; });
    if (!Parallel(
            list.size(), jobs,
            [&](size_t i) -> std::string
            {
                const Tree& x = list[i];
                const int rc = RunProcess(GroveArgs(in, x.preset, (fs::path(in.species) / x.species).string(), x.seed, {},
                                                    prefix, trees / (x.name + ".p3d"), x.args));
                if (rc != 0)
                    return "grove-gen " + x.name + " failed (exit " + std::to_string(rc) + ")";
                return PhotoBark(in.barks, x.bark, trees, x.name);
            },
            [&](size_t i) { step(list[i].name); }, progress, error))
        return false;

    // the archives a block can come from (GroveForestBlockPath)
    const std::map<std::string, fs::path> archives = {{"data3d", fs::path(in.gameDir) / "DTA" / "Data3D.pbo"},
                                                      {"o", fs::path(in.gameDir) / "AddOns" / "O.pbo"}};
    const cJSON* fb = Get(r, "forestBlock");
    Json manifest;
    manifest.root = cJSON_CreateObject();
    cJSON_AddNumberToObject(manifest.root, "api", 1);
    cJSON_AddArrayToObject(manifest.root, "models");
    std::map<std::string, Fmt::MLOD::WriteModel> models;
    cJSON_ArrayForEach(b, blocks)
    {
        if (progress.cancelled && progress.cancelled())
        {
            error = "cancelled";
            return false;
        }
        const std::string name = Str(b, "name");
        const GroveBlockPath path = GroveForestBlockPath(name);
        const std::string& block = path.stem;
        const auto arch = archives.find(path.archive);
        if (arch == archives.end())
        {
            error = name + ": unknown archive " + path.archive;
            return false;
        }
        if (std::string e = ExtractStock(arch->second, path.entry, stock / (block + ".p3d")); !e.empty())
        {
            error = e;
            return false;
        }
        std::string outName = "gb_" + block + ".p3d";
        std::replace(outName.begin(), outName.end(), ' ', '_');
        std::vector<std::string> standModels;
        try
        {
            const Fmt::MLOD::WriteModel stockModel = Fmt::MLODWriter::describe(LoadAnyP3D((stock / (block + ".p3d")).string()));
            // one build of the stock block from `mix` with `seed`, written as `file`
            const auto build = [&](const std::string& mix, uint32_t seed, const std::string& file)
            {
                std::vector<Fmt::MLOD::WriteModel> treeModels;
                std::vector<ForestBlockTree> choice;
                const cJSON* w;
                cJSON_ArrayForEach(w, Get(Get(r, "mixes"), mix.c_str()))
                {
                    const std::string name = cJSON_GetArrayItem(w, 0)->valuestring;
                    treeModels.push_back(Fmt::MLODWriter::describe(Fmt::MLODLoader::load((trees / (name + ".p3d")).string())));
                    choice.push_back({nullptr, static_cast<float>(cJSON_GetArrayItem(w, 1)->valuedouble), name});
                }
                if (choice.empty())
                    throw std::runtime_error("mix " + mix + " is empty or missing");
                for (size_t i = 0; i < choice.size(); ++i)
                    choice[i].model = &treeModels[i];
                // TreeCommand ForestBlock with build_grove_trees' arguments; the rest at forest-block's defaults
                ForestBlockOptions o;
                o.treeLods = Nums<int>(fb, "treeLods");
                o.resolutions = Nums<float>(fb, "resolutions");
                o.seed = seed;
                o.scaleMin = static_cast<float>(Num(fb, "scaleMin", 0.85));
                o.scaleMax = static_cast<float>(Num(fb, "scaleMax", 1.15));
                o.extraTrees = 0;
                o.minSpacing = 3.0f;
                o.sink = 0.3f;
                o.shadowCoarser = static_cast<int>(Num(fb, "shadowCoarser"));
                o.lodCells = 0.0f;
                o.proxyTrees = true;
                o.proxyPrefix = prefix;
                o.variants = static_cast<int>(Num(fb, "variants", 3));
                o.voxResolution = 8.75f;
                o.leanMaxDegrees = static_cast<float>(Num(fb, "leanMax"));
                o.crownAsym = static_cast<float>(Num(fb, "crownAsym"));
                o.clusterSize = static_cast<float>(Num(fb, "cluster"));
                o.clusterCohesion = static_cast<float>(Num(fb, "clusterCohesion", 0.7));
                o.interiorHeight = static_cast<float>(Num(fb, "interior"));
                o.interiorFloor = static_cast<float>(Num(fb, "interiorFloor", 0.35));
                o.groupByTexture = true;
                o.facePairs = true;
                ForestBlockReport report;
                std::vector<std::pair<std::string, Fmt::MLOD::WriteModel>> variants;
                const Fmt::MLOD::WriteModel built = BuildForestBlock(stockModel, choice, o, &report, &variants);
                Fmt::MLODWriter::write(built, (stage / file).string());
                for (const auto& [name, model] : variants)
                    Fmt::MLODWriter::write(model, (stage / (name + ".p3d")).string());
            };
            build(Str(b, "mix"), static_cast<uint32_t>(Num(b, "seed")), outName);
            int k = 0;
            const cJSON* st;
            cJSON_ArrayForEach(st, Get(b, "stands"))
            {
                ++k;
                std::string file = "gb_" + block + "_op" + std::to_string(k) + ".p3d";
                std::replace(file.begin(), file.end(), ' ', '_');
                build(Str(st, "mix"), static_cast<uint32_t>(Num(st, "seed")), file);
                standModels.push_back(prefix + "\\" + file);
                step(file);
            }
        }
        catch (const std::exception& e)
        {
            error = block + ": " + e.what();
            return false;
        }
        ManifestAdd(manifest.root, path.source, prefix + "\\" + outName, standModels, optin);
        if (!standModels.empty())
            if (const cJSON* field = Get(r, "stands"))
            {
                cJSON* models = cJSON_GetObjectItemCaseSensitive(manifest.root, "models");
                cJSON_AddItemToObject(cJSON_GetArrayItem(models, cJSON_GetArraySize(models) - 1), "stand",
                                      cJSON_Duplicate(field, true));
            }
        step(block);
    }

    if (std::string e = CopyNamedTextures(stage, trees, prefix); !e.empty())
    {
        error = e;
        return false;
    }
    // build_grove_trees re-dumps the manifest with json.dumps(indent=2)
    if (!WriteAll(stage / "models.json", Crlf(PyDumps(manifest.root, static_cast<int>(Num(r, "manifestIndent", 2))) + "\n")))
    {
        error = "cannot write models.json";
        return false;
    }
    if (std::string e = PackArchive(stage, packDir, archive, prefix); !e.empty())
    {
        error = e;
        return false;
    }
    if (std::string e = WriteModJsonAndReadme(r, packDir); !e.empty())
    {
        error = e;
        return false;
    }
    step("archive");
    return true;
}

bool BuildSingles(const GrovePackInputs& in, const cJSON* r, const fs::path& packDir, const fs::path& work, int jobs,
                  const GrovePackProgress& progress, std::string& error)
{
    const std::string prefix = Str(r, "prefix"), archive = Str(r, "archive"), optin = Str(r, "optin");
    const fs::path stage = work / "stage", trees = work / "trees", stock = work / "stock";
    for (const fs::path& d : {stage, trees, stock})
        fs::create_directories(d);
    const std::map<std::string, fs::path> archives = {{"data3d", fs::path(in.gameDir) / "DTA" / "Data3D.pbo"},
                                                      {"o", fs::path(in.gameDir) / "AddOns" / "O.pbo"}};
    const cJSON* kinds = Get(r, "kinds");
    const std::vector<double> clamp = Nums<double>(r, "heightClamp");
    const std::vector<float> resolutions = Nums<float>(r, "resolutions");

    struct Model
    {
        std::string source, preset, family, kind, stem;
        fs::path stock;
        int seeds = 1;
        double height = 0; // as Python read it back from `tree single --info` (3 decimals)
        std::vector<std::string> written;
    };
    std::vector<Model> models;
    const cJSON* m;
    cJSON_ArrayForEach(m, Get(r, "models"))
    {
        Model x{Str(m, "source"), Str(m, "preset"), Str(m, "family"), Str(m, "kind")};
        x.seeds = static_cast<int>(Num(m, "seeds", 1));
        const size_t slash = x.source.find('\\');
        const std::string root = x.source.substr(0, slash), inner = x.source.substr(slash + 1);
        const auto arch = archives.find(Lower(root));
        if (arch == archives.end())
        {
            error = x.source + ": unknown archive " + root;
            return false;
        }
        x.stock = stock / root / inner;
        if (std::string e = ExtractStock(arch->second, inner, x.stock); !e.empty())
        {
            error = e;
            return false;
        }
        std::string file = x.source.substr(x.source.rfind('\\') + 1);
        file = file.substr(0, file.size() - 4);
        std::replace(file.begin(), file.end(), ' ', '_');
        x.stem = Lower(file);
        try
        {
            const SingleTreeReport info = DescribeSingleStock(Fmt::MLODWriter::describe(LoadAnyP3D(x.stock.string())));
            // `tree single --info` prints the height with 3 decimals; Python read that back
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(info.stockMax[1] - info.ground));
            x.height = std::atof(buf);
        }
        catch (const std::exception& e)
        {
            error = x.source + ": " + e.what();
            return false;
        }
        models.push_back(std::move(x));
    }
    struct Job
    {
        size_t model;
        int k;
    };
    std::vector<Job> jobsList;
    for (size_t i = 0; i < models.size(); ++i)
        for (int k = 0; k < models[i].seeds; ++k)
            jobsList.push_back({i, k});
    const int total = static_cast<int>(jobsList.size() * 2) + 1;
    int done = 0;
    const auto step = [&](const std::string& what)
    {
        if (progress.step)
            progress.step(++done, total, what);
    };
    const auto seedOf = [&](const Model& x, int k)
    {
        return static_cast<uint32_t>(Num(r, "seedBase", 7000)) + Crc32(x.source) % static_cast<uint32_t>(Num(r, "seedMod", 90000)) +
               static_cast<uint32_t>(Num(r, "seedStep", 7919)) * static_cast<uint32_t>(k);
    };
    const auto baseOf = [&](const Model& x, int k) { return x.stem + "_g" + std::to_string(k); };

    // 1. the Grove exports, photo barks and atlas trims, in parallel
    if (!Parallel(
            jobsList.size(), jobs,
            [&](size_t j) -> std::string
            {
                const Model& x = models[jobsList[j].model];
                const int k = jobsList[j].k;
                const cJSON* kind = Get(kinds, x.kind.c_str());
                if (!kind)
                    return x.source + ": unknown kind " + x.kind;
                const std::string base = baseOf(x, k);
                std::string preset = x.preset, speciesFile;
                if (const size_t at = preset.find('@'); at != std::string::npos)
                {
                    speciesFile = (fs::path(in.species) / "singles" / (preset.substr(at + 1) + ".species")).string();
                    preset.resize(at);
                }
                std::vector<std::string> height;
                if (Str(kind, "height") != "preset")
                {
                    const double grow = std::min(clamp.size() > 1 ? clamp[1] : 40.0,
                                                 std::max(clamp.empty() ? 3.0 : clamp[0], static_cast<double>(x.height)));
                    char buf[32];
                    std::snprintf(buf, sizeof(buf), "%.2f", grow);
                    height = {"--height", buf};
                }
                if (const cJSON* ph = Get(Get(r, "presetHeight"), preset.c_str()))
                    height = {"--height", x.height >= Num(ph, "atLeast") ? Str(ph, "above") : Str(ph, "below")};
                std::vector<std::string> extra = {"--twig-cards", "--budgets", Str(kind, "budgets")};
                if (const int nearLeaves = static_cast<int>(Num(kind, "near")); nearLeaves > 0)
                {
                    extra.push_back("--near-leaves");
                    extra.push_back(std::to_string(nearLeaves));
                }
                for (const std::string& s : Strs(kind, "groveArgs"))
                    extra.push_back(s);
                // per-kind generator switches the export reads from its environment (GROVE_CARD_TILT_DEG); set for
                // every kind, so the game's own environment cannot leak into the trees
                std::map<std::string, std::string> env;
                const cJSON* e;
                cJSON_ArrayForEach(e, Get(r, "groveEnv"))
                    if (cJSON_IsString(e))
                        env[e->string] = e->valuestring;
                cJSON_ArrayForEach(e, Get(kind, "groveEnv"))
                    if (cJSON_IsString(e))
                        env[e->string] = e->valuestring;
                const int rc = RunProcess(GroveArgs(in, preset, speciesFile, seedOf(x, k), height, prefix,
                                                    trees / (base + ".p3d"), extra), env);
                if (rc != 0)
                    return "grove-gen " + base + " failed (exit " + std::to_string(rc) + ")";
                // GROVE-REEDS: a family without a photo bark (reeds: grove-gen paints its own atlas) keeps the export's
                const std::string bark = Str(Get(r, "familyBark"), x.family.c_str());
                if (!bark.empty())
                    if (std::string e = PhotoBark(in.barks, bark, trees, base); !e.empty())
                        return e;
                if (!cJSON_IsTrue(Get(kind, "twigFull")))
                    for (const char* t : {"_twigs_ca.paa", "_twigs_ca_nohq.paa"})
                        DropTopMip(trees / (base + t));
                return {};
            },
            [&](size_t j) { step(baseOf(models[jobsList[j].model], jobsList[j].k)); }, progress, error))
        return false;

    // 2. the stock rebuilds, in table order (engine shape code is not shared across threads here)
    for (const Job& j : jobsList)
    {
        if (progress.cancelled && progress.cancelled())
        {
            error = "cancelled";
            return false;
        }
        Model& x = models[j.model];
        const cJSON* kind = Get(kinds, x.kind.c_str());
        const cJSON* so = Get(kind, "single");
        const std::string outName = "gs_" + x.stem + (j.k ? "_op" + std::to_string(j.k) : std::string()) + ".p3d";
        try
        {
            const Fmt::MLOD::WriteModel stockModel = Fmt::MLODWriter::describe(LoadAnyP3D(x.stock.string()));
            const Fmt::MLOD::WriteModel tree =
                Fmt::MLODWriter::describe(Fmt::MLODLoader::load((trees / (baseOf(x, j.k) + ".p3d")).string()));
            SingleTreeOptions o;
            o.treeLods = Nums<int>(kind, "treeLods");
            o.resolutions = resolutions;
            o.sink = 0.1f;
            o.yaw = 0.0f;
            o.scale = 0.0f;
            o.fitHeight = true;
            o.fitWidth = cJSON_IsTrue(Get(so, "fitWidth"));
            o.maxWidthRatio = static_cast<float>(Num(so, "maxWidthRatio", 1.6));
            o.shadowCoarser = 0;
            const std::string row = Str(so, "row");
            o.row = row.empty() ? 0 : row == "auto" ? -1 : std::stoi(row);
            o.bare = cJSON_IsTrue(Get(so, "bare"));
            o.fitIsotropic = cJSON_IsTrue(Get(so, "fitIso"));
            SingleTreeReport report;
            Fmt::MLOD::WriteModel model = BuildSingleTree(stockModel, tree, o, &report);
            // COL-001 (TreeCommand SingleTree): a Geometry LOD that came without per-point mass gets the stock
            // model's engine mass spread over its points; the stock shape is only loaded when that is needed
            for (auto& lod : model.lods)
                if (std::fabs(lod.resolution - 1e13f) < 1e11f && lod.mass.empty() && !lod.points.empty())
                {
                    auto* shape = new LODShapeWithShadow(x.stock.string().c_str(), false);
                    const float stockMass = shape->NLevels() > 0 ? shape->Mass() : 0.0f;
                    delete shape;
                    if (stockMass > 0.0f)
                        lod.mass.assign(lod.points.size(), stockMass / static_cast<float>(lod.points.size()));
                }
            Fmt::MLODWriter::write(model, (stage / outName).string());
        }
        catch (const std::exception& e)
        {
            error = outName + ": " + e.what();
            return false;
        }
        x.written.push_back(prefix + "\\" + outName);
        step(outName);
    }

    if (std::string e = CopyNamedTextures(stage, trees, prefix); !e.empty())
    {
        error = e;
        return false;
    }
    DedupeTextures(stage, prefix);
    Json manifest;
    manifest.root = cJSON_CreateObject();
    cJSON_AddNumberToObject(manifest.root, "api", 1);
    cJSON* list = cJSON_AddArrayToObject(manifest.root, "models");
    for (const Model& x : models)
    {
        cJSON* e = cJSON_CreateObject();
        cJSON_AddStringToObject(e, "source", x.source.c_str());
        cJSON_AddStringToObject(e, "model", x.written[0].c_str());
        cJSON* v = cJSON_AddArrayToObject(e, "variants");
        for (size_t i = 1; i < x.written.size(); ++i)
            cJSON_AddItemToArray(v, cJSON_CreateString(x.written[i].c_str()));
        cJSON_AddStringToObject(e, "optin", optin.c_str());
        cJSON_AddItemToArray(list, e);
    }
    const std::string text = PyDumps(manifest.root, static_cast<int>(Num(r, "manifestIndent", 1))) + "\n";
    if (text.size() > static_cast<size_t>(Num(r, "maxManifestBytes", 65536)))
    {
        error = "models.json is over 64 KB; ModelCache would ignore every entry";
        return false;
    }
    if (!WriteAll(stage / "models.json", Crlf(text)))
    {
        error = "cannot write models.json";
        return false;
    }
    if (std::string e = PackArchive(stage, packDir, archive, prefix); !e.empty())
    {
        error = e;
        return false;
    }
    if (std::string e = WriteModJsonAndReadme(r, packDir); !e.empty())
    {
        error = e;
        return false;
    }
    step("archive");
    return true;
}

} // namespace

GroveBlockPath GroveForestBlockPath(const std::string& name)
{
    GroveBlockPath p;
    const size_t slash = name.find('\\');
    const size_t last = name.rfind('\\');
    p.archive = slash == std::string::npos ? std::string("data3d") : Lower(name.substr(0, slash));
    p.entry = (slash == std::string::npos ? name : name.substr(slash + 1)) + ".p3d";
    p.stem = last == std::string::npos ? name : name.substr(last + 1);
    p.source = (slash == std::string::npos ? "data3d\\" + name : name) + ".p3d";
    return p;
}

std::string GroveRecipeFolder(const std::string& recipe)
{
    std::string text;
    if (!ReadAll(recipe, text))
        return {};
    Json j;
    j.root = cJSON_Parse(text.c_str());
    return j.root ? Str(j.root, "folder") : std::string();
}

bool BuildGrovePack(const GrovePackInputs& inputs, const std::string& packDir, const std::string& workDir, int jobs,
                    const GrovePackProgress& progress, std::string& error)
{
    std::string text;
    if (!ReadAll(inputs.recipe, text))
    {
        error = "cannot read " + inputs.recipe;
        return false;
    }
    Json recipe;
    recipe.root = cJSON_Parse(text.c_str());
    if (!recipe.root)
    {
        error = inputs.recipe + ": not JSON";
        return false;
    }
    std::error_code ec;
    if (!fs::is_regular_file(inputs.groveGen, ec))
    {
        error = "no generator at " + inputs.groveGen;
        return false;
    }
    fs::remove_all(workDir, ec);
    fs::remove_all(packDir, ec);
    fs::create_directories(packDir, ec);
    bool ok = false;
    try
    {
        const std::string kind = Str(recipe.root, "kind");
        if (kind == "forest")
            ok = BuildForest(inputs, recipe.root, packDir, workDir, jobs, progress, error);
        else if (kind == "singles")
            ok = BuildSingles(inputs, recipe.root, packDir, workDir, jobs, progress, error);
        else
            error = inputs.recipe + ": unknown kind '" + kind + "'";
    }
    catch (const std::exception& e)
    {
        error = e.what();
        ok = false;
    }
    if (ok)
        fs::remove_all(workDir, ec);
    return ok;
}

} // namespace Poseidon::Asset::Formats::Procedural
