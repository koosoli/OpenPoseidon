// Every Tidewater pipeline (water, spray, breaker lips, probe, swash field, ...) built on a real device
// against the renderer's real frame layout. naga validates a shader on its own; it cannot see that a
// stage reads a binding the layout does not expose to it. On 2026-10-12 the spray started reading the
// sky SH (@group(0) @binding(9)) in its vertex stage while the layout exposed it to FRAGMENT | COMPUTE
// only: every unit test passed, and in game the invalid pipeline froze the frame (the screenshots
// repeated an old one) with "Error matching ShaderStages(VERTEX) shader requirements".
//
// KALTSTART-001: Tidewater compiles its pipelines on scoped threads (WGR_WATER_PARALLEL_PSO=0:
// serial). wgpu 30's error scopes are per thread, so the scope below sees only this thread; the
// rest reaches the device's uncaptured-error handler, as in Renderer::new. The test fails on
// either. The time it prints is the whole Tidewater::new; compare one process per mode with the
// driver's shader cache off (Mesa: MESA_SHADER_CACHE_DISABLE=true).

use std::sync::{Arc, Mutex};

#[test]
fn tidewater_pipelines_build_against_the_real_frame_layout() {
    let instance = wgpu::Instance::new(wgpu::InstanceDescriptor::new_without_display_handle_from_env());
    let Ok(adapter) = pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        compatible_surface: None,
        force_fallback_adapter: false,
        ..Default::default()
    })) else {
        eprintln!("tidewater pipeline test skipped: no headless adapter");
        return;
    };
    let (device, queue) = pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
        required_limits: adapter.limits(),
        // everything the adapter has but the experimental features, which need an opt-in
        // (the whole mask: wgpu 30 added EXPERIMENTAL_RAY_TRACING_PIPELINES to the list)
        required_features: adapter.features().difference(wgpu::Features::all_experimental_mask()),
        ..Default::default()
    }))
    .unwrap_or_else(|e| panic!("tidewater pipeline test device: {e}"));
    let uncaptured = Arc::new(Mutex::new(Vec::<String>::new()));
    {
        let uncaptured = uncaptured.clone();
        device.on_uncaptured_error(Arc::new(move |e| uncaptured.lock().unwrap().push(e.to_string())));
    }
    let mode = if crate::pso_parallel::enabled("WATER") { "parallel" } else { "serial" };
    let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
    let camera = super::CameraGroup::new(&device);
    let t = std::time::Instant::now();
    let tw = crate::water_tw::Tidewater::new(&device, &queue, &camera.layout, wgpu::TextureFormat::Rgba16Float, 1);
    let ms = t.elapsed().as_secs_f64() * 1e3;
    // PERF-WATER-DEBUG: the variants with the debug views (built only when one is selected) as well
    tw.build_debug_pipelines();
    let error = pollster::block_on(scope.pop());
    let _ = device.poll(wgpu::PollType::wait_indefinitely());
    eprintln!("KALTSTART-001 Tidewater::new ({mode}): {ms:.0} ms");
    assert!(error.is_none(), "Tidewater pipeline validation against the frame layout: {error:?}");
    let uncaptured = uncaptured.lock().unwrap();
    assert!(
        uncaptured.is_empty(),
        "Tidewater pipelines ({mode}) raised device errors on other threads: {uncaptured:?}"
    );
}
