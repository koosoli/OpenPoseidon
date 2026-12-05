//! FOREST-SHADOW-BAND: the canopy stand-in past the first cascade (frame.wgsl canopy_sun_shadow,
//! forest_shadow_handover / forest_shadow_standin; shader3d WW-CANOPY-SHADE).

const FRAME: &str = include_str!("frame.wgsl");
const SHADER3D: &str = include_str!("../gfx3d/shader3d.wgsl");

#[test]
fn forest_shadow_band_knobs_parse() {
    assert_eq!(super::forest_shadow_band_from(None, None), (85, 0));
    assert_eq!(super::forest_shadow_band_from(Some("0"), None), (0, 0), "0 compiles the old terms");
    assert_eq!(super::forest_shadow_band_from(Some(" 70 "), Some("1")), (70, 1));
    assert_eq!(super::forest_shadow_band_from(Some("250"), Some("9")), (100, 3));
    assert_eq!(super::forest_shadow_band_from(Some("x"), Some("y")), (85, 0));
}

#[test]
fn forest_shadow_band_is_wired_and_gated() {
    // every receiver of canopy_sun_shadow (terrain, grass, objects) gets it; it is max()ed with the old far term
    assert!(FRAME.contains("return max(far_s, forest_shadow_standin(shade, l.y) * near_w);"));
    // off -> the helpers return 0, so the old term is exact
    assert!(FRAME.contains("fn forest_shadow_handover(world_rel: vec3<f32>) -> f32 {\n#ifdef FOREST_SHADOW_BAND"));
    assert!(FRAME.contains("fn forest_shadow_standin(cover: f32, sun_sin: f32) -> f32 {\n#ifdef FOREST_SHADOW_BAND"));
    // only under a dense canopy (the lone-tree square guard) and well below its top
    assert!(FRAME.contains("smoothstep(CANOPY_GI_DENSE_LO, CANOPY_GI_DENSE_HI, c0.a)"));
    // the WW ground takes the same stand-in by min(), never a second multiply inside the map
    assert!(SHADER3D.contains("sun_occlusion = min(sun_occlusion, 1.0 - forest_shadow_standin(c, sun_height) * forest_shadow_handover(in.world_pos));"));
}

/// The CPU mirror of forest_shadow_handover's ramp and forest_shadow_standin.
fn smoothstep(a: f32, b: f32, x: f32) -> f32 {
    let t = ((x - a) / (b - a)).clamp(0.0, 1.0);
    t * t * (3.0 - 2.0 * t)
}
fn handover_tier(splits: [f32; 4], tier: usize, depth: f32) -> f32 {
    let prev = if tier > 0 { splits[tier - 1] } else { 0.0 };
    let end = splits[tier];
    let band = ((end - prev) * 0.15).max(0.001);
    smoothstep(end - band, end, depth)
}
fn handover(splits: [f32; 4], tier: usize, depth: f32) -> f32 {
    // the distance ramp (default 12..24 m) pushed out of the way: these checks are about the tier ramp
    handover_tier(splits, tier, depth).max(smoothstep(1e4, 2e4, depth))
}

#[test]
fn forest_shadow_band_also_comes_in_by_distance() {
    assert!(FRAME.contains("return max(smoothstep(end - band, end, metric), by_dist);"));
    let near = |d: f32| smoothstep(12.0, 24.0, d);
    assert_eq!(near(12.0), 0.0);
    assert_eq!(near(24.0), 1.0);
    // a far first split (long shadow distance): the floor 25-60 m out still gets the stand-in
    let splits = [80.0, 200.0, 500.0, 1200.0];
    assert_eq!(handover_tier(splits, 0, 40.0).max(near(40.0)), 1.0);
}
fn standin(pct: f32, cover: f32, sun: f32) -> f32 {
    let c = cover.clamp(0.0, 0.999);
    pct * 0.01 * (1.0 - (1.0 - c).powf(1.0 / sun.max(0.15)))
}

#[test]
fn forest_shadow_band_fades_in_over_the_cascade_blend_band() {
    let splits = [24.0, 70.0, 180.0, 600.0];
    // the cascades blend tier 0 into tier 1 over its last 15 %: the stand-in takes over over exactly that span
    assert_eq!(handover(splits, 0, 0.0), 0.0);
    assert_eq!(handover(splits, 0, 24.0 * 0.85 - 0.01), 0.0);
    assert!((handover(splits, 0, 24.0 * 0.925) - 0.5).abs() < 1e-3);
    assert_eq!(handover(splits, 0, 24.0), 1.0);
    assert_eq!(handover(splits, 0, 900.0), 1.0, "stays on past every cascade: no lit ring at the map's end");
    // monotonic: no pop anywhere along the ray
    let mut last = 0.0;
    for i in 0..400 {
        let h = handover(splits, 0, i as f32 * 0.1);
        assert!(h >= last);
        last = h;
    }
    assert_eq!(handover(splits, 1, 60.0), 0.0);
    assert_eq!(handover(splits, 1, 70.0), 1.0);
}

#[test]
fn forest_shadow_standin_matches_the_ww_curve() {
    // same as WW-CANOPY-SUN at the default strength: 0.85 x (1 - (1 - c)^(1 / sin e))
    for (c, s) in [(0.6f32, 1.0f32), (0.95, 0.8), (0.999, 0.3), (0.3, 0.15)] {
        let ww = 0.85 * (1.0 - (1.0 - c.clamp(0.0, 0.999)).powf(1.0 / s.max(0.15)));
        assert!((standin(85.0, c, s) - ww).abs() < 1e-6);
    }
    assert!(standin(85.0, 1.0, 0.9) <= 0.85 + 1e-6, "gaps in the leaves: never full shade");
    assert!(standin(85.0, 0.6, 0.3) > standin(85.0, 0.6, 0.8), "a lower sun shades more of the floor");
    assert_eq!(standin(85.0, 0.0, 0.9), 0.0, "no canopy, no stand-in");
}
