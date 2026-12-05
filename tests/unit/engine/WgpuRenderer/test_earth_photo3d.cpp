// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
// EarthPhoto3D's pure parts on SYNTHETIC data (no Google data is committed; the Map Tiles API terms do not allow
// redistributing tiles): tileset parsing with session passing, URL resolution and key placement, WGS84
// conversions, the oriented box, and a GLB built here (y-up node matrix, u16 indices, an embedded PNG) decoded
// and placed in our local frame. Run by scripts/Test-EarthPhoto3D.ps1.
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image.h>
#include <stb_image_write.h>

#include "WgpuRenderer/EarthPhoto3D.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using Photo = Poseidon::EarthPhoto3D;

#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #x);                                         \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (0)

// wgpu_renderer.dll entry points the runtime part references; the pure parts tested here never call them
extern "C" {
WgrMesh wgr_mesh_create(WgrRenderer*, WgrSlice<WgrMeshVertex>, WgrSlice<uint32_t>) { return 0; }
void wgr_mesh_destroy(WgrRenderer*, WgrMesh) {}
WgrTexture wgr_texture_create(WgrRenderer*, uint32_t, uint32_t, int32_t, uint32_t, uint32_t, const uint8_t*, uint32_t) { return 0; }
void wgr_texture_destroy(WgrRenderer*, WgrTexture) {}
}

namespace
{
void Append(std::vector<uint8_t>& b, const void* p, size_t n)
{
    b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
}
void Pad(std::vector<uint8_t>& b, uint8_t with)
{
    while (b.size() % 4)
        b.push_back(with);
}
void PngWriter(void* context, void* data, int size)
{
    Append(*static_cast<std::vector<uint8_t>*>(context), data, size_t(size));
}
} // namespace

int main()
{
    // --- URLs: session passing and the key, never in the path we log
    CHECK(Photo::SessionOf("/v1/3dtiles/datasets/x/files/a.json?session=ABC&foo=1") == "ABC");
    CHECK(Photo::SessionOf("/a.glb?foo=1").empty());
    CHECK(Photo::Resolve("/v1/3dtiles/root.json", "/v1/3dtiles/datasets/CgA/files/x.json?session=S1", "") ==
          "/v1/3dtiles/datasets/CgA/files/x.json?session=S1");
    CHECK(Photo::Resolve("/v1/3dtiles/datasets/CgA/files/x.json?session=S1", "y.glb", "S1") ==
          "/v1/3dtiles/datasets/CgA/files/y.glb?session=S1");
    CHECK(Photo::Resolve("/d/x.json", "https://tile.googleapis.com/d/z.glb", "S") == "/d/z.glb?session=S");
    CHECK(Photo::WithKey("/a.glb?session=S", "K") == "/a.glb?session=S&key=K");
    CHECK(Photo::WithKey("/v1/3dtiles/root.json", "K") == "/v1/3dtiles/root.json?key=K");

    // --- WGS84 round trip at San Francisco (FableFlight's test place)
    double e[3], lat, lon, h;
    Photo::GeodeticToEcef(37.7946, -122.3999, 25.0, e);
    Photo::EcefToGeodetic(e, lat, lon, h);
    CHECK(std::abs(lat - 37.7946) < 1e-8 && std::abs(lon + 122.3999) < 1e-8 && std::abs(h - 25.0) < 1e-3);
    CHECK(std::abs(std::hypot(e[0], e[1], e[2]) - 6370000.0) < 10000.0);

    // --- tileset: box, error, content kinds, children, session carried down
    const std::string tileset = R"({"asset":{"version":"1.0"},"root":{
        "boundingVolume":{"box":[0,0,6378137, 100,0,0, 0,100,0, 0,0,50]},"geometricError":1e6,
        "children":[
          {"boundingVolume":{"box":[0,0,6378137, 50,0,0, 0,50,0, 0,0,20]},"geometricError":10,
           "content":{"uri":"/v1/3dtiles/datasets/CgA/files/a.glb"}},
          {"boundingVolume":{"box":[0,0,6378137, 50,0,0, 0,50,0, 0,0,20]},"geometricError":10,
           "content":{"uri":"b.json"}}]}})";
    Photo::ParsedNode root;
    CHECK(Photo::ParseTileset(tileset, "/v1/3dtiles/datasets/CgA/files/root.json?session=SESS", root));
    CHECK(root.content.empty() && root.children.size() == 2 && root.error == 1e6);
    CHECK(root.children[0].content == "/v1/3dtiles/datasets/CgA/files/a.glb?session=SESS" && !root.children[0].json);
    CHECK(root.children[1].content == "/v1/3dtiles/datasets/CgA/files/b.json?session=SESS" && root.children[1].json);
    const double inside[3] = {10, 10, 6378137 + 5}, above[3] = {0, 0, 6378137 + 150};
    CHECK(root.box.Distance(inside) == 0.0 && std::abs(root.box.Distance(above) - 100.0) < 1e-6);
    CHECK(!Photo::ParseTileset("{\"root\":{}}", "/x.json", root));

    // --- a GLB: one triangle 10 m across, y-up, placed by a node translation at SF; a 2x2 PNG base colour
    double centre[3];
    Photo::GeodeticToEcef(37.7946, -122.3999, 0.0, centre);
    std::vector<uint8_t> bin;
    const float pos[9] = {0, 0, 0, 10, 0, 0, 0, 0, -10}; // y-up: -z is ECEF +y
    const float uv[6] = {0, 0, 1, 0, 0, 1};
    const uint16_t idx[3] = {0, 1, 2};
    Append(bin, pos, sizeof(pos));
    Append(bin, uv, sizeof(uv));
    Append(bin, idx, sizeof(idx));
    Pad(bin, 0);
    const size_t imageOffset = bin.size();
    const uint8_t pixels[16] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    std::vector<uint8_t> png;
    stbi_write_png_to_func(PngWriter, &png, 2, 2, 4, pixels, 8);
    Append(bin, png.data(), png.size());
    Pad(bin, 0);
    // glTF y-up -> ECEF z-up happens in the decoder; the node translation is given in glTF's frame: (x, z, -y)
    char json[2048];
    std::snprintf(json, sizeof(json), R"({"asset":{"version":"2.0","copyright":"Data SIO, NOAA; Landsat / Copernicus"},
      "scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0,"translation":[%.6f,%.6f,%.6f]}],
      "meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,"material":0}]}],
      "materials":[{"pbrMetallicRoughness":{"baseColorTexture":{"index":0}}}],"textures":[{"source":0}],
      "images":[{"bufferView":3,"mimeType":"image/png"}],
      "accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3"},
                   {"bufferView":1,"componentType":5126,"count":3,"type":"VEC2"},
                   {"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}],
      "bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":24},
                     {"buffer":0,"byteOffset":60,"byteLength":6},{"buffer":0,"byteOffset":%zu,"byteLength":%zu}],
      "buffers":[{"byteLength":%zu}]})",
                  centre[0], centre[2], -centre[1], imageOffset, png.size(), bin.size());
    std::string j = json;
    while (j.size() % 4)
        j += ' ';
    std::vector<uint8_t> glb;
    const uint32_t magic = 0x46546C67, version = 2, total = uint32_t(12 + 8 + j.size() + 8 + bin.size());
    const uint32_t jsonLen = uint32_t(j.size()), jsonType = 0x4E4F534A, binLen = uint32_t(bin.size()), binType = 0x004E4942;
    Append(glb, &magic, 4);
    Append(glb, &version, 4);
    Append(glb, &total, 4);
    Append(glb, &jsonLen, 4);
    Append(glb, &jsonType, 4);
    Append(glb, j.data(), j.size());
    Append(glb, &binLen, 4);
    Append(glb, &binType, 4);
    Append(glb, bin.data(), bin.size());

    Photo::Decoded decoded;
    std::string error;
    CHECK(Photo::DecodeGlb(glb.data(), glb.size(), decoded, error));
    CHECK(decoded.copyright == "Data SIO, NOAA; Landsat / Copernicus");
    CHECK(decoded.parts.size() == 1);
    const auto& part = decoded.parts[0];
    CHECK(part.indices.size() == 3 && part.ecef.size() == 9 && part.width == 2 && part.height == 2 && part.rgba[0] == 255);
    // vertex 0 sits on the centre; vertex 1 is 10 m along ECEF x, vertex 2 10 m along ECEF +y (glTF -z)
    CHECK(std::abs(part.ecef[0] - centre[0]) < 1e-6 && std::abs(part.ecef[1] - centre[1]) < 1e-6);
    CHECK(std::abs(part.ecef[3] - centre[0] - 10) < 1e-6 && std::abs(part.ecef[7] - centre[1] - 10) < 1e-6);

    // in our frame with the origin there: vertex 0 at the anchor, on the ground; the triangle ~10 m across
    std::vector<WgrMeshVertex> local;
    Photo::ToLocal(part, 37.7946, -122.3999, local);
    CHECK(local.size() == 3);
    CHECK(std::abs(local[0].pos.x - 6400.0f) < 0.01f && std::abs(local[0].pos.z - 6400.0f) < 0.01f &&
          std::abs(local[0].pos.y) < 0.01f);
    const double d01 = std::hypot(local[1].pos.x - local[0].pos.x, local[1].pos.y - local[0].pos.y, local[1].pos.z - local[0].pos.z);
    CHECK(std::abs(d01 - 10.0) < 0.05);
    CHECK(std::abs(std::hypot(local[0].normal.x, local[0].normal.y, local[0].normal.z) - 1.0f) < 1e-4f);

    CHECK(!Photo::DecodeGlb(glb.data(), 10, decoded, error));

    // --- WP4 datum: streets 32 m under our ground (the geoid at SF), roofs and trees 3-40 m above the streets
    {
        std::vector<float> samples;
        for (int i = 0; i < 300; ++i)
            samples.push_back(i % 3 == 0 ? 32.0f - float(3 + (i * 37) % 37) : 32.0f + float((i * 13) % 7) * 0.05f);
        const double datum = Photo::Datum(samples);
        CHECK(std::abs(datum - 32.15) < 0.5);
        CHECK(!std::isfinite(Photo::Datum({1.0f, 2.0f})));
    }
    // --- WP5 de-light (FableFlight relight.rs): 70 % sunlit warm texels, 30 % bluish shadow 4x darker
    {
        std::vector<uint8_t> img;
        for (int i = 0; i < 64 * 64; ++i)
        {
            const bool shade = (i % 10) < 3;
            const uint8_t sun[4] = {200, 185, 160, 255}, dark[4] = {92, 92, 105, 255};
            img.insert(img.end(), shade ? dark : sun, (shade ? dark : sun) + 4);
        }
        float lift[3];
        const float shadow = Photo::Delight(img, lift);
        CHECK(shadow > 0.25f && shadow < 0.35f);
        CHECK(lift[1] >= 2.0f && lift[1] <= 6.0f * 1.6f);
        CHECK(img[5 * 4 + 3] == 255 && img[5 * 4] == 200);      // texel 5 is sunlit: unchanged, alpha = lit
        bool liftedOne = false;
        for (int i = 0; i < 64 * 64; ++i)
            if ((i % 10) < 3)
            {
                CHECK(img[i * 4 + 3] < 30);                        // alpha: in shadow
                CHECK(img[i * 4 + 1] > 150);                       // lifted toward the sunlit brightness
                liftedOne = true;
            }
        CHECK(liftedOne);
    }
    std::printf("Earth photo 3D tiles: parsing, URLs, WGS84, GLB decode and placement PASS\n");
    return 0;
}
