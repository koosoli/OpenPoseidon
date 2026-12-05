// TUNNEL-HAZE-OPTION / TUNNEL-GRADE (licht-aa plan 18.11., phase 2): setTunnelHaze, tunnelHaze and setTunnelGrade run
// through the script engine the way a mission calls them, against a dummy engine that records which renderer tunables
// they set. The haze strength is a process-wide slot; ctest runs every test case in a process of its own.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <Evaluator/express.hpp>
#include <Poseidon/Foundation/Modules/Modules.hpp>
#include <Poseidon/Graphics/Dummy/EngineDummy.hpp>

#include <cmath>
#include <map>
#include <string>

using Catch::Approx;
using Poseidon::Engine;
using Poseidon::EngineDummy;
using Poseidon::GEngine;

namespace
{
class RecordingEngine : public EngineDummy
{
  public:
    std::map<std::string, float> tunables;
    std::string lut;
    int lutCalls = 0;
    bool lutLoads = true;

    bool SetRenderTunable(const char* name, float value) override
    {
        tunables[name] = value;
        return true;
    }
    bool SetTunnelGradeLut(const char* path) override
    {
        ++lutCalls;
        lut = path;
        return lutLoads || lut.empty();
    }
};

struct GEngineGuard
{
    Engine* prev;
    explicit GEngineGuard(Engine* tmp) : prev(GEngine) { GEngine = tmp; }
    ~GEngineGuard() { GEngine = prev; }
};

void Commands()
{
    GGameState.Reset();
    Poseidon::Foundation::InitModules();
}

GameValue Run(const std::string& code)
{
    const GameValue v = GGameState.EvaluateMultiple(code.c_str());
    INFO(code << " -> " << (const char*)GGameState.GetLastErrorText());
    REQUIRE(GGameState.GetLastError() == EvalOK);
    return v;
}

float Number(const std::string& code)
{
    const GameValue v = Run(code);
    INFO(code);
    REQUIRE(v.GetType() == GameScalar);
    return static_cast<float>(v);
}
} // namespace

TEST_CASE("setTunnelHaze sets, rounds and clamps the underground haze", "[game][tunnel][script]")
{
    Commands();
    RecordingEngine engine;
    GEngineGuard guard(&engine);

    Run("setTunnelHaze 0.2");
    CHECK(Number("tunnelHaze") == Approx(0.2f));
    CHECK(engine.tunables["WGR_TUNNEL_HAZE_STRENGTH"] == Approx(0.2f));
    CHECK(engine.tunables["WGR_TUNNEL_HAZE"] == Approx(1.0f));

    // the radio actions of the test mission step by 0.1 from the current value: no drift
    Run("setTunnelHaze (tunnelHaze + 0.1); setTunnelHaze (tunnelHaze + 0.1)");
    CHECK(Number("tunnelHaze") == Approx(0.4f).margin(1e-6));

    Run("setTunnelHaze 0");
    CHECK(Number("tunnelHaze") == 0.0f);
    CHECK(engine.tunables["WGR_TUNNEL_HAZE"] == 0.0f);

    Run("setTunnelHaze (-1)");
    CHECK(Number("tunnelHaze") == 0.0f);

    Run("setTunnelHaze 7");
    CHECK(Number("tunnelHaze") == Approx(Engine::kTunnelHazeMax));
}

TEST_CASE("setTunnelGrade with the Fab tunnel's values switches the grade on", "[game][tunnel][script]")
{
    Commands();
    RecordingEngine engine;
    GEngineGuard guard(&engine);

    Run(R"(setTunnelGrade ["ue-export\textures\T_LUT_Grading.tga", 0.96, -2.5, [0.59, 1, 1, 1], 0.53])");
    CHECK(engine.lut == "ue-export\\textures\\T_LUT_Grading.tga");
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 1.0f);
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_LUT"] == Approx(0.96f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_BIAS"] == Approx(-2.5f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_R"] == Approx(0.59f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_G"] == Approx(1.0f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_B"] == Approx(1.0f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_VIGNETTE"] == Approx(0.53f));

    // [] switches it off again and unloads the LUT
    Run("setTunnelGrade []");
    CHECK(engine.lut.empty());
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 0.0f);
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_BIAS"] == 0.0f);
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_VIGNETTE"] == 0.0f);
}

TEST_CASE("setTunnelGrade saturation forms", "[game][tunnel][script]")
{
    Commands();
    RecordingEngine engine;
    GEngineGuard guard(&engine);

    // one number for all channels
    Run(R"(setTunnelGrade ["", 1, 0, 0.5])");
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_R"] == Approx(0.5f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_B"] == Approx(0.5f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 1.0f);

    // Unreal's [r, g, b, a]: a multiplies r, g, b
    Run(R"(setTunnelGrade ["", 1, 0, [1, 0.8, 1, 0.5]])");
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_R"] == Approx(0.5f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_G"] == Approx(0.4f));
    CHECK(engine.tunables["WGR_TUNNEL_GRADE_SAT_B"] == Approx(0.5f));

    // all neutral without a LUT is off
    Run(R"(setTunnelGrade ["", 1, 0, [1, 1, 1]])");
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 0.0f);
}

TEST_CASE("setTunnelGrade with a LUT that does not load keeps only the other values", "[game][tunnel][script]")
{
    Commands();
    RecordingEngine engine;
    engine.lutLoads = false;
    GEngineGuard guard(&engine);

    Run(R"(setTunnelGrade ["missing.tga", 1])");
    CHECK(engine.lutCalls == 1);
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 0.0f); // nothing left that changes the picture

    Run(R"(setTunnelGrade ["missing.tga", 1, -1])");
    CHECK(engine.tunables["WGR_TUNNEL_GRADE"] == 1.0f); // the bias still applies
}

TEST_CASE("ResetTunnelLook ends what a mission set and leaves an untouched look alone", "[game][tunnel][script]")
{
    Commands();
    RecordingEngine engine;
    GEngineGuard guard(&engine);

    // nothing set by a script: the reset must not touch the renderer (a start file's look stays). The first reset
    // clears what earlier test cases left in the process-wide slots when Catch runs them in one process.
    engine.ResetTunnelLook();
    engine.tunables.clear();
    engine.lutCalls = 0;
    engine.ResetTunnelLook();
    CHECK(engine.tunables.empty());
    CHECK(engine.lutCalls == 0);

    Run("setTunnelHaze 0.5");
    Run(R"(setTunnelGrade ["lut.tga", 0.96, -2.5, 0.59, 0.53])");
    engine.ResetTunnelLook(); // World::CleanUp on mission change
    CHECK(std::isnan(engine.tunables["WGR_TUNNEL_HAZE_STRENGTH"]));
    CHECK(std::isnan(engine.tunables["WGR_TUNNEL_HAZE"]));
    CHECK(std::isnan(engine.tunables["WGR_TUNNEL_GRADE"]));
    CHECK(std::isnan(engine.tunables["WGR_TUNNEL_GRADE_BIAS"]));
    CHECK(engine.lut.empty()); // no WGR_TUNNEL_GRADE_LUT_FILE in the test environment
    CHECK(Number("tunnelHaze") == Approx(engine.GetTunnelHazeStrength()));

    // a second reset has nothing left to do
    engine.tunables.clear();
    const int calls = engine.lutCalls;
    engine.ResetTunnelLook();
    CHECK(engine.tunables.empty());
    CHECK(engine.lutCalls == calls);
}
