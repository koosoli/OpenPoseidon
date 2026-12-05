// Arma 3's forceWeatherChange (GameStateExtA3.cpp -> World::ForceWeatherChange -> Weather::ForceRain): a rain set to
// arrive over time (`600 setRain 0.8`) is there at once; the overcast-driven rain of OFP is left alone.

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>

#include <Poseidon/World/Terrain/Landscape.hpp>

using Catch::Approx;
using Poseidon::Weather;

TEST_CASE("forceWeatherChange brings scripted rain to its wanted density", "[weather][arma3]")
{
    Weather weather;
    REQUIRE(weather.RainDensity() == Approx(0.0f));
    weather.SetRain(0.8f, 600.0f);
    CHECK(weather.RainDensity() == Approx(0.0f)); // still on its way
    CHECK(weather.RainDensityWanted() == Approx(0.8f));
    weather.ForceRain();
    CHECK(weather.RainDensity() == Approx(0.8f));
    CHECK(weather.IsRainScripted());
}

TEST_CASE("forceWeatherChange leaves unscripted rain to the overcast", "[weather][arma3]")
{
    Weather weather;
    weather.ForceRain();
    CHECK(weather.RainDensity() == Approx(0.0f));
    CHECK_FALSE(weather.IsRainScripted());
}
