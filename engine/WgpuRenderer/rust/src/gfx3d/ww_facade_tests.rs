// WW-FACADES (EarthBuildingStream ChooseFacade / MarkWall, shader3d ww_facade): the object shader composes and
// validates with the facades in the whole-world variant, the island variant carries none of it, and the box filter's
// pulse train keeps its mean (a wall seen from afar has its window share, not a shimmer).
use naga_oil::compose::NagaModuleDescriptor;

const SOURCE: &str = include_str!("shader3d.wgsl");

#[test]
fn ww_facade_shader3d_validates_inside_and_outside_whole_world() {
    for whole_world in [true, false] {
        let mut composer = crate::shaders::build_composer();
        let mut defs = crate::shaders::shader_defs();
        if !whole_world {
            defs.remove("WHOLE_WORLD");
        }
        let module = composer
            .make_naga_module(NagaModuleDescriptor {
                source: SOURCE,
                file_path: "gfx3d/shader3d.wgsl",
                shader_defs: defs,
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("compose shader3d (whole world {whole_world}): {}", e.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .unwrap_or_else(|e| panic!("shader3d (whole world {whole_world}) fails validation: {e:?}"));
        let text = format!("{module:?}");
        assert_eq!(text.contains("ww_facade"), whole_world, "WW-FACADES code outside WHOLE_WORLD");
    }
}

// ww_pulse_int / ww_pulse as in shader3d (after Earth Online far_box.wgsl fb_pulse)
fn pulse_int(t: f32, duty: f32) -> f32 {
    let f = t.floor();
    f * duty + (t - f).min(duty)
}
fn pulse(x: f32, duty: f32, w: f32) -> f32 {
    if duty <= 0.0 {
        return 0.0;
    }
    if duty >= 1.0 {
        return 1.0;
    }
    if w < 1.0e-4 {
        return if x.fract() < duty { 1.0 } else { 0.0 };
    }
    ((pulse_int(x + 0.5 * w, duty) - pulse_int(x - 0.5 * w, duty)) / w).clamp(0.0, 1.0)
}

#[test]
fn ww_facade_pulse_is_bounded_and_keeps_its_mean() {
    for duty in [0.2f32, 0.45, 0.88] {
        // a footprint of whole periods covers exactly the duty, wherever the pixel sits
        for k in 0..200 {
            let x = k as f32 * 0.037 - 3.0;
            for w in [1.0f32, 2.0, 5.0] {
                assert!((pulse(x, duty, w) - duty).abs() < 1.0e-4, "duty {duty} x {x} w {w}");
            }
            for w in [0.0f32, 0.01, 0.3, 0.77, 1.6] {
                let v = pulse(x, duty, w);
                assert!((-1.0e-5..=1.0 + 1.0e-5).contains(&v), "duty {duty} x {x} w {w}: {v}");
            }
        }
    }
}

#[test]
fn ww_facade_switch_and_bit_are_wired() {
    assert!(SOURCE.contains("& 64u) != 0u && in.binormal.x >= 2.0"));
    assert!(SOURCE.contains("ww_glass, ww_cell)"));
}
