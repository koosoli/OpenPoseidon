// ROAD-WEAR / RAIN-WET: every shader the two switches reach composes and validates with each arm off and on, so
// a WGSL error behind WGR_ROAD_WEAR=1 or WGR_RAIN_WET_SURFACES=1 fails `cargo test` instead of a game launch.
use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};

#[test]
fn road_wear_and_rain_wet_shaders_compose_both_ways() {
    for (road, rain, pom) in [(false, false, false), (true, false, false), (false, true, false), (true, true, false),
                              (false, false, true), (true, true, true)] {
        for ggx in [false, true] {
        for (name, src) in [
            ("gfx3d/shader3d.wgsl", crate::shaders::obj_group_last_source_for_tests(include_str!("shader3d.wgsl"))),
            ("gfx3d/shader3d.wgsl group1", include_str!("shader3d.wgsl").to_string()),
            ("gfx3d/gpu_driven.wgsl", include_str!("gpu_driven.wgsl").to_string()),
            ("terrain/terrain.wgsl", include_str!("../terrain/terrain.wgsl").to_string()),
        ] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            defs.remove("ROAD_WEAR");
            defs.remove("RAIN_WET_SURFACES");
            defs.remove("ROAD_POM");
            defs.remove("ROAD_GGX");
            if ggx {
                defs.insert("ROAD_GGX".to_string(), ShaderDefValue::Bool(true));
            }
            if pom {
                defs.insert("ROAD_POM".to_string(), ShaderDefValue::Bool(true));
            }
            if road {
                defs.insert("ROAD_WEAR".to_string(), ShaderDefValue::Bool(true));
            }
            if rain {
                defs.insert("RAIN_WET_SURFACES".to_string(), ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source: &src, file_path: name, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{name} road={road} rain={rain} pom={pom} ggx={ggx}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{name} road={road} rain={rain} pom={pom} ggx={ggx}: {e:?}"));
        }
        }
    }
}
