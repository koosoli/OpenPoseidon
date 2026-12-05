// SPDX-License-Identifier: GPL-3.0-or-later
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Game/Compat/Arma3Eden.hpp>

#include <string>

// A synthetic Eden mission (no game data): one group of two -- a driver and his car, the
// car a crew link away -- a waypoint activated by a trigger, a marker and a logic.
namespace
{
const char* kEden = R"(version=53;
addons[]={"A3_Soft_F"};
randomSeed=7;
class Mission
{
	class Intel { briefingName="Test"; hour=12; };
	class Entities
	{
		items=4;
		class Item0
		{
			dataType="Group"; side="West";
			class Entities
			{
				items=3;
				class Item0
				{
					dataType="Object";
					class PositionInfo { position[]={100,5,200}; angles[]={0,1.5707964,0}; };
					side="West"; flags=7;
					class Attributes { name="driver1"; init="hint ""hi"""; isPlayer=1; rank="SERGEANT"; };
					id=1; type="B_Soldier_F";
				};
				class Item1
				{
					dataType="Object";
					class PositionInfo { position[]={102,5,200}; };
					side="West"; flags=4;
					id=2; type="B_MRAP_01_F";
				};
				class Item2
				{
					dataType="Waypoint"; position[]={300,5,400}; type="SeekAndDestroy"; showWP="NEVER";
					class Effects {}; id=3;
				};
			};
			class Attributes { name="grpAlpha"; behaviour="AWARE"; };
			class CrewLinks { class Links { items=1; class Item0 { linkID=0; item0=1; item1=2; class CustomData { role=1; }; }; }; };
			id=0;
		};
		class Item1
		{
			dataType="Trigger"; position[]={50,0,60}; angle=3.1415927;
			class Attributes { sizeA=100; sizeB=50; isRectangle=1; activationBy="ANYPLAYER"; repeatable=1; onActivation="hint ""in"""; timeout[]={1,2,3}; };
			id=4; type="EmptyDetector";
		};
		class Item2 { dataType="Marker"; position[]={1,2,3}; name="m1"; type="hd_dot"; colorName="ColorWEST"; id=5; };
		class Item3
		{
			dataType="Logic"; class PositionInfo { position[]={9,0,9}; }; id=6; type="Logic";
			class CustomAttributes { class Attribute0 { property="Logic_Radius"; expression="_this setVariable ['Radius',_value]"; class Value { class data { class type { type[]={"SCALAR"}; }; value=25; }; }; }; nAttributes=1; };
		};
	};
	class Connections { class Links { items=1; class Item0 { linkID=0; item0=3; item1=4; class CustomData { type="WaypointActivation"; }; }; }; };
};
)";

bool Has(const std::string& text, const char* what)
{
    return text.find(what) != std::string::npos;
}
} // namespace

TEST_CASE("Arma 3 Eden mission becomes the Arma 2 layout", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(kEden, out, report));
    CHECK(report.eden);
    CHECK(report.groups == 2); // the group and the logic's own
    CHECK(report.units == 2);  // driver + logic; the car went to Vehicles
    CHECK(report.vehicles == 1);
    CHECK(report.waypoints == 1);
    CHECK(report.triggers == 1);
    CHECK(report.markers == 1);
    CHECK(report.links == 1);

    CHECK(Has(out, "version=12;"));
    CHECK(Has(out, "side=\"WEST\";"));
    CHECK(Has(out, "vehicle=\"B_Soldier_F\";"));
    CHECK(Has(out, "player=\"PLAYER COMMANDER\";"));
    CHECK(Has(out, "azimut=90"));
    CHECK(Has(out, "this moveInDriver op_eden_v2"));
    CHECK(Has(out, "grpAlpha = group this"));
    CHECK(Has(out, "text=\"op_eden_v2\";"));
    CHECK(Has(out, "type=\"SAD\";"));
    CHECK(Has(out, "a=100;"));
    CHECK(Has(out, "rectangular=1;"));
    CHECK(Has(out, "activationBy=\"ANY\";"));
    CHECK(Has(out, "repeating=1;"));
    CHECK(Has(out, "timeoutMid=2;"));
    CHECK(Has(out, "angle=180"));
    CHECK(Has(out, "synchronizations[]={0};"));
    CHECK(Has(out, "_this setVariable ['Radius',_value]"));
    CHECK(Has(out, "side=\"LOGIC\";"));
}

TEST_CASE("Arma 2 layout: pairwise synchronisations become groups of two", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    const char* legacy = R"(version=12;
class Mission
{
	class Groups { items=1; class Item0 { side="WEST";
		class Vehicles { items=1; class Item0 { position[]={0,0,0}; id=0; side="WEST"; vehicle="B_Soldier_F"; leader=1; }; };
		class Waypoints { items=1; class Item0 { position[]={1,0,1}; type="MOVE"; synchronizations[]={5,6}; syncId=4; }; };
	}; };
	class Sensors { items=2;
		class Item0 { position[]={0,0,0}; synchronizations[]={4}; syncId=5; };
		class Item1 { position[]={0,0,0}; synchronizations[]={4}; syncId=6; };
	};
};
)";
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(legacy, out, report));
    CHECK_FALSE(report.eden);
    CHECK(Has(out, "synchronizations[]={0,1};")); // the waypoint, linked to both triggers
    CHECK(Has(out, "synchronizations[]={0};"));
    CHECK(Has(out, "synchronizations[]={1};"));
    CHECK_FALSE(Has(out, "syncId"));
}

TEST_CASE("Arma 3 Eden: a unit's inventory dresses and arms him", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    const char* eden = R"(version=53;
class Mission
{
	class Entities
	{
		items=1;
		class Item0
		{
			dataType="Group"; side="West";
			class Entities
			{
				items=1;
				class Item0
				{
					dataType="Object";
					class PositionInfo { position[]={100,5,200}; };
					side="West"; flags=7; id=1; type="B_Soldier_F";
					class Attributes
					{
						class Inventory
						{
							map="ItemMap"; radio="ItemRadio"; headgear="H_HelmetSpecB_paint1";
							class primaryWeapon { name="arifle_MX_GL_F"; optics="optic_Aco"; flashlight="acc_pointer_IR";
								class primaryMuzzleMag { name="30Rnd_65x39_caseless_mag"; ammoLeft=30; }; };
							class uniform { typeName="U_B_CombatUniform_mcam_vest"; isBackpack=0; };
							class vest { typeName="V_PlateCarrier1_rgr"; isBackpack=0;
								class MagazineCargo { items=1; class Item0 { name="30Rnd_65x39_caseless_mag"; count=2; }; };
								class ItemCargo { items=1; class Item0 { name="FirstAidKit"; count=1; }; }; };
							class backpack { typeName="B_AssaultPack_mcamo"; isBackpack=1;
								class ItemCargo { items=1; class Item0 { name="Medikit"; count=1; }; };
								class WeaponCargo { items=1; class Item0 { name="hgun_P07_F"; count=1; }; }; };
						};
					};
				};
			};
			id=0;
		};
	};
};
)";
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(eden, out, report));
    CHECK(Has(out, "this forceAddUniform"));
    CHECK(Has(out, "U_B_CombatUniform_mcam_vest"));
    CHECK(Has(out, "this addVest"));
    CHECK(Has(out, "this addBackpack"));
    CHECK(Has(out, "this addHeadgear"));
    CHECK(Has(out, "removeGoggles this"));
    CHECK(Has(out, "this unlinkItem hmd this"));
    CHECK(Has(out, "this linkItem \"\"ItemMap\"\""));
    CHECK(Has(out, "this linkItem \"\"ItemRadio\"\""));
    CHECK_FALSE(Has(out, "ItemCompass"));
    CHECK(Has(out, "this addMagazine"));
    CHECK(Has(out, "this addWeapon"));
    CHECK(Has(out, "this addPrimaryWeaponItem"));
    CHECK(Has(out, "optic_Aco"));
    CHECK(Has(out, "acc_pointer_IR"));
    // each container's contents go into that container
    CHECK(Has(out, "this addItemToVest \"\"30Rnd_65x39_caseless_mag\"\""));
    CHECK(Has(out, "this addItemToVest \"\"FirstAidKit\"\""));
    CHECK(Has(out, "this addItemToBackpack \"\"Medikit\"\""));
    CHECK(Has(out, "this addItemToBackpack \"\"hgun_P07_F\"\""));
}

TEST_CASE("Arma 3 Eden: a module's synchronised unit and trigger", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    // a Zone Restriction module (id 3) synchronised with the player (id 1) and a trigger (id 4)
    const char* eden = R"(version=53;
class Mission
{
	class Entities
	{
		items=3;
		class Item0
		{
			dataType="Group"; side="West";
			class Entities { items=1; class Item0 { dataType="Object"; class PositionInfo { position[]={10,0,10}; };
				side="West"; flags=7; id=1; type="B_Soldier_F"; class Attributes { isPlayer=1; }; }; };
			id=0;
		};
		class Item1 { dataType="Logic"; class PositionInfo { position[]={20,0,20}; }; id=3; type="ModuleZoneRestriction_F"; };
		class Item2 { dataType="Trigger"; position[]={0,0,0}; class Attributes { sizeA=500; sizeB=500; activationBy="ANY"; }; id=4; type="EmptyDetector"; };
	};
	class Connections { class Links { items=2;
		class Item0 { linkID=0; item0=3; item1=4; class CustomData { type="Sync"; }; };
		class Item1 { linkID=1; item0=3; item1=1; class CustomData { type="Sync"; }; };
	}; };
};
)";
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(eden, out, report));
    CHECK(report.links == 2);
    // the soldier is id 0 and the module id 1: each lists the other's id
    CHECK(Has(out, "synchronizations[]={1};"));
    CHECK(Has(out, "synchronizations[]={0};"));
    // the trigger, nameless, is named and the module keeps that name
    CHECK(Has(out, "name=\"op_eden_trg4\";"));
    CHECK(Has(out, "op_syncTriggers"));
    // the module's start goes where its arguments end (ArcadeTemplate looks for this statement)
    CHECK(Has(out, "_op_m = nil"));
}

TEST_CASE("Arma 3 Eden: a module drawn with an area carries it as objectArea", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    // Old Man's sectors: areaSize[] = {a, height, b}, the module turned a quarter, a rectangle
    const char* eden = R"(version=53;
class Mission
{
	class Entities
	{
		items=2;
		class Item0
		{
			dataType="Group"; side="West";
			class Entities { items=1; class Item0 { dataType="Object"; class PositionInfo { position[]={10,0,10}; };
				side="West"; flags=7; id=1; type="B_Soldier_F"; class Attributes { isPlayer=1; }; }; };
			id=0;
		};
		class Item1 { dataType="Logic"; class PositionInfo { position[]={20,0,20}; angles[]={0,1.5707963267948966,0}; };
			areaSize[]={150,-1,75}; areaIsRectangle=1; flags=1; id=3; type="ModuleOmSector_F"; };
	};
};
)";
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(eden, out, report));
    CHECK(Has(out, "this setVariable ['objectArea', [150,75,90,true,-1]]"));
}

TEST_CASE("Arma 2 layout: a 2D-editor module keeps its arguments and its synchronised units", "[arma3][mission]")
{
    using namespace Poseidon::Arma1Compat;
    // a site module (id 10, syncId 0) synchronised with a soldier (id 9, syncId 1) and a trigger
    // (syncId 2); its arguments in class args
    const char* legacy = R"(version=12;
class Mission
{
	class Groups { items=2;
		class Item0 { side="WEST"; class Vehicles { items=1; class Item0 { position[]={0,0,0}; id=9; side="WEST"; vehicle="B_Soldier_F"; leader=1; syncId=1; synchronizations[]={0}; }; }; };
		class Item1 { side="LOGIC"; class Vehicles { items=1; class Item0 { position[]={5,0,5};
			class args { items=2;
				class Item0 { value="Military_OP"; parentCls="Site_OPFOR"; typeName="siteType"; };
				class Item1 { value="200"; parentCls="Site_OPFOR"; typeName="axisA"; };
			};
			id=10; side="LOGIC"; vehicle="Site_OPFOR"; leader=1; syncId=0; synchronizations[]={1,2}; }; }; };
	};
	class Sensors { items=1; class Item0 { position[]={0,0,0}; a=100; b=100; activationBy="ANY"; syncId=2; synchronizations[]={0}; }; };
};
)";
    std::string out;
    EdenReport report;
    REQUIRE(ConvertArma3MissionText(legacy, out, report));
    CHECK(Has(out, "synchronizations[]={10};")); // the soldier lists the module's id
    CHECK(Has(out, "synchronizations[]={9};"));  // the module lists the soldier's id
    CHECK(Has(out, "op_legacy_trg2"));           // the trigger, named, and the module keeps the name
    CHECK(Has(out, "op_syncTriggers"));
    CHECK(Has(out, "Military_OP"));
    CHECK(Has(out, "setVariable [_x select 0"));
    CHECK_FALSE(Has(out, "class args"));
    CHECK_FALSE(Has(out, "syncId"));
}
