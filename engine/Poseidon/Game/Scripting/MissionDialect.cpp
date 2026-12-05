#include <Poseidon/Game/Scripting/MissionDialect.hpp>

#include <Evaluator/ScriptDialect.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>
#include <Poseidon/Game/Compat/Arma1Compat.hpp>

#include <cctype>
#include <string>

namespace Poseidon::MissionDialect
{
namespace
{
int g_current = -1;
int g_menu = -1;

int Clamp(int game)
{
    return game < 0 ? 0 : game > 3 ? 3 : game;
}
} // namespace

int ProgramGame()
{
    return Arma1Compat::Generation();
}

int GameForMissionDirectory(const char* missionDirectory)
{
    // Strand 2 (MENU-SWITCH-PATHS) gives every mounted archive its game; until then an Arma
    // mission belongs to the one Arma game mounted.
    if (Arma1Compat::IsArma1MissionDirectory(missionDirectory))
        return ProgramGame();
    return ScriptDialect::Cwa;
}

int Current()
{
    return g_current >= 0 ? g_current : ProgramGame();
}

void Apply(int game, const char* why)
{
    game = Clamp(game);
    const bool changed = game != Current();
    g_current = game;
    if (!ScriptDialect::PerScript())
        return;
    ScriptDialect::For(game).Apply();
    if (changed)
        LOG_INFO(Script, "script dialect: {} ({})", Name(game), why ? why : "");
}

void OnMissionSelected(const char* missionDirectory, const char* descriptionDialect)
{
    const int fromDescription = descriptionDialect ? ParseName(descriptionDialect) : -1;
    if (fromDescription >= 0)
        Apply(fromDescription, "description.ext opScriptDialect");
    else
        Apply(GameForMissionDirectory(missionDirectory), "mission folder");
}

void OnMainMenu(int menuGame)
{
    g_menu = Clamp(menuGame);
    Apply(menuGame, "main menu");
}

int MenuGame()
{
    return g_menu >= 0 ? g_menu : ProgramGame();
}

int EditorGame(const char* savedDialect)
{
    const int saved = savedDialect ? ParseName(savedDialect) : -1;
    return saved >= 0 ? saved : Current();
}

const char* DisplayName(int game)
{
    switch (Clamp(game))
    {
    case 1:
        return "Arma 1";
    case 2:
        return "Arma 2";
    case 3:
        return "Arma 3";
    default:
        return "Cold War Assault";
    }
}

int ParseName(const char* name)
{
    if (!name)
        return -1;
    std::string s;
    for (const char* p = name; *p; p++)
        if (!std::isspace(static_cast<unsigned char>(*p)))
            s.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(*p))));
    if (s == "cwa" || s == "ofp" || s == "0" || s == "coldwarassault")
        return 0;
    if (s == "arma1" || s == "a1" || s == "1" || s == "armedassault")
        return 1;
    if (s == "arma2" || s == "a2" || s == "2")
        return 2;
    if (s == "arma3" || s == "a3" || s == "3")
        return 3;
    return -1;
}

const char* Name(int game)
{
    switch (Clamp(game))
    {
    case 1:
        return "arma1";
    case 2:
        return "arma2";
    case 3:
        return "arma3";
    default:
        return "cwa";
    }
}
} // namespace Poseidon::MissionDialect
