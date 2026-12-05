// DOF-GAMEPLAY: per-situation depth-of-field presets. See GameplayDof.hpp for the rule they keep.

#include <Poseidon/World/Scene/Camera/GameplayDof.hpp>

#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/Foundation/Framework/Log.hpp>

#include <algorithm>
#include <cstdlib>

namespace Poseidon
{
namespace
{
int s_mode = 2; // Cinematic, the GraphicsConfig default (applied from the config at boot)
GameplayDofSituation s_last = GameplayDofSituation::None;

int EnvInt(const char* name, int fallback)
{
    const char* v = std::getenv(name);
    return (v && v[0]) ? std::atoi(v) : fallback;
}

// Numbers are pixels at 1080p (the renderer scales to the real height) and px*m per dioptre.
// Worked example, subtle on foot, focus at 100 m: the rifle at 0.6 m -> 6 px (the ceiling),
// grass at 2 m -> 3.5 px, a bush at 6 m -> 0.9 px, everything past ~15 m -> 0. Looking at a wall
// 3 m away: the horizon behind it -> 1.1 px.
Engine::GameplayDepthOfField Preset(GameplayDofSituation s, bool cinematic)
{
    Engine::GameplayDepthOfField g;
    g.active = true;
    g.situation = static_cast<int>(s);
    switch (s)
    {
        case GameplayDofSituation::OnFoot:
        case GameplayDofSituation::FreeCamera:
            g.minFocus = 1.2f;
            g.nearK = cinematic ? 14.0f : 8.0f;
            g.nearMax = cinematic ? 10.0f : 6.0f;
            g.farK = cinematic ? 8.0f : 4.0f;
            g.farMax = cinematic ? 3.0f : 1.5f;
            break;
        case GameplayDofSituation::Aim:
            // The target is what the player is looking at: nothing behind the focus blurs at all.
            // The sight post / receiver soften a little, as an eye focused downrange sees them.
            g.minFocus = 1.5f;
            g.nearK = cinematic ? 8.0f : 5.0f;
            g.nearMax = cinematic ? 5.0f : 3.0f;
            g.farK = 0.0f;
            g.farMax = 0.0f;
            g.rateIn = 14.0f;
            g.rateOut = 10.0f;
            break;
        case GameplayDofSituation::Vehicle:
            // The cockpit frame is near; the road and anything on it is not, and must not blur.
            g.minFocus = 2.5f;
            g.nearK = cinematic ? 8.0f : 5.0f;
            g.nearMax = cinematic ? 6.0f : 4.0f;
            g.farK = 0.0f;
            g.farMax = 0.0f;
            break;
        case GameplayDofSituation::ThirdPerson:
            // Focus on the subject, wide band: 0.1 D around 8 m is 4.4 .. 40 m fully sharp,
            // and the far side is capped low as well.
            g.autofocus = false;
            g.sharpDiopters = 0.1f;
            g.nearK = cinematic ? 10.0f : 6.0f;
            g.nearMax = cinematic ? 8.0f : 5.0f;
            g.farK = cinematic ? 4.0f : 2.0f;
            g.farMax = cinematic ? 2.0f : 1.0f;
            break;
        case GameplayDofSituation::Menu:
            // Behind a map or a dialog the world is backdrop: focus right in front of the camera.
            g.autofocus = false;
            g.focusDistance = 0.3f;
            g.sharpDiopters = 0.0f;
            g.nearK = 0.0f;
            g.nearMax = 0.0f;
            g.farK = 4.0f;
            g.farMax = cinematic ? 12.0f : 8.0f;
            g.samples = 16;
            break;
        case GameplayDofSituation::Cutscene:
            g.minFocus = 0.5f;
            g.sharpDiopters = 0.02f;
            g.nearK = cinematic ? 24.0f : 16.0f;
            g.nearMax = cinematic ? 16.0f : 12.0f;
            g.farK = cinematic ? 16.0f : 10.0f;
            g.farMax = cinematic ? 10.0f : 6.0f;
            g.rateIn = 4.0f;
            g.rateOut = 3.0f;
            g.samples = 24;
            break;
        case GameplayDofSituation::Optics:
        case GameplayDofSituation::None:
        default:
            g.active = false;
            break;
    }
    if (cinematic && g.samples < 24)
        g.samples = 24;
    return g;
}

GameplayDofSituation Classify(const GameplayDofInputs& in)
{
    if (in.menu)
        return GameplayDofSituation::Menu;
    if (in.cameraEffect)
        return in.manualCamera ? GameplayDofSituation::FreeCamera : GameplayDofSituation::Cutscene;
    // Magnified ~3x or more (a scope is 0.07-0.15, binoculars less; rifle iron sights stay around
    // 0.35-0.5): the player is looking for detail and gets no depth of field at all.
    const bool zoomed = in.fov < 0.25f;
    switch (in.camType)
    {
        case CamGunner:
            // An iron-sight overlay (OFP's M16 optics model) is not magnified: that is aiming, and
            // the preset keeps everything behind the focus sharp anyway. Magnified = an optic.
            if (zoomed)
                return GameplayDofSituation::Optics;
            return in.onFoot ? GameplayDofSituation::Aim : GameplayDofSituation::Vehicle;
        case CamExternal:
        case CamGroup:
            return GameplayDofSituation::ThirdPerson;
        default:
            if (zoomed)
                return GameplayDofSituation::Optics; // the hold-to-zoom of the internal view
            return in.onFoot ? GameplayDofSituation::OnFoot : GameplayDofSituation::Vehicle;
    }
}
} // namespace

void SetGameplayDofMode(int mode)
{
    s_mode = std::clamp(mode, 0, 2);
}

int GetGameplayDofMode()
{
    static const int forced = EnvInt("POSEIDON_DOF_GAMEPLAY", -1);
    return forced >= 0 ? std::clamp(forced, 0, 2) : s_mode;
}

GameplayDofSituation LastGameplayDofSituation()
{
    return s_last;
}

const char* GameplayDofSituationName(GameplayDofSituation s)
{
    switch (s)
    {
        case GameplayDofSituation::OnFoot: return "on foot";
        case GameplayDofSituation::Aim: return "aiming (sights)";
        case GameplayDofSituation::Optics: return "optics (off)";
        case GameplayDofSituation::Vehicle: return "vehicle";
        case GameplayDofSituation::ThirdPerson: return "third person";
        case GameplayDofSituation::Menu: return "map / menu";
        case GameplayDofSituation::Cutscene: return "cutscene";
        case GameplayDofSituation::FreeCamera: return "free camera";
        default: return "none";
    }
}

void UpdateGameplayDepthOfField(const GameplayDofInputs& in)
{
    if (!GEngine || !GEngine->SupportsDepthOfField())
        return;
    const int mode = GetGameplayDofMode();
    GameplayDofSituation s = GameplayDofSituation::None;
    if (mode > 0)
    {
        static const int forced = EnvInt("POSEIDON_DOF_SITUATION", 0);
        s = forced > 0 ? static_cast<GameplayDofSituation>(forced) : Classify(in);
    }
    Engine::GameplayDepthOfField g = Preset(s, mode == 2);
    g.focusU = in.focusU;
    g.focusV = in.focusV;
    if (s == GameplayDofSituation::ThirdPerson && in.subjectDepth > 0.3f)
        g.focusDistance = in.subjectDepth;
    else if (s == GameplayDofSituation::ThirdPerson)
        g.focusDistance = 6.0f;
    // A change of situation that changes what the focus MEANS (fixed <-> autofocus, a cut into or
    // out of a cutscene) snaps; on foot <-> sights keeps the pull, which is the point of it.
    const bool cut = (s == GameplayDofSituation::Cutscene) != (s_last == GameplayDofSituation::Cutscene) ||
                     (s == GameplayDofSituation::Menu) != (s_last == GameplayDofSituation::Menu);
    g.snap = cut && g.active;
    if (s != s_last)
        LOG_INFO(Graphics, "Depth of field (gameplay): situation {} (camType {}, fov {:.3f}, sights {}, optic {})",
                 GameplayDofSituationName(s), in.camType, in.fov, in.throughSights ? 1 : 0, in.opticsModel ? 1 : 0);
    s_last = s;
    GEngine->SetGameplayDepthOfField(g);
}
} // namespace Poseidon
