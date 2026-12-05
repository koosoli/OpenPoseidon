// GPU cull + LOD + indirect-arg compaction (docs/gpu-culling-and-depth-plan.md Stage 3 + §3.6).
//
// Frustum + distance + sub-pixel cull, pick a LOD, and emit one INSTANCED DrawIndexedIndirect
// per surviving GLOBAL section (instance_count = # instances that chose a LOD containing it),
// their per-draw records laid out contiguously. This replaces the CPU per-object walk + LODShape
// draw (Scene::ObjectForDrawing / AdjustComplexity / Object::Draw) — the whole point being that
// with the CPU out of the per-object loop we can push draw distance + LOD detail well past what
// the CPU triangle budget allowed.
//
// Instancing collapse (§3.6) is a THREE-PASS dispatch (COUNT -> EMIT -> SCATTER, see the entries
// at the bottom). The old scheme emitted one instance_count=1 sub-draw per (instance, section);
// this collapses N identical models into one instanced draw, so the arg count drops from
// (# surviving pairs) to (# surviving sections). No prefix sum — a single atomic bump per section
// carves the contiguous record runs.
//
// LOD selection is seeded from the legacy FindSqrtLevel / LevelFromDistance2 SHAPE
// (dist² -> detail² -> resol² vs each level's resolution²), but EXACT parity is a non-goal:
// `lod_scale` is a tunable detail knob and the adaptive `_lodInvWidth` feedback loop is
// dropped for a fixed generous bias. Frustum + distance culling, by contrast, must be
// correct — dropping visible geometry or drawing everything are the real hazards.

struct CullParams {
    // World-space frustum planes (nx, ny, nz, d), normalized + oriented so a point is
    // INSIDE when dot(plane.xyz, p) + plane.w >= 0. Six planes; the near plane is the
    // reversed-Z-aware one (see frustum_planes_from_view_proj on the Rust side).
    frustum: array<vec4<f32>, 6>,
    cam_pos: vec4<f32>,      // world camera position (xyz)
    objects_z2: f32,         // draw distance² (distance cull)
    lod_scale: f32,          // Camera::Left() * detail_bias (LevelFromDistance2's `scale`, tunable)
    lod_inv_width: f32,      // detail multiplier (legacy _lodInvWidth; fixed, not fed back)
    pixel_limit: f32,        // sub-pixel cull threshold (legacy 0.125)
    instance_count: u32,
    variant_capacity: u32,   // max args per pipeline variant (partition stride into out_args)
    variant_count: u32,
    debug_flags: u32,        // bit 0 = no frustum; bit 1 = positive main-camera authority; bit 3 = no coop walk (WGPU-030); bit 4 = shadow view
    // Occlusion (main_occlude only; ignored by main). view_proj is the CAMERA-RELATIVE
    // proj*view (translation zeroed) that projects a camera-relative point to clip; the
    // Hi-Z is sampled with the resulting screen rect + reversed-Z depth (see occluded()).
    view_proj: mat4x4<f32>,
    viewport: vec2<f32>,     // Hi-Z mip0 dimensions in texels (= render target size)
    hiz_mips: u32,           // Hi-Z mip count (clamp the selected mip)
    occlusion: u32,          // 1 = run the Hi-Z occlusion test (main_occlude)
    // Private diagnostic target; Rust CullParamsGpu carries the same aligned tail.
    target_model_id: u32,
    target_count_enabled: u32,
    lod_floor_dist2: f32,    // LOD metric floor for coarse depth-only views (0 = off)
    // FAR-FOREST-SI (cull.rs set_si_impostor_scale): f32 bits of the main views' impostor pixel scale,
    // 0 = this view never draws impostors.
    _target_pad: u32,
    // CLUSTER-LOD (WGR_CLUSTER_LOD): pixels per metre of object-space error at distance 1,
    // divided by the error budget in pixels (proj[1][1] * 0.5 * height / budget_px). 0 = this
    // view never takes the per-cluster cut (every view but the main prepass and colour).
    cluster_px_scale: f32,
    // LOD-TIMED-FADE (WGR_LOD_TIMED_FADE=1): this frame's clock in ms (one value for every view of the
    // frame) and the cross-fade length in ms; fade_ms = 0 = off (the distance-band dither below).
    fade_now_ms: u32,
    fade_ms: u32,
    // GROVE-INVISIBLE wind margin for the tight Hi-Z test (cull.rs sway_pad_bits): bits 0-15 = A in cm,
    // bits 16-31 = B in 1e-4 m per model metre; a canopy instance's vertices move at most A + B * height.
    sway_pad: u32,
    // SHADOW-CACHE (cull.rs static_count): instances >= this are the per-frame dynamic tail.
    static_count: u32,
    _tail_pad_a: u32,
    _tail_pad_b: u32,
    _tail_pad_c: u32,
};

struct Instance {
    world: mat4x4<f32>,      // absolute model->world (read by the GPU-driven VS, not here)
    center: vec4<f32>,       // world bounding-sphere center (xyz), w = uniform scale
    model: u32,              // index into models[]
    flags: u32,
    cull_radius: u32,        // inflated frustum-cull radius (f32 bits); 0 = rigid (use model sphere)
    _pad: u32,
    // Terrain-conform plane — read only by the GPU-driven VS, not the cull; present here so
    // the storage-buffer stride matches InstanceGpu (cull.rs).
    conform0: vec4<f32>,
    conform1: vec4<f32>,
    conform2: vec4<f32>,
};

const INST_MAIN_CAMERA_ONLY: u32 = 32u; // WGR_INSTANCE_MAIN_CAMERA_ONLY
const INST_OTHER_VIEWS_ONLY: u32 = 64u; // WGR_INSTANCE_OTHER_VIEWS_ONLY
const INST_FOREST_NEAR: u32 = 512u;     // WGR_INSTANCE_FOREST_NEAR (FOREST-PROXY tree, see classify)
const INST_FOREST_OWN_TREES: u32 = 2048u; // WGR_INSTANCE_FOREST_OWN_TREES (FOREST-DESTRUCT block, see classify)
const CULL_VIEW_MAIN_CAMERA: u32 = 2u;  // only main prepass/color setters grant this
const CULL_VIEW_SHADOW: u32 = 16u;      // shadow cascades and local shadow views (set_shadow_params)
const CULL_VIEW_RECEIVER: u32 = 32u;    // SOLSTICE-PORT-2 (b): 4 more planes in view_proj's columns
const CULL_SHADOW_CUT_ALL: u32 = 64u;   // GROVE-OPAQUE: a shadow view cuts every DAG, not only foliage ones
const CULL_PART_STATIC: u32 = 512u;     // SHADOW-CACHE: no canopy instances (bits 16/32/64 are taken)
const CULL_PART_DYNAMIC: u32 = 1024u;   // SHADOW-CACHE: canopy instances only

struct Model {
    lod_base: u32,           // first entry in lods[]
    lod_count: u32,          // drawable LOD levels (graphical only; special >=900 excluded)
    bounding_sphere: f32,    // model radius at scale 1
    // CLUSTER-LOD: 1 + the texel of this model's header in cluster_meta, 0 = no cluster DAG.
    // Shared with the WGR_GEOMETRY_LOD_FEEDBACK diagnostic (its demand slot, lod_feedback.rs),
    // which is why cull.rs builds no cluster DAG while that diagnostic is on.
    _pad: u32,
    // FAR-FOREST-SI: 0 = no impostor; else low 24 bits = the impostor section's id + 1, high 8 bits =
    // the first level it may replace (cull.rs pack_impostor).
    impostor: u32,
};

// FAR-FOREST-SI: the level classify() reports for an instance drawing its SmartImposter impostor
// (gfx3d/si_impostor.rs). Past every real level, so the LOD histogram bins it as "7 or coarser";
// walk_span maps it to the impostor's one section, and nothing else reads lods[] with it.
const IMPOSTOR_LEVEL: u32 = 0xFFu;

// The main views' impostor pixel scale (cull.rs set_si_impostor_scale), 0 in every other view.
fn si_scale() -> f32 {
    if ((cull.debug_flags & CULL_VIEW_MAIN_CAMERA) == 0u) {
        return 0.0;
    }
    return max(bitcast<f32>(cull._target_pad), 0.0);
}

struct Lod {
    resolution: f32,         // _resolutions[i]
    section_base: u32,       // first entry in sections[]
    section_count: u32,
    is_decal: u32,           // bit 0: decal LOD (stepped past by the noDecal rule); bit 1: LOD-STREAM
                             // not resident (its meshes are evicted) -- classify takes the next
                             // coarser resident level instead
};

struct Section {
    first_index: u32,        // pool ibase + section start (into the shared index buffer)
    index_count: u32,
    base_vertex: u32,        // pool vbase
    variant: u32,            // pipeline-variant bucket (0..variant_count)
};

// The DrawIndexedIndirectArgs layout every backend's multi_draw_indexed_indirect consumes.
struct DrawArgs {
    index_count: u32,
    instance_count: u32,
    first_index: u32,
    base_vertex: i32,
    first_instance: u32,
};

@group(0) @binding(0) var<uniform> cull: CullParams;
// read_write for LOD-TIMED-FADE only: a main view's classify keeps each instance's latched LOD state in
// the unused bottom row of `world` (see lod_timed below). The CPU never reads it back, and every CPU
// upload of a row resets it, which is exactly the "no state, no fade" reset a re-used slot needs.
@group(0) @binding(1) var<storage, read_write> instances: array<Instance>;
@group(0) @binding(2) var<storage, read> models: array<Model>;
@group(0) @binding(3) var<storage, read> lods: array<Lod>;
@group(0) @binding(4) var<storage, read> sections: array<Section>;
@group(0) @binding(5) var<storage, read_write> out_args: array<DrawArgs>;
// Append cursors: one per pipeline variant (0..variant_count) for the arg compaction, PLUS
// one extra word at index variant_count = the global out_records bump allocator (the "records
// cursor" the instancing-collapse passes carve per-section runs from). Sized variant_count + 1.
@group(0) @binding(6) var<storage, read_write> counters: array<atomic<u32>>;
// Per-draw record parallel to out_records slots: which instance + which section this sub-draw is.
// A multi_draw sub-draw's first_instance indexes THIS (not the instance buffer directly),
// so the VS/FS can recover both the instance transform AND the per-section material —
// material is per-section, and the shader can't derive the section from the instance alone.
struct Record {
    instance: u32,
    section: u32,
};
@group(0) @binding(7) var<storage, read_write> out_records: array<Record>;
// Hi-Z depth pyramid (main_occlude only — main's layout omits this binding). Full mip
// chain; the occlusion test textureLoads the mip whose texels cover the instance's screen rect.
@group(0) @binding(8) var hiz: texture_2d<f32>;
// Per-global-section scratch for the instancing-collapse three-pass (docs §3.6). Sized
// sections.len(); reused across the passes: pass COUNT atomicAdds the surviving-instance count
// into it, pass EMIT reads that count and overwrites the slot with the section's out_records run
// base, pass SCATTER bumps it to fill the run. Cleared to 0 each frame before COUNT.
@group(0) @binding(9) var<storage, read_write> sec_count: array<atomic<u32>>;
// PERF-005 — per-view accounting, living in the TAIL of the existing `counters` buffer rather
// than a binding of its own. A tenth binding is not available: this layout already holds 8
// storage buffers and `max_storage_buffers_per_shader_stage` is 8 on the baseline adapter (the
// headless test device rejects a 9th outright), so a separate stats buffer would have cost
// compatibility with every 8-storage-buffer GPU to save one indexing offset.
// `counters` words 0..variant_count are the arg cursors + the records cursor (see above);
// word 3 is spare padding and STAT_BASE onwards is this accounting. Word map — keep in lockstep
// with STAT_* in cull.rs:
//   +0 surviving instances       +1 instance-section records    +2 triangles
//   +3 draw args emitted         +4/+5 draw args by variant     +6/+7 triangles by variant
//   +8..+15 LOD histogram (level 0..6, 7 = "7 or coarser")
//   +16..+19 WHAT-IF triangles: the main view's triangle total if lod_inv_width were scaled by
//            WHATIF_SCALE[i] (0.5, 0.71, 1.41, 2.0), same LOD rule, same survivors. This is
//            what lets the CPU's LOD governor see the cost of a step BEFORE taking it
//            (REN-VEG-004): the retained set's cost is a 700x ladder on a vegetation world and
//            last frame's total says nothing about the next level.
//   +20 exact-model COUNT (private opt-in)
//   +21 DROPPED instance-section records: a section run that found no room in out_records or
//       no arg slot under variant_capacity (SOLSTICE-PORT-2 (d): a full list used to drop
//       geometry or shadows with nothing to say so)
//   +22 instances whose two levels are dithered into each other (TREE-LOD-FADE band / LOD-TIMED-FADE fade)
//   +23 LOD-TIMED-FADE switches started (state changes; 0 while the camera is parked)
//   +24 CULL-CELLS verify (debug_flags bit 8): instances COUNT skipped by their cell
//   +25 ... of them that classify() would have kept: the identity check, must be 0
// The histogram is the point of this block: the standing hypothesis is that detailed building
// and vegetation LODs stay active too far out, and only a per-level population count can test it.
const STAT_BASE: u32 = 4u;

// CULL-CELLS (WGR_CULL_CELLS=1, debug_flags bit 7): a coarse pre-cull over CELLS of CELL_SLOTS consecutive
// instance slots. The CPU keeps, per cell, an axis-aligned box that contains every slot's frustum sphere
// (cull_radius, or the largest bounding sphere its model has ever had x |scale|) plus a margin far above f32
// rounding (cull_cells.rs). A cell whose box lies wholly outside one frustum / receiver plane, or wholly beyond
// the view distance, holds only instances classify() would reject at its distance or frustum test -- before it
// touches any per-instance state (LOD-TIMED-FADE, what-if, accounting) -- so its threads skip classify and the
// instance row is never read. Same survivors, same LODs, same records by construction. Texel 2c = (centre,
// tag), 2c+1 = (half extent, 0); tag 0 = test the box, 1 = never skip (dynamic tail, an unknown model, a
// non-finite row), 2 = only removed slots (classify rejects them all). One row of the texture = 1024 cells.
@group(0) @binding(14) var cell_bounds: texture_2d<f32>;
const CULL_CELLS: u32 = 128u;
const CULL_CELLS_VERIFY: u32 = 256u;
const CELL_SHIFT: u32 = 4u;
const CELL_SLOTS: u32 = 16u;

// COUNT's form of cell_skips: with CULL_CELLS_VERIFY it also classifies every skipped instance and counts the ones
// classify() would keep (STAT +25). classify's only write (LOD-TIMED-FADE state) happens for a kept instance, i.e.
// only when the check has already failed.
fn cell_skipped_counted(idx: u32) -> bool {
    let skip = cell_skips(idx);
    if (skip && (cull.debug_flags & CULL_CELLS_VERIFY) != 0u) {
        atomicAdd(&counters[STAT_BASE + 24u], 1u);
        if (!classify(idx).culled) {
            atomicAdd(&counters[STAT_BASE + 25u], 1u);
        }
    }
    return skip;
}

fn cell_skips(idx: u32) -> bool {
    if ((cull.debug_flags & CULL_CELLS) == 0u) {
        return false;
    }
    let c = idx >> CELL_SHIFT;
    let x = i32((c & 1023u) * 2u);
    let y = i32(c >> 10u);
    let b = textureLoad(cell_bounds, vec2<i32>(x, y), 0);
    if (b.w == 1.0) {
        return false;
    }
    if (b.w == 2.0) {
        return true;
    }
    let e = textureLoad(cell_bounds, vec2<i32>(x + 1, y), 0).xyz;
    let rel = b.xyz - cull.cam_pos.xyz;
    // Distance: the box's nearest point is no farther than any instance's near-clamped distance.
    let gap = max(abs(rel) - e, vec3<f32>(0.0));
    if (dot(gap, gap) > cull.objects_z2) {
        return true;
    }
    if ((cull.debug_flags & 1u) != 0u) {
        return false;
    }
    for (var i = 0u; i < 6u; i++) {
        let p = cull.frustum[i];
        if (dot(p.xyz, rel) + dot(abs(p.xyz), e) + p.w < 0.0) {
            return true;
        }
    }
    if ((cull.debug_flags & CULL_VIEW_RECEIVER) != 0u) {
        for (var i = 0u; i < 4u; i++) {
            let p = cull.view_proj[i];
            if (dot(p.xyz, rel) + dot(abs(p.xyz), e) + p.w < 0.0) {
                return true;
            }
        }
    }
    return false;
}

// WGPU-030 -- cooperative section loops for instances whose LOD has many sections.
//
// COUNT, what-if and SCATTER each walk every section of the instance's LOD, and one thread owns one
// instance, so a model with hundreds of sections (a large building addon: ~300 sections per module,
// measured 2026-10-21 at cull_total 3.7-4.1 ms for 615 instances) becomes a serial chain of ~7 x 300
// global-memory steps on a handful of threads. Such an instance is handed to the whole workgroup
// instead: its owner thread still classifies it and records the per-instance accounting, then all 64
// threads stride over its sections. The per-section atomics and the integer what-if sums are the
// same operations in a different order, so every count, run and draw argument is identical; only the
// order of instances inside one instanced run can differ, and that order was already set by atomics.
// debug_flags bit 3 (WGR_CULL_COOP=0) restores the one-thread walk.
const CULL_NO_COOP: u32 = 8u;
const COOP_MIN_SECTIONS: u32 = 16u;
const COOP_NONE: u32 = 0xFFFFFFFFu;
var<workgroup> wg_coop_inst: array<u32, 64>;
var<workgroup> wg_coop_level: array<u32, 64>;
var<workgroup> wg_coop_dist2: array<f32, 64>;
var<workgroup> wg_coop_span: array<vec4<u32>, 64>; // GROVE-CULL: walk_span once per instance
var<workgroup> wg_coop_cells: array<u32, 64>; // LOD-TIMED-FADE: CullResult::cells of the published level
var<workgroup> wg_coop_code: array<u32, 64>;  // LOD-TIMED-FADE: CullResult::code (record tag)

// True when the workgroup, not the owner thread, walks this LOD's sections.
fn coop_owns(section_count: u32) -> bool {
    return (cull.debug_flags & CULL_NO_COOP) == 0u && section_count >= COOP_MIN_SECTIONS;
}

fn selected_lod(idx: u32, level: u32) -> Lod {
    return lods[models[instances[idx].model].lod_base + level];
}

// --- CLUSTER-LOD (WGR_CLUSTER_LOD, docs/handover/CLUSTER-LOD-STATIC.md) -----------------------
// A static, high-poly, opaque model may carry a cluster DAG of its finest registered level
// (built at registration by engine/MeshletLod over meshoptimizer's clusterlod). Its clusters are
// ordinary sections of the model -- same material rows, same pool, same instanced indirect draws --
// that no LOD row references. In the MAIN prepass and colour views only, an instance whose
// classify() picked level 0 walks the clusters instead of level 0's sections and keeps the ones on
// the DAG cut whose projected error is at most cluster_px_scale's budget (1 px by default), minus
// those outside the frustum and (colour view) behind the Hi-Z. Every other view -- shadow cascades,
// reflections, sky/GI, weather cover -- and every coarser level are untouched.
//
// The cut rule is meshoptimizer's: draw cluster c when its own level is fine enough and the level
// that replaces its group is not. Both tests read a sphere + error shared by every cluster of the
// group (self: the group c was simplified from; parent: c's own group), and the projected error
// grows monotonically up the DAG, so all clusters of a group agree and the cut is crack free.
//
// Metadata lives in a texture because the cull layouts already hold the 8 storage buffers the
// baseline adapter allows (see PERF-005 above). Texel h = header (section base, cluster count);
// cluster i is the four texels at h + 1 + 4 i:
//   0: culling sphere (model space xyz, radius)     1: self error sphere (xyz, radius)
//   2: parent error sphere (xyz, radius)            3: (self error, parent error, -, -)
// Rgba32Uint: the header's u32 fields as raw bits (denormal as f32), the rest bitcast to f32.
@group(0) @binding(13) var cluster_meta: texture_2d<u32>;
const CLUSTER_TEX_W: u32 = 1024u; // mirrors CLUSTER_TEX_WIDTH in cull.rs
const CLUSTER_NEAR: f32 = 0.05;   // metres: inside an error sphere, refine fully

fn cluster_texel_bits(i: u32) -> vec4<u32> {
    return textureLoad(cluster_meta, vec2<i32>(i32(i % CLUSTER_TEX_W), i32(i / CLUSTER_TEX_W)), 0);
}

fn cluster_texel(i: u32) -> vec4<f32> {
    return bitcast<vec4<f32>>(cluster_texel_bits(i));
}

// The sections one surviving (instance, level) walks: (first global section, count, meta) where
// meta = 0 for an ordinary LOD row and the model's header texel + 1 for its cluster DAG.
fn walk_span(idx: u32, level: u32) -> vec4<u32> {
    let inst = instances[idx];
    let model = models[inst.model];
    if (level == IMPOSTOR_LEVEL) {
        return vec4<u32>((model.impostor & 0xFFFFFFu) - 1u, 1u, 0u, 0u);
    }
    let lod = lods[model.lod_base + level];
    if (cull.cluster_px_scale > 0.0 && level == 0u && model._pad != 0u &&
        inst.cull_radius == 0u && inst.conform2.z < 0.5 && (inst.flags & 16u) == 0u &&
        (lod.is_decal & 4u) == 0u) {
        let h = cluster_texel_bits(model._pad - 1u);
        // GROVE-OPAQUE: a sun-shadow view (cluster_px_scale > 0 only with WGR_CLUSTER_LOD_SHADOW_PX) cuts
        // foliage DAGs (header bit 0) and, with CULL_SHADOW_CUT_ALL, every DAG; others draw LOD 0 whole.
        // ... and so do the reflection and interior-sky views (any view without main-camera authority)
        let side = (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) == 0u;
        if (side && (h.w & 1u) == 0u && (cull.debug_flags & CULL_SHADOW_CUT_ALL) == 0u) {
            return vec4<u32>(lod.section_base, lod.section_count, 0u, 0u);
        }
        if (h.z == 0u) {
            return vec4<u32>(h.x, h.y, model._pad, 0u);
        }
        // GROVE-OPAQUE level bands (cluster_lod.rs level_bands): walk only the run of clusters
        // between the first and the last band that can hold part of the cut. A tree DAG has
        // thousands of clusters; a far instance's cut lies in its two or three coarsest levels.
        let band = cluster_band_range(inst, model._pad + 4u * h.y, h.z);
        if (band.y <= band.x) {
            return vec4<u32>(h.x, 0u, model._pad, 0u);
        }
        // w: GROVE-CULL chunk table (cluster_lod.rs chunks), written after the bands.
        return vec4<u32>(h.x + band.x, band.y - band.x, model._pad + 4u * band.x,
                         model._pad + 4u * h.y + 2u * h.z);
    }
    return vec4<u32>(lod.section_base, lod.section_count, 0u, 0u);
}

// GROVE-CULL: one chunk = 64 consecutive clusters of a DAG (cluster_lod.rs CHUNK_CLUSTERS), the stride of
// the cooperative walk, so the whole workgroup tests the same chunk and skips it together. Rejected only
// when its bound proves cluster_admit rejects every cluster in it: the band's cut test on a sphere holding
// every error sphere, then the frustum and Hi-Z on a sphere holding every culling sphere.
const CHUNK_CLUSTERS: u32 = 64u;
fn chunk_admit(idx: u32, t: u32) -> bool {
    let inst = instances[idx];
    let scale = inst.center.w;
    let e = cluster_texel(t);
    let es = cluster_texel(t + 1u);
    let d = length((inst.world * vec4<f32>(es.xyz, 1.0)).xyz - cull.cam_pos.xyz);
    let r = es.w * scale;
    let near = max(d - r, CLUSTER_NEAR);
    let far = max(d + r, CLUSTER_NEAR);
    if (e.x * scale / near * cull.cluster_px_scale <= 0.999 || e.y * scale / far * cull.cluster_px_scale > 1.001) {
        return false;
    }
    let cs = cluster_texel(t + 2u);
    let rel = (inst.world * vec4<f32>(cs.xyz, 1.0)).xyz - cull.cam_pos.xyz;
    let cr = cs.w * scale;
    if ((cull.debug_flags & 1u) == 0u && outside_frustum(rel, cr)) {
        return false;
    }
    return !cluster_hidden(rel + cull.cam_pos.xyz, cr + sway_pad(inst, cs.y + cs.w));
}

// The span's first cluster as an index into its DAG, for the chunk-aligned cooperative walk.
fn coop_first(idx: u32, span: vec4<u32>) -> u32 {
    if (span.w == 0u) {
        return 0u;
    }
    return (span.z - models[instances[idx].model]._pad) / 4u;
}

// The clusters [lo, hi) of the bands at `table` that the cut can reach. A band is skipped when its
// bound proves cluster_admit rejects every cluster of it: all parent errors <= the budget from the
// band sphere's nearest point (the coarser level draws), or all self errors > the budget from its
// farthest (a finer level draws). The 0.999 / 1.001 margins keep the bound on the safe side of
// cluster_admit's own f32 arithmetic.
fn cluster_band_range(inst: Instance, table: u32, bands: u32) -> vec2<u32> {
    let scale = inst.center.w;
    var lo = 0xFFFFFFFFu;
    var hi = 0u;
    for (var b = 0u; b < bands; b++) {
        let a = cluster_texel_bits(table + 2u * b);
        let sp = cluster_texel(table + 2u * b + 1u);
        let d = length((inst.world * vec4<f32>(sp.xyz, 1.0)).xyz - cull.cam_pos.xyz);
        let r = sp.w * scale;
        let near = max(d - r, CLUSTER_NEAR);
        let far = max(d + r, CLUSTER_NEAR);
        let finer_replaced = bitcast<f32>(a.z) * scale / near * cull.cluster_px_scale <= 0.999;
        let too_coarse = bitcast<f32>(a.w) * scale / far * cull.cluster_px_scale > 1.001;
        if (!finer_replaced && !too_coarse) {
            lo = min(lo, a.x);
            hi = max(hi, a.x + (a.y & 0x7FFFFFFFu));
        }
        // GROVE-INVISIBLE 3: count bit 31 = this band closes the walk (cluster_lod.rs band_closes): once its
        // parents are fine enough, no finer band can hold a cluster of the cut.
        if (finer_replaced && (a.y >> 31u) != 0u) {
            break;
        }
    }
    return vec2<u32>(select(lo, 0u, hi == 0u), hi);
}

// Projected error of an object-space error sphere, in budget units (<= 1 = fine enough).
fn cluster_err(world: mat4x4<f32>, scale: f32, sphere: vec4<f32>, err: f32) -> f32 {
    let c = (world * vec4<f32>(sphere.xyz, 1.0)).xyz - cull.cam_pos.xyz;
    let d = max(length(c) - sphere.w * scale, CLUSTER_NEAR);
    return err * scale / d * cull.cluster_px_scale;
}

// Hi-Z test of one cluster sphere. The plain module compiles this stub; the colour-occlusion
// module (cull.rs occlude_source) swaps the body for a real occluded() call, because the main
// layout has no Hi-Z binding and a pipeline may only use the bindings its layout holds.
fn cluster_hidden(center: vec3<f32>, radius: f32) -> bool {
    return false; // CLUSTER_HIZ_STUB
}

// Whether cluster `i` of the DAG behind `dag` is drawn for instance `idx` in this view. Pure, so
// COUNT and SCATTER (and the prepass and colour views, which share every input but the Hi-Z) agree.
fn cluster_admit(idx: u32, dag: u32, i: u32) -> bool {
    let inst = instances[idx];
    let scale = inst.center.w;
    let t = dag + 4u * i; // dag is header + 1: the first cluster texel
    let err = cluster_texel(t + 3u);
    if (cluster_err(inst.world, scale, cluster_texel(t + 1u), err.x) > 1.0) {
        return false; // its own level is too coarse: a finer cluster draws here
    }
    if (cluster_err(inst.world, scale, cluster_texel(t + 2u), err.y) <= 1.0) {
        return false; // the coarser replacement is fine enough: it draws instead
    }
    let sphere = cluster_texel(t);
    let rel = (inst.world * vec4<f32>(sphere.xyz, 1.0)).xyz - cull.cam_pos.xyz;
    let r = sphere.w * scale;
    if ((cull.debug_flags & 1u) == 0u && outside_frustum(rel, r)) {
        return false;
    }
    // REFILL-MARK, OCCL_MAIN_NO_CLUSTERS (cull.occlusion bit 17, main view only): the prepass cull judges whole
    // instances only, so the depth refill never has to redraw a partly prepassed instance.
    let hidden = (cull.occlusion & OCCL_MAIN_NO_CLUSTERS) == 0u &&
        cluster_hidden(rel + cull.cam_pos.xyz, r + sway_pad(inst, sphere.y + sphere.w));
    if (REFILL_COMPILED && hidden && refill_marking) {
        refill_mark(idx); // REFILL-MARK: the prepass leaves this cluster out, the colour view may not
    }
    return !hidden;
}

// --- REFILL-MARK (OBJ-DEPTH-EQUAL, gfx3d/mod.rs object_depth_equal) ---------------------------
// The colour pass of the prepassed retained set tests depth EQUAL, so every instance it draws must
// have the prepass's depth. PREPASS-OCCL keeps instances (and clusters) that were hidden in LAST
// frame's Hi-Z out of the prepass; the colour view, culled against THIS frame's, may admit them. The
// depth refill draws exactly those: the main (prepass) view's cull marks every instance it left out
// in whole or in part, in world[3].w -- a lane no shader reads (every user of the world matrix takes
// .xyz of the product, and world[0..2].w already carry the LOD-TIMED-FADE state) -- and the refill's
// vs_gpu (override refill_only) drops every triangle of an unmarked instance. COUNT writes the
// "drawn" value for every instance, SCATTER only ever writes the mark, so no two writers of one
// instance disagree within a dispatch. Only the main view with occlusion bit 16 writes at all.
const OCCL_REFILL_MARK: u32 = 0x10000u;   // cull.occlusion bit 16 (cull.rs set_main_occlusion)
const OCCL_MAIN_NO_CLUSTERS: u32 = 0x20000u; // bit 17: the main view skips the per-cluster Hi-Z test
const REFILL_DRAWN: f32 = 1.0;            // what the CPU uploads (an affine matrix's w)
const REFILL_SKIPPED_BITS: u32 = 0x3F800001u; // 1.0 + 1 ulp; gpu_driven.wgsl REFILL_SKIPPED_BITS
var<private> refill_marking: bool = false;
// REFILL-SPLIT (colour view, cull.occlusion bit 18, cull.rs set_main_occlusion): the colour cull puts each
// section's records of marked instances first in its run and emits a second set of args over just those
// (out_args' second half, sec_count's second half as their cursors), so the depth refill draws exactly the
// instances the prepass left out and nothing else.
const OCCL_REFILL_SPLIT: u32 = 0x40000u;
// Compiled in only in the occlusion module and only under OBJ-DEPTH-EQUAL (cull.rs cluster_occlude_source
// swaps the literal), so the shadow / reflection / sky culls carry none of this code (occupancy: the
// split branches cost the shadow culls 0.1 ms while never taken).
const REFILL_COMPILED: bool = false; // REFILL_COMPILED_STUB
fn refill_marked(idx: u32) -> bool {
    return bitcast<u32>(instances[idx].world[3].w) == REFILL_SKIPPED_BITS;
}
fn refill_split_marked(idx: u32) -> bool {
    return REFILL_COMPILED && (cull.occlusion & OCCL_REFILL_SPLIT) != 0u && refill_marked(idx);
}
// COUNT: tally (instance, section); a marked instance also into the marked share.
fn sec_tally(gsec: u32, idx: u32) {
    atomicAdd(&sec_count[gsec], 1u);
    if (refill_split_marked(idx)) {
        atomicAdd(&sec_count[arrayLength(&sec_count) / 2u + gsec], 1u);
    }
}
// SCATTER: the record slot of (instance, section) in the section's run.
fn sec_slot(gsec: u32, idx: u32) -> u32 {
    if (refill_split_marked(idx)) {
        return atomicAdd(&sec_count[arrayLength(&sec_count) / 2u + gsec], 1u);
    }
    return atomicAdd(&sec_count[gsec], 1u);
}
fn refill_mark(idx: u32) {
    instances[idx].world[3].w = bitcast<f32>(REFILL_SKIPPED_BITS);
}

// One section of a walk: false skips it (a cluster off the cut or culled).
fn walk_admit(idx: u32, span: vec4<u32>, s: u32) -> bool {
    return span.z == 0u || cluster_admit(idx, span.z, s);
}

fn outside_frustum(center: vec3<f32>, radius: f32) -> bool {
    for (var i = 0u; i < 6u; i++) {
        let p = cull.frustum[i];
        if (dot(p.xyz, center) + p.w < -radius) {
            return true;
        }
    }
    // SOLSTICE-PORT-2 (b): a sun cascade's receiver planes (gfx3d/shadow_receiver.rs) -- only
    // what lies in its slice or towards the sun from it can shadow what the slice shows.
    if ((cull.debug_flags & CULL_VIEW_RECEIVER) != 0u) {
        for (var i = 0u; i < 4u; i++) {
            let p = cull.view_proj[i];
            if (dot(p.xyz, center) + p.w < -radius) {
                return true;
            }
        }
    }
    return false;
}

// Per-instance cull + LOD result. `culled` short-circuits the caller; the geometry fields
// feed the (optional) occlusion test. No Hi-Z reference here, so the plain `main` entry (whose
// layout omits binding 8) can call this — only main_occlude touches `hiz`.
struct CullResult {
    culled: bool,
    level: u32,
    // TREE-LOD-FADE: a second level this instance also draws (the main view's dithered hand-over between a
    // `lodfade` model's LOD 0 and LOD 1, gpu_driven.wgsl lod_fade_rejected); NO_EXTRA = none.
    extra: u32,
    // LOD-TIMED-FADE: the record tag of `level` / `extra` (bits 24-31 of Record::instance, see
    // timed_code) and, for a `lodfade` block, the fade cells each of its two levels must cover
    // (CELLS_BAND = the distance-band rule of cell_skipped).
    code: u32,
    code_extra: u32,
    cells: u32,
    cells_extra: u32,
    started: bool,
    dist2: f32,        // the near-clamped distance^2 the LOD was picked from (what-if reuses it)
    center: vec3<f32>, // world bounding-sphere center
    radius: f32,       // model radius * scale (for the near-clamp + occlusion projection)
};

// Frustum + distance + sub-pixel cull and LOD select (replicating LevelFromDistance2 /
// FindSqrtLevel). Occlusion is applied separately by the caller (Hi-Z, main_occlude only).
fn classify(idx: u32) -> CullResult {
    var res: CullResult;
    res.culled = true;
    res.level = 0u;
    res.extra = NO_EXTRA;
    res.code = 0u;
    res.code_extra = 0u;
    res.cells = CELLS_BAND;
    res.cells_extra = CELLS_BAND;
    res.started = false;
    let inst = instances[idx];
    // A private page has no authority in shadow, reflection, sky/GI or a
    // future view that has not explicitly opted into main-camera visibility.
    // COUNT and SCATTER both pass through classify, so they exclude it alike.
    if ((inst.flags & INST_MAIN_CAMERA_ONLY) != 0u &&
        (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) == 0u) {
        return res;
    }
    // The original remains in every view without positive main-camera
    // authority, including future/unknown views. Conflicting 32|64 bits
    // fail closed because one of these two predicates rejects every view.
    if ((inst.flags & INST_OTHER_VIEWS_ONLY) != 0u &&
        (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) != 0u) {
        return res;
    }
    // SHADOW-CACHE partitions (cull.rs CULL_PART_*): a cached cascade's static layer takes every
    // instance but the canopies, its per-frame dynamic draw only the canopies. Bits 0..2 of the
    // instance flags are the canopy kinds (bush, tree, forest), as gpu_driven_shadow.wgsl reads them.
    // The dynamic tail (vehicles, units: index >= static_count) moves every frame, so it is dynamic
    // whatever its flags.
    let canopy_inst = (inst.flags & 7u) != 0u || idx >= cull.static_count;
    if (((cull.debug_flags & CULL_PART_STATIC) != 0u && canopy_inst) ||
        ((cull.debug_flags & CULL_PART_DYNAMIC) != 0u && !canopy_inst)) {
        return res;
    }
    // Removed static slots are marked model = 0xFFFFFFFF (a free-list hole); this also
    // guards any out-of-range model id.
    if (inst.model >= arrayLength(&models)) {
        return res;
    }
    let center = inst.center.xyz;
    let scale = inst.center.w;
    let model = models[inst.model];
    let radius = model.bounding_sphere * scale;
    // Terrain-conformed instances draw their geometry displaced onto the terrain, so the flat,
    // surface-relative model sphere no longer contains it (it spreads with the slope across the
    // footprint). C++ stores an inflated FRUSTUM-cull radius in cull_radius for these; use it only
    // for the frustum test, keeping the model radius for the distance near-clamp + sub-pixel size.
    // 0 = rigid instance -> use the model radius.
    let cull_radius = select(radius, bitcast<f32>(inst.cull_radius), inst.cull_radius != 0u);
    var si_past_band = false;

    // Distance (camera-relative) with the legacy near-clamp: a sphere large relative to its
    // distance is measured from its near surface so big near objects don't drop to a coarse
    // LOD (Scene.cpp:903).
    let rel = center - cull.cam_pos.xyz;
    var dist2 = dot(rel, rel);
    if (radius * radius > dist2 * 0.0625) {
        let dn = max(sqrt(dist2) - radius, 0.0);
        dist2 = dn * dn;
    }
    if (dist2 > cull.objects_z2) {
        return res;
    }
    // FOREST-PROXY: a generated forest tree (its block's proxy child) leaves the MAIN view where its
    // block's FOREST-VOX volume has fully faded in (the end of the block's band); shadows keep it.
    // FOREST-RELOAD (2026-11-14): the band is the BLOCK's vox_band -- it starts at VOX_MIN_DIST or where
    // the block first selects its voxel level (r_far / k), whichever is further. The tree used to leave at
    // the fixed VOX_MIN_DIST end, so at a finer governor detail (r_far / k past 250 m) every tree between
    // ~290 m and r_far / k was dropped while its block still sat on its proxy-only level: a band of bare
    // ground in the middle of the forest that opened and closed with the governor. C++ stores the block's
    // r_far in `_pad` (f32 bits; 0 = unknown, the old fixed band).
    if ((inst.flags & INST_FOREST_NEAR) != 0u && (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) != 0u) {
        var vox_start = VOX_MIN_DIST;
        let k_near = cull.lod_inv_width * cull.lod_scale;
        if (inst._pad != 0u && k_near > 0.0) {
            vox_start = max(vox_start, bitcast<f32>(inst._pad) / k_near);
        }
        if (sqrt(dist2) - radius >= vox_start + max(VOX_BAND, VOX_BAND_FRAC * vox_start)) {
            // FAR-FOREST-SI: the block draws no volume; its trees go on as impostors (or, until one is
            // baked, as their coarsest mesh) instead of leaving the view.
            if (si_scale() <= 0.0) {
                return res;
            }
            si_past_band = true;
        }
    }

    // Frustum: the planes are CAMERA-RELATIVE (extracted from proj * a translation-zeroed
    // view — the engine's geometry is camera-relative), so test the camera-relative center
    // `rel`, not the absolute `center`. Testing the absolute center here shifts the frustum
    // by cam_pos (kilometres on a real map) and culls erratically.
    // debug_flags bit 0 = WGR_CULL_NO_FRUSTUM: skip the frustum test entirely. A debug
    // discriminator — if objects that vanish at certain pitches STOP vanishing with this set, the
    // frustum cull is the cause; if they still vanish, the cull is innocent (chase the draw/LOD).
    if ((cull.debug_flags & 1u) == 0u && outside_frustum(rel, cull_radius)) {
        return res;
    }

    // Sub-pixel: diameter² < (pixel_limit * lod_scale)² * detail²  -> too small to see.
    // A coarse depth-only view (weather cover, far shadow cascade) floors the metric at the
    // distance where a main-view pixel spans one of its texels; the main view leaves it 0.
    let detail2 = max(dist2, cull.lod_floor_dist2) * cull.lod_inv_width * cull.lod_inv_width;
    let diameter = model.bounding_sphere * 2.0 * scale;
    let px = cull.pixel_limit * cull.lod_scale;
    if (diameter * diameter < px * px * detail2) {
        return res;
    }

    // LOD select (FindSqrtLevel-style; ShapeLOD.cpp:1592). Walk resolutions ascending,
    // stop at the first level too rough for resol2, then step back past decal LODs.
    var level = 0u;
    if (model.lod_count >= 2u) {
        let resol2 = detail2 * cull.lod_scale * cull.lod_scale;
        var i = 1u;
        loop {
            if (i >= model.lod_count) { break; }
            let r = lods[model.lod_base + i].resolution;
            if (r * r > resol2) { break; }
            i++;
        }
        i -= 1u;
        loop {
            if (i == 0u || (lods[model.lod_base + i].is_decal & 1u) == 0u) { break; }
            i--;
        }
        level = i;
    }
    // FOREST-DESTRUCT: a forest block with a fallen tree draws only its proxy level (which holds nothing of
    // its own); its trees are drawn to the view distance as its proxy children, the fallen ones lying. Its coarse
    // union level and the FOREST-VOX brick (vox_select calls classify) would show them standing.
    if ((inst.flags & INST_FOREST_OWN_TREES) != 0u && level > 0u) {
        return res;
    }
    // TREE-LOD-FADE (is_decal bit 4 on LOD 0, `lodfade`; WGR_TREE_LOD_FADE=0 never sets it): in the MAIN
    // view the LOD 0 -> 1 switch is a dithered band of +-LOD_FADE_W around the switch distance, decided per
    // PIXEL by its own distance (gpu_driven.wgsl lod_fade_rejected), so a 50 m forest block no longer pops
    // as a whole. The instance draws LOD 0 wherever its nearest point is inside the band's far edge and
    // LOD 1 wherever its farthest point is past the near edge -- both while it straddles the band. Each
    // pixel then keeps exactly one of them. Shadow, reflection and other views keep their own choice.
    var extra = NO_EXTRA;
    var timed = false;
    var timed_level = 0u;
    if (cull.fade_ms != 0u && (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) != 0u && model.lod_count >= 2u &&
        (inst.flags & 16u) == 0u && idx < TIMED_MAX_INSTANCE) {
        // LOD-TIMED-FADE: latch, hysteresis and a timed cross-fade instead of the distance band.
        let t = lod_timed(idx, inst, model, rel, level, detail2 * cull.lod_scale * cull.lod_scale);
        if (t.on) {
            timed = true;
            timed_level = t.level;
            level = t.level;
            extra = t.extra;
            res.code = t.code;
            res.code_extra = t.code_extra;
            res.cells = t.cells;
            res.cells_extra = t.cells_extra;
            res.started = t.started;
        }
    } else if ((cull.debug_flags & CULL_VIEW_MAIN_CAMERA) != 0u && level <= 1u && model.lod_count >= 2u &&
        (lods[model.lod_base].is_decal & 16u) != 0u) {
        let k = cull.lod_inv_width * cull.lod_scale;
        if (k > 0.0) {
            let d1 = lods[model.lod_base + 1u].resolution / k;
            let d = length(rel);
            let need0 = max(d - radius, 0.0) < d1 * (1.0 + LOD_FADE_W);
            let need1 = d + radius > d1 * (1.0 - LOD_FADE_W);
            if (need0) {
                level = 0u;
                if (need1) { extra = 1u; }
            } else {
                level = 1u;
            }
        }
    }
    // FOREST-TREES: a level flagged is_decal bit 3 (`shadowcoarser`, the generated forest blocks'
    // nearest LOD) casts from the next coarser level in a shadow view (debug_flags bit 4); every
    // other view draws the level it picked.
    if ((cull.debug_flags & CULL_VIEW_SHADOW) != 0u) {
        loop {
            if (level + 1u >= model.lod_count || (lods[model.lod_base + level].is_decal & 8u) == 0u) { break; }
            level++;
        }
    }
    // LOD-STREAM: a level whose geometry is evicted draws the nearest coarser resident one
    // until it is restored (the CPU keeps the coarsest level resident, always).
    loop {
        if (level + 1u >= model.lod_count || (lods[model.lod_base + level].is_decal & 2u) == 0u) { break; }
        level++;
    }

    // Visual-only authored far tier, shared by colour and shadow culls. Never
    // admit a special/decal level as its replacement for the resident object.
    if ((inst.flags & 16u) != 0u && model.lod_count > 0u) {
        var far_level = model.lod_count - 1u;
        loop {
            if (far_level == 0u || (lods[model.lod_base + far_level].is_decal & 1u) == 0u) { break; }
            far_level--;
        }
        level = far_level;
    }

    // FOREST-VOX (WGR_FOREST_VOX=1): a level flagged is_decal bit 2 is drawn in the MAIN view by
    // the forest voxel volume (forest_vox.wgsl) instead of its coarse mesh. Every other view
    // (shadow cascades, reflections, sky/GI) keeps the mesh. vox_select sets vox_selecting so it
    // sees exactly the instances this rejects: the two sets are complements by construction.
    // Never inside VOX_MIN_DIST: up close a voxel is metres across, so the mesh keeps the near
    // field whatever level the governor picks.
    // Across [VOX_MIN_DIST, +VOX_BAND] BOTH draw and dither into each other per pixel (the mesh
    // sections carry SECTION_VOX_FADE, gpu_driven.wgsl vox_fade_rejected; vox.wgsl the inverse), so
    // the mesh is only dropped once its whole sphere lies past the band.
    // FAR-FOREST-SI: a FOREST-PROXY block (its LOD 0 an empty `proxyonly` level) draws nothing past it in
    // the main views -- neither its union mesh nor its voxel volume (vox_select sees it culled): its trees
    // are drawn to the view distance as their own impostors.
    if (si_scale() > 0.0 && level > 0u && model.lod_count >= 2u && lods[model.lod_base].section_count == 0u) {
        return res;
    }
    if ((lods[model.lod_base + level].is_decal & 4u) != 0u &&
        (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) != 0u && !vox_selecting) {
        let band = vox_band(model, level);
        if (sqrt(dist2) - radius >= band.x + band.y) {
            return res;
        }
    }

    // FAR-FOREST-SI: the impostor replaces the mesh in the main views once the instance stands at its
    // first replaceable level (the coarsest) AND its sphere projects under the frame's texels -- the
    // atlas is never magnified -- and always past its forest block's hand-over band.
    let si_k = si_scale();
    // TREE-FALL: a broken or felled tree (flags 4096 | 8192 | 16384) is never an impostor: the billboard would stand it up
    if (si_k > 0.0 && model.impostor != 0u && (inst.flags & 28672u) == 0u) {
        let si_far = level >= (model.impostor >> 24u) && 2.0 * radius * si_k < sqrt(dist2);
        if (si_past_band || si_far) {
            level = IMPOSTOR_LEVEL;
            extra = NO_EXTRA;
            timed = false;
            res.code = 0u;
            res.code_extra = 0u;
            res.cells = CELLS_BAND;
            res.cells_extra = CELLS_BAND;
            res.started = false;
        }
    }

    res.culled = false;
    res.level = level;
    // an evicted LOD 0 (LOD-STREAM above) already moved the level onto the extra one
    res.extra = select(NO_EXTRA, extra, extra != NO_EXTRA && extra > level);
    if (timed && extra != NO_EXTRA) {
        // LOD-TIMED-FADE: the outgoing level may be either side of the incoming one; never an evicted or a
        // voxel-replaced level (LOD-STREAM / FOREST-VOX above moved `level`, not it), never `level` itself.
        let ex = lods[model.lod_base + extra].is_decal;
        res.extra = select(NO_EXTRA, extra, extra != level && extra < model.lod_count && (ex & 6u) == 0u);
    }
    if (timed && (level != timed_level || (extra != NO_EXTRA && res.extra == NO_EXTRA))) {
        // The level the state chose cannot be drawn as chosen (evicted): draw what is left whole, no fade.
        res.extra = NO_EXTRA;
        res.code = select(0u, TIMED_DRAW_ALL, res.cells != CELLS_BAND);
        res.cells = select(CELLS_BAND, CELLS_ALL, res.cells != CELLS_BAND);
    }
    if (res.extra == NO_EXTRA) {
        res.code_extra = 0u;
    }
    res.dist2 = dist2;
    res.center = center;
    res.radius = radius;
    return res;
}

// Instancing collapse (docs §3.6): three passes replace the old one-sub-draw-per-(instance,
// section) emit. Instead we emit ONE instanced DrawArgs per surviving GLOBAL section, with
// instance_count = the number of instances that selected a LOD containing it and their records
// laid out contiguously. The section id already encodes (model, LOD, section), so grouping by it
// is automatic: instances at different distances pick different LODs -> different sections ->
// separate draws. No prefix sum — a single atomic bump per section carves the contiguous runs.

// Pass COUNT (1 thread / surviving instance): tally this instance into each section of its LOD.
// Also the only place that sees (surviving instance, chosen LOD) together, so the PERF-005
// survivor count + LOD histogram are recorded here. SCATTER re-derives the same survivors but
// must NOT record — it would double every count.
fn count_sections(idx: u32, level: u32, span: vec4<u32>, cells: u32) {
    // WGPU-030: a many-section LOD is tallied by the workgroup (coop_count); the per-instance
    // accounting below stays with the owner thread so it is recorded exactly once.
    if (!coop_owns(span.y)) {
        for (var s = 0u; s < span.y; s++) {
            if (walk_admit(idx, span, s) && !(span.z == 0u && cell_skipped(idx, level, span.x + s, cells))) {
                sec_tally(span.x + s, idx);
            }
        }
    }
    // PERF-RFG-206: per-workgroup, published once by whatif_flush (STAT 0 and the 8-bin level
    // histogram at STAT 8..15 were two more same-word global atomics per surviving instance).
    atomicAdd(&wg_whatif[4], 1u);
    atomicAdd(&wg_whatif[5u + min(level, 7u)], 1u);
    // COUNT sees the surviving instance and its exact model together. A zero-section
    // LOD still counts as present, conservatively, for any future retirement.
    if (cull.target_count_enabled != 0u &&
        instances[idx].model == cull.target_model_id) {
        atomicAdd(&counters[STAT_BASE + 20u], 1u);
    }
}

// TREE-LOD-FADE: tally / scatter the extra level per thread, outside the WGPU-030 cooperative walk and
// the what-if accounting (both stay with the instance's own level). COUNT and SCATTER both call these.
const NO_EXTRA: u32 = 0xFFFFFFFFu;
const LOD_FADE_W: f32 = 0.15; // mirrors gpu_driven.wgsl

// --- LOD-TIMED-FADE (WGR_LOD_TIMED_FADE=1, cull.fade_ms > 0; default off) -----------------------------
// The distance-band dither above draws every instance within +-LOD_FADE_W of a switch at BOTH levels for
// as long as the camera stays there, and the band follows the framerate governor's k, so a forest edge
// can shimmer between levels while nothing moves. Timed instead: the MAIN view latches each instance's
// level (switching only once the distance is TIMED_HYST past the threshold, so k jitter cannot flip it),
// and only on a change draws both levels for fade_ms, screen-door cross-faded by the elapsed time
// (gpu_driven.wgsl timed_fade_rejected). Outside that window one level draws. Shadow, reflection and
// sky views never reach this: they keep their own hard choice.
//
// State, per instance, written only here and reset by any CPU upload of the row (a new or re-used slot
// starts with "no state": it takes its plain level, no fade). It lives in the bottom row of `world`
// (world[0..2].w), which every consumer ignores (all take .xyz of world * v, and row 3 only feeds .w).
// Each slot holds 23 payload bits as the mantissa of a float in [1, 2), so no load or store can flush or
// canonicalise it; the CPU's 0.0 there reads as "no state". `_pad` and `flags` stay the CPU's.
//   world[0].w: bit 22 valid, bits 0-15 the switch time (ms, mod 65536);
//   state word = world[1].w payload (bits 0-15) | world[2].w payload << 16:
//     ordinary model: bits 0-3 current level, 4-7 previous level;
//     `lodfade` block (LOD 0 -> 1): bits 0-15 the 4 x 4 model-space FADE_CELL cells latched on LOD 1,
//     bits 16-31 the same before the last change. Each cell switches on its own centre's distance; a
//         pixel takes the state of the cell its model position lies in, so LOD 0 and LOD 1 stay exact
//         complements per pixel. One switch time per block: a cell that changes while another still
//         fades ends that fade early (its remainder pops); at walking speed cells change seconds apart.
// The record tag (bits 24-31 of Record::instance): 0 = none; else bits 24-30 = progress q + 1
// (q = 0..126 of the fade), bit 31 = this record is the outgoing level (ordinary models; a block's
// sections say their own level). TIMED_DRAW_ALL = timed, no fade, every pixel.
const CELLS_BAND: u32 = 0xFFFFFFFFu;
const CELLS_ALL: u32 = 0xFFFFu;
const TIMED_DRAW_ALL: u32 = 0x80000000u;
const TIMED_MAX_INSTANCE: u32 = 0x1000000u;
const TIMED_HYST: f32 = 0.07;
const TS_VALID: u32 = 0x400000u;  // bit 22 of the world[0].w payload
const TS_ONE: u32 = 0x3F800000u;   // 1.0: the exponent every state slot carries
const TS_PAYLOAD: u32 = 0x7FFFFFu;
const FADE_CELL: f32 = 16.0; // mirrors gpu_driven.wgsl

struct TimedLod {
    on: bool,
    level: u32,
    extra: u32,
    code: u32,
    code_extra: u32,
    cells: u32,
    cells_extra: u32,
    // a switch started this frame (counted by COUNT as PERF-005 +23; classify must not touch `counters`,
    // vox_select's automatic layout has no such binding)
    started: bool,
};

fn timed_tag(q: u32, outgoing: bool) -> u32 {
    return ((q + 1u) | select(0u, 128u, outgoing)) << 24u;
}

fn timed_store(idx: u32, state: u32, t16: u32) {
    instances[idx].world[0].w = bitcast<f32>(TS_ONE | TS_VALID | (t16 & 0xFFFFu));
    instances[idx].world[1].w = bitcast<f32>(TS_ONE | (state & 0xFFFFu));
    instances[idx].world[2].w = bitcast<f32>(TS_ONE | (state >> 16u));
}

// The payload of one state slot; 0 when it does not carry the 1.0 exponent (the CPU's 0.0).
fn timed_slot(v: f32) -> u32 {
    let b = bitcast<u32>(v);
    return select(0u, b & TS_PAYLOAD, (b & ~TS_PAYLOAD) == TS_ONE);
}

// The fade cell (0..15) of a model-space x / z, the same split gpu_driven.wgsl makes per pixel.
fn fade_cell_axis(v: f32) -> u32 {
    return u32(clamp(floor(v / FADE_CELL) + 2.0, 0.0, 3.0));
}

fn lod_timed(idx: u32, inst: Instance, model: Model, rel: vec3<f32>, raw: u32, resol2: f32) -> TimedLod {
    var t: TimedLod;
    t.on = false;
    t.level = raw;
    t.extra = NO_EXTRA;
    t.code = 0u;
    t.code_extra = 0u;
    t.cells = CELLS_BAND;
    t.cells_extra = CELLS_BAND;
    t.started = false;
    let s0 = timed_slot(inst.world[0].w);
    let valid = (s0 & TS_VALID) != 0u;
    let st = (timed_slot(inst.world[1].w) & 0xFFFFu) | ((timed_slot(inst.world[2].w) & 0xFFFFu) << 16u);
    let now16 = cull.fade_now_ms & 0xFFFFu;
    let t16 = s0 & 0xFFFFu;
    let el = (now16 + 0x10000u - t16) & 0xFFFFu;
    let fade = max(cull.fade_ms, 1u);
    var q = min(el * 126u / fade, 126u);
    if ((lods[model.lod_base].is_decal & 16u) != 0u) {
        let k = cull.lod_inv_width * cull.lod_scale;
        if (raw > 1u || k <= 0.0) {
            // past LOD 1 the block switches whole, as before; its cells all wait on LOD 1
            if (!valid || st != 0xFFFFFFFFu) {
                timed_store(idx, 0xFFFFFFFFu, now16);
            }
            return t;
        }
        let d1 = lods[model.lod_base + 1u].resolution / k;
        var cur = select(0u, st & 0xFFFFu, valid);
        var prev = select(0u, st >> 16u, valid);
        var nc = 0u;
        for (var c = 0u; c < 16u; c++) {
            let m = vec4<f32>((f32(c & 3u) - 1.5) * FADE_CELL, 0.0, (f32(c >> 2u) - 1.5) * FADE_CELL, 0.0);
            let dc = length(rel + (inst.world * m).xyz);
            let b = (cur >> c) & 1u;
            var nb = b;
            if (!valid) {
                nb = select(0u, 1u, dc > d1);
            } else if (b == 0u && dc > d1 * (1.0 + TIMED_HYST)) {
                nb = 1u;
            } else if (b == 1u && dc < d1 * (1.0 - TIMED_HYST)) {
                nb = 0u;
            }
            nc |= nb << c;
        }
        var fading = valid && prev != cur && el < fade;
        if (!valid) {
            cur = nc;
            prev = nc;
            fading = false;
            timed_store(idx, cur | (prev << 16u), now16);
        } else if (nc != cur) {
            prev = cur;
            cur = nc;
            fading = true;
            q = 0u;
            timed_store(idx, cur | (prev << 16u), now16);
        } else if (prev != cur && !fading) {
            prev = cur;
            timed_store(idx, cur | (prev << 16u), t16);
        }
        t.started = fading && q == 0u;
        let m0 = (~cur & 0xFFFFu) | select(0u, ~prev & 0xFFFFu, fading);
        let m1 = cur | select(0u, prev, fading);
        let code = timed_tag(select(126u, q, fading), false);
        t.on = true;
        t.code = code;
        if (m0 != 0u) {
            t.level = 0u;
            t.cells = m0;
            if (m1 != 0u) {
                t.extra = 1u;
                t.cells_extra = m1;
                t.code_extra = code;
            }
        } else {
            t.level = 1u;
            t.cells = m1;
        }
        return t;
    }
    if (model.lod_count > 16u) {
        return t;
    }
    // Hysteresis: the latched level stands while it is a level the distance would pick TIMED_HYST nearer
    // or farther; past that it moves to the nearest such level.
    let rlo = level_for(model.lod_base, model.lod_count, resol2 * (1.0 - TIMED_HYST) * (1.0 - TIMED_HYST));
    let rhi = level_for(model.lod_base, model.lod_count, resol2 * (1.0 + TIMED_HYST) * (1.0 + TIMED_HYST));
    let ok = valid && (st & 15u) < model.lod_count && ((st >> 4u) & 15u) < model.lod_count;
    var cur = select(raw, st & 15u, ok);
    var prev = select(raw, (st >> 4u) & 15u, ok);
    var fading = ok && prev != cur && el < fade;
    let nl = clamp(cur, min(rlo, raw), max(rhi, raw));
    if (!ok) {
        fading = false;
        timed_store(idx, raw | (raw << 4u), now16);
    } else if (nl != cur) {
        prev = cur;
        cur = nl;
        fading = true;
        q = 0u;
        timed_store(idx, cur | (prev << 4u), now16);
    } else if (prev != cur && !fading) {
        prev = cur;
        timed_store(idx, cur | (prev << 4u), t16);
    }
    t.on = true;
    t.level = cur;
    t.started = fading && q == 0u;
    if (fading) {
        t.extra = prev;
        t.code = timed_tag(q, false);
        t.code_extra = timed_tag(q, true);
    }
    return t;
}

// TREE-LOD-CELLS (EngineWgpu RegisterGpuModel): a `lodfade` model's LOD 0 and LOD 1 sections may carry
// their model-space column in the high bits of `variant` (bit 2 = present; 3-9 / 10-16 centre x / z in
// metres +64, 17-22 horizontal radius, 23-26 / 27-31 y low / high in 3 m steps +8). In the MAIN view a
// section is skipped when its column's sphere is outside the frustum, or when gpu_driven.wgsl
// lod_fade_rejected would drop every pixel of it: a LOD 0 section whose every point lies horizontally
// past the fade band's far edge d1 * (1 + LOD_FADE_W) (a pixel's distance is at least its horizontal
// one), a LOD 1 section whose every point lies inside the near edge d1 * (1 - LOD_FADE_W). The picture
// is the same; the dense level's work is done only for the trees near the camera. Other views draw
// every section.
const SECTION_VARIANT_MASK: u32 = 3u;
const SECTION_CELL: u32 = 4u;
fn cell_skipped(idx: u32, level: u32, gsec: u32, cells: u32) -> bool {
    let v = sections[gsec].variant;
    if (level > 1u || (v & SECTION_CELL) == 0u || (cull.debug_flags & CULL_VIEW_MAIN_CAMERA) == 0u) {
        return false;
    }
    let inst = instances[idx];
    let model = models[inst.model];
    if (model.lod_count < 2u || (lods[model.lod_base].is_decal & 16u) == 0u) {
        return false;
    }
    if (cells != CELLS_BAND) {
        // LOD-TIMED-FADE: skip the section when none of the fade cells its model-space column overlaps
        // draws this level (gpu_driven.wgsl rejects every pixel of it there), else the frustum decides.
        let mcx = f32(i32((v >> 3u) & 127u) - 64);
        let mcz = f32(i32((v >> 10u) & 127u) - 64);
        let mr = f32((v >> 17u) & 63u) + 1.0;
        let x0 = fade_cell_axis(mcx - mr);
        let x1 = fade_cell_axis(mcx + mr);
        let z0 = fade_cell_axis(mcz - mr);
        let z1 = fade_cell_axis(mcz + mr);
        var over = 0u;
        for (var z = z0; z <= z1; z++) {
            for (var x = x0; x <= x1; x++) {
                over |= 1u << (x + 4u * z);
            }
        }
        if ((over & cells) == 0u) {
            return true;
        }
        let ylo_t = f32(i32((v >> 23u) & 15u) - 8) * 3.0;
        let yhi_t = f32(i32((v >> 27u) & 31u) - 8) * 3.0;
        let hh_t = 0.5 * (yhi_t - ylo_t);
        let w_t = inst.world;
        let c_t = inst.center.xyz + (w_t * vec4<f32>(mcx, 0.5 * (ylo_t + yhi_t), mcz, 0.0)).xyz - cull.cam_pos.xyz;
        let sx_t = max(length(w_t[0].xyz), length(w_t[2].xyz));
        let r_t = mr - 1.0;
        let sphere_t = sqrt(r_t * r_t * sx_t * sx_t + hh_t * hh_t * dot(w_t[1].xyz, w_t[1].xyz));
        return (cull.debug_flags & 1u) == 0u && outside_frustum(c_t, sphere_t);
    }
    let k = cull.lod_inv_width * cull.lod_scale;
    if (k <= 0.0) {
        return false;
    }
    let d1 = lods[model.lod_base + 1u].resolution / k;
    let cx = f32(i32((v >> 3u) & 127u) - 64);
    let cz = f32(i32((v >> 10u) & 127u) - 64);
    let r = f32((v >> 17u) & 63u);
    let ylo = f32(i32((v >> 23u) & 15u) - 8) * 3.0;
    let yhi = f32(i32((v >> 27u) & 31u) - 8) * 3.0;
    let ymid = 0.5 * (ylo + yhi);
    let hh = 0.5 * (yhi - ylo);
    let w = inst.world;
    // camera-relative world centre of the column (inst.center is the model origin's world position)
    let c = inst.center.xyz + (w * vec4<f32>(cx, ymid, cz, 0.0)).xyz - cull.cam_pos.xyz;
    let sx = max(length(w[0].xyz), length(w[2].xyz));
    // a tilted instance leans its column: its horizontal reach grows by the half height times the
    // horizontal part of the model's up axis
    let reach = r * sx + hh * length(w[1].xz);
    if (level == 0u && length(c.xz) - reach > d1 * (1.0 + LOD_FADE_W)) {
        return true;
    }
    let sphere = sqrt(r * r * sx * sx + hh * hh * dot(w[1].xyz, w[1].xyz));
    if (level == 1u && length(c) + sphere < d1 * (1.0 - LOD_FADE_W)) {
        return true;
    }
    return (cull.debug_flags & 1u) == 0u && outside_frustum(c, sphere);
}
fn count_sections_extra(idx: u32, level: u32, cells: u32) {
    let lod = lods[models[instances[idx].model].lod_base + level];
    for (var s = 0u; s < lod.section_count; s++) {
        if (cell_skipped(idx, level, lod.section_base + s, cells)) { continue; }
        sec_tally(lod.section_base + s, idx);
    }
}
fn scatter_sections_extra(idx: u32, level: u32, cells: u32, code: u32) {
    let lod = lods[models[instances[idx].model].lod_base + level];
    let n_rec = arrayLength(&out_records);
    for (var s = 0u; s < lod.section_count; s++) {
        let gsec = lod.section_base + s;
        if (cell_skipped(idx, level, gsec, cells)) { continue; }
        let slot = sec_slot(gsec, idx);
        if (slot < n_rec) {
            out_records[slot] = Record(idx | code, gsec);
        }
    }
}

// Triangles of one LOD level of one instance (sum of its sections' index counts / 3).
fn lod_triangles(lod_base: u32, level: u32) -> u32 {
    let lod = lods[lod_base + level];
    var tris = 0u;
    for (var s = 0u; s < lod.section_count; s++) {
        tris += sections[lod.section_base + s].index_count / 3u;
    }
    return tris;
}

// The LOD this instance would pick under a scaled detail multiplier (same rule as classify:
// the coarsest level whose resolution^2 <= resol2, stepped back over decal levels).
fn level_for(lod_base: u32, lod_count: u32, resol2: f32) -> u32 {
    if (lod_count < 2u) {
        return 0u;
    }
    var i = 1u;
    loop {
        if (i >= lod_count) { break; }
        let r = lods[lod_base + i].resolution;
        if (r * r > resol2) { break; }
        i++;
    }
    i -= 1u;
    loop {
        if (i == 0u || (lods[lod_base + i].is_decal & 1u) == 0u) { break; }
        i--;
    }
    return i;
}

// What-if accounting (word map +16..+19): the survivors' triangle total under four alternative
// detail multipliers. Sub-pixel and distance culls are not re-evaluated -- the question is
// what the SAME survivors would cost one step finer or coarser, which is the governor's
// question. Costs four LOD walks and four section sums per surviving instance.
// PERF-RFG-206: the what-if sums go through a per-workgroup accumulator and ONE global add per
// workgroup (whatif_flush). Four global atomics on the same four words for every surviving
// instance in every view serialised the COUNT passes (Everon: cull_total 3.4 ms of a 20 ms frame).
// [0..3] what-if sums (STAT 16..19), [4] survivors (STAT 0), [5..12] level histogram (STAT 8..15).
var<workgroup> wg_whatif: array<atomic<u32>, 13>;

// The four what-if levels of one instance, shared by the one-thread and the cooperative sums so
// both pick exactly the same levels from exactly the same float expressions.
fn whatif_levels(idx: u32, dist2: f32) -> vec4<u32> {
    let inst = instances[idx];
    let model = models[inst.model];
    if ((inst.flags & 16u) != 0u) {
        let level = level_for(model.lod_base, model.lod_count, 1.0e30);
        return vec4<u32>(level, level, level, level);
    }
    let base_detail2 = dist2 * cull.lod_inv_width * cull.lod_inv_width;
    let scale2 = cull.lod_scale * cull.lod_scale;
    let f0 = 0.5;
    let f1 = 0.70710678;
    let f2 = 1.41421356;
    let f3 = 2.0;
    return vec4<u32>(level_for(model.lod_base, model.lod_count, base_detail2 * f0 * f0 * scale2),
                     level_for(model.lod_base, model.lod_count, base_detail2 * f1 * f1 * scale2),
                     level_for(model.lod_base, model.lod_count, base_detail2 * f2 * f2 * scale2),
                     level_for(model.lod_base, model.lod_count, base_detail2 * f3 * f3 * scale2));
}

fn whatif_triangles(idx: u32, dist2: f32) {
    let lod_base = models[instances[idx].model].lod_base;
    let l = whatif_levels(idx, dist2);
    // WGPU-030: a level the previous step already summed is not summed again (level_for never
    // decreases as resol2 grows, so repeats are adjacent; a one-LOD model picks level 0 four
    // times, the far tier one level four times). Same totals, up to a quarter of the walk.
    let t0 = lod_triangles(lod_base, l.x);
    var t1 = t0;
    if (l.y != l.x) { t1 = lod_triangles(lod_base, l.y); }
    var t2 = t1;
    if (l.z != l.y) { t2 = lod_triangles(lod_base, l.z); }
    var t3 = t2;
    if (l.w != l.z) { t3 = lod_triangles(lod_base, l.w); }
    atomicAdd(&wg_whatif[0], t0);
    atomicAdd(&wg_whatif[1], t1);
    atomicAdd(&wg_whatif[2], t2);
    atomicAdd(&wg_whatif[3], t3);
}

// Thread 0 of the workgroup publishes the workgroup's what-if sums. Call from uniform control
// flow after a barrier that follows every whatif_triangles (and, WGPU-030, coop_count) of the group.
fn whatif_flush(local: u32) {
    if (local == 0u) {
        for (var i = 0u; i < 4u; i++) {
            let v = atomicLoad(&wg_whatif[i]);
            if (v != 0u) {
                atomicAdd(&counters[STAT_BASE + 16u + i], v);
            }
        }
        let survivors = atomicLoad(&wg_whatif[4]);
        if (survivors != 0u) {
            atomicAdd(&counters[STAT_BASE + 0u], survivors);
        }
        for (var l = 0u; l < 8u; l++) {
            let v = atomicLoad(&wg_whatif[5u + l]);
            if (v != 0u) {
                atomicAdd(&counters[STAT_BASE + 8u + l], v);
            }
        }
    }
}

// Pass SCATTER (1 thread / surviving instance): append this instance's record into each of its
// sections' runs. sec_count[s] holds the run's fill cursor (seeded to the run base by EMIT).
fn scatter_sections(idx: u32, level: u32, span: vec4<u32>, cells: u32, code: u32) {
    if (coop_owns(span.y)) {
        return; // WGPU-030: coop_scatter fills this instance's runs
    }
    let n_rec = arrayLength(&out_records);
    for (var s = 0u; s < span.y; s++) {
        if (!walk_admit(idx, span, s) || (span.z == 0u && cell_skipped(idx, level, span.x + s, cells))) {
            continue;
        }
        let gsec = span.x + s;
        let slot = sec_slot(gsec, idx);
        // In-bounds only: a section whose run overflowed out_records (EMIT emitted no arg for it)
        // still bumps here, but its writes past the end are dropped — nothing draws them anyway.
        if (slot < n_rec) {
            out_records[slot] = Record(idx | code, gsec);
        }
    }
}

// --- WGPU-030 cooperative walks. Called by every thread of the workgroup after the barrier; each
// thread takes every 64th section of every instance the workgroup published. No barrier inside, so
// the data-dependent branches below are fine for uniformity.

// Partial triangle sum of one LOD over this thread's stride (lod_triangles, split 64 ways).
fn coop_lod_triangles(lod_base: u32, level: u32, li: u32) -> u32 {
    let lod = lods[lod_base + level];
    var tris = 0u;
    for (var s = li; s < lod.section_count; s += 64u) {
        tris += sections[lod.section_base + s].index_count / 3u;
    }
    return tris;
}

// whatif_triangles for one published instance, with the section sums split across the workgroup
// and gathered in wg_whatif (one global atomic per word per workgroup, see whatif_flush).
fn coop_whatif(idx: u32, dist2: f32, li: u32) {
    let lod_base = models[instances[idx].model].lod_base;
    let l = whatif_levels(idx, dist2);
    let t0 = coop_lod_triangles(lod_base, l.x, li);
    var t1 = t0;
    if (l.y != l.x) { t1 = coop_lod_triangles(lod_base, l.y, li); }
    var t2 = t1;
    if (l.z != l.y) { t2 = coop_lod_triangles(lod_base, l.z, li); }
    var t3 = t2;
    if (l.w != l.z) { t3 = coop_lod_triangles(lod_base, l.w, li); }
    if (t0 != 0u) { atomicAdd(&wg_whatif[0], t0); }
    if (t1 != 0u) { atomicAdd(&wg_whatif[1], t1); }
    if (t2 != 0u) { atomicAdd(&wg_whatif[2], t2); }
    if (t3 != 0u) { atomicAdd(&wg_whatif[3], t3); }
}

// COUNT half: tally every published instance into its sections, plus its what-if share.
fn coop_count(li: u32) {
    for (var t = 0u; t < 64u; t++) {
        let idx = wg_coop_inst[t];
        if (idx == COOP_NONE) {
            continue;
        }
        let span = wg_coop_span[t];
        let first = coop_first(idx, span);
        let end = first + span.y;
        for (var base = first / CHUNK_CLUSTERS * CHUNK_CLUSTERS; base < end; base += CHUNK_CLUSTERS) {
            if (span.w != 0u && !chunk_admit(idx, span.w + 3u * (base / CHUNK_CLUSTERS))) {
                continue; // uniform: the whole workgroup tests the same chunk
            }
            let r = base + li;
            if (r < first || r >= end) {
                continue;
            }
            let s = r - first;
            if (walk_admit(idx, span, s) && !(span.z == 0u && cell_skipped(idx, wg_coop_level[t], span.x + s, wg_coop_cells[t]))) {
                sec_tally(span.x + s, idx);
            }
        }
        coop_whatif(idx, wg_coop_dist2[t], li);
    }
}

// SCATTER half: append every published instance's record into each of its sections' runs.
fn coop_scatter(li: u32) {
    let n_rec = arrayLength(&out_records);
    for (var t = 0u; t < 64u; t++) {
        let idx = wg_coop_inst[t];
        if (idx == COOP_NONE) {
            continue;
        }
        let span = wg_coop_span[t];
        let first = coop_first(idx, span);
        let end = first + span.y;
        for (var base = first / CHUNK_CLUSTERS * CHUNK_CLUSTERS; base < end; base += CHUNK_CLUSTERS) {
            if (span.w != 0u && !chunk_admit(idx, span.w + 3u * (base / CHUNK_CLUSTERS))) {
                continue; // uniform: the whole workgroup tests the same chunk
            }
            let r = base + li;
            if (r < first || r >= end) {
                continue;
            }
            let s = r - first;
            if (!walk_admit(idx, span, s) || (span.z == 0u && cell_skipped(idx, wg_coop_level[t], span.x + s, wg_coop_cells[t]))) {
                continue;
            }
            let gsec = span.x + s;
            let slot = sec_slot(gsec, idx);
            if (slot < n_rec) {
                out_records[slot] = Record(idx | wg_coop_code[t], gsec);
            }
        }
    }
}

// Hi-Z occlusion test (main_occlude only). Projects the instance's world-space bounding-sphere
// AABB to the screen, picks the mip whose texels cover the rect, samples the reversed-Z Hi-Z
// (min over the region = the FARTHEST occluder), and reports occluded when even the sphere's
// NEAREST point is behind that occluder — the conservative Hi-Z test. Bails (returns false =
// visible) whenever it can't test safely: a bound crossing the near plane, or a screen rect that
// leaves the viewport (edge texels carry no coverage info for the off-screen part).
// GROVE-INVISIBLE: the occlusion bounds are static, the depth holds the wind-swayed canopy. With the
// tight test (occlusion bits 8..10) a canopy bound grows by the most any of its vertices can move this
// frame (veg_sway + branch sway + leaf flutter + Grove BRANCH-WIND, bounded in cull.rs sway_pad_bits from the same lanes and
// constants), so a swayed vertex stays inside the tested sphere. `model_top` = the highest model-space
// height the bound can hold. 0 with the old 2x2 test, so that path is unchanged.
fn sway_pad(inst: Instance, model_top: f32) -> f32 {
    if (((cull.occlusion >> 8u) & 7u) == 0u || (inst.flags & 7u) == 0u) {
        return 0.0;
    }
    var h = max(model_top, 0.0);
    if ((inst.flags & 1u) != 0u) {
        h = (h + 1.0) * 3.0; // veg_sway_height for a bush (VEG_BUSH_FOOT, VEG_BUSH_SCALE)
    }
    return f32(cull.sway_pad & 0xFFFFu) * 0.01 + f32(cull.sway_pad >> 16u) * 1.0e-4 * h;
}

// The instance-level occlusion radius: the conform cull radius when larger, plus the wind margin.
fn occlusion_radius(idx: u32, res: CullResult) -> f32 {
    let inst = instances[idx];
    let r = max(res.radius, select(0.0, bitcast<f32>(inst.cull_radius), inst.cull_radius != 0u));
    if (((cull.occlusion >> 8u) & 7u) == 0u) {
        return res.radius;
    }
    let scale = max(inst.center.w, 1.0e-6);
    let top = length(res.center - inst.world[3].xyz) / scale + res.radius / scale;
    return r + sway_pad(inst, top);
}

fn occluded(center: vec3<f32>, radius: f32) -> bool {
    let rel = center - cull.cam_pos.xyz;
    var uv_min = vec2<f32>(1.0e30, 1.0e30);
    var uv_max = vec2<f32>(-1.0e30, -1.0e30);
    var depth_near = 0.0; // max reversed-Z over the corners = the sphere's nearest point
    for (var i = 0u; i < 8u; i++) {
        let sx = select(-1.0, 1.0, (i & 1u) != 0u);
        let sy = select(-1.0, 1.0, (i & 2u) != 0u);
        let sz = select(-1.0, 1.0, (i & 4u) != 0u);
        let corner = rel + vec3<f32>(sx, sy, sz) * radius;
        let clip = cull.view_proj * vec4<f32>(corner, 1.0);
        // clip.w = view-space forward distance; <= 0 means the bound straddles/behind the near
        // plane, where the perspective projection is unreliable -> don't cull.
        if (clip.w <= 1.0e-4) {
            return false;
        }
        // view_proj is the FORWARD projection (near->0, far->1); the pipelines apply
        // frame.wgsl reverse_z (z = w - z) before rasterizing, so the depth buffer + Hi-Z store
        // reversed-Z. Match that exactly here (z/w would compare forward depth against a reversed
        // Hi-Z — the whole scene reads "not occluded"). This is NOT visible to the frustum cull
        // (which only uses x/y/w), so it must be applied specifically here.
        let uv = vec2<f32>(clip.x / clip.w * 0.5 + 0.5, clip.y / clip.w * -0.5 + 0.5);
        let depth = (clip.w - clip.z) / clip.w; // reverse_z, matching the depth buffer
        uv_min = min(uv_min, uv);
        uv_max = max(uv_max, uv);
        depth_near = max(depth_near, depth);
    }
    // Clamp the screen rect to the viewport rather than bailing on any overhang: the off-screen
    // part of the bound is frustum-clipped and never rasterized, so testing only the ON-screen
    // extent is still correct — and it recovers the (large) set of edge-poking objects that a
    // full-viewport view otherwise leaves undrawn-but-uncalled. depth_near stays computed from ALL
    // 8 corners (incl. off-screen ones), which only makes culling MORE conservative (the nearest
    // corner is the hardest to be behind an occluder), never over-culls. A clamped-edge texel that
    // is a hole (sky) just keeps the object. (The near-plane bail above is still mandatory — a
    // bound crossing the near plane can't be projected at all.)
    // PREPASS-OCCL tests against LAST frame's view: a bound wholly outside that viewport was
    // never in its depth, so it cannot be judged hidden (clamping would sample an edge texel).
    if (any(uv_max < vec2<f32>(0.0)) || any(uv_min > vec2<f32>(1.0))) {
        return false;
    }
    uv_min = clamp(uv_min, vec2<f32>(0.0), vec2<f32>(1.0));
    uv_max = clamp(uv_max, vec2<f32>(0.0), vec2<f32>(1.0));
    // Mip whose texel spans the rect (rect <= ~1 texel wide at that level, so the 2x2 below
    // covers it). ceil(log2(max screen extent in texels)).
    let extent = (uv_max - uv_min) * cull.viewport;
    let max_px = max(extent.x, extent.y);
    var mip = 0;
    if (max_px > 1.0) {
        mip = i32(ceil(log2(max_px)));
    }
    // GROVE-PERF Hi-Z tight (occlusion bits 8..10 = t, WGR_HIZ_TIGHT_*): t mips finer, every texel the rect
    // covers (<= (2^t + 1)^2). Still a min over a superset of the rect, so still conservative; a finer
    // texel just mixes in less of the far depth around the rect (a canopy gap next to a hidden cluster).
    let tight = (cull.occlusion >> 8u) & 7u;
    mip = clamp(mip - i32(tight), 0, i32(cull.hiz_mips) - 1);
    let mip_dims = vec2<f32>(max(cull.viewport / exp2(f32(mip)), vec2<f32>(1.0, 1.0)));
    let maxc = vec2<i32>(mip_dims) - vec2<i32>(1, 1);
    // Sample the four rect corners at this mip (up to a 2x2 block); min = farthest occluder.
    let c0 = clamp(vec2<i32>(uv_min * mip_dims), vec2<i32>(0), maxc);
    let c1 = clamp(vec2<i32>(vec2<f32>(uv_max.x, uv_min.y) * mip_dims), vec2<i32>(0), maxc);
    let c2 = clamp(vec2<i32>(vec2<f32>(uv_min.x, uv_max.y) * mip_dims), vec2<i32>(0), maxc);
    let c3 = clamp(vec2<i32>(uv_max * mip_dims), vec2<i32>(0), maxc);
    var far = textureLoad(hiz, c0, mip).r;
    if (tight != 0u) {
        for (var y = c0.y; y <= c3.y; y++) {
            for (var x = c0.x; x <= c3.x; x++) {
                far = min(far, textureLoad(hiz, vec2<i32>(x, y), mip).r);
                if (depth_near >= far) {
                    return false;
                }
            }
        }
        return true;
    }
    far = min(far, textureLoad(hiz, c1, mip).r);
    far = min(far, textureLoad(hiz, c2, mip).r);
    far = min(far, textureLoad(hiz, c3, mip).r);
    // Reversed-Z: occluded when the sphere's nearest point is still behind (smaller reversed-Z
    // than) the farthest occluder covering the whole rect.
    return depth_near < far;
}

// --- Three-pass instancing-collapse entries (docs §3.6) ---
// The single-dispatch cull is split into COUNT -> EMIT -> SCATTER, one dispatch each (wgpu
// auto-barriers the storage writes between passes). COUNT/SCATTER run 1 thread / instance; EMIT
// runs 1 thread / global section. classify() (and occluded()) are pure, so COUNT and SCATTER
// see the SAME survivors — an instance counted in a section is scattered into that same run.

// Frustum + distance + LOD only (prepass / occluder set, and every shadow cascade). No Hi-Z.
// WGPU-030: no early return before the barrier -- every thread of the workgroup must reach it.
// GROVE-CULL: thread (workgroup w, lane l) takes instance l * workgroups + w, a bijection over the
// dispatch. Neighbouring instances -- the trees of one forest block, all near the camera together --
// land in different workgroups, so the cooperative cluster walks (serial over the 64 instances a
// workgroup publishes) spread over the GPU instead of queueing in one or two workgroups. Every test
// is per instance and the counts are atomics, so the result is the same; only record order changes.
fn spread_index(w: u32, workgroups: u32, l: u32) -> u32 {
    return l * workgroups + w;
}

// CULL-CELLS keeps the GROVE-CULL spread mapping. A first version kept 16 lanes on one cell so a skip was uniform,
// and the main / colour cull at the forest poses got 1.5-1.8 ms SLOWER: the neighbours of a forest block landed in one
// workgroup again and queued their cooperative cluster walks there (measured 2026-11-18). Each thread now tests its
// own cell's box; the box texel pair is the only thing a skipped instance reads.
fn cull_index(w: u32, workgroups: u32, l: u32) -> u32 {
    return spread_index(w, workgroups, l);
}

@compute @workgroup_size(64)
fn count(@builtin(workgroup_id) wid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>,
         @builtin(local_invocation_index) li: u32) {
    if (li < 13u) {
        atomicStore(&wg_whatif[li], 0u);
    }
    workgroupBarrier();
    let idx = cull_index(wid.x, nwg.x, li);
    var coop_idx = COOP_NONE;
    var coop_level = 0u;
    var coop_cells = CELLS_BAND;
    var coop_code = 0u;
    var coop_dist2 = 0.0;
    var span = vec4<u32>(0u);
    if (idx < cull.instance_count && !cell_skipped_counted(idx)) {
        let res = classify(idx);
        if (!res.culled) {
            span = walk_span(idx, res.level);
            count_sections(idx, res.level, span, res.cells);
            if (res.started) { atomicAdd(&counters[STAT_BASE + 23u], 1u); } // PERF-005 +23: switches started
            if (res.extra != NO_EXTRA) {
                count_sections_extra(idx, res.extra, res.cells_extra);
                // PERF-005 +22: instances whose two levels are dithered into each other (the band, or a timed fade
                // in progress); a timed block whose cells merely split between the levels (q = 126) is not one.
                if (res.code == 0u || ((res.code >> 24u) & 127u) != 127u) {
                    atomicAdd(&counters[STAT_BASE + 22u], 1u);
                }
            }
            if (coop_owns(span.y)) {
                coop_idx = idx;
                coop_level = res.level;
                coop_cells = res.cells;
                coop_code = res.code;
                coop_dist2 = res.dist2;
            } else {
                whatif_triangles(idx, res.dist2);
            }
        }
    }
    wg_coop_inst[li] = coop_idx;
    wg_coop_level[li] = coop_level;
    wg_coop_cells[li] = coop_cells;
    wg_coop_code[li] = coop_code;
    wg_coop_span[li] = span;
    wg_coop_dist2[li] = coop_dist2;
    workgroupBarrier();
    coop_count(li);
    workgroupBarrier();
    whatif_flush(li);
}

// Frustum + distance + LOD + Hi-Z occlusion (color pass). COUNT half; must agree with the
// occlusion-view SCATTER (classify + occluded are pure, so both passes see the same survivors).
@compute @workgroup_size(64)
fn count_occlude(@builtin(workgroup_id) wid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>,
                 @builtin(local_invocation_index) li: u32) {
    if (li < 13u) {
        atomicStore(&wg_whatif[li], 0u);
    }
    workgroupBarrier();
    let idx = cull_index(wid.x, nwg.x, li);
    var coop_idx = COOP_NONE;
    var coop_level = 0u;
    var coop_cells = CELLS_BAND;
    var coop_code = 0u;
    var coop_dist2 = 0.0;
    var span = vec4<u32>(0u);
    if (REFILL_COMPILED && idx < cull.instance_count && (cull.occlusion & OCCL_REFILL_MARK) != 0u && refill_marked(idx)) {
        instances[idx].world[3].w = REFILL_DRAWN; // REFILL-MARK: SCATTER marks what the prepass leaves out
    }
    if (idx < cull.instance_count && !cell_skipped_counted(idx)) {
        let res = classify(idx);
        if (!res.culled && !(cull.occlusion != 0u && occluded(res.center, occlusion_radius(idx, res)))) {
            span = walk_span(idx, res.level);
            count_sections(idx, res.level, span, res.cells);
            if (res.started) { atomicAdd(&counters[STAT_BASE + 23u], 1u); } // PERF-005 +23: switches started
            if (res.extra != NO_EXTRA) {
                count_sections_extra(idx, res.extra, res.cells_extra);
                // PERF-005 +22: instances whose two levels are dithered into each other (the band, or a timed fade
                // in progress); a timed block whose cells merely split between the levels (q = 126) is not one.
                if (res.code == 0u || ((res.code >> 24u) & 127u) != 127u) {
                    atomicAdd(&counters[STAT_BASE + 22u], 1u);
                }
            }
            if (coop_owns(span.y)) {
                coop_idx = idx;
                coop_level = res.level;
                coop_cells = res.cells;
                coop_code = res.code;
                coop_dist2 = res.dist2;
            } else {
                whatif_triangles(idx, res.dist2);
            }
        }
    }
    wg_coop_inst[li] = coop_idx;
    wg_coop_level[li] = coop_level;
    wg_coop_cells[li] = coop_cells;
    wg_coop_code[li] = coop_code;
    wg_coop_span[li] = span;
    wg_coop_dist2[li] = coop_dist2;
    workgroupBarrier();
    coop_count(li);
    workgroupBarrier();
    whatif_flush(li);
}

// EMIT (1 thread / GLOBAL section): allocate the section's contiguous out_records run and emit
// its one instanced DrawArgs. Layout-agnostic (no Hi-Z), so this single entry serves both the
// main and the occlusion pipelines.
@compute @workgroup_size(64)
fn emit_args(@builtin(global_invocation_id) gid: vec3<u32>) {
    let s = gid.x;
    if (s >= arrayLength(&sections)) {
        return;
    }
    // REFILL-SPLIT (colour view): sec_count holds the tallies, then sec_count[half + s] the marked share.
    let split = REFILL_COMPILED && (cull.occlusion & OCCL_REFILL_SPLIT) != 0u;
    let half = arrayLength(&sec_count) / 2u;
    if (split && s >= half) {
        return;
    }
    let c = atomicLoad(&sec_count[s]);
    if (c == 0u) {
        return;
    }
    var m = 0u;
    if (split) {
        m = atomicLoad(&sec_count[half + s]);
    }
    // Reserve the run BEFORE any cap check, so an un-emitted section still gets a UNIQUE base and
    // SCATTER never collides two sections at base 0. Repurpose sec_count[s] as the fill cursor.
    // REFILL-SPLIT: the marked instances' records first (cursor sec_count[half + s]), the rest after them.
    let base = atomicAdd(&counters[cull.variant_count], c);
    atomicStore(&sec_count[s], base + m);
    if (split) {
        atomicStore(&sec_count[half + s], base);
    }
    // Records overflow: run reserved past out_records -> emit no arg (SCATTER's bound check drops
    // the out-of-range writes). Never silently wrap; the counter readback surfaces it.
    if (base + c > arrayLength(&out_records)) {
        atomicAdd(&counters[STAT_BASE + 21u], c);
        return;
    }
    let sec = sections[s];
    let v = sec.variant & SECTION_VARIANT_MASK; // TREE-LOD-CELLS packs a column above bit 1
    if (v >= cull.variant_count) {
        return;
    }
    // Arg compaction unchanged — but the arg count is now (# surviving sections) not (# pairs),
    // so this per-variant cap is effectively unreachable (bounded by the registered section
    // count). Overflow is still dropped, never wrapped.
    let slot = atomicAdd(&counters[v], 1u);
    if (slot >= cull.variant_capacity) {
        atomicAdd(&counters[STAT_BASE + 21u], c);
        return;
    }
    let out_i = v * cull.variant_capacity + slot;
    // SPLIT-DRAW (mod.rs draw_gpu_driven): with the split the main args cover the unmarked rest of the run only;
    // the marked prefix is drawn (refilled, or drawn with the depth-writing pipeline) from the second half.
    out_args[out_i] = DrawArgs(sec.index_count, c - m, sec.first_index, i32(sec.base_vertex), base + m);
    if (split) {
        // REFILL-SPLIT: the same draw over the marked prefix of the run, in the second half of out_args.
        out_args[cull.variant_count * cull.variant_capacity + out_i] =
            DrawArgs(sec.index_count, m, sec.first_index, i32(sec.base_vertex), base);
    }
    // PERF-005: recorded only for args that SURVIVED every cap above, so these are the counts
    // the GPU will really execute, not the counts the cull wanted to execute. Triangles =
    // index_count/3 per instance x the collapsed instance count. u32 holds ~4.3e9 — a frame
    // measured at tens of millions of triangles has three orders of magnitude of headroom.
    let tris = (sec.index_count / 3u) * c;
    atomicAdd(&counters[STAT_BASE + 1u], c);
    atomicAdd(&counters[STAT_BASE + 2u], tris);
    atomicAdd(&counters[STAT_BASE + 3u], 1u);
    atomicAdd(&counters[STAT_BASE + 4u + min(v, 1u)], 1u);
    atomicAdd(&counters[STAT_BASE + 6u + min(v, 1u)], tris);
}

// SCATTER half (main / prepass / shadow views). No Hi-Z.
@compute @workgroup_size(64)
fn scatter(@builtin(workgroup_id) wid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>,
           @builtin(local_invocation_index) li: u32) {
    let idx = cull_index(wid.x, nwg.x, li);
    var coop_idx = COOP_NONE;
    var coop_level = 0u;
    var coop_cells = CELLS_BAND;
    var coop_code = 0u;
    var span = vec4<u32>(0u);
    if (idx < cull.instance_count && !cell_skips(idx)) {
        let res = classify(idx);
        if (!res.culled) {
            span = walk_span(idx, res.level);
            scatter_sections(idx, res.level, span, res.cells, res.code);
            if (res.extra != NO_EXTRA) { scatter_sections_extra(idx, res.extra, res.cells_extra, res.code_extra); }
            if (coop_owns(span.y)) {
                coop_idx = idx;
                coop_level = res.level;
                coop_cells = res.cells;
                coop_code = res.code;
            }
        }
    }
    wg_coop_inst[li] = coop_idx;
    wg_coop_level[li] = coop_level;
    wg_coop_cells[li] = coop_cells;
    wg_coop_code[li] = coop_code;
    wg_coop_span[li] = span;
    workgroupBarrier();
    coop_scatter(li);
}

// SCATTER half (color pass, Hi-Z occlusion). Must apply the SAME tests as count_occlude.
@compute @workgroup_size(64)
fn scatter_occlude(@builtin(workgroup_id) wid: vec3<u32>, @builtin(num_workgroups) nwg: vec3<u32>,
                   @builtin(local_invocation_index) li: u32) {
    refill_marking = (cull.occlusion & OCCL_REFILL_MARK) != 0u;
    let idx = cull_index(wid.x, nwg.x, li);
    var coop_idx = COOP_NONE;
    var coop_level = 0u;
    var coop_cells = CELLS_BAND;
    var coop_code = 0u;
    var span = vec4<u32>(0u);
    if (idx < cull.instance_count && !cell_skips(idx)) {
        let res = classify(idx);
        let hidden = !res.culled && cull.occlusion != 0u && occluded(res.center, occlusion_radius(idx, res));
        if (REFILL_COMPILED && hidden && refill_marking) {
            refill_mark(idx);
        }
        if (!res.culled && !hidden) {
            span = walk_span(idx, res.level);
            scatter_sections(idx, res.level, span, res.cells, res.code);
            if (res.extra != NO_EXTRA) { scatter_sections_extra(idx, res.extra, res.cells_extra, res.code_extra); }
            if (coop_owns(span.y)) {
                coop_idx = idx;
                coop_level = res.level;
                coop_cells = res.cells;
                coop_code = res.code;
            }
        }
    }
    wg_coop_inst[li] = coop_idx;
    wg_coop_level[li] = coop_level;
    wg_coop_cells[li] = coop_cells;
    wg_coop_code[li] = coop_code;
    wg_coop_span[li] = span;
    workgroupBarrier();
    coop_scatter(li);
}

// --- FOREST-VOX: the main view's voxel-forest instances (forest_vox.rs) ---------------------
// Its own pipeline with an automatic layout, so none of the bindings below enters any other
// cull layout (the 8-storage-buffer budget there is full).
var<private> vox_selecting: bool = false;
// Nearest (near-clamped) distance at which the volume replaces the mesh, metres.
const VOX_MIN_DIST: f32 = 250.0;
// Width of the dithered hand-over band, metres: at least VOX_BAND, and VOX_BAND_FRAC of its start
// distance (a far start needs a band wider than one 50 m forest block to stay gradual). Mirrors
// vox_band in vox.wgsl and gpu_driven.wgsl.
const VOX_BAND: f32 = 20.0;
const VOX_BAND_FRAC: f32 = 0.15;

// (start, width) of the hand-over band for `model`: it starts where its first voxel-replaced level
// is first selected (resolution r_far at k = lod_inv_width * lod_scale per metre) or at
// VOX_MIN_DIST, whichever is further. `level` is any flagged level; r_far is the lowest one's.
fn vox_band(model: Model, level: u32) -> vec2<f32> {
    var far = level;
    loop {
        if (far == 0u || (lods[model.lod_base + far - 1u].is_decal & 4u) == 0u) { break; }
        far--;
    }
    let k = cull.lod_inv_width * cull.lod_scale;
    let r_far = lods[model.lod_base + far].resolution;
    let start = max(VOX_MIN_DIST, select(1e30, r_far / k, k > 0.0));
    return vec2<f32>(start, max(VOX_BAND, VOX_BAND_FRAC * start));
}
struct VoxModel {
    slot: u32,
    flags: u32,
    _p0: u32,
    _p1: u32,
    bmin: vec4<f32>,
    bmax: vec4<f32>,
};
@group(0) @binding(10) var<storage, read> vox_models: array<VoxModel>;
@group(0) @binding(11) var<storage, read_write> vox_out: array<u32>;
// DrawIndirectArgs: [vertex_count = 36, instance_count, first_vertex, first_instance]
@group(0) @binding(12) var<storage, read_write> vox_args: array<atomic<u32>>;
// VOX-SORT (forest_vox/mod.rs, WGR_FOREST_VOX_SORT=0 off): with the switch word vox_bucket[2 * VOX_SORT_BUCKETS]
// set, vox_out above is the UNSORTED list and each entry also files its distance bucket here; vox_sort.wgsl then
// writes the list front to back into the draw's list, so the march of a block behind a nearer block's canopy is
// rejected by the early depth test instead of run and overwritten. Same pixels: the volume writes depth and does
// not blend, so the nearest hit wins in any draw order (the order was already the atomics' arbitrary one).
const VOX_SORT_BUCKETS: u32 = 1024u;
@group(0) @binding(15) var<storage, read_write> vox_key: array<u32>;
@group(0) @binding(16) var<storage, read_write> vox_bucket: array<atomic<u32>>;

@compute @workgroup_size(64)
fn vox_select(@builtin(global_invocation_id) gid: vec3<u32>) {
    let idx = gid.x;
    if (idx >= cull.instance_count) {
        return;
    }
    vox_selecting = true;
    let res = classify(idx);
    if (res.culled) {
        return;
    }
    let m = instances[idx].model;
    if (res.level == IMPOSTOR_LEVEL) {
        return;
    }
    // Any part of the sphere past the band's start: its pixels beyond VOX_MIN_DIST may be voxels.
    if ((lods[models[m].lod_base + res.level].is_decal & 4u) == 0u ||
        sqrt(res.dist2) + res.radius < vox_band(models[m], res.level).x) {
        return;
    }
    if (m >= arrayLength(&vox_models) || vox_models[m].slot == 0xFFFFFFFFu) {
        return;
    }
    let slot = atomicAdd(&vox_args[1], 1u);
    if (slot < arrayLength(&vox_out)) {
        vox_out[slot] = idx;
        if (atomicLoad(&vox_bucket[2u * VOX_SORT_BUCKETS]) != 0u) {
            // log-spaced: ~5 m buckets at the 250 m hand-over, ~40 m at 2 km, the last one past ~20 km
            let key = min(u32(64.0 * log2(1.0 + 0.25 * sqrt(res.dist2))), VOX_SORT_BUCKETS - 1u);
            vox_key[slot] = key;
            atomicAdd(&vox_bucket[key], 1u);
        }
    }
}
