// WASSER-ZONEN steps 2 and 3 (MrDudeX, 2026-12-03): a sealed dry zone is a closed room for the sky light
// (conform.wgsl cave_zone_dark, in cave_daylight and in shading.wgsl's `cave` term), and MAT-051 glass shows the
// lamps that light it (shading.wgsl glass_lamp_specular). The per-draw shader composes and validates with
// the lamp term on (default) and off (WGR_GLASS_LOCAL_SPEC=0); the zone lanes sit after the hole edges.
use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};

#[test]
fn zone_glass_shader_composes_both_ways() {
    for off in [false, true] {
        for (name, src) in [
            ("gfx3d/shader3d.wgsl", crate::shaders::obj_group_last_source_for_tests(include_str!("shader3d.wgsl"))),
            ("gfx3d/shader3d.wgsl group1", include_str!("shader3d.wgsl").to_string()),
        ] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            defs.remove("GLASS_LOCAL_SPEC_OFF");
            if off {
                defs.insert("GLASS_LOCAL_SPEC_OFF".to_string(), ShaderDefValue::Bool(true));
            }
            let module = composer
                .make_naga_module(NagaModuleDescriptor { source: &src, file_path: name, shader_defs: defs, ..Default::default() })
                .unwrap_or_else(|e| panic!("{name} off={off}: {}", e.emit_to_string(&composer)));
            naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
                .validate(&module)
                .unwrap_or_else(|e| panic!("{name} off={off}: {e:?}"));
        }
    }
}

#[test]
fn zones_close_both_cave_estimates() {
    let conform = include_str!("../shaders/conform.wgsl");
    assert!(conform.contains("zones: array<vec4<f32>, 16>,"));
    assert!(conform.contains("fn cave_zone_dark(world: vec3<f32>) -> f32"));
    // reflections and GI (cave_daylight), and the lit surface (shading.wgsl: after the larger of both estimates)
    assert!(conform.contains("return cave_daylight2(world).y * (1.0 - cave_zone_dark(world));"));
    let shading = include_str!("../shaders/shading.wgsl");
    assert!(shading.contains("let room = cave_zone_dark(cave_pos);"));
    assert!(shading.contains("max(cave_ramp.z, room)"));
    // the zone lanes follow the 64 edges; terrain.wgsl and grass.wgsl keep their 1040-byte view
    assert_eq!(crate::terrain::TERRAIN_HOLES_ZONES_AT, 4 + 64 * 4);
    assert_eq!(crate::terrain::CAVE_ZONE_LANES, 16);
}

#[test]
fn glass_lamps_ride_on_top_of_the_pane() {
    let src = include_str!("shader3d.wgsl");
    assert!(src.contains("out_rgb = (env * f + lamps + (1.0 - f) * a * out_rgb) / max(a_out, 1e-4);"));
    // not faded by the cave light: the lamp is what a closed room still mirrors
    assert!(!src.contains("glass_lamp_specular(n, in.world_pos, linear, GLASS_FRESNEL_BIAS, GLASS_FRESNEL_POWER)\n                    * clamp(in.fog, 0.0, 1.0) * daylight"));
}
