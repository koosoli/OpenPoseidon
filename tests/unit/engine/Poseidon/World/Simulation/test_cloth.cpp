#include <catch2/catch_test_macros.hpp>
#include <Poseidon/World/Simulation/Cloth/ClothObject.h>

#include <cmath>

using namespace Poseidon;

namespace
{
// A 2 x 1 m flag (flag_stozar's 9 x 5 grid) whose pole edge is the model x = 0 column.
void MakeFlag(ClothObject& cloth, Matrix4Val frame)
{
    cloth.Init(9, 5, frame, 0.0f, 0.0f, 0.0f, 2.0f, 1.0f, 0.0f);
}

bool Finite(Vector3Par v)
{
    return std::isfinite(v.X()) && std::isfinite(v.Y()) && std::isfinite(v.Z());
}

void Run(ClothObject& cloth, Matrix4Val frame, Vector3Par wind, float seconds)
{
    for (float t = 0; t < seconds; t += 1.0f / 60.0f)
        cloth.Simulate(frame, 1.0f / 60.0f, wind);
}
} // namespace

TEST_CASE("ClothObject: starts as the authored flat fabric", "[simulation][cloth]")
{
    Matrix4 frame = MIdentity;
    frame.SetPosition(Vector3(10, 5, 20));
    ClothObject cloth;
    MakeFlag(cloth, frame);
    CHECK_FALSE(cloth.Simulated());
    const Vector3 tip = cloth.GetPosition(1, 1);
    CHECK(std::fabs(tip.X() - 12.0f) < 1e-4f);
    CHECK(std::fabs(tip.Y() - 6.0f) < 1e-4f);
    CHECK(std::fabs(tip.Z() - 20.0f) < 1e-4f);
}

TEST_CASE("ClothObject: a cross wind streams the flag downwind, the pole edge stays put", "[simulation][cloth]")
{
    const Matrix4 frame = MIdentity;
    ClothObject cloth;
    MakeFlag(cloth, frame);
    Run(cloth, frame, Vector3(0, 0, 8), 4.0f); // 8 m/s across the flag's plane

    REQUIRE(cloth.Simulated());
    for (int y = 0; y <= 4; y++)
    {
        const Vector3 pole = cloth.GetPosition(0, y / 4.0f);
        CHECK(pole.Distance(Vector3(0, y * 0.25f, 0)) < 1e-4f);
    }
    for (int y = 0; y <= 4; y++)
    {
        for (int x = 0; x <= 8; x++)
        {
            const Vector3 p = cloth.GetPosition(x / 8.0f, y / 4.0f);
            REQUIRE(Finite(p));
            REQUIRE(Finite(cloth.GetNormal(x / 8.0f, y / 4.0f)));
            // tethered: nothing stretches beyond the fabric's reach from its pole knot
            CHECK(p.Distance(cloth.GetPosition(0, y / 4.0f)) <= x * 0.25f * 1.03f + 1e-3f);
        }
    }
    // the free edge has swung round to lie along the wind
    CHECK(cloth.GetPosition(1, 0.5f).Z() > 1.0f);
}

TEST_CASE("ClothObject: the fabric does not come to rest in steady wind", "[simulation][cloth]")
{
    const Matrix4 frame = MIdentity;
    ClothObject cloth;
    MakeFlag(cloth, frame);
    const Vector3 wind(6, 0, 1);
    Run(cloth, frame, wind, 3.0f);
    const Vector3 before = cloth.GetPosition(1, 0.5f);
    Run(cloth, frame, wind, 0.4f);
    CHECK(cloth.GetPosition(1, 0.5f).Distance(before) > 0.02f);
}

TEST_CASE("ClothObject: a paused flag is carried rigidly to where its pole went", "[simulation][cloth]")
{
    Matrix4 frame = MIdentity;
    ClothObject cloth;
    MakeFlag(cloth, frame);
    Run(cloth, frame, Vector3(0, 0, 5), 2.0f);
    const Vector3 tip = cloth.GetPosition(1, 1);

    cloth.Pause();
    frame.SetPosition(Vector3(300, 0, 0)); // far enough to count as a teleport if not paused
    cloth.Simulate(frame, 0.0f, Vector3(0, 0, 5));
    CHECK(cloth.GetPosition(1, 1).Distance(tip + Vector3(300, 0, 0)) < 1e-3f);
}
