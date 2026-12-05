//! EARTH-SAND-SEAS (SI-DEEP-AUDIT WP10): the shader's erg table read back from its text, a CPU mirror of
//! `earth_sand_sea`, and the shader composed with and without the switch.

const SOURCE: &str = include_str!("shader3d.wgsl");

fn floats(block: &str, kind: &str) -> Vec<Vec<f64>> {
    block
        .split(kind)
        .skip(1)
        .map(|s| {
            let inner = &s[1..s.find(')').unwrap()];
            inner.split(',').map(|v| v.trim().parse::<f64>().unwrap()).collect()
        })
        .collect()
}

fn table() -> (Vec<Vec<f64>>, Vec<Vec<f64>>) {
    let ext = SOURCE.split("const EARTH_SAND_SEA_EXTENT = array<vec4<f32>, 24>(").nth(1).unwrap();
    let ext = &ext[..ext.find(");").unwrap()];
    let col = SOURCE.split("const EARTH_SAND_SEA_COLOUR = array<vec3<f32>, 24>(").nth(1).unwrap();
    let col = &col[..col.find("\n);").unwrap()];
    (floats(ext, "vec4<f32>"), floats(col, "vec3<f32>"))
}

/// The shader's earth_sand_sea in f64.
fn sand_sea(lat: f64, lon: f64) -> [f64; 4] {
    let (ext, col) = table();
    let mut best = [0.0; 4];
    if !(-28.0..=42.0).contains(&lat) {
        return best;
    }
    for (e, c) in ext.iter().zip(&col) {
        let d = (((lat - e[0]) / e[2]).powi(2) + ((lon - e[1]) / e[3]).powi(2)).sqrt();
        let t = ((1.0 - d) / 0.15).clamp(0.0, 1.0);
        let k = t * t * (3.0 - 2.0 * t);
        if k > best[3] {
            best = [c[0], c[1], c[2], k];
        }
    }
    best
}

#[test]
fn sand_sea_table_is_complete_and_linear() {
    let (ext, col) = table();
    assert_eq!((ext.len(), col.len()), (24, 24));
    for (e, c) in ext.iter().zip(&col) {
        assert_eq!((e.len(), c.len()), (4, 3));
        // inside the shader's latitude gate, with a real extent
        assert!(e[0] - e[2] > -28.0 && e[0] + e[2] < 42.0 && e[2] > 0.0 && e[3] > 0.0, "{e:?}");
        // linear albedo of sand: never screen-grey, never brighter than gypsum
        assert!(c.iter().all(|v| *v > 0.03 && *v < 0.75), "{c:?}");
    }
}

#[test]
fn sand_seas_where_they_are() {
    // Sossusvlei in the Namib, the Rub' al Khali's middle: deep inside
    for (lat, lon, red) in [(-24.73, 15.29, 0.50), (20.0, 50.5, 0.52)] {
        let s = sand_sea(lat, lon);
        assert!((s[3] - 1.0).abs() < 1e-9 && (s[0] - red).abs() < 1e-9, "{lat}, {lon}: {s:?}");
    }
    // Cairo, Berlin, Phoenix, the Harz: not an erg
    for (lat, lon) in [(30.04, 31.24), (52.52, 13.40), (33.45, -112.07), (51.75, 10.6)] {
        assert_eq!(sand_sea(lat, lon)[3], 0.0, "{lat}, {lon}");
    }
    // the edge is smooth: walking out of the Namib eastward the share falls without a step
    let mut last = 1.0;
    for i in 0..=200 {
        let lon = 15.3 + 1.2 * i as f64 / 200.0;
        let k = sand_sea(-24.9, lon)[3];
        assert!(k <= last + 1e-12 && last - k < 0.06, "lon {lon}: {last} -> {k}");
        last = k;
    }
    assert_eq!(last, 0.0);
}

/// EARTH-SAND-SEAS and EARTH-FAR-UNDERSTORY (WP8) compose and validate with and without their switches.
#[test]
fn sand_seas_compose_on_and_off() {
    for on in [true, false] {
        let mut composer = crate::shaders::build_composer();
        let mut defs = crate::shaders::shader_defs();
        if !on {
            defs.remove("EARTH_SAND_SEAS");
            defs.remove("EARTH_FAR_UNDERSTORY");
        }
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: SOURCE,
                file_path: "gfx3d/shader3d.wgsl",
                shader_defs: defs,
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("compose shader3d (sand seas {on}): {}", e.emit_to_string(&composer)));
        naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .unwrap_or_else(|e| panic!("shader3d (sand seas {on}) fails validation: {e:?}"));
        assert_eq!(format!("{module:?}").contains("earth_sand_sea"), on);
    }
}

#[test]
fn far_understory_reeds_only_on_wetland_and_far() {
    let block = SOURCE.split("#ifdef EARTH_FAR_UNDERSTORY\n    // EARTH-FAR-UNDERSTORY").nth(1).unwrap();
    let block = &block[..block.find("#endif").unwrap()];
    // gated on the wetland share, faded in by the footprint, never more than 85 % of the wet colour
    assert!(block.contains("if (fb.w > 0.01)"));
    assert!(block.contains("0.85 * stand * smoothstep(1.0, 4.0, fp)"));
    // the reeds are a plausible linear albedo: green olive darker than the dry straw, both under 0.15
    let green = [0.064, 0.072, 0.033f64];
    let straw = [0.125, 0.110, 0.062f64];
    assert!(block.contains("vec3<f32>(0.064, 0.072, 0.033)") && block.contains("vec3<f32>(0.125, 0.110, 0.062)"));
    let lum = |c: [f64; 3]| 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
    assert!(lum(green) < lum(straw) && lum(straw) < 0.15);
}
