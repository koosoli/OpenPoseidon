#define_import_path asphalt

// ROAD-ASPHALT2 (WGR_ROAD_ASPHALT2, default on; 2026-11-21, owner: "the tarmac texture is bad, take a better
// asphalt and redo it procedurally"). The surface itself is a tileable aggregate rebuilt from a CC0 scan
// (scripts/default-content/make_asphalt2.py: Poly Haven Asphalt 02, crack-free patches scattered over the
// tile, no mirror); everything that would show as a REPEAT is laid here instead, in world metres, so no
// tile carries a mark of its own:
//   * large- and mid-scale tone (older, oxidised, paler asphalt against darker, newer stretches) and a
//     roughness drift with it, ~23 m and ~6.5 m;
//   * repairs: rectangular patches of fresher (darker, smoother) or older asphalt in the road's own frame,
//     with a dark bitumen seal round them;
//   * a crack network (warped Voronoi edges, ~2.8 m cells) in some stretches only, plus a longitudinal
//     crack near each edge; filtered to its coverage once a crack is thinner than a pixel;
//   * on roads (where the across-road coordinate is known): four polished wheel paths with a shallow rut
//     and the darker oil strip down each lane, and soil worked onto the verges.
// Shared by the terrain (runway tiles, kind 12: terrain.wgsl ground_pbr) and the object shader's road
// sections (shader3d.wgsl, MATFLAG_ROAD_ASPHALT). Pure arithmetic, no texture taps.
//
// ROAD-WEAR (WGR_ROAD_WEAR, shader def ROAD_WEAR, default on since 2026-11-24; =0 off): the wear of a used country road after
// kazehana's akari road.glsl (https://github.com/SamG-Coder/kazehana, MIT, (c) 2026 SamG-Coder; see
// THIRD_PARTY_NOTICES.md) -- resurfaced stretches of different age, deeper old ruts, damp patches in them, the
// long utility-cut patch, bites out of the edge with grit, worn edge paint, manhole covers -- plus a normal for
// the crack grooves and procedural potholes (road_pothole_*: height, normal, parallax march). road.glsl lays its
// cracks, patches and potholes from scanned Megascans decals; none of those are used or shipped here.
//
// ROAD-WEAR v2 (2026-11-24, owner: "the repair patches are too repetitive; make the road richer, subtle, nothing
// periodic"): repairs rare and irregular (skewed saw-cut quads or cold-mix blobs, only on poor stretches), and the
// in-frame hashes keyed to the road PIECE (road_piece_id) instead of the 32 m block, which had every piece in a
// block draw the same patch. A slow condition field (asp_condition) sets the density of everything along the road.
// Distress types after the FHWA LTPP Distress Identification Manual (FHWA-HRT-13-092): fatigue (alligator) cracking
// in the wheel paths, longitudinal (centre joint, wheel path) and transverse cracks, edge cracking, ravelling,
// bleeding, potholes (fewer, smaller), patches; plus tar-sealed crack bands, oil drips, puddle-prone dips (o.rut
// feeds the rain puddles), loose edge gravel, dust and dead leaves along the edges, and paint faded with the
// condition. All procedural, world metres or the piece's frame, no texture.

struct AsphaltWear {
    tint: vec3<f32>,  // linear albedo multiplier
    soil: vec3<f32>,  // the verge soil colour (linear)
    dirt: f32,        // its share, laid over the tinted asphalt
    rough: f32,       // added to the roughness (negative = smoother, polished)
    height: f32,      // relief in metres (wheel ruts and crack grooves, <= 0)
    // ROAD-WEAR (WGR_ROAD_WEAR; 0 / unused with the switch off):
    grad: vec2<f32>,  // world-xz gradient of the crack / seam relief (m per m), for the shading normal
    age: f32,         // the stretch's surface age, 0 new .. 1 old
    rut: f32,         // how much of the wheel-path rut this texel is (0..1): where rain water stands first
    metal: f32,       // a manhole cover (iron) share
};

fn asp_hash(p: vec2<i32>, seed: u32) -> f32 {
    var h = (bitcast<u32>(p.x) * 1597334677u) ^ (bitcast<u32>(p.y) * 3812015801u) ^ (seed * 2654435769u);
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return f32(h & 0xffffffu) / 16777215.0;
}

// value noise, 0..1
fn asp_noise(p: vec2<f32>, seed: u32) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = asp_hash(i, seed);
    let b = asp_hash(i + vec2<i32>(1, 0), seed);
    let c = asp_hash(i + vec2<i32>(0, 1), seed);
    let d = asp_hash(i + vec2<i32>(1, 1), seed);
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}

fn asp_fbm(p: vec2<f32>, seed: u32) -> f32 {
    return asp_noise(p, seed) * 0.5 + asp_noise(p * 2.03 + vec2<f32>(17.1, 3.7), seed + 1u) * 0.3
         + asp_noise(p * 4.11 + vec2<f32>(5.3, 29.1), seed + 2u) * 0.2;
}

fn asp_cell_point(c: vec2<i32>, seed: u32) -> vec2<f32> {
    return vec2<f32>(asp_hash(c, seed), asp_hash(c, seed + 7u)) * 0.8 + vec2<f32>(0.1);
}

// distance (cell units) from p to the nearest Voronoi edge (two 3x3 passes)
fn asp_voronoi_edge(p: vec2<f32>, seed: u32) -> f32 {
    let ip = vec2<i32>(floor(p));
    let fp = fract(p);
    var md = 8.0;
    var mr = vec2<f32>(0.0);
    var mg = vec2<i32>(0);
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let d = dot(r, r);
            if (d < md) { md = d; mr = r; mg = g; }
        }
    }
    var me = 8.0;
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = mg + vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let dr = r - mr;
            if (dot(dr, dr) > 1e-5) {
                me = min(me, dot(0.5 * (mr + r), normalize(dr)));
            }
        }
    }
    return me;
}

// ROAD-WEAR: asp_voronoi_edge plus the direction (cell units) from the point toward its nearest edge:
// x = distance, yz = that unit direction; the distance falls along it, so its gradient is -yz.
fn asp_voronoi_edge_grad(p: vec2<f32>, seed: u32) -> vec3<f32> {
    let ip = vec2<i32>(floor(p));
    let fp = fract(p);
    var md = 8.0;
    var mr = vec2<f32>(0.0);
    var mg = vec2<i32>(0);
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let d = dot(r, r);
            if (d < md) { md = d; mr = r; mg = g; }
        }
    }
    var me = 8.0;
    var mdir = vec2<f32>(1.0, 0.0);
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = mg + vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let dr = r - mr;
            if (dot(dr, dr) > 1e-5) {
                let nd = normalize(dr);
                let e = dot(0.5 * (mr + r), nd);
                if (e < me) { me = e; mdir = nd; }
            }
        }
    }
    return vec3<f32>(me, mdir);
}

// ROAD-WEAR: x = distance (cell units) to the nearest Voronoi edge, y = a 0..1 hash of the cell the point is in
// (the resurfaced stretch's age).
fn asp_cell_edge_id(p: vec2<f32>, seed: u32) -> vec2<f32> {
    let ip = vec2<i32>(floor(p));
    let fp = fract(p);
    var md = 8.0;
    var mr = vec2<f32>(0.0);
    var mg = vec2<i32>(0);
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let d = dot(r, r);
            if (d < md) { md = d; mr = r; mg = g; }
        }
    }
    var me = 8.0;
    for (var j = -1; j <= 1; j++) {
        for (var i = -1; i <= 1; i++) {
            let g = mg + vec2<i32>(i, j);
            let r = vec2<f32>(g) + asp_cell_point(ip + g, seed) - fp;
            let dr = r - mr;
            if (dot(dr, dr) > 1e-5) {
                me = min(me, dot(0.5 * (mr + r), normalize(dr)));
            }
        }
    }
    return vec2<f32>(me, asp_hash(ip + mg, seed + 9u));
}

// ---- ROAD-WEAR potholes: fully procedural (height, normal, parallax); no scanned decal ----
// One pothole at most per cell of the road frame (q, metres: x along, y across): 7 m along by a third of the
// road across, hashed with the 32 m world block as the repairs are, likelier on old stretches. Each is an
// irregular flat-bottomed bowl 2..6 cm deep with steep broken walls and loose gravel on its floor.
struct Pothole {
    centre: vec2<f32>, // road frame (m)
    radius: vec2<f32>, // m, along / across
    depth: f32,        // m
    seed: f32,
    on: f32,           // 0 = none in this cell
};

fn road_pothole_at(q: vec2<f32>, p: vec2<f32>, width: f32, age: f32, pid: vec2<i32>) -> Pothole {
    var h: Pothole;
    h.on = 0.0;
    h.centre = vec2<f32>(0.0);
    h.radius = vec2<f32>(1.0);
    h.depth = 0.0;
    h.seed = 0.0;
    let cs = vec2<f32>(7.0, width / 3.0);
    let blk = pid;
    let c = vec2<i32>(floor(q / cs));
    let ci = c + vec2<i32>(blk.x * 157 + blk.y * 641, blk.y * 271 - blk.x * 409);
    // v2: small and few, and only where the road is in poor condition (was up to a third of the cells)
    if (asp_hash(ci, 131u) > mix(0.0, 0.12, asp_condition(p, age))) { return h; }
    h.radius = vec2<f32>(mix(0.12, 0.38, asp_hash(ci, 132u)), mix(0.1, 0.3, asp_hash(ci, 133u)));
    // inside the cell with room for the parallax offset (<= 0.3 m) on every side
    let room = h.radius + vec2<f32>(0.35);
    let lo = vec2<f32>(c) * cs + room;
    let hi = vec2<f32>(c + vec2<i32>(1)) * cs - room;
    h.centre = mix(lo, hi, vec2<f32>(asp_hash(ci, 134u), asp_hash(ci, 135u)));
    h.depth = mix(0.03, 0.08, asp_hash(ci, 136u)) * mix(0.7, 1.0, age);
    h.seed = asp_hash(ci, 137u) * 64.0;
    h.on = select(0.0, 1.0, hi.x > lo.x && hi.y > lo.y);
    return h;
}

// the pothole's normalised radius at q: 1 on its ragged outline (the radius wanders with the direction: noise of
// the direction, so no seam)
fn road_pothole_r(q: vec2<f32>, h: Pothole) -> f32 {
    let d = (q - h.centre) / h.radius;
    let l = length(d);
    let dir = d / max(l, 1e-4);
    let wob = 1.0 + (asp_noise(dir * 1.9 + vec2<f32>(h.seed, 3.0), 138u) - 0.5) * 0.55
                  + (asp_noise(dir * 5.3 + vec2<f32>(7.0, h.seed), 139u) - 0.5) * 0.2;
    return l / wob;
}

// relief (m, <= 0) of the pothole at q; 0 outside it
fn road_pothole_height(q: vec2<f32>, h: Pothole) -> f32 {
    let r = road_pothole_r(q, h);
    if (r >= 1.0) { return 0.0; }
    let wall = 1.0 - smoothstep(0.62, 1.0, r);
    // the floor: gravel and broken binder, ~1 cm
    let floor_n = asp_noise(q * 28.0, 140u) * 0.6 + asp_noise(q * 61.0, 141u) * 0.4;
    return -h.depth * wall * (0.82 + 0.18 * (1.0 - r * r) - 0.2 * floor_n * smoothstep(0.3, 0.9, wall));
}

// Parallax march into the pothole: q0 the surface point (road frame), v the view vector (surface -> eye) in that
// frame (x along, y across, z up). Returns the hit (xy, road frame) and its depth below the surface (z, m).
fn road_pothole_march(q0: vec2<f32>, v: vec3<f32>, h: Pothole) -> vec3<f32> {
    let g0 = road_pothole_height(q0, h);
    if (g0 >= 0.0) { return vec3<f32>(q0, 0.0); }
    let dir = -v.xy / max(v.z, 0.25);
    let steps = 16.0;
    let dmax = h.depth * 1.25;
    var prev_d = 0.0;
    var prev_g = g0; // d + height: < 0 while the ray is above the floor
    var i = 1.0;
    loop {
        if (i > steps) { break; }
        let d = dmax * i / steps;
        let qq = q0 + dir * d;
        let g = d + road_pothole_height(qq, h);
        if (g >= 0.0) {
            let t = prev_g / min(prev_g - g, -1e-6);
            let dh = mix(prev_d, d, clamp(t, 0.0, 1.0));
            return vec3<f32>(q0 + dir * dh, dh);
        }
        prev_d = d;
        prev_g = g;
        i = i + 1.0;
    }
    return vec3<f32>(q0 + dir * dmax, dmax);
}

// How much of the sun the pothole's own wall hides from the floor point hit (road frame xy, depth z below the
// road): a short march from the floor toward the sun (sun_r: the direction to the sun in the road frame, z up).
fn road_pothole_shadow(hit: vec3<f32>, sun_r: vec3<f32>, h: Pothole) -> f32 {
    if (hit.z <= 0.0005 || sun_r.z <= 0.02) { return 0.0; }
    let rise = max(sun_r.z, 0.08);
    var lit = 1.0;
    for (var i = 1; i <= 8; i++) {
        let s = f32(i) / 8.0 * hit.z / rise; // path length until the ray is back at the road surface
        let q = hit.xy + sun_r.xy * s;
        let ray_h = -hit.z + rise * s;
        let g = road_pothole_height(q, h);
        lit = min(lit, clamp((ray_h - g) / 0.004 + 0.5, 0.0, 1.0));
    }
    return 1.0 - lit;
}

// road-frame gradient of the pothole relief (dh/dalong, dh/dacross)
fn road_pothole_grad(q: vec2<f32>, h: Pothole, fp: f32) -> vec2<f32> {
    let e = max(0.006, fp * 0.5);
    let gx = road_pothole_height(q + vec2<f32>(e, 0.0), h) - road_pothole_height(q - vec2<f32>(e, 0.0), h);
    let gy = road_pothole_height(q + vec2<f32>(0.0, e), h) - road_pothole_height(q - vec2<f32>(0.0, e), h);
    return vec2<f32>(gx, gy) / (2.0 * e);
}

// a thin dark line of width w (m) at distance d (m) from its centre, filtered over the pixel footprint fp (m):
// full where the line is wider than a pixel, its coverage (w / fp) beyond
fn asp_line(d: f32, w: f32, fp: f32) -> f32 {
    let ww = max(w, fp);
    return (1.0 - smoothstep(0.0, ww, abs(d))) * clamp(w / ww, 0.0, 1.0);
}

// ROAD-WEAR v2: a road piece's identity for the hashes of everything laid in its own frame (q). Until v2 that was
// the 32 m world block, and every piece inside one block -- its v restarts at each piece -- drew the SAME repairs,
// potholes and manholes: the column of identical patches down the road the owner saw. Now the piece's origin
// (absolute world xz, carried flat from the vertex shader; snapped to 3 m so the camera-relative float round trip
// cannot flip it), and the 32 m block where a draw has none (0: merged or skinned geometry).
fn road_piece_id(origin: vec2<f32>, p: vec2<f32>) -> vec2<i32> {
    let blk = vec2<i32>(floor(p / 32.0));
    if (dot(origin, origin) < 1.0) { return blk; }
    let o = vec2<i32>(floor(origin / 3.0));
    return vec2<i32>(o.x * 7919 + o.y * 104729, o.y * 15485863 - o.x * 32452843);
}

// ROAD-WEAR v2: the road's condition, 0 sound .. 1 poor, drifting along it over ~50..200 m (and worse on old
// stretches): every distress below is denser where it is high, so the wear comes and goes along the road instead of
// sitting at one density everywhere.
fn asp_condition(p: vec2<f32>, age: f32) -> f32 {
    let c = asp_fbm(p / 75.0 + vec2<f32>(5.0, 11.0), 151u);
    return clamp((c - 0.27) * 2.2 + (age - 0.5) * 0.6, 0.0, 1.0);
}

// lay a colour (linear) over the asphalt and whatever soil is on it already, with share a
fn asp_over(o: AsphaltWear, col: vec3<f32>, a: f32) -> AsphaltWear {
    var r = o;
    let d = a + o.dirt - a * o.dirt;
    r.soil = (col * a + o.soil * o.dirt * (1.0 - a)) / max(d, 1e-4);
    r.dirt = d;
    return r;
}

fn asp_lin_to_srgb(c: vec3<f32>) -> vec3<f32> {
    let lo = c * 12.92;
    let hi = 1.055 * pow(max(c, vec3<f32>(0.0)), vec3<f32>(1.0 / 2.4)) - 0.055;
    return select(hi, lo, c <= vec3<f32>(0.0031308));
}

// p: absolute world xz (m), for every field that is not tied to the road's axis. q: the road's own frame in metres
// (x along, y across) -- on a road from its UV (v x the tile's length, u x its width; NOT world xz rotated by a
// derivative-based direction: at 10 km from the origin a 1e-4 rad wobble of that direction moves the frame by a
// metre from pixel to pixel, and every edge it places speckles), on the runway the world xz itself. A road piece's
// v starts again at each piece, so q only places the repairs' rectangles; WHICH cells carry one is hashed with the
// 32 m world block as well, so the pieces do not repeat one another. across: 0..1 across the road (its texture u), < 0
// where unknown (runway tiles). width: the road's u span (m). fp: the pixel footprint (m). dist: from the camera (m).
fn asphalt_wear(p: vec2<f32>, q: vec2<f32>, across: f32, width: f32, fp: f32, dist: f32, pid: vec2<i32>) -> AsphaltWear {
    var o: AsphaltWear;
    o.tint = vec3<f32>(1.0);
    o.soil = vec3<f32>(0.105, 0.078, 0.048);
    o.dirt = 0.0;
    o.rough = 0.0;
    o.height = 0.0;
    o.grad = vec2<f32>(0.0);
    o.age = 0.5;
    o.rut = 0.0;
    o.metal = 0.0;
    // --- large and mid scale: oxidised pale stretches against darker, newer ones ---
    let m1 = asp_fbm(p / 23.0, 11u);
    let m2 = asp_fbm(p / 6.5 + vec2<f32>(3.1, 7.7), 23u);
    let tone = 1.0 + (m1 - 0.5) * 0.34 + (m2 - 0.5) * 0.16;
    o.tint = vec3<f32>(tone) * mix(vec3<f32>(0.96, 0.985, 1.04), vec3<f32>(1.05, 1.01, 0.95), smoothstep(0.3, 0.7, m1));
    o.rough = (m1 - 0.5) * 0.12 + (m2 - 0.5) * 0.06;
#ifdef ROAD_WEAR
    // --- ROAD-WEAR: stretches resurfaced at different times (after kazehana road.glsl, MIT): world Voronoi
    // cells ~48 m, each of its own age -- new = darker, smoother binder; old = paler, warmer, more open -- with a
    // straight sealed joint where two stretches meet. In world metres, so it runs on across road pieces.
    let rs = asp_cell_edge_id(p / 48.0, 101u);
    o.age = rs.y;
    // ROAD-AGE (2026-11-29): the stretch's shade about the road's mean (0.94), scaled by WGR_ROAD_AGE_CONTRAST
    // (percent, default 30; 100 = the 0.72 .. 1.16 of v1). At full contrast a new stretch beside an old one -- 1.6x
    // in linear light, the old one warm -- met at the cell's straight edge and read as a shadow across the road.
    let age_k = f32(#{ROAD_AGE_CONTRAST}) * 0.01;
    o.tint *= (0.94 + (mix(0.72, 1.16, o.age) - 0.94) * age_k)
        * mix(vec3<f32>(1.0), vec3<f32>(1.04, 1.0, 0.93), o.age * 0.7 * age_k);
    o.rough += mix(-0.07, 0.06, o.age) * age_k;
    let joint = asp_line(rs.x * 48.0, 0.03, fp);
    o.tint *= 1.0 - 0.3 * joint;
    o.rough -= 0.08 * joint;
    // ROAD-WEAR v2: how poor the road is here, and the stretches where the cracks were sealed with a tar band
    let cond = asp_condition(p, o.age);
    let sealed = smoothstep(0.5, 0.68, asp_noise(p / 13.0 + vec2<f32>(2.0, 9.0), 153u));
    var tar = 0.0;
#else
    let cond = asp_condition(p, 0.5);
#endif
    // --- repairs: patches in the road frame, RARE (v2, owner: the old ones, 1 cell in 7, read as a repeating
    // column down the road) and only where the road is poor; each its own shape: a saw-cut quadrilateral, skewed and
    // ragged, or a hand-laid blob of cold mix ---
    let road = across >= 0.0;
    let cs = select(vec2<f32>(7.0, 5.0), vec2<f32>(9.0, 3.0), road);
    var cq = q / cs;
    let row = i32(floor(cq.y));
    cq.x += asp_hash(vec2<i32>(row, 7), 40u) * 5.0;
    let blk = pid;
    let ci = vec2<i32>(floor(cq)) + vec2<i32>(blk.x * 131 + blk.y * 977, blk.y * 389 - blk.x * 211);
    let ph = asp_hash(ci, 41u);
    if (ph > select(0.94, mix(0.995, 0.93, cond), road)) {
        let lo = vec2<f32>(asp_hash(ci, 42u), asp_hash(ci, 43u)) * 0.5 + vec2<f32>(0.04);
        let hi = vec2<f32>(1.0) - vec2<f32>(asp_hash(ci, 44u), asp_hash(ci, 45u)) * 0.5 - vec2<f32>(0.04);
        var lq = (cq - floor(cq)) * cs; // metres inside the cell
        let c0 = lo * cs;
        let c1 = hi * cs;
        let cen = 0.5 * (c0 + c1);
        // skewed: the cut lines are not square to the road
        let sk = (vec2<f32>(asp_hash(ci, 50u), asp_hash(ci, 51u)) - vec2<f32>(0.5)) * 0.3;
        lq += vec2<f32>((lq.y - cen.y) * sk.x, (lq.x - cen.x) * sk.y);
        // a wobbling, ragged edge: the cutter's slow wander plus where the edge broke away
        let sd = vec2<f32>(f32(ci.x), f32(ci.y));
        let wob = (asp_noise(lq * 0.9 + sd, 47u) - 0.5) * 0.16 + (asp_noise(lq * 4.3 + sd, 52u) - 0.5) * 0.05;
        var inside_d = min(min(lq.x - c0.x, c1.x - lq.x), min(lq.y - c0.y, c1.y - lq.y)) + wob; // > 0 inside
        if (asp_hash(ci, 53u) > 0.55) {
            // cold mix thrown into a hole and rolled: a blob, its radius wandering with the direction
            let rad = (c1 - c0) * 0.5 * vec2<f32>(0.8, 0.9);
            let dd = (lq - cen) / rad;
            let l = length(dd);
            let dir = dd / max(l, 1e-4);
            let rw = 1.0 + (asp_noise(dir * 1.7 + sd, 54u) - 0.5) * 0.6 + (asp_noise(dir * 4.9 + sd, 55u) - 0.5) * 0.2;
            inside_d = (1.0 - l / rw) * min(rad.x, rad.y);
        }
        if (inside_d > -0.08) {
            let fresh = asp_hash(ci, 46u) > 0.45;
            let k = smoothstep(-0.015, 0.015, inside_d);
            // fresh: darker, smoother binder; old: paler, more open; each patch its own shade
            let shade = mix(0.92, 1.05, asp_hash(ci, 48u));
            o.tint *= mix(1.0, select(1.06, 0.8, fresh) * shade, k);
            o.rough += select(0.04, -0.1, fresh) * k;
            // the bitumen seal round the edge, broken in places
            let seal = asp_line(inside_d, 0.03, fp) * smoothstep(0.25, 0.55, asp_noise(lq * 1.7, 49u));
            o.tint *= 1.0 - 0.35 * seal;
            o.rough -= 0.12 * seal;
        }
    }
    // --- the crack network, in cracked stretches only ---
#ifdef ROAD_WEAR
    // old stretches crack, new ones hardly
    let crack_zone = smoothstep(0.52, 0.68, asp_fbm(p / 17.0 + vec2<f32>(9.2, 1.3), 57u) + (o.age - 0.5) * 0.5
        + (cond - 0.45) * 0.35);
#else
    let crack_zone = smoothstep(0.52, 0.68, asp_fbm(p / 17.0 + vec2<f32>(9.2, 1.3), 57u));
#endif
    var crack = 0.0;
    if (crack_zone > 0.0 && dist < 120.0) {
        let warp = vec2<f32>(asp_noise(p * 1.3, 61u), asp_noise(p * 1.3 + vec2<f32>(4.7, 2.2), 62u)) - vec2<f32>(0.5);
#ifdef ROAD_WEAR
        // the edge distance and its direction, for the groove's normal
        let eg = asp_voronoi_edge_grad((p + warp * 0.45) / 2.8, 67u);
        let e = eg.x * 2.8;
#else
        let e = asp_voronoi_edge((p + warp * 0.45) / 2.8, 67u) * 2.8;
#endif
        // crack width: 4..14 mm, wider where the stretch is worse
        let w = mix(0.004, 0.014, crack_zone * asp_noise(p * 0.7, 71u));
        crack = asp_line(e, w, fp) * crack_zone * (1.0 - smoothstep(60.0, 120.0, dist));
#ifdef ROAD_WEAR
        // ROAD-WEAR: the groove is a V, ~as deep as it is wide plus the broken lip (2.5 w); its slope tilts the
        // normal, filtered to its coverage once the groove is thinner than a pixel. d|e|/dp = -(edge direction).
        let gw = w * 2.5;
        let in_groove = 1.0 - smoothstep(gw * 0.8, gw, e);
        let slope = (0.006 + 0.008 * crack_zone) / gw * in_groove * clamp(gw / max(fp, 1e-4), 0.0, 1.0)
            * crack_zone * (1.0 - smoothstep(25.0, 50.0, dist)) * (1.0 - sealed);
        o.grad += -eg.yz * slope; // the floor of the groove is lower: height rises away from the edge
        // v2: sealed stretches -- the crack filled and banded over with tar, 2..4 cm wide, glossy, slightly raised
        tar = max(tar, asp_line(e, mix(0.012, 0.022, asp_noise(p * 0.5, 72u)), fp) * crack_zone * sealed
            * (1.0 - smoothstep(80.0, 160.0, dist)));
        crack *= 1.0 - 0.85 * sealed;
#endif
        // a dark halo of fines worked out of the crack
        crack = max(crack, asp_line(e, 0.05, fp) * 0.25 * crack_zone);
    }
    if (across >= 0.0) {
        // --- roads: longitudinal cracks a little inside each edge ---
        let eu = min(across, 1.0 - across) * width; // metres from the nearer edge
        let lw = asp_noise(p * 0.35, 73u);
        let lc = asp_line(eu - mix(0.45, 0.8, lw) - (asp_noise(p * 2.1, 74u) - 0.5) * 0.06, 0.006, fp);
        crack = max(crack, lc * smoothstep(0.45, 0.6, asp_noise(p / 9.0, 75u)));
        // --- wheel paths: four polished bands (two per lane) with a shallow rut, the oil strip between ---
        let along_n = asp_noise(p / 5.0, 77u);
        // the nearer of the two wheel paths of each lane: lanes centred at u 0.3 / 0.7, paths +-0.09
        let du_lane = abs(across - select(0.7, 0.3, across < 0.5));
        var wheel = 1.0 - smoothstep(0.012, 0.042, abs(du_lane - 0.09));
        wheel *= mix(0.6, 1.0, along_n);
        o.tint *= mix(vec3<f32>(1.0), vec3<f32>(1.10, 1.10, 1.08), wheel);
        o.rough -= 0.16 * wheel;
        o.height -= 0.003 * wheel;
        var oil = 1.0 - smoothstep(0.008, 0.035, du_lane);
        oil *= smoothstep(0.35, 0.7, asp_noise(p / 2.3, 79u));
        o.tint *= mix(1.0, 0.8, oil);
        o.rough -= 0.08 * oil;
        // --- the verges: soil and fines worked onto the edge, ragged along the road ---
        let ragged = (asp_fbm(p / 1.7, 83u) - 0.5) * 0.9;
        o.dirt = (1.0 - smoothstep(0.05, 0.85, eu + ragged)) * 0.8;
        o.soil *= mix(0.8, 1.25, asp_noise(p * 0.9, 85u));
        o.rough += 0.1 * o.dirt;
#ifdef ROAD_WEAR
        // --- ROAD-WEAR (after kazehana road.glsl, MIT, SamG-Coder; procedural only, none of its scanned decals) ---
        // old ruts are deeper; rain stands in them first (o.rut)
        o.height -= 0.005 * wheel * o.age;
        o.rut = wheel * mix(0.5, 1.0, o.age);
        // a damp patch here and there in the ruts, after a shower (dry weather)
        let damp = wheel * smoothstep(0.8, 0.92, asp_fbm(p * 0.12 + vec2<f32>(40.0, 3.0), 109u));
        o.tint *= 1.0 - 0.3 * damp;
        o.rough -= 0.2 * damp;
        // ---- ROAD-WEAR v2: the distresses of the FHWA LTPP Distress Identification Manual (FHWA-HRT-13-092), each
        // in world metres or the road frame, each denser where the road's condition (cond) is poor ----
        let fade_near = 1.0 - smoothstep(30.0, 60.0, dist);
        // fatigue (alligator) cracking: small jagged cells (~0.22 m) in the wheel paths of the worst stretches
        let wheel_wide = (1.0 - smoothstep(0.03, 0.075, abs(du_lane - 0.09))) * mix(0.7, 1.0, along_n);
        let fat_zone = wheel_wide * smoothstep(0.52, 0.76, asp_fbm(p / 7.0 + vec2<f32>(21.0, 4.0), 155u) + cond * 0.4 - 0.15);
        if (fat_zone > 0.0 && dist < 60.0) {
            let fwarp = vec2<f32>(asp_noise(p * 6.0, 156u), asp_noise(p * 6.0 + vec2<f32>(3.3, 8.1), 158u)) - vec2<f32>(0.5);
            let fe = asp_voronoi_edge((p + fwarp * 0.07) / 0.22, 157u) * 0.22;
            crack = max(crack, asp_line(fe, mix(0.0025, 0.005, fat_zone), fp) * fat_zone * fade_near * (1.0 - 0.7 * sealed));
        }
        // longitudinal cracks: one along the paving joint at the centre, one in a wheel path; broken, wandering
        let lj = asp_line(abs(across - 0.5) * width - 0.05 - (asp_fbm(p * 0.8, 159u) - 0.5) * 0.18, 0.005, fp)
            * smoothstep(0.5, 0.68, asp_noise(p / 6.0, 160u) + cond * 0.25);
        let lwp = asp_line(abs(du_lane - 0.09) * width - (asp_fbm(p * 0.6 + vec2<f32>(7.0, 1.0), 161u) - 0.5) * 0.25, 0.004, fp)
            * smoothstep(0.62, 0.78, asp_noise(p / 8.0 + vec2<f32>(4.0, 4.0), 162u) + cond * 0.3);
        crack = max(crack, max(lj, lwp) * (1.0 - 0.85 * sealed) * (1.0 - smoothstep(60.0, 120.0, dist)));
        tar = max(tar, asp_line(abs(across - 0.5) * width - 0.05 - (asp_fbm(p * 0.8, 159u) - 0.5) * 0.18, 0.018, fp)
            * smoothstep(0.45, 0.6, asp_noise(p / 6.0, 160u) + cond * 0.25) * sealed);
        // transverse (thermal) cracks: at irregular spacing along the road, across part or all of it, wandering
        let tcs = 5.0;
        let tc = vec2<i32>(i32(floor(q.x / tcs)), 9) + vec2<i32>(blk.x * 83 + blk.y * 197, blk.y * 61 - blk.x * 151);
        if (asp_hash(tc, 163u) < mix(0.08, 0.45, cond)) {
            let tx = floor(q.x / tcs) * tcs + mix(0.6, tcs - 0.6, asp_hash(tc, 164u));
            let ta0 = select(0.0, asp_hash(tc, 165u) * 0.6, asp_hash(tc, 166u) > 0.4);
            let ta1 = ta0 + mix(0.35, 1.0, asp_hash(tc, 167u));
            let td = q.x - tx + (asp_noise(vec2<f32>(q.y * 0.7, f32(tc.x)), 168u) - 0.5) * 0.5
                + (asp_noise(vec2<f32>(q.y * 5.0, f32(tc.x)), 169u) - 0.5) * 0.05 + (q.y - 0.5 * width) * (asp_hash(tc, 170u) - 0.5) * 0.12;
            let tspan = smoothstep(ta0, ta0 + 0.05, across) * (1.0 - smoothstep(ta1 - 0.05, ta1, across));
            let tl = asp_line(td, 0.005, fp) * tspan * (1.0 - smoothstep(60.0, 120.0, dist));
            let tsealed = select(0.0, 1.0, asp_hash(tc, 171u) < sealed * 0.9 + 0.05);
            crack = max(crack, tl * (1.0 - tsealed));
            tar = max(tar, asp_line(td, 0.02, fp) * tspan * tsealed);
        }
        // edge cracking: the outer half metre broken into blocks, where the shoulder no longer carries it
        let edge_zone = (1.0 - smoothstep(0.25, 0.65, eu + ragged * 0.3))
            * smoothstep(0.5, 0.7, asp_noise(p / 7.0 + vec2<f32>(9.0, 2.0), 172u) + cond * 0.35);
        if (edge_zone > 0.0 && dist < 60.0) {
            let ee = asp_voronoi_edge((p + vec2<f32>(asp_noise(p * 3.0, 173u), asp_noise(p * 3.0 + vec2<f32>(5.0, 1.0), 174u)) * 0.12) / 0.5, 175u) * 0.5;
            crack = max(crack, asp_line(ee, 0.004, fp) * edge_zone * fade_near);
        }
        // ravelling: binder worn off, the aggregate standing proud and stones gone -- mottled paler, open, pitted
        let rav = smoothstep(0.5, 0.74, asp_fbm(p / 3.5 + vec2<f32>(13.0, 27.0), 176u) + cond * 0.3 - 0.12)
            * (1.0 - 0.6 * wheel);
        if (rav > 0.0) {
            let g = asp_noise(p * 42.0, 177u) * 0.65 + asp_noise(p * 97.0, 178u) * 0.35;
            let pit = smoothstep(0.6, 0.78, g) * (1.0 - smoothstep(0.008, 0.03, fp));
            o.tint *= mix(1.0, 1.07 * mix(1.0, 0.55, pit), rav * 0.8);
            o.rough += 0.12 * rav;
            o.height -= 0.002 * pit * rav;
        }
        // bleeding: binder pumped up into the wheel paths in places -- darker and glassy
        let bleed = wheel * smoothstep(0.66, 0.82, asp_fbm(p / 9.0 + vec2<f32>(2.0, 31.0), 179u));
        o.tint *= 1.0 - 0.22 * bleed;
        o.rough -= 0.14 * bleed;
        // oil drips down the middle of the lane: round dark spots of every size, a few per stretch
        let oil_lane = 1.0 - smoothstep(0.02, 0.07, du_lane);
        if (oil_lane > 0.0) {
            let oc = vec2<i32>(floor(p / 0.6));
            if (asp_hash(oc, 180u) < 0.3 * smoothstep(0.3, 0.7, asp_noise(p / 15.0, 181u))) {
                let oc_p = (vec2<f32>(oc) + vec2<f32>(0.3) + vec2<f32>(asp_hash(oc, 182u), asp_hash(oc, 183u)) * 0.4) * 0.6;
                let orad = mix(0.025, 0.13, asp_hash(oc, 184u) * asp_hash(oc, 185u));
                let od = length(p - oc_p) / orad + (asp_noise(p * 40.0, 186u) - 0.5) * 0.3;
                let spot = (1.0 - smoothstep(0.85, 1.0 + fp / orad, od)) * oil_lane;
                o.tint *= 1.0 - 0.35 * spot * mix(0.6, 1.0, asp_hash(oc, 187u));
                o.rough -= 0.12 * spot;
            }
        }
        // puddle-prone dips: shallow (~1 cm) settlements, where rain stands (o.rut feeds the puddles) and fines collect
        let dip = smoothstep(0.66, 0.84, asp_fbm(p / 3.2 + vec2<f32>(51.0, 17.0), 188u)) * mix(0.35, 1.0, cond);
        o.height -= 0.01 * dip;
        o.rut = max(o.rut, dip);
        o.tint *= 1.0 - 0.06 * dip;
        // the long utility-cut patch: a trench refilled along the road, 0.6..0.9 m wide, 4..10 m long, in a lane
        let ucs = 14.0;
        let ucell = vec2<i32>(i32(floor(q.x / ucs)), 0) + vec2<i32>(blk.x * 71 + blk.y * 113, blk.y * 53 - blk.x * 29);
        if (asp_hash(ucell, 111u) > mix(0.985, 0.94, cond)) { // v2: rare
            let ux = q.x - floor(q.x / ucs) * ucs;
            let u0 = asp_hash(ucell, 112u) * 4.0;
            let u1 = min(u0 + mix(4.0, 10.0, asp_hash(ucell, 113u)), ucs - 0.3);
            let uc = mix(0.22, 0.78, asp_hash(ucell, 114u)) * width;
            let uhw = mix(0.3, 0.45, asp_hash(ucell, 115u));
            let uwob = (asp_noise(q * 2.3, 116u) - 0.5) * 0.05;
            let ud = min(min(ux - u0, u1 - ux), uhw - abs(q.y - uc)) + uwob;
            if (ud > -0.08) {
                let uk = smoothstep(-0.015, 0.015, ud);
                let ufresh = asp_hash(ucell, 117u) > 0.4;
                o.tint *= mix(1.0, select(1.05, 0.78, ufresh), uk);
                o.rough += select(0.05, -0.08, ufresh) * uk;
                o.height -= 0.003 * uk;
                let useal = asp_line(ud, 0.035, fp) * smoothstep(0.2, 0.5, asp_noise(q * 1.9, 118u));
                o.tint *= 1.0 - 0.4 * useal;
                o.rough -= 0.12 * useal;
            }
        }
        // bites out of the edge on old stretches: broken asphalt, the grit and dust of the shoulder in it
        let bite = pow(asp_fbm(p / 2.6 + vec2<f32>(31.0, 7.0), 105u), 3.0) * 2.8 * smoothstep(0.25, 0.7, o.age + 0.15);
        let chunks = step(0.62, asp_fbm(p * 2.2, 107u));
        let crumble = max(1.0 - smoothstep(bite * 0.5, bite + 0.001, eu),
                          chunks * (1.0 - smoothstep(bite, bite + 0.12, eu)) * step(0.05, bite));
        let grit = vec3<f32>(0.13, 0.118, 0.098) * mix(0.75, 1.25, asp_noise(p * 9.0, 108u));
        // grit laid over (asphalt + verge soil): mix(mix(a, soil, dirt), grit, c) as one mix(a, S, D)
        let gc = crumble * 0.9;
        let gd = gc + o.dirt - gc * o.dirt;
        o.soil = (grit * gc + o.soil * o.dirt * (1.0 - gc)) / max(gd, 1e-4);
        o.dirt = gd;
        o.rough += 0.25 * crumble;
        o.height -= 0.02 * crumble;
        crack *= 1.0 - crumble;
        tar *= 1.0 - crumble;
        // v2: loose gravel thrown out of the broken edge onto the asphalt: single stones (~2..4 cm), close up only
        let gz = (1.0 - smoothstep(0.0, 0.55, eu + ragged * 0.5)) * mix(0.4, 1.0, cond);
        if (gz > 0.0 && fp < 0.03) {
            let sc = vec2<i32>(floor(p / 0.07));
            if (asp_hash(sc, 190u) < gz * 0.55) {
                let sp = (vec2<f32>(sc) + vec2<f32>(0.3) + vec2<f32>(asp_hash(sc, 191u), asp_hash(sc, 192u)) * 0.4) * 0.07;
                let sr = mix(0.008, 0.017, asp_hash(sc, 193u));
                let stone = (1.0 - smoothstep(sr * 0.8, sr + fp, length(p - sp))) * (1.0 - smoothstep(0.012, 0.03, fp));
                let scol = vec3<f32>(0.2, 0.19, 0.17) * mix(0.55, 1.35, asp_hash(sc, 194u))
                    * mix(vec3<f32>(1.0), vec3<f32>(1.08, 1.0, 0.88), asp_hash(sc, 195u));
                o = asp_over(o, scol, stone * 0.9);
                o.rough += 0.1 * stone;
            }
        }
        // v2: dust and dead leaves blown to the edges -- pale fines everywhere along them, leaves where the
        // stretch runs under trees (a slow noise stands for that); never in the wheel paths
        let edge_band = 1.0 - smoothstep(0.05, 0.9, eu + ragged * 0.4);
        let dust = edge_band * smoothstep(0.3, 0.75, asp_fbm(p / 4.0 + vec2<f32>(3.0, 3.0), 196u)) * 0.35;
        o = asp_over(o, vec3<f32>(0.2, 0.18, 0.145), dust);
        let leaf_zone = edge_band * smoothstep(0.55, 0.8, asp_noise(p / 25.0 + vec2<f32>(8.0, 1.0), 197u)) * (1.0 - wheel);
        if (leaf_zone > 0.0) {
            let lc = vec2<i32>(floor(p / 0.11));
            let has = asp_hash(lc, 198u) < leaf_zone * 0.6;
            // beyond ~3 cm per pixel a leaf is a speck: fade to their mean cover instead
            let near = 1.0 - smoothstep(0.02, 0.06, fp);
            var leaf = 0.0;
            if (has && near > 0.0) {
                let lp = (vec2<f32>(lc) + vec2<f32>(0.35) + vec2<f32>(asp_hash(lc, 199u), asp_hash(lc, 200u)) * 0.3) * 0.11;
                let a = asp_hash(lc, 201u) * 3.1416;
                let d = p - lp;
                let r = vec2<f32>(d.x * cos(a) + d.y * sin(a), -d.x * sin(a) + d.y * cos(a)) / vec2<f32>(0.035, 0.018);
                leaf = (1.0 - smoothstep(0.85, 1.0, length(r))) * near;
            }
            let lcol = mix(vec3<f32>(0.12, 0.06, 0.02), vec3<f32>(0.3, 0.17, 0.05), asp_hash(lc, 202u))
                * mix(0.6, 1.0, asp_hash(lc, 203u));
            o = asp_over(o, lcol, max(leaf, (1.0 - near) * leaf_zone * 0.1) * 0.9);
        }
        // worn edge lines: painted 1 m in from each edge, flaking off where tyres cross and on old stretches
        let paint = 1.0 - smoothstep(0.06, 0.06 + fp * 0.5, abs(eu - 1.0));
        if (paint > 0.0) {
            // old paint: flaked off in patches (more on old stretches), gaps along it, dulled and dirty
            let flake = smoothstep(0.42, 0.62, asp_fbm(p * 3.5, 119u) + 0.22 * (1.0 - o.age))
                * mix(0.55, 1.0, asp_noise(p * 14.0, 125u));
            let gaps = smoothstep(0.25, 0.45, asp_fbm(p / 3.0 + vec2<f32>(13.0, 5.0), 126u));
            // v2: faded with the road's condition, down to a ghost of a line on the worst stretches
            let worn = paint * flake * gaps * (1.0 - 0.6 * wheel) * (1.0 - crack) * (1.0 - crumble) * mix(0.8, 0.35, cond);
            let pc = vec3<f32>(0.36, 0.355, 0.33) * mix(0.75, 1.0, asp_noise(p * 20.0, 120u));
            let d0 = o.dirt;
            let dd = worn + d0 - worn * d0;
            o.soil = (pc * worn * (1.0 - d0) + o.soil * d0) / max(dd, 1e-4);
            o.dirt = dd;
            o.rough -= 0.1 * worn;
        }
        // manhole covers, here and there in a lane: cast iron, a raised diamond tread, the tar ring of the frame
        let mcs = 11.0;
        let mcell = vec2<i32>(i32(floor(q.x / mcs)), 3) + vec2<i32>(blk.x * 37 + blk.y * 59, blk.y * 17 - blk.x * 43);
        if (asp_hash(mcell, 121u) < 0.03) {
            let mc = vec2<f32>(floor(q.x / mcs) * mcs + mix(2.0, 9.0, asp_hash(mcell, 122u)),
                               (select(0.3, 0.7, asp_hash(mcell, 123u) > 0.5) + (asp_hash(mcell, 124u) - 0.5) * 0.06) * width);
            let md = length(q - mc);
            if (md < 0.36) {
                let tread = step(0.5, fract((q.x - mc.x) * 9.0 + (q.y - mc.y) * 9.0)) * step(0.5, fract((q.x - mc.x) * 9.0 - (q.y - mc.y) * 9.0));
                let tread_f = mix(tread, 0.25, clamp(fp / 0.03, 0.0, 1.0));
                let lid = 1.0 - smoothstep(0.3, 0.31 + fp, md);
                let iron = vec3<f32>(0.05, 0.046, 0.042) * mix(0.85, 1.35, tread_f);
                o.soil = mix(o.soil, iron, lid);
                o.dirt = mix(o.dirt, 1.0, lid);
                o.metal = lid;
                o.rough = mix(o.rough, mix(-0.1, 0.1, tread_f), lid);
                crack *= 1.0 - lid;
                o.grad *= 1.0 - lid;
                o.tint *= 1.0 - 0.4 * (1.0 - lid) * (1.0 - smoothstep(0.33, 0.36, md)); // the tar ring
            }
        }
#endif
    }
    o.tint *= 1.0 - 0.6 * crack;
    o.rough += 0.12 * crack;
    o.height -= 0.006 * crack;
#ifdef ROAD_WEAR
    // v2: the tar bands over sealed cracks -- dark, glossy
    o.tint *= 1.0 - 0.42 * tar;
    o.rough -= 0.16 * tar;
#endif
    return o;
}

// ROAD-POM (WGR_ROAD_POM, shader def ROAD_POM; with ROAD_WEAR): the relief of the wear layers that are deep enough
// to show parallax, in metres (<= 0), for shader3d's road march: the crack network's V grooves (2..3 cm), the
// longitudinal (edge, centre joint) and transverse cracks (~1.5 cm), the broken edge (bites, ~2.5 cm) and ravelled
// patches (binder and fines gone, ~6 mm lower). The same fields, hashes and thresholds as asphalt_wear, so the relief
// sits under the colour; the fine layers (fatigue cells, pits, stones) stay colour and normal only. A sealed crack is
// filled (no groove). Grooves thinner than a pixel fade to their mean, so the march sees no sub-pixel spikes.
fn asphalt_relief(p: vec2<f32>, q: vec2<f32>, across: f32, width: f32, fp: f32, dist: f32, pid: vec2<i32>) -> f32 {
    var h = 0.0;
#ifdef ROAD_WEAR
    let age = asp_cell_edge_id(p / 48.0, 101u).y;
    let cond = asp_condition(p, age);
    let sealed = smoothstep(0.5, 0.68, asp_noise(p / 13.0 + vec2<f32>(2.0, 9.0), 153u));
    let open = 1.0 - sealed;
    // the crack network
    let crack_zone = smoothstep(0.52, 0.68, asp_fbm(p / 17.0 + vec2<f32>(9.2, 1.3), 57u) + (age - 0.5) * 0.5
        + (cond - 0.45) * 0.35);
    if (crack_zone > 0.0 && dist < 60.0) {
        let warp = vec2<f32>(asp_noise(p * 1.3, 61u), asp_noise(p * 1.3 + vec2<f32>(4.7, 2.2), 62u)) - vec2<f32>(0.5);
        let e = asp_voronoi_edge((p + warp * 0.45) / 2.8, 67u) * 2.8;
        let w = mix(0.004, 0.014, crack_zone * asp_noise(p * 0.7, 71u));
        let gw = w * 2.5;
        let cov = clamp(gw / max(fp, 1e-4), 0.0, 1.0);
        h -= mix(0.02, 0.03, crack_zone) * (1.0 - smoothstep(0.0, max(gw, fp), e)) * cov * crack_zone * open;
    }
    if (across >= 0.0) {
        let eu = min(across, 1.0 - across) * width;
        let blk = pid;
        // longitudinal crack a little inside each edge, the centre joint, a wheel path
        let lw = asp_noise(p * 0.35, 73u);
        let ld = eu - mix(0.45, 0.8, lw) - (asp_noise(p * 2.1, 74u) - 0.5) * 0.06;
        let du_lane = abs(across - select(0.7, 0.3, across < 0.5));
        let jd = abs(across - 0.5) * width - 0.05 - (asp_fbm(p * 0.8, 159u) - 0.5) * 0.18;
        let wd = abs(du_lane - 0.09) * width - (asp_fbm(p * 0.6 + vec2<f32>(7.0, 1.0), 161u) - 0.5) * 0.25;
        let gl = max(0.014, fp);
        let cl = clamp(0.014 / max(fp, 1e-4), 0.0, 1.0) * open;
        h -= 0.015 * cl * max(max(
            (1.0 - smoothstep(0.0, gl, abs(ld))) * smoothstep(0.45, 0.6, asp_noise(p / 9.0, 75u)),
            (1.0 - smoothstep(0.0, gl, abs(jd))) * smoothstep(0.5, 0.68, asp_noise(p / 6.0, 160u) + cond * 0.25)),
            (1.0 - smoothstep(0.0, gl, abs(wd))) * smoothstep(0.62, 0.78, asp_noise(p / 8.0 + vec2<f32>(4.0, 4.0), 162u) + cond * 0.3));
        // transverse cracks
        let tcs = 5.0;
        let tc = vec2<i32>(i32(floor(q.x / tcs)), 9) + vec2<i32>(blk.x * 83 + blk.y * 197, blk.y * 61 - blk.x * 151);
        if (asp_hash(tc, 163u) < mix(0.08, 0.45, cond)) {
            let tx = floor(q.x / tcs) * tcs + mix(0.6, tcs - 0.6, asp_hash(tc, 164u));
            let ta0 = select(0.0, asp_hash(tc, 165u) * 0.6, asp_hash(tc, 166u) > 0.4);
            let ta1 = ta0 + mix(0.35, 1.0, asp_hash(tc, 167u));
            let td = q.x - tx + (asp_noise(vec2<f32>(q.y * 0.7, f32(tc.x)), 168u) - 0.5) * 0.5
                + (asp_noise(vec2<f32>(q.y * 5.0, f32(tc.x)), 169u) - 0.5) * 0.05 + (q.y - 0.5 * width) * (asp_hash(tc, 170u) - 0.5) * 0.12;
            let tspan = smoothstep(ta0, ta0 + 0.05, across) * (1.0 - smoothstep(ta1 - 0.05, ta1, across));
            let tsealed = select(0.0, 1.0, asp_hash(tc, 171u) < sealed * 0.9 + 0.05);
            h -= 0.015 * (1.0 - smoothstep(0.0, gl, abs(td))) * tspan * (1.0 - tsealed) * clamp(0.014 / max(fp, 1e-4), 0.0, 1.0);
        }
        // ravelled patches: lower by the lost binder and fines
        let wheel = 1.0 - smoothstep(0.012, 0.042, abs(du_lane - 0.09));
        let rav = smoothstep(0.5, 0.74, asp_fbm(p / 3.5 + vec2<f32>(13.0, 27.0), 176u) + cond * 0.3 - 0.12) * (1.0 - 0.6 * wheel);
        h -= 0.006 * rav;
        // the broken edge: as asphalt_wear's bites
        let bite = pow(asp_fbm(p / 2.6 + vec2<f32>(31.0, 7.0), 105u), 3.0) * 2.8 * smoothstep(0.25, 0.7, age + 0.15);
        let chunks = step(0.62, asp_fbm(p * 2.2, 107u));
        let crumble = max(1.0 - smoothstep(bite * 0.5, bite + 0.001, eu),
                          chunks * (1.0 - smoothstep(bite, bite + 0.12, eu)) * step(0.05, bite));
        h = mix(h, -0.025, crumble);
    }
#endif
    return h;
}
