// EON_DIFFUSE is on by default; WGR_EON=0 is the way back. Compose and validate every shader that carries
// the branch both ways, whatever the test process's environment says.
#[test]
fn eon_diffuse_shaders_compose_and_validate() {
    for (source, path) in [
        (include_str!("../terrain/terrain.wgsl"), "terrain.wgsl"),
        (include_str!("../gfx3d/shader3d.wgsl"), "shader3d.wgsl"),
        (include_str!("../gfx3d/gpu_driven.wgsl"), "gpu_driven.wgsl"),
    ] {
      for eon in [true, false] {
        let mut defs = super::shader_defs();
        defs.remove("EON_DIFFUSE");
        if eon { defs.insert("EON_DIFFUSE".into(), naga_oil::compose::ShaderDefValue::Bool(true)); }
        let mut composer = super::build_composer();
        let m = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source, file_path: path, shader_defs: defs, ..Default::default()
            })
            .unwrap_or_else(|e| panic!("{path}: {}", e.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&m)
            .unwrap_or_else(|e| panic!("{path}: {e:?}"));
      }
    }
}
