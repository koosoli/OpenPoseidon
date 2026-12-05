// Mission editor style: Classic (stock) or Extended (VBS1 Remastered). See EditorStyle.hpp.
#include <Poseidon/UI/Editor/EditorStyle.hpp>

#include <cstdlib>

namespace Poseidon::EditorStyle
{
namespace
{
int s_setting = kExtended; // game.cfg / the options page
int s_session = kExtended; // what the open (or last) editor runs with
bool s_sessionStarted = false;

int Clamp(int style)
{
    return style == kExtended ? kExtended : kClassic;
}

bool EqualsNoCase(const char* a, const char* b)
{
    for (; *a && *b; ++a, ++b)
    {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = char(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = char(cb - 'A' + 'a');
        if (ca != cb)
            return false;
    }
    return *a == *b;
}

const char* EnvOverride()
{
    static const char* s_env = std::getenv("POSEIDON_EDITOR");
    return s_env;
}
} // namespace

int Resolve(const char* env, int setting)
{
    if (env && *env)
        return EqualsNoCase(env, "classic") ? kClassic : kExtended;
    return Clamp(setting);
}

int Setting()
{
    return s_setting;
}

void SetSetting(int style)
{
    s_setting = Clamp(style);
    // before the first editor of the run the setting is what is in force
    if (!s_sessionStarted)
        s_session = s_setting;
}

void BeginEditorSession()
{
    s_session = s_setting;
    s_sessionStarted = true;
}

int Current()
{
    return Resolve(EnvOverride(), s_session);
}
} // namespace Poseidon::EditorStyle
