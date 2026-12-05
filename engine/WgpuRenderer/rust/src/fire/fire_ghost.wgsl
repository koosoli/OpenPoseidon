// FIRE-GHOSTS (on by default; WGR_FIRE_GHOSTS=0 turns it off): a box given up to a new burst does not take its smoke with it.
// In its last drawn frame its density is sampled on a 6 x 8 x 6 lattice into puffs for the SMK-038
// field (smoke_volume.wgsl cs_ghost_emit), which carries them on with the wind and thins them out
// over the time the box had left (owner, 2026-11-01: "make sure that blums of smoke not just
// dissapear ... if there are several that some will just go away").
//
// This file is appended to fire_march.wgsl (its group 0 and field helpers).

struct GhostReq {
    box_slot: vec4<u32>, // x: the box's march slot, y: first puff written, z: puffs per box,
                         // w: GHOST-SCATTER on (1) -- puffs where the smoke is, not on the lattice
    cam: vec4<f32>,      // the camera (world): the puffs are stored in world space
};

@group(1) @binding(0) var<uniform> G: GhostReq;
// two vec4 per puff: (world centre, radius m), (extinction 1/m, lattice cell volume m3, albedo, 0)
@group(1) @binding(1) var<storage, read_write> ghostOut: array<vec4<f32>>;

const GHOST_N: vec3<u32> = vec3<u32>(6u, 8u, 6u);

@compute @workgroup_size(64)
fn cs_ghost(@builtin(global_invocation_id) gid: vec3<u32>) {
    let k = gid.x;
    if (k >= G.box_slot.z) { return; }
    let i = G.box_slot.x;
    let b = M.boxes[i];
    let c = vec3<u32>(k % GHOST_N.x, (k / GHOST_N.x) % GHOST_N.y, k / (GHOST_N.x * GHOST_N.y));
    // the mean over 3 x 3 x 3 points of the lattice cell (boxFade and the box's own fade included)
    let size = b.dims_fade.xyz * b.origin_cell.w;
    let h = size / vec3<f32>(GHOST_N);
    var sum = 0.0;
    var grey = 0.0;
    var col = vec3<f32>(0.0);
    var wsum = vec3<f32>(0.0);
    for (var s = 0; s < 27; s++) {
        let o = (vec3<f32>(f32(s % 3), f32((s / 3) % 3), f32(s / 9)) + 0.5) / 3.0;
        let q = (vec3<f32>(c) + o) / vec3<f32>(GHOST_N);
        let raw = sampleField(i, q);
        let fade = boxFade(q) * b.dims_fade.w;
        let f = vec4<f32>(raw.x * fade, raw.y, raw.z * fade, raw.w * fade);
        let d = max(f.x, 0.0);
        sum += d;
        wsum += o * d;
        let greyShare = clamp(f.w / max(f.x, 1e-4), 0.0, 1.0);
        col += mix(b.smoke.xyz, b.grey.xyz, greyShare) * d;
    }
    let mean = sum / 27.0;
    let sigma = mean * b.smoke.w;
    // GHOST-SCATTER (owner, 2026-11-29: the handed-over smoke stood as "stacked pancakes"): a puff on the lattice cell's
    // centre made the 6 x 8 x 6 lattice -- its eight rows above all -- the shape of the cloud. The puff now sits where
    // the cell's smoke is (the density-weighted mean of its 27 samples) and a little off it at random, so neither the
    // rows nor the columns survive; the amount of smoke is the cell's as before.
    var local = (vec3<f32>(c) + 0.5) / vec3<f32>(GHOST_N);
    if (G.box_slot.w != 0u) {
        let m = select(vec3<f32>(0.5), wsum / max(sum, 1e-6), sum > 1e-6);
        let jit = vec3<f32>(ghostHash(k * 3u + 1u), ghostHash(k * 3u + 2u), ghostHash(k * 3u + 3u)) - 0.5;
        local = (vec3<f32>(c) + clamp(m + 0.5 * jit, vec3<f32>(0.0), vec3<f32>(1.0))) / vec3<f32>(GHOST_N);
    }
    let centre = fromBoxGhost(i, b.origin_cell.xyz + local * size);
    let albedo = dot(col / max(sum, 1e-6), vec3<f32>(0.2126, 0.7152, 0.0722));
    let at = (G.box_slot.y + k) * 2u;
    ghostOut[at] = vec4<f32>(centre + G.cam.xyz, max(max(h.x, h.y), h.z));
    ghostOut[at + 1u] = vec4<f32>(select(0.0, sigma, sigma > 1e-3), h.x * h.y * h.z, albedo, 0.0);
}

// GHOST-SCATTER: a hash in [0, 1) of an integer (PCG)
fn ghostHash(n: u32) -> f32 {
    var v = n * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    v = (v >> 22u) ^ v;
    return f32(v >> 8u) / 16777216.0;
}

// box i's frame back to camera-relative (fire_march.wgsl toBox inverted)
fn fromBoxGhost(i: u32, local: vec3<f32>) -> vec3<f32> {
    let f = M.boxes[i].frame;
    let cs = vec2<f32>(cos(f.w), sin(f.w));
    let e = local.xz - f.xz;
    return vec3<f32>(f.x + e.x * cs.x - e.y * cs.y, local.y, f.z + e.x * cs.y + e.y * cs.x);
}
