// SPDX-License-Identifier: GPL-3.0-or-later
// WHOLE WORLD "Start in the jet (in the air)": the start mission the menu writes.
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/IO/ParamFile/InitLibraryElement.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/UI/WholeWorldDisplay.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>

using namespace Poseidon;

namespace
{
const ParamEntry& Player(ParamFile& file, const std::string& text)
{
    InitLibraryElement();
    QIStream in(text.data(), static_cast<int>(text.size()));
    file.Parse(in);
    return file >> "Mission" >> "Groups" >> "Item0" >> "Vehicles" >> "Item0";
}
} // namespace

TEST_CASE("Whole world start: off is the soldier on foot, as before", "[wholeworld][jet]")
{
    const std::string sqm = WholeWorldMissionSqm({});
    ParamFile file;
    const ParamEntry& player = Player(file, sqm);
    CHECK(RString(player >> "vehicle") == RString("SoldierWB"));
    CHECK(RString(player >> "player") == RString("PLAYER COMMANDER"));
    CHECK(player.FindEntry("special") == nullptr);
    CHECK(player.FindEntry("azimut") == nullptr);
    CHECK((file >> "Mission" >> "addOns").GetSize() == 0);
    CHECK(sqm.find("FLY") == std::string::npos);
}

TEST_CASE("Whole world start: the jet puts the player in the F-16 placed flying", "[wholeworld][jet]")
{
    const std::string sqm = WholeWorldMissionSqm("OP_F16");
    ParamFile file;
    const ParamEntry& player = Player(file, sqm);
    CHECK(RString(player >> "vehicle") == RString("OP_F16"));
    CHECK(RString(player >> "special") == RString("FLY"));
    CHECK(RString(player >> "player") == RString("PLAYER COMMANDER"));
    CHECK(static_cast<float>(player >> "azimut") == 30.0f);
    const ParamEntry& addOns = file >> "Mission" >> "addOns";
    REQUIRE(addOns.GetSize() == 1);
    CHECK(RString(addOns[0]) == RString("op_jet"));
}

TEST_CASE("Whole world start: the fallback plane changes only the player's lines", "[wholeworld][jet]")
{
    std::string off = WholeWorldMissionSqm({}), on = WholeWorldMissionSqm("A10");
    const std::string flying = "          azimut=30;\n          special=\"FLY\";\n";
    REQUIRE(on.find(flying) != std::string::npos);
    on.erase(on.find(flying), flying.size());
    CHECK(on.replace(on.find("\"A10\""), 5, "\"SoldierWB\"") == off);
}

TEST_CASE("Whole world start: the jet script levels it at 1500 m and speed", "[wholeworld][jet]")
{
    const std::string sqs = WholeWorldJetStartSqs(250.0);
    CHECK(sqs.find("_j = vehicle player") != std::string::npos);
    CHECK(sqs.find("_j setPos [_p select 0, _p select 1, 1500]") != std::string::npos);
    // 250 m/s along the plane's own heading, level
    CHECK(sqs.find("_j setVelocity [250.00 * sin _d, 250.00 * cos _d, 0]") != std::string::npos);
    // retried until the Earth ground is resident and the plane is up
    CHECK(sqs.find("? (getPos _j select 2) < 1350 and _n < 300 : goto \"lift\"") != std::string::npos);
}

// Writes the jet start mission for a capture (scripts/Capture-EarthPose.ps1 -MissionDir): not run by default.
// OP_WW_JET_CLASS picks the plane (default OP_F16), OP_WW_JET_OFF writes the soldier start.
TEST_CASE("Whole world start: write the jet start fixture", "[.][ww-jet-fixture]")
{
    const char* dir = std::getenv("OP_WW_JET_FIXTURE");
    REQUIRE(dir);
    const char* cls = std::getenv("OP_WW_JET_CLASS");
    const std::string jet = std::getenv("OP_WW_JET_OFF") ? std::string() : std::string(cls && *cls ? cls : "OP_F16");
    std::filesystem::create_directories(dir);
    std::ofstream(std::filesystem::path(dir) / "mission.sqm", std::ios::trunc) << WholeWorldMissionSqm(jet);
    if (!jet.empty())
        std::ofstream(std::filesystem::path(dir) / "jet_start.sqs", std::ios::trunc)
            << WholeWorldJetStartSqs(jet == "OP_F16" ? 250.0 : 190.0);
}
