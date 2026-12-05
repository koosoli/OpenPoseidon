// WW-GROUND-AUTO, WW-CANOPY-SHADE, WW-GROUND-POM and WW-ROAD-SEAT (Whole World, MrDudeX 2026-12-02): the shader side of
// each switch is present and keyed to the value its C++ side writes (shader3d validation is ww_facade_tests').

const SHADER: &str = include_str!("shader3d.wgsl");
const ENGINE: &str = include_str!("../../../EngineWgpu.cpp");
const TILES: &str = include_str!("../../../EarthTileCache.cpp");

#[test]
fn ww_ground_auto_blends_by_the_photo_share() {
    // C++: reflect0.w = 2 + 0.49 s for a share s in (0, 1); the shader reads it back and gives the photo that share
    assert!(ENGINE.contains("2.0f + 0.49f * photoShare"));
    assert!(SHADER.contains("clamp((material.reflect0.w - 2.0) / 0.49, 0.0, 1.0)"));
    assert!(SHADER.contains("let emg_keep = cov.known * (1.0 - emg_auto);"));
    assert!(TILES.contains("\"WGR_EARTH_GROUND_AUTO\""));
    // the encoding stays inside emg_on's range and above the tint's 1..1.98
    assert!(SHADER.contains("material.reflect0.w < 2.5;"));
    let share = |agl: f32| {
        let t = ((agl - 50.0) / 50.0).clamp(0.0, 1.0);
        t * t * (3.0 - 2.0 * t)
    };
    assert_eq!(share(2.0), 0.0);
    assert_eq!(share(50.0), 0.0);
    assert_eq!(share(100.0), 1.0);
    assert!((share(75.0) - 0.5).abs() < 1.0e-6);
    assert!(2.0 + 0.49 * share(99.0) < 2.5);
}

#[test]
fn ww_canopy_shade_bit_matches() {
    assert!(ENGINE.contains("bits |= 1u << 18;"));
    assert_eq!(1u32 << 18, 262144);
    assert!(SHADER.contains("& 262144u) != 0u && emg_canopy > 0.0"));
}

#[test]
fn ww_ground_pom_bit_takes_v2_depth_but_old_shadow() {
    assert!(ENGINE.contains("(pomWw && pomWw[0] == '0' ? 0 : 4)"));
    assert!(SHADER.contains("if ((egm_relief_mode & 5u) != 0u) { return depth2[min(layer, 19u)]; }"));
    // v2's soft shadow only for bit 0 itself
    assert!(SHADER.contains("if ((egm_relief_mode & 1u) != 0u) {\n            for (var j = 1u; j <= 6u; j++) {"));
}

#[test]
fn ww_road_seat_mode_is_wired() {
    assert!(ENGINE.contains("d.conform2 = {0.0f, 0.0f, -2.0f, 0.0f};"));
    assert!(SHADER.contains("if (mode < -1.5 && weather_depth < 0.5) {"));
}

#[test]
fn ww_forest_shadow_bits_match() {
    // WW-GROUND-FAR-SHADOW bit 19, WW-CANOPY-ALT bit 20, WW-SHADOW-GATE counts the Earth trees
    assert!(ENGINE.contains("bits |= 1u << 19;"));
    assert!(ENGINE.contains("bits |= 1u << 20;"));
    assert_eq!(1u32 << 19, 524288);
    assert_eq!(1u32 << 20, 1048576);
    assert!(SHADER.contains("& 524288u) != 0u;"));
    assert!(SHADER.contains("& 1048576u) != 0u);"));
    assert!(ENGINE.contains("!_earthTreeInstances.empty() || _geometryPageFixtureActive"));
    // the stand-in: about the cover at a high sun, more as it sinks, never above 85 %
    let shaded = |c: f32, sun: f32| 1.0 - (1.0 - c).powf(1.0 / sun.max(0.15));
    assert!((shaded(0.6, 1.0) - 0.6).abs() < 1.0e-6);
    assert!(shaded(0.6, 0.3) > shaded(0.6, 0.8));
    assert!(0.85 * shaded(0.999, 0.15) <= 0.85);
}
