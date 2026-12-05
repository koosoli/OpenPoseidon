// SPDX-License-Identifier: GPL-3.0-or-later
// Conquest's push-to-talk orders: what speech-to-text's words tell the selected squads.

#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Game/Conquest/ConquestVoice.hpp>

using namespace Poseidon::Conquest::Voice;

namespace
{
const std::vector<std::string> kPlaces = {"Morton", "Saint Pierre", "Figari", "Le Moule", "Airfield", "Pierre"};
}

TEST_CASE("Conquest voice: a town and a verb", "[conquest]")
{
    Order o = Parse("Bravo, attack Figari.", kPlaces);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.place == 2);
    o = Parse("Move to Le Moule and hold there", kPlaces);
    CHECK(o.verb == Verb::Move);
    CHECK(o.place == 3);
    o = Parse("defend Morton", kPlaces);
    CHECK(o.verb == Verb::Defend);
    CHECK(o.place == 0);
    o = Parse("Figari!", kPlaces);
    CHECK(o.verb == Verb::Auto);
    CHECK(o.place == 2);
}

TEST_CASE("Conquest voice: the longest town name, however it is written", "[conquest]")
{
    // "Saint Pierre" beats "Pierre"; speech-to-text's "St. Pierre" and "Saint-Pierre" are the same town.
    CHECK(Parse("take Saint Pierre", kPlaces).place == 1);
    CHECK(Parse("take St. Pierre", kPlaces).place == 1);
    CHECK(Parse("take saint-pierre", kPlaces).place == 1);
}

TEST_CASE("Conquest voice: orders without a place", "[conquest]")
{
    CHECK(Parse("hold fire", kPlaces).verb == Verb::HoldFire);
    CHECK(Parse("Hold your fire!", kPlaces).verb == Verb::HoldFire);
    CHECK(Parse("open fire", kPlaces).verb == Verb::Engage);
    CHECK(Parse("weapons free", kPlaces).verb == Verb::Engage);
    CHECK(Parse("halt", kPlaces).verb == Verb::Stop);
    CHECK(Parse("hold position", kPlaces).verb == Verb::Stop);
    CHECK(Parse("fall back", kPlaces).verb == Verb::ToBase);
    CHECK(Parse("mount up", kPlaces).verb == Verb::Board);
    CHECK(Parse("dismount", kPlaces).verb == Verb::GetOut);
    CHECK(Parse("Bravo, report", kPlaces).verb == Verb::Report);
    CHECK(Parse("what's your status", kPlaces).verb == Verb::Report);
}

TEST_CASE("Conquest voice: hold a town is not hold position; an order needs its place", "[conquest]")
{
    const Order o = Parse("hold Morton", kPlaces);
    CHECK(o.verb == Verb::Defend);
    CHECK(o.place == 0);
    CHECK(Parse("seek and destroy round Figari", kPlaces).verb == Verb::SeekDestroy);
    CHECK(Parse("patrol Morton", kPlaces).verb == Verb::Patrol);
    const Order lost = Parse("attack the hill", kPlaces);
    CHECK(lost.verb == Verb::Attack);
    CHECK(lost.place == -1);
    CHECK(lost.needsPlace());
    CHECK(Parse("nice weather today", kPlaces).verb == Verb::None);
}

TEST_CASE("Conquest voice: an attack from a side, round the flanks, on another's attack", "[conquest]")
{
    Order o = Parse("attack Figari from the north", kPlaces);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.place == 2);
    CHECK(o.bearing == 0.0f);
    CHECK_FALSE(o.flank);
    CHECK_FALSE(o.waitForAttack);
    o = Parse("Bravo, you flank Figari from the sides as soon as the attack from the north starts", kPlaces);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.place == 2);
    CHECK(o.flank);
    CHECK(o.waitForAttack);
    CHECK(o.bearing == 0.0f);
    o = Parse("move in on Le Moule from the south-west", kPlaces);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.bearing == 225.0f);
    o = Parse("flank Morton", kPlaces);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.flank);
    CHECK(o.bearing < 0.0f); // from their own side of the town
    CHECK(Parse("attack Figari", kPlaces).bearing < 0.0f);
}

TEST_CASE("Conquest voice: the owner's helicopter phrases", "[conquest]")
{
    // conquest-orders.log, 2026-10-28: both were taken for an attack with no town named
    Order o = Parse("Helicopter, take all the soldier below you. Don't take off until you fall.", kPlaces);
    CHECK(o.verb == Verb::PickUp);
    CHECK(!o.needsPlace());
    o = Parse("Everyone get into that chopper and then go back to main island HQ. Do you copy?", kPlaces);
    CHECK(o.verb == Verb::Board);
    CHECK(o.destHome);
    o = Parse("pick them up and fly to Figari", kPlaces);
    CHECK(o.verb == Verb::PickUp);
    CHECK(o.dest == 2);
    o = Parse("go back to HQ", kPlaces);
    CHECK(o.verb == Verb::Move);
    CHECK(o.home);
    CHECK(!o.needsPlace());
}

TEST_CASE("Conquest voice: the model's answer", "[conquest]")
{
    std::string reply;
    Order o = ParseModelOrder("```json\n{\"reply\": \"Copy, sir, setting down for them.\", \"order\": \"pickup\", \"place\": \"\", "
                              "\"dest\": \"HQ\"}\n```",
                              kPlaces, reply);
    CHECK(reply == "Copy, sir, setting down for them.");
    CHECK(o.verb == Verb::PickUp);
    CHECK(o.destHome);
    o = ParseModelOrder("{\"reply\": \"Moving on Figari from the north.\", \"order\": \"attack\", \"place\": \"figari\", \"from\": \"north\", "
                        "\"flank\": true}",
                        kPlaces, reply);
    CHECK(o.verb == Verb::Attack);
    CHECK(o.place == 2);
    CHECK(o.bearing == 0.0f);
    CHECK(o.flank);
    // an attack with no town the model could name is talk: its reply asks
    o = ParseModelOrder("{\"reply\": \"Which town, sir?\", \"order\": \"attack\", \"place\": \"Atlantis\"}", kPlaces, reply);
    CHECK(o.verb == Verb::None);
    CHECK(reply == "Which town, sir?");
    o = ParseModelOrder("no json here", kPlaces, reply);
    CHECK(o.verb == Verb::None);
    CHECK(reply.empty());
}

TEST_CASE("Conquest voice: Isle of is the Isle off", "[conquest]")
{
    const std::vector<std::string> places = {"Morton", "Airfield", "Isle off Airfield"};
    const Order o = Parse("seek and destroy on the Isle of Airfield", places);
    CHECK(o.verb == Verb::SeekDestroy);
    CHECK(o.place == 2);
}

TEST_CASE("Conquest voice: a squad called by its callsign in first person", "[conquest]")
{
    const std::vector<std::pair<int, std::string>> callsigns = {{1, "Alpha"}, {2, "Bravo"}, {24, "X-ray"}, {27, "Alpha 2"}};
    bool ship = false;
    CHECK(AddressedTo("Bravo, attack Figari", callsigns, ship) == 2);
    CHECK(AddressedTo("alpha two, get down", callsigns, ship) == 27);
    CHECK(AddressedTo("Alpha, hold position", callsigns, ship) == 1);
    CHECK(AddressedTo("X ray, come in", callsigns, ship) == 24);
    CHECK(AddressedTo("how is everybody doing", callsigns, ship) == 0);
    CHECK(!ship);
    CHECK(AddressedTo("Captain, shell Figari", callsigns, ship) == 0);
    CHECK(ship);
}

TEST_CASE("Conquest voice: lie on the ground", "[conquest]")
{
    Order o = Parse("get down", kPlaces);
    CHECK(o.stance == "DOWN");
    CHECK(o.verb == Verb::None);
    o = Parse("everyone crouch and hold position", kPlaces);
    CHECK(o.stance == "MIDDLE");
    CHECK(o.verb == Verb::Stop);
    std::string reply;
    o = ParseModelOrder("{\"reply\": \"Going prone.\", \"order\": \"none\", \"stance\": \"down\", \"formation\": \"line\", \"combat\": \"PURPLE\"}",
                        kPlaces, reply);
    CHECK(o.stance == "DOWN");
    CHECK(o.formation == "LINE");
    CHECK(o.combat.empty());
    CHECK(o.styled());
}

TEST_CASE("Conquest voice: on the ground, as speech to text hears it", "[conquest]")
{
    // owner, 2026-10-28: "Guys, I want you to get on the ground", heard once as "get underground"
    CHECK(Parse("Guys, I want you to get on the ground.", kPlaces).stance == "DOWN");
    CHECK(Parse("get underground", kPlaces).stance == "DOWN");
    CHECK(Parse("hit the dirt", kPlaces).stance == "DOWN");
}
