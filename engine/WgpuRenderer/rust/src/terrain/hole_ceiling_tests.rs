//! Actual renderer predicates, extracted without rewriting their production bodies.
use wgpu::util::DeviceExt;

fn function(src: &str, name: &str) -> String {
    let start = src.find(&format!("fn {name}(" )).unwrap();
    let mut depth = 0;
    let mut opened = false;
    for (i, c) in src[start..].char_indices() {
        if c == '{' { depth += 1; opened = true; }
        if c == '}' { depth -= 1; if opened && depth == 0 { return src[start..start+i+1].into(); } }
    }
    panic!("Unterminated actual helper {name}");
}

// The module-scope lines (consts, private vars) a cave helper needs, copied from the source as they are.
fn cave_globals(src: &str) -> String {
    src.lines().filter(|l| l.starts_with("const CAVE_RIM_") || l.starts_with("var<private> cave_ground_dip"))
        .map(|l| format!("{l}\n")).collect()
}

fn probe(src: &str, cave: bool) -> String {
    if cave {
        return cave_probe(src, "let v=cave_daylight2(points[id.x].xyz); result[id.x]=vec4<f32>(v,0.0,0.0);");
    }
    probe_with(src, "in_terrain_hole", "holes", "",
        "result[id.x]=vec4<f32>(select(0.0,1.0,in_terrain_hole(points[id.x].xyz)),0.0,0.0,0.0);")
}

// The actual cave helpers over a flat bare ground at y = 100; the caller's expression sets the crater dip.
fn cave_probe(src: &str, expression: &str) -> String {
    let context = format!("struct HmParams {{ enabled:f32 }}; const hm_params = HmParams(1.0); \
        fn bare_surface_y(xz:vec2<f32>)->f32 {{ return 100.0; }}\n{}{}\n{}\n",
        cave_globals(src), function(src, "cave_set_ground_dip"), function(src, "cave_light"));
    probe_with(src, "cave_daylight2", "cave_openings", &context, expression)
}

fn probe_with(src: &str, name: &str, variable: &str, context: &str, expression: &str) -> String {
    format!("struct Holes {{ info:vec4<f32>, edges:array<vec4<f32>,64> }};\n\
      @group(0) @binding(0) var<storage,read> {variable}:Holes;\n\
      @group(0) @binding(1) var<storage,read> points:array<vec4<f32>>;\n\
      @group(0) @binding(2) var<storage,read_write> result:array<vec4<f32>>;\n\
      {context}\n{}\n\
      @compute @workgroup_size(64) fn cs_probe(@builtin(global_invocation_id) id:vec3<u32>) {{\n\
      if(id.x>=arrayLength(&points)){{return;}} {expression} }}", function(src,name))
}

fn rect(x: f32, z: f32) -> [[f32;4];4] {
    [[1.,0.,-x,0.],[0.,1.,-z,0.],[-1.,0.,x+2.,0.],[0.,-1.,z+2.,1.]]
}

#[test]
fn ceiling_actual_helpers_and_complete_shaders_validate() {
    for (src,cave) in [(include_str!("terrain.wgsl"),false),
        (include_str!("../grass/grass.wgsl"),false), (include_str!("../shaders/conform.wgsl"),true)] {
        let module=naga::front::wgsl::parse_str(&probe(src,cave)).expect("actual helper parses");
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(),naga::valid::Capabilities::all())
            .validate(&module).expect("actual helper validates");
    }
    for (src,path) in [(include_str!("terrain.wgsl"),"terrain/terrain.wgsl"),
        (include_str!("../grass/grass.wgsl"),"grass/grass.wgsl"),
        (include_str!("../gfx3d/shader3d.wgsl"),"gfx3d/shader3d.wgsl"),
        (include_str!("../gfx3d/gpu_driven.wgsl"),"gfx3d/gpu_driven.wgsl")] {
        let mut composer=crate::shaders::build_composer();
        let module=composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
            source:src,file_path:path,..Default::default()
        }).unwrap_or_else(|e|panic!("{}",e.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(),naga::valid::Capabilities::all())
            .validate(&module).expect("actual complete shader validates");
    }
}

#[test]
fn ceiling_gl_and_camera_use_the_same_metadata_contract() {
    let gl=include_str!("../../../../PoseidonGL33/EngineGL33_Shaders.cpp");
    assert_eq!(gl.matches("if (e.w == 2.0) { bounded = true; ceiling = e.z; continue; }").count(),3);
    assert_eq!(gl.matches("if (inside && (!bounded || vWorldRel.y <= ceiling)) return true;").count(),3);
    assert_eq!(gl.matches("            bounded = false;").count(),3);
    assert!(gl.contains("e[3] == 2.0f ? e[2] - cy : e[2] + e[0] * cx + e[1] * cz"));
    let cpp=include_str!("../../../EngineWgpu.cpp");
    assert!(cpp.contains("if (e[3] == 2.0f)") && cpp.contains("if (valid && !bounded)"));
    // no new binding, stride or edge capacity; WASSER-ZONEN appended 16 zone lanes (256 bytes) after the edges
    assert_eq!(super::TERRAIN_HOLES_ZONES_AT*4,1040);
    assert_eq!(super::TERRAIN_HOLES_BYTES,1040+256);
    let terrain=include_str!("terrain.wgsl");
    assert_eq!(terrain.matches("in_terrain_hole(in.world_pos + frame.cam_pos.xyz)").count(),2);
    let grass=include_str!("../grass/grass.wgsl");
    assert_eq!(grass.matches("in_terrain_hole(vec3<f32>(world_xz.x, y, world_xz.y))").count(),3);
    assert_eq!(function(terrain,"in_terrain_hole"),function(grass,"in_terrain_hole"));
}

fn gpu_values(device:&wgpu::Device,queue:&wgpu::Queue,source:&str,edges:&[[f32;4]],points:&[[f32;4]])->Vec<[f32;4]> {
    assert!(edges.len()<=64);
    let module=naga::front::wgsl::parse_str(source).unwrap();
    let shader=device.create_shader_module(wgpu::ShaderModuleDescriptor {label:Some("actual cave ceiling helper"),source:wgpu::ShaderSource::Naga(std::borrow::Cow::Owned(module))});
    let pipeline=device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {label:None,layout:None,module:&shader,entry_point:Some("cs_probe"),compilation_options:Default::default(),cache:None});
    let mut data=vec![[0.;4];65]; data[0][0]=edges.len() as f32;data[1..1+edges.len()].copy_from_slice(edges);
    let input=device.create_buffer_init(&wgpu::util::BufferInitDescriptor {label:None,contents:bytemuck::cast_slice(&data),usage:wgpu::BufferUsages::STORAGE});
    let queries=device.create_buffer_init(&wgpu::util::BufferInitDescriptor {label:None,contents:bytemuck::cast_slice(points),usage:wgpu::BufferUsages::STORAGE});
    let bytes=(points.len()*16) as u64;
    let output=device.create_buffer(&wgpu::BufferDescriptor {label:None,size:bytes,usage:wgpu::BufferUsages::STORAGE|wgpu::BufferUsages::COPY_SRC,mapped_at_creation:false});
    let staging=device.create_buffer(&wgpu::BufferDescriptor {label:None,size:bytes,usage:wgpu::BufferUsages::MAP_READ|wgpu::BufferUsages::COPY_DST,mapped_at_creation:false});
    let bind=device.create_bind_group(&wgpu::BindGroupDescriptor {label:None,layout:&pipeline.get_bind_group_layout(0),entries:&[
        wgpu::BindGroupEntry{binding:0,resource:input.as_entire_binding()},wgpu::BindGroupEntry{binding:1,resource:queries.as_entire_binding()},wgpu::BindGroupEntry{binding:2,resource:output.as_entire_binding()}]});
    let mut encoder=device.create_command_encoder(&Default::default());
    {let mut pass=encoder.begin_compute_pass(&Default::default());pass.set_pipeline(&pipeline);pass.set_bind_group(0,&bind,&[]);pass.dispatch_workgroups((points.len() as u32).div_ceil(64),1,1);}
    encoder.copy_buffer_to_buffer(&output,0,&staging,0,bytes);queue.submit([encoder.finish()]);
    let(tx,rx)=std::sync::mpsc::channel();staging.slice(..).map_async(wgpu::MapMode::Read,move|r|tx.send(r).unwrap());
    device.poll(wgpu::PollType::wait_indefinitely()).unwrap();rx.recv().unwrap().unwrap();
    let mapped=staging.slice(..).get_mapped_range().expect("wgpu: mapped range of a mapped buffer");let result=bytemuck::cast_slice::<u8,[f32;4]>(&mapped).to_vec();drop(mapped);staging.unmap();result
}

#[test]
fn actual_gpu_ceiling_preserves_mountain_legacy_overlap_and_cap() {
    let(device,queue)=crate::gfx3d::cull::tests::headless().expect("actual ceiling GPU required");
    let mut mixed=vec![[0.,0.,10.,2.]];mixed.extend(rect(0.,0.));mixed.extend(rect(20.,20.));
    // A second bounded footprint overlaps the first, with an independently higher ceiling.
    mixed.push([0.,0.,12.,2.]);mixed.extend(rect(1.,1.));
    let points=[[0.5,9.,0.5,0.],[0.5,10.,0.5,0.],[0.5,10.001,0.5,0.],
        [0.5,1000.,0.5,0.],[21.,1000.,21.,0.],[1.5,11.,1.5,0.],[1.5,12.001,1.5,0.],[-1.,0.,1.,0.]];
    let expected=[1.,1.,0.,0.,1.,1.,0.,0.];
    let mut cap=Vec::new();for _ in 0..15 {cap.extend(rect(100.,100.));}
    cap.push([0.,0.,10.,2.]);cap.extend([[1.,0.,0.,0.],[0.,1.,0.,0.],[-0.70710677,-0.70710677,1.4142135,1.]]);
    assert_eq!(cap.len(),64);
    for (src,label) in [(include_str!("terrain.wgsl"),"terrain"),(include_str!("../grass/grass.wgsl"),"grass")] {
        let source=probe(src,false);
        for (i,value) in gpu_values(&device,&queue,&source,&mixed,&points).iter().enumerate() {assert_eq!(value[0],expected[i],"{label} mixed query {i}");}
        for (i,value) in gpu_values(&device,&queue,&source,&cap,&points[..4]).iter().enumerate() {assert_eq!(value[0],expected[i],"{label} 64-record query {i}");}
        for edges in [vec![],vec![[0.,0.,10.,2.]],vec![[0.,0.,10.,2.],[0.,0.,0.,1.]],vec![[0.,0.,0.,1.]]] {
            assert!(gpu_values(&device,&queue,&source,&edges,&points).iter().all(|v|v[0]==0.),"{label} empty/metadata/collapsed refusal");
        }
    }
}

#[test]
fn actual_gpu_bounded_mouth_is_not_vertical_daylight_aperture() {
    let(device,queue)=crate::gfx3d::cull::tests::headless().expect("actual aperture GPU required");
    let source=probe(include_str!("../shaders/conform.wgsl"),true);
    let points=[[1.,99.,1.,0.],[1.,101.,1.,0.],[21.,99.,21.,0.]];
    let mut bounded=vec![[0.,0.,99.5,2.]];bounded.extend(rect(0.,0.));
    let values=gpu_values(&device,&queue,&source,&bounded,&points);
    assert_eq!(&values[0][..2],&[0.,0.],"bounded mouth supplies no vertical sun/sky");
    assert_eq!(&values[1][..2],&[1.,1.],"mountain exterior unchanged");
    bounded.extend(rect(20.,20.));
    let mixed=gpu_values(&device,&queue,&source,&bounded,&points);
    assert_eq!(&mixed[2][..2],&[1.,1.],"metadata must reset before legacy skylight");
    let legacy=gpu_values(&device,&queue,&source,&rect(0.,0.),&points);
    assert_eq!(&legacy[0][..2],&[1.,1.],"original stairwell skylight unchanged");
}

// ---- BLACK-UG (2026-11-11): crater dip and opening rim ---------------------------------------------------------

fn smoothstep(a: f32, b: f32, x: f32) -> f32 {
    let t = ((x - a) / (b - a)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}

/// CPU replica of conform.wgsl `cave_light` over a flat bare ground at `bare`. The pin test below holds the
/// shader's lines to the ones this replica implements.
fn cave_light_cpu(edges: &[[f32; 4]], p: [f32; 3], bare: f32, dip: f32) -> [f32; 4] {
    let depth = bare + dip.clamp(-64.0, 0.0) - p[1];
    if depth <= 0.05 {
        return [1.0, 1.0, 0.0, 0.0];
    }
    let (mut nearest, mut outside, mut valid, mut bounded) = (1.0e6f32, -1.0e6f32, false, false);
    for e in edges {
        if e[3] == 2.0 {
            bounded = true;
            continue;
        }
        if e[0] * e[0] + e[1] * e[1] >= 0.25 {
            outside = outside.max(-(e[0] * p[0] + e[1] * p[2] + e[2]));
            valid = true;
        }
        if e[3] > 0.5 {
            if valid && !bounded {
                nearest = nearest.min(outside.max(0.0));
            }
            outside = -1.0e6;
            valid = false;
            bounded = false;
        }
    }
    let under = smoothstep(0.05, 0.25, depth);
    let direct = (1.0 - smoothstep(0.25, 0.55, nearest)) * (1.0 - smoothstep(4.0, 12.0, depth));
    let ambient = 1.0 - smoothstep(1.0, 9.0, (nearest - 1.5).max(0.0) + 0.35 * depth);
    let rim = 1.0 - smoothstep(1.5, 2.5, nearest);
    [1.0 + (direct - 1.0) * under, 1.0 + (ambient - 1.0) * under, under, rim]
}

/// The Fab tunnel's shaft hole: 16 corners on a 12.75 m circle, counter-clockwise, encoded as the C++ hands it
/// over (Landscape::TerrainHoleDrawEdges).
fn shaft_edges(r: f32) -> Vec<[f32; 4]> {
    let n = 16usize;
    let corner = |k: usize| {
        let a = 2.0 * std::f32::consts::PI * (k % n) as f32 / n as f32;
        (r * a.cos(), r * a.sin())
    };
    (0..n)
        .map(|v| {
            let (ax, az) = corner(v);
            let (bx, bz) = corner(v + 1);
            let (ex, ez) = (bx - ax, bz - az);
            let len = (ex * ex + ez * ez).sqrt();
            [-ez / len, ex / len, (ez * ax - ex * az) / len, if v == n - 1 { 1.0 } else { 0.0 }]
        })
        .collect()
}

fn at(r: f32, deg: f32, y: f32) -> [f32; 3] {
    let a = deg.to_radians();
    [r * a.cos(), y, r * a.sin()]
}

#[test]
fn black_ug_replica_matches_the_source_lines() {
    let src = include_str!("../shaders/conform.wgsl");
    for pin in [
        "const CAVE_RIM_SUN0: f32 = 0.25;",
        "const CAVE_RIM_SUN1: f32 = 0.55;",
        "const CAVE_RIM_SKY: f32 = 1.5;",
        "let depth = bare_surface_y(world.xz) + cave_ground_dip - world.y;",
        "let direct = (1.0 - smoothstep(CAVE_RIM_SUN0, CAVE_RIM_SUN1, nearest)) * (1.0 - smoothstep(4.0, 12.0, depth));",
        "let ambient = 1.0 - smoothstep(1.0, 9.0, max(nearest - CAVE_RIM_SKY, 0.0) + 0.35 * depth);",
        "let rim = 1.0 - smoothstep(CAVE_RIM_SKY, CAVE_RIM_SKY + 1.0, nearest);",
        "cave_ground_dip = clamp(offset, -64.0, 0.0);",
        "return clamp(1.0 - cave_openings.info.y, 0.0, 1.0);",
    ] {
        assert!(src.contains(pin), "conform.wgsl changed under the replica: {pin}");
    }
    // The camera twin in EngineWgpu.cpp measures the reach from the same rim.
    let cpp = include_str!("../../../EngineWgpu.cpp");
    assert!(cpp.contains("smooth(1.0f, 9.0f, std::max(nearest - 1.5f, 0.0f) + 0.35f * depth)"));
    // Both object paths hand the crater dip to the cave test, and shade() uses the opening estimate.
    let s3d = include_str!("../gfx3d/shader3d.wgsl");
    assert!(s3d.contains("cave_set_ground_dip(crater_height_offset(in.world_pos.xz + frame.cam_pos.xz));"));
    let gpu = include_str!("../gfx3d/gpu_driven.wgsl");
    assert!(gpu.contains("cave_set_ground_dip(retained_crater_dip(in));"));
    assert!(gpu.contains("let crater_dip = min(crater_height_offset(world_pos.xz + frame.cam_pos.xz), 0.0);"));
    let shading = include_str!("../shaders/shading.wgsl");
    assert!(shading.contains("let sky_vis_t = mix(sky_vis_ao(world_abs.xz), 1.0, cave.z);"));
    assert!(shading.contains("gi_s.a * frame.gi.y * gi_open"));
    assert!(shading.contains("gtao_t = mix(1.0, gtao_t, mix(1.0, cave_gtao_weight(), cave.z));"));
    assert!(!shading.contains("let amb_ao = sky_vis_ao("), "sky visibility multiplied under the ground");
}

#[test]
fn black_ug_cave_gtao_lane_defaults_to_full_gtao() {
    // Default = weight 1 (today), stored inverted so a zero-filled buffer means the same; clamped to 0..1.
    assert_eq!(super::cave_gtao_lane(), 0.0);
    crate::tunables::set("WGR_CAVE_GTAO", 0.25);
    assert!((super::cave_gtao_lane() - 0.75).abs() < 1e-6);
    crate::tunables::set("WGR_CAVE_GTAO", 7.0);
    assert_eq!(super::cave_gtao_lane(), 0.0);
    crate::tunables::set("WGR_CAVE_GTAO", f32::NAN);
    assert_eq!(super::cave_gtao_lane(), 0.0);
}

#[test]
fn black_ug_crater_dip_lifts_the_cave_test_out_of_an_open_crater() {
    // No openings at all, bare ground at 100: a soldier lying 1.2 m down in a 1.5 m crater at noon.
    let lying = [0.0, 98.8, 0.0];
    assert_eq!(cave_light_cpu(&[], lying, 100.0, 0.0)[..2], [0.0, 0.0], "before: black like a cave");
    assert_eq!(cave_light_cpu(&[], lying, 100.0, -1.5), [1.0, 1.0, 0.0, 0.0], "lit like the ground beside it");
    // A raised crater rim never makes a point more underground; a point under the crater floor still is.
    assert_eq!(cave_light_cpu(&[], [0.0, 99.99, 0.0], 100.0, 0.8), [1.0, 1.0, 0.0, 0.0]);
    assert_eq!(cave_light_cpu(&[], [0.0, 97.0, 0.0], 100.0, -1.5)[..2], [0.0, 0.0]);
}

#[test]
fn black_ug_shaft_rim_is_in_the_opening_and_far_cave_is_unchanged() {
    let shaft = shaft_edges(12.75);
    // The round wall half-way between two corners is 0.245 m outside the chord: full sun and sky now
    // (before: 0.10 of the sun, the chord's soft edge).
    let wall = cave_light_cpu(&shaft, at(12.75, 11.25, 99.0), 100.0, 0.0);
    assert!(wall[0] > 0.999 && wall[1] > 0.999 && wall[3] > 0.999, "{wall:?}");
    // A pipe 1.2 m outside the outline, 2 m down: sky as in the opening, no direct sun.
    let pipe = cave_light_cpu(&shaft, at(13.95, 0.0, 98.0), 100.0, 0.0);
    assert!(pipe[0] < 0.001 && pipe[1] > 0.999 && pipe[3] > 0.999, "{pipe:?}");
    // Deep in the hall, 30 m from the shaft: as dark as before the fix (no rim, no sky).
    let deep = cave_light_cpu(&shaft, at(42.0, 0.0, 92.0), 100.0, 0.0);
    assert_eq!(deep, [0.0, 0.0, 1.0, 0.0]);
}

#[test]
fn black_ug_actual_gpu_helper_matches_the_replica() {
    let source = cave_probe(include_str!("../shaders/conform.wgsl"),
        "cave_set_ground_dip(points[id.x].w); result[id.x]=cave_light(points[id.x].xyz);");
    let module = naga::front::wgsl::parse_str(&source).expect("probe parses");
    naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
        .validate(&module)
        .expect("probe validates");
    let Some((device, queue)) = crate::gfx3d::cull::tests::headless() else {
        eprintln!("no headless adapter; the replica tests cover the logic");
        return;
    };
    let shaft = shaft_edges(12.75);
    let pts: Vec<([f32; 3], f32)> = vec![
        (at(12.75, 11.25, 99.0), 0.0),
        (at(13.95, 0.0, 98.0), 0.0),
        (at(42.0, 0.0, 92.0), 0.0),
        ([30.0, 98.8, 30.0], -1.5),
        ([30.0, 98.8, 30.0], 0.0),
        (at(5.0, 40.0, 95.0), 0.0),
        (at(14.5, 0.0, 97.0), 0.0),
    ];
    let points: Vec<[f32; 4]> = pts.iter().map(|(p, d)| [p[0], p[1], p[2], *d]).collect();
    let got = gpu_values(&device, &queue, &source, &shaft, &points);
    for (i, (p, d)) in pts.iter().enumerate() {
        let want = cave_light_cpu(&shaft, *p, 100.0, *d);
        for k in 0..4 {
            assert!((got[i][k] - want[k]).abs() < 1e-3, "point {i} lane {k}: gpu {:?} cpu {want:?}", got[i]);
        }
    }
}

// 2026-11-11, owner report "schwarzer Schleier" on the Fab shaft and in craters: conform::cave_light
// on the actual GPU. A 16-gon opening of radius 15.3 m (fd_schacht at SCALE 1.2) in flat ground
// at y = 100; queries are (position, dip), (normal), (towards the sun).
fn cave_light_probe(src: &str) -> String {
    format!("struct Holes {{ info:vec4<f32>, edges:array<vec4<f32>,64> }};\n\
      @group(0) @binding(0) var<storage,read> cave_openings:Holes;\n\
      @group(0) @binding(1) var<storage,read> points:array<vec4<f32>>;\n\
      @group(0) @binding(2) var<storage,read_write> result:array<vec4<f32>>;\n\
      struct HmParams {{ enabled:f32 }}; const hm_params = HmParams(1.0); fn bare_surface_y(xz:vec2<f32>)->f32 {{ return 100.0; }}\n\
      {}\n{}\n{}\n\
      @compute @workgroup_size(64) fn cs_probe(@builtin(global_invocation_id) id:vec3<u32>) {{\n\
      if(id.x>=arrayLength(&points) || id.x%3u!=0u){{return;}}\n\
      let a=points[id.x]; let v=cave_light_surface(a.xyz, points[id.x+2u].xyz, points[id.x+1u].xyz, a.w);\n\
      result[id.x]=vec4<f32>(v,0.0,0.0); }}",
        function(src, "cave_edge_corner"), function(src, "cave_lambert_edge"), function(src, "cave_light_surface"))
}


#[test]
fn cave_light_helpers_validate_and_shade_compose() {
    let module = naga::front::wgsl::parse_str(&cave_light_probe(include_str!("../shaders/conform.wgsl")))
        .expect("cave_light probe parses");
    naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
        .validate(&module).expect("cave_light probe validates");
    let shading = include_str!("../shaders/shading.wgsl");
    assert!(shading.contains("let cave_geo = cave_light_surface(cave_pos, -normalize(frame.sun_dir_world.xyz), nrm, ground_dip);"));
    assert!(include_str!("../gfx3d/shader3d.wgsl").contains("min(crater_height_offset(in.world_pos.xz + frame.cam_pos.xz), 0.0),"));
    assert!(include_str!("../gfx3d/gpu_driven.wgsl").contains("retained_ground_dip(in),"));
}

#[test]
fn actual_gpu_cave_light_lights_an_open_shaft_and_a_crater() {
    let (device, queue) = crate::gfx3d::cull::tests::headless().expect("actual cave light GPU required");
    let source = cave_light_probe(include_str!("../shaders/conform.wgsl"));
    let up = [0.0, 1.0, 0.0, 0.0];
    let s = std::f32::consts::FRAC_1_SQRT_2;
    let sun45 = [-s, s, 0.0, 0.0]; // the sun stands over -x at 45 degrees
    let q = |p: [f32; 4], n: [f32; 4], sun: [f32; 4]| [p, n, sun];
    let queries: Vec<[[f32; 4]; 3]> = vec![
        // 0: shaft floor 30 m down under the opening, sun at the zenith: sun through the shaft,
        //    sky = the opening's form factor (R^2 / (R^2 + h^2) at h = 29.25 m: 0.215).
        q([0.0, 70.0, 0.0, 0.0], up, up),
        // 1: the shaft wall facing the sun, 5 m down: the sun crosses the ground 5 m inside the
        //    opening (lit -- the old ramp gave it ~0); the sky stays as high as the old ramp.
        q([15.6, 95.0, 0.0, 0.0], [-1.0, 0.0, 0.0, 0.0], sun45),
        // 2: the opposite wall, its back to the sun: the rim shades it.
        q([-15.6, 95.0, 0.0, 0.0], [1.0, 0.0, 0.0, 0.0], sun45),
        // 3: the wall 20 m down: the sky it sees through the opening (~0.24), not the ramp's 0.08.
        q([15.6, 80.0, 0.0, 0.0], [-1.0, 0.0, 0.0, 0.0], up),
        // 4: a tunnel 10 m beside the shaft, 30 m down: no sun or sky through the rock.
        q([26.0, 70.0, 0.0, 0.0], up, sun45),
        // 5: a man lying in a 1.5 m crater far from any opening: open bowl.
        q([200.0, 99.2, 200.0, -1.5], up, sun45),
        // 6: the same point without the crater view: a cave (the old behaviour, kept).
        q([200.0, 99.2, 200.0, 0.0], up, sun45),
        // 7: above the ground: untouched.
        q([0.0, 100.5, 0.0, 0.0], up, sun45),
    ];
    let points: Vec<[f32; 4]> = queries.iter().flatten().copied().collect();
    let v = gpu_values(&device, &queue, &source, &shaft_edges(15.3), &points);
    let r = |i: usize| (v[i * 3][0], v[i * 3][1]);
    let near = |a: f32, b: f32, t: f32| (a - b).abs() <= t;
    let (d0, a0) = r(0);
    assert!(near(d0, 1.0, 1e-3) && near(a0, 0.215, 0.02), "shaft floor {d0} {a0}");
    let (d1, a1) = r(1);
    assert!(near(d1, 1.0, 1e-3) && a1 > 0.9, "sunward wall {d1} {a1}");
    let (d2, a2) = r(2);
    assert!(near(d2, 0.0, 1e-3) && a2 > 0.9, "wall in the rim's shadow {d2} {a2}");
    let (_, a3) = r(3);
    assert!(near(a3, 0.24, 0.03), "deep wall sky {a3}");
    assert_eq!(r(4), (0.0, 0.0), "tunnel beside the shaft stays dark");
    assert_eq!(r(5), (1.0, 1.0), "crater is open sky");
    assert_eq!(r(6), (0.0, 0.0), "a closed cave stays dark");
    assert_eq!(r(7), (1.0, 1.0), "above ground untouched");
}

// The two black-veil diagnostic views (WGR_OBJECT_DEBUG_VIEW=cave|ambient) compose in both object
// paths, with and without screen-space GI.
#[test]
fn cave_debug_views_compose_in_both_object_paths() {
    use naga_oil::compose::ShaderDefValue;
    for view in ["OBJECT_DEBUG_CAVE", "OBJECT_DEBUG_AMBIENT"] {
        for extra in [None, Some("GI_SSGI")] {
            for (src, path) in [(include_str!("../gfx3d/shader3d.wgsl"), "gfx3d/shader3d.wgsl"),
                (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl")] {
                let mut defs = std::collections::HashMap::new();
                defs.insert(view.to_string(), ShaderDefValue::Bool(true));
                if let Some(e) = extra {
                    defs.insert(e.to_string(), ShaderDefValue::Bool(true));
                }
                let mut composer = crate::shaders::build_composer();
                let module = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                    source: src, file_path: path, shader_defs: defs, ..Default::default()
                }).unwrap_or_else(|e| panic!("{view} {extra:?} {path}: {}", e.emit_to_string(&composer)));
                naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                    .validate(&module).unwrap_or_else(|e| panic!("{view} {extra:?} {path}: {e:?}"));
            }
        }
    }
}

// 2026-11-12 black veil, root cause: GTAO faces an away-pointing normal at the eye before integrating.
#[test]
fn gtao_faces_the_normal_at_the_eye_and_validates() {
    let src = include_str!("../gfx3d/gtao.wgsl");
    assert!(src.contains("if (dot(n, v) < 0.0) {\n        n = -n;\n    }"));
    let mut composer = crate::shaders::build_composer();
    let module = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
        source: src, file_path: "gfx3d/gtao.wgsl", ..Default::default()
    }).unwrap_or_else(|e| panic!("{}", e.emit_to_string(&composer)));
    naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
        .validate(&module).expect("gtao validates");
}
