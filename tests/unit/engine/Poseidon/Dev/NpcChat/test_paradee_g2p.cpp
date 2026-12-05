// The local Paradee voice's text-to-phoneme step (NpcChatParadee.cpp): what the model is fed must be misaki's
// American spelling, with every character in its vocabulary. These run on a small hand lexicon, so they need
// neither the dictionaries nor the model.

#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Dev/NpcChat/NpcChatParadee.hpp>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>

using namespace Poseidon::NpcChat;

namespace
{
ParadeeLexicon Lexicon()
{
    return {{"bravo", "bɹˈɑvO"}, {"tank", "tˈæŋk"},  {"attack", "ətˈæk"}, {"five", "fˈIv"},   {"seventy", "sˈɛvənti"},
            {"two", "tˈu"},      {"H", "ˈAʧ"},       {"Q", "kjˈu"},       {"T", "tˈi"},      {"OK", "ˌOkˈA"},
            {"move", "mˈuv"},    {"to", "tu"},       {"the", "ði"}};
}

// one id per phoneme code point, plus the two pads: nothing was dropped as unknown
size_t CodePoints(const std::string& s)
{
    size_t n = 0;
    for (const char c : s)
        n += (static_cast<unsigned char>(c) & 0xC0) != 0x80 ? 1 : 0;
    return n;
}
} // namespace

TEST_CASE("dictionary words, endings and punctuation", "[npcchat][paradee]")
{
    const ParadeeLexicon lex = Lexicon();
    CHECK(ParadeePhonemes(lex, "Bravo, attack!") == "bɹˈɑvO, ətˈæk!");
    // a plural and a past tense on a known stem
    CHECK(ParadeePhonemes(lex, "tanks") == "tˈæŋks");
    CHECK(ParadeePhonemes(lex, "attacked") == "ətˈækt");
    CHECK(ParadeePhonemes(lex, "moving to the tank.") == "mˈuvɪŋ tu ði tˈæŋk.");
    // typographic punctuation
    CHECK(ParadeePhonemes(lex, "OK \xE2\x80\x94 move") == "ˌOkˈA, mˈuv");
}

TEST_CASE("capitals are spelled, numbers read, letters split from digits", "[npcchat][paradee]")
{
    const ParadeeLexicon lex = Lexicon();
    CHECK(ParadeePhonemes(lex, "HQ") == "ˈAʧ kjˈu");
    CHECK(ParadeePhonemes(lex, "T72") == "tˈi sˈɛvənti tˈu");
    CHECK(ParadeePhonemes(lex, "5") == "fˈIv");
}

TEST_CASE("names no dictionary holds are read by letter rules, stressed, inside the vocabulary", "[npcchat][paradee]")
{
    const ParadeeLexicon lex = Lexicon();
    for (const char* name : {"Figari", "Montignac", "Lipany", "Meaulnes", "Provins", "Chapoi", "Gravette"})
    {
        const std::string p = ParadeePhonemes(lex, name);
        INFO(name << " -> " << p);
        CHECK(p.find("ˈ") != std::string::npos);
        CHECK(ParadeeTokenIds(p).size() == CodePoints(p) + 2);
    }
    CHECK(ParadeePhonemes(lex, "Figari") == "fiˈɡɑɹi");
}

TEST_CASE("token ids pad both ends with 0 and drop what the model cannot say", "[npcchat][paradee]")
{
    const std::vector<int64_t> ids = ParadeeTokenIds("ab~");
    REQUIRE(ids.size() == 4);
    CHECK(ids.front() == 0);
    CHECK(ids.back() == 0);
    CHECK(ids[1] == 43);
    CHECK(ids[2] == 44);
}

// The whole voice through the engine's own path: ONNX Runtime, the model and the dictionaries from assets/voice.
// Hidden: run it from a folder that holds assets/voice (dist, the game folder). PARADEE_OUT=<dir> keeps the WAVs.
TEST_CASE("the installed Paradee voice speaks Conquest's radio lines", "[.paradee-live]")
{
    if (!ParadeeInstalled())
        SKIP("no assets/voice here");
    const char* const lines[] = {
        "Bravo, moving to Figari. Over.",
        "HQ, this is Alpha two. Enemy armor spotted north of Montignac, three T72 tanks.",
        "Roger that, we are falling back to base.",
        "Charlie squad holding position near Lipany. Requesting a helicopter for pick up.",
        "Copy, Delta. Attack Saint Pierre from the east, weapons free.",
    };
    const char* out = std::getenv("PARADEE_OUT");
    int n = 0;
    for (const char* line : lines)
    {
        std::string wav, error;
        const auto t0 = std::chrono::steady_clock::now();
        REQUIRE(ParadeeSpeakToWav(line, "am_puck", 1.0f, wav, error));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const double seconds = static_cast<double>(wav.size() - 44) / 2.0 / 24000.0;
        INFO(line << ": " << seconds << " s in " << ms << " ms");
        CHECK(seconds > 1.0);
        std::printf("paradee: %.2f s of speech in %.0f ms (%.0fx real time): %s\n", seconds, ms, seconds * 1000.0 / ms, line);
        if (out)
        {
            std::ofstream f(std::string(out) + "/engine_puck_" + std::to_string(n) + ".wav", std::ios::binary);
            f.write(wav.data(), static_cast<std::streamsize>(wav.size()));
        }
        ++n;
    }
}
