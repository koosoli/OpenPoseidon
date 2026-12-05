// GLASS-DARK-OVERLAY: a near-black texture with glass's alpha histogram (a shadow overlay such as the
// MGS2 Big Shell's w12b1_kage_01_ovl_alp) must not take MAT-051's sky mirror or alpha floor. The
// per-draw shader composes and validates with the switch on (default) and off (WGR_GLASS_DARK_OVERLAY=0),
// and the weight reaches both places MAT-051 changes a glass texel.
use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};

#[test]
fn glass_dark_overlay_shader_composes_both_ways() {
    for off in [false, true] {
        for (name, src) in [
            ("gfx3d/shader3d.wgsl", crate::shaders::obj_group_last_source_for_tests(include_str!("shader3d.wgsl"))),
            ("gfx3d/shader3d.wgsl group1", include_str!("shader3d.wgsl").to_string()),
        ] {
            let mut composer = crate::shaders::build_composer();
            let mut defs = crate::shaders::shader_defs();
            defs.remove("GLASS_DARK_OVERLAY_OFF");
            if off {
                defs.insert("GLASS_DARK_OVERLAY_OFF".to_string(), ShaderDefValue::Bool(true));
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
fn glass_dark_overlay_weight_gates_mirror_and_alpha_floor() {
    let src = include_str!("shader3d.wgsl");
    // The DZ-003 translucent branch (MAT-051's sky mirror) and the GLASS_MIN_ALPHA floor both take it.
    assert!(src.contains("let f = fres * clamp(in.fog, 0.0, 1.0) * daylight * glass_tint_w;"));
    assert!(src.contains("out_a2 = mix(out_a2, max(out_a2, GLASS_MIN_ALPHA), glass_tint_w);"));
    // Only MATFLAG_GLASS draws are weighted; everything else keeps 1.
    assert!(src.contains("var glass_tint_w = 1.0;"));
    assert!(src.contains("if ((material_flags(material) & MATFLAG_GLASS) != 0u) {\n        glass_tint_w = smoothstep("));
}

// The same smoothstep on the CPU: the Big Shell shadow overlay (RGB 2,2,3) is no glass, a retail
// light pane tint is all glass.
#[test]
fn glass_dark_overlay_thresholds() {
    fn smoothstep(e0: f32, e1: f32, x: f32) -> f32 {
        let t = ((x - e0) / (e1 - e0)).clamp(0.0, 1.0);
        t * t * (3.0 - 2.0 * t)
    }
    let src = include_str!("shader3d.wgsl");
    assert!(src.contains("const GLASS_DARK_OVERLAY_LO: f32 = 0.03;"));
    assert!(src.contains("const GLASS_DARK_OVERLAY_HI: f32 = 0.06;"));
    let w = |r: u8, g: u8, b: u8| smoothstep(0.03, 0.06, f32::from(r.max(g).max(b)) / 255.0);
    assert_eq!(w(2, 2, 3), 0.0);
    assert_eq!(w(196, 155, 142), 1.0); // Peugeot skl.paa tint
    assert_eq!(w(16, 16, 16), 1.0);
}
