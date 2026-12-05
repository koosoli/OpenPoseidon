// SPDX-License-Identifier: GPL-3.0-or-later
//
//   PoseidonTools grove build --recipe content\grove\recipes\singles.json --grove target\release\grove-gen.exe
//       --species engine\GroveGen\species --barks content\default-packs\forest-trees\source\textures
//       --game "<ARMA Cold War Assault>" --out <dir>\@OP_GroveSingles --work <scratch> [--jobs 6]

#include "GroveCommand.hpp"

#include <Poseidon/Asset/Formats/Procedural/GrovePack.hpp>
#include <Poseidon/Core/GroveCache.hpp>

#include <chrono>
#include <filesystem>
#include <cstdlib>
#include <iostream>
#include <string>

namespace PoseidonTools
{
void GroveCommand::Setup(CLI::App& app)
{
    auto* grove = app.add_subcommand("grove", "Grove tree packs (GROVE-INGAME-GEN)");
    grove->require_subcommand(1);
    struct Args
    {
        Poseidon::Asset::Formats::Procedural::GrovePackInputs in;
        std::string out, work;
        int jobs = 4;
    };
    static Args a;
    auto* build = grove->add_subcommand("build", "Build a Grove pack from its recipe (grove-gen + the stock models)");
    build->add_option("--recipe", a.in.recipe, "content/grove/recipes/<pack>.json")->required()->check(CLI::ExistingFile);
    build->add_option("--grove", a.in.groveGen, "the grove-gen executable")->required()->check(CLI::ExistingFile);
    build->add_option("--species", a.in.species, "the species folder (engine/GroveGen/species)")->required();
    build->add_option("--barks", a.in.barks, "the photo bark folder")->required();
    build->add_option("--game", a.in.gameDir, "the game folder (DTA\\Data3D.pbo, AddOns\\O.pbo)")->required();
    build->add_option("--out", a.out, "the pack folder to write (@OP_...)")->required();
    build->add_option("--work", a.work, "scratch folder (emptied)")->required();
    build->add_option("--jobs", a.jobs, "Grove exports at once (default 4)");
    build->callback(
        []()
        {
            const auto t0 = std::chrono::steady_clock::now();
            Poseidon::Asset::Formats::Procedural::GrovePackProgress progress;
            progress.step = [](int done, int total, const std::string& what)
            { std::cout << "[" << done << "/" << total << "] " << what << std::endl; };
            std::string error;
            if (!Poseidon::Asset::Formats::Procedural::BuildGrovePack(a.in, a.out, a.work, a.jobs, progress, error))
            {
                std::cerr << "grove build: " << error << std::endl;
                std::exit(1);
            }
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            std::cout << "grove build: " << a.out << " in " << static_cast<int>(s) << " s" << std::endl;
            std::exit(0);
        });

    // `grove warm`: fill the game's own Grove cache (the exact folder and key OpenPoseidon.exe computes) without
    // starting the game, so its first start mounts instead of generating. Same code as the game (GroveCache).
    static std::string warmGame, warmCache, warmInputs;
    auto* warm = grove->add_subcommand("warm", "Generate the game's Grove cache for a game folder (as its first start would)");
    warm->add_option("--game", warmGame, "the game folder (with assets\\grove, DTA\\Data3D.pbo)")->required();
    warm->add_option("--cache", warmCache, "cache root (default: the player's %LOCALAPPDATA%\\OpenPoseidon\\grove-cache)");
    warm->add_option("--inputs", warmInputs,
                     "the grove inputs (default: <game>\\assets\\grove; a dist's assets\\grove warms the cache that "
                     "dist's exe uses when it runs against the game folder)");
    warm->callback(
        []()
        {
            // the inputs the game in that folder will hash (not the ones beside this PoseidonTools)
            const std::string inputs = warmInputs.empty()
                                           ? (std::filesystem::path(warmGame) / "assets" / "grove").string()
                                           : warmInputs;
#ifdef _WIN32
            _putenv_s("OP_GROVE_INPUTS", inputs.c_str());
#else
            setenv("OP_GROVE_INPUTS", inputs.c_str(), 1);
#endif
            if (!warmCache.empty())
            {
#ifdef _WIN32
                _putenv_s("OP_GROVE_CACHE", warmCache.c_str());
#else
                setenv("OP_GROVE_CACHE", warmCache.c_str(), 1);
#endif
            }
            if (!Poseidon::GroveCache::GenerationPending(warmGame))
            {
                std::cout << "grove warm: nothing to do (cache complete, inputs missing, or OP_GROVE_GENERATE=0)" << std::endl;
                for (const char* f : {"@OP_GroveTrees", "@OP_GroveSingles"})
                    std::cout << "  " << f << ": " << Poseidon::GroveCache::CompletePackDir(warmGame, f) << std::endl;
                std::exit(0);
            }
            Poseidon::GroveCache::Progress progress;
            progress.step = [](int done, int total, const std::string& what)
            { std::cout << "[" << done << "/" << total << "] " << what << std::endl; };
            Poseidon::GroveCache::GenerateMissing(warmGame, progress);
            int missing = 0;
            for (const char* f : {"@OP_GroveTrees", "@OP_GroveSingles"})
            {
                const std::string dir = Poseidon::GroveCache::CompletePackDir(warmGame, f);
                std::cout << "  " << f << ": " << (dir.empty() ? "NOT generated" : dir) << std::endl;
                missing += dir.empty() ? 1 : 0;
            }
            std::exit(missing ? 1 : 0);
        });
}
} // namespace PoseidonTools
