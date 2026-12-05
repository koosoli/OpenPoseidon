// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// GROUND-PBR (2026-11-06): photographed PBR ground materials at their real-world size, per
// Tidewater surface kind (owner: "make sure the ground texture of the forest floor is replaced
// with something better, make sure it has normals and everything" and "make sure if new ground
// textures are used that they do not do tiling!!!").
//
// The retail ground is one image stretched over a 50 m land cell, so a photo set baked into it
// loses its detail (memory cc0-ground-swap-no-gain). This instead tiles sets in METRES of world
// space on top of the cell texture, in the terrain shader's per-kind ground (terrain.wgsl
// ground_pbr): albedo, a tangent-space normal map, AO / roughness / height, each sampled through
// hex-tiling (Mikkelsen 2022) so no repeat shows; up to three sets (e.g. litter, moss, leaves)
// placed by low-frequency noise with height-blended edges; a macro layer of brightness, hue and
// wetness at tens of metres; a coarser scale cross-faded in with distance; the main set's normal
// finer near the camera.
//
// Catalog: op_ground_materials\ground_pbr.json (content/default-packs/visual/ground-pbr.json),
// one entry per kind. WGR_GROUND_PBR=0 turns it off (default ON since 2026-11-06, the owner's pick from the
// captures); off, no layer is bound and the shader block is compiled out. WGR_GROUND_PBR_HEX=0
// compiles the plain single-tap sampling instead of hex-tiling (the anti-tiling A/B). WGR_GROUND_POM=1
// adds parallax occlusion mapping with self-shadowing from each set's height (pomDepth, pomMetres).
// The sand, rock and gravel kinds (GROUND-PBR-ROCK) need WGR_GROUND_PBR_SAND / _ROCK / _GRAVEL = 1.
#include <string>
#include <vector>

namespace Poseidon
{
struct GroundPbrTextures
{
    std::string albedo, normal, arh; // colour (sRGB), _nohq normal (A = x, G = y down), R ao G rough A height
    float metres = 0.0f;             // real-world size of one repeat
    float amount = 1.0f;             // variants: 0..1, how much of the ground the set covers
    float pomDepth = 0.0f;           // GROUND-POM: the relief's real depth in metres (0 = flat, no parallax)
    bool Valid() const;
};

struct GroundPbrSet
{
    int kind = 0; // terrain.wgsl TWK_*: 1 sand, 2 rock, 3 grass, 4 forest, 5 gravel, 6 dirt, 7 field
    std::string name;
    GroundPbrTextures base;
    GroundPbrTextures variant;  // laid in patches by mid-scale noise (optional)
    GroundPbrTextures variant2; // laid in patches by large-scale noise (optional)
    float detailMetres = 0.0f;   // the near detail normal's repeat (the base set's own normal, finer)
    float nearMetres = 90.0f;    // the photo hands over to the far kind colour from 0.6x to 1.4x this
    float heightContrast = 6.0f; // height-blend sharpness against the neighbouring kind
    float normalStrength = 1.0f;
    float tone = 0.25f;          // 0 = the photo's own colour, 1 = toned to the OFP layer's mean
    float aoStrength = 1.0f;     // scales the AO map's darkening of the ambient light
    float farScale = 0.4f;       // the distant scale, as a fraction of the near repeats per metre
    float macro = 1.0f;          // strength of the large-scale brightness / hue / wetness variation
    float wetness = 0.5f;        // how much of that variation is damp ground (darker, smoother)
    float hexRotation = 1.0f;    // hex-tiling's random rotation, 0..1 of a full turn
    float brightness = 1.0f;     // a grade on the photographs: linear albedo scale
    float saturation = 1.0f;     // and saturation (1 = the photo's own)
    float tint = 0.0f;           // -1..1: > 0 lush green push, < 0 loam-brown darkening (terrain.wgsl, after the grade)
    float farContrast = 1.0f;    // far (gp_mean) patchwork contrast exponent factor, 1 = as before
    float chroma = 0.0f;         // 0..1: toward the OFP layer's mean COLOUR (hue too, per channel), photo structure kept

    float pomMetres = 20.0f;     // GROUND-POM (WGR_GROUND_POM=1): the parallax fades out over 0.6x..1x this
    float shoreWet = 0.0f;       // GROUND-PBR-ROCK: darkening of the damp band just above the sea, 0..1
    float minShare = 0.0f;       // GROUND-PBR-ALL: the set only serves a layer with at least this share of its corners in the kind
    float steep = 0.0f;          // GROUND-PBR-ROCK: 1 = the base set is also projected on the steep side
                                 // faces (biplanar: top + the dominant side), so a cliff does not stretch
};

class GroundPbr
{
  public:
    static bool Enabled();
    // The catalog, read once from the mounted ground-material pack; empty when it is absent or
    // invalid (each rejected entry is logged).
    static const std::vector<GroundPbrSet>& Catalog();
    static int KindFromName(const std::string& name);
    // GROUND-PBR-ROCK (2026-11-07): the sand, rock and gravel sets are off until the owner has seen
    // the captures: WGR_GROUND_PBR_SAND / _ROCK / _GRAVEL = 1 each, WGR_GROUND_PBR_HARD = 1 all three.
    // Every other kind is always on (with WGR_GROUND_PBR).
    static bool KindEnabled(int kind);

    // A per-kind switch (catalog entry "switch": "WGR_GROUND_PBR_<KIND>", "defaultOn": false): on when
    // the variable is set to anything but 0, or, when it is unset, by `defaultOn`. Entries without a
    // "switch" (the forest floor) follow WGR_GROUND_PBR alone. Also gates the retail codes that only
    // join a kind for GROUND-PBR (TidewaterGround::KindOf: Everon zbh -> dirt, Malden p4 -> grass).
    static bool SwitchOn(const char* variable, bool defaultOn);
    // Kinds whose catalog entry carries a "switch" (bit per kind), and the one-launch before/after
    // capture: WGR_GROUND_PBR_SWITCHED_HIDDEN=1 (read every frame, so the capture harness can flip it
    // between shots, POSEIDON_SHOT_SETENV) hides those kinds' sets as if their switches were off.
    // GROUND-ALLMAPS (2026-11-18, owner: "replace ground textures with better ones in other maps"):
    // WGR_GROUND_ALLMAPS=1 (default off until the owner has seen the A/B) lets the other OFP islands'
    // surface codes join the photographed kinds -- Nogova (o\: t1 b1 trava* blita* grass, j1 forest,
    // pt pole* field, l1 lom2 rock) and Kolgujev (j9 t9 u2 e2 moor, k5 h5 peat, l4 rock), the latter
    // otherwise only with WGR_GROUND_PBR_MOOR / _PEAT=1. Needs WGR_GROUND_PBR.
    static bool AllMaps();
    // GROUND-POM-ALL (2026-11-19, owner: "on Malden the mountain texture has no parallax mapping. I want ALL ground
    // textures to have it"): parallax on every ground code. The rock sets' steep side projection marches too, the
    // few codes no kind took join the kind whose photographed set fits them (TidewaterGround::KindOf), and the rest
    // -- painted concrete, runways, pads, village ground, snow -- march a relief derived from their own image
    // (TidewaterGround::Relief). Default ON; WGR_GROUND_POM_ALL=0 = before. Needs WGR_GROUND_PBR and WGR_GROUND_POM.
    static bool PomAll();
    // OFP-GROUND-PBR (2026-11-28): retail OFP layers take the ARH / _nohq derived from their own image
    // (@OP_RetailHD, op_retail_hd\ground\<retail path>_arh.paa). Default ON; WGR_OFP_GROUND_PBR=0 = before.
    // Independent of WGR_GROUND_PBR; shaders/mod.rs compiles OFP_GROUND_ARH on the same switch.
    static bool RetailArh();
    static unsigned SwitchedKindMask();
    static bool SwitchedKindsHidden();
};
} // namespace Poseidon
