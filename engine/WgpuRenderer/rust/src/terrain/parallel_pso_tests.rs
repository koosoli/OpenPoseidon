// KALTSTART-001: every terrain pipeline built on a real device against the renderer's real camera
// layout, in whichever mode WGR_TERRAIN_PARALLEL_PSO selects (parallel by default, `=0` serial).
// The pipelines are compiled on scoped threads in the parallel mode, where wgpu's per-thread error
// scopes would not see them; the test therefore collects errors through the device's
// uncaptured-error handler, exactly as Renderer::new does in the game.
//
// With the dry twins on (the default) Terrain::new leaves the wet colour set and the planar
// pipeline to a background build (WGR_TERRAIN_DEFER=0: built inside); the test starts that build
// and waits for it, so every variant is still validated. The times it prints are Terrain::new and
// the deferred rest; compare one process per mode with the driver's own
// shader cache off (Mesa: MESA_SHADER_CACHE_DISABLE=true), or the second mode is served warm.

use std::sync::{Arc, Mutex};

#[test]
fn terrain_pipelines_build_on_device_without_errors() {
    let instance =
        wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
    let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        compatible_surface: None,
        force_fallback_adapter: false,
        ..Default::default()
    })) else {
        eprintln!("terrain pipeline test skipped: no headless adapter");
        return;
    };
    let (device, queue) = pollster::block_on(
        adapter.request_device(&wgpu::DeviceDescriptor {
            required_limits: adapter.limits(),
            required_features: adapter
                .features()
                .difference(wgpu::Features::all_experimental_mask()),
            ..Default::default()
        }),
    )
    .unwrap_or_else(|e| panic!("terrain pipeline test device: {e}"));
    let errors = Arc::new(Mutex::new(Vec::<String>::new()));
    {
        let errors = errors.clone();
        device.on_uncaptured_error(Arc::new(move |e| {
            errors.lock().unwrap().push(e.to_string())
        }));
    }
    let camera_layout = crate::gfx3d::camera_layout_for_tests(&device);
    let white = device.create_texture(&wgpu::TextureDescriptor {
        label: Some("terrain_test_white"),
        size: wgpu::Extent3d {
            width: 1,
            height: 1,
            depth_or_array_layers: 1,
        },
        mip_level_count: 1,
        sample_count: 1,
        dimension: wgpu::TextureDimension::D2,
        format: wgpu::TextureFormat::Rgba8Unorm,
        usage: wgpu::TextureUsages::TEXTURE_BINDING,
        view_formats: &[],
    });
    let mut composer = crate::shaders::build_composer();
    let mode = if crate::pso_parallel::enabled("TERRAIN") {
        "parallel"
    } else {
        "serial"
    };
    let t = std::time::Instant::now();
    let terrain = super::Terrain::new(
        &device,
        &queue,
        &camera_layout,
        wgpu::TextureFormat::Rgba16Float,
        1,
        false,
        white.create_view(&Default::default()),
        &mut composer,
    );
    let ms = t.elapsed().as_secs_f64() * 1e3;
    // The variants a dry start does not need build in the background in the game; here they are
    // started and then waited for, so they are checked too.
    let t = std::time::Instant::now();
    terrain.start_deferred_pipelines();
    let _ = terrain.wet.get();
    let _ = terrain.planar_pipeline.get();
    let deferred_ms = t.elapsed().as_secs_f64() * 1e3;
    let _ = device.poll(wgpu::PollType::wait_indefinitely());
    eprintln!("KALTSTART-001 Terrain::new ({mode}): {ms:.0} ms, deferred wet+planar: {deferred_ms:.0} ms");
    assert!(
        terrain.dry_pipelines.is_some() || std::env::var("WGR_TERRAIN_DRY").as_deref() == Ok("0")
    );
    let errors = errors.lock().unwrap();
    assert!(
        errors.is_empty(),
        "terrain pipelines ({mode}) raised device errors: {errors:?}"
    );
}
