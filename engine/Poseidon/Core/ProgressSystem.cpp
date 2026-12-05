#include <Poseidon/Game/Scripting/Scripts.hpp>
#include <cmath>
#include <Poseidon/Foundation/Common/FltOpts.hpp>
#include <Poseidon/Foundation/Framework/AppFrame.hpp>
#include <Poseidon/Foundation/Framework/DebugLog.hpp>
#include <Poseidon/Foundation/Framework/GlobalAlive.hpp>
#include <Poseidon/Foundation/Time/Time.hpp>
#undef DrawText // Windows macro conflict with Engine::DrawText
#include <Poseidon/Core/ProgressSystem.hpp>
#include <Poseidon/Graphics/Core/Engine.hpp>
#include <Poseidon/Core/Global.hpp>
#include <Poseidon/Network/NetworkConfig.hpp>
#include <Poseidon/Dev/Debug/DebugTrap.hpp>
#include <Poseidon/UI/OptionsUI.hpp>
#include <Poseidon/IO/ParamFileExt.hpp>
#include <Poseidon/World/World.hpp>
#include <Poseidon/Graphics/Textures/TexturePreload.hpp>
#include <Poseidon/Foundation/Strings/Mbcs.hpp>
#include <cstdlib>

using namespace Poseidon::Dev;

// Forward declarations

using namespace Poseidon;
namespace Poseidon
{
extern World* GWorld;
}
using Poseidon::GWorld;

namespace Poseidon
{
Ref<Script> ProgressScript;

bool ShouldArmStartupSplash(bool firstBoot, bool noSplash, bool landEditor, bool dedicatedServer, bool clientConnected)
{
    return firstBoot && !noSplash && !landEditor && !dedicatedServer && !clientConnected;
}
} // namespace Poseidon

#include <Poseidon/Core/Game/GameLoop.hpp>

// GlobalAlive callback implementation for progress refresh during loading.
// Public inheritance so InitProgressSystemDefaults below can pass the
// instance pointer up to the GlobalAliveInterface::Set() registration.
// Trivial constructor; registration via InitProgressSystemDefaults().
static class GlobalAliveImplementation : public Poseidon::Foundation::GlobalAliveInterface
{
  public:
    void Alive() override;
} GGlobalAliveImplementation;

// Explicit registration — call from program startup (typically via
// Poseidon::InitDefaults()).  Mirrors the constructor side effect
// above so the registration survives any future static-init-order
// change; Phase 4 will retire the constructor variant.
void InitProgressSystemDefaults()
{
    Poseidon::Foundation::GlobalAliveInterface::Set(&GGlobalAliveImplementation);
}

void GlobalAliveImplementation::Alive()
{
    if (IsDedicatedServer())
    {
        return;
    }
    GetGProgress().Refresh();
}

const PackedColor ProgressBackground(0);

namespace
{
// Splash pacing, and a measured negative result about it.
//
// Refresh() renders a whole frame, so what a refresh point in the loader costs is
// what a frame costs, and the floor below is what stops the loader's call rate from
// deciding how many there are: Everon's object loop calls Refresh() 56,742 times in
// one load and only ~45 of those become frames.
//
// The floor is 16 ms while a script is live so the startup animation runs near frame
// rate.  That looks like a trap, because a splash frame is not free -- measured on
// stock Everon at 1280x720, ~3 ms warm, ~6 ms with the file cache evicted, ~17 ms on
// the genuinely first load after a boot.  Once a frame costs as much as the floor,
// the floor has already elapsed by the time the frame returns, so every refresh point
// renders and the splash runs at 100% duty.
//
// It was measured, and throttling it does not buy the load back.  Pacing the gap at
// 3x the last frame's cost cut the world-load phase from ~45 frames to ~22, and the
// time spent drawing them did not move (three paired cold runs: 47 frames/266 ms ->
// 14 frames/283 ms, 49/402 -> 17/241, 42/184 -> 35/167).  A splash frame during
// loading is mostly draining GPU work the loader has just queued; drawing fewer of
// them makes each one drain more.  What it does reliably change is the animation,
// down to ~16 fps on the phase where the load is heaviest.
//
// So the throttle stays as it was, and the lever is left here, off, for whoever
// measures the one regime this could not: the very first world load after a boot,
// where frames cost 17 ms and the splash took 1078 ms of a 1624 ms phase (n=1, no
// control).  The "Progress splash:" line logged by Finish() is how to tell.
//
//   POSEIDON_SPLASH_MIN_MS       floor between splash frames, ms (default 16)
//   POSEIDON_SPLASH_COST_FACTOR  also require gap >= factor * last frame cost
//                                (default 0 = off, the behaviour measured above)
struct SplashTuning
{
    int minMs = 16;
    int costFactor = 0;
};

int EnvInt(const char* name, int fallback)
{
    const char* v = std::getenv(name);
    if (v == nullptr || v[0] == '\0')
    {
        return fallback;
    }
    char* end = nullptr;
    const long parsed = std::strtol(v, &end, 10);
    if (end == v)
    {
        return fallback;
    }
    return static_cast<int>(parsed);
}

const SplashTuning& Tuning()
{
    static const SplashTuning tuning = [] {
        SplashTuning t;
        t.minMs = EnvInt("POSEIDON_SPLASH_MIN_MS", t.minMs);
        if (t.minMs < 1)
        {
            t.minMs = 1;
        }
        t.costFactor = EnvInt("POSEIDON_SPLASH_COST_FACTOR", t.costFactor);
        if (t.costFactor < 0)
        {
            t.costFactor = 0;
        }
        return t;
    }();
    return tuning;
}
} // namespace

ProgressSystem::ProgressSystem()
{
    Reset();
}

ProgressSystem::~ProgressSystem() = default;

void ProgressSystem::Reset()
{
    _progressTot = 0;
    _progressCur = 0;
    _progressDrawn = 0;

    _clear = true;
}

void ProgressSystem::Add(float ammount)
{
    // calculate total estimation
    _progressTot += ammount;
}

void ProgressSystem::Advance(float ammount)
{
    // really advance - change display
    _progressCur += ammount;
}
void ProgressSystem::SetPassed(float value)
{
    // really advance - change display
    _progressCur = value;
}
void ProgressSystem::SetRest(float value)
{
    // really advance - change display
    _progressCur = _progressTot - value;
}

bool ProgressSystem::Active() const
{
    return GEngine->TextBank() && (_progressTitle.GetLength() > 0 || _progressDisplay);
}

void ProgressSystem::Draw()
{
    // Skip rendering for dedicated server (dummy engine doesn't support drawing)
    if (IsDedicatedServer())
    {
        return;
    }

    if (!GEngine->IsAbleToDraw())
    {
        return;
    }

    static DWORD lastTime;
    DWORD time = Poseidon::Foundation::GlobalTickCount();
    int deltaMs = time - lastTime;
    lastTime = time;

    if (deltaMs > 300)
    {
        deltaMs = 300;
    }
    float deltaT = deltaMs * 0.001f;

    if (ProgressScript)
    {
        /*
        if (_progressTot>0)
        {
            float factor=_progressCur/_progressTot;
            GlobalShowMessage(100,"factor %.3f",factor);
        }
        */

        if (ProgressScript->Simulate(deltaT))
        {
            ProgressScript.Free();
        }

        // draw title and cut effects (if any)
        TitleEffect* tit = GWorld ? GWorld->GetTitleEffect() : nullptr;
        if (tit)
        {
            tit->Simulate(deltaT);
            tit->Draw();
            if (tit->IsTerminated())
            {
                GWorld->SetTitleEffect(nullptr);
            }
        }
        TitleEffect* cut = GWorld->GetCutEffect();
        if (cut)
        {
            cut->Simulate(deltaT);
            cut->Draw();
            if (cut->IsTerminated())
            {
                GWorld->SetCutEffect(nullptr);
            }
        }

        if (GEngine->TextBank() && _progressTot > 0)
        {
            float factor = _progressCur / _progressTot;
            _progressDrawn = factor;
        }

        GDebugger.NextAliveExpected(15 * 60 * 1000); // no alive expected
    }
    else
    {
        // draw activity indicator

        if (_progressTitle.GetLength() > 0 && GEngine->TextBank())
        {
            DWORD time = Poseidon::Foundation::GlobalTickCount() - _progressRefreshBase;
            float factor = fastFmod(time * (1.0f / 3000), 2);
            if (factor > 0.001)
            {
                Draw2DPars pars;
                Texture* texture = GScene->Preloaded(TextureWhite);
                pars.mip = GEngine->TextBank()->UseMipmap(texture, 0, 0);
                pars.SetU(0, 1);
                pars.SetV(0, 1);
                pars.spec = NoZBuf | IsAlpha | IsAlphaFog | NoClamp;
                float h = GEngine->Height2D() * 0.01;
                float w = GEngine->Width2D() * 0.3;
                float ww = w * 0.05;
                float x = GEngine->Width2D() * 0.5 - w * 0.5;
                float y = GEngine->Height2D() * 0.60 - h * 0.5;

                if (factor > 1)
                {
                    factor = 2 - factor;
                }
                static PackedColor color(Color(0.1, 0.1, 0.05));
                Rect2DPixel rectA(x + (w - ww) * factor, y, ww, h);
                pars.SetColor(color);
                GEngine->Draw2D(pars, rectA);
            }

            GDebugger.NextAliveExpected(15 * 60 * 1000); // no alive expected
            PoseidonAssert(_progressFont);
            float textW = GEngine->GetTextWidth(_progressFontSize, _progressFont, _progressTitle);
            GEngine->DrawText(Point2DFloat(0.5 - textW * 0.5, 0.5), _progressFontSize, _progressFont,
                              PackedColor((unsigned)-1), _progressTitle);
            Draw2DPars pars;
            if (GEngine->TextBank() && _progressTot > 0)
            {
                Texture* texture = GScene->Preloaded(TextureWhite);
                pars.mip = GEngine->TextBank()->UseMipmap(texture, 0, 0);
                pars.SetU(0, 1);
                pars.SetV(0, 1);
                pars.spec = NoZBuf | IsAlpha | IsAlphaFog | NoClamp;

                float factor = _progressCur / _progressTot;
                float h = GEngine->Height2D() * 0.01;
                float w = GEngine->Width2D() * 0.3;
                float x = GEngine->Width2D() * 0.5 - w * 0.5;
                float y = GEngine->Height2D() * 0.57 - h * 0.5;

                _progressDrawn = factor;

                Rect2DPixel rect(x, y, w, h);
                static PackedColor white(Color(1, 1, 1));
                static PackedColor gray(Color(0.1, 0.1, 0.1));
                pars.SetColor(gray);
                GEngine->Draw2D(pars, rect);

                Rect2DPixel rectA(x, y, w * factor, h);
                pars.SetColor(white);
                GEngine->Draw2D(pars, rectA);
            }
        }

        if (_progressDisplay)
        {
            _progressDisplay->DrawHUD(nullptr, 1);
        }
    }
}

void ProgressSystem::Frame()
{
    const DWORD frameStart = Poseidon::Foundation::GlobalTickCount();
    // no progress drawing on dedicated server
    if (GEngine->InitDrawDone())
    {
        // The splash is all 2D (text, the loading display, title/cut effects): draw it after the
        // scene->UI seam, display-referred. Without the marker the HDR renderer resolves at the end
        // of the frame and its post chain -- depth of field included, with whatever settings the
        // last world frame left -- runs over the text (the blurred "Get ready", DOF-GAMEPLAY).
        GEngine->ResolveSceneToDisplay();
        Draw();
        GEngine->FinishDraw();
        GEngine->NextFrame();
    }
    if (GEngine->IsAbleToDraw())
    {
        // The splash draws no world: hide the renderer's GPU-resident world objects, whose suppress latch would
        // otherwise still hold the last world frame's value while a world unloads, switches or exits (the
        // black-ground / floating-objects flash). World::Simulate re-latches it on the next world frame.
        GEngine->SuppressWorldObjects(true);
        GEngine->InitDraw(_clear, ProgressBackground);
    }
    Poseidon::ProcessMessagesNoWait();
    // NextFrame() presents, and a present is paced by the swap chain -- so this
    // is wall time the loader spent on the splash rather than on loading.
    _lastFrameCostMs = Poseidon::Foundation::GlobalTickCount() - frameStart;
    _frameMsTotal += _lastFrameCostMs;
    _frameCount++;
}

void ProgressSystem::Refresh()
{
    if (IsDedicatedServer())
    {
        return;
    }
    if (!GEngine->TextBank())
    {
        return;
    }
    if (_progressTitle.GetLength() <= 0 && !ProgressScript)
    {
        return;
    }
    // some progress information is diplayed
    _refreshCount++;

    // Do not update too often for static text progress, but let active
    // progress scripts (startup/title fades) refresh near frame-rate so
    // their transitions don't collapse to the old 10 Hz throttle.
    DWORD cTime = Poseidon::Foundation::GlobalTickCount();
    int minTime = ProgressScript ? Tuning().minMs : 100;
    if (ProgressScript && Tuning().costFactor > 0)
    {
        // Off by default -- see the note above for what this measured.
        const int costGate = static_cast<int>(_lastFrameCostMs) * Tuning().costFactor;
        if (costGate > minTime)
        {
            minTime = costGate;
        }
    }
    float changeRel = fabs(_progressDrawn * _progressTot - _progressCur);
    if (!ProgressScript && changeRel > 0.01 * _progressTot)
    {
        minTime = 20;
        if (changeRel > 0.10 * _progressTot)
        {
            minTime = 10;
        }
    }
    if (cTime - _lastProgressRefresh < static_cast<DWORD>(minTime))
    {
        return; // minTime is always positive
    }
    _lastProgressRefresh = cTime;
    Frame();
}

// execute in pairs - no nesting allowed
void ProgressSystem::Start(RString title, RString format)
{
    Start(title, format, nullptr, -1);
}

void ProgressSystem::Start(RString title, RString format, Ref<Font> font, float size)
{
    if (IsDedicatedServer())
    {
        return;
    }
    GDebugger.NextAliveExpected(15 * 60 * 1000); // no alive expected
    // While a splash is up the world is not drawn (World::IsDisplayEnabled): one left open is a
    // black screen with the game running behind it. Which one opened is logged, and when it ended.
    LOG_INFO(Core, "Progress splash opened: \"{}\"", (const char*)title);
    _progressTitle = title;
    _progressFormat = format;
    _progressCur = 0;
    _progressStartTime = Glob.uiTime;
    if (font)
    {
        _progressFont = font;
    }
    else
    {
        const ParamEntry& fontPars = Pars >> "CfgInGameUI" >> "ProgressFont";
        _progressFont = GEngine->LoadFont(GetFontID(fontPars >> "font"));
    }
    if (size < 0)
    {
        _progressFontSize = 0.75 * 0.05;
    }
    else
    {
        _progressFontSize = size * _progressFont->Height();
    }

    // fill both back and front buffer with new content
    ResetFrameAccounting();
    Frame();
    Frame();
    Frame();
    _progressRefreshBase = Poseidon::Foundation::GlobalTickCount();
}

void ProgressSystem::Start(AbstractOptionsUI* display)
{
    if (IsDedicatedServer())
    {
        return;
    }
    GDebugger.NextAliveExpected(15 * 60 * 1000); // no alive expected
    LOG_INFO(Core, "Progress splash opened: a loading display");
    _progressDisplay = display;
    _progressCur = 0;
    _progressStartTime = Glob.uiTime;
    _progressTitle = nullptr;
    _progressFormat = nullptr;
    // fill both back and front buffer with new content
    ResetFrameAccounting();
    Frame();
    Frame();
    Frame();
}

void ProgressSystem::ResetFrameAccounting()
{
    _windowStartTick = Poseidon::Foundation::GlobalTickCount();
    _frameMsTotal = 0;
    _lastFrameCostMs = 0;
    _frameCount = 0;
    _refreshCount = 0;
}

void ProgressSystem::Finish()
{
    if (_frameCount > 0)
    {
        const DWORD windowMs = Poseidon::Foundation::GlobalTickCount() - _windowStartTick;
        LOG_INFO(Core, "Progress splash: {} frames / {} ms drawn out of {} ms window ({} refresh calls)", _frameCount,
                 _frameMsTotal, windowMs, _refreshCount);
    }
    _progressTitle = nullptr;
    _progressFormat = nullptr;
    _progressDisplay = nullptr;

    _clear = true;
}

// Global ProgressSystem pointer - uses dependency injection pattern
// Application sets this during initialization, tests can override
static Poseidon::ProgressSystem* g_progressSystemPtr = nullptr;

namespace Poseidon
{

ProgressSystem& GetGProgress()
{
    // In production, Application must call SetGProgress() during init
    // In tests, use ProgressSystemTestGuard to inject custom instances
    if (!g_progressSystemPtr)
    {
        static bool warned = false;
        if (!warned)
        {
            // This should never happen in production (Application initializes)
            // Only possible during early startup or misconfigured tests
            warned = true;
        }
        // Fallback: create static instance (for early startup edge cases)
        static ProgressSystem fallbackInstance;
        return fallbackInstance;
    }
    return *g_progressSystemPtr;
}

void SetGProgress(ProgressSystem* instance)
{
    g_progressSystemPtr = instance;
}

// RAII guard for test isolation
ProgressSystemTestGuard::ProgressSystemTestGuard(ProgressSystem* testInstance) : m_previousInstance(g_progressSystemPtr)
{
    SetGProgress(testInstance);
}

ProgressSystemTestGuard::~ProgressSystemTestGuard()
{
    SetGProgress(m_previousInstance);
}

} // namespace Poseidon
