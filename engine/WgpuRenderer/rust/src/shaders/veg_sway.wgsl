#define_import_path veg_sway

// VEG-SWAY, parameterised: the wind maths every vegetation vertex shader shares, taking the two
// wind lanes as arguments instead of reading `frame`. frame.wgsl wraps these with frame.foliaged /
// frame.foliagee for the colour, prepass and velocity paths; the cascade shadow pass
// (gpu_driven_shadow.wgsl), which has no frame group, passes the same lanes from its pass uniform
// (VEG-SWAY-SHADOW), so a tree and its shadow cannot move apart. Moved here unchanged from
// frame.wgsl (2026-11-05); the history of every constant is in the comments below.
//
//   fd = (sway_strength, sway_speed, wind_dir_x, wind_dir_z)   -- frame.foliaged
//   fe = (sway_time, wind_gust, sway_leaf, sway_stiffness)     -- frame.foliagee
//
// The model is deliberately DATA-FREE: it needs no vertex colour, no extra UV set and no bone
// weights, only the vertex's own MODEL-space Y. OFP, Arma and Enfusion vegetation is all
// authored with its origin on the ground, so model Y already IS "height above the trunk base".
//
// `VEG_SWAY_HEIGHT_REF` is the canopy height (m) that `sway_strength` is quoted at, so the same
// amplitude reads sensibly on a 1 m bush and a 25 m spruce.
const VEG_SWAY_HEIGHT_REF: f32 = 12.0;

// Native Reforger vegetation can arrive as separate authored objects for the solid stem and
// the crown. Their origins are not guaranteed to be byte-identical, even though they belong to
// one tree. Use a small world-space phase anchor for the coherent mode so those parts share the
// same wind sample without making neighbouring trees move as one patch. Legacy OFP foliage keeps
// its per-object phase for compatibility.
const VEG_COHERENT_PHASE_CELL: f32 = 2.0;

// (OP, 2026-10-13) The sway height of a BUSH vertex. OFP bushes are centred on their bounding box
// (the lower half has negative model Y) and stand 1-3 m tall, so measured against a 12 m canopy
// they bent by millimetres and the hedges stood still in a gale (owner: "hedge leaves are not yet
// swaying with the wind"). A bush is taken from ~1 m below its centre and scaled so its top answers
// like the upper third of a tree; the foot stays planted (y_eff ~ 0 there).
const VEG_BUSH_FOOT: f32 = 1.0;
const VEG_BUSH_SCALE: f32 = 3.0;
fn veg_sway_height(model_y: f32, bush: bool) -> f32 {
    return select(model_y, (model_y + VEG_BUSH_FOOT) * VEG_BUSH_SCALE, bush);
}

fn veg_sway_phase(phase_xz: vec2<f32>, leaf: f32) -> vec2<f32> {
    if (leaf < 0.0) {
        let cell = vec2<f32>(VEG_COHERENT_PHASE_CELL, VEG_COHERENT_PHASE_CELL);
        return floor(phase_xz / cell) * cell + cell * 0.5;
    }
    return phase_xz;
}

// BRANCH-WIND (generate_trees.py, PoseidonTools tree generate): a generated tree carries, per
// vertex in its second UV set, the phase of the limb it hangs on (u, 0..1) and how far out along
// that limb it sits (v = -3 - weight, weight 0..2; 0 at the trunk, so attachments never tear).
// Every limb then swings on its own phase on top of the whole-tree bend -- the independent branch
// motion of a real crown. The band [-5, -3] is unused by every other model (uv1 is a copy of uv,
// or the -7 crown-AO sentinel).
fn branch_wind_weight(uv1: vec2<f32>) -> f32 {
    return select(0.0, clamp(-3.0 - uv1.y, 0.0, 2.0), uv1.y < -2.9 && uv1.y > -5.1);
}
fn branch_sway_at(uv1: vec2<f32>, amp: f32, t: f32, dir: vec2<f32>, gust_frac: f32) -> vec3<f32> {
    let w = branch_wind_weight(uv1);
    if (w <= 0.0 || amp <= 0.0) {
        return vec3<f32>(0.0);
    }
    let ph = uv1.x * 6.2831853;
    let perp = vec2<f32>(-dir.y, dir.x);
    let gust = 1.0 + 0.65 * gust_frac;
    let along = sin(t * 1.7 + ph) * 0.65 + sin(t * 2.9 + ph * 1.9) * 0.35;
    let across = sin(t * 2.3 + ph * 1.3) * 0.5;
    // 0.45 until 2026-11-01 (owner: "much more wind sway"), then 1.0 and 0.7, both too strong in calm
    // air for the owner; 0.5 keeps each limb visibly working on its own
    let b = (dir * (0.25 + along) + perp * across) * (amp * w * 0.5 * gust);
    // LEAF RIPPLE (SpeedTree's third wind layer, 2026-11-05): a small fast shimmer keyed to the
    // vertex's own phase times 37, so the separate leaves of one twig (whose phases differ by a few
    // hundredths, PoseidonTools --individual-leaves) flutter independently while their limb still
    // swings as one. Centimetres, growing with the limb weight; the trunk (w = 0) never moves.
    let rp = ph * 37.0;
    let r = min(amp * w * 0.04 * gust, 0.03);
    let ripple = vec3<f32>(perp.x * sin(t * 6.3 + rp), 0.6 * sin(t * 7.9 + rp * 1.3), perp.y * sin(t * 6.3 + rp)) * r;
    return vec3<f32>(b.x, -0.1 * abs(along) * amp * w, b.y) + ripple;
}
// BRANCH-WIND instance variation (owner, 2026-11-01: "slight variation so no tree is the same as
// another"): a stable 0..1 hash of a generated tree's own world position. Its limbs' phases are offset
// by it (two copies of one model no longer swing in lockstep) and the vertex shader hands its 16-step
// bucket to the fragment shader in the integer part of uv1.x for a colour shift (gpu_driven.wgsl).
// Zero outside the BRANCH-WIND band, so every other model is untouched.
fn tree_instance_hash(uv1: vec2<f32>, xz: vec2<f32>) -> f32 {
    if (!(uv1.y < -2.9 && uv1.y > -5.1)) {
        return 0.0;
    }
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz * 4.0)));
    var h = c.x * 747796405u + c.y * 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return f32(h & 0xffffu) / 65536.0;
}
// SEASON-LEAVES (owner, 2026-11-05: fewer leaves on the trees in autumn and winter). `loss` is the
// share of a generated tree's leaves the season has taken, 0..1 (0 = the summer crown; set from the
// mission date by EngineWgpu, OP_TREE_SEASON overrides; Poseidon/World/Weather/SeasonFoliage.hpp).
// A leaf is a CUTOUT section in the BRANCH-WIND band. Its key is its own phase uv1.x, which every
// vertex of one leaf shares (TreeGenerator: an individual leaf jitters its limb's phase, a card carries
// the limb's), hashed with the tree's instance hash so two copies of one model shed different leaves.
// The band test uses uv1.y's range, not the weight (one leaf's vertices differ in weight, and a leaf
// at the trunk has weight 0 at its base): every vertex of a leaf takes the same decision. A gone leaf
// is collapsed by its vertex shader (clip w = 0, as the velocity pass collapses a still plant), so
// colour, prepass, velocity and the cascades lose the same leaf with no fragment test and no fill.
// Bark, twigs, stock models and every non-cutout section are never touched, nor an EVERGREEN tree's
// needles: TreeGenerator adds kEvergreenPhaseMark (64, whole turns of the phase, so the wind is
// unchanged) to their u1, read here as uv1.x >= 32.
const SEASON_EVERGREEN_U: f32 = 32.0;
fn season_leaf_key(uv1x: f32, tree_h: f32) -> f32 {
    var h = bitcast<u32>(uv1x) ^ (u32(tree_h * 65536.0) * 2654435761u);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    return f32(h & 0xffffu) / 65536.0;
}
fn season_leaf_gone(uv1: vec2<f32>, tree_h: f32, cutout: bool, loss: f32) -> bool {
    if (!cutout || loss <= 0.0 || !(uv1.y < -2.9 && uv1.y > -5.1) || uv1.x >= SEASON_EVERGREEN_U) {
        return false;
    }
    return season_leaf_key(uv1.x, tree_h) < loss;
}
fn branch_sway_with(uv1: vec2<f32>, fd: vec4<f32>, fe: vec4<f32>) -> vec3<f32> {
    return branch_sway_at(uv1, fd.x, fe.x * fd.y, vec2<f32>(fd.z, fd.w), fe.y);
}

// LEAF-FLUTTER (owner, 2026-11-14: "i really want that!"): every real leaf piece of a Grove near level
// (Grove Studio `--near-leaves`) flutters on its own, as in Grove Studio's preview (solstice-render
// scene.wgsl `vegetation_wind`, INSTANCE_WIND_LEAF). Grove's P3D writer carries, per leaf vertex, the
// band uv1.y = -9.5 - tip (tip 0 at the stalk .. 1 at the leaf tip) and uv1.x = branch id + a 10-bit
// key of the leaf piece in the fraction (grove-studio poseidon.rs `leaf_flutter_uv1`). Twig cards, bark
// and every other model carry no band and are untouched. The stalk (tip 0) never moves, so the leaf stays
// on its twig; the tip travels with tip^2, scaled by the height exposure (4 m), the wind amplitude
// (normalised to the reference strength 0.6) and the gust, on top of the whole-tree and limb motion.
// `k` is the strength (override `leaf_flutter`, WGR_LEAF_FLUTTER / WGR_LEAF_FLUTTER_STRENGTH; 0 = off).
// Closed form in (vertex, lanes): the velocity pass evaluates it with last frame's lanes.
// 0.012 m at first (Grove's preview scale, 0.004 x its leaves): invisible past ~3 m in game, and the
// calm-air amplitude (0.2 x the reference) made it 2 mm (look run 2026-11-14, frame diffs on = off);
// 0.04 with a 0.6 calm floor still read as nothing at 5-15 m, x8 (0.32) was busy: 0.1.
const LEAF_FLUTTER_TIP_M: f32 = 0.1;
fn leaf_flutter_tip(uv1: vec2<f32>) -> f32 {
    return select(0.0, clamp(-9.5 - uv1.y, 0.0, 1.0), uv1.y < -8.9 && uv1.y > -11.1);
}
// (piece id, tip) of a leaf piece: LEAF-FLUTTER's own band, or the BRANCH-WIND Grove band (grove_wind_*,
// which carries the tip in its y payload and keys the piece by a hash of its chain and key bits).
fn leaf_flutter_piece(uv1: vec2<f32>) -> vec2<f32> {
    if (grove_wind_band(uv1)) {
        let py = grove_wind_py(uv1.y);
        if (((py >> 25u) & 1u) == 0u) {
            return vec2<f32>(0.0);
        }
        var h = grove_wind_px(uv1.x) ^ ((py & 0x1C3FFFFFu) * 0x9E3779B1u);
        h = (h ^ (h >> 16u)) * 0x7feb352du;
        h = h ^ (h >> 15u);
        return vec2<f32>(f32(h & 0x3FFFu), f32((py >> 22u) & 7u) / 7.0);
    }
    return vec2<f32>(floor(uv1.x) + fract(uv1.x) * 1024.0, leaf_flutter_tip(uv1));
}
fn leaf_flutter_at(uv1: vec2<f32>, model_y: f32, phase_xz: vec2<f32>, k: f32, amp: f32, t: f32,
                   dir: vec2<f32>, gust_frac: f32) -> vec3<f32> {
    let piece = leaf_flutter_piece(uv1);
    let tip = piece.y;
    if (k <= 0.0 || amp <= 0.0 || tip <= 0.0) {
        return vec3<f32>(0.0);
    }
    let id = piece.x;
    let individual = id * 2.39996323 + dot(phase_xz, vec2<f32>(0.37, 0.29));
    let side = vec2<f32>(-dir.y, dir.x);
    let f = dir * sin(t * 4.0 + individual) + side * sin(t * 3.1 + individual * 1.37);
    let exposure = clamp(max(model_y, 0.0) / 4.0, 0.0, 1.0);
    // leaves flutter in a breeze that barely moves a limb: a floor of 0.6 of the reference response
    let wind = clamp(amp / 0.6, 0.6, 2.5) * (1.0 + 0.65 * max(gust_frac, 0.0));
    let m = f * (LEAF_FLUTTER_TIP_M * k * wind * exposure * tip * tip);
    // a little lift with the flutter, so a leaf turns rather than slides (a third of the travel)
    return vec3<f32>(m.x, 0.33 * LEAF_FLUTTER_TIP_M * k * wind * exposure * tip * tip * sin(t * 5.3 + individual * 0.71), m.y);
}
fn leaf_flutter_with(uv1: vec2<f32>, model_y: f32, phase_xz: vec2<f32>, k: f32, fd: vec4<f32>, fe: vec4<f32>) -> vec3<f32> {
    return leaf_flutter_at(uv1, model_y, phase_xz, k, fd.x, fe.x * fd.y, vec2<f32>(fd.z, fd.w), fe.y);
}

// BRANCH-WIND on Grove trees (owner, 2026-11-15: "branches do not move individually in the wind the way they
// do in Grove Studio"). Grove's P3D writer (grove-studio src/branch_wind.rs) gives every vertex of every game
// level, in uv1, the chain of the branch it hangs on: up to three links from the trunk out (limb, branch,
// twig), each with the LEVER from the link's own pivot to the point where the vertex's chain leaves it, a phase
// seed and a stiffness. A child's base carries its parent's lever at the attachment, so the sum below is the
// same on both sides of every joint (no tearing, no table). Each link swings about its pivot as in Grove
// Studio's preview (hierarchy_wind.wgsl): angle = GROVE_WIND_RAD x wind x flexibility x a damped-spring response
// (spring_response: the steady-state answer of a damped oscillator, a stiffness-dependent gain and lag), the
// lever moved perpendicular to itself (the wind's component across the stem, so a stem does not stretch),
// small angles (no rotation of normals). The band is uv1.y <= -16 (bit patterns of normal floats; every other
// band is above -12). The trunk bend (veg_sway_with) and LEAF-FLUTTER stay as they are, on top.
// `k`: strength (override `branch_wind`, WGR_BRANCH_WIND=0 off, WGR_BRANCH_WIND_STRENGTH). Computed in model
// space and turned by the instance's 3x3 (`rot`, with its scale), so a proxy tree's yaw and lean carry it.
// Closed form in (vertex, lanes): the velocity pass evaluates it with last frame's lanes.
const GROVE_WIND_LEVER_MAX: f32 = 16.0;
const GROVE_WIND_TWIG_LEVER_MAX: f32 = 4.0;
// Grove's angle scale is 0.045 per unit wind; at it, and with the plain wind response, a calm day (the engine's
// calm floor: amp = 0.2 x the reference) moved a 5 m limb 4 cm and on/off clips could not be told apart
// (look run on1/off1 2026-11-15). 0.06 with LEAF-FLUTTER's floor of 0.6 of the reference response gives the
// look of strength 4 at calm (s4 run: the limbs visibly work, no joint opened).
const GROVE_WIND_RAD: f32 = 0.06;
const GROVE_WIND_CALM: f32 = 0.6;
const GROVE_WIND_LINK_MAX: f32 = 0.12; // Grove's clamp per link (rad)
// The most one vertex may move, metres at the reference wind and k = 1 (cull.rs sway_pad_bits pads by it).
const GROVE_WIND_CAP_M: f32 = 0.6;
fn grove_wind_band(uv1: vec2<f32>) -> bool {
    let by = bitcast<u32>(uv1.y);
    let e = (by >> 23u) & 255u;
    return (by >> 31u) == 1u && e >= 131u && e <= 194u;
}
fn grove_wind_px(x: f32) -> u32 {
    let b = bitcast<u32>(x);
    return ((b >> 31u) << 30u) | ((((b >> 23u) & 255u) - 32u) << 23u) | (b & 0x7FFFFFu);
}
fn grove_wind_py(y: f32) -> u32 {
    let b = bitcast<u32>(y);
    return ((((b >> 23u) & 255u) - 131u) << 23u) | (b & 0x7FFFFFu);
}
// One link: its lever `lv` (model space), its 0..15 seed and 0..1 stiffness; `w`/`sd` the wind and across-wind
// directions in model space; `ang` the angle per unit response. `stem`: false on the twig slot (no direction
// stored: moved with the wind as is).
fn grove_wind_link(lv: vec3<f32>, seed: f32, stiff: f32, stem: bool, w: vec3<f32>, sd: vec3<f32>, t: f32,
                   ph0: f32, ang: f32) -> vec3<f32> {
    let l = length(lv);
    if (l < 1.0e-4) {
        return vec3<f32>(0.0);
    }
    let d = lv / l;
    let ph = ph0 + seed * 0.39269908;
    let natural = 2.6 * (1.0 + stiff);
    // One spring solve per link (at the main drive, 1.31 rad/s); the two other drives reuse its gain and scale
    // its lag by their frequency ratio. Three full solves (3 atan2 + 3 length) cost +1.6 / +2.7 ms at the
    // stand / edge poses (2026-11-15); the lag error of the shortcut is a few degrees.
    let re = natural * natural - 1.7161;
    let im = 2.0 * 0.61 * natural * 1.31;
    let gain = min(natural * natural / max(length(vec2<f32>(re, im)), 0.001), 1.6);
    let lag = atan2(im, re);
    let along = gain * (0.75 * sin(t * 1.31 + ph - lag) + 0.25 * sin(t * 2.11 + ph * 1.7 - lag * 1.61));
    let side = gain * 0.45 * sin(t * 1.73 + ph * 1.3 - lag * 1.32);
    let wa = select(w, w - dot(w, d) * d, stem);
    let sa = select(sd, sd - dot(sd, d) * d, stem);
    let flex = mix(1.0, 0.2, stiff);
    let m = (wa * (0.2 + along) + sa * side) * (ang * flex);
    // Grove's clamp per link, as a travel of the lever
    let ml = length(m);
    return m * (l * min(1.0, GROVE_WIND_LINK_MAX / max(ml, 1.0e-6)));
}
fn grove_wind_slot(s: u32) -> vec4<f32> {
    let az = f32(s & 31u) * 0.19634954 - 3.14159265;
    let el = (f32((s >> 5u) & 7u) + 0.5) * 0.39269908 - 1.57079633;
    let q = f32((s >> 8u) & 127u) / 127.0;
    let l = q * q * GROVE_WIND_LEVER_MAX;
    return vec4<f32>(cos(el) * cos(az) * l, sin(el) * l, cos(el) * sin(az) * l, 0.0);
}
// The world offset of a Grove vertex (0 outside the band). `rot`: the instance's model->world 3x3.
fn grove_branch_wind_at(uv1: vec2<f32>, rot: mat3x3<f32>, phase_xz: vec2<f32>, k: f32, amp: f32, t: f32,
                        dir: vec2<f32>, gust_frac: f32) -> vec3<f32> {
    let dl = length(dir);
    if (k <= 0.0 || amp <= 0.0 || dl < 1.0e-5 || !grove_wind_band(uv1)) {
        return vec3<f32>(0.0);
    }
    let px = grove_wind_px(uv1.x);
    let py = grove_wind_py(uv1.y);
    // the wind into model space (Grove: through the transposed 3x3), unit, times |dir|
    let rt = transpose(rot);
    let w = normalize(rt * vec3<f32>(dir.x, 0.0, dir.y)) * min(dl, 1.0);
    let sd = normalize(rt * vec3<f32>(-dir.y, 0.0, dir.x)) * min(dl, 1.0);
    let wind = clamp(amp / 0.6, GROVE_WIND_CALM, 2.5) * (1.0 + 0.65 * max(gust_frac, 0.0));
    let ang = GROVE_WIND_RAD * k * wind;
    let ph0 = dot(phase_xz, vec2<f32>(0.37, 0.29));
    let s1 = px & 0x3FFFFFu;
    let s2 = py & 0x3FFFFFu;
    var m = grove_wind_link(grove_wind_slot(s1).xyz, f32((s1 >> 15u) & 15u), f32((s1 >> 19u) & 7u) / 7.0, true,
                            w, sd, t, ph0, ang);
    m = m + grove_wind_link(grove_wind_slot(s2).xyz, f32((s2 >> 15u) & 15u), f32((s2 >> 19u) & 7u) / 7.0, true,
                            w, sd, t, ph0 + 1.7, ang);
    let tq = f32((px >> 22u) & 63u) / 63.0;
    m = m + grove_wind_link(vec3<f32>(0.0, tq * tq * GROVE_WIND_TWIG_LEVER_MAX, 0.0), f32((px >> 28u) & 7u) * 2.0,
                            0.0, false, w, sd, t, ph0 + 3.1, ang);
    let o = rot * m;
    let cap = GROVE_WIND_CAP_M * k * wind;
    let ol = length(o);
    return o * min(1.0, cap / max(ol, 1.0e-6));
}
fn grove_branch_wind_with(uv1: vec2<f32>, rot: mat3x3<f32>, phase_xz: vec2<f32>, k: f32, fd: vec4<f32>,
                          fe: vec4<f32>) -> vec3<f32> {
    return grove_branch_wind_at(uv1, rot, phase_xz, k, fd.x, fe.x * fd.y, vec2<f32>(fd.z, fd.w), fe.y);
}

// `model_y`  : the vertex's UNDEFORMED model-space height (metres above the model origin).
// `phase_xz` : an ABSOLUTE world XZ used only to decorrelate neighbouring plants. Absolute,
//              not camera-relative: both shaders work camera-relative, and seeding the phase
//              from a camera-relative position makes every plant swim as the camera walks.
// `leaf`     : 1 on cutout (leaf) sections, 0 on the solid trunk -- flutter is leaves-only,
//              otherwise a trunk visibly buzzes.
//              -1 selects the native tree's coherent, material-independent shear.
// Returns a WORLD-space horizontal offset (Y is always 0: this bends, it does not lift).
fn veg_sway_with(model_y: f32, phase_xz: vec2<f32>, leaf: f32, fd: vec4<f32>, fe: vec4<f32>) -> vec3<f32> {
    let amp = fd.x;
    if (amp <= 0.0) {
        return vec3<f32>(0.0, 0.0, 0.0);
    }
    let t = fe.x * fd.y;
    let dir = vec2<f32>(fd.z, fd.w);
    // Height response. Clamped so a merged forest patch or a mis-scaled import cannot throw a
    // vertex hundreds of metres -- an unbounded pow() here is a whole-world corruption, not a
    // cosmetic error.
    let hn = clamp(max(model_y, 0.0) / VEG_SWAY_HEIGHT_REF, 0.0, 3.0);
    // Exponent > 1 keeps the lower trunk planted, so the tree bends instead of sliding.
    // Native trees lack imported branch attachment weights. An affine shear
    // commutes with mesh interpolation, so a coarse trunk and a fine crown stay
    // attached. Negative leaf is this mode on EVERY section, not an alpha flag.
    let coherent_hs = model_y / VEG_SWAY_HEIGHT_REF * (1.6 / max(fe.w, 0.25));
    let hs = select(pow(hn, fe.w), coherent_hs, leaf < 0.0);
    let ph = dot(veg_sway_phase(phase_xz, leaf), vec2<f32>(0.37, 0.29));
    // Two incommensurate frequencies, so the canopy builds and decays instead of ticking like
    // a metronome. The gust term rides in from the wind AUTHORITY (WindSample::gustFraction),
    // the same number the grass field and the cloud deck answer to.
    let gust = 1.0 + 0.65 * fe.y;
    let s = sin(t * 0.9 + ph) * 0.65 + sin(t * 1.63 + ph * 1.7) * 0.35;
    var bend = dir * (amp * hs * s * gust);
    if (leaf > 0.0) {
        // Leaf flutter: small, fast, and ACROSS the wind as well as along it. Along-wind-only
        // flutter reads as the whole tree shaking; the cross term is what reads as leaves.
        let f = fe.z * leaf;
        let perp = vec2<f32>(-dir.y, dir.x);
        // Cutout sections also contain branch attachments, not just leaf tips.
        // Keep their extra motion centimetre-sized rather than scaling an entire
        // crown away from its solid trunk in tall trees / strong wind. Shared
        // trunk bending above remains unchanged; velocity paths use the same cap.
        bend = bend + (dir * sin(t * 5.7 + ph * 3.1) + perp * sin(t * 4.3 + ph * 2.3)) *
                          (min(amp * hs * 0.22 * gust, 0.025) * f);
    }
    return vec3<f32>(bend.x, 0.0, bend.y);
}

// ------------------------------------------------------------------------------------------------
// GROVE-SEASONS (owner, 2026-11-17: fewer leaves on the Grove trees in autumn and winter, by the date the
// game is played; "just make it realistic"). Everything is runtime: the generated trees keep their summer
// geometry and atlases; the season only removes and recolours leaves.
//
// Inputs: the section's season KIND (SectionMaterial.flags bits 26-28, set by EngineWgpu only with
// OP_GROVE_SEASONS (default on); 0 = untouched, so with the flag off none of this runs), the two lanes
// (frame.relief.z/w, ShadowPassUbo cam_pos.w: `loss` 0 summer .. 1 bare, `turn` 0..1 autumn colour and
// -1..0 spring freshness; SeasonFoliage::GroveSeasonOnDay) and a 16-bit per-tree SEED.
// Per tree the wood's curve is shifted by its species' lead (birch early, oak late) plus +-10 days of its
// own, so a forest does not change in lockstep. Beech, hornbeam and oak keep 5-13 % dry leaves in winter.
//
// What goes:
//  * a near-level leaf PIECE (Grove's BRANCH-WIND band with the leaf bit, or the LEAF-FLUTTER band) whose
//    hashed key falls under the tree's loss collapses in its vertex shaders (every pass, no fill);
//  * on a twig / branch / limb CARD (every level past near, and the very far crossed cards) the LEAF texels
//    (green-dominant; the baked twig wood of the cards is brown and stays) go in organic patches -- a smooth
//    value noise over the atlas, keyed by the tree -- in every alpha test (colour, prepass, shadow, velocity).
//    Past ~30 m some of them stay as twig grey-brown "haze" (`haze` share), so a bare crown far away still
//    reads as a fine-twig crown and not as a trunk with nothing on it.
const GROVE_SEASON_EVERGREEN: u32 = 7u;
const GROVE_LEAF_TEXEL: f32 = 0.12;
fn grove_season_kind(flags: u32) -> u32 {
    return (flags >> 26u) & 7u;
}
fn grove_season_mix(x: u32) -> u32 {
    var h = x * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
// 16-bit seed of the tree standing at `xz` (its instance centre, or a forest patch's crown centre).
fn grove_tree_seed(xz: vec2<f32>) -> u32 {
    let c = bitcast<vec2<u32>>(vec2<i32>(floor(xz * 2.0)));
    return grove_season_mix(c.x ^ grove_season_mix(c.y + 0x9e3779b9u)) & 0xffffu;
}
// Days a species is ahead of the wood (autumn: colours and drops earlier; spring: leafs out earlier).
fn grove_kind_lead(kind: u32, spring: bool) -> f32 {
    // 1 generic, 2 beech/hornbeam, 3 oak/chestnut, 4 yellow (birch, lime, aspen...), 5 red (maple...), 6 shrub
    if (spring) {
        return select(select(select(select(select(0.0, 2.0, kind == 2u), -6.0, kind == 3u), 7.0, kind == 4u),
                             2.0, kind == 5u), 8.0, kind == 6u);
    }
    return select(select(select(select(0.0, -8.0, kind == 3u), 6.0, kind == 4u), 3.0, kind == 5u), 2.0, kind == 6u);
}
// The tree's own share of leaves gone. 0 for kind 0 / evergreen, and 0 whenever the wood's loss is 0.
fn grove_season_loss(loss: f32, turn: f32, kind: u32, seed: u32) -> f32 {
    if (!(loss > 0.0) || kind == 0u || kind == GROVE_SEASON_EVERGREEN) {
        return 0.0;
    }
    let spring = turn < 0.0;
    let r = f32(seed & 0xffu) / 255.0 * 2.0 - 1.0;
    let lead = grove_kind_lead(kind, spring) + 10.0 * r;
    // the slope of the curve (~0.03 per day at its steepest), shaped by how far into the change the wood is
    let s = 2.0 * sqrt(max(loss * (1.0 - loss), 0.0));
    let l = clamp(loss + select(1.0, -1.0, spring) * lead * 0.03 * s, 0.0, 1.0);
    // marcescence: beech, hornbeam and oak hold dry leaves through the winter, some trees more
    let keep = select(0.01, 0.05 + 0.08 * f32((seed >> 8u) & 0xffu) / 255.0, kind == 2u || kind == 3u);
    return min(l, 1.0 - keep);
}
// The own autumn colour progress of the tree (spring freshness passes through unchanged).
fn grove_season_turn(turn: f32, kind: u32, seed: u32) -> f32 {
    if (!(turn > 0.0) || kind == 0u || kind == GROVE_SEASON_EVERGREEN) {
        return min(turn, 0.0);
    }
    let r = f32((seed >> 4u) & 0xffu) / 255.0 * 2.0 - 1.0;
    let lead = grove_kind_lead(kind, false) + 10.0 * r;
    let s = 2.0 * sqrt(max(turn * (1.0 - turn), 0.0));
    return clamp(turn + lead * 0.03 * s, 0.0, 1.0);
}
// Near-level leaf piece: its key 0..1 (constant over the piece), or -1 when the vertex is not a leaf piece.
fn grove_piece_key(uv1: vec2<f32>, seed: u32) -> f32 {
    var h = 0u;
    if (grove_wind_band(uv1)) {
        let py = grove_wind_py(uv1.y);
        if (((py >> 25u) & 1u) == 0u) {
            return -1.0;
        }
        // the tip bits (22-24) differ over a piece; everything else is its stalk
        h = grove_wind_px(uv1.x) ^ ((py & 0x1C3FFFFFu) * 0x9E3779B1u);
    } else if (uv1.y < -8.9 && uv1.y > -11.1) {
        h = bitcast<u32>(uv1.x) * 0x9E3779B1u; // LEAF-FLUTTER band: uv1.x = branch id + the piece key
    } else {
        return -1.0;
    }
    h = h ^ (seed * 0x85ebca6bu);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    return f32(h & 0xffffu) / 65536.0;
}
// `cutout`: the section is alpha-tested. Only the OPAQUE near-level leaf pieces (`_leaves_co`) are dropped
// whole here; a card (alpha-tested) keeps its geometry and loses leaf texels in the alpha test instead. Look
// run 3 (2026-11-18): far cards carry the LEAF-FLUTTER band with a key that differs per vertex, so one
// collapsed corner killed the card and every far crown vanished from ~25 % loss on.
fn grove_piece_gone(uv1: vec2<f32>, flags: u32, seed: u32, loss: f32, turn: f32, cutout: bool) -> bool {
    let kind = grove_season_kind(flags);
    if (cutout || kind == 0u || !(loss > 0.0)) {
        return false;
    }
    let l = grove_season_loss(loss, turn, kind, seed);
    return l > 0.0 && grove_piece_key(uv1, seed) < l;
}
// How green-dominant (a leaf, not the baked twig wood of a card or bark) a linear texel is, 0..1.
fn grove_season_leafness(rgb: vec3<f32>) -> f32 {
    return smoothstep(0.0, 0.12, (rgb.g - max(rgb.r, rgb.b)) / max(rgb.g, 1e-4));
}
fn grove_season_cell(c: vec2<f32>, seed: u32) -> f32 {
    let i = bitcast<vec2<u32>>(vec2<i32>(c));
    return f32(grove_season_mix((i.x * 1597334677u) ^ grove_season_mix(i.y ^ (seed * 3812015801u))) & 0xffffu) / 65535.0;
}
// Noise cells across the atlas for a fragment whose uv footprint is `fw` (fwidth(uv)): 80 (a few leaves of a
// near twig card) while a cell covers at least ~4 pixels, halved per octave as the card shrinks on screen, so
// the fallen patches never go sub-pixel. A sub-pixel pattern is noise the temporal upscaler averages away: the
// first look run (2026-11-18) lost every crown past ~100 m in November that way.
fn grove_season_cells(fw: vec2<f32>) -> f32 {
    let per_px = max(fw.x, fw.y) * 80.0;
    let k = clamp(ceil(log2(max(per_px * 4.0, 1e-6))), 0.0, 3.0);
    return 80.0 / exp2(k);
}
// Smooth value noise over the atlas (`cells` per atlas edge), remapped toward uniform so `share` of the leaf
// area falls under it.
fn grove_season_noise(uv: vec2<f32>, seed: u32, cells: f32) -> f32 {
    let p = fract(uv) * cells;
    let i = floor(p);
    let f = p - i;
    let u = f * f * (3.0 - 2.0 * f);
    let a = grove_season_cell(i, seed);
    let b = grove_season_cell(i + vec2<f32>(1.0, 0.0), seed);
    let c = grove_season_cell(i + vec2<f32>(0.0, 1.0), seed);
    let d = grove_season_cell(i + vec2<f32>(1.0, 1.0), seed);
    let n = mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
    return smoothstep(0.12, 0.88, n);
}
// A card texel: 0 = keep as it is, 1 = gone, 2 = kept as twig haze (the colour pass greys it).
// `haze`: the share of the fallen leaf area that stays as fine-twig haze (grove_season_haze).
fn grove_card_texel(uv: vec2<f32>, rgb: vec3<f32>, flags: u32, seed: u32, loss: f32, turn: f32, haze: f32,
                    cells: f32) -> u32 {
    let kind = grove_season_kind(flags);
    if (kind == 0u || !(loss > 0.0)) {
        return 0u;
    }
    let l = grove_season_loss(loss, turn, kind, seed);
    // 0.12, not 0.5: a far card's mip mixes its leaves with dark baked shading and twig wood, and the
    // half-green texels it keeps were what made a bare far wood read as a dense dark mass (look run 6).
    if (!(l > 0.0) || grove_season_leafness(rgb) < GROVE_LEAF_TEXEL) {
        return 0u;
    }
    let n = grove_season_noise(uv, seed, cells);
    if (n >= l) {
        return 0u;
    }
    // the haze survivors: the lowest part of the fallen range, so they thin out as smoothly as the leaves
    return select(1u, 2u, n < l * haze);
}
// Twig haze share by camera distance: a near card shows its own baked twigs; far away the fine twigs of a
// bare crown blur into a grey-brown haze that the mips of the cards no longer carry. Only once most leaves
// are down, so an autumn crown keeps its gaps.
// Look run 4 (January, aerial): 60 % haze turned a bare wood into dense dark-maroon crowns; a real bare wood
// seen from 100-300 m shows its floor through a light grey-brown veil.
fn grove_season_haze(dist: f32, loss: f32) -> f32 {
    return mix(0.05, 0.28, smoothstep(40.0, 300.0, dist)) * smoothstep(0.5, 1.0, loss);
}
const GROVE_TWIG_HAZE: vec3<f32> = vec3<f32>(0.205, 0.175, 0.145);
