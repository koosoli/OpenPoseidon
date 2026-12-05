// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// WGR_WINDOW_GLASS: which building textures are window panes, and which of their texels are
// glass. Pure functions of names and alpha numbers (no engine types) so the renderer's surface
// classifier (engine/WgpuRenderer/ReflectMaterial.hpp) and the gameplay side that breaks the
// panes (World/Effects/WindowGlass.cpp) read a window the same way, and the rule is unit-testable
// on its own (tests/unit/engine/WgpuRenderer/test_reflect_material.cpp).
//
// OFP draws a window as a frame texture with a punched hole (DXT1, cutout) and behind it a pane:
// either a translucent texture of its own -- a10_sklo.paa and kiowa_sklo.paa, borrowed from the
// aircraft, alpha 51 / 119 on every texel -- or, on the town pub (hospoda_mesto, the Morton cafe),
// a facade whose window texels carry alpha 102-119 inside an opaque wall (hospa_s2_tga.paa).
// Either way the glass IS the texture's translucent texels: frames, shutters and walls are
// opaque, holes are clear.

#include <initializer_list>
#include <string_view>

namespace Poseidon::WindowGlassRule
{

inline bool HasAnyToken(std::string_view s, std::initializer_list<std::string_view> tokens)
{
    for (auto t : tokens)
        if (s.find(t) != std::string_view::npos)
            return true;
    return false;
}

// Glass and window words in a texture's (lower-case) file name. "skla" is glass (genitive) except
// where it starts "sklad" (warehouse); TextureNameLooksLikeGlass (TextureWgpu.cpp) reads them alike.
inline bool HasGlassToken(std::string_view stem)
{
    if (HasAnyToken(stem, {"sklo", "glass", "okno", "okna", "window"}))
        return true;
    for (auto at = stem.find("skla"); at != std::string_view::npos; at = stem.find("skla", at + 1))
        if (stem.compare(at, 5, "sklad") != 0)
            return true;
    return false;
}

// Is a texture on a building a pane (or a facade carrying panes)? `stem` lower-case, no folder,
// no extension; `alphaBlend` the texture classifies Blend; the rest its alpha histogram.
inline bool PaneTexture(std::string_view stem, bool alphaBlend, int alphaMin, float pctClear, float pctOpaque)
{
    if (!alphaBlend)
        return false;
    // "bez" = without: cihl_okno2sklobez is the frame of a window that has no pane.
    if (stem.find("bez") != std::string_view::npos)
        return false;
    // Named panes and window sheets (hang_okna, strecha_oknova), translucent where the glass is.
    // A frame with a few soft texels along its hole (kostel_t_okno1: 75 % clear) is not a pane.
    if (HasGlassToken(stem) && pctClear < 50.0f)
        return true;
    // A facade that carries its panes: a solid wall, translucent windows and no holes. A decal
    // fades out to nothing (hospoda_spina, the dirt below the cafe's windows: 22 % clear, min 0),
    // a sign or a lamp has clear texels round it.
    return pctClear < 1.0f && alphaMin >= 16 && pctOpaque >= 40.0f;
}

// How much of one texel (alpha 0..1) is glass: none where it is opaque (wall, frame), all of it
// through the translucent range, fading over the last few percent before 1 so the filtered edge
// between a frame and its pane has no seam. shader3d.wgsl's building_glass_weight is its twin.
inline float TexelGlassWeight(float a)
{
    auto smooth = [](float e0, float e1, float x)
    {
        float t = (x - e0) / (e1 - e0);
        t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
        return t * t * (3.0f - 2.0f * t);
    };
    return smooth(0.0f, 0.02f, a) * (1.0f - smooth(0.86f, 0.96f, a));
}

// --- breaking (World/Effects/WindowGlass.cpp) ------------------------------------------------

struct V3
{
    float x, y, z;
};
inline V3 Sub(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

// Moller-Trumbore: where the segment p..q crosses triangle a, b, c (from either side). True with
// `t` in [0, 1] along the segment and barycentric `u`, `v` (point = a + u (b - a) + v (c - a)).
inline bool SegmentTriangle(V3 p, V3 q, V3 a, V3 b, V3 c, float& t, float& u, float& v)
{
    const V3 dir = Sub(q, p);
    const V3 e1 = Sub(b, a), e2 = Sub(c, a);
    const V3 h = Cross(dir, e2);
    const float det = Dot(e1, h);
    if (det > -1e-9f && det < 1e-9f)
        return false;
    const float inv = 1.0f / det;
    const V3 s = Sub(p, a);
    u = Dot(s, h) * inv;
    if (u < 0.0f || u > 1.0f)
        return false;
    const V3 qv = Cross(s, e1);
    v = Dot(dir, qv) * inv;
    if (v < 0.0f || u + v > 1.0f)
        return false;
    t = Dot(e2, qv) * inv;
    return t >= 0.0f && t <= 1.0f;
}

// Is `point` inside the sphere (centre, radius * margin)? margin < 1: well inside -- a round
// that meets glass at the edge of an earlier break still has glass to break.
inline bool InsideSphere(V3 point, V3 centre, float radius, float margin)
{
    const V3 d = Sub(point, centre);
    const float r = radius * margin;
    return Dot(d, d) < r * r;
}

} // namespace Poseidon::WindowGlassRule
