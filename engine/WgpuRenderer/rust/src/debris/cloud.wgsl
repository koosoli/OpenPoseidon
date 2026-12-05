// DUST-005 -- the bush of dust a hit bursts out of a wall, played from a simulation
// (debris/clouds.rs). The cloud is not made of particles: a gas was simulated once, thrown out of
// a wall by some sixty grains with the dust left along their paths, and its 48 frames rendered
// under suns from six sides (Solstice: tools/vfx/dust_flipbook.py, docs/effects.md "Clouds from
// a simulation"). Here each burst is three cards:
//   * one along the wall's normal, turned about it to face the eye -- the bush from beside;
//   * one across the normal, stood out from the wall -- the bush from in front;
//   * one lying on the wall, where the sun throws the bush's shadow (DUST-006).
// The two views fade into each other as the eye comes round. The six renderings are weighted by
// where the frame's sun stands in the card's own frame, and by where the sky is. Blended
// (premultiplied) over the scene, depth tested and never written; where a card meets the scene
// it thins out over a few centimetres instead of being cut (the scene's depth is read).

#import frame::{frame, reverse_z, apply_fog, sky_irradiance, cloud_sun_shadow, interior_sky_ao}
#import shadow::{shadow_strength_cheap}

override linear: f32 = 1.0;

const MAX_CLOUDS: u32 = 48u;
const COLS: f32 = 8.0;
const ROWS: f32 = 6.0;
const FRAMES: f32 = 48.0;
// where in a frame of the view from beside the hit is: the middle of the left edge
const ORIGIN: vec2<f32> = vec2<f32>(0.035, 0.5);
// |cos| of the angle between the eye and the normal where one view begins to give way, and has
// r14n (2026-11-13): from the street, at some 30 degrees to a wall, the view from beside showed
// the bush's first frames as a fan of straight rods -- the grains' paths before the dust has
// spread. The view from in front reads as a bush from far more angles, so it takes over sooner.
const TURN: vec2<f32> = vec2<f32>(0.2, 0.6);
// how far the view from beside is blurred while it is young (a share of a frame), the rods' blur
const SIDE_BLUR: f32 = 0.035;
// r17n (2026-11-14): the view from in front showed the same rods, as a star; it is blurred too, and
// both play from the third frame on -- the first two are rods alone
// how far out the view from in front stands by the end, as a share of the cloud's size
const OUT: f32 = 0.25;
// what a fully lit texel of the atlases holds (the simulation's sun), and the share of the sky
// that reaches every part of the cloud whichever way it faces
const LIGHT: f32 = 0.085;
const AMBIENT: f32 = 0.35;
// r13 (2026-11-12): at the simulation's own brightness the bush burnt out to a cream-white patch
// with no shading left in it; the sun and the sky are taken down to where its lit side stays
// just under white on a sunlit wall
const SUN_GAIN: f32 = 0.5;
const SKY_GAIN: f32 = 0.75;
// over how many metres a card thins out where it meets the scene
const SOFT: f32 = 0.06;
// DUST-006, the shadow on the wall: how much of the sun the thickest of the bush takes off the
// wall, how far off the wall the bush stands (a share of its size), how much its shadow is drawn
// out along the way it falls (per unit of the sun's slope), and how far the shadow is blurred (a
// share of a frame) -- a shadow has no fingers
const SHADOW: f32 = 0.6;
const SHADOW_HEIGHT: f32 = 0.2;
const SHADOW_STRETCH: f32 = 0.35;
const SHADOW_BLUR: f32 = 0.03;
// SHOCKWAVE: how much of a wall hit's opacity a blast's ground dust has -- a haze of earth, not a bush
const GROUND: f32 = 0.6;

struct Cloud {
    pos: vec4<f32>,    // world xyz, birth (s on the renderer's clock)
    normal: vec4<f32>, // out of the surface (unit), size (m: the frame's edge; negative: ground dust)
    tint: vec4<f32>,   // linear rgb, life (s)
};

struct Clouds {
    // x clock (s), y count, z the scene's depth is bound (0/1)
    a: vec4<f32>,
    clouds: array<Cloud, 48>,
};

@group(1) @binding(0) var<uniform> C: Clouds;
@group(1) @binding(1) var atlas: texture_2d_array<f32>;
@group(1) @binding(2) var atlas_sampler: sampler;
@group(1) @binding(3) var scene_depth: texture_depth_2d;

struct CloudOut {
    @builtin(position) clip: vec4<f32>,
    @location(0) uv: vec2<f32>,
    @location(1) rel: vec3<f32>,                        // camera-relative
    @location(2) @interpolate(flat) tint: vec4<f32>,    // rgb, how much of the cloud this view shows
    @location(3) @interpolate(flat) sun: vec3<f32>,     // towards the sun, in the card's frame
    @location(4) @interpolate(flat) sky: vec3<f32>,     // up, in the card's frame
    @location(5) @interpolate(flat) play: vec3<f32>,    // frame (fractional), layer, age / life
    @location(6) @interpolate(flat) kind: f32,          // 0 the shadow on the wall, 1 a view of the cloud
};

// How far behind this fragment the scene is, in metres along the view ray; far behind where
// there is only sky, or no depth to read.
fn scene_behind(clip_xy: vec2<f32>, rel: vec3<f32>) -> f32 {
    if (C.a.z < 0.5) {
        return 1.0e6;
    }
    let dims = textureDimensions(scene_depth);
    let px = clamp(vec2<i32>(clip_xy), vec2<i32>(0), vec2<i32>(dims) - vec2<i32>(1));
    let d = textureLoad(scene_depth, px, 0);
    if (d <= 0.0) {
        return 1.0e6;
    }
    let ndc = vec2<f32>((f32(px.x) + 0.5) / f32(dims.x) * 2.0 - 1.0, 1.0 - (f32(px.y) + 0.5) / f32(dims.y) * 2.0);
    let p = frame.inv_view_proj * vec4<f32>(ndc, 1.0 - d, 1.0);
    return length(p.xyz / p.w) - length(rel);
}

fn to_sun_dir() -> vec3<f32> {
    let frame_sun = -frame.sun_dir_world.xyz;
    return select(frame_sun, -frame.shadow.sun_dir.xyz, dot(frame_sun, frame_sun) < 0.25);
}

@vertex
fn vs_cloud(@builtin(vertex_index) vid: u32, @builtin(instance_index) iid: u32) -> CloudOut {
    var out: CloudOut;
    out.clip = vec4<f32>(2.0, 2.0, 2.0, 1.0);
    if (iid >= u32(C.a.y) || iid >= MAX_CLOUDS) {
        return out;
    }
    let c = C.clouds[iid];
    let age = C.a.x - c.pos.w;
    let life = max(c.tint.w, 0.1);
    if (age < 0.0 || age >= life) {
        return out;
    }
    let t = age / life;
    // a negative size is a blast's ground dust (clouds.rs): drawn thinner
    let size = abs(c.normal.w);
    let thin = select(1.0, GROUND, c.normal.w < 0.0);
    let centre = c.pos.xyz - frame.cam_pos.xyz;
    let along = normalize(c.normal.xyz);
    let to_eye = normalize(-centre);
    let corners = array<vec2<f32>, 6>(vec2(0.0, 0.0), vec2(1.0, 0.0), vec2(1.0, 1.0),
                                      vec2(0.0, 0.0), vec2(1.0, 1.0), vec2(0.0, 1.0));
    let uv = corners[vid % 6u];
    // 0..5 the shadow on the wall, 6..11 the view from beside, 12..17 the view from in front
    let quad = vid / 6u;
    let sun = to_sun_dir();
    // the frame of the view from in front, and of the shadow: across the normal, upright
    var u = vec3<f32>(0.0, 1.0, 0.0) - along * along.y;
    if (dot(u, u) < 1.0e-4) {
        u = vec3<f32>(0.0, 0.0, -1.0) + along * along.z;
    }
    let wall_up = normalize(u);
    let wall_right = cross(wall_up, along);
    let end_on = smoothstep(TURN.x, TURN.y, abs(dot(to_eye, along)));
    var right = wall_right;
    var up = wall_up;
    var shows: f32;
    var offset: vec3<f32>;
    var layer = 2.0;
    if (quad == 0u) {
        // DUST-006: the shadow. The sun stands sun_n off the wall's plane; a point h off the wall
        // throws its shadow h * slope along the wall, away from the sun.
        let sun_n = dot(sun, along);
        shows = smoothstep(0.12, 0.35, sun_n);
        let along_wall = sun - along * sun_n;
        let slope = min(length(along_wall) / max(sun_n, 0.12), 2.5);
        var away = vec3<f32>(0.0);
        if (dot(along_wall, along_wall) > 1.0e-6) {
            away = -normalize(along_wall);
        }
        let height = SHADOW_HEIGHT * size * smoothstep(0.0, 0.2, t);
        let flat_card = (right * (uv.x - 0.5) + up * (uv.y - 0.5)) * size;
        // drawn out along the way it falls (the bush is as deep as it is wide), moved to where the
        // middle of the bush throws it, and lifted off the wall by what the depth test needs
        offset = flat_card + away * dot(flat_card, away) * slope * SHADOW_STRETCH + away * height * slope + along * 0.025;
    } else if (quad == 2u) {
        // across the normal, upright, and stood out from the wall where the middle of the bush is
        shows = end_on;
        offset = (right * (uv.x - 0.5) + up * (uv.y - 0.5) + along * OUT * t) * size;
    } else {
        // along the normal, turned about it to face the eye; the cloud was simulated with a down
        right = along;
        var side = cross(to_eye, right);
        if (dot(side, side) < 1.0e-6) {
            side = cross(vec3<f32>(0.0, 1.0, 0.0), right) + vec3<f32>(1.0e-3, 0.0, 0.0);
        }
        up = normalize(side);
        if (up.y < 0.0) {
            up = -up;
        }
        shows = 1.0 - end_on;
        offset = (right * (uv.x - ORIGIN.x) + up * (uv.y - ORIGIN.y)) * size;
        layer = 0.0;
    }
    if (shows <= 0.002) {
        return out;
    }
    var front = cross(right, up);
    if (dot(front, to_eye) < 0.0) {
        front = -front;
    }
    let rel = centre + offset;
    out.clip = reverse_z(frame.proj * frame.view * vec4<f32>(rel, 1.0));
    out.uv = vec2<f32>(uv.x, 1.0 - uv.y);
    out.rel = rel;
    out.tint = vec4<f32>(c.tint.rgb, shows * thin);
    out.sun = vec3<f32>(dot(sun, right), dot(sun, up), dot(sun, front));
    out.sky = vec3<f32>(right.y, up.y, front.y);
    out.play = vec3<f32>(min(2.0 + t * (FRAMES - 2.0), FRAMES - 1.0), layer, t);
    out.kind = select(1.0, 0.0, quad == 0u);
    return out;
}

fn frame_uv(uv: vec2<f32>, index: f32) -> vec2<f32> {
    let col = index % COLS;
    let row = floor(index / COLS);
    // half a texel in from a frame's edge, so that its neighbour never bleeds in
    let inner = clamp(uv, vec2<f32>(0.004), vec2<f32>(0.996));
    return (vec2<f32>(col, row) + inner) / vec2<f32>(COLS, ROWS);
}

@fragment
fn fs_cloud(in: CloudOut) -> @location(0) vec4<f32> {
    let first = floor(in.play.x);
    let second = min(first + 1.0, FRAMES - 1.0);
    let blend = in.play.x - first;
    let layer = i32(in.play.y);
    let uv_a = frame_uv(in.uv, first);
    let uv_b = frame_uv(in.uv, second);
    var lit_a = mix(textureSampleLevel(atlas, atlas_sampler, uv_a, layer, 0.0),
                    textureSampleLevel(atlas, atlas_sampler, uv_b, layer, 0.0), blend);
    var lit_b = mix(textureSampleLevel(atlas, atlas_sampler, uv_a, layer + 1, 0.0),
                    textureSampleLevel(atlas, atlas_sampler, uv_b, layer + 1, 0.0), blend);
    if (in.kind > 0.5) {
        // young: four more taps across its rods, fewer as the dust spreads
        let r = SIDE_BLUR * (1.0 - smoothstep(0.05, 0.5, in.play.z));
        if (r > 0.0005) {
            let taps = array<vec2<f32>, 4>(vec2(r, r), vec2(-r, r), vec2(r, -r), vec2(-r, -r));
            for (var i = 0; i < 4; i++) {
                let ua = frame_uv(in.uv + taps[i], first);
                let ub = frame_uv(in.uv + taps[i], second);
                lit_a += mix(textureSampleLevel(atlas, atlas_sampler, ua, layer, 0.0),
                             textureSampleLevel(atlas, atlas_sampler, ub, layer, 0.0), blend);
                lit_b += mix(textureSampleLevel(atlas, atlas_sampler, ua, layer + 1, 0.0),
                             textureSampleLevel(atlas, atlas_sampler, ub, layer + 1, 0.0), blend);
            }
            lit_a *= 0.2;
            lit_b *= 0.2;
        }
    }
    let shape = lit_a.a;
    // it comes in within a frame, and the simulation thins it out by itself; the last tenth of
    // its life takes what is left
    let life_fade = in.tint.a * clamp(in.play.z * 60.0, 0.0, 1.0) * (1.0 - smoothstep(0.88, 1.0, in.play.z));
    let behind = scene_behind(in.clip.xy, in.rel);
    let world = in.rel + frame.cam_pos.xyz;
    let sun_dir = to_sun_dir();
    let lit = (1.0 - shadow_strength_cheap(in.rel, sun_dir)) * cloud_sun_shadow(world.xz);
    if (in.kind < 0.5) {
        // DUST-006: the shadow. Only on what lies right behind the card (a wall's edge must not
        // throw it on to the hill beyond), only where the sun reaches the wall at all, and blurred.
        if (C.a.z < 0.5) {
            discard;
        }
        var covered = shape;
        let taps = array<vec2<f32>, 4>(vec2(SHADOW_BLUR, 0.0), vec2(-SHADOW_BLUR, 0.0), vec2(0.0, SHADOW_BLUR), vec2(0.0, -SHADOW_BLUR));
        for (var i = 0; i < 4; i++) {
            covered += mix(textureSampleLevel(atlas, atlas_sampler, frame_uv(in.uv + taps[i], first), layer, 0.0).a,
                           textureSampleLevel(atlas, atlas_sampler, frame_uv(in.uv + taps[i], second), layer, 0.0).a, blend);
        }
        covered *= 0.2;
        let reach = length(in.rel);
        let on_wall = 1.0 - smoothstep(0.12 + 0.01 * reach, 0.3 + 0.02 * reach, behind);
        let darkness = SHADOW * covered * life_fade * on_wall * lit;
        if (darkness < 0.004) {
            discard;
        }
        return vec4<f32>(0.0, 0.0, 0.0, darkness);
    }
    let fade = life_fade * smoothstep(0.0, SOFT, behind);
    let cover = shape * fade;
    if (cover < 0.004) {
        discard;
    }
    // the atlases hold the light already times how much of the cloud is there
    let by_sun = dot(lit_a.rgb, max(in.sun, vec3<f32>(0.0))) + dot(lit_b.rgb, max(-in.sun, vec3<f32>(0.0)));
    let by_sky = dot(lit_a.rgb, max(in.sky, vec3<f32>(0.0))) + dot(lit_b.rgb, max(-in.sky, vec3<f32>(0.0)));
    let up = vec3<f32>(0.0, 1.0, 0.0);
    let ao = interior_sky_ao(world, up);
    let sky_share = AMBIENT * shape + (1.0 - AMBIENT) * by_sky / LIGHT;
    var rgb: vec3<f32>;
    if (linear > 0.5 && frame.sun_diffuse.w > 0.5) {
        // as the dust balls had it (DUST-001): the sky's blue and the ground's bounce mixed, and
        // half of what colour is left taken out -- pulverised masonry in shade is a neutral grey
        var amb = sky_irradiance(up) * 0.8 + sky_irradiance(-up) * 0.2;
        amb = mix(amb, vec3<f32>(dot(amb, vec3<f32>(0.2126, 0.7152, 0.0722))), 0.5);
        rgb = in.tint.rgb * (amb * frame.sun_ambient.w * ao * sky_share * SKY_GAIN
            + frame.sun_diffuse.rgb * 3.14159265 * lit * by_sun / LIGHT * SUN_GAIN);
    } else {
        rgb = in.tint.rgb * (frame.sun_ambient.rgb * ao * sky_share * SKY_GAIN
            + frame.sun_diffuse.rgb * lit * by_sun / LIGHT * SUN_GAIN);
    }
    // the fog is laid on the colour itself, not on the colour times its coverage
    let fogged = apply_fog(rgb / max(shape, 0.004), in.rel) * shape;
    return vec4<f32>(fogged * fade, cover);
}
