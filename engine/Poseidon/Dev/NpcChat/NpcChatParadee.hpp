// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// Paradee-8M v1.2 (Sahil Mahendrakar, Apache-2.0, distilled from Kokoro-82M): a local voice, free and offline,
// no key. One 8.5 MB int8 ONNX graph speaks four voices; this uses the two American ones, which read misaki's
// American phonemes (misaki: hexgrad, Apache-2.0). Everything it needs sits in assets/voice/ (staged by
// scripts/Build-Voice.ps1): the model, misaki's US dictionaries and ONNX Runtime, which is loaded at run time.
// Owner, 2026-11-01: "make Puck the default voice for conquest ... Windows voices still selectable".

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace Poseidon::NpcChat
{
/// The voices this build speaks, in the model's order: {"am_puck", "af_heart"}.
std::vector<std::string> ParadeeVoices();
/// The model, the dictionary and the runtime are on disk (files only; nothing is loaded).
bool ParadeeInstalled();
/// `text` as 24 kHz mono 16-bit WAV bytes, in `voice` ("am_puck" when empty), `speed` 1.0 = normal.
/// Worker thread: the first call loads the runtime, the model and the dictionary (about two seconds; see
/// NpcChat::PrepareVoices, which does it ahead).
bool ParadeeSpeakToWav(const std::string& text, const std::string& voice, float speed, std::string& wav,
                       std::string& error);

/// Load the runtime, the model and the dictionary now (worker thread); false with `error` when they cannot be.
bool ParadeeWarmUp(std::string& error);

/// misaki's American dictionary: word -> phonemes (a POS-split entry keeps its DEFAULT).
using ParadeeLexicon = std::unordered_map<std::string, std::string>;
/// Text to misaki phonemes: the dictionary, then English suffixes on a known stem, then letters spelled for a
/// short all-capitals word, then letter-to-sound rules for names. Numbers are read out. Pure.
std::string ParadeePhonemes(const ParadeeLexicon& lexicon, const std::string& text);
/// Phonemes to the model's ids, with the 0 pad at each end; characters outside its vocabulary are dropped.
std::vector<int64_t> ParadeeTokenIds(const std::string& phonemes);
} // namespace Poseidon::NpcChat
