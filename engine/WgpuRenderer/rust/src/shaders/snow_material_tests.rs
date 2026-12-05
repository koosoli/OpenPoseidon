use naga_oil::compose::NagaModuleDescriptor;
use wgpu::util::DeviceExt;

// Exercise the actual GPU helpers, including complete removal of unresolved
// detail. These numbers are material acceptance, not installed scene proof.
const PROBE: &str = r#"
#import snow_material::{snow_powder_albedo, snow_powder_normal, snow_surface_coverage}
@group(0) @binding(0) var<storage, read_write> result: array<vec4<f32>>;
@compute @workgroup_size(32)
fn cs_probe(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    let world = vec3<f32>(5018.51 + f32(i % 16u) * 0.19, 117.58, 4087.66);
    let footprint = select(0.01, 10.0, i >= 16u);
    let compacted = select(0.0, 1.0, i % 16u >= 8u);
    let albedo = snow_powder_albedo(world, footprint, compacted);
    let normal = snow_powder_normal(world, vec3<f32>(0.0, 1.0, 0.0), footprint);
    var coverage = snow_surface_coverage(0.1, 1.0, 1.0);
    if (i % 8u == 1u) { coverage = snow_surface_coverage(0.0, 1.0, 1.0); }
    if (i % 8u == 2u) { coverage = snow_surface_coverage(0.1, 0.0, 1.0); }
    if (i % 8u == 3u) { coverage = snow_surface_coverage(0.1, -1.0, 1.0); }
    if (i % 8u == 4u) { coverage = snow_surface_coverage(0.1, 1.0, 0.0); }
    if (i % 8u == 5u) { coverage = snow_surface_coverage(0.01, 0.55, 0.8); }
    result[i * 2u] = vec4<f32>(albedo, coverage);
    result[i * 2u + 1u] = vec4<f32>(normal, length(normal));
}
"#;

#[test]
fn snow_powder_gpu_filters_distance_and_obeys_surface_admission() {
    let (device, queue) = crate::gfx3d::cull::tests::headless()
        .expect("snow-material acceptance requires a real test device");
    let mut composer = super::build_composer();
    let module = composer.make_naga_module(NagaModuleDescriptor {
        source: PROBE, file_path: "snow_material_probe.wgsl", ..Default::default()
    }).unwrap_or_else(|e| panic!("{}", e.emit_to_string(&composer)));
    let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some("snow_material_actual_helpers"),
        source: wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(module)),
    });
    let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
        label: Some("snow_material_numeric"), layout: None, module: &shader,
        entry_point: Some("cs_probe"), compilation_options: Default::default(), cache: None,
    });
    let initial = [0.0_f32; 32 * 8];
    let output = device.create_buffer_init(&wgpu::util::BufferInitDescriptor {
        label: Some("snow_material_results"), contents: bytemuck::cast_slice(&initial),
        usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
    });
    let staging = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("snow_material_readback"), size: 32 * 8 * 4,
        usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
        mapped_at_creation: false,
    });
    let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("snow_material_probe"), layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry { binding: 0, resource: output.as_entire_binding() }],
    });
    let mut encoder = device.create_command_encoder(&Default::default());
    {
        let mut pass = encoder.begin_compute_pass(&Default::default());
        pass.set_pipeline(&pipeline); pass.set_bind_group(0, &bind, &[]);
        pass.dispatch_workgroups(1, 1, 1);
    }
    encoder.copy_buffer_to_buffer(&output, 0, &staging, 0, 32 * 8 * 4);
    queue.submit(Some(encoder.finish()));
    let slice = staging.slice(..);
    let (send, recv) = std::sync::mpsc::channel();
    slice.map_async(wgpu::MapMode::Read, move |r| { let _ = send.send(r); });
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    recv.recv().unwrap().unwrap();
    let bytes = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    let samples = bytemuck::cast_slice::<u8, f32>(&bytes);
    for (i, sample) in samples.chunks_exact(8).enumerate() {
        assert!(sample.iter().all(|v| v.is_finite()));
        assert!(sample[..3].iter().all(|v| *v > 0.50 && *v < 0.90));
        assert!((sample[7] - 1.0).abs() < 1e-5);
        assert!(sample[5] >= 1.0 / (1.0_f32 + 0.16*0.16).sqrt() - 1e-6,
            "resolved powder tilt must remain within the explicit 9.1-degree bound");
        match i % 8 {
            1..=4 => assert_eq!(sample[3], 0.0, "dry/wall/underside/shelter must stay bare"),
            5 => assert!(sample[3] > 0.0 && sample[3] < 0.5),
            _ => assert_eq!(sample[3], 1.0),
        }
        if i >= 16 {
            let scale = if i % 16 >= 8 { 0.72 } else { 1.0 };
            for (value, mean) in sample[..3].iter().zip([0.78, 0.80, 0.82]) {
                assert!((*value - mean * scale).abs() < 1e-6);
            }
            assert_eq!(&sample[4..7], &[0.0, 1.0, 0.0], "unresolved powder must have its mean normal");
        }
    }
    assert!(samples[4].abs() + samples[6].abs() > 1e-4, "close powder must retain resolved relief");
    drop(bytes); staging.unmap();
}

// PERF-EARTH-SNOW: the Earth ground's cheaper snow is the same snow, bit for bit. The probe composes the CURRENT
// es_cell / es_vnoise / es_fbm out of shader3d.wgsl next to the pre-2026-11-30 versions (two integer modulos per
// lattice corner) and compares raw bits; snow_powder_pair next to snow_powder_albedo + snow_powder_normal, to 1e-5.
const EARTH_SNOW_REFERENCE: &str = r#"
fn ref_es_cell(c: vec2<i32>, period: i32) -> vec2<i32> {
    if (period <= 0) { return c; }
    return ((c % vec2<i32>(period)) + vec2<i32>(period)) % vec2<i32>(period);
}
fn ref_es_vnoise(p: vec2<f32>, period: i32) -> f32 {
    let i = vec2<i32>(floor(p));
    let f = fract(p);
    let u = f * f * (3.0 - 2.0 * f);
    let a = hex_hash(ref_es_cell(i, period)).x;
    let b = hex_hash(ref_es_cell(i + vec2<i32>(1, 0), period)).x;
    let c = hex_hash(ref_es_cell(i + vec2<i32>(0, 1), period)).x;
    let d = hex_hash(ref_es_cell(i + vec2<i32>(1, 1), period)).x;
    return mix(mix(a, b, u.x), mix(c, d, u.x), u.y);
}
fn ref_es_fbm(p: vec2<f32>, period: i32) -> f32 {
    var s = 0.0;
    var amp = 0.5;
    var q = p;
    var per = period;
    for (var o = 0; o < 3; o++) {
        s += amp * ref_es_vnoise(q, per);
        q = q * 2.0;
        per = per * 2;
        amp *= 0.5;
    }
    return s / 0.875;
}
@group(0) @binding(0) var<storage, read_write> bits: array<vec4<u32>>;
@compute @workgroup_size(64)
fn cs_probe(@builtin(global_invocation_id) id: vec3<u32>) {
    let i = id.x;
    var periods = array<i32, 8>(0, 64, 128, 256, 512, 1024, 3, 100);
    let per = periods[i % 8u];
    // tile-unit coordinates across wraps and the negative side, at the three scales the ground uses
    let p = vec2<f32>(f32(i) * 37.13 - 9000.7, 5000.3 - f32(i) * 21.77) * (0.25 + f32(i % 3u) * 0.875);
    let n_new = es_fbm(p, per);
    let n_ref = ref_es_fbm(p, per);
    let world = vec3<f32>(5018.51 + f32(i) * 0.173, 117.58 + f32(i % 5u), 4087.66 - f32(i) * 0.091);
    let footprint = 0.004 * f32(i % 32u) * f32(i % 32u);
    let base = normalize(vec3<f32>(0.1 * f32(i % 7u) - 0.3, 1.0, 0.05 * f32(i % 5u)));
    let compacted = f32(i % 4u) / 3.0;
    let pair = snow_powder_pair(world, base, footprint, compacted);
    let alb = snow_powder_albedo(world, footprint, compacted);
    let nrm = snow_powder_normal(world, base, footprint);
    bits[i * 4u] = vec4<u32>(bitcast<u32>(n_new), bitcast<u32>(n_ref), 0u, 0u);
    bits[i * 4u + 1u] = vec4<u32>(bitcast<vec3<u32>>(pair.albedo), 0u);
    bits[i * 4u + 2u] = vec4<u32>(bitcast<vec3<u32>>(alb), 0u);
    bits[i * 4u + 3u] = vec4<u32>(bitcast<vec3<u32>>(nrm), 0u);
    bits[i * 4u + 0u].z = bitcast<u32>(length(pair.normal - nrm));
}
"#;

#[test]
fn earth_snow_cheaper_noise_is_bit_identical_and_powder_the_same() {
    let shader3d = include_str!("../gfx3d/shader3d.wgsl");
    let start = shader3d.find("fn es_cell(").expect("shader3d es_cell");
    let end = shader3d.find("fn earth_ground_band(").expect("shader3d earth_ground_band");
    assert!(start < end);
    let current = &shader3d[start..end];
    assert!(current.contains("(period & (period - 1)) == 0"), "the power-of-two wrap is what this proves");
    let source = format!("#import hex_tiling::hex_hash\n#import snow_material::{{snow_powder_albedo, snow_powder_normal, snow_powder_pair}}\n{current}\n{EARTH_SNOW_REFERENCE}");
    let (device, queue) = crate::gfx3d::cull::tests::headless()
        .expect("earth-snow acceptance requires a real test device");
    let mut composer = super::build_composer();
    let module = composer.make_naga_module(NagaModuleDescriptor {
        source: &source, file_path: "earth_snow_probe.wgsl", ..Default::default()
    }).unwrap_or_else(|e| panic!("{}", e.emit_to_string(&composer)));
    let shader = device.create_shader_module(wgpu::ShaderModuleDescriptor {
        label: Some("earth_snow_probe"), source: wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(module)),
    });
    let pipeline = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
        label: Some("earth_snow_probe"), layout: None, module: &shader,
        entry_point: Some("cs_probe"), compilation_options: Default::default(), cache: None,
    });
    const N: u64 = 64 * 64;
    let size = N * 4 * 16;
    let output = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("earth_snow_bits"), size, usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
        mapped_at_creation: false,
    });
    let staging = device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("earth_snow_readback"), size, usage: wgpu::BufferUsages::MAP_READ | wgpu::BufferUsages::COPY_DST,
        mapped_at_creation: false,
    });
    let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
        label: Some("earth_snow_probe"), layout: &pipeline.get_bind_group_layout(0),
        entries: &[wgpu::BindGroupEntry { binding: 0, resource: output.as_entire_binding() }],
    });
    let mut encoder = device.create_command_encoder(&Default::default());
    {
        let mut pass = encoder.begin_compute_pass(&Default::default());
        pass.set_pipeline(&pipeline); pass.set_bind_group(0, &bind, &[]);
        pass.dispatch_workgroups((N / 64) as u32, 1, 1);
    }
    encoder.copy_buffer_to_buffer(&output, 0, &staging, 0, size);
    queue.submit(Some(encoder.finish()));
    let slice = staging.slice(..);
    let (send, recv) = std::sync::mpsc::channel();
    slice.map_async(wgpu::MapMode::Read, move |r| { let _ = send.send(r); });
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();
    recv.recv().unwrap().unwrap();
    let bytes = slice.get_mapped_range().expect("wgpu: mapped range of a mapped buffer");
    let words = bytemuck::cast_slice::<u8, u32>(&bytes);
    let mut resolved = 0;
    for (i, s) in words.chunks_exact(16).enumerate() {
        assert_eq!(s[0], s[1], "es_fbm sample {i}: {} vs reference {}", f32::from_bits(s[0]), f32::from_bits(s[1]));
        assert!(f32::from_bits(s[0]).is_finite());
        // the same expressions, but the GPU compiler may fuse a multiply-add differently where they now share
        // their inputs: a few ulps, never a visible difference
        for k in 0..3 {
            let (x, y) = (f32::from_bits(s[4 + k]), f32::from_bits(s[8 + k]));
            assert!((x - y).abs() <= 1e-6, "snow_powder_pair albedo sample {i}: {x} vs {y}");
        }
        assert!(f32::from_bits(s[2]) <= 1e-5, "snow_powder_pair normal sample {i}: off by {}", f32::from_bits(s[2]));
        if f32::from_bits(s[4]) != 0.78 * (1.0 - (i % 4) as f32 / 3.0 * 0.28) { resolved += 1; }
    }
    assert!(resolved > 100, "the probe must reach resolved powder, not only the flat mean ({resolved})");
    drop(bytes); staging.unmap();
}
