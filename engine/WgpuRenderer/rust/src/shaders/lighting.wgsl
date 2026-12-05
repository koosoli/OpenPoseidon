#define_import_path lighting

#import frame::{frame, lights, Light, shadow_map, shadow_samp}
#import color::srgb_to_linear

// Sun lighting matching GL33's lit path: diffuse * N.L + ambient (eye
// accommodation folded in on the CPU), saturated like the vertex-colour pack it
// replaces. sun_dir_world is the light's travel direction (GL33's sunDir
// constant, negated against the true up normal exactly as GL33's vertex shader
// does); at night/dawn it points at or up through the horizon, so level ground
// falls back to ambient. Not the shadow block's sun_dir, which is only valid
// while the cascade pass runs.
//
// `linear` (the HDR path's pipeline override, 0/1): decode the CPU-supplied
// gamma-space sun colours to linear and drop the [0,1] saturate so radiance can
// exceed 1.0 into the HDR target. 0 = the exact gamma-naive GL33 behaviour.
fn sun_light(normal_ws: vec3<f32>, linear: f32) -> vec3<f32> {
    let cos_fi = max(dot(normal_ws, -frame.sun_dir_world.xyz), 0.0);
    var diffuse = frame.sun_diffuse.rgb;
    var ambient = frame.sun_ambient.rgb;
    if (linear > 0.5) {
        diffuse = srgb_to_linear(diffuse);
        ambient = srgb_to_linear(ambient);
        return diffuse * cos_fi + ambient;
    }
    return min(diffuse * cos_fi + ambient, vec3<f32>(1.0));
}

// EON rough diffuse (Portsmouth, d'Eon et al., "EON: A practical energy-preserving rough diffuse
// BRDF", 2025 -- the model OpenPBR and three.js r187 adopted). Returns f_EON * PI / rho per channel:
// the factor that turns the renderer's Lambert N.L sun term into EON's, exactly 1 at r = 0. Rough
// surfaces read flatter (less darkening towards the terminator) and brighter when lit from behind
// the viewer; the multiple-scattering term keeps the energy a Lambert surface of this albedo has.
// Compiled under EON_DIFFUSE: on by default since the owner signed it off (2026-10-31); WGR_EON=0 = Lambert.
const EON_C1: f32 = 0.5 - 2.0 / (3.0 * 3.14159265);
const EON_C2: f32 = 2.0 / 3.0 - 28.0 / (15.0 * 3.14159265);
fn eon_albedo_approx(mu: f32, r: f32) -> f32 {
    let mc = 1.0 - mu;
    let g = mc * (0.0571085289 + mc * (0.491881867 + mc * (-0.332181442 + mc * 0.0714429953)));
    return (1.0 + r * g) / (1.0 + EON_C1 * r);
}
// rho = diffuse albedo (linear), r = roughness 0..1, mu_i = N.L, mu_o = N.V, cos_io = L.V.
fn eon_lambert_scale(rho: vec3<f32>, r: f32, mu_i: f32, mu_o: f32, cos_io: f32) -> vec3<f32> {
    let mi = clamp(mu_i, 1e-4, 1.0);
    let mo = clamp(mu_o, 1e-4, 1.0);
    let s = cos_io - mi * mo;
    let s_over_t = select(s, s / max(mi, mo), s > 0.0);
    let af = 1.0 / (1.0 + EON_C1 * r);
    let single = af * (1.0 + r * s_over_t);
    let avg_e = af * (1.0 + EON_C2 * r);
    let a = clamp(rho, vec3<f32>(0.0), vec3<f32>(0.999));
    // f_ms * PI / rho = rho * avg_e / (1 - rho (1 - avg_e)) * (1 - E(mu_o)) (1 - E(mu_i)) / (1 - avg_e)
    let ms = a * avg_e / (vec3<f32>(1.0) - a * (1.0 - avg_e)) *
        (max(1e-7, 1.0 - eon_albedo_approx(mo, r)) * max(1e-7, 1.0 - eon_albedo_approx(mi, r)) /
         max(1e-7, 1.0 - avg_e));
    return max(vec3<f32>(single) + ms, vec3<f32>(0.0));
}

// Cone falloff band for spotlights: full inside cos(8deg), zero outside cos(12deg)
// (GL33's LightReflector cone), interpolated in cos^2 of the angle from the axis.
const LOCAL_MIN_INSIDE2: f32 = 0.95677279; // (cos 12deg)^2
const LOCAL_MAX_INSIDE2: f32 = 0.98063081; // (cos 8deg)^2

// Accumulated point/spot light contribution at a fragment, matching GL33's
// VSNormal local-light loop but per-fragment. `world_rel` is the camera-relative
// fragment position both entry shaders already carry; the light's camera-relative
// position is reconstructed from its absolute position via frame.cam_pos.
// mat_diffuse/mat_ambient modulate the per-light colour (GL33's matDif/matAmb;
// pass white for terrain). Quadratic falloff past the light's start distance, cut
// off at 100x; the light colours already fold in NightEffect, so day = no-op.
// LGT-010: how much of local light `slot` reaches this fragment. 1 = lit, 0 = fully
// shadowed. `world_rel` is camera-relative and local_vp is built camera-relative to the same
// camera, so no rebasing is needed here -- getting that wrong is the classic way this comes
// out either uniformly lit or uniformly black.
//
// The 3x3 PCF is the same shape the cascades use. A single tap on a perspective map gives a
// hard, crawling edge, and a spot's map is small enough that one extra kernel is cheap.
// `normal_ws`, `to_light_dist` and `tan_outer` are what turn a constant depth bias into a
// NORMAL-OFFSET one -- the same cure the cascades use, and the reason the first working
// version produced grain instead of silhouettes.
//
// A perspective shadow map's texel covers more world the further it is from the light, so a
// single constant bias is either useless up close or a peter-panning gap far away. The world
// size of one texel here is 2 * tan(halfFov) * distance / resolution, and every term of that
// is already available: the resolution in local_ctl.z and the cone's tangent recovered from
// the cos^2 the light already carries for its cone test. Pushing the receiver along its own
// normal by a texel or two, scaled by how obliquely the light strikes it, moves the sample
// off the surface that is shadowing itself without moving the shadow's edge.
const LOCAL_ATLAS_GRID: f32 = 8.0;


// TUNNEL-LIGHT: per-light reach and falloff without growing the 64-byte light record.
//   reach multiplier: a POINT carries it in dir.x (LGT-014); a SPOT in the length of its axis
//   (1 = the historical 10x, anything above 1.01 is the multiplier). light_axis() normalises.
//   falloff: a NEGATIVE ambient.w asks for Unreal's window, inverse square times
//   (1-(d/reach)^4)^2 over the whole reach, so a lamp pool fades from half its radius like the
//   Unreal original instead of staying bright to 85 % of it. abs(ambient.w) is the beam shape.
fn light_end_mult(light: Light) -> f32 {
    if (light.dir.w > 0.5) {
        let len = length(light.dir.xyz);
        return select(10.0, len, len > 1.01);
    }
    return select(10.0, light.dir.x, light.dir.x > 0.0);
}
fn light_axis(light: Light) -> vec3<f32> {
    return light.dir.xyz / max(length(light.dir.xyz), 1e-6);
}
fn light_shape(light: Light) -> f32 {
    let w = abs(light.ambient.w);
    return select(1.0, w, w > 0.0);
}
fn light_fade(light: Light, d_frac: f32) -> f32 {
    if (light.ambient.w < 0.0) {
        let x = clamp(d_frac, 0.0, 1.0);
        let x2 = x * x;
        let w = clamp(1.0 - x2 * x2, 0.0, 1.0);
        return w * w;
    }
    return 1.0 - smoothstep(0.85, 1.0, d_frac);
}

// LAMP-CORE: the emitter's radius as a fraction q of the core (pos.w), in (0, 1]. It rides in the
// fraction of dir.w, taken away from zero (EngineWgpu light upload): f = 0.5 * (1 - q), so every
// integer kind code still decodes as before (sign, > 0.5, > 1.5, i32 truncation). An integer
// dir.w -- every light that sets no source radius -- gives q = 1 exactly, which is today's light.
// The falloff: irradiance core^2 / d^2 outside the source (the INTENSITY is still core^2), flat
// 1 / q^2 inside it. q = 1 is the old flat-core-to-pos.w curve bit for bit.
fn light_flat_ratio(light: Light) -> f32 {
    return 1.0 - 2.0 * fract(abs(light.dir.w));
}
// base attenuation (before the reach window) for size2 = d^2 and start_atten2 = core^2.
fn light_core_atten(light: Light, size2: f32, start_atten2: f32) -> f32 {
    let q2 = light_flat_ratio(light);
    let qq = q2 * q2;
    return select(1.0 / qq, start_atten2 / size2, size2 >= start_atten2 * qq);
}

// LIGHT-HERO: view `slot`'s tile in the local atlas layer as (origin uv, size uv). Mirrors
// gfx3d/mod.rs local_tile_rect exactly (integer tile sizes, so the shader reads the texels the
// depth pass wrote). The hero layout -- a 6x6 grid in which view 0, the torch in the player's
// hand, owns a 3x3 block -- is flagged by the C++ side in the fraction of local_ctl.w.
fn local_hero_layout() -> bool {
    return fract(frame.shadow.local_ctl.w) > 0.1;
}
fn local_tile_rect(slot: i32, texel: f32) -> vec3<f32> {
    if (!local_hero_layout()) {
        let tile = 1.0 / LOCAL_ATLAS_GRID;
        return vec3<f32>(f32(slot % 8) * tile, f32(slot / 8) * tile, tile);
    }
    let tile = floor(1.0 / (6.0 * texel) + 1e-3) * texel;
    if (slot == 0) {
        return vec3<f32>(0.0, 0.0, 3.0 * tile);
    }
    let c = slot - 1;
    var cx = 0;
    var cy = 0;
    if (c < 9) {
        cx = 3 + c % 3;
        cy = c / 3;
    } else {
        cx = (c - 9) % 6;
        cy = 3 + (c - 9) / 6;
    }
    return vec3<f32>(f32(cx) * tile, f32(cy) * tile, tile);
}

// LGT-015: which face of a point light's cube a fragment falls in, in the same order the CPU
// builds the six matrices: +X, -X, +Y, -Y, +Z, -Z. `from_light` points light -> fragment.
fn cube_face_of(from_light: vec3<f32>) -> i32 {
    let a = abs(from_light);
    if (a.x >= a.y && a.x >= a.z) {
        return select(1, 0, from_light.x > 0.0);
    }
    if (a.y >= a.z) {
        return select(3, 2, from_light.y > 0.0);
    }
    return select(5, 4, from_light.z > 0.0);
}

// LIGHT-SOFT (2026-11-04): the emitter's radius in metres. The data carries no physical lamp
// size, only its start-attenuation distance (SetBrightness: 50 m per unit of brightness, or
// setLightRange), so the size follows that: a torch or headlight is a few centimetres, a
// floodlight or a big lamp tens of centimetres. Bigger source -> wider penumbra (PCSS below).
const LOCAL_SOURCE_PER_METRE: f32 = 0.01;
const LOCAL_SOURCE_MIN: f32 = 0.03;
const LOCAL_SOURCE_MAX: f32 = 0.35;
fn local_source_radius(start_atten: f32) -> f32 {
    return clamp(start_atten * LOCAL_SOURCE_PER_METRE, LOCAL_SOURCE_MIN, LOCAL_SOURCE_MAX);
}
// LAMP-CORE: a light that states its emitter radius (q < 1) gets that radius as its PCSS source
// (clamped to 1 cm .. LOCAL_SOURCE_MAX); every other light keeps the size derived from its core.
// WGR_LOCAL_PCSS=0 still means no PCSS at all (local_source_radius returns 0 then).
const LOCAL_SOURCE_EXPLICIT_MIN: f32 = 0.01;
fn light_source_radius(light: Light) -> f32 {
    let derived = local_source_radius(light.pos.w);
    let q = light_flat_ratio(light);
    let own = clamp(light.pos.w * q, LOCAL_SOURCE_EXPLICIT_MIN, LOCAL_SOURCE_MAX);
    return select(derived, select(0.0, own, derived > 0.0), q < 1.0);
}

// Fixed 12-point disk for the local-light blocker search and filter (no per-pixel noise).
fn local_disk(i: u32) -> vec2<f32> {
    let points = array<vec2<f32>, 12>(
        vec2<f32>(0.2041241, 0.0000000),
        vec2<f32>(-0.2612073, 0.2392862),
        vec2<f32>(0.0399903, -0.4556602),
        vec2<f32>(0.3292961, 0.4295045),
        vec2<f32>(-0.6043082, -0.1068918),
        vec2<f32>(0.5724478, -0.3641458),
        vec2<f32>(-0.1914701, 0.7122637),
        vec2<f32>(-0.3651554, -0.7030866),
        vec2<f32>(0.7922428, 0.2893236),
        vec2<f32>(-0.8242156, 0.3402279),
        vec2<f32>(0.3973190, -0.8490478),
        vec2<f32>(0.2936113, 0.9360956)
    );
    return points[i];
}

fn local_shadow_lit(world_rel: vec3<f32>, normal_ws: vec3<f32>, to_light_dir: vec3<f32>,
                    to_light_dist: f32, tan_outer: f32, slot: i32, source_radius: f32) -> f32 {
    let n_local = i32(frame.shadow.local_ctl.x);
    if (slot < 0 || slot >= n_local) {
        return 1.0;
    }
    // One texel of this light's map, in world metres, at this receiver's distance.
    // local_ctl.z is one ATLAS texel; a tile is 1/GRID of the atlas, so a TILE texel covers
    // GRID times as much world. Getting this wrong under-offsets by 4x and the surface
    // shadows itself in stripes.
    let texel = frame.shadow.local_ctl.z;
    let rect = local_tile_rect(slot, texel);
    // One tile texel as a fraction of the tile (1/256 for the 8x8 grid at 2048).
    let tile_frac = texel / rect.z;
    let texel_world = 2.0 * tan_outer * 1.15 * max(to_light_dist, 0.1) * tile_frac;
    // Obliquely lit surfaces need more of it: across one texel their depth changes by
    // texel * tan(angle to the light), so the offset is scaled by sin over cos of that
    // angle -- the same shape the cascades' ShadowBias uses, clamped so a surface seen
    // edge-on cannot demand an unbounded push.
    let ndl = clamp(dot(normal_ws, to_light_dir), 0.0, 1.0);
    let sin_t = sqrt(max(0.0, 1.0 - ndl * ndl));
    let oblique = clamp(sin_t / max(ndl, 0.15), 0.0, 4.0);
    let offset_pos = world_rel + normal_ws * (texel_world * (1.0 + 1.5 * oblique));
    let clip = frame.shadow.local_vp[slot] * vec4<f32>(offset_pos, 1.0);
    if (clip.w <= 0.0) {
        return 1.0; // behind the light: its cone term has already rejected this fragment
    }
    let ndc = clip.xyz / clip.w;
    if (ndc.x < -1.0 || ndc.x > 1.0 || ndc.y < -1.0 || ndc.y > 1.0 || ndc.z < 0.0 || ndc.z > 1.0) {
        return 1.0; // outside the light's own map: nothing was rendered to occlude with
    }
    // LGT-015: every local view is a TILE in one layer, not a layer of its own. The tile's
    // own [0,1] uv is mapped into its cell, and the PCF taps are clamped a half-texel inside
    // it -- without that clamp a tap at the rim reads the neighbouring light's depth, which
    // shows up as a hard rectangle of false shadow rather than as noise.
    let tile = rect.z;
    let cell = rect.xy;
    let uv_tile = vec2<f32>(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
    let layer = i32(frame.shadow.local_ctl.w);
    // Constant depth bias. A perspective map's texel footprint grows with distance from the
    // light, so a slope-scaled bias would want the derivative of a value this function does
    // not have; the constant is what the cascades use as their floor and it is enough at the
    // ranges a headlight covers.
    // Small now, and only there to absorb depth quantisation: the normal offset above is
    // what keeps a surface from shadowing itself.
    let bias = 0.0004;
    let lo = cell + vec2<f32>(texel * 0.5);
    let hi = cell + vec2<f32>(tile - texel * 0.5);
    let centre_uv = cell + uv_tile * tile;
    let reference = ndc.z - bias;
    // LIGHT-SOFT: percentage-closer SOFT shadows for the perspective local maps. The penumbra
    // a source of radius R casts behind a blocker at light distance w_b onto a receiver at w_r is
    // R * (w_r - w_b) / w_b. Distances come from the map's own projection: along the light axis
    // clip.z = A * clip.w + B (both affine in view depth), B is clip.z at the light itself
    // (clip.w = 0 there) and A follows from the receiver, so a stored depth d unprojects to
    // w = B / (d - A) without knowing near/far.
    let w_r = clip.w;
    let lc = frame.shadow.local_vp[slot] * vec4<f32>(world_rel + to_light_dir * to_light_dist, 1.0);
    let pb = lc.z;
    let pa = (clip.z - pb) / max(w_r, 1e-4);
    // World metres per tile texel at the receiver (the same geometry texel_world uses).
    let texel_here = 2.0 * tan_outer * 1.15 * max(w_r, 0.1) * tile_frac;
    var soft_texels = 0.0;
    var blockers = 0.0;
    // Search the area a blocker can shade from: two source radii at the receiver, 1..4 texels.
    // The PCSS limits were tuned in texels of the 256^2 tile; the hero tile (1023^2) has 4x the
    // texels over the same cone, so keep the limits' WORLD size by scaling them with the density.
    let tile_scale = max(1.0, (1.0 / tile_frac) / 256.0);
    let search = clamp(2.0 * source_radius / max(texel_here, 1e-6), 1.0, 4.0 * tile_scale) * texel;
    // (review 05.11.) Cheap probe first: the centre and four taps at the search radius, each a
    // hardware-filtered compare. All lit = no blocker can reach this receiver, all shadowed =
    // umbra; only the partial cases (the actual penumbra band) pay the search and the disk.
    var probe = textureSampleCompareLevel(shadow_map, shadow_samp, clamp(centre_uv, lo, hi), layer, reference);
    for (var i = 0u; i < 4u; i = i + 1u) {
        let dir = vec2<f32>(select(-0.7071, 0.7071, (i & 1u) == 1u), select(-0.7071, 0.7071, (i & 2u) == 2u));
        probe = probe + textureSampleCompareLevel(shadow_map, shadow_samp, clamp(centre_uv + dir * search, lo, hi),
                                                  layer, reference);
    }
    if (probe >= 4.999 || probe <= 0.001) {
        return mix(1.0, probe * 0.2, frame.shadow.local_ctl.y);
    }
    if (source_radius > 0.0 && texel_here > 0.0) {
        let atlas = vec2<f32>(textureDimensions(shadow_map));
        var w_sum = 0.0;
        for (var i = 0u; i < 12u; i = i + 1u) {
            let uv = clamp(centre_uv + local_disk(i) * search, lo, hi);
            let d = textureLoad(shadow_map, vec2<i32>(uv * atlas), layer, 0);
            if (d < reference) {
                let denom = d - pa;
                if (abs(denom) > 1e-7) {
                    let w_b = pb / denom;
                    // 0.95: the receiver's own surface, read a texel off its depth, is not a
                    // blocker (it would pull the mean toward w_r and narrow the penumbra).
                    if (w_b > 0.0 && w_b < 0.95 * w_r) {
                        w_sum = w_sum + w_b;
                        blockers = blockers + 1.0;
                    }
                }
            }
        }
        if (blockers > 0.0) {
            let w_b = w_sum / blockers;
            // Capped at 4 texels (review 05.11.): a 13-tap disk wider than that bands, and with
            // only a constant depth bias its outer taps start shadowing grazing receivers.
            soft_texels = min(source_radius * (w_r - w_b) / max(w_b, 0.05) / texel_here, 4.0 * tile_scale);
        }
    }
    var lit = 0.0;
    if (soft_texels > 1.0) {
        // Penumbra wider than the old kernel: a disk of that radius (12 taps plus the centre).
        let r = soft_texels * texel;
        lit = textureSampleCompareLevel(shadow_map, shadow_samp, clamp(centre_uv, lo, hi), layer, reference);
        for (var i = 0u; i < 12u; i = i + 1u) {
            let uv = clamp(centre_uv + local_disk(i) * r, lo, hi);
            lit = lit + textureSampleCompareLevel(shadow_map, shadow_samp, uv, layer, reference);
        }
        lit = lit * (1.0 / 13.0);
    } else {
        // Contact or no blocker found by the sparse search: the original 3x3 PCF (a thin
        // blocker the search skipped must still shadow).
        for (var y = -1; y <= 1; y = y + 1) {
            for (var x = -1; x <= 1; x = x + 1) {
                let off = vec2<f32>(f32(x), f32(y)) * texel;
                let uv = clamp(centre_uv + off, lo, hi);
                lit = lit + textureSampleCompareLevel(shadow_map, shadow_samp, uv, layer, reference);
            }
        }
        lit = lit * (1.0 / 9.0);
    }
    // `darkness` scales how much occlusion is applied, so 0 restores the unshadowed look
    // exactly for an A/B without a rebuild.
    return mix(1.0, lit, frame.shadow.local_ctl.y);
}

// LIGHT-LIN: the light buffer holds the lights twice -- as sent (gamma-space colours), then from
// LIGHTS_LINEAR_BASE the same lights with diffuse/ambient already decoded to linear light
// (gfx3d/mod.rs upload_lights; LIGHTS_LINEAR_BASE = MAX_LIGHTS there).
const LIGHTS_LINEAR_BASE: u32 = 256u;
fn light_rgb_diffuse(i: u32, linear: f32) -> vec3<f32> {
    if (linear > 0.5) {
        return lights[i + LIGHTS_LINEAR_BASE].diffuse.rgb;
    }
    return lights[i].diffuse.rgb;
}
fn light_rgb_ambient(i: u32, linear: f32) -> vec3<f32> {
    if (linear > 0.5) {
        return lights[i + LIGHTS_LINEAR_BASE].ambient.rgb;
    }
    return lights[i].ambient.rgb;
}

struct LocalLighting {
    diffuse: vec3<f32>,
    specular: vec3<f32>,
    // TUNNEL-OPTIK A3: the underground per-lamp fill (frame.cave.x), unshadowed and ambient-like,
    // kept apart so shade() can put GTAO on it. Zero above ground and by default.
    fill: vec3<f32>,
};

fn lights_material_contrib(world_rel: vec3<f32>, normal_ws: vec3<f32>, mat_diffuse: vec3<f32>, mat_ambient: vec3<f32>, mat_specular: vec3<f32>, spec_power: f32, linear: f32) -> LocalLighting {
    var acc: LocalLighting;
    let count = u32(max(frame.cam_pos.w, 0.0));
    for (var i = 0u; i < count; i = i + 1u) {
        let light = lights[i];
        // Camera-relative light position, then the fragment-to-light vector.
        let to_light = (light.pos.xyz - frame.cam_pos.xyz) - world_rel;
        let size2 = dot(to_light, to_light);
        let start_atten2 = light.pos.w * light.pos.w;
        // LGT-014: reach used to be hardwired at 10x the start attenuation, which welded a
        // light's CORE SIZE to its RANGE -- shrink one to stop a street lamp reading as a
        // floodlight and the lamp also stops existing 90 m away. A point light carries its
        // own multiplier in dir.x (its dir.xyz is otherwise unused here); anything that does
        // not, spots included, keeps the 10.
        let end_mult = light_end_mult(light);
        let end_atten2 = start_atten2 * end_mult * end_mult;
        // TUNNEL-OPTIK A3: underground, every lamp also lifts the space around it a little --
        // the bounce off a tunnel's walls, floor and ceiling that the direct term (cone, shadow,
        // inverse square) never gives. Unshadowed, wrapped N.L, the lamp's linear colour times a
        // gain, windowed smoothly to zero at the lamp's reach * frame.cave.y. Before the cone
        // test on purpose: a downlight lights the wall BESIDE it too, by bounce. frame.cave.x is
        // 0 above ground and by default, which makes fill_end2 0 and this the old code exactly.
        let fill_gain = frame.cave.x;
        let fill_end2 = select(0.0, end_atten2 * frame.cave.y * frame.cave.y, fill_gain > 0.0);
        if (size2 >= max(end_atten2, fill_end2)) {
            continue;
        }
        if (size2 < fill_end2) {
            let fx = sqrt(size2 / fill_end2);
            let fx2 = fx * fx;
            let fw = clamp(1.0 - fx2 * fx2, 0.0, 1.0);
            let f_nl = dot(to_light, normal_ws) * inverseSqrt(max(size2, 1e-8));
            let f_wrap = clamp((f_nl + 0.5) / 1.5, 0.0, 1.0);
            acc.fill += light_rgb_diffuse(i, linear) * mat_ambient * (fill_gain * f_wrap * fw * fw);
        }
        if (size2 >= end_atten2) {
            continue;
        }
        var cone = 1.0;
        // LGT-010: dir.w is the light kind. 0 = point, 1 = spot, 2+n = spot shadowed by
        // local view n. The spot test is unchanged (`> 0.5`), which is why the slot could be
        // carried here without growing the 64-byte light struct.
        var shadow_slot = -1;
        if (light.dir.w > 1.5) {
            shadow_slot = i32(light.dir.w) - 2;
        }
        // LGT-015: a POINT light that owns a shadow cube. It cannot use the same encoding as
        // a spot -- `dir.w > 0.5` is what makes a light a spot, and a lamp that became a spot
        // to get a shadow is the regression this fixes -- so it goes negative instead:
        // -(1 + first slot), with the light's six faces in slots first..first+5.
        var cube_first = -1;
        if (light.dir.w < -0.5) {
            cube_first = i32(-light.dir.w) - 1;
        }
        if (light.dir.w > 0.5) {
            // inside = (light -> fragment) . beam axis; cos^2 = inside^2 / size2.
            let inside = -dot(to_light, light_axis(light));
            if (inside <= 0.0) {
                continue;
            }
            let cos2 = (inside * inside) / size2;
            // LGT-011: the light's own cone when it supplies one (cos^2 of the outer and
            // inner half-angles, in the two alpha channels), and the old hardcoded 12/8
            // degrees when it does not -- so a light that says nothing behaves exactly as
            // before and this cannot regress anything that was working.
            var min_inside2 = LOCAL_MIN_INSIDE2;
            if (light.diffuse.w > 0.0) {
                min_inside2 = light.diffuse.w;
            }
            if (cos2 < min_inside2) {
                continue;
            }
            // LGT-012: ramp in the ANGLE, not in cos^2, and smoothstep it. cos^2 compresses
            // near the axis and stretches at the rim, so a linear ramp in it puts almost all
            // of the falloff in the last degree -- which is what made the beam edge read as a
            // cut-out disc rather than a light. The angle domain spreads it evenly and the
            // smoothstep removes the two hard derivative breaks at the ends.
            let a_out = acos(sqrt(clamp(min_inside2, 0.0, 1.0)));
            let a_here = acos(sqrt(clamp(cos2, 0.0, 1.0)));
            // LGT-017: ramp from the AXIS, not from the authored inner angle.
            //
            // LGT-012 already spread the falloff evenly in the angle and smoothstepped it,
            // and the owner still called the result an ugly cone on a lit wall. The reason is
            // that the ramp only occupied the gap between the inner and outer angles: inside
            // the inner cone the beam is perfectly FLAT, so what lands on a wall is a disc of
            // uniform brightness with a rim, and the eye reads the rim as an edge no matter
            // how softly it is drawn. A real reflector has a hot centre that falls off the
            // whole way out. So the ramp now runs axis -> rim, smoothstepped, then pushed
            // back up by `shape` so the middle keeps its brightness while the rim still
            // arrives at zero with a zero derivative. `light.ambient.w`, the authored inner
            // angle, no longer gates the shape -- it is what the beam WAS, and it is what
            // made the disc.
            let t = clamp((a_out - a_here) / max(a_out, 1e-4), 0.0, 1.0);
            let s = t * t * (3.0 - 2.0 * t);
            // ambient.w is the beam's shaping exponent (LGT-017); below 1 keeps a hot
            // centre. Zero means an old light that never said: fall back to a plain ramp.
            cone = pow(s, light_shape(light));
        }
        // GL33's flat-core / inverse-square attenuation, but with the tail smoothly
        // windowed to zero at end_atten2. GL33 cuts the tail hard — invisible in its
        // clamped LDR output, but the HDR exposure turns that discontinuity into a
        // visible ring. The window is ~1 across the near field (it only bites as the
        // fragment approaches the cutoff), so it doesn't change GL33's near look.
        // LGT-019: inverse square, and this is where it was NOT being respected.
        //
        // `base_atten` is honest: inside the bulb radius the light is flat (you are inside the
        // emitter), and outside it is exactly r^2/d^2. The offender was the window below. It
        // used to be (1 - (d/end)^2)^2, which does not switch on near the cutoff at all -- it
        // is already taking 44% of the light at HALF the range and 75% at 0.7 of it. Every
        // local light in the game was therefore far dimmer at distance than inverse square
        // says, on top of the small core, which is most of why a lit village read as black
        // from the air.
        //
        // The window's only job is to stop the hard cut at end_atten showing as a ring in HDR,
        // so it now bites over the last 15% of the range and nothing before it. Inverse square
        // holds across the whole useful field.
        // LAMP-CORE: the flat part ends at the emitter's radius (q * core), not at the core; with
        // no radius set (q = 1) this is exactly select(1.0, start_atten2 / size2, size2 >= start_atten2).
        let base_atten = light_core_atten(light, size2, start_atten2);
        let d_frac = sqrt(size2 / max(end_atten2, 1e-6));
        let fade = light_fade(light, d_frac);
        let atten = base_atten * fade;
        // The occlusion term local lights never had. Applied to the cone factor so it scales
        // the diffuse AND the ambient this light adds -- an unshadowed ambient term is what
        // made a wall's far side glow in the first place.
        if (shadow_slot >= 0) {
            // The cone's tangent, recovered from the cos^2 the light already carries: the
            // shadow map's field of view is that cone, so this is the map's own geometry
            // rather than a guess.
            let c2 = clamp(light.diffuse.w, 0.02, 0.9999);
            let tan_outer = sqrt(max(1.0 - c2, 0.0) / c2);
            let dist_l = sqrt(size2);
            cone = cone * local_shadow_lit(world_rel, normal_ws, to_light / max(dist_l, 1e-4), dist_l,
                                           tan_outer, shadow_slot, light_source_radius(light));
            if (cone <= 0.0) {
                continue;
            }
        }
        // LGT-015: the point light's cube. Six 90-degree faces, so the face's half-angle
        // tangent is exactly 1; which face is chosen from the major axis of light -> fragment,
        // the same rule the CPU used to order the six matrices.
        var point_occl = 1.0;
        if (cube_first >= 0) {
            let dist_p = sqrt(size2);
            let face = cube_face_of(-to_light);
            point_occl = local_shadow_lit(world_rel, normal_ws, to_light / max(dist_p, 1e-4), dist_p,
                                          1.0, cube_first + face, light_source_radius(light));
            if (point_occl <= 0.0) {
                continue;
            }
            cone = cone * point_occl;
        }
        // Per-light gamma-space colours, in linear light for the HDR path (the caller passes
        // already-linearized mat_diffuse/mat_ambient). LIGHT-LIN: decoded once per frame on the
        // CPU into the buffer's second half, read only for a light that survived reach, cone
        // and shadow -- it used to be six pow() per light per pixel before any of them.
        let l_diffuse = light_rgb_diffuse(i, linear);
        let l_ambient = light_rgb_ambient(i, linear);
        let cos_fi = dot(to_light, normal_ws);
        if (cos_fi > 0.0) {
            let ndotl = cos_fi * inverseSqrt(size2);
            acc.diffuse += (l_diffuse * mat_diffuse * ndotl + l_ambient * mat_ambient) * (atten * cone);
            if (spec_power > 0.0 && any(mat_specular > vec3<f32>(0.0))) {
                let view_dir = -world_rel / max(length(world_rel), 1e-4);
                let half_sum = to_light / max(sqrt(size2), 1e-4) + view_dir;
                let half_dir = half_sum / max(length(half_sum), 1e-4);
                let gloss = pow(max(dot(normal_ws, half_dir), 0.0), max(spec_power, 1.0));
                // Reuse the same spot/cube visibility, no second shadow lookup.
                acc.specular += l_diffuse * mat_specular * (gloss * atten * cone);
            }
        } else {
            // Back-facing: ambient only, no cone gate (GL33 parity) -- except for the
            // shadow, which must apply here too. A surface facing away from the light still
            // received its ambient through a wall before this.
            // A cube-shadow penumbra must attenuate back-face ambient as well.
            // point_occl is 1 for lights without a cube; reuse the existing lookup.
            let occl = select(point_occl, cone, shadow_slot >= 0);
            acc.diffuse += l_ambient * mat_ambient * (atten * occl);
        }
    }
    return acc;
}

fn lights_contrib(world_rel: vec3<f32>, normal_ws: vec3<f32>, mat_diffuse: vec3<f32>, mat_ambient: vec3<f32>, linear: f32) -> vec3<f32> {
    // TUNNEL-OPTIK A3: the fill joins the plain sum here (terrain, legacy per-draw light); it is
    // zero above ground and by default.
    let ll = lights_material_contrib(world_rel, normal_ws, mat_diffuse, mat_ambient,
                                    vec3<f32>(0.0), 0.0, linear);
    if (frame.cave.x > 0.0) {
        return ll.diffuse + ll.fill;
    }
    return ll.diffuse;
}
