//! FIRE-001: volumetric fire, stage 1 of porting dgreenheck/threejs-fire-pro (MIT, (c) 2026
//! Daniel Greenheck; see CREDITS.md and the shader headers for what each file ports).
//!
//! Up to `MAX_FIRES` fires near the camera each get a dense box of `NX x NY x NZ` cells (and
//! smoke whose source has stopped keeps a box until it has thinned out, up to `MAX_BOXES` in all)
//! standing on the ground under the fire, sized to it. Each box runs Fire Pro's solver
//! (`fire_sim.wgsl`) at a fixed 60 Hz, at most one step a drawn frame (Fire Pro: it slows rather
//! than skipping), and one full-screen pass (`fire_march.wgsl`) draws them all into the lit
//! scene after the opaque world, the water and the clouds, beside the volumetric smoke.
//!
//! The engine reports its fires every frame (`wgr_set_fire_sources`); a box whose fire stops
//! being reported fades out over a second and is freed. `WGR_FIRE=0` turns the system off.

use std::time::Instant;

mod froxel;
pub use froxel::SmokeInput;

pub const MAX_FIRES: usize = 6;
/// Boxes in all: the `MAX_FIRES` nearest burning fires plus smoke that has lost its source and is
/// thinning out. A barrage used to hand the seventh burst a box by deleting the oldest one, smoke
/// and all, mid-air (owner, 2026-10-31: "make it that if something smokes, it will smoke for a
/// long time, and then gradually dissipate"). Smoke past `FREEZE_AFTER` coasts (SMOKE-COAST: three
/// passes every other step instead of the full solve), so the extra boxes cost mostly the march.
pub const MAX_BOXES: usize = 12;
/// Seconds a sourceless cloud keeps being solved in full before it coasts (SMOKE-COAST: it rides
/// the wind in its moving box while its smoke goes on being advected and dissipating).
const FREEZE_AFTER: f32 = 6.0;
/// SMOKE-COAST: how fast (1/s) a coasting cloud's own motion, left after the box takes over its
/// drift, calms down -- a few seconds of churn, then it hangs and thins.
const COAST_DAMPING: f32 = 0.35;

/// SMOKE-COAST (owner, 2026-11-29: "if there is more than one explosion and it is viewed from the
/// distance, the explosion and smoke become static as a freeze frame, and the explosion smoke set just
/// flies away without dissolving"). A cloud past `FREEZE_AFTER` used to be FROZEN: not solved at all,
/// its box only carried along the wind -- a still picture flying away whole, at full density until the
/// second half of its linger, since its dissipation was the solver's. Now it coasts (`coast_grid`).
/// WGR_FIRE_COAST=0 brings the freeze back (polled every frame, so a harness can A/B it in one run).
fn coast_enabled() -> bool {
    std::env::var("WGR_FIRE_COAST").as_deref() != Ok("0")
}

/// What a box's solver does this step (see `Grid::frozen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SimMode {
    /// every pass, emission and forces
    Full,
    /// SMOKE-COAST: advection and dissipation only, every other step at twice the step
    Coast,
    /// the old freeze (WGR_FIRE_COAST=0), or a box being handed to the puff field
    Skip,
}

fn sim_mode(frozen: bool, evict: bool, coast: bool) -> SimMode {
    if evict {
        SimMode::Skip
    } else if !frozen {
        SimMode::Full
    } else if coast {
        SimMode::Coast
    } else {
        SimMode::Skip
    }
}

/// SMOKE-COAST: the drift a box carries (world x/z of `drift` and the rise), in the box's frame.
fn drift_in_box(drift: [f32; 2], yaw: f32) -> [f32; 3] {
    let (sn, cs) = yaw.sin_cos();
    [drift[0] * cs + drift[1] * sn, FROZEN_RISE, -drift[0] * sn + drift[1] * cs]
}

/// m/s a box no longer solved in full rises (warm smoke, and it keeps the plume off the ground)
const FROZEN_RISE: f32 = 0.25;
const NX: u32 = 40;
const NY: u32 = 72;
const NZ: u32 = 40;
/// A smoke-only plume in a breeze gets a box turned to face the wind and long that way: PX cells
/// downwind, PY up, PZ across. The axis-aligned box was as wide as it was deep, so a drifting
/// plume hit its downwind wall within a few metres and the old puffs carried the rest.
const PX: u32 = 112;
const PY: u32 = 48;
const PZ: u32 = 48;
/// A wreck's column (kind 4) in a breeze: a longer, taller wind-turned box than a grenade's, so the
/// black smoke goes far before the 2001 puffs take it on (FireStackLengthRatio on the engine side).
const STACK_X: u32 = 176;
const STACK_Y: u32 = 56;
const STACK_Z: u32 = 48;
/// ... and in calm air an upright box three widths tall: smoke with no wind climbs.
const STACK_UP_X: u32 = 40;
const STACK_UP_Y: u32 = 120;
/// A wreck's flames in a breeze (> 2 m/s): a wind-turned box, its fire a fifth of the way in
/// from the upwind end, 48 cells across the wind like the upright box's 40 but finer.
const WRECK_X: u32 = 88;
const WRECK_Y: u32 = 72;
const WRECK_Z: u32 = 48;
/// below this wind (m/s) a plume rises: the upright box
const PLUME_WIND: f32 = 0.8;
/// SMOKE-WIND: seconds a box's drift (and a ghost's) takes to follow a change of the wind -- the
/// time constant the 2001 puffs use too (Smokes.cpp LegacySmokeWindRelax), so the two agree.
pub(crate) const WIND_RELAX: f32 = 1.2;

/// SMOKE-WIND: a plume's box is turned to the wind when it is made. When the wind turns further
/// than this (rad) from the box -- or rises from calm under an upright box -- the box is retired
/// (its smoke frozen, drifting on with the wind as a whole) and a new one is made along the new wind:
/// the old box's walls cut the bent plume off a couple of metres from its source.
const TURN_ANGLE: f32 = 0.7;
/// ... but not more often than this (seconds of the box's own clock), so a gusty wind cannot churn boxes
const TURN_MIN_AGE: f32 = 5.0;
/// retired boxes get keys no source reports (a source's key is an address hash or 0x4000_0001 + 2n)
const RETIRED_KEY: u32 = 0xC000_0000;

/// SMOKE-WIND: the share of the gap to the wind closed over `dt` (implicit Euler of exp(-dt/tau)).
pub(crate) fn wind_blend(dt: f32) -> f32 {
    if dt > 0.0 { dt / (WIND_RELAX + dt) } else { 0.0 }
}
const JACOBI: u32 = 24;
/// FIRE-MG: WGR_FIRE_MG=N solves the pressure with N multigrid V-cycles (fire_sim.wgsl cs_mg_*)
/// instead of the JACOBI sweeps; 0 or unset keeps the Jacobi solve. One V(2,2) cycle costs about
/// seven fine-grid sweeps against the Jacobi solve's 24 and removes the large-scale error Jacobi
/// leaves behind.
/// FIRE-LIGHT (WGR_FIRE_LIGHT=1): each box keeps a half-resolution light volume (fire_sim.wgsl
/// cs_light) rebuilt after every step; the march reads its smoke shadows from it in one fetch
/// instead of marching toward the sun and the sky per sample, and lights the smoke with the
/// flames' own glow. Off by default until the owner picks it from A/B captures.
fn fire_light_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_LIGHT").as_deref() == Ok("1"))
}

/// SMOKE-LOOK (`WGR_SMOKE_LOOK=<bits>`, 15 = all, 0 = the earlier look): four ideas from
/// mjurczyk/openvdb (MIT; frameSpectrum.js, its phase and diffusion notes in CHANGELOG.md), not its
/// code, applied where the froxel grid lights each froxel once:
///   1 -- spectral extinction: the shadows toward the sun, the sky, the ground and the flames are
///        taken per colour channel, sigma(lambda) = sigma(550 nm) * (lambda / 550)^-angstrom, so
///        light deep in a plume comes out warm; smoke 1.3 (biomass 1.2-2.5, black carbon ~1,
///        Dubovik 2002), thrown earth 0.3 (dust -0.1-0.7). The view ray's own transmittance stays
///        grey: the composite blends with one alpha.
///   2 -- a dual-lobe phase: a weak back lobe (g -0.3, 12 %) next to the forward one.
///   4 -- the soot's spectral emissivity (lambda^-1.39) on the thermal emission, at equal luminance.
///   8 -- the sky's light through the smoke attenuated at the diffusion rate,
///        sqrt(3 (1 - a)(1 - g a)) of the extinction, so a pale cloud is not grey under the sky.
/// `WGR_SMOKE_ANGSTROM=<scale>` multiplies the exponents (1 by default).
pub(super) fn smoke_look_bits() -> u32 {
    static V: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_SMOKE_LOOK").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(15))
}
pub(super) fn smoke_angstrom_scale() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_SMOKE_ANGSTROM").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(1.0).max(0.0)
    })
}
/// SMOKE-LOOK's Angstrom exponent of a box's smoke (0 while bit 1 is off)
pub(super) fn box_angstrom(kind: f32) -> f32 {
    if smoke_look_bits() & 1 == 0 {
        return 0.0;
    }
    smoke_angstrom_scale() * if kind > 4.5 { 0.3 } else { 1.3 }
}
/// MarchParams.smoke under SMOKE-LOOK: back-lobe weight, soot emissivity exponent, sky diffusion
/// (1/0), FIRE-FOLDS' strength
pub(super) fn smoke_look_params() -> [f32; 4] {
    let b = smoke_look_bits();
    [
        if b & 2 != 0 { 0.12 } else { 0.0 },
        if b & 4 != 0 { 1.39 } else { 0.0 },
        if b & 8 != 0 { 1.0 } else { 0.0 },
        fire_folds(),
    ]
}

/// WGR_DUDEX_VFX=1: MrDudeX's smoke/dust/spark look (FIRE-FOLDS, FIRE-MS, FIRE-SCATTER, FIRE-PARCELS, BIG_SMOKE_GREY,
/// SOOT_ALBEDO_MIN, BLAST_LIFE, SPARK-VIS, BLAST-FLASH, DUST_BLAST_SOOT) all at once. Owner, 2026-11-18 "lass unseren
/// rauch" and 2026-11-20: off by default, our smoke stays; the single switches below still override it one by one.
/// FIRE-ORIGINAL (MrDudeX, 2026-11-30): it no longer touches the flame's colour or brightness, nor any box that is
/// no explosion -- FIRE-MS, FIRE-SCATTER and the smoke folds act only in the explosion / thrown-earth / smoke-grenade
/// boxes, the flame tongues of FIRE-FOLDS only with `dudex_fire()`. The flame look has its own switch, `dudex_fire()`.
pub(crate) fn dudex_vfx() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_DUDEX_VFX").map(|v| v.trim() != "0" && !v.trim().is_empty()).unwrap_or(false))
}

/// FIRE-ORIGINAL (MrDudeX, 2026-11-30, after his own play test of 0e497a4: "Das Feuer, wenn etwas brennt, ist nun sehr
/// hell und weiss. Das soll wieder komplett rueckgaengig gemacht werden"): WGR_DUDEX_FIRE=1 brings back the VFX flame
/// look of 5a97d3b45 -- HOLDHUE 0.22, COLOR_CURVE 1, BODY 4, CORE 2, the soot-edge glow cut, FIRE-FOLDS' flame tongues,
/// BLAST-LOOK's fireball brightness (5 / 1 / 3000 K) and every VFX smoke lever on EVERY box (burning wrecks, camp
/// fires, craters too). Off by default: the flame is the one of 802ae8743. Not pulled along by WGR_DUDEX_VFX. Read
/// like the other effect values (environment, else vfx-effekte.txt, else 0), so a file line `WGR_DUDEX_FIRE = 1` works too.
/// The single switches (WGR_FIRE_HOLDHUE, ...) still override it either way.
pub(crate) fn dudex_fire() -> bool {
    env_f32("WGR_DUDEX_FIRE", 0.0, 0.0, 1.0) > 0.5
}

/// FIRE-ORIGINAL: the flame-look values and the VFX gates of the march (see `flame_look`).
#[derive(Clone, Copy, Debug, PartialEq)]
struct FlameLook {
    /// look2: hold-hue k, smoke-body edge, relief, fire-colour curve share
    look2: [f32; 4],
    /// look3.x flame body, .y soot edge (albedo; and the glow cut with look8.z), .z hot core
    body: f32,
    soot_edge: f32,
    core: f32,
    /// look8.x: the VFX smoke levers on every box (1) or on the explosion / earth / smoke-grenade boxes only (0)
    all_boxes: bool,
    /// look8.y: FIRE-FOLDS' tongues on the flame (the smoke folds stay with WGR_FIRE_FOLDS)
    folds_flame: bool,
    /// look8.z: FIRE-JANGA's soot-edge cut on the soot GLOW (the flame's brightness); the albedo part stays
    soot_glow_edge: bool,
    /// BLAST-LOOK's fireball look (brightness 5, soot glow 1, 3000 K) instead of 802ae8743's (3, 3, 2630 K)
    blast_glow: bool,
}

/// FIRE-ORIGINAL: the flame look for the switches as `get` reads them (name, default, lo, hi -> value; `env_f32` in
/// the game) and WGR_DUDEX_FIRE. A pure function, so the test can hold it to 802ae8743 without a process environment.
/// Without WGR_DUDEX_FIRE every flame lever is 0 = off (802ae8743 bit for bit in the march); EDGE, RELIEF and
/// SOOT_EDGE keep their E4 values for the explosion's smoke but act on no other box (`all_boxes` false).
/// WGR_DUDEX_VFX plays no part here by construction.
fn flame_look(get: impl Fn(&str, f32, f32, f32) -> f32, fire: bool) -> FlameLook {
    let on = |v: f32| if fire { v } else { 0.0 };
    FlameLook {
        look2: [
            get("WGR_FIRE_HOLDHUE", on(0.22), 0.0, 4.0),
            get("WGR_FIRE_EDGE", 0.35, 0.0, 8.0),
            get("WGR_FIRE_RELIEF", 0.7, 0.0, 1.0),
            get("WGR_FIRE_COLOR_CURVE", on(1.0), 0.0, 1.0),
        ],
        body: get("WGR_FIRE_BODY", on(4.0), 0.0, 10.0),
        soot_edge: get("WGR_FIRE_SOOT_EDGE", 2.0, 0.0, 2.0),
        core: get("WGR_FIRE_CORE", on(2.0), 0.0, 2.0),
        all_boxes: get("WGR_FIRE_VFX_ALL_BOXES", on(1.0), 0.0, 1.0) > 0.5,
        folds_flame: get("WGR_FIRE_FOLDS_FLAME", on(1.0), 0.0, 1.0) > 0.5,
        soot_glow_edge: get("WGR_FIRE_SOOT_EDGE_GLOW", on(1.0), 0.0, 1.0) > 0.5,
        blast_glow: get("WGR_FIRE_BLAST_GLOW", on(1.0), 0.0, 1.0) > 0.5,
    }
}

/// FIRE-ORIGINAL: a box the VFX smoke levers act on without WGR_DUDEX_FIRE -- an explosion (2), its thrown earth (5)
/// and plain smoke (3: grenades, breach dust), frozen as they are. Not: a bed / camp fire (0), a burning wreck (1) and
/// its column (4), a crater's smoulder (3.25) -- the fires that burn, back to 802ae8743.
fn vfx_smoke_kind(kind: f32) -> bool {
    (kind > 1.5 && kind < 2.5) || kind > 4.5 || ((kind > 2.5 && kind < 3.5) && !is_smoulder(kind))
}

/// The march's per-box flame look (brightness, soot glow, flame opacity, temperature K) by kind.
/// FIRE-ORIGINAL: the fireball's BLAST-LOOK values only with `blast_glow` (and BLAST-LOOK on).
fn march_box_look(kind: f32, blast_glow: bool) -> [f32; 4] {
    match kind {
        k if k > 1.5 && k < 2.5 && blast_glow && blast_look() => [5.0, 1.0, 1.0, 3000.0],
        k if k > 1.5 && k < 2.5 => [3.0, 3.0, 1.0, 2630.0],
        // thrown earth does not glow
        k if k > 4.5 => [0.0, 0.0, 0.0, 1000.0],
        k if k > 0.5 && k < 1.5 => [1.4, 1.0, 1.0, 3200.0],
        _ => [0.9, 1.0, 1.0, 3200.0],
    }
}

/// FIRE-MS (WGR_FIRE_MS=x; 0 by default -- 1 under WGR_DUDEX_VFX=1): light scattered more than once
/// lifts the shaded side of pale dust (fire_march.wgsl). r41: a hand grenade's dry dust stood dark.
fn fire_ms() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_MS").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(if dudex_vfx() { 1.0 } else { 0.0 }).clamp(0.0, 2.0))
}

/// FIRE-FOLDS (WGR_FIRE_FOLDS=x; 0 by default -- 1.5 under WGR_DUDEX_VFX=1, his since r41b, 0.7 hardly showed): sub-cell folds in the smoke
/// and tongues at the flame's edge, drawn by the march (fire_march.wgsl folds). Owner, 2026-11-16: the
/// fireball's first half second was smooth, without eddies or soot folds.
fn fire_folds() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_FIRE_FOLDS").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(if dudex_vfx() { 1.5 } else { 0.0 }).clamp(0.0, 2.0)
    })
}

/// FIRE-SMOOTH (WGR_FIRE_SMOOTH=1): the march reconstructs the field with a cubic B-spline where a
/// sample shows flame (fire_march.wgsl fieldAtCubic): no banding across the flames. Off by default.
fn fire_smooth_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_SMOOTH").as_deref() == Ok("1"))
}

/// FIRE-POCKETS (WGR_FIRE_POCKETS=N, 4 by default since 2026-11-01, 0: off): a fireball's flame burns out unevenly, the
/// longest-lived parcels lasting 1 + N times as long, so its soot carries small pockets of fire
/// (fire_sim.wgsl cs_evolve). The sim's motion is untouched: the wind, the shock waves and the
/// downwash move the pockets as they move the smoke.
fn fire_pockets() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_POCKETS").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(4.0).clamp(0.0, 12.0))
}

/// FIRE-SMOULDER: a shell's crater smoking on after the blast (WGR_FIRE_SMOULDER=seconds, 40 by default, 0: off; read on the
/// engine side, which reports it as a smoke-only source of kind 3.25 whose strength falls off). Its
/// box is solved every other frame, twice as far -- half the solver's cost -- and it ranks behind a
/// new burst for a box (owner, 2026-11-01: "the smoke needs to go on longer and fizzle out from the
/// source, not just stop at one point and fly away").
/// BLAST-RES (MrDudeX, 2026-11-15: "der Raucheffekt ist noch sehr rudimentaer"; WGR_FIRE_BLAST_RES=1|2|3,
/// 2 on this branch): a burst's boxes -- the fireball's and the thrown earth's -- at this many times
/// the cells per side. A shell's fireball stands in a 16 m box: at 40 cells that is 40 cm a cell, and
/// nothing finer than a metre survives in it, which is why a burst read as a soft ball of fog where
/// the references (RedefineFX; lejrimostfa's force field at 9-12 cm a cell) show filaments and folds.
/// At 2 the cells are 20 cm and there are eight times as many of them, for the second or two a burst lives.
fn blast_res() -> u32 {
    static RES: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    let res = *RES.get_or_init(|| std::env::var("WGR_FIRE_BLAST_RES").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(2).clamp(1, 3));
    if FINE_CROWDED.load(std::sync::atomic::Ordering::Relaxed) { 1 } else { res }
}

/// FIRE-BUDGET (MrDudeX, 2026-11-20): set while `fine_budget()` boxes already run at the fine blast
/// resolution -- then a new burst gets the plain one. r52s50: fifty pillars shelled at once filled
/// all twelve boxes at 2x per side, and the simulation alone took 11.6 ms a frame. A crowd of bursts
/// is seen as a crowd, not one by one. WGR_FIRE_FINE_BOXES=n (unset: no budget -- in a barrage
/// it coarsens our smoke, so it waits for the owner like the rest of the look; 3 is MrDudeX's value).
static FINE_CROWDED: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn fine_budget() -> usize {
    static V: std::sync::OnceLock<usize> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_FINE_BOXES").ok().and_then(|v| v.trim().parse::<usize>().ok()).map_or(usize::MAX, |n| n.min(MAX_BOXES)))
}

/// SMOKE-LESS (engine side: BlastSmokeAmount, POSEIDON_BLAST_SMOKE; 0.45 on this branch): the share
/// of a burst's smoke that is left. Here it sets how fast that smoke thins out.
fn blast_smoke() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("POSEIDON_BLAST_SMOKE").ok().and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite()).unwrap_or(0.45).clamp(0.05, 2.0)
    })
}

/// BLAST-LOOK (MrDudeX, 2026-11-16; WGR_FIRE_BLAST_LOOK=0 for the look of 2026-10-13): r30's fireball
/// was one even orange ball for two seconds, whatever the grid (2x cells, froxels off, 96 slices:
/// the same picture) -- the gas stays hot (cooling 0.3/s), so every part of it glows alike. The
/// references (RedefineFX; lejrimostfa's "smoke comes from fire: gas that slows loses heat") show a
/// white-yellow core that lasts a few tenths of a second inside dark, folded soot with fire in its
/// cracks. So: the gas cools five times as fast, its eddies are finer and stronger, the flame makes
/// more soot, the hot core is brighter and the soot itself glows less.
/// ROCKET-004 (MrDudeX, 2026-11-21; reference: RedefineFX rocket launcher, frame by frame; WGR_FIRE_BLAST_TEAR=0 for
/// the ball of r73): the reference's fireball is no ball -- a white-yellow flash for a tenth of a second, then tongues of
/// orange flame with dark soot at their edges, torn outward, gone to glowing scraps within a second. r73's stood a
/// smooth yellow disc 3 m across for 0.6 s. A short charge (0.06-0.28 s instead of 0.3-0.8), thrown out 2.2 times as
/// hard, 1.7 times the turbulence, flames living 0.9 s instead of 1.6, half again the soot.
/// Part of MrDudeX's look: off by default (owner, "lass unseren rauch"), on under WGR_DUDEX_VFX=1;
/// WGR_FIRE_BLAST_TEAR=1/0 still overrides either way.
fn blast_tear() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_FIRE_BLAST_TEAR") {
        Ok(v) if !v.trim().is_empty() => v.trim() != "0",
        _ => dudex_vfx(),
    })
}

/// FIRE-SCATTER (P3 of the VFX audit, ue-vfx-quellcode-analyse.md 2.1 step 11; MrDudeX 2026-11-24): how strongly a
/// blurred temperature glows in the smoke and dust around the heat -- the red nests in the dust of the reference.
/// WGR_FIRE_SCATTER=0: off (before 2026-11-24 nothing read M.fire.y). 0.4 since r84 (at 1 the dust burned orange).
fn fire_scatter() -> f32 {
    env_f32("WGR_FIRE_SCATTER", if dudex_vfx() { 0.4 } else { 0.0 }, 0.0, 4.0) // owner rule: off unless WGR_DUDEX_VFX
}

/// FIRE-PARCELS (P2 of the VFX audit, MrDudeX 2026-11-23): how many source parcels a blast throws -- small
/// spheres that fly out at 4-6 m/s, braked and falling, burning for a third of a second and smoking after, so the
/// fireball tears into fingers and scraps and leaves a willow of soot (the audit's 500 invisible particles; each
/// cell walks every parcel, so a few dozen). WGR_FIRE_PARCELS=0: off, the ball of ROCKET-004.
/// Part of MrDudeX's look: 0 by default until the owner has seen it (merge 2026-11-24), 40 under
/// WGR_DUDEX_VFX=1; WGR_FIRE_PARCELS=n still overrides either way.
fn fire_parcels() -> u32 {
    env_f32("WGR_FIRE_PARCELS", if dudex_vfx() { 40.0 } else { 0.0 }, 0.0, 256.0) as u32 // owner rule: off unless WGR_DUDEX_VFX
}

/// A float switch read once (P0 of the VFX source audit): `name` parsed, else `default`, clamped to lo..hi.
fn env_f32(name: &str, default: f32, lo: f32, hi: f32) -> f32 {
    // E9: the environment, else vfx-effekte.txt (read again when it changes), else the default
    crate::fx_tuning::f32_value(name, default, lo, hi)
}

/// FIRE-JANGA (MrDudeX, 2026-11-25; reference: a JangaFX EmberGen ground explosion rendered in Blender -- a white-yellow
/// core, orange going straight to near-black soot at the outside, from ~1-1.6 s a dark column of smoke rising on the heat
/// it lost, embers below, greying by 4 s). Four switches, 0 = off each (the picture before, bit for bit). Defaults since
/// FIRE-JANGA-3 (owner 2026-11-25, run r95-F): SOOT_EDGE 2, CORE 2, HEAT_SMOKE 2, PLUME 1.5, PLUME_BODY 2.
/// WGR_FIRE_SOOT_EDGE (0..2, the march): the soot glows only where the gas is still hot and its albedo falls near the
/// flame -- a sharp, dark edge instead of a broad orange rim. WGR_FIRE_CORE (0..2, the march): the hottest gas goes on
/// to yellow-white and brighter, the colour curve below it untouched. WGR_FIRE_HEAT_SMOKE (0..2, the solver, a blast's
/// box only): the heat lost to cooling comes out as soot. WGR_FIRE_PLUME (0..3, the solver, a blast's box only): lift
/// from the remaining heat and the soot, turbulence growing with the heat, so the smoke climbs as a column.
/// FIRE-ORIGINAL (2026-11-30): the march's two (SOOT_EDGE, CORE) are read in `flame_look` -- CORE 0 unless
/// WGR_DUDEX_FIRE, SOOT_EDGE 2 but only in the VFX smoke boxes, its cut on the soot glow only with WGR_DUDEX_FIRE.
/// FIRE-JANGA: the solver's two switches, (heat-to-smoke, plume lift) -- a blast's box only (`sim_params`).
fn fire_janga_sim() -> (f32, f32) {
    (env_f32("WGR_FIRE_HEAT_SMOKE", 2.0, 0.0, 2.0), env_f32("WGR_FIRE_PLUME", 1.5, 0.0, 3.0))
}

/// FIRE-JANGA-2: WGR_FIRE_PLUME_BODY (0..2, the solver, a blast's box only; 0 = off, the solver as before): the blast's
/// smoke as one closed, dark column with a body instead of frayed strands -- its soot thins up to 4x slower, the
/// small-scale turbulence and confinement are damped in the cool soot (the stirring follows the heat), and the cooled
/// soot above the charge is drawn gently toward the column's axis (fire_sim.wgsl cs_evolve / cs_forces).
fn fire_plume_body() -> f32 {
    env_f32("WGR_FIRE_PLUME_BODY", 2.0, 0.0, 2.0)
}

/// FIRE-SOURCE-PATCHY (MrDudeX, 2026-11-25; measured against the numbers of Epic's NiagaraFluids template
/// Grid3D_Gas_Explosion, no Unreal code): two switches for a blast's source, 0 = off each (the solver bit for bit as
/// before). WGR_FIRE_SOURCE_PATCHY (0..1): the source is patchy -- every parcel's dust and flame products, and the
/// charge's smoke and heat per cell, times mix(1, 3.1 n^3, value), n in 0.2..1 from a 3D value noise over the start
/// position (patches ~0.6 charge radii); 3.1 keeps the mean (E[n^3] ~ 0.32 for the stretched noise), smoke and heat
/// with the same n. WGR_FIRE_SOURCE_BURST (0..1): a short, dense radial burst first -- for ~0.1 s the charge sphere
/// injects flame, smoke, heat and expansion in many small grains, its gas kicked outward at a speed proportional to
/// the distance from the centre; then the parcels as before (fire_sim.wgsl cs_evolve / cs_forces). Returns
/// (patchy, burst).
fn fire_source() -> (f32, f32) {
    (env_f32("WGR_FIRE_SOURCE_PATCHY", 0.0, 0.0, 1.0), env_f32("WGR_FIRE_SOURCE_BURST", 0.0, 0.0, 1.0))
}

/// DUST-ROPES (MrDudeX, 2026-11-26; after the measured numbers of Epic's NiagaraFluids template Grid3D_Gas_DustExplosion,
/// no Unreal code): three switches for a blast's dust strands (the "weeping willow"), 0 = off each -- the picture before
/// DUST-ROPES bit for bit, the way back. WGR_FIRE_DUST_ROPES (0..1, the solver): the template's two source groups in the
/// first frame -- a flat body disc on the charge (alive 0.13-0.17 s) carrying the dust 5 n^5 x 0.1 (n patch noise on
/// 0.2..1) into the grid by maximum, and 50 spike groups starting on the same disc that carry no dust, only their velocity
/// (scale 30, additive) along their paths; the source parcels' own dust is faded out by the value (their flame stays).
/// WGR_FIRE_DUST_SETTLE (0..1, the solver): the dust as the template's gas -- it sinks a little (density buoyancy +0.1),
/// is not lifted by the plume, the flow in it is braked (0.2/s), it thins at 0.25/s, and the turbulence in it works only
/// where it is dense (ramp 0.1-0.2) and by the local speed, its small octave weak. WGR_FIRE_DUST_OPACITY (0..1, the
/// march): the dust share fully opaque from half density (the template's density range 0-0.5), its colour kept.
/// Returns (ropes, settle, opacity). fire_sim.wgsl cs_evolve / cs_forces, fire_march.wgsl.
/// VFX-E4-STANDARD (owner 2026-11-27, variant E4 of run r104): the defaults are now E4's -- ROPES 1, SETTLE 1, OPACITY 1;
/// the way back is dev-missions/vfx-varianten/ALT-vor-E4.txt (all 0 = the picture before DUST-ROPES).
fn fire_dust() -> (f32, f32, f32) {
    (
        env_f32("WGR_FIRE_DUST_ROPES", 1.0, 0.0, 1.0),
        env_f32("WGR_FIRE_DUST_SETTLE", 1.0, 0.0, 1.0),
        env_f32("WGR_FIRE_DUST_OPACITY", 1.0, 0.0, 1.0),
    )
}

/// DUST-ROPES-2 (MrDudeX, 2026-11-26; in game DUST-ROPES gave hardly a difference, no ropes, rather less dust): the
/// tuning of DUST-ROPES, defaults = the DUST-ROPES picture bit for bit. WGR_FIRE_DUST_UNIT (2, 0.5..40): one unit of the
/// template's dust density in our smoke units (the former constant in fire_sim.wgsl); WGR_FIRE_DUST_BODY_GAIN (1, 0..20):
/// a factor on the body's dust; WGR_FIRE_DUST_ROPE_WIDTH (1.5, 1..8 cells): a rope's width floor; WGR_FIRE_DUST_ROPE_DUST
/// (0, 0..1): the spikes lay that share of the body's densest dust along their path; WGR_FIRE_DUST_KEEP_PARCELS (0, 0..1):
/// the share of the source parcels' dust kept under ROPES. The opacity's saturation (fire_march.wgsl) stays at half a
/// unit of 2 -- it does not follow WGR_FIRE_DUST_UNIT. Returns (unit, body gain, rope width, rope dust, keep parcels).
/// VFX-E4-STANDARD (owner 2026-11-27): defaults now E4's -- UNIT 5, BODY_GAIN 1.5, ROPE_WIDTH 3, ROPE_DUST 0.4, KEEP_PARCELS
/// 0.2 (the values named above are the DUST-ROPES ones, set again by ALT-vor-E4.txt).
fn fire_dust2() -> (f32, f32, f32, f32, f32) {
    (
        env_f32("WGR_FIRE_DUST_UNIT", 5.0, 0.5, 40.0),
        env_f32("WGR_FIRE_DUST_BODY_GAIN", 1.5, 0.0, 20.0),
        env_f32("WGR_FIRE_DUST_ROPE_WIDTH", 3.0, 1.0, 8.0),
        env_f32("WGR_FIRE_DUST_ROPE_DUST", 0.4, 0.0, 1.0),
        env_f32("WGR_FIRE_DUST_KEEP_PARCELS", 0.2, 0.0, 1.0),
    )
}

/// PLUME-EPIC (MrDudeX, 2026-11-26; after the measured numbers of Epic's NiagaraFluids template Grid3D_Gas_Explosion /
/// Grid3D_Gas_DustExplosion, clean room -- numbers only, no Unreal code): the blast's smoke as cauliflower-like rolled
/// lobes with a clear edge that hold for long, rise slowly and carry their fine eddies at the surface. Seven switches, a
/// blast's box only, every default = the solver before PLUME-EPIC bit for bit (fire_sim.wgsl cs_evolve / cs_forces).
///
/// Unit conversion Epic -> ours. Unreal works in cm, we in m; a force (acceleration) of g Unreal units is g / 100 m/s^2.
/// Heat: Epic's temperature buoyancy 1.0 lifts by 1.0 x gravity (9.81 m/s^2) per unit, ours by `motion.x` = 4.7 m/s^2 per
/// heat unit (an explosion), so 1 Epic temperature unit ~ 9.81 / 4.7 = 2.1 of our heat units (the same lift). Density:
/// 1 Epic density unit = WGR_FIRE_DUST_UNIT (2) of our smoke units (DUST-ROPES-2). Rates (1/s) need no conversion, our
/// step is 1/60 s and every rate here is applied as exp(-rate dt) or rate x dt, so it holds for any step.
///
/// - WGR_FIRE_VORT (0 = off; 0..10): vorticity confinement epsilon in place of the box's (an explosion 1.5), and without
///   FIRE-JANGA-2's halving in cold soot -- the confinement then rolls the cool surface too. Both solvers use the Fedkiw
///   form f = eps h (N x omega) with h the cell size, so eps is dimensionless and follows the resolution the same way in
///   both (cm cancel: h and the force are both in cm in Unreal). Epic 2.5 -> 2.5. (Epic's "factor" 50 / 20 is not taken
///   as a multiplier on eps: 125 against our 1.5 would be a different form of the term; if a run shows 2.5 too weak,
///   that is the number to question.)
/// - WGR_FIRE_SMOKE_DECAY (1; 0.05..4): factor on the smoke's dissipation, after FIRE-JANGA-2 (<1 holds longer). Ours now:
///   0.45/s, divided by 1 + 1.5 x PLUME_BODY (2) at the soot share -> 0.1125/s for pure soot, 0.45/s for the grey parcel
///   dust. Epic 0.1/s -> 0.1 / 0.1125 = 0.9 for the soot (the grey dust would need 0.22).
/// - WGR_FIRE_SMOKE_SUB (0 = off; 0..1, our smoke units per s): a constant amount taken off the smoke every second, the
///   grey share in proportion -- thin veils vanish, the dense body barely notices: the clear edge. Epic's subtraction 0.01
///   density/s (taken as a rate) x 2 -> 0.02.
/// - WGR_FIRE_TURB_HOTMASK (0 = off; 0..5, our heat units): the large-scale curl turbulence only where the gas is hot,
///   ramping in from the value to 1.5 x the value. Epic: temperature mask 0.1-0.15 -> 0.1 x 2.1 = 0.21 (ramp to 0.31).
/// - WGR_FIRE_TURB_GAIN (1; 0..10): factor on the large-scale turbulence. Ours: 1.9 x 1.7 x froude = 3.2 sqrt(r / 0.8)
///   m/s^2 per unit of curl noise (r the charge radius; ~3.6 at 1 m, ~5.1 at 2 m) and up to 1.75 x that in hot gas
///   (FIRE-JANGA plume). Epic gain 2500 cm/s^2 = 25 m/s^2 -> 25 / 3.6 .. 25 / 5.1 = 7 .. 5; meant with the hot mask.
///   (Epic's frequency 0.3 has no safe mapping; ours stays losses.w x 0.65 = 0.59 per m, eddies of ~1.7 m.)
/// - WGR_FIRE_TURB_SMALL (0 = off; 0..20, m/s^2): a small curl-noise octave (4 cells a feature) at the smoke's surface --
///   where the smoke is present and its gradient is steep against its own density (|grad| h / (rho + 0.05)) -- so the
///   fine eddies sit on the lobes' skin, not inside. Epic small-scale 100 cm/s^2 -> 1.0 (DustExplosion's 50 -> 0.5).
/// - WGR_FIRE_SMOKE_RISE (1; 0..2): factor on the smoke's own net vertical force -- its weight (0.6 per unit) and the
///   FIRE-JANGA plume's soot lift (0.9 x PLUME 1.5 = 1.35 per unit): now +0.75 m/s^2 per unit up. Epic density buoyancy
///   0 -> 0: cold smoke neither climbs nor sinks by itself, only the heat lifts it (Epic's temperature buoyancy 1.0 is
///   our 4.7 by the conversion above, no switch).
/// Not doubled: pressure iterations (Epic 10, ours 24 Jacobi or WGR_FIRE_MG), cooling (Epic 1.0/s, ours 1.5/s, no switch
/// yet), dust settling (WGR_FIRE_DUST_SETTLE), plume / body (WGR_FIRE_PLUME, WGR_FIRE_PLUME_BODY).
/// Returns (epic, epic2) as uploaded: epic = (vort, smoke decay, hot mask, small turbulence), epic2 = (smoke rise,
/// smoke sub, turbulence gain, 1 = on); a box that is no blast gets zeros (epic2.w 0: everything off).
/// VFX-E4-STANDARD (owner 2026-11-27, variant E4 of run r104): the defaults are now E4's -- VORT 6, SMOKE_DECAY 0.9,
/// SMOKE_SUB 0.02, TURB_HOTMASK 0.2, TURB_GAIN 5, TURB_SMALL 4, SMOKE_RISE 0. The "(n; ...)" defaults named above are the
/// ones before (the solver before PLUME-EPIC), set again by dev-missions/vfx-varianten/ALT-vor-E4.txt.
fn fire_plume_epic() -> ([f32; 4], [f32; 4]) {
    (
        [
            env_f32("WGR_FIRE_VORT", 6.0, 0.0, 10.0),
            env_f32("WGR_FIRE_SMOKE_DECAY", 0.9, 0.05, 4.0),
            env_f32("WGR_FIRE_TURB_HOTMASK", 0.2, 0.0, 5.0),
            env_f32("WGR_FIRE_TURB_SMALL", 4.0, 0.0, 20.0),
        ],
        [
            env_f32("WGR_FIRE_SMOKE_RISE", 0.0, 0.0, 2.0),
            env_f32("WGR_FIRE_SMOKE_SUB", 0.02, 0.0, 1.0),
            env_f32("WGR_FIRE_TURB_GAIN", 5.0, 0.0, 10.0),
            1.0,
        ],
    )
}

/// PLUME-LOOK (MrDudeX, 2026-11-27; reference: Epic's NiagaraFluids Grid3D_Gas_Explosion as rendered there -- albedo
/// 0.25, black-body fire, high resolution; only numbers, no Unreal code). The solver switches of PLUME-EPIC hardly
/// changed the blast's smoke: it stays a soft, even dark-grey mass where Niagara shows rolled cauliflower lobes with a
/// clear edge, bright sun-side bulges and deep shadow in the folds. That is the light, not the flow: a blast's soot has
/// the albedo 0.022 (FireVolumes.cpp's 0.0185/0.0212/0.0273, about 11x darker than Epic's 0.25), and because that is
/// below the march's "plume" test (albedo sum > 0.3) its sun shadow reaches only 2 taps (~8 cells) and the sky lights
/// it without any occlusion -- so every part of it is lit alike. Every switch is off by default (the march bit for bit
/// as before) and acts only in a blast's box (kind 2), or in every box with WGR_FIRE_LOOK_ALL=1 (fire_march.wgsl
/// marchRay, `plumeLook`).
/// - WGR_FIRE_SMOKE_ALBEDO (0 = off; 0..1): the soot share's single-scattering albedo, a fixed value keeping the box's
///   hue (the grey dust share keeps its own colour). An albedo is scattering over extinction, a ratio: Epic's 0.25
///   needs no conversion through the density unit (that unit, 1 Epic = 2 of ours, scales only the extinction) -> 0.25.
///   Also feeds FIRE-MS (its lift grows with the albedo squared). The flame's emission is untouched.
/// - WGR_FIRE_SHADOW_DENSITY (1; 0..8): factor on the density in the ray toward the sun -> deeper folds and undersides
///   (also on the light volume's sun term with WGR_FIRE_LIGHT=1).
/// - WGR_FIRE_SHADOW_STEPS (0 = as before, 2 for a blast; 1..12): taps of that ray; each tap is one more field fetch
///   per sample (12 taps: ~6x the shadow cost of the default 2). Not with WGR_FIRE_LIGHT=1 (precomputed volume).
/// - WGR_FIRE_SHADOW_LEN (1; 0.25..4): factor on the taps' widening lengths (2 taps reach ~8 cells, 6 ~57, 12 ~222).
/// - WGR_FIRE_AMBIENT (1; 0..2): factor on the sky light on the smoke -- less = more contrast between sun and shade.
/// - WGR_FIRE_SKY_SHADOW (0 = off; 0..1): the plume's upward sky occlusion (4 taps, floor 0.1) for a blast's dark soot
///   too, so the undersides and folds go dark under the sky as well.
/// - WGR_FIRE_POWDER (0 = off; 0..1): a Beer-powder term on the sun light, 2 (1 - exp(-2 tau_local)) with tau_local
///   the optical depth across two cells at the sample: dense bulges up to twice as bright, thin rims and gaps darker;
///   faded out toward the sun (weight (1 - mu) / 2) so a back-lit silver lining stays.
/// - WGR_FIRE_DENSITY_CONTRAST (0 = off; 0..2, density units): a smoothstep cut of the density before it is integrated,
///   rho x smoothstep(0.5 c, 1.5 c, rho) -- haze below half the value gone, above 1.5 c unchanged: a sharp edge (view
///   ray only, the shadows see the raw field). Existing: WGR_FIRE_EDGE (rho^2 / (rho + e), softer).
/// Returns (look4, look5, look6) as uploaded: look4 = (albedo, shadow density, shadow steps, shadow length), look5 =
/// (ambient, sky shadow, powder, density contrast), look6.x = 1 when any switch is on, look6.y = all boxes (1/0).
/// VFX-E4-STANDARD (owner 2026-11-27, variant E4 of run r104): the defaults are now E4's -- SMOKE_ALBEDO 0.25,
/// SHADOW_DENSITY 2, SHADOW_STEPS 6, SHADOW_LEN 1, AMBIENT 0.6, SKY_SHADOW 1, POWDER 0.5, DENSITY_CONTRAST 0.15 (still only
/// in a blast's box; LOOK_ALL stays 0). The defaults named above are the ones before, set again by ALT-vor-E4.txt.
fn fire_plume_look() -> ([f32; 4], [f32; 4], [f32; 4]) {
    let l4 = [
        env_f32("WGR_FIRE_SMOKE_ALBEDO", 0.25, 0.0, 1.0),
        env_f32("WGR_FIRE_SHADOW_DENSITY", 2.0, 0.0, 8.0),
        env_f32("WGR_FIRE_SHADOW_STEPS", 6.0, 0.0, 12.0).round(),
        env_f32("WGR_FIRE_SHADOW_LEN", 1.0, 0.25, 4.0),
    ];
    let l5 = [
        env_f32("WGR_FIRE_AMBIENT", 0.6, 0.0, 2.0),
        env_f32("WGR_FIRE_SKY_SHADOW", 1.0, 0.0, 1.0),
        env_f32("WGR_FIRE_POWDER", 0.5, 0.0, 1.0),
        env_f32("WGR_FIRE_DENSITY_CONTRAST", 0.15, 0.0, 2.0),
    ];
    let on = l4[0] > 0.0 || l4[1] != 1.0 || l4[2] >= 1.0 || l4[3] != 1.0 || l5[0] != 1.0 || l5[1] > 0.0 || l5[2] > 0.0 || l5[3] > 0.0;
    let all = env_f32("WGR_FIRE_LOOK_ALL", 0.0, 0.0, 1.0) > 0.5;
    (l4, l5, [if on { 1.0 } else { 0.0 }, if all { 1.0 } else { 0.0 }, 0.0, 0.0])
}

/// SMOKE-120-GREY (MrDudeX, 2026-11-27; WGR_FIRE_BIG_SMOKE_GREY, 0..1, default 0.6, 0 = the picture before, bit for bit):
/// a big blast's smoke a grey/black mix instead of flat black. Why the 120 mm shell stood as a black column: a blast's box
/// has tint 0, so every bit of smoke its flame and FIRE-JANGA's heat-to-smoke make is pure soot (grey share 0); the only
/// grey is the parcels' and the ropes' dust, which DUST-ROPES fades to KEEP_PARCELS 0.2, lives near the ground for a few
/// tenths of a second and does not grow with the charge (40 parcels, their radius and speed clamped at a 2 m charge, the
/// rope disc 0.1 r thick) -- the rising column (heat lift of PLUME, HEAT_SMOKE 2) is soot only. Soot is then lit at the
/// E4 albedo 0.25 divided by 1 + SOOT_EDGE 2 x (0.8 + 2 heat) >= 2.6, so <= 0.1 even cold, the grey dust at 0.16; FIRE-MS
/// (2 albedo^2) is ~0.02 -- the sunlit top (~0.1 x sun) and the shaded underside (~0) both read black, no separation.
/// The switch: for a blast's box by its size (weight 0 at a 1.3 m charge -- the smallest fireball -- to 1 from 2.4 m;
/// a LAW rocket 2.31 m ~0.92, a Shell120 2.48 m 1) the new soot -- flame and heat-to-smoke -- comes out grey by a patchy
/// share (mean 0.45 x v, swing 0.3 x v; fire_sim.wgsl greyNow, tint.xy) and that grey share's albedo rises from 0.16
/// toward 0.40 (x v): bright tops, dark undersides under the E4 light. The grey share escapes SOOT_EDGE's darkening and
/// the soot glow (FIRE-DUST-COLD), as the wall dust does.
///
/// SMOKE-GREY-2 (MrDudeX, 2026-11-27, run r106: arms grey 0 / 0.6 / 1 / + SOOT_EDGE 1 / + DENSITY_CONTRAST 0.3 looked the
/// same -- the rocket's column near black from 0.7 s, the Shell120's black). Why: (1) the weight by charge radius left the
/// Shell120 out -- its log size is 0.60 (smaller than the rocket's 0.90), so its ball is (1.2 + 2.8 x 0.6) x 0.62 = 1.79 m
/// (SMOKE-LESS's 0.62 at POSEIDON_BLAST_SMOKE < 0.99), weight 0.44; (2) even at weight 1 the grey share was 0.45 x v mean
/// and its albedo 0.40 x v, and SOOT_EDGE divided the MIXED albedo by 1 + 2 (1 - g)(0.8 + 2 heat): grey 1 on the rocket
/// gave ~0.155 against 0.096 -- 1.6 x, "at most minimally lighter"; (3) FIRE-MS (2 albedo^2) stayed ~0.05, so the dense
/// column's shaded side had no fill. Now:
/// - weight by size: 1 for a blast whose size (from the radius, SMOKE-LESS's 0.62 undone) is >= WGR_FIRE_BIG_SMOKE_MIN_SIZE
///   (0.3 = every blast with a fireball: grenade-size charges, Shell120, rocket), else 0; < 0 = the radius ramp before
///   (0 at 1.3 m to 1 from 2.4 m);
/// - the strength s = sqrt(v) x weight (v = 0.6 -> 0.77), so the default already reads grey and 1 is the strongest;
/// - grey share mean WGR_FIRE_BIG_SMOKE_SHARE x s (0.9; before 0.45), swing 0.3 x s;
/// - the grey share's albedo from 0.16 toward WGR_FIRE_BIG_SMOKE_ALBEDO x (1, 0.94, 0.84) (0.55, grey-brown; before 0.40
///   neutral) by s;
/// - march (look7, the blast boxes only): WGR_FIRE_SOOT_EDGE_SPLIT (1; 0 = before) -- SOOT_EDGE darkens the soot share
///   alone, the grey share keeps its albedo; WGR_FIRE_SOOT_ALBEDO_MIN (0.12; 0 = off) -- a floor on the soot share's albedo
///   after SOOT_EDGE where the gas is cold (faded out at heat hN 0.1-0.4); WGR_FIRE_BIG_SMOKE_MS (1.5; 1 = before) --
///   factor on FIRE-MS's multiple scattering, the dense column's shaded side filled by its own pale grains.
/// Back to r104/E4 bit for bit: BIG_SMOKE_GREY 0, SOOT_EDGE_SPLIT 0, SOOT_ALBEDO_MIN 0, BIG_SMOKE_MS 1.
fn fire_big_smoke_grey(radius: f32) -> f32 {
    let v = env_f32("WGR_FIRE_BIG_SMOKE_GREY", if dudex_vfx() { 0.6 } else { 0.0 }, 0.0, 1.0); // owner 2026-11-28: black (E4) smoke unless WGR_DUDEX_VFX
    if v <= 0.0 {
        return 0.0;
    }
    let min_size = env_f32("WGR_FIRE_BIG_SMOKE_MIN_SIZE", 0.3, -1.0, 1.0);
    let w = if min_size < 0.0 {
        ((radius - 1.3) / 1.1).clamp(0.0, 1.0)
    } else {
        // Smokes.cpp: radius = (1.2 + 2.8 size) x (0.62 when the blast smoke share < 0.99)
        let size = (radius / if blast_smoke() < 0.99 { 0.62 } else { 1.0 } - 1.2) / 2.8;
        if size >= min_size - 0.02 { 1.0 } else { 0.0 }
    };
    v.sqrt() * w
}

/// SMOKE-GREY-2: the grey share's mean at full strength (WGR_FIRE_BIG_SMOKE_SHARE, 0..1, 0.9; 0.45 before).
fn fire_big_smoke_share() -> f32 {
    env_f32("WGR_FIRE_BIG_SMOKE_SHARE", 0.9, 0.0, 1.0)
}

/// SMOKE-GREY-2: the grey share's albedo (linear) of a blast's box at strength `s`: from (0.16, 0.16, 0.165) toward
/// WGR_FIRE_BIG_SMOKE_ALBEDO x (1, 0.94, 0.84) (0.55; 0.16..0.8; 0.40 neutral before).
fn fire_big_smoke_albedo(s: f32) -> [f32; 3] {
    let a = env_f32("WGR_FIRE_BIG_SMOKE_ALBEDO", 0.55, 0.16, 0.8);
    let base = [0.16, 0.16, 0.165];
    let t = [a, 0.94 * a, 0.84 * a];
    [base[0] + (t[0] - base[0]) * s, base[1] + (t[1] - base[1]) * s, base[2] + (t[2] - base[2]) * s]
}

/// SMOKE-GREY-2 march switches for the blast boxes (look7): soot albedo floor, SOOT_EDGE on the soot share alone, FIRE-MS
/// factor.
fn fire_big_smoke_look() -> [f32; 4] {
    [
        env_f32("WGR_FIRE_SOOT_ALBEDO_MIN", if dudex_vfx() { 0.12 } else { 0.0 }, 0.0, 0.5),
        env_f32("WGR_FIRE_SOOT_EDGE_SPLIT", if dudex_vfx() { 1.0 } else { 0.0 }, 0.0, 1.0).round(),
        env_f32("WGR_FIRE_BIG_SMOKE_MS", if dudex_vfx() { 1.5 } else { 1.0 }, 0.0, 4.0),
        0.0,
    ]
}

/// ROCKET-014: a blast's flame life (s, before its size factor); the course and the reference: 0.3-0.4 s of fire.
/// WGR_FIRE_BLAST_LIFE (0.35; 0.9 was the ROCKET-004 value).
fn blast_life() -> f32 {
    env_f32("WGR_FIRE_BLAST_LIFE", if dudex_vfx() { 0.35 } else { 0.9 }, 0.1, 3.0) // owner rule: 0.9 (before ROCKET-014) unless WGR_DUDEX_VFX
}

/// E3 (VFX audit, niagara-opensource-audit-uebergabe.md 7; MrDudeX 2026-11-25): the combustion recipe of NVIDIA Flow
/// (BSD-3, (c) NVIDIA Corporation; its formula, no code): the flame's lifetime is its fuel, and it burns at
/// burnPerTemp (heat - ignition) times the authored rate, capped, so a hot core flashes off and cooler tongues burn on;
/// fuel below the ignition heat is quenched (goes out making only soot). WGR_FIRE_COMBUST = burnPerTemp (1/heat;
/// 0 = off, the default: every cell burns at 1/life), WGR_FIRE_IGNITION (heat, 0.5), WGR_FIRE_BURN_MAX (times the
/// authored rate, 2.5), WGR_FIRE_QUENCH (1/s, 2). Every flame kind (bed, wreck, explosion, parcels).
fn fire_combust() -> [f32; 4] {
    let k = env_f32("WGR_FIRE_COMBUST", 0.0, 0.0, 20.0);
    if k <= 0.0 {
        return [0.0; 4];
    }
    [
        k,
        env_f32("WGR_FIRE_IGNITION", 0.5, 0.0, 50.0),
        env_f32("WGR_FIRE_BURN_MAX", 2.5, 1.0, 10.0),
        env_f32("WGR_FIRE_QUENCH", 2.0, 0.0, 20.0),
    ]
}

/// E4 (VFX audit, niagara-opensource-audit-uebergabe.md 7; MrDudeX 2026-11-25): coupling rates after NVIDIA Flow's
/// emitters (BSD-3, (c) NVIDIA Corporation; formula only): WGR_FIRE_COUPLE (1/s, 0 = off, the default; Flow's 2) -- the
/// emitter pulls its cells' smoke and heat toward rate / coupling instead of adding at the rate every step, so the
/// source holds a steady value instead of piling heat up; WGR_FIRE_COUPLE_VEL (1/s, 0 = the old 8) -- how hard the
/// source's own rise takes hold (Flow's coupleRateVelocity, 2 there).
fn fire_couple() -> [f32; 4] {
    [env_f32("WGR_FIRE_COUPLE", 0.0, 0.0, 50.0), env_f32("WGR_FIRE_COUPLE_VEL", 0.0, 0.0, 100.0), 0.0, 0.0]
}

fn blast_look() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_BLAST_LOOK").as_deref() != Ok("0"))
}

fn is_smoulder(kind: f32) -> bool {
    (kind - 3.25).abs() < 0.1
}

/// FIRE-GHOSTS (on by default since 2026-11-01, WGR_FIRE_GHOSTS=0: off): a box given up to a new burst hands its smoke to the SMK-038
/// field as puffs that drift on and thin out over the time it had left (fire_ghost.wgsl), instead of
/// vanishing with the box (owner, 2026-11-01: "make sure that blums of smoke not just dissapear").
fn fire_ghosts_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_GHOSTS").as_deref() != Ok("0"))
}

/// MARCH-SKIP: a view-ray sample the march would draw nothing for skips the box fade (fire_march.wgsl fieldAtMarch);
/// exact by construction. WGR_FIRE_MARCH_SKIP=0 off (polled every frame for in-run A/Bs).
fn march_skip() -> bool {
    std::env::var("WGR_FIRE_MARCH_SKIP").as_deref() != Ok("0")
}

/// SIM-MASK: the solver's solid questions (floor / ceiling probe columns, a cos and a sin each) answered once a step into
/// a mask the Jacobi sweeps and the projection read, instead of seven times a cell a sweep (fire_sim.wgsl cs_solid_mask).
/// Exact: the same arithmetic on the same answers. WGR_FIRE_SIM_MASK=0 off (polled every frame for in-run A/Bs).
fn sim_mask() -> bool {
    std::env::var("WGR_FIRE_SIM_MASK").as_deref() != Ok("0")
}
/// BIND-CACHE: the solver's ~35 bind groups per box per step were made anew every step; they name the same textures every
/// other step, so each is made once (a box's `BindCache`). Exact: the same bindings. WGR_FIRE_BIND_CACHE=0 off.
fn bind_cache_enabled() -> bool {
    std::env::var("WGR_FIRE_BIND_CACHE").as_deref() != Ok("0")
}

/// TURB-SKIP: cs_forces stirs only where the gas is (mask 0 in clear air, and a blast's box is mostly clear air); the two curl-noise
/// octaves are not evaluated where the mask is exactly 0 -- a product with 0, so the same force. WGR_FIRE_TURB_SKIP=0 off.
fn turb_skip_enabled() -> bool {
    std::env::var("WGR_FIRE_TURB_SKIP").as_deref() != Ok("0")
}


/// GHOST-SCATTER (owner, 2026-11-29: "stacked pancake" smoke): a handed-over box's puffs sit where its smoke is and
/// wander apart as they thin (fire_ghost.wgsl, smoke_volume.wgsl cs_ghost_emit), instead of standing on the 6 x 8 x 6
/// lattice and flying on as one rigid set. WGR_FIRE_GHOST_SCATTER=0: as before (polled every frame for in-run A/Bs).
pub(crate) fn ghost_scatter() -> bool {
    std::env::var("WGR_FIRE_GHOST_SCATTER").as_deref() != Ok("0")
}

fn mg_cycles() -> u32 {
    static V: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_MG").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(0).min(4))
}
/// sweeps on the coarsest multigrid level (a few hundred cells)
const MG_COARSE_SWEEPS: u32 = 8;
const STEP: f32 = 1.0 / 60.0;
/// How long a smoke-only plume's box keeps the smoke in the air after its source stops (seconds;
/// WGR_FIRE_SMOKE_LINGER). The 2001 puffs a smoke grenade drops live their cloudletDuration after it
/// stops emitting; at the solver's 0.04/s dissipation 45 s leaves about a sixth, and the fade-out
/// takes the rest. Without it the cloud vanished a second after the grenade went out (owner, 2026-10-12:
/// "as long lifetime as our previous version"; 2026-10-13: "make the smoke really go far and live
/// long"). A wreck's column keeps its smoke half as long again.
/// How long a box goes on after its source stops being reported, by kind: smoke and dust stay in
/// the air and thin out over the second half of it (see `fade_target`); a bed or a wreck's flames
/// just go out.
fn linger_for(kind: f32) -> f32 {
    if kind > 4.5 {
        smoke_linger() // thrown earth's dust hangs, then settles (was 0.45 x: it went in 20 s)
    } else if kind > 3.5 {
        smoke_linger() * 1.5
    } else if kind > 2.5 {
        smoke_linger()
    } else if kind > 1.5 {
        smoke_linger() * 0.7 // an explosion's soot (it vanished a second after the fireball)
    } else {
        0.0
    }
}

/// The fade a lingering box heads for: full for the first half of its linger, then down to
/// nothing, smoothly, over the second half -- smoke thins out rather than switching off.
fn fade_target(linger: f32, linger_total: f32) -> f32 {
    if linger_total <= 0.0 {
        return 0.0;
    }
    let u = (linger / (0.5 * linger_total)).clamp(0.0, 1.0);
    u * u * (3.0 - 2.0 * u)
}

fn smoke_linger() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_FIRE_SMOKE_LINGER").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(45.0).clamp(0.0, 180.0)
    })
}

/// Beyond this a fire is not simulated or drawn (the legacy sprites still are).
const RANGE: f32 = 300.0;
const LUT_SIZE: usize = 512;

fn smooth01(a: f32, b: f32, x: f32) -> f32 {
    let t = ((x - a) / (b - a)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// FIRE-VEIL target formats (shader3d.wgsl samples them; reflect_ssr.rs owns the textures).
pub(crate) const VEIL_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
pub(crate) const VEIL_AT_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::R16Float;

/// One fire, as the engine reports it (`WgrFireSource`, 864 bytes).
#[repr(C)]
#[derive(Clone, Copy, Debug, bytemuck::Pod, bytemuck::Zeroable)]
pub struct FireSource {
    /// base of the flames on the ground (world, m), w: radius of the bed (m)
    pub pos_radius: [f32; 4],
    /// x: intensity 0..1, y: smokiness 0..1, z: key (bit pattern of a u32), w: kind (0 fireplace, 1 wreck)
    pub params: [f32; 4],
    /// wind velocity (m/s), w: box width (m; 0 = the default for the bed)
    pub wind: [f32; 4],
    /// the smoke's colour (linear albedo), w: density scale
    pub color: [f32; 4],
    /// the box's 10 x 10 columns (+x then +z) are open from floor to ceiling (world y)
    pub floor: [[f32; 4]; 25],
    pub ceiling: [[f32; 4]; 25],
}

impl Default for FireSource {
    fn default() -> Self {
        bytemuck::Zeroable::zeroed()
    }
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct SimParams {
    origin_cell: [f32; 4],
    dims: [u32; 4],
    step: [f32; 4],
    emitter: [f32; 4],
    emit: [f32; 4],
    flame: [f32; 4],
    motion: [f32; 4],
    losses: [f32; 4],
    wind: [f32; 4],
    /// x: flame (1) or smoke only (0), y: how much of the wind the gas takes up
    extra: [f32; 4],
    /// FIRE-002: the share of the smoke that comes out grey rather than the box's colour --
    /// x: mean, y: how far it swings, patchy in space and time (fire_sim.wgsl cs_evolve)
    tint: [f32; 4],
    /// FIRE-LIGHT: the direction to the sun in the box's frame
    light: [f32; 4],
    /// E3: combustion after NVIDIA Flow (burn per heat, ignition heat, fastest burn, quench); x = 0: off
    combust: [f32; 4],
    /// E4: coupling rates after NVIDIA Flow (emitter smoke/heat, source rise); 0: off
    /// (z, w: FIRE-JANGA heat-to-smoke and plume lift, a blast's box only)
    couple: [f32; 4],
    /// FIRE-JANGA-2: x plume body (WGR_FIRE_PLUME_BODY, a blast's box only; 0: off); FIRE-SOURCE-PATCHY: y source
    /// patchiness (WGR_FIRE_SOURCE_PATCHY), z source burst (WGR_FIRE_SOURCE_BURST), a blast's box only; w unused
    janga: [f32; 4],
    /// DUST-ROPES (fire_dust, a blast's box only, 0 = off each): x dust ropes, y dust settling; DUST-ROPES-2
    /// (fire_dust2): z dust unit, w body gain
    dust: [f32; 4],
    /// DUST-ROPES-2 (fire_dust2, a blast's box only): x rope width (cells), y rope dust, z parcel dust kept; w unused
    dust2: [f32; 4],
    /// PLUME-EPIC (fire_plume_epic, a blast's box only): x vorticity eps (0 off), y smoke decay factor (1), z turbulence
    /// hot mask (heat, 0 off), w small surface turbulence (m/s^2, 0 off)
    epic: [f32; 4],
    /// PLUME-EPIC: x smoke rise factor (1), y smoke subtraction (units/s, 0 off), z turbulence gain (1), w 1 = on (0: all off)
    epic2: [f32; 4],
    /// SMOKE-COAST (`coast_grid`, fire_sim.wgsl cs_coast_vel only): xyz the velocity the box takes over from the gas this
    /// step (m/s, the box's frame), w the share of the rest kept
    coast: [f32; 4],
    floor: [[f32; 4]; 25],
    ceiling: [[f32; 4]; 25],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct MarchBox {
    origin_cell: [f32; 4],
    dims_fade: [f32; 4],
    /// smoke colour (linear albedo), w: density (1/m per unit of smoke)
    smoke: [f32; 4],
    /// the box frame's pivot (camera-relative), w: its turn about +y (rad; local +x = world (cos, sin))
    frame: [f32; 4],
    /// FIRE-002, per fire: brightness, soot glow, flame opacity (1/m), flame temperature (K) --
    /// Fire Pro's per-preset `flame` look (a fuel fireball burns brighter and its soot glows)
    look: [f32; 4],
    /// FIRE-002: the colour (linear albedo) of the grey share of the smoke (fields .w)
    grey: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct MarchParams {
    boxes: [MarchBox; MAX_BOXES],
    inv_view_proj: [f32; 16],
    sizes: [f32; 4],
    sun_dir: [f32; 4],
    sun_radiance: [f32; 4],
    ambient: [f32; 4],
    smoke: [f32; 4],
    fire: [f32; 4],
    /// BOOM-005: muzzle flashes, two vec4 each: (muzzle camera-relative, age s), (barrel dir, size)
    flashes: [[f32; 4]; 2 * MAX_FLASHES],
    /// x: flash count, y: seed salt of the first flash's frame, z: flash gain, w: unused
    flash_info: [f32; 4],
    /// P0 of the VFX source audit (force-field-vfx-threejs, MIT, (c) 2026 lejrimostfa -- ideas ported, see
    /// claude/force-field-vfx-uebernahme.md): x hold-hue k, y smoke-body edge, z relief, w fire-colour curve share;
    /// 0 = off each
    look2: [f32; 4],
    /// P0 cont.: x flame body (extra opacity of the flame, force-field flameBody), yzw unused
    look3: [f32; 4],
    /// PLUME-LOOK (fire_plume_look): albedo, shadow density, shadow steps, shadow length
    look4: [f32; 4],
    /// PLUME-LOOK: ambient, sky shadow, powder, density contrast
    look5: [f32; 4],
    /// PLUME-LOOK: x any switch on, y every box, z the blast boxes' slots as a bit mask (bit i = slot i), w unused
    look6: [f32; 4],
    /// SMOKE-GREY-2 (fire_big_smoke_look; the blast boxes only): x soot albedo floor (0 off), y SOOT_EDGE on the soot share
    /// alone (1/0), z FIRE-MS factor (1 = as before), w unused
    look7: [f32; 4],
    /// FIRE-ORIGINAL (flame_look): x the slots the VFX smoke levers act on (bit i = slot i), y FIRE-FOLDS on the flame
    /// (1/0), z FIRE-JANGA's soot-edge cut on the soot glow (1/0), w unused
    look8: [f32; 4],
}

/// BOOM-005: the volumetric muzzle flashes drawn in the march, nearest first.
pub const MAX_FLASHES: usize = 8;
/// The upload: per flash (world x, y, z, age s), (barrel x, y, z, size); size 1 = a rifle.
pub const FLASH_FLOATS: usize = 8;

type Tex = (wgpu::Texture, wgpu::TextureView);

fn make_tex(device: &wgpu::Device, label: &str, format: wgpu::TextureFormat, size: (u32, u32, u32)) -> Tex {
    let t = device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d { width: size.0, height: size.1, depth_or_array_layers: size.2 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D3,
        format,
        // COPY_*: the pressure-solve test writes a right-hand side and reads the result back
        usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST | wgpu::TextureUsages::COPY_SRC,
        view_formats: &[],
    });
    let v = t.create_view(&wgpu::TextureViewDescriptor {
        dimension: Some(wgpu::TextureViewDimension::D3),
        ..Default::default()
    });
    (t, v)
}

/// Halve the box while every side stays even and at least 3 cells (40x72x40 -> 20x36x20 ->
/// 10x18x10 -> 5x9x5), at most three coarse levels.
fn mg_dims(size: (u32, u32, u32)) -> Vec<(u32, u32, u32)> {
    let mut out = Vec::new();
    let mut d = size;
    while out.len() < 3 && d.0 % 2 == 0 && d.1 % 2 == 0 && d.2 % 2 == 0 && d.0.min(d.1).min(d.2) >= 6 {
        d = (d.0 / 2, d.1 / 2, d.2 / 2);
        out.push(d);
    }
    out
}

fn mg_levels(device: &wgpu::Device, size: (u32, u32, u32)) -> Vec<MgLevel> {
    let r = wgpu::TextureFormat::R32Float;
    mg_dims(size)
        .into_iter()
        .map(|d| MgLevel {
            e: [make_tex(device, "wgr_fire_mg_e_a", r, d), make_tex(device, "wgr_fire_mg_e_b", r, d)],
            rhs: make_tex(device, "wgr_fire_mg_rhs", r, d),
            res: make_tex(device, "wgr_fire_mg_res_c", r, d),
            groups: (d.0.div_ceil(4), d.1.div_ceil(4), d.2.div_ceil(4)),
        })
        .collect()
}

/// One coarse multigrid level of a box: the correction (ping-pong), its right-hand side and residual.
struct MgLevel {
    e: [Tex; 2],
    rhs: Tex,
    res: Tex,
    groups: (u32, u32, u32),
}

/// BIND-CACHE: a box's sim bind groups by the texture views they bind (their addresses inside the box: the views live in the
/// box and never change), valid while the box stays at `base` -- a move of the box (the list grew or shrank) renames every
/// address, so the cache is dropped then. WGR_FIRE_BIND_CACHE=0 makes every bind group anew (polled each call).
#[derive(Default)]
struct BindCache {
    base: usize,
    map: std::collections::HashMap<[usize; 7], wgpu::BindGroup>,
}

struct Grid {
    key: u32,
    fields: [Tex; 2],
    vel: [Tex; 2],
    tmp: Tex,
    curl: Tex,
    expansion: Tex,
    div: Tex,
    pres: [Tex; 2],
    /// FIRE-MG: the fine residual and the coarse levels (empty unless WGR_FIRE_MG is set)
    mg_res: Option<Tex>,
    /// FIRE-LIGHT: the light volume at half the box's resolution (None unless WGR_FIRE_LIGHT)
    light: Option<Tex>,
    mg: Vec<MgLevel>,
    /// BIND-CACHE: this box's sim bind groups, made once and reused every step (see `FireSystem::bind`)
    binds: std::cell::RefCell<BindCache>,
    cur: usize,
    pcur: usize,
    params: wgpu::Buffer,
    /// grid min corner and cell size, in the box's frame: the world turned by `yaw` about the
    /// vertical through `pivot` (the emitter), so an upright box (yaw 0) is in world coordinates
    origin: [f32; 3],
    cell: f32,
    dims: [u32; 3],
    yaw: f32,
    pivot: [f32; 3],
    /// SMOKE-WIND: how fast the box's smoke drifts once it is no longer solved (x, z; m/s): the
    /// wind's share, relaxed toward the current wind every frame
    drift: [f32; 2],
    /// SMOKE-WIND: the box was turned to the wind when it was made (`yaw` is that wind's heading)
    turned: bool,
    /// SMOKE-WIND: retired when the wind turned away from it: frozen at once, its source has a new box
    retired: bool,
    /// SMOKE-COAST: the drift (box frame, m/s) already taken out of the gas's velocity, since the box carries it
    coast_sub: [f32; 3],
    /// the width the engine probed the solids for (centred on the bed)
    width: f32,
    src: FireSource,
    fade: f32,
    /// A smoke-only plume whose source has stopped (a spent grenade): seconds it keeps simulating
    /// with no emission, so the cloud in the air thins out by the solver's own dissipation instead
    /// of vanishing with its source. Negative: the source is still reported.
    linger: f32,
    /// the linger it started with (0: none), for the gradual fade
    linger_total: f32,
    seen: bool,
    needs_clear: bool,
    time: f32,
    /// FIRE-SMOULDER: a crater's smoke box steps every other frame, twice as far
    dt_scale: f32,
    skip: bool,
    /// FIRE-GHOSTS: given up to a new burst; drawn this frame while its smoke is handed over, gone
    /// the next
    evict: bool,
}

/// Which textures a dispatch binds. `None` = a dummy.
struct Binds<'a> {
    fields: Option<&'a wgpu::TextureView>,
    vel: Option<&'a wgpu::TextureView>,
    aux: Option<&'a wgpu::TextureView>,
    p: Option<&'a wgpu::TextureView>,
    d: Option<&'a wgpu::TextureView>,
    out_rgba: Option<&'a wgpu::TextureView>,
    out_r: Option<&'a wgpu::TextureView>,
}

pub struct FireSystem {
    enabled: bool,
    sim_layout: wgpu::BindGroupLayout,
    clear: wgpu::ComputePipeline,
    advect_vel: wgpu::ComputePipeline,
    advect_fwd: wgpu::ComputePipeline,
    evolve: wgpu::ComputePipeline,
    /// SMOKE-COAST: a coasting cloud's velocity (fire_sim.wgsl cs_coast_vel)
    coast_vel: wgpu::ComputePipeline,
    curl: wgpu::ComputePipeline,
    forces: wgpu::ComputePipeline,
    divergence: wgpu::ComputePipeline,
    jacobi: wgpu::ComputePipeline,
    project: wgpu::ComputePipeline,
    /// SIM-MASK: the solid mask and the Jacobi / projection kernels that read it (fire_sim.wgsl cs_solid_mask, cs_jacobi_m, cs_project_m)
    solid_mask: wgpu::ComputePipeline,
    jacobi_m: wgpu::ComputePipeline,
    project_m: wgpu::ComputePipeline,
    mg_smooth: wgpu::ComputePipeline,
    mg_residual: wgpu::ComputePipeline,
    mg_restrict: wgpu::ComputePipeline,
    mg_zero: wgpu::ComputePipeline,
    mg_prolong: wgpu::ComputePipeline,
    light: wgpu::ComputePipeline,
    /// the direction to the sun (world) for the light volume, from the latest record()
    sun_dir: [f32; 3],
    /// SMOKE-WIND: the weather's wind as it is now (m/s, world; `wgr_set_fire_wind`). A box whose
    /// source has stopped keeps its last report, so its smoke used to drift on with the wind of
    /// the moment its grenade went out, whatever the weather did next.
    wind: Option<[f32; 3]>,
    /// SMOKE-WIND: boxes retired so far (their new keys)
    retired: u32,
    sampler: wgpu::Sampler,
    dummy_rgba_in: Tex,
    dummy_r_in: Tex,
    dummy_rgba_out: Tex,
    dummy_r_out: Tex,
    march_layout: wgpu::BindGroupLayout,
    march: wgpu::RenderPipeline,
    mask: wgpu::RenderPipeline,
    /// FIRE-VEIL: the march again at half resolution into (radiance, transmittance) + where the
    /// smoke sits, for the blended draws after it (fire_march.wgsl fs_fire_veil).
    veil: wgpu::RenderPipeline,
    march_params: wgpu::Buffer,
    /// the last march's bind group, reused by the reactive mask later in the frame
    last_bind: Option<wgpu::BindGroup>,
    _lut: wgpu::Texture,
    lut_view: wgpu::TextureView,
    grids: Vec<Grid>,
    sources: Vec<FireSource>,
    last: Option<Instant>,
    acc: f32,
    clock: f32,
    // the step being taken: STEP, or up to 2 STEP when the frame took longer (see `simulate`)
    step_dt: f32,
    pub steps: u64,
    pub frames_drawn: u64,
    gain: f32,
    smoke_scale: f32,
    // BOOM-005: this frame's live muzzle flashes (world), FLASH_FLOATS each
    flashes: Vec<[f32; FLASH_FLOATS]>,
    flash_gain: f32,
    /// FIRE-FROXEL: the boxes and the puff smoke in one froxel grid (None when WGR_FIRE_FROXEL=0)
    froxel: Option<froxel::Froxel>,
    /// FIRE-GHOSTS: the hand-over pass, the next ghost slot, and this frame's hand-overs
    ghost: Option<(wgpu::ComputePipeline, wgpu::BindGroupLayout)>,
    ghost_ring: usize,
    ghost_out: Vec<crate::smoke_volume::GhostRequest>,
}

impl FireSystem {
    pub fn new(device: &wgpu::Device, queue: &wgpu::Queue, color_format: wgpu::TextureFormat, sample_count: u32) -> Self {
        // the march samples the depth, the LUT and a field and a light volume per box
        let needed = 2 + 2 * MAX_BOXES as u32;
        let have = device.limits().max_sampled_textures_per_shader_stage;
        if have < needed {
            eprintln!("[wgr] WARN volumetric fire off: the march needs {needed} sampled textures, the device allows {have}");
        }
        let enabled = std::env::var("WGR_FIRE").map_or(true, |v| v != "0") && have >= needed;
        let gain = std::env::var("WGR_FIRE_GAIN").ok().and_then(|v| v.parse().ok()).unwrap_or(1.0);
        let smoke_scale = std::env::var("WGR_FIRE_SMOKE").ok().and_then(|v| v.parse().ok()).unwrap_or(1.0);
        let sim_shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_fire_sim"),
            source: wgpu::ShaderSource::Wgsl(include_str!("fire_sim.wgsl").into()),
        });
        let tex_entry = |binding: u32, filterable: bool| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable },
                view_dimension: wgpu::TextureViewDimension::D3,
                multisampled: false,
            },
            count: None,
        };
        let storage_entry = |binding: u32, format: wgpu::TextureFormat| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format,
                view_dimension: wgpu::TextureViewDimension::D3,
            },
            count: None,
        };
        let sim_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_fire_sim_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                tex_entry(2, true),
                tex_entry(3, true),
                tex_entry(4, true),
                tex_entry(5, false),
                tex_entry(6, false),
                storage_entry(7, wgpu::TextureFormat::Rgba16Float),
                storage_entry(8, wgpu::TextureFormat::R32Float),
            ],
        });
        let sim_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_fire_sim_pl"),
            bind_group_layouts: &[Some(&sim_layout)],
            immediate_size: 0,
        });
        let cp = |entry: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(entry),
                layout: Some(&sim_pl),
                module: &sim_shader,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(&device),
            })
        };
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_fire_sampler"),
            address_mode_u: wgpu::AddressMode::ClampToEdge,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            address_mode_w: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            ..Default::default()
        });
        let one = (1, 1, 1);
        let dummy_rgba_in = make_tex(device, "wgr_fire_dummy_rgba_in", wgpu::TextureFormat::Rgba16Float, one);
        let dummy_r_in = make_tex(device, "wgr_fire_dummy_r_in", wgpu::TextureFormat::R32Float, one);
        let dummy_rgba_out = make_tex(device, "wgr_fire_dummy_rgba_out", wgpu::TextureFormat::Rgba16Float, one);
        let dummy_r_out = make_tex(device, "wgr_fire_dummy_r_out", wgpu::TextureFormat::R32Float, one);

        // --- the march
        let march_shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_fire_march"),
            source: wgpu::ShaderSource::Wgsl(include_str!("fire_march.wgsl").into()),
        });
        let frag_tex = |binding: u32, dim: wgpu::TextureViewDimension| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                view_dimension: dim,
                multisampled: false,
            },
            count: None,
        };
        let march_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_fire_march_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT | wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                frag_tex(3, wgpu::TextureViewDimension::D2),
                frag_tex(4, wgpu::TextureViewDimension::D3),
                frag_tex(5, wgpu::TextureViewDimension::D3),
                frag_tex(6, wgpu::TextureViewDimension::D3),
                frag_tex(7, wgpu::TextureViewDimension::D3),
                frag_tex(8, wgpu::TextureViewDimension::D3),
                frag_tex(9, wgpu::TextureViewDimension::D3),
                frag_tex(10, wgpu::TextureViewDimension::D3),
                frag_tex(11, wgpu::TextureViewDimension::D3),
                frag_tex(12, wgpu::TextureViewDimension::D3),
                frag_tex(13, wgpu::TextureViewDimension::D3),
                frag_tex(14, wgpu::TextureViewDimension::D3),
                frag_tex(15, wgpu::TextureViewDimension::D3),
                frag_tex(16, wgpu::TextureViewDimension::D3),
                frag_tex(17, wgpu::TextureViewDimension::D3),
                frag_tex(18, wgpu::TextureViewDimension::D3),
                frag_tex(19, wgpu::TextureViewDimension::D3),
                frag_tex(20, wgpu::TextureViewDimension::D3),
                frag_tex(21, wgpu::TextureViewDimension::D3),
                frag_tex(22, wgpu::TextureViewDimension::D3),
                frag_tex(23, wgpu::TextureViewDimension::D3),
                frag_tex(24, wgpu::TextureViewDimension::D3),
                frag_tex(25, wgpu::TextureViewDimension::D3),
                frag_tex(26, wgpu::TextureViewDimension::D3),
                frag_tex(27, wgpu::TextureViewDimension::D3),
            ],
        });
        let march_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_fire_march_pl"),
            bind_group_layouts: &[Some(&march_layout)],
            immediate_size: 0,
        });
        // dst = dst * transmittance + radiance (premultiplied, as the volumetric smoke)
        let blend = wgpu::BlendComponent {
            src_factor: wgpu::BlendFactor::One,
            dst_factor: wgpu::BlendFactor::SrcAlpha,
            operation: wgpu::BlendOperation::Add,
        };
        let march = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_fire_march"),
            layout: Some(&march_pl),
            vertex: wgpu::VertexState {
                module: &march_shader,
                entry_point: Some("vs_fullscreen"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                cull_mode: None,
                ..Default::default()
            },
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &march_shader,
                entry_point: Some("fs_fire"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: Some(wgpu::BlendState { color: blend, alpha: blend }),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        let mask = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_fire_mask"),
            layout: Some(&march_pl),
            vertex: wgpu::VertexState {
                module: &march_shader,
                entry_point: Some("vs_fullscreen"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &march_shader,
                entry_point: Some("fs_fire_mask"),
                compilation_options: Default::default(),
                targets: &[Some(crate::water_tw::spray::mask_target())],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        let veil = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_fire_veil"),
            layout: Some(&march_pl),
            vertex: wgpu::VertexState {
                module: &march_shader,
                entry_point: Some("vs_fullscreen"),
                compilation_options: Default::default(),
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &march_shader,
                entry_point: Some("fs_fire_veil"),
                compilation_options: Default::default(),
                targets: &[
                    Some(wgpu::ColorTargetState {
                        format: VEIL_FORMAT,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    }),
                    Some(wgpu::ColorTargetState {
                        format: VEIL_AT_FORMAT,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    }),
                ],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        let march_params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_fire_march_params"),
            size: std::mem::size_of::<MarchParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let lut = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_fire_blackbody"),
            size: wgpu::Extent3d { width: LUT_SIZE as u32, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba16Float,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let table: Vec<u16> = blackbody_table()
            .iter()
            .map(|&v| crate::water_tw::textures::f32_to_f16(v))
            .collect();
        queue.write_texture(
            wgpu::TexelCopyTextureInfo { texture: &lut, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
            bytemuck::cast_slice(&table),
            wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(LUT_SIZE as u32 * 8), rows_per_image: None },
            wgpu::Extent3d { width: LUT_SIZE as u32, height: 1, depth_or_array_layers: 1 },
        );
        let lut_view = lut.create_view(&wgpu::TextureViewDescriptor::default());
        let froxel = (enabled && froxel::enabled()).then(|| froxel::Froxel::new(device, &march_layout, color_format, sample_count));
        let ghost = (enabled && fire_ghosts_enabled()).then(|| {
            let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
                label: Some("wgr_fire_ghost"),
                source: wgpu::ShaderSource::Wgsl([include_str!("fire_march.wgsl"), include_str!("fire_ghost.wgsl")].concat().into()),
            });
            let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_fire_ghost_g1"),
                entries: &[
                    wgpu::BindGroupLayoutEntry {
                        binding: 0,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
                        count: None,
                    },
                    wgpu::BindGroupLayoutEntry {
                        binding: 1,
                        visibility: wgpu::ShaderStages::COMPUTE,
                        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: false }, has_dynamic_offset: false, min_binding_size: None },
                        count: None,
                    },
                ],
            });
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_fire_ghost_pl"),
                bind_group_layouts: &[Some(&march_layout), Some(&layout)],
                immediate_size: 0,
            });
            let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some("wgr_fire_ghost"),
                layout: Some(&pl),
                module: &module,
                entry_point: Some("cs_ghost"),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(device),
            });
            (pipeline, layout)
        });
        FireSystem {
            enabled,
            clear: cp("cs_clear"),
            advect_vel: cp("cs_advect_vel"),
            advect_fwd: cp("cs_advect_fwd"),
            evolve: cp("cs_evolve"),
            coast_vel: cp("cs_coast_vel"),
            curl: cp("cs_curl"),
            forces: cp("cs_forces"),
            divergence: cp("cs_divergence"),
            jacobi: cp("cs_jacobi"),
            project: cp("cs_project"),
            solid_mask: cp("cs_solid_mask"),
            jacobi_m: cp("cs_jacobi_m"),
            project_m: cp("cs_project_m"),
            mg_smooth: cp("cs_mg_smooth"),
            mg_residual: cp("cs_mg_residual"),
            mg_restrict: cp("cs_mg_restrict"),
            mg_zero: cp("cs_mg_zero"),
            mg_prolong: cp("cs_mg_prolong"),
            light: cp("cs_light"),
            sun_dir: [0.0, 1.0, 0.0],
            wind: None,
            retired: 0,
            sim_layout,
            sampler,
            dummy_rgba_in,
            dummy_r_in,
            dummy_rgba_out,
            dummy_r_out,
            march_layout,
            march,
            mask,
            veil,
            march_params,
            last_bind: None,
            _lut: lut,
            lut_view,
            grids: Vec::new(),
            sources: Vec::new(),
            last: None,
            acc: 0.0,
            clock: 0.0,
            step_dt: STEP,
            steps: 0,
            frames_drawn: 0,
            gain,
            smoke_scale,
            flashes: Vec::new(),
            flash_gain: std::env::var("WGR_MUZZLE_FLASH_GAIN").ok().and_then(|v| v.parse().ok()).unwrap_or(1.0),
            froxel,
            ghost,
            ghost_ring: 0,
            ghost_out: Vec::new(),
        }
    }

    /// BOOM-005: the muzzle flashes alive this frame (FLASH_FLOATS each, see MAX_FLASHES).
    pub fn set_muzzle_flashes(&mut self, data: &[f32]) {
        self.flashes.clear();
        if !self.enabled { return; }
        for f in data.chunks_exact(FLASH_FLOATS).take(MAX_FLASHES) {
            if f.iter().all(|v| v.is_finite()) && f[3] >= 0.0 && f[7] > 0.0 {
                let mut a = [0.0; FLASH_FLOATS];
                a.copy_from_slice(f);
                self.flashes.push(a);
            }
        }
    }

    /// HEAT-HAZE: the fires reported this frame (empty while the fire system is off).
    pub fn sources(&self) -> &[FireSource] {
        &self.sources
    }

    /// SMOKE-WIND: the current wind (m/s, world), sent every frame with the sources.
    pub fn set_wind(&mut self, wind: [f32; 3]) {
        if wind.iter().all(|v| v.is_finite()) {
            self.wind = Some(wind);
        }
    }

    pub fn set_sources(&mut self, sources: &[FireSource]) {
        if !self.enabled {
            return;
        }
        self.sources.clear();
        self.sources.extend_from_slice(sources);
    }

    pub fn active(&self) -> bool {
        self.enabled && (!self.sources.is_empty() || !self.grids.is_empty() || !self.flashes.is_empty())
    }

    /// FIRE-SCENE-LIGHT: collect the flames' lights read back from the GPU (after queue.submit).
    pub fn harvest(&mut self, device: &wgpu::Device) {
        if let Some(f) = self.froxel.as_mut() {
            f.harvest(device);
        }
    }

    /// FIRE-SCENE-LIGHT: the flames as point lights for the scene (empty when off).
    pub fn scene_lights(&self) -> Vec<crate::ffi::WgrLight> {
        if !self.active() {
            return Vec::new();
        }
        self.froxel.as_ref().map_or_else(Vec::new, |f| f.scene_lights())
    }

    /// FIRE-GHOSTS: the boxes whose smoke was handed to the puff field this frame.
    pub fn take_ghosts(&mut self) -> Vec<crate::smoke_volume::GhostRequest> {
        std::mem::take(&mut self.ghost_out)
    }

    /// FIRE-FROXEL is drawing: the puff smoke goes through the fire's grid, not its own march.
    pub fn froxel_on(&self) -> bool {
        self.froxel.is_some()
    }

    /// AA-SMOKE-MS: this frame's multisampled scene depth (None at 1x); the froxel apply splits
    /// edge pixels per sample with it. Set every frame, so it never outlives a resize.
    pub fn set_msaa_depth(&mut self, view: Option<&wgpu::TextureView>) {
        if let Some(f) = self.froxel.as_mut() {
            f.depth_ms = view.cloned();
        }
    }

    /// Whether `record` has anything to do this frame (with FIRE-FROXEL, puff smoke alone is).
    pub fn wants_frame(&self, smoke_puffs: bool) -> bool {
        self.active() || (self.froxel.is_some() && smoke_puffs)
    }

    pub fn grid_count(&self) -> usize {
        self.grids.len()
    }

    /// Match the reported fires to boxes: the nearest `MAX_FIRES` within range get one.
    fn assign(&mut self, device: &wgpu::Device, cam: [f32; 3], ghosts: bool) {
        // FIRE-GHOSTS: the boxes handed over last frame go now
        self.grids.retain(|g| !g.evict);
        for g in &mut self.grids {
            g.seen = false;
        }
        let mut near: Vec<(f32, FireSource)> = self
            .sources
            .iter()
            .map(|s| {
                let d = [s.pos_radius[0] - cam[0], s.pos_radius[1] - cam[1], s.pos_radius[2] - cam[2]];
                ((d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt(), *s)
            })
            .filter(|(d, s)| *d < RANGE && s.params[0] > 0.0)
            .collect();
        // (owner, 2026-10-19: "the fire of a burning vehicle should be alive longer") -- with
        // only the nearest MAX_FIRES drawn, a barrage's short dirt bursts nearer the camera took
        // the burning car's flames and column away. A long fire (a wreck's flames, its column)
        // ranks at half its distance, and a fire that already has a box keeps it before a new one.
        let rank = |d: f32, s: &FireSource, grids: &[Grid]| {
            let kind = s.params[3];
            let long = (kind > 0.5 && kind < 1.5) || (kind > 3.5 && kind < 4.5);
            let has = grids.iter().any(|g| g.key == s.params[2].to_bits());
            d * if long { 0.5 } else { 1.0 } * if has { 0.6 } else { 1.0 } * if is_smoulder(kind) { 3.0 } else { 1.0 }
        };
        let grids = &self.grids;
        near.sort_by(|a, b| rank(a.0, &a.1, grids).total_cmp(&rank(b.0, &b.1, grids)));
        near.truncate(MAX_FIRES);
        for (_, s) in near {
            let key = s.params[2].to_bits();
            let wind = self.wind;
            if let Some(g) = self.grids.iter_mut().find(|g| g.key == key) {
                if !wind.is_some_and(|w| g.wants_new_frame(w)) {
                    g.src = s;
                    g.seen = true;
                    g.linger = -1.0;
                    continue;
                }
                // SMOKE-WIND: the wind has turned away from this plume's box. The box keeps the smoke
                // it holds (frozen: no more emission, it drifts with the wind and thins as a lingering
                // cloud does) under a key no source reports; the source gets a new box along the wind.
                self.retired = self.retired.wrapping_add(1);
                g.key = RETIRED_KEY | (self.retired & 0x3fff_ffff);
                g.retired = true;
                eprintln!("[wgr] SMOKE-WIND: kind {:.2} box turned {:.0} deg from the wind: retired, a new box along it", g.src.params[3], g.turn_from(wind.unwrap_or_default()).to_degrees());
            }
            // at most MAX_FIRES burning boxes; sourceless smoke may fill the rest of MAX_BOXES
            let burning = self.grids.iter().filter(|g| g.seen).count();
            if burning >= MAX_FIRES {
                continue;
            }
            if self.grids.len() >= MAX_BOXES {
                // every box taken: give up the sourceless cloud that has thinned out the most
                // (the least of it left to see), never a burning one; of clouds still at full
                // fade, the one that has dissipated longest
                let thinnest = self
                    .grids
                    .iter()
                    .enumerate()
                    .filter(|(_, g)| !g.seen && !g.evict)
                    .min_by(|a, b| a.1.fade.total_cmp(&b.1.fade).then(b.1.lingered().total_cmp(&a.1.lingered())))
                    .map(|(i, _)| i);
                match thinnest {
                    // FIRE-GHOSTS: drawn once more while its smoke is handed to the puff field;
                    // the new burst gets the box next frame
                    Some(i) if ghosts => {
                        self.grids[i].evict = true;
                        continue;
                    }
                    Some(i) => {
                        self.grids.swap_remove(i);
                    }
                    None => continue,
                }
            }
            // FIRE-BUDGET: count the boxes already at the fine resolution (more cells than the plain size)
            let fine = self.grids.iter().filter(|g| g.dims[0] > NX).count();
            FINE_CROWDED.store(fine >= fine_budget(), std::sync::atomic::Ordering::Relaxed);
            self.grids.push(Grid::new(device, key, s));
            FINE_CROWDED.store(false, std::sync::atomic::Ordering::Relaxed);
        }
        for g in &mut self.grids {
            if !g.seen {
                // SMOKE-WIND: its smoke still rides the wind there is now, not the one of its last report
                if let Some(w) = self.wind {
                    g.src.wind[0] = w[0];
                    g.src.wind[1] = w[1];
                    g.src.wind[2] = w[2];
                }
                // no longer reported: the bed stops burning and the box fades out -- after the
                // smoke it already put in the air has had its time (smoke-only plumes, see `linger`)
                g.src.params[0] = 0.0;
                if g.linger < 0.0 {
                    g.linger = linger_for(g.src.params[3]);
                    g.linger_total = g.linger;
                }
            }
        }
    }

    fn bind(&self, device: &wgpu::Device, g: &Grid, b: Binds) -> wgpu::BindGroup {
        let addr = |o: Option<&wgpu::TextureView>| o.map_or(0usize, |v| v as *const wgpu::TextureView as usize);
        let key = [addr(b.fields), addr(b.vel), addr(b.aux), addr(b.p), addr(b.d), addr(b.out_rgba), addr(b.out_r)];
        let cached = bind_cache_enabled();
        if cached {
            let mut c = g.binds.borrow_mut();
            let base = g as *const Grid as usize;
            if c.base != base {
                c.map.clear();
                c.base = base;
            }
            if let Some(bg) = c.map.get(&key) {
                return bg.clone();
            }
        }
        let params = &g.params;
        let v = |o: Option<&wgpu::TextureView>, d: &Tex| -> wgpu::TextureView { o.cloned().unwrap_or_else(|| d.1.clone()) };
        let views = [
            v(b.fields, &self.dummy_rgba_in),
            v(b.vel, &self.dummy_rgba_in),
            v(b.aux, &self.dummy_rgba_in),
            v(b.p, &self.dummy_r_in),
            v(b.d, &self.dummy_r_in),
            v(b.out_rgba, &self.dummy_rgba_out),
            v(b.out_r, &self.dummy_r_out),
        ];
        let mut entries = vec![
            wgpu::BindGroupEntry { binding: 0, resource: params.as_entire_binding() },
            wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.sampler) },
        ];
        for (i, view) in views.iter().enumerate() {
            entries.push(wgpu::BindGroupEntry { binding: 2 + i as u32, resource: wgpu::BindingResource::TextureView(view) });
        }
        let bg = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_fire_sim_bind"),
            layout: &self.sim_layout,
            entries: &entries,
        });
        if cached {
            g.binds.borrow_mut().map.insert(key, bg.clone());
        }
        bg
    }

    /// The pressure solve of one step: `cycles` multigrid V(2,2) cycles (FIRE-MG) or, with 0 or
    /// no coarse levels, the JACOBI sweeps; warm-started from `pres[pc]`, returns the index of
    /// the pressure buffer holding the result. `level_groups` is the dispatch size `run` uses:
    /// set to a coarse level's while that level is solved, and back to `groups`.
    fn solve_pressure<'g>(
        &self,
        g: &'g Grid,
        mut pc: usize,
        groups: (u32, u32, u32),
        cycles: u32,
        masked: bool,
        level_groups: &std::cell::Cell<(u32, u32, u32)>,
        run: &mut dyn FnMut(&wgpu::ComputePipeline, Binds<'g>),
    ) -> usize {
        let none = || Binds { fields: None, vel: None, aux: None, p: None, d: None, out_rgba: None, out_r: None };
        if let (Some(res0), false, true) = (&g.mg_res, g.mg.is_empty(), cycles > 0) {
            // FIRE-MG: V(2,2) cycles, warm-started from the last step's pressure like the Jacobi solve
            let last = g.mg.len() - 1;
            let mut ec = vec![0usize; g.mg.len()];
            for _ in 0..cycles {
                for _ in 0..2 {
                    run(&self.mg_smooth, Binds { p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_r: Some(&g.pres[1 - pc].1), ..none() });
                    pc = 1 - pc;
                }
                run(&self.mg_residual, Binds { p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_r: Some(&res0.1), ..none() });
                let mut fine_res = &res0.1;
                for (li, lv) in g.mg.iter().enumerate() {
                    level_groups.set(lv.groups);
                    run(&self.mg_restrict, Binds { d: Some(fine_res), out_r: Some(&lv.rhs.1), ..none() });
                    run(&self.mg_zero, Binds { out_r: Some(&lv.e[0].1), ..none() });
                    ec[li] = 0;
                    for _ in 0..if li == last { MG_COARSE_SWEEPS } else { 2 } {
                        run(&self.mg_smooth, Binds { p: Some(&lv.e[ec[li]].1), d: Some(&lv.rhs.1), out_r: Some(&lv.e[1 - ec[li]].1), ..none() });
                        ec[li] = 1 - ec[li];
                    }
                    if li < last {
                        run(&self.mg_residual, Binds { p: Some(&lv.e[ec[li]].1), d: Some(&lv.rhs.1), out_r: Some(&lv.res.1), ..none() });
                        fine_res = &lv.res.1;
                    }
                }
                for li in (0..last).rev() {
                    let (lv, co) = (&g.mg[li], &g.mg[li + 1]);
                    level_groups.set(lv.groups);
                    run(&self.mg_prolong, Binds { p: Some(&lv.e[ec[li]].1), d: Some(&co.e[ec[li + 1]].1), out_r: Some(&lv.e[1 - ec[li]].1), ..none() });
                    ec[li] = 1 - ec[li];
                    for _ in 0..2 {
                        run(&self.mg_smooth, Binds { p: Some(&lv.e[ec[li]].1), d: Some(&lv.rhs.1), out_r: Some(&lv.e[1 - ec[li]].1), ..none() });
                        ec[li] = 1 - ec[li];
                    }
                }
                level_groups.set(groups);
                run(&self.mg_prolong, Binds { p: Some(&g.pres[pc].1), d: Some(&g.mg[0].e[ec[0]].1), out_r: Some(&g.pres[1 - pc].1), ..none() });
                pc = 1 - pc;
                for _ in 0..2 {
                    run(&self.mg_smooth, Binds { p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_r: Some(&g.pres[1 - pc].1), ..none() });
                    pc = 1 - pc;
                }
            }
        } else {
            for _ in 0..JACOBI {
                if masked {
                    // SIM-MASK: the solid mask `step_grid` wrote into `tmp`
                    run(&self.jacobi_m, Binds { aux: Some(&g.tmp.1), p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_r: Some(&g.pres[1 - pc].1), ..none() });
                } else {
                    run(&self.jacobi, Binds { p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_r: Some(&g.pres[1 - pc].1), ..none() });
                }
                pc = 1 - pc;
            }
        }
        pc
    }

    fn step_grid(&self, device: &wgpu::Device, queue: &wgpu::Queue, encoder: &mut wgpu::CommandEncoder, gi: usize) -> (usize, usize) {
        self.step_grid_with(device, queue, encoder, gi, sim_mask(), turb_skip_enabled())
    }

    /// `step_grid` with SIM-MASK chosen by the caller (the equivalence test runs both)
    fn step_grid_with(&self, device: &wgpu::Device, queue: &wgpu::Queue, encoder: &mut wgpu::CommandEncoder, gi: usize, mask_on: bool, turb_on: bool) -> (usize, usize) {
        let g = &self.grids[gi];
        let p = self.sim_params_with(gi, turb_on);
        // BOOM-001: thrown earth (kind 5), see the pressure solve below
        let dirt = g.src.params[3] > 4.5;
        queue.write_buffer(&g.params, 0, bytemuck::bytes_of(&p));
        let groups = (g.dims[0].div_ceil(4), g.dims[1].div_ceil(4), g.dims[2].div_ceil(4));
        let c = g.cur;
        let n = 1 - c;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_fire_step"), timestamp_writes: None });
        // the dispatch size: the box's, or a coarse multigrid level's while one is being solved
        let level_groups = std::cell::Cell::new(groups);
        let mut run = |pipeline: &wgpu::ComputePipeline, b: Binds| {
            let bg = self.bind(device, g, b);
            pass.set_pipeline(pipeline);
            pass.set_bind_group(0, &bg, &[]);
            let gr = level_groups.get();
            pass.dispatch_workgroups(gr.0, gr.1, gr.2);
        };
        let none = || Binds { fields: None, vel: None, aux: None, p: None, d: None, out_rgba: None, out_r: None };
        if g.needs_clear {
            for t in [&g.fields[0], &g.fields[1], &g.vel[0], &g.vel[1], &g.tmp, &g.curl] {
                run(&self.clear, Binds { out_rgba: Some(&t.1), ..none() });
            }
            for t in [&g.pres[0], &g.pres[1], &g.expansion, &g.div] {
                run(&self.clear, Binds { out_r: Some(&t.1), ..none() });
            }
        }
        // 1. velocity advects itself
        run(&self.advect_vel, Binds { vel: Some(&g.vel[c].1), out_rgba: Some(&g.vel[n].1), ..none() });
        // 2-3. MacCormack scalars, then the flame
        run(&self.advect_fwd, Binds { fields: Some(&g.fields[c].1), vel: Some(&g.vel[c].1), out_rgba: Some(&g.tmp.1), ..none() });
        run(&self.evolve, Binds {
            fields: Some(&g.fields[c].1),
            vel: Some(&g.vel[c].1),
            aux: Some(&g.tmp.1),
            out_rgba: Some(&g.fields[n].1),
            out_r: Some(&g.expansion.1),
            ..none()
        });
        // 4-5. curl, then the forces into the other velocity buffer
        run(&self.curl, Binds { vel: Some(&g.vel[n].1), out_rgba: Some(&g.curl.1), ..none() });
        run(&self.forces, Binds {
            fields: Some(&g.fields[n].1),
            vel: Some(&g.vel[n].1),
            aux: Some(&g.curl.1),
            out_rgba: Some(&g.vel[c].1),
            ..none()
        });
        // 6-8. divergence, pressure, projection back into vel[n]
        // BOOM-001: thrown earth is not a gas. While a dirt burst is in the air its jets fly on
        // their own (no pressure: a zero field projects the velocity through unchanged, walls
        // still enforced); incompressibility would round the crown of spikes into one ball.
        let mut pc = g.pcur;
        // SIM-MASK: `tmp` (the forward-advected fields, spent once `evolve` ran) takes the solid mask the Jacobi sweeps and the
        // projection read; the multigrid path keeps its own solid questions
        let masked = mask_on && !(mg_cycles() > 0 && g.mg_res.is_some() && !g.mg.is_empty());
        if masked {
            run(&self.solid_mask, Binds { out_rgba: Some(&g.tmp.1), ..none() });
        }
        if dirt && g.time < 2.5 {
            run(&self.clear, Binds { out_r: Some(&g.pres[pc].1), ..none() });
        } else {
            run(&self.divergence, Binds { vel: Some(&g.vel[c].1), d: Some(&g.expansion.1), out_r: Some(&g.div.1), ..none() });
            pc = self.solve_pressure(g, pc, groups, mg_cycles(), masked, &level_groups, &mut run);
        }
        if masked {
            run(&self.project_m, Binds { aux: Some(&g.tmp.1), vel: Some(&g.vel[c].1), p: Some(&g.pres[pc].1), out_rgba: Some(&g.vel[n].1), ..none() });
        } else {
            run(&self.project, Binds { vel: Some(&g.vel[c].1), p: Some(&g.pres[pc].1), out_rgba: Some(&g.vel[n].1), ..none() });
        }
        if let Some(light) = &g.light {
            // FIRE-LIGHT: the light volume from the fields this step produced
            level_groups.set(((g.dims[0] / 2).div_ceil(4), (g.dims[1] / 2).div_ceil(4), (g.dims[2] / 2).div_ceil(4)));
            run(&self.light, Binds { fields: Some(&g.fields[n].1), out_rgba: Some(&light.1), ..none() });
            level_groups.set(groups);
        }
        drop(pass);
        (n, pc)
    }


    /// SMOKE-COAST: one step of a sourceless cloud past `FREEZE_AFTER` -- its smoke advected and dissipated as in a full
    /// step (the same `sim_params`, so the same rates), its velocity only shifted by `sub` (box frame, m/s: the drift the
    /// box now carries) and scaled by `keep`; no forces and no pressure solve. Three passes of the full step's thirty-odd.
    #[allow(clippy::too_many_arguments)]
    fn coast_grid(&self, device: &wgpu::Device, queue: &wgpu::Queue, encoder: &mut wgpu::CommandEncoder, gi: usize, sub: [f32; 3], keep: f32) -> usize {
        let g = &self.grids[gi];
        let mut p = self.sim_params(gi);
        p.coast = [sub[0], sub[1], sub[2], keep];
        queue.write_buffer(&g.params, 0, bytemuck::bytes_of(&p));
        let groups = (g.dims[0].div_ceil(4), g.dims[1].div_ceil(4), g.dims[2].div_ceil(4));
        let c = g.cur;
        let n = 1 - c;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_fire_coast"), timestamp_writes: None });
        let mut run = |pipeline: &wgpu::ComputePipeline, b: Binds, gr: (u32, u32, u32)| {
            let bg = self.bind(device, g, b);
            pass.set_pipeline(pipeline);
            pass.set_bind_group(0, &bg, &[]);
            pass.dispatch_workgroups(gr.0, gr.1, gr.2);
        };
        let none = || Binds { fields: None, vel: None, aux: None, p: None, d: None, out_rgba: None, out_r: None };
        run(&self.advect_fwd, Binds { fields: Some(&g.fields[c].1), vel: Some(&g.vel[c].1), out_rgba: Some(&g.tmp.1), ..none() }, groups);
        run(
            &self.evolve,
            Binds {
                fields: Some(&g.fields[c].1),
                vel: Some(&g.vel[c].1),
                aux: Some(&g.tmp.1),
                out_rgba: Some(&g.fields[n].1),
                out_r: Some(&g.expansion.1),
                ..none()
            },
            groups,
        );
        run(&self.coast_vel, Binds { vel: Some(&g.vel[c].1), out_rgba: Some(&g.vel[n].1), ..none() }, groups);
        if let Some(light) = &g.light {
            let half = ((g.dims[0] / 2).div_ceil(4), (g.dims[1] / 2).div_ceil(4), (g.dims[2] / 2).div_ceil(4));
            run(&self.light, Binds { fields: Some(&g.fields[n].1), out_rgba: Some(&light.1), ..none() }, half);
        }
        drop(pass);
        n
    }

    /// The solver's parameters for box `gi` this step: its kind, size and source, and every look lever.
    fn sim_params(&self, gi: usize) -> SimParams {
        self.sim_params_with(gi, turb_skip_enabled())
    }

    fn sim_params_with(&self, gi: usize, turb_skip_on: bool) -> SimParams {
        let g = &self.grids[gi];
        // TURB-SKIP (fire_sim.wgsl cs_forces, janga.w): the turbulence not evaluated where its mask is exactly 0
        let turb_skip = if turb_skip_on { 1.0 } else { 0.0 };
        let s = &g.src;
        let intensity = s.params[0].clamp(0.0, 1.0);
        let smokiness = s.params[1].clamp(0.0, 1.0);
        let radius = s.pos_radius[3].max(0.2);
        // Fire Pro's campfire preset (editor/presets/campfire.json), the flame scaled to the bed
        // and the smoke to how much this fire smokes (a wreck's burning fuel and tyres, a
        // fireplace's wood). An explosion (kind 2) is a burst: a fireball off the ground, hotter,
        // rising faster, its gas expanding as it burns (Fire Pro's fuel-fireball look).
        let explosion = s.params[3] > 1.5 && s.params[3] < 2.5;
        let smoke_only = s.params[3] > 2.5;
        // FIRE-002: a wreck's black column (kind 4, Fire Pro's smoke stack) and a wreck's flames
        // (kind 1, Fire Pro's delayed ignition); see FireVolumeKind on the engine side
        let stack = s.params[3] > 3.5 && s.params[3] < 4.5;
        let wreck = s.params[3] > 0.5 && s.params[3] < 1.5;
        // BOOM-001: a ground burst's thrown earth (kind 5): no flame, a burst of heavy brown soil
        // thrown up and out in jets (the crown), falling back, its fine dust hanging and drifting
        let dirt = s.params[3] > 4.5;
        // Froude scaling from the campfire the preset was tuned on (a 0.8 m bed): a fire twice
        // the size has flames twice as tall, rising and living sqrt(2) longer and faster. Big
        // beds also burn patchily (Fire Pro's burst variation), which breaks one tall tongue
        // into many flamelets that puff.
        let scale = (radius / 0.8).clamp(0.4, 5.0);
        let froude = scale.sqrt();
        // the delayed-ignition preset's source is a 0.65 m sphere
        let froude_di = (radius / 0.65).clamp(0.4, 5.0).sqrt();
        // Per kind: (emitter lift, source heat, source rise, flame life, expansion, buoyancy).
        let (lift, heat, rise, life, expand, buoy) = if dirt {
            // the column of thrown earth stands on the ground: its emitter is 3.2 radii tall
            (3.0, 1.0, 0.0, 0.65, 0.3, 4.7)
        } else if explosion {
            // FIRE-002 (owner, 2026-10-13: "the fireball does not look real"): Fire Pro's fuel
            // fireball as a BURST, not a jet -- a charge that blows outward for a fraction of a
            // second, expands as it burns (6.23 in the preset) and rolls up on its own buoyancy
            // (4.66), not a 3 m/s column fed for the whole explosion
            // (ROCKET-014, r87p 2026-11-24: at 0.9 s times the Froude factor -- 1.4 s for a LAW -- the flame still
            // burned orange through the whole cloud 1.6 s on, with the source parcels or without; the reference and
            // the course show the fire for 0.3-0.4 s, then only embers in the dust: WGR_FIRE_BLAST_LIFE s, 0.35)
            (0.55, 30.0, 0.0, if blast_tear() { blast_life() * froude.sqrt() } else { 1.6 * froude }, 2.0, 4.7)
        } else if wreck {
            // Fire Pro's delayed-ignition preset (editor/presets/delayed-ignition.json) instead of
            // the campfire: a weak source (heat 1.5) whose flame lives long (1.2 s), keeps heating
            // as it burns (4) and rises lazily (buoyancy 1.6), so a burning hull rolls up in big
            // slow tongues under dark smoke rather than flickering like a small flame.
            // (owner, 2026-10-19: "have the flames be faster") -- livelier than the preset: a
            // hotter source rising twice as fast, shorter-lived tongues and buoyancy 2.8, so a
            // burning car licks upward instead of rolling (it also ran in slow motion, see STEP)
            (0.5, 2.2, 1.0 * froude_di, 0.85 * froude_di, 1.0, 2.8)
        } else {
            (0.5, 10.0, 0.92 * froude, 0.65 * froude, 0.3, 4.7)
        };
        let patchy = if smoke_only { 0.0 } else { ((radius - 0.6) / 1.2).clamp(0.0, 0.75) };
        // Fire Pro's industrial-smoke preset (editor/presets/industrial-smoke.json): no flame, a
        // little heat, a lot of smoke, a steady rise; it drifts with the wind. Scaled to the
        // smoke's 0.06/s dissipation (what stays is rate / dissipation) and cooler than a stack's:
        // a grenade's cloud rolls along a few metres up rather than climbing to the box's lid.
        // A wreck's column (stack) is the preset as a stack: hot enough to climb out of the box
        // and so dense it stands black against the sky (owner, 2026-10-13: "thick black smoke").
        let (heat, smoke_rate, rise, buoy) = if dirt {
            // a short, dense charge: the earth leaves the ground at ~25 m/s scaled to the crater
            // SMOKE-LESS: a small charge throws its earth less far (a hand grenade's left the ground
            // at a shell's 25 m/s and stood 8 m across, black: r28)
            // (and throws less of it: a grenade's cloud was still a shell's amount of earth in a smaller
            // box, near black and 7 m across -- r29)
            (0.5, 90.0 * intensity.max(0.05) * (radius / 3.2).clamp(0.1, 1.0).powf(1.5), 70.0 * (radius / 3.2).clamp(0.1, 1.0).sqrt(), 0.6)
        } else if stack {
            (5.0, 10.0 * intensity.max(0.05), 2.5 * froude, 1.6)
        } else if smoke_only {
            (3.0, 4.0 * intensity.max(0.05), 1.2 * froude, 1.8)
        } else {
            (heat, 1.5 * smokiness * smokiness, rise, buoy)
        };
        // the soot the flame itself gives off as it burns (Fire Pro flame smokeRate): the
        // campfire's 1.2, the delayed ignition's 1, the fuel fireball's 5 (a burning vehicle's
        // fuel goes up black: the smokiest bursts lean that way)
        let flame_smoke = if explosion {
            (0.6 + 1.2 * smokiness + 2.0 * smokiness.powi(4)) * if blast_look() { 1.8 } else { 1.0 } * if blast_tear() { 1.5 } else { 1.0 }
        } else if wreck {
            0.5 + smokiness
        } else {
            0.6 + 1.2 * smokiness
        };
        // the burst: the charge burns for its first ~0.6 s (the box's own clock; Fire Pro's charge
        // carries fuel that keeps it burning, this solver has none), then the fireball lives on
        // what it already holds. A 0.4 s charge was torn apart before it was ever seen.
        let burst = if explosion && blast_tear() {
            // ROCKET-004: a short charge, torn apart (see blast_tear)
            1.0 - smooth01(0.06, 0.28, g.time)
        } else if explosion {
            1.0 - smooth01(0.3, 0.8, g.time)
        } else if dirt {
            // the earth is thrown in the first few tenths of a second, then only falls and drifts
            1.0 - smooth01(0.08, 0.3, g.time)
        } else {
            1.0
        };
        let emit_strength = if explosion || dirt { burst } else { intensity };
        // a flame leans in the wind but stands on its fuel: the gas takes up at most 6 m/s of it
        // (at the weather's 30 m/s the whole flame lay down along the ground and ran into the
        // side of its box -- the owner's "invisible wall"); smoke takes all of it
        let (wx, wz) = (s.wind[0], s.wind[2]);
        let wlen = (wx * wx + wz * wz).sqrt();
        let wcap = if smoke_only { 1.0 } else { (6.0 / wlen.max(1e-3)).min(1.0) };
        let (wx, wz) = (wx * wcap, wz * wcap);
        // PLUME-EPIC: a blast's box only (zeros elsewhere: epic2.w 0, everything off)
        let epic = if explosion { fire_plume_epic() } else { ([0.0; 4], [0.0; 4]) };
        SimParams {
            origin_cell: [g.origin[0], g.origin[1], g.origin[2], g.cell],
            dims: [g.dims[0], g.dims[1], g.dims[2], 1],
            // w: the solids' column size (the box width / 10)
            step: [self.step_dt * g.dt_scale, g.time, (g.key % 97) as f32 * 1.7, g.width / 10.0],
            // the bed's flattened sphere stands on the ground (its half-height is 0.45 r)
            emitter: [s.pos_radius[0], s.pos_radius[1] + radius * lift, s.pos_radius[2], radius],
            emit: [emit_strength, heat, smoke_rate, rise],
            flame: [life, flame_smoke, if wreck { 4.0 } else { 3.0 }, expand],
            // the fireball's soot is heavy (the preset's smoke weight 1.45: it curls down round
            // the rising ball, the mushroom) and its eddies few and big (vorticity 1.08)
            // thrown earth is heavy (it falls back round the column: the reference photos' crown
            // and curtain) and the air brakes it hard; its dust billows
            motion: if dirt {
                [buoy, 0.12, 0.12, 2.4]
            } else if explosion {
                [buoy, 0.6, 0.1, 1.5]
            } else {
                [buoy, 0.12, 0.1, 3.2]
            },
            // turbulence: stronger for a bigger fire, its eddies a metre or so whatever the size
            losses: if dirt {
                // the heavy soil settles out over seconds; the dust that stays thins slowly
                // SMOKE-LESS: 0.16/s at a share of 1; at 0.45 the dust is a third of itself 1.4 s on
                [0.6, 0.16 / (blast_smoke() * blast_smoke()).min(1.0), 0.7 * froude, 1.4]
            } else if stack {
                // a column cools slower than a grenade's cloud (it climbs) and thins slower still:
                // at 0.02/s its smoke is still half there 35 s on, at the far end of its box
                [0.4, 0.02, 0.5 * froude, 1.6]
            } else if smoke_only {
                // stronger, larger eddies than a flame's: what makes a plume billow instead of
                // spreading as a smooth sheet; a grenade's smoke lasts (dissipation 0.06/s: at
                // 0.35 a drifting plume was down to an eighth six seconds out, and the box's far
                // end stood empty while the old puffs carried the cloud; 0.04 since 2026-10-13:
                // "make the smoke really go far and live long")
                [0.62, 0.04, 0.5 * froude, 1.6]
            } else if wreck {
                // delayed ignition: cooling 0.62, its smoke thinning at 0.35/s, turbulence 0.6
                [0.62 / froude_di, 0.35, 0.85 * froude_di, 1.1]
            } else if explosion {
                // the fuel fireball cools slowly (0.26) and rolls in big eddies
                // SMOKE-LESS: the soot thins faster by the share (0.3/s at 1)
                if blast_look() {
                    // (its soot is the smoke an explosion leaves: 0.45/s, a few seconds of it)
                    // (ROCKET-004: more turbulence -- the ball breaks into tongues)
                    [1.5, 0.45, 1.9 * froude * if blast_tear() { 1.7 } else { 1.0 }, 0.9]
                } else {
                    [0.3, 0.3 / blast_smoke().min(1.0), 1.0 * froude, 1.6]
                }
            } else {
                [0.62 / froude, 0.94 - 0.5 * smokiness, 0.8 * froude, 1.1]
            },
            // the wind bends the plume; Fire Pro pushes with a gentle constant force, OP relaxes the
            // gas toward the weather's wind (the one the sprite smoke drifts with). A flame lives
            // about a second, so it must take the wind up within that second to lean at all (it
            // was 0.15/s at half the wind: the flames stood straight while the smoke drifted).
            // The buoyant rise keeps its own vertical speed, so a flame leans, it does not lie down.
            // y: how patchily the bed burns (0 a steady bed)
            // the wind in the box's frame; extra.z: the frame's turn, for the world's solid columns
            wind: [
                wx * g.yaw.cos() + wz * g.yaw.sin(),
                patchy,
                -wx * g.yaw.sin() + wz * g.yaw.cos(),
                if smoke_only { 1.5 } else { 1.8 },
            ],
            // w: the charge's outward speed while it bursts (the preset's 7 m/s at its 0.5 m)
            extra: [
                if smoke_only { 0.0 } else { 1.0 },
                if smoke_only { 1.0 } else { 0.7 },
                g.yaw,
                if explosion {
                    // (ROCKET-004: thrown out twice as hard, so the ball tears into lobes)
                    4.0 * froude.sqrt() * burst * if blast_tear() { 2.2 } else { 1.0 }
                } else if dirt {
                    60.0 * burst * (radius / 3.2).clamp(0.1, 1.0).sqrt()
                } else {
                    0.0
                },
            ],
            // the column a third grey on average, swinging between near all-black and mostly grey
            // puffs; the flames' own soot mostly black
            // dirt: a share of fine, pale dust among the dark clods (w: the crown's jets, fire_sim)
            tint: if dirt {
                [0.55, 0.35, 0.0, 1.0]
            } else if stack {
                [0.32, 0.4, 0.0, 0.0]
            } else if wreck {
                [0.15, 0.25, 0.0, 0.0]
            } else if explosion {
                // z: FIRE-PARCELS, the blast's source parcels (fire_sim.wgsl)
                // x, y: SMOKE-120-GREY, a big blast's new soot partly grey (0 = all black, as before)
                // SMOKE-GREY-2: every blast with a fireball (size >= MIN_SIZE), mean SHARE x strength
                let gw = fire_big_smoke_grey(radius);
                [fire_big_smoke_share() * gw, 0.3 * gw, fire_parcels() as f32, 0.0]
            } else {
                [0.0; 4]
            },
            // FIRE-LIGHT: the sun in the box's frame (fire_march.wgsl dirToBox)
            light: {
                let (sn, cs) = g.yaw.sin_cos();
                let d = self.sun_dir;
                // w: FIRE-POCKETS, how much longer the fireball's flame lives in its pockets
                [d[0] * cs + d[2] * sn, d[1], -d[0] * sn + d[2] * cs, // (BLAST-LOOK: r31's ball still burned at 3.5 s -- the longest parcels 2.5 times, not 5)
                    if explosion { if blast_look() { fire_pockets().min(1.5) } else { fire_pockets() } } else { 0.0 }]
            },
            // E3 / E4: off unless switched on (0 = the solver as before)
            combust: fire_combust(),
            // FIRE-JANGA: z heat-to-smoke, w plume lift, a blast's box only (0 = off)
            couple: {
                let mut c = fire_couple();
                if explosion {
                    let (hs, pl) = fire_janga_sim();
                    c[2] = hs;
                    c[3] = pl;
                }
                c
            },
            // y, z: FIRE-SOURCE-PATCHY patchiness and burst, a blast's box only (0 = off)
            janga: if explosion {
                let (patchy, burst) = fire_source();
                [fire_plume_body(), patchy, burst, turb_skip]
            } else {
                [0.0, 0.0, 0.0, turb_skip]
            },
            // x, y: DUST-ROPES ropes and settling, a blast's box only (0 = off)
            dust: if explosion {
                let (ropes, settle, _) = fire_dust();
                let (unit, gain, _, _, _) = fire_dust2();
                [ropes, settle, unit, gain]
            } else {
                [0.0; 4]
            },
            // DUST-ROPES-2: rope width, rope dust, parcel dust kept (a blast's box only)
            dust2: if explosion {
                let (_, _, width, rope_dust, keep) = fire_dust2();
                [width, rope_dust, keep, 0.0]
            } else {
                [0.0; 4]
            },
            // PLUME-EPIC: a blast's box only (epic2.w 0 elsewhere: everything off)
            epic: epic.0,
            epic2: epic.1,
            coast: [0.0; 4],
            floor: s.floor,
            ceiling: s.ceiling,
        }
    }

    /// Simulate and draw, at the volumetric smoke's slot. `scene`: the HDR scene target;
    /// `depth`: the single-sample scene depth; `inv_view_proj`: camera-relative.
    #[allow(clippy::too_many_arguments)]
    pub fn record(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        scene: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        render_size: (u32, u32),
        cam: [f32; 3],
        inv_view_proj: [f32; 16],
        sun_dir: [f32; 3],
        sun_radiance: [f32; 3],
        ambient: [f32; 3],
        veil: Option<(&wgpu::TextureView, &wgpu::TextureView)>,
        timers: &crate::gpu_timers::GpuTimers,
        smoke: Option<&SmokeInput>,
        ghost_sink: Option<&wgpu::Buffer>,
    ) -> bool {
        if !self.enabled {
            return false;
        }
        let froxel_smoke = self.froxel.is_some() && smoke.is_some_and(|s| s.bounds.is_some());
        // VFX-VIDEO: real time, or the capture's pinned game-time step (frame_clock.rs)
        let dt = crate::frame_clock::frame_dt(&mut self.last, 0.0).min(0.25);
        self.sun_dir = sun_dir;
        let ghosts = self.ghost.is_some() && ghost_sink.is_some();
        self.assign(device, cam, ghosts);
        // fades: a second in and out
        for g in &mut self.grids {
            if !g.seen && g.linger > 0.0 {
                g.linger = (g.linger - dt).max(0.0);
            }
            let target = if g.seen || g.src.params[0] > 0.0 {
                1.0
            } else if g.linger_total > 0.0 {
                fade_target(g.linger, g.linger_total)
            } else {
                0.0
            };
            // a burst is there at once; a bed fades in over half a second
            let rise = if g.src.params[3] > 1.5 { 1.0 } else { dt * 2.0 };
            g.fade += (target - g.fade).clamp(-dt, rise);
            // SMOKE-WIND: the drift follows the wind smoothly (a turned wind turns it over ~WIND_RELAX)
            let k = wind_blend(dt);
            g.drift[0] += (g.src.wind[0] * 0.8 - g.drift[0]) * k;
            g.drift[1] += (g.src.wind[2] * 0.8 - g.drift[1]) * k;
            // frozen smoke (no longer solved, see `frozen`) still drifts with the wind and rises
            if g.frozen() {
                let d = [g.drift[0] * dt, FROZEN_RISE * dt, g.drift[1] * dt];
                for k in 0..3 {
                    g.origin[k] += d[k];
                    g.pivot[k] += d[k];
                }
            }
        }
        self.grids.retain(|g| g.seen || g.fade > 0.0);
        if self.grids.is_empty() && self.flashes.is_empty() && !froxel_smoke {
            if let Some(f) = self.froxel.as_mut() {
                f.idle();
            }
            // Nothing to march: the veil says so, rather than last frame's dust.
            if let Some((v, at)) = veil {
                drop(Self::veil_pass(encoder, v, at, true));
                return true;
            }
            return false;
        }
        // One solver step per frame, as long as the frame took: at most one step was ever taken
        // and it was always 1/60 s, so below 60 fps every fire ran in slow motion -- two thirds
        // speed at 40 fps, half at 30 (owner, 2026-10-19: "have the flames be faster"). Now the
        // step covers the real frame time up to 1/30 s (semi-Lagrangian advection stays stable
        // at that), same GPU cost; only below 30 fps does it fall behind again.
        self.acc = (self.acc + dt).min(STEP * 2.0);
        if self.acc >= STEP && !self.grids.is_empty() {
            self.step_dt = self.acc;
            self.acc = 0.0;
            self.clock += self.step_dt;
            timers.begin(encoder, crate::gpu_timers::Region::FireSim);
            encoder.push_debug_group("wgr_fire_sim");
            let coast = coast_enabled();
            for gi in 0..self.grids.len() {
                let mode = sim_mode(self.grids[gi].frozen(), self.grids[gi].evict, coast);
                if mode == SimMode::Skip {
                    continue;
                }
                {
                    // FIRE-SMOULDER: a crater's smoke steps every other frame, twice as far (while
                    // that stays within the 1/30 s the advection is stable at); so does a coasting cloud
                    let g = &mut self.grids[gi];
                    let half = (is_smoulder(g.src.params[3]) || mode == SimMode::Coast) && self.step_dt <= STEP * 1.01;
                    g.dt_scale = if half { 2.0 } else { 1.0 };
                    if half {
                        g.skip = !g.skip;
                        if g.skip {
                            continue;
                        }
                    }
                }
                let (n, pc) = if mode == SimMode::Coast {
                    // the drift the box took over since the last step comes out of the gas; the rest calms down
                    let g = &self.grids[gi];
                    let carried = drift_in_box(g.drift, g.yaw);
                    let sub = [carried[0] - g.coast_sub[0], carried[1] - g.coast_sub[1], carried[2] - g.coast_sub[2]];
                    let keep = (-COAST_DAMPING * self.step_dt * g.dt_scale).exp();
                    let n = self.coast_grid(device, queue, encoder, gi, sub, keep);
                    self.grids[gi].coast_sub = carried;
                    (n, self.grids[gi].pcur)
                } else {
                    self.step_grid(device, queue, encoder, gi)
                };
                let g = &mut self.grids[gi];
                g.cur = n;
                g.pcur = pc;
                g.needs_clear = false;
                g.time += self.step_dt * g.dt_scale;
            }
            encoder.pop_debug_group();
            timers.end(encoder, crate::gpu_timers::Region::FireSim);
            self.steps += 1;
        }

        // the march: nearest box first
        let mut order: Vec<usize> = (0..self.grids.len()).collect();
        let dist = |g: &Grid| {
            let c = [g.pivot[0] - cam[0], g.origin[1] - cam[1], g.pivot[2] - cam[2]];
            c[0] * c[0] + c[1] * c[1] + c[2] * c[2]
        };
        order.sort_by(|&a, &b| dist(&self.grids[a]).total_cmp(&dist(&self.grids[b])));
        // FIRE-ORIGINAL: the flame look and its gates, once per frame
        let flame = flame_look(env_f32, dudex_fire());
        let mut boxes = [MarchBox { origin_cell: [0.0; 4], dims_fade: [0.0; 4], smoke: [0.0; 4], frame: [0.0; 4], look: [0.0; 4], grey: [0.0; 4] }; MAX_BOXES];
        for (slot, &gi) in order.iter().enumerate() {
            let g = &self.grids[gi];
            // the box frame's coordinates less the camera's world ones: the march turns a
            // camera-relative point about the pivot into the same space
            boxes[slot] = MarchBox {
                origin_cell: [g.origin[0] - cam[0], g.origin[1] - cam[1], g.origin[2] - cam[2], g.cell],
                dims_fade: [g.dims[0] as f32, g.dims[1] as f32, g.dims[2] as f32, g.fade],
                frame: [g.pivot[0] - cam[0], g.pivot[1] - cam[1], g.pivot[2] - cam[2], g.yaw],
                // campfire 0.9 / 1 / 3200 K; delayed ignition 1.4; fuel fireball brighter, its soot
                // glowing, cooler (2630 K)
                // FIRE-ORIGINAL: the fireball's BLAST-LOOK brightness only with WGR_DUDEX_FIRE (WGR_FIRE_BLAST_GLOW)
                look: march_box_look(g.src.params[3], flame.blast_glow),
                // a burning vehicle's smoke is black and grey by turns (owner, 2026-10-13)
                // thrown earth's fine share is pale, dry dust
                // w: SMOKE-LOOK's Angstrom exponent
                grey: if g.src.params[3] > 4.5 {
                    // SMOKE-LESS: the earth's fine dust pale too (it is what stays in the air)
                    if blast_smoke() < 0.99 { [0.52, 0.47, 0.40, box_angstrom(g.src.params[3])] } else { [0.30, 0.245, 0.18, box_angstrom(g.src.params[3])] }
                } else {
                    // SMOKE-120-GREY / SMOKE-GREY-2: a blast's grey share paler, grey-brown (0.16 -> BIG_SMOKE_ALBEDO)
                    let k = g.src.params[3];
                    let gw = if k > 1.5 && k < 2.5 { fire_big_smoke_grey(g.src.pos_radius[3].max(0.2)) } else { 0.0 };
                    if gw > 0.0 {
                        let a = fire_big_smoke_albedo(gw);
                        [a[0], a[1], a[2], box_angstrom(k)]
                    } else {
                        [0.16, 0.16, 0.165, box_angstrom(k)]
                    }
                },
                // the source's colour; Fire Pro's campfire density 7.11 / m for soot, its
                // industrial smoke's 6 for a plume
                smoke: [
                    g.src.color[0],
                    g.src.color[1],
                    g.src.color[2],
                    g.src.color[3].max(0.0) * if g.src.params[3] > 2.5 { 6.0 } else { 7.11 } * self.smoke_scale,
                ],
            };
        }
        // PLUME-LOOK: which slots hold a blast's box (kind 2)
        let blast_slots = order.iter().enumerate().fold(0u32, |m, (slot, &gi)| {
            let k = self.grids[gi].src.params[3];
            if k > 1.5 && k < 2.5 { m | (1 << slot) } else { m }
        });
        // FIRE-ORIGINAL: which slots the VFX smoke levers act on (explosion, thrown earth, plain smoke; every box with
        // WGR_DUDEX_FIRE / WGR_FIRE_VFX_ALL_BOXES)
        let vfx_slots = order.iter().enumerate().fold(0u32, |m, (slot, &gi)| {
            if flame.all_boxes || vfx_smoke_kind(self.grids[gi].src.params[3]) { m | (1 << slot) } else { m }
        });
        let (look4, look5, mut look6) = fire_plume_look();
        look6[2] = blast_slots as f32;
        // MARCH-SKIP (fire_march.wgsl fieldAtMarch): empty view-ray samples skip the box fade
        look6[3] = if march_skip() { 1.0 } else { 0.0 };
        let mp = MarchParams {
            boxes,
            inv_view_proj,
            sizes: [render_size.0 as f32, render_size.1 as f32, order.len() as f32, self.clock],
            sun_dir: [sun_dir[0], sun_dir[1], sun_dir[2], 0.38],
            sun_radiance: [sun_radiance[0], sun_radiance[1], sun_radiance[2], 5.0],
            // w: FIRE-MS, the multiple scattering's strength (fire_march.wgsl)
            ambient: [ambient[0], ambient[1], ambient[2], fire_ms()],
            // SMOKE-LOOK: back-lobe weight, soot emissivity exponent, sky diffusion (each box
            // carries its own smoke colour and density)
            smoke: smoke_look_params(),
            // y: FIRE-SCATTER, the blurred heat's glow in the smoke and dust (fire_march.wgsl)
            fire: [3200.0, fire_scatter(), 1.0, self.gain],
            flashes: {
                // nearest first; camera-relative so the march stays in centimetre precision
                let mut f = [[0.0f32; 4]; 2 * MAX_FLASHES];
                for (i, s) in self.flashes.iter().enumerate() {
                    f[2 * i] = [s[0] - cam[0], s[1] - cam[1], s[2] - cam[2], s[3]];
                    f[2 * i + 1] = [s[4], s[5], s[6], s[7]];
                }
                f
            },
            // w: FIRE-LIGHT, the march reads the light volumes
            // y: FIRE-SMOOTH, the cubic reconstruction in the flames
            flash_info: [self.flashes.len() as f32, if fire_smooth_enabled() { 1.0 } else { 0.0 }, self.flash_gain * self.gain.abs(), if fire_light_enabled() { 1.0 } else { 0.0 }],
            // P0 on by default since the owner's verdict of 2026-11-24 23:51; FIRE-ORIGINAL (2026-11-30): the flame's
            // HOLDHUE / COLOR_CURVE only with WGR_DUDEX_FIRE, EDGE / RELIEF only in the vfx_slots boxes (look8.x)
            look2: flame.look2,
            // x: P0-3 flame body, y: FIRE-JANGA soot edge, z: hot core (FIRE-ORIGINAL: BODY / CORE only with
            // WGR_DUDEX_FIRE, the soot edge only in the vfx_slots boxes); w: DUST-OPACITY (vfx_slots boxes)
            look3: [flame.body, flame.soot_edge, flame.core, fire_dust().2],
            look4,
            look5,
            look6,
            look7: fire_big_smoke_look(),
            // FIRE-ORIGINAL: x the VFX smoke boxes' slots (bit mask), y FIRE-FOLDS on the flame, z the soot-edge glow cut
            look8: [
                vfx_slots as f32,
                if flame.folds_flame { 1.0 } else { 0.0 },
                if flame.soot_glow_edge { 1.0 } else { 0.0 },
                0.0,
            ],
        };
        queue.write_buffer(&self.march_params, 0, bytemuck::bytes_of(&mp));
        let field = |slot: usize| -> wgpu::TextureView {
            order.get(slot).map_or_else(|| self.dummy_rgba_in.1.clone(), |&gi| {
                let g = &self.grids[gi];
                g.fields[g.cur].1.clone()
            })
        };
        let fields: [wgpu::TextureView; MAX_BOXES] = std::array::from_fn(field);
        let light = |slot: usize| -> wgpu::TextureView {
            order.get(slot).and_then(|&gi| self.grids[gi].light.as_ref()).map_or_else(|| self.dummy_rgba_in.1.clone(), |t| t.1.clone())
        };
        let lights: [wgpu::TextureView; MAX_BOXES] = std::array::from_fn(light);
        // fields at 4.., their light volumes after them (fire_march.wgsl)
        let mut entries = vec![
            wgpu::BindGroupEntry { binding: 0, resource: self.march_params.as_entire_binding() },
            wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&self.sampler) },
            wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(depth) },
            wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.lut_view) },
        ];
        for (i, v) in fields.iter().enumerate() {
            entries.push(wgpu::BindGroupEntry { binding: 4 + i as u32, resource: wgpu::BindingResource::TextureView(v) });
        }
        for (i, v) in lights.iter().enumerate() {
            entries.push(wgpu::BindGroupEntry { binding: (4 + MAX_BOXES) as u32 + i as u32, resource: wgpu::BindingResource::TextureView(v) });
        }
        let bg = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_fire_march_bind"),
            layout: &self.march_layout,
            entries: &entries,
        });
        // FIRE-GHOSTS: the given-up boxes' smoke into the puff field's ghost slots
        if let (Some((pipeline, layout)), Some(sink)) = (self.ghost.as_ref(), ghost_sink) {
            use crate::smoke_volume::{GhostRequest, GHOST_PUFFS, GHOST_SLOTS};
            for (slot, &gi) in order.iter().enumerate() {
                let g = &self.grids[gi];
                if !g.evict {
                    continue;
                }
                let ring = self.ghost_ring;
                self.ghost_ring = (self.ghost_ring + 1) % GHOST_SLOTS;
                let req: [u32; 4] = [slot as u32, (ring * GHOST_PUFFS) as u32, GHOST_PUFFS as u32, ghost_scatter() as u32];
                let mut raw = [0u8; 32];
                raw[..16].copy_from_slice(bytemuck::bytes_of(&req));
                raw[16..28].copy_from_slice(bytemuck::bytes_of(&cam));
                let ubuf = wgpu::util::DeviceExt::create_buffer_init(device, &wgpu::util::BufferInitDescriptor {
                    label: Some("wgr_fire_ghost_req"),
                    contents: &raw,
                    usage: wgpu::BufferUsages::UNIFORM,
                });
                let gbg = device.create_bind_group(&wgpu::BindGroupDescriptor {
                    label: Some("wgr_fire_ghost_bind"),
                    layout,
                    entries: &[
                        wgpu::BindGroupEntry { binding: 0, resource: ubuf.as_entire_binding() },
                        wgpu::BindGroupEntry { binding: 1, resource: sink.as_entire_binding() },
                    ],
                });
                let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_fire_ghost"), timestamp_writes: None });
                pass.set_pipeline(pipeline);
                pass.set_bind_group(0, &bg, &[]);
                pass.set_bind_group(1, &gbg, &[]);
                pass.dispatch_workgroups((GHOST_PUFFS as u32).div_ceil(64), 1, 1);
                drop(pass);
                let b = g.world_bounds();
                let (wx, wz) = (g.drift[0], g.drift[1]);
                eprintln!("[wgr] FIRE-GHOSTS: kind {:.2} box handed to the puff field (slot {ring}, fade {:.2}, {:.0} s left)", g.src.params[3], g.fade, g.linger);
                self.ghost_out.push(GhostRequest {
                    slot: ring,
                    drift: [wx, 0.25, wz],
                    strength: g.fade,
                    // (a source unreported only this frame has no linger yet: its kind's whole)
                    life: if g.linger >= 0.0 { g.linger.max(4.0) } else { linger_for(g.src.params[3]).max(4.0) },
                    lo: b.lo,
                    hi: b.hi,
                });
            }
        }
        timers.begin(encoder, crate::gpu_timers::Region::FireMarch);
        if self.gain >= 0.0 && self.froxel.is_some() {
            // FIRE-FROXEL: the boxes (in their march slots) and the puffs through one grid
            let bounds: Vec<froxel::BoxBounds> = order.iter().map(|&gi| self.grids[gi].world_bounds()).collect();
            if let Some(f) = self.froxel.as_mut() {
                f.record(device, queue, encoder, &bg, &self.dummy_rgba_in.1, &self.dummy_rgba_out.1, scene, render_size, cam,
                    inv_view_proj, &bounds, smoke, veil);
            }
            timers.end(encoder, crate::gpu_timers::Region::FireMarch);
            self.last_bind = Some(bg);
            self.frames_drawn += 1;
            self.flashes.clear();
            return veil.is_some();
        }
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_fire_march"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: scene,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.march);
        pass.set_bind_group(0, &bg, &[]);
        pass.draw(0..3, 0..1);
        drop(pass);
        let veiled = if let Some((v, at)) = veil {
            let mut vpass = Self::veil_pass(encoder, v, at, false);
            vpass.set_pipeline(&self.veil);
            vpass.set_bind_group(0, &bg, &[]);
            vpass.draw(0..3, 0..1);
            true
        } else {
            false
        };
        timers.end(encoder, crate::gpu_timers::Region::FireMarch);
        self.last_bind = Some(bg);
        self.frames_drawn += 1;
        // BOOM-005: flashes are sent every frame; drawn once, forgotten
        self.flashes.clear();
        veiled
    }

    /// FIRE-VEIL: the pass writing the veil's two targets; `clear` alone leaves them saying "no
    /// smoke" (radiance 0, transmittance 1, far away).
    fn veil_pass<'e>(
        encoder: &'e mut wgpu::CommandEncoder,
        veil: &wgpu::TextureView,
        at: &wgpu::TextureView,
        clear: bool,
    ) -> wgpu::RenderPass<'e> {
        let op = |c: wgpu::Color| wgpu::Operations {
            load: if clear { wgpu::LoadOp::Clear(c) } else { wgpu::LoadOp::Load },
            store: wgpu::StoreOp::Store,
        };
        encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_fire_veil"),
            color_attachments: &[
                Some(wgpu::RenderPassColorAttachment {
                    view: veil,
                    depth_slice: None,
                    resolve_target: None,
                    ops: op(wgpu::Color { r: 0.0, g: 0.0, b: 0.0, a: 1.0 }),
                }),
                Some(wgpu::RenderPassColorAttachment {
                    view: at,
                    depth_slice: None,
                    resolve_target: None,
                    ops: op(wgpu::Color { r: 1e4, g: 0.0, b: 0.0, a: 0.0 }),
                }),
            ],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        })
    }

    /// The fire's coverage into the upscalers' reactive mask (R8, render size), after the
    /// march this frame; nothing when no fire was drawn.
    pub fn draw_mask(&mut self, encoder: &mut wgpu::CommandEncoder, mask: &wgpu::TextureView) {
        let Some(bg) = self.last_bind.take() else {
            return;
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_fire_mask"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: mask,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.mask);
        pass.set_bind_group(0, &bg, &[]);
        pass.draw(0..3, 0..1);
    }
}

impl Grid {
    /// A sourceless cloud past `FREEZE_AFTER`: no longer solved, only drifted and thinned (the
    /// solver's look of a cloud that has stopped churning; it keeps the cost of a long linger to
    /// the march).
    /// The box's world bounds (its frame turned back about the pivot), for FIRE-FROXEL.
    fn world_bounds(&self) -> froxel::BoxBounds {
        let (sn, cs) = self.yaw.sin_cos();
        let size = [self.dims[0] as f32 * self.cell, self.dims[1] as f32 * self.cell, self.dims[2] as f32 * self.cell];
        let mut lo = [f32::MAX; 3];
        let mut hi = [f32::MIN; 3];
        for k in 0..8 {
            let l = [
                self.origin[0] + if k & 1 != 0 { size[0] } else { 0.0 },
                self.origin[1] + if k & 2 != 0 { size[1] } else { 0.0 },
                self.origin[2] + if k & 4 != 0 { size[2] } else { 0.0 },
            ];
            let (ex, ez) = (l[0] - self.pivot[0], l[2] - self.pivot[2]);
            let w = [self.pivot[0] + ex * cs - ez * sn, l[1], self.pivot[2] + ex * sn + ez * cs];
            for a in 0..3 {
                lo[a] = lo[a].min(w[a]);
                hi[a] = hi[a].max(w[a]);
            }
        }
        froxel::BoxBounds { lo, hi }
    }

    /// A sourceless cloud past `FREEZE_AFTER` (or retired by a turned wind): no longer solved in full.
    /// Its box rides the wind; its smoke coasts in it (SMOKE-COAST) or, with WGR_FIRE_COAST=0, freezes.
    fn frozen(&self) -> bool {
        !self.seen && self.linger_total > 0.0 && (self.retired || self.lingered() > FREEZE_AFTER)
    }

    /// seconds since the source stopped (0 while it is reported)
    fn lingered(&self) -> f32 {
        if self.linger_total > 0.0 { self.linger_total - self.linger.max(0.0) } else { 0.0 }
    }

    /// SMOKE-WIND: how far (rad, 0..pi) the wind's heading is from this box's frame.
    fn turn_from(&self, wind: [f32; 3]) -> f32 {
        let d = wind[2].atan2(wind[0]) - self.yaw;
        let d = (d + std::f32::consts::PI).rem_euclid(std::f32::consts::TAU) - std::f32::consts::PI;
        d.abs()
    }

    /// SMOKE-WIND: a smoke plume (a grenade's cloud, a wreck's column, a crater's smoulder) whose box
    /// no longer lies along the wind: turned too far from it, or upright while a breeze has risen.
    fn wants_new_frame(&self, wind: [f32; 3]) -> bool {
        let kind = self.src.params[3];
        if !(kind > 2.5 && kind < 4.5) || self.time < TURN_MIN_AGE {
            return false;
        }
        let wlen = (wind[0] * wind[0] + wind[2] * wind[2]).sqrt();
        if !self.turned {
            // an upright box made in calm air: a new one once the breeze is clearly up (hysteresis)
            return wlen > 2.0 * PLUME_WIND;
        }
        wlen > PLUME_WIND && self.turn_from(wind) > TURN_ANGLE
    }

    /// The box was turned to the wind when it was made (its yaw is the wind's heading then).
    fn turned_to_wind(mut self) -> Self {
        self.turned = true;
        self
    }

    fn new(device: &wgpu::Device, key: u32, src: FireSource) -> Self {
        let radius = src.pos_radius[3].max(0.2);
        // the box: five bed radii wide (at least 2.4 m), standing two cells into the ground
        // the engine sends the width it probed the solids for
        let width = if src.wind[3] > 0.1 {
            src.wind[3]
        } else if src.params[3] > 1.5 {
            radius * 4.0
        } else {
            (radius * 5.0).max(2.4)
        };
        let (wx, wz) = (src.wind[0], src.wind[2]);
        let wlen = (wx * wx + wz * wz).sqrt();
        let pivot = [src.pos_radius[0], src.pos_radius[1], src.pos_radius[2]];
        // FIRE-002: a wreck's flames in a breeze get a wind-turned box as well, its fire at the
        // upwind end: the upright box's downwind side was the "invisible wall" the leaning
        // flames ran into (owner, 2026-10-13)
        let wreck = src.params[3] > 0.5 && src.params[3] < 1.5;
        // BOOM-001: a ground burst's thrown earth (kind 5) stands in the upright box, centred, 1.8
        // widths tall: it climbs before it drifts. It used to fall into the wreck-column branches
        // below (kind > 3.5) and got a wind-turned plume box that held it in a low dome.
        if src.params[3] > 4.5 {
            let m = blast_res();
            let size = (NX * m, NY * m, NZ * m);
            let cell = width / size.0 as f32;
            let origin = [pivot[0] - width * 0.5, pivot[1] - 2.0 * cell, pivot[2] - width * 0.5];
            return Grid::build(device, key, src, size, origin, cell, width, 0.0, pivot);
        }
        if wreck && wlen > 2.0 {
            let size = (WRECK_X, WRECK_Y, WRECK_Z);
            let cell = width / size.2 as f32;
            let length = size.0 as f32 * cell;
            let origin = [pivot[0] - 0.22 * length, pivot[1] - 2.0 * cell, pivot[2] - width * 0.5];
            return Grid::build(device, key, src, size, origin, cell, width, wz.atan2(wx), pivot).turned_to_wind();
        }
        if src.params[3] > 3.5 && wlen <= PLUME_WIND {
            // a column in calm air climbs: three widths tall
            let size = (STACK_UP_X, STACK_UP_Y, STACK_UP_X);
            let cell = width / size.0 as f32;
            let origin = [pivot[0] - width * 0.5, pivot[1] - 2.0 * cell, pivot[2] - width * 0.5];
            return Grid::build(device, key, src, size, origin, cell, width, 0.0, pivot);
        }
        if src.params[3] > 2.5 && wlen > PLUME_WIND {
            // a drifting plume: turned to the wind, `width` across, PX cells long, the source a
            // tenth of the way in from the upwind end (a wreck's column: the longer, taller box)
            // FIRE-SMOULDER: a crater's thin smoke at half the resolution (an eighth of the cells)
            let size = if src.params[3] > 3.5 {
                (STACK_X, STACK_Y, STACK_Z)
            } else if is_smoulder(src.params[3]) {
                (PX / 2, PY / 2, PZ / 2)
            } else {
                (PX, PY, PZ)
            };
            let cell = width / size.2 as f32;
            let length = size.0 as f32 * cell;
            let origin = [pivot[0] - 0.1 * length, pivot[1] - 2.0 * cell, pivot[2] - width * 0.5];
            return Grid::build(device, key, src, size, origin, cell, width, wz.atan2(wx), pivot).turned_to_wind();
        }
        let explosion = src.params[3] > 1.5 && src.params[3] < 2.5;
        let size = if is_smoulder(src.params[3]) {
            (NX / 2, NY / 2, NZ / 2)
        } else if explosion {
            let m = blast_res();
            (NX * m, NY * m, NZ * m)
        } else {
            (NX, NY, NZ)
        };
        let cell = width / size.0 as f32;
        // downwind: a plume leans with the wind, so the box gives it room on that side (the
        // engine probes the solids for the centred box; the shift is under a third of a column
        // set and the solids are sampled by world position, clamped to the edge columns)
        let lean = if src.params[3] > 2.5 { 0.3 } else { 0.32 };
        let shift = if wlen > 0.1 { (wlen * 0.9).min(width * lean) / wlen } else { 0.0 };
        let origin = [
            src.pos_radius[0] - width * 0.5 + wx * shift,
            src.pos_radius[1] - 2.0 * cell,
            src.pos_radius[2] - width * 0.5 + wz * shift,
        ];
        Grid::build(device, key, src, size, origin, cell, width, 0.0, pivot)
    }

    #[allow(clippy::too_many_arguments)]
    fn build(
        device: &wgpu::Device,
        key: u32,
        src: FireSource,
        size: (u32, u32, u32),
        origin: [f32; 3],
        cell: f32,
        width: f32,
        yaw: f32,
        pivot: [f32; 3],
    ) -> Self {
        let rgba = wgpu::TextureFormat::Rgba16Float;
        let r = wgpu::TextureFormat::R32Float;
        Grid {
            key,
            fields: [make_tex(device, "wgr_fire_fields_a", rgba, size), make_tex(device, "wgr_fire_fields_b", rgba, size)],
            vel: [make_tex(device, "wgr_fire_vel_a", rgba, size), make_tex(device, "wgr_fire_vel_b", rgba, size)],
            tmp: make_tex(device, "wgr_fire_tmp", rgba, size),
            curl: make_tex(device, "wgr_fire_curl", rgba, size),
            expansion: make_tex(device, "wgr_fire_expansion", r, size),
            div: make_tex(device, "wgr_fire_div", r, size),
            pres: [make_tex(device, "wgr_fire_p_a", r, size), make_tex(device, "wgr_fire_p_b", r, size)],
            light: (fire_light_enabled() || cfg!(test)).then(|| make_tex(device, "wgr_fire_light", rgba, (size.0 / 2, size.1 / 2, size.2 / 2))),
            mg_res: (mg_cycles() > 0 || cfg!(test)).then(|| make_tex(device, "wgr_fire_mg_res", r, size)),
            mg: if mg_cycles() > 0 || cfg!(test) { mg_levels(device, size) } else { Vec::new() },
            binds: Default::default(),
            cur: 0,
            pcur: 0,
            params: device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_fire_sim_params"),
                size: std::mem::size_of::<SimParams>() as u64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }),
            origin,
            cell,
            dims: [size.0, size.1, size.2],
            yaw,
            pivot,
            drift: [src.wind[0] * 0.8, src.wind[2] * 0.8],
            turned: false,
            retired: false,
            coast_sub: [0.0; 3],
            width,
            src,
            fade: 0.0,
            linger: -1.0,
            linger_total: 0.0,
            seen: true,
            dt_scale: 1.0,
            skip: false,
            evict: false,
            needs_clear: true,
            time: 0.0,
        }
    }
}

/// Fire Pro's blackbody table (blackbody.ts): peak-normalised linear RGB and log2 radiance
/// relative to 1800 K, 500..10000 K, from Planck's law against the CIE 1931 observer fit of
/// Wyman, Sloan & Shirley (JCGT 2013).
pub fn blackbody_table() -> Vec<f32> {
    const LOBES: [&[[f64; 4]]; 3] = [
        &[[0.362, 442.0, 0.0624, 0.0374], [1.056, 599.8, 0.0264, 0.0323], [-0.065, 501.1, 0.049, 0.0382]],
        &[[0.821, 568.8, 0.0213, 0.0247], [0.286, 530.9, 0.0613, 0.0322]],
        &[[1.217, 437.0, 0.0845, 0.0278], [0.681, 459.0, 0.0385, 0.0725]],
    ];
    let observer: Vec<(f64, [f64; 3])> = (0..95)
        .map(|i| {
            let w = 360.0 + i as f64 * 5.0;
            let mut xyz = [0.0; 3];
            for (c, lobes) in LOBES.iter().enumerate() {
                for &[h, centre, left, right] in lobes.iter() {
                    let d = (w - centre) * if w < centre { left } else { right };
                    xyz[c] += h * (-0.5 * d * d).exp();
                }
            }
            (w, xyz)
        })
        .collect();
    let planck = |nm: f64, k: f64| {
        let (h, c, kb) = (6.62607015e-34, 299792458.0, 1.380649e-23);
        let w = nm * 1e-9;
        2.0 * h * c * c / (w.powi(5) * ((h * c) / (w * kb * k)).exp_m1())
    };
    let rgb = |k: f64| {
        let mut xyz = [0.0; 3];
        for (w, o) in &observer {
            let r = planck(*w, k) * 5e-9;
            for c in 0..3 {
                xyz[c] += o[c] * r;
            }
        }
        let [x, y, z] = xyz;
        [
            (3.2406 * x - 1.5372 * y - 0.4986 * z).max(0.0),
            (-0.9689 * x + 1.8758 * y + 0.0415 * z).max(0.0),
            (0.0557 * x - 0.204 * y + 1.057 * z).max(0.0),
        ]
    };
    let peak_of = |v: [f64; 3]| v[0].max(v[1]).max(v[2]);
    let reference = peak_of(rgb(1800.0));
    let mut out = Vec::with_capacity(LUT_SIZE * 4);
    for i in 0..LUT_SIZE {
        let k = 500.0 + (10000.0 - 500.0) * i as f64 / (LUT_SIZE - 1) as f64;
        let v = rgb(k);
        let peak = peak_of(v);
        if peak <= 0.0 {
            out.extend_from_slice(&[0.0, 0.0, 0.0, -32.0]);
        } else {
            out.extend_from_slice(&[
                (v[0] / peak) as f32,
                (v[1] / peak) as f32,
                (v[2] / peak) as f32,
                ((peak / reference).log2().max(-32.0)) as f32,
            ]);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn lingering_smoke_thins_out_gradually_instead_of_switching_off() {
        let total = linger_for(5.0);
        assert!(total >= 40.0, "thrown earth's dust hangs for a long time, got {total} s");
        assert!(linger_for(2.0) > 0.0, "an explosion's soot lingers too");
        assert_eq!(linger_for(0.0), 0.0, "a bed just goes out");
        // full for the first half, then a smooth fall to nothing
        assert_eq!(fade_target(total, total), 1.0);
        assert_eq!(fade_target(0.5 * total, total), 1.0);
        let mut last = 1.0;
        for i in 1..=50 {
            let f = fade_target(0.5 * total * (1.0 - i as f32 / 50.0), total);
            assert!(f <= last && last - f < 0.05, "no step: {last} -> {f}");
            last = f;
        }
        assert_eq!(last, 0.0);
    }

    /// SMOKE-COAST (owner, 2026-11-29: several explosions seen from afar "become static as a freeze frame, and the
    /// explosion smoke set just flies away without dissolving"): a sourceless cloud past FREEZE_AFTER is coasted, never
    /// skipped, for every second it lingers -- only WGR_FIRE_COAST=0 or a hand-over to the puff field skips it.
    #[test]
    fn a_lingering_cloud_is_never_frozen() {
        assert_eq!(sim_mode(false, false, true), SimMode::Full);
        assert_eq!(sim_mode(true, false, true), SimMode::Coast);
        assert_eq!(sim_mode(true, false, false), SimMode::Skip, "WGR_FIRE_COAST=0: the old freeze");
        assert_eq!(sim_mode(true, true, true), SimMode::Skip, "a box handed to the puff field");
        assert_eq!(sim_mode(false, true, true), SimMode::Skip);
        // the box carries the wind's share and the rise, turned into its frame
        let d = drift_in_box([2.0, 0.0], std::f32::consts::FRAC_PI_2);
        assert!(d[0].abs() < 1e-5 && (d[2] + 2.0).abs() < 1e-5 && (d[1] - FROZEN_RISE).abs() < 1e-6, "{d:?}");
        assert_eq!(drift_in_box([1.5, -0.5], 0.0), [1.5, FROZEN_RISE, -0.5]);
    }

    /// SMOKE-COAST on a real device: an explosion's cloud past FREEZE_AFTER, stepped by `coast_grid` alone, keeps moving
    /// with its own velocity and keeps thinning at the solver's dissipation -- the freeze held it still at full density.
    #[test]
    fn a_coasting_cloud_moves_and_dissolves_on_the_gpu() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("fire coast: no adapter");
            return;
        };
        fn to_f16(v: f32) -> u16 {
            let bits = v.to_bits();
            let sign = ((bits >> 16) & 0x8000) as u16;
            let e = ((bits >> 23) & 0xff) as i32 - 127 + 15;
            if v == 0.0 || e <= 0 {
                return sign;
            }
            sign | ((e as u16) << 10) | ((bits & 0x7f_ffff) >> 13) as u16
        }
        fn from_f16(h: u16) -> f32 {
            let sign = ((h >> 15) as u32) << 31;
            let exp = ((h >> 10) & 0x1f) as u32;
            if exp == 0 {
                return f32::from_bits(sign);
            }
            f32::from_bits(sign | ((exp + 127 - 15) << 23) | (((h & 0x3ff) as u32) << 13))
        }
        let mut sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 1);
        let mut src: FireSource = bytemuck::Zeroable::zeroed();
        src.floor = [[-1.0e9; 4]; 25];
        src.ceiling = [[1.0e9; 4]; 25];
        // an explosion (kind 2) no longer reported: intensity 0, 11.5 s into its linger
        src.params = [0.0, 0.5, f32::from_bits(7), 2.0];
        src.pos_radius = [1.0, 0.0, 1.8, 1.0];
        src.color = [0.05, 0.05, 0.05, 1.0];
        let (nx, ny, nz) = (NX as usize, NY as usize, NZ as usize);
        let cell = 0.05f32;
        let mut g = Grid::build(&device, 7, src, (NX, NY, NZ), [0.0; 3], cell, NX as f32 * cell, 0.0, [1.0, 0.0, 1.0]);
        g.seen = false;
        g.linger_total = linger_for(2.0);
        g.linger = g.linger_total - FREEZE_AFTER - 5.5;
        g.needs_clear = false;
        g.time = 12.0;
        g.drift = [0.0, 0.0];
        assert!(g.frozen(), "past FREEZE_AFTER");
        let extent = wgpu::Extent3d { width: NX, height: NY, depth_or_array_layers: NZ };
        let layout = wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(NX * 8), rows_per_image: Some(NY) };
        // a ball of smoke in the middle, the gas moving +x at 1 m/s (the box's rise comes out of it as it coasts)
        let mut fields = vec![0u16; nx * ny * nz * 4];
        let mut vel = vec![0u16; nx * ny * nz * 4];
        for z in 0..nz {
            for y in 0..ny {
                for x in 0..nx {
                    let i = (z * ny + y) * nx + x;
                    let d2 = ((x as f32 - 10.0).powi(2) + (y as f32 - 36.0).powi(2) + (z as f32 - 19.5).powi(2)) / 25.0;
                    fields[i * 4] = to_f16(0.8 * (-0.5 * d2).exp());
                    vel[i * 4] = to_f16(1.0);
                }
            }
        }
        for t in [&g.fields[0], &g.fields[1]] {
            queue.write_texture(t.0.as_image_copy(), bytemuck::cast_slice(&fields), layout, extent);
        }
        for t in [&g.vel[0], &g.vel[1]] {
            queue.write_texture(t.0.as_image_copy(), bytemuck::cast_slice(&vel), layout, extent);
        }
        sys.grids.push(g);
        sys.step_dt = STEP;
        let read = |sys: &FireSystem| -> Vec<f32> {
            let g = &sys.grids[0];
            let row = (NX * 8).div_ceil(256) * 256;
            let readback = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("fire_coast_test_readback"),
                size: (row * NY * NZ) as u64,
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            });
            let mut encoder = device.create_command_encoder(&Default::default());
            encoder.copy_texture_to_buffer(
                g.fields[g.cur].0.as_image_copy(),
                wgpu::TexelCopyBufferInfo {
                    buffer: &readback,
                    layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(NY) },
                },
                extent,
            );
            queue.submit([encoder.finish()]);
            readback.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            let bytes = readback.slice(..).get_mapped_range().expect("mapped readback").to_vec();
            let mut smoke = vec![0.0f32; nx * ny * nz];
            for z in 0..nz {
                for y in 0..ny {
                    let off = (z * ny + y) * row as usize;
                    let src_row: &[u16] = bytemuck::cast_slice(&bytes[off..off + nx * 8]);
                    for x in 0..nx {
                        smoke[(z * ny + y) * nx + x] = from_f16(src_row[x * 4]);
                    }
                }
            }
            smoke
        };
        let moments = |s: &[f32]| -> (f64, f64) {
            let (mut m, mut mx) = (0.0f64, 0.0f64);
            for (i, &v) in s.iter().enumerate() {
                let v = v.max(0.0) as f64;
                m += v;
                mx += v * (i % nx) as f64;
            }
            (m, mx / m.max(1e-9))
        };
        let (m0, x0) = moments(&read(&sys));
        // a second of coasting, as `record` takes it: every other step, twice as long
        let steps = 30;
        for _ in 0..steps {
            let g = &sys.grids[0];
            let carried = drift_in_box(g.drift, g.yaw);
            let sub = [carried[0] - g.coast_sub[0], carried[1] - g.coast_sub[1], carried[2] - g.coast_sub[2]];
            let keep = (-COAST_DAMPING * 2.0 * STEP).exp();
            sys.grids[0].dt_scale = 2.0;
            let mut encoder = device.create_command_encoder(&Default::default());
            let n = sys.coast_grid(&device, &queue, &mut encoder, 0, sub, keep);
            queue.submit([encoder.finish()]);
            let g = &mut sys.grids[0];
            g.cur = n;
            g.coast_sub = carried;
            g.time += 2.0 * STEP;
        }
        let (m1, x1) = moments(&read(&sys));
        let moved = (x1 - x0) * cell as f64;
        eprintln!("fire coast: smoke {m0:.1} -> {m1:.1} ({:.3}), centre moved {moved:.3} m in {:.2} s", m1 / m0, steps as f32 * 2.0 * STEP);
        assert!(moved > 0.6 && moved < 1.1, "the cloud rides its own velocity (~0.84 m at 1 m/s, calming): {moved}");
        assert!(m1 < 0.97 * m0, "and keeps dissipating: {m0} -> {m1}");
        assert!(m1 > 0.2 * m0, "at the solver's rate, not all at once: {m0} -> {m1}");
    }

    /// FIRE-ORIGINAL (MrDudeX, 2026-11-30: burning fire as before VFX): a fire that is no explosion -- a camp fire (0), a
    /// burning wreck (1) and its column (4), a crater's smoulder (3.25) -- gets 802ae8743's march values, with or without
    /// WGR_DUDEX_VFX; WGR_DUDEX_FIRE brings back the VFX flame look of 5a97d3b45; single switches still win.
    #[test]
    fn a_burning_fire_draws_as_before_vfx() {
        use std::collections::HashMap;
        let look = |vals: &[(&str, f32)], fire: bool| {
            let m: HashMap<String, f32> = vals.iter().map(|(k, v)| (k.to_string(), *v)).collect();
            flame_look(move |n: &str, d: f32, lo: f32, hi: f32| m.get(n).copied().unwrap_or(d).clamp(lo, hi), fire)
        };
        let plain = look(&[], false);
        // the flame levers off: every one of them is a `> 0` branch in fire_march.wgsl (802ae8743 bit for bit)
        assert_eq!(plain.look2[0], 0.0, "HOLDHUE");
        assert_eq!(plain.look2[3], 0.0, "COLOR_CURVE");
        assert_eq!(plain.body, 0.0, "BODY");
        assert_eq!(plain.core, 0.0, "CORE");
        assert!(!plain.folds_flame && !plain.soot_glow_edge && !plain.blast_glow && !plain.all_boxes);
        // the explosion's smoke keeps E4's EDGE / RELIEF / SOOT_EDGE (frozen), gated to its boxes by look8.x
        assert_eq!((plain.look2[1], plain.look2[2], plain.soot_edge), (0.35, 0.7, 2.0));
        // WGR_DUDEX_VFX is no input here: the same look with it set
        assert_eq!(look(&[("WGR_DUDEX_VFX", 1.0)], false), plain);
        // the burning kinds are no VFX smoke box; the explosion, its earth and plain smoke still are
        for k in [0.0, 1.0, 3.25, 4.0] {
            assert!(!vfx_smoke_kind(k), "kind {k}");
        }
        for k in [2.0, 3.0, 5.0] {
            assert!(vfx_smoke_kind(k), "kind {k}");
        }
        // their per-box flame look is 802ae8743's table, the fireball's too without WGR_DUDEX_FIRE
        assert_eq!(march_box_look(0.0, plain.blast_glow), [0.9, 1.0, 1.0, 3200.0]);
        assert_eq!(march_box_look(1.0, plain.blast_glow), [1.4, 1.0, 1.0, 3200.0]);
        assert_eq!(march_box_look(3.25, plain.blast_glow), [0.9, 1.0, 1.0, 3200.0]);
        assert_eq!(march_box_look(4.0, plain.blast_glow), [0.9, 1.0, 1.0, 3200.0]);
        assert_eq!(march_box_look(2.0, plain.blast_glow), [3.0, 3.0, 1.0, 2630.0]);
        assert_eq!(march_box_look(5.0, plain.blast_glow), [0.0, 0.0, 0.0, 1000.0]);
        // the way back: WGR_DUDEX_FIRE = the values of 5a97d3b45, on every box
        let vfx = look(&[], true);
        assert_eq!(vfx.look2, [0.22, 0.35, 0.7, 1.0]);
        assert_eq!((vfx.body, vfx.soot_edge, vfx.core), (4.0, 2.0, 2.0));
        assert!(vfx.all_boxes && vfx.folds_flame && vfx.soot_glow_edge && vfx.blast_glow);
        // single switches override either way
        assert_eq!(look(&[("WGR_FIRE_HOLDHUE", 0.3)], false).look2[0], 0.3);
        assert_eq!(look(&[("WGR_FIRE_CORE", 0.0)], true).core, 0.0);
        assert!(!look(&[("WGR_FIRE_VFX_ALL_BOXES", 0.0)], true).all_boxes);
        // the march gates every VFX smoke lever by the box (vfxBox), and the glow cut / flame folds by look8
        let src = include_str!("fire_march.wgsl");
        for gate in [
            "vfx && M.look2.y > 0.0",
            "vfx && M.look2.z > 0.0",
            "vfx && M.look3.w > 0.0",
            "vfx && M.look3.y > 0.0",
            "vfx && M.fire.y > 0.0",
            "M.look3.y > 0.0 && M.look8.z > 0.5",
            "if (M.look8.y > 0.5) { f.z *= fo.y; }",
            "let em = emissionBox(i, f, smoke, look);",
        ] {
            assert!(src.contains(gate), "fire_march.wgsl lost the gate `{gate}`");
        }
    }

    #[test]
    fn march_shader_takes_every_box() {
        let src = include_str!("fire_march.wgsl");
        assert!(src.contains(&format!("array<Box, {MAX_BOXES}>")));
        assert!(src.contains(&format!("var field{}: texture_3d<f32>", MAX_BOXES - 1)));
        assert!(src.contains(&format!("@binding({}) var light{}:", 3 + 2 * MAX_BOXES, MAX_BOXES - 1)));
    }

    #[test]
    fn blackbody_is_warm_and_brightens_with_temperature() {
        let t = blackbody_table();
        let at = |k: f32| {
            let i = (((k - 500.0) / 9500.0) * (LUT_SIZE - 1) as f32).round() as usize;
            [t[i * 4], t[i * 4 + 1], t[i * 4 + 2], t[i * 4 + 3]]
        };
        let ember = at(1200.0);
        let flame = at(3200.0);
        // red-dominant at low temperature, and 1800 K is the reference brightness
        assert!(ember[0] >= ember[1] && ember[1] >= ember[2], "{ember:?}");
        assert!(at(1800.0)[3].abs() < 0.05);
        assert!(flame[3] > at(1800.0)[3] + 2.0, "{flame:?}");
    }

    #[test]
    fn shaders_validate() {
        // FIRE-FROXEL: its passes are compiled with the march's source in front of them
        let froxel = [include_str!("fire_march.wgsl"), include_str!("fire_froxel.wgsl")].concat();
        let ghost = [include_str!("fire_march.wgsl"), include_str!("fire_ghost.wgsl")].concat();
        for (name, src) in [("fire_sim", include_str!("fire_sim.wgsl")), ("fire_march", include_str!("fire_march.wgsl")), ("fire_froxel", froxel.as_str()), ("fire_ghost", ghost.as_str())] {
            let module = naga::front::wgsl::parse_str(src).unwrap_or_else(|e| panic!("{name}: {}", e.emit_to_string(src)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{name}: {e:?}"));
        }
    }

    /// FIRE-JANGA-2: the uniform blocks the CPU writes are exactly the shaders' (SimParams grew a vec4 `janga`;
    /// DUST-ROPES: and a vec4 `dust`; DUST-ROPES-2: and a vec4 `dust2`).
    #[test]
    fn uniform_layouts_match_the_shaders() {
        for (src, name, size) in [
            (include_str!("fire_sim.wgsl"), "SimParams", std::mem::size_of::<SimParams>()),
            (include_str!("fire_march.wgsl"), "MarchParams", std::mem::size_of::<MarchParams>()),
        ] {
            let module = naga::front::wgsl::parse_str(src).expect("parses");
            let mut layouter = naga::proc::Layouter::default();
            layouter.update(module.to_ctx()).expect("lays out");
            let (handle, _) = module.types.iter().find(|(_, t)| t.name.as_deref() == Some(name)).expect("struct present");
            assert_eq!(layouter[handle].size as usize, size, "{name}");
        }
    }

    /// FIRE-MG: every box shape coarsens exactly (no fractional cells) through at least two levels.
    #[test]
    fn multigrid_levels_halve_every_box_exactly() {
        for size in [(NX, NY, NZ), (PX, PY, PZ), (STACK_X, STACK_Y, STACK_Z), (STACK_UP_X, STACK_UP_Y, NZ), (WRECK_X, WRECK_Y, WRECK_Z), (NX * 2, NY * 2, NZ * 2), (NX * 3, NY * 3, NZ * 3)] {
            let levels = mg_dims(size);
            assert!(levels.len() >= 2, "{size:?} -> {levels:?}");
            let mut prev = size;
            for d in levels {
                assert_eq!((d.0 * 2, d.1 * 2, d.2 * 2), prev, "{size:?}");
                assert!(d.0.min(d.1).min(d.2) >= 3, "{size:?}");
                prev = d;
            }
        }
        assert_eq!(mg_dims((40, 72, 40)), vec![(20, 36, 20), (10, 18, 10), (5, 9, 5)]);
    }

    /// FIRE-MG on a real device: the production solve (`solve_pressure`) on a box with no solids and a
    /// smooth source in the middle, from a cold start. The residual left by 1 and 2 V-cycles must be
    /// finite and well below the 24 Jacobi sweeps'; prints all three.
    // FIRE-VEIL: the veil pipeline (two targets, half resolution, single sample) and its textures are
    // valid on a real device -- naga cannot see a format that is not renderable -- and a frame with
    // nothing to march leaves the veil saying "no smoke" (radiance 0, transmittance 1, far away).
    #[test]
    fn veil_pipeline_and_textures_are_valid_and_clear_to_no_smoke() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("fire veil: no adapter");
            return;
        };
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let _sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 4);
        let mut ssr = crate::gfx3d::reflect_ssr::ReflectSsr::new(&device, &mut crate::shaders::build_composer());
        let generation = ssr.generation;
        ssr.ensure_veil(&device, (65, 47));
        assert_eq!(ssr.generation, generation + 1, "a new veil must rebind group 1");
        ssr.ensure_veil(&device, (66, 48));
        assert_eq!(ssr.generation, generation + 1, "same half size: no new textures");
        let (veil, at) = ssr.veil_targets().expect("veil made");
        let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor { label: None });
        drop(FireSystem::veil_pass(&mut encoder, veil, at, true));
        queue.submit([encoder.finish()]);
        assert!(pollster::block_on(scope.pop()).is_none(), "veil resources invalid");
        let v = ssr.veil.as_ref().unwrap();
        assert_eq!((v.0.width(), v.0.height()), (33, 24));
        assert_eq!(v.0.format(), VEIL_FORMAT);
        assert_eq!(v.2.format(), VEIL_AT_FORMAT);
    }

    #[test]
    fn multigrid_pressure_beats_jacobi_on_the_gpu() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("fire multigrid: no adapter");
            return;
        };
        let sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 1);
        let mut src: FireSource = bytemuck::Zeroable::zeroed();
        src.floor = [[-1.0e9; 4]; 25];
        src.ceiling = [[1.0e9; 4]; 25];
        let (nx, ny, nz) = (NX as usize, NY as usize, NZ as usize);
        let cell = 0.05f32;
        let g = Grid::build(&device, 1, src, (NX, NY, NZ), [0.0; 3], cell, NX as f32 * cell, 0.0, [1.0, 0.0, 1.0]);
        let mut params: SimParams = bytemuck::Zeroable::zeroed();
        params.origin_cell = [0.0, 0.0, 0.0, cell];
        params.dims = [NX, NY, NZ, 1];
        params.step = [STEP, 0.0, 0.0, NX as f32 * cell / 10.0];
        params.emitter = [1.0, 0.0, 1.0, 0.3];
        params.floor = src.floor;
        params.ceiling = src.ceiling;
        queue.write_buffer(&g.params, 0, bytemuck::bytes_of(&params));
        // h^2-scaled right-hand side: a smooth source (sigma 4 cells) low in the box, as the expansion of a flame
        let mut rhs = vec![0.0f32; nx * ny * nz];
        for z in 0..nz {
            for y in 0..ny {
                for x in 0..nx {
                    let d2 = ((x as f32 - 19.5).powi(2) + (y as f32 - 12.0).powi(2) + (z as f32 - 19.5).powi(2)) / 16.0;
                    rhs[(z * ny + y) * nx + x] = cell * cell * 10.0 * (-0.5 * d2).exp();
                }
            }
        }
        let extent = wgpu::Extent3d { width: NX, height: NY, depth_or_array_layers: NZ };
        let layout = wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(NX * 4), rows_per_image: Some(NY) };
        let write = |t: &Tex, data: &[f32]| {
            queue.write_texture(t.0.as_image_copy(), bytemuck::cast_slice(data), layout, extent);
        };
        let row = (NX * 4).div_ceil(256) * 256;
        let readback = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("fire_mg_test_readback"),
            size: (row * NY * NZ) as u64,
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let residual = |p: &[f32]| -> f64 {
            let at = |x: i32, y: i32, z: i32, here: f32| -> f32 {
                if y < 0 { return here; }
                if x < 0 || z < 0 || x >= nx as i32 || y >= ny as i32 || z >= nz as i32 { return 0.0; }
                p[(z as usize * ny + y as usize) * nx + x as usize]
            };
            let (mut r2, mut b2) = (0.0f64, 0.0f64);
            for z in 0..nz as i32 {
                for y in 0..ny as i32 {
                    for x in 0..nx as i32 {
                        let i = (z as usize * ny + y as usize) * nx + x as usize;
                        let here = p[i];
                        let sum = at(x + 1, y, z, here) + at(x - 1, y, z, here) + at(x, y + 1, z, here)
                            + at(x, y - 1, z, here) + at(x, y, z + 1, here) + at(x, y, z - 1, here);
                        let r = rhs[i] - (sum - 6.0 * here);
                        r2 += (r as f64).powi(2);
                        b2 += (rhs[i] as f64).powi(2);
                    }
                }
            }
            (r2 / b2).sqrt()
        };
        let mut results = Vec::new();
        for cycles in [0u32, 1, 2] {
            write(&g.div, &rhs);
            write(&g.pres[0], &vec![0.0; nx * ny * nz]);
            let groups = (NX.div_ceil(4), NY.div_ceil(4), NZ.div_ceil(4));
            let level_groups = std::cell::Cell::new(groups);
            let mut encoder = device.create_command_encoder(&Default::default());
            let pc = {
                let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: None, timestamp_writes: None });
                let mut run = |pipeline: &wgpu::ComputePipeline, b: Binds| {
                    let bg = sys.bind(&device, &g, b);
                    pass.set_pipeline(pipeline);
                    pass.set_bind_group(0, &bg, &[]);
                    let gr = level_groups.get();
                    pass.dispatch_workgroups(gr.0, gr.1, gr.2);
                };
                sys.solve_pressure(&g, 0, groups, cycles, false, &level_groups, &mut run)
            };
            encoder.copy_texture_to_buffer(
                g.pres[pc].0.as_image_copy(),
                wgpu::TexelCopyBufferInfo {
                    buffer: &readback,
                    layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(NY) },
                },
                extent,
            );
            queue.submit([encoder.finish()]);
            readback.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            let bytes = readback.slice(..).get_mapped_range().expect("mapped readback").to_vec();
            readback.unmap();
            let mut p = vec![0.0f32; nx * ny * nz];
            for z in 0..nz {
                for y in 0..ny {
                    let off = (z * ny + y) * row as usize;
                    let src_row: &[f32] = bytemuck::cast_slice(&bytes[off..off + nx * 4]);
                    p[(z * ny + y) * nx..(z * ny + y + 1) * nx].copy_from_slice(src_row);
                }
            }
            results.push(residual(&p));
        }
        eprintln!("fire pressure relative residual: jacobi24 {:.4}, mg1 {:.4}, mg2 {:.4}", results[0], results[1], results[2]);
        assert!(results.iter().all(|r| r.is_finite()), "{results:?}");
        // CPU mirror (bc 3): 0.4665 / 0.0925; 24 Jacobi sweeps 0.7375
        assert!(results[1] < results[0] * 0.75, "one V-cycle should beat 24 Jacobi sweeps: {results:?}");
        assert!(results[2] < results[0] * 0.2, "two V-cycles should leave a fraction of the Jacobi residual: {results:?}");
    }

    /// FIRE-MG CPU mirror of fire_sim.wgsl's cs_mg_* kernels (no solids, ground mirror, open sides
    /// and top), to tell an algorithm fault from a GPU one: prints the residual after each V-cycle.
    #[test]
    fn multigrid_pressure_cpu_mirror() {
        #[derive(Clone)]
        struct L { n: [usize; 3], v: Vec<f32> }
        let idx = |n: [usize; 3], x: usize, y: usize, z: usize| (z * n[1] + y) * n[0] + x;
        let bc = std::cell::Cell::new(0u32); // 0: as the shader, 1: ground open too, 2: face Dirichlet (ghost -here)
        let get = |g: &L, x: i32, y: i32, z: i32, here: f32| -> f32 {
            if y < 0 && bc.get() != 1 { return here; }
            if x < 0 || z < 0 || y < 0 || x >= g.n[0] as i32 || y >= g.n[1] as i32 || z >= g.n[2] as i32 {
                // 3: the shader's fine-grid zero (one fine cell out) kept on every level
                let t = 0.5 + 0.5 * g.n[0] as f32 / 40.0;
                return match bc.get() { 2 => -here, 3 => here * (1.0 - 1.0 / t), _ => 0.0 };
            }
            g.v[idx(g.n, x as usize, y as usize, z as usize)]
        };
        let sum6 = |g: &L, x: i32, y: i32, z: i32, here: f32| {
            get(g, x + 1, y, z, here) + get(g, x - 1, y, z, here) + get(g, x, y + 1, z, here)
                + get(g, x, y - 1, z, here) + get(g, x, y, z + 1, here) + get(g, x, y, z - 1, here)
        };
        let smooth = |p: &L, rhs: &L| -> L {
            let mut o = p.clone();
            for z in 0..p.n[2] { for y in 0..p.n[1] { for x in 0..p.n[0] {
                let i = idx(p.n, x, y, z);
                let here = p.v[i];
                let jac = (sum6(p, x as i32, y as i32, z as i32, here) - rhs.v[i]) / 6.0;
                o.v[i] = here + 0.857142857 * (jac - here);
            }}}
            o
        };
        let residual = |p: &L, rhs: &L| -> L {
            let mut o = p.clone();
            for z in 0..p.n[2] { for y in 0..p.n[1] { for x in 0..p.n[0] {
                let i = idx(p.n, x, y, z);
                let here = p.v[i];
                o.v[i] = rhs.v[i] - (sum6(p, x as i32, y as i32, z as i32, here) - 6.0 * here);
            }}}
            o
        };
        let restrict = |f: &L, scale: f32| -> L {
            let n = [f.n[0] / 2, f.n[1] / 2, f.n[2] / 2];
            let mut o = L { n, v: vec![0.0; n[0] * n[1] * n[2]] };
            for z in 0..n[2] { for y in 0..n[1] { for x in 0..n[0] {
                let mut s = 0.0;
                for k in 0..8 { s += f.v[idx(f.n, 2 * x + (k & 1), 2 * y + ((k >> 1) & 1), 2 * z + ((k >> 2) & 1))]; }
                o.v[idx(n, x, y, z)] = s * scale;
            }}}
            o
        };
        let prolong_add = |f: &L, c: &L| -> L {
            let mut o = f.clone();
            for z in 0..f.n[2] { for y in 0..f.n[1] { for x in 0..f.n[0] {
                let q = [(x as f32 + 0.5) * 0.5 - 0.5, (y as f32 + 0.5) * 0.5 - 0.5, (z as f32 + 0.5) * 0.5 - 0.5];
                let b = q.map(|v| v.floor());
                let fr = [q[0] - b[0], q[1] - b[1], q[2] - b[2]];
                let mut e = 0.0;
                for k in 0..8 {
                    let o3 = [k & 1, (k >> 1) & 1, (k >> 2) & 1];
                    let mut w = 1.0;
                    let mut ci = [0usize; 3];
                    for a in 0..3 {
                        w *= if o3[a] == 1 { fr[a] } else { 1.0 - fr[a] };
                        ci[a] = ((b[a] as i32 + o3[a] as i32).clamp(0, c.n[a] as i32 - 1)) as usize;
                    }
                    e += c.v[idx(c.n, ci[0], ci[1], ci[2])] * w;
                }
                let i = idx(f.n, x, y, z);
                o.v[i] += e;
            }}}
            o
        };
        let norm = |r: &L| r.v.iter().map(|v| (*v as f64).powi(2)).sum::<f64>().sqrt();
        let n0 = [40usize, 72, 40];
        let cell = 0.05f32;
        let mut rhs = L { n: n0, v: vec![0.0; n0[0] * n0[1] * n0[2]] };
        for z in 0..n0[2] { for y in 0..n0[1] { for x in 0..n0[0] {
            let d2 = ((x as f32 - 19.5).powi(2) + (y as f32 - 12.0).powi(2) + (z as f32 - 19.5).powi(2)) / 16.0;
            rhs.v[idx(n0, x, y, z)] = cell * cell * 10.0 * (-0.5 * d2).exp();
        }}}
        let b = norm(&rhs);
        for (mode, coarse_sweeps, scale) in [(3u32, MG_COARSE_SWEEPS as usize, 0.5f32)] {
            bc.set(mode);
            let mut p = L { n: n0, v: vec![0.0; rhs.v.len()] };
            let mut out = Vec::new();
            for _ in 0..3 {
                for _ in 0..2 { p = smooth(&p, &rhs); }
                // descend
                let mut rhss = vec![restrict(&residual(&p, &rhs), scale)];
                let mut es: Vec<L> = Vec::new();
                loop {
                    let r = rhss.last().unwrap().clone();
                    let mut e = L { n: r.n, v: vec![0.0; r.v.len()] };
                    let coarsest = r.n.iter().any(|v| v % 2 == 1) || *r.n.iter().min().unwrap() < 6 || rhss.len() == 3;
                    for _ in 0..if coarsest { coarse_sweeps } else { 2 } { e = smooth(&e, &r); }
                    if coarsest { es.push(e); break; }
                    rhss.push(restrict(&residual(&e, &r), scale));
                    es.push(e);
                }
                // ascend
                for li in (0..es.len() - 1).rev() {
                    let mut e = prolong_add(&es[li], &es[li + 1]);
                    for _ in 0..2 { e = smooth(&e, &rhss[li]); }
                    es[li] = e;
                }
                p = prolong_add(&p, &es[0]);
                for _ in 0..2 { p = smooth(&p, &rhs); }
                out.push(norm(&residual(&p, &rhs)) / b);
            }
            eprintln!("cpu mirror, bc {mode}, {coarse_sweeps} coarsest sweeps, restrict x{scale}: residual after 1/2/3 cycles {out:.4?}");
            assert!(out[1] < 0.15 && out[2] <= out[1] * 1.05, "multigrid stopped converging: {out:?}");
        }
    }

    /// SIM-MASK on a real device: 24 Jacobi sweeps and the projection, once with the solid questions asked in place
    /// (cs_jacobi, cs_project) and once from the mask (cs_solid_mask, cs_jacobi_m, cs_project_m), on a turned box with a
    /// ragged floor and a low ceiling over part of it and random pressure, divergence and velocity: identical bits.
    #[test]
    fn solid_mask_solve_is_bit_identical_on_the_gpu() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("fire sim mask: no adapter");
            return;
        };
        let sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 1);
        let (nx, ny, nz) = (NX as usize, NY as usize, NZ as usize);
        let cell = 0.1f32;
        let mut src: FireSource = bytemuck::Zeroable::zeroed();
        src.floor = [[-1.0e9; 4]; 25];
        src.ceiling = [[1.0e9; 4]; 25];
        let g = Grid::build(&device, 1, src, (NX, NY, NZ), [0.0; 3], cell, NX as f32 * cell, 0.0, [1.0, 0.0, 1.0]);
        let mut params: SimParams = bytemuck::Zeroable::zeroed();
        params.origin_cell = [0.0, 0.0, 0.0, cell];
        params.dims = [NX, NY, NZ, 1];
        params.step = [STEP, 0.0, 0.0, NX as f32 * cell / 10.0];
        params.emitter = [2.0, 0.0, 2.0, 0.3];
        params.extra = [0.0, 0.0, 0.35, 0.0];
        // a ragged floor up to ~1 m, and a ceiling at ~3-5 m on every third probe column
        let mut seed = 0x1234_5678u32;
        let mut rnd = move || {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            (seed >> 8) as f32 / 16777216.0
        };
        for k in 0..100 {
            params.floor[k / 4][k % 4] = rnd() * 1.0;
            params.ceiling[k / 4][k % 4] = if k % 3 == 0 { 3.0 + rnd() * 2.0 } else { 1.0e9 };
        }
        queue.write_buffer(&g.params, 0, bytemuck::bytes_of(&params));
        let extent = wgpu::Extent3d { width: NX, height: NY, depth_or_array_layers: NZ };
        let p0: Vec<f32> = (0..nx * ny * nz).map(|_| rnd() - 0.5).collect();
        let rhs: Vec<f32> = (0..nx * ny * nz).map(|_| (rnd() - 0.5) * 0.01).collect();
        let vel_zero = vec![0u16; nx * ny * nz * 4];
        let readback = |tex: &wgpu::Texture, bpp: u32| -> Vec<u8> {
            let row = (NX * bpp).div_ceil(256) * 256;
            let buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("fire_mask_test_readback"),
                size: (row * NY * NZ) as u64,
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            });
            let mut e = device.create_command_encoder(&Default::default());
            e.copy_texture_to_buffer(
                tex.as_image_copy(),
                wgpu::TexelCopyBufferInfo { buffer: &buf, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(NY) } },
                extent,
            );
            queue.submit([e.finish()]);
            buf.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            let bytes = buf.slice(..).get_mapped_range().expect("mapped readback").to_vec();
            buf.unmap();
            let mut out = Vec::new();
            for r in 0..ny * nz {
                out.extend_from_slice(&bytes[r * row as usize..r * row as usize + (NX * bpp) as usize]);
            }
            out
        };
        let mut results: Vec<(Vec<u8>, Vec<u8>)> = Vec::new();
        for masked in [false, true] {
            let l32 = wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(NX * 4), rows_per_image: Some(NY) };
            let l64 = wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(NX * 8), rows_per_image: Some(NY) };
            queue.write_texture(g.div.0.as_image_copy(), bytemuck::cast_slice(&rhs), l32, extent);
            queue.write_texture(g.pres[0].0.as_image_copy(), bytemuck::cast_slice(&p0), l32, extent);
            queue.write_texture(g.vel[0].0.as_image_copy(), bytemuck::cast_slice(&vel_zero), l64, extent);
            let groups = (NX.div_ceil(4), NY.div_ceil(4), NZ.div_ceil(4));
            let level_groups = std::cell::Cell::new(groups);
            let mut encoder = device.create_command_encoder(&Default::default());
            let pc = {
                let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: None, timestamp_writes: None });
                let mut run = |pipeline: &wgpu::ComputePipeline, b: Binds| {
                    let bg = sys.bind(&device, &g, b);
                    pass.set_pipeline(pipeline);
                    pass.set_bind_group(0, &bg, &[]);
                    let gr = level_groups.get();
                    pass.dispatch_workgroups(gr.0, gr.1, gr.2);
                };
                let none = || Binds { fields: None, vel: None, aux: None, p: None, d: None, out_rgba: None, out_r: None };
                if masked {
                    run(&sys.solid_mask, Binds { out_rgba: Some(&g.tmp.1), ..none() });
                }
                let pc = sys.solve_pressure(&g, 0, groups, 0, masked, &level_groups, &mut run);
                if masked {
                    run(&sys.project_m, Binds { aux: Some(&g.tmp.1), vel: Some(&g.vel[0].1), p: Some(&g.pres[pc].1), out_rgba: Some(&g.vel[1].1), ..none() });
                } else {
                    run(&sys.project, Binds { vel: Some(&g.vel[0].1), p: Some(&g.pres[pc].1), out_rgba: Some(&g.vel[1].1), ..none() });
                }
                pc
            };
            queue.submit([encoder.finish()]);
            results.push((readback(&g.pres[pc].0, 4), readback(&g.vel[1].0, 8)));
        }
        assert!(results[0].0.iter().any(|b| *b != 0), "the solve produced nothing");
        assert!(results[0].1.iter().any(|b| *b != 0), "the projection produced nothing");
        assert!(results[0].0 == results[1].0, "pressure differs between the in-place solid questions and the mask");
        assert!(results[0].1 == results[1].1, "projected velocity differs between the in-place solid questions and the mask");
    }

    /// SIM-MASK through the production step: a burning explosion box (kind 2) on a ragged floor with a low ceiling over part of it,
    /// stepped 45 times with the mask off and on from the same start. The smoke / heat / flame fields, the velocity and the pressure
    /// come out of both with identical bits at every checkpoint, so the march -- a function of the fields alone -- draws identical
    /// pictures (infinite PSNR): the owner's "no visual change" for this cut, shown on the data instead of on a noisy capture.
    #[test]
    fn solid_mask_changes_no_bit_of_a_burning_boxs_steps() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            eprintln!("fire sim mask steps: no adapter");
            return;
        };
        let mut sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 1);
        let mut seed = 0x9e37_79b9u32;
        let mut rnd = move || {
            seed = seed.wrapping_mul(1664525).wrapping_add(1013904223);
            (seed >> 8) as f32 / 16777216.0
        };
        let mut src: FireSource = bytemuck::Zeroable::zeroed();
        for k in 0..100 {
            src.floor[k / 4][k % 4] = rnd() * 1.5;
            src.ceiling[k / 4][k % 4] = if k % 3 == 0 { 5.0 + rnd() } else { 1.0e9 };
        }
        // an explosion (kind 2), reported this frame and the next ones: intensity 1
        src.params = [1.0, 0.8, f32::from_bits(7), 2.0];
        src.pos_radius = [8.0, 3.0, 8.0, 2.5];
        src.color = [0.05, 0.05, 0.05, 1.0];
        // the same key twice: it seeds the burst (step.z), so two keys would be two different explosions
        for key in [11u32, 11] {
            let mut g = Grid::build(&device, key, src, (NX, NY, NZ), [0.0; 3], 0.4, NX as f32 * 0.4, 0.3, [8.0, 0.0, 8.0]);
            g.seen = true;
            sys.grids.push(g);
        }
        sys.step_dt = STEP;
        let extent = wgpu::Extent3d { width: NX, height: NY, depth_or_array_layers: NZ };
        let read = |tex: &wgpu::Texture, bpp: u32| -> Vec<u8> {
            let row = (NX * bpp).div_ceil(256) * 256;
            let buf = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("fire_mask_steps_readback"),
                size: (row * NY * NZ) as u64,
                usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
                mapped_at_creation: false,
            });
            let mut e = device.create_command_encoder(&Default::default());
            e.copy_texture_to_buffer(
                tex.as_image_copy(),
                wgpu::TexelCopyBufferInfo { buffer: &buf, layout: wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(row), rows_per_image: Some(NY) } },
                extent,
            );
            queue.submit([e.finish()]);
            buf.slice(..).map_async(wgpu::MapMode::Read, |_| {});
            device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
            let bytes = buf.slice(..).get_mapped_range().expect("mapped readback").to_vec();
            buf.unmap();
            bytes
        };
        for step in 0..45 {
            for gi in 0..2 {
                // BIND-CACHE: box 0 makes every bind group anew each step, box 1 reuses its cached ones
                if gi == 0 {
                    sys.grids[0].binds.borrow_mut().map.clear();
                }
                let mut encoder = device.create_command_encoder(&Default::default());
                let (n, pc) = sys.step_grid_with(&device, &queue, &mut encoder, gi, gi == 1, gi == 1);
                queue.submit([encoder.finish()]);
                let g = &mut sys.grids[gi];
                g.cur = n;
                g.pcur = pc;
                g.needs_clear = false;
                g.time += STEP;
            }
            if step % 15 == 14 {
                let (a, b) = (&sys.grids[0], &sys.grids[1]);
                let (fa, fb) = (read(&a.fields[a.cur].0, 8), read(&b.fields[b.cur].0, 8));
                let (va, vb) = (read(&a.vel[a.cur].0, 8), read(&b.vel[b.cur].0, 8));
                let (pa, pb) = (read(&a.pres[a.pcur].0, 4), read(&b.pres[b.pcur].0, 4));
                assert!(fa.iter().any(|x| *x != 0), "step {step}: the box holds nothing");
                assert!(fa == fb, "step {step}: the fields differ with the mask");
                assert!(va == vb, "step {step}: the velocity differs with the mask");
                assert!(pa == pb, "step {step}: the pressure differs with the mask");
                let cached = sys.grids[1].binds.borrow().map.len();
                assert!(cached > 10 && cached < 64, "the cache should hold one group per distinct binding, not one per dispatch: {cached}");
            }
        }
    }

    /// Not a check: wall time of 24 masked Jacobi sweeps against a whole step on a blast-sized box (80 x 120 x 80), so a change to the
    /// sweeps can be weighed against the step. `cargo test fire_step_cost_bench -- --ignored --nocapture`.
    #[test]
    #[ignore]
    fn fire_step_cost_bench() {
        let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
            return;
        };
        let mut sys = FireSystem::new(&device, &queue, wgpu::TextureFormat::Rgba16Float, 1);
        let mut src: FireSource = bytemuck::Zeroable::zeroed();
        src.floor = [[-1.0e9; 4]; 25];
        src.ceiling = [[1.0e9; 4]; 25];
        src.params = [1.0, 0.8, f32::from_bits(7), 2.0];
        src.pos_radius = [8.0, 3.0, 8.0, 2.5];
        src.color = [0.05, 0.05, 0.05, 1.0];
        let size = (80u32, 120u32, 80u32);
        let mut g = Grid::build(&device, 11, src, size, [0.0; 3], 0.2, 16.0, 0.0, [8.0, 0.0, 8.0]);
        g.seen = true;
        sys.grids.push(g);
        sys.step_dt = STEP;
        let time = |label: &str, f: &mut dyn FnMut(&mut wgpu::CommandEncoder)| {
            for round in 0..2 {
                let t = std::time::Instant::now();
                for _ in 0..10 {
                    let mut e = device.create_command_encoder(&Default::default());
                    f(&mut e);
                    queue.submit([e.finish()]);
                }
                device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
                if round == 1 {
                    eprintln!("{label}: {:.3} ms each", t.elapsed().as_secs_f64() * 100.0);
                }
            }
        };
        // warm the box: a few real steps
        for _ in 0..5 {
            let mut e = device.create_command_encoder(&Default::default());
            let (n, pc) = sys.step_grid_with(&device, &queue, &mut e, 0, true, true);
            queue.submit([e.finish()]);
            let g = &mut sys.grids[0];
            g.cur = n;
            g.pcur = pc;
            g.needs_clear = false;
        }
        time("full step", &mut |e| {
            let _ = sys.step_grid_with(&device, &queue, e, 0, true, true);
        });
        let g = &sys.grids[0];
        let groups = (size.0.div_ceil(4), size.1.div_ceil(4), size.2.div_ceil(4));
        time("24 masked jacobi sweeps", &mut |e| {
            let mut pass = e.begin_compute_pass(&wgpu::ComputePassDescriptor { label: None, timestamp_writes: None });
            let mut pc = 0;
            for _ in 0..24 {
                let bg = sys.bind(&device, g, Binds { fields: None, vel: None, aux: Some(&g.tmp.1), p: Some(&g.pres[pc].1), d: Some(&g.div.1), out_rgba: None, out_r: Some(&g.pres[1 - pc].1) });
                pass.set_pipeline(&sys.jacobi_m);
                pass.set_bind_group(0, &bg, &[]);
                pass.dispatch_workgroups(groups.0, groups.1, groups.2);
                pc = 1 - pc;
            }
        });
        time("one evolve", &mut |e| {
            let mut pass = e.begin_compute_pass(&wgpu::ComputePassDescriptor { label: None, timestamp_writes: None });
            let bg = sys.bind(&device, g, Binds { fields: Some(&g.fields[g.cur].1), vel: Some(&g.vel[g.cur].1), aux: Some(&g.tmp.1), p: None, d: None, out_rgba: Some(&g.fields[1 - g.cur].1), out_r: Some(&g.expansion.1) });
            pass.set_pipeline(&sys.evolve);
            pass.set_bind_group(0, &bg, &[]);
            pass.dispatch_workgroups(groups.0, groups.1, groups.2);
        });
        time("one forces", &mut |e| {
            let mut pass = e.begin_compute_pass(&wgpu::ComputePassDescriptor { label: None, timestamp_writes: None });
            let bg = sys.bind(&device, g, Binds { fields: Some(&g.fields[1 - g.cur].1), vel: Some(&g.vel[1 - g.cur].1), aux: Some(&g.curl.1), p: None, d: None, out_rgba: Some(&g.vel[g.cur].1), out_r: None });
            pass.set_pipeline(&sys.forces);
            pass.set_bind_group(0, &bg, &[]);
            pass.dispatch_workgroups(groups.0, groups.1, groups.2);
        });
    }

    #[test]
    fn source_layout_is_864_bytes() {
        assert_eq!(std::mem::size_of::<FireSource>(), 864);
    }
}
