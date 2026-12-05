// SPDX-License-Identifier: GPL-3.0-or-later
// FOREST-TREES: stock forest blocks rebuilt from generated trees (see ForestBlock.hpp).

#include <Poseidon/Asset/Formats/Procedural/ForestBlock.hpp>
#include "DetTrig.hpp" // GROVE-INGAME-GEN: the same yaw/lean/crown bits on every machine

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace Poseidon::Asset::Formats::Procedural
{
namespace
{
bool IsVisual(float resolution)
{
    return resolution < 1000.0f;
}

bool IsGeometry(float resolution)
{
    return std::fabs(resolution - 1e13f) < 1e11f;
}

bool StartsWithComponent(const std::string& name)
{
    constexpr const char* key = "component";
    if (name.size() < 9)
        return false;
    for (size_t i = 0; i < 9; ++i)
        if (std::tolower(static_cast<unsigned char>(name[i])) != key[i])
            return false;
    return true;
}

// splitmix32 over the trunk's position (rounded to a centimetre) and the seed: every build of a block
// grows the same trees, and t1/t2 (different trunks) grow different ones.
uint32_t Hash(uint32_t x)
{
    x += 0x9e3779b9u;
    x = (x ^ (x >> 16)) * 0x85ebca6bu;
    x = (x ^ (x >> 13)) * 0xc2b2ae35u;
    return x ^ (x >> 16);
}

float Unit(uint32_t& state)
{
    state = Hash(state);
    return static_cast<float>(state >> 8) / 16777216.0f;
}

std::vector<const MLOD::WriteLod*> VisualLods(const MLOD::WriteModel& model)
{
    std::vector<const MLOD::WriteLod*> out;
    for (const auto& lod : model.lods)
        if (IsVisual(lod.resolution))
            out.push_back(&lod);
    std::stable_sort(out.begin(), out.end(),
                     [](const MLOD::WriteLod* a, const MLOD::WriteLod* b) { return a->resolution < b->resolution; });
    return out;
}
} // namespace

void GroupForestFacesByTexture(MLOD::WriteLod& lod)
{
    GroupForestFacesByCellAndTexture(lod, std::vector<uint32_t>(lod.faces.size(), 0u));
}

void GroupForestFacesByCellAndTexture(MLOD::WriteLod& lod, const std::vector<uint32_t>& cell)
{
    if (!lod.selections.empty() || lod.faces.size() < 2 || cell.size() != lod.faces.size())
        return;
    std::vector<uint32_t> cells;
    std::vector<std::pair<std::string, std::string>> keys;
    std::vector<uint64_t> group(lod.faces.size());
    for (size_t i = 0; i < lod.faces.size(); ++i)
    {
        const auto& f = lod.faces[i];
        size_t k = 0;
        while (k < keys.size() && !(keys[k].first == f.texture && keys[k].second == f.material))
            ++k;
        if (k == keys.size())
            keys.emplace_back(f.texture, f.material);
        size_t c = 0;
        while (c < cells.size() && cells[c] != cell[i])
            ++c;
        if (c == cells.size())
            cells.push_back(cell[i]);
        group[i] = (static_cast<uint64_t>(c) << 32) | static_cast<uint64_t>(k);
    }
    if (keys.size() < 2 && cells.size() < 2)
        return;
    std::vector<size_t> order(lod.faces.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return group[a] < group[b]; });
    std::vector<MLOD::WriteFace> faces;
    faces.reserve(lod.faces.size());
    for (size_t i : order)
        faces.push_back(std::move(lod.faces[i]));
    lod.faces = std::move(faces);
}

std::vector<ForestTrunk> FindForestTrunks(const MLOD::WriteLod& geometry)
{
    std::vector<ForestTrunk> trunks;
    for (const auto& selection : geometry.selections)
    {
        if (!StartsWithComponent(selection.name) || selection.points.empty())
            continue;
        ForestTrunk t;
        t.y0 = std::numeric_limits<float>::max();
        t.y1 = -std::numeric_limits<float>::max();
        double sx = 0, sz = 0;
        int n = 0;
        for (int32_t p : selection.points)
        {
            if (p < 0 || static_cast<size_t>(p) >= geometry.points.size())
                continue;
            const auto& v = geometry.points[static_cast<size_t>(p)].position;
            sx += v.x;
            sz += v.z;
            t.y0 = std::min(t.y0, v.y);
            t.y1 = std::max(t.y1, v.y);
            ++n;
        }
        if (n == 0)
            continue;
        t.x = static_cast<float>(sx / n);
        t.z = static_cast<float>(sz / n);
        for (int32_t p : selection.points)
        {
            if (p < 0 || static_cast<size_t>(p) >= geometry.points.size())
                continue;
            const auto& v = geometry.points[static_cast<size_t>(p)].position;
            t.radius = std::max(t.radius, std::hypot(v.x - t.x, v.z - t.z));
        }
        trunks.push_back(t);
    }
    return trunks;
}

void AppendTransformedLod(MLOD::WriteLod& dst, const MLOD::WriteLod& src, float yaw, float scale, float x, float y,
                          float z, const ForestTreeShape& shape)
{
    const float c = DetTrig::Cos(yaw), s = DetTrig::Sin(yaw);
    const auto pointBase = static_cast<int32_t>(dst.points.size());
    const auto normalBase = static_cast<int32_t>(dst.normals.size());
    float top = 0.0f;
    for (const auto& p : src.points)
        top = std::max(top, p.position.y);
    top = std::max(top, 1e-3f);
    // the lean: a rotation about the horizontal axis perpendicular to leanDir, pivot at the base
    const float lx = DetTrig::Sin(shape.leanDir), lz = DetTrig::Cos(shape.leanDir);
    const float cl = DetTrig::Cos(shape.lean), sl = DetTrig::Sin(shape.lean);
    dst.points.reserve(dst.points.size() + src.points.size());
    for (const auto& p : src.points)
    {
        MLOD::WritePoint q = p;
        // crown asymmetry in the tree's own frame, growing with height (the trunk base is untouched)
        const float t = std::clamp(p.position.y / top, 0.0f, 1.0f);
        float ox = p.position.x * (1.0f + shape.stretchX * t) + shape.shiftX * top * t * t;
        float oz = p.position.z * (1.0f + shape.stretchZ * t) + shape.shiftZ * top * t * t;
        float oy = p.position.y;
        if (shape.lean != 0.0f)
        {
            const float along = ox * lx + oz * lz; // the component in the lean direction
            const float nx = along * cl + oy * sl, ny = -along * sl + oy * cl;
            ox += (nx - along) * lx;
            oz += (nx - along) * lz;
            oy = ny;
        }
        const float px = ox * scale, pz = oz * scale;
        q.position.x = c * px + s * pz + x;
        q.position.z = -s * px + c * pz + z;
        q.position.y = oy * scale + y;
        dst.points.push_back(q);
    }
    dst.normals.reserve(dst.normals.size() + src.normals.size());
    for (const auto& n : src.normals)
    {
        Vector3 m;
        m.x = c * n.x + s * n.z;
        m.z = -s * n.x + c * n.z;
        m.y = n.y;
        dst.normals.push_back(m);
    }
    dst.faces.reserve(dst.faces.size() + src.faces.size());
    for (const auto& f : src.faces)
    {
        MLOD::WriteFace g = f;
        for (int i = 0; i < f.vertexCount; ++i)
        {
            g.vertices[i].point = f.vertices[i].point + pointBase;
            g.vertices[i].normal = f.vertices[i].normal < 0 ? -1 : f.vertices[i].normal + normalBase;
        }
        dst.faces.push_back(std::move(g));
    }
    dst.secondUVChannel = dst.secondUVChannel || src.secondUVChannel;
}

MLOD::WriteModel BuildForestBlock(const MLOD::WriteModel& stock, const std::vector<ForestBlockTree>& trees,
                                  const ForestBlockOptions& options, ForestBlockReport* report,
                                  std::vector<std::pair<std::string, MLOD::WriteModel>>* variantsOut)
{
    if (options.treeLods.empty() || options.treeLods.size() != options.resolutions.size())
        throw std::runtime_error("forest block: treeLods and resolutions must be non-empty and the same length");

    const MLOD::WriteLod* geometry = nullptr;
    for (const auto& lod : stock.lods)
        if (IsGeometry(lod.resolution))
            geometry = &lod;
    if (!geometry)
        throw std::runtime_error("forest block: the stock model has no Geometry LOD");
    const std::vector<ForestTrunk> trunks = FindForestTrunks(*geometry);
    if (trunks.empty())
        throw std::runtime_error("forest block: the stock Geometry LOD has no components");

    struct Candidate
    {
        std::vector<const MLOD::WriteLod*> lods;
        float weight;
        const std::string* label;
    };
    std::vector<Candidate> candidates;
    float total = 0.0f;
    for (const auto& t : trees)
    {
        if (!t.model || t.weight <= 0.0f)
            continue;
        Candidate c{VisualLods(*t.model), t.weight, &t.label};
        if (c.lods.empty())
            continue;
        total += t.weight;
        candidates.push_back(std::move(c));
    }
    if (candidates.empty())
        throw std::runtime_error("forest block: no tree with visual LODs");

    // Where the trees stand: every trunk, then the extra spots.
    struct Spot
    {
        float x, z, y;
        uint32_t key;
    };
    std::vector<Spot> spots;
    float minX = std::numeric_limits<float>::max(), maxX = -minX, minZ = minX, maxZ = -minX;
    for (const auto& t : trunks)
    {
        const uint32_t key = Hash(options.seed ^ Hash(static_cast<uint32_t>(std::lround(t.x * 100.0f)) ^
                                                      Hash(static_cast<uint32_t>(std::lround(t.z * 100.0f)))));
        spots.push_back({t.x, t.z, t.y0 - options.sink, key});
        minX = std::min(minX, t.x);
        maxX = std::max(maxX, t.x);
        minZ = std::min(minZ, t.z);
        maxZ = std::max(maxZ, t.z);
    }
    uint32_t extraState = Hash(options.seed * 7919u + 17u);
    for (int i = 0, tries = 0; i < options.extraTrees && tries < options.extraTrees * 40; ++tries)
    {
        const float x = minX + (maxX - minX) * Unit(extraState);
        const float z = minZ + (maxZ - minZ) * Unit(extraState);
        bool clear = true;
        float nearestY = 0.0f, nearestD = std::numeric_limits<float>::max();
        for (const auto& s : spots)
        {
            const float d = std::hypot(s.x - x, s.z - z);
            clear = clear && d >= options.minSpacing;
            if (d < nearestD)
            {
                nearestD = d;
                nearestY = s.y;
            }
        }
        if (!clear)
            continue;
        spots.push_back({x, z, nearestY, Hash(extraState)});
        ++i;
    }

    MLOD::WriteModel out;
    std::vector<MLOD::WriteLod> visual(options.treeLods.size());
    for (size_t i = 0; i < visual.size(); ++i)
        visual[i].resolution = options.resolutions[i];
    // TREE-LOD-CELLS: the cell of every face of the two nearest LODs (the cell its tree's trunk stands in)
    std::vector<std::vector<uint32_t>> faceCell(visual.size());
    // FOREST-PROXY: one entry per tree instead of its geometry
    struct ProxyTree
    {
        const Candidate* tree;
        int variant;
        float x, y, z, yaw, scale, lean, leanDir;
    };
    std::vector<ProxyTree> proxies;

    if (report)
    {
        report->trunks = static_cast<int>(trunks.size());
        report->trees = static_cast<int>(spots.size());
        report->picks.clear();
    }
    for (const auto& spot : spots)
    {
        uint32_t state = spot.key;
        float pick = Unit(state) * total;
        const Candidate* chosen = &candidates.back();
        for (const auto& c : candidates)
        {
            if (pick < c.weight)
            {
                chosen = &c;
                break;
            }
            pick -= c.weight;
        }
        // Stands, not salt and pepper: with clusterSize set, a cell of that size (in the block's frame, the
        // same cells for every block, so the overlapping t1/t2 pair agree) prefers one species group (the
        // label before its last '_': spruce_a/b/c are one), and a tree takes it with clusterCohesion's
        // odds. The pick above stays the first draw, so yaw and scale are unchanged by it.
        if (options.clusterSize > 0.0f)
        {
            auto group = [](const std::string& l) { return l.substr(0, l.find_last_of('_')); };
            const auto cx = static_cast<int32_t>(std::floor(spot.x / options.clusterSize));
            const auto cz = static_cast<int32_t>(std::floor(spot.z / options.clusterSize));
            uint32_t cell = Hash(static_cast<uint32_t>(cx) * 73856093u ^ static_cast<uint32_t>(cz) * 19349663u);
            uint32_t own = Hash(spot.key ^ 0x51ed270bu);
            if (Unit(own) < options.clusterCohesion)
            {
                float g = Unit(cell) * total;
                const Candidate* lead = &candidates.back();
                for (const auto& c : candidates)
                {
                    if (g < c.weight)
                    {
                        lead = &c;
                        break;
                    }
                    g -= c.weight;
                }
                const std::string want = group(*lead->label);
                float sub = 0.0f;
                for (const auto& c : candidates)
                    if (group(*c.label) == want)
                        sub += c.weight;
                float s = Unit(own) * sub;
                for (const auto& c : candidates)
                {
                    if (group(*c.label) != want)
                        continue;
                    chosen = &c;
                    if (s < c.weight)
                        break;
                    s -= c.weight;
                }
            }
        }
        const float yaw = Unit(state) * 6.2831853f;
        const float scale = options.scaleMin + (options.scaleMax - options.scaleMin) * Unit(state);
        // drawn after yaw and scale, so a block built without them keeps its trees exactly
        ForestTreeShape shape;
        if (options.leanMaxDegrees > 0.0f || options.crownAsym > 0.0f)
        {
            uint32_t sh = Hash(spot.key ^ 0x7a3c19d5u);
            const float u = Unit(sh);
            shape.lean = options.leanMaxDegrees * 0.0174533f * u * u; // most trees nearly straight
            shape.leanDir = Unit(sh) * 6.2831853f;
            shape.stretchX = options.crownAsym * (Unit(sh) * 2.0f - 1.0f);
            shape.stretchZ = options.crownAsym * (Unit(sh) * 2.0f - 1.0f);
            const float side = Unit(sh) * 6.2831853f;
            shape.shiftX = options.crownAsym * 0.1f * DetTrig::Sin(side);
            shape.shiftZ = options.crownAsym * 0.1f * DetTrig::Cos(side);
        }
        if (options.proxyTrees)
        {
            uint32_t vs = Hash(spot.key ^ 0x2545f491u);
            const int variant = static_cast<int>(vs % static_cast<uint32_t>(std::max(1, options.variants)));
            proxies.push_back({chosen, variant, spot.x, spot.y, spot.z, yaw, scale, shape.lean, shape.leanDir});
            if (report)
                report->picks.push_back(*chosen->label);
            continue;
        }
        for (size_t i = 0; i < visual.size(); ++i)
        {
            const int want = std::max(0, options.treeLods[i]);
            const MLOD::WriteLod* src =
                chosen->lods[std::min(static_cast<size_t>(want), chosen->lods.size() - 1)];
            const size_t facesBefore = visual[i].faces.size();
            AppendTransformedLod(visual[i], *src, yaw, scale, spot.x, spot.y, spot.z, shape);
            if (i < 2 && options.lodCells > 0.0f)
            {
                const auto cx = static_cast<int32_t>(std::floor(spot.x / options.lodCells));
                const auto cz = static_cast<int32_t>(std::floor(spot.z / options.lodCells));
                const uint32_t key = (static_cast<uint32_t>(cx) & 0xFFFFu) << 16 | (static_cast<uint32_t>(cz) & 0xFFFFu);
                faceCell[i].resize(facesBefore, 0u);
                faceCell[i].resize(visual[i].faces.size(), key);
            }
        }
        if (report)
            report->picks.push_back(*chosen->label);
    }

    // The per-LOD properties of a tree LOD chain (the block's visual LODs, or a FOREST-PROXY variant's).
    const auto finishTreeLods = [&](std::vector<MLOD::WriteLod>& lods, bool cells)
    {
        for (size_t i = 0; i < lods.size(); ++i)
            if (static_cast<int>(i) < options.shadowCoarser && i + 1 < lods.size())
                lods[i].properties.push_back({"shadowcoarser", "1"});
        for (auto& lod : lods)
        {
            const size_t li = static_cast<size_t>(&lod - lods.data());
            if (options.groupByTexture && cells && li < 2 && options.lodCells > 0.0f)
                GroupForestFacesByCellAndTexture(lod, faceCell[li]);
            else if (options.groupByTexture)
                GroupForestFacesByTexture(lod);
            if (options.facePairs)
                lod.properties.push_back({"facepairs", "1"});
            if (options.barkPom && &lod == &lods.front())
                lod.properties.push_back({"barkpom", "1"});
            if (options.lodFade && &lod == &lods.front())
                lod.properties.push_back({"lodfade", "1"});
            if (options.interiorHeight > 0.0f)
                lod.properties.push_back({"forestinterior", std::to_string(options.interiorHeight) + " " +
                                                                std::to_string(options.interiorFloor)});
        }
    };

    if (options.proxyTrees)
    {
        // FOREST-PROXY: the variants the trees use, each a whole tree LOD chain with its crown asymmetry baked
        // (the hash of species and variant), upright, unscaled, its trunk base at the origin.
        std::vector<std::pair<std::string, MLOD::WriteModel>> variants;
        std::vector<size_t> variantOf(proxies.size());
        for (size_t p = 0; p < proxies.size(); ++p)
        {
            const ProxyTree& pt = proxies[p];
            const std::string name = *pt.tree->label + "_v" + std::to_string(pt.variant);
            size_t at = 0;
            while (at < variants.size() && variants[at].first != name)
                ++at;
            if (at == variants.size())
            {
                ForestTreeShape asym;
                if (options.crownAsym > 0.0f)
                {
                    uint32_t sh = 0x7a3c19d5u;
                    for (char ch : name)
                        sh = Hash(sh ^ static_cast<uint8_t>(ch));
                    asym.stretchX = options.crownAsym * (Unit(sh) * 2.0f - 1.0f);
                    asym.stretchZ = options.crownAsym * (Unit(sh) * 2.0f - 1.0f);
                    const float side = Unit(sh) * 6.2831853f;
                    asym.shiftX = options.crownAsym * 0.1f * DetTrig::Sin(side);
                    asym.shiftZ = options.crownAsym * 0.1f * DetTrig::Cos(side);
                }
                std::vector<MLOD::WriteLod> lods(options.treeLods.size());
                for (size_t i = 0; i < lods.size(); ++i)
                {
                    lods[i].resolution = options.resolutions[i];
                    const int want = std::max(0, options.treeLods[i]);
                    const MLOD::WriteLod* src =
                        pt.tree->lods[std::min(static_cast<size_t>(want), pt.tree->lods.size() - 1)];
                    AppendTransformedLod(lods[i], *src, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, asym);
                    // GROVE-OPAQUE: a tree level of opaque leaf pieces stays one the renderer reduces per
                    // cluster (EngineWgpu ClusterFoliageEnabled).
                    for (const auto& prop : src->properties)
                        if (prop.name == "clusterfoliage")
                            lods[i].properties.push_back(prop);
                }
                finishTreeLods(lods, false);
                // origin = trunk base (FOREST-INTERIOR reads model y as height above the ground; LODShape takes
                // `autocenter` from LOD 0 when there is no Geometry LOD)
                lods.front().properties.push_back({"autocenter", "0"});
                for (auto& lod : lods) // per-crown radial normals, as in a block (EngineWgpu FOREST-PROXY)
                    lod.properties.push_back({"forestcrowns", "1"});
                MLOD::WriteModel m;
                m.lods = std::move(lods);
                variants.emplace_back(name, std::move(m));
            }
            variantOf[p] = at;
        }

        MLOD::WriteLod near;
        near.resolution = options.resolutions.front();
        near.properties.push_back({"proxyonly", "1"});
        near.properties.push_back({"proxyground", std::to_string(options.sink)});
        MLOD::WriteLod far;
        far.resolution = options.voxResolution;
        const std::string slash(1, '\\');
        for (size_t p = 0; p < proxies.size(); ++p)
        {
            const ProxyTree& pt = proxies[p];
            // The tree's frame, exactly as AppendTransformedLod turns a point: the lean (a rotation about the
            // horizontal axis across leanDir) and then the yaw about +y.
            const float lx = DetTrig::Sin(pt.leanDir), lz = DetTrig::Cos(pt.leanDir);
            const float cl = DetTrig::Cos(pt.lean), sl = DetTrig::Sin(pt.lean);
            const float c = DetTrig::Cos(pt.yaw), sn = DetTrig::Sin(pt.yaw);
            const auto turn = [&](float px, float py, float pz)
            {
                Vector3 v;
                v.x = c * px + sn * pz;
                v.y = py;
                v.z = -sn * px + c * pz;
                return v;
            };
            const Vector3 up = turn(sl * lx, cl, sl * lz);
            const float d = lz * cl - lz;
            const Vector3 dir = turn(d * lx, -lz * sl, 1.0f + d * lz);
            // p0 the trunk base; p0-p1 the shortest edge (the direction, its length the tree's scale),
            // p0-p2 the next (up, twice as long) -- ShapeLOD.cpp's proxy convention.
            const auto base = static_cast<int32_t>(near.points.size());
            const Vector3 p0{pt.x, pt.y, pt.z};
            for (const Vector3& q : {p0, Vector3{p0.x + dir.x * pt.scale, p0.y + dir.y * pt.scale, p0.z + dir.z * pt.scale},
                                     Vector3{p0.x + up.x * 2.0f * pt.scale, p0.y + up.y * 2.0f * pt.scale,
                                             p0.z + up.z * 2.0f * pt.scale}})
            {
                MLOD::WritePoint wp;
                wp.position = q;
                near.points.push_back(wp);
            }
            MLOD::WriteFace f;
            f.vertexCount = 3;
            for (int k = 0; k < 3; ++k)
                f.vertices[k].point = base + k;
            MLOD::WriteNamedSelection sel;
            const std::string id = (p + 1 < 10 ? "0" : "") + std::to_string(p + 1);
            sel.name = "proxy:" + options.proxyPrefix + slash + variants[variantOf[p]].first + "." + id;
            sel.points = {base, base + 1, base + 2};
            sel.faces = {static_cast<int32_t>(near.faces.size())};
            near.faces.push_back(f);
            near.selections.push_back(std::move(sel));
            // what FOREST-VOX bakes and hands over to: every tree's coarsest level where it stands
            const auto& vlods = variants[variantOf[p]].second.lods;
            ForestTreeShape lean;
            lean.lean = pt.lean;
            lean.leanDir = pt.leanDir;
            AppendTransformedLod(far, vlods.back(), pt.yaw, pt.scale, pt.x, pt.y, pt.z, lean);
        }
        if (options.groupByTexture)
            GroupForestFacesByTexture(far);
        if (options.facePairs)
            far.properties.push_back({"facepairs", "1"});
        far.properties.push_back({"voxsource", "1"});
        if (options.interiorHeight > 0.0f)
            far.properties.push_back({"forestinterior", std::to_string(options.interiorHeight) + " " +
                                                           std::to_string(options.interiorFloor)});
        visual.clear();
        visual.push_back(std::move(near));
        visual.push_back(std::move(far));
        if (variantsOut)
            *variantsOut = std::move(variants);
    }
    else
        finishTreeLods(visual, true);

    // One section per texture: every tree appends its wood then its leaves, so a block LOD alternated
    // bark/needles/bark/... ~40 times, and an alpha-ordered MLOD keeps the file order -- each change of
    // texture is a section, an indirect draw per view and a cull tally (TreeGenerator's
    // GroupFacesByTexture, the same fix for one tree). Depth-tested cutouts draw the same picture in
    // any order. And `facepairs`: every cutout face of a generated tree has its reverse twin at the same
    // place (TreeGenerator MeshLeaves / MeshIndividualLeaves), so a renderer may cull back faces in every
    // pass without losing a pixel (EngineWgpu FOREST-TREES paired cutouts). (finishTreeLods above.)
    // The visual LODs first (by resolution), then the stock model's others unchanged.
    for (auto& lod : visual)
        out.lods.push_back(std::move(lod));
    for (const auto& lod : stock.lods)
        if (!IsVisual(lod.resolution))
            out.lods.push_back(lod);

    // Placement. A .wrp places a block by its BOUNDING CENTRE in x/z and Landscape::ObjectCreate drops it
    // until its model origin meets the ground. The stock ODOL is stored centred (the IR is in that frame);
    // an MLOD would be re-centred on its own box, which the taller trees change, and the block would slide
    // sideways. So: no auto-centring, x/z left in the stock's centred frame, and y moved so the lowest trunk
    // base is the origin (what ObjectCreate puts on the ground).
    float ground = std::numeric_limits<float>::max();
    for (const auto& t : trunks)
        ground = std::min(ground, t.y0);
    if (options.halfTurn)
    {
        // A rotation about y, so the winding is unchanged.
        for (auto& lod : out.lods)
        {
            for (auto& p : lod.points)
            {
                p.position.x = -p.position.x;
                p.position.z = -p.position.z;
            }
            for (auto& n : lod.normals)
            {
                n.x = -n.x;
                n.z = -n.z;
            }
        }
    }
    if (options.groundToOrigin)
    {
        for (auto& lod : out.lods)
            for (auto& p : lod.points)
                p.position.y -= ground;
        for (auto& lod : out.lods)
        {
            if (!IsGeometry(lod.resolution))
                continue;
            bool found = false;
            for (auto& prop : lod.properties)
                if (prop.name == "autocenter")
                {
                    prop.value = "0";
                    found = true;
                }
            if (!found)
                lod.properties.push_back({"autocenter", "0"});
        }
    }
    if (report)
        report->ground = ground;
    if (report)
    {
        report->triangles.clear();
        for (size_t i = 0; i < out.lods.size() && IsVisual(out.lods[i].resolution); ++i)
        {
            size_t tris = 0;
            for (const auto& f : out.lods[i].faces)
                tris += f.vertexCount == 4 ? 2 : 1;
            report->triangles.push_back(tris);
        }
    }
    return out;
}

SingleTreeReport DescribeSingleStock(const MLOD::WriteModel& stock)
{
    SingleTreeReport r;
    const std::vector<const MLOD::WriteLod*> visual = VisualLods(stock);
    if (visual.empty())
        throw std::runtime_error("single tree: the stock model has no visual LOD");
    const MLOD::WriteLod& lod0 = *visual.front();
    for (int k = 0; k < 3; ++k)
    {
        r.stockMin[k] = std::numeric_limits<float>::max();
        r.stockMax[k] = -std::numeric_limits<float>::max();
    }
    for (const auto& p : lod0.points)
    {
        const float v[3] = {p.position.x, p.position.y, p.position.z};
        for (int k = 0; k < 3; ++k)
        {
            r.stockMin[k] = std::min(r.stockMin[k], v[k]);
            r.stockMax[k] = std::max(r.stockMax[k], v[k]);
        }
    }
    if (lod0.points.empty())
        for (int k = 0; k < 3; ++k)
            r.stockMin[k] = r.stockMax[k] = 0.0f;
    const MLOD::WriteLod* geometry = nullptr;
    for (const auto& lod : stock.lods)
        if (IsGeometry(lod.resolution))
            geometry = &lod;
    std::vector<ForestTrunk> trunks;
    if (geometry)
        trunks = FindForestTrunks(*geometry);
    r.components = static_cast<int>(trunks.size());
    if (!trunks.empty())
    {
        // the trunk: the lowest component (a tree's Geometry is its trunk; a bush's one blob)
        r.trunk = trunks.front();
        for (const auto& t : trunks)
            if (t.y0 < r.trunk.y0)
                r.trunk = t;
    }
    else
    {
        r.trunk.x = 0.5f * (r.stockMin[0] + r.stockMax[0]);
        r.trunk.z = 0.5f * (r.stockMin[2] + r.stockMax[2]);
        r.trunk.y0 = r.stockMin[1];
        r.trunk.y1 = r.stockMax[1];
    }
    // a component that reaches below the visual foot (a collision box sunk into the ground) is not the foot
    r.ground = std::max(r.trunk.y0, r.stockMin[1] - 0.5f);
    return r;
}

MLOD::WriteModel BuildSingleTree(const MLOD::WriteModel& stock, const MLOD::WriteModel& tree,
                                 const SingleTreeOptions& options, SingleTreeReport* reportOut)
{
    if (options.treeLods.empty() || options.treeLods.size() != options.resolutions.size())
        throw std::runtime_error("single tree: treeLods and resolutions must be non-empty and the same length");
    const std::vector<const MLOD::WriteLod*> src = VisualLods(tree);
    if (src.empty())
        throw std::runtime_error("single tree: the tree has no visual LOD");
    SingleTreeReport r = DescribeSingleStock(stock);

    float treeTop = 0.0f, tMinX = 0, tMaxX = 0, tMinZ = 0, tMaxZ = 0;
    for (const auto& p : src.front()->points)
    {
        treeTop = std::max(treeTop, p.position.y);
        tMinX = std::min(tMinX, p.position.x);
        tMaxX = std::max(tMaxX, p.position.x);
        tMinZ = std::min(tMinZ, p.position.z);
        tMaxZ = std::max(tMaxZ, p.position.z);
    }
    r.treeHeight = treeTop;
    const float stockHeight = r.stockMax[1] - r.ground;
    r.scale = options.scale > 0.0f ? options.scale
              : (options.fitHeight && treeTop > 1e-3f && stockHeight > 0.05f) ? stockHeight / treeTop
                                                                                : 1.0f;
    // HEDGE ROW (options.row): copies of the tree along the stock box's long horizontal axis, each on its own
    // hashed yaw, spaced so their crowns overlap a little; the whole row is then fitted like one crown.
    const bool alongX = (r.stockMax[0] - r.stockMin[0]) >= (r.stockMax[2] - r.stockMin[2]);
    const float span = alongX ? r.stockMax[0] - r.stockMin[0] : r.stockMax[2] - r.stockMin[2];
    const float crown = std::max(0.3f, 0.5f * ((tMaxX - tMinX) + (tMaxZ - tMinZ)) * r.scale);
    int copies = 1;
    if (options.row > 0)
        copies = options.row;
    else if (options.row < 0)
        copies = std::clamp(static_cast<int>(std::lround(span / (crown * 0.75f))), 2, 10);
    struct Copy
    {
        float x, z, yaw;
    };
    std::vector<Copy> place;
    if (copies == 1)
        place.push_back({r.trunk.x, r.trunk.z, options.yaw});
    else
    {
        uint32_t state = 0x6c8e9cf5u;
        const float c0 = alongX ? r.stockMin[0] : r.stockMin[2];
        const float across = alongX ? 0.5f * (r.stockMin[2] + r.stockMax[2]) : 0.5f * (r.stockMin[0] + r.stockMax[0]);
        const float step = span / static_cast<float>(copies);
        for (int k = 0; k < copies; ++k)
        {
            const float a = c0 + step * (static_cast<float>(k) + 0.5f) + step * 0.2f * (Unit(state) - 0.5f);
            const float b = across + crown * 0.15f * (Unit(state) - 0.5f);
            const float yaw = Unit(state) * 6.2831853f;
            place.push_back(alongX ? Copy{a, b, yaw} : Copy{b, a, yaw});
        }
    }

    const float fy = r.ground - options.sink;
    std::vector<MLOD::WriteLod> visual(options.treeLods.size());
    for (size_t i = 0; i < visual.size(); ++i)
    {
        MLOD::WriteLod& lod = visual[i];
        lod.resolution = options.resolutions[i];
        const MLOD::WriteLod* s = src[std::min(static_cast<size_t>(std::max(0, options.treeLods[i])), src.size() - 1)];
        MLOD::WriteLod wood; // SNAG (options.bare): only the faces on the bark texture
        if (options.bare)
        {
            wood = *s;
            wood.faces.clear();
            for (const auto& f : s->faces)
            {
                std::string tex = f.texture;
                std::transform(tex.begin(), tex.end(), tex.begin(),
                               [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
                if (tex.find("_bark_co") != std::string::npos)
                    wood.faces.push_back(f);
            }
            s = &wood;
        }
        for (const Copy& c : place)
            AppendTransformedLod(lod, *s, c.yaw, r.scale, c.x, fy, c.z);
    }
    if (options.fitWidth && options.scale <= 0.0f && !visual.front().points.empty())
    {
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        for (const auto& p : visual.front().points)
        {
            lo[0] = std::min(lo[0], p.position.x);
            hi[0] = std::max(hi[0], p.position.x);
            lo[1] = std::min(lo[1], p.position.z);
            hi[1] = std::max(hi[1], p.position.z);
        }
        const auto fit = [&](float stockSpan, float treeSpan)
        {
            if (treeSpan < 1e-3f || stockSpan < 1e-3f)
                return 1.0f;
            return std::clamp(stockSpan / treeSpan, 1.0f / options.maxWidthRatio, options.maxWidthRatio);
        };
        r.scaleX = fit(r.stockMax[0] - r.stockMin[0], hi[0] - lo[0]);
        r.scaleZ = fit(r.stockMax[2] - r.stockMin[2], hi[1] - lo[1]);
        // isotropic: one factor for x and z (the geometric mean, clamped again). An anisotropic stretch smears a
        // tree's twig cards and leaves sideways (seen as horizontal streaks on the s8 spruces).
        if (options.fitIsotropic)
        {
            const float k = std::clamp(std::sqrt(r.scaleX * r.scaleZ), 1.0f / options.maxWidthRatio, options.maxWidthRatio);
            r.scaleX = r.scaleZ = k;
        }
    }
    // stretched about the stock box centre (a single tree: its trunk)
    const float fx = copies == 1 ? r.trunk.x : 0.5f * (r.stockMin[0] + r.stockMax[0]);
    const float fz = copies == 1 ? r.trunk.z : 0.5f * (r.stockMin[2] + r.stockMax[2]);
    for (size_t i = 0; i < visual.size(); ++i)
    {
        MLOD::WriteLod& lod = visual[i];
        const MLOD::WriteLod* s = src[std::min(static_cast<size_t>(std::max(0, options.treeLods[i])), src.size() - 1)];
        if (r.scaleX != 1.0f || r.scaleZ != 1.0f)
        {
            for (auto& p : lod.points)
            {
                p.position.x = fx + (p.position.x - fx) * r.scaleX;
                p.position.z = fz + (p.position.z - fz) * r.scaleZ;
            }
            // normals of a stretched surface: scale by the inverse and renormalise
            for (auto& n : lod.normals)
            {
                n.x /= r.scaleX;
                n.z /= r.scaleZ;
                const float len = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
                if (len > 1e-6f)
                {
                    n.x /= len;
                    n.y /= len;
                    n.z /= len;
                }
            }
        }
        // GROVE-OPAQUE: a level of opaque leaf pieces stays one the renderer reduces per cluster
        for (const auto& prop : s->properties)
            if (prop.name == "clusterfoliage")
                lod.properties.push_back(prop);
        if (static_cast<int>(i) < options.shadowCoarser && i + 1 < visual.size())
            lod.properties.push_back({"shadowcoarser", "1"});
        if (options.groupByTexture)
            GroupForestFacesByTexture(lod);
        if (options.facePairs)
            lod.properties.push_back({"facepairs", "1"});
        if (options.barkPom && i == 0)
            lod.properties.push_back({"barkpom", "1"});
        if (options.lodFade && i == 0)
            lod.properties.push_back({"lodfade", "1"});
        if (options.forestCrowns)
            lod.properties.push_back({"forestcrowns", "1"});
    }
    visual.front().properties.push_back({"autocenter", "0"});

    MLOD::WriteModel out;
    for (auto& lod : visual)
        out.lods.push_back(std::move(lod));
    for (const auto& lod : stock.lods)
        if (!IsVisual(lod.resolution))
            out.lods.push_back(lod);

    if (options.groundToOrigin)
    {
        for (auto& lod : out.lods)
            for (auto& p : lod.points)
                p.position.y -= r.ground;
        for (auto& lod : out.lods)
        {
            if (!IsGeometry(lod.resolution))
                continue;
            bool found = false;
            for (auto& prop : lod.properties)
                if (prop.name == "autocenter")
                {
                    prop.value = "0";
                    found = true;
                }
            if (!found)
                lod.properties.push_back({"autocenter", "0"});
        }
    }
    r.triangles.clear();
    for (size_t i = 0; i < out.lods.size() && IsVisual(out.lods[i].resolution); ++i)
    {
        size_t tris = 0;
        for (const auto& f : out.lods[i].faces)
            tris += f.vertexCount == 4 ? 2 : 1;
        r.triangles.push_back(tris);
    }
    if (reportOut)
        *reportOut = r;
    return out;
}

} // namespace Poseidon::Asset::Formats::Procedural
