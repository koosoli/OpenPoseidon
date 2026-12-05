//! LAMP-CORE: CPU replica of the emitter-radius encoding (EngineWgpu.cpp light upload) and the
//! falloff that reads it (lighting.wgsl light_flat_ratio / light_core_atten). The replica is held
//! to the sources by text, so a change to either side that is not mirrored here fails.

/// EngineWgpu.cpp: the kind code with the emitter radius in its fraction, away from zero.
fn encode(kind: f32, start_atten: f32, source_radius: f32) -> f32 {
    if source_radius > 0.0 && start_atten > 0.0 && source_radius < start_atten {
        let q = (source_radius / start_atten).clamp(0.002, 1.0);
        let f = 0.5 * (1.0 - q);
        if kind < 0.0 { kind - f } else { kind + f }
    } else {
        kind
    }
}

/// lighting.wgsl light_flat_ratio (WGSL fract(x) = x - floor(x)).
fn flat_ratio(dir_w: f32) -> f32 {
    let a = dir_w.abs();
    1.0 - 2.0 * (a - a.floor())
}

/// lighting.wgsl light_core_atten.
fn core_atten(dir_w: f32, size2: f32, start_atten2: f32) -> f32 {
    let q2 = flat_ratio(dir_w);
    let qq = q2 * q2;
    if size2 >= start_atten2 * qq { start_atten2 / size2 } else { 1.0 / qq }
}

/// The falloff before LAMP-CORE: select(1.0, start_atten2 / size2, size2 >= start_atten2).
fn old_atten(size2: f32, start_atten2: f32) -> f32 {
    if size2 >= start_atten2 { start_atten2 / size2 } else { 1.0 }
}

/// Every kind code the upload writes: point, spot, shadowed spot 2+slot (24 slots), shadowed point -(1+first).
fn kinds() -> Vec<f32> {
    let mut k = vec![0.0, 1.0];
    k.extend((0..24).map(|s| 2.0 + s as f32));
    k.extend((0..19).map(|f| -(1.0 + f as f32)));
    k
}

fn distances() -> impl Iterator<Item = f32> {
    (1..4000).map(|i| i as f32 * 0.005)
}

#[test]
fn lamp_core_no_radius_is_todays_falloff_bit_for_bit() {
    for kind in kinds() {
        for core in [0.03_f32, 0.1, 0.5, 1.4, 2.8, 7.0, 30.0] {
            // no radius, and a radius not below the core: both leave dir.w an integer
            for src in [0.0_f32, -1.0, core, core * 1.5] {
                let w = encode(kind, core, src);
                assert_eq!(w.to_bits(), kind.to_bits(), "kind {kind} core {core} src {src}");
                assert_eq!(flat_ratio(w), 1.0);
                let start2 = core * core;
                for d in distances() {
                    let size2 = d * d;
                    assert_eq!(core_atten(w, size2, start2).to_bits(), old_atten(size2, start2).to_bits(),
                               "kind {kind} core {core} d {d}");
                }
            }
        }
    }
}

#[test]
fn lamp_core_small_source_keeps_the_intensity_and_only_moves_the_cap() {
    for kind in kinds() {
        for (core, src) in [(1.4_f32, 0.1_f32), (1.4, 0.05), (2.8, 0.3), (0.5, 0.2), (7.0, 0.02)] {
            let w = encode(kind, core, src);
            let q = flat_ratio(w);
            assert!((q * core - src).abs() < 2e-4 * core.max(1.0), "kind {kind}: q {q} core {core} src {src}");
            let start2 = core * core;
            for d in distances() {
                let size2 = d * d;
                let e = core_atten(w, size2, start2);
                if d >= core {
                    // outside today's core: exactly today's irradiance
                    assert_eq!(e.to_bits(), old_atten(size2, start2).to_bits(), "kind {kind} core {core} d {d}");
                } else if d >= src * 1.01 {
                    // between source and core: inverse square continues, brighter than today's flat 1
                    assert!((e - start2 / size2).abs() <= 1e-6 * e, "d {d}");
                    assert!(e >= 1.0);
                } else if d < src * 0.99 {
                    // inside the source: flat at I / r_src^2
                    assert!((e - start2 / (src * src)).abs() <= 1e-2 * e, "flat cap: {e} at d {d}");
                }
            }
        }
    }
}

#[test]
fn lamp_core_fraction_leaves_every_kind_decoder_unchanged() {
    for kind in kinds() {
        for q in [1.0_f32, 0.9, 0.5, 0.1, 0.01, 0.002, 0.0] {
            let w = encode(kind, 1.0, q);
            // lighting.wgsl / shading.wgsl / layered_fog.wgsl / tunnel_haze.rs / underwater.rs
            assert_eq!(w > 0.5, kind > 0.5, "spot test, kind {kind} q {q}");
            assert_eq!(w > 1.5, kind > 1.5, "shadowed spot test");
            assert_eq!(w < -0.5, kind < -0.5, "shadowed point test");
            assert_eq!(w <= 0.5, kind <= 0.5, "pick_torch point test");
            if kind > 1.5 {
                assert_eq!(w as i32 - 2, kind as i32 - 2, "spot slot");
            }
            if kind < -0.5 {
                assert_eq!((-w) as i32 - 1, (-kind) as i32 - 1, "cube first slot");
            }
            // layered_fog.rs drops |dir.w| > 26; the largest kind (25) must still pass
            assert_eq!(w.abs() > 26.0, kind.abs() > 26.0);
            assert!(flat_ratio(w) > 0.0 && flat_ratio(w) <= 1.0);
        }
    }
}

#[test]
fn lamp_core_replica_matches_the_sources() {
    let lighting = include_str!("lighting.wgsl");
    for line in [
        "    return 1.0 - 2.0 * fract(abs(light.dir.w));",
        "    let q2 = light_flat_ratio(light);",
        "    let qq = q2 * q2;",
        "    return select(1.0 / qq, start_atten2 / size2, size2 >= start_atten2 * qq);",
        "        let base_atten = light_core_atten(light, size2, start_atten2);",
    ] {
        assert!(lighting.contains(line), "lighting.wgsl lost: {line}");
    }
    assert!(!lighting.contains("select(1.0, start_atten2 / size2, size2 >= start_atten2);"),
            "lighting.wgsl: a local-light loop still uses the flat core without the source radius");
    let shading = include_str!("shading.wgsl");
    assert!(shading.contains("let base_atten = light_core_atten(light, size2, start_atten2);"));
    assert!(!shading.contains("local_source_radius(light.pos.w)"), "reflect_lights_specular PCSS ignores the source");
    let fog = include_str!("../layered_fog.wgsl");
    assert!(fog.contains("let flat_q=1.0-2.0*fract(abs(light.dir.w));"));
    assert!(fog.contains("min(1.0/(flat_q*flat_q),core2/max(distance2,1e-8))"));
    let cpp = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../EngineWgpu.cpp"))
        .expect("EngineWgpu.cpp next to the crate");
    for line in [
        "if (src.sourceRadius > 0.0f && src.startAtten > 0.0f && src.sourceRadius < src.startAtten)",
        "const float q = std::clamp(src.sourceRadius / src.startAtten, 0.002f, 1.0f);",
        "const float f = 0.5f * (1.0f - q);",
        "kind = kind < 0.0f ? kind - f : kind + f;",
    ] {
        assert!(cpp.contains(line), "EngineWgpu.cpp lost: {line}");
    }
    // tunnel_haze.rs decodes with the same formula
    for w in [0.0_f32, 1.0, 2.3, -7.25, 0.4995, 25.1] {
        assert_eq!(crate::tunnel_haze::light_flat_ratio(w).to_bits(), flat_ratio(w).to_bits());
    }
}
