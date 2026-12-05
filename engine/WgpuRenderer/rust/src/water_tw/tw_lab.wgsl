// (OP, WATER-LAB) ports from rahulbhola877/ocean-water-lab (MIT, see THIRD_PARTY_NOTICES.md),
// kit/glsl/water_weather.glsl. Appended to the water material; the lanes come from lab.rs
// (tw.lab):
//   [0] rogue group centre x, z (world), travel direction x, z
//   [1] rogue crest-to-trough height (m; 0 = no group), wavenumber k (rad/m), carrier phase (rad),
//       group length (m)
//   [2] bioluminescence glow colour rgb x intensity x night (0 by day / off), w: water clock (s)
//   [3] long-lived wake (lab_trail.rs): active, fade time (s), spread (m / sqrt s), texel (m)
//
// WGR_TW_ROGUE: one focusing wave group (a freak wave) that the CPU steers across the sea in a
// storm (lab.rs). It is added to twDisplace, so the probe, the GPU water queries (boats,
// swimmers) and the drawn surface all carry it; per pixel it tilts the normal and breaks into foam
// on its crest where it is steep enough.
//
// WGR_TW_BIOLUM: plankton lit by the churn at night. The kit multiplies a glow colour with the foam
// coverage; here it is the foam drawn plus the bubbles mixed into the water (surf, wakes, impacts),
// flickering on a noise fixed in the water.

struct LabRogue { disp: vec3<f32>, grad: vec2<f32>, foam: f32 };

fn labRogue(p: vec2<f32>, depth: f32) -> LabRogue {
    var r: LabRogue;
    r.disp = vec3<f32>(0.0);
    r.grad = vec2<f32>(0.0);
    r.foam = 0.0;
    let H = tw.lab[1].x;
    let k = tw.lab[1].y;
    if (H <= 0.01 || k <= 0.0) { return r; }
    let d = tw.lab[0].zw;
    let q = p - tw.lab[0].xy;
    let s = dot(q, d);
    let n = dot(q, vec2<f32>(-d.y, d.x));
    let L = max(tw.lab[1].w, 1.0);
    // the envelope: one group, short along the travel, three times as wide across it; it dies in
    // shallow water (the shore waves take over there)
    let env = exp(-(s * s) / (L * L) - (n * n) / (9.0 * L * L)) * smoothstep(2.0, 14.0, depth);
    if (env < 1e-3) { return r; }
    let A = 0.5 * H * env;
    let th = k * s + tw.lab[1].z;
    // horizontal (Gerstner) amplitude, short of looping
    let qa = min(A, 0.85 / k);
    r.disp = vec3<f32>(-d.x * qa * sin(th), A * cos(th) + 0.12 * k * A * A * cos(2.0 * th), -d.y * qa * sin(th));
    r.grad = d * (-A * k * sin(th));
    r.foam = smoothstep(0.28, 0.42, k * A) * smoothstep(0.8, 1.0, cos(th));
    return r;
}

fn labRogueDisplacement(p: vec2<f32>, depth: f32) -> vec3<f32> {
    return labRogue(p, depth).disp;
}

fn labHash(p: vec2<f32>) -> f32 {
    var q = fract(vec3<f32>(p.x, p.y, p.x) * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}

fn labNoise(p: vec2<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    return mix(mix(labHash(i), labHash(i + vec2<f32>(1.0, 0.0)), u.x),
               mix(labHash(i + vec2<f32>(0.0, 1.0)), labHash(i + vec2<f32>(1.0, 1.0)), u.x), u.y);
}

// the glow (radiance, pre-exposure like the rest of the material) of the churned water at xz
fn labBioGlow(xz: vec2<f32>, foam: f32, aeration: f32) -> vec3<f32> {
    let g = tw.lab[2].xyz;
    if (dot(g, g) <= 0.0) { return vec3<f32>(0.0); }
    let churn = sat(foam + aeration * 0.6);
    if (churn <= 0.0) { return vec3<f32>(0.0); }
    let t = tw.lab[2].w;
    // plankton flash where the water is disturbed and fade within a second or two: a slow mottle
    // in the water, and a fine sparkle on top of it
    let mottle = 0.55 + 0.45 * labNoise(xz * 3.0 + vec2<f32>(t * 2.0, -t * 1.3));
    let sparkle = smoothstep(0.62, 0.95, labNoise(xz * 11.0 + vec2<f32>(-t * 3.1, t * 2.7)));
    return g * churn * (mottle * 0.8 + sparkle * 0.6);
}

// WGR_TW_WAKE_TRAIL: the long-lived wake (lab_trail.rs). Per texel: the water clock when a boat's
// track passed, the 1 km tile it was stamped in, the distance outside the hull's half beam, the
// amount. Read with four loads (rgba32float is not filterable) and blended by hand; a texel
// stamped in another tile (1 km away: the texture wraps) is not this place.
@group(1) @binding(35) var wakeTrailTex: texture_2d<f32>;
const TRAIL_N: i32 = 512;

// 0..1: how much old wake lies here (it widens with sqrt(age) and fades over the lane's life;
// the first seconds belong to the wake simulation)
fn labTrail(xz: vec2<f32>) -> f32 {
    if (tw.lab[3].x <= 0.0) { return 0.0; }
    let texel = tw.lab[3].w;
    let span = f32(TRAIL_N) * texel;
    let life = tw.lab[3].y;
    let g = xz / texel - 0.5;
    let base = floor(g);
    let f = g - base;
    var acc = 0.0;
    for (var k = 0u; k < 4u; k++) {
        let o = vec2<f32>(f32(k & 1u), f32(k / 2u));
        let c = base + o;
        let ix = i32(c.x) % TRAIL_N;
        let iz = i32(c.y) % TRAIL_N;
        let idx = vec2<i32>(select(ix, ix + TRAIL_N, ix < 0), select(iz, iz + TRAIL_N, iz < 0));
        let v = textureLoad(wakeTrailTex, idx, 0);
        let centre = (c + 0.5) * texel;
        let t = clamp(floor(centre / span) + 512.0, vec2<f32>(0.0), vec2<f32>(1023.0));
        let tile = t.x * 1024.0 + t.y + 1.0;
        let age = tw.sea.y - v.x;
        var val = 0.0;
        if (v.y == tile && age >= 0.0 && age < 5.0 * life) {
            // a soft (Gaussian) lane that widens with sqrt(age); v.z is the distance outside the hull's
            // half beam, so the hull's own width is the lane's core
            let w = 1.5 + tw.lab[3].z * sqrt(age);
            let x = max(v.z, 0.0) / w;
            val = v.w * exp(-age / life) * exp(-x * x) * smoothstep(3.0, 15.0, age)
                // the lane thins as it widens: the same churn spread over more water
                * inverseSqrt(1.0 + 0.04 * age);
        }
        let wk = mix(1.0 - f.x, f.x, o.x) * mix(1.0 - f.y, f.y, o.y);
        acc += val * wk;
    }
    if (acc <= 0.0) { return 0.0; }
    // the churn is not uniform: streaks along the track and patches that open up as it ages
    let n = labNoise(xz * 0.21) * 0.6 + labNoise(xz * 0.63 + vec2<f32>(7.1, 3.3)) * 0.4;
    return sat(acc * (0.45 + 1.1 * n));
}
