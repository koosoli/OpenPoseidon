#define_import_path ssr_march

// REFLECT-001 screen-space reflection march (phase E, R.4-R.5d), shared by the object shader's
// per-fragment path (window panes, which the depth prepass does not hold) and, since R.6, the
// once-per-pixel trace pass (gfx3d/reflect_ssr_trace.wgsl) that serves every opaque surface.
//
// R.6 (owner, 2026-11-02, measured at 2560x1080 / MSAA 8x / render scale 125 %): marching inside
// the colour pass cost 14.5-18 ms in the 21-Peugeot scene -- every drawn paint fragment marched,
// and dense car meshes under 8x MSAA shade several fragments per pixel. The march itself is
// unchanged; it takes its inputs as parameters now, so the same code runs in either place.
//
// `origin` and `dir` may be in any space `vp` projects from (camera-relative world in the object
// shader, view space in the trace pass); `reproj` takes a point of that space to the PREVIOUS
// frame's clip space. `depth` is GTAO's linear view-Z chain (a nearest-surface pyramid).

// R.6f: the budget the march's finest step is sized for (Very high's, reflect_ssr.rs
// ssr_level_params). Every level steps this finely; smaller budgets reach less far.
const SSR_STRIDE_STEPS: f32 = 256.0;

struct SsrMarchIn {
    // origin/dir space -> this frame's clip space (w = linear view depth).
    vp: mat4x4<f32>,
    // origin/dir space -> the previous frame's clip space (where its lit image is).
    reproj: mat4x4<f32>,
    // y/z = full-resolution width/height (px), w = reach (m).
    misc: vec4<f32>,
    // z = finest pyramid level the hits resolve at, w = iteration budget.
    tune: vec4<f32>,
    // The projection's y scale (lobe width in pixels at the hit).
    proj_yy: f32,
};

// Returns the hit in the PREVIOUS frame's image: .xy = its uv there, .z = how many pixels one
// unit of GGX alpha spreads over at the hit (E.3: what a lobe of that roughness blurs), .w =
// confidence (0 = no hit: keep the phase-D environment).
fn ssr_march(depth: texture_2d<f32>, prm: SsrMarchIn, origin: vec3<f32>, dir: vec3<f32>) -> vec4<f32> {
    let dims = vec2<i32>(textureDimensions(depth, 0));
    if (dims.x < 2 || dims.y < 2) {
        return vec4<f32>(0.0);
    }
    let vp = prm.vp;
    // R.4 (owner, 2026-10-31: people still reflect frayed and hatched, the ground unclean): the
    // march walks the ray across the SCREEN, a few pixels a step, instead of along it in world
    // metres. R.3's growing world steps still stepped ~0.3 m at 3 m and more beyond, so a leg,
    // an arm or a pole fell between two taps for some pixels and not their neighbours, and the
    // per-pixel jitter turned the gaps into hatching. In screen space nothing wider than the
    // stride (2 px for a short ray, at most ~1/128 of a long one) can be stepped over, and the
    // depth is interpolated perspective-correctly (1/w and t/w are linear on the screen), so
    // each step knows the whole depth range it crossed. (McGuire & Mara 2014, "Efficient GPU
    // Screen-Space Ray Tracing".)
    let dims_f = vec2<f32>(dims);
    let h0 = vp * vec4<f32>(origin, 1.0);
    let hd = vp * vec4<f32>(dir, 0.0);
    if (h0.w <= 0.1) {
        return vec4<f32>(0.0);
    }
    // End of the ray: the reach, or just in front of the near plane for a ray coming back
    // towards the camera.
    var t_end = prm.misc.w;
    if (hd.w < 0.0) {
        t_end = min(t_end, (0.1 - h0.w) / hd.w);
    }
    if (t_end <= 0.05) {
        return vec4<f32>(0.0);
    }
    let h1 = h0 + hd * t_end;
    let k0 = 1.0 / h0.w;
    var k1 = 1.0 / h1.w;
    let s0 = (h0.xy * k0 * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5)) * dims_f;
    var s1 = (h1.xy * k1 * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5)) * dims_f;
    // Clip the screen segment to the image: f is how far along it the ray leaves the screen.
    let ds = s1 - s0;
    var f = 1.0;
    if (ds.x > 1e-4) { f = min(f, (dims_f.x - 0.5 - s0.x) / ds.x); }
    if (ds.x < -1e-4) { f = min(f, (0.5 - s0.x) / ds.x); }
    if (ds.y > 1e-4) { f = min(f, (dims_f.y - 0.5 - s0.y) / ds.y); }
    if (ds.y < -1e-4) { f = min(f, (0.5 - s0.y) / ds.y); }
    f = clamp(f, 0.0, 1.0);
    // q = t / w and k = 1 / w are linear in screen space; t = q / k.
    let q1 = t_end * k1;
    k1 = mix(k0, k1, f);
    let q1c = q1 * f;
    s1 = s0 + ds * f;
    let len = length(s1 - s0);
    if (len < 1.0) {
        return vec4<f32>(0.0);
    }
    // R.5 (owner, 2026-10-31: quality levels, and "very high" must still run well): the screen
    // walk is hierarchical. GTAO's chain is a NEAREST-surface (min view-Z) pyramid, so a ray
    // segment that stays in front of a whole tile's nearest surface cannot hit anything in it and
    // is skipped a tile at a time, climbing a level per skip (up to 64-pixel tiles); where it may
    // hit, it descends back to the finest level, which is exact to a pixel. Same hits as walking
    // every pixel, at a few dozen depth reads for a ray that crosses open sky or ground. No
    // jitter is needed any more (every pixel is visited), so no grain either.
    //   prm.tune.z = finest level (0 = full resolution; 1 = half -- no level uses it any more)
    //   prm.tune.w = iteration budget (quality level)
    let base = i32(prm.tune.z + 0.5);
    let budget = i32(prm.tune.w + 0.5);
    let top = min(6, i32(textureNumLevels(depth)) - 1);
    if (base > top || budget <= 0) {
        return vec4<f32>(0.0);
    }
    let bsize = f32(1 << u32(base));
    let bdims = vec2<i32>(textureDimensions(depth, base));
    let inv_len = 1.0 / len;
    // R.5c (test 2026-10-31, 7ca56f2): a ray running just above the ground never sees a tile
    // whose NEAREST surface lies beyond it -- the near edge of every tile is closer ground -- so
    // the walk alternated one level up, one down, a pixel per two steps, and grazing ground
    // reflections ran out of budget halfway across a door. At the finest level the walk therefore
    // never moves less than 2/budget of the ray (the whole ray fits the budget even then), and
    // every finest-level test covers the stretch since the last point known to be in front, so a
    // surface inside a long step is still found and bisected.
    // R.5d (debug view 7, 79dcb81): the ground came back, but at 2/budget the step was ~10 px on
    // a long ray and a person's edge broke into stripes where neighbouring rays stepped over it.
    // The step is 1.25/budget now (~5 px at Very high), and a climb that just failed is not
    // retried for the next four cells -- that retry cost every other step near a surface -- so
    // the larger budgets still reach the end of a grazing ray.
    // R.6f (tests 2026-11-03): the floor was 1.25/budget, so Medium (96) stepped 2.7 times as
    // coarsely as Very high and kept R.5d's stripes at a person's edge. The step is Very high's
    // at every level now; a smaller budget only reaches less far along a grazing ray, and a hit
    // found late in the budget fades (below), so the end of that reach is soft, not a line.
    let stride_u = max(bsize * inv_len, 1.25 / SSR_STRIDE_STEPS);
    var climb_wait = 0;
    // Screen distance per unit u along the CLIPPED segment (ds is the unclipped one): cell exits
    // computed with ds came out early wherever the ray leaves the screen, i.e. on most long rays.
    let dsu = s1 - s0;
    var level = base;
    // Start just past the reflecting pixel itself.
    var u = 1.5 * bsize * inv_len;
    var u_front = u;
    var found = false;
    var u_hit = 0.0;
    var i_hit = 0.0;
    for (var i = 0; i < 320; i = i + 1) {
        if (i >= budget || u >= 1.0) {
            break;
        }
        let p = mix(s0, s1, u);
        let size = f32(1 << u32(level));
        let cell = floor(p / size);
        let lo_b = cell * size;
        let hi_b = lo_b + vec2<f32>(size);
        // Where the ray leaves this cell (in u).
        var dt = 1e9;
        if (dsu.x > 1e-4) { dt = min(dt, (hi_b.x - p.x) / dsu.x); }
        if (dsu.x < -1e-4) { dt = min(dt, (lo_b.x - p.x) / dsu.x); }
        if (dsu.y > 1e-4) { dt = min(dt, (hi_b.y - p.y) / dsu.y); }
        if (dsu.y < -1e-4) { dt = min(dt, (lo_b.y - p.y) / dsu.y); }
        let u_exit = min(u + max(dt, 0.0) + 0.01 * inv_len, 1.0);
        let ldims = vec2<i32>(textureDimensions(depth, level));
        let tile_w = textureLoad(depth, clamp(vec2<i32>(cell), vec2<i32>(0), ldims - vec2<i32>(1)), level).r;
        // 1/w is linear along the segment, so w is monotonic: its ends bound it.
        let wb = 1.0 / mix(k0, k1, u_exit);
        if (level > base) {
            if (max(1.0 / mix(k0, k1, u), wb) < tile_w) {
                // In front of the nearest surface in the whole tile: nothing here to hit.
                u = u_exit;
                u_front = u;
                level = min(level + 1, top);
            } else {
                level = level - 1;
                if (level == base) {
                    climb_wait = 4;
                }
            }
            continue;
        }
        // Finest level: the stretch since the last point known to be in front.
        let wf = 1.0 / mix(k0, k1, u_front);
        if (max(wf, wb) < tile_w) {
            u_front = u_exit;
            u = max(u_exit, u + stride_u);
            if (climb_wait > 0) {
                climb_wait = climb_wait - 1;
            } else {
                level = min(level + 1, top);
            }
            continue;
        }
        // The ray reaches behind this cell's surface. Unless it was already far behind it (it is
        // passing BEHIND a thin object: a leg, a pole, a wheel), bisect to the crossing and
        // judge it.
        if (min(wf, wb) < tile_w + 0.25 + 0.02 * tile_w) {
            var lo = u_front;
            var hb = u_exit;
            for (var b = 0; b < 7; b = b + 1) {
                let mid = 0.5 * (lo + hb);
                let tm = clamp(vec2<i32>(mix(s0, s1, mid) / bsize), vec2<i32>(0), bdims - vec2<i32>(1));
                if (1.0 / mix(k0, k1, mid) > textureLoad(depth, tm, base).r) {
                    hb = mid;
                } else {
                    lo = mid;
                }
            }
            let th = clamp(vec2<i32>(mix(s0, s1, hb) / bsize), vec2<i32>(0), bdims - vec2<i32>(1));
            let w_hit = 1.0 / mix(k0, k1, hb);
            let behind = w_hit - textureLoad(depth, th, base).r;
            let t_hit = mix(0.0, q1c, hb) / mix(k0, k1, hb);
            // R.4b (debug view 7, 2026-10-31): a person reflected with a pale second outline
            // beside them. Rays that passed just BEHIND the figure's edge bisected onto its
            // silhouette and were taken as hits within the 25 cm the march allows. A real hit
            // lands on the surface to within one pixel of the ray, so the judgement after the
            // bisection allows what the ray's own depth changes over ~two pixels (plus a little
            // for depth precision), not a fixed thickness: a ray that went behind the figure
            // is not a hit and the march carries on to what it really meets.
            let w_next = 1.0 / mix(k0, k1, min(hb + 2.0 * bsize * inv_len, 1.0));
            let tol = 0.03 + 0.002 * w_hit + abs(w_next - w_hit);
            // Hits closer than ~12 cm are the surface itself at grazing angles (depth
            // quantisation).
            if (t_hit >= 0.12 && behind <= tol) {
                found = true;
                u_hit = hb;
                i_hit = f32(i);
                break;
            }
        }
        // Not a hit: move on, and the next test starts from here.
        u = max(u_exit, u + stride_u);
        u_front = u;
    }
    let hit_w = 1.0 / mix(k0, k1, u_hit);
    let hi = mix(0.0, q1c, u_hit) * hit_w;
    if (!found) {
        return vec4<f32>(0.0);
    }
    let prev = prm.reproj * vec4<f32>(origin + dir * hi, 1.0);
    if (prev.w <= 0.05) {
        return vec4<f32>(0.0);
    }
    let puv = prev.xy / prev.w * vec2<f32>(0.5, -0.5) + vec2<f32>(0.5);
    let edge = min(min(puv.x, puv.y), min(1.0 - puv.x, 1.0 - puv.y));
    if (edge <= 0.0) {
        return vec4<f32>(0.0);
    }
    // Fade at the screen edge and towards the march's reach, so the hand-over to the
    // environment never shows as a line.
    // R.6f: and towards the end of the budget, so where the budget runs out on a grazing ray the
    // reflection thins out over a few dozen steps instead of stopping at a line (neighbouring
    // rays need about as many steps, so the fade is smooth across the surface).
    let b_end = f32(budget);
    let w = smoothstep(0.0, 0.08, edge) * (1.0 - smoothstep(0.6 * prm.misc.w, prm.misc.w, hi))
        * (1.0 - smoothstep(0.7 * b_end, b_end, i_hit));
    // A lobe of alpha a spreads ~ hi * a metres at the hit; at the hit's distance from the
    // camera that is hi * a * proj_yy * height/2 / hit_w pixels.
    let px_per_alpha = hi * prm.proj_yy * 0.5 * prm.misc.z / max(hit_w, 0.1);
    return vec4<f32>(puv, px_per_alpha, w);
}
