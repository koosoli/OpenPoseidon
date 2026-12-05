//! PERF-GRASS-MID-CRASTER (test, off by default): the mid ring rasterised once in a compute shader
//! and shaded in fullscreen passes, instead of drawn twice (prepass + colour) by the fixed-function
//! pipeline.
//!
//! Measured 2026-11-03 (memory mid-grass-is-primitive-bound): the mid ring is 19.4 M triangles a
//! pass on the Everon meadow. Rasterising only the prepass in compute saved ~0.2 ms -- the 26 M
//! vertex evaluations, which both paths pay, are most of the cost (1.62 ms of the compute's 2.59 ms,
//! `WGR_GRASS_MID_CRASTER_NORASTER=1`). So the colour pass must not evaluate them again either.
//!
//! `cs_mid_craster` (grass.wgsl, MID_CRASTER) writes a 64-bit key per pixel: reverse-Z depth bits
//! over the triangle id, atomicMax = nearest. `fs_mid_craster_prepass` and `fs_mid_craster_colour`
//! then rebuild each covered pixel's triangle from its id (three vertices, perspective-correct
//! attributes, analytic screen derivatives) and write the prepass depth + normal, and the colour,
//! where the hardware mid draws would have. Both write depth a hair farther
//! (`WGR_GRASS_MID_CRASTER_BIAS`, relative) than the compute found.
//!
//! NOT bit-identical to the hardware path: texture LOD comes from analytic gradients instead of
//! quad differences, and coverage is single-sample at pixel centres. The owner's rule for this one
//! (2026-11-03): a different look is fine if it is as good or better.
//!
//! Needs SHADER_INT64 + SHADER_INT64_ATOMIC_MIN_MAX and a single-sample scene; otherwise the
//! hardware path stays. `WGR_GRASS_MID_CRASTER=1` turns it on (and asks the device for the
//! features); anything else leaves the renderer exactly as before.

pub(crate) const FEATURES: wgpu::Features =
    wgpu::Features::SHADER_INT64.union(wgpu::Features::SHADER_INT64_ATOMIC_MIN_MAX);

/// `WGR_GRASS_MID_CRASTER=1`.
pub(crate) fn requested() -> bool {
    #[cfg(test)]
    if FORCE_FOR_TESTS.with(std::cell::Cell::get) {
        return true;
    }
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    // On by default since 2026-11-03 (Everon meadow, 3440x1440 DLSS Quality: GPU frame 25.5 -> 22.6 ms,
    // images within run-to-run noise); WGR_GRASS_MID_CRASTER=0 is the hardware mid ring.
    *V.get_or_init(|| std::env::var("WGR_GRASS_MID_CRASTER").map_or(true, |v| v.trim() != "0"))
}

#[cfg(test)]
thread_local! {
    /// Per test thread, so a parallel test's Grass::new never sees it.
    pub(crate) static FORCE_FOR_TESTS: std::cell::Cell<bool> = const { std::cell::Cell::new(false) };
}

fn bias() -> f32 {
    static V: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let rel = std::env::var("WGR_GRASS_MID_CRASTER_BIAS")
            .ok()
            .and_then(|v| v.trim().parse::<f32>().ok())
            .filter(|v| v.is_finite() && *v >= 0.0)
            .unwrap_or(1.0e-6);
        1.0 - rel
    })
}

/// grass.wgsl `CrasterParams`: size, then pad.x = the depth bias (f32 bits), pad.y = no_raster.
#[repr(C)]
#[derive(Clone, Copy, bytemuck::Pod, bytemuck::Zeroable)]
struct Params {
    size: [u32; 2],
    bias: f32,
    /// Diagnostic: 1 = evaluate the vertices, skip the rasterisation (WGR_GRASS_MID_CRASTER_NORASTER).
    no_raster: u32,
}

fn no_raster() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("WGR_GRASS_MID_CRASTER_NORASTER").is_ok_and(|v| v.trim() == "1"))
}

pub(crate) struct MidCraster {
    pipeline: wgpu::ComputePipeline,
    layout: wgpu::BindGroupLayout,
    prepass_pipeline: wgpu::RenderPipeline,
    colour_pipeline: wgpu::RenderPipeline,
    colour_no_write_pipeline: wgpu::RenderPipeline,
    render_layout: wgpu::BindGroupLayout,
    params: wgpu::Buffer,
    keys: Option<wgpu::Buffer>,
    bind: Option<wgpu::BindGroup>,
    render_bind: Option<wgpu::BindGroup>,
    size: (u32, u32),
    /// The camera-group offset the keys were rasterised for this frame (None = not this frame).
    camera_offset: std::cell::Cell<Option<u32>>,
}

fn storage_entry(binding: u32, stage: wgpu::ShaderStages, read_only: bool) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: stage,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Storage { read_only },
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

fn uniform_entry(binding: u32, stage: wgpu::ShaderStages) -> wgpu::BindGroupLayoutEntry {
    wgpu::BindGroupLayoutEntry {
        binding,
        visibility: stage,
        ty: wgpu::BindingType::Buffer {
            ty: wgpu::BufferBindingType::Uniform,
            has_dynamic_offset: false,
            min_binding_size: None,
        },
        count: None,
    }
}

impl MidCraster {
    /// None unless requested, the device has the features and the scene is single-sample.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn new(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        terrain_layout: &wgpu::BindGroupLayout,
        data_layout: &wgpu::BindGroupLayout,
        sample_count: u32,
        surface_format: wgpu::TextureFormat,
        shading_constants: &[(&str, f64)],
        log: &mut Vec<String>,
    ) -> Option<Self> {
        if !requested() {
            return None;
        }
        if sample_count != 1 || !device.features().contains(FEATURES) {
            log.push(format!(
                "PERF-GRASS-MID-CRASTER requested but unavailable (msaa {sample_count}x, int64 atomics {})",
                device.features().contains(FEATURES)
            ));
            return None;
        }
        let mut composer = crate::shaders::build_composer();
        composer.capabilities |=
            naga::valid::Capabilities::SHADER_INT64 | naga::valid::Capabilities::SHADER_INT64_ATOMIC_MIN_MAX;
        let shader = crate::shaders::make_module_with_defs(
            device,
            &mut composer,
            "wgr_grass_shader_craster",
            include_str!("grass.wgsl"),
            "grass/grass.wgsl",
            &["MID_CRASTER"],
        );
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_grass_mid_craster_layout"),
            entries: &[
                storage_entry(0, wgpu::ShaderStages::COMPUTE, false),
                uniform_entry(1, wgpu::ShaderStages::COMPUTE),
            ],
        });
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_grass_mid_craster"),
            bind_group_layouts: &[Some(camera_layout), Some(terrain_layout), Some(data_layout), Some(&layout)],
            immediate_size: 0,
        });
        let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_grass_mid_craster"),
            layout: Some(&pl),
            module: &shader,
            entry_point: Some("cs_mid_craster"),
            compilation_options: Default::default(),
            cache: crate::pipeline_cache::get(device),
        });
        let render_layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_grass_mid_craster_render_layout"),
            entries: &[
                uniform_entry(1, wgpu::ShaderStages::FRAGMENT),
                storage_entry(2, wgpu::ShaderStages::FRAGMENT, true),
            ],
        });
        let render_pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_grass_mid_craster_render"),
            bind_group_layouts: &[Some(camera_layout), Some(terrain_layout), Some(data_layout), Some(&render_layout)],
            immediate_size: 0,
        });
        let make = |label: &str, entry: &str, target: wgpu::TextureFormat, depth_write: bool| {
            device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(label),
                layout: Some(&render_pl),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some("vs_craster_full"),
                    compilation_options: Default::default(),
                    buffers: &[],
                },
                primitive: wgpu::PrimitiveState::default(),
                // As the mid ring's own pipelines: GreaterEqual (reverse Z).
                depth_stencil: Some(wgpu::DepthStencilState {
                    format: crate::gfx3d::depth_format(device),
                    depth_write_enabled: Some(depth_write),
                    depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                    stencil: Default::default(),
                    bias: Default::default(),
                }),
                multisample: wgpu::MultisampleState::default(),
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some(entry),
                    compilation_options: wgpu::PipelineCompilationOptions {
                        constants: shading_constants,
                        ..Default::default()
                    },
                    targets: &[Some(wgpu::ColorTargetState {
                        format: target,
                        blend: None,
                        write_mask: wgpu::ColorWrites::ALL,
                    })],
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(device),
            })
        };
        let prepass_pipeline = make(
            "wgr_grass_mid_craster_prepass",
            "fs_mid_craster_prepass",
            crate::gfx3d::NORMAL_FORMAT,
            true,
        );
        let colour_pipeline = make("wgr_grass_mid_craster_colour", "fs_mid_craster_colour", surface_format, true);
        let colour_no_write_pipeline = make(
            "wgr_grass_mid_craster_colour_no_write",
            "fs_mid_craster_colour",
            surface_format,
            false,
        );
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_grass_mid_craster_params"),
            size: std::mem::size_of::<Params>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        log.push(format!(
            "PERF-GRASS-MID-CRASTER on: mid ring rasterised in compute, shaded per pixel; depth bias {:e}",
            1.0 - bias()
        ));
        Some(Self {
            pipeline,
            layout,
            prepass_pipeline,
            colour_pipeline,
            colour_no_write_pipeline,
            render_layout,
            params,
            keys: None,
            bind: None,
            render_bind: None,
            size: (0, 0),
            camera_offset: std::cell::Cell::new(None),
        })
    }

    /// (Re)allocate the key buffer for the scene target size.
    pub(crate) fn prepare(&mut self, device: &wgpu::Device, queue: &wgpu::Queue, size: (u32, u32)) {
        self.camera_offset.set(None);
        if size.0 == 0 || size.1 == 0 {
            return;
        }
        if self.keys.is_none() || self.size != size {
            let keys = device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("wgr_grass_mid_craster_keys"),
                size: size.0 as u64 * size.1 as u64 * 8,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            });
            self.bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_grass_mid_craster_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: keys.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: self.params.as_entire_binding() },
                ],
            }));
            self.render_bind = Some(device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_grass_mid_craster_render_bind"),
                layout: &self.render_layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 1, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 2, resource: keys.as_entire_binding() },
                ],
            }));
            self.keys = Some(keys);
            self.size = size;
        }
        let p = Params { size: [size.0, size.1], bias: bias(), no_raster: u32::from(no_raster()) };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
    }

    /// Clear the keys and rasterise every mid blade. After the mid placement, before the passes.
    #[allow(clippy::too_many_arguments)]
    pub(crate) fn dispatch(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        camera_bind: &wgpu::BindGroup,
        camera_offset: u32,
        terrain_bind: &wgpu::BindGroup,
        mid_data_bind: &wgpu::BindGroup,
        max_mid_instances: u32,
        timers: &crate::gpu_timers::GpuTimers,
    ) {
        let (Some(keys), Some(bind)) = (self.keys.as_ref(), self.bind.as_ref()) else {
            return;
        };
        // Test only: the reserved Whitewater region times this pass (no whitewater pass exists).
        timers.begin(encoder, crate::gpu_timers::Region::Whitewater);
        encoder.clear_buffer(keys, 0, None);
        let threads = max_mid_instances * 6;
        let groups = threads.div_ceil(64);
        let gx = 512u32;
        let gy = groups.div_ceil(gx);
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("wgr_grass_mid_craster"),
            timestamp_writes: None,
        });
        pass.set_pipeline(&self.pipeline);
        pass.set_bind_group(0, camera_bind, &[camera_offset]);
        pass.set_bind_group(1, terrain_bind, &[]);
        pass.set_bind_group(2, mid_data_bind, &[]);
        pass.set_bind_group(3, bind, &[]);
        pass.dispatch_workgroups(gx, gy, 1);
        drop(pass);
        timers.end(encoder, crate::gpu_timers::Region::Whitewater);
        self.camera_offset.set(Some(camera_offset));
    }

    #[cfg(test)]
    pub(crate) fn has_keys(&self) -> bool {
        self.keys.is_some()
    }

    /// Whether this camera's mid ring is drawn from the keys this frame.
    pub(crate) fn covers(&self, camera_offset: u32) -> bool {
        self.camera_offset.get() == Some(camera_offset)
    }

    /// One fullscreen triangle in place of a mid ring draw. `kind` picks the prepass, the colour
    /// pass or its no-depth-write twin, as `Grass::draw` does for the hardware path.
    pub(crate) fn draw(
        &self,
        pass: &mut wgpu::RenderPass<'_>,
        kind: super::GrassPass,
        camera_bind: &wgpu::BindGroup,
        camera_offset: u32,
        terrain_bind: &wgpu::BindGroup,
        mid_data_bind: &wgpu::BindGroup,
    ) {
        let Some(bind) = self.render_bind.as_ref() else {
            return;
        };
        let pipeline = match kind {
            super::GrassPass::Prepass => &self.prepass_pipeline,
            super::GrassPass::Color => &self.colour_pipeline,
            super::GrassPass::ColorNoWrite => &self.colour_no_write_pipeline,
        };
        pass.set_pipeline(pipeline);
        pass.set_bind_group(0, camera_bind, &[camera_offset]);
        pass.set_bind_group(1, terrain_bind, &[]);
        pass.set_bind_group(2, mid_data_bind, &[]);
        pass.set_bind_group(3, bind, &[]);
        pass.draw(0..3, 0..1);
    }
}

#[cfg(test)]
mod tests {
    // CPU only (no device): the MID_CRASTER variant of grass.wgsl composes and validates with the
    // int64 capabilities, and the plain module still composes without them.
    #[test]
    fn craster_variant_composes_and_validates() {
        let compose = |defs: &[&str], int64: bool| {
            let mut composer = crate::shaders::build_composer();
            if int64 {
                composer.capabilities |= naga::valid::Capabilities::SHADER_INT64
                    | naga::valid::Capabilities::SHADER_INT64_ATOMIC_MIN_MAX;
            }
            let mut shader_defs = crate::shaders::shader_defs();
            for d in defs {
                shader_defs.insert((*d).to_string(), naga_oil::compose::ShaderDefValue::Bool(true));
            }
            composer
                .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: include_str!("grass.wgsl"),
                    file_path: "grass/grass.wgsl",
                    shader_defs,
                    ..Default::default()
                })
                .map_err(|e| e.emit_to_string(&composer))
        };
        let module = compose(&["MID_CRASTER"], true).unwrap_or_else(|e| panic!("{e}"));
        for entry in ["cs_mid_craster", "vs_craster_full", "fs_mid_craster_prepass", "fs_mid_craster_colour"] {
            assert!(module.entry_points.iter().any(|e| e.name == entry), "missing {entry}");
        }
        let plain = compose(&[], false).unwrap_or_else(|e| panic!("{e}"));
        assert!(!plain.entry_points.iter().any(|e| e.name == "cs_mid_craster"));
    }
}
