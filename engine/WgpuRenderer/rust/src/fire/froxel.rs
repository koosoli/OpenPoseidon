//! FIRE-FROXEL (on by default since 2026-11-01, the owner's pick; `WGR_FIRE_FROXEL=0` turns it off): the fire boxes and the SMK-038 puff smoke as
//! one medium in a camera froxel grid, lit by the flames and by a shared shadow grid, with the
//! grid's history reprojected and blended in (`WGR_FIRE_FROXEL_TEMPORAL=0` turns that off). See
//! fire_froxel.wgsl for what each pass does and what came from mjurczyk/openvdb (MIT).
//!
//! Levers: `WGR_FIRE_FROXEL_STEPS` (sub-steps per slice; 3 with the history, 8 without),
//! `WGR_FIRE_FROXEL_SLICES` (32), `WGR_FIRE_FROXEL_LIGHT` (the flames' light on the smoke).

use super::{Tex, MAX_BOXES, VEIL_AT_FORMAT, VEIL_FORMAT};

fn env_f32(name: &str) -> Option<f32> {
    std::env::var(name).ok().and_then(|v| v.trim().parse::<f32>().ok())
}

pub(super) fn enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    // MrDudeX-vfx (2026-11-16, r35c/e/f at 2560 x 1440, 9 m from a shell's fireball): the froxel grid
    // draws the fire as a visible checker of 3-4 px tiles ("der Feuerball ist pixelig", the owner of
    // this branch, twice), the direct march draws it smooth, at the same cost (12.4 against 12.4 ms).
    // Off on this branch; WGR_FIRE_FROXEL=1 turns it back on.
    *V.get_or_init(|| std::env::var("WGR_FIRE_FROXEL").as_deref() == Ok("1"))
}

fn temporal_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_FROXEL_TEMPORAL").as_deref() != Ok("0"))
}

/// FIRE-SCENE-LIGHT (WGR_FIRE_SCENE_LIGHT=<gain>, 1 by default since 2026-11-01, 0: off): the flames light the scene
/// around them for as long as they glow -- ground, walls, vehicles, the water, the fog -- the way
/// openvdb's FrameEmissionLight lights its meshes (owner, 2026-11-01: "do all of it"). Each box's
/// emission light (cs_emit) is read back two or three frames late and handed to the renderer as a
/// point light: centre where the glow is, core as wide as the flames, colour and power from what
/// they emit. Unlike the engine's lamps it is not dimmed by day (a fireball is bright at noon too).
fn scene_light_gain() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| env_f32("WGR_FIRE_SCENE_LIGHT").unwrap_or(1.0).clamp(0.0, 20.0))
}

/// FIRE-SCENE-LIGHT: one readback slot of the boxes' emission lights.
enum ReadSlot {
    Idle,
    /// copied this frame (camera world position then), map not yet asked for
    Pending([f32; 3]),
    InFlight([f32; 3], std::sync::mpsc::Receiver<Result<(), wgpu::BufferAsyncError>>),
}

/// A flame as a light in the world: centre (world), core radius (m), emitted power (rgb).
#[derive(Clone, Copy, Debug)]
pub(super) struct SceneLight {
    pub pos: [f32; 3],
    pub radius: f32,
    pub power: [f32; 3],
}

/// FIRE-SCENE-LIGHT: every lit fragment -- the grass's above all, with its overdraw -- loops over
/// the scene's lights, so a barrage's six to eight fires as six to eight lights cost ~3 ms while
/// they burned. Flames within 15 m of each other light the scene as one (power-weighted centre, its
/// core widened to cover them), and at most the three brightest of those.
fn merge_lights(lights: &[SceneLight]) -> Vec<SceneLight> {
    let lum = |l: &SceneLight| 0.2126 * l.power[0] + 0.7152 * l.power[1] + 0.0722 * l.power[2];
    let mut sorted: Vec<SceneLight> = lights.to_vec();
    sorted.sort_by(|a, b| lum(b).total_cmp(&lum(a)));
    let mut out: Vec<(SceneLight, f32)> = Vec::new();
    for l in sorted {
        let w = lum(&l).max(1e-6);
        let near = out.iter_mut().find(|(c, _)| {
            let d = [l.pos[0] - c.pos[0], l.pos[1] - c.pos[1], l.pos[2] - c.pos[2]];
            d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < 15.0 * 15.0
        });
        match near {
            Some((c, cw)) => {
                let t = w / (*cw + w);
                let d = ((l.pos[0] - c.pos[0]).powi(2) + (l.pos[1] - c.pos[1]).powi(2) + (l.pos[2] - c.pos[2]).powi(2)).sqrt();
                for k in 0..3 {
                    c.pos[k] += (l.pos[k] - c.pos[k]) * t;
                    c.power[k] += l.power[k];
                }
                c.radius = c.radius.max(l.radius).max(0.5 * d);
                *cw += w;
            }
            None => out.push((l, w)),
        }
    }
    out.truncate(3);
    out.into_iter().map(|(l, _)| l).collect()
}

/// Shadow grid cells per side (a cube over the boxes).
const SHADOW_N: u32 = 64;
/// The weight of this frame against the reprojected history (openvdb's temporalBlend).
const TEMPORAL_BLEND: f32 = 0.2;
/// The flames' light on the smoke: the emission is tuned for its look, not in physical units, and
/// at 1 a fireball lit its whole cloud orange; 0.03 barely showed, 0.15 lit a bright shaft under
/// the flames (barrage captures, 2026-11-01).
const LIGHT_GAIN: f32 = 0.08;

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct FroxelParams {
    grid: [f32; 4],
    range: [f32; 4],
    prev_view_proj: [f32; 16],
    prev_cam: [f32; 4],
    prev_range: [f32; 4],
    shadow_origin: [f32; 4],
    shadow_dims: [f32; 4],
    smk_origin: [f32; 4],
    smk_dims: [f32; 4],
    smk_light: [f32; 4],
    smk_misc: [f32; 4],
    shadow0_origin: [f32; 4],
    shadow0_dims: [f32; 4],
    look: [f32; 4],
    cam: [f32; 4],
}

/// Round 2, all on by default since 2026-11-01 (the owner's pick from the captures); each =0 is off.
/// FIRE-MS (WGR_FIRE_FROXEL_MS=<octaves>, 3): light scattered more than once
/// opens up the shadowed cores of thick smoke (fire_froxel.wgsl msVis).
/// FIRE-BOUNCE (WGR_FIRE_FROXEL_BOUNCE=<gain>, 1): the lit ground's light on the smoke's underside.
/// FIRE-DETAIL (WGR_FIRE_FROXEL_DETAIL=<amplitude>, 0.8; WGR_FIRE_FROXEL_DETAIL_SCALE=<m>): thin
/// smoke eroded and billowed below the solver's cell.
/// FIRE-CASCADE (WGR_FIRE_FROXEL_CASCADE, on; =0 off): a second, fine shadow grid over the nearest boxes
/// when they are spread wider than one grid resolves (a 64^3 cube over a 60 m barrage is ~1 m a cell).
fn look_params() -> [f32; 4] {
    static V: std::sync::OnceLock<[f32; 4]> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        [
            env_f32("WGR_FIRE_FROXEL_MS").unwrap_or(3.0).clamp(0.0, 4.0).floor(),
            env_f32("WGR_FIRE_FROXEL_BOUNCE").unwrap_or(1.0).clamp(0.0, 8.0),
            env_f32("WGR_FIRE_FROXEL_DETAIL").unwrap_or(0.8).clamp(0.0, 1.5),
            env_f32("WGR_FIRE_FROXEL_DETAIL_SCALE").unwrap_or(0.35).clamp(0.05, 4.0),
        ]
    })
}

fn cascade_enabled() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_FIRE_FROXEL_CASCADE").as_deref() != Ok("0"))
}

/// FIRE-CASCADE: the fine grid's side (m), and how wide the boxes must spread before it is used.
const CASCADE_SIDE: f32 = 40.0;

/// What the SMK-038 field hands the grid this frame (`SmokeVolume::froxel_input`).
pub struct SmokeInput {
    pub view: wgpu::TextureView,
    /// the field's min corner (world) and cell size (m)
    pub origin: [f32; 3],
    pub cell: f32,
    pub dims: [u32; 3],
    pub extinction: f32,
    pub albedo: f32,
    pub sun_steps: f32,
    pub sun_step_len: f32,
    pub self_shadow: f32,
    pub anisotropy: f32,
    /// the puffs' world bounds this frame (None: no puffs)
    pub bounds: Option<([f32; 3], [f32; 3])>,
}

/// One box as the grid needs it: its world bounds.
pub(super) struct BoxBounds {
    pub lo: [f32; 3],
    pub hi: [f32; 3],
}

pub(super) struct Froxel {
    comp_g1: wgpu::BindGroupLayout,
    frag_g1: wgpu::BindGroupLayout,
    emit: wgpu::ComputePipeline,
    shadow_density: wgpu::ComputePipeline,
    shadow_tau: wgpu::ComputePipeline,
    inject: wgpu::ComputePipeline,
    temporal: wgpu::ComputePipeline,
    integrate: wgpu::ComputePipeline,
    apply: wgpu::RenderPipeline,
    /// AA-SMOKE-MS: the apply split per sample under MSAA (layout of group 2, main, edge).
    /// None at 1x or with WGR_SMOKE_COMPOSITE_MS=0.
    apply_ms: Option<(wgpu::BindGroupLayout, wgpu::RenderPipeline, wgpu::RenderPipeline)>,
    /// The multisampled scene depth of this frame (set by the renderer every frame).
    pub(super) depth_ms: Option<wgpu::TextureView>,
    veil: wgpu::RenderPipeline,
    params: wgpu::Buffer,
    lights: wgpu::Buffer,
    shadow_density_tex: Tex,
    shadow_tau_tex: Tex,
    /// FIRE-CASCADE: the fine grid, and the params its passes read (its origin in shadow_origin)
    shadow0_density_tex: Tex,
    shadow0_tau_tex: Tex,
    params0: wgpu::Buffer,
    /// (cur, hist A, hist B, integrated), sized to `size`
    grids: Option<[Tex; 4]>,
    size: [u32; 3],
    hist_read: usize,
    history_valid: bool,
    prev_vp: glam::Mat4,
    prev_cam: [f32; 3],
    prev_range: [f32; 3],
    range: Option<(f32, f32)>,
    frame: u32,
    /// FIRE-SCENE-LIGHT: readback ring and the latest lights it delivered
    read_slots: Vec<(wgpu::Buffer, ReadSlot)>,
    scene_lights: Vec<SceneLight>,
    scene_lights_at: Option<std::time::Instant>,
}

fn make3d(device: &wgpu::Device, label: &str, size: [u32; 3]) -> Tex {
    let t = device.create_texture(&wgpu::TextureDescriptor {
        label: Some(label),
        size: wgpu::Extent3d { width: size[0], height: size[1], depth_or_array_layers: size[2] },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D3,
        format: wgpu::TextureFormat::Rgba16Float,
        usage: wgpu::TextureUsages::STORAGE_BINDING | wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    });
    let v = t.create_view(&wgpu::TextureViewDescriptor { dimension: Some(wgpu::TextureViewDimension::D3), ..Default::default() });
    (t, v)
}

impl Froxel {
    pub(super) fn new(
        device: &wgpu::Device,
        march_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        let module = device.create_shader_module(wgpu::ShaderModuleDescriptor {
            label: Some("wgr_fire_froxel"),
            source: wgpu::ShaderSource::Wgsl(
                [include_str!("fire_march.wgsl"), include_str!("fire_froxel.wgsl")].concat().into(),
            ),
        });
        let tex = |binding: u32, vis: wgpu::ShaderStages| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: vis,
            ty: wgpu::BindingType::Texture {
                sample_type: wgpu::TextureSampleType::Float { filterable: true },
                view_dimension: wgpu::TextureViewDimension::D3,
                multisampled: false,
            },
            count: None,
        };
        let uniform = |vis: wgpu::ShaderStages| wgpu::BindGroupLayoutEntry {
            binding: 0,
            visibility: vis,
            ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: false, min_binding_size: None },
            count: None,
        };
        let c = wgpu::ShaderStages::COMPUTE;
        let comp_g1 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_fire_froxel_comp_g1"),
            entries: &[
                uniform(c),
                tex(1, c),
                tex(2, c),
                tex(3, c),
                wgpu::BindGroupLayoutEntry {
                    binding: 4,
                    visibility: c,
                    ty: wgpu::BindingType::StorageTexture {
                        access: wgpu::StorageTextureAccess::WriteOnly,
                        format: wgpu::TextureFormat::Rgba16Float,
                        view_dimension: wgpu::TextureViewDimension::D3,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 5,
                    visibility: c,
                    ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Storage { read_only: false }, has_dynamic_offset: false, min_binding_size: None },
                    count: None,
                },
                tex(6, c),
                tex(7, c),
            ],
        });
        let f = wgpu::ShaderStages::FRAGMENT;
        let frag_g1 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_fire_froxel_frag_g1"),
            entries: &[uniform(f), tex(2, f), tex(6, f), tex(7, f)],
        });
        let comp_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_fire_froxel_comp_pl"),
            bind_group_layouts: &[Some(march_layout), Some(&comp_g1)],
            immediate_size: 0,
        });
        let frag_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_fire_froxel_frag_pl"),
            bind_group_layouts: &[Some(march_layout), Some(&frag_g1)],
            immediate_size: 0,
        });
        let cp = |entry: &str| {
            device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(entry),
                layout: Some(&comp_pl),
                module: &module,
                entry_point: Some(entry),
                compilation_options: Default::default(),
                cache: crate::pipeline_cache::get(device),
            })
        };
        // dst = dst * transmittance + radiance, as the march
        let blend = wgpu::BlendComponent {
            src_factor: wgpu::BlendFactor::One,
            dst_factor: wgpu::BlendFactor::SrcAlpha,
            operation: wgpu::BlendOperation::Add,
        };
        let apply = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_fire_froxel_apply"),
            layout: Some(&frag_pl),
            vertex: wgpu::VertexState { module: &module, entry_point: Some("vs_fullscreen"), compilation_options: Default::default(), buffers: &[] },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_froxel_apply"),
                compilation_options: Default::default(),
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: Some(wgpu::BlendState { color: blend, alpha: blend }),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let apply_ms = (sample_count > 1 && crate::smoke_volume::smoke_composite_ms_enabled()).then(|| {
            let g2 = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: Some("wgr_fire_froxel_apply_ms_g2"),
                entries: &[wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: true,
                    },
                    count: None,
                }],
            });
            let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some("wgr_fire_froxel_apply_ms_pl"),
                bind_group_layouts: &[Some(march_layout), Some(&frag_g1), Some(&g2)],
                immediate_size: 0,
            });
            let constants = [("ms_count", f64::from(sample_count))];
            let mk = |label: &str, entry: &str| device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(label),
                layout: Some(&pl),
                vertex: wgpu::VertexState { module: &module, entry_point: Some("vs_fullscreen"), compilation_options: Default::default(), buffers: &[] },
                primitive: wgpu::PrimitiveState::default(),
                depth_stencil: None,
                multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
                fragment: Some(wgpu::FragmentState {
                    module: &module,
                    entry_point: Some(entry),
                    compilation_options: wgpu::PipelineCompilationOptions { constants: &constants, ..Default::default() },
                    targets: &[Some(wgpu::ColorTargetState {
                        format: color_format,
                        blend: Some(wgpu::BlendState { color: blend, alpha: blend }),
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(device),
            });
            let main = mk("wgr_fire_froxel_apply_ms", "fs_froxel_apply_ms");
            let edge = mk("wgr_fire_froxel_apply_ms_edge", "fs_froxel_apply_ms_edge");
            (g2, main, edge)
        });
        let veil = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_fire_froxel_veil"),
            layout: Some(&frag_pl),
            vertex: wgpu::VertexState { module: &module, entry_point: Some("vs_fullscreen"), compilation_options: Default::default(), buffers: &[] },
            primitive: wgpu::PrimitiveState::default(),
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &module,
                entry_point: Some("fs_froxel_veil"),
                compilation_options: Default::default(),
                targets: &[
                    Some(wgpu::ColorTargetState { format: VEIL_FORMAT, blend: None, write_mask: wgpu::ColorWrites::ALL }),
                    Some(wgpu::ColorTargetState { format: VEIL_AT_FORMAT, blend: None, write_mask: wgpu::ColorWrites::ALL }),
                ],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_fire_froxel_params"),
            size: std::mem::size_of::<FroxelParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let lights = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_fire_froxel_lights"),
            size: (MAX_BOXES * 32) as u64,
            // COPY_SRC: FIRE-SCENE-LIGHT reads it back
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::COPY_SRC,
            mapped_at_creation: false,
        });
        Froxel {
            emit: cp("cs_emit"),
            shadow_density: cp("cs_shadow_density"),
            shadow_tau: cp("cs_shadow_tau"),
            inject: cp("cs_inject"),
            temporal: cp("cs_temporal"),
            integrate: cp("cs_integrate"),
            comp_g1,
            frag_g1,
            apply,
            apply_ms,
            depth_ms: None,
            veil,
            params,
            lights,
            shadow_density_tex: make3d(device, "wgr_fire_froxel_shadow_density", [SHADOW_N; 3]),
            shadow_tau_tex: make3d(device, "wgr_fire_froxel_shadow_tau", [SHADOW_N; 3]),
            shadow0_density_tex: make3d(device, "wgr_fire_froxel_shadow0_density", [SHADOW_N; 3]),
            shadow0_tau_tex: make3d(device, "wgr_fire_froxel_shadow0_tau", [SHADOW_N; 3]),
            params0: device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_fire_froxel_params0"),
                size: std::mem::size_of::<FroxelParams>() as u64,
                usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }),
            grids: None,
            size: [0; 3],
            hist_read: 0,
            history_valid: false,
            prev_vp: glam::Mat4::IDENTITY,
            prev_cam: [0.0; 3],
            prev_range: [1.0, 2.0, std::f32::consts::LN_2],
            range: None,
            frame: 0,
            read_slots: (0..3)
                .map(|_| {
                    (
                        device.create_buffer(&wgpu::BufferDescriptor {
                            label: Some("wgr_fire_scene_light_read"),
                            size: (MAX_BOXES * 32) as u64,
                            usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
                            mapped_at_creation: false,
                        }),
                        ReadSlot::Idle,
                    )
                })
                .collect(),
            scene_lights: Vec::new(),
            scene_lights_at: None,
        }
    }

    /// FIRE-SCENE-LIGHT: kick this frame's map and take what has arrived (after queue.submit).
    pub(super) fn harvest(&mut self, device: &wgpu::Device) {
        if scene_light_gain() <= 0.0 {
            return;
        }
        for (buf, state) in &mut self.read_slots {
            if let ReadSlot::Pending(cam) = *state {
                let (tx, rx) = std::sync::mpsc::channel();
                buf.slice(..).map_async(wgpu::MapMode::Read, move |r| {
                    let _ = tx.send(r);
                });
                *state = ReadSlot::InFlight(cam, rx);
            }
        }
        let _ = device.poll(wgpu::PollType::Poll);
        for (buf, state) in &mut self.read_slots {
            let ReadSlot::InFlight(cam, rx) = state else { continue };
            match rx.try_recv() {
                Ok(Ok(())) => {
                    let cam = *cam;
                    {
                        let data = buf.slice(..).get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
                        let raw: &[f32] = bytemuck::cast_slice(&data);
                        self.scene_lights.clear();
                        for l in raw.chunks_exact(8) {
                            if l[7] <= 0.0 || !(l[4] + l[5] + l[6] > 0.0) {
                                continue;
                            }
                            self.scene_lights.push(SceneLight {
                                pos: [l[0] + cam[0], l[1] + cam[1], l[2] + cam[2]],
                                radius: l[3].max(0.5),
                                power: [l[4], l[5], l[6]],
                            });
                        }
                    }
                    buf.unmap();
                    self.scene_lights = merge_lights(&self.scene_lights);
                    self.scene_lights_at = Some(std::time::Instant::now());
                    *state = ReadSlot::Idle;
                }
                Ok(Err(_)) | Err(std::sync::mpsc::TryRecvError::Disconnected) => *state = ReadSlot::Idle,
                Err(std::sync::mpsc::TryRecvError::Empty) => {}
            }
        }
    }

    /// FIRE-SCENE-LIGHT: the flames as the renderer's point lights (empty when off or stale).
    pub(super) fn scene_lights(&self) -> Vec<crate::ffi::WgrLight> {
        let gain = scene_light_gain();
        // VFX-VIDEO: while a capture pins the effect clock, a slow (read-back) frame must not
        // age the lights out in real time; they are re-read every frame anyway
        let stale_after = if crate::frame_clock::override_dt().is_some() { 5.0 } else { 0.25 };
        if gain <= 0.0 || self.scene_lights_at.is_none_or(|t| t.elapsed().as_secs_f32() > stale_after) {
            return Vec::new();
        }
        // the lamps' colours are gamma-encoded (lighting.wgsl decodes them); so is this one
        let encode = |x: f32| if x <= 0.0031308 { x * 12.92 } else { 1.055 * x.powf(1.0 / 2.4) - 0.055 };
        let v4 = |a: [f32; 4]| -> crate::ffi::WgrVec4 { a };
        // a line every two seconds while flames light the scene: how many, how bright (linear)
        static LAST: std::sync::Mutex<Option<std::time::Instant>> = std::sync::Mutex::new(None);
        if let Ok(mut last) = LAST.lock() {
            if last.is_none_or(|t| t.elapsed().as_secs_f32() > 2.0) {
                *last = Some(std::time::Instant::now());
                let peak = self.scene_lights.iter().map(|l| {
                    let k = gain * LIGHT_GAIN / (4.0 * std::f32::consts::PI * l.radius * l.radius);
                    l.power[0] * k
                }).fold(0.0f32, f32::max);
                eprintln!("[wgr] FIRE-SCENE-LIGHT: {} lights, brightest red {:.3} at its core", self.scene_lights.len(), peak);
            }
        }
        self.scene_lights
            .iter()
            .map(|l| {
                // the irradiance at the edge of the flames' core: the emitted power over the sphere
                // there, on the scale the froxel grid lights the smoke with (LIGHT_GAIN)
                let k = gain * LIGHT_GAIN / (4.0 * std::f32::consts::PI * l.radius * l.radius);
                let lin = [l.power[0] * k, l.power[1] * k, l.power[2] * k];
                let d = [encode(lin[0]), encode(lin[1]), encode(lin[2])];
                let a = [encode(lin[0] * 0.12), encode(lin[1] * 0.12), encode(lin[2] * 0.12)];
                crate::ffi::WgrLight {
                    pos: v4([l.pos[0], l.pos[1], l.pos[2], l.radius]),
                    diffuse: v4([d[0], d[1], d[2], 0.0]),
                    ambient: v4([a[0], a[1], a[2], 0.0]),
                    // a point light reaching six cores out (lighting.wgsl LGT-014)
                    dir: v4([6.0, 0.0, 0.0, 0.0]),
                }
            })
            .collect()
    }

    /// The grid this render size gets: tiles of at least 4 pixels, at most ~384 across.
    fn grid_size(render: (u32, u32)) -> [u32; 3] {
        // (MrDudeX, 2026-11-16: "der Feuerball ist pixelig" -- at 2560 the tiles were 7 px. ~640 across,
        // 3-4 px a tile, and 48 slices deep; WGR_FIRE_FROXEL_ACROSS=384 / WGR_FIRE_FROXEL_SLICES=32 as before)
        let across = env_f32("WGR_FIRE_FROXEL_ACROSS").map_or(640, |v| (v as u32).clamp(128, 1280));
        let tile = 3u32.max(render.0.div_ceil(across));
        let slices = env_f32("WGR_FIRE_FROXEL_SLICES").map_or(48, |v| (v as u32).clamp(8, 128));
        [render.0.div_ceil(tile).max(1), render.1.div_ceil(tile).max(1), slices]
    }

    /// Forget the history (the grid was not drawn last frame).
    pub(super) fn idle(&mut self) {
        self.history_valid = false;
        self.range = None;
    }

    /// Record the froxel passes and composite them over `scene`; `veil` gets the FIRE-VEIL.
    #[allow(clippy::too_many_arguments)]
    pub(super) fn record(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        march_bind: &wgpu::BindGroup,
        dummy_in: &wgpu::TextureView,
        dummy_out: &wgpu::TextureView,
        scene: &wgpu::TextureView,
        render_size: (u32, u32),
        cam: [f32; 3],
        inv_view_proj: [f32; 16],
        boxes: &[BoxBounds],
        smoke: Option<&SmokeInput>,
        veil: Option<(&wgpu::TextureView, &wgpu::TextureView)>,
    ) {
        let size = Self::grid_size(render_size);
        if self.grids.is_none() || self.size != size {
            self.grids = Some([
                make3d(device, "wgr_fire_froxel_cur", size),
                make3d(device, "wgr_fire_froxel_hist_a", size),
                make3d(device, "wgr_fire_froxel_hist_b", size),
                make3d(device, "wgr_fire_froxel_integrated", size),
            ]);
            self.size = size;
            self.history_valid = false;
        }
        // where along the rays the volumes are: the slices are fitted to them
        let mut near = f32::MAX;
        let mut far = 0.0f32;
        let mut extend = |lo: [f32; 3], hi: [f32; 3]| {
            let mut d2 = 0.0;
            let mut f2 = 0.0;
            for k in 0..3 {
                let a = lo[k] - cam[k];
                let b = hi[k] - cam[k];
                let inside = if a > 0.0 { a } else if b < 0.0 { b } else { 0.0 };
                d2 += inside * inside;
                f2 += a.abs().max(b.abs()).powi(2);
            }
            near = near.min(d2.sqrt());
            far = far.max(f2.sqrt());
        };
        for b in boxes {
            extend(b.lo, b.hi);
        }
        let smk_on = smoke.is_some_and(|s| s.bounds.is_some());
        if let Some((lo, hi)) = smoke.and_then(|s| s.bounds) {
            extend(lo, hi);
        }
        let target_near = near.max(0.3);
        let target_far = far.min(3000.0).max(target_near * 1.05);
        // grow at once, shrink slowly: a box appearing or thinning must not make the slices jump
        // under the history
        let (near, far) = match self.range {
            Some((n, f)) => (
                if target_near < n { target_near } else { n + (target_near - n) * 0.05 },
                if target_far > f { target_far } else { f + (target_far - f) * 0.05 },
            ),
            None => (target_near, target_far),
        };
        let far = far.max(near * 1.05);
        self.range = Some((near, far));
        let ln = (far / near).ln();

        // the shared shadow grid: a cube over the boxes
        let mut lo = [f32::MAX; 3];
        let mut hi = [f32::MIN; 3];
        for b in boxes {
            for k in 0..3 {
                lo[k] = lo[k].min(b.lo[k]);
                hi[k] = hi[k].max(b.hi[k]);
            }
        }
        let has_boxes = !boxes.is_empty();
        let (shadow_origin, shadow_cell) = if has_boxes {
            let side = (0..3).map(|k| hi[k] - lo[k]).fold(0.0f32, f32::max).max(1.0) * 1.05;
            let cell = side / SHADOW_N as f32;
            let centre = [(lo[0] + hi[0]) * 0.5, (lo[1] + hi[1]) * 0.5, (lo[2] + hi[2]) * 0.5];
            // the floor of the cube at the boxes' floor: the sky's reach up through it is what counts
            let o = [centre[0] - side * 0.5, lo[1] - cell, centre[2] - side * 0.5];
            ([o[0] - cam[0], o[1] - cam[1], o[2] - cam[2]], cell)
        } else {
            ([0.0; 3], 1.0)
        };
        // FIRE-CASCADE: when the boxes spread wider than the fine grid, it covers the nearest of them
        let union_side = if has_boxes { (0..3).map(|k| hi[k] - lo[k]).fold(0.0f32, f32::max) } else { 0.0 };
        let cascade = cascade_enabled() && union_side > CASCADE_SIDE * 1.15;
        let (shadow0_origin, shadow0_cell) = if cascade {
            let near = boxes
                .iter()
                .min_by(|a, b| {
                    let d = |x: &BoxBounds| (0..3).map(|k| ((x.lo[k] + x.hi[k]) * 0.5 - cam[k]).powi(2)).sum::<f32>();
                    d(a).total_cmp(&d(b))
                })
                .expect("boxes");
            let cell = CASCADE_SIDE / SHADOW_N as f32;
            let c = [(near.lo[0] + near.hi[0]) * 0.5, near.lo[1], (near.lo[2] + near.hi[2]) * 0.5];
            let o = [c[0] - CASCADE_SIDE * 0.5, c[1] - cell, c[2] - CASCADE_SIDE * 0.5];
            ([o[0] - cam[0], o[1] - cam[1], o[2] - cam[2]], cell)
        } else {
            ([0.0; 3], 1.0)
        };

        let temporal = temporal_enabled();
        let steps = env_f32("WGR_FIRE_FROXEL_STEPS").map_or(if temporal { 3.0 } else { 8.0 }, |v| v.clamp(1.0, 64.0));
        let jitter = (self.frame as f32 * 0.618_034) % 1.0;
        self.frame = (self.frame + 1) % 1024;
        let ivp = glam::Mat4::from_cols_array(&inv_view_proj);
        let vp = ivp.inverse();
        let history = temporal && self.history_valid;
        let p = FroxelParams {
            grid: [size[0] as f32, size[1] as f32, size[2] as f32, steps],
            range: [near, far, ln, jitter],
            prev_view_proj: self.prev_vp.to_cols_array(),
            prev_cam: [cam[0] - self.prev_cam[0], cam[1] - self.prev_cam[1], cam[2] - self.prev_cam[2], if history { 1.0 } else { 0.0 }],
            prev_range: [self.prev_range[0], self.prev_range[1], self.prev_range[2], TEMPORAL_BLEND],
            shadow_origin: [shadow_origin[0], shadow_origin[1], shadow_origin[2], shadow_cell],
            shadow_dims: [SHADOW_N as f32, SHADOW_N as f32, SHADOW_N as f32, if has_boxes { 1.0 } else { 0.0 }],
            smk_origin: smoke.map_or([0.0; 4], |s| [s.origin[0] - cam[0], s.origin[1] - cam[1], s.origin[2] - cam[2], s.cell]),
            smk_dims: smoke.map_or([1.0, 1.0, 1.0, 0.0], |s| {
                [s.dims[0] as f32, s.dims[1] as f32, s.dims[2] as f32, if smk_on { s.extinction } else { 0.0 }]
            }),
            smk_light: smoke.map_or([0.0; 4], |s| [s.sun_steps, s.sun_step_len, s.self_shadow, s.anisotropy]),
            smk_misc: [smoke.map_or(0.9, |s| s.albedo), env_f32("WGR_FIRE_FROXEL_LIGHT").unwrap_or(LIGHT_GAIN).max(0.0), super::box_angstrom(0.0), 0.0],
            shadow0_origin: [shadow0_origin[0], shadow0_origin[1], shadow0_origin[2], shadow0_cell],
            shadow0_dims: [SHADOW_N as f32, SHADOW_N as f32, SHADOW_N as f32, if cascade { 1.0 } else { 0.0 }],
            look: look_params(),
            cam: [cam[0].rem_euclid(4096.0), cam[1].rem_euclid(4096.0), cam[2].rem_euclid(4096.0), 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        if cascade {
            // the fine grid's own passes see it as "the" shadow grid
            let mut p0 = p;
            p0.shadow_origin = p.shadow0_origin;
            p0.shadow_dims = [SHADOW_N as f32, SHADOW_N as f32, SHADOW_N as f32, 1.0];
            queue.write_buffer(&self.params0, 0, bytemuck::bytes_of(&p0));
        }

        let Some(grids) = self.grids.as_ref() else { return };
        let smk_view = smoke.map_or(dummy_in, |s| &s.view);
        let comp_with = |params: &wgpu::Buffer, a: &wgpu::TextureView, b: &wgpu::TextureView, c: &wgpu::TextureView, d: &wgpu::TextureView, out: &wgpu::TextureView| {
            device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_fire_froxel_comp_bind"),
                layout: &self.comp_g1,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: wgpu::BindingResource::TextureView(smk_view) },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(a) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(b) },
                    wgpu::BindGroupEntry { binding: 4, resource: wgpu::BindingResource::TextureView(out) },
                    wgpu::BindGroupEntry { binding: 5, resource: self.lights.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(c) },
                    wgpu::BindGroupEntry { binding: 7, resource: wgpu::BindingResource::TextureView(d) },
                ],
            })
        };
        let comp = |a: &wgpu::TextureView, b: &wgpu::TextureView, c: &wgpu::TextureView, out: &wgpu::TextureView| {
            comp_with(&self.params, a, b, c, dummy_in, out)
        };
        let groups = [size[0].div_ceil(8), size[1].div_ceil(8)];
        let (cur, hist_r, hist_w, integ) = (&grids[0].1, &grids[1 + self.hist_read].1, &grids[2 - self.hist_read].1, &grids[3].1);
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor { label: Some("wgr_fire_froxel"), timestamp_writes: None });
            pass.set_bind_group(0, march_bind, &[]);
            let count = boxes.len() as u32;
            if count > 0 {
                let bg = comp(dummy_in, dummy_in, dummy_in, dummy_out);
                pass.set_bind_group(1, &bg, &[]);
                pass.set_pipeline(&self.emit);
                pass.dispatch_workgroups(count, 1, 1);
                let bg = comp(dummy_in, dummy_in, dummy_in, &self.shadow_density_tex.1);
                pass.set_bind_group(1, &bg, &[]);
                pass.set_pipeline(&self.shadow_density);
                pass.dispatch_workgroups(SHADOW_N / 4, SHADOW_N / 4, SHADOW_N / 4);
                let bg = comp(&self.shadow_density_tex.1, dummy_in, dummy_in, &self.shadow_tau_tex.1);
                pass.set_bind_group(1, &bg, &[]);
                pass.set_pipeline(&self.shadow_tau);
                pass.dispatch_workgroups(SHADOW_N / 4, SHADOW_N / 4, SHADOW_N / 4);
                if cascade {
                    let bg = comp_with(&self.params0, dummy_in, dummy_in, dummy_in, dummy_in, &self.shadow0_density_tex.1);
                    pass.set_bind_group(1, &bg, &[]);
                    pass.set_pipeline(&self.shadow_density);
                    pass.dispatch_workgroups(SHADOW_N / 4, SHADOW_N / 4, SHADOW_N / 4);
                    let bg = comp_with(&self.params0, &self.shadow0_density_tex.1, dummy_in, dummy_in, dummy_in, &self.shadow0_tau_tex.1);
                    pass.set_bind_group(1, &bg, &[]);
                    pass.set_pipeline(&self.shadow_tau);
                    pass.dispatch_workgroups(SHADOW_N / 4, SHADOW_N / 4, SHADOW_N / 4);
                }
            }
            // B: the boxes' density, for the soot between a flame and what it lights; D: the fine grid
            let bg = comp_with(&self.params, dummy_in, &self.shadow_density_tex.1, &self.shadow_tau_tex.1, &self.shadow0_tau_tex.1, cur);
            pass.set_bind_group(1, &bg, &[]);
            pass.set_pipeline(&self.inject);
            pass.dispatch_workgroups(groups[0], groups[1], size[2]);
            let resolved = if temporal {
                let bg = comp(cur, hist_r, dummy_in, hist_w);
                pass.set_bind_group(1, &bg, &[]);
                pass.set_pipeline(&self.temporal);
                pass.dispatch_workgroups(groups[0], groups[1], size[2]);
                hist_w
            } else {
                cur
            };
            let bg = comp(resolved, dummy_in, dummy_in, integ);
            pass.set_bind_group(1, &bg, &[]);
            pass.set_pipeline(&self.integrate);
            pass.dispatch_workgroups(groups[0], groups[1], 1);
        }
        // FIRE-SCENE-LIGHT: this frame's emission lights into a free readback slot
        if scene_light_gain() > 0.0 && !boxes.is_empty() {
            if let Some((buf, state)) = self.read_slots.iter_mut().find(|(_, s)| matches!(s, ReadSlot::Idle)) {
                encoder.copy_buffer_to_buffer(&self.lights, 0, buf, 0, (MAX_BOXES * 32) as u64);
                *state = ReadSlot::Pending(cam);
            }
        }
        let frag = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_fire_froxel_frag_bind"),
            layout: &self.frag_g1,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(integ) },
                wgpu::BindGroupEntry { binding: 6, resource: wgpu::BindingResource::TextureView(&self.shadow_tau_tex.1) },
                wgpu::BindGroupEntry { binding: 7, resource: wgpu::BindingResource::TextureView(&self.shadow0_tau_tex.1) },
            ],
        });
        {
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_fire_froxel_apply"),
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
            pass.set_bind_group(0, march_bind, &[]);
            pass.set_bind_group(1, &frag, &[]);
            match (self.apply_ms.as_ref(), self.depth_ms.as_ref()) {
                (Some((g2, main, edge)), Some(ms_view)) => {
                    let ms_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                        label: Some("wgr_fire_froxel_apply_ms_bind"),
                        layout: g2,
                        entries: &[wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureView(ms_view) }],
                    });
                    pass.set_bind_group(2, &ms_bind, &[]);
                    pass.set_pipeline(main);
                    pass.draw(0..3, 0..1);
                    pass.set_pipeline(edge);
                    pass.draw(0..3, 0..1);
                }
                _ => {
                    pass.set_pipeline(&self.apply);
                    pass.draw(0..3, 0..1);
                }
            }
        }
        if let Some((v, at)) = veil {
            let mut pass = super::FireSystem::veil_pass(encoder, v, at, false);
            pass.set_pipeline(&self.veil);
            pass.set_bind_group(0, march_bind, &[]);
            pass.set_bind_group(1, &frag, &[]);
            pass.draw(0..3, 0..1);
        }
        if temporal {
            self.hist_read = 1 - self.hist_read;
        }
        self.history_valid = true;
        self.prev_vp = vp;
        self.prev_cam = cam;
        self.prev_range = [near, far, ln];
    }
}

#[cfg(test)]
mod apply_ms_tests {
    // AA-SMOKE-MS: the per-sample apply entry points must validate and reach SPIR-V.
    #[test]
    fn froxel_apply_ms_entry_points_reach_spirv() {
        let src = [include_str!("fire_march.wgsl"), include_str!("fire_froxel.wgsl")].concat();
        let module = naga::front::wgsl::parse_str(&src).expect("parse");
        let info = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module).expect("validate");
        for samples in [2.0, 4.0, 8.0] {
            for entry in ["fs_froxel_apply_ms", "fs_froxel_apply_ms_edge", "fs_froxel_apply"] {
                let mut constants = naga::back::PipelineConstants::default();
                constants.insert("ms_count".to_string(), samples);
                let (pm, pi) = naga::back::pipeline_constants::process_overrides(
                    &module, &info, Some((naga::ShaderStage::Fragment, entry)), &constants)
                    .unwrap_or_else(|e| panic!("{entry} x{samples}: overrides: {e}"));
                let mut opts = naga::back::spv::Options::default();
                opts.lang_version = (1, 3);
                let po = naga::back::spv::PipelineOptions { shader_stage: naga::ShaderStage::Fragment, entry_point: entry.to_string() };
                naga::back::spv::write_vec(&pm, &pi, &opts, Some(&po))
                    .unwrap_or_else(|e| panic!("{entry} x{samples}: spv: {e}"));
            }
        }
    }
}
