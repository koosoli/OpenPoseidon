//! REFLECT-001 phase D: GGX-prefiltered mip chain of the sky reflection env map.
//!
//! The env texture (Sky::env_tex) carries `ENV_MIPS` levels. Level 0 is the per-frame sky bake,
//! unchanged; levels 1.. are filled here, each from the level above it with the incremental GGX
//! lobe (env_prefilter.wgsl), so level k is the sky seen in a surface of perceptual roughness
//! k / (ENV_MIPS - 1). The per-draw object shader picks `roughness * (ENV_MIPS - 1)`
//! (shader3d.wgsl, ENV_PREFILTER_MAX_LOD -- pinned to ENV_MIPS by a test below).
//!
//! Only recorded while WGR_REFLECT / WGR_REFLECT_DEBUG is set: nothing else samples a level
//! above 0, so with the switch off the frame does the same work as before.

use wgpu::util::DeviceExt;

pub const ENV_MIPS: u32 = 6;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Params {
    alpha: f32,
    width: f32,
    height: f32,
    /// Sample count; 0 = the shader's 32 (the path before TJS).
    samples: f32,
}

struct Level {
    target: wgpu::TextureView,
    bind: wgpu::BindGroup,
    #[allow(dead_code)]
    ubo: wgpu::Buffer,
}

pub struct EnvPrefilter {
    pipeline: wgpu::RenderPipeline,
    levels: Vec<Level>,
}

/// Incremental GGX alpha that takes a lobe of perceptual roughness `from` to one of `to`
/// (alpha = roughness^2; lobe widths combine roughly in quadrature).
pub fn incremental_alpha(from: f32, to: f32) -> f32 {
    let a_from = from * from;
    let a_to = to * to;
    (a_to * a_to - a_from * a_from).max(0.0).sqrt().sqrt()
}

pub fn level_roughness(level: u32) -> f32 {
    level as f32 / (ENV_MIPS - 1) as f32
}

/// REFLECT TJS (test build, owner 2026-11-01: "a test build on WGPU and reflection", from the
/// three.js r187 analysis). WGR_REFLECT_TJS is a bit mask of the six changes, all on by
/// default (63); 0 is exactly the reflect path without TJS, for an A/B in the same build:
///   1  multiple-scattering energy compensation of the GGX lobes (env, sun, lamps)
///   2  specular occlusion from GTAO after Lagarde & de Rousiers instead of plain AO
///   4  specular anti-aliasing: the normal's screen-space variance widens the lobe
///   8  the prefiltered chain with true GGX alphas and Filament's roughness -> mip mapping
///   16 the base layer under a clear coat takes Fresnel at the refracted angle
///   32 the split-sum terms from a fit of this renderer's own GGX lobe instead of Karis'
///      mobile fit (shading.wgsl, reflect_dfg_fit)
/// Read once: bit 8 shapes the prefilter's level parameters at start-up.
/// Default 0 (all off) since the owner's A/B of 2026-11-05.
pub const TJS_MULTISCATTER: u32 = 1;
pub const TJS_SPEC_OCCLUSION: u32 = 2;
pub const TJS_SPEC_AA: u32 = 4;
pub const TJS_PREFILTER: u32 = 8;
pub const TJS_COAT_REFRACTED: u32 = 16;
pub const TJS_DFG_FIT: u32 = 32;
pub const TJS_ALL: u32 = 63;

pub fn tjs_mask() -> u32 {
    static V: std::sync::OnceLock<u32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        std::env::var("WGR_REFLECT_TJS")
            .ok()
            .and_then(|v| v.trim().parse::<u32>().ok())
            .map(|v| v & TJS_ALL)
            // OFF by default (owner, 2026-11-05: vehicle windows went milky from inside);
            // WGR_REFLECT_TJS=63 turns every part on, or pick bits
            .unwrap_or(0)
    })
}

/// TJS bit 8: level k is the sky in a surface of perceptual roughness 1 - sqrt(1 - k / max),
/// the inverse of Filament's mip = max * r * (2 - r) (three.js PMREM uses the same pair). Of
/// five levels, three now sit below roughness 0.4, where clear coats, chrome and glass live,
/// instead of two.
pub fn level_roughness_tjs(level: u32) -> f32 {
    let x = (level as f32 / (ENV_MIPS - 1) as f32).clamp(0.0, 1.0);
    1.0 - (1.0 - x).sqrt()
}

/// TJS bit 8: the GGX alpha (= roughness^2) of the lobe that widens level `from` to level
/// `to`: alpha_from^2 + alpha_inc^2 = alpha_to^2. env_prefilter.wgsl samples with
/// a2 = alpha * alpha, so it wants alpha itself. `incremental_alpha` returns sqrt(alpha_inc)
/// (a perceptual roughness), and passed as alpha it made every level as blurred as a surface
/// of about twice its roughness: level 1 (roughness 0.2) filtered like roughness 0.45.
pub fn incremental_ggx_alpha(from: f32, to: f32) -> f32 {
    let r = incremental_alpha(from, to);
    r * r
}

/// REFLECT-001 R.5: the reflection quality level, 0..=4 = Off / Low / Medium / High / Very high
/// (the Graphics options row "Reflections", graphics.cfg `reflectionQuality`). The engine sets
/// it at runtime through `wgr_set_reflection_quality`; until it does, the environment decides
/// as it always did: WGR_REFLECT_QUALITY=0..4 names a level, WGR_REFLECT / WGR_REFLECT_DEBUG
/// set to anything but 0 mean Very high (what "on" meant before the levels existed).
///   1 Low       -- the prefiltered sky and the lights in the paint; no screen-space march
///   2 Medium    -- + the screen-space march, every pixel, 96 steps (R.6c)
///   3 High      -- + 160 steps
///   4 Very high -- 256 steps
pub const LEVEL_OFF: u32 = 0;
pub const LEVEL_MAX: u32 = 4;
static LEVEL: std::sync::atomic::AtomicU32 = std::sync::atomic::AtomicU32::new(u32::MAX);

pub fn env_level() -> u32 {
    let get = |k: &str| std::env::var(k).ok().map(|v| v.trim().to_string()).filter(|v| !v.is_empty());
    if let Some(v) = get("WGR_REFLECT_QUALITY").and_then(|v| v.parse::<u32>().ok()) {
        return v.min(LEVEL_MAX);
    }
    let on = |k: &str| get(k).map(|v| v != "0").unwrap_or(false);
    if on("WGR_REFLECT") || on("WGR_REFLECT_DEBUG") { LEVEL_MAX } else { LEVEL_OFF }
}

pub fn level() -> u32 {
    use std::sync::atomic::Ordering::Relaxed;
    let v = LEVEL.load(Relaxed);
    if v != u32::MAX {
        return v;
    }
    let e = env_level();
    let _ = LEVEL.compare_exchange(u32::MAX, e, Relaxed, Relaxed);
    LEVEL.load(Relaxed)
}

pub fn set_level(level: u32) {
    LEVEL.store(level.min(LEVEL_MAX), std::sync::atomic::Ordering::Relaxed);
}

/// The objects' reflection env and its GGX prefilter chain (R.1) are baked: a quality level is on.
/// WGR_WINDOW_GLASS on its own reflects in flat panes (roughness 0.04, level 0) and reads the shared
/// 256x128 sky map -- the bake was +0.63 ms of GPU on a town view (window-glass perf A/B, 2026-10-31).
pub fn bake_enabled() -> bool {
    level() > LEVEL_OFF
}

/// Any classified reflection is drawn: the screen-space reflection copy runs.
pub fn enabled() -> bool {
    static WINDOW_GLASS: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    bake_enabled()
        || *WINDOW_GLASS.get_or_init(|| {
            // on by default since 2026-11-04 (WindowGlass.cpp); WGR_WINDOW_GLASS=0 = off
            std::env::var("WGR_WINDOW_GLASS").map(|v| v.trim() != "0").unwrap_or(true)
        })
}

impl EnvPrefilter {
    pub fn new(
        device: &wgpu::Device,
        env_tex: &wgpu::Texture,
        format: wgpu::TextureFormat,
        width: u32,
        height: u32,
    ) -> Self {
        let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_sky_env_prefilter"),
            source: wgpu::ShaderSource::Wgsl(include_str!("env_prefilter.wgsl").into()),
        });
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_sky_env_prefilter_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_sky_env_prefilter"),
            bind_group_layouts: &[Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_sky_env_prefilter"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_main"),
                buffers: &[],
                compilation_options: Default::default(),
            },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_prefilter"),
                targets: &[Some(wgpu::ColorTargetState {
                    format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
                compilation_options: Default::default(),
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(&device),
        });
        // U wraps across the azimuth seam, V clamps at the poles: the same addressing as the
        // object pass's env sampler.
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_sky_env_prefilter_sampler"),
            address_mode_u: wgpu::AddressMode::Repeat,
            address_mode_v: wgpu::AddressMode::ClampToEdge,
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        let mip_view = |level: u32| {
            env_tex.create_view(&wgpu::TextureViewDescriptor {
                label: Some("wgr_sky_env_mip"),
                base_mip_level: level,
                mip_level_count: Some(1),
                ..Default::default()
            })
        };
        let tjs = tjs_mask() & TJS_PREFILTER != 0;
        let mut levels = Vec::new();
        for level in 1..ENV_MIPS {
            let alpha = if tjs {
                incremental_ggx_alpha(level_roughness_tjs(level - 1), level_roughness_tjs(level))
            } else {
                incremental_alpha(level_roughness(level - 1), level_roughness(level))
            };
            let params = Params {
                alpha,
                width: (width >> level).max(1) as f32,
                height: (height >> level).max(1) as f32,
                // The true lobes are narrower; 64 taps keep bright cloud edges from sparkling
                // where the old, too-wide lobe averaged them away. The chain runs once per six
                // frames on levels of at most 512x256.
                samples: if tjs { 64.0 } else { 0.0 },
            };
            let ubo = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
                label: Some("wgr_sky_env_prefilter_params"),
                contents: bytemuck::bytes_of(&params),
                usage: wgpu::BufferUsages::UNIFORM,
            });
            let src = mip_view(level - 1);
            let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_sky_env_prefilter_bind"),
                layout: &layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(&src) },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::Sampler(&sampler) },
                    wgpu::BindGroupEntry { binding: 2, resource: ubo.as_entire_binding() },
                ],
            });
            levels.push(Level { target: mip_view(level), bind, ubo });
        }
        Self { pipeline, levels }
    }

    /// Fill levels 1.. from level 0. Record right after the env bake, on the same encoder.
    pub fn record(&self, encoder: &mut wgpu::CommandEncoder) {
        if !enabled() {
            return;
        }
        for level in &self.levels {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_sky_env_prefilter"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: &level.target,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations {
                        load: wgpu::LoadOp::Clear(wgpu::Color::BLACK),
                        store: wgpu::StoreOp::Store,
                    },
                })],
                depth_stencil_attachment: None,
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.pipeline);
            pass.set_bind_group(0, &level.bind, &[]);
            pass.draw(0..3, 0..1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn incremental_lobes_compose_to_the_level_roughness() {
        // Level k's lobe = level k-1's (+) the incremental one, in alpha^2.
        for level in 1..ENV_MIPS {
            let from = level_roughness(level - 1);
            let to = level_roughness(level);
            let inc = incremental_alpha(from, to);
            let a_from = from * from;
            let a_to = to * to;
            assert!((a_from * a_from + inc.powi(4) - a_to * a_to).abs() < 1e-5);
        }
        assert_eq!(level_roughness(0), 0.0);
        assert_eq!(level_roughness(ENV_MIPS - 1), 1.0);
    }

    #[test]
    fn tjs_levels_compose_in_true_alpha() {
        // TJS bit 8: level k-1's lobe (+) the incremental one = level k's, with alpha = r^2
        // and alphas adding in quadrature -- what the shader's a2 = alpha * alpha expects.
        for level in 1..ENV_MIPS {
            let from = level_roughness_tjs(level - 1);
            let to = level_roughness_tjs(level);
            let inc = incremental_ggx_alpha(from, to);
            let a_from = from * from;
            let a_to = to * to;
            assert!((a_from * a_from + inc * inc - a_to * a_to).abs() < 1e-5, "level {level}");
            // And the shader's lod = max * r * (2 - r) lands exactly on this level.
            let lod = (ENV_MIPS - 1) as f32 * to * (2.0 - to);
            assert!((lod - level as f32).abs() < 1e-4, "level {level}: lod {lod}");
        }
        assert_eq!(level_roughness_tjs(0), 0.0);
        assert_eq!(level_roughness_tjs(ENV_MIPS - 1), 1.0);
        // Three of five levels below roughness 0.4 (the linear chain had two).
        assert!(level_roughness_tjs(3) < 0.4);
    }

    /// CPU twin of shading.wgsl::reflect_dfg_fit (TJS bit 32).
    fn dfg_fit(r: f32, v: f32) -> (f32, f32) {
        let r = r.clamp(0.0, 1.0);
        let v = v.clamp(0.02, 1.0);
        let a = r * r;
        let a2 = a * a;
        let vv = v * v;
        let q = a2 * ((17.32236 * r - 13.07742) * r + 10.16099) + vv;
        let rs = 1.0 / q.sqrt();
        let w = q * rs;
        let z = v * rs;
        let dip = (z - z * z) * (-0.6933756 * z + 0.7515547);
        let loss = (-0.5714952 * a + 1.163453) * vv + (0.8521121 * a - 1.495152) * (v * v.log2());
        let e = -a2 * loss + 1.0 - dip;
        let ve = a * (-v * (0.5080638 * r - 0.9070817) + (-3.272652 * r - 0.04561245)) + w;
        let x = (1.0 - ve).clamp(0.0, 1.0);
        let b = e * x.powi(5);
        (e - b, b)
    }

    #[test]
    fn tjs_dfg_fit_matches_the_integral() {
        // (roughness, N.V, A, B): the split-sum integral of GGX with height-correlated Smith
        // visibility and Schlick Fresnel, 400k importance samples each (REFLECT TJS 05.11.2026).
        let reference = [
            (0.05, 0.9, 1.0000, 0.0000),
            (0.05, 0.1, 0.4100, 0.5895),
            (0.45, 0.7, 0.9175, 0.0047),
            (0.7, 0.1, 0.7972, 0.0628),
            (0.7, 0.7, 0.6881, 0.0029),
            (1.0, 0.5, 0.4481, 0.0030),
            (1.0, 0.9, 0.3268, 0.0002),
        ];
        for (r, v, ra, rb) in reference {
            let (a, b) = dfg_fit(r, v);
            assert!((a - ra).abs() < 0.012 && (b - rb).abs() < 0.012, "r {r} v {v}: fit ({a}, {b}) vs ({ra}, {rb})");
            assert!(a >= 0.0 && b >= 0.0 && a + b <= 1.0 + 1e-5);
        }
        // The shader carries the same coefficients.
        let src = include_str!("../shaders/shading.wgsl");
        for c in ["17.32236", "-13.07742", "10.16099", "-0.6933756", "0.7515547", "-0.5714952", "1.163453",
                  "0.8521121", "-1.495152", "0.5080638", "-0.9070817", "-3.272652", "-0.04561245"] {
            assert!(src.contains(c), "shading.wgsl reflect_dfg_fit lacks {c}");
        }
        assert_eq!(TJS_ALL, 63);
    }

    #[test]
    fn tjs_prefilter_lobe_is_narrower_than_the_old_one() {
        // The old pass handed the shader sqrt(alpha_inc); level 1 of the linear chain
        // (roughness 0.2, alpha 0.04) was filtered with alpha 0.2.
        let old = incremental_alpha(0.0, level_roughness(1));
        assert!((old - 0.2).abs() < 1e-5);
        assert!((incremental_ggx_alpha(0.0, level_roughness(1)) - 0.04).abs() < 1e-5);
    }

    #[test]
    fn object_shader_lod_range_matches_the_mip_chain() {
        let src = include_str!("../gfx3d/shader3d.wgsl");
        let want = format!("const ENV_PREFILTER_MAX_LOD: f32 = {}.0;", ENV_MIPS - 1);
        assert!(src.contains(&want), "shader3d.wgsl must declare {want}");
    }

    #[test]
    fn prefilter_shader_parses_and_validates() {
        let module = naga::front::wgsl::parse_str(include_str!("env_prefilter.wgsl")).expect("parse");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("validate");
    }
}
