// TREES-QUALITY: the production gpu_driven.wgsl composes and validates with the forest-tree arms that tests
// always compile in (FOREST_LEAF_LOOK, BARK_POM; crate::shaders::shader_defs under cfg(test)).
use naga_oil::compose::NagaModuleDescriptor;

#[test]
fn gpu_driven_composes_with_forest_leaf_look_and_bark_pom() {
    let defs = crate::shaders::shader_defs();
    assert!(defs.contains_key("FOREST_LEAF_LOOK") && defs.contains_key("BARK_POM"));
    let mut composer = crate::shaders::build_composer();
    let module = composer
        .make_naga_module(NagaModuleDescriptor {
            source: include_str!("gpu_driven.wgsl"),
            file_path: "gfx3d/gpu_driven.wgsl",
            shader_defs: defs,
            ..Default::default()
        })
        .unwrap_or_else(|error| panic!("{}", error.emit_to_string(&composer)));
    naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
        .validate(&module)
        .unwrap_or_else(|e| panic!("{e:?}"));
}
