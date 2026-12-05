// Eigener Workspace (siehe README.md), nicht Teil des Repo-Workspaces.
// UMBAU-A2 Mikro-Benchmark: Kosten von encoder.finish() fuer N Draws, die je Draw eine Gruppe mit
// dynamischem Offset neu setzen -- einmal als Gruppe 1 vor einem Bindless-Array (wie shader3d heute),
// einmal als letzte Gruppe hinter dem Bindless-Array.
use std::time::Instant;

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let tex_n: u32 = args.get(1).and_then(|s| s.parse().ok()).unwrap_or(925);
    let draws: u32 = args.get(2).and_then(|s| s.parse().ok()).unwrap_or(2000);
    pollster::block_on(run(tex_n, draws));
}

const PAL: u64 = 256; // Abstand der dynamischen Offsets

fn shader(palette_group: u32) -> String {
    format!(r#"
enable wgpu_binding_array;
@group(0) @binding(0) var<uniform> cam: vec4<f32>;
@group({pg}) @binding(0) var<uniform> pal: vec4<f32>;
@group(2) @binding(0) var textures: binding_array<texture_2d<f32>>;
@group(3) @binding(0) var samp: sampler;
{extra}
@vertex fn vs(@builtin(vertex_index) i: u32) -> @builtin(position) vec4<f32> {{
    let x = f32(i & 1u) * 0.01 + pal.x * 0.0 + cam.x * 0.0;
    return vec4<f32>(x, f32(i >> 1u) * 0.01, 0.5, 1.0);
}}
@fragment fn fs() -> @location(0) vec4<f32> {{
    return textureSampleLevel(textures[0], samp, vec2<f32>(0.5), 0.0) {extra_use};
}}
"#,
        pg = palette_group,
        extra = if palette_group == 1 { "" } else { "@group(1) @binding(0) var<uniform> stat: vec4<f32>;" },
        extra_use = if palette_group == 1 { "" } else { "+ stat * 0.0" })
}

async fn run(tex_n: u32, draws: u32) {
    let noop = std::env::var("NOOP").is_ok();
    let mut idesc = wgpu::InstanceDescriptor { backends: if noop { wgpu::Backends::NOOP } else { wgpu::Backends::VULKAN }, ..wgpu::InstanceDescriptor::new_without_display_handle() };
    if noop { idesc.backend_options.noop = wgpu::NoopBackendOptions { features: Some(wgpu::Features::all()), limits: Some(wgpu::Limits { max_binding_array_elements_per_shader_stage: 500000, max_bind_groups: 8, ..wgpu::Limits::default() }), ..wgpu::NoopBackendOptions::enabled() }; }
    let instance = wgpu::Instance::new(idesc);
    let adapter = instance.request_adapter(&wgpu::RequestAdapterOptions::default()).await.expect("adapter");
    eprintln!("Adapter: {:?}", adapter.get_info().name);
    let features = wgpu::Features::TEXTURE_BINDING_ARRAY | wgpu::Features::PARTIALLY_BOUND_BINDING_ARRAY;
    let mut limits = wgpu::Limits::default();
    limits.max_binding_array_elements_per_shader_stage = adapter.limits().max_binding_array_elements_per_shader_stage;
    limits.max_bind_groups = 5;
    let (device, queue) = adapter.request_device(&wgpu::DeviceDescriptor { required_features: features, required_limits: limits, ..Default::default() }).await.expect("device");

    let ubo_layout = |dynamic: bool| device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: None, entries: &[wgpu::BindGroupLayoutEntry {
        binding: 0, visibility: wgpu::ShaderStages::VERTEX_FRAGMENT,
        ty: wgpu::BindingType::Buffer { ty: wgpu::BufferBindingType::Uniform, has_dynamic_offset: dynamic, min_binding_size: wgpu::BufferSize::new(16) }, count: None }] });
    let cam_l = ubo_layout(false);
    let pal_l = ubo_layout(true);
    let stat_l = ubo_layout(false);
    let tex_l = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: None, entries: &[wgpu::BindGroupLayoutEntry {
        binding: 0, visibility: wgpu::ShaderStages::FRAGMENT,
        ty: wgpu::BindingType::Texture { sample_type: wgpu::TextureSampleType::Float { filterable: true }, view_dimension: wgpu::TextureViewDimension::D2, multisampled: false },
        count: std::num::NonZeroU32::new(tex_n) }] });
    let samp_l = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor { label: None, entries: &[wgpu::BindGroupLayoutEntry {
        binding: 0, visibility: wgpu::ShaderStages::FRAGMENT, ty: wgpu::BindingType::Sampler(wgpu::SamplerBindingType::Filtering), count: None }] });

    let ubuf = device.create_buffer(&wgpu::BufferDescriptor { label: None, size: PAL * (draws as u64 + 1), usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST, mapped_at_creation: false });
    let whole = |l: &wgpu::BindGroupLayout, size: u64| device.create_bind_group(&wgpu::BindGroupDescriptor { label: None, layout: l, entries: &[wgpu::BindGroupEntry {
        binding: 0, resource: wgpu::BindingResource::Buffer(wgpu::BufferBinding { buffer: &ubuf, offset: 0, size: wgpu::BufferSize::new(size) }) }] });
    let cam_g = whole(&cam_l, 16);
    let pal_g = whole(&pal_l, 16);
    let stat_g = whole(&stat_l, 16);
    let texs: Vec<wgpu::TextureView> = (0..tex_n).map(|_| device.create_texture(&wgpu::TextureDescriptor { label: None,
        size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 }, mip_level_count: 1, sample_count: 1, dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba8Unorm, usage: wgpu::TextureUsages::TEXTURE_BINDING | wgpu::TextureUsages::COPY_DST, view_formats: &[] })
        ).map(|t| { queue.write_texture(t.as_image_copy(), &[255u8; 4], wgpu::TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(4), rows_per_image: Some(1) }, wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 }); t.create_view(&Default::default()) }).collect();
    queue.submit([]);
    let _ = device.poll(wgpu::PollType::wait_indefinitely());
    let refs: Vec<&wgpu::TextureView> = texs.iter().collect();
    let tex_g = device.create_bind_group(&wgpu::BindGroupDescriptor { label: None, layout: &tex_l, entries: &[wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::TextureViewArray(&refs) }] });
    let sampler = device.create_sampler(&Default::default());
    let samp_g = device.create_bind_group(&wgpu::BindGroupDescriptor { label: None, layout: &samp_l, entries: &[wgpu::BindGroupEntry { binding: 0, resource: wgpu::BindingResource::Sampler(&sampler) }] });

    let target = device.create_texture(&wgpu::TextureDescriptor { label: None, size: wgpu::Extent3d { width: 64, height: 64, depth_or_array_layers: 1 }, mip_level_count: 1, sample_count: 1,
        dimension: wgpu::TextureDimension::D2, format: wgpu::TextureFormat::Rgba8Unorm, usage: wgpu::TextureUsages::RENDER_ATTACHMENT, view_formats: &[] });
    let tview = target.create_view(&Default::default());

    let make = |pg: u32| {
        let layouts: Vec<Option<&wgpu::BindGroupLayout>> = if pg == 1 {
            vec![Some(&cam_l), Some(&pal_l), Some(&tex_l), Some(&samp_l)]
        } else {
            vec![Some(&cam_l), Some(&stat_l), Some(&tex_l), Some(&samp_l), Some(&pal_l)]
        };
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor { label: None, bind_group_layouts: &layouts, immediate_size: 0 });
        let sm = device.create_shader_module(wgpu::ShaderModuleDescriptor { label: None, source: wgpu::ShaderSource::Wgsl(shader(pg).into()) });
        device.create_render_pipeline(&wgpu::RenderPipelineDescriptor { label: None, layout: Some(&pl),
            vertex: wgpu::VertexState { module: &sm, entry_point: Some("vs"), compilation_options: Default::default(), buffers: &[] },
            fragment: Some(wgpu::FragmentState { module: &sm, entry_point: Some("fs"), compilation_options: Default::default(), targets: &[Some(wgpu::TextureFormat::Rgba8Unorm.into())] }),
            primitive: Default::default(), depth_stencil: None, multisample: Default::default(), multiview_mask: None, cache: None })
    };
    let pipe_today = make(1);
    let pipe_last = make(4);

    let record = |variant: &str| -> wgpu::CommandEncoder {
        let mut enc = device.create_command_encoder(&Default::default());
        {
            let mut pass = enc.begin_render_pass(&wgpu::RenderPassDescriptor { label: None, color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: &tview, resolve_target: None, depth_slice: None, ops: wgpu::Operations { load: wgpu::LoadOp::Clear(wgpu::Color::BLACK), store: wgpu::StoreOp::Store } })],
                depth_stencil_attachment: None, timestamp_writes: None, occlusion_query_set: None, multiview_mask: None });
            pass.set_bind_group(0, &cam_g, &[]);
            pass.set_bind_group(2, &tex_g, &[]);
            pass.set_bind_group(3, &samp_g, &[]);
            if variant == "heute" {
                pass.set_pipeline(&pipe_today);
                for d in 0..draws { pass.set_bind_group(1, &pal_g, &[(d as u64 * PAL) as u32]); pass.draw(0..3, 0..1); }
            } else {
                pass.set_pipeline(&pipe_last);
                pass.set_bind_group(1, &stat_g, &[]);
                for d in 0..draws { pass.set_bind_group(4, &pal_g, &[(d as u64 * PAL) as u32]); pass.draw(0..3, 0..1); }
            }
        }
        enc
    };

    for variant in ["heute", "letzte", "heute", "letzte"] {
        let mut fin = Vec::new();
        for _ in 0..30 {
            let enc = record(variant);
            let t = Instant::now();
            let cb = enc.finish();
            fin.push(t.elapsed().as_secs_f64() * 1000.0);
            queue.submit([cb]);
            let _ = device.poll(wgpu::PollType::wait_indefinitely());
        }
        fin.sort_by(f64::total_cmp);
        println!("textures={tex_n} draws={draws} Paletten-Gruppe {:6}: finish median {:.3} ms, min {:.3} ms",
            if variant == "heute" { "1" } else { "4" }, fin[fin.len() / 2], fin[0]);
    }
}
