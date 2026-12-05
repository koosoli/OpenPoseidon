// SPDX-License-Identifier: GPL-3.0-or-later
#include <Poseidon/Dev/NpcChat/NpcChatParadee.hpp>

#include <Poseidon/Dev/NpcChat/NpcChatProviders.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <onnxruntime/include/onnxruntime_c_api.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace Poseidon::NpcChat
{
namespace
{
constexpr const char* kModel = "assets/voice/paradee/paradee_int8.onnx";
constexpr const char* kGold = "assets/voice/paradee/us_gold.json";
constexpr const char* kSilver = "assets/voice/paradee/us_silver.json";
#ifdef _WIN32
constexpr const char* kRuntime = "assets/voice/onnxruntime/onnxruntime.dll";
#else
constexpr const char* kRuntime = "assets/voice/onnxruntime/libonnxruntime.so";
#endif
constexpr int kSampleRate = 24000;
// The model takes at most 512 ids, its two pads included.
constexpr size_t kMaxIds = 510;

// assets/voice beside the exe (the game folder, or dist for a harness run). The game changes its working folder
// to the retail data (-C), so a path relative to that would look in the wrong place; the working folder is the
// fallback for tests run from a folder that holds assets/voice.
std::filesystem::path VoiceFile(const char* relative)
{
    static const std::filesystem::path exeDir = []
    {
#ifdef _WIN32
        wchar_t buffer[MAX_PATH] = {};
        const DWORD n = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
        return n > 0 && n < MAX_PATH ? std::filesystem::path(buffer).parent_path() : std::filesystem::path();
#else
        std::error_code ec;
        return std::filesystem::read_symlink("/proc/self/exe", ec).parent_path();
#endif
    }();
    std::error_code ec;
    if (!exeDir.empty())
        if (std::filesystem::path p = exeDir / relative; std::filesystem::exists(p, ec))
            return p;
    return std::filesystem::absolute(relative, ec);
}

// The model's voices in config.json order; only the American two read misaki's US phonemes.
const char* const kModelVoices[] = {"af_heart", "bf_isabella", "am_puck", "bm_fable"};

// config.json "vocab": the phoneme (one code point) -> id. Kokoro's own table.
const std::pair<char32_t, int64_t> kVocab[] = {
    {0x003B, 1}, {0x003A, 2}, {0x002C, 3}, {0x002E, 4}, {0x0021, 5}, {0x003F, 6}, {0x2014, 9}, {0x2026, 10},
    {0x0022, 11}, {0x0028, 12}, {0x0029, 13}, {0x201C, 14}, {0x201D, 15}, {0x0020, 16}, {0x0303, 17}, {0x02A3, 18},
    {0x02A5, 19}, {0x02A6, 20}, {0x02A8, 21}, {0x1D5D, 22}, {0xAB67, 23}, {0x0041, 24}, {0x0049, 25}, {0x004F, 31},
    {0x0051, 33}, {0x0053, 35}, {0x0054, 36}, {0x0057, 39}, {0x0059, 41}, {0x1D4A, 42}, {0x0061, 43}, {0x0062, 44},
    {0x0063, 45}, {0x0064, 46}, {0x0065, 47}, {0x0066, 48}, {0x0068, 50}, {0x0069, 51}, {0x006A, 52}, {0x006B, 53},
    {0x006C, 54}, {0x006D, 55}, {0x006E, 56}, {0x006F, 57}, {0x0070, 58}, {0x0071, 59}, {0x0072, 60}, {0x0073, 61},
    {0x0074, 62}, {0x0075, 63}, {0x0076, 64}, {0x0077, 65}, {0x0078, 66}, {0x0079, 67}, {0x007A, 68}, {0x0251, 69},
    {0x0250, 70}, {0x0252, 71}, {0x00E6, 72}, {0x03B2, 75}, {0x0254, 76}, {0x0255, 77}, {0x00E7, 78}, {0x0256, 80},
    {0x00F0, 81}, {0x02A4, 82}, {0x0259, 83}, {0x025A, 85}, {0x025B, 86}, {0x025C, 87}, {0x025F, 90}, {0x0261, 92},
    {0x0265, 99}, {0x0268, 101}, {0x026A, 102}, {0x029D, 103}, {0x026F, 110}, {0x0270, 111}, {0x014B, 112}, {0x0273, 113},
    {0x0272, 114}, {0x0274, 115}, {0x00F8, 116}, {0x0278, 118}, {0x03B8, 119}, {0x0153, 120}, {0x0279, 123}, {0x027E, 125},
    {0x027B, 126}, {0x0281, 128}, {0x027D, 129}, {0x0282, 130}, {0x0283, 131}, {0x0288, 132}, {0x02A7, 133}, {0x028A, 135},
    {0x028B, 136}, {0x028C, 138}, {0x0263, 139}, {0x0264, 140}, {0x03C7, 142}, {0x028E, 143}, {0x0292, 147}, {0x0294, 148},
    {0x02C8, 156}, {0x02CC, 157}, {0x02D0, 158}, {0x02B0, 162}, {0x02B2, 164}, {0x2193, 169}, {0x2192, 171}, {0x2197, 172},
    {0x2198, 173}, {0x1D7B, 177},
};

std::u32string Utf32(const std::string& s)
{
    std::u32string out;
    for (size_t i = 0; i < s.size();)
    {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        char32_t cp = c;
        size_t n = 1;
        if (c >= 0xF0)
            cp = c & 0x07, n = 4;
        else if (c >= 0xE0)
            cp = c & 0x0F, n = 3;
        else if (c >= 0xC0)
            cp = c & 0x1F, n = 2;
        if (i + n > s.size())
            break;
        for (size_t k = 1; k < n; ++k)
            cp = (cp << 6) | (static_cast<unsigned char>(s[i + k]) & 0x3F);
        out.push_back(cp);
        i += n;
    }
    return out;
}

std::string Utf8(const std::u32string& s)
{
    std::string out;
    for (const char32_t cp : s)
    {
        if (cp < 0x80)
            out.push_back(static_cast<char>(cp));
        else if (cp < 0x800)
        {
            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else if (cp < 0x10000)
        {
            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
        else
        {
            out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::string Lower(std::string s)
{
    for (char& c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Lookup(const ParadeeLexicon& lexicon, const std::string& word)
{
    std::string lower = Lower(word);
    std::string capital = lower;
    if (!capital.empty())
        capital[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(capital[0])));
    for (const std::string* key : {&word, static_cast<const std::string*>(&lower), static_cast<const std::string*>(&capital)})
        if (const auto it = lexicon.find(*key); it != lexicon.end() && !it->second.empty())
            return it->second;
    return {};
}

bool Ends(const std::string& s, const char* tail)
{
    const size_t n = std::strlen(tail);
    return s.size() >= n && s.compare(s.size() - n, n, tail) == 0;
}

bool IsSibilant(char32_t c) { return std::u32string_view(U"szʃʒʧʤ").find(c) != std::u32string_view::npos; }
bool IsVoiced(char32_t c)
{
    return std::u32string_view(U"bdɡvzðʒʤmnŋlɹwjAIOWYaeiouæɑɔəɛɪʊʌɜɚᵊ").find(c) != std::u32string_view::npos;
}

// A known stem with an English ending: plural / possessive, past tense, -ing (misaki's own suffix rules, reduced).
std::string Suffixed(const ParadeeLexicon& lexicon, const std::string& word)
{
    const std::string w = Lower(word);
    auto with = [](const std::string& stem, const char32_t* afterSibilant, const char32_t* afterVoiced,
                   const char32_t* otherwise) -> std::string
    {
        const std::u32string s = Utf32(stem);
        const char32_t last = s.empty() ? U' ' : s.back();
        return stem + Utf8(IsSibilant(last) ? afterSibilant : IsVoiced(last) ? afterVoiced : otherwise);
    };
    if (Ends(w, "'s") && w.size() > 2)
        if (const std::string b = Lookup(lexicon, w.substr(0, w.size() - 2)); !b.empty())
            return with(b, U"ᵻz", U"z", U"s");
    if (Ends(w, "s") && w.size() > 3)
        for (const size_t cut : {size_t(1), size_t(2)})
            if (const std::string b = Lookup(lexicon, w.substr(0, w.size() - cut)); !b.empty())
                return with(b, U"ᵻz", U"z", U"s");
    if (Ends(w, "ed") && w.size() > 4)
        for (const size_t cut : {size_t(2), size_t(1)})
            if (const std::string b = Lookup(lexicon, w.substr(0, w.size() - cut)); !b.empty())
            {
                const std::u32string s = Utf32(b);
                const char32_t last = s.empty() ? U' ' : s.back();
                return b + Utf8(last == U't' || last == U'd' ? U"ᵻd" : IsVoiced(last) ? U"d" : U"t");
            }
    if (Ends(w, "ing") && w.size() > 5)
        for (const std::string& stem : {w.substr(0, w.size() - 3), w.substr(0, w.size() - 3) + "e"})
            if (const std::string b = Lookup(lexicon, stem); !b.empty())
                return b + Utf8(U"ɪŋ");
    return {};
}

// Letter-to-sound for the words no dictionary holds: Everon's and Malden's towns (Figari, Montignac, Lipany...)
// and callsigns. Continental spellings read the continental way, stressed on the last syllable but one.
struct Rule
{
    const char* letters;
    const char32_t* sound;
};
const Rule kRules[] = {
    {"tch", U"ʧ"}, {"sch", U"ʃ"}, {"eau", U"O"}, {"aux", U"O"}, {"ille", U"il"}, {"gn", U"nj"},
    {"ch", U"ʃ"},  {"sh", U"ʃ"},  {"th", U"θ"},  {"ph", U"f"},   {"qu", U"k"},    {"ck", U"k"},
    {"ng", U"ŋ"},  {"ou", U"u"},  {"au", U"O"},  {"ai", U"A"},   {"ay", U"A"},    {"ei", U"A"},
    {"ee", U"i"},  {"ea", U"i"},  {"ie", U"i"},  {"oo", U"u"},   {"oi", U"wɑ"},   {"oa", U"O"},
    {"ue", U"u"},  {"ui", U"wi"}, {"ia", U"iə"}, {"io", U"iO"},  {"a", U"ɑ"},     {"e", U"ɛ"},
    {"i", U"i"},   {"o", U"O"},   {"u", U"u"},   {"y", U"i"},    {"b", U"b"},     {"c", U"k"},
    {"d", U"d"},   {"f", U"f"},   {"g", U"ɡ"},   {"h", U"h"},    {"j", U"ʒ"},     {"k", U"k"},
    {"l", U"l"},   {"m", U"m"},   {"n", U"n"},   {"p", U"p"},    {"r", U"ɹ"},     {"s", U"s"},
    {"t", U"t"},   {"v", U"v"},   {"w", U"w"},   {"x", U"ks"},   {"z", U"z"},
};

bool IsNucleus(char32_t c) { return std::u32string_view(U"ɑɛiOuAəæɪʊʌ").find(c) != std::u32string_view::npos; }

std::string LettersToSound(const std::string& word)
{
    const std::string w = Lower(word);
    std::u32string phon;
    for (size_t i = 0; i < w.size();)
    {
        bool matched = false;
        for (const Rule& r : kRules)
        {
            const size_t n = std::strlen(r.letters);
            if (w.compare(i, n, r.letters) != 0)
                continue;
            std::u32string sound = r.sound;
            const char next = i + n < w.size() ? w[i + n] : '\0';
            if (n == 1 && w[i] == 'c' && (next == 'e' || next == 'i' || next == 'y'))
                sound = U"s"; // soft c
            if (n == 1 && w[i] == 'g' && (next == 'e' || next == 'i' || next == 'y'))
                sound = U"ʒ"; // soft g
            if (n == 1 && w[i] == 'e' && i + 1 == w.size() && w.size() > 3)
                sound.clear(); // a silent final e
            phon += sound;
            i += n;
            matched = true;
            break;
        }
        if (!matched)
            ++i;
    }
    std::vector<size_t> nuclei;
    for (size_t k = 0; k < phon.size(); ++k)
        if (IsNucleus(phon[k]) && (k == 0 || !IsNucleus(phon[k - 1])))
            nuclei.push_back(k);
    if (nuclei.empty())
        return Utf8(phon);
    size_t at = nuclei.size() >= 2 ? nuclei[nuclei.size() - 2] : nuclei[0];
    if (at > 0 && !IsNucleus(phon[at - 1]))
        --at; // the stress mark goes before the syllable's onset consonant
    phon.insert(at, 1, U'ˈ');
    return Utf8(phon);
}

const char* const kOnes[] = {"zero",    "one",     "two",       "three",    "four",    "five",    "six",
                             "seven",   "eight",   "nine",      "ten",      "eleven",  "twelve",  "thirteen",
                             "fourteen", "fifteen", "sixteen",  "seventeen", "eighteen", "nineteen"};
const char* const kTens[] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

std::string NumberWords(unsigned long long n)
{
    if (n < 20)
        return kOnes[n];
    if (n < 100)
        return std::string(kTens[n / 10]) + (n % 10 ? std::string(" ") + kOnes[n % 10] : "");
    if (n < 1000)
        return std::string(kOnes[n / 100]) + " hundred" + (n % 100 ? " " + NumberWords(n % 100) : "");
    if (n < 1000000)
        return NumberWords(n / 1000) + " thousand" + (n % 1000 ? " " + NumberWords(n % 1000) : "");
    std::string digits = std::to_string(n), out;
    for (const char d : digits)
        out += (out.empty() ? "" : " ") + std::string(kOnes[d - '0']);
    return out;
}

std::string WordPhonemes(const ParadeeLexicon& lexicon, const std::string& word)
{
    if (std::all_of(word.begin(), word.end(), [](char c) { return std::isdigit(static_cast<unsigned char>(c)); }))
    {
        unsigned long long n = 0;
        for (const char c : word.substr(0, 15))
            n = n * 10 + static_cast<unsigned long long>(c - '0');
        std::istringstream words(NumberWords(n));
        std::string part, out;
        while (words >> part)
            out += (out.empty() ? "" : " ") + WordPhonemes(lexicon, part);
        return out;
    }
    if (std::string p = Lookup(lexicon, word); !p.empty())
        return p;
    const bool capitals = word.size() <= 4 && std::all_of(word.begin(), word.end(), [](char c) {
                              return std::isupper(static_cast<unsigned char>(c));
                          });
    if (capitals)
    {
        std::string out;
        for (const char c : word)
        {
            const std::string letter = Lookup(lexicon, std::string(1, c));
            out += (out.empty() ? "" : " ") + (letter.empty() ? LettersToSound(std::string(1, c)) : letter);
        }
        return out;
    }
    if (std::string p = Suffixed(lexicon, word); !p.empty())
        return p;
    return LettersToSound(word);
}

bool IsPunct(char c) { return std::strchr(".,!?;:\"()", c) != nullptr && c != '\0'; }

// ---- ONNX Runtime, loaded once on the worker thread ----

struct Runtime
{
    bool tried = false;
    std::string error;
#ifdef _WIN32
    HMODULE dll = nullptr;
#else
    void* dll = nullptr;
#endif
    const OrtApi* api = nullptr;
    OrtEnv* env = nullptr;
    OrtSession* session = nullptr;
    OrtMemoryInfo* memory = nullptr;
    OrtRunOptions* run = nullptr;
    ParadeeLexicon lexicon;
};

std::mutex s_mutex;
Runtime s_runtime;

bool ReadTextFile(const std::filesystem::path& path, std::string& out)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// misaki's dictionary files are one flat JSON object: "word": "phonemes", or "word": {"DEFAULT": "...", "NOUN": ...}.
// Read straight into the map, nothing kept but the words.
struct JsonReader
{
    const std::string& text;
    size_t at = 0;
    void Space()
    {
        while (at < text.size() && std::isspace(static_cast<unsigned char>(text[at])))
            ++at;
    }
    bool Take(char c)
    {
        Space();
        if (at < text.size() && text[at] == c)
            return ++at, true;
        return false;
    }
    bool String(std::string& out)
    {
        out.clear();
        if (!Take('"'))
            return false;
        while (at < text.size() && text[at] != '"')
        {
            char c = text[at++];
            if (c != '\\')
            {
                out.push_back(c);
                continue;
            }
            if (at >= text.size())
                return false;
            c = text[at++];
            if (c != 'u')
            {
                out.push_back(c == 'n' ? '\n' : c == 't' ? '\t' : c);
                continue;
            }
            auto hex4 = [&](char32_t& v)
            {
                if (at + 4 > text.size())
                    return false;
                v = static_cast<char32_t>(std::stoul(text.substr(at, 4), nullptr, 16));
                at += 4;
                return true;
            };
            char32_t cp = 0;
            if (!hex4(cp))
                return false;
            if (cp >= 0xD800 && cp < 0xDC00 && at + 6 <= text.size() && text[at] == '\\' && text[at + 1] == 'u')
            {
                at += 2;
                char32_t low = 0;
                if (!hex4(low))
                    return false;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            }
            out += Utf8(std::u32string(1, cp));
        }
        return Take('"');
    }
    // A value that is not a string: null, a number, true/false, or an object (its "DEFAULT" string kept).
    bool Value(std::string& out)
    {
        Space();
        out.clear();
        if (at < text.size() && text[at] == '"')
            return String(out);
        if (Take('{'))
        {
            std::string key, value;
            if (Take('}'))
                return true;
            do
            {
                if (!String(key) || !Take(':') || !Value(value))
                    return false;
                if (key == "DEFAULT")
                    out = value;
            } while (Take(','));
            return Take('}');
        }
        while (at < text.size() && std::strchr(",}", text[at]) == nullptr)
            ++at; // null, a number, true / false
        return true;
    }
};

bool LoadLexicon(const std::filesystem::path& path, ParadeeLexicon& lexicon)
{
    std::string text;
    if (!ReadTextFile(path, text))
        return false;
    JsonReader json{text};
    if (!json.Take('{'))
        return false;
    std::string word, phonemes;
    if (json.Take('}'))
        return true;
    do
    {
        if (!json.String(word) || !json.Take(':') || !json.Value(phonemes))
            return false;
        if (!phonemes.empty())
            lexicon.emplace(word, phonemes); // gold is read first and wins
    } while (json.Take(','));
    return json.Take('}');
}

bool Check(const OrtApi* api, OrtStatus* status, std::string& error, const char* what)
{
    if (!status)
        return true;
    error = std::string(what) + ": " + api->GetErrorMessage(status);
    api->ReleaseStatus(status);
    return false;
}

bool EnsureRuntime(Runtime& rt)
{
    if (rt.tried)
        return rt.session != nullptr;
    rt.tried = true;
    if (!ParadeeInstalled())
    {
        rt.error = "The local voice is not installed (assets/voice; scripts/Build-Voice.ps1 stages it).";
        return false;
    }
    const std::filesystem::path dllPath = VoiceFile(kRuntime);
#ifdef _WIN32
    rt.dll = LoadLibraryExW(dllPath.wstring().c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    using GetBase = const OrtApiBase*(ORT_API_CALL*)();
    const auto getBase = rt.dll ? reinterpret_cast<GetBase>(GetProcAddress(rt.dll, "OrtGetApiBase")) : nullptr;
#else
    rt.dll = dlopen(dllPath.string().c_str(), RTLD_NOW | RTLD_LOCAL);
    using GetBase = const OrtApiBase* (*)();
    const auto getBase = rt.dll ? reinterpret_cast<GetBase>(dlsym(rt.dll, "OrtGetApiBase")) : nullptr;
#endif
    if (!getBase)
    {
        rt.error = "Could not load ONNX Runtime from " + dllPath.string();
        return false;
    }
    rt.api = getBase()->GetApi(ORT_API_VERSION);
    if (!rt.api)
    {
        rt.error = std::string("ONNX Runtime ") + getBase()->GetVersionString() + " does not offer API version " +
                   std::to_string(ORT_API_VERSION);
        return false;
    }
    const OrtApi* api = rt.api;
    OrtSessionOptions* options = nullptr;
    // One thread: the line is short, and the frame's threads are the game's.
    if (!Check(api, api->CreateEnv(ORT_LOGGING_LEVEL_WARNING, "paradee", &rt.env), rt.error, "ONNX Runtime") ||
        !Check(api, api->CreateSessionOptions(&options), rt.error, "ONNX Runtime") ||
        !Check(api, api->SetIntraOpNumThreads(options, 1), rt.error, "ONNX Runtime") ||
        !Check(api, api->SetInterOpNumThreads(options, 1), rt.error, "ONNX Runtime") ||
        !Check(api, api->SetSessionGraphOptimizationLevel(options, ORT_ENABLE_ALL), rt.error, "ONNX Runtime"))
        return false;
    const std::filesystem::path modelPath = VoiceFile(kModel);
    const bool created =
#ifdef _WIN32
        Check(api, api->CreateSession(rt.env, modelPath.wstring().c_str(), options, &rt.session), rt.error,
              "Loading the Paradee model");
#else
        Check(api, api->CreateSession(rt.env, modelPath.string().c_str(), options, &rt.session), rt.error,
              "Loading the Paradee model");
#endif
    api->ReleaseSessionOptions(options);
    if (!created ||
        !Check(api, api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &rt.memory), rt.error, "ONNX Runtime"))
    {
        rt.session = nullptr;
        return false;
    }
    // The arena grows to the longest line it was asked for and kept it: 64 MB after loading became 250 MB after a
    // seven-second line. Handing it back after every run keeps the arena's speed and not its high-water mark.
    if (!Check(api, api->CreateRunOptions(&rt.run), rt.error, "ONNX Runtime") ||
        !Check(api, api->AddRunConfigEntry(rt.run, "memory.enable_memory_arena_shrinkage", "cpu:0"), rt.error,
               "ONNX Runtime"))
    {
        rt.session = nullptr;
        return false;
    }
    if (!LoadLexicon(VoiceFile(kGold), rt.lexicon) || !LoadLexicon(VoiceFile(kSilver), rt.lexicon))
    {
        rt.error = "Could not read misaki's dictionary in assets/voice/paradee";
        rt.session = nullptr;
        return false;
    }
    LOG_INFO(Audio, "NPC chat: local Paradee voice ready (ONNX Runtime {}, {} words)", getBase()->GetVersionString(),
             rt.lexicon.size());
    return true;
}

bool Synthesize(Runtime& rt, std::vector<int64_t>& ids, int64_t voice, float speed, std::vector<float>& out,
                std::string& error)
{
    const OrtApi* api = rt.api;
    const int64_t idsShape[2] = {1, static_cast<int64_t>(ids.size())};
    const int64_t oneShape[1] = {1};
    OrtValue* inputs[3] = {nullptr, nullptr, nullptr};
    OrtValue* output = nullptr;
    auto release = [&]
    {
        for (OrtValue*& v : inputs)
            if (v)
                api->ReleaseValue(v), v = nullptr;
        if (output)
            api->ReleaseValue(output), output = nullptr;
    };
    const bool ok =
        Check(api,
              api->CreateTensorWithDataAsOrtValue(rt.memory, ids.data(), ids.size() * sizeof(int64_t), idsShape, 2,
                                                  ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &inputs[0]),
              error, "Paradee") &&
        Check(api,
              api->CreateTensorWithDataAsOrtValue(rt.memory, &speed, sizeof(float), oneShape, 1,
                                                  ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inputs[1]),
              error, "Paradee") &&
        Check(api,
              api->CreateTensorWithDataAsOrtValue(rt.memory, &voice, sizeof(int64_t), oneShape, 1,
                                                  ONNX_TENSOR_ELEMENT_DATA_TYPE_INT64, &inputs[2]),
              error, "Paradee");
    if (!ok)
    {
        release();
        return false;
    }
    const char* inputNames[3] = {"input_ids", "speed", "voice"};
    const char* outputNames[1] = {"waveform"};
    if (!Check(api, api->Run(rt.session, rt.run, inputNames, inputs, 3, outputNames, 1, &output), error, "Paradee"))
    {
        release();
        return false;
    }
    float* data = nullptr;
    OrtTensorTypeAndShapeInfo* info = nullptr;
    size_t count = 0;
    if (Check(api, api->GetTensorMutableData(output, reinterpret_cast<void**>(&data)), error, "Paradee") &&
        Check(api, api->GetTensorTypeAndShape(output, &info), error, "Paradee"))
    {
        api->GetTensorShapeElementCount(info, &count);
        api->ReleaseTensorTypeAndShapeInfo(info);
        out.insert(out.end(), data, data + count);
    }
    release();
    return count > 0;
}

// The text in pieces of at most kMaxIds: whole sentences, and a sentence too long for one run cut between words.
std::vector<std::string> Pieces(const std::string& phonemes)
{
    std::vector<std::string> pieces;
    std::u32string all = Utf32(phonemes), current;
    auto flush = [&]
    {
        while (!current.empty() && current.front() == U' ')
            current.erase(current.begin());
        if (!current.empty())
            pieces.push_back(Utf8(current));
        current.clear();
    };
    for (size_t i = 0; i < all.size(); ++i)
    {
        current.push_back(all[i]);
        const bool sentenceEnd = all[i] == U'.' || all[i] == U'!' || all[i] == U'?';
        if (sentenceEnd)
            flush();
        else if (current.size() >= kMaxIds - 10)
        {
            const size_t space = current.rfind(U' ');
            std::u32string rest = space == std::u32string::npos ? std::u32string() : current.substr(space + 1);
            if (space != std::u32string::npos)
                current.resize(space);
            flush();
            current = rest;
        }
    }
    flush();
    return pieces;
}
} // namespace

std::vector<std::string> ParadeeVoices() { return {"am_puck", "af_heart"}; }

bool ParadeeInstalled()
{
    std::error_code ec;
    return std::filesystem::exists(VoiceFile(kModel), ec) && std::filesystem::exists(VoiceFile(kGold), ec) &&
           std::filesystem::exists(VoiceFile(kSilver), ec) && std::filesystem::exists(VoiceFile(kRuntime), ec);
}

std::string ParadeePhonemes(const ParadeeLexicon& lexicon, const std::string& rawText)
{
    // Typographic apostrophes and dashes to plain ones; letters and digits apart ("T72" is "T seventy two").
    std::string text;
    for (size_t i = 0; i < rawText.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char>(rawText[i]);
        if (c == 0xE2 && i + 2 < rawText.size() && static_cast<unsigned char>(rawText[i + 1]) == 0x80)
        {
            const unsigned char d = static_cast<unsigned char>(rawText[i + 2]);
            text.push_back(d == 0x98 || d == 0x99 ? '\'' : d == 0x93 || d == 0x94 ? ',' : ' ');
            i += 2;
            continue;
        }
        if (!text.empty() && ((std::isalpha(c) && std::isdigit(static_cast<unsigned char>(text.back()))) ||
                              (std::isdigit(c) && std::isalpha(static_cast<unsigned char>(text.back())))))
            text.push_back(' ');
        text.push_back(c == '-' || c == '/' ? ' ' : static_cast<char>(c));
    }
    std::string out;
    for (size_t i = 0; i < text.size();)
    {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (std::isalpha(c) || std::isdigit(c))
        {
            size_t j = i;
            while (j < text.size() && (std::isalnum(static_cast<unsigned char>(text[j])) ||
                                       (text[j] == '\'' && j + 1 < text.size() &&
                                        std::isalpha(static_cast<unsigned char>(text[j + 1])))))
                ++j;
            if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
            out += WordPhonemes(lexicon, text.substr(i, j - i));
            i = j;
        }
        else if (IsPunct(static_cast<char>(c)))
        {
            while (!out.empty() && out.back() == ' ')
                out.pop_back();
            out.push_back(static_cast<char>(c));
            out.push_back(' ');
            ++i;
        }
        else
        {
            if (!out.empty() && out.back() != ' ')
                out.push_back(' ');
            ++i;
        }
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

std::vector<int64_t> ParadeeTokenIds(const std::string& phonemes)
{
    std::vector<int64_t> ids{0};
    for (const char32_t cp : Utf32(phonemes))
        for (const auto& [ch, id] : kVocab)
            if (ch == cp)
            {
                ids.push_back(id);
                break;
            }
    ids.push_back(0);
    return ids;
}

bool ParadeeWarmUp(std::string& error)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (EnsureRuntime(s_runtime))
        return true;
    error = s_runtime.error;
    return false;
}

bool ParadeeSpeakToWav(const std::string& text, const std::string& voice, float speed, std::string& wav,
                       std::string& error)
{
    std::lock_guard<std::mutex> lock(s_mutex);
    if (!EnsureRuntime(s_runtime))
    {
        error = s_runtime.error;
        return false;
    }
    int64_t voiceIndex = 2; // am_puck
    for (int64_t i = 0; i < 4; ++i)
        if (voice == kModelVoices[i])
            voiceIndex = i;
    std::vector<float> samples;
    const std::vector<float> pause(static_cast<size_t>(kSampleRate / 10), 0.0f);
    for (const std::string& piece : Pieces(ParadeePhonemes(s_runtime.lexicon, text)))
    {
        std::vector<int64_t> ids = ParadeeTokenIds(piece);
        if (ids.size() <= 2)
            continue;
        if (!samples.empty())
            samples.insert(samples.end(), pause.begin(), pause.end());
        if (!Synthesize(s_runtime, ids, voiceIndex, std::clamp(speed, 0.5f, 2.0f), samples, error))
            return false;
    }
    if (samples.empty())
    {
        error = "The local voice had nothing to say for this line";
        return false;
    }
    std::vector<int16_t> pcm(samples.size());
    for (size_t i = 0; i < samples.size(); ++i)
        pcm[i] = static_cast<int16_t>(std::lround(std::clamp(samples[i], -1.0f, 1.0f) * 32767.0f));
    wav = MakeWav(pcm.data(), pcm.size(), kSampleRate);
    return true;
}
} // namespace Poseidon::NpcChat
