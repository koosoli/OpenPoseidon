// FIRE-001: the fire solver, one dense grid per fire.
//
// Port of the solver in dgreenheck/threejs-fire-pro @ c284f0b1 (MIT, (c) 2026 Daniel Greenheck;
// see CREDITS.md): fluid-advection.wgsl (RK2 traces), fluid-scalar-transport.wgsl (MacCormack),
// fluid-field-evolution.wgsl + flame-common.wgsl (flame lifetime, its smoke / heat / expansion
// ramps, cooling and dissipation), fluid-forces.wgsl (buoyancy from heat, smoke weight,
// vorticity confinement, damping, source velocity), force-fields.wgsl + curl-noise.wgsl
// (turbulence) and the divergence / projection.
//
// What OP changes: a dense box around each fire instead of the sparse, GPU-allocated bricks;
// velocity at cell centres instead of on a staggered MAC grid; Jacobi iterations, warm-started
// from the previous step, instead of the multigrid V-cycles; open sides and top (zero pressure
// outside), solid ground under the bottom row. The fields are Fire Pro's: smoke, heat, flame
// lifetime (fuel is not used here).

struct SimParams {
    origin_cell: vec4<f32>, // grid min corner (world, m), w: cell size (m)
    dims: vec4<u32>,        // nx, ny, nz, ground under the bottom row (1)
    step: vec4<f32>,        // dt, time, noise seed, unused
    emitter: vec4<f32>,     // centre (world), radius (m)
    emit: vec4<f32>,        // flame (0..1), heat / s, smoke / s, source rise speed (m/s)
    flame: vec4<f32>,       // lifespan (s), smoke rate, heat rate, expansion rate (1/s)
    motion: vec4<f32>,      // buoyancy, smoke weight, damping (1/s), vorticity
    losses: vec4<f32>,      // cooling (1/s), dissipation (1/s), turbulence strength, turbulence scale
    wind: vec4<f32>,        // wind velocity x, bed patchiness (0..1), wind z, response (1/s)
    extra: vec4<f32>,       // x: flame (1) or smoke only (0), y: share of the wind taken up,
                            // z: the box frame's turn about the vertical through the emitter (rad),
                            // w: a bursting charge's outward speed (m/s, 0 for none)
    tint: vec4<f32>,        // FIRE-002: grey share of new smoke: x mean, y swing (fields .w);
                            // z: FIRE-PARCELS, a blast's source parcels (0 none); w: thrown earth
    light: vec4<f32>,       // FIRE-LIGHT: the direction to the sun in the box's frame (xyz)
    // E3 (VFX audit, combustion recipe after NVIDIA Flow, BSD-3; 0 = off): x burn per heat above the
    // ignition (1/heat), y ignition heat, z the fastest burn (times the authored life), w quench (1/s)
    combust: vec4<f32>,
    // E4 (VFX audit, coupling rates after NVIDIA Flow, BSD-3; 0 = off): x the emitter's smoke and heat
    // as a pull toward a target (1/s) instead of a constant add, y the source rise's coupling (1/s, 0: 8)
    // FIRE-JANGA (fire/mod.rs, a blast's box only, 0 = off each): z heat-to-smoke, w plume lift
    couple: vec4<f32>,
    // FIRE-JANGA-2 (fire/mod.rs, a blast's box only, 0 = off): x plume body (WGR_FIRE_PLUME_BODY);
    // FIRE-SOURCE-PATCHY (a blast's box only, 0 = off each): y source patchiness, z source burst; w unused
    janga: vec4<f32>,
    // DUST-ROPES (fire/mod.rs fire_dust, a blast's box only, 0 = off each, then bit for bit as before): x dust ropes
    // (WGR_FIRE_DUST_ROPES), y dust settling (WGR_FIRE_DUST_SETTLE); DUST-ROPES-2: z dust unit (WGR_FIRE_DUST_UNIT, 2),
    // w body gain (WGR_FIRE_DUST_BODY_GAIN, 1)
    dust: vec4<f32>,
    // DUST-ROPES-2 (fire/mod.rs fire_dust2, a blast's box only): x rope width in cells (WGR_FIRE_DUST_ROPE_WIDTH, 1.5),
    // y rope dust (WGR_FIRE_DUST_ROPE_DUST, 0 = off), z parcel dust kept under ROPES (WGR_FIRE_DUST_KEEP_PARCELS, 0); w unused
    dust2: vec4<f32>,
    // PLUME-EPIC (fire/mod.rs fire_plume_epic, a blast's box only; numbers of Epic's Grid3D_Gas_Explosion, no Unreal code;
    // every default = the solver before bit for bit): x vorticity eps in place of motion.w (WGR_FIRE_VORT, 0 = off),
    // y smoke dissipation factor (WGR_FIRE_SMOKE_DECAY, 1), z large turbulence only in heat above this (WGR_FIRE_TURB_HOTMASK,
    // our heat units, 0 = off), w small surface turbulence (WGR_FIRE_TURB_SMALL, m/s^2, 0 = off)
    epic: vec4<f32>,
    // PLUME-EPIC: x factor on the smoke's own net vertical force (WGR_FIRE_SMOKE_RISE, 1), y constant smoke subtraction
    // (WGR_FIRE_SMOKE_SUB, units/s, 0 = off), z large turbulence gain (WGR_FIRE_TURB_GAIN, 1), w 1 = on (0: all off)
    epic2: vec4<f32>,
    // SMOKE-COAST (fire/mod.rs coast_grid; cs_coast_vel only): xyz the velocity taken out of the gas this step because
    // the box itself now carries it (m/s, the box's frame), w the share of the rest kept (exp(-damping dt))
    coast: vec4<f32>,
    // the solids (Fire Pro's colliders, solids.wgsl): 10 x 10 columns over the box, each open
    // from floor to ceiling (world y); a wall is a column whose ceiling is below its floor
    floor_h: array<vec4<f32>, 25>,
    ceil_h: array<vec4<f32>, 25>,
};

@group(0) @binding(0) var<uniform> S: SimParams;
@group(0) @binding(1) var lin: sampler;
@group(0) @binding(2) var fieldsIn: texture_3d<f32>; // smoke, heat, flame lifetime, (fuel)
@group(0) @binding(3) var velIn: texture_3d<f32>;
@group(0) @binding(4) var auxIn: texture_3d<f32>;    // forward-advected fields / curl
@group(0) @binding(5) var pIn: texture_3d<f32>;      // pressure (r32float)
@group(0) @binding(6) var dIn: texture_3d<f32>;      // divergence / expansion (r32float)
@group(0) @binding(7) var outRgba: texture_storage_3d<rgba16float, write>;
@group(0) @binding(8) var outR: texture_storage_3d<r32float, write>;

fn dims() -> vec3<i32> { return vec3<i32>(S.dims.xyz); }

fn solidAt(p: vec3<f32>) -> bool {
    // the engine probed the columns around the bed (the box itself may sit downwind of it) in
    // world axes; a wind-turned box's frame turns back about the emitter first
    let cs = vec2<f32>(cos(S.extra.z), sin(S.extra.z));
    let d = p.xz - S.emitter.xz;
    let world = vec3<f32>(S.emitter.x + d.x * cs.x - d.y * cs.y, p.y, S.emitter.z + d.x * cs.y + d.y * cs.x);
    let corner = S.emitter.xz - 5.0 * S.step.w;
    let c = clamp(vec2<i32>(floor((world.xz - corner) / S.step.w)), vec2<i32>(0), vec2<i32>(9));
    let k = c.y * 10 + c.x;
    let fl = S.floor_h[k / 4][k % 4];
    let ce = S.ceil_h[k / 4][k % 4];
    return world.y < fl || world.y > ce;
}
fn solidCell(id: vec3<i32>) -> bool { return solidAt(S.origin_cell.xyz + (vec3<f32>(id) + 0.5) * S.origin_cell.w); }

// solids.wgsl enforceFaces: no flow into a solid neighbour, none at all inside one
fn enforce(id: vec3<i32>, v_in: vec3<f32>) -> vec3<f32> {
    if (solidCell(id)) { return vec3<f32>(0.0); }
    var v = v_in;
    if (v.x > 0.0 && solidCell(id + vec3<i32>(1, 0, 0))) { v.x = 0.0; }
    if (v.x < 0.0 && solidCell(id - vec3<i32>(1, 0, 0))) { v.x = 0.0; }
    if (v.y > 0.0 && solidCell(id + vec3<i32>(0, 1, 0))) { v.y = 0.0; }
    if (v.y < 0.0 && solidCell(id - vec3<i32>(0, 1, 0))) { v.y = 0.0; }
    if (v.z > 0.0 && solidCell(id + vec3<i32>(0, 0, 1))) { v.z = 0.0; }
    if (v.z < 0.0 && solidCell(id - vec3<i32>(0, 0, 1))) { v.z = 0.0; }
    return v;
}
fn inside(id: vec3<i32>) -> bool { return all(id >= vec3<i32>(0)) && all(id < dims()); }
fn centre(id: vec3<i32>) -> vec3<f32> { return S.origin_cell.xyz + (vec3<f32>(id) + 0.5) * S.origin_cell.w; }
fn uvw(world: vec3<f32>) -> vec3<f32> { return (world - S.origin_cell.xyz) / (vec3<f32>(dims()) * S.origin_cell.w); }

fn velAt(world: vec3<f32>) -> vec3<f32> { return textureSampleLevel(velIn, lin, uvw(world), 0.0).xyz; }
// the fields at a world point; outside the box is clean air (clamping to the edge smeared the
// wall's values back in as streaks)
fn fieldsAt(tex: texture_3d<f32>, world: vec3<f32>) -> vec4<f32> {
    let q = uvw(world);
    if (any(q < vec3<f32>(0.0)) || any(q > vec3<f32>(1.0))) { return vec4<f32>(0.0); }
    return textureSampleLevel(tex, lin, q, 0.0);
}
fn velCell(id: vec3<i32>) -> vec3<f32> {
    if (!inside(id)) { return vec3<f32>(0.0); }
    return textureLoad(velIn, id, 0).xyz;
}
fn pCell(id: vec3<i32>, here: f32) -> f32 {
    // open sides and top: still air at zero pressure; the ground and solids mirror the cell
    if (id.y < 0 && S.dims.w == 1u) { return here; }
    if (!inside(id)) { return 0.0; }
    if (solidCell(id)) { return here; }
    return textureLoad(pIn, id, 0).x;
}
// PLUME-EPIC: the smoke of a cell, clamped to the box (the surface turbulence's gradient)
fn smokeCell(id: vec3<i32>) -> f32 {
    let c = clamp(id, vec3<i32>(0), dims() - 1);
    return max(textureLoad(fieldsIn, c, 0).x, 0.0);
}
fn curlMag(id: vec3<i32>) -> f32 {
    let c = clamp(id, vec3<i32>(0), dims() - 1);
    return textureLoad(auxIn, c, 0).w;
}

// Fire Pro's RK2 trace back over one step (fluid-advection.wgsl): the midpoint velocity
fn traceBack(p: vec3<f32>, dt: f32) -> vec3<f32> {
    let v0 = velAt(p);
    let mid = p - 0.5 * dt * v0;
    return p - dt * velAt(mid);
}

@compute @workgroup_size(4, 4, 4)
fn cs_clear(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    textureStore(outRgba, id, vec4<f32>(0.0));
    textureStore(outR, id, vec4<f32>(0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_advect_vel(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let src = traceBack(centre(id), S.step.x);
    textureStore(outRgba, id, vec4<f32>(enforce(id, velAt(src)), 0.0));
}

// SMOKE-COAST (owner, 2026-11-29: "the explosion and smoke become static as a freeze frame, and the smoke set just
// flies away without dissolving"): a sourceless cloud past FREEZE_AFTER is no longer frozen. It coasts: its scalars are
// still advected and dissipated (cs_advect_fwd, cs_evolve), and its velocity -- divergence-free from the last full
// step -- loses the drift the box now carries for it and calms down. Both are a uniform shift and a scale, so the
// field stays divergence-free without a pressure solve; that solve is what the full step costs.
@compute @workgroup_size(4, 4, 4)
fn cs_coast_vel(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let v = textureLoad(velIn, id, 0);
    textureStore(outRgba, id, vec4<f32>(enforce(id, (v.xyz - S.coast.xyz) * S.coast.w), v.w));
}

// MacCormack, first half: the plain semi-Lagrangian result
@compute @workgroup_size(4, 4, 4)
fn cs_advect_fwd(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let src = traceBack(centre(id), S.step.x);
    var f = fieldsAt(fieldsIn, src);
    if (solidCell(id)) { f = vec4<f32>(0.0); }
    textureStore(outRgba, id, f);
}

// flame-common.wgsl: the authored ramps (FLAME-LIFETIME-001 defaults, flame.ts)
fn rampIntegral(channel: u32, lo: f32, hi: f32) -> f32 {
    var xs: array<f32, 4>;
    var ys: array<f32, 4>;
    var n = 4u;
    if (channel == 0u) { // smoke
        xs = array<f32, 4>(0.0, 0.2, 0.5, 1.0); ys = array<f32, 4>(0.0, 1.0, 0.0, 0.0);
    } else if (channel == 1u) { // heat
        xs = array<f32, 4>(0.0, 0.2, 1.0, 1.0); ys = array<f32, 4>(0.0, 1.0, 1.0, 1.0); n = 3u;
    } else { // expansion
        xs = array<f32, 4>(0.0, 0.5, 0.75, 1.0); ys = array<f32, 4>(0.0, 0.0, 1.0, 1.0);
    }
    var area = 0.0;
    for (var i = 1u; i < n; i++) {
        let ax = xs[i - 1u]; let bx = xs[i];
        let left = max(lo, ax);
        let right = min(hi, bx);
        if (right > left && bx > ax) {
            let y0 = mix(ys[i - 1u], ys[i], (left - ax) / (bx - ax));
            let y1 = mix(ys[i - 1u], ys[i], (right - ax) / (bx - ax));
            area += (right - left) * (y0 + y1) * 0.5;
        }
    }
    return area;
}

// MacCormack, second half, and the field evolution (fluid-field-evolution.wgsl)
// FIRE-PARCELS: an integer hash (PCG), 0..1
fn phash(x: u32) -> f32 {
    var v = x * 747796405u + 2891336453u;
    v = ((v >> ((v >> 28u) + 4u)) ^ v) * 277803737u;
    v = (v >> 22u) ^ v;
    return f32(v >> 8u) / 16777216.0;
}

// FIRE-SOURCE-PATCHY (WGR_FIRE_SOURCE_PATCHY, janga.y, 0..1; measured against Epic's NiagaraFluids template
// Grid3D_Gas_Explosion, numbers only): its source particles start with density = temperature = 2 n^3, n a spatial
// noise mapped to 0.2..1 -- a patchy source, not an even one. Here: the factor mix(1, 3.1 n^3, janga.y) at a start
// position `rel` (relative to the charge, in charge radii), patches ~0.6 radii. The value noise is stretched about
// its middle (x1.8) so n is near uniform on 0.2..1; then E[n^3] ~ 0.32 and 3.1 keeps the mean.
fn sourcePatch(rel: vec3<f32>) -> f32 {
    let q = rel / 0.6 + vec3<f32>(S.step.z * 0.37 + 41.0, 7.3, S.step.z * 0.61 + 23.0);
    let u = clamp((vnoise(q) - 0.5) * 1.8 + 0.5, 0.0, 1.0);
    let n = 0.2 + 0.8 * u;
    return mix(1.0, 3.1 * n * n * n, clamp(S.janga.y, 0.0, 1.0));
}

// FIRE-SOURCE-PATCHY burst (WGR_FIRE_SOURCE_BURST, janga.z, 0..1): the outward speed (m/s) at the charge's rim; the
// gas inside goes proportionally slower towards the centre (the template's source speed ~ distance from the middle)
fn burstSpeed() -> f32 {
    return 1.5 * max(S.extra.w, 2.0);
}

// the burst's envelope over the box's age: full for 0.06 s, gone by 0.12 (the template's sources live 0.1-0.17 s)
fn burstEnvelope() -> f32 {
    if (S.janga.z <= 0.0 || S.extra.x < 0.5 || S.step.y >= 0.12) { return 0.0; }
    return (1.0 - smoothstep(0.06, 0.12, S.step.y)) * min(S.janga.z, 1.0);
}

// DUST-ROPES (MrDudeX, 2026-11-26; after the measured numbers of Epic's NiagaraFluids template Grid3D_Gas_DustExplosion,
// no Unreal code). One unit of the template's dust density in our smoke units (the body's densest patch, 0.5, is then 1).
// DUST-ROPES-2: a switch (WGR_FIRE_DUST_UNIT, dust.z, 0.5..40, default 2 = the former constant); 2 where it is not set
fn dustUnit() -> f32 { return select(2.0, S.dust.z, S.dust.z > 0.0); }
// the charge radius the body disc and the spikes start from (m)
fn ropeR() -> f32 { return max(S.emitter.w, 0.03); }
// the body's speed at the rim of its disc (m/s): the old parcels' mean speed (5 x 1.2 x scale), so the ropes reach as far
fn ropeRimSpeed() -> f32 { return 6.0 * clamp(S.emitter.w, 0.5, 2.0); }
// the body disc: flat (the template's sphere with z x 0.1, our y), never thinner than a cell
fn ropeThick() -> f32 { return max(0.1 * ropeR(), S.origin_cell.w); }
// DUST-ROPES-2: a rope's width floor in cells (WGR_FIRE_DUST_ROPE_WIDTH, dust2.x, 1..8, default 1.5 = the former value)
fn ropeWidthCells() -> f32 { return select(1.5, S.dust2.x, S.dust2.x > 0.0); }

// one of the 50 spike groups (DUST-ROPES): its life, start point on the disc, velocity and bundle radius -- shared by
// cs_forces (their motion) and cs_evolve (DUST-ROPES-2 rope dust) so both see the same ropes
struct Spike {
    life: f32,
    s0: vec3<f32>,
    vel: vec3<f32>,
    rk: f32,
};
fn ropeSpike(j: u32, seed: u32) -> Spike {
    let rb = ropeR();
    let vb = ropeRimSpeed();
    let k = vb / rb;
    let b = j * 9u + seed * 313u;
    var sp: Spike;
    sp.life = 0.13 + 0.04 * phash(b + 0u) + 0.025 * phash(b + 1u);
    let rho = rb * sqrt(phash(b + 2u));
    let phi = 6.2831853 * phash(b + 3u);
    sp.s0 = vec3<f32>(rho * cos(phi), (2.0 * phash(b + 4u) - 1.0) * 0.1 * rb, rho * sin(phi));
    // the noise vector: sideways +-0.5, up -0.1..0.6 of the rim speed (the ropes arc up and out, then droop)
    let nv = vec3<f32>(phash(b + 5u) - 0.5, -0.1 + 0.7 * phash(b + 6u), phash(b + 7u) - 0.5) * vb;
    sp.vel = (k * sp.s0 + nv) * (0.8 + 0.25 * phash(b + 8u));
    sp.rk = max(rb * (0.0005 + 0.0045 * phash(b + 1u)), ropeWidthCells() * S.origin_cell.w);
    return sp;
}
// where a spike is at age t (on the ground at the lowest)
fn spikeAt(sp: Spike, t: f32) -> vec3<f32> {
    var at = S.emitter.xyz + sp.s0 + sp.vel * t;
    at.y = max(at.y, S.origin_cell.y + 1.5 * S.origin_cell.w);
    return at;
}

@compute @workgroup_size(4, 4, 4)
fn cs_evolve(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let dt = S.step.x;
    let p = centre(id);
    let forward = textureLoad(auxIn, id, 0);
    // the reverse trace of the advected result, and the correction, clamped to the donors
    let v0 = velAt(p);
    let ahead = p + dt * velAt(p + 0.5 * dt * v0);
    let reverse = fieldsAt(auxIn, ahead);
    var corrected = forward + 0.5 * (textureLoad(fieldsIn, id, 0) - reverse);
    let src = traceBack(p, dt);
    let f = uvw(src) * vec3<f32>(dims()) - 0.5;
    let b = vec3<i32>(floor(f));
    var lo = vec4<f32>(1e9);
    var hi = vec4<f32>(-1e9);
    for (var k = 0; k < 8; k++) {
        let c = clamp(b + vec3<i32>(k & 1, (k >> 1) & 1, k >> 2), vec3<i32>(0), dims() - 1);
        let s = textureLoad(fieldsIn, c, 0);
        lo = min(lo, s);
        hi = max(hi, s);
    }
    corrected = clamp(corrected, lo, hi);
    let transported = max(corrected, vec4<f32>(0.0));
    // FIRE-SOURCE-PATCHY (janga.y > 0): the source factor of this cell, weighted over what lit it (charge, parcels, burst)
    let patchyOn = S.janga.y > 0.0;
    var srcW = 0.0;
    var srcM = 0.0;

    // the emitter: a flattened sphere at the base (fluid-sources.wgsl emitterWeight)
    // BOOM-001: a burst (extra.w > 0) blows from a near-round charge, not a flat bed: a flattened
    // emitter made the fireball a lens
    // (a ground burst's thrown earth, tint.w: a tall column of soil, ~3 radii high)
    let flat = select(0.45, select(0.9, 3.2, S.tint.w > 0.5), S.extra.w > 0.0);
    let d = (p - S.emitter.xyz) / max(vec3<f32>(S.emitter.w, S.emitter.w * flat, S.emitter.w), vec3<f32>(0.03));
    let r = length(d);
    var weight = 0.0;
    if (r < 1.0) { weight = 1.0 - smoothstep(0.5, 1.0, r); }
    if (S.tint.w > 0.5 && weight > 0.0) {
        // BOOM-001: thrown earth leaves in separate jets (the crown of spikes in the reference
        // photos) and a central column, not as one ball: emit only where the crown has a jet
        let a = atan2(d.z, d.x);
        let jets = abs(sin(a * 3.5 + S.step.z) * sin(a * 2.3 + S.step.z * 1.7 + 1.3));
        let core = 1.0 - smoothstep(0.2, 0.4, length(d.xz));
        weight *= max(smoothstep(0.3, 0.75, jets), core);
    }
    var lifetime = transported.z;
    var sourceProducts = vec2<f32>(0.0);
    // E3: where the bed, the charge or a parcel lit the gas this step
    var lit = false;
    if (weight > 0.0) {
        // fluid-sources.wgsl burstVariation: where the bed burns, a pattern that drifts upward
        // and churns, so a big bed is many flamelets, not one tongue (none on a small bed)
        var vary = vec2<f32>(1.0);
        if (S.wind.y > 0.0) {
            let t = S.step.y;
            let q = (p - S.emitter.xyz) / 0.55 + vec3<f32>(3.17, -t * 1.7, 11.29) + vec3<f32>(0.0, 0.0, t * 0.35);
            vary = vec2<f32>(1.0) - S.wind.y * vec2<f32>(vnoise(q), vnoise(q + vec3<f32>(17.3, 2.8, 8.6)));
        }
        // FIRE-POCKETS (light.w > 0, a fireball): a few parcels of the charge leave with more
        // lifetime than 1 -- up to 1 + light.w -- and the lifetime is carried with the gas, so
        // they go on burning as small pockets of fire inside the rolling soot long after the
        // fireball (the owner's reference, 2026-11-01: "the smoke should also come with smaller
        // fire"). Above 1 a parcel only glows; it makes its smoke and heat over its last 1.
        var seed = 1.0;
        if (S.light.w > 0.0) {
            let tp = S.step.y;
            let qp = (p - S.emitter.xyz) / 0.6 + vec3<f32>(S.step.z, tp * 3.1, -tp * 2.3);
            let np = 0.6 * vnoise(qp) + 0.4 * vnoise(qp * 2.7 + vec3<f32>(5.1, 1.7, 9.3));
            seed = 1.0 + S.light.w * smoothstep(0.58, 0.8, np);
        }
        if (S.extra.x > 0.5) {
            lifetime = max(lifetime, S.emit.x * weight * vary.y * seed);
            lit = S.emit.x * weight > 0.0;
        }
        sourceProducts = vec2<f32>(S.emit.z, S.emit.y * vary.x) * weight * dt * S.emit.x;
        // E4 (WGR_FIRE_COUPLE, couple.x > 0): coupling rates after NVIDIA Flow's emitters (BSD-3, (c) NVIDIA
        // Corporation; formula only, no code): the emitter does not add its smoke and heat at a constant rate,
        // it pulls the cell toward a target, value += (target - value) (1 - e^(-rate weight dt)). The target is
        // the old rate / the coupling rate, so a clean cell fills as fast as before; but a cell that already
        // holds that much gets no more (the old constant add piled heat up in the source's stagnant cells to
        // ~rate/cooling), and one that holds more is pulled down to it. Flow's default rate: 2/s.
        if (S.couple.x > 0.0) {
            let goal = vec2<f32>(S.emit.z, S.emit.y * vary.x) / S.couple.x;
            let pull = 1.0 - exp(-S.couple.x * weight * S.emit.x * dt);
            sourceProducts = (goal - transported.xy) * pull;
        }
        // FIRE-SOURCE-PATCHY: the charge's smoke and heat per cell, by the noise over the cell's place in it
        if (patchyOn) {
            let mE = sourcePatch((p - S.emitter.xyz) / max(S.emitter.w, 0.03));
            sourceProducts = sourceProducts * mE;
            if (lit) {
                srcW = weight;
                srcM = weight * mE;
            }
        }
    }
    // FIRE-PARCELS (P2 of the VFX audit, 2026-11-23; tint.z = how many, 0 off): a blast is not one
    // ball blown up from a sphere. The audited explosion throws some hundreds of small invisible
    // source particles (0.2 m, 4-6 m/s, gravity -5, braked by the air) that burn for a third of a
    // second and then smoke for over a second: fingers and scraps of flame torn outward and a
    // willow of dust behind them. Each parcel here is a path, evaluated where it is at the box's
    // age (no buffer): out along its own direction, R = v/k (1 - e^-kt), falling, kept off the
    // ground. Flame lifetime where it is young (the flame's own ramps then make the heat, the soot
    // and the expansion), smoke where it is old.
    var dustMade = 0.0;
    if (S.tint.z > 0.5 && S.extra.x > 0.5) {
        let age = S.step.y;
        let sc = clamp(S.emitter.w, 0.5, 2.0);
        let rp = 0.2 * sc + 1.2 * S.origin_cell.w;
        let k = 2.2;
        let n = u32(S.tint.z);
        let seed = u32(S.step.z * 10.0);
        var fireW = 0.0;
        var smokeW = 0.0;
        var fireM = 1.0;
        // FIRE-SPIKES (ue-vfx-quellcode-analyse.md 2.3, 2026-11-24): the parcels fly in spike groups, not each its
        // own way -- every group a direction of its own, its own speed factor and a longer or shorter life, the
        // parcels of a group in a narrow cone about it and swinging off its line as they go. The gas they leave
        // traces radiating strands (the reference's spiky dust burst) rather than an even ball.
        let groups = 12u;
        for (var j = 0u; j < n; j++) {
            let g = j % groups;
            let g0 = phash(g * 5u + 0u + seed * 131u);
            let g1 = phash(g * 5u + 1u + seed * 131u);
            let g2 = phash(g * 5u + 2u + seed * 131u);
            let g3 = phash(g * 5u + 3u + seed * 131u);
            let h0 = phash(j * 4u + 0u + seed * 977u);
            let h1 = phash(j * 4u + 1u + seed * 977u);
            let h2 = phash(j * 4u + 2u + seed * 977u);
            let h3 = phash(j * 4u + 3u + seed * 977u);
            let lifeMult = 1.0 + 0.8 * g3;
            let life = (1.2 + 0.3 * h3) * lifeMult;
            if (age > life) { continue; }
            // the group's direction over the sphere, a little upward; the parcel's in a cone about it
            let cz = 2.0 * g0 - 1.0;
            let ph = 6.2831853 * g1;
            let sz = sqrt(max(1.0 - cz * cz, 0.0));
            let axis = normalize(vec3<f32>(sz * cos(ph), cz + 0.35, sz * sin(ph)));
            let jit = vec3<f32>(h0, h1, h2) * 2.0 - 1.0;
            let dir = normalize(axis + 0.22 * jit);
            let v = (4.0 + 2.0 * h2) * (0.6 + 1.2 * g2) * sc;
            let reach = v / k * (1.0 - exp(-k * age));
            var at = S.emitter.xyz + dir * (S.emitter.w * 0.4 + reach);
            // the swing off the line (the curl forces on the source particles), growing with the reach
            let side = normalize(cross(dir, vec3<f32>(0.31, 0.89, 0.33)));
            let up2 = cross(dir, side);
            let sw = 6.2831853 * h3;
            at = at + (side * sin(age * 5.0 + sw) + up2 * cos(age * 3.7 + sw)) * (0.18 * reach);
            at.y = at.y - 2.5 * age * age;
            // the ground: a parcel that reaches it crawls along it (restitution 0.15)
            at.y = max(at.y, S.origin_cell.y + 1.5 * S.origin_cell.w);
            let r = rp * (1.0 + 0.8 * age);
            let dd = length(p - at) / r;
            if (dd >= 1.0) { continue; }
            let w = 1.0 - smoothstep(0.4, 1.0, dd);
            // (ROCKET-014: the parcels burn for 0.15-0.3 s, not 0.25-0.6 -- the fire is gone by 0.4 s in the reference)
            let burning = 1.0 - smoothstep(0.12 + 0.1 * h3, 0.22 + 0.1 * h3, age);
            // FIRE-SOURCE-PATCHY: the parcel's dust and flame products by the noise where it left the charge (its
            // direction at the charge's rim: a spike group leaves from one patch, hot or weak)
            var mP = 1.0;
            if (patchyOn) { mP = sourcePatch(dir); }
            if (w * burning > fireW) { fireM = mP; }
            fireW = max(fireW, w * burning);
            smokeW = smokeW + w * mP * (1.0 - smoothstep(0.7 * life, life, age));
        }
        if (fireW > 0.0) {
            lifetime = max(lifetime, fireW);
            lit = true;
            if (patchyOn) {
                srcW = srcW + fireW;
                srcM = srcM + fireW * fireM;
            }
        }
        // the strands are dust -- pulverised wall, grey -- not the flame's black soot (the grey tracer below)
        // (r82: at 0.35 the strands did not show against the soot -- the reference's dust burst is the main picture)
        dustMade = S.emit.z * 1.2 * min(smokeW, 2.0) * dt;
        // DUST-ROPES (dust.x): the spikes carry no dust of their own -- only motion (cs_forces); the body brings the dust
        // (DUST-ROPES-2: WGR_FIRE_DUST_KEEP_PARCELS, dust2.z, keeps that share of it; 0 = faded as before)
        if (S.dust.x > 0.0) { dustMade = dustMade * (1.0 - min(S.dust.x, 1.0) * (1.0 - clamp(S.dust2.z, 0.0, 1.0))); }
        sourceProducts.x = sourceProducts.x + dustMade;
    }
    // FIRE-SOURCE-PATCHY burst (WGR_FIRE_SOURCE_BURST, janga.z, 0..1): Grid3D_Gas_Explosion spawns all its source
    // particles in the first frame, living 0.1-0.17 s, their speed proportional to the distance from the middle. Here
    // in the grid, no particles: for the first ~0.1 s the charge sphere lights its cells in many small grains (~0.3
    // radii, about half the volume) with flame, 3x the charge's smoke and heat rate and the expansion that the radial
    // velocity v = burstSpeed * r / R needs (div = 3 burstSpeed / R), so the projection lets it blow out (cs_forces
    // sets that velocity). Then the charge and the parcels as before.
    var burstX = 0.0;
    let benv = burstEnvelope();
    if (benv > 0.0) {
        let rb = max(S.emitter.w, 0.03);
        let rel = (p - S.emitter.xyz) / rb;
        let rr = length(rel);
        if (rr < 1.0) {
            let qg = rel / 0.3 + vec3<f32>(S.step.z * 0.53 + 3.1, 19.7, S.step.z * 0.29 + 7.7);
            let grain = smoothstep(0.4, 0.7, vnoise(qg));
            let wb = (1.0 - smoothstep(0.3, 1.0, rr)) * grain * benv;
            if (wb > 0.0) {
                var mB = 1.0;
                if (patchyOn) {
                    mB = sourcePatch(rel);
                    srcW = srcW + wb;
                    srcM = srcM + wb * mB;
                }
                lifetime = max(lifetime, wb);
                lit = true;
                sourceProducts = sourceProducts + vec2<f32>(S.emit.z, S.emit.y) * (3.0 * wb * mB * dt);
                burstX = wb * 3.0 * burstSpeed() / rb;
            }
        }
    }
    // E3 (WGR_FIRE_COMBUST, combust.x > 0): the combustion recipe of NVIDIA Flow (BSD-3, (c) NVIDIA
    // Corporation; formula only, no code): burn = burnPerTemp * max(temp - ignitionTemp, 0), fuel -=
    // fuelPerBurn * burn, and the burn makes the heat, the smoke and the expansion (tempPerBurn,
    // smokePerBurn, divergencePerBurn). Here the flame lifetime is the fuel and the authored ramps are what
    // a unit of it gives (so the totals per unit of fuel do not change, only when and where they come):
    // without E3 the fuel burns down at 1/life everywhere; with it at 1/life times burnPerTemp (heat -
    // ignition), capped -- a hot core flashes off quickly, cooler tongues burn on slowly. Flow's fuel below
    // the ignition heat waits invisible; ours is what the march draws as flame, so cold fuel is quenched
    // instead (goes out at combust.w per second, making only its soot), lest cold gas glow.
    var burnF = 1.0;
    var quenchF = 0.0;
    if (S.combust.x > 0.0) {
        let ign = S.combust.y;
        var heatNow = transported.y + max(sourceProducts.y, 0.0);
        // a lit bed, charge or parcel brings its own flame (Flow's emitters set temperature with the fuel)
        if (lit) { heatNow = max(heatNow, ign + 1.0 / S.combust.x); }
        let burn = S.combust.x * max(heatNow - ign, 0.0);
        burnF = min(burn, S.combust.z);
        quenchF = S.combust.w * (1.0 - min(burn, 1.0));
    }
    // evaluateFlame: one step of lifetime, and what the flame produces over it
    var products = vec3<f32>(0.0);
    let before = clamp(lifetime, 0.0, 1.0 + max(S.light.w, 0.0));
    var after = 0.0;
    if (before > 0.0) {
        let life = S.flame.x;
        let burnt = max(0.0, before - dt / life * burnF);
        after = max(0.0, burnt - quenchF * dt);
        // (a FIRE-POCKETS parcel above 1 makes nothing until it is down to 1)
        let a1 = min(burnt, 1.0);
        let b1 = min(before, 1.0);
        products = vec3<f32>(S.flame.y * life * rampIntegral(0u, a1, b1),
                             S.flame.z * life * rampIntegral(1u, a1, b1),
                             S.flame.w * life * rampIntegral(2u, a1, b1) / dt);
        // E3: quenched fuel goes out unburnt -- no heat, no expansion, only the soot its stretch of life holds
        if (after < burnt) {
            products.x = products.x + S.flame.y * life * rampIntegral(0u, min(after, 1.0), a1);
        }
    }
    // FIRE-SOURCE-PATCHY: where a source lit the gas this step, its flame's soot and heat by the source's factor (the
    // template's density = temperature: the same n for both; the expansion is left alone)
    if (patchyOn && lit && srcW > 0.0) {
        let m = srcM / srcW;
        products.x = products.x * m;
        products.y = products.y * m;
    }
    if (burstX > 0.0) { products.z = products.z + burstX; }
    var losses = vec2<f32>(S.losses.y, S.losses.x); // smoke dissipation, heat cooling
    // FIRE-JANGA-2 plume body (WGR_FIRE_PLUME_BODY, janga.x, 0..2, a blast's box only): the soot thins more slowly --
    // the dissipation divided by 1 + 1.5 x the value at the soot's share of the cell (the grey wall dust as before),
    // so the column keeps a dense, dark body for seconds instead of fraying into thin veils (2: a quarter of the rate)
    if (S.janga.x > 0.0) {
        let soot = 1.0 - clamp(transported.w / max(transported.x, 1e-4), 0.0, 1.0);
        losses.x = losses.x / (1.0 + 1.5 * min(S.janga.x, 2.0) * soot);
    }
    // PLUME-EPIC smoke decay (WGR_FIRE_SMOKE_DECAY, epic.y, 1 = as before): a factor on the smoke's dissipation after the
    // plume body's -- Epic's 0.1/s against our 0.1125/s for pure soot at PLUME_BODY 2 is 0.9; < 1 holds longer
    if (S.epic2.w > 0.5 && S.epic.y != 1.0) { losses.x = losses.x * max(S.epic.y, 0.0); }
    var dh = transported.xy * exp(-losses * dt) + (sourceProducts + products.xy) * exp(-losses * dt * 0.5);
    // FIRE-JANGA heat-to-smoke (WGR_FIRE_HEAT_SMOKE, couple.z, 0..2; the P0-5 remainder of the VFX audit): the heat the
    // gas loses as it cools this step comes out as soot -- 0.25 units of smoke per unit of heat at 1 -- so the hot
    // fireball leaves a dark body of smoke behind it where it cooled, instead of only the soot its flame ramps made.
    // Black (it adds nothing to the grey share), thinned by the box's own dissipation like any smoke.
    var heatSmoke = 0.0;
    if (S.couple.z > 0.0) {
        let lost = max(transported.y, 0.0) * (1.0 - exp(-losses.y * dt));
        heatSmoke = S.couple.z * 0.25 * lost;
        dh.x = dh.x + heatSmoke;
    }
    // DUST-SETTLE (WGR_FIRE_DUST_SETTLE, dust.y, 0..1; the template's dust: dissipation 0.25/s, no subtracted term): the
    // grey dust share thins at mix(box rate, 0.25/s, value) -- an explosion's dust hangs longer than its soot (0.45/s)
    var dustKeep = exp(-losses.x * dt);
    if (S.dust.y > 0.0) {
        dustKeep = exp(-mix(losses.x, 0.25, min(S.dust.y, 1.0)) * dt);
        let wd = clamp(transported.w, 0.0, max(transported.x, 0.0));
        dh.x = dh.x + wd * (dustKeep - exp(-losses.x * dt));
    }
    // FIRE-002: the grey share of the smoke, a tracer carried in .w (fuel is not used here): the
    // smoke made this step is grey by a share that drifts in patches through the source and in
    // time, so a wreck's plume comes out black and grey by turns
    var greyNow = 0.0;
    if (S.tint.x > 0.0 || S.tint.y > 0.0) {
        let tg = S.step.y;
        let qg = (p - S.emitter.xyz) / max(S.emitter.w, 0.3) * 0.7 + vec3<f32>(S.step.z, -tg * 0.8, tg * 0.23);
        greyNow = clamp(S.tint.x + S.tint.y * (vnoise(qg) - 0.5) * 2.0, 0.0, 1.0);
    }
    // (E4 can pull a source cell's smoke down: only smoke made counts toward the grey share)
    let made = (max(sourceProducts.x, 0.0) + products.x) * exp(-losses.x * dt * 0.5);
    // FIRE-SPIKES: the parcels' dust is grey whatever the flame's soot is
    var greyW = transported.w * exp(-losses.x * dt) + made * greyNow + dustMade * exp(-losses.x * dt * 0.5) * (1.0 - greyNow) * 0.85;
    if (S.dust.y > 0.0) { greyW = greyW + transported.w * (dustKeep - exp(-losses.x * dt)); }
    // SMOKE-120-GREY (WGR_FIRE_BIG_SMOKE_GREY; a big blast's tint.x > 0): the heat-to-smoke soot comes out grey by the
    // same share as the flame's (greyNow 0 -- every box but a big blast with the switch on -- adds nothing)
    greyW = greyW + heatSmoke * greyNow;
    // DUST-ROPES body (WGR_FIRE_DUST_ROPES, dust.x, 0..1): the template's body -- a flat disc on the charge, alive 0.13-0.17 s
    // (4-5 frames), moving at (position - centre) x k, so at age t it is the start disc stretched by 1 + k t. It carries
    // the dust: 5 n^5 x density scale 0.1 (n a patch noise on 0.2..1 over the start position), into the grid by MAXIMUM, not
    // added -- the cell is raised to the target and the raise is grey dust. No heat. The spikes (cs_forces) then pull the
    // dust out into ropes.
    if (S.dust.x > 0.0 && S.extra.x > 0.5 && S.step.y < 0.17) {
        let age = S.step.y;
        let rb = ropeR();
        let k = ropeRimSpeed() / rb;
        let rel0 = (p - S.emitter.xyz) / (1.0 + k * age);
        let dd = length(rel0 / vec3<f32>(rb, ropeThick(), rb));
        if (dd < 1.0) {
            let q = rel0 / (0.25 * rb) + vec3<f32>(S.step.z * 0.43 + 13.0, 3.1, S.step.z * 0.71 + 29.0);
            let n = 0.2 + 0.8 * clamp((vnoise(q) - 0.5) * 1.8 + 0.5, 0.0, 1.0);
            let lifeB = 0.13 + 0.04 * vnoise(q * 0.7 + vec3<f32>(5.3, 17.1, 2.9));
            if (age < lifeB) {
                let n2 = n * n;
                // DUST-ROPES-2: x WGR_FIRE_DUST_BODY_GAIN (dust.w, default 1)
                let tgt = min(S.dust.x, 1.0) * dustUnit() * 0.1 * 5.0 * n2 * n2 * n * (1.0 - smoothstep(0.7, 1.0, dd)) * S.dust.w;
                let base = max(dh.x, 0.0);
                if (tgt > base) {
                    greyW = max(greyW, 0.0) + (tgt - base);
                    dh.x = tgt;
                }
            }
        }
    }
    // DUST-ROPES-2 rope dust (WGR_FIRE_DUST_ROPE_DUST, dust2.y, 0..1, 0 = off): the spikes lay their own dust along the
    // path they covered this step (the segment from the last step's point to this one, so a fast spike leaves a
    // line, not dots) -- that share of the body's densest dust (0.5 template units), by maximum like the body. For when
    // the motion alone does not draw the body's dust out into visible ropes.
    if (S.dust.x > 0.0 && S.dust2.y > 0.0 && S.extra.x > 0.5 && S.step.y < 0.2) {
        let age = S.step.y;
        let seed = u32(S.step.z * 10.0);
        var wMax = 0.0;
        for (var j = 0u; j < 50u; j++) {
            let sp = ropeSpike(j, seed);
            if (age > sp.life) { continue; }
            let a = spikeAt(sp, max(age - dt, 0.0));
            let ab = spikeAt(sp, age) - a;
            let h = clamp(dot(p - a, ab) / max(dot(ab, ab), 1e-8), 0.0, 1.0);
            let d = length(p - a - ab * h);
            wMax = max(wMax, 1.0 - smoothstep(0.5, 1.0, d / sp.rk));
        }
        if (wMax > 0.0) {
            let tgt = min(S.dust.x, 1.0) * dustUnit() * 0.5 * S.dust.w * min(S.dust2.y, 1.0) * wMax;
            let base = max(dh.x, 0.0);
            if (tgt > base) {
                greyW = max(greyW, 0.0) + (tgt - base);
                dh.x = tgt;
            }
        }
    }
    // PLUME-EPIC smoke subtraction (WGR_FIRE_SMOKE_SUB, epic2.y, units/s, 0 = off): Epic's constant density subtraction --
    // a fixed amount off the smoke each second (0.01 Epic density = 0.02 of ours), the grey share in proportion, so the
    // thin veils at the edge go and the dense body keeps: a clear edge
    if (S.epic2.w > 0.5 && S.epic2.y > 0.0 && dh.x > 0.0) {
        let keepS = max(dh.x - S.epic2.y * dt, 0.0) / dh.x;
        dh.x = dh.x * keepS;
        greyW = greyW * keepS;
    }
    if (solidCell(id)) {
        // nothing lives inside a wall, a roof or the ground
        textureStore(outRgba, id, vec4<f32>(0.0));
        textureStore(outR, id, vec4<f32>(0.0));
        return;
    }
    textureStore(outRgba, id, vec4<f32>(max(dh, vec2<f32>(0.0)), after, clamp(greyW, 0.0, max(dh.x, 0.0))));
    textureStore(outR, id, vec4<f32>(products.z, 0.0, 0.0, 0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_curl(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let h = 0.5 / S.origin_cell.w;
    let vxp = velCell(id + vec3<i32>(1, 0, 0)); let vxm = velCell(id - vec3<i32>(1, 0, 0));
    let vyp = velCell(id + vec3<i32>(0, 1, 0)); let vym = velCell(id - vec3<i32>(0, 1, 0));
    let vzp = velCell(id + vec3<i32>(0, 0, 1)); let vzm = velCell(id - vec3<i32>(0, 0, 1));
    let c = vec3<f32>((vyp.z - vym.z) - (vzp.y - vzm.y),
                      (vzp.x - vzm.x) - (vxp.z - vxm.z),
                      (vxp.y - vxm.y) - (vyp.x - vym.x)) * h;
    textureStore(outRgba, id, vec4<f32>(c, length(c)));
}

// curl-noise.wgsl: the turbulence field, evaluated directly instead of baked into a texture
fn nhash(p: vec3<f32>) -> f32 {
    var v = (bitcast<vec3<u32>>(vec3<i32>(p)) & vec3<u32>(15u)) * 1664525u + 1013904223u;
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    v ^= v >> vec3<u32>(16u);
    v.x += v.y * v.z;
    v.y += v.z * v.x;
    v.z += v.x * v.y;
    return f32(v.x >> 8u) / 16777216.0;
}
// smooth value noise in 0..1 (from the same hash as the curl noise)
fn vnoise(p: vec3<f32>) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let s = f * f * (3.0 - 2.0 * f);
    let a = mix(mix(nhash(i), nhash(i + vec3<f32>(1.0, 0.0, 0.0)), s.x),
                mix(nhash(i + vec3<f32>(0.0, 1.0, 0.0)), nhash(i + vec3<f32>(1.0, 1.0, 0.0)), s.x), s.y);
    let b = mix(mix(nhash(i + vec3<f32>(0.0, 0.0, 1.0)), nhash(i + vec3<f32>(1.0, 0.0, 1.0)), s.x),
                mix(nhash(i + vec3<f32>(0.0, 1.0, 1.0)), nhash(i + vec3<f32>(1.0, 1.0, 1.0)), s.x), s.y);
    return mix(a, b, s.z);
}

fn noiseGradient(p: vec3<f32>) -> vec3<f32> {
    let i = floor(p);
    let f = fract(p);
    let s = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    let ds = 30.0 * f * f * (f - 1.0) * (f - 1.0);
    let a = nhash(i);
    let b = nhash(i + vec3<f32>(1.0, 0.0, 0.0));
    let c = nhash(i + vec3<f32>(0.0, 1.0, 0.0));
    let d = nhash(i + vec3<f32>(1.0, 1.0, 0.0));
    let e = nhash(i + vec3<f32>(0.0, 0.0, 1.0));
    let f1 = nhash(i + vec3<f32>(1.0, 0.0, 1.0));
    let g = nhash(i + vec3<f32>(0.0, 1.0, 1.0));
    let h = nhash(i + vec3<f32>(1.0, 1.0, 1.0));
    return vec3<f32>(
        mix(mix(b - a, d - c, s.y), mix(f1 - e, h - g, s.y), s.z),
        mix(mix(c - a, d - b, s.x), mix(g - e, h - f1, s.x), s.z),
        mix(mix(e - a, f1 - b, s.x), mix(g - c, h - d, s.x), s.y)) * ds;
}
fn curlNoise(q: vec3<f32>) -> vec3<f32> {
    let p = q - floor(q / 16.0) * 16.0;
    let dx = noiseGradient(p);
    let dy = noiseGradient(p + vec3<f32>(7.1, 3.7, 11.3));
    let dz = noiseGradient(p + vec3<f32>(5.2, 7.9, 9.5));
    return vec3<f32>(dz.y - dy.z, dx.z - dz.x, dy.x - dx.y);
}

// fluid-forces.wgsl centerForce + applyForces, at cell centres
@compute @workgroup_size(4, 4, 4)
fn cs_forces(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let dt = S.step.x;
    let h = S.origin_cell.w;
    let p = centre(id);
    let f = textureLoad(fieldsIn, id, 0);
    var force = vec3<f32>(0.0, S.motion.x * f.y - S.motion.y * f.x, 0.0);
    // FIRE-JANGA plume (WGR_FIRE_PLUME, couple.w, 0..3): the blast's smoke goes on rising as a column with a body -- an
    // extra lift from the heat it still holds (half the box's buoyancy per unit at 1) and from its soot (0.9 per unit:
    // at 1 it outweighs the soot's own weight of 0.6, so the cooled smoke climbs instead of curling down round the
    // ball). Where the gas is hot the turbulence below grows with it too.
    var plumeTurb = 1.0;
    if (S.couple.w > 0.0) {
        force.y = force.y + S.couple.w * (0.5 * S.motion.x * max(f.y, 0.0) + 0.9 * max(f.x, 0.0));
        plumeTurb = 1.0 + 0.5 * S.couple.w * max(f.y, 0.0) / (max(f.y, 0.0) + 1.0);
        // DUST-SETTLE (dust.y): the grey dust is no hot soot -- the plume does not lift it
        if (S.dust.y > 0.0) { force.y = force.y - min(S.dust.y, 1.0) * S.couple.w * 0.9 * clamp(f.w, 0.0, max(f.x, 0.0)); }
    }
    // DUST-SETTLE (WGR_FIRE_DUST_SETTLE, dust.y, 0..1): the template's density buoyancy +0.1 -- the dust sinks a little,
    // 0.1 x 9.81 m/s^2 per unit of template density (dustUnit() of ours), at most one unit
    var dustS = 0.0;
    if (S.dust.y > 0.0) {
        dustS = min(S.dust.y, 1.0) * clamp(f.w / max(f.x, 1e-4), 0.0, 1.0);
        force.y = force.y - min(S.dust.y, 1.0) * 0.981 * min(max(f.w, 0.0) / dustUnit(), 1.0);
    }
    // PLUME-EPIC smoke rise (WGR_FIRE_SMOKE_RISE, epic2.x, 1 = as before): a factor on the smoke's own net vertical force --
    // its weight (motion.y) and the FIRE-JANGA plume's soot lift (0.9 couple.w); Epic's density buoyancy 0 is 0 here: cold
    // smoke neither climbs nor sinks by itself, only the heat lifts it
    if (S.epic2.w > 0.5 && S.epic2.x != 1.0) {
        var smokeNet = -S.motion.y * f.x;
        if (S.couple.w > 0.0) { smokeNet = smokeNet + S.couple.w * 0.9 * max(f.x, 0.0); }
        force.y = force.y + (S.epic2.x - 1.0) * smokeNet;
    }
    // FIRE-JANGA-2 plume body (janga.x, 0..2, a blast's box only): the small-scale stirring is the heat's -- in the
    // cool, dense soot it is damped (2: to a fifth for cold soot of 0.5 and more; the confinement by half as much),
    // where the gas is hot it stays (heat 1: half the damping, 3: a quarter); and the cooled soot above the charge
    // is drawn gently toward the column's axis (up to 0.35 x the value m/s^2), so it rises as one body, not as strands
    var bodyTurb = 1.0;
    if (S.janga.x > 0.0) {
        let b = min(S.janga.x, 2.0);
        let hN = max(f.y, 0.0) / (max(f.y, 0.0) + 1.0);
        let cold = smoothstep(0.05, 0.5, max(f.x, 0.0)) * (1.0 - hN);
        bodyTurb = 1.0 - 0.4 * b * cold;
        let off = p.xz - S.emitter.xz;
        let dist = length(off);
        let above = smoothstep(S.emitter.y, S.emitter.y + 2.0 * S.emitter.w, p.y);
        let outer = smoothstep(0.5 * S.emitter.w, 2.0 * S.emitter.w, dist);
        let pull = 0.35 * b * cold * above * outer / max(dist, 1e-3);
        force.x = force.x - pull * off.x;
        force.z = force.z - pull * off.y;
    }
    if (S.motion.w != 0.0) {
        let c = textureLoad(auxIn, id, 0).xyz;
        let eta = vec3<f32>(curlMag(id + vec3<i32>(1, 0, 0)) - curlMag(id - vec3<i32>(1, 0, 0)),
                            curlMag(id + vec3<i32>(0, 1, 0)) - curlMag(id - vec3<i32>(0, 1, 0)),
                            curlMag(id + vec3<i32>(0, 0, 1)) - curlMag(id - vec3<i32>(0, 0, 1)));
        var conf = 1.0;
        if (S.janga.x > 0.0) { conf = 0.5 + 0.5 * bodyTurb; }
        // PLUME-EPIC vorticity (WGR_FIRE_VORT, epic.x, 0 = off): Epic's eps (2.5) in place of the box's, the same
        // Fedkiw form eps h (N x omega) -- dimensionless, so taken over as is -- and not halved in the cold soot
        var eps = S.motion.w;
        if (S.epic2.w > 0.5 && S.epic.x > 0.0) {
            eps = S.epic.x;
            conf = 1.0;
        }
        force += cross(eta / (length(eta) + 0.0001), c) * eps * h * conf;
    }
    if (S.losses.z != 0.0) {
        // force-fields.wgsl turbulence: two octaves, drifting with time
        let t = S.step.y;
        let q = p * S.losses.w * 0.65 + vec3<f32>(S.step.z + t * 0.6, -t * 0.42, S.step.z * 0.25 + t * 0.15);
        // FIRE-TURB-MASK (ue-vfx-quellcode-analyse.md 2.2, 2026-11-24): the turbulence only stirs where there is gas --
        // smoke or heat -- so the clear air around a blast is not churned into currents that later tear the cloud's
        // edge apart from outside; inside the gas it works at full strength. A soft ramp, never a hard cut.
        let gas = max(f.x, f.y);
        var mask = select(1.0, smoothstep(0.02, 0.12, gas), S.extra.w > 0.0);
        // PLUME-EPIC hot mask and gain (WGR_FIRE_TURB_HOTMASK, epic.z, heat units, 0 = off; WGR_FIRE_TURB_GAIN, epic2.z, 1):
        // Epic stirs only where the temperature is above 0.1-0.15 (x 2.1 = our heat 0.21-0.31), at 25 m/s^2
        if (S.epic2.w > 0.5 && (S.epic.z > 0.0 || S.epic2.z != 1.0)) {
            var hot = 1.0;
            if (S.epic.z > 0.0) { hot = smoothstep(S.epic.z, 1.5 * S.epic.z, max(f.y, 0.0)); }
            mask = mask * hot * max(S.epic2.z, 0.0);
        }
        // TURB-SKIP (janga.w, WGR_FIRE_TURB_SKIP): where the mask is exactly 0 every term below is a noise times 0 -- +-0 added to the
        // force, so not evaluating the two curl-noise octaves leaves every bit as it was (clear air round a blast is most of the box)
        if (mask != 0.0 || S.janga.w < 0.5) {
        if (S.dust.y > 0.0) {
            // DUST-SETTLE: in the dust the turbulence only where it is dense (template mask on density, ramp 0.1-0.2) and
            // by the local speed (velocity-based: full from 2 m/s), its small octave weak (0.15 instead of 0.45); the
            // soot keeps the box's turbulence -- weighted by the dust share of the cell
            let vNow = length(textureLoad(velIn, id, 0).xyz);
            let dustT = smoothstep(0.1, 0.2, max(f.w, 0.0) / dustUnit()) * clamp(vNow / 2.0, 0.0, 1.0);
            let tf = mix(1.0, dustT, dustS);
            let oct2 = mix(0.45, 0.15, dustS);
            force += (curlNoise(q) + oct2 * curlNoise(q * 2.03 + vec3<f32>(13.7, 5.3, 19.1))) * S.losses.z * (mask * plumeTurb * bodyTurb * tf);
        } else {
            force += (curlNoise(q) + 0.45 * curlNoise(q * 2.03 + vec3<f32>(13.7, 5.3, 19.1))) * S.losses.z * (mask * plumeTurb * bodyTurb);
        }
        }
    }
    // PLUME-EPIC small surface turbulence (WGR_FIRE_TURB_SMALL, epic.w, m/s^2, 0 = off): Epic's small-scale turbulence
    // (100 cm/s^2 = 1 m/s^2; DustExplosion 0.5, steered by density) as one curl-noise octave of 4 cells a feature, only
    // at the smoke's surface -- where smoke is and its gradient is steep against its own density -- so the fine eddies
    // sit on the skin of the lobes instead of churning their inside
    if (S.epic2.w > 0.5 && S.epic.w > 0.0) {
        let rho = max(f.x, 0.0);
        let gS = 0.5 * vec3<f32>(smokeCell(id + vec3<i32>(1, 0, 0)) - smokeCell(id - vec3<i32>(1, 0, 0)),
                                 smokeCell(id + vec3<i32>(0, 1, 0)) - smokeCell(id - vec3<i32>(0, 1, 0)),
                                 smokeCell(id + vec3<i32>(0, 0, 1)) - smokeCell(id - vec3<i32>(0, 0, 1)));
        let surf = smoothstep(0.01, 0.08, rho) * clamp(2.0 * length(gS) / (rho + 0.05), 0.0, 1.0);
        if (surf > 0.0) {
            let ts = S.step.y;
            let qs = (p - S.origin_cell.xyz) / (4.0 * h) + vec3<f32>(S.step.z * 0.7 + ts * 1.3, -ts * 0.9, ts * 0.7 + 3.1);
            force += curlNoise(qs) * (S.epic.w * surf);
        }
    }
    var v = textureLoad(velIn, id, 0).xyz * exp(-S.motion.z * dt) + dt * force;
    // DUST-SETTLE: the template's velocity dissipation 0.2/s, where the dust is
    if (S.dust.y > 0.0) { v = v * exp(-0.2 * dustS * dt); }
    // the wind carries the gas (OP: a relaxation toward the wind, Fire Pro: a constant push), with
    // the ground's boundary layer: weak at the bed, full a few bed radii up, so a flame leans from a
    // base that stays on its fuel instead of being blown off it
    let bedBase = S.emitter.y - 0.45 * S.emitter.w;
    let layer = clamp(sqrt(max(p.y - bedBase, 0.0) / (3.0 * S.emitter.w + 1.0)), 0.2, 1.0);
    let windV = vec3<f32>(S.wind.x * S.extra.y * layer, v.y, S.wind.z * S.extra.y * layer);
    v = mix(v, windV, 1.0 - exp(-S.wind.w * layer * dt));
    // FIRE-002: a bursting charge blows outward (Fire Pro's burst outwardSpeed), while it bursts
    if (S.extra.w > 0.0) {
        let dq = (p - S.emitter.xyz) / max(S.emitter.w, 0.03);
        let rq = length(dq);
        if (rq < 1.6) {
            let w = 1.0 - smoothstep(0.6, 1.6, rq);
            var outward = (p - S.emitter.xyz) / max(length(p - S.emitter.xyz), 1e-3);
            var speed = S.extra.w;
            if (S.tint.w > 0.5) {
                // BOOM-001: a ground burst throws its earth UP and out in a crown of jets: steep
                // in the middle, flatter towards the rim, a skirt along the ground at its foot;
                // the speed varies round the crown so it breaks into separate spikes of soil
                let a = atan2(dq.z, dq.x);
                let seed = S.step.z;
                let jets = abs(sin(a * 3.5 + seed) * sin(a * 2.3 + seed * 1.7 + 1.3));
                let up = 1.6 + 1.2 * jets - 0.9 * smoothstep(0.4, 1.4, length(dq.xz));
                outward = normalize(vec3<f32>(dq.x, max(dq.y, 0.0) + up, dq.z));
                speed = S.extra.w * (0.3 + 1.1 * pow(jets, 1.2));
                // the central column goes straight up, fastest of all
                let core = 1.0 - smoothstep(0.2, 0.4, length(dq.xz));
                outward = normalize(mix(outward, vec3<f32>(0.0, 1.0, 0.0), core));
                speed = mix(speed, S.extra.w * 1.3, core);
                // the skirt: what starts at ground level runs out along it
                if (dq.y < 0.15) {
                    outward = normalize(vec3<f32>(dq.x, 0.25, dq.z));
                    speed = S.extra.w * 0.45;
                }
            }
            // a charge's kick is near-instant for thrown earth (12/s eased the jets in over ~10
            // steps, and the burst was over before they reached speed)
            let kick = select(12.0, 90.0, S.tint.w > 0.5);
            v = mix(v, outward * speed, 1.0 - exp(-kick * w * dt));
        }
    }
    // FIRE-SOURCE-PATCHY burst (janga.z): for the first ~0.1 s the charge's gas is kicked outward at a speed
    // proportional to its distance from the centre (burstSpeed at the rim), hard (40/s)
    let benv = burstEnvelope();
    if (benv > 0.0) {
        let rel = p - S.emitter.xyz;
        let rb = max(S.emitter.w, 0.03);
        let rr = length(rel) / rb;
        if (rr < 1.2) {
            let wv = (1.0 - smoothstep(0.6, 1.2, rr)) * benv;
            v = mix(v, rel * (burstSpeed() / rb), 1.0 - exp(-40.0 * wv * dt));
        }
    }
    // DUST-ROPES spikes (WGR_FIRE_DUST_ROPES, dust.x, 0..1): the template's 50 spike groups, spawned with the body in the
    // first frame from start points on the same flat disc, each a tight bundle (0.05-0.5 % of the charge -- here at least
    // 1.5 cells, the grid's own rope width), 0.8-1.05 x the body's speed at their start ((start - centre) x k plus a noise
    // vector), alive like the body plus 0-0.025 s. They carry no dust: only their velocity goes into the grid, ADDITIVELY
    // (velocity scale 30, per second), never beyond the spike's own speed along its line. Evaluated on their straight
    // paths (no buffer, 50 checks per cell for the first 0.2 s only); the body's dust they cross is drawn out in ropes.
    if (S.dust.x > 0.0 && S.extra.x > 0.5 && S.step.y < 0.2) {
        let age = S.step.y;
        let seed = u32(S.step.z * 10.0);
        for (var j = 0u; j < 50u; j++) {
            // (DUST-ROPES-2: the spike's numbers in ropeSpike, the same arithmetic; its width floor WGR_FIRE_DUST_ROPE_WIDTH)
            let spk = ropeSpike(j, seed);
            if (age > spk.life) { continue; }
            let velS = spk.vel;
            let at = spikeAt(spk, age);
            let ws = 1.0 - smoothstep(0.5, 1.0, length(p - at) / spk.rk);
            if (ws <= 0.0) { continue; }
            let sp = length(velS);
            if (sp < 1e-3) { continue; }
            let dirS = velS / sp;
            let add = min(30.0 * dt * ws * sp * min(S.dust.x, 1.0), max(sp - dot(v, dirS), 0.0));
            v = v + dirS * add;
        }
    }
    // the source's own velocity (sourceVelocity): a rise out of the bed
    // BOOM-001: a burst (extra.w > 0) blows from a near-round charge, not a flat bed: a flattened
    // emitter made the fireball a lens
    // (a ground burst's thrown earth, tint.w: a tall column of soil, ~3 radii high)
    let flat = select(0.45, select(0.9, 3.2, S.tint.w > 0.5), S.extra.w > 0.0);
    let d = (p - S.emitter.xyz) / max(vec3<f32>(S.emitter.w, S.emitter.w * flat, S.emitter.w), vec3<f32>(0.03));
    let r = length(d);
    if (r < 1.0 && S.emit.w > 0.0) {
        let w = 1.0 - smoothstep(0.5, 1.0, r);
        // (E4, WGR_FIRE_COUPLE_VEL: the coupling rate of the rise, Flow's coupleRateVelocity; 0 keeps 8/s)
        let vc = select(8.0, S.couple.y, S.couple.y > 0.0);
        v.y = mix(v.y, S.emit.w, 1.0 - exp(-vc * w * dt * S.emit.x));
    }
    if (id.y == 0 && S.dims.w == 1u) { v.y = max(v.y, 0.0); }
    textureStore(outRgba, id, vec4<f32>(enforce(id, v), 0.0));
}

// computeDivergence: the right-hand side h^2 (div - expansion)
@compute @workgroup_size(4, 4, 4)
fn cs_divergence(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let h = S.origin_cell.w;
    var vym = velCell(id - vec3<i32>(0, 1, 0));
    if (id.y == 0 && S.dims.w == 1u) { vym = vec3<f32>(0.0); }
    let div = (velCell(id + vec3<i32>(1, 0, 0)).x - velCell(id - vec3<i32>(1, 0, 0)).x
             + velCell(id + vec3<i32>(0, 1, 0)).y - vym.y
             + velCell(id + vec3<i32>(0, 0, 1)).z - velCell(id - vec3<i32>(0, 0, 1)).z) / (2.0 * h);
    let expansion = textureLoad(dIn, id, 0).x;
    textureStore(outR, id, vec4<f32>(h * h * (div - expansion), 0.0, 0.0, 0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_jacobi(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let here = textureLoad(pIn, id, 0).x;
    let sum = pCell(id + vec3<i32>(1, 0, 0), here) + pCell(id - vec3<i32>(1, 0, 0), here)
            + pCell(id + vec3<i32>(0, 1, 0), here) + pCell(id - vec3<i32>(0, 1, 0), here)
            + pCell(id + vec3<i32>(0, 0, 1), here) + pCell(id - vec3<i32>(0, 0, 1), here);
    var rhs = textureLoad(dIn, id, 0).x;
    if (solidCell(id)) { rhs = 0.0; }
    // weighted Jacobi (Fire Pro's smoother weight 2/3 was for the multigrid; plain here
    // converges faster per iteration on a warm start)
    textureStore(outR, id, vec4<f32>((sum - rhs) / 6.0, 0.0, 0.0, 0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_project(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let h = S.origin_cell.w;
    let here = textureLoad(pIn, id, 0).x;
    let grad = vec3<f32>(pCell(id + vec3<i32>(1, 0, 0), here) - pCell(id - vec3<i32>(1, 0, 0), here),
                         pCell(id + vec3<i32>(0, 1, 0), here) - pCell(id - vec3<i32>(0, 1, 0), here),
                         pCell(id + vec3<i32>(0, 0, 1), here) - pCell(id - vec3<i32>(0, 0, 1), here)) / (2.0 * h);
    // p solves lap(p) = div in world units (cs_jacobi with the h^2 right-hand side)
    var v = textureLoad(velIn, id, 0).xyz - grad;
    if (id.y == 0 && S.dims.w == 1u) { v.y = max(v.y, 0.0); }
    // keep the gas inside the box finite: a runaway cell would smear the whole field
    // (BOOM-001: thrown earth leaves at up to ~70 m/s -- at the gas's 25 m/s cap the dirt
    // burst never rose above ~8 m)
    let speed = length(v);
    let cap = select(25.0, 90.0, S.tint.w > 0.5);
    if (speed > cap) { v = v * (cap / speed); }
    textureStore(outRgba, id, vec4<f32>(enforce(id, v), 0.0));
}

// SIM-MASK (WGR_FIRE_SIM_MASK, default on): solidCell costs a cos, a sin and a height lookup, and the Jacobi sweep asked
// it seven times a cell, 24 sweeps a step, for an answer that does not change within the step. cs_solid_mask evaluates it
// once per cell and its six neighbours (bit 0 the cell, bits 1-6 +x -x +y -y +z -z, whether or not they lie in the box:
// enforce asked those too) into outRgba's x as an exact small integer; cs_jacobi_m and cs_project_m are cs_jacobi and
// cs_project with the questions answered from it (bound as auxIn) -- the same arithmetic in the same order, so the same bits.
@compute @workgroup_size(4, 4, 4)
fn cs_solid_mask(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    var m = 0u;
    if (solidCell(id)) { m = m | 1u; }
    if (solidCell(id + vec3<i32>(1, 0, 0))) { m = m | 2u; }
    if (solidCell(id - vec3<i32>(1, 0, 0))) { m = m | 4u; }
    if (solidCell(id + vec3<i32>(0, 1, 0))) { m = m | 8u; }
    if (solidCell(id - vec3<i32>(0, 1, 0))) { m = m | 16u; }
    if (solidCell(id + vec3<i32>(0, 0, 1))) { m = m | 32u; }
    if (solidCell(id - vec3<i32>(0, 0, 1))) { m = m | 64u; }
    textureStore(outRgba, id, vec4<f32>(f32(m), 0.0, 0.0, 0.0));
}

fn maskAt(id: vec3<i32>) -> u32 { return u32(textureLoad(auxIn, id, 0).x + 0.5); }

// pCell with the neighbour's solidity already known (`solid`)
fn pCellM(id: vec3<i32>, here: f32, solid: bool) -> f32 {
    if (id.y < 0 && S.dims.w == 1u) { return here; }
    if (!inside(id)) { return 0.0; }
    if (solid) { return here; }
    return textureLoad(pIn, id, 0).x;
}

@compute @workgroup_size(4, 4, 4)
fn cs_jacobi_m(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let m = maskAt(id);
    let here = textureLoad(pIn, id, 0).x;
    let sum = pCellM(id + vec3<i32>(1, 0, 0), here, (m & 2u) != 0u) + pCellM(id - vec3<i32>(1, 0, 0), here, (m & 4u) != 0u)
            + pCellM(id + vec3<i32>(0, 1, 0), here, (m & 8u) != 0u) + pCellM(id - vec3<i32>(0, 1, 0), here, (m & 16u) != 0u)
            + pCellM(id + vec3<i32>(0, 0, 1), here, (m & 32u) != 0u) + pCellM(id - vec3<i32>(0, 0, 1), here, (m & 64u) != 0u);
    var rhs = textureLoad(dIn, id, 0).x;
    if ((m & 1u) != 0u) { rhs = 0.0; }
    textureStore(outR, id, vec4<f32>((sum - rhs) / 6.0, 0.0, 0.0, 0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_project_m(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (!inside(id)) { return; }
    let m = maskAt(id);
    let h = S.origin_cell.w;
    let here = textureLoad(pIn, id, 0).x;
    let grad = vec3<f32>(pCellM(id + vec3<i32>(1, 0, 0), here, (m & 2u) != 0u) - pCellM(id - vec3<i32>(1, 0, 0), here, (m & 4u) != 0u),
                         pCellM(id + vec3<i32>(0, 1, 0), here, (m & 8u) != 0u) - pCellM(id - vec3<i32>(0, 1, 0), here, (m & 16u) != 0u),
                         pCellM(id + vec3<i32>(0, 0, 1), here, (m & 32u) != 0u) - pCellM(id - vec3<i32>(0, 0, 1), here, (m & 64u) != 0u)) / (2.0 * h);
    var v = textureLoad(velIn, id, 0).xyz - grad;
    if (id.y == 0 && S.dims.w == 1u) { v.y = max(v.y, 0.0); }
    let speed = length(v);
    let cap = select(25.0, 90.0, S.tint.w > 0.5);
    if (speed > cap) { v = v * (cap / speed); }
    // enforce(), its solid questions answered from the mask
    if ((m & 1u) != 0u) {
        v = vec3<f32>(0.0);
    } else {
        if (v.x > 0.0 && (m & 2u) != 0u) { v.x = 0.0; }
        if (v.x < 0.0 && (m & 4u) != 0u) { v.x = 0.0; }
        if (v.y > 0.0 && (m & 8u) != 0u) { v.y = 0.0; }
        if (v.y < 0.0 && (m & 16u) != 0u) { v.y = 0.0; }
        if (v.z > 0.0 && (m & 32u) != 0u) { v.z = 0.0; }
        if (v.z < 0.0 && (m & 64u) != 0u) { v.z = 0.0; }
    }
    textureStore(outRgba, id, vec4<f32>(v, 0.0));
}

// FIRE-MG (WGR_FIRE_MG=N): the pressure solve as N multigrid V-cycles instead of the 24 Jacobi
// iterations -- the scheme Fire Pro's solver used and procedural-fire (MIT, research/webgpu.md)
// measured: one V(2,2) cycle cuts the residual ~10x where 40 Jacobi sweeps reach ~0.67. Each kernel
// works on whichever level it is bound to: the level's size is its output texture's (the input's for
// the restriction's fine side), its cell size the box's scaled by the box/level width ratio. Same
// equation and boundaries as cs_jacobi: h^2-scaled right-hand side, zero pressure on the open sides
// and top, mirror at the ground and in solid cells (a coarse cell is solid if its centre is).
fn lvH(n: vec3<i32>) -> f32 { return S.origin_cell.w * f32(S.dims.x) / f32(n.x); }
fn lvSolid(id: vec3<i32>, n: vec3<i32>) -> bool {
    return solidAt(S.origin_cell.xyz + (vec3<f32>(id) + 0.5) * lvH(n));
}
fn lvP(id: vec3<i32>, here: f32, n: vec3<i32>) -> f32 {
    if (id.y < 0 && S.dims.w == 1u) { return here; }
    if (any(id < vec3<i32>(0)) || any(id >= n)) {
        // the open sides and top: the box's equation is zero one FINE cell outside (cs_jacobi's
        // ghost). A coarse level's ghost cell lies further out, so it extrapolates its edge value to
        // that same zero; a plain zero ghost put the boundary 2-8 cells too far out and the coarse
        // correction overshot until the cycles diverged (multigrid_pressure_cpu_mirror)
        let t = 0.5 + 0.5 * f32(n.x) / f32(S.dims.x);
        return here * (1.0 - 1.0 / t);
    }
    if (lvSolid(id, n)) { return here; }
    return textureLoad(pIn, id, 0).x;
}
fn lvSum(id: vec3<i32>, here: f32, n: vec3<i32>) -> f32 {
    return lvP(id + vec3<i32>(1, 0, 0), here, n) + lvP(id - vec3<i32>(1, 0, 0), here, n)
         + lvP(id + vec3<i32>(0, 1, 0), here, n) + lvP(id - vec3<i32>(0, 1, 0), here, n)
         + lvP(id + vec3<i32>(0, 0, 1), here, n) + lvP(id - vec3<i32>(0, 0, 1), here, n);
}

// damped Jacobi smoother (weight 6/7, the usual one for the 7-point Laplacian)
@compute @workgroup_size(4, 4, 4)
fn cs_mg_smooth(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    let n = vec3<i32>(textureDimensions(outR));
    if (any(id >= n)) { return; }
    let here = textureLoad(pIn, id, 0).x;
    var rhs = textureLoad(dIn, id, 0).x;
    if (lvSolid(id, n)) { rhs = 0.0; }
    let jac = (lvSum(id, here, n) - rhs) / 6.0;
    textureStore(outR, id, vec4<f32>(here + 0.857142857 * (jac - here), 0.0, 0.0, 0.0));
}

// residual of the h^2-scaled equation: rhs - (sum - 6 p)
@compute @workgroup_size(4, 4, 4)
fn cs_mg_residual(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    let n = vec3<i32>(textureDimensions(outR));
    if (any(id >= n)) { return; }
    var r = 0.0;
    if (!lvSolid(id, n)) {
        let here = textureLoad(pIn, id, 0).x;
        r = textureLoad(dIn, id, 0).x - (lvSum(id, here, n) - 6.0 * here);
    }
    textureStore(outR, id, vec4<f32>(r, 0.0, 0.0, 0.0));
}

// fine residual (dIn) -> coarse right-hand side (outR): the mean of the 8 children, x4 because the
// coarse equation is scaled by its own cell size squared, (2h)^2
@compute @workgroup_size(4, 4, 4)
fn cs_mg_restrict(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    let n = vec3<i32>(textureDimensions(outR));
    if (any(id >= n)) { return; }
    let nf = vec3<i32>(textureDimensions(dIn));
    var s = 0.0;
    for (var k = 0; k < 8; k++) {
        let c = min(id * 2 + vec3<i32>(k & 1, (k >> 1) & 1, (k >> 2) & 1), nf - 1);
        s += textureLoad(dIn, c, 0).x;
    }
    textureStore(outR, id, vec4<f32>(s * 0.5, 0.0, 0.0, 0.0));
}

@compute @workgroup_size(4, 4, 4)
fn cs_mg_zero(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    if (any(id >= vec3<i32>(textureDimensions(outR)))) { return; }
    textureStore(outR, id, vec4<f32>(0.0));
}

// fine value (pIn) + the coarse correction (dIn) interpolated trilinearly -> outR
@compute @workgroup_size(4, 4, 4)
fn cs_mg_prolong(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    let n = vec3<i32>(textureDimensions(outR));
    if (any(id >= n)) { return; }
    let nc = vec3<i32>(textureDimensions(dIn));
    let q = (vec3<f32>(id) + 0.5) * 0.5 - 0.5;
    let b = vec3<i32>(floor(q));
    let f = q - vec3<f32>(b);
    var e = 0.0;
    for (var k = 0; k < 8; k++) {
        let o = vec3<i32>(k & 1, (k >> 1) & 1, (k >> 2) & 1);
        let w = select(1.0 - f, f, vec3<bool>(o == vec3<i32>(1)));
        e += textureLoad(dIn, clamp(b + o, vec3<i32>(0), nc - 1), 0).x * w.x * w.y * w.z;
    }
    textureStore(outR, id, vec4<f32>(textureLoad(pIn, id, 0).x + e, 0.0, 0.0, 0.0));
}

// FIRE-LIGHT (WGR_FIRE_LIGHT=1): the light volume Fire Pro's renderer reads (lighting.wgsl
// incidentLight), at half the box's resolution, rebuilt after every step. Per texel: the smoke's
// optical depth toward the sun over the march's first 2 and all 6 widening taps (a flame's and a
// plume's self-shadow reach, fire_march.wgsl shadowAlong), over 4 taps straight up (the plume's sky
// shadow), and the flame glow arriving from six directions, Beer-attenuated (Fire Pro: six
// rotated directions, growing intervals). Raw smoke units: the march applies the box's density.
fn lightField(world: vec3<f32>) -> vec4<f32> {
    let q = uvw(world);
    if (any(q < vec3<f32>(0.0)) || any(q > vec3<f32>(1.0))) { return vec4<f32>(0.0); }
    // the march fades the field out at the box's sides and top; so does its light
    let side = min(min(q.x, 1.0 - q.x), min(q.z, 1.0 - q.z));
    let fade = smoothstep(0.0, 0.1, side) * smoothstep(0.0, 0.15, 1.0 - q.y);
    let f = textureSampleLevel(fieldsIn, lin, q, 0.0);
    return vec4<f32>(f.x * fade, f.y, f.z * fade, f.w * fade);
}
fn flameGlow(life: f32) -> f32 { return clamp(life * 5.0, 0.0, 1.0); }

@compute @workgroup_size(4, 4, 4)
fn cs_light(@builtin(global_invocation_id) gid: vec3<u32>) {
    let id = vec3<i32>(gid);
    let n = vec3<i32>(textureDimensions(outRgba));
    if (any(id >= n)) { return; }
    let cell = S.origin_cell.w;
    // the centre of this texel's 2x2x2 block of simulation cells
    let p = S.origin_cell.xyz + (vec3<f32>(id) * 2.0 + 1.0) * cell;
    let sun = S.light.xyz;
    var tauSun2 = 0.0;
    var tau = 0.0;
    var t = cell;
    for (var k = 0; k < 6; k++) {
        let ds = cell * (2.0 + f32(k) * 3.0);
        tau += max(lightField(p + sun * (t + ds * 0.5)).x, 0.0) * ds;
        t += ds;
        if (k == 1) { tauSun2 = tau; }
    }
    var tauSky = 0.0;
    t = cell;
    for (var k = 0; k < 4; k++) {
        let ds = cell * (2.0 + f32(k) * 3.0);
        tauSky += max(lightField(p + vec3<f32>(0.0, 1.0, 0.0) * (t + ds * 0.5)).x, 0.0) * ds;
        t += ds;
    }
    let dirs = array<vec3<f32>, 6>(
        vec3<f32>(0.36, 0.48, -0.8), vec3<f32>(-0.36, -0.48, 0.8),
        vec3<f32>(-0.8, 0.6, 0.0), vec3<f32>(0.8, -0.6, 0.0),
        vec3<f32>(0.48, 0.64, 0.6), vec3<f32>(-0.48, -0.64, -0.6));
    var glowSum = 0.0;
    for (var d = 0; d < 6; d++) {
        var s = 0.0;
        var interval = cell * 1.5;
        var trans = 1.0;
        for (var k = 0; k < 5; k++) {
            let f = lightField(p + dirs[d] * (s + interval * 0.5));
            // flame glow gathered along the ray, dimmed by the smoke (and flame) between
            glowSum += trans * flameGlow(f.z) * interval;
            trans *= exp(-(max(f.x, 0.0) * FIRE_LIGHT_SMOKE_EXT + flameGlow(f.z)) * interval);
            s += interval;
            interval *= 1.65;
        }
    }
    textureStore(outRgba, id, vec4<f32>(tauSun2, tau, tauSky, glowSum / 6.0));
}
// the smoke's extinction per unit of field (1/m) used inside the light volume (Fire Pro's campfire 7.11)
const FIRE_LIGHT_SMOKE_EXT: f32 = 7.11;
