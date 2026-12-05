#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/World/Effects/JetFx.hpp>

using namespace Poseidon::JetFx;
using Catch::Approx;

// The three thresholds are SmartImposter's src/flight.rs vapour_cone / wing_vapour / contrail.

TEST_CASE("jet fx: the standard atmosphere", "[effects][jetfx]")
{
    REQUIRE(TemperatureK(0.0f) == Approx(288.15f));
    REQUIRE(TemperatureK(11000.0f) == Approx(216.65f).margin(0.1f));
    REQUIRE(TemperatureK(15000.0f) == Approx(216.65f)); // the isothermal layer
    REQUIRE(SpeedOfSound(0.0f) == Approx(340.294f));
    REQUIRE(SpeedOfSound(10000.0f) < 310.0f);
}

TEST_CASE("jet fx: the vapour cone lives near Mach 1 in damp air", "[effects][jetfx]")
{
    REQUIRE(VapourCone(0.5f, 300.0f) == Approx(0.0f));
    REQUIRE(VapourCone(0.95f, 300.0f) > 0.2f);
    REQUIRE(VapourCone(1.0f, 300.0f) == Approx(1.0f));
    REQUIRE(VapourCone(1.2f, 300.0f) == Approx(0.0f));
    // vapour forms low down: gone by 5 km
    REQUIRE(VapourCone(1.0f, 6000.0f) == Approx(0.0f));
    REQUIRE(VapourCone(1.0f, 3000.0f) < VapourCone(1.0f, 300.0f));
}

TEST_CASE("jet fx: the wing vapour needs a hard pull, below the speed of sound", "[effects][jetfx]")
{
    REQUIRE(WingVapour(0.8f, 1.0f, 300.0f) == Approx(0.0f));
    REQUIRE(WingVapour(0.8f, 3.9f, 300.0f) == Approx(0.0f));
    REQUIRE(WingVapour(0.8f, 6.0f, 300.0f) > 0.3f);
    REQUIRE(WingVapour(0.8f, 9.0f, 300.0f) == Approx(1.0f));
    REQUIRE(WingVapour(0.8f, -9.0f, 300.0f) == Approx(1.0f)); // a negative pull counts too
    REQUIRE(WingVapour(1.3f, 9.0f, 300.0f) == Approx(0.0f));
    REQUIRE(WingVapour(0.8f, 9.0f, 7000.0f) == Approx(0.0f));
}

TEST_CASE("jet fx: the standard atmosphere's pressure", "[effects][jetfx]")
{
    REQUIRE(PressurePa(0.0) == Approx(101325.0));
    REQUIRE(PressurePa(5500.0) == Approx(50500.0).epsilon(0.02)); // about half
    REQUIRE(PressurePa(10000.0) == Approx(26500.0).epsilon(0.02));
    REQUIRE(PressurePa(12000.0) < PressurePa(11000.0));
}

TEST_CASE("jet fx: Schmidt-Appleman threshold", "[effects][jetfx]")
{
    // textbook: about -45 C (228 K) near 250 hPa for a jet in damp air, colder in dry air, colder higher up
    const double jet250 = ContrailThresholdK(25000.0, OverallEfficiency(Propulsion::Jet), 0.7);
    REQUIRE(jet250 > 222.0);
    REQUIRE(jet250 < 230.0);
    REQUIRE(ContrailThresholdK(25000.0, 0.30, 0.3) < jet250);   // drier air: needs colder
    REQUIRE(ContrailThresholdK(25000.0, 0.30, 0.9) > jet250);   // damper: forms warmer
    REQUIRE(ContrailThresholdK(15000.0, 0.30, 0.7) < jet250);   // thinner air, lower threshold
    REQUIRE(ContrailThresholdK(60000.0, 0.30, 0.7) > jet250);   // lower down, higher threshold
    // a piston engine is less efficient: its threshold is about a kelvin lower than a jet's
    const double prop250 = ContrailThresholdK(25000.0, OverallEfficiency(Propulsion::Prop), 0.7);
    REQUIRE(prop250 < jet250);
    REQUIRE(jet250 - prop250 < 3.0);
}

TEST_CASE("jet fx: the contrail is a cold-air, engine-on effect", "[effects][jetfx]")
{
    REQUIRE(Contrail(0.0f, 1.0f) == Approx(0.0f));
    REQUIRE(Contrail(2000.0f, 1.0f) == Approx(0.0f));
    REQUIRE(Contrail(3000.0f, 1.0f) == Approx(0.0f));
    REQUIRE(Contrail(7000.0f, 1.0f) == Approx(0.0f));
    REQUIRE(Contrail(10000.0f, 1.0f) == Approx(1.0f).margin(0.1f));
    REQUIRE(Contrail(12000.0f, 1.0f) == Approx(1.0f));
    REQUIRE(Contrail(10000.0f, 0.05f) == Approx(0.0f)); // an idling engine leaves none
    REQUIRE(Contrail(9000.0f, 1.0f) > 0.0f);
    REQUIRE(Contrail(9000.0f, 1.0f) < 1.0f);
    // it grows with height
    REQUIRE(Contrail(9500.0f, 1.0f) > Contrail(9000.0f, 1.0f));
}

TEST_CASE("jet fx: propeller aircraft make weaker contrails, high up only", "[effects][jetfx]")
{
    REQUIRE(Contrail(2000.0f, 1.0f, Propulsion::Prop) == Approx(0.0f));
    REQUIRE(Contrail(5000.0f, 1.0f, Propulsion::Prop) == Approx(0.0f));
    REQUIRE(Contrail(10000.0f, 1.0f, Propulsion::Prop) > 0.3f);
    REQUIRE(Contrail(10000.0f, 1.0f, Propulsion::Prop) <= kPropContrailStrength + 1e-4f);
    REQUIRE(Contrail(12000.0f, 1.0f, Propulsion::Prop) == Approx(kPropContrailStrength));
    REQUIRE(Contrail(10000.0f, 1.0f, Propulsion::Prop) < Contrail(10000.0f, 1.0f, Propulsion::Jet));
    REQUIRE(Contrail(10000.0f, 0.05f, Propulsion::Prop) == Approx(0.0f));
    // colder than standard air (winter, high latitude) lowers the ceiling; warmer raises it
    REQUIRE(Contrail(8000.0f, 1.0f, Propulsion::Jet, -8.0f) > Contrail(8000.0f, 1.0f, Propulsion::Jet, 0.0f));
    REQUIRE(Contrail(10000.0f, 1.0f, Propulsion::Jet, +10.0f) < Contrail(10000.0f, 1.0f));
}

TEST_CASE("jet fx: afterburner and class gates", "[effects][jetfx]")
{
    REQUIRE(Afterburner(0.5f, true, true) == Approx(0.0f));
    REQUIRE(Afterburner(1.0f, true, true) == Approx(1.0f));
    REQUIRE(Afterburner(1.0f, false, true) == Approx(0.0f));
    REQUIRE(Afterburner(1.0f, true, false) == Approx(0.0f));
    REQUIRE_FALSE(IsJet(70.0f));   // a propeller plane
    REQUIRE(IsJet(196.0f));        // an A-10 (706 km/h)
    REQUIRE_FALSE(HasBurner(196.0f));
    REQUIRE(HasBurner(300.0f));
}

TEST_CASE("jet fx: load factor", "[effects][jetfx]")
{
    REQUIRE(LoadFactor(0.0f) == Approx(1.0f));
    REQUIRE(LoadFactor(5.0f * 9.80665f) == Approx(6.0f));
    REQUIRE(LoadFactor(1.0e6f) == Approx(12.0f)); // clamped
    REQUIRE(Smooth(5000.0f, 800.0f, 300.0f) == Approx(1.0f)); // reversed edges work
}
