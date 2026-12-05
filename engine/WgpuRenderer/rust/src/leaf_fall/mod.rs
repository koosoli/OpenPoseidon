//! LEAFFALL-001: leaves the wind tears off the trees around the camera.
//!
//! A ring of `SLOTS` leaves simulated and drawn entirely on the GPU (`leaf_fall.wgsl`). New leaves
//! are placed only where the terrain's canopy map has a crown (the same map the crown AO and
//! canopy shadows read, frame group binding 10), at a rate that follows the wind and its gusts
//! (`frame.foliaged` / `frame.foliagee`, the sway inputs every tree already uses). They drift with
//! the wind, tumble, fall slowly, land on the terrain (its heightmap, as mud lands) and lie there
//! a few seconds before fading out.
//!
//! Cost is bounded by the ring: one 64-wide compute dispatch over `SLOTS` and one instanced draw
//! of six vertices per slot (free slots collapse off-screen in the vertex shader). The leaves are
//! opaque with a dithered fade, so they need neither blending nor a sort, and they read the scene
//! depth without writing it.
//!
//! LEAFFALL-002: leaves also collide with the scene depth (roofs, walls, objects);
//! `WGR_LEAF_FALL_COLLIDE=0` restores terrain-only landing.
//!
//! `WGR_LEAF_FALL=0` switches them off; `WGR_LEAF_FALL_RATE` (leaves per second at the reference
//! wind, default 60), `WGR_LEAF_FALL_RADIUS` (m, default 55) and `WGR_LEAF_FALL_WIND` (wind speed in
//! m/s that the reference sway stands for, default 6) tune them.

use std::time::Instant;

/// Ring size: the most leaves alive at once.
pub const SLOTS: u32 = 4096;
const LEAF_STRIDE: u64 = 48;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, bytemuck::Pod, bytemuck::Zeroable)]
pub struct LeafParams {
    pub a: [f32; 4],
    pub b: [f32; 4],
    pub hm: [f32; 4],
    pub c: [f32; 4],
    /// x depth collision on, y thickness band (m)
    pub d: [f32; 4],
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse().ok()).unwrap_or(default)
}

pub fn enabled_from_env() -> bool {
    std::env::var("WGR_LEAF_FALL").map(|v| v.trim() != "0").unwrap_or(true)
}

/// LEAFFALL-002: collide leaves with the scene depth. `WGR_LEAF_FALL_COLLIDE=0` restores the
/// terrain-only behaviour.
pub fn collide_from_env() -> bool {
    std::env::var("WGR_LEAF_FALL_COLLIDE").map(|v| v.trim() != "0").unwrap_or(true)
}

pub struct LeafFall {
    layout: wgpu::BindGroupLayout,
    update: wgpu::ComputePipeline,
    draw: wgpu::RenderPipeline,
    mask: wgpu::RenderPipeline,
    // this frame's group-1 bind and main-camera offset, for the reactive-mask pass after the scene
    mask_input: Option<(wgpu::BindGroup, u32)>,
    params: wgpu::Buffer,
    leaves: wgpu::Buffer,
    dummy_height: wgpu::TextureView,
    dummy_depth: wgpu::TextureView,
    collide: bool,
    last: Option<Instant>,
    clock: f32,
    frame: u32,
    initialised: bool,
    rate: f32,
    radius: f32,
    wind: f32,
    size: f32,
}

impl LeafFall {
    pub fn new(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_leaf_fall_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE | wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 1,
                    // vertex-stage read_write storage: VERTEX_WRITABLE_STORAGE is a hard
                    // requirement of this renderer already (GPU grass)
                    visibility: wgpu::ShaderStages::COMPUTE | wgpu::ShaderStages::VERTEX,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Storage { read_only: false },
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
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
            "wgr_leaf_fall_shader",
            include_str!("leaf_fall.wgsl"),
            "leaf_fall/leaf_fall.wgsl",
        );
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_leaf_fall_pl"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout)],
            immediate_size: 0,
        });
        let linear = if color_format == wgpu::TextureFormat::Rgba16Float { 1.0 } else { 0.0 };
        let update = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_leaf_fall_update"),
            layout: Some(&pl),
            module: &shader,
            entry_point: Some("cs_update"),
            compilation_options: wgpu::PipelineCompilationOptions {
                constants: &[("linear", linear)],
                ..Default::default()
            },
            cache: crate::pipeline_cache::get(device),
        });
        let draw = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_leaf_fall_draw"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_leaf"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[("linear", linear)],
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
            multisample: wgpu::MultisampleState { count: sample_count, ..Default::default() },
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_leaf"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[("linear", linear)],
                    ..Default::default()
                },
                targets: &[Some(wgpu::ColorTargetState {
                    format: color_format,
                    blend: None,
                    write_mask: wgpu::ColorWrites::ALL,
                })],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        // reactive mask: no depth, single sample, max-blended R8 (water_tw/spray.rs mask_target)
        let mask = device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
            label: Some("wgr_leaf_fall_mask"),
            layout: Some(&pl),
            vertex: wgpu::VertexState {
                module: &shader,
                entry_point: Some("vs_leaf"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[("linear", linear)],
                    ..Default::default()
                },
                buffers: &[],
            },
            primitive: wgpu::PrimitiveState {
                topology: wgpu::PrimitiveTopology::TriangleList,
                cull_mode: None,
                ..Default::default()
            },
            depth_stencil: None,
            multisample: wgpu::MultisampleState::default(),
            fragment: Some(wgpu::FragmentState {
                module: &shader,
                entry_point: Some("fs_leaf_mask"),
                compilation_options: wgpu::PipelineCompilationOptions {
                    constants: &[("linear", linear)],
                    ..Default::default()
                },
                targets: &[Some(crate::water_tw::spray::mask_target())],
            }),
            multiview_mask: None,
            cache: crate::pipeline_cache::get(device),
        });
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_leaf_fall_params"),
            size: std::mem::size_of::<LeafParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let leaves = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_leaf_fall_leaves"),
            size: SLOTS as u64 * LEAF_STRIDE,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let dummy = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_leaf_fall_dummy_height"),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::R32Float,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        let dummy_d = device.create_texture(&wgpu::TextureDescriptor {
            label: Some("wgr_leaf_fall_dummy_depth"),
            size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: wgpu::TextureFormat::Depth32Float,
            usage: wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
        });
        Self {
            layout,
            update,
            draw,
            mask,
            mask_input: None,
            params,
            leaves,
            dummy_height: dummy.create_view(&wgpu::TextureViewDescriptor::default()),
            dummy_depth: dummy_d.create_view(&wgpu::TextureViewDescriptor::default()),
            collide: collide_from_env(),
            last: None,
            clock: 0.0,
            frame: 0,
            initialised: false,
            rate: env_f32("WGR_LEAF_FALL_RATE", 60.0).max(0.0),
            radius: env_f32("WGR_LEAF_FALL_RADIUS", 55.0).clamp(5.0, 200.0),
            wind: env_f32("WGR_LEAF_FALL_WIND", 6.0).max(0.0),
            size: env_f32("WGR_LEAF_FALL_SIZE", 0.075).clamp(0.01, 2.0),
        }
    }

    /// Simulate one step and draw. `target`/`depth`: the scene colour and depth of the main world
    /// segment (depth read only); `camera`/`camera_offset`: the frame group of the main camera;
    /// `reference_sway`: the sway strength (frame.foliaged.x) that counts as "the reference wind".
    #[allow(clippy::too_many_arguments)]
    pub fn record(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        target: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        scene_depth: Option<&wgpu::TextureView>,
        camera: &wgpu::BindGroup,
        camera_offset: u32,
        terrain: &crate::terrain::Terrain,
        reference_sway: f32,
    ) {
        // VFX-VIDEO: real time, or the capture's pinned game-time step (frame_clock.rs)
        let dt = crate::frame_clock::frame_dt(&mut self.last, 1.0 / 60.0).clamp(0.0, 0.1);
        self.clock += dt;
        self.frame = self.frame.wrapping_add(1);
        if !self.initialised {
            let free = vec![[0.0f32, 0.0, 0.0, -1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0]; SLOTS as usize];
            queue.write_buffer(&self.leaves, 0, bytemuck::cast_slice(&free));
            self.initialised = true;
        }
        let tp = terrain.params();
        let have_ground = terrain.has_heightmap();
        let p = LeafParams {
            a: [dt, self.clock, (self.frame % 1_000_000) as f32, SLOTS as f32],
            b: [self.radius, self.rate, self.wind, reference_sway.max(1.0e-3)],
            hm: [tp.world_origin.x, tp.world_origin.y, tp.terrain_grid, if have_ground { 1.0 } else { 0.0 }],
            c: [tp.hm_width.max(1) as f32, tp.hm_height.max(1) as f32, if have_ground { 1.0 } else { 0.0 }, self.size],
            d: [if self.collide && scene_depth.is_some() { 1.0 } else { 0.0 }, 0.3, 0.0, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        let height = if have_ground { terrain.heightmap_view() } else { self.dummy_height.clone() };
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_leaf_fall_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: self.leaves.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&height) },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(scene_depth.unwrap_or(&self.dummy_depth)),
                },
            ],
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_leaf_fall_update"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.update);
            pass.set_bind_group(0, camera, &[camera_offset]);
            pass.set_bind_group(1, &bind, &[]);
            pass.dispatch_workgroups(SLOTS.div_ceil(64), 1, 1);
        }
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_leaf_fall_draw"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: depth,
                depth_ops: None,
                stencil_ops: None,
            }),
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.draw);
        pass.set_bind_group(0, camera, &[camera_offset]);
        pass.set_bind_group(1, &bind, &[]);
        pass.draw(0..6, 0..SLOTS);
        drop(pass);
        self.mask_input = Some((bind, camera_offset));
    }

    /// The leaves into the upscalers' reactive mask (R8, render size): they write no motion
    /// vectors, so the temporal upscaler takes the current frame where they are. After `record`
    /// in the same frame; `camera` is the frame group `record` used.
    pub fn draw_mask(&mut self, encoder: &mut wgpu::CommandEncoder, mask: &wgpu::TextureView, camera: &wgpu::BindGroup) {
        let Some((bind, offset)) = self.mask_input.take() else { return };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_leaf_fall_mask"),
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
        pass.set_bind_group(0, camera, &[offset]);
        pass.set_bind_group(1, &bind, &[]);
        pass.draw(0..6, 0..SLOTS);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn params_block_is_five_vec4() {
        assert_eq!(std::mem::size_of::<LeafParams>(), 80);
    }

    #[test]
    fn the_shader_composes_and_validates() {
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: include_str!("leaf_fall.wgsl"),
                file_path: "leaf_fall/leaf_fall.wgsl",
                shader_defs: crate::shaders::shader_defs(),
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("leaf_fall.wgsl: {}", e.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("leaf_fall.wgsl validates");
    }
}
