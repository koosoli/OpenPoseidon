// PoseidonTools `model convert` (MLOD -> ODOL v7) must give the picture the MLOD gives.
//
// 2026-11-09, the Fab tunnel (456 MLOD parts, 78 materials) converted to ODOL: signs missing, a yellow
// pipe grey, a switch cabinet striped, and the big roadway LODs failing on load with an LZW checksum.
// Causes, each pinned below:
//   - section bounds were written as 64-bit in-memory face offsets, while every ODOL v7 reader walks
//     them in the 2001 x86 face layout (16 bytes a triangle, not 32), so each section drew the faces
//     of its neighbours and the last ones (alpha) none;
//   - a LOD past 32767 vertices was written truncated, with an array count left without its data;
//   - the textures' alpha flags were lost when the texture files were not found.
//
// The model is synthetic, written here byte for byte as SP3X (the encoding the Fab parts use): two
// opaque textures, points shared by faces with different UVs, one alpha face, one big LOD inside the
// 16-bit limit, and -- separately -- one LOD over it. It is read the way the game reads it
// (LoadMlodLikeGame), written as ODOL, and read back BOTH ways an ODOL is read: the game's canonical
// route (ModelCache + ShapeAdapter) and LODShape::LoadOptimized. Per LOD the face count, per face the
// texture of the face and of the section that draws it, and per face corner position and UV must
// agree (1e-4).
#include <catch2/catch_test_macros.hpp>

#include <Poseidon/Core/Data3D.h>
#include <Poseidon/Graphics/Dummy/TextBankDummy.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>
#include <Poseidon/Graphics/Rendering/Shape/ShapeOdolExport.hpp>
#include <Poseidon/Graphics/Textures/Image.hpp>
#include <Poseidon/Graphics/Textures/PAAEncoder.hpp>
#include <Poseidon/IO/Streams/QStream.hpp>
#include <Poseidon/World/Model/ModelCache.hpp>
#include <Poseidon/World/Model/ShapeAdapter.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <vector>

namespace
{
namespace fs = std::filesystem;

// The wire records of an SP3X LOD (Data3D.h, pack 4). Written field by field so the file is the
// format, not this build's struct layout; the asserts tie the two together.
static_assert(sizeof(Poseidon::DataHeaderEx) == 28, "SP3X header");
static_assert(sizeof(Poseidon::DataPointEx) == 16, "SP3X point");
static_assert(sizeof(Poseidon::DataFaceEx) == 104, "SP3X face");

constexpr const char* kTexA = "op_odolrt\\wall_a.pac"; // .pac: not alpha-ordered, sorted by texture
constexpr const char* kTexB = "op_odolrt\\pipe_b.pac";
constexpr const char* kTexSign = "op_odolrt\\sign_ca.paa"; // ARGB4444 with alpha: IsAlpha, drawn last

struct Corner
{
    int point;
    float u, v;
};

struct Face
{
    std::string texture;
    std::vector<Corner> corners; // 3 or 4
};

struct Lod
{
    float resolution = 1.0f;
    std::vector<std::array<float, 3>> points;
    std::vector<Face> faces;
};

class Writer
{
  public:
    template <class T>
    void Put(const T& v)
    {
        const char* p = reinterpret_cast<const char*>(&v);
        _bytes.insert(_bytes.end(), p, p + sizeof(T));
    }
    void PutChars(const char* s, size_t width)
    {
        std::vector<char> field(width, 0);
        std::memcpy(field.data(), s, std::min(width - 1, std::strlen(s)));
        _bytes.insert(_bytes.end(), field.begin(), field.end());
    }
    const std::vector<char>& Bytes() const { return _bytes; }

  private:
    std::vector<char> _bytes;
};

std::vector<char> WriteSp3x(const std::vector<Lod>& lods)
{
    Writer f;
    f.Put<char>('M'), f.Put<char>('L'), f.Put<char>('O'), f.Put<char>('D');
    f.Put<int32_t>(0x101);
    f.Put<int32_t>(static_cast<int32_t>(lods.size()));
    for (const Lod& lod : lods)
    {
        f.Put<char>('S'), f.Put<char>('P'), f.Put<char>('3'), f.Put<char>('X');
        f.Put<int32_t>(28);    // headSize
        f.Put<int32_t>(0x100); // version
        f.Put<int32_t>(static_cast<int32_t>(lod.points.size()));
        f.Put<int32_t>(1); // one normal for all
        f.Put<int32_t>(static_cast<int32_t>(lod.faces.size()));
        f.Put<int32_t>(0); // flags
        for (const auto& p : lod.points)
        {
            f.Put<float>(p[0]), f.Put<float>(p[1]), f.Put<float>(p[2]);
            f.Put<int32_t>(0);
        }
        f.Put<float>(0.0f), f.Put<float>(0.0f), f.Put<float>(-1.0f);
        for (const Face& face : lod.faces)
        {
            f.PutChars(face.texture.c_str(), 32);
            f.Put<int32_t>(static_cast<int32_t>(face.corners.size()));
            for (int c = 0; c < 4; ++c)
            {
                const Corner corner = c < static_cast<int>(face.corners.size()) ? face.corners[c] : Corner{0, 0, 0};
                f.Put<int32_t>(corner.point);
                f.Put<int32_t>(0);
                f.Put<float>(corner.u);
                f.Put<float>(corner.v);
            }
            f.Put<int32_t>(0); // face flags
        }
        f.Put<char>('T'), f.Put<char>('A'), f.Put<char>('G'), f.Put<char>('G');
        f.PutChars("#EndOfFile#", 64);
        f.Put<int32_t>(0);
        f.Put<float>(lod.resolution);
    }
    return f.Bytes();
}

// Two opaque quads sharing an edge with different UVs on it, the alpha triangle, and a second quad of
// the first texture after the second one (so sorting into sections moves faces).
Lod SmallLod()
{
    Lod lod;
    lod.resolution = 1.0f;
    lod.points = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0},    {0, 1, 0}, {2, 0, 0}, {2, 1, 0},
                  {0, 0, 1}, {1, 0, 1}, {0.5f, 1, 1}, {3, 0, 0}, {3, 1, 0}};
    lod.faces.push_back({kTexA, {{0, 0.0f, 0.0f}, {1, 1.0f, 0.0f}, {2, 1.0f, 1.0f}, {3, 0.0f, 1.0f}}});
    lod.faces.push_back({kTexB, {{1, 0.25f, 0.5f}, {4, 0.75f, 0.5f}, {5, 0.75f, 0.9f}, {2, 0.25f, 0.9f}}});
    lod.faces.push_back({kTexSign, {{6, 0.1f, 0.2f}, {7, 0.9f, 0.2f}, {8, 0.5f, 0.95f}}});
    lod.faces.push_back({kTexA, {{4, 0.0f, 0.0f}, {9, 2.0f, 0.0f}, {10, 2.0f, 1.0f}, {5, 0.0f, 1.0f}}});
    return lod;
}

// `triangles` triangles with their own three points each: 3 x triangles vertices after the load.
Lod BigLod(float resolution, int triangles)
{
    Lod lod;
    lod.resolution = resolution;
    for (int t = 0; t < triangles; ++t)
    {
        // Spaced by 2 so no two triangles share a position: every point stays its own vertex.
        const float x = 2.0f * static_cast<float>(t % 200);
        const float z = 2.0f * static_cast<float>(t / 200);
        const int base = static_cast<int>(lod.points.size());
        lod.points.push_back({x, 0.0f, z});
        lod.points.push_back({x + 1.0f, 0.0f, z});
        lod.points.push_back({x, 0.0f, z + 1.0f});
        const float u = static_cast<float>(t % 97) / 97.0f;
        lod.faces.push_back(
            {(t % 3) ? kTexA : kTexB, {{base, u, 0.0f}, {base + 1, u + 0.01f, 0.0f}, {base + 2, u, 0.01f}}});
    }
    return lod;
}

struct TempDir
{
    fs::path path;
    TempDir()
    {
        std::random_device rd;
        path = fs::temp_directory_path() / ("odol-roundtrip-" + std::to_string(rd()));
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
        Poseidon::TextBankDummy::SetSourceResolver({});
    }
};

void WriteBytes(const fs::path& path, const std::vector<char>& bytes)
{
    std::ofstream out(path, std::ios::binary);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

// The texture files lie in `dir` under their base names, as the tool's --texroot finds them.
void ResolveTexturesFrom(const fs::path& dir)
{
    Poseidon::TextBankDummy::SetSourceResolver(
        [dir](const char* name) -> std::string
        {
            std::string s(name);
            const size_t slash = s.find_last_of("\\/");
            const fs::path file = dir / (slash == std::string::npos ? s : s.substr(slash + 1));
            std::error_code ec;
            return fs::exists(file, ec) ? file.string() : std::string();
        });
}

std::string Norm(const Poseidon::Texture* texture)
{
    if (!texture || !texture->Name())
        return {};
    std::string s(texture->Name());
    while (!s.empty() && (s.front() == '\\' || s.front() == '/'))
        s.erase(s.begin());
    for (char& c : s)
        c = c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// The texture the renderer uses for the face at `o`: its section's.
std::string DrawnTexture(const Poseidon::Shape& lod, Offset o)
{
    for (int s = 0; s < lod.NSections(); ++s)
    {
        const Poseidon::ShapeSection& sec = lod.GetSection(s);
        if (sec.beg <= o && o < sec.end)
            return Norm(sec.properties.GetTexture());
    }
    return "<no section>";
}

void RequireSameModel(const Poseidon::LODShape& ref, const Poseidon::LODShape& got, const char* route)
{
    INFO("read back through " << route);
    REQUIRE(got.NLevels() == ref.NLevels());
    for (int l = 0; l < ref.NLevels(); ++l)
    {
        INFO("LOD " << l);
        const Poseidon::Shape* a = ref.Level(l);
        const Poseidon::Shape* b = got.Level(l);
        REQUIRE(a != nullptr);
        REQUIRE(b != nullptr);
        REQUIRE(b->NFaces() == a->NFaces());
        REQUIRE(b->NSections() > 0);
        Offset oa = a->BeginFaces();
        Offset ob = b->BeginFaces();
        for (int face = 0; face < a->NFaces(); ++face, a->NextFace(oa), b->NextFace(ob))
        {
            INFO("face " << face);
            const Poseidon::Poly& pa = a->Face(oa);
            const Poseidon::Poly& pb = b->Face(ob);
            REQUIRE(pb.N() == pa.N());
            REQUIRE(Norm(pb.GetTexture()) == Norm(pa.GetTexture()));
            REQUIRE(DrawnTexture(*b, ob) == DrawnTexture(*a, oa));
            REQUIRE(DrawnTexture(*b, ob) == Norm(pb.GetTexture()));
            REQUIRE((pb.Special() & ::IsAlpha) == (pa.Special() & ::IsAlpha));
            for (int c = 0; c < pa.N(); ++c)
            {
                INFO("corner " << c);
                const int va = pa.GetVertex(c);
                const int vb = pb.GetVertex(c);
                for (int k = 0; k < 3; ++k)
                    REQUIRE(std::fabs(b->Pos(vb)[k] - a->Pos(va)[k]) <= 1e-4f);
                REQUIRE(std::fabs(b->U(vb) - a->U(va)) <= 1e-4f);
                REQUIRE(std::fabs(b->V(vb) - a->V(va)) <= 1e-4f);
            }
        }
    }
}
} // namespace

TEST_CASE("ODOL v7 convert: the compiled model draws like its MLOD", "[Shape][odol][convert]")
{
    TempDir dir;
    // The alpha texture exists (ARGB4444, half transparent); the opaque ones are only names.
    std::vector<uint8_t> rgba(8 * 8 * 4, 200);
    for (size_t i = 3; i < rgba.size(); i += 4)
        rgba[i] = 128;
    REQUIRE(Poseidon::PAAEncoder::WritePAA((dir.path / "sign_ca.paa").string(), Poseidon::Image::FromRGBA(8, 8, rgba),
                                           Poseidon::PixelFormat::ARGB4444));
    ResolveTexturesFrom(dir.path);

    const fs::path mlodPath = dir.path / "odol_roundtrip.p3d";
    // A big LOD inside the limit (30000 vertices) keeps the LZSS blocks large.
    WriteBytes(mlodPath, WriteSp3x({SmallLod(), BigLod(2.0f, 10000)}));

    std::string error;
    std::unique_ptr<Poseidon::LODShapeWithShadow> mlod(Poseidon::LoadMlodLikeGame(mlodPath.string(), &error));
    INFO(error);
    REQUIRE(mlod != nullptr);
    REQUIRE(mlod->NLevels() == 2);

    {
        // What the MLOD itself draws: the shared edge split into vertices of their own UVs, and the
        // alpha face found by its texture's header and drawn last.
        const Poseidon::Shape* lod = mlod->Level(0);
        REQUIRE(lod->NFaces() == 4);
        REQUIRE(lod->NVertex() >= 4 + 4 + 3 + 4); // 11 points; shared ones split by UV
        Offset last = lod->BeginFaces();
        for (Offset o = lod->BeginFaces(); o < lod->EndFaces(); lod->NextFace(o))
            last = o;
        REQUIRE(Norm(lod->Face(last).GetTexture()) == kTexSign);
        REQUIRE((lod->Face(last).Special() & ::IsAlpha) != 0);
        REQUIRE(mlod->Level(1)->NVertex() == 30000);
    }

    REQUIRE(Poseidon::CheckOdolV7Limits(*mlod).empty());
    QOStream out;
    REQUIRE(mlod->SaveOptimized(out));
    const std::vector<char> odol(out.str(), out.str() + out.pcount());
    REQUIRE(odol.size() > 8);
    REQUIRE(std::memcmp(odol.data(), "ODOL", 4) == 0);

    SECTION("the game's route: ModelCache + ShapeAdapter")
    {
        std::string parseError;
        const auto model =
            Poseidon::ModelCache::LoadOwnedBytes(odol.data(), odol.size(), "op_odolrt\\odol_roundtrip.p3d", parseError);
        INFO(parseError);
        REQUIRE(model != nullptr);
        std::unique_ptr<Poseidon::LODShapeWithShadow> back(
            Poseidon::Model::ShapeAdapter::convertToLODShape(*model, false));
        REQUIRE(back != nullptr);
        RequireSameModel(*mlod, *back, "ModelCache + ShapeAdapter");
    }

    SECTION("an ODOL without a section table, read the game's way")
    {
        // Model::compile makes the sections of such a file, in faces; the adapter walked them as v7 byte
        // offsets, so past the first material boundary faces took the wrong section's texture. Same
        // model, its section tables dropped before the save: it must still draw face for face like the MLOD.
        std::unique_ptr<Poseidon::LODShapeWithShadow> bare(Poseidon::LoadMlodLikeGame(mlodPath.string(), &error));
        REQUIRE(bare != nullptr);
        for (int l = 0; l < bare->NLevels(); ++l)
        {
            bare->Level(l)->Faces().SetSections(nullptr, 0);
            REQUIRE(bare->Level(l)->NSections() == 0);
        }
        QOStream bareOut;
        REQUIRE(bare->SaveOptimized(bareOut));
        const std::vector<char> bareOdol(bareOut.str(), bareOut.str() + bareOut.pcount());

        std::string parseError;
        const auto model = Poseidon::ModelCache::LoadOwnedBytes(bareOdol.data(), bareOdol.size(),
                                                                "op_odolrt\\odol_nosections.p3d", parseError);
        INFO(parseError);
        REQUIRE(model != nullptr);
        // more than one material in the first LOD, so a wrong boundary would show
        REQUIRE(model->lodLevels[0].mesh.sections.size() >= 2);
        std::unique_ptr<Poseidon::LODShapeWithShadow> back(
            Poseidon::Model::ShapeAdapter::convertToLODShape(*model, false));
        REQUIRE(back != nullptr);
        RequireSameModel(*mlod, *back, "ModelCache + ShapeAdapter, no section table in the file");
    }

    SECTION("LODShape::LoadOptimized")
    {
        QIStream in(odol.data(), static_cast<int>(odol.size()));
        std::unique_ptr<Poseidon::LODShapeWithShadow> back(new Poseidon::LODShapeWithShadow());
        REQUIRE(back->LoadOptimized(in));
        RequireSameModel(*mlod, *back, "LODShape::LoadOptimized");
    }
}

TEST_CASE("ODOL v7 convert: a LOD past 32767 vertices is refused, not truncated", "[Shape][odol][convert]")
{
    TempDir dir;
    const fs::path mlodPath = dir.path / "odol_too_big.p3d";
    WriteBytes(mlodPath, WriteSp3x({SmallLod(), BigLod(3.0f, 11000)})); // 33000 vertices in LOD 1

    std::string error;
    std::unique_ptr<Poseidon::LODShapeWithShadow> mlod(Poseidon::LoadMlodLikeGame(mlodPath.string(), &error));
    INFO(error);
    REQUIRE(mlod != nullptr);
    REQUIRE(mlod->Level(1)->NVertex() == 33000);

    const std::vector<std::string> issues = Poseidon::CheckOdolV7Limits(*mlod);
    REQUIRE(issues.size() >= 1);
    REQUIRE(issues.front().find("LOD 1") != std::string::npos);
    REQUIRE(issues.front().find("33000 vertices") != std::string::npos);

    // The writer itself refuses it too (a caller that skipped the check gets false, not a file).
    QOStream out;
    REQUIRE_FALSE(mlod->SaveOptimized(out));
}

TEST_CASE("ODOL v7 LZSS: large arrays survive the round trip", "[Shape][odol][lzss]")
{
    // The roadway LODs' "LZW checksum" was the count-without-payload above, not the codec -- this keeps
    // it that way for arrays of the size those LODs have (several MB, compressible and not).
    std::vector<char> data(3 * 1024 * 1024 + 17);
    std::mt19937 rng(7);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = (i / 4096) % 2 ? static_cast<char>(rng()) : static_cast<char>((i * 7) & 0x3f);

    QOStream out;
    Poseidon::SSCompress encoder;
    encoder.Encode(out, data.data(), static_cast<long>(data.size()));
    QIStream in(out.str(), out.pcount());
    std::vector<char> back(data.size());
    Poseidon::SSCompress decoder;
    REQUIRE(decoder.Decode(back.data(), static_cast<long>(back.size()), in));
    REQUIRE(back == data);
}
