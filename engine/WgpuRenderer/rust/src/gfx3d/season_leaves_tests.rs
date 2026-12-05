//! SEASON-LEAVES: autumn and winter take a share of the generated trees' leaves
//! (veg_sway.wgsl season_leaf_gone). Every pass that draws a retained tree must drop the same
//! leaf, a leaf must go whole (all its vertices decide alike), and nothing but a generated tree's
//! cutout leaves may ever be touched.

use naga_oil::compose::NagaModuleDescriptor;

const LEAVES: u32 = 4096;

const PROBE: &str = r#"
#import veg_sway::{season_leaf_gone}
@group(0) @binding(0) var<storage, read_write> output: array<vec4<u32>>;
@compute @workgroup_size(64) fn cs_probe(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    if (i >= 4096u) { return; }
    // one leaf: its phase (uv1.x), the same for all its vertices; two vertices of it differ in
    // weight (uv1.y = -3 - weight, inside the BRANCH-WIND band)
    let phase = fract(f32(i) * 0.6180339 + 0.013);
    let tree_h = f32(i / 512u) / 8.0;
    let base = vec2<f32>(phase, -3.0);
    let tip = vec2<f32>(phase, -3.0 - 1.7);
    var r = vec4<u32>(0u);
    // x: loss 0.25, y: loss 0.8 (base vertex); z: the tip at 0.8 agrees with the base;
    // w: bits for the cases that must never drop
    r.x = select(0u, 1u, season_leaf_gone(base, tree_h, true, 0.25));
    r.y = select(0u, 1u, season_leaf_gone(base, tree_h, true, 0.8));
    r.z = select(0u, 1u, season_leaf_gone(tip, tree_h, true, 0.8) == season_leaf_gone(base, tree_h, true, 0.8));
    var never = 0u;
    if (season_leaf_gone(base, tree_h, true, 0.0)) { never = never | 1u; }            // summer
    if (season_leaf_gone(base, tree_h, false, 1.0)) { never = never | 2u; }           // bark / twig
    if (season_leaf_gone(vec2<f32>(phase, -7.0), tree_h, true, 1.0)) { never = never | 4u; }   // crown-AO sentinel
    if (season_leaf_gone(vec2<f32>(phase, phase), tree_h, true, 1.0)) { never = never | 8u; }  // stock model (uv1 = uv)
    if (season_leaf_gone(vec2<f32>(phase + 64.0, -3.5), tree_h, true, 1.0)) { never = never | 16u; } // evergreen needles
    r.w = never;
    output[i] = r;
}
"#;

fn probe() -> naga::Module {
    let mut composer = crate::shaders::build_composer();
    composer
        .make_naga_module(NagaModuleDescriptor {
            source: PROBE,
            file_path: "season_leaves_probe.wgsl",
            ..Default::default()
        })
        .unwrap_or_else(|error| panic!("{}", error.emit_to_string(&composer)))
}

#[test]
fn season_leaves_every_pass_drops_the_same_leaf() {
    probe();
    // colour / prepass / weather depth (vs_gpu) and velocity (vs_gpu_velocity) from the frame lane,
    // the cascades (vs_gpu_shadow) from ShadowPassUbo.cam_pos.w
    let gpu = include_str!("gpu_driven.wgsl");
    assert_eq!(gpu.matches("season_leaf_gone(uv1, ").count(), 2);
    let shadow = include_str!("gpu_driven_shadow.wgsl");
    assert!(shadow.contains("season_leaf_gone(uv1, tree_instance_hash(uv1, inst.center.xz)"));
    assert!(shadow.contains("pass_data.cam_pos.w"));
    assert!(include_str!("../shaders/frame.wgsl")
        .contains("veg_sway::season_leaf_gone(uv1, tree_h, cutout, frame.relief.z)"));
    let gfx = include_str!("mod.rs");
    assert!(gfx.contains("let relief = [normal_cavity(), sky_specular(), self.leaf_loss, self.leaf_turn];"));
    // the autumn colour is read where the BRANCH-WIND tint is, and skips evergreen needles
    assert!(gpu.contains("frame.relief.w"));
    assert!(gpu.contains("&& !tree_evergreen"));
    assert!(gpu.contains("+ select(0.0, 64.0, uv1.x >= 32.0)"));
    // the cascades and the local spots both carry it
    assert_eq!(gfx.matches("cam_pos: [pass.cam_pos[0], pass.cam_pos[1], pass.cam_pos[2], self.shadow_season_lane()],").count(), 2);
    // every entry shader that imports it still composes
    for (source, path) in [
        (include_str!("gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
        (include_str!("gpu_driven_shadow.wgsl"), "gfx3d/gpu_driven_shadow.wgsl"),
    ] {
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(NagaModuleDescriptor {
                source,
                file_path: path,
                shader_defs: crate::shaders::shader_defs(),
                ..Default::default()
            })
            .unwrap_or_else(|error| panic!("{path}: {}", error.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .unwrap_or_else(|e| panic!("{path} validates: {e:?}"));
    }
}

#[test]
fn season_leaves_drop_the_share_asked_and_only_leaves() {
    let (device, queue) = super::cull::tests::headless().expect("season leaves proof needs a test device");
    let bytes = LEAVES as u64 * 16;
    let output = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("season leaves output"),
        size: bytes,
        mapped_at_creation: false,
        usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
    });
    let staging = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("season leaves readback"),
        size: bytes,
        mapped_at_creation: false,
        usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
    });
    let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some("season leaves"),
        source: wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(probe())),
    });
    let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
        label: None,
        layout: None,
        module: &shader,
        entry_point: Some("cs_probe"),
        compilation_options: Default::default(),
        cache: None,
    });
    let binding = device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: None,
        layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry { binding: 0, resource: output.as_entire_binding() }],
    });
    let mut encoder = device.create_command_encoder(&Default::default());
    {
        let mut pass = encoder.begin_compute_pass(&Default::default());
        pass.set_pipeline(&pipeline);
        pass.set_bind_group(0, &binding, &[]);
        pass.dispatch_workgroups(LEAVES / 64, 1, 1);
    }
    encoder.copy_buffer_to_buffer(&output, 0, &staging, 0, bytes);
    queue.submit(Some(encoder.finish()));
    let slice = staging.slice(..);
    let (sender, receiver) = std::sync::mpsc::channel();
    slice.map_async(wgpu::MapMode::Read, move |result| {
        let _ = sender.send(result);
    });
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    receiver.recv().unwrap().unwrap();
    let data = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    let rows: &[[u32; 4]] = bytemuck::cast_slice(&data);
    let quarter = rows.iter().filter(|r| r[0] == 1).count() as f64 / LEAVES as f64;
    let most = rows.iter().filter(|r| r[1] == 1).count() as f64 / LEAVES as f64;
    assert!((quarter - 0.25).abs() < 0.03, "loss 0.25 dropped {quarter:.3} of the leaves");
    assert!((most - 0.8).abs() < 0.03, "loss 0.8 dropped {most:.3} of the leaves");
    // a leaf the autumn took is still gone in winter: the same key, a larger share
    assert!(rows.iter().all(|r| r[0] == 0 || r[1] == 1));
    assert!(rows.iter().all(|r| r[2] == 1), "a leaf's tip and base must decide alike");
    assert!(rows.iter().all(|r| r[3] == 0), "summer, bark, the crown-AO sentinel, stock models and evergreen needles never drop");
}
