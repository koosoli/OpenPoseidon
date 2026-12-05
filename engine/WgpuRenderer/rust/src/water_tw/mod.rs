//! Tidewater Native — the second water backend (Tidewater Water Plan v5), a port of
//! dgreenheck/tidewater @ 4811ba48 (MIT, © DRG Software Solutions LLC; see CREDITS.md).
//!
//! W2 (this file): the open sea. The multi-cascade FFT (`fft.rs`), its compute mip chain, the
//! sea-detail and foam-pattern textures (`textures.rs`), the CDLOD surface (`cdlod.rs`) and
//! the water material with SSR + sky/cloud panorama + absorption (`tw_water.wgsl`).
//!
//! Owns every resource it uses; `WaterBackend` drops the whole struct when switching away, so
//! nothing here runs or stays resident while Current OP is active (plan §4.2).
//!
//! W3a: the shoreline waves — ShoreField (`shore_field.rs`, computed on a worker thread from
//! the CPU heightmap) and ShoreWaves (`tw_shore.wgsl`): travel-time phase, Green's-law shoaling,
//! plunge, bore, swash run-up, the per-pixel swash front, crest translucency and the surf-zone
//! medium.
//!
//! W3b: ShoreSim (`shore_sim.rs`, `tw_sim.wgsl`, `tw_sim_kernel.wgsl`) in up to two regions on
//! the coast nearest the camera, the lace texture (`lace.rs`), the material's SIM path, and the
//! wet sand / stranded foam it hands to OP's terrain (`shore_wetness`).
//!
//! W3c: the surf-zone foam look (SurfFoam.js, `tw_surf_foam.wgsl`): world-space lace carried by the
//! simulated flow, whitewater lumps with self-shadowed crevices, foam lighting.
//!
//! W3d: Breakers (`breakers.rs`, `tw_breakers_kernel.wgsl`, `tw_lip.wgsl`): the thrown lip of
//! plunging breakers along the shoreline inside the simulated regions.
//!
//! W4a: spray (`spray.rs`, `tw_spray_emit.wgsl`, `tw_spray_update.wgsl`, `tw_spray.wgsl`): drops,
//! ligaments, dense spray and mist thrown by the breakers, integrated on the GPU and drawn as soft
//! sprites after the lips.
//!
//! W6: boat wakes (`wake.rs`, `tw_wake_kernel.wgsl`, `tw_wake.wgsl`) for the two boats nearest the
//! camera, and (W6i) their bow spray (`boat_spray.rs`) into the spray ring's CPU tail.
//!
//! Not yet: inland water bodies are not drawn in this mode (see TW-WATER-01, open question for the
//! owner).

mod boat_spray;
mod impacts;
pub(crate) mod probe;
pub(crate) mod swash;
pub(crate) mod query;
mod breakers;
mod cdlod;
mod fft;
mod lace;
mod shore_field;
mod shore_sim;
pub mod spray;
mod underwater;
mod caustics;
pub(crate) mod textures;
mod wake;
mod rotor_wash;
mod lab;
mod lab_trail;

/// What a region's stations were traced from: centre, terrain generation, sea level in 0.1 m steps.
type StationKey = ([f32; 2], u64, i32);
/// Recent station traces kept for reuse (W7c).
const STATION_CACHE: usize = 8;

use std::sync::Arc;

use crate::ffi::{WgrCamera, WgrWaterParams};

/// The water shader: the material plus the shoreline-wave module appended to it (one module).
/// (OP) The Earth sea is drawn up to this camera height (m); tw_water.wgsl's EARTH_SEA_CEILING and WaterWgpu::DrawEarthWater's
/// EarthSeaCeiling are the same. It was 8 km, and the imagery's sea from there drew rings round the camera.
pub(crate) const EARTH_SEA_CEILING: f32 = 40000.0;

/// TW-FOAM2 (WGR_TW_FOAM2=1): two-stage whitecaps -- the FFT keeps an active-breaking field
/// (~0.4 s) beside the persistent foam, and the water draws the caps' solid cores from it, the
/// lace from the persistent foam. Off by default until the owner picks it from A/B captures.
pub fn foam2_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_FOAM2").as_deref() == Ok("1"))
}

/// ULTRA-WATER (2026-11-03): two ideas from Humpalumps/Ultra-Water (three.js/WebGL2 ocean, MIT;
/// reimplemented for this material, no code copied), off by default until the owner picks them
/// from A/B captures. `WGR_WATER_ULTRA=1` turns on both, or a comma list picks parts:
/// * `planar` -- the renderer's planar reflection (the pass Current OP water uses) is rendered
///   for the Tidewater sea too and sampled UNDER the screen-space reflection, along the
///   wave-tilted mirror ray. SSR alone has nothing to reflect off screen: looking down at the
///   water, or anything above the top of the frame, fell back to the sky panorama.
/// * `f90` -- the reflection's grazing Fresnel is capped by the roughness (F90 = 1 - 0.7 sqrt(a),
///   Lagarde & de Rousiers 2014), so the rough far field stops going sky-white at the horizon.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct UltraWater {
    pub planar: bool,
    pub f90: bool,
}

/// The Water tab's "TW Ultra-Water reflections" switch (WgrWaterParams::water_backend_pad[0] bits 3-4,
/// stored by `Tidewater::set_params`): bit 0 shore reflection (heightfield since 2026-11-04), bit 1 f90. On by default since 2026-11-04.
static ULTRA_RUNTIME: std::sync::atomic::AtomicU8 = std::sync::atomic::AtomicU8::new(0);

/// What WGR_WATER_ULTRA forces: parts on (`1`/`all`, `planar`, `f90`) or off (`0`/`off`, `-planar`,
/// `-f90`). Off wins over the Water tab's switch, so the parts can be measured and left out on a slow
/// GPU without the dev panel (PERF, 2026-11-07).
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
struct UltraEnv {
    on: UltraWater,
    off: UltraWater,
}

/// What is on this frame: the Water tab's switch, or WGR_WATER_ULTRA forcing parts on or off. Both paths
/// are compiled into the water shader and chosen by a uniform lane, so the switch takes effect at once.
pub fn ultra_water() -> UltraWater {
    static ENV: std::sync::OnceLock<UltraEnv> = std::sync::OnceLock::new();
    let env = *ENV.get_or_init(|| {
        let u = parse_ultra_water(std::env::var("WGR_WATER_ULTRA").ok().as_deref());
        if u != UltraEnv::default() {
            eprintln!(
                "[wgr] ULTRA-WATER (WGR_WATER_ULTRA): forced on planar={} f90={}, forced off planar={} f90={}",
                u.on.planar, u.on.f90, u.off.planar, u.off.f90
            );
        }
        u
    });
    ultra_combine(
        env,
        ULTRA_RUNTIME.load(std::sync::atomic::Ordering::Relaxed),
        crate::sky::env_prefilter::level(),
    )
}

/// The switch's bits out of WgrWaterParams::water_backend_pad[0] (bit 3 planar, bit 4 f90).
fn ultra_bits(pad0: u32) -> u8 {
    ((pad0 >> 3) & 3) as u8
}

/// PERF (2026-11-07): the shore reflection follows the Graphics "Reflections" row too. At Off or Low
/// (`reflect_level` <= 1; the Low preset has Low) the Water tab's switch does not turn it on, which
/// saves ~8 of 41 ms of water on an Intel Iris Xe in a sea view. WGR_WATER_ULTRA=planar still forces
/// it. f90 costs nothing measurable and stays with the switch.
fn ultra_combine(env: UltraEnv, bits: u8, reflect_level: u32) -> UltraWater {
    let tab_planar = bits & 1 != 0 && reflect_level >= 2;
    UltraWater {
        planar: (env.on.planar || tab_planar) && !env.off.planar,
        f90: (env.on.f90 || bits & 2 != 0) && !env.off.f90,
    }
}

fn parse_ultra_water(v: Option<&str>) -> UltraEnv {
    let mut u = UltraEnv::default();
    for part in v.unwrap_or("").split(',').map(str::trim) {
        match part {
            "1" | "all" => u.on = UltraWater { planar: true, f90: true },
            "planar" => u.on.planar = true,
            "f90" => u.on.f90 = true,
            "0" | "off" | "none" => u.off = UltraWater { planar: true, f90: true },
            "-planar" => u.off.planar = true,
            "-f90" => u.off.f90 = true,
            _ => {}
        }
    }
    // a part named both on and off is off
    u.on.planar &= !u.off.planar;
    u.on.f90 &= !u.off.f90;
    u
}

/// ULTRA-WATER planar: how far the roughness blurs the planar reflection (the lobe's width in target
/// rows per unit of roughness). `WGR_TW_PLANAR_BLUR` overrides it for tuning.
fn planar_blur() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_PLANAR_BLUR").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(0.05).max(0.0))
}

pub(crate) const TW_WATER_WGSL: &str = concat!(
    include_str!("tw_water.wgsl"),
    "\n",
    include_str!("tw_common.wgsl"),
    "\n",
    include_str!("tw_shore.wgsl"),
    "\n",
    include_str!("tw_sim.wgsl"),
    "\n",
    include_str!("tw_surf_foam.wgsl"),
    "\n",
    include_str!("tw_lip.wgsl"),
    "\n",
    include_str!("tw_spray_common.wgsl"),
    "\n",
    include_str!("tw_spray.wgsl"),
    "\n",
    include_str!("tw_caustics.wgsl"),
    "\n",
    include_str!("tw_wake.wgsl"),
    "\n",
    include_str!("tw_impact.wgsl"),
    "\n",
    include_str!("tw_probe.wgsl"),
    "
",
    include_str!("tw_lab.wgsl"),
);

/// W6: the wake simulation kernels (tw_wake_kernel.wgsl) with the shared declarations.
const TW_WAKE_KERNEL_WGSL: &str = concat!(include_str!("tw_common.wgsl"), "\n", include_str!("tw_wake_kernel.wgsl"));

/// The breaker crest finder with the spray emitters, and the spray update: shared declarations,
/// the shore waves, the spray helpers and emitters, the kernel, the update.
const TW_BRK_KERNEL_WGSL: &str = concat!(
    include_str!("tw_common.wgsl"),
    "\n",
    include_str!("tw_shore.wgsl"),
    "\n",
    include_str!("tw_spray_common.wgsl"),
    "\n",
    include_str!("tw_spray_emit.wgsl"),
    "\n",
    include_str!("tw_breakers_kernel.wgsl"),
    "\n",
    include_str!("tw_spray_update.wgsl"),
);

/// The shore simulation kernel: the shared declarations, the shore waves (shoreEvaluateWorld),
/// the state readers and the kernel itself.
const TW_SIM_KERNEL_WGSL: &str = concat!(
    include_str!("tw_common.wgsl"),
    "\n",
    include_str!("tw_shore.wgsl"),
    "\n",
    include_str!("tw_sim.wgsl"),
    "\n",
    include_str!("tw_sim_kernel.wgsl"),
);

/// Whether this build carries a working Tidewater backend.
pub const AVAILABLE: bool = true;

/// `WgrWaterParams::tidewater` defaults: Tidewater's own values (App.js / OceanFFT.js /
/// WaterMaterial.js / SeaDetail.js at 4811ba48). Lane meanings are in wgpu_renderer.hpp.
/// `WGR_TW_DEBUG=<n>` forces Tidewater's material debug view (the Water tab's "TW debug view":
/// 6 path length, 7 sea bed seen through, 8 sea depth, ...) for a session, so a capture script can
/// take the debug views without a Water-tab edit. Read once.
/// WGR_TW_TIME_TRACE=1: every 600 frames, how evenly the water clock advanced against wall time
/// (the owner sees the curl waves stutter "as if frames were missing"): frames whose clock step was
/// zero (a repeated animation frame), the step's min / median / max, and the wall frame time's.
fn time_trace(dt: f32) {
    use std::sync::Mutex;
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    if !*ON.get_or_init(|| std::env::var("WGR_TW_TIME_TRACE").is_ok_and(|v| v.trim() == "1")) {
        return;
    }
    struct T {
        last: Option<std::time::Instant>,
        clock: Vec<f32>,
        wall: Vec<f32>,
    }
    static S: Mutex<T> = Mutex::new(T { last: None, clock: Vec::new(), wall: Vec::new() });
    let Ok(mut t) = S.lock() else { return };
    let now = std::time::Instant::now();
    if let Some(l) = t.last {
        let w = (now - l).as_secs_f32();
        t.wall.push(w);
        t.clock.push(dt);
    }
    t.last = Some(now);
    if t.clock.len() >= 600 {
        let stats = |v: &mut Vec<f32>| {
            v.sort_by(|a, b| a.total_cmp(b));
            (v[0] * 1000.0, v[v.len() / 2] * 1000.0, v[v.len() - 1] * 1000.0)
        };
        let zero = t.clock.iter().filter(|&&d| d <= 1e-6).count();
        let ratio_bad = t.clock.iter().zip(&t.wall).filter(|(c, w)| (**c - **w).abs() > 0.5 * **w).count();
        let (c0, c1, c2) = stats(&mut t.clock);
        let (w0, w1, w2) = stats(&mut t.wall);
        eprintln!(
            "[wgr] TW time trace (600 frames): clock step ms min/med/max {c0:.2}/{c1:.2}/{c2:.2}, zero steps {zero}, steps off their frame's wall time by >50%: {ratio_bad}; wall ms min/med/max {w0:.2}/{w1:.2}/{w2:.2}"
        );
        t.clock.clear();
        t.wall.clear();
    }
}

fn debug_view_override() -> Option<f32> {
    static V: std::sync::OnceLock<Option<f32>> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_DEBUG").ok().and_then(|v| v.trim().parse::<f32>().ok()))
}

/// `WGR_TW_SPRAY_EARLY=1`: the spray drawn inside the water pass, before the clouds (the order
/// before W12a), for A/B captures of the clouds painted over the plumes.
fn spray_early() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_SPRAY_EARLY").is_ok_and(|v| v.trim() == "1"))
}

/// `WGR_TW_SPRAY=<gain>,<intensity>`: overrides the Water tab's breaker spray (W4a), for captures.
fn spray_override() -> Option<(f32, f32)> {
    static V: std::sync::OnceLock<Option<(f32, f32)>> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let v = std::env::var("WGR_TW_SPRAY").ok()?;
        let mut it = v.split(',').map(|x| x.trim().parse::<f32>().ok());
        Some((it.next()??, it.next().flatten().unwrap_or(1.0)))
    })
}

/// `WGR_TW_BOAT_SPRAY=off` turns the boats' bow spray off (W6i; A/B captures); a number sets the
/// steady white-water gain instead (boat_spray.rs, W6i.1).
fn boat_spray_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_BOAT_SPRAY").map_or(true, |v| v.trim() != "off"))
}

/// Narrow rotor-normal ablation; boat wakes and ammunition remain enabled.
fn rotor_wash_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_ROTOR_WASH").map_or(true, |v| v == "1"))
}

fn rotor_trace_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_ROTOR_TRACE").is_ok_and(|v| v == "1"))
}

/// `WGR_TW_GLOW=<scale>`: overrides the Water tab's water glow (W3j), for A/B captures.
fn glow_override() -> Option<f32> {
    static V: std::sync::OnceLock<Option<f32>> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_GLOW").ok().and_then(|v| v.trim().parse::<f32>().ok()))
}

pub const DEFAULT_PARAMS: [[f32; 4]; 4] = [
    [1.0, 0.9, 0.48, 5.0],
    [1.0, 1.0, 1.0, 1.0],
    [1.0, 0.035, 1.0, 0.035],
    [1.0, 1.0, 0.3, 0.0],
];

/// `WgrWaterParams::tidewater_shore` defaults: ShoreWaves.js ShoreParams at 4811ba48.
pub const DEFAULT_SHORE_PARAMS: [[f32; 4]; 3] = [
    [1.0, 9.0, 0.34, 0.55],
    [0.78, 0.13, 1.0, 1.0],
    [0.16, 1.0, 28.0, 1.0],
];

/// `WgrWaterParams::tidewater_fx` defaults: Breakers `spray` and Spray `intensity` (W4), the
/// water glow (W3j: scale of the light scattered inside the water; 1 = Tidewater's formula on
/// OP's light, which reads pale cyan; 0, the owner's pick, = the surface's reflection and the
/// attenuated sea bed only).
pub const DEFAULT_FX_PARAMS: [f32; 4] = [1.0, 1.0, GLOW_DEFAULT, 0.0];
/// See `DEFAULT_FX_PARAMS`; must match `TidewaterLook::waterGlow` on the C++ side.
pub const GLOW_DEFAULT: f32 = 0.0;

/// The swell scale Tidewater's shore amplitude goes with (OceanFFT's swell system `scale`).
const DEFAULT_SWELL_SCALE: f32 = 0.48;

/// Shore field placement for the shader (origin, cell, centre); None until the first field.
#[derive(Clone, Copy, Debug, PartialEq)]
struct ShoreGrid {
    origin: [f32; 2],
    cell: f32,
    centre: [f32; 2],
}

/// Tidewater's `frame.waterAbsorption` / `frame.waterScattering` defaults (Frame.js), 1/m: clear
/// tropical ocean (its island), the turquoise.
const TROPICAL_ABSORPTION: [f32; 3] = [0.42, 0.075, 0.035];
const TROPICAL_SCATTERING: [f32; 3] = [0.012, 0.018, 0.024];
/// (OP) temperate coastal water for OFP's islands (owner, 2026-10-12: "this turquoise blue just
/// does not look right"). Pure water's red absorption, plus the dissolved organic matter and
/// chlorophyll of a temperate coast, which absorb most in the blue (blue above green, as in Jerlov's
/// coastal types), and ~0.04-0.05/m of particle scattering, flat-ish across the spectrum. Reads
/// green-grey and ~7 m clear instead of turquoise and ~25 m clear. WGR_TW_WATER_OPTICS=tropical
/// restores Tidewater's.
const TEMPERATE_ABSORPTION: [f32; 3] = [0.45, 0.09, 0.12];
const TEMPERATE_SCATTERING: [f32; 3] = [0.04, 0.05, 0.045];
/// (OP) the whole world's open sea: oceanic water (Jerlov type I-IB), nearly pure water's absorption --
/// red gone in a few metres, blue the last to go -- with a little chlorophyll and few particles. The
/// coastal values above left the free-fly camera in black water 30 m down in mid-Atlantic, where the
/// real sea is still a deep blue.
const OPEN_OCEAN_ABSORPTION: [f32; 3] = [0.36, 0.07, 0.025];
const OPEN_OCEAN_SCATTERING: [f32; 3] = [0.02, 0.025, 0.03];
/// The sea's material pipeline (fs_tidewater). `debug_views`: PERF-WATER-DEBUG -- the dev panel's
/// debug views (material1.z) are compiled in only for the variant drawn while one is selected; their
/// values otherwise stay live to the end of the shader (2.6 ms of 32 ms on the Iris Xe, air view).
#[allow(clippy::too_many_arguments)]
fn tw_water_pipeline(
    device: &wgpu::Device,
    pipeline_layout: &wgpu::PipelineLayout,
    shader: &wgpu::ShaderModule,
    label: &str,
    surface_format: wgpu::TextureFormat,
    sample_count: u32,
    linear: f64,
    debug_views: bool,
    ssr: bool,
) -> wgpu::RenderPipeline {
    let grid_attrs = wgpu::vertex_attr_array![0 => Float32x2];
    let node_attrs = wgpu::vertex_attr_array![1 => Float32x4];
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some(label),
            layout: Some(pipeline_layout),
            vertex: wgpu::VertexState {
                module: shader,
                entry_point: Some("vs_tidewater"),
                compilation_options: Default::default(),
                buffers: &[
                    Some(wgpu::VertexBufferLayout {
                        array_stride: 8,
                        step_mode: wgpu::VertexStepMode::Vertex,
                        attributes: &grid_attrs,
                    }),
                    Some(wgpu::VertexBufferLayout {
                        array_stride: 16,
                        step_mode: wgpu::VertexStepMode::Instance,
                        attributes: &node_attrs,
                    }),
                ],
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                // WaterMaterial side: 'double' (the surface is seen from below as well)
                cull_mode: None,
                ..Default::default()
            },
            // (OP) The water pass attaches a depth buffer of its own (water_zbuf.rs), initialised
            // from the scene depth: the sea tests the coast AND itself, as Tidewater's does, so the
            // nearest wave wins. Read-only (WGR_TW_WATER_ZBUF=0, the scene depth), the draw order
            // decided between overlapping water, and the CDLOD nodes go front to back: the far sea
            // painted over the near (slivers above the water, the sky through the surface below).
            depth_stencil: Some(wgpu::DepthStencilState {
                format: crate::gfx3d::depth_format(device),
                depth_write_enabled: Some(crate::water_zbuf::enabled()),
                depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                stencil: wgpu::StencilState::default(),
                bias: wgpu::DepthBiasState::default(),
            }),
            multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: shader,
                entry_point: Some("fs_tidewater"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[
                        ("linear", linear),
                        ("tw_cost_skip", tw_cost_skip()),
                        ("debug_views", if debug_views { 1.0 } else { 0.0 }),
                        ("ssr_compiled", if ssr { 1.0 } else { 0.0 }),
                    ],
                    ..Default::default()
                },
                // WaterMaterial: blending 'none' — the material composites the scene itself.
                targets: &[Some(wgpu::ColorTargetState {
                    format: surface_format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        })
}

/// PERF-WATER-HIDE: the surface's vertex stage with a write-masked colour target and no depth
/// write -- drawn instead of the surface while no water sample is visible, so the occlusion query
/// around the water pass keeps measuring exactly what the surface would cover (`draw_probe`).
fn tw_water_probe_pipeline(
    device: &wgpu::Device,
    pipeline_layout: &wgpu::PipelineLayout,
    shader: &wgpu::ShaderModule,
    surface_format: wgpu::TextureFormat,
    sample_count: u32,
) -> wgpu::RenderPipeline {
    let grid_attrs = wgpu::vertex_attr_array![0 => Float32x2];
    let node_attrs = wgpu::vertex_attr_array![1 => Float32x4];
    device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
        label: Some("tw_water_probe_pipeline"),
        layout: Some(pipeline_layout),
        vertex: wgpu::VertexState {
            module: shader,
            entry_point: Some("vs_tidewater"),
            compilation_options: Default::default(),
            buffers: &[
                Some(wgpu::VertexBufferLayout {
                    array_stride: 8,
                    step_mode: wgpu::VertexStepMode::Vertex,
                    attributes: &grid_attrs,
                }),
                Some(wgpu::VertexBufferLayout {
                    array_stride: 16,
                    step_mode: wgpu::VertexStepMode::Instance,
                    attributes: &node_attrs,
                }),
            ],
        },
        primitive: wgpu::PrimitiveState {
            topology: wgpu::PrimitiveTopology::TriangleList,
            cull_mode: None,
            ..Default::default()
        },
        depth_stencil: Some(wgpu::DepthStencilState {
            format: crate::gfx3d::depth_format(device),
            depth_write_enabled: Some(false),
            depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
            stencil: wgpu::StencilState::default(),
            bias: wgpu::DepthBiasState::default(),
        }),
        multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
        fragment: Some(wgpu::FragmentState {
            module: shader,
            entry_point: Some("fs_tw_hide_probe"),
            compilation_options: Default::default(),
            targets: &[Some(wgpu::ColorTargetState {
                format: surface_format,
                blend: None,
                write_mask: wgpu::ColorWrites::empty(),
            })],
        }),
        multiview_mask: None,
        cache: crate::pipeline_cache::get(device),
    })
}

/// PERF-OCEAN-HIDDEN: `WGR_OCEAN_HIDDEN_FFT=1` runs the FFT and caustics even while the surface is hidden.
fn ocean_hidden_fft() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_OCEAN_HIDDEN_FFT").map(|v| v.trim() == "1").unwrap_or(false))
}

/// PERF-TERRAIN-DEEP-SEA (2026-11-07): the depth (m below the sea level) from which on the sea floor
/// is hidden by the water above it, so terrain.wgsl skips shading it. What tw_water.wgsl lets through
/// of the floor is its colour times two legs of extinction, each at least the depth d: the light's way
/// down to the floor (`bedAtt`, exp(-sigT d / mu) with mu <= 1, or the ambient's d * 1.2) and the
/// view's way back up (`Tview`, exp(-sigT path) with path >= d). Both together are at most
/// exp(-2 sigT d) in the clearest channel. The cut keeps that below 1e-5 -- a floor ten times
/// brighter than white, focused by caustics, still adds under 1e-4 to a pixel the water's own glow
/// already fills -- plus 10 m for wave troughs. Temperate coast water (OFP's islands): ~51 m; open
/// ocean and tropical water, the clearest: ~115 m and ~108 m. Off the map the terrain sinks to the
/// sea level - 200 m (offmap_bed), all of it below the cut. None for water that would need no cut.
fn deep_sea_cut(absorption: [f32; 3], scattering: [f32; 3]) -> Option<f32> {
    let sigma_t = (0..3).map(|i| absorption[i] + scattering[i]).fold(f32::INFINITY, f32::min);
    if !sigma_t.is_finite() || sigma_t <= 0.0 {
        return None;
    }
    Some(1.0e5f32.ln() / (2.0 * sigma_t) + DEEP_SEA_TROUGH_MARGIN)
}
const DEEP_SEA_TROUGH_MARGIN: f32 = 10.0;

/// UW-SICHT (MrDudeX, 2026-11-29; owner: "under water you can hardly see anything once it gets a
/// little deeper -- too dark, too foggy, RAY only a silhouette"; target 40-60 m sight, realistic
/// tint, never black; for every unit and vehicle, not one add-on). The underwater composite
/// (tw_underwater.wgsl) used the surface's coefficients unscaled: the temperate island water
/// (sigma_t ~0.14/m in green) leaves 6 % of a scene at 20 m and 0.4 % at 40 m, and its light leg
/// leaves ~1.5 % of daylight 30 m down -- a 20 m mech seen from its chase camera is a black shape.
///
/// The Water tab's underwater Density (default 0.3 since this change, 1.0 = the old look) now
/// scales absorption and scattering for the view from inside only: the view leg, the in-scatter
/// and the light leg of the composite. The surface seen from above, the sea-floor cut
/// (`deep_sea_cut`, above-water cameras only) and the colour balance (all channels scale alike)
/// are untouched. At 0.3 the island water reads ~45-60 m (green 19 % at 40 m, 8 % at 60 m) and
/// keeps ~28 % of daylight at 30 m. A non-finite or negative density means 1.0 (the old look).
fn underwater_view_coefficients(absorption: [f32; 3], scattering: [f32; 3], density: f32) -> ([f32; 3], [f32; 3]) {
    let k = if density.is_finite() && density >= 0.0 { density } else { 1.0 };
    (absorption.map(|v| v * k), scattering.map(|v| v * k))
}

#[cfg(test)]
mod underwater_view_tests {
    use super::*;

    #[test]
    fn density_one_is_the_old_look() {
        let (a, s) = underwater_view_coefficients(TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING, 1.0);
        assert_eq!(a, TEMPERATE_ABSORPTION);
        assert_eq!(s, TEMPERATE_SCATTERING);
        let (a, s) = underwater_view_coefficients(TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING, f32::NAN);
        assert_eq!((a, s), (TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING));
    }

    #[test]
    fn default_density_gives_forty_to_sixty_metres_of_sight_and_no_black_depth() {
        // MrDudeX's clear-water setting (Water tab Density 0.3; the C++ default went back to 1.0 on 2026-11-30).
        let density = 0.3_f32;
        let (a, s) = underwater_view_coefficients(TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING, density);
        let green = a[1] + s[1];
        // a 20 m mech 40 m away still carries a readable image, 60 m away a visible one
        assert!((-green * 40.0).exp() > 0.15);
        assert!((-green * 60.0).exp() > 0.05);
        // and the water still closes down: not air
        assert!((-green * 150.0).exp() < 0.01);
        // islands' light leg (sigA + sigS): daylight 30 m down is not black
        assert!((-green * 30.0).exp() > 0.2);
        // red still goes first: the tint stays water's
        assert!(a[0] + s[0] > 2.0 * green);
    }
}

/// WGR_TERRAIN_DEEP_SEA=0 shades the whole sea floor again (A/B).
fn deep_sea_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TERRAIN_DEEP_SEA").map(|v| v.trim() != "0").unwrap_or(true))
}

/// PERF-WATER-SSR (2026-11-08, owner: Niedrig may drop it): the sea's screen-space reflections
/// follow the Graphics row "Reflections" like the objects' march (env_prefilter: Low = no
/// screen-space march) and the shore reflection (ultra_combine): on from Medium, off at Off/Low
/// (the Low preset). The sea then mirrors the prefiltered sky only. 8 of 32 ms of water on the Iris
/// Xe, air view. `ssr_on` is the dev panel's switch (material1.y).
fn water_ssr(ssr_on: f32, reflection_level: u32) -> f32 {
    if ssr_on > 0.5 && reflection_level >= 2 { 1.0 } else { 0.0 }
}

/// SHORE-LEE (owner, 2026-11-17: waves near the shore ran out to sea): on a coast that lies upwind
/// of the open sea's waves (the spectrum has one direction for the whole world), the long cascades
/// (swell) and the short ones (wind sea) are faded toward the beach over a fetch-like depth band
/// wherever they travel seaward (tw_water.wgsl `twLee`). On by default; `WGR_TW_LEE_CALM=0` off.
fn lee_calm() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_LEE_CALM").map(|v| v.trim() != "0").unwrap_or(true))
}

/// PERF-WATER-COST: `WGR_TW_COST_SKIP=<mask>` (tw_water.wgsl `tw_cost_skip`), for measurements only.
fn tw_cost_skip() -> f64 {
    static V: std::sync::OnceLock<f64> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_COST_SKIP").ok().and_then(|v| v.trim().parse::<u32>().ok()).unwrap_or(0) as f64)
}

fn water_optics(earth: bool) -> ([f32; 3], [f32; 3]) {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    let tropical = *V.get_or_init(|| std::env::var("WGR_TW_WATER_OPTICS").map(|v| v.trim().eq_ignore_ascii_case("tropical")).unwrap_or(false));
    if tropical { (TROPICAL_ABSORPTION, TROPICAL_SCATTERING) }
    else if earth { (OPEN_OCEAN_ABSORPTION, OPEN_OCEAN_SCATTERING) }
    else { (TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING) }
}

/// `TwSurface` in tw_water.wgsl.
#[repr(C)]
#[derive(Clone, Copy, Debug, bytemuck::Pod, bytemuck::Zeroable)]
struct TwSurface {
    sea: [f32; 4],
    wind: [f32; 4],
    surface: [f32; 4],
    material0: [f32; 4],
    material1: [f32; 4],
    absorption: [f32; 4],
    scattering: [f32; 4],
    detail: [f32; 4],
    shore0: [f32; 4],
    shore1: [f32; 4],
    shore2: [f32; 4],
    shore_grid: [f32; 4],
    sim: [[f32; 4]; shore_sim::K],
    sim_p0: [f32; 4],
    sim_p1: [f32; 4],
    brk: [f32; 4],
    morph: [[f32; 4]; cdlod::LEVELS],
    // W6: the wake readers' lanes, 4 per slot (tw_wake.wgsl)
    wake: [[f32; 4]; wake::SLOTS * 4],
    // W8b: explosions in the surface, 2 lanes per slot (tw_impact.wgsl)
    impacts: [[f32; 4]; impacts::SURFACE_SLOTS * 2],
    // W9a: the camera height probe's grid (tw_probe.wgsl)
    probe: [f32; 4],
    rotor_domain: [f32; 4],
    rotor_control: [f32; 4],
    rotor_sources: [[f32; 4]; rotor_wash::SOURCES],
    // the hulls that keep the sea out (Tidewater's boat), 4 lanes per wake boat: waterline origin xyz +
    // half beam, forward xyz + stern, up xyz + bow, sheer aft / bow + on (hull_mask_lanes)
    hulls: [[f32; 4]; wake::SLOTS * 4],
    // (OP) blood in the water: per stain x, z, age, amount (impacts.rs blood_lanes, tw_impact.wgsl)
    blood: [[f32; 4]; impacts::BLOOD_SLOTS],
    // (OP) x: sun glitter on (SEA-GLINTS; the Water tab's switch rides in WgrWaterParams::water_backend_pad[0],
    // bit 0 = off, so a zero-filled producer keeps the default), y: SEA-HYDRO (bit 1 = off), z: SEA-SMEAR (bit 2 = off),
    // w: SHORE-LEE on (`lee_calm`)
    look: [f32; 4],
    // (OP, WATER-LAB) rogue wave group (2 lanes), bioluminescence, long-lived wake (lab.rs,
    // lab_trail.rs, tw_lab.wgsl)
    lab: [[f32; 4]; 4],
    // (OP, WASSER-ZONEN) the dry zones near the camera, 2 lanes each: centre xyz + half height;
    // half x, half z, cos, sin of the yaw (zone_lanes; tw_water.wgsl `insideZone`)
    zones: [[f32; 4]; crate::ffi::WGR_WATER_MAX_ZONES * 2],
}

const _: () = assert!(std::mem::size_of::<TwSurface>() == 16 * (25 + cdlod::LEVELS + wake::SLOTS * 4 + impacts::SURFACE_SLOTS * 2 + rotor_wash::SOURCES + wake::SLOTS * 4 + impacts::BLOOD_SLOTS + crate::ffi::WGR_WATER_MAX_ZONES * 2));

/// (WASSER-ZONEN) The dry zones the producer sent (`WgrWaterParams::water_zones`): no sea surface is drawn
/// inside these boxes (tw_water.wgsl `insideZone`). A slot with a non-finite value or without volume is
/// dropped whole (half x = 0 marks an unused slot), so a bad producer can only fail towards "sea as before".
pub(crate) fn zone_lanes(p: &WgrWaterParams) -> [[f32; 4]; crate::ffi::WGR_WATER_MAX_ZONES * 2] {
    let mut out = [[0.0f32; 4]; crate::ffi::WGR_WATER_MAX_ZONES * 2];
    for i in 0..crate::ffi::WGR_WATER_MAX_ZONES {
        let (l0, l1) = (p.water_zones[i * 2], p.water_zones[i * 2 + 1]);
        if !l0.iter().chain(l1.iter()).all(|v| v.is_finite()) {
            continue;
        }
        if !(l0[3] > 0.0 && l1[0] > 0.0 && l1[1] > 0.0) {
            continue;
        }
        out[i * 2] = l0;
        out[i * 2 + 1] = l1;
    }
    out
}

/// The water mask of the wake boats whose producer flagged one (`tidewater_wake` flags bit 2): no sea
/// surface is drawn inside these hulls (tw_water.wgsl `insideHull`). Lanes per boat as `TwSurface::hulls`.
fn hull_mask_lanes(p: &WgrWaterParams) -> [[f32; 4]; wake::SLOTS * 4] {
    let mut out = [[0.0f32; 4]; wake::SLOTS * 4];
    for i in 0..wake::SLOTS {
        let l = &p.tidewater_wake[i * 8..i * 8 + 8];
        let flags = l[2][3] as u32;
        if flags & 1 == 0 || flags & 4 == 0 || !l.iter().flatten().all(|v| v.is_finite()) {
            continue;
        }
        let (stern, bow) = (l[4][3], l[5][3]);
        if !(bow > stern) || !(l[2][0] > 0.0) {
            continue;
        }
        out[i * 4] = [l[0][0], l[3][0], l[0][1], l[2][0]];
        out[i * 4 + 1] = [l[4][0], l[4][1], l[4][2], stern];
        out[i * 4 + 2] = [l[5][0], l[5][1], l[5][2], bow];
        out[i * 4 + 3] = [l[7][2], l[7][3], 1.0, 0.0];
    }
    out
}

/// Whether the shore simulation runs (Water tab, and only once the shore waves have a field).
/// Breaker spray on (W4a): emission gain and sprite intensity above zero (the caller also needs
/// an active shore simulation and stations).
/// W10: `WGR_TW_LIP=<opacity>` overrides the Water tab's breaker lip opacity (0 = no lips) for the
/// session, for A/B captures of the curling breakers.
fn lip_override() -> Option<f32> {
    static V: std::sync::OnceLock<Option<f32>> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_TW_LIP").ok().and_then(|v| v.trim().parse::<f32>().ok()))
}

/// OP: whitecaps drawn as patches on the crests (lanes absorption.w / scattering.w of TwSurface =
/// the coverage that starts a cap, the coverage that is a full one). Tidewater thresholds its lace
/// pattern by the raw coverage, which suits its calm tropical sea; on a rough sea the low foam
/// spread over every wave left only the pattern's densest veins, thin white squiggles all over the
/// water (owner, 2026-10-12). On by default: the owner chose distinct caps over Tidewater's spread
/// foam ("more white caps and less foam"); WGR_TW_WHITECAP=0 restores Tidewater's look, "lo,hi"
/// tunes the cover that starts a cap and the cover that is a full one.
pub const WHITECAP_PATCH: [f32; 2] = [0.008, 0.11];
// off: the whitecaps are drawn as island-expansion draws them (the coverage thresholds its bubbly
// lace pattern), synced on the owner's request 2026-10-13; WGR_TW_WHITECAP=1 brings the patches back
const WHITECAP_PATCH_DEFAULT_ON: bool = false;
fn whitecap_patch() -> [f32; 2] {
    static V: std::sync::OnceLock<[f32; 2]> = std::sync::OnceLock::new();
    *V.get_or_init(|| match std::env::var("WGR_TW_WHITECAP") {
        Ok(v) if v.trim() == "0" => [0.0, 0.0],
        Ok(v) => {
            let n: Vec<f32> = v.split(',').filter_map(|s| s.trim().parse::<f32>().ok()).collect();
            if n.len() == 2 && n[1] > n[0] && n[0] > 0.0 { [n[0], n[1]] } else if v.trim() == "1" { WHITECAP_PATCH } else { [0.0, 0.0] }
        }
        Err(_) => if WHITECAP_PATCH_DEFAULT_ON { WHITECAP_PATCH } else { [0.0, 0.0] },
    })
}

fn spray_on(p: &WgrWaterParams) -> bool {
    p.tidewater_fx[0] > 0.0 && p.tidewater_fx[1] > 0.0
}

fn shore_sim_on(p: &WgrWaterParams, grid: Option<ShoreGrid>) -> bool {
    grid.is_some() && p.tidewater_shore[0][0] > 0.5 && p.tidewater_shore[2][1] > 0.5
}

/// ShoreSimParams (ShoreSim.js) for this frame.
fn sim_lanes(p: &WgrWaterParams, grid: Option<ShoreGrid>, dt: f32) -> ([f32; 4], [f32; 4]) {
    let dry = if p.tidewater_shore[2][2] > 1.0 { p.tidewater_shore[2][2] } else { shore_sim::DRY_TIME };
    (
        [dry, shore_sim::FOAM_LIFE, shore_sim::SURF_FOAM_LIFE, shore_sim::RESIDUE_LIFE],
        [shore_sim::FOAM_GEN, shore_sim::DEPOSIT_GAIN, dt, if shore_sim_on(p, grid) { 1.0 } else { 0.0 }],
    )
}

/// ShoreParams for the shader. The amplitude follows the swell scale relative to Tidewater's
/// default (an OP adaptation: Tidewater has one sea state, OP's weather and reference seas move
/// the swell), and the waves stay off until a shore field exists.
fn shore_lanes(p: &WgrWaterParams, grid: Option<ShoreGrid>) -> ([f32; 4], [f32; 4], [f32; 4], [f32; 4]) {
    let sh = p.tidewater_shore;
    let swell = if p.tidewater[0][2] >= 0.0 { p.tidewater[0][2] } else { DEFAULT_SWELL_SCALE };
    let amp = sh[0][2].max(0.0) * (swell / DEFAULT_SWELL_SCALE).clamp(0.25, 2.5);
    let enabled = if grid.is_some() && sh[0][0] > 0.5 { 1.0 } else { 0.0 };
    let period = if sh[0][1] > 0.5 { sh[0][1] } else { 9.0 };
    let gamma = if sh[1][0] > 0.05 { sh[1][0] } else { 0.78 };
    let span = if sh[1][1] > 0.01 { sh[1][1] } else { 0.13 };
    let g = grid.unwrap_or(ShoreGrid { origin: [0.0; 2], cell: 1.0, centre: [0.0; 2] });
    (
        [period, amp, sh[0][3].max(0.0), gamma],
        [span, sh[1][2].max(0.0), sh[1][3].max(0.0), enabled],
        [sh[2][0].max(0.0), p.tidewater[0][3].to_radians(), g.centre[0], g.centre[1]],
        [g.origin[0], g.origin[1], g.cell, 0.0],
    )
}

/// The swell's travel direction in the world (x, z): the swell system's heading, as fft.rs uses it.
fn swell_dir(p: &WgrWaterParams) -> [f32; 2] {
    let a = p.tidewater[0][3].to_radians();
    [a.cos(), a.sin()]
}

struct FrameInputs<'a> {
    detail_offset: [f32; 2],
    morph: &'a [[f32; 4]; cdlod::LEVELS],
    shore: Option<ShoreGrid>,
    sim: [[f32; 4]; shore_sim::K],
    dt: f32,
    stations: u32,
    // W5b: the caustic layers' tile sizes (fine, broad), m
    caustic_tiles: [f32; 2],
    // W6: the wake readers' lanes
    wake: [[f32; 4]; wake::SLOTS * 4],
    impacts: [[f32; 4]; impacts::SURFACE_SLOTS * 2],
    blood: [[f32; 4]; impacts::BLOOD_SLOTS],
    // W9a: the probe grid, and the surface height under the camera read back from it
    probe: [f32; 4],
    cam_surface: Option<f32>,
    rotor: rotor_wash::RotorWash,
    // (OP, WATER-LAB) lab.rs, lab_trail.rs
    lab: [[f32; 4]; 4],
}

fn earth_preview(p: &WgrWaterParams) -> bool { p.flow_direction_speed[3] < -0.5 }

fn surface_block(p: &WgrWaterParams, f: &FrameInputs<'_>) -> TwSurface {
    let tw = p.tidewater;
    let detail_offset = f.detail_offset;
    let (shore0, shore1, shore2, shore_grid) = shore_lanes(p, f.shore);
    let (sim_p0, sim_p1) = sim_lanes(p, f.shore, f.dt);
    let optics = water_optics(earth_preview(p));
    let wind_len = (p.fft_wind_sea[0].powi(2) + p.fft_wind_sea[1].powi(2)).sqrt();
    let wind_dir = if wind_len > 1e-4 {
        [p.fft_wind_sea[0] / wind_len, p.fft_wind_sea[1] / wind_len]
    } else {
        // Tidewater's default heading
        [0.3494, 0.9370]
    };
    let mut wind_speed = if p.fft_wind_sea[2] > 0.0 { p.fft_wind_sea[2] } else { 7.0 };
    // W3g: a sea-conditions preset brings its own wind (the spectrum uses it too, fft.rs)
    if p.tidewater_sea[0] > 0.0 {
        wind_speed = p.tidewater_sea[0];
    }
    // WRL-003: the level under the camera when the producer supplied one, else the sea.
    // W9a: in this mode the level is the drawn surface's own under the camera (the probe's
    // readback) when there is one: the material's view side then agrees with the surface drawn.
    let cam_water = f.cam_surface.unwrap_or(if p.optics_params[3] > 0.0 { p.optics_params[2] } else { p.sea_level });
    TwSurface {
        sea: [p.sea_level, p.time, wind_speed, cam_water],
        wind: [wind_dir[0], wind_dir[1], detail_offset[0], detail_offset[1]],
        // amplitude, slope scale, foam coverage, foam pattern scale (WaterSurface.js)
        surface: [tw[0][0], 1.0, tw[1][0], 0.09],
        // backscatter, sss, foam intensity, reflection strength
        material0: [tw[2][3], tw[2][2], tw[1][1], tw[1][3]],
        // roughness, ssr on, debug view, water glow (W3j; tidewater_fx.z)
        material1: [tw[2][1], water_ssr(tw[1][2], crate::sky::env_prefilter::level()), debug_view_override().unwrap_or(tw[3][3]), glow_override().unwrap_or(p.tidewater_fx[2]).clamp(0.0, 2.0)],
        absorption: [optics.0[0], optics.0[1], optics.0[2], whitecap_patch()[0]],
        scattering: [optics.1[0], optics.1[1], optics.1[2], whitecap_patch()[1]],
        detail: [tw[3][0], tw[3][1], tw[3][2], if earth_preview(p) { 1.0 } else { 0.0 }],
        shore0,
        shore1,
        shore2,
        shore_grid,
        sim: f.sim,
        sim_p0,
        sim_p1,
        // Breakers: station count, lip opacity (Tidewater `sheet`, Water tab lane)
        brk: [f.stations as f32, lip_override().unwrap_or(p.tidewater_shore[2][3]).clamp(0.0, 2.0), f.caustic_tiles[0], f.caustic_tiles[1]],
        morph: *f.morph,
        wake: f.wake,
        impacts: f.impacts,
        probe: f.probe,
        rotor_domain: f.rotor.domain,
        rotor_control: f.rotor.control,
        rotor_sources: f.rotor.sources,
        hulls: hull_mask_lanes(p),
        zones: zone_lanes(p),
        blood: f.blood,
        look: [
            if p.water_backend_pad[0] & 1 != 0 { 0.0 } else { 1.0 },
            if p.water_backend_pad[0] & 2 != 0 { 0.0 } else { 1.0 },
            if p.water_backend_pad[0] & 4 != 0 { 0.0 } else { 1.0 },
            if lee_calm() { 1.0 } else { 0.0 },
        ],
        lab: f.lab,
    }
}

/// Tidewater's wet sand for OP's terrain (App.js `terrain.wetness`): the shore simulation state
/// (wetness, stranded foam) and the lace the stranded foam is drawn with.
pub struct ShoreWetness<'a> {
    pub state: &'a wgpu::TextureView,
    pub lace: &'a wgpu::TextureView,
    /// changes when the views change (terrain rebuilds its bind group)
    pub generation: u64,
    /// per region: min xz, size, weight (as tw.sim)
    pub regions: [[f32; 4]; 2],
    pub sea_level: f32,
}

/// A texture with data, read by textureLoad only.
fn data_texture(
    device: &wgpu::Device,
    queue: &wgpu::Queue,
    label: &str,
    format: wgpu::TextureFormat,
    (w, h): (u32, u32),
    bytes_per_texel: u32,
    data: &[u8],
) -> wgpu::TextureView {
    let tex = device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format,
        usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
        view_formats: &[],
    });
    queue.write_texture(
        wgpu::TexelCopyTextureInfo { texture: &tex, mip_level: 0, origin: wgpu::Origin3d::ZERO, aspect: wgpu::TextureAspect::All },
        data,
        wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(w * bytes_per_texel), rows_per_image: Some(h) },
        wgpu::Extent3d { width: w, height: h, depth_or_array_layers: 1 },
    );
    tex.create_view(&Default::default())
}

/// TerrainGPU's placeholder until the shore field is set (1 texel, T = 1e4, no waves).
fn placeholder_shore_views(device: &wgpu::Device, queue: &wgpu::Queue) -> (wgpu::TextureView, wgpu::TextureView) {
    let t: [f32; 2] = [1e4, 1e4];
    let d: [i8; 4] = [0; 4];
    (
        data_texture(device, queue, "tw_shore_t_placeholder", wgpu::TextureFormat::Rg32Float, (1, 1), 8, bytemuck::cast_slice(&t)),
        data_texture(device, queue, "tw_shore_dir_placeholder", wgpu::TextureFormat::Rgba8Snorm, (1, 1), 4, bytemuck::cast_slice(&d)),
    )
}

fn dummy_view(device: &wgpu::Device, label: &str, format: wgpu::TextureFormat) -> wgpu::TextureView {
    device
        .create_texture(&wgpu::TextureDescriptor {
            label: Some(label),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        })
        .create_view(&Default::default())
}

pub struct Tidewater {
    fft: fft::OceanFft,
    cdlod: cdlod::Cdlod,
    surface_ubo: wgpu::Buffer,
    conform_ubo: wgpu::Buffer,
    foam_view: wgpu::TextureView,
    detail_view: wgpu::TextureView,
    smp_linear_repeat: wgpu::Sampler,
    smp_aniso_repeat: wgpu::Sampler,
    smp_linear_clamp: wgpu::Sampler,
    env_sampler: wgpu::Sampler,
    scene_view: wgpu::TextureView,
    depth_view: wgpu::TextureView,
    env_view: wgpu::TextureView,
    heightmap_view: wgpu::TextureView,
    // (OP) Whole World: the sea floor beyond the terrain heightmap's window (set_far_floor), a coarse grid of
    // world heights; its uniform is (origin x, origin z, cell, samples a side; 0 = none).
    far_floor_view: wgpu::TextureView,
    far_floor_ubo: wgpu::Buffer,
    far_floor_gen: u64,
    // ULTRA-WATER planar: the renderer's planar reflection target (a 1x1 placeholder until one is
    // lent), its (reflected view-projection, (fade, plane height, 0, 0)) and a mip-filtering clamp
    // sampler. Bound always; only the TW_PLANAR shader reads them.
    planar_view: wgpu::TextureView,
    planar_depth_view: wgpu::TextureView,
    planar_gen: u64,
    planar_ubo: wgpu::Buffer,
    smp_planar: wgpu::Sampler,
    layout: wgpu::BindGroupLayout,
    bind: wgpu::BindGroup,
    bind_dirty: bool,
    // PERF-TW-CAUSTICS-GATE: this frame's caustics are not needed (set_caustics_skip).
    caustics_skip: bool,
    // PERF-OCEAN-HIDDEN: the renderer's visible-water gate (PERF-WATER-HIDE) has replaced the
    // surface by its probe. Nothing on screen shows the waves or the caustics then, so the FFT and
    // the caustic splats are skipped; the probe draws with the last computed displacement, which
    // is what it measured before. WGR_OCEAN_HIDDEN_FFT=1 keeps them running.
    surface_hidden: bool,
    pipeline: wgpu::RenderPipeline,
    /// PERF-WATER-HIDE: see `draw_probe`.
    probe_pipeline: wgpu::RenderPipeline,
    /// SEA-RAIN variant, drawn while `raining` (None: WGR_SEA_RAIN=0).
    pipeline_rain: Option<wgpu::RenderPipeline>,
    /// PERF-WATER-DEBUG: plain and rain variants with the debug views (tw_water_pipeline).
    pipeline_debug: crate::pso_parallel::Deferred<(wgpu::RenderPipeline, Option<wgpu::RenderPipeline>)>,
    /// PERF-WATER-SSR: plain and rain variants without the screen-space march (tw_water_pipeline).
    pipeline_no_ssr: crate::pso_parallel::Deferred<(wgpu::RenderPipeline, Option<wgpu::RenderPipeline>)>,
    raining: bool,
    /// (OP, WATER-LAB) rogue wave groups and bioluminescence (lab.rs)
    lab: lab::Lab,
    trail: lab_trail::Trail,
    grid_vbuf: wgpu::Buffer,
    grid_ibuf: wgpu::Buffer,
    grid_index_count: u32,
    instance_buf: wgpu::Buffer,
    instance_count: u32,
    last_params: Option<WgrWaterParams>,
    last_time: Option<f32>,
    /// (OP) the render-paced water clock (`smooth_clock`): (smoothed time, game time, wall instant)
    clock: Option<(f64, f32, std::time::Instant)>,
    rotor: rotor_wash::RotorWash,
    detail_offset: [f32; 2],
    rotor_trace: rotor_wash::RotorTrace,
    /// RFG-191: the camera is in a lake: (level, absorption, scattering) for the underwater view,
    /// which then stands on that flat, calm surface instead of the sea's.
    lake: Option<(f32, [f32; 3], [f32; 3])>,
    gens: [u64; 4], // depth, env, scene, heightmap
    // W3a shore field
    shore_t_view: wgpu::TextureView,
    shore_dir_view: wgpu::TextureView,
    shore_grid: Option<ShoreGrid>,
    shore_stamp: Option<shore_field::FieldStamp>,
    /// PERF-SHORE-TIDE: the sea level the shore field is solved for -- the producer's level with
    /// the wave bob averaged out (see update_shore_field), and when it was last advanced.
    shore_sea: Option<(f32, std::time::Instant)>,
    shore_worker: shore_field::ShoreFieldWorker,
    terrain: Option<(Arc<[f32]>, crate::ffi::WgrTerrainParams, u64)>,
    // W3b shore simulation
    sim: shore_sim::ShoreSim,
    coast: Vec<[f32; 2]>,
    // W3d breakers
    brk: breakers::BreakersGpu,
    // stations per region slot, with what they were traced from (centre, terrain generation,
    // sea level in 0.1 m steps): a slot is re-traced only when that changes
    brk_slots: [Option<(StationKey, Arc<Vec<breakers::Station>>)>; shore_sim::K],
    // W7c: stations are traced on a worker thread (a trace is ~11 ms of CPU); recent traces are
    // kept so a key that comes back (sea level flickering over a 0.1 m step) costs nothing
    st_tx: std::sync::mpsc::Sender<(usize, StationKey, Vec<breakers::Station>)>,
    st_rx: std::sync::mpsc::Receiver<(usize, StationKey, Vec<breakers::Station>)>,
    st_pending: Vec<(usize, StationKey)>,
    st_cache: Vec<(usize, StationKey, Arc<Vec<breakers::Station>>)>,
    // W4a spray
    spray: spray::SprayGpu,
    // W5a underwater composite
    uw: underwater::TwUnderwater,
    linear: bool,
    // W5b caustics
    caustics: caustics::Caustics,
    // W6 boat wakes
    wake: wake::WakeGpu,
    wake_lanes: [[f32; 4]; wake::SLOTS * 4],
    // W6i boat bow spray
    boat_spray: boat_spray::BoatSpray,
    // W8b: splashes from the engine's water-interaction events
    impacts: impacts::Impacts,
    // W9a: the surface around the camera, as drawn (underwater composite, view side, gate)
    probe: probe::Probe,
    // (OP) the swash field around the camera, for the shorebirds (swash.rs)
    swash: swash::Swash,
    // (OP) water heights at the engine's points (boat hulls; query.rs)
    query: query::Query,
    // Swimming: the exact lanes recorded alongside each probe readback.
    probe_lanes: [f32; 4],
    // W5e: the frame's spot lights (the diver's torch is picked from them in prepare)
    spots: Vec<crate::ffi::WgrLight>,
    // W7b: prepare CPU ms: sum, max, station update max, CDLOD selection sum, frames;
    // W7c: traces started, cache hits
    prep_stats: [f32; 7],
}

impl Tidewater {
    /// RFG-191: see [`Tidewater::lake`]. Set every frame before `prepare`.
    pub fn set_lake(&mut self, lake: Option<(f32, [f32; 3], [f32; 3])>) {
        self.lake = lake;
    }

    pub fn new(
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        camera_layout: &wgpu::BindGroupLayout,
        surface_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        use wgpu::util::DeviceExt;
        // KALTSTART-001: the pipelines below do not depend on each other. With an empty pipeline
        // cache an Intel Iris Xe spent ~48 s in here one after another (docs/verification/
        // wgpu-intel-igpu-20261105.md); in parallel they compile at the same time.
        // WGR_WATER_PARALLEL_PSO=0 (or WGR_PARALLEL_PSO=0) builds them in the old order.
        let parallel = crate::pso_parallel::enabled("WATER");
        // The shore simulation needs nothing built here, so it starts first.
        let sim_init = {
            let (device, queue) = (device.clone(), queue.clone());
            crate::pso_parallel::spawn_detached(parallel, "wgr-tw-shore-sim", move || {
                shore_sim::ShoreSim::new(&device, &queue, TW_SIM_KERNEL_WGSL)
            })
        };
        let fft = fft::OceanFft::new(device);
        let cdlod = cdlod::Cdlod::default();
        let surface_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("tw_surface"),
            size: std::mem::size_of::<TwSurface>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let far_floor_view = dummy_view(device, "tw_dummy_far_floor", wgpu::TextureFormat::R32Float);
        let far_floor_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("tw_far_floor"),
            size: 16,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&far_floor_ubo, 0, bytemuck::bytes_of(&[0.0f32; 4]));
        let conform_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("tw_conform"),
            size: std::mem::size_of::<crate::terrain::TerrainConformParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(
            &conform_ubo,
            0,
            bytemuck::bytes_of(&<crate::terrain::TerrainConformParams as bytemuck::Zeroable>::zeroed()),
        );
        let foam_view = textures::create_foam_texture(device, queue);
        let detail_view = textures::create_sea_detail(device, queue);
        let smp_linear_repeat = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("tw_linear_repeat"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::Repeat,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let smp_aniso_repeat = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("tw_aniso4_repeat"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::Repeat,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            anisotropy_clamp: 4,
            ..Default::default()
        });
        let smp_linear_clamp = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("tw_linear_clamp"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let env_sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("tw_env"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let planar_ubo = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("tw_planar"),
            size: 96,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        queue.write_buffer(&planar_ubo, 0, bytemuck::bytes_of(&[0.0f32; 24]));
        let smp_planar = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("tw_planar"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            mipmap_filter: wgpu::MipmapFilterMode::Linear,
            ..Default::default()
        });
        let planar_view = dummy_view(device, "tw_dummy_planar", wgpu::TextureFormat::Rgba16Float);
        let planar_depth_view = dummy_view(device, "tw_dummy_planar_depth", wgpu::TextureFormat::Depth32Float);
        let scene_view = dummy_view(device, "tw_dummy_scene", wgpu::TextureFormat::Rgba16Float);
        let depth_view = dummy_view(device, "tw_dummy_depth", wgpu::TextureFormat::Depth32Float);
        let env_view = dummy_view(device, "tw_dummy_env", wgpu::TextureFormat::Rgba16Float);
        let heightmap_view = dummy_view(device, "tw_dummy_heightmap", wgpu::TextureFormat::R32Float);
        let (shore_t_view, shore_dir_view) = placeholder_shore_views(device, queue);

        let vf = wgpu::ShaderStages::VERTEX_FRAGMENT;
        let uniform = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vf,
            ty: wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Uniform,
                has_dynamic_offset: false,
                min_binding_size: None,
            },
            count: None,
        };
        let tex = |binding, dim, sample_type| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vf,
            ty: wgpu::BindingType::Texture { sample_type, view_dimension: dim, multisampled: false },
            count: None,
        };
        let smp = |binding| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vf,
            ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
            count: None,
        };
        use wgpu::TextureSampleType as S;
        use wgpu::TextureViewDimension as D;
        let flt = S::Float { filterable: true };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("tw_group1"),
            entries: &[
                uniform(0),
                uniform(1),
                tex(2, D::D2Array, flt),
                tex(3, D::D2Array, flt),
                smp(4),
                smp(5),
                tex(6, D::D2, flt),
                tex(7, D::D2, flt),
                tex(8, D::D2, flt),
                tex(9, D::D2, S::Depth),
                smp(10),
                tex(11, D::D2, flt),
                smp(12),
                tex(13, D::D2, S::Float { filterable: false }),
                uniform(14),
                tex(15, D::D2, S::Float { filterable: false }),
                tex(16, D::D2, flt),
                tex(17, D::D2Array, flt),
                tex(18, D::D2, flt),
                wgpu::BindGroupLayoutEntry {
                    binding: 19,
                    visibility: vf,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // W4a spray: the block, the ring (tw_spray.wgsl), the sprite texture
                uniform(20),
                wgpu::BindGroupLayoutEntry {
                    binding: 21,
                    visibility: vf,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                tex(22, D::D2, flt),
                // W5b caustics: fine, broad
                tex(23, D::D2, flt),
                tex(24, D::D2, flt),
                // W6 wakes: display (h, slopes, foam), near-field template, aeration
                tex(25, D::D2Array, flt),
                tex(26, D::D2Array, flt),
                tex(27, D::D2Array, flt),
                // (OP) Whole World: the sea floor beyond the heightmap's window, and its placement
                tex(28, D::D2, S::Float { filterable: false }),
                uniform(29),
                // TW-FOAM2: the FFT foam buffer (persistent, then active breaking)
                wgpu::BindGroupLayoutEntry {
                    binding: 30,
                    visibility: vf,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: true },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // ULTRA-WATER planar: the reflection target, its matrix + fade, its sampler
                tex(31, D::D2, flt),
                uniform(32),
                smp(33),
                tex(34, D::D2, S::Depth),
                // (OP, WATER-LAB) the long-lived wake (lab_trail.rs)
                tex(35, D::D2, S::Float { filterable: false }),
            ],
        });

        let mut composer = crate::shaders::build_composer();
        let shader = crate::shaders::make_module(
            device,
            &mut composer,
            "tw_water_shader",
            TW_WATER_WGSL,
            "water_tw/tw_water.wgsl",
        );
        let linear = if surface_format == wgpu::TextureFormat::Rgba16Float { 1.0 } else { 0.0 };
        let pipeline_layout = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("tw_water_layout"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout)],
            immediate_size: 0,
        });
        let make_pipeline = |shader: &wgpu::ShaderModule, label: &str| {
            tw_water_pipeline(device, &pipeline_layout, shader, label, surface_format, sample_count, linear, false, true)
        };
        // PERF-WATER-DEBUG: the same two with the debug views, built the first time one is
        // selected (dev panel / WGR_TW_DEBUG); never for a player.
        let pipeline_debug = {
            let (device, pipeline_layout, shader) = (device.clone(), pipeline_layout.clone(), shader.clone());
            let sea_rain = std::env::var("WGR_SEA_RAIN").as_deref() != Ok("0");
            crate::pso_parallel::Deferred::later(move || {
                let plain = tw_water_pipeline(
                    &device, &pipeline_layout, &shader, "tw_water_pipeline_debug", surface_format, sample_count, linear, true,
                    true,
                );
                let rain = sea_rain.then(|| {
                    let mut composer = crate::shaders::build_composer();
                    let rain_shader = crate::shaders::make_module_with_defs(
                        &device,
                        &mut composer,
                        "tw_water_shader_rain_debug",
                        TW_WATER_WGSL,
                        "water_tw/tw_water.wgsl",
                        &["SEA_RAIN"],
                    );
                    tw_water_pipeline(
                        &device, &pipeline_layout, &rain_shader, "tw_water_pipeline_rain_debug", surface_format,
                        sample_count, linear, true, true,
                    )
                });
                (plain, rain)
            })
        };
        // PERF-WATER-SSR: the same two without the screen-space march, for reflections Off/Low. Built
        // on a thread the first time a frame draws the sea with SSR off; until then the variant with
        // the march draws it (it skips the march at run time).
        let pipeline_no_ssr = {
            let (device, pipeline_layout, shader) = (device.clone(), pipeline_layout.clone(), shader.clone());
            let sea_rain = std::env::var("WGR_SEA_RAIN").as_deref() != Ok("0");
            crate::pso_parallel::Deferred::later(move || {
                let plain = tw_water_pipeline(
                    &device, &pipeline_layout, &shader, "tw_water_pipeline_no_ssr", surface_format, sample_count, linear,
                    false, false,
                );
                let rain = sea_rain.then(|| {
                    let mut composer = crate::shaders::build_composer();
                    let rain_shader = crate::shaders::make_module_with_defs(
                        &device,
                        &mut composer,
                        "tw_water_shader_rain_no_ssr",
                        TW_WATER_WGSL,
                        "water_tw/tw_water.wgsl",
                        &["SEA_RAIN"],
                    );
                    tw_water_pipeline(
                        &device, &pipeline_layout, &rain_shader, "tw_water_pipeline_rain_no_ssr", surface_format,
                        sample_count, linear, false, false,
                    )
                });
                (plain, rain)
            })
        };
        // SEA-RAIN: the same material with rain drop rings and rain roughness (tw_water.wgsl SEA_RAIN),
        // drawn only while it rains; dry weather keeps the plain shader, so the rain code costs no
        // registers or occupancy there. WGR_SEA_RAIN=0 = never.
        let sea_rain = std::env::var("WGR_SEA_RAIN").as_deref() != Ok("0");
        // The rain variant composes its own module (on its thread, with its own composer: the
        // composer is not shared between threads) and then compiles like the plain one.
        let build_rain = || {
            let mut composer = crate::shaders::build_composer();
            let rain_shader = crate::shaders::make_module_with_defs(
                device,
                &mut composer,
                "tw_water_shader_rain",
                TW_WATER_WGSL,
                "water_tw/tw_water.wgsl",
                &["SEA_RAIN"],
            );
            make_pipeline(&rain_shader, "tw_water_pipeline_rain")
        };
        // PERF-WATER-HIDE: see `draw_probe`.
        let probe_pipeline = tw_water_probe_pipeline(device, &pipeline_layout, &shader, surface_format, sample_count);
        let (shader, layout) = (&shader, &layout);
        let make_pipeline = &make_pipeline;
        let (pipeline, pipeline_rain, brk, spray, uw, probe, swash, query, caustics, wake) =
            std::thread::scope(|s| {
                use crate::pso_parallel::pso_build;
                let pipeline = pso_build!(s, parallel, make_pipeline, shader, "tw_water_pipeline");
                let pipeline_rain = sea_rain.then(|| pso_build!(s, parallel, build_rain));
                let brk = pso_build!(s, parallel, || breakers::BreakersGpu::new(
                    device,
                    TW_BRK_KERNEL_WGSL,
                    camera_layout,
                    layout,
                    shader,
                    surface_format,
                    sample_count,
                    linear,
                ));
                let spray = pso_build!(s, parallel, || spray::SprayGpu::new(
                    device, queue, camera_layout, layout, shader, surface_format, sample_count, linear,
                ));
                let uw = pso_build!(s, parallel, || underwater::TwUnderwater::new(device, surface_format));
                let probe = pso_build!(s, parallel, || probe::Probe::new(device, layout, shader));
                let swash = pso_build!(s, parallel, || swash::Swash::new(device, layout, shader));
                let query = pso_build!(s, parallel, || query::Query::new(device, layout, shader));
                let caustics = pso_build!(s, parallel, || caustics::Caustics::new(device));
                let wake = pso_build!(s, parallel, || wake::WakeGpu::new(device, TW_WAKE_KERNEL_WGSL));
                (
                    pipeline.get(),
                    pipeline_rain.map(|p| p.get()),
                    brk.get(),
                    spray.get(),
                    uw.get(),
                    probe.get(),
                    swash.get(),
                    query.get(),
                    caustics.get(),
                    wake.get(),
                )
            });
        let layout = layout.clone();
        let sim = crate::pso_parallel::join_or(sim_init, || {
            shore_sim::ShoreSim::new(device, queue, TW_SIM_KERNEL_WGSL)
        });

        let (verts, indices) = cdlod::grid_mesh();
        let grid_vbuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("tw_grid_vertices"),
            contents: bytemuck::cast_slice(&verts),
            usage: wgpu::BufferUsages::VERTEX,
        });
        let grid_ibuf = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
            label: Some("tw_grid_indices"),
            contents: bytemuck::cast_slice(&indices),
            usage: wgpu::BufferUsages::INDEX,
        });
        let instance_buf = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("tw_nodes"),
            size: (cdlod::MAX_INSTANCES * 16) as u64,
            usage: wgpu::BufferUsages::VERTEX | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });

        let (st_tx, st_rx) = std::sync::mpsc::channel();
        let mut me = Self {
            bind: device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("tw_group1_placeholder"),
                layout: &device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                    label: Some("tw_empty"),
                    entries: &[],
                }),
                entries: &[],
            }),
            fft,
            cdlod,
            surface_ubo,
            conform_ubo,
            foam_view,
            detail_view,
            smp_linear_repeat,
            smp_aniso_repeat,
            smp_linear_clamp,
            env_sampler,
            scene_view,
            depth_view,
            env_view,
            heightmap_view,
            far_floor_view,
            far_floor_ubo,
            far_floor_gen: 0,
            planar_view,
            planar_depth_view,
            planar_gen: u64::MAX,
            planar_ubo,
            smp_planar,
            layout,
            bind_dirty: true,
            caustics_skip: false,
            surface_hidden: false,
            probe_pipeline,
            pipeline,
            pipeline_rain,
            pipeline_debug,
            pipeline_no_ssr,
            raining: false,
            lab: lab::Lab::default(),
            trail: lab_trail::Trail::new(device),
            grid_vbuf,
            grid_ibuf,
            grid_index_count: indices.len() as u32,
            instance_buf,
            instance_count: 0,
            last_params: None,
            last_time: None,
            clock: None,
            rotor: Default::default(),
            detail_offset: [0.0; 2],
            rotor_trace: Default::default(),
            lake: None,
            gens: [u64::MAX; 4],
            shore_t_view,
            shore_dir_view,
            shore_grid: None,
            shore_stamp: None,
            shore_sea: None,
            shore_worker: Default::default(),
            terrain: None,
            sim,
            coast: Vec::new(),
            brk,
            brk_slots: [const { None }; shore_sim::K],
            st_tx,
            st_rx,
            st_pending: Vec::new(),
            st_cache: Vec::new(),
            spots: Vec::new(),
            impacts: Default::default(),
            probe,
            swash,
            query,
            probe_lanes: [0.0; 4],
            spray,
            uw,
            linear: linear > 0.5,
            caustics,
            wake,
            wake_lanes: [[0.0; 4]; wake::SLOTS * 4],
            boat_spray: Default::default(),
            prep_stats: [0.0; 7],
        };
        me.rebuild_bind(device);
        me
    }

    fn rebuild_bind(&mut self, device: &wgpu::Device) {
        use wgpu::BindingResource as R;
        self.bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("tw_group1"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.fft.params_buffer().as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: self.surface_ubo.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: R::TextureView(self.fft.displacement_view()) },
                wgpu::BindGroupEntry { binding: 3, resource: R::TextureView(self.fft.derivatives_view()) },
                wgpu::BindGroupEntry { binding: 4, resource: R::Sampler(&self.smp_linear_repeat) },
                wgpu::BindGroupEntry { binding: 5, resource: R::Sampler(&self.smp_aniso_repeat) },
                wgpu::BindGroupEntry { binding: 6, resource: R::TextureView(&self.foam_view) },
                wgpu::BindGroupEntry { binding: 7, resource: R::TextureView(&self.detail_view) },
                wgpu::BindGroupEntry { binding: 8, resource: R::TextureView(&self.scene_view) },
                wgpu::BindGroupEntry { binding: 9, resource: R::TextureView(&self.depth_view) },
                wgpu::BindGroupEntry { binding: 10, resource: R::Sampler(&self.smp_linear_clamp) },
                wgpu::BindGroupEntry { binding: 11, resource: R::TextureView(&self.env_view) },
                wgpu::BindGroupEntry { binding: 12, resource: R::Sampler(&self.env_sampler) },
                wgpu::BindGroupEntry { binding: 13, resource: R::TextureView(&self.heightmap_view) },
                wgpu::BindGroupEntry { binding: 14, resource: self.conform_ubo.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 15, resource: R::TextureView(&self.shore_t_view) },
                wgpu::BindGroupEntry { binding: 16, resource: R::TextureView(&self.shore_dir_view) },
                wgpu::BindGroupEntry { binding: 17, resource: R::TextureView(self.sim.state_view()) },
                wgpu::BindGroupEntry { binding: 18, resource: R::TextureView(&self.sim.lace_view) },
                wgpu::BindGroupEntry { binding: 19, resource: self.brk.crest_buffer().as_entire_binding() },
                wgpu::BindGroupEntry { binding: 20, resource: self.spray.params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 21, resource: self.spray.ring.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 22, resource: R::TextureView(&self.spray.tex_view) },
                wgpu::BindGroupEntry { binding: 23, resource: R::TextureView(self.caustics.fine_view()) },
                wgpu::BindGroupEntry { binding: 24, resource: R::TextureView(self.caustics.broad_view()) },
                wgpu::BindGroupEntry { binding: 25, resource: R::TextureView(self.wake.display_view()) },
                wgpu::BindGroupEntry { binding: 26, resource: R::TextureView(self.wake.near_view()) },
                wgpu::BindGroupEntry { binding: 27, resource: R::TextureView(self.wake.aer_view()) },
                wgpu::BindGroupEntry { binding: 28, resource: R::TextureView(&self.far_floor_view) },
                wgpu::BindGroupEntry { binding: 29, resource: self.far_floor_ubo.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 30, resource: self.fft.foam_buffer().as_entire_binding() },
                wgpu::BindGroupEntry { binding: 31, resource: R::TextureView(&self.planar_view) },
                wgpu::BindGroupEntry { binding: 32, resource: self.planar_ubo.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 33, resource: R::Sampler(&self.smp_planar) },
                wgpu::BindGroupEntry { binding: 34, resource: R::TextureView(&self.planar_depth_view) },
                wgpu::BindGroupEntry { binding: 35, resource: R::TextureView(self.trail.view()) },
            ],
        });
        self.wake.rebuild_bind(device, &self.heightmap_view, &self.conform_ubo);
        self.brk.rebuild_bind(
            device,
            &self.surface_ubo,
            &self.conform_ubo,
            &self.heightmap_view,
            &self.shore_t_view,
            &self.shore_dir_view,
            self.fft.params_buffer(),
            self.fft.displacement_view(),
            &self.smp_linear_repeat,
            &self.spray,
        );
        self.caustics.rebuild_bind(device, self.fft.derivatives_view(), &self.smp_linear_repeat);
        self.sim.rebuild_bind(
            device,
            &self.surface_ubo,
            &self.conform_ubo,
            &self.heightmap_view,
            &self.shore_t_view,
            &self.shore_dir_view,
            &self.smp_linear_repeat,
        );
        self.bind_dirty = false;
    }

    pub fn set_params(&mut self, queue: &wgpu::Queue, params: WgrWaterParams) {
        ULTRA_RUNTIME.store(ultra_bits(params.water_backend_pad[0]), std::sync::atomic::Ordering::Relaxed);
        // the shader's ULTRA-WATER lanes (TwPlanar.ultra): planar on, f90 on
        let u = ultra_water();
        let lanes = [if u.planar { 1.0f32 } else { 0.0 }, if u.f90 { 1.0 } else { 0.0 }, 0.0, 0.0];
        queue.write_buffer(&self.planar_ubo, 80, bytemuck::cast_slice(&lanes));
        self.last_params = Some(params);
    }

    pub fn ocean_level(&self) -> Option<f32> {
        self.last_params.map(|p| p.sea_level)
    }

    /// `(local surface level, water clock, eye submersion depth)`, same meaning as Current OP.
    pub fn surface_params(&self) -> Option<(f32, f32, f32)> {
        self.last_params.map(|p| {
            let level = if p.optics_params[3] > 0.0 { p.optics_params[2] } else { p.sea_level };
            (level, p.time, p.fft_control[3].max(0.0))
        })
    }

    fn set_view(&mut self, slot: usize, view_gen: u64) -> bool {
        if self.gens[slot] == view_gen {
            return false;
        }
        self.gens[slot] = view_gen;
        self.bind_dirty = true;
        true
    }

    pub fn set_depth_view(&mut self, device: &wgpu::Device, depth: &wgpu::TextureView, view_gen: u64) {
        if self.set_view(0, view_gen) {
            self.depth_view = depth.clone();
            self.rebuild_bind(device);
        }
    }

    pub fn set_env_view(&mut self, device: &wgpu::Device, env: &wgpu::TextureView, view_gen: u64) {
        if self.set_view(1, view_gen) {
            self.env_view = env.clone();
            self.rebuild_bind(device);
        }
    }

    pub fn set_scene_view(&mut self, device: &wgpu::Device, scene: &wgpu::TextureView, view_gen: u64) {
        if self.set_view(2, view_gen) {
            self.scene_view = scene.clone();
            self.rebuild_bind(device);
        }
    }

    pub fn set_heightmap(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        heightmap: &wgpu::TextureView,
        view_gen: u64,
        params: &crate::terrain::TerrainConformParams,
    ) {
        queue.write_buffer(&self.conform_ubo, 0, bytemuck::bytes_of(params));
        if self.set_view(3, view_gen) {
            self.heightmap_view = heightmap.clone();
            self.rebuild_bind(device);
        }
    }

    /// (OP) Whole World: the sea floor beyond the terrain heightmap's window -- `n` x `n` world heights from
    /// `origin` (x, z) every `cell` metres (`WaterBackend::set_far_floor`; `generation` 0 or a repeat is a no-op).
    pub fn set_far_floor(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, heights: &[f32], n: u32,
                         origin: [f32; 2], cell: f32, generation: u64) {
        if generation == self.far_floor_gen || n < 2 || heights.len() < (n * n) as usize {
            return;
        }
        self.far_floor_gen = generation;
        self.far_floor_view = data_texture(device, queue, "tw_far_floor", wgpu::TextureFormat::R32Float, (n, n), 4,
                                           bytemuck::cast_slice(&heights[..(n * n) as usize]));
        queue.write_buffer(&self.far_floor_ubo, 0, bytemuck::bytes_of(&[origin[0], origin[1], cell, n as f32]));
        self.rebuild_bind(device);
    }

    /// ULTRA-WATER planar: the renderer's planar reflection for this frame (see `Water::set_planar_view`,
    /// the same contract): the reflected camera's absolute-world view-projection and a 0..1 fade.
    pub fn set_planar_view(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, planar: &wgpu::TextureView,
                           planar_depth: &wgpu::TextureView, view_gen: u64, full_vp: [f32; 16], fade: f32) {
        let mut params = [0.0f32; 20];
        params[..16].copy_from_slice(&full_vp);
        params[16] = fade.clamp(0.0, 1.0);
        // the plane the reflected camera was mirrored about (lib.rs takes it from underwater_params)
        params[17] = self.surface_params().map_or(0.0, |p| p.0);
        params[18] = planar_blur();
        params[19] = std::env::var("WGR_TW_PLANAR_REACH").ok().and_then(|v| v.trim().parse::<f32>().ok()).unwrap_or(1.0);
        queue.write_buffer(&self.planar_ubo, 0, bytemuck::cast_slice(&params));
        if self.planar_gen != view_gen {
            self.planar_view = planar.clone();
            self.planar_depth_view = planar_depth.clone();
            self.planar_gen = view_gen;
            self.rebuild_bind(device);
        }
    }

    /// The planar pass did not run this frame: stop weighting the stale target.
    pub fn set_planar_fade(&self, queue: &wgpu::Queue, fade: f32) {
        queue.write_buffer(&self.planar_ubo, 64, bytemuck::bytes_of(&fade.clamp(0.0, 1.0)));
    }

    /// The CPU heightmap for the shore field (see `WaterBackend::set_terrain_heights`).
    pub fn set_terrain_heights(&mut self, heights: Arc<[f32]>, params: crate::ffi::WgrTerrainParams, generation: u64) {
        self.terrain = Some((heights, params, generation));
    }

    /// Ask for a new shore field when its inputs changed; install one that has finished.
    fn update_shore_field(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, p: &WgrWaterParams) {
        if let Some(field) = self.shore_worker.poll() {
            let (w, h) = (field.res_x, field.res_z);
            self.shore_t_view = data_texture(
                device, queue, "tw_shore_field_t", wgpu::TextureFormat::Rg32Float, (w, h), 8,
                bytemuck::cast_slice(&field.times),
            );
            self.shore_dir_view = data_texture(
                device, queue, "tw_shore_field_dir", wgpu::TextureFormat::Rgba8Snorm, (w, h), 4,
                bytemuck::cast_slice(&field.dirs),
            );
            self.shore_grid = Some(ShoreGrid { origin: field.origin, cell: field.cell, centre: field.centre() });
            if PrepLap::limit().is_some() {
                eprintln!("TW_SHORE_FIELD {}x{} gen={} sea={:.3} heading={:.1}", w, h, field.stamp.terrain_gen,
                          field.stamp.sea_level, field.stamp.heading_deg);
            }
            self.shore_stamp = Some(field.stamp);
            self.coast = field.coast;
            self.rebuild_bind(device);
        }
        let Some((heights, tp, generation)) = &self.terrain else { return };
        if tp.hm_width < 2 || tp.hm_height < 2 || tp.terrain_grid <= 0.0 {
            return;
        }
        // PERF-SHORE-TIDE (2026-10-20): the producer's sea level is Landscape::GetSeaLevel, the
        // tide PLUS the wave bob (_seaLevelWave). The bob swings ~0.25 m every few seconds, which
        // is exactly the field's re-solve threshold: on a Reforger flight the 2048x2048 field was
        // solved and re-uploaded 18 times in 80 s, 30-80 ms of the render thread each (the
        // largest render-side hitch left). The field describes where swell arrives over the
        // bathymetry, which follows the tide, not each wave; it now follows the level averaged
        // over ~20 s, which a tide (hours) passes through unchanged. A jump (world load, setTide)
        // snaps. WGR_TW_SHORE_RAW_SEA=1 = the instantaneous level.
        let sea_level = {
            static RAW: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
            let now = std::time::Instant::now();
            let level = match self.shore_sea {
                _ if *RAW.get_or_init(|| std::env::var("WGR_TW_SHORE_RAW_SEA").as_deref() == Ok("1")) => p.sea_level,
                Some((avg, _)) if (p.sea_level - avg).abs() > 2.0 => p.sea_level,
                Some((avg, last)) => {
                    let k = ((now - last).as_secs_f32() / 20.0).min(1.0);
                    avg + (p.sea_level - avg) * k
                }
                None => p.sea_level,
            };
            self.shore_sea = Some((level, now));
            level
        };
        let input = shore_field::ShoreFieldInput {
            heights: heights.clone(),
            hm_width: tp.hm_width,
            hm_height: tp.hm_height,
            origin: [tp.world_origin.x, tp.world_origin.y],
            grid: tp.terrain_grid,
            sea_level,
            swell_dir: swell_dir(p),
            terrain_gen: *generation,
        };
        self.shore_worker.request(input, self.shore_stamp);
    }

    /// CDLOD selection for this frame's water camera, plus the per-frame uniforms.
    /// CDLOD selection for this frame's water camera, plus the per-frame uniforms (timed, W7b).
    /// (OP) The water's animation clock, advanced by the wall time between this thread's frames and
    /// steered toward the game's presentation clock (8 % of the gap a frame; a gap past 0.25 s snaps).
    /// The game clock is interpolated on the simulation side, which runs a frame ahead of the renderer
    /// on its own pace, so the step it gave each drawn frame missed the frame's real duration by more
    /// than half on ~8 % of frames (WGR_TW_TIME_TRACE at the owner's Stratis pose) -- the waves and the
    /// curling lips jumped (owner: "the curl wave animation is not fluid ... as if frames were
    /// missing"). A clock that stops (pause) stops the water; one set from outside (load, setDate)
    /// snaps. WGR_TW_SMOOTH_CLOCK=0: the game clock as given.
    fn smooth_clock(&mut self, game: f32) -> f32 {
        static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
        if !*ON.get_or_init(|| !std::env::var("WGR_TW_SMOOTH_CLOCK").is_ok_and(|v| v.trim() == "0")) {
            return game;
        }
        let now = std::time::Instant::now();
        let t = match self.clock {
            None => game as f64,
            Some((smooth, last_game, last_wall)) => {
                let wall = (now - last_wall).as_secs_f64().min(0.1);
                let advancing = game > last_game;
                let mut s = if advancing { smooth + wall } else { smooth };
                let err = game as f64 - s;
                if err.abs() > 0.25 {
                    s = game as f64;
                } else {
                    s += err * 0.08;
                }
                s
            }
        };
        self.clock = Some((t, game, now));
        t as f32
    }

    pub fn prepare(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, camera: Option<&WgrCamera>) {
        let t0 = std::time::Instant::now();
        self.prepare_inner(device, queue, camera);
        let ms = t0.elapsed().as_secs_f32() * 1000.0;
        self.prep_stats[0] += ms;
        self.prep_stats[1] = self.prep_stats[1].max(ms);
        self.prep_stats[4] += 1.0;
    }

    fn prepare_inner(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, camera: Option<&WgrCamera>) {
        let mut lap = PrepLap::new();
        if let Some(p) = self.last_params {
            if earth_preview(&p) {
                // A rolling Earth height window has no authoritative bathymetry/coast sim.
                self.shore_grid = None;
                self.coast.clear();
            } else {
                self.update_shore_field(device, queue, &p);
            }
        }
        lap.mark("shore_field");
        let (Some(p), Some(cam)) = (self.last_params, camera) else {
            self.instance_count = 0;
            return;
        };
        // Params persist when the C++ producer stops submitting near water. Retire
        // its selection as we leave that altitude band, rather than simulating a
        // no-longer-drawn ocean during the whole trip to space.
        if earth_preview(&p) && cam.cam_pos[1] >= EARTH_SEA_CEILING {
            self.instance_count = 0;
            return;
        }
        // the water's clock, paced by this thread's own frames (see `smooth_clock`)
        let mut p = p;
        p.time = self.smooth_clock(p.time);
        if let Some(lp) = self.last_params.as_mut() {
            lp.time = p.time;
        }
        // water clock, pause-coherent like Current OP's (Glob.time)
        let dt = self.last_time.map_or(0.0, |t| (p.time - t).clamp(0.0, 0.1));
        self.last_time = Some(p.time);
        time_trace(dt);
        // SeaDetail.update: gust patterns drift downwind at ~0.7 x the wind speed
        // ShoreSim regions on the coast nearest the camera (W3b)
        if shore_sim_on(&p, self.shore_grid) {
            self.sim.update_regions(queue, &self.coast, [cam.cam_pos[0], cam.cam_pos[2]], dt);
        } else {
            self.sim.regions = [None; shore_sim::K];
        }
        lap.mark("shore_sim");
        self.brk.lips_on = p.tidewater_shore[2][3] > 0.0;
        let ts = std::time::Instant::now();
        self.update_stations(queue, p.sea_level);
        self.prep_stats[2] = self.prep_stats[2].max(ts.elapsed().as_secs_f32() * 1000.0);
        lap.mark("stations");
        // W4a: the spray lives where the breakers are (the simulated regions)
        let spray_on = (spray_on(&p) || spray_override().is_some_and(|(g, i)| g > 0.0 && i > 0.0))
            && self.sim.any_active()
            && self.brk.ns >= 2;
        self.spray.poll_stats();
        self.probe.poll();
        self.swash.poll();
        self.query.poll();
        let cp = [cam.cam_pos[0], cam.cam_pos[1], cam.cam_pos[2]];
        let (gain, intensity) = spray_override().unwrap_or((p.tidewater_fx[0], p.tidewater_fx[1]));
        // W6i: the boats' bow spray into the ring's CPU tail, and their hulls as collision bodies
        let spray_boats = boat_spray::SprayBoat::from_params(&p);
        let mut requests = Vec::new();
        if boat_spray_enabled() {
            self.boat_spray.update(&spray_boats, dt, &mut requests, spray::MAX_REQUESTS);
        }
        // W8b: shells, rockets, bombs and bullets hitting the water (the engine's events)
        self.impacts.update(dt, cp, &mut requests, spray::MAX_REQUESTS);
        let bodies: Vec<spray::Body> = spray_boats.iter().flatten().map(|b| b.body()).collect();
        self.spray.set_frame(queue, dt, p.time, cp, gain, intensity, spray_on, &requests, &bodies);
        // W6: the boats' wakes (visual only; see wake.rs)
        lap.mark("spray");
        self.wake_lanes = self.wake.update(queue, wake::WakeBoat::from_params(&p), dt, p.time, p.sea_level);
        lap.mark("wake");
        let mut inputs = FrameInputs {
            detail_offset: self.detail_offset,
            morph: &self.cdlod.morph,
            shore: self.shore_grid,
            sim: self.sim.lanes(),
            dt,
            stations: self.brk.ns,
            caustic_tiles: self.caustics.tiles,
            wake: self.wake_lanes,
            impacts: self.impacts.lanes(),
            blood: self.impacts.blood_lanes(),
            probe: probe::Probe::lanes(cp),
            cam_surface: self.probe.camera_height(),
            rotor: self.rotor,
            lab: [[0.0; 4]; 4],
        };
        // (OP, WATER-LAB) the rogue group and the night glow
        {
            let (fetch_km, hs) = match self.fft.spectrum() {
                Some(spec) => {
                    let (var_h, _) = fft::sea_stats(spec.sizes, spec.local, spec.swell, spec.depth);
                    (spec.local.fetch_km, 4.0 * var_h.max(0.0).sqrt() * p.tidewater[0][0].max(0.0))
                }
                None => (120.0, 0.0),
            };
            let b = surface_block(&p, &inputs);
            let sea = lab::SeaNow { time: p.time, wind: b.sea[2], wind_dir: [b.wind[0], b.wind[1]], fetch_km, hs };
            let fwd = [cam.shadow.cam_fwd[0], cam.shadow.cam_fwd[1], cam.shadow.cam_fwd[2]];
            let l = self.lab.lanes(sea, cp, fwd);
            // the long-lived wake: the wake boats stamp their tracks (lab_trail.rs)
            self.trail.update(queue, wake::WakeBoat::from_params(&p), p.time);
            inputs.lab = [l[0], l[1], l[2], self.trail.lane(p.time)];
        }
        let block0 = surface_block(&p, &inputs);
        self.detail_offset[0] += block0.wind[0] * block0.sea[2] * 0.7 * dt;
        self.detail_offset[1] += block0.wind[1] * block0.sea[2] * 0.7 * dt;
        inputs.detail_offset = self.detail_offset;
        let block = surface_block(&p, &inputs);
        queue.write_buffer(&self.surface_ubo, 0, bytemuck::bytes_of(&block));
        let rotor_count = (block.rotor_control[1] as usize).min(rotor_wash::SOURCES);
        if rotor_trace_enabled() && self.rotor_trace.observe(block.sea[1],block.rotor_domain,rotor_count) {
            // Exact copied private UBO lanes, not a proposal or synthetic event.
            // stderr is captured by the installed runner; no callback/ABI change.
            eprintln!("TW_ROTOR_UBO {{\"time\":{},\"phaseTime\":{},\"domain\":{:?},\"count\":{},\"sources\":{:?},\"readonly\":true}}",
                block.sea[1],block.rotor_control[0],block.rotor_domain,rotor_count,
                &block.rotor_sources[..rotor_count]);
        }

        let spec = fft::SpectrumInputs::from_params(&p);
        {
            let d = cam.sun_dir_world;
            let l = (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]).sqrt().max(1e-6);
            self.caustics.set_frame(queue, [-d[0] / l, -d[1] / l, -d[2] / l], spec.sizes);
        }
        // W5a: the underwater composite's block (used only while OP's compositor is engaged)
        {
            let glow = glow_override().unwrap_or(p.tidewater_fx[2]);
            let torch = underwater::pick_torch(&self.spots, [cam.cam_pos[0], cam.cam_pos[1], cam.cam_pos[2]]);
            let mut uwp = underwater::UwParams::new(cam, &p, self.linear, glow, spec.sizes, self.caustics.tiles, water_optics(earth_preview(&p)).0, water_optics(earth_preview(&p)).1, p.underwater_gate[0] > 0.5, torch);
            // W9a: the drawn surface around the camera (the grid is drawn in `update`, before the
            // composite reads it; until the first one exists the composite uses the FFT alone)
            uwp.probe = if self.probe.ready || !self.bind_dirty { probe::Probe::lanes(cp) } else { [0.0; 4] };
            // (OP) the open sea's daylight fades by absorption + backscatter (uwLightLeg)
            uwp.torch_shape[2] = if earth_preview(&p) { 1.0 } else { 0.0 };
            // RFG-191: under a lake the medium's surface is the lake's -- flat (no FFT, no probe of
            // the SEA's drawn grid) and its own murky water.
            if let Some((level, absorption, scattering)) = self.lake {
                uwp.scattering = [scattering[0], scattering[1], scattering[2], level];
                uwp.absorption = [absorption[0], absorption[1], absorption[2], uwp.absorption[3]];
                uwp.ocean[0] = 0.0;
                uwp.probe = [0.0; 4];
                uwp.torch_shape[2] = 0.0;
            }
            // UW-SICHT (MrDudeX, 2026-11-29): the view from INSIDE the water follows the Water tab's
            // underwater Density (WaterSettings::underwaterDensity, underwater_params.y), as the
            // legacy compositor always did. See `underwater_view_coefficients`.
            let (a, s) = underwater_view_coefficients(
                [uwp.absorption[0], uwp.absorption[1], uwp.absorption[2]],
                [uwp.scattering[0], uwp.scattering[1], uwp.scattering[2]],
                p.underwater_params[1],
            );
            uwp.absorption[..3].copy_from_slice(&a);
            uwp.scattering[..3].copy_from_slice(&s);
            self.probe_lanes = probe::Probe::lanes(cp);
            self.probe.set_camera(cp);
            self.query.prepare(queue);
            self.uw.set_frame(queue, &uwp);
        }
        lap.mark("surface+uw");
        self.fft.set_frame(queue, spec, p.tidewater[0][1], p.tidewater[0][0], p.tidewater_fx[3], p.time, dt);
        lap.mark("fft");

        let cam_pos = glam::DVec3::new(cam.cam_pos[0] as f64, cam.cam_pos[1] as f64, cam.cam_pos[2] as f64);
        let clip = glam::Mat4::from_cols_array(&cam.proj) * glam::Mat4::from_cols_array(&cam.view);
        let planes = cdlod::SidePlanes::from_clip(clip);
        let tc = std::time::Instant::now();
        // The resident height rectangle bounds source detail, not the ocean.
        // Existing CDLOD levels/node cap cover the curved sea to its horizon;
        // opaque scene depth retains land outside the near height window.
        let nodes = cdlod::Selection::new(&self.cdlod, cam_pos, p.sea_level, Some(planes))
            .displacement(p.tidewater[0][0], p.tidewater[0][1])
            .curved_earth(earth_preview(&p)).run();
        self.prep_stats[3] += tc.elapsed().as_secs_f32() * 1000.0;
        self.instance_count = nodes.len() as u32;
        if !nodes.is_empty() {
            queue.write_buffer(&self.instance_buf, 0, bytemuck::cast_slice(&nodes));
        }
        lap.mark("cdlod");
        lap.report();
    }

    /// Per-frame compute before the water draw: the FFT and its mip chain.
    pub fn update(&mut self, encoder: &mut wgpu::CommandEncoder, timers: &crate::gpu_timers::GpuTimers) {
        if self.last_params.is_some() {
            if self.last_params.as_ref().is_some_and(earth_preview) && self.instance_count == 0 { return; }
            // PERF-OCEAN-HIDDEN: no visible water -> no FFT and no caustics this frame
            let hidden_skip = self.surface_hidden && !ocean_hidden_fft();
            if !hidden_skip {
                self.fft.dispatch(encoder, timers);
            }
            // WGR_TW_EARTH_FULL=0: the whole world's sea stops after the FFT, as before 2026-10-24 (A/B).
            static EARTH_FULL: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
            if !*EARTH_FULL.get_or_init(|| std::env::var("WGR_TW_EARTH_FULL").map(|v| v.trim() != "0").unwrap_or(true))
                && self.last_params.as_ref().is_some_and(earth_preview) { return; }
            // (OP) The whole world's sea runs the rest too: without the probe and the height queries a
            // boat floated on the flat predictor while the drawn waves washed over its deck, and the
            // underwater gate had no measured surface (owner, 2026-10-24). Its shore simulation stays
            // off (no shore data there: any_active is false).
            // W5b: the caustics follow this frame's FFT (W7h: timed)
            if !self.bind_dirty && !self.caustics_skip && !hidden_skip {
                timers.begin(encoder, crate::gpu_timers::Region::TwCaustics);
                self.caustics.dispatch(encoder);
                timers.end(encoder, crate::gpu_timers::Region::TwCaustics);
            }
            // W6: the boat wakes (before the water draw reads them)
            if !self.bind_dirty {
                timers.begin(encoder, crate::gpu_timers::Region::TwWake);
                self.wake.dispatch(encoder);
                timers.end(encoder, crate::gpu_timers::Region::TwWake);
            }
            if self.sim.any_active() && !self.bind_dirty {
                timers.begin(encoder, crate::gpu_timers::Region::TwShoreSim);
                self.sim.dispatch(encoder);
                timers.end(encoder, crate::gpu_timers::Region::TwShoreSim);
                // W7h: the crest finder, the breakers' spray emitters and the spray update on their own
                timers.begin(encoder, crate::gpu_timers::Region::TwBreakers);
                self.brk.dispatch(encoder, true, self.spray.breakers_on, self.spray.on);
                self.spray.copy_stats(encoder);
                timers.end(encoder, crate::gpu_timers::Region::TwBreakers);
            } else if self.spray.on && !self.bind_dirty {
                // W6i: the boats' spray offshore, where no shore simulation runs
                timers.begin(encoder, crate::gpu_timers::Region::TwBreakers);
                self.brk.dispatch(encoder, false, false, true);
                self.spray.copy_stats(encoder);
                timers.end(encoder, crate::gpu_timers::Region::TwBreakers);
            }
            // W9a: the surface around the camera, after everything that displaces it
            if !self.bind_dirty {
                self.probe.record(encoder, &self.bind, self.probe_lanes);
                self.swash.record(encoder, &self.bind, self.probe_lanes);
                self.query.record(encoder, &self.bind);
            }
        }
    }

    /// PERF-OCEAN-HIDDEN: whether the surface is replaced by its probe this frame.
    pub fn set_surface_hidden(&mut self, hidden: bool) {
        self.surface_hidden = hidden;
    }

    /// PERF-TW-CAUSTICS-GATE: skip the caustic splats this frame (see lib.rs, where it is decided).
    pub fn set_caustics_skip(&mut self, skip: bool) {
        self.caustics_skip = skip;
    }

    /// W9a: the drawn surface's height under the camera (absolute m), read back from the probe
    /// 1-3 frames late; None until the first readback, or when it is stale.
    pub fn camera_surface_height(&self) -> Option<f32> {
        self.probe.camera_height()
    }

    /// W5a: the Water tab's underwater checkbox (the same lane as Current OP's).
    pub fn underwater_enabled(&self) -> bool {
        self.last_params.is_some_and(|p| p.underwater_gate[0] > 0.5)
    }

    /// W5a: the underwater composite (OP's backend underwater slot; see underwater.rs).
    pub fn render_underwater(
        &self,
        device: &wgpu::Device,
        encoder: &mut wgpu::CommandEncoder,
        source: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        destination: &wgpu::TextureView,
        sky_sh: &wgpu::Buffer,
    ) {
        self.uw.render(device, encoder, source, depth, destination, self.fft.displacement_view(), (self.caustics.fine_view(), self.caustics.broad_view()), &self.probe.view, sky_sh);
    }

    /// W4b: the lips' and the spray's coverage into the upscalers' history-control ("reactive")
    /// mask (R8, render size), after the engine has written its sky / water terms. `offset`: the
    /// water camera's slot in the camera group.
    pub fn draw_reactive(&self, encoder: &mut wgpu::CommandEncoder, mask: &wgpu::TextureView, camera: &wgpu::BindGroup, offset: u32) {
        if self.bind_dirty || self.last_params.is_none() || !(self.spray.on || (self.brk.ns >= 2 && self.brk.lips_on)) {
            return;
        }
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("tw_reactive_mask"),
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
        self.brk.draw_mask(&mut pass, camera, offset, &self.bind);
        self.spray.draw_mask(&mut pass, camera, offset, &self.bind);
    }

    /// W6: the wakes' slots, for the log.
    /// W8b: the engine's water-interaction events (explosions and bullets with their ammo) become
    /// splashes; the rest are Current OP's (ripples, wakes) and ignored here.
    pub fn submit_interactions(&mut self, events: &[crate::ffi::WgrWaterInteractionEvent]) {
        let sea = self.last_params.map_or(0.0, |p| p.sea_level);
        self.impacts.submit(events, sea);
        let frozen = self.rotor_frozen();
        self.rotor.submit_frame(events.iter().map(|e| [e.position_radius,e.velocity_kind,
            e.time_life_foam_mass,e.direction_depth_flags]),frozen,rotor_wash_enabled());
    }

    fn rotor_frozen(&self) -> bool {
        self.last_params.is_some_and(|p| p.fft_control[2].to_bits() & (1 << 1) != 0)
    }

    // Called before events even when their count is zero: a stopped engine
    // cannot retain the preceding frame's rotor descriptor.
    pub fn set_interaction_params(&mut self, p: crate::ffi::WgrWaterInteractionParams) {
        let frozen = self.rotor_frozen();
        self.rotor.frame(p.domain,p.misc[1],frozen,rotor_wash_enabled());
    }

    /// W5e: this frame's lights; the spot lights are kept for the diver's torch (picked in
    /// `prepare`, where the water camera is known).
    pub fn set_lights(&mut self, lights: &[crate::ffi::WgrLight]) {
        self.spots.clear();
        self.spots.extend(lights.iter().filter(|l| l.dir[3] > 0.5).take(32).copied());
    }

    /// W6j.1: the bow-spray diagnostics windows since the last call, one line each (drained).
    pub fn take_spray_diag(&mut self) -> Vec<String> {
        self.boat_spray
            .history
            .drain(..)
            .map(|(t, id, d)| {
                let n = d.frames.max(1) as f32;
                format!(
                    "TW spray diag t {t:.2} boat {id}: drops {:.1} mist {:.1} lig {:.1} white {:.1} sheet {:.1} /frame; burst {:.2} impact {:.2}; stem depth {:.2}..{:.2} rate {:.2}; origin-sea {:.2} draft {:.2} fb {:.2}",
                    d.kinds[0] as f32 / n,
                    d.kinds[1] as f32 / n,
                    d.kinds[2] as f32 / n,
                    d.kinds[3] as f32 / n,
                    d.kinds[4] as f32 / n,
                    d.burst_max,
                    d.imp_sum / n,
                    d.stem_depth[0],
                    d.stem_depth[1],
                    d.rate_max,
                    d.pose[0],
                    d.pose[1],
                    d.pose[2]
                )
            })
            .collect()
    }

    pub fn wake_stats(&self) -> String {
        let (particles, requests) = self.boat_spray.stats;
        let mut diag = String::new();
        for (id, d) in self.boat_spray.diag.iter().flatten() {
            let n = d.frames.max(1) as f32;
            diag += &format!(
                " | spray diag boat {id}: {} frames, per frame drops {:.1} mist {:.1} lig {:.1} white {:.1} sheet {:.1}; burst max {:.2}, impact share {:.2}; stem depth {:.2}..{:.2} m, rate max {:.2} m/s; origin-sea {:.2} draft {:.2} freeboard {:.2} up.y {:.3}",
                d.frames,
                d.kinds[0] as f32 / n,
                d.kinds[1] as f32 / n,
                d.kinds[2] as f32 / n,
                d.kinds[3] as f32 / n,
                d.kinds[4] as f32 / n,
                d.burst_max,
                d.imp_sum / n,
                d.stem_depth[0],
                d.stem_depth[1],
                d.rate_max,
                d.pose[0],
                d.pose[1],
                d.pose[2],
                d.pose[3]
            );
        }
        format!(
            "{}; bow spray: {particles} particles in {requests} requests last frame, spray on {}{diag}; (W8b) water impacts: {} received, {} emitting, {} particles last frame",
            self.wake.stats(),
            self.spray.on,
            self.impacts.received,
            self.impacts.active(),
            self.impacts.particles
        )
    }

    /// W7b: the CPU cost of `prepare` since the last call (mean / max ms, the largest shore
    /// station re-trace, the CDLOD selection mean), then reset.
    pub fn take_prepare_stats(&mut self) -> String {
        let n = self.prep_stats[4].max(1.0);
        let s = format!(
            "TW prepare CPU ms: mean {:.3} max {:.3} over {} frames | station update max {:.3} ({} traces on the worker, {} from cache) | CDLOD selection mean {:.3} | (W7h) last frame: {} CDLOD nodes, {} triangles (grid {}), {} simulated shore regions",
            self.prep_stats[0] / n,
            self.prep_stats[1],
            self.prep_stats[4] as u32,
            self.prep_stats[2],
            self.prep_stats[5] as u32,
            self.prep_stats[6] as u32,
            self.prep_stats[3] / n,
            self.instance_count,
            self.submitted_triangles(),
            cdlod::grid(),
            self.sim.regions.iter().flatten().count()
        );
        // (OP) where the shore simulation runs: outside these the beach has no swash wetness
        let regions: Vec<String> = self.sim.regions.iter().flatten()
            .map(|r| format!("{:.0},{:.0} (w {:.2})", r.centre[0], r.centre[1], r.weight())).collect();
        let s = format!("{s} at [{}]", regions.join("; "));
        self.prep_stats = [0.0; 7];
        // W7j: where the shore field found coast (16 samples), to pick a second coast for captures
        let n = self.coast.len();
        let samples: Vec<String> = (0..16.min(n)).map(|i| {
            let c = self.coast[i * n / 16.min(n).max(1)];
            format!("{:.0},{:.0}", c[0], c[1])
        }).collect();
        // W9c: the sea state the FFT draws, and W9a: the probe's surface under the camera
        let sea = match (self.last_params, self.fft.spectrum()) {
            (Some(p), Some(spec)) => {
                let (var_h, mss) = fft::sea_stats(spec.sizes, spec.local, spec.swell, spec.depth);
                format!(
                    " | (W9c) sea: wind {:.1} m/s fetch {:.0} km, Hs {:.2} m (x amplitude {:.2}), rms slope {:.3}, foam bias {:.3} decay {:.3} | (W9a) surface under the camera {}",
                    spec.local.wind_speed,
                    spec.local.fetch_km,
                    4.0 * var_h.max(0.0).sqrt() * p.tidewater[0][0],
                    p.tidewater[0][0],
                    mss.max(0.0).sqrt(),
                    spec.foam_bias,
                    spec.foam_decay,
                    self.probe.camera_height().map_or("none".to_string(), |h| format!("{h:.2} m (sea {:.2}, read {} frames ago)", p.sea_level, self.probe.age))
                )
            }
            _ => String::new(),
        };
        // (OP, WATER-LAB) the rogue group under way: height (m), metres past its aim point
        let lab = self.lab.diag.map_or(String::new(), |(h, away)| format!(" | (WATER-LAB) rogue {h:.1} m at {away:.0} m"));
        format!("{s} | coast blocks {n}: {}{sea}{lab}", samples.join(" "))
    }

    /// Spray diagnostics for the log: on this frame, stations, and the latest readback.
    pub fn spray_stats(&self) -> (bool, u32, Option<spray::SprayStats>) {
        (self.spray.on, self.brk.ns, self.spray.stats)
    }

    /// PERF-TERRAIN-DEEP-SEA: (depth below the sea level, sea level) beyond which the sea floor is
    /// hidden by this sea's water, or None (off, or no water parameters yet). See `deep_sea_cut`.
    pub fn deep_sea_cut(&self) -> Option<(f32, f32)> {
        if !deep_sea_enabled() {
            return None;
        }
        let p = self.last_params?;
        let (absorption, scattering) = water_optics(earth_preview(&p));
        Some((deep_sea_cut(absorption, scattering)?, p.sea_level))
    }

    /// What OP's terrain needs for Tidewater's wet sand (None: keep OP's own coast wet band).
    pub fn shore_wetness(&self) -> Option<ShoreWetness<'_>> {
        let p = self.last_params?;
        if !shore_sim_on(&p, self.shore_grid) {
            return None;
        }
        Some(ShoreWetness {
            state: self.sim.state_view(),
            lace: &self.sim.lace_view,
            generation: self.sim.generation,
            regions: self.sim.lanes(),
            sea_level: p.sea_level,
        })
    }

    /// SEA-RAIN: the effective liquid rain this frame (the shared ground-weather lane); any rain
    /// selects the sea's rain variant.
    pub fn set_rain(&mut self, rain: f32) {
        self.raining = rain > 0.0;
    }

    /// (OP, WATER-LAB) the sky's night factor (0 day .. 1 night), for the bioluminescence.
    pub fn set_night(&mut self, night: f32) {
        self.lab.set_night(night);
    }

    /// PERF-WATER-DEBUG / PERF-WATER-SSR: build the debug-view and no-SSR variants now (tests).
    #[cfg(test)]
    pub(crate) fn build_debug_pipelines(&self) {
        let _ = self.pipeline_debug.get();
        let _ = self.pipeline_no_ssr.get();
    }

    /// PERF-WATER-SSR: the sea's SSR is on this frame (the value surface_block puts into material1.y).
    fn ssr_wanted(&self) -> bool {
        self.last_params
            .as_ref()
            .is_none_or(|p| water_ssr(p.tidewater[1][2], crate::sky::env_prefilter::level()) > 0.5)
    }

    /// PERF-WATER-DEBUG: a debug view is selected (dev panel tidewater[3][3] or WGR_TW_DEBUG), the
    /// value surface_block puts into material1.z.
    fn debug_view_selected(&self) -> bool {
        self.last_params.as_ref().is_some_and(|p| debug_view_override().unwrap_or(p.tidewater[3][3]) >= 0.5)
    }

    pub fn draw(&self, pass: &mut wgpu::RenderPass<'_>, camera: &wgpu::BindGroup, offset: u32) {
        if self.instance_count == 0 || self.bind_dirty {
            return;
        }
        fn pick(set: &(wgpu::RenderPipeline, Option<wgpu::RenderPipeline>), raining: bool) -> &wgpu::RenderPipeline {
            match &set.1 {
                Some(rain) if raining => rain,
                _ => &set.0,
            }
        }
        let no_ssr = !self.debug_view_selected() && !self.ssr_wanted();
        if no_ssr {
            self.pipeline_no_ssr.start("tw-water-no-ssr");
        }
        let pipeline = if self.debug_view_selected() {
            pick(self.pipeline_debug.get(), self.raining)
        } else if no_ssr && self.pipeline_no_ssr.is_ready() {
            pick(self.pipeline_no_ssr.get(), self.raining)
        } else {
            match &self.pipeline_rain {
                Some(rain) if self.raining => rain,
                _ => &self.pipeline,
            }
        };
        pass.set_pipeline(pipeline);
        pass.set_bind_group(0, camera, &[offset]);
        pass.set_bind_group(1, &self.bind, &[]);
        pass.set_vertex_buffer(0, self.grid_vbuf.slice(..));
        pass.set_vertex_buffer(1, self.instance_buf.slice(..));
        pass.set_index_buffer(self.grid_ibuf.slice(..), wgpu::IndexFormat::Uint32);
        pass.draw_indexed(0..self.grid_index_count, 0, 0..self.instance_count);
        // the breaker lips over the surface (Tidewater: the transparent pass after the water)
        self.brk.draw(pass, camera, offset, &self.bind);
        // (the spray over both -- Tidewater: renderOrder 20, after the lips -- is `draw_spray`)
        if spray_early() {
            self.spray.draw(pass, camera, offset, &self.bind);
        }
    }

    /// PERF-WATER-HIDE: the surface's footprint only -- same nodes, same vertex stage, depth-tested
    /// like the surface, colour write-masked off. Drawn instead of `draw` while the occlusion query
    /// around the water pass has counted (almost) no visible sample for a while: on an inland view
    /// the CDLOD sea under the land cost ~5 ms of fragment work for nothing. The query keeps
    /// measuring this probe, so the first result with visible samples brings the real surface back.
    /// Spray is drawn here when WGR_TW_SPRAY_EARLY=1, as in `draw`.
    pub fn draw_probe(&self, pass: &mut wgpu::RenderPass<'_>, camera: &wgpu::BindGroup, offset: u32) {
        if self.instance_count == 0 || self.bind_dirty {
            return;
        }
        pass.set_pipeline(&self.probe_pipeline);
        pass.set_bind_group(0, camera, &[offset]);
        pass.set_bind_group(1, &self.bind, &[]);
        pass.set_vertex_buffer(0, self.grid_vbuf.slice(..));
        pass.set_vertex_buffer(1, self.instance_buf.slice(..));
        pass.set_index_buffer(self.grid_ibuf.slice(..), wgpu::IndexFormat::Uint32);
        pass.draw_indexed(0..self.grid_index_count, 0, 0..self.instance_count);
        if spray_early() {
            self.spray.draw(pass, camera, offset, &self.bind);
        }
    }

    /// W12a: the spray sprites (breakers, bow spray, the water explosions' plumes), recorded by
    /// the renderer after the cloud, god-ray and smoke composites, with the other transparents.
    /// Drawn inside the water pass they came before the cloud composite, whose march stops at the
    /// scene depth: sprites write none, so wherever a plume stood against the sky the clouds
    /// behind it were painted over it (owner: "water explosions have the clouds clip through them
    /// when looked at from an angle"). The engine's own order is the same: clouds are background.
    pub fn draw_spray(&self, pass: &mut wgpu::RenderPass<'_>, camera: &wgpu::BindGroup, offset: u32) {
        if !self.has_spray_pass() {
            return;
        }
        self.spray.draw(pass, camera, offset, &self.bind);
    }

    pub fn has_spray_pass(&self) -> bool {
        self.spray.on && !self.bind_dirty && !spray_early()
    }

    /// Shoreline stations for the breakers, traced per simulated region when the region, the
    /// terrain or the sea level changes (W3d); the others are kept. W7c: the trace runs on a
    /// worker thread and lands a frame or two later (a new region starts its 3 s warm-up
    /// anyway); recent traces are reused from a small cache.
    fn update_stations(&mut self, queue: &wgpu::Queue, sea_level: f32) {
        let Some((heights, tp, generation)) = &self.terrain else {
            if self.brk.ns != 0 {
                self.brk.set_stations(queue, &[]);
            }
            self.brk_slots = [const { None }; shore_sim::K];
            return;
        };
        if tp.hm_width < 2 || tp.hm_height < 2 || tp.terrain_grid <= 0.0 {
            return;
        }
        let sea_q = (sea_level / 0.1).round() as i32;
        let mut changed = false;
        // finished traces: into the cache, and into their slot if it still wants that key
        while let Ok((i, k, st)) = self.st_rx.try_recv() {
            self.st_pending.retain(|p| !(p.0 == i && p.1 == k));
            let st = Arc::new(st);
            self.st_cache.retain(|c| !(c.0 == i && c.1 == k));
            self.st_cache.push((i, k, st.clone()));
            if self.st_cache.len() > STATION_CACHE {
                self.st_cache.remove(0);
            }
            if self.sim.regions[i].map(|r| (r.centre, *generation, sea_q)) == Some(k) {
                self.brk_slots[i] = Some((k, st));
                changed = true;
            }
        }
        for (i, r) in self.sim.regions.iter().enumerate() {
            let key = r.map(|r| (r.centre, *generation, sea_q));
            let have = self.brk_slots[i].as_ref().map(|s| s.0);
            if key == have {
                continue;
            }
            let Some(k) = key else {
                self.brk_slots[i] = None;
                changed = true;
                continue;
            };
            if let Some(c) = self.st_cache.iter().find(|c| c.0 == i && c.1 == k) {
                self.brk_slots[i] = Some((k, c.2.clone()));
                self.prep_stats[6] += 1.0;
                changed = true;
                continue;
            }
            // until the trace lands the slot has no stations (not the old region's)
            if self.brk_slots[i].is_some() {
                self.brk_slots[i] = None;
                changed = true;
            }
            if self.st_pending.iter().any(|p| p.0 == i && p.1 == k) {
                continue;
            }
            self.st_pending.push((i, k));
            self.prep_stats[5] += 1.0;
            let inp = shore_field::ShoreFieldInput {
                heights: heights.clone(),
                hm_width: tp.hm_width,
                hm_height: tp.hm_height,
                origin: [tp.world_origin.x, tp.world_origin.y],
                grid: tp.terrain_grid,
                sea_level,
                swell_dir: [1.0, 0.0],
                terrain_gen: *generation,
            };
            let tx = self.st_tx.clone();
            let job = move || {
                let h = |x: f32, z: f32| shore_field::height_at(&inp, x, z);
                let min = [k.0[0] - shore_sim::SIZE * 0.5, k.0[1] - shore_sim::SIZE * 0.5];
                // runs are numbered per slot (512 apart), so no lip joins two regions
                let st = breakers::trace_stations(&h, min, shore_sim::SIZE, inp.sea_level, i as u32 * 512);
                // a closed receiver (backend switched away) just drops the result
                let _ = tx.send((i, k, st));
            };
            if std::thread::Builder::new().name("tw-stations".into()).spawn(job).is_err() {
                // no thread: forget it, the next frame asks again
                self.st_pending.retain(|p| !(p.0 == i && p.1 == k));
            }
        }
        if changed {
            let all: Vec<breakers::Station> = self.brk_slots.iter().flatten().flat_map(|s| s.1.iter().copied()).collect();
            self.brk.set_stations(queue, &all);
        }
    }


    /// Triangles submitted by the last draw (for the §7 harness; W7h: in the prepare stats line).
    pub fn submitted_triangles(&self) -> u64 {
        self.instance_count as u64 * (self.grid_index_count as u64 / 3)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn water_ssr_follows_the_reflections_row() {
        for level in 0..=4u32 {
            assert_eq!(water_ssr(1.0, level), if level >= 2 { 1.0 } else { 0.0 }, "level {level}");
            assert_eq!(water_ssr(0.0, level), 0.0, "dev panel off, level {level}");
        }
    }

    #[test]
    fn deep_sea_cut_hides_only_what_the_clearest_channel_cannot_show() {
        for (name, (a, s)) in [("temperate", water_optics(false)), ("open ocean", water_optics(true)),
                               ("tropical", (TROPICAL_ABSORPTION, TROPICAL_SCATTERING))] {
            let cut = deep_sea_cut(a, s).unwrap();
            let sigma_min = (0..3).map(|i| a[i] + s[i]).fold(f32::INFINITY, f32::min);
            // both extinction legs at the cut depth less the trough margin: at most 1e-5 gets through
            let through = (-2.0 * sigma_min * (cut - DEEP_SEA_TROUGH_MARGIN)).exp();
            assert!(through <= 1.0001e-5, "{name}: {through}");
            // and every channel is attenuated at least that much
            for i in 0..3 {
                assert!((-2.0 * (a[i] + s[i]) * (cut - DEEP_SEA_TROUGH_MARGIN)).exp() <= 1.0001e-5, "{name} {i}");
            }
            // the off-map sea floor (sea level - 200 m) is always below the cut
            assert!(cut < 200.0, "{name}: {cut}");
        }
        let temperate = deep_sea_cut(TEMPERATE_ABSORPTION, TEMPERATE_SCATTERING).unwrap();
        assert!((temperate - 51.1).abs() < 0.5, "{temperate}");
        let ocean = deep_sea_cut(OPEN_OCEAN_ABSORPTION, OPEN_OCEAN_SCATTERING).unwrap();
        assert!((ocean - 114.7).abs() < 0.5, "{ocean}");
        assert_eq!(deep_sea_cut([0.0; 3], [0.0; 3]), None);
        assert_eq!(deep_sea_cut([f32::NAN; 3], [0.0; 3]), None);
    }

    #[test]
    fn earth_marker_does_not_change_native_water() {
        let mut p = <WgrWaterParams as bytemuck::Zeroable>::zeroed();
        assert!(!earth_preview(&p));
        p.flow_direction_speed[3] = -1.0;
        assert!(earth_preview(&p));
    }

    #[test]
    fn surface_block_layout_matches_the_wgsl() {
        assert_eq!(std::mem::offset_of!(TwSurface, shore0), 128);
        assert_eq!(std::mem::offset_of!(TwSurface, shore_grid), 176);
        assert_eq!(std::mem::offset_of!(TwSurface, sim), 192);
        assert_eq!(std::mem::offset_of!(TwSurface, sim_p1), 240);
        assert_eq!(std::mem::offset_of!(TwSurface, brk), 256);
        assert_eq!(std::mem::offset_of!(TwSurface, morph), 272);
        // W6: the wake readers' lanes after the CDLOD morph table
        assert_eq!(std::mem::offset_of!(TwSurface, wake), 528);
        assert_eq!(std::mem::offset_of!(TwSurface, impacts), 656);
        // W9a: the probe grid last
        assert_eq!(std::mem::offset_of!(TwSurface, probe), 784);
        assert_eq!(std::mem::offset_of!(TwSurface, rotor_domain), 800);
        assert_eq!(std::mem::offset_of!(TwSurface, rotor_control), 816);
        assert_eq!(std::mem::offset_of!(TwSurface, rotor_sources), 832);
        assert_eq!(std::mem::offset_of!(TwSurface, hulls), 960);
        assert_eq!(std::mem::offset_of!(TwSurface, blood), 1088);
        assert_eq!(std::mem::offset_of!(TwSurface, look), 1344);
        // WASSER-ZONEN: the dry zones last, after the lab lanes
        assert_eq!(std::mem::offset_of!(TwSurface, zones), 1424);
        assert_eq!(std::mem::size_of::<TwSurface>(), 1680);
    }

    #[test]
    fn dry_zone_lanes_pass_whole_valid_boxes_only() {
        let mut p = <WgrWaterParams as bytemuck::Zeroable>::zeroed();
        // nothing sent: nothing masked
        assert!(zone_lanes(&p).iter().flatten().all(|v| *v == 0.0));
        // slot 0: a box; slot 1: no volume; slot 2: a NaN
        p.water_zones[0] = [100.0, -3.0, 200.0, 5.0];
        p.water_zones[1] = [10.0, 15.0, 1.0, 0.0];
        p.water_zones[2] = [0.0, 0.0, 0.0, 5.0];
        p.water_zones[3] = [0.0, 15.0, 1.0, 0.0];
        p.water_zones[4] = [f32::NAN, 0.0, 0.0, 5.0];
        p.water_zones[5] = [10.0, 15.0, 1.0, 0.0];
        let z = zone_lanes(&p);
        assert_eq!(z[0], [100.0, -3.0, 200.0, 5.0]);
        assert_eq!(z[1], [10.0, 15.0, 1.0, 0.0]);
        assert!(z[2..].iter().flatten().all(|v| *v == 0.0));
    }

    #[test]
    fn shore_waves_are_off_until_a_field_exists_and_follow_the_swell() {
        let mut p = <WgrWaterParams as bytemuck::Zeroable>::zeroed();
        p.tidewater = DEFAULT_PARAMS;
        p.tidewater_shore = DEFAULT_SHORE_PARAMS;
        let (s0, s1, _, _) = shore_lanes(&p, None);
        assert_eq!(s1[3], 0.0);
        assert_eq!(s0[0], 9.0);
        assert!((s0[1] - 0.34).abs() < 1e-6);
        let g = ShoreGrid { origin: [1.0, 2.0], cell: 4.0, centre: [3.0, 4.0] };
        let (_, s1, s2, sg) = shore_lanes(&p, Some(g));
        assert_eq!(s1[3], 1.0);
        assert_eq!([s2[2], s2[3]], [3.0, 4.0]);
        assert!((s2[1] - 5.0f32.to_radians()).abs() < 1e-6); // swell heading for the along-shore axis
        assert_eq!(sg, [1.0, 2.0, 4.0, 0.0]);
        p.tidewater[0][2] = 0.96; // twice the default swell
        let (s0, _, _, _) = shore_lanes(&p, Some(g));
        assert!((s0[1] - 0.68).abs() < 1e-5);
        p.tidewater_shore[0][0] = 0.0; // switched off in the Water tab
        let (_, s1, _, _) = shore_lanes(&p, Some(g));
        assert_eq!(s1[3], 0.0);
    }

    #[test]
    fn production_wake_kernel_validates() {
        // Validate the exact concatenated source passed to WakeGpu::new, without
        // inventing material bindings that the production wake kernel does not own.
        let module = naga::front::wgsl::parse_str(TW_WAKE_KERNEL_WGSL)
            .unwrap_or_else(|e| panic!("{}", e.emit_to_string(TW_WAKE_KERNEL_WGSL)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module).expect("production wake kernel validation");
    }

    #[test]
    fn production_wake_pipelines_build_on_a_real_device() {
        let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
        let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
            compatible_surface: None,
            force_fallback_adapter: false,
            ..Default::default()
        })) else {
            eprintln!("production wake device test skipped: no headless adapter");
            return;
        };
        let (device, _) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor::default()))
            .expect("production wake test device");
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        // This creates the actual three wake compute pipelines and their bind
        // layouts. The concatenated source is identical to startup's source.
        let _wake = wake::WakeGpu::new(&device, TW_WAKE_KERNEL_WGSL);
        let error = pollster::block_on(scope.pop());
        assert!(error.is_none(), "production wake pipeline validation: {error:?}");
    }

    #[test]
    fn tidewater_water_shader_composes() {
        let mut composer = crate::shaders::build_composer();
        if let Err(e) = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
            source: TW_WATER_WGSL,
            file_path: "water_tw/tw_water.wgsl",
            ..Default::default()
        }) {
            panic!("{}", e.emit_to_string(&composer));
        }
    }

    /// SEA-RAIN (WGR_SEA_RAIN=1): the rain variant composes and validates, with and without
    /// WHOLE_WORLD; the test above covers the default (off) variant.
    #[test]
    fn tidewater_water_shader_composes_with_sea_rain() {
        for whole_world in [false, true] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = std::collections::HashMap::new();
            defs.insert("SEA_RAIN".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            if whole_world {
                defs.insert("WHOLE_WORLD".to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: TW_WATER_WGSL,
                    file_path: "water_tw/tw_water.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("{}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("tw_water.wgsl with SEA_RAIN (whole world {whole_world}): {e:?}"));
            let src = format!("{module:?}");
            assert!(src.contains("rain_water_impact"), "SEA_RAIN did not pull in the rain impact rings");
        }
        // off (the default): the A/B baseline carries none of it
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: TW_WATER_WGSL,
                file_path: "water_tw/tw_water.wgsl",
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("{}", e.emit_to_string(&composer)));
        assert!(!format!("{module:?}").contains("rain_water_impact"), "the sea without SEA_RAIN carries the rain rings");
    }

    /// Look pack (SEA_GLINTS sparkles, TW_FOAM2 two-stage whitecaps) with and without the sea rain
    /// variant and WHOLE_WORLD: every combination composes and validates.
    #[test]
    fn tidewater_water_shader_composes_with_look_pack() {
        for mask in 0u32..128 {
            let mut defs = std::collections::HashMap::new();
            for (bit, def) in ["SEA_GLINTS", "TW_FOAM2", "SEA_RAIN", "WHOLE_WORLD", "SEA_SPECAA", "SEA_HYDRO", "SEA_SMEAR"].iter().enumerate() {
                if mask & (1 << bit) != 0 {
                    defs.insert(def.to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
                }
            }
            let mut composer = crate::shaders::build_composer();
            let module = composer
                .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: TW_WATER_WGSL,
                    file_path: "water_tw/tw_water.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("mask {mask}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("tw_water.wgsl, look pack mask {mask}: {e:?}"));
        }
    }

    /// ULTRA-WATER: the planar reflection and the roughness-aware F90, alone and on top of the
    /// shipped look pack, compose and validate.
    #[test]
    fn tidewater_water_shader_composes_with_ultra_water() {
        let shipped = ["SEA_GLINTS", "SEA_SPECAA", "SEA_HYDRO", "SEA_SMEAR", "WHOLE_WORLD"];
        // Both ULTRA-WATER paths are always compiled (the Water tab flips them through TwPlanar.ultra).
        for mask in 0u32..2 {
            let mut defs = std::collections::HashMap::new();
            if mask & 1 != 0 {
                for d in shipped { defs.insert(d.to_string(), naga_oil::compose::ShaderDefValue::Bool(true)); }
            }
            let mut composer = crate::shaders::build_composer();
            let module = composer
                .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: TW_WATER_WGSL,
                    file_path: "water_tw/tw_water.wgsl",
                    shader_defs: defs,
                    ..Default::default()
                })
                .unwrap_or_else(|e| panic!("ultra mask {mask}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("tw_water.wgsl, ultra mask {mask}: {e:?}"));
            let planar_read = format!("{module:?}").contains("twPlanarReflection");
            assert!(planar_read, "ultra mask {mask}: the planar lookup is always compiled");
        }
        // gated by the uniform lanes, not by defines
        assert!(TW_WATER_WGSL.contains("if (twPlanar.ultra.x > 0.5) {"));
        assert!(TW_WATER_WGSL.contains("if (twPlanar.ultra.y > 0.5) {"));
        assert!(!TW_WATER_WGSL.contains("#ifdef TW_PLANAR") && !TW_WATER_WGSL.contains("#ifdef SEA_F90"));
    }

    #[test]
    fn ultra_water_follows_the_water_tab_switch() {
        // bits 3-4 of water_backend_pad[0] (WaterWgpu.cpp); the low bits are the other look switches
        let none = UltraEnv::default();
        for (pad, planar, f90) in [(0u32, false, false), (7, false, false), (8 | 16, true, true), (8 | 1, true, false), (16, false, true)] {
            assert_eq!(ultra_combine(none, ultra_bits(pad), 4), UltraWater { planar, f90 }, "pad {pad}");
        }
        // WGR_WATER_ULTRA forces parts on whatever the switch says
        assert_eq!(ultra_combine(parse_ultra_water(Some("planar")), 0, 4), UltraWater { planar: true, f90: false });
        // ... and off, whatever the switch says
        assert_eq!(ultra_combine(parse_ultra_water(Some("0")), 3, 4), UltraWater::default());
        assert_eq!(ultra_combine(parse_ultra_water(Some("-planar")), 3, 4), UltraWater { planar: false, f90: true });
        assert_eq!(ultra_combine(parse_ultra_water(Some("-f90")), 3, 4), UltraWater { planar: true, f90: false });
        // Reflections Off/Low: the tab's switch no longer turns the shore reflection on (f90 stays);
        // Medium and up as before; the env can still force it.
        for (level, planar) in [(0u32, false), (1, false), (2, true), (3, true), (4, true)] {
            assert_eq!(ultra_combine(none, 3, level), UltraWater { planar, f90: true }, "level {level}");
        }
        assert_eq!(ultra_combine(parse_ultra_water(Some("planar")), 0, 1), UltraWater { planar: true, f90: false });
    }

    #[test]
    fn ultra_water_switch_parses() {
        let on = |planar, f90| UltraEnv { on: UltraWater { planar, f90 }, off: UltraWater::default() };
        let off = |planar, f90| UltraEnv { on: UltraWater::default(), off: UltraWater { planar, f90 } };
        assert_eq!(parse_ultra_water(None), UltraEnv::default());
        assert_eq!(parse_ultra_water(Some("1")), on(true, true));
        assert_eq!(parse_ultra_water(Some("planar")), on(true, false));
        assert_eq!(parse_ultra_water(Some(" f90 ")), on(false, true));
        assert_eq!(parse_ultra_water(Some("planar,f90")), on(true, true));
        assert_eq!(parse_ultra_water(Some("0")), off(true, true));
        assert_eq!(parse_ultra_water(Some("off")), off(true, true));
        assert_eq!(parse_ultra_water(Some("-planar")), off(true, false));
        assert_eq!(parse_ultra_water(Some("-f90")), off(false, true));
        // named both ways: off
        assert_eq!(parse_ultra_water(Some("1,-f90")), UltraEnv { on: UltraWater { planar: true, f90: false }, off: UltraWater { planar: false, f90: true } });
    }

    #[test]
    fn default_params_are_tidewaters() {
        assert_eq!(DEFAULT_PARAMS[0][1], 0.9); // OceanFFT choppiness
        assert_eq!(DEFAULT_PARAMS[0][2], 0.48); // swell system scale
        assert_eq!(DEFAULT_PARAMS[2][1], 0.035); // WaterMaterial waterRoughness
        assert_eq!(DEFAULT_PARAMS[2][3], 0.035); // WaterMaterial backscatter
        assert_eq!(DEFAULT_PARAMS[3][2], 0.3); // SeaDetail streakAmount
        assert_eq!(DEFAULT_SHORE_PARAMS[0][1], 9.0); // ShoreWaves period
        assert_eq!(DEFAULT_SHORE_PARAMS[0][2], 0.34); // ShoreWaves amplitude
        assert_eq!(DEFAULT_SHORE_PARAMS[1][0], 0.78); // ShoreWaves gamma
        assert_eq!(DEFAULT_SHORE_PARAMS[2][0], 0.16); // ShoreWaves turbidity
        assert_eq!(DEFAULT_SHORE_PARAMS[2][2], 28.0); // ShoreSim dryTime
    }

    #[test]
    fn shore_sim_kernel_composes() {
        let mut composer = crate::shaders::build_composer();
        if let Err(e) = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
            source: TW_SIM_KERNEL_WGSL,
            file_path: "water_tw/tw_sim_kernel.wgsl",
            ..Default::default()
        }) {
            panic!("{}", e.emit_to_string(&composer));
        }
    }

    #[test]
    fn breaker_kernel_composes() {
        let mut composer = crate::shaders::build_composer();
        if let Err(e) = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
            source: TW_BRK_KERNEL_WGSL,
            file_path: "water_tw/tw_breakers_kernel.wgsl",
            ..Default::default()
        }) {
            panic!("{}", e.emit_to_string(&composer));
        }
    }

    #[test]
    fn shore_sim_runs_only_with_a_field_and_the_switch() {
        let mut p = <WgrWaterParams as bytemuck::Zeroable>::zeroed();
        p.tidewater = DEFAULT_PARAMS;
        p.tidewater_shore = DEFAULT_SHORE_PARAMS;
        let g = ShoreGrid { origin: [0.0; 2], cell: 4.0, centre: [0.0; 2] };
        assert!(!shore_sim_on(&p, None));
        assert!(shore_sim_on(&p, Some(g)));
        let (p0, p1) = sim_lanes(&p, Some(g), 0.016);
        assert_eq!(p0, [28.0, 4.5, 2.6, 5.0]);
        assert_eq!(p1, [1.0, 0.02, 0.016, 1.0]);
        p.tidewater_shore[2][1] = 0.0;
        assert!(!shore_sim_on(&p, Some(g)));
    }
}

/// Diagnostic: the phases of one slow `prepare` (WGR_FRAME_LAP_MS, the render thread's lap
/// threshold), on stderr as `TW_PREP_LAP`.
struct PrepLap {
    t0: Option<std::time::Instant>,
    t: std::time::Instant,
    laps: Vec<(&'static str, f32)>,
}
impl PrepLap {
    fn limit() -> Option<f32> {
        static LIMIT: std::sync::OnceLock<Option<f32>> = std::sync::OnceLock::new();
        *LIMIT.get_or_init(|| std::env::var("WGR_FRAME_LAP_MS").ok().and_then(|v| v.parse().ok()))
    }
    fn new() -> Self {
        let now = std::time::Instant::now();
        Self { t0: Self::limit().map(|_| now), t: now, laps: Vec::new() }
    }
    fn mark(&mut self, name: &'static str) {
        if self.t0.is_some() {
            let now = std::time::Instant::now();
            self.laps.push((name, (now - self.t).as_secs_f32() * 1e3));
            self.t = now;
        }
    }
    fn report(&self) {
        if let (Some(t0), Some(limit)) = (self.t0, Self::limit()) {
            let total = t0.elapsed().as_secs_f32() * 1e3;
            if total >= limit * 0.5 {
                let parts: Vec<String> = self.laps.iter().map(|(n, ms)| format!("{n}={ms:.1}")).collect();
                eprintln!("TW_PREP_LAP {total:.1} ms: {}", parts.join(" "));
            }
        }
    }
}
