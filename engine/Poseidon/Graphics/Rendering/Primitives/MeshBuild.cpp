#include <Poseidon/Graphics/Rendering/Primitives/MeshBuild.hpp>
#include <Poseidon/Graphics/Rendering/Primitives/Poly.hpp>
#include <Poseidon/Graphics/Rendering/Shape/Shape.hpp>

#include <algorithm>
#include <climits>
#include <cmath>
#include <vector>

namespace Poseidon::render::mesh
{

int CountIndices(const Shape& src)
{
    int indices = 0;
    for (Offset o = src.BeginFaces(); o < src.EndFaces(); src.NextFace(o))
    {
        const Poly& poly = src.Face(o);
        PoseidonAssert(poly.N() >= 3);
        indices += (poly.N() - 2) * 3;
    }
    return indices;
}

void BuildVertices(const Shape& src, SVertex* out)
{
    // Some shadow LODs retain the tangent-frame flag after their optional
    // tangent streams have been stripped. Treat that as no frame rather than
    // indexing an absent stream while warming the shadow cache.
    const bool hasTangentFrame = src.HasTangentFrame() && src.NTangent() >= src.NVertex() &&
                                 src.NBinormal() >= src.NVertex();
    // Shadow-volume LODs in legacy P3Ds may contain positions and faces but
    // omit UVs and/or normals. The former pointer-based walk dereferenced both
    // streams unconditionally and crashed while the shadow cache built its
    // first WGPU vertex buffer. Supply neutral attributes for those valid,
    // position-only meshes instead.
    const int n = src.NVertex();
    const int normals = src.NNorm();
    const int texcoords = src.NTex();
    const bool hasUv1 = src.HasUV1();
    for (int vertexIndex = 0; vertexIndex < n; ++vertexIndex)
    {
        Vector3Val pos = src.Pos(vertexIndex);
        Vector3Val norm = vertexIndex < normals ? src.Norm(vertexIndex) : V3Up;
        const UVPair uv = vertexIndex < texcoords ? src.UV(vertexIndex) : UVPair{0.0f, 0.0f};
        out->pos = Vector3P(pos.X(), pos.Y(), pos.Z());
        // Normals are negated (matches the D3D convention).
        out->norm = Vector3P(-norm.X(), -norm.Y(), -norm.Z());
        out->t0 = uv;
        out->t1 = hasUv1 ? src.UV1(vertexIndex) : uv;
        // Non-conform path: the per-instance conform mode is 0, so the shader ignores
        // this. Only BuildOrigVertices (the conform path) sets a meaningful value.
        out->conform = 0;
        if (hasTangentFrame)
        {
            Vector3Val tangent = src.Tangent(vertexIndex);
            Vector3Val binormal = src.Binormal(vertexIndex);
            out->tangent = Vector3P(-tangent.X(), -tangent.Y(), -tangent.Z());
            out->binormal = Vector3P(-binormal.X(), -binormal.Y(), -binormal.Z());
        }
        else
        {
            out->tangent = Vector3P(0, 0, 0);
            out->binormal = Vector3P(0, 0, 0);
        }
        out++;
    }
}

void BuildOrigVertices(const Shape& src, SVertex* out)
{
    for (int i = 0; i < src.NVertex(); i++)
    {
        Vector3Val pos = src.OrigPos(i);
        Vector3Val norm = src.OrigNorm(i);
        out->pos = Vector3P(pos.X(), pos.Y(), pos.Z());
        // Normals are negated (matches the D3D convention), same as BuildVertices.
        out->norm = Vector3P(-norm.X(), -norm.Y(), -norm.Z());
        out->t0 = src.UV(i);
        out->t1 = src.HasUV1() ? src.UV1(i) : src.UV(i);
        // Per-vertex conform selector from the ORIGINAL clip (Object::Animate clears
        // ClipLandKeep as it conforms, so the current clip would be wrong): 1 = Keep
        // (SurfaceY + height above surface), 2 = On (pin to SurfaceY), 0 = rigid.
        ClipFlags clip = src.OrigClip(i);
        out->conform = (clip & ClipLandKeep) ? 1u : ((clip & ClipLandOn) ? 2u : 0u);
        if (src.HasTangentFrame())
        {
            Vector3Val tangent = src.Tangent(i);
            Vector3Val binormal = src.Binormal(i);
            out->tangent = Vector3P(-tangent.X(), -tangent.Y(), -tangent.Z());
            out->binormal = Vector3P(-binormal.X(), -binormal.Y(), -binormal.Z());
        }
        else
        {
            out->tangent = Vector3P(0, 0, 0);
            out->binormal = Vector3P(0, 0, 0);
        }
        out++;
    }
}

void BuildIndices(const Shape& src, VertexIndex* out)
{
    for (Offset o = src.BeginFaces(); o < src.EndFaces(); src.NextFace(o))
    {
        const Poly& poly = src.Face(o);
        for (int i = 2; i < poly.N(); i++)
        {
            *out++ = poly.GetVertex(0);
            *out++ = poly.GetVertex(i - 1);
            *out++ = poly.GetVertex(i);
        }
    }
}

bool HasAuthoredSectionTangentFrame(const Shape& src, int section)
{
    if (!src.HasTangentFrame() || src.NTangent()<src.NVertex() || src.NBinormal()<src.NVertex() ||
        section<0 || section>=src.NSections()) return false;
    const ShapeSection& range=src.GetSection(section);
    bool referenced=false;
    for (Offset f=range.beg;f<range.end;src.NextFace(f))
    {
        const Poly& face=src.Face(f);
        if(face.N()<3) return false;
        for(int corner=0;corner<face.N();++corner)
        {
            if(!src.HasAuthoredTangentVertex(face.GetVertex(corner))) return false;
            referenced=true;
        }
    }
    return referenced;
}

void BuildSections(const Shape& src, AutoArray<MeshSection>& out)
{
    out.Realloc(src.NSections());
    out.Resize(src.NSections());
    int start = 0;
    for (int i = 0; i < src.NSections(); i++)
    {
        const ShapeSection& sec = src.GetSection(i);
        int size = 0;
        int minV = INT_MAX;
        int maxV = 0;
        for (Offset o = sec.beg; o < sec.end; src.NextFace(o))
        {
            const Poly& face = src.Face(o);
            PoseidonAssert(face.N() >= 3);
            size += (face.N() - 2) * 3;
            for (int vv = 0; vv < face.N(); vv++)
            {
                int vi = face.GetVertex(vv);
                if (vi < minV)
                    minV = vi;
                if (vi > maxV)
                    maxV = vi;
            }
        }
        out[i].beg = start;
        out[i].end = start + size;
        out[i].begVertex = minV;
        out[i].endVertex = maxV + 1;
        start += size;
    }
}

namespace
{
// Forsyth, "Linear-Speed Vertex Cache Optimisation" (2006), the reference constants.
constexpr int kCacheSize = 32;
float VertexScore(int cachePos, int remaining)
{
    if (remaining == 0)
        return -1.0f;
    float score = 0.0f;
    if (cachePos >= 0)
    {
        if (cachePos < 3)
            score = 0.75f;
        else
            score = std::pow(1.0f - float(cachePos - 3) / float(kCacheSize - 3), 1.5f);
    }
    return score + 2.0f * std::pow(float(remaining), -0.5f);
}

// One section: `tri` triangles of local vertex ids 0..nv-1 (in place).
void ForsythOrder(std::vector<int>& tri, int nv)
{
    const int nt = int(tri.size() / 3);
    if (nt < 2)
        return;
    std::vector<int> remaining(nv, 0), offset(nv + 1, 0), cachePos(nv, -1);
    for (int v : tri)
        remaining[v]++;
    for (int v = 0; v < nv; v++)
        offset[v + 1] = offset[v] + remaining[v];
    std::vector<int> vertTris(offset[nv]), fill(offset.begin(), offset.end() - 1);
    for (int t = 0; t < nt; t++)
        for (int k = 0; k < 3; k++)
            vertTris[fill[tri[3 * t + k]]++] = t;
    std::vector<float> vscore(nv), tscore(nt);
    for (int v = 0; v < nv; v++)
        vscore[v] = VertexScore(-1, remaining[v]);
    for (int t = 0; t < nt; t++)
        tscore[t] = vscore[tri[3 * t]] + vscore[tri[3 * t + 1]] + vscore[tri[3 * t + 2]];
    std::vector<char> done(nt, 0);
    std::vector<int> out;
    out.reserve(tri.size());
    std::vector<int> cache, next;
    cache.reserve(kCacheSize + 3);
    int scan = 0; // lowest triangle not yet emitted, for the fallback search
    int best = -1;
    for (int emitted = 0; emitted < nt; emitted++)
    {
        if (best < 0)
            best = scan; // nothing left at the cached vertices (a leaf done): the next one in input order, O(n)
        done[best] = 1;
        while (scan < nt && done[scan])
            scan++;
        const int* v = &tri[3 * best];
        for (int k = 0; k < 3; k++)
        {
            out.push_back(v[k]);
            // drop `best` from the vertex's open triangle list
            int* b = &vertTris[offset[v[k]]];
            int n = remaining[v[k]];
            for (int i = 0; i < n; i++)
                if (b[i] == best)
                {
                    b[i] = b[n - 1];
                    break;
                }
            remaining[v[k]]--;
        }
        // new cache: this triangle's vertices first, then the old entries
        next.assign(v, v + 3);
        for (int c : cache)
            if (c != v[0] && c != v[1] && c != v[2])
                next.push_back(c);
        for (size_t i = kCacheSize; i < next.size(); i++)
            cachePos[next[i]] = -1;
        if (next.size() > size_t(kCacheSize))
        {
            // the evicted ones change score too
            for (size_t i = kCacheSize; i < next.size(); i++)
            {
                const int u = next[i];
                vscore[u] = VertexScore(-1, remaining[u]);
                for (int j = 0; j < remaining[u]; j++)
                {
                    const int t = vertTris[offset[u] + j];
                    tscore[t] = vscore[tri[3 * t]] + vscore[tri[3 * t + 1]] + vscore[tri[3 * t + 2]];
                }
            }
            next.resize(kCacheSize);
        }
        cache.swap(next);
        for (int i = 0; i < int(cache.size()); i++)
        {
            cachePos[cache[i]] = i;
            vscore[cache[i]] = VertexScore(i, remaining[cache[i]]);
        }
        best = -1;
        float bs = -1e30f;
        for (int u : cache)
            for (int j = 0; j < remaining[u]; j++)
            {
                const int t = vertTris[offset[u] + j];
                const float sc = vscore[tri[3 * t]] + vscore[tri[3 * t + 1]] + vscore[tri[3 * t + 2]];
                tscore[t] = sc;
                if (sc > bs || (sc == bs && t < best))
                {
                    bs = sc;
                    best = t;
                }
            }
    }
    tri.swap(out);
}
} // namespace

size_t OptimizeSectionVertexCache(VertexIndex* indices, const AutoArray<MeshSection>& sections)
{
    size_t moved = 0;
    std::vector<int> tri;
    for (int s = 0; s < sections.Size(); s++)
    {
        const MeshSection& sec = sections[s];
        const int n = sec.end - sec.beg;
        if (n < 6 || sec.endVertex <= sec.begVertex)
            continue;
        tri.resize(size_t(n));
        for (int i = 0; i < n; i++)
            tri[i] = int(indices[sec.beg + i]) - sec.begVertex;
        ForsythOrder(tri, sec.endVertex - sec.begVertex);
        for (int i = 0; i < n; i++)
        {
            const VertexIndex v = VertexIndex(tri[i] + sec.begVertex);
            moved += indices[sec.beg + i] != v;
            indices[sec.beg + i] = v;
        }
    }
    return moved / 3;
}

} // namespace Poseidon::render::mesh
