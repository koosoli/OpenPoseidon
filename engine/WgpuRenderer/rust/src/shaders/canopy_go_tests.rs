//! CANOPY-GO (canopy_go.wgsl): the geometric-optical canopy model. The functions' CPU mirror, checked against a
//! count of rays through randomly placed crowns, and the wiring of its first user (frame.wgsl forest_floor_shade).

const GO: &str = include_str!("canopy_go.wgsl");
const FRAME: &str = include_str!("frame.wgsl");
const SHADER3D: &str = include_str!("../gfx3d/shader3d.wgsl");

// ---- the CPU mirror of canopy_go.wgsl, line for line ----
fn go_cover_index(cover: f64) -> f64 {
    -(1.0 - cover.clamp(0.0, 0.999)).ln()
}
fn go_crossings(index: f64, aspect: f64, tan_zenith: f64) -> f64 {
    let t = aspect * tan_zenith;
    index * (1.0 + t * t).sqrt()
}
fn go_floor_shade(cover: f64, aspect: f64, sun_sin: f64) -> f64 {
    let s = sun_sin.clamp(0.15, 1.0);
    let tan_zenith = (1.0 - s * s).max(0.0).sqrt() / s;
    1.0 - (-go_crossings(go_cover_index(cover), aspect, tan_zenith)).exp()
}
fn go_overlap(ts: f64, tv: f64, cos_phi: f64, sin_phi: f64, lift: f64) -> f64 {
    let sec_sum = (1.0 + ts * ts).sqrt() + (1.0 + tv * tv).sqrt();
    let apart2 = (ts * ts + tv * tv - 2.0 * ts * tv * cos_phi).max(0.0);
    let cross = ts * tv * sin_phi;
    let c = (lift * (apart2 + cross * cross).sqrt() / sec_sum).clamp(0.0, 1.0);
    let t = c.acos();
    (t - t.sin() * c) * sec_sum / std::f64::consts::PI
}
/// (crown, ground in the sun, ground in the shade)
fn go_mix(index: f64, aspect: f64, lift: f64, tan_sun: f64, tan_view: f64, cos_phi: f64, sin_phi: f64) -> (f64, f64, f64) {
    let ts = aspect * tan_sun;
    let tv = aspect * tan_view;
    let sec_s = (1.0 + ts * ts).sqrt();
    let sec_v = (1.0 + tv * tv).sqrt();
    let seen = (-index * sec_v).exp();
    let both = (-index * (sec_s + sec_v - go_overlap(ts, tv, cos_phi, sin_phi, lift))).exp().min(seen);
    (1.0 - seen, both, seen - both)
}

/// The curve the stand-in had before (frame.wgsl, FOREST_SHADOW_GO off).
fn old_floor_shade(cover: f64, sun_sin: f64) -> f64 {
    1.0 - (1.0 - cover.clamp(0.0, 0.999)).powf(1.0 / sun_sin.max(0.15))
}

#[test]
fn canopy_go_mirror_matches_the_shader_text() {
    // the lines the mirror above copies; a change to one side without the other fails here
    for line in [
        "return -log(1.0 - clamp(cover, 0.0, 0.999));",
        "return index * sqrt(1.0 + t * t);",
        "let s = clamp(sun_sin, 0.15, 1.0);",
        "let tan_zenith = sqrt(max(1.0 - s * s, 0.0)) / s;",
        "return 1.0 - exp(-go_crossings(go_cover_index(cover), aspect, tan_zenith));",
        "let apart2 = max(ts * ts + tv * tv - 2.0 * ts * tv * cos_phi, 0.0);",
        "let c = clamp(lift * sqrt(apart2 + cross * cross) / sec_sum, 0.0, 1.0);",
        "return (t - sin(t) * c) * sec_sum / GO_PI;",
        "let seen = exp(-index * sec_v);",
        "let both = min(exp(-index * (sec_s + sec_v - go_overlap(ts, tv, cos_phi, sin_phi, lift))), seen);",
        "m.ground_shade = seen - both;",
    ] {
        assert!(GO.contains(line), "canopy_go.wgsl no longer has: {line}");
    }
}

#[test]
fn canopy_go_switch_parses() {
    assert_eq!(super::forest_shadow_go_from(None), 0, "unset = off");
    assert_eq!(super::forest_shadow_go_from(Some("0")), 0);
    assert_eq!(super::forest_shadow_go_from(Some("x")), 0);
    assert_eq!(super::forest_shadow_go_from(Some(" 200 ")), 200);
    assert_eq!(super::forest_shadow_go_from(Some("5")), 25);
    assert_eq!(super::forest_shadow_go_from(Some("9000")), 400);
}

#[test]
fn canopy_go_is_wired_and_off_by_default() {
    // off: the old expression, untouched; on: the model with the switch's aspect
    assert!(FRAME.contains("#ifdef FOREST_SHADOW_GO\n#import canopy_go::{go_floor_shade}\n#endif"));
    assert!(FRAME.contains("    return go_floor_shade(c, f32(#{FOREST_SHADOW_GO}) * 0.01, sun_sin);\n#else\n    return 1.0 - pow(1.0 - c, 1.0 / max(sun_sin, 0.15));\n#endif"));
    // both receivers share the one curve, so OFP maps and the Whole World keep agreeing
    assert!(FRAME.contains("return FOREST_SHADOW_OPACITY * forest_floor_shade(cover, sun_sin);"));
    assert!(SHADER3D.contains("let shaded = forest_floor_shade(c, sun_height);"));
}

#[test]
fn canopy_go_round_crowns_are_the_old_curve() {
    for cover in [0.0, 0.05, 0.3, 0.6, 0.9, 0.999, 1.0] {
        for sun in [0.02, 0.15, 0.3, 0.5, 0.8, 1.0] {
            let d = (go_floor_shade(cover, 1.0, sun) - old_floor_shade(cover, sun)).abs();
            assert!(d < 1e-9, "aspect 1 must give the WW-CANOPY-SUN curve (cover {cover}, sun {sun}: {d})");
        }
    }
}

#[test]
fn canopy_go_floor_shade_behaves() {
    // open ground has no shade; a closed canopy shades nearly all of the floor
    assert_eq!(go_floor_shade(0.0, 2.0, 0.5), 0.0);
    assert!(go_floor_shade(0.999, 1.0, 1.0) > 0.99);
    // straight overhead sun: the crowns' shape does not matter, the shade is the cover
    for aspect in [0.5, 1.0, 2.0, 4.0] {
        assert!((go_floor_shade(0.4, aspect, 1.0) - 0.4).abs() < 1e-9);
    }
    // monotonic: more cover, taller crowns and a lower sun each shade more
    let mut last = -1.0;
    for i in 0..=50 {
        let v = go_floor_shade(i as f64 / 50.0, 2.0, 0.5);
        assert!(v >= last && (0.0..=1.0).contains(&v));
        last = v;
    }
    assert!(go_floor_shade(0.5, 2.0, 0.5) > go_floor_shade(0.5, 1.0, 0.5));
    assert!(go_floor_shade(0.5, 1.0, 0.5) > go_floor_shade(0.5, 0.5, 0.5));
    assert!(go_floor_shade(0.5, 2.0, 0.3) > go_floor_shade(0.5, 2.0, 0.6));
    // a worked value: half cover, crowns twice as tall as wide, sun 30 degrees up -> 0.917 (round crowns 0.75)
    assert!((go_floor_shade(0.5, 2.0, 0.5) - 0.9175).abs() < 1e-3);
    assert!((go_floor_shade(0.5, 1.0, 0.5) - 0.75).abs() < 1e-9);
}

#[test]
fn canopy_go_mix_adds_up_and_has_a_hotspot() {
    for &(index, aspect, lift) in &[(0.4, 1.0, 1.6), (1.2, 1.5, 1.6), (0.1, 2.5, 1.2)] {
        for &ts in &[0.0, 0.5, 1.3, 2.7] {
            for &tv in &[0.0, 0.4, 1.0, 3.0] {
                for k in 0..8 {
                    let phi = k as f64 * std::f64::consts::PI / 7.0;
                    let (crown, sun, shade) = go_mix(index, aspect, lift, ts, tv, phi.cos(), phi.sin());
                    assert!((crown + sun + shade - 1.0).abs() < 1e-12);
                    assert!(crown >= 0.0 && sun >= 0.0 && shade >= -1e-12);
                }
            }
        }
        // the sun exactly behind the viewer: every bit of ground that is seen is lit
        let (_, _, shade) = go_mix(index, aspect, lift, 0.9, 0.9, 1.0, 0.0);
        assert!(shade.abs() < 1e-9, "hotspot: no shaded ground in view ({shade})");
        // and the lit ground falls as the sun moves round to face the viewer
        let (_, with, _) = go_mix(index, aspect, lift, 0.9, 0.9, 1.0, 0.0);
        let (_, against, _) = go_mix(index, aspect, lift, 0.9, 0.9, -1.0, 0.0);
        assert!(with > against);
    }
}

// ---- the check: rays through crowns placed at random ----

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> f64 {
        // xorshift64*
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        (self.0.wrapping_mul(0x2545_F491_4F6C_DD1D) >> 11) as f64 / (1u64 << 53) as f64
    }
    /// A Poisson-distributed count (Knuth's product of uniforms; fine up to a mean of a few hundred).
    fn poisson(&mut self, mean: f64) -> usize {
        let floor = (-mean).exp();
        let (mut n, mut p) = (0usize, self.next());
        while p > floor {
            n += 1;
            p *= self.next();
        }
        n
    }
}

/// Does the ray from the origin along `d` (unit, d.1 up) meet the spheroid at `c` (radius r, half height b)?
fn hits(d: (f64, f64, f64), c: (f64, f64, f64), r: f64, b: f64) -> bool {
    // squash the vertical so the crown is a ball of radius r
    let k = r / b;
    let (dx, dy, dz) = (d.0, d.1 * k, d.2);
    let (cx, cy, cz) = (c.0, c.1 * k, c.2);
    let dd = dx * dx + dy * dy + dz * dz;
    let t = (cx * dx + cy * dy + cz * dz) / dd;
    if t <= 0.0 {
        return false;
    }
    let (px, py, pz) = (cx - t * dx, cy - t * dy, cz - t * dz);
    px * px + py * py + pz * pz < r * r
}

/// Shares of trials in which the ground point is (seen from the view direction, seen and sunlit).
fn count(density: f64, r: f64, b: f64, h: f64, tan_sun: f64, tan_view: f64, phi: f64, trials: usize, seed: u64) -> (f64, f64) {
    let dir = |tan: f64, az: f64| {
        let n = (1.0 + tan * tan).sqrt();
        (tan * az.cos() / n, 1.0 / n, tan * az.sin() / n)
    };
    let (sun, view) = (dir(tan_sun, 0.0), dir(tan_view, phi));
    // every crown either ray can meet has its centre within this square round the point
    let reach = (h + b) * tan_sun.max(tan_view) + r;
    // crowns at random means a Poisson number of them in the square, not the same number every time
    let mean = density * 4.0 * reach * reach;
    let mut rng = Rng(seed);
    let (mut seen, mut both) = (0usize, 0usize);
    for _ in 0..trials {
        let (mut v, mut s) = (true, true);
        for _ in 0..rng.poisson(mean) {
            let c = ((rng.next() * 2.0 - 1.0) * reach, h, (rng.next() * 2.0 - 1.0) * reach);
            if v && hits(view, c, r, b) {
                v = false;
            }
            if s && hits(sun, c, r, b) {
                s = false;
            }
        }
        seen += v as usize;
        both += (v && s) as usize;
    }
    (seen as f64 / trials as f64, both as f64 / trials as f64)
}

#[test]
fn canopy_go_matches_a_count_of_random_crowns() {
    // stands like the reference study's: 180 trees a hectare, crowns 5 to 9 m wide, centres 11 to 12 m up
    let stands = [
        (0.018, 2.7, 6.6, 10.7), // open mixed stand: index 0.41, tall crowns
        (0.018, 4.7, 7.6, 12.2), // beech: index 1.25
        (0.030, 2.0, 2.0, 6.0),  // young round crowns
    ];
    let views = [(0.6, 0.0, 0.0), (0.6, 0.6, 0.0), (0.6, 0.6, 1.2), (1.3, 0.4, 3.14159), (0.3, 1.7, 0.7), (1.3, 1.3, 2.2)];
    let (mut err_seen, mut err_both, mut worst_seen, mut worst_both, mut n) = (0.0f64, 0.0f64, 0.0f64, 0.0f64, 0);
    for (si, &(density, r, b, h)) in stands.iter().enumerate() {
        let index = density * std::f64::consts::PI * r * r;
        let (aspect, lift) = (b / r, h / b);
        for (vi, &(tan_sun, tan_view, phi)) in views.iter().enumerate() {
            let (seen, both) = count(density, r, b, h, tan_sun, tan_view, phi, 6000, 0x9E37_79B9 + (si * 16 + vi) as u64);
            let (crown, sun, shade) = go_mix(index, aspect, lift, tan_sun, tan_view, phi.cos(), phi.sin());
            let (e1, e2) = ((1.0 - crown - seen).abs(), (sun - both).abs());
            assert!((sun + shade - (1.0 - crown)).abs() < 1e-12);
            err_seen += e1;
            err_both += e2;
            worst_seen = worst_seen.max(e1);
            worst_both = worst_both.max(e2);
            n += 1;
        }
    }
    let (mean_seen, mean_both) = (err_seen / n as f64, err_both / n as f64);
    println!("canopy_go vs count: ground seen mean {mean_seen:.4} worst {worst_seen:.4}; seen and sunlit mean {mean_both:.4} worst {worst_both:.4} ({n} cases)");
    // the gap law is exact for crowns placed at random: only the count's own noise (6000 trials: about 0.006) is left
    assert!(mean_seen < 0.01 && worst_seen < 0.03, "ground seen: mean {mean_seen}, worst {worst_seen}");
    // the overlap term is an approximation (two circles for two ellipses); the study measured 0.009 mean, 0.042 worst
    assert!(mean_both < 0.02 && worst_both < 0.06, "seen and sunlit: mean {mean_both}, worst {worst_both}");
}

#[test]
fn canopy_go_floor_shade_matches_the_count() {
    // the share of the floor in the crowns' shade is 1 - the share a sun ray reaches
    for &(density, r, b, h, tan_sun) in &[(0.018, 2.7, 6.6, 10.7, 1.0), (0.018, 4.7, 7.6, 12.2, 0.5), (0.030, 2.0, 2.0, 6.0, 1.7)] {
        let (seen, _) = count(density, r, b, h, 0.0, tan_sun, 0.0, 8000, 77);
        let index = density * std::f64::consts::PI * r * r;
        let cover = 1.0 - (-index).exp();
        let sun_sin = 1.0 / (1.0 + tan_sun * tan_sun).sqrt();
        let model = go_floor_shade(cover, b / r, sun_sin);
        assert!((model - (1.0 - seen)).abs() < 0.025, "floor shade {model} against the count {}", 1.0 - seen);
    }
}

/// naga_oil + naga validation of the model and of both arms of its user, without a GPU device.
fn compose_probe(go_aspect: Option<u32>) -> Result<(), String> {
    use naga_oil::compose::{NagaModuleDescriptor, ShaderDefValue};
    let source = "#import frame::{forest_shadow_standin, forest_floor_shade}\n\
                  #import canopy_go::{go_mix, go_floor_shade}\n\
                  @fragment fn fs() -> @location(0) vec4<f32> {\n\
                      let m = go_mix(0.4, 2.0, 1.6, 0.6, 0.6, 0.5, 0.8);\n\
                      return vec4<f32>(forest_floor_shade(0.5, 0.5), forest_shadow_standin(0.5, 0.5),\n\
                                       m.crown + m.ground_sun + m.ground_shade, go_floor_shade(0.5, 2.0, 0.5));\n\
                  }\n";
    let mut defs = std::collections::HashMap::new();
    defs.insert("FOREST_SHADOW_BAND".to_string(), ShaderDefValue::UInt(85));
    defs.insert("FOREST_SHADOW_TIER".to_string(), ShaderDefValue::UInt(0));
    defs.insert("FOREST_SHADOW_NEAR".to_string(), ShaderDefValue::UInt(12));
    if let Some(a) = go_aspect {
        defs.insert("FOREST_SHADOW_GO".to_string(), ShaderDefValue::UInt(a));
    }
    let mut composer = super::build_composer();
    composer
        .make_naga_module(NagaModuleDescriptor { source, file_path: "canopy_go_probe.wgsl", shader_defs: defs, ..Default::default() })
        .map(|_| ())
        .map_err(|e| e.emit_to_string(&composer))
}

#[test]
fn canopy_go_composes_with_the_switch_on_and_off() {
    if let Err(e) = compose_probe(None) {
        panic!("switch off: {e}");
    }
    if let Err(e) = compose_probe(Some(200)) {
        panic!("switch on: {e}");
    }
}

#[test]
fn canopy_go_is_among_the_test_shader_defs() {
    // the renderer's own defs carry the switch in tests, so every test that composes with them covers the model
    assert!(super::shader_defs().contains_key("FOREST_SHADOW_GO"));
}
