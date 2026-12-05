//! VEG-SWAY-SHADOW for the per-draw (CPU-path) casters: shadow_depth.wgsl bends a tree's caster with
//! the same lanes the retained casters use, so its PassData must stay the ShadowPassUbo the pass uploads.

use super::*;

#[test]
fn shadow_depth_composes_with_the_sway_lanes() {
    let mut composer = crate::shaders::build_composer();
    let module = composer
        .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
            source: include_str!("shadow_depth.wgsl"),
            file_path: "gfx3d/shadow_depth.wgsl",
            shader_defs: crate::shaders::shader_defs(),
            ..Default::default()
        })
        .map_err(|e| e.emit_to_string(&composer))
        .expect("shadow_depth.wgsl composes");
    naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
        .validate(&module)
        .expect("shadow_depth.wgsl validates");
    let (pass, _) = module
        .types
        .iter()
        .find(|(_, t)| t.name.as_deref() == Some("PassData"))
        .expect("PassData in shadow_depth.wgsl");
    let mut layouter = naga::proc::Layouter::default();
    layouter.update(module.to_ctx()).expect("layout");
    assert_eq!(
        layouter[pass].size as usize,
        std::mem::size_of::<ShadowPassUbo>(),
        "shadow_depth.wgsl PassData must mirror ShadowPassUbo (light_vp, cam_pos, sway_d, sway_e)"
    );
    // The caster record carries the foliage kind in conform2.w (EngineWgpu::AddShadowCaster).
    assert_eq!(std::mem::size_of::<ShadowCasterGpu>(), 96);
    assert!(include_str!("shadow_depth.wgsl").contains("let kind = c.conform2.w;"));
}
