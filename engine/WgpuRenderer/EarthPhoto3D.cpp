// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from FableFlight (c) 2026 Rolandjg, MIT; see THIRD_PARTY_NOTICES.md
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "EarthPhoto3D.hpp"

#include <Poseidon/World/Terrain/EarthCredits.hpp>
#include <Poseidon/World/Terrain/EarthFrame.hpp>
#ifndef POSEIDON_EARTH_STANDALONE_TEST
#include <Poseidon/World/Terrain/EarthStreamingMode.hpp>
#endif
#ifndef POSEIDON_EARTH_STANDALONE_TEST
#include <Poseidon/Foundation/Framework/Log.hpp>
#endif
#include <cjson/cJSON.h>
#include <curl/curl.h>
#include <stb_image.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>

namespace Poseidon
{
namespace
{
constexpr double WA = 6378137.0, WF = 1.0 / 298.257223563, Deg = 3.14159265358979323846 / 180.0;
constexpr const char* Host = "https://tile.googleapis.com";

void Note(bool warning, const std::string& text)
{
#ifdef POSEIDON_EARTH_STANDALONE_TEST
    std::fprintf(stderr, "%s %s\n", warning ? "[WARN]" : "[INFO]", text.c_str());
#else
    if (warning)
        LOG_WARN(Graphics, "{}", text);
    else
        LOG_INFO(Graphics, "{}", text);
#endif
}
using Json = std::unique_ptr<cJSON, decltype(&cJSON_Delete)>;
double Num(const cJSON* o, const char* k, double fallback = 0)
{
    const cJSON* v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
    return cJSON_IsNumber(v) ? v->valuedouble : fallback;
}
const cJSON* Item(const cJSON* o, const char* k) { return o ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr; }
const cJSON* At(const cJSON* a, int i) { return cJSON_IsArray(a) ? cJSON_GetArrayItem(a, i) : nullptr; }

// column-major 4x4 (glTF), doubles
struct M4
{
    double m[16];
    static M4 Identity()
    {
        M4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
        return r;
    }
    M4 operator*(const M4& b) const
    {
        M4 r{};
        for (int c = 0; c < 4; ++c)
            for (int rr = 0; rr < 4; ++rr)
            {
                double s = 0;
                for (int k = 0; k < 4; ++k)
                    s += m[k * 4 + rr] * b.m[c * 4 + k];
                r.m[c * 4 + rr] = s;
            }
        return r;
    }
    void Apply(const double p[3], double o[3]) const
    {
        for (int r = 0; r < 3; ++r)
            o[r] = m[r] * p[0] + m[4 + r] * p[1] + m[8 + r] * p[2] + m[12 + r];
    }
};
M4 NodeMatrix(const cJSON* n)
{
    const cJSON* matrix = Item(n, "matrix");
    if (cJSON_GetArraySize(matrix) == 16)
    {
        M4 r{};
        for (int i = 0; i < 16; ++i)
            r.m[i] = cJSON_GetArrayItem(matrix, i)->valuedouble;
        return r;
    }
    double t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    const auto read = [&](const char* k, double* v, int count)
    {
        const cJSON* a = Item(n, k);
        if (cJSON_GetArraySize(a) == count)
            for (int i = 0; i < count; ++i)
                v[i] = cJSON_GetArrayItem(a, i)->valuedouble;
    };
    read("translation", t, 3);
    read("rotation", q, 4);
    read("scale", s, 3);
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    const double rot[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),
                           2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),
                           2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};
    M4 r{};
    for (int c = 0; c < 3; ++c)
        for (int rr = 0; rr < 3; ++rr)
            r.m[c * 4 + rr] = rot[c * 3 + rr] * s[c];
    r.m[12] = t[0];
    r.m[13] = t[1];
    r.m[14] = t[2];
    r.m[15] = 1;
    return r;
}
bool AccessorFloats(const cJSON* j, const std::vector<uint8_t>& bin, int index, int comps, std::vector<float>& out)
{
    const cJSON* a = At(Item(j, "accessors"), index);
    const cJSON* bvIndex = Item(a, "bufferView");
    if (!a || !cJSON_IsNumber(bvIndex))
        return false; // sparse accessors are not used by the tiles
    const cJSON* bv = At(Item(j, "bufferViews"), bvIndex->valueint);
    const size_t count = size_t(Num(a, "count")), type = size_t(Num(a, "componentType"));
    const bool norm = cJSON_IsTrue(Item(a, "normalized"));
    const size_t size = type == 5126 ? 4 : (type == 5123 || type == 5122) ? 2 : (type == 5121 || type == 5120) ? 1 : 0;
    if (!size)
        return false;
    const size_t off = size_t(Num(bv, "byteOffset")) + size_t(Num(a, "byteOffset"));
    const size_t stride = Item(bv, "byteStride") ? size_t(Num(bv, "byteStride")) : size * comps;
    if (count && off + stride * (count - 1) + size * comps > bin.size())
        return false;
    out.resize(count * comps);
    for (size_t e = 0; e < count; ++e)
        for (int c = 0; c < comps; ++c)
        {
            const uint8_t* b = bin.data() + off + e * stride + c * size;
            float v = 0;
            switch (type)
            {
            case 5126: std::memcpy(&v, b, 4); break;
            case 5123: { uint16_t u; std::memcpy(&u, b, 2); v = norm ? u / 65535.0f : float(u); break; }
            case 5122: { int16_t u; std::memcpy(&u, b, 2); v = norm ? std::max(u / 32767.0f, -1.0f) : float(u); break; }
            case 5121: v = norm ? b[0] / 255.0f : float(b[0]); break;
            default: v = norm ? std::max(int8_t(b[0]) / 127.0f, -1.0f) : float(int8_t(b[0])); break;
            }
            out[e * comps + c] = v;
        }
    return true;
}
bool AccessorIndices(const cJSON* j, const std::vector<uint8_t>& bin, int index, std::vector<uint32_t>& out)
{
    const cJSON* a = At(Item(j, "accessors"), index);
    const cJSON* bvIndex = Item(a, "bufferView");
    if (!a || !cJSON_IsNumber(bvIndex))
        return false;
    const cJSON* bv = At(Item(j, "bufferViews"), bvIndex->valueint);
    const size_t count = size_t(Num(a, "count")), type = size_t(Num(a, "componentType"));
    const size_t size = type == 5121 ? 1 : type == 5123 ? 2 : type == 5125 ? 4 : 0;
    const size_t off = size_t(Num(bv, "byteOffset")) + size_t(Num(a, "byteOffset"));
    if (!size || off + count * size > bin.size())
        return false;
    out.resize(count);
    for (size_t i = 0; i < count; ++i)
    {
        const uint8_t* b = bin.data() + off + i * size;
        uint32_t v = b[0];
        if (size == 2) { uint16_t u; std::memcpy(&u, b, 2); v = u; }
        if (size == 4) std::memcpy(&v, b, 4);
        out[i] = v;
    }
    return true;
}
} // namespace

// --------------------------------------------------------------------------------------------- pure parts
bool EarthPhoto3D::Wanted()
{
    const char* v = std::getenv("WGR_EARTH_PHOTO3D");
    return v && std::strcmp(v, "1") == 0;
}

std::string EarthPhoto3D::Key(const std::filesystem::path& cache)
{
    if (const char* v = std::getenv("POSEIDON_EARTH_PHOTO3D_KEY"); v && *v)
        return v;
    std::ifstream file(cache / "providers.cfg");
    std::string line;
    while (std::getline(file, line))
    {
        const auto eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        auto trim = [](std::string s)
        {
            s.erase(0, s.find_first_not_of(" \t\r"));
            s.erase(s.find_last_not_of(" \t\r") + 1);
            return s;
        };
        if (trim(line.substr(0, eq)) == "photo3d_key")
            return trim(line.substr(eq + 1));
    }
    return {};
}

std::string EarthPhoto3D::SessionOf(const std::string& url)
{
    const auto q = url.find('?');
    if (q == std::string::npos)
        return {};
    size_t at = q + 1;
    while (at < url.size())
    {
        const auto end = std::min(url.find('&', at), url.size());
        if (url.compare(at, 8, "session=") == 0)
            return url.substr(at + 8, end - at - 8);
        at = end + 1;
    }
    return {};
}

std::string EarthPhoto3D::Resolve(const std::string& base, const std::string& uri, const std::string& session)
{
    std::string u = uri;
    if (const auto scheme = u.find("://"); scheme != std::string::npos)
    {
        const auto slash = u.find('/', scheme + 3);
        u = slash == std::string::npos ? "/" : u.substr(slash);
    }
    std::string path;
    if (!u.empty() && u[0] == '/')
        path = u;
    else
    {
        const std::string dir = base.substr(0, base.find('?'));
        const auto cut = dir.rfind('/');
        path = (cut == std::string::npos ? std::string() : dir.substr(0, cut + 1)) + u;
    }
    if (SessionOf(path).empty() && !session.empty())
        path += (path.find('?') == std::string::npos ? "?session=" : "&session=") + session;
    return path;
}

std::string EarthPhoto3D::WithKey(const std::string& path, const std::string& key)
{
    return path + (path.find('?') == std::string::npos ? "?key=" : "&key=") + key;
}

void EarthPhoto3D::GeodeticToEcef(double lat, double lon, double h, double out[3])
{
    const double e2 = WF * (2 - WF), sl = std::sin(lat * Deg), cl = std::cos(lat * Deg);
    const double n = WA / std::sqrt(1 - e2 * sl * sl);
    out[0] = (n + h) * cl * std::cos(lon * Deg);
    out[1] = (n + h) * cl * std::sin(lon * Deg);
    out[2] = (n * (1 - e2) + h) * sl;
}

void EarthPhoto3D::EcefToGeodetic(const double p[3], double& lat, double& lon, double& h)
{
    // Bowring's method (FableFlight ecef_to_lla): well under a millimetre near the surface
    const double e2 = WF * (2 - WF), b = WA * (1 - WF), ep2 = (WA * WA - b * b) / (b * b);
    const double r = std::hypot(p[0], p[1]);
    const double th = std::atan2(p[2] * WA, r * b), st = std::sin(th), ct = std::cos(th);
    const double la = std::atan2(p[2] + ep2 * b * st * st * st, r - e2 * WA * ct * ct * ct);
    const double sl = std::sin(la), cl = std::cos(la);
    h = r * cl + p[2] * sl - WA * std::sqrt(1 - e2 * sl * sl);
    lat = la / Deg;
    lon = std::atan2(p[1], p[0]) / Deg;
}

double EarthPhoto3D::Box::Distance(const double p[3]) const
{
    const double d[3] = {p[0] - c[0], p[1] - c[1], p[2] - c[2]};
    double s = 0;
    for (int k = 0; k < 3; ++k)
    {
        const double* u = h + 3 * k;
        const double l = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (l > 1e-9)
        {
            const double t = std::abs((d[0] * u[0] + d[1] * u[1] + d[2] * u[2]) / l) - l;
            if (t > 0)
                s += t * t;
        }
    }
    return std::sqrt(s);
}

namespace
{
bool ParseNode(const cJSON* j, const std::string& base, const std::string& session, EarthPhoto3D::ParsedNode& out, int depth)
{
    const cJSON* box = Item(Item(j, "boundingVolume"), "box");
    if (depth > 64 || cJSON_GetArraySize(box) != 12)
        return false;
    for (int i = 0; i < 3; ++i)
        out.box.c[i] = cJSON_GetArrayItem(box, i)->valuedouble;
    for (int i = 0; i < 9; ++i)
        out.box.h[i] = cJSON_GetArrayItem(box, 3 + i)->valuedouble;
    out.error = Num(j, "geometricError");
    const cJSON* content = Item(j, "content");
    const cJSON* uri = Item(content, "uri");
    if (!cJSON_IsString(uri))
        uri = Item(content, "url");
    if (cJSON_IsString(uri))
    {
        out.content = EarthPhoto3D::Resolve(base, uri->valuestring, session);
        const std::string path = out.content.substr(0, out.content.find('?'));
        out.json = path.size() >= 5 && path.compare(path.size() - 5, 5, ".json") == 0;
    }
    const cJSON* child = nullptr;
    cJSON_ArrayForEach(child, Item(j, "children"))
    {
        EarthPhoto3D::ParsedNode c;
        if (ParseNode(child, base, session, c, depth + 1))
            out.children.push_back(std::move(c));
    }
    return true;
}
} // namespace

bool EarthPhoto3D::ParseTileset(const std::string& json, const std::string& url, ParsedNode& root)
{
    Json j(cJSON_ParseWithLength(json.data(), json.size()), cJSON_Delete);
    return j && ParseNode(Item(j.get(), "root"), url, SessionOf(url), root, 0);
}

bool EarthPhoto3D::DecodeGlb(const uint8_t* data, size_t size, Decoded& out, std::string& error)
{
    const auto u32 = [&](size_t o) -> uint32_t
    {
        uint32_t v = 0;
        if (o + 4 <= size)
            std::memcpy(&v, data + o, 4);
        return v;
    };
    if (size < 20 || u32(0) != 0x46546C67u)
    {
        error = "not a glb";
        return false;
    }
    Json j(nullptr, cJSON_Delete);
    std::vector<uint8_t> bin;
    for (size_t o = 12; o + 8 <= size;)
    {
        const size_t len = u32(o), type = u32(o + 4);
        if (o + 8 + len > size)
            break;
        if (type == 0x4E4F534Au)
            j.reset(cJSON_ParseWithLength(reinterpret_cast<const char*>(data + o + 8), len));
        else if (type == 0x004E4942u)
            bin.assign(data + o + 8, data + o + 8 + len);
        o += 8 + len;
    }
    if (!j)
    {
        error = "glb without json";
        return false;
    }
    if (const cJSON* c = Item(Item(j.get(), "asset"), "copyright"); cJSON_IsString(c))
        out.copyright = c->valuestring;
    // glTF is y-up: (x, y, z) -> ECEF (x, -z, y)
    M4 yup{};
    yup.m[0] = 1;
    yup.m[6] = 1;
    yup.m[9] = -1;
    yup.m[15] = 1;
    std::vector<std::pair<int, M4>> stack, meshes;
    const cJSON* scene = At(Item(j.get(), "scenes"), int(Num(j.get(), "scene")));
    const cJSON* n = nullptr;
    cJSON_ArrayForEach(n, Item(scene, "nodes")) stack.push_back({n->valueint, yup});
    while (!stack.empty() && stack.size() < 4096)
    {
        auto [index, parent] = stack.back();
        stack.pop_back();
        const cJSON* node = At(Item(j.get(), "nodes"), index);
        if (!node)
            continue;
        const M4 m = parent * NodeMatrix(node);
        if (const cJSON* mi = Item(node, "mesh"); cJSON_IsNumber(mi))
            meshes.push_back({mi->valueint, m});
        const cJSON* c = nullptr;
        cJSON_ArrayForEach(c, Item(node, "children")) stack.push_back({c->valueint, m});
    }
    std::map<int, size_t> partOfImage; // one part per base colour image
    for (const auto& [mi, m] : meshes)
    {
        const cJSON* p = nullptr;
        cJSON_ArrayForEach(p, Item(At(Item(j.get(), "meshes"), mi), "primitives"))
        {
            if (Num(p, "mode", 4) != 4)
                continue;
            if (Item(Item(p, "extensions"), "KHR_draco_mesh_compression"))
            {
                error = "Draco-compressed tile (not supported)";
                return false;
            }
            int image = -1;
            if (const cJSON* mat = At(Item(j.get(), "materials"), int(Num(p, "material", -1))))
            {
                const cJSON* tex = Item(Item(Item(mat, "pbrMetallicRoughness"), "baseColorTexture"), "index");
                if (cJSON_IsNumber(tex))
                    image = int(Num(At(Item(j.get(), "textures"), tex->valueint), "source", -1));
            }
            std::vector<float> pos, uv;
            const cJSON* attributes = Item(p, "attributes");
            if (!AccessorFloats(j.get(), bin, int(Num(attributes, "POSITION", -1)), 3, pos) || pos.empty())
            {
                error = "primitive without positions";
                return false;
            }
            const size_t count = pos.size() / 3;
            if (!cJSON_IsNumber(Item(attributes, "TEXCOORD_0")) ||
                !AccessorFloats(j.get(), bin, int(Num(attributes, "TEXCOORD_0")), 2, uv))
                uv.assign(count * 2, 0.0f);
            auto [it, fresh] = partOfImage.try_emplace(image, out.parts.size());
            if (fresh)
                out.parts.emplace_back();
            Part& part = out.parts[it->second];
            const uint32_t base = uint32_t(part.ecef.size() / 3);
            std::vector<uint32_t> idx;
            if (cJSON_IsNumber(Item(p, "indices")))
            {
                if (!AccessorIndices(j.get(), bin, Item(p, "indices")->valueint, idx))
                {
                    error = "bad indices";
                    return false;
                }
            }
            else
                for (uint32_t i = 0; i < count; ++i)
                    idx.push_back(i);
            idx.resize(idx.size() / 3 * 3);
            for (size_t t = 0; t + 2 < idx.size(); t += 3)
                if (idx[t] < count && idx[t + 1] < count && idx[t + 2] < count)
                    for (int k = 0; k < 3; ++k)
                        part.indices.push_back(base + idx[t + k]);
            for (size_t k = 0; k < count; ++k)
            {
                const double local[3] = {pos[k * 3], pos[k * 3 + 1], pos[k * 3 + 2]};
                double e[3];
                m.Apply(local, e);
                part.ecef.insert(part.ecef.end(), {e[0], e[1], e[2]});
                part.uv.insert(part.uv.end(), {uv[k * 2], uv[k * 2 + 1]});
            }
        }
    }
    for (const auto& [image, index] : partOfImage)
    {
        Part& part = out.parts[index];
        const cJSON* img = At(Item(j.get(), "images"), image);
        const cJSON* bvIndex = Item(img, "bufferView");
        if (cJSON_IsNumber(bvIndex))
        {
            const cJSON* bv = At(Item(j.get(), "bufferViews"), bvIndex->valueint);
            const size_t off = size_t(Num(bv, "byteOffset")), len = size_t(Num(bv, "byteLength"));
            if (off + len <= bin.size())
            {
                int w = 0, h = 0, ch = 0;
                if (stbi_uc* px = stbi_load_from_memory(bin.data() + off, int(len), &w, &h, &ch, 4))
                {
                    part.width = w;
                    part.height = h;
                    part.rgba.assign(px, px + size_t(w) * h * 4);
                    stbi_image_free(px);
                }
            }
        }
        if (part.rgba.empty())
        {
            part.width = part.height = 1;
            part.rgba = {128, 128, 128, 255};
        }
        else if (RelightWanted())
            Delight(part.rgba);
    }
    out.parts.erase(std::remove_if(out.parts.begin(), out.parts.end(), [](const Part& p) { return p.indices.empty(); }),
                    out.parts.end());
    if (out.parts.empty())
    {
        error = "empty tile";
        return false;
    }
    return true;
}

double EarthPhoto3D::Datum(std::vector<float> samples)
{
    samples.erase(std::remove_if(samples.begin(), samples.end(), [](float v) { return !std::isfinite(v) || std::abs(v) > 300; }),
                  samples.end());
    if (samples.size() < 48)
        return std::numeric_limits<double>::quiet_NaN();
    std::sort(samples.begin(), samples.end());
    // the upper half of (ground - mesh): where the mesh lies lowest against our ground, i.e. its own ground
    const std::vector<float> upper(samples.begin() + long(samples.size() / 2), samples.end());
    std::map<long, int> bins;
    for (float v : upper)
        ++bins[std::lround(std::floor(v))];
    long best = 0;
    int count = -1;
    for (const auto& [bin, n] : bins)
        if (n > count)
        {
            best = bin;
            count = n;
        }
    double sum = 0;
    int n = 0;
    for (float v : upper)
        if (std::lround(std::floor(v)) == best)
        {
            sum += v;
            ++n;
        }
    return n ? sum / n : std::numeric_limits<double>::quiet_NaN();
}

bool EarthPhoto3D::RelightWanted()
{
    const char* v = std::getenv("WGR_EARTH_PHOTO3D_RELIGHT");
    return v && std::strcmp(v, "1") == 0;
}

// Ported from FableFlight relight.rs (MIT): shadowed texels are several times darker than the tile's lit ones and
// bluer (sky light only); each is lifted by the lit / shadow ratio measured on this tile, per channel.
float EarthPhoto3D::Delight(std::vector<uint8_t>& px, float liftOut[3])
{
    static const auto lin = []
    {
        std::array<float, 256> t{};
        for (int i = 0; i < 256; ++i)
        {
            const float c = i / 255.0f;
            t[i] = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    const auto toSrgb = [](float v)
    {
        v = std::clamp(v, 0.0f, 1.0f);
        const float s = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        return uint8_t(std::clamp(std::lround(s * 255.0f), 0L, 255L));
    };
    const auto smooth = [](float e0, float e1, float x)
    {
        const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
        return t * t * (3 - 2 * t);
    };
    constexpr float L[3] = {0.2126f, 0.7152f, 0.0722f};
    const size_t n = px.size() / 4;
    const auto valid = [&](size_t i) { return std::max({px[i * 4], px[i * 4 + 1], px[i * 4 + 2]}) > 4; };
    const auto luma = [&](const float c[3]) { return c[0] * L[0] + c[1] * L[1] + c[2] * L[2]; };
    std::vector<float> lum;
    for (size_t i = 0; i < n; ++i)
        if (valid(i))
        {
            const float c[3] = {lin[px[i * 4]], lin[px[i * 4 + 1]], lin[px[i * 4 + 2]]};
            lum.push_back(luma(c));
        }
    if (lum.size() < 100)
    {
        for (size_t i = 0; i < n; ++i)
            px[i * 4 + 3] = 255;
        return 0;
    }
    const size_t k75 = lum.size() * 3 / 4;
    std::nth_element(lum.begin(), lum.begin() + long(k75), lum.end());
    const float ref = std::max(lum[k75], 1e-4f);
    const auto blue = [](const float c[3]) { return c[2] / (c[0] + c[1] + c[2] + 1e-4f); };
    std::vector<float> litBlue;
    for (size_t i = 0; i < n; ++i)
        if (valid(i))
        {
            const float c[3] = {lin[px[i * 4]], lin[px[i * 4 + 1]], lin[px[i * 4 + 2]]};
            if (luma(c) > 0.5f * ref)
                litBlue.push_back(blue(c));
        }
    float bLit = 0.33f;
    if (litBlue.size() > 50)
    {
        std::nth_element(litBlue.begin(), litBlue.begin() + long(litBlue.size() / 2), litBlue.end());
        bLit = litBlue[litBlue.size() / 2];
    }
    double sumLit[3] = {0, 0, 0}, sumSh[3] = {0, 0, 0};
    size_t nLit = 0, nSh = 0, nHalf = 0;
    for (size_t i = 0; i < n; ++i)
    {
        if (!valid(i))
        {
            px[i * 4 + 3] = 0;
            continue;
        }
        const float c[3] = {lin[px[i * 4]], lin[px[i * 4 + 1]], lin[px[i * 4 + 2]]};
        const float l = luma(c);
        const float sh = smooth(0.42f, 0.17f, l / ref) * smooth(-0.015f, 0.05f, blue(c) - bLit);
        px[i * 4 + 3] = uint8_t(std::lround(sh * 255.0f));
        nHalf += sh > 0.5f;
        if (sh > 0.8f)
        {
            ++nSh;
            for (int k = 0; k < 3; ++k)
                sumSh[k] += c[k];
        }
        else if (sh < 0.05f && l > 0.5f * ref)
        {
            ++nLit;
            for (int k = 0; k < 3; ++k)
                sumLit[k] += c[k];
        }
    }
    float lift[3] = {5.0f, 4.6f, 3.8f}; // FableFlight's K_DEFAULT, where the tile cannot be measured
    if (nSh > 200 && nLit > 200)
    {
        float ml[3], ms[3];
        for (int k = 0; k < 3; ++k)
        {
            ml[k] = float(sumLit[k] / double(nLit));
            ms[k] = float(sumSh[k] / double(nSh));
        }
        const float ll = std::max(luma(ml), 1e-5f), ls = std::max(luma(ms), 1e-5f);
        const float kl = std::clamp(ll / ls, 2.0f, 6.0f);
        for (int k = 0; k < 3; ++k)
            lift[k] = kl * std::clamp((ml[k] / ll) / std::max(ms[k] / ls, 1e-3f), 0.6f, 1.6f);
    }
    for (size_t i = 0; i < n; ++i)
    {
        if (!valid(i))
        {
            px[i * 4 + 3] = 255;
            continue;
        }
        const float sh = px[i * 4 + 3] / 255.0f;
        if (sh > 0)
            for (int k = 0; k < 3; ++k)
                px[i * 4 + k] = toSrgb(lin[px[i * 4 + k]] * std::exp(std::log(lift[k]) * sh));
        px[i * 4 + 3] = uint8_t(255 - px[i * 4 + 3]);
    }
    if (liftOut)
        std::copy(lift, lift + 3, liftOut);
    return float(nHalf) / float(n);
}

void EarthPhoto3D::ToLocal(const Part& part, double originLat, double originLon, std::vector<WgrMeshVertex>& out)
{
    const size_t count = part.ecef.size() / 3;
    out.assign(count, WgrMeshVertex{});
    for (size_t i = 0; i < count; ++i)
    {
        double lat, lon, h;
        EcefToGeodetic(&part.ecef[i * 3], lat, lon, h);
        // the same latitude, longitude and height on our sphere, in the origin's frame (EarthFrame.hpp)
        const auto n = Earth::GlobeNormal(originLat, originLon, lat, lon);
        const double r = Earth::Radius + h;
        out[i].pos = {float(Earth::Anchor + r * n.x), float(r * n.y - Earth::Radius), float(Earth::Anchor + r * n.z)};
        out[i].uv = {part.uv[i * 2], part.uv[i * 2 + 1]};
    }
    // smooth normals from the faces
    std::vector<double> acc(count * 3, 0.0);
    for (size_t t = 0; t + 2 < part.indices.size(); t += 3)
    {
        const auto& a = out[part.indices[t]].pos;
        const auto& b = out[part.indices[t + 1]].pos;
        const auto& c = out[part.indices[t + 2]].pos;
        const double u[3] = {b.x - a.x, b.y - a.y, b.z - a.z}, v[3] = {c.x - a.x, c.y - a.y, c.z - a.z};
        const double f[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
        for (int k = 0; k < 3; ++k)
            for (int d = 0; d < 3; ++d)
                acc[part.indices[t + k] * 3 + d] += f[d];
    }
    for (size_t i = 0; i < count; ++i)
    {
        double l = std::sqrt(acc[i * 3] * acc[i * 3] + acc[i * 3 + 1] * acc[i * 3 + 1] + acc[i * 3 + 2] * acc[i * 3 + 2]);
        if (l < 1e-12)
            out[i].normal = {0, 1, 0};
        else
            out[i].normal = {float(acc[i * 3] / l), float(acc[i * 3 + 1] / l), float(acc[i * 3 + 2] / l)};
    }
}

// --------------------------------------------------------------------------------------------- runtime
struct EarthPhoto3D::Job
{
    uint32_t node = 0;
    std::string path; // path and query, no key
    bool json = false, reproject = false;
    double originLat = 0, originLon = 0;
    uint64_t revision = 0;
    // results
    long status = 0;
    size_t bytes = 0;
    bool ok = false;
    std::string error;
    ParsedNode parsed;
    std::shared_ptr<const Decoded> decoded;
    std::vector<std::vector<WgrMeshVertex>> local;
};

struct EarthPhoto3D::Node
{
    ParsedNode info; // children moved out into _nodes
    uint32_t parent = UINT32_MAX;
    std::vector<uint32_t> children;
    enum State { Idle, Queued, Decoded, Linked, Failed } state = Idle;
    std::shared_ptr<const EarthPhoto3D::Decoded> decoded;
    std::vector<std::vector<WgrMeshVertex>> local;
    uint64_t revision = 0;
    struct Gpu
    {
        WgrMesh mesh = 0;
        uint32_t indices = 0;
        WgrTexture texture = 0;
    };
    std::vector<Gpu> gpu;
    size_t gpuBytes = 0;
    uint64_t lastUsed = 0, failedFrame = 0;
    int fails = 0;
    bool reprojecting = false;
};

namespace
{
size_t Receive(char* data, size_t size, size_t count, void* destination)
{
    auto& bytes = *static_cast<std::vector<uint8_t>*>(destination);
    const size_t n = size * count;
    if (bytes.size() + n > 64u * 1024 * 1024)
        return 0;
    bytes.insert(bytes.end(), data, data + n);
    return n;
}
int Progress(void* stop, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    return static_cast<std::atomic<bool>*>(stop)->load() ? 1 : 0;
}
} // namespace

EarthPhoto3D::EarthPhoto3D(std::string key, int detail) : _key(std::move(key))
{
    // FableFlight's detail levels (tiles3d.rs Params): pixels of geometric error before a split, zone, GPU budget
    if (detail <= 0)
    {
        _ssePixels = 32;
        _zone = 4000;
        _budget = 256u << 20;
        _fetches = 3;
    }
    else if (detail >= 2)
    {
        _ssePixels = 16;
        _zone = 9000;
        _budget = 640u << 20;
        _fetches = 8;
    }
    for (int i = 0; i < 4; ++i)
        _workers.emplace_back(&EarthPhoto3D::Worker, this);
    Note(false, "Earth photo 3D tiles: on (Google Map Tiles API, the player's own key); detail " + std::to_string(detail));
}

EarthPhoto3D::~EarthPhoto3D()
{
    {
        std::lock_guard lock(_mutex);
        _stop = true;
    }
    _wake.notify_all();
    for (auto& t : _workers)
        t.join();
    // GPU resources go with the renderer (EngineWgpu tears it down after the terrain)
}

void EarthPhoto3D::Worker()
{
    std::atomic<bool> stop{false};
    for (;;)
    {
        std::unique_ptr<Job> job;
        {
            std::unique_lock lock(_mutex);
            _wake.wait(lock, [&] { return _stop || !_jobs.empty(); });
            if (_stop)
                return;
            job = std::move(_jobs.front());
            _jobs.pop_front();
        }
        if (!job->reproject)
        {
            std::vector<uint8_t> bytes;
            for (int attempt = 0; attempt < 3; ++attempt)
            {
                bytes.clear();
                job->status = 0;
                std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
                if (!curl)
                    break;
                const std::string url = std::string(Host) + WithKey(job->path, _key);
                curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
                curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https");
                curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 0L);
                curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT_MS, 8000L);
                curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT_MS, 20000L);
                curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
                curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
                curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "OpenPoseidon-EarthPhoto3D/1");
                curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, Receive);
                curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &bytes);
                curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
                curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, Progress);
                curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, &stop);
                const CURLcode r = curl_easy_perform(curl.get());
                curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &job->status);
                if (r == CURLE_OK && job->status == 200)
                    break;
                if (r == CURLE_OK && job->status >= 400 && job->status < 500 && job->status != 408 && job->status != 429)
                    break;
                std::this_thread::sleep_for(std::chrono::milliseconds(400 * (attempt + 1)));
            }
            job->bytes = bytes.size();
            if (job->status == 200)
            {
                if (job->json)
                    job->ok = ParseTileset(std::string(bytes.begin(), bytes.end()), job->path, job->parsed);
                else
                {
                    auto decoded = std::make_shared<Decoded>();
                    job->ok = DecodeGlb(bytes.data(), bytes.size(), *decoded, job->error);
                    if (job->ok)
                        job->decoded = std::move(decoded);
                }
                if (!job->ok && job->error.empty())
                    job->error = "unreadable tileset";
            }
            else
                job->error = "HTTP " + std::to_string(job->status);
        }
        else
            job->ok = true;
        if (job->ok && job->decoded)
        {
            job->local.resize(job->decoded->parts.size());
            for (size_t i = 0; i < job->decoded->parts.size(); ++i)
                ToLocal(job->decoded->parts[i], job->originLat, job->originLon, job->local[i]);
        }
        std::lock_guard lock(_mutex);
        _done.push_back(std::move(job));
    }
}

uint32_t EarthPhoto3D::Attach(const ParsedNode& parsed, uint32_t parent)
{
    const uint32_t index = uint32_t(_nodes.size());
    _nodes.push_back(std::make_unique<Node>());
    _nodes.back()->info.box = parsed.box;
    _nodes.back()->info.error = parsed.error;
    _nodes.back()->info.content = parsed.content;
    _nodes.back()->info.json = parsed.json;
    _nodes.back()->parent = parent;
    if (parent != UINT32_MAX)
        _nodes[parent]->children.push_back(index);
    for (const auto& c : parsed.children)
        Attach(c, index);
    return index;
}

void EarthPhoto3D::Request(uint32_t index)
{
    Node& n = *_nodes[index];
    if (n.state != Node::Idle && !(n.state == Node::Failed && _frame - n.failedFrame > 600 && n.fails < 3))
        return;
    if (n.info.content.empty() || _inFlight >= _fetches)
        return;
    auto job = std::make_unique<Job>();
    job->node = index;
    job->path = n.info.content;
    job->json = n.info.json;
    job->originLat = _originLat;
    job->originLon = _originLon;
    job->revision = _revision;
    n.state = Node::Queued;
    ++_inFlight;
    ++_stats.requests;
    std::lock_guard lock(_mutex);
    _jobs.push_back(std::move(job));
    _wake.notify_one();
}

bool EarthPhoto3D::Ready(const Node& n) const
{
    if (n.info.json)
    {
        if (n.state != Node::Linked)
            return false;
        for (uint32_t c : n.children)
            if (!Ready(*_nodes[c]))
                return false;
        return true;
    }
    if (n.info.content.empty())
    {
        for (uint32_t c : n.children)
            if (!Ready(*_nodes[c]))
                return false;
        return true;
    }
    return n.state == Node::Decoded && n.revision == _revision;
}

void EarthPhoto3D::Visit(WgrRenderer* renderer, uint32_t index, const double cam[3], double ppr, std::vector<uint32_t>& draw,
                         int depth)
{
    Node& n = *_nodes[index];
    if (depth > 48)
        return;
    const double dist = n.info.box.Distance(cam);
    if (dist > _zone)
        return;
    n.lastUsed = _frame;
    if (n.info.json)
    {
        if (n.state == Node::Linked)
            for (uint32_t c : n.children)
                Visit(renderer, c, cam, ppr, draw, depth + 1);
        else
            Request(index);
        return;
    }
    if (n.info.content.empty())
    {
        for (uint32_t c : n.children)
            Visit(renderer, c, cam, ppr, draw, depth + 1);
        return;
    }
    const double sse = n.info.error * ppr / std::max(dist, 1.0);
    bool refine = sse > _ssePixels && !n.children.empty();
    if (refine)
    {
        bool all = true;
        for (uint32_t c : n.children)
            if (_nodes[c]->info.box.Distance(cam) <= _zone && !Ready(*_nodes[c]))
            {
                all = false;
                Node& child = *_nodes[c];
                if (child.info.json || !child.info.content.empty())
                    Request(c);
                else
                    for (uint32_t g : child.children)
                        Request(g);
            }
        if (all)
        {
            for (uint32_t c : n.children)
                Visit(renderer, c, cam, ppr, draw, depth + 1);
            return;
        }
    }
    // REPLACE: this tile until all its children can stand in for it
    if (n.state == Node::Decoded && n.revision == _revision)
        draw.push_back(index);
    else
        Request(index);
}

void EarthPhoto3D::Release(WgrRenderer* renderer, Node& n)
{
    for (auto& g : n.gpu)
    {
        if (g.mesh)
            wgr_mesh_destroy(renderer, g.mesh);
        if (g.texture)
            wgr_texture_destroy(renderer, g.texture);
    }
    n.gpu.clear();
    _stats.gpuBytes -= std::min(_stats.gpuBytes, uint64_t(n.gpuBytes));
    n.gpuBytes = 0;
}

void EarthPhoto3D::Frame(WgrRenderer* renderer, double originLat, double originLon, uint64_t revision, double camX,
                         double camY, double camZ, double ppr, std::vector<Draw>& out)
{
    if (_disabled || !renderer)
        return;
    ++_frame;
    if (revision != _revision)
    {
        // the origin rebased: every tile's vertices go to the new frame (the decoded ECEF stays)
        _revision = revision;
        _originLat = originLat;
        _originLon = originLon;
        for (auto& p : _nodes)
            if (p->state == Node::Decoded)
            {
                Release(renderer, *p);
                p->local.clear();
                if (!p->reprojecting)
                {
                    auto job = std::make_unique<Job>();
                    job->node = uint32_t(&p - &_nodes[0]);
                    job->reproject = true;
                    job->decoded = p->decoded;
                    job->originLat = originLat;
                    job->originLon = originLon;
                    job->revision = revision;
                    p->reprojecting = true;
                    std::lock_guard lock(_mutex);
                    _jobs.push_back(std::move(job));
                    _wake.notify_one();
                }
            }
    }
    // finished jobs
    std::deque<std::unique_ptr<Job>> done;
    {
        std::lock_guard lock(_mutex);
        done.swap(_done);
    }
    for (auto& job : done)
    {
        if (!job->reproject)
            _inFlight -= std::min<size_t>(_inFlight, 1);
        _stats.bytes += job->bytes;
        if (job->node == UINT32_MAX)
        {
            // the root tileset
            if (job->ok && _nodes.empty())
            {
                ++_stats.tilesets;
                Attach(job->parsed, UINT32_MAX);
            }
            else if (!job->ok)
            {
                // a refused key (400/401/403) or no network: one line, then the feature stays off
                Note(true, "Earth photo 3D tiles: the root tileset failed (" + job->error +
                               "); check the Map Tiles API key and that the API is enabled for it. Off for this session.");
                _disabled = true;
                return;
            }
            continue;
        }
        if (job->node >= _nodes.size())
            continue;
        Node& n = *_nodes[job->node];
        if (job->reproject)
            n.reprojecting = false;
        if (!job->ok)
        {
            ++_stats.failures;
            n.state = Node::Failed;
            n.failedFrame = _frame;
            ++n.fails;
            if (job->status == 401 || job->status == 403)
            {
                Note(true, "Earth photo 3D tiles: the key was refused (" + job->error + "); off for this session.");
                _disabled = true;
                return;
            }
            continue;
        }
        if (n.info.json && !job->reproject)
        {
            ++_stats.tilesets;
            Attach(job->parsed, job->node);
            _nodes[job->node]->state = Node::Linked;
            continue;
        }
        Node& m = *_nodes[job->node];
        m.decoded = job->decoded;
        if (job->revision == _revision)
        {
            m.local = std::move(job->local);
            m.revision = _revision;
            m.state = Node::Decoded;
        }
        else if (!m.reprojecting)
        {
            auto again = std::make_unique<Job>();
            again->node = job->node;
            again->reproject = true;
            again->decoded = m.decoded;
            again->originLat = _originLat;
            again->originLon = _originLon;
            again->revision = _revision;
            m.reprojecting = true;
            m.state = Node::Decoded;
            m.revision = 0;
            std::lock_guard lock(_mutex);
            _jobs.push_back(std::move(again));
            _wake.notify_one();
        }
    }
    if (_nodes.empty())
    {
        if (_inFlight == 0 && _stats.requests == 0)
        {
            auto job = std::make_unique<Job>();
            job->node = UINT32_MAX;
            job->path = "/v1/3dtiles/root.json";
            job->json = true;
            ++_inFlight;
            ++_stats.requests;
            std::lock_guard lock(_mutex);
            _jobs.push_back(std::move(job));
            _wake.notify_one();
        }
        return;
    }
    // the camera in ECEF: our local frame -> latitude, longitude, height -> WGS84
    double cam[3];
    {
        const double dx = camX - Earth::Anchor, dz = camZ - Earth::Anchor, up = Earth::Radius + camY;
        const auto c = Earth::FromDirection(originLat, originLon, {dx, up, dz});
        GeodeticToEcef(c.latitude, c.longitude, Earth::CameraAltitude(camX, camY, camZ), cam);
    }
    std::vector<uint32_t> draw;
    Visit(renderer, 0, cam, ppr, draw, 0);
#ifndef POSEIDON_EARTH_STANDALONE_TEST
    // WP4 datum: sample (our ground - mesh) under the drawn tiles until it is known; the zone stays off until then
    if (std::abs(originLat - _datumLat) + std::abs(originLon - _datumLon) > 0.5)
    {
        _datum = std::numeric_limits<double>::quiet_NaN();
        _datumSamples.clear();
        _datumLat = originLat;
        _datumLon = originLon;
    }
    if (!std::isfinite(_datum))
    {
        for (uint32_t index : draw)
        {
            const Node& n = *_nodes[index];
            for (const auto& part : n.local)
                for (size_t i = 0; i < part.size() && _datumSamples.size() < 4096; i += std::max<size_t>(1, part.size() / 24))
                    if (const auto ground = EarthStreaming::Locations().QueryGround(part[i].pos.x, part[i].pos.z))
                        _datumSamples.push_back(ground->height - part[i].pos.y);
        }
        _datum = Datum(_datumSamples);
        if (std::isfinite(_datum))
            Note(false, "Earth photo 3D tiles: datum " + std::to_string(_datum) + " m (our ground minus the mesh, " +
                            std::to_string(_datumSamples.size()) + " samples); the zone is on");
        else
        {
            EarthStreaming::Credits().Set("2 photo3d", "");
            return; // nothing drawn before the mesh can be set on our ground
        }
    }
#endif
    // upload what is drawn (a few new tiles a frame), draw what is uploaded
    int uploads = 0;
    std::map<std::string, int> credits;
    for (uint32_t index : draw)
    {
        Node& n = *_nodes[index];
        if (n.gpu.empty() && !n.local.empty() && uploads < 6)
        {
            ++uploads;
            for (size_t i = 0; i < n.local.size(); ++i)
            {
                const Part& part = n.decoded->parts[i];
                Node::Gpu g;
                // the datum: the mesh set on our ground (the geoid and our sphere against WGS84), plus a hand's breadth
                // so the mesh wins the depth test where it lies on our ground (until the coverage mask, WP4 open)
                if (std::isfinite(_datum))
                    for (auto& v : n.local[i])
                        v.pos.y += float(_datum) + 0.25f;
                g.mesh = wgr_mesh_create(renderer, WgrSlice<WgrMeshVertex>(n.local[i]), WgrSlice<uint32_t>(part.indices));
                g.indices = uint32_t(part.indices.size());
                g.texture = wgr_texture_create(renderer, uint32_t(part.width), uint32_t(part.height), WGR_TEXTURE_RGBA8, 1,
                                               WGR_TEXTURE_GEN_MIPS, part.rgba.data(), uint32_t(part.rgba.size()));
                n.gpuBytes += n.local[i].size() * sizeof(WgrMeshVertex) + part.indices.size() * 4 + part.rgba.size() * 4 / 3;
                n.gpu.push_back(g);
            }
            _stats.gpuBytes += n.gpuBytes;
        }
        for (const auto& g : n.gpu)
            if (g.mesh)
                out.push_back({g.mesh, g.indices, g.texture});
        if (!n.gpu.empty() && n.decoded && !n.decoded->copyright.empty())
        {
            // "Data SIO, NOAA; Landsat / Copernicus": the providers, most frequent first
            const std::string& c = n.decoded->copyright;
            for (size_t at = 0; at < c.size();)
            {
                const size_t end = std::min(c.find(';', at), c.size());
                std::string part = c.substr(at, end - at);
                part.erase(0, part.find_first_not_of(' '));
                if (!part.empty())
                    ++credits[part];
                at = end + 1;
            }
        }
    }
    _stats.drawn = out.size();
    // evict the least recently used beyond the GPU budget (never one drawn this frame)
    if (_stats.gpuBytes > _budget)
    {
        std::vector<uint32_t> resident;
        for (uint32_t i = 0; i < _nodes.size(); ++i)
            if (!_nodes[i]->gpu.empty() && _nodes[i]->lastUsed != _frame)
                resident.push_back(i);
        std::sort(resident.begin(), resident.end(), [&](uint32_t a, uint32_t b) { return _nodes[a]->lastUsed < _nodes[b]->lastUsed; });
        for (uint32_t i : resident)
        {
            if (_stats.gpuBytes <= _budget * 9 / 10)
                break;
            Release(renderer, *_nodes[i]);
            _nodes[i]->local.clear();
            _nodes[i]->decoded.reset();
            _nodes[i]->state = Node::Idle;
        }
    }
    size_t resident = 0;
    for (const auto& p : _nodes)
        resident += p->gpu.empty() ? 0 : 1;
    _stats.resident = resident;
    // the credit Google's terms ask for, while anything of theirs is on screen
    std::string line;
    if (!out.empty())
    {
        std::vector<std::pair<int, std::string>> order;
        for (const auto& [name, count] : credits)
            order.push_back({-count, name});
        std::sort(order.begin(), order.end());
        line = "Google";
        for (size_t i = 0; i < order.size() && i < 6; ++i)
            line += (i ? "; " : "  Data: ") + order[i].second;
    }
    EarthStreaming::Credits().Set("2 photo3d", line);
    const auto now = std::chrono::steady_clock::now();
    if (now - _lastLog > std::chrono::seconds(10))
    {
        _lastLog = now;
        char text[256];
        std::snprintf(text, sizeof(text),
                      "Earth photo 3D tiles: %llu requests (%llu tilesets), %.1f MB, %llu failures; %llu tiles resident, %llu "
                      "draws, %.0f MB GPU",
                      (unsigned long long)_stats.requests, (unsigned long long)_stats.tilesets, _stats.bytes / 1048576.0,
                      (unsigned long long)_stats.failures, (unsigned long long)_stats.resident,
                      (unsigned long long)_stats.drawn, _stats.gpuBytes / 1048576.0);
        Note(false, text);
    }
}

void EarthPhoto3D::ReleaseAll(WgrRenderer* renderer)
{
    if (renderer)
        for (auto& p : _nodes)
            Release(renderer, *p);
    EarthStreaming::Credits().Set("2 photo3d", "");
}

EarthPhoto3D::Stats EarthPhoto3D::GetStats() const
{
    return _stats;
}
} // namespace Poseidon
