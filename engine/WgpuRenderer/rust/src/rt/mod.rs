//! HW-RT phase 1 -- hardware ray tracing, only where the adapter has it.
//!
//! wgpu 30 offers INLINE ray queries (`Features::EXPERIMENTAL_RAY_QUERY`, WGSL `enable wgpu_ray_query;`,
//! `acceleration_structure` bindings, `rayQueryInitialize/Proceed/GetCommittedIntersection`) on Vulkan
//! (VK_KHR_acceleration_structure + VK_KHR_ray_query) and DX12 (DXR tier 1.1, SM 6.5). It has no
//! ray-tracing pipelines with hit shaders on these backends (EXPERIMENTAL_RAY_TRACING_PIPELINES is
//! declared but not implemented by wgpu-hal's Vulkan/DX12), so every RT consumer here is a ray query in a
//! compute (or fragment) shader. BLAS/TLAS are wgpu objects (`Device::create_blas`/`create_tlas`,
//! `CommandEncoder::build_acceleration_structures`); BLAS inputs are Float32x3 positions with any stride,
//! u32 indices, in buffers created with `BufferUsages::BLAS_INPUT`.
//!
//! Switches:
//! * `WGR_RAYTRACING` -- `0` forces RT off (the feature is not even requested from the device, so the
//!   device, every buffer usage and every shader are exactly those of a build without this module);
//!   anything else / unset = auto: requested when the adapter reports it.
//! * consumers have their own switch, all default OFF until the owner has seen the A/B
//!   (`WGR_RT_SHADOW=1`, see gfx3d/rt_shadow.rs).
//!
//! Interface for other features (GI, reflections): `gfx3d::rt_scene::RtScene::tlas()` -- the frame's
//! TLAS in the main camera's VIEW space (camera-relative, rotated), instance masks `MASK_OBJECTS` /
//! `MASK_TERRAIN`. A consumer binds it as `BindingType::AccelerationStructure` and gates its own
//! pipeline on [`active`].

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Mutex, OnceLock};

/// TLAS instance mask of retained static objects (buildings, walls, props, vehicles at rest).
pub const MASK_OBJECTS: u8 = 0x01;
/// TLAS instance mask of the local terrain patch.
pub const MASK_TERRAIN: u8 = 0x02;
/// TLAS instance mask of skinned meshes (soldiers, animated vehicle parts), rebuilt every frame.
pub const MASK_DYNAMIC: u8 = 0x04;

static ACTIVE: AtomicBool = AtomicBool::new(false);

/// `WGR_RAYTRACING=0` = forced off. Read once.
pub fn requested() -> bool {
    static R: OnceLock<bool> = OnceLock::new();
    *R.get_or_init(|| std::env::var("WGR_RAYTRACING").map_or(true, |v| v.trim() != "0"))
}

/// What the adapter offers, before the device is asked: (features to add, one-line report).
pub fn device_request(adapter: &wgpu::Adapter) -> (wgpu::Features, String) {
    let info = adapter.get_info();
    let has = adapter.features().contains(wgpu::Features::EXPERIMENTAL_RAY_QUERY);
    let l = adapter.limits();
    let avail = format!(
        "available={} backend={:?} adapter=\"{}\" max_blas_prims={} max_tlas_instances={} max_as_per_stage={}",
        if has { "yes" } else { "no" },
        info.backend,
        info.name,
        l.max_blas_primitive_count,
        l.max_tlas_instance_count,
        l.max_acceleration_structures_per_shader_stage
    );
    if has && requested() {
        (wgpu::Features::EXPERIMENTAL_RAY_QUERY, avail)
    } else {
        (wgpu::Features::empty(), avail)
    }
}

/// The device limits to ask for when RT is requested: the adapter's own acceleration-structure
/// limits (the defaults are 0, which refuses every BLAS).
pub fn limits(base: wgpu::Limits, adapter: &wgpu::Adapter, features: wgpu::Features) -> wgpu::Limits {
    if features.contains(wgpu::Features::EXPERIMENTAL_RAY_QUERY) {
        base.using_acceleration_structure_values(adapter.limits())
    } else {
        base
    }
}

/// The experimental-features token for `DeviceDescriptor`: enabled only when an EXPERIMENTAL feature
/// is in `features` (ray query is the only one this renderer asks for).
pub fn experimental_token(features: wgpu::Features) -> wgpu::ExperimentalFeatures {
    if features.intersects(wgpu::Features::all_experimental_mask()) {
        // SAFETY: ray queries are used only through the validated wgpu API (create_blas/create_tlas,
        // build_acceleration_structures) and shaders naga validates; wgpu marks the feature
        // experimental because its API may change, which this module owns.
        unsafe { wgpu::ExperimentalFeatures::enabled() }
    } else {
        wgpu::ExperimentalFeatures::disabled()
    }
}

/// After the device exists: RT is active iff the device really has the feature.
pub fn set_device(device: &wgpu::Device) -> bool {
    let on = device.features().contains(wgpu::Features::EXPERIMENTAL_RAY_QUERY);
    ACTIVE.store(on, Ordering::Relaxed);
    on
}

/// RT is usable on this device (requested, offered and granted).
pub fn active() -> bool {
    ACTIVE.load(Ordering::Relaxed)
}

/// Extra usage for buffers that feed BLAS builds (the geometry pool): none unless RT is active,
/// so with RT off every buffer is created exactly as before.
pub fn blas_input_usage() -> wgpu::BufferUsages {
    if active() { wgpu::BufferUsages::BLAS_INPUT } else { wgpu::BufferUsages::empty() }
}

/// The one-line start-up report (also the dev panel's first line).
pub fn startup_line(avail: &str, device_on: bool) -> String {
    let mode = if !requested() { "forced off (WGR_RAYTRACING=0)" } else { "auto" };
    format!(
        "[wgr] HW-RT: hardware ray tracing {avail} active={} mode={mode}",
        if device_on { "yes" } else { "no" }
    )
}

fn status_slot() -> &'static Mutex<String> {
    static S: OnceLock<Mutex<String>> = OnceLock::new();
    S.get_or_init(|| Mutex::new(String::from("HW-RT: renderer not created yet")))
}

/// Replace the dev-panel status text (multi-line).
pub fn set_status(text: String) {
    if let Ok(mut s) = status_slot().lock() {
        *s = text;
    }
}

fn mesh_updates() -> &'static Mutex<Vec<u64>> {
    static S: OnceLock<Mutex<Vec<u64>>> = OnceLock::new();
    S.get_or_init(|| Mutex::new(Vec::new()))
}

/// A mesh's vertices were rewritten (a CPU-animated character, either upload path). Recorded only with
/// RT active, so the RT scene can tell the per-frame posed meshes -- the OFP soldiers, which carry no
/// skin data and no palette -- from static geometry (gfx3d/rt_scene.rs 4c).
pub fn note_mesh_update(handle: u64) {
    if !active() {
        return;
    }
    if let Ok(mut v) = mesh_updates().lock() {
        if v.len() < 8192 {
            v.push(handle);
        }
    }
}

/// The handles noted since the last call.
pub fn take_mesh_updates() -> Vec<u64> {
    mesh_updates().lock().map(|mut v| std::mem::take(&mut *v)).unwrap_or_default()
}

/// The dev-panel status text.
pub fn status() -> String {
    status_slot().lock().map(|s| s.clone()).unwrap_or_default()
}

/// A knob read every frame through the runtime tunables (env var of the same name, or SQF
/// `triRenderTune` / the dev panel), so a consumer can be flipped without a restart.
pub fn knob(name: &str, default: f32) -> f32 {
    crate::tunables::tune(name, default)
}

#[cfg(test)]
mod tests {
    #[test]
    fn experimental_token_only_for_experimental_features() {
        // Without ray query nothing experimental is enabled -- the RT-off device descriptor is the old one.
        let off = super::experimental_token(wgpu::Features::TIMESTAMP_QUERY);
        assert!(!off.is_enabled());
        let on = super::experimental_token(wgpu::Features::EXPERIMENTAL_RAY_QUERY);
        assert!(on.is_enabled());
    }

    #[test]
    fn blas_usage_is_empty_while_inactive() {
        if !super::active() {
            assert!(super::blas_input_usage().is_empty());
        }
    }
}
