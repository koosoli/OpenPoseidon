// OpenPoseidonMeshletLod: the build-time command line around MeshletLod (MESHLET stage 1).
//
//   OpenPoseidonMeshletLod --in mesh.opmi [--levels 0.3:0.04,0.1:0.2] [--out-levels lods.opml]
//                          [--sidecar model.clod --resolution 0] [--check]
//
// Reads an exporter's triangle soup (format below), optionally writes an automatic LOD chain and
// a cluster-LOD sidecar, and prints a one-line JSON report on stdout. Used by
// scripts/default-content/generate_sketchfab_ship.py --auto-lod. Formats: docs/assets/meshlet-clod-sidecar.md.
//
// .opmi  "OPMI" u32 version=1, u32 vertexCount, u32 triangleCount,
//        vertexCount x (f32 pos[3], f32 normal[3], f32 uv[2]), triangleCount x u32[3], triangleCount x u32 key
// .opml  "OPML" u32 version=1, u32 levelCount, per level: f32 error, u32 triangleCount,
//        triangleCount x u32[3] (into the .opmi vertices), triangleCount x u32 key
#include "MeshletLod.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>

using namespace Poseidon::MeshletLod;

namespace
{
template <class T> T Read(std::istream& in)
{
    T v{};
    in.read(reinterpret_cast<char*>(&v), sizeof(T));
    if (!in)
        throw std::runtime_error("input truncated");
    return v;
}
template <class T> void Write(std::ostream& out, T v) { out.write(reinterpret_cast<const char*>(&v), sizeof(T)); }

InputMesh ReadSoup(const std::string& path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in)
        throw std::runtime_error("cannot open " + path);
    char magic[4];
    in.read(magic, 4);
    if (!in || std::memcmp(magic, "OPMI", 4) != 0 || Read<uint32_t>(in) != 1)
        throw std::runtime_error(path + " is not an OPMI v1 mesh");
    InputMesh mesh;
    const uint32_t vertices = Read<uint32_t>(in), triangles = Read<uint32_t>(in);
    if (vertices > (64u << 20) || triangles > (64u << 20))
        throw std::runtime_error("mesh too large");
    mesh.vertices.resize(vertices);
    in.read(reinterpret_cast<char*>(mesh.vertices.data()), std::streamsize(vertices * sizeof(Vertex)));
    mesh.indices.resize(size_t(triangles) * 3);
    in.read(reinterpret_cast<char*>(mesh.indices.data()), std::streamsize(mesh.indices.size() * 4));
    mesh.triangleKeys.resize(triangles);
    in.read(reinterpret_cast<char*>(mesh.triangleKeys.data()), std::streamsize(triangles * 4));
    if (!in)
        throw std::runtime_error("input truncated");
    return mesh;
}

std::vector<LevelRequest> ParseLevels(const std::string& text)
{
    std::vector<LevelRequest> levels;
    std::stringstream list(text);
    std::string item;
    while (std::getline(list, item, ','))
    {
        LevelRequest r;
        char extra[32] = {};
        if (std::sscanf(item.c_str(), "%f:%f:%31s", &r.ratio, &r.maxError, extra) < 2)
            throw std::runtime_error("level '" + item + "' is not ratio:error[:keep][:permissive]");
        r.prune = std::strstr(extra, "keep") == nullptr;
        r.permissive = std::strstr(extra, "permissive") != nullptr;
        levels.push_back(r);
    }
    return levels;
}
} // namespace

int main(int argc, char** argv)
{
    std::string in, outLevels, sidecar, levels;
    float resolution = 0;
    bool check = false;
    Options options;
    for (int i = 1; i < argc; ++i)
    {
        const std::string a = argv[i];
        auto next = [&]() -> std::string
        {
            if (i + 1 >= argc)
                throw std::runtime_error(a + " needs a value");
            return argv[++i];
        };
        try
        {
            if (a == "--in")
                in = next();
            else if (a == "--out-levels")
                outLevels = next();
            else if (a == "--sidecar")
                sidecar = next();
            else if (a == "--levels")
                levels = next();
            else if (a == "--resolution")
                resolution = std::stof(next());
            else if (a == "--normal-weight")
                options.normalWeight = std::stof(next());
            else if (a == "--uv-weight")
                options.uvWeight = std::stof(next());
            else if (a == "--permissive-clusters")
                options.permissive = true;
            else if (a == "--check")
                check = true;
            else
                throw std::runtime_error("unknown argument " + a);
        }
        catch (const std::exception& e)
        {
            std::cerr << e.what() << "\n";
            return 2;
        }
    }
    if (in.empty())
    {
        std::cerr << "usage: OpenPoseidonMeshletLod --in mesh.opmi [--levels r:e,...] [--out-levels f.opml] "
                     "[--sidecar f.clod --resolution R] [--check]\n";
        return 2;
    }
    try
    {
        const InputMesh mesh = ReadSoup(in);
        std::cout << "{\"triangles\":" << mesh.triangleKeys.size();
        if (!levels.empty())
        {
            const std::vector<Level> chain = BuildLodChain(mesh, ParseLevels(levels), options);
            std::cout << ",\"levels\":[";
            for (size_t i = 0; i < chain.size(); ++i)
                std::cout << (i ? "," : "") << "{\"triangles\":" << chain[i].triangleKeys.size()
                          << ",\"error\":" << chain[i].error << "}";
            std::cout << "]";
            if (!outLevels.empty())
            {
                std::ofstream out(outLevels, std::ios::binary);
                out.write("OPML", 4);
                Write<uint32_t>(out, 1);
                Write<uint32_t>(out, uint32_t(chain.size()));
                for (const Level& l : chain)
                {
                    Write<float>(out, l.error);
                    Write<uint32_t>(out, uint32_t(l.triangleKeys.size()));
                    out.write(reinterpret_cast<const char*>(l.indices.data()), std::streamsize(l.indices.size() * 4));
                    out.write(reinterpret_cast<const char*>(l.triangleKeys.data()),
                              std::streamsize(l.triangleKeys.size() * 4));
                }
                if (!out)
                    throw std::runtime_error("cannot write " + outLevels);
            }
        }
        if (!sidecar.empty() || check)
        {
            SidecarLod s{resolution, BuildClusterLod(mesh, options)};
            const ClusterLod& l = s.lod;
            int depth = 0;
            for (const Group& g : l.groups)
                depth = std::max(depth, g.depth);
            size_t leaves = 0;
            for (const Cluster& c : l.clusters)
                leaves += c.refined < 0;
            std::cout << ",\"clusterLod\":{\"partitions\":" << l.partitionKeys.size() << ",\"groups\":" << l.groups.size()
                      << ",\"clusters\":" << l.clusters.size() << ",\"leafClusters\":" << leaves
                      << ",\"depth\":" << depth << ",\"cuts\":[";
            const float thresholds[] = {0.0f, 0.01f, 0.05f, 0.2f, 1.0f};
            for (size_t i = 0; i < std::size(thresholds); ++i)
                std::cout << (i ? "," : "") << "{\"error\":" << thresholds[i]
                          << ",\"triangles\":" << CutIndices(l, SelectCut(l, thresholds[i])).size() / 3 << "}";
            std::cout << "]";
            if (check)
            {
                const Check c = Validate(l);
                std::cout << ",\"valid\":" << (c.ok ? "true" : "false");
                if (!c.ok)
                    std::cout << ",\"failure\":\"" << c.failure << "\"";
            }
            std::cout << "}";
            if (!sidecar.empty())
            {
                std::ofstream out(sidecar, std::ios::binary);
                WriteSidecar(out, {s});
                if (!out)
                    throw std::runtime_error("cannot write " + sidecar);
            }
        }
        std::cout << "}\n";
    }
    catch (const std::exception& e)
    {
        std::cerr << "OpenPoseidonMeshletLod: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
