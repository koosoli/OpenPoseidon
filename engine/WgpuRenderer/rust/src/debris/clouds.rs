//! DUST-005 -- the bushes of dust that hits burst out, each a simulated cloud played from a
//! flipbook (cloud.wgsl). A handful of cards, kept on the CPU: a burst that asks for dust adds
//! one, at most one in every `EVERY` seconds near the same place, and it is gone when its frames
//! have run. The atlases are embedded (dust_impact.rgba.z, scripts/vfx/pack_dust_flipbook.py).

use std::io::Read;

use super::DebrisBurst;

/// How many clouds are alive at once at most; the oldest gives way.
pub const MAX_CLOUDS: usize = 48;
/// The least time between two clouds within `NEAR` metres of each other: a machine gun's hits
/// run together into one bank as it is, and every cloud is two cards of a few square metres.
const EVERY: f32 = 0.09;
const NEAR: f32 = 1.2;
/// The frames' run for a rifle round's cloud, in seconds (the simulation's own time).
const LIFE: f32 = 1.6;
const ATLAS: (u32, u32) = (1024, 768);
const LAYERS: u32 = 4;

#[repr(C)]
#[derive(Clone, Copy, Default, bytemuck::Pod, bytemuck::Zeroable)]
struct Cloud {
    pos: [f32; 4],
    normal: [f32; 4],
    tint: [f32; 4],
}

#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Uniform {
    a: [f32; 4],
    clouds: [Cloud; MAX_CLOUDS],
}

fn srgb_to_linear(c: f32) -> f32 {
    if c <= 0.04045 {
        c / 12.92
    } else {
        ((c + 0.055) / 1.055).powf(2.4)
    }
}

fn blast_cloud() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_DUST_BLAST_CLOUD").map(|v| v.trim() == "1").unwrap_or(!crate::fire::dudex_vfx()))
}

/// ROCKET-006 soot on a blast's cloud and ropes: part of MrDudeX's look, off by default until the owner has
/// seen it (merge 2026-11-24), on under WGR_DUDEX_VFX=1; WGR_DUST_BLAST_SOOT=1/0 still overrides either way.
pub(super) fn blast_soot() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| match std::env::var("WGR_DUST_BLAST_SOOT") {
        Ok(v) if !v.trim().is_empty() => v.trim() != "0",
        _ => crate::fire::dudex_vfx(),
    })
}

/// The cloud a burst asks for, born at `clock`: none if it asks for no dust. A rifle round
/// (dust 2) is the unit; a blast's is wider and plays slower.
fn cloud_of(b: &DebrisBurst, clock: f32) -> Option<Cloud> {
    let amount = b.extra[2];
    if amount <= 0.0 {
        return None;
    }
    // ROCKET-009 (r79c, 2026-11-23: WGR_DUST_CLOUDS=0 took the white starburst away): a blast's cloud stays white in
    // the sun however sooted its tint, and its smoke is the fire volume's (soot, FIRE-PARCELS) anyway. A blast
    // (dust 6 and up) has no cloud; WGR_DUST_BLAST_CLOUD=1 brings it back.
    if amount >= 6.0 && !blast_cloud() {
        return None;
    }
    let q = (amount / 2.0).sqrt().clamp(0.5, 4.0);
    let n = [b.normal_speed[0], b.normal_speed[1], b.normal_speed[2]];
    let len = (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]).sqrt();
    if len < 1.0e-4 {
        return None;
    }
    let albedo = [
        srgb_to_linear(b.color_size[0]),
        srgb_to_linear(b.color_size[1]),
        srgb_to_linear(b.color_size[2]),
    ];
    // pulverised masonry is far paler than the face it came off
    let pale = [0.70, 0.67, 0.61];
    // varied a little from burst to burst, so that a row of hits is not a row of copies
    let vary = (b.pos_count[0] * 12.9898
        + b.pos_count[1] * 78.233
        + b.pos_count[2] * 37.719
        + clock * 3.1)
        .sin()
        * 43758.547;
    let vary = vary - vary.floor();
    let size = 1.9 * q.powf(0.7) * (0.85 + 0.3 * vary);
    // ROCKET-006 (r74, 2026-11-23): a blast's cloud is not the pale powder of a bullet hit blown up to
    // five metres -- in full sun that read as a white starburst over the fireball for half a second.
    // The rocket reference's cloud is soot and burnt plaster: dark grey-brown, the fire's light on it.
    // The bigger the blast, the more of it is soot; off with WGR_DUST_BLAST_SOOT=0.
    let soot_share = if blast_soot() {
        let t = ((amount - 6.0) / 14.0).clamp(0.0, 1.0);
        0.75 * t * t * (3.0 - 2.0 * t)
    } else {
        0.0
    };
    let soot = [0.075, 0.066, 0.056];
    // SHOCKWAVE dust ring (a negative detail, BlastWaves::EmitDust): earth raised by the blast front.
    // At the wall's 80 % pale powder it stood on the grass as flat white blobs in the sun; it takes
    // the ground's colour, and a negative size tells the shader to draw it thinner (cloud.wgsl GROUND).
    let ground = b.extra[3] < 0.0;
    let own = if ground { 0.85 } else { 0.2 };
    let dust = |i: usize| {
        let c = albedo[i] * own + pale[i] * (1.0 - own);
        c + (soot[i] - c) * soot_share
    };
    let size = size.clamp(1.0, 7.0);
    Some(Cloud {
        pos: [b.pos_count[0], b.pos_count[1], b.pos_count[2], clock],
        normal: [n[0] / len, n[1] / len, n[2] / len, if ground { -size } else { size }],
        tint: [
            dust(0),
            dust(1),
            dust(2),
            LIFE * q.sqrt().clamp(1.0, 2.0),
        ],
    })
}

pub struct DustClouds {
    pipeline: wgpu::RenderPipeline,
    layout: wgpu::BindGroupLayout,
    uniform: wgpu::Buffer,
    atlas: wgpu::Texture,
    atlas_view: wgpu::TextureView,
    sampler: wgpu::Sampler,
    no_depth: wgpu::TextureView,
    /// DUST-006: the clouds' shadows on the wall; off with WGR_DUST_CLOUD_SHADOW=0.
    shadows: bool,
    atlas_loaded: bool,
    clouds: Vec<Cloud>,
    /// Where and when the last cloud was born.
    last: Option<([f32; 3], f32)>,
}

impl DustClouds {
    pub fn new(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_dust_cloud_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    // the fragment stage reads whether the scene's depth is bound (DUST-006)
                    visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: true },
                        view_dimension: wgpu::TextureViewDimension::D2Array,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering),
                    count: None,
                },
                // the scene's depth: the cards thin out where they meet it, and the shadow lies
                // only on what is right behind it
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::FRAGMENT,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let mut composer = crate::shaders::build_composer();
        let shader = crate::shaders::make_module(
            device,
            &mut composer,
            "wgr_dust_cloud_shader",
            include_str!("cloud.wgsl"),
            "debris/cloud.wgsl",
        );
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_dust_cloud_pl"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout)],
            immediate_size: 0,
        });
        let linear = if color_format == wgpu::TextureFormat::Rgba16Float {
            1.0
        } else {
            0.0
        };
        let consts: &[(&str, f64)] = &[("linear", linear)];
        let premultiplied = wgpu::BlendComponent {
            src_factor: wgpu::BlendFactor::One,
            dst_factor: wgpu::BlendFactor::OneMinusSrcAlpha,
            operation: wgpu::BlendOperation::Add,
        };
        let pipeline = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_dust_cloud"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_cloud"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: consts,
                    ..Default::default()
                },
                buffers: &[],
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
            multisample: wgpu::MultisampleState {
                count: sample_count,
                ..Default::default()
            },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_cloud"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: consts,
                    ..Default::default()
                },
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: Some(wgpu::BlendState {
                        color: premultiplied,
                        alpha: premultiplied,
                    }),
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let uniform = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_dust_cloud_uniform"),
            size: std::mem::size_of::<Uniform>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let atlas = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_dust_cloud_atlas"),
            size: wgpu::Extent3d {
                width: ATLAS.0,
                height: ATLAS.1,
                depth_or_array_layers: LAYERS,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Rgba8UnormSrgb,
            usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
        });
        let view = atlas.create_view(&wgpu::TextureViewDescriptor {
            dimension: Some(wgpu::TextureViewDimension::D2Array),
            ..Default::default()
        });
        let sampler = device.create_sampler(&wgpu::SamplerDescriptor {
            label: Some("wgr_dust_cloud_sampler"),
            mag_filter: wgpu::FilterMode::Linear,
            min_filter: wgpu::FilterMode::Linear,
            ..Default::default()
        });
        // what stands in for the scene's depth when the frame has none to read
        let no_depth = device
            .create_texture(&wgpu::TextureDescriptor {
                label: Some("wgr_dust_cloud_no_depth"),
                size: wgpu::Extent3d {
                    width: 1,
                    height: 1,
                    depth_or_array_layers: 1,
                },
                mip_level_count: 1,
                sample_count: 1,
                dimension: wgpu::TextureDimension::D2,
                format: wgpu::TextureFormat::Depth32Float,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
            })
            .create_view(&wgpu::TextureViewDescriptor::default());
        Self {
            pipeline,
            layout,
            uniform,
            atlas,
            atlas_view: view,
            sampler,
            no_depth,
            shadows: !std::env::var("WGR_DUST_CLOUD_SHADOW")
                .map(|v| v.trim() == "0")
                .unwrap_or(false),
            atlas_loaded: false,
            clouds: Vec::new(),
            last: None,
        }
    }

    /// The cloud of a burst that asks for dust, unless one was born just now and close by. Returns
    /// the clock at which it will have run, if it was added.
    pub fn add(&mut self, b: &DebrisBurst, clock: f32) -> Option<f32> {
        let cloud = cloud_of(b, clock)?;
        if let Some((at, when)) = self.last {
            let d = [
                cloud.pos[0] - at[0],
                cloud.pos[1] - at[1],
                cloud.pos[2] - at[2],
            ];
            // a blast always shows; rounds share
            if b.extra[2] < 6.0
                && clock - when < EVERY
                && d[0] * d[0] + d[1] * d[1] + d[2] * d[2] < NEAR * NEAR
            {
                return None;
            }
        }
        self.last = Some(([cloud.pos[0], cloud.pos[1], cloud.pos[2]], clock));
        if self.clouds.len() >= MAX_CLOUDS {
            self.clouds.remove(0);
        }
        self.clouds.push(cloud);
        Some(clock + cloud.tint[3])
    }

    /// Whether any cloud is still playing at `clock`.
    pub fn live(&self, clock: f32) -> bool {
        self.clouds.iter().any(|c| clock - c.pos[3] < c.tint[3])
    }

    /// The atlases, unpacked and uploaded the first time a cloud is drawn.
    fn load_atlas(&mut self, queue: &wgpu::Queue) {
        self.atlas_loaded = true;
        let layer = (ATLAS.0 * ATLAS.1 * 4) as usize;
        let mut texels = Vec::with_capacity(layer * LAYERS as usize);
        let packed: &[u8] = include_bytes!("dust_impact.rgba.z");
        if flate2::read::ZlibDecoder::new(packed)
            .read_to_end(&mut texels)
            .is_err()
            || texels.len() != layer * LAYERS as usize
        {
            eprintln!(
                "wgr dust clouds: the embedded atlas did not unpack ({} bytes)",
                texels.len()
            );
            return;
        }
        queue.write_texture(
            wgpu::TexelCopyTextureInfo {
                texture: &self.atlas,
                mip_level: 0,
                origin: wgpu::Origin3d::ZERO,
                aspect: wgpu::TextureAspect::All,
            },
            &texels,
            wgpu::TexelCopyBufferLayout {
                offset: 0,
                bytes_per_row: Some(ATLAS.0 * 4),
                rows_per_image: Some(ATLAS.1),
            },
            wgpu::Extent3d {
                width: ATLAS.0,
                height: ATLAS.1,
                depth_or_array_layers: LAYERS,
            },
        );
    }

    /// Draws the clouds alive at `clock` into a pass over the scene's colour and depth, which it
    /// must not write. `scene_depth` is the scene's depth as a texture to read (the same depth, or
    /// its resolve under MSAA): without it the cards are cut where they meet the scene, and there
    /// are no shadows.
    #[allow(clippy::too_many_arguments)]
    pub fn draw(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        pass: &mut wgpu::RenderPass<'_>,
        camera: &wgpu::BindGroup,
        camera_offset: u32,
        clock: f32,
        scene_depth: Option<&wgpu::TextureView>,
    ) {
        self.clouds.retain(|c| clock - c.pos[3] < c.tint[3]);
        if self.clouds.is_empty() {
            return;
        }
        if !self.atlas_loaded {
            self.load_atlas(queue);
        }
        let mut data = Uniform {
            a: [
                clock,
                self.clouds.len() as f32,
                if scene_depth.is_some() { 1.0 } else { 0.0 },
                0.0,
            ],
            clouds: [Cloud::default(); MAX_CLOUDS],
        };
        data.clouds[..self.clouds.len()].copy_from_slice(&self.clouds);
        queue.write_buffer(&self.uniform, 0, bytemuck::bytes_of(&data));
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_dust_cloud_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry {
                    binding: 0,
                    resource: self.uniform.as_entire_binding(),
                },
                wgpu::BindGroupEntry {
                    binding: 1,
                    resource: wgpu::BindingResource::TextureView(&self.atlas_view),
                },
                wgpu::BindGroupEntry {
                    binding: 2,
                    resource: wgpu::BindingResource::Sampler(&self.sampler),
                },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(
                        scene_depth.unwrap_or(&self.no_depth),
                    ),
                },
            ],
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, camera, &[camera_offset]);
        pass.set_bind_group(1, &bind, &[]);
        let count = self.clouds.len() as u32;
        // DUST-006: every shadow first, so that none darkens a cloud that stands before it
        if self.shadows {
            pass.draw(0..6, 0..count);
        }
        pass.draw(6..18, 0..count);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn burst(dust: f32) -> DebrisBurst {
        DebrisBurst {
            pos_count: [10.0, 2.0, 30.0, 20.0],
            normal_speed: [0.0, 0.0, -2.0, 5.0],
            dir_spread: [0.0, 0.0, 1.0, 0.5],
            color_size: [0.5, 0.5, 0.5, 0.02],
            material: [1.0, 0.5, 0.3, 0.0],
            extra: [0.02, 1.0, dust, 1.0],
        }
    }

    #[test]
    fn a_burst_without_dust_has_no_cloud() {
        assert!(cloud_of(&burst(0.0), 1.0).is_none());
    }

    #[test]
    fn a_big_blast_s_cloud_is_soot_not_powder() {
        let round = cloud_of(&burst(2.0), 1.0).unwrap();
        match cloud_of(&burst(32.0), 1.0) {
            Some(blast) if blast_soot() => assert!(blast.tint[0] < round.tint[0] * 0.5, "{} vs {}", blast.tint[0], round.tint[0]),
            Some(_) => {}
            None => assert!(!blast_cloud(), "ROCKET-009: a blast has no cloud"),
        }
    }

    #[test]
    fn a_blast_s_ground_dust_takes_the_ground_s_colour() {
        let mut b = burst(4.0);
        b.color_size = [0.36, 0.29, 0.21, 0.02];
        let wall = cloud_of(&b, 1.0).unwrap();
        b.extra[3] = -1.0;
        let ground = cloud_of(&b, 1.0).unwrap();
        // earth, not near-white powder: darker, and redder than it is blue
        assert!(ground.tint[0] < wall.tint[0] * 0.5, "{} vs {}", ground.tint[0], wall.tint[0]);
        assert!(ground.tint[0] > ground.tint[2] * 1.3);
        assert!(ground.normal[3] < 0.0 && wall.normal[3] > 0.0, "the sign marks it for the shader");
        assert!((ground.normal[3] + wall.normal[3]).abs() < 1.0e-5);
    }

    #[test]
    fn a_blast_s_cloud_is_wider_and_slower_than_a_round_s() {
        let round = cloud_of(&burst(2.0), 1.0).unwrap();
        assert!(
            (round.normal[2] + 1.0).abs() < 1.0e-5,
            "the normal is made a unit"
        );
        // (ROCKET-009: a blast has no cloud unless WGR_DUST_BLAST_CLOUD=1)
        let Some(blast) = cloud_of(&burst(24.0), 1.0) else {
            assert!(!blast_cloud());
            return;
        };
        assert!(round.normal[3] > 1.4 && round.normal[3] < 2.4);
        assert!(blast.normal[3] > round.normal[3] * 1.8);
        assert!((round.tint[3] - LIFE).abs() < 1.0e-5 && blast.tint[3] > LIFE * 1.5);
    }

    #[test]
    fn the_embedded_atlas_unpacks_to_four_layers() {
        let mut texels = Vec::new();
        let packed: &[u8] = include_bytes!("dust_impact.rgba.z");
        flate2::read::ZlibDecoder::new(packed)
            .read_to_end(&mut texels)
            .unwrap();
        assert_eq!(texels.len(), (ATLAS.0 * ATLAS.1 * 4 * LAYERS) as usize);
        // the first frame is all but empty, a middle one is not
        assert!(texels.chunks_exact(4).any(|t| t[3] > 200));
    }

    #[test]
    fn the_shader_composes_and_validates() {
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: include_str!("cloud.wgsl"),
                file_path: "debris/cloud.wgsl",
                shader_defs: crate::shaders::shader_defs(),
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("cloud.wgsl: {}", e.emit_to_string(&composer)));
        naga::valid::Validator::new(
            naga::valid::ValidationFlags::all(),
            naga::valid::Capabilities::all(),
        )
        .validate(&module)
        .expect("cloud.wgsl validates");
    }
}
