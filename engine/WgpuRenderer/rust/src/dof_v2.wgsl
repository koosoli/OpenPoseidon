// DOF-GAMEPLAY — depth of field for PLAYING, not for stills.
//
// The Picture Mode gather (dof.wgsl) walks up to 128 full-resolution samples for every pixel on
// screen whether it is blurred or not. That is right for a paused screenshot and wrong for a
// frame budget, and it has the halo the gather cannot avoid: a blurred background bleeds onto a
// sharp subject. This chain is the usual production shape instead:
//
//   cs_focus      one thread: median of 9 depth taps around the aim point -> focus, smoothed in
//                 DIOPTRES (1/m) on the GPU, so the focus pull needs no CPU readback and no frame
//                 of latency. Taps nearer than `min_focus` are ignored -- that is the weapon, the
//                 sight post, the cockpit frame -- so the eye can never lock onto the gun.
//   fs_prefilter  half resolution: colour (firefly-weighted 2x2) + signed CoC (near wins).
//   cs_tiles      16x16 half-res tiles, max near / max far CoC over a 3x3 tile neighbourhood:
//                 the search radius a pixel needs, and the early-out for the (usual) case that
//                 nothing near it is blurred at all.
//   fs_gather     half resolution, two layers: FAR (scatter-as-gather limited to the pixel's own
//                 CoC, so a background never smears over a nearer, sharper subject) and NEAR
//                 (coverage-weighted, so a blurred foreground spreads over the sharp scene behind
//                 it the way a real out-of-focus edge does).
//   fs_composite  full resolution: sharp source, far layer by the pixel's own CoC, near layer
//                 over it by coverage.
//
// The CoC is a thin-lens shape in dioptres: coc = k * |1/d - 1/focus| (minus a sharp band),
// saturating at a ceiling. That is what makes it safe for a combat game: with the focus at
// 100 m, everything from ~20 m to the horizon has a CoC of a fraction of a pixel, so distant
// units and terrain stay sharp BY CONSTRUCTION, while the rifle and the grass at your feet
// soften. Far blur only appears when the focus is genuinely near (you look at a wall), and its
// ceiling is a parameter the gameplay presets keep at 0-2 px.
//
// Reversed-Z, infinite far: view distance = near / depth; cleared depth (sky) = very far.

struct Params {
    // x = fixed focus distance (m, when not autofocus), y = camera near plane (m),
    // z = source width, w = debug view (1 = CoC, 2 = distance)
    a: vec4<f32>,
    // CoC shape in TARGET pixels: x = near k (px*m), y = far k, z = near ceiling, w = far ceiling
    coc: vec4<f32>,
    // x = sharp band (dioptres), y = autofocus (0/1), z = min focus (m), w = gather samples
    b: vec4<f32>,
    // x,y = autofocus point (uv), z = pull-in blend this frame, w = pull-out blend this frame
    f: vec4<f32>,
    // x = snap (1 = jump to the target), y = source height, zw = unused
    g: vec4<f32>,
}

struct FocusState {
    // current focus in dioptres, last target, 1 once initialised, last valid tap count
    dioptre: f32,
    target_d: f32,
    valid: f32,
    taps: f32,
}

@group(0) @binding(0) var<uniform> P: Params;
@group(0) @binding(1) var depth_tex: texture_depth_2d;
@group(0) @binding(2) var<storage, read_write> focus_rw: FocusState;
@group(0) @binding(3) var<storage, read> focus_ro: FocusState;
@group(0) @binding(4) var scene_tex: texture_2d<f32>;
@group(0) @binding(5) var lin_samp: sampler;
@group(0) @binding(6) var half_tex: texture_2d<f32>;
@group(0) @binding(7) var tiles_out: texture_storage_2d<rgba16float, write>;
@group(0) @binding(8) var tiles_tex: texture_2d<f32>;
@group(0) @binding(9) var far_tex: texture_2d<f32>;
@group(0) @binding(10) var near_tex: texture_2d<f32>;

const TILE: i32 = 16; // half-res pixels per tile side (32 target pixels)
const GOLDEN_ANGLE: f32 = 2.39996323;

fn view_distance(d: f32) -> f32 {
    if (d <= 1e-7) {
        return 1.0e5;
    }
    return P.a.y / d;
}

fn depth_at_uv(uv: vec2<f32>) -> f32 {
    let dims = vec2<i32>(textureDimensions(depth_tex));
    let p = clamp(vec2<i32>(uv * vec2<f32>(dims)), vec2<i32>(0), dims - vec2<i32>(1));
    return textureLoad(depth_tex, p, 0);
}

fn focus_dioptres() -> f32 {
    if (P.b.y > 0.5) {
        return focus_ro.dioptre;
    }
    return 1.0 / max(P.a.x, 0.05);
}

// Signed circle of confusion in TARGET pixels: negative in front of the focus, positive behind.
fn coc_of(dist: f32, fd: f32) -> f32 {
    let dd = 1.0 / max(dist, 0.01) - fd;
    let ex = max(abs(dd) - P.b.x, 0.0);
    if (dd > 0.0) {
        return -min(P.coc.x * ex, P.coc.z);
    }
    return min(P.coc.y * ex, P.coc.w);
}

// ---------------------------------------------------------------------------------------------
// Autofocus. One thread; nine taps is nothing.
@compute @workgroup_size(1)
fn cs_focus() {
    var taps: array<f32, 9>;
    let ry = 0.012;
    let rx = ry * P.g.y / max(P.a.z, 1.0);
    let uv0 = P.f.xy;
    var n = 0;
    for (var i = 0; i < 9; i = i + 1) {
        var o = vec2<f32>(0.0, 0.0);
        if (i == 1) { o = vec2<f32>(1.0, 0.0); }
        if (i == 2) { o = vec2<f32>(-1.0, 0.0); }
        if (i == 3) { o = vec2<f32>(0.0, 1.0); }
        if (i == 4) { o = vec2<f32>(0.0, -1.0); }
        if (i == 5) { o = vec2<f32>(0.7, 0.7); }
        if (i == 6) { o = vec2<f32>(-0.7, 0.7); }
        if (i == 7) { o = vec2<f32>(0.7, -0.7); }
        if (i == 8) { o = vec2<f32>(-0.7, -0.7); }
        let uv = clamp(uv0 + o * vec2<f32>(rx, ry), vec2<f32>(0.0), vec2<f32>(1.0));
        let dist = view_distance(depth_at_uv(uv));
        if (dist >= P.b.z) {
            taps[n] = 1.0 / dist;
            n = n + 1;
        }
    }
    var state = focus_rw;
    var target_d = state.target_d;
    if (n > 0) {
        // insertion sort, then the median: one grass blade or a muzzle in front of the target
        // cannot move it, and neither can a single sky tap past a silhouette.
        for (var i = 1; i < n; i = i + 1) {
            let v = taps[i];
            var j = i - 1;
            loop {
                if (j < 0) { break; }
                if (taps[j] <= v) { break; }
                taps[j + 1] = taps[j];
                j = j - 1;
            }
            taps[j + 1] = v;
        }
        target_d = taps[n / 2];
    }
    if (state.valid < 0.5 || P.g.x > 0.5) {
        state.dioptre = target_d;
    } else {
        let diff = target_d - state.dioptre;
        // A dead zone in dioptres: 0.002 D is the difference between 250 m and 500 m. Below it
        // the focus does not move, so a far scan never breathes.
        if (abs(diff) > 0.002) {
            let k = select(P.f.w, P.f.z, diff > 0.0);
            state.dioptre = state.dioptre + diff * k;
        }
    }
    state.target_d = target_d;
    state.valid = 1.0;
    state.taps = f32(n);
    focus_rw = state;
}

// ---------------------------------------------------------------------------------------------
struct VsOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
}

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VsOut {
    var out: VsOut;
    let x = f32((vi << 1u) & 2u);
    let y = f32(vi & 2u);
    out.uv = vec2<f32>(x, y);
    out.clip = vec4<f32>(x * 2.0 - 1.0, 1.0 - y * 2.0, 0.0, 1.0);
    return out;
}

fn luma(c: vec3<f32>) -> f32 {
    return dot(c, vec3<f32>(0.2126, 0.7152, 0.0722));
}

// Half resolution: colour + signed CoC. Near wins inside a 2x2 block (a blurred foreground must
// be able to spread from its outermost texel); otherwise the SMALLEST far CoC, so a block that
// straddles a sharp silhouette behaves as sharp and the background cannot creep onto it.
@fragment
fn fs_prefilter(in: VsOut) -> @location(0) vec4<f32> {
    let sd = vec2<f32>(textureDimensions(scene_tex));
    let t = 0.5 / sd;
    let fd = focus_dioptres();
    var acc = vec3<f32>(0.0);
    var wsum = 0.0;
    var near_c = 0.0;
    var far_c = 1.0e4;
    for (var i = 0; i < 4; i = i + 1) {
        let o = vec2<f32>(select(-t.x, t.x, (i & 1) == 1), select(-t.y, t.y, (i & 2) == 2));
        let uv = in.uv + o;
        let c = textureSampleLevel(scene_tex, lin_samp, uv, 0.0).rgb;
        // Firefly weight: a single sun glint on a wet leaf would otherwise flash a whole
        // half-res texel on and off as the foliage moves -- shimmer, which is the one thing a
        // gameplay blur must not add.
        let w = 1.0 / (1.0 + luma(c));
        acc = acc + c * w;
        wsum = wsum + w;
        let coc = coc_of(view_distance(depth_at_uv(uv)), fd);
        near_c = min(near_c, coc);
        far_c = min(far_c, max(coc, 0.0));
    }
    let coc_out = select(far_c, near_c, near_c < -0.25);
    return vec4<f32>(acc / max(wsum, 1e-5), coc_out);
}

// ---------------------------------------------------------------------------------------------
var<workgroup> red_near: array<f32, 256>;
var<workgroup> red_far: array<f32, 256>;

// One workgroup per tile: the max near and far CoC over the 3x3 tiles around it (48x48 half-res
// texels), so the gather's search radius already includes a neighbour's blur reaching in.
@compute @workgroup_size(16, 16, 1)
fn cs_tiles(@builtin(workgroup_id) wg: vec3<u32>, @builtin(local_invocation_index) li: u32,
            @builtin(local_invocation_id) lid: vec3<u32>) {
    let hd = vec2<i32>(textureDimensions(half_tex));
    let base = vec2<i32>(wg.xy) * TILE - vec2<i32>(TILE, TILE) + vec2<i32>(lid.xy);
    var mn = 0.0;
    var mf = 0.0;
    for (var ty = 0; ty < 3; ty = ty + 1) {
        for (var tx = 0; tx < 3; tx = tx + 1) {
            let p = base + vec2<i32>(tx, ty) * TILE;
            if (all(p >= vec2<i32>(0)) && all(p < hd)) {
                let c = textureLoad(half_tex, p, 0).a;
                mn = max(mn, -c);
                mf = max(mf, c);
            }
        }
    }
    red_near[li] = mn;
    red_far[li] = mf;
    workgroupBarrier();
    var s = 128u;
    loop {
        if (s == 0u) { break; }
        if (li < s) {
            red_near[li] = max(red_near[li], red_near[li + s]);
            red_far[li] = max(red_far[li], red_far[li + s]);
        }
        workgroupBarrier();
        s = s / 2u;
    }
    if (li == 0u) {
        textureStore(tiles_out, vec2<i32>(wg.xy), vec4<f32>(red_near[0], red_far[0], 0.0, 0.0));
    }
}

// ---------------------------------------------------------------------------------------------
struct GatherOut {
    @location(0) far_layer: vec4<f32>,
    @location(1) near_layer: vec4<f32>,
}

// Interleaved gradient noise: rotates each pixel's disc so a small sample count reads as fine
// grain rather than ghost copies. Screen-locked and constant, so it never flickers.
fn ign(p: vec2<f32>) -> f32 {
    return fract(52.9829189 * fract(dot(p, vec2<f32>(0.06711056, 0.00583715))));
}

@fragment
fn fs_gather(in: VsOut) -> GatherOut {
    let hd = vec2<f32>(textureDimensions(half_tex));
    let px = vec2<i32>(in.clip.xy);
    let centre = textureLoad(half_tex, px, 0);
    let tile = textureLoad(tiles_tex, px / TILE, 0);
    var out: GatherOut;
    out.far_layer = vec4<f32>(centre.rgb, 0.0);
    out.near_layer = vec4<f32>(0.0);
    let n_samples = i32(clamp(P.b.w, 4.0, 48.0));
    let inv_n = 1.0 / f32(n_samples);
    let rot = ign(in.clip.xy) * 6.28318530718;

    // FAR: radius = the pixel's own CoC. A neighbour contributes only if ITS disc reaches here
    // and it is itself behind the focus; a sharp or nearer neighbour contributes nothing, which
    // is what keeps a focused silhouette from smearing into the background around it.
    let rc = centre.a * 0.5;
    if (rc > 0.5) {
        var acc = centre.rgb;
        var wsum = 1.0;
        for (var i = 0; i < n_samples; i = i + 1) {
            let fi = f32(i);
            let r = sqrt((fi + 0.5) * inv_n) * rc;
            let a = fi * GOLDEN_ANGLE + rot;
            let off = vec2<f32>(cos(a), sin(a)) * r;
            let s = textureSampleLevel(half_tex, lin_samp, in.uv + off / hd, 0.0);
            let sc = s.a * 0.5;
            let w = select(0.0, smoothstep(r - 0.5, r + 0.5, sc), sc > 0.0);
            acc = acc + s.rgb * w;
            wsum = wsum + w;
        }
        out.far_layer = vec4<f32>(acc / wsum, 1.0);
    }

    // NEAR: radius = the largest near CoC within reach (tile dilation). Each neighbour whose
    // disc reaches here adds coverage, normalised by its disc's area against the search area,
    // so a uniformly blurred foreground reaches alpha 1 whatever the tile radius was.
    let rn = tile.x * 0.5;
    if (rn > 0.5) {
        var acc = vec3<f32>(0.0);
        var wsum = 0.0;
        var cover = 0.0;
        for (var i = 0; i < n_samples; i = i + 1) {
            let fi = f32(i);
            let r = sqrt((fi + 0.5) * inv_n) * rn;
            let a = fi * GOLDEN_ANGLE + rot;
            let off = vec2<f32>(cos(a), sin(a)) * r;
            let s = textureSampleLevel(half_tex, lin_samp, in.uv + off / hd, 0.0);
            let sn = max(-s.a, 0.0) * 0.5;
            if (sn > 0.5) {
                let reach = smoothstep(r - 0.5, r + 0.5, sn);
                let k = reach * min((rn * rn) / (sn * sn), 16.0);
                acc = acc + s.rgb * k;
                wsum = wsum + k;
                // Coverage ramps in with the sample's own blur: a texel defocused by barely one
                // pixel must not replace the sharp image with the half-resolution one (that was a
                // hard seam across the ground at the first capture, where the near CoC crosses
                // the threshold).
                cover = cover + k * smoothstep(0.5, 2.0, sn);
            }
        }
        if (wsum > 0.0) {
            // x1.25: the outermost ring of a uniform foreground reaches only partly (its disc ends
            // at about the search radius), which would leave the interior at ~0.85 coverage and
            // let the sharp scene show through the blur.
            out.near_layer = vec4<f32>(acc / wsum, clamp(cover * inv_n * 1.25, 0.0, 1.0));
        }
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
@fragment
fn fs_composite(in: VsOut) -> @location(0) vec4<f32> {
    let sd = vec2<i32>(textureDimensions(scene_tex));
    let px = clamp(vec2<i32>(in.clip.xy), vec2<i32>(0), sd - vec2<i32>(1));
    let sharp = textureLoad(scene_tex, px, 0);
    let fd = focus_dioptres();
    let dist = view_distance(depth_at_uv(in.uv));
    let coc = coc_of(dist, fd);

    if (P.a.w > 1.5) {
        let z = clamp(dist / 200.0, 0.0, 1.0);
        return vec4<f32>(z, z, z, 1.0);
    }
    if (P.a.w > 0.5) {
        // red = in front of the focus, green = behind, scaled to 8 px; blue = the autofocus point.
        let n = clamp(-coc / 8.0, 0.0, 1.0);
        let f = clamp(coc / 8.0, 0.0, 1.0);
        let fp = vec2<f32>(sd) * P.f.xy;
        let mark = select(0.0, 1.0, P.b.y > 0.5 && length(vec2<f32>(px) - fp) < 4.0);
        return vec4<f32>(n, f, mark, 1.0);
    }

    let tile = textureLoad(tiles_tex, px / (TILE * 2), 0);
    if (tile.x <= 1.0 && coc <= 0.5) {
        return sharp;
    }
    var rgb = sharp.rgb;
    if (coc > 0.5) {
        let far = textureSampleLevel(far_tex, lin_samp, in.uv, 0.0);
        rgb = mix(rgb, far.rgb, smoothstep(0.5, 2.0, coc) * far.a);
    }
    if (tile.x > 1.0) {
        let near = textureSampleLevel(near_tex, lin_samp, in.uv, 0.0);
        rgb = mix(rgb, near.rgb, near.a);
    }
    return vec4<f32>(rgb, sharp.a);
}
