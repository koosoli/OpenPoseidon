// The interaction prompt's action ranking (InteractPromptRank.hpp): which stock action F runs.
#include <Poseidon/UI/InGame/InteractPromptRank.hpp>

#include <catch2/catch_test_macros.hpp>

using namespace Poseidon::InteractRank;

namespace
{
Candidate C(UIActionType t, float dist = 3.0f, float prio = 0.5f)
{
    Candidate c;
    c.type = t;
    c.distance = dist;
    c.priority = prio;
    return c;
}
} // namespace

TEST_CASE("interact prompt: driver before gunner before commander before cargo", "[interact]")
{
    const Candidate all[] = {C(ATGetInCargo), C(ATGetInGunner), C(ATGetInDriver), C(ATGetInCommander)};
    REQUIRE(Best(all, 4) == 2);
    const Candidate noDriver[] = {C(ATGetInCargo), C(ATGetInCommander), C(ATGetInGunner)};
    REQUIRE(Best(noDriver, 3) == 2);
    const Candidate crew[] = {C(ATGetInCargo), C(ATGetInCommander)};
    REQUIRE(Best(crew, 2) == 1);
    const Candidate cargo[] = {C(ATGetInCargo)};
    REQUIRE(Best(cargo, 1) == 0);
}

TEST_CASE("interact prompt: the nearest door wins, then the stock priority", "[interact]")
{
    const Candidate doors[] = {C(ATOpenDoor, 2.5f), C(ATOpenDoor, 0.8f), C(ATCloseDoor, 1.6f)};
    REQUIRE(Best(doors, 3) == 1);
    const Candidate same[] = {C(ATOpenDoor, 1.0f, 0.2f), C(ATOpenDoor, 1.0f, 0.9f)};
    REQUIRE(Best(same, 2) == 1);
}

TEST_CASE("interact prompt: gear actions are never an F action", "[interact]")
{
    const Candidate gear[] = {C(ATDropWeapon), C(ATNVGoggles), C(ATWeaponInHand), C(ATGetOut)};
    REQUIRE(Best(gear, 4) == -1);
    REQUIRE(Best(gear, 0) == -1);
    const Candidate mixed[] = {C(ATNVGoggles), C(ATTakeWeapon), C(ATTakeMagazine)};
    REQUIRE(Best(mixed, 3) == 2); // ammunition before the weapon
    const Candidate vehicleOverDoor[] = {C(ATOpenDoor, 0.1f), C(ATGetInCargo, 9.0f)};
    REQUIRE(Best(vehicleOverDoor, 2) == 1);
}
