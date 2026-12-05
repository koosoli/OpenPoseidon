//! TERRAIN-SMOOTH (docs/handover/TERRAIN-SMOOTH.md): the switches of the drawn-ground smoothing in
//! shaders/terrain_smooth.wgsl. Startup switches become WGSL constants (so the default build
//! compiles the feature out); WGR_TERRAIN_SMOOTH_HIDDEN is polled while running, so one launch
//! can capture the same pose with and without it (POSEIDON_SHOT_SETENV).

use std::sync::OnceLock;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SmoothSettings {
    pub enabled: bool,
    /// x0, z0, x1, z1 in world metres.
    pub region: [f32; 4],
    pub shape_max: f32,
    pub micro_geo: f32,
    pub micro_normal: f32,
    /// CDLOD leaves are split 2^subdiv times finer than the heightmap's 32-texel leaf.
    pub subdiv: u32,
}

impl Default for SmoothSettings {
    fn default() -> Self {
        Self { enabled: false, region: [-1.0e9, -1.0e9, 1.0e9, 1.0e9], shape_max: 0.3, micro_geo: 0.0,
               micro_normal: 1.0, subdiv: 2 }
    }
}

fn parse(get: impl Fn(&str) -> Option<String>) -> SmoothSettings {
    let mut s = SmoothSettings::default();
    // Default OFF since TERRAIN-HIRES (LandSave.cpp) smooths the land grid in the physics heightfield itself;
    // this +-0.3 m drawn-only layer would round the same creases twice. WGR_TERRAIN_SMOOTH=1 = on.
    s.enabled = get("WGR_TERRAIN_SMOOTH").is_some_and(|v| !v.trim().is_empty() && v.trim() != "0");
    let num = |name: &str| get(name).and_then(|v| v.trim().parse::<f32>().ok()).filter(|v| v.is_finite());
    if let Some(r) = get("WGR_TERRAIN_SMOOTH_REGION") {
        let v: Vec<f32> = r.split(',').filter_map(|x| x.trim().parse::<f32>().ok()).collect();
        if v.len() == 4 && v.iter().all(|x| x.is_finite()) {
            s.region = [v[0].min(v[2]), v[1].min(v[3]), v[0].max(v[2]), v[1].max(v[3])];
        }
    }
    if let Some(v) = num("WGR_TERRAIN_SMOOTH_MAX") { s.shape_max = v.clamp(0.0, 20.0); }
    if let Some(v) = num("WGR_TERRAIN_SMOOTH_MICRO") { s.micro_geo = v.clamp(0.0, 2.0); }
    if let Some(v) = num("WGR_TERRAIN_SMOOTH_NORMAL") { s.micro_normal = v.clamp(0.0, 10.0); }
    if let Some(v) = num("WGR_TERRAIN_SMOOTH_SUBDIV") { s.subdiv = (v as u32).min(4); }
    s
}

pub fn settings() -> SmoothSettings {
    static S: OnceLock<SmoothSettings> = OnceLock::new();
    *S.get_or_init(|| parse(|n| std::env::var(n).ok()))
}

/// 1 while the smoothing is drawn, 0 when it is compiled out or WGR_TERRAIN_SMOOTH_HIDDEN=1.
/// Read every frame by the terrain, grass and object-conform uploads; the environment is looked up
/// at most every 100 ms (std::env::var takes a process-wide lock on Windows).
/// runtime_weight for a world with this land/heightmap grid. Only a heightmap REFINED from a coarser land
/// grid (OFP's 50 m cells over 6.25 m; any world the terrain detail setting subdivides) has land-grid facets.
/// A native grid (Enfusion, the Earth ground: land_grid == terrain_grid) gets 0. Same rule in
/// TerrainWgpu.cpp (mesh split) and Landscape::DrawnGroundOffset (decals).
pub fn world_weight(land_grid: f32, terrain_grid: f32) -> f32 {
    if !(terrain_grid > 0.0 && land_grid / terrain_grid >= 1.5) {
        return 0.0;
    }
    runtime_weight()
}

pub fn runtime_weight() -> f32 {
    if !settings().enabled {
        return 0.0;
    }
    use std::sync::Mutex;
    use std::time::{Duration, Instant};
    static LAST: Mutex<Option<(Instant, f32)>> = Mutex::new(None);
    let mut last = LAST.lock().unwrap_or_else(|e| e.into_inner());
    if let Some((at, w)) = *last {
        if at.elapsed() < Duration::from_millis(100) {
            return w;
        }
    }
    let hidden = std::env::var("WGR_TERRAIN_SMOOTH_HIDDEN").is_ok_and(|v| !v.is_empty() && v != "0");
    let w = if hidden { 0.0 } else { 1.0 };
    *last = Some((Instant::now(), w));
    w
}

fn fmt(v: f32) -> String {
    format!("{v:?}")
}

/// terrain_smooth.wgsl with its constants set from `s`.
pub fn shader_source_for(s: &SmoothSettings) -> String {
    let src = include_str!("../shaders/terrain_smooth.wgsl");
    if !s.enabled {
        return src.to_string();
    }
    let r = s.region;
    let swaps = [
        ("const TS_ENABLED: bool = false;", "const TS_ENABLED: bool = true;".to_string()),
        ("const TS_REGION: vec4<f32> = vec4<f32>(-1.0e9, -1.0e9, 1.0e9, 1.0e9);",
         format!("const TS_REGION: vec4<f32> = vec4<f32>({}, {}, {}, {});", fmt(r[0]), fmt(r[1]), fmt(r[2]), fmt(r[3]))),
        ("const TS_SHAPE_MAX: f32 = 0.3;", format!("const TS_SHAPE_MAX: f32 = {};", fmt(s.shape_max.max(1.0e-3)))),
        ("const TS_MICRO_GEO: f32 = 0.0;", format!("const TS_MICRO_GEO: f32 = {};", fmt(s.micro_geo))),
        ("const TS_MICRO_NORMAL: f32 = 1.0;", format!("const TS_MICRO_NORMAL: f32 = {};", fmt(s.micro_normal))),
    ];
    let mut out = src.to_string();
    for (from, to) in swaps {
        assert!(out.contains(from), "terrain_smooth.wgsl lost the line `{from}`");
        out = out.replacen(from, &to, 1);
    }
    out
}

pub fn shader_source() -> &'static str {
    static SRC: OnceLock<&'static str> = OnceLock::new();
    SRC.get_or_init(|| Box::leak(shader_source_for(&settings()).into_boxed_str()))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn env(pairs: &'static [(&'static str, &'static str)]) -> impl Fn(&str) -> Option<String> {
        move |n| pairs.iter().find(|(k, _)| *k == n).map(|(_, v)| v.to_string())
    }

    #[test]
    fn default_is_off_and_zero_compiles_it_out() {
        assert!(!parse(env(&[])).enabled);
        assert!(parse(env(&[("WGR_TERRAIN_SMOOTH", "1")])).enabled);
        let s = parse(env(&[("WGR_TERRAIN_SMOOTH", "0")]));
        assert!(!s.enabled);
        assert_eq!(shader_source_for(&s), include_str!("../shaders/terrain_smooth.wgsl"));
    }

    // The ENABLED module only exists when WGR_TERRAIN_SMOOTH=1 is set at start-up, so without this
    // a shader error in it would surface as a launch that fails, not as a red test.
    #[test]
    fn enabled_module_composes_into_every_user() {
        let s = SmoothSettings { enabled: true, micro_geo: 0.05, region: [7000.0, 0.0, 9000.0, 1500.0],
                                 ..Default::default() };
        let src = shader_source_for(&s);
        for (source, file_path) in [
            (include_str!("terrain.wgsl"), "terrain/terrain.wgsl"),
            (include_str!("../grass/grass.wgsl"), "grass/grass.wgsl"),
            (include_str!("../gfx3d/shader3d.wgsl"), "gfx3d/shader3d.wgsl"),
            (include_str!("../gfx3d/gpu_driven.wgsl"), "gfx3d/gpu_driven.wgsl"),
            (include_str!("../gfx3d/gpu_driven_shadow.wgsl"), "gfx3d/gpu_driven_shadow.wgsl"),
            (include_str!("../gfx3d/shadow_depth.wgsl"), "gfx3d/shadow_depth.wgsl"),
        ] {
            let mut composer = crate::shaders::build_composer_with_smooth(&src);
            if let Err(e) = composer.make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source,
                file_path,
                ..Default::default()
            }) {
                panic!("{file_path} with TERRAIN-SMOOTH on: {}", e.emit_to_string(&composer));
            }
        }
    }

    #[test]
    fn region_and_bounds_reach_the_shader() {
        let s = parse(env(&[("WGR_TERRAIN_SMOOTH", "1"), ("WGR_TERRAIN_SMOOTH_REGION", "9000,1000,7000,2500"),
                            ("WGR_TERRAIN_SMOOTH_MAX", "0.2")]));
        assert!(s.enabled);
        assert_eq!(s.region, [7000.0, 1000.0, 9000.0, 2500.0]);
        let src = shader_source_for(&s);
        assert!(src.contains("const TS_ENABLED: bool = true;"));
        assert!(src.contains("vec4<f32>(7000.0, 1000.0, 9000.0, 2500.0)"));
        assert!(src.contains("const TS_SHAPE_MAX: f32 = 0.2;"));
    }
}
