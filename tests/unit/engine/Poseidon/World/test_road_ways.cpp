// Ported from svamp3717 (Simon)'s CWR-CE branch feature/osm-style-road-ways-isolated;
// the OpenPoseidon cases (parser, wgpu stock-road route) follow the original ones.
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>
#include <Poseidon/World/Terrain/Roads.hpp>
#include <Poseidon/Graphics/Dummy/TextureDummy.hpp>

using namespace Poseidon;

TEST_CASE("Generated road links use width and terrain-independent proximity", "[World][RoadWays]")
{
    // No P3D shape, roadway LOD or Object is constructed.
    RoadLink road(Vector3(10, 20, 15), Vector3(110, 25, 15), 8.f, nullptr);

    REQUIRE(road.IsWay());
    REQUIRE(road.NConnections() == 2);
    REQUIRE(road.IsInside(Vector3(35, 100, 18), 0.f));
    REQUIRE(road.IsInside(Vector3(35, 0, 21), 2.f));
    REQUIRE_FALSE(road.IsInside(Vector3(35, 20, 21), 0.f));
    REQUIRE_FALSE(road.IsInside(Vector3(130, 20, 15), 0.f));
    REQUIRE(road.GetCenter().X() == Catch::Approx(60.f));
    REQUIRE_FALSE(road.IsLocked());
    road.Lock();
    REQUIRE(road.IsLocked());
    road.Unlock();
    REQUIRE_FALSE(road.IsLocked());
}

TEST_CASE("Generated road links accept multiway junction connections", "[World][RoadWays]")
{
    RoadLink a(Vector3(0, 0, 0), Vector3(20, 0, 0), 6.f, nullptr);
    RoadLink b(Vector3(20, 0, 0), Vector3(20, 0, 20), 6.f, nullptr);
    RoadLink c(Vector3(20, 0, 0), Vector3(20, 0, -20), 6.f, nullptr);

    a.SetConnection(1, &b);
    b.SetConnection(0, &a);
    a.AddConnection(Vector3(20, 0, 0), &c);
    c.AddConnection(Vector3(20, 0, 0), &a);

    REQUIRE(a.NConnections() == 3);
    REQUIRE(a.Connections()[1] == &b);
    REQUIRE(a.Connections()[2] == &c);
    REQUIRE(a.PosConnections()[2].X() == Catch::Approx(20.f));
}

TEST_CASE("Way road contacts retain the donor roadway material", "[World][RoadWays][Surface]")
{
    TextureDummy donorSurface;
    donorSurface.SetRoughness(0.02f);
    donorSurface.SetDustness(0.0f);

    RoadLink road(Vector3(5, 0, 5), Vector3(45, 0, 5), 6.f, &donorSurface);
    REQUIRE(road.WayTexture() == &donorSurface);
    REQUIRE(road.WayTexture()->Roughness() == Catch::Approx(0.02f));
    REQUIRE(road.WayTexture()->Dustness() == Catch::Approx(0.0f));

    // This is an X/Z road footprint query; even a deep land-contact point
    // gets the same roadway texture instead of the terrain's grass texture.
    REQUIRE(road.IsInside(Vector3(20, -2, 6), 0.f));
    REQUIRE_FALSE(road.IsInside(Vector3(20, -2, 10), 0.f));
}

TEST_CASE("Way route strategic sampling keeps actual road bends", "[World][RoadWays][AI]")
{
    RoadPathArray route;
    route.Add(Vector3(0, 0, 0));
    route.Add(Vector3(10, 0, 0));
    route.Add(Vector3(20, 0, 0));
    route.Add(Vector3(20, 0, 10));
    route.Add(Vector3(20, 0, 20));
    route.Add(Vector3(20, 0, 30));

    std::vector<Vector3> goals;
    RoadNet::SampleWayRoute(route, goals);
    REQUIRE(goals.size() >= 3);
    REQUIRE(goals.front().X() == Catch::Approx(0));
    REQUIRE(goals.back().X() == Catch::Approx(20));
    REQUIRE(goals.back().Z() == Catch::Approx(30));

    bool retainedTurn = false;
    for (const Vector3& point : goals)
        if (point.X() == Catch::Approx(20) && point.Z() == Catch::Approx(0))
            retainedTurn = true;
    REQUIRE(retainedTurn); // not a straight line from start to destination
}

TEST_CASE("Way route sampling reduces links on a straight road", "[World][RoadWays][AI]")
{
    RoadPathArray route;
    for (int i = 0; i <= 100; ++i)
        route.Add(Vector3(i * 2.f, 0, 0));

    std::vector<Vector3> goals;
    RoadNet::SampleWayRoute(route, goals);
    REQUIRE(goals.size() < static_cast<size_t>(route.Size()));
    REQUIRE(goals.size() > 5);
    REQUIRE(goals.front().X() == Catch::Approx(0));
    REQUIRE(goals.back().X() == Catch::Approx(200));
}

TEST_CASE("Six-metre operative road sampling follows a gradual bend", "[World][RoadWays][AI]")
{
    // A quarter-circle has no single sharp (>45 degree) vertex, so a
    // corner-only algorithm would incorrectly shortcut across the grass.
    RoadPathArray route;
    constexpr float radius = 20.f;
    for (int i = 0; i <= 40; ++i)
    {
        const float angle = 1.570796327f * static_cast<float>(i) / 40.f;
        route.Add(Vector3(radius * std::cos(angle), 0, radius * std::sin(angle)));
    }
    std::vector<Vector3> goals;
    RoadNet::SampleWayRoute(route, goals, 6.f);
    REQUIRE(goals.size() >= 6);

    for (size_t i = 1; i < goals.size(); ++i)
    {
        Vector3 midpoint = (goals[i - 1] + goals[i]) * 0.5f;
        // A start-to-end chord would dip to 14.14m from the circle centre;
        // six-metre segments remain on the 20m-radius road.
        const float distance = std::sqrt(midpoint.X() * midpoint.X() +
                                         midpoint.Z() * midpoint.Z());
        REQUIRE(distance > 19.f);
    }
}

TEST_CASE("Procedural ways preserve original P3D alpha ordered clamp material", "[World][RoadWays][Rendering]")
{
    // wg_osmways4 road-donors.json describes the donor's original road
    // polygon flag 0x00024102. Copying only the texture discarded these
    // flags, changing colors even with the correct donor P3D.
    constexpr int original = 0x00024102;
    const int flags = RoadNet::WayFaceFlags(original, true, true);
    REQUIRE(flags == (original | NoZWrite));
    REQUIRE((flags & OnSurface) != 0);
    REQUIRE((flags & IsAlpha) != 0);
    REQUIRE((flags & IsAlphaOrdered) != 0);
    REQUIRE((flags & ClampU) != 0);
    REQUIRE((flags & NoClamp) == 0);
    REQUIRE((flags & NoZWrite) != 0);

    // Texture-only .ways entries still use their legacy fallback.
    REQUIRE(RoadNet::WayFaceFlags(0, false, true) == (NoClamp | NoZWrite | IsAlpha));
    REQUIRE(RoadNet::WayFaceFlags(0, false, false) == (NoClamp | NoZWrite));
}

TEST_CASE("Donor road faces cannot inherit hidden or water rendering", "[World][RoadWays][Rendering]")
{
    const int flags = RoadNet::WayFaceFlags(ClampU | OnSurface | IsHidden | IsWater, true, false);
    REQUIRE((flags & ClampU) != 0);
    REQUIRE((flags & OnSurface) != 0);
    REQUIRE((flags & IsHidden) == 0);
    REQUIRE((flags & IsWater) == 0);
}

TEST_CASE("Generated road faces preserve renderer clockwise front winding", "[World][RoadWays][Rendering]")
{
    // The graphics pipeline uses FrontFaceMode::CW, not the sign of
    // Poly::GetNormal (which calculates p2 cross p1). Reversing these
    // indices made every way invisible due to back-face culling.
    Shape mesh;
    mesh.Reserve(4);
    mesh.ReserveFaces(2);
    const Vector3 normal(0, 1, 0);
    mesh.AddVertexFast(Vector3(0, 0, 0), normal, ClipAll, 0, 0);
    mesh.AddVertexFast(Vector3(2, 0, 0), normal, ClipAll, 1, 0);
    mesh.AddVertexFast(Vector3(0, 0, 2), normal, ClipAll, 0, 1);
    mesh.AddVertexFast(Vector3(2, 0, 2), normal, ClipAll, 1, 1);

    Poly face;
    face.Init();
    RoadNet::AddWayQuad(mesh, face, 0, 2);
    REQUIRE(mesh.NFaces() == 2);
    REQUIRE(mesh.FaceIndexed(0).GetVertex(0) == 0);
    REQUIRE(mesh.FaceIndexed(0).GetVertex(1) == 2);
    REQUIRE(mesh.FaceIndexed(0).GetVertex(2) == 1);
    REQUIRE(mesh.FaceIndexed(1).GetVertex(0) == 1);
    REQUIRE(mesh.FaceIndexed(1).GetVertex(1) == 2);
    REQUIRE(mesh.FaceIndexed(1).GetVertex(2) == 3);

    for (int i = 0; i < mesh.NFaces(); ++i)
    {
        const Poly& triangle = mesh.FaceIndexed(i);
        // Poly::GetNormal has the reverse convention to the render frontend,
        // so this negative result is expected for correctly visible faces.
        REQUIRE(triangle.GetNormal(mesh).Y() < 0.f);
        // Texture-only roads without stock donors still use their generic
        // upward fallback. Real stock donors carry downward vertex normals.
        for (int v = 0; v < triangle.N(); ++v)
            REQUIRE(mesh.Norm(triangle.GetVertex(v)).Y() > 0.f);
    }
}

TEST_CASE("Native stock road lighting hemisphere is retained on terrain-following ways", "[World][RoadWays][Rendering]")
{
    // Worldgen's measured stock road donor o\\road\\sil25.p3d carries
    // downward visual normals even though clockwise faces render from above.
    // The previous generator always supplied +Y, leading to a very different
    // light response with the identical sil_new.paa artwork.
    Vector3 terrainUp(-0.1f, 1.f, -0.2f);
    terrainUp.Normalize();
    const Vector3 stock = RoadNet::WayLitNormal(terrainUp, true);
    const Vector3 generic = RoadNet::WayLitNormal(terrainUp, false);
    REQUIRE(stock.Y() < 0.f);
    REQUIRE(generic.Y() > 0.f);
    REQUIRE(stock.X() == Catch::Approx(-generic.X()));
    REQUIRE(stock.Y() == Catch::Approx(-generic.Y()));
    REQUIRE(stock.Z() == Catch::Approx(-generic.Z()));
}

// ---- OpenPoseidon additions -------------------------------------------------------------

TEST_CASE("Road way sidecar parses shared nodes, forward references and comments", "[World][RoadWays][Format]")
{
    const std::string text =
        "# Everon test\n"
        "way 1001 7.5 donor=o\\road\\asf25.p3d 1 2 3   # refers to nodes declared below\n"
        "node 1 100 150\n"
        "node 2 160.5 150\n"
        "node 3 220 180\n"
        "node 4 160.5 200\n"
        "way 1002 6 o\\road\\sil_new.paa 2 4\n";
    std::unordered_map<long long, Vector3> nodes;
    std::vector<RoadWayDefinition> ways;
    REQUIRE(ReadRoadWayDefinitions(text, nodes, ways));
    REQUIRE(nodes.size() == 4);
    REQUIRE(ways.size() == 2);
    REQUIRE(ways[0].width == Catch::Approx(7.5f));
    REQUIRE(ways[0].texture == "donor=o\\road\\asf25.p3d");
    REQUIRE(ways[0].nodes == std::vector<long long>{1, 2, 3});
    REQUIRE(ways[1].nodes == std::vector<long long>{2, 4}); // node 2 is the junction
    REQUIRE(nodes.at(2).X() == Catch::Approx(160.5f));
    REQUIRE(nodes.at(4).Z() == Catch::Approx(200.f));
}

TEST_CASE("Road way sidecar rejects malformed files instead of dropping roads", "[World][RoadWays][Format]")
{
    std::unordered_map<long long, Vector3> nodes;
    std::vector<RoadWayDefinition> ways;
    REQUIRE_FALSE(ReadRoadWayDefinitions("node 1 0 0\nnode 1 5 5\n", nodes, ways)); // duplicate id
    nodes.clear(), ways.clear();
    REQUIRE_FALSE(ReadRoadWayDefinitions("nod 1 0 0\n", nodes, ways)); // typo
    nodes.clear(), ways.clear();
    REQUIRE_FALSE(ReadRoadWayDefinitions("node 1 0 0\nnode 2 9 0\nway 7 0.2 x.paa 1 2\n", nodes, ways)); // width
    nodes.clear(), ways.clear();
    REQUIRE_FALSE(ReadRoadWayDefinitions("node 1 0 0\nway 7 6 x.paa 1\n", nodes, ways)); // one node
    nodes.clear(), ways.clear();
    REQUIRE_FALSE(ReadRoadWayDefinitions("node 1 0 0 9\n", nodes, ways)); // extra field
}

TEST_CASE("wgpu routes generated road faces like stock road models", "[World][RoadWays][Rendering][Wgpu]")
{
    // RoadType (WLD-026): on the GPU-conform backend a road is IsOnSurface, never OnSurface,
    // or it is denied a vertex buffer and drawn through the 2D path.
    constexpr int donor = 0x00024102; // OnSurface | IsAlpha | ClampU | IsAlphaOrdered
    const int face = RoadNet::WayFaceFlags(donor, true, true);
    const int wgpu = RoadNet::WaySurfaceRouting(face, true);
    REQUIRE((wgpu & OnSurface) == 0);
    REQUIRE((wgpu & IsOnSurface) != 0);
    REQUIRE((wgpu & NoShadow) != 0);
    REQUIRE((wgpu & NoZWrite) != 0);
    REQUIRE((wgpu & (IsAlpha | ClampU | IsAlphaOrdered)) == (IsAlpha | ClampU | IsAlphaOrdered));
    // GL33 keeps the original port's flags bit for bit.
    REQUIRE(RoadNet::WaySurfaceRouting(face, false) == face);

    const int spec = RoadNet::WayDrawSpec(OnSurface | IsAlpha, true);
    REQUIRE((spec & OnSurface) == 0);
    REQUIRE((spec & IsOnSurface) != 0);
    REQUIRE(RoadNet::WayDrawSpec(OnSurface | IsAlpha, false) == IsOnSurface);
}

TEST_CASE("wgpu ribbon vertices are pinned ClipLandOn with the stock road normal", "[World][RoadWays][Rendering][Wgpu]")
{
    Vector3 slope(-0.2f, 1.f, 0.1f);
    slope.Normalize();
    Vector3 normal;
    ClipFlags clip = 0;

    // Donor clip word carries ClipLandKeep: the land nibble is REPLACED, as RoadType does.
    RoadNet::WayVertexStyle(true, slope, true, true, ClipFlags(ClipAll | ClipLandKeep), normal, clip);
    REQUIRE((clip & ClipLandMask) == ClipLandOn);
    REQUIRE((clip & ClipAll) == ClipAll);
    // Flat and downward: the GPU mesh builder negates it and the vertex shader tilts it by
    // the terrain gradient, so a pre-tilted normal would be tilted twice.
    REQUIRE(normal.X() == Catch::Approx(0.f));
    REQUIRE(normal.Y() == Catch::Approx(-1.f));
    REQUIRE(normal.Z() == Catch::Approx(0.f));

    // Without GPU conform the original behaviour: donor clip as is, slope-following normal.
    RoadNet::WayVertexStyle(false, slope, false, false, ClipFlags(ClipAll | ClipLandKeep), normal, clip);
    REQUIRE(clip == ClipAll);
    REQUIRE(normal.Y() == Catch::Approx(slope.Y()));
    REQUIRE(normal.X() == Catch::Approx(slope.X()));
}

TEST_CASE("Generated links carry no P3D object and room for junction branches", "[World][RoadWays]")
{
    // Shared-node junctions add slots (ConnectWayJunctions); the capacity is what makes a 3+ way
    // junction representable without junction P3Ds.
    RoadLink a(Vector3(0, 0, 0), Vector3(10, 0, 0), 6.f, nullptr);
    REQUIRE(a.MaxConnections() >= 4);
    REQUIRE(a.IsWay());
    REQUIRE(a.GetObject() == nullptr);
}

namespace
{
// A3-ROADS fixtures: a minimal ESRI PolyLine shapefile and its dBASE table, built in memory.
void PutBE(std::string& s, int32_t v)
{
    for (int i = 3; i >= 0; --i)
        s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void PutLE(std::string& s, int32_t v)
{
    for (int i = 0; i < 4; ++i)
        s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
void PutF64(std::string& s, double d)
{
    uint64_t v;
    std::memcpy(&v, &d, sizeof(v));
    for (int i = 0; i < 8; ++i)
        s.push_back(static_cast<char>((v >> (8 * i)) & 0xff));
}
std::string MakeShp(const std::vector<std::vector<std::pair<double, double>>>& lines)
{
    std::string body;
    int n = 1;
    for (const auto& line : lines)
    {
        std::string c;
        PutLE(c, 3);
        for (int i = 0; i < 4; ++i)
            PutF64(c, 0.0);
        PutLE(c, 1);
        PutLE(c, static_cast<int32_t>(line.size()));
        PutLE(c, 0);
        for (const auto& p : line)
        {
            PutF64(c, p.first);
            PutF64(c, p.second);
        }
        PutBE(body, n++);
        PutBE(body, static_cast<int32_t>(c.size() / 2));
        body += c;
    }
    std::string h;
    PutBE(h, 9994);
    h.append(20, '\0');
    PutBE(h, static_cast<int32_t>((100 + body.size()) / 2));
    PutLE(h, 1000);
    PutLE(h, 3);
    h.append(64, '\0');
    return h + body;
}
std::string MakeDbf(const std::vector<int>& ids)
{
    // Two fields, the way Terrain Builder writes them: __LAYER (C 10) then ID (N 6).
    std::string d(32, '\0');
    const int headerLen = 32 + 2 * 32 + 1, recordLen = 1 + 10 + 6;
    d[0] = 3;
    d[4] = static_cast<char>(ids.size());
    d[8] = static_cast<char>(headerLen & 0xff);
    d[9] = static_cast<char>(headerLen >> 8);
    d[10] = static_cast<char>(recordLen);
    const auto field = [&d](const char* name, char type, int len)
    {
        std::string f(32, '\0');
        std::memcpy(f.data(), name, std::strlen(name));
        f[11] = type;
        f[16] = static_cast<char>(len);
        d += f;
    };
    field("__LAYER", 'C', 10);
    field("ID", 'N', 6);
    d.push_back(0x0D);
    for (int id : ids)
    {
        char rec[32];
        std::snprintf(rec, sizeof(rec), " %-10s%6d", "Roads", id);
        d.append(rec, recordLen);
    }
    return d;
}
const char* kRoadsLib = R"(class RoadTypesLibrary
{
    class Road0001 { width = 14; mainStrTex = "a3\roads_f\roads_ae\data\surf_roadtarmac_highway_ca.paa"; mainMat = "a3\roads_f\roads_ae\data\surf_roadtarmac_highway.rvmat"; map = "main road"; };
    class Road0003
    {
	 width = 10;
     mainStrTex      = "a3\roads_f\roads_ae\data\surf_roaddirt_road_ca.paa";  // lowercase!
     mainMat         = "a3\roads_f\roads_ae\data\surf_roaddirt_road.rvmat";
    };
};)";
} // namespace

TEST_CASE("A3 RoadsLib maps road type numbers to width and texture", "[World][RoadWays][A3Roads]")
{
    const auto types = ReadArmaRoadsLib(kRoadsLib);
    REQUIRE(types.size() == 2);
    REQUIRE(types.at(1).width == Catch::Approx(14.f));
    REQUIRE(types.at(3).width == Catch::Approx(10.f));
    REQUIRE(types.at(3).texture == R"(a3\roads_f\roads_ae\data\surf_roaddirt_road_ca.paa)");
    REQUIRE(types.at(1).material == R"(a3\roads_f\roads_ae\data\surf_roadtarmac_highway.rvmat)");
}

TEST_CASE("A3 road shapefile becomes ways with shared junction nodes", "[World][RoadWays][A3Roads]")
{
    // Terrain Builder's 200 000 m false easting; a junction at (1000, 500) shared by both lines; a third
    // line of an unknown type is skipped.
    const std::string shp = MakeShp({{{201000.0, 500.0}, {201050.0, 500.0}, {201100.0, 520.0}},
                                     {{201000.0, 500.0}, {201000.0, 600.0}},
                                     {{201200.0, 100.0}, {201300.0, 100.0}}});
    const std::string dbf = MakeDbf({1, 3, 7});
    std::unordered_map<long long, Vector3> nodes;
    std::vector<RoadWayDefinition> ways;
    ArmaRoadShapeStats stats;
    REQUIRE(ReadArmaRoadShapefile(shp, dbf, kRoadsLib, 8192.f, nodes, ways, stats));
    REQUIRE(stats.records == 3);
    REQUIRE(stats.skipped == 1);
    REQUIRE(stats.originX == Catch::Approx(200000.f));
    REQUIRE(stats.originZ == Catch::Approx(0.f));
    REQUIRE(ways.size() == 2);
    REQUIRE(nodes.size() == 4); // the junction point is one node
    REQUIRE(ways[0].width == Catch::Approx(14.f));
    REQUIRE(ways[1].width == Catch::Approx(10.f));
    REQUIRE(ways[0].nodes.front() == ways[1].nodes.front());
    const Vector3 first = nodes.at(ways[0].nodes.front());
    REQUIRE(first.X() == Catch::Approx(1000.f));
    REQUIRE(first.Z() == Catch::Approx(500.f));
    REQUIRE(ways[1].texture == R"(a3\roads_f\roads_ae\data\surf_roaddirt_road_ca.paa)");
}

TEST_CASE("A3 road shapefile splits long polylines and stops at the map edge", "[World][RoadWays][A3Roads]")
{
    std::vector<std::pair<double, double>> line;
    for (int i = 0; i <= 600; ++i)
        line.emplace_back(10.0 + i * 10.0, 50.0); // 6 km, 601 points, runs past an 4 km world
    std::unordered_map<long long, Vector3> nodes;
    std::vector<RoadWayDefinition> ways;
    ArmaRoadShapeStats stats;
    REQUIRE(ReadArmaRoadShapefile(MakeShp({line}), MakeDbf({1}), kRoadsLib, 4000.f, nodes, ways, stats));
    REQUIRE(stats.originX == Catch::Approx(0.f));
    REQUIRE(stats.pointsOutside > 0);
    REQUIRE(ways.size() >= 2);
    for (size_t i = 0; i < ways.size(); ++i)
    {
        REQUIRE(ways[i].nodes.size() <= 256);
        if (i > 0) // consecutive pieces of one polyline share their boundary node
            REQUIRE(ways[i].nodes.front() == ways[i - 1].nodes.back());
    }
}
