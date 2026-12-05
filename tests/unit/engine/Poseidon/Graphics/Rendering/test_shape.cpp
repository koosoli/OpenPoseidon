#include <catch2/catch_test_macros.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Rendering/Shape/ClipShape.hpp>
#include <Poseidon/Graphics/Rendering/Draw/SpecLods.hpp>

#include <algorithm>
#include <cmath>

TEST_CASE("Shape: LODShape default construction", "[Shape]")
{
    LODShape shape;
    REQUIRE(shape.NLevels() == 0);
}

TEST_CASE("clipShape.hpp compiles", "[Shape]")
{
    REQUIRE(true);
}

TEST_CASE("LODShape: FindSpecLevel skips dropped null LOD slots", "[Shape][LOD]")
{
    LODShape lod;
    lod.AddShape(new Shape(), 0.0f);
    lod.AddShape(new Shape(), VIEW_PILOT);

    REQUIRE(lod.FindSpecLevel(VIEW_PILOT) == 1);

    lod.ChangeShape(1, nullptr);

    REQUIRE(lod.FindSpecLevel(VIEW_PILOT) == -1);
    REQUIRE(lod.FindLevel(10.0f) == 0);
}

TEST_CASE("NamedSelection skips invalid face indices when building face offsets", "[Shape][Selection]")
{
    Shape shape;
    Poly face;
    face.Init();
    face.SetN(0);
    shape.AddFace(face);

    VertexIndex selectedFaces[] = {0, 99};
    Poseidon::NamedSelection selection("bad_faces", nullptr, 0, selectedFaces, 2);

    const Poseidon::FaceSelection& offsets = selection.FaceOffsets(&shape);

    REQUIRE(offsets.Size() == 1);
    REQUIRE(offsets[0] == shape.BeginFaces());
}

TEST_CASE("NamedSelection array compaction preserves copied selections", "[Shape][Selection]")
{
    Poseidon::SelInfo selectedPoints[] = {Poseidon::SelInfo(0, 255)};
    VertexIndex selectedFaces[] = {0};

    Poseidon::Foundation::AutoArray<Poseidon::NamedSelection> selections;
    selections.Add(Poseidon::NamedSelection("door", selectedPoints, 1, selectedFaces, 1));
    selections.Add(Poseidon::NamedSelection("window", selectedPoints, 1, selectedFaces, 1));

    selections.Compact();

    REQUIRE(selections.Size() == 2);
    REQUIRE(std::strcmp(selections[0].Name(), "door") == 0);
    REQUIRE(std::strcmp(selections[1].Name(), "window") == 0);
    REQUIRE(selections[0].Faces().Size() == 1);
    REQUIRE(selections[1].Faces().Size() == 1);
}

// ROAD-LOAD: an OFP road piece is one quad over 12-25 m, and the GPU conform pins only its vertices,
// so on a rise the ribbon ran metres under the drawn ground and a whole piece vanished (Everon
// 5258/4035). RoadType now cuts each visual LOD along a grid in model space. Pinned here: the cut
// leaves no edge longer than a cell diagonal, keeps every vertex ClipLandOn (or the conform
// selector drops to rigid and the road floats at its authored height), loses no area, and
// interpolates the texture coordinates linearly.
TEST_CASE("Shape::SplitFacesToGrid cuts a road quad to the grid and keeps it land-pinned", "[Shape][Road]")
{
    using namespace Poseidon;
    Shape shape;
    const ClipFlags land = ClipAll | ClipLandOn;
    const Vector3 up(0, 1, 0);
    // 25 m long (z), 8 m wide (x), u across, v along: u = x / 8, v = z / 25.
    // Built with Resize so the shape carries a full tangent frame and a second uv set, as ODOL roads
    // do: the cut must extend those too (b470bf4 left them short -> a black triangle on Everon).
    shape.Resize(4);
    shape.ResizeUV1(4);
    const Vector3 corners[4] = {Vector3(0, 0, 0), Vector3(8, 0, 0), Vector3(8, 0, 25), Vector3(0, 0, 25)};
    for (int i = 0; i < 4; ++i)
    {
        shape.SetPos(i) = corners[i];
        shape.SetNorm(i) = up;
        shape.SetClip(i, land);
        shape.SetUV(i, corners[i].X() / 8.0f, corners[i].Z() / 25.0f);
        shape.SetUV1(i, corners[i].X() / 4.0f, corners[i].Z() / 5.0f);
        shape.SetTangent(i) = Vector3(1, 0, 0);
        shape.SetBinormal(i) = Vector3(0, 0, 1);
    }
    shape.SetHasTangentFrame(true);
    const int a = 0, b = 1, c = 2, d = 3;
    Poly quad;
    quad.Init();
    quad.SetN(4);
    quad.Set(0, a);
    quad.Set(1, d);
    quad.Set(2, c);
    quad.Set(3, b);
    shape.AddFace(quad);

    const float grid = 3.0f;
    shape.SplitFacesToGrid(MIdentity, grid);

    REQUIRE(shape.NFaces() > 20); // 3 x 9 cells, each cut on its diagonal
    double area = 0.0;
    float longest = 0.0f;
    for (Offset i = shape.BeginFaces(), e = shape.EndFaces(); i < e; shape.NextFace(i))
    {
        const Poly& p = shape.Face(i);
        REQUIRE(p.N() >= 3);
        for (int k = 0; k < p.N(); ++k)
        {
            const Vector3 p0 = shape.Pos(p.GetVertex(k));
            const Vector3 p1 = shape.Pos(p.GetVertex((k + 1) % p.N()));
            longest = std::max(longest, std::hypot(p1.X() - p0.X(), p1.Z() - p0.Z()));
            area += 0.5 * (double(p0.X()) * p1.Z() - double(p1.X()) * p0.Z());
        }
    }
    REQUIRE(longest <= grid * 1.4143f + 1e-3f);
    REQUIRE(std::abs(std::abs(area) - 200.0) < 1e-2);
    for (int v = 0; v < shape.NVertex(); ++v)
    {
        REQUIRE((shape.Clip(v) & ClipLandMask) == ClipLandOn);
        REQUIRE(shape.Pos(v).Y() == 0.0f);
        REQUIRE(std::abs(shape.U(v) - shape.Pos(v).X() / 8.0f) < 1e-4f);
        REQUIRE(std::abs(shape.V(v) - shape.Pos(v).Z() / 25.0f) < 1e-4f);
        REQUIRE(std::abs(shape.UV1(v).u - shape.Pos(v).X() / 4.0f) < 1e-3f);
        REQUIRE(std::abs(shape.UV1(v).v - shape.Pos(v).Z() / 5.0f) < 1e-3f);
        REQUIRE(std::abs(shape.Tangent(v).X() - 1.0f) < 1e-4f);
        REQUIRE(std::abs(shape.Binormal(v).Z() - 1.0f) < 1e-4f);
    }
    REQUIRE(shape.NTangent() == shape.NVertex());
    REQUIRE(shape.NBinormal() == shape.NVertex());
    REQUIRE(shape.NTex1() == shape.NVertex());
}
