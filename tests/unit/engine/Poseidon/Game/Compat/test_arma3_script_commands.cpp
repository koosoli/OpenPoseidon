// Arma 3 script commands that were stubs (docs/verification/arma3-stub-bewertung.md): the ones that need no world are
// run here through the script engine, the way a mission calls them. Registering the Arma 3 table changes GGameState
// for the rest of the process; ctest runs every test case in a process of its own.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <Evaluator/express.hpp>
#include <Poseidon/Foundation/Modules/Modules.hpp>
#include <Poseidon/Foundation/Strings/RString.hpp>
#include <Poseidon/World/Weather/WindModel.hpp>

#include <string>

void Arma3RegisterScriptCommands();                    // GameStateExtA3.cpp
std::string Arma3DiaryRecordText(const char* handle); // GameStateExtA2.cpp

using Catch::Approx;

namespace
{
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

bool Bool(const std::string& code)
{
    const GameValue v = Run(code);
    INFO(code);
    REQUIRE(v.GetType() == GameBool);
    return static_cast<bool>(v);
}

std::string Text(const std::string& code)
{
    const GameValue v = Run(code);
    INFO(code);
    REQUIRE(v.GetType() == GameString);
    return (const char*)RString(v);
}

// The script engine as --arma3 sets it up (Arma1Compat::MountArchives): 'text' strings, {code} values, then the Arma 3
// command table. Without the first two the macros' own '...' strings do not parse.
void Arma3Commands()
{
    GameState::s_singleQuoteStrings = true;
    GameState::s_codeValues = true;
    GameState::s_emptyStatementKeepsValue = true;
    GGameState.Reset();
    Poseidon::Foundation::InitModules();
    Arma3RegisterScriptCommands();
}
} // namespace

TEST_CASE("Arma 3 matrixMultiply multiplies", "[arma3][script]")
{
    Arma3Commands();
    CHECK(Number("(([[1,2],[3,4]] matrixMultiply [[5,6],[7,8]]) select 1) select 0") == Approx(43.0f));
    CHECK(Number("(([[1,2],[3,4]] matrixMultiply [[5,6],[7,8]]) select 0) select 1") == Approx(22.0f));
    CHECK(Number("(([[1,2,3]] matrixMultiply [[1],[2],[3]]) select 0) select 0") == Approx(14.0f));
    CHECK(Number("count ([[1,2,3]] matrixMultiply [[1],[2],[3]])") == Approx(1.0f));
}

TEST_CASE("Arma 3 artillery solution through the script engine", "[arma3][script][artillery]")
{
    Arma3Commands();
    CHECK(Bool("(opArtillerySolve [200, [0.35, 0.7, 1], 600, 0]) select 0"));
    CHECK(Number("(opArtillerySolve [200, [0.35, 0.7, 1], 600, 0]) select 1") == Approx(140.0f));
    CHECK(Number("(opArtillerySolve [200, [0.35, 0.7, 1], 600, 0]) select 3") > 20.0f);
    CHECK_FALSE(Bool("(opArtillerySolve [200, [0.35, 0.7, 1], 5000, 0]) select 0"));
}

TEST_CASE("Arma 3 task type is kept with the task", "[arma3][script]")
{
    Arma3Commands();
    CHECK(Text("call {private _t = objNull createSimpleTask ['op_test']; taskType _t}") == "");
    CHECK(Text("call {private _t = objNull createSimpleTask ['op_test2']; _t setSimpleTaskType 'attack'; taskType _t}") ==
          "attack");
    CHECK(Bool("isNull taskNull"));
    CHECK_FALSE(Bool("isNull (objNull createSimpleTask ['op_test3'])"));
}

TEST_CASE("Arma 3 getters that were nil answer a value of their type", "[arma3][script]")
{
    Arma3Commands();
    // a script computes with these; nil made every such expression an error
    for (const char* code : {"agents", "actionIDs objNull", "activatedAddons", "selectionNames objNull",
                             "diag_activeSQFScripts", "getAllOwnedMines objNull", "getObjectMaterials objNull",
                             "ropeAttachedObjects objNull", "lnbGetColumnsPosition 0", "infoPanel 'left'"})
        CHECK(Run(code).GetType() == GameArray);
    CHECK(Number("ctrlFontHeight 0") == Approx(0.04f));
    CHECK(Number("ctCurSel 0") == Approx(-1.0f));
    CHECK(Number("getObjectFOV objNull") == Approx(0.75f));
    CHECK(Text("waypointShow [grpNull, 0]") == "UNCHANGED");
    CHECK(Text("assignedTeam objNull") == "MAIN");
    CHECK(Bool("assert true"));
}

TEST_CASE("Arma 3 diary records can be rewritten and removed", "[arma3][script]")
{
    Arma3Commands();
    const std::string handle = Text("objNull createDiaryRecord ['Diary', ['First', 'one']]");
    CHECK(Arma3DiaryRecordText(handle.c_str()) == "First|one");
    Run("objNull setDiaryRecordText [['Diary', '" + handle + "'], ['Second', 'two']]");
    CHECK(Arma3DiaryRecordText(handle.c_str()) == "Second|two");
    Run("objNull removeDiaryRecord ['Diary', '" + handle + "']");
    CHECK(Arma3DiaryRecordText(handle.c_str()).empty());
}

TEST_CASE("Arma 3 trigger getters answer for a missing trigger", "[arma3][script]")
{
    Arma3Commands();
    CHECK(Text("(triggerStatements objNull) select 0") == "this");
    CHECK(Number("(triggerTimeout objNull) select 2") == Approx(0.0f));
}

TEST_CASE("Arma 3 wind set by script becomes the mission's wind conditions", "[arma3][script]")
{
    Arma3Commands();
    const Poseidon::WindConditions before = Poseidon::GWind.Conditions();
    Run("0 setWindDir 90"); // toward the east: +X, atan2(z, x) = 0
    CHECK(Poseidon::GWind.Conditions().baseDirectionRad == Approx(0.0f).margin(1e-4));
    Run("0 setWindDir 0"); // toward the north: +Z
    CHECK(Poseidon::GWind.Conditions().baseDirectionRad == Approx(1.5707963f).margin(1e-4));
    Run("10 setWindStr 0.5");
    CHECK(Poseidon::GWind.Conditions().calmSpeed == Approx(5.0f));
    CHECK(Poseidon::GWind.Conditions().overcastSpeed == Approx(0.0f));
    Run("10 setWindForce 2"); // clamped to 1
    CHECK(Poseidon::GWind.Conditions().calmSpeed == Approx(10.0f));
    Poseidon::GWind.SetConditions(before);
}

TEST_CASE("Arma 3 diary subjects and display IDDs", "[arma3][script]")
{
    Arma3Commands();
    CHECK(Bool("objNull diarySubjectExists 'Diary'"));
    CHECK_FALSE(Bool("objNull diarySubjectExists 'op_subject'"));
    CHECK(Text("objNull createDiarySubject ['op_subject', 'Notes']") == "op_subject");
    CHECK(Bool("objNull diarySubjectExists 'OP_SUBJECT'"));
    CHECK(Number("ctrlIDD 46") == Approx(46.0f));
    CHECK(Number("ctrlIDD displayNull") == Approx(-1.0f));
    CHECK(Number("ctrlIDD 100001") == Approx(-1.0f));
}
