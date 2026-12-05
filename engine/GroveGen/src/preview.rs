//! The two leaf-texture helpers of Grove Studio's preview bridge (src/preview.rs) that the game export uses,
//! copied verbatim; the renderer bridge itself (wgpu, Solstice renderer) is not part of the generator.
#[allow(unused_imports)]
use crate::detmath::DetMath as _;
use crate::tree::{self, Settings};
use image::imageops::FilterType;

const TEX_SIZE: u32 = 256;

pub(crate) fn leaf_rgba(settings: &Settings) -> Vec<u8> {
    if let Some(path) = &settings.leaf_atlas_path {
        match image::open(path) {
            Ok(image) => return image.resize_exact(TEX_SIZE, TEX_SIZE, FilterType::Triangle).into_rgba8().into_raw(),
            Err(err) => crate::log::log(format!("Could not load leaf atlas {path}: {err}; using generated atlas")),
        }
    }
    let mut color = crate::reference::leaf_atlas(settings).expect("known species").to_vec();
    if settings.season == 0 { return color; }
    // Recolor the actual species atlas while retaining its veins and mottling.
    let linear = |b: u8| ((b as f32 / 255. + 0.055) / 1.055).d_powf(2.4);
    let centers: [[f32;3];4] = std::array::from_fn(|variant| {
        let i = (128 * 256 + variant * 64 + 32) * 4;
        [linear(color[i]), linear(color[i+1]), linear(color[i+2])]
    });
    for (i, p) in color.chunks_exact_mut(4).enumerate() {
        let variant = (i % 256) / 64;
        let target = tree::leaf_color(settings, variant);
        for ch in 0..3 {
            let detail = (linear(p[ch]) / centers[variant][ch].max(0.001)).clamp(0.4, 1.8);
            p[ch] = (tree::srgb(target[ch] * detail) * 255.).round().clamp(0.,255.) as u8;
        }
    }
    color
}

/// Leaf relief for the original or game atlas. Spray cards keep neutral normals so tiny
/// baked silhouettes do not turn into glossy bumps; the individual-leaf bands use veins.
pub(crate) fn leaf_surface_maps(settings: &Settings, game: bool, edge: usize) -> (Vec<u8>, Vec<u8>) {
    let source = crate::reference::leaf_maps(settings).expect("known species");
    let mut normals = vec![128; edge * edge * 2];
    let mut data = vec![128; edge * edge * 2];
    if settings.leaf_atlas_path.is_some() { return (normals, data); }
    for y in 0..edge {
        let v = (y as f32 + 0.5) / edge as f32;
        let along = if !game { Some(v) } else {
            [crate::gamelod::OPAQUE, crate::gamelod::CUTOUT].iter()
                .find(|r| v >= r.0 && v <= r.1).map(|r| (v-r.0)/(r.1-r.0))
        };
        let Some(along) = along else { continue; };
        for x in 0..edge {
            let sx = (x * 256 / edge).min(255);
            let sy = ((along * 256.) as usize).min(255);
            let src = (sy*256+sx)*2; let dst = (y*edge+x)*2;
            normals[dst..dst+2].copy_from_slice(&source.normal_mips[0][src..src+2]);
            // Preserve the editor roughness slider's scale with subtle local variation.
            let r = source.material_mips[0][src] as f32;
            data[dst] = (128. + (r-128.) * 0.25).clamp(96.,160.) as u8;
        }
    }
    (normals, data)
}
