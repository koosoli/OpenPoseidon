#include <Poseidon/Foundation/PoseidonPCH.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/AI/VisionModes.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>

#include <cstring>

using namespace Poseidon;
using namespace Poseidon::VisionModes;

namespace
{
ParamFile Parse(const char* text)
{
    ParamFile pf;
    QIStream in(text, static_cast<int>(strlen(text)));
    pf.Parse(in);
    return pf;
}
} // namespace

TEST_CASE("OFP vehicle: night vision only where the config gives it, never thermal", "[ai][vision]")
{
    ParamFile pf = Parse("class Tank { nightVision = 1; };\nclass Jeep { nightVision = 0; };\n");
    const Capability tank = ParseConfig(pf >> "Tank", true);
    CHECK(tank.nv);
    CHECK_FALSE(tank.Thermal());
    CHECK(tank.Any());
    const Capability jeep = ParseConfig(pf >> "Jeep", false);
    CHECK_FALSE(jeep.Any());
}

TEST_CASE("Arma vehicle: visionMode and thermalMode from the turret", "[ai][vision]")
{
    ParamFile pf = Parse("class Ifv { nightVision = 0;\n"
                         "  class Turrets { class MainTurret {\n"
                         "    visionMode[] = {\"Normal\",\"NVG\",\"Ti\"};\n"
                         "    thermalMode[] = {0};\n"
                         "  }; };\n"
                         "};\n"
                         "class Apc { class Turrets { class MainTurret {\n"
                         "    visionMode[] = {\"Normal\",\"Ti\"}; }; }; };\n"
                         "class NvOnly { visionMode[] = {\"Normal\",\"NVG\"}; thermalMode[] = {0,1}; };\n");
    const Capability ifv = ParseConfig(pf >> "Ifv", false);
    CHECK(ifv.nv);
    CHECK(ifv.whiteHot);
    CHECK_FALSE(ifv.blackHot); // limited to thermalMode
    const Capability apc = ParseConfig(pf >> "Apc", false);
    CHECK_FALSE(apc.nv);
    CHECK(apc.whiteHot);
    CHECK(apc.blackHot); // no thermalMode[]: both polarities
    const Capability nvOnly = ParseConfig(pf >> "NvOnly", false);
    CHECK(nvOnly.nv);
    CHECK_FALSE(nvOnly.Thermal()); // thermalMode without "Ti" gives no imager
}

TEST_CASE("Mode cycling wraps through the modes the vehicle has", "[ai][vision]")
{
    Capability full;
    full.nv = full.whiteHot = full.blackHot = true;
    CHECK(Next(full, Step::Normal) == Step::NightVision);
    CHECK(Next(full, Step::NightVision) == Step::ThermalWhite);
    CHECK(Next(full, Step::ThermalWhite) == Step::ThermalBlack);
    CHECK(Next(full, Step::ThermalBlack) == Step::Normal);

    Capability nvOnly;
    nvOnly.nv = true;
    CHECK(Next(nvOnly, Step::Normal) == Step::NightVision);
    CHECK(Next(nvOnly, Step::NightVision) == Step::Normal);

    Capability whiteOnly;
    whiteOnly.whiteHot = true;
    CHECK(Next(whiteOnly, Step::Normal) == Step::ThermalWhite);
    CHECK(Next(whiteOnly, Step::ThermalWhite) == Step::Normal);

    CHECK(Next(Capability{}, Step::Normal) == Step::Normal);
    CHECK(Clamp(nvOnly, Step::ThermalBlack) == Step::Normal);
}

TEST_CASE("A2 currentVisionMode and reset on leaving the vehicle", "[ai][vision]")
{
    Capability full;
    full.nv = full.whiteHot = full.blackHot = true;
    Set(Step::Normal);
    CHECK(A2Mode(Cycle(full)) == 1);
    CHECK(Tick(&full)); // night vision wanted
    CHECK(A2Mode(Cycle(full)) == 2);
    CHECK_FALSE(Tick(&full));
    CHECK(A2Mode(Current()) == 2);
    Tick(nullptr); // on foot
    CHECK(Current() == Step::Normal);
    CHECK(A2Mode(Current()) == 0);
}
