// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Game/Compat/ArmaWorldConfig.hpp>
#include <Poseidon/IO/ParamFile/ParamFile.hpp>
#include <Poseidon/IO/Streams/QBStream.hpp>

#include <string.h>
#include <string>

// ARMA-WORLD-CFG: an Arma world's own map data reaches the CWA class the engine reads, and
// never the class that one inherits from (Eden, shared by every world). Synthetic configs only.
using namespace Poseidon;

namespace
{
const char* kCwa = R"(class CfgWorlds
{
	class Eden
	{
		worldName="eden.wrp";
		startTime="8:30";
		ilsPosition[]={4772,10923};
		ilsDirection[]={0,0.08,-1};
		ilsTaxiIn[]={1,2,3,4};
		ilsTaxiOff[]={5,6,7,8};
		class Names
		{
			class Morton { name="Morton"; position[]={4000,2000}; };
		};
	};
	class Stratis: Eden
	{
		worldName="\A3\map_Stratis\Stratis.wrp";
		class Names {};
	};
};
)";

const char* kArma = R"(class CfgWorlds
{
	class CAWorld
	{
		class Grid { offsetX=0; offsetY=0; };
	};
	class Stratis: CAWorld
	{
		worldName="\A3\map_Stratis\Stratis.wrp";
		startTime="12:00";
		startDate="6/7/2035";
		ilsPosition[]={1534.7,5033.06};
		ilsDirection[]={-0.2588,0.052336,-0.9659};
		class Grid: Grid
		{
			offsetY=8192;
			class Zoom1 { zoomMax=0.2; format="XY"; formatX="000"; formatY="000"; stepX=100; stepY=-100; };
		};
		class Names
		{
			class Agia_Marina { name="Agia Marina"; position[]={2915.2,6164.52}; type="NameCityCapital"; radiusA=200; radiusB=200; angle=0; };
			class Village1 { name="$STR_NOT_IN_ANY_TABLE"; position[]={10,20}; type="NameVillage"; };
			class Hill01 { name=""; position[]={1,2}; type="Hill"; };
			class Flat1 { name="Flat"; position[]={3,4}; type="FlatAreaCity"; };
		};
		class SecondaryAirports
		{
			class Airstrip_1 { ilsPosition[]={100,200}; ilsDirection[]={1,0.08,0}; };
		};
	};
};
)";
} // namespace

TEST_CASE("ARMA-WORLD-CFG copies an Arma world's names, grid and airfield into its own class", "[compat][world]")
{
    ParamFile cwa;
    QIStream cwaIn(kCwa, strlen(kCwa));
    cwa.Parse(cwaIn);
    ParamFile arma;
    QIStream armaIn(kArma, strlen(kArma));
    arma.Parse(armaIn);

    ParamClass* dst = cwa.FindEntry("CfgWorlds")->FindEntryNoInheritance("Stratis")->GetClassInterface();
    REQUIRE(dst);
    REQUIRE(dst->HasBase());
    const ParamEntry& src = *arma.FindEntry("CfgWorlds")->FindEntryNoInheritance("Stratis");

    const Arma1Compat::WorldConfigApplied a = Arma1Compat::ApplyArmaWorldEntries(*dst, src, false);
    CHECK(a.names == 2); // Agia Marina, and Village1 under its class name
    CHECK(a.namesSkipped == 2); // the nameless hill, the flat area
    CHECK(a.grid);
    CHECK(a.ils);
    CHECK(a.secondaryAirports == 1);
    CHECK(dst->HasBase()); // still inherits from Eden

    const ParamEntry& names = (*dst) >> "Names";
    CHECK(names.GetEntryCount() == 2);
    CHECK(std::string((const char*)(RStringB)(names >> "Agia_Marina" >> "name")) == "Agia Marina");
    CHECK(std::string((const char*)(RStringB)(names >> "Village1" >> "name")) == "Village");
    CHECK(static_cast<float>((names >> "Agia_Marina" >> "position")[0]) > 2915.0f);

    CHECK(static_cast<float>((*dst) >> "Grid" >> "offsetY") == 8192.0f);
    CHECK(((*dst) >> "Grid").FindEntry("Zoom1") != nullptr);
    CHECK(static_cast<float>(((*dst) >> "ilsPosition")[0]) > 1534.0f);
    CHECK(((*dst) >> "ilsTaxiIn").GetSize() == 0); // Everon's taxiway does not stand in
    CHECK(std::string((const char*)(RStringB)((*dst) >> "startTime")) == "12:00");

    // Eden itself is untouched
    const ParamEntry& eden = *cwa.FindEntry("CfgWorlds")->FindEntryNoInheritance("Eden");
    CHECK(std::string((const char*)(RStringB)(eden >> "startTime")) == "8:30");
    CHECK(static_cast<float>((eden >> "ilsPosition")[0]) == 4772.0f);
    CHECK((eden >> "ilsTaxiIn").GetSize() == 4);
    CHECK((eden >> "Names").GetEntryCount() == 1);
}
