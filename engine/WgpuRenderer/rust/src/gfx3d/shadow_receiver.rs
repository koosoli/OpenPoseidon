//! SOLSTICE-PORT-2 (b): a sun cascade culls only what can shadow ITS slice.
//!
//! A frustum tier is fitted to the bounding sphere of its slice of the view frustum, so its
//! square box holds far more than the slice: for the 1,200 m reach the far tier's box is well
//! over a kilometre across, most of it beside or behind the camera. A caster can only darken a
//! receiver in the slice if it lies inside the slice or TOWARDS THE SUN from it. That swept
//! volume is bounded by exactly those planes of the slice whose inward normal faces the sun
//! (n . to_sun >= 0): moving a point towards the sun can never take it out through one of
//! them. Every subset of those planes is still conservative, so they ride the cull as extra
//! frustum planes and nothing that can shadow a visible receiver is dropped.
//!
//! Ported in idea from Solstice (SamG-Coder/solstice, commits 56a345d and cff20e1, MIT licence);
//! the code here is ours. What the receiver set is follows `shaders/shadow.wgsl`
//! shadow_strength_lod: tier c (frustum tiers only) serves eye depths up to splits[c], and as the
//! blend partner of tier c-1 it is also read back to splits[c-1] - 15 % of that tier's span.
//! The first frustum tier has no near plane (it also serves the frustum corners inside the omni
//! radius in eye depth). Omni tiers serve every direction and are left alone.
//!
//! Padding covers what reads the map off the receiver's own texel: the PCSS search and disk
//! (100 m x tan(sun radius)), the tent and normal offset (a few texels), and a slack that lets a
//! KEPT far cascade (UpdateShadowCascadeCache) stay valid while the camera drifts. A kept layer
//! whose stored planes no longer hold this frame's slice corners is re-rendered (vetoed keep), so
//! coverage is exact whatever the slack.
//!
//! Switch: WGR_SHADOW_RECEIVER_CULL, default on (0 = the old box-only cull). WGR_SHADOW_RECEIVER_SLACK
//! is the slack as a fraction of the tier's far split (default 0.03).

use glam::{Mat4, Vec3, Vec4};

/// One cascade's receiver planes, camera-relative to `cam` (the main camera), PADDED.
#[derive(Clone, Debug)]
pub struct Stamp {
    pub planes: Vec<[f32; 4]>,
    pub cam: Vec3,
    /// The part of the padding that is filter footprint, not slack: a corner must stay inside
    /// by at least this much for the kept layer to remain valid.
    pub footprint: f32,
}

pub fn enabled() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| {
        let on = std::env::var("WGR_SHADOW_RECEIVER_CULL").map(|v| v != "0").unwrap_or(true);
        eprintln!("[wgr] shadow receiver-plane cull: {} (WGR_SHADOW_RECEIVER_CULL)", if on { "on" } else { "off" });
        on
    })
}

pub fn slack_fraction() -> f32 {
    static S: std::sync::OnceLock<f32> = std::sync::OnceLock::new();
    *S.get_or_init(|| {
        std::env::var("WGR_SHADOW_RECEIVER_SLACK")
            .ok()
            .and_then(|v| v.parse::<f32>().ok())
            .filter(|v| v.is_finite() && *v >= 0.0)
            .unwrap_or(0.03)
    })
}

/// The four corner rays of the main view (camera at the origin; `vp` is proj * a
/// translation-free view), each scaled to eye depth 1 along `fwd`. None when the matrix does not
/// describe a forward-looking perspective frustum (then the caller culls as before).
pub fn corner_rays(vp: Mat4, fwd: Vec3) -> Option<[Vec3; 4]> {
    let inv = vp.inverse();
    if !inv.is_finite() {
        return None;
    }
    let mut out = [Vec3::ZERO; 4];
    for (k, (x, y)) in [(-1.0, -1.0), (1.0, -1.0), (1.0, 1.0), (-1.0, 1.0)].into_iter().enumerate() {
        let a = inv * Vec4::new(x, y, 0.25, 1.0);
        let b = inv * Vec4::new(x, y, 0.75, 1.0);
        if a.w.abs() < 1e-12 || b.w.abs() < 1e-12 {
            return None;
        }
        // Two points on the ray; their difference is the direction whatever the depth convention.
        let mut d = b.truncate() / b.w - a.truncate() / a.w;
        if d.dot(fwd) < 0.0 {
            d = -d;
        }
        let e = d.dot(fwd);
        if !(e > 1e-4) || !d.is_finite() {
            return None;
        }
        out[k] = d / e;
    }
    Some(out)
}

/// The receiver volume of one frustum tier: eye depth in [near, far] inside the view's side
/// planes. Planes are unpadded, inward (n . p + d >= 0 inside), camera-relative.
pub struct Region {
    pub planes: Vec<[f32; 4]>,
    pub corners: [Vec3; 8],
}

pub fn tier_region(rays: &[Vec3; 4], fwd: Vec3, near: Option<f32>, far: f32) -> Region {
    let centre = (rays[0] + rays[1] + rays[2] + rays[3]) * 0.25;
    let mut planes = Vec::with_capacity(6);
    for k in 0..4 {
        let a = rays[k];
        let b = rays[(k + 1) % 4];
        let mut n = a.cross(b).normalize_or_zero();
        if n.dot(centre) < 0.0 {
            n = -n;
        }
        planes.push([n.x, n.y, n.z, 0.0]); // through the camera
    }
    let e0 = near.unwrap_or(0.0).max(0.0);
    if let Some(e) = near {
        planes.push([fwd.x, fwd.y, fwd.z, -e]);
    }
    planes.push([-fwd.x, -fwd.y, -fwd.z, far]);
    let mut corners = [Vec3::ZERO; 8];
    for k in 0..4 {
        corners[k] = rays[k] * e0;
        corners[4 + k] = rays[k] * far;
    }
    Region { planes, corners }
}

/// The sun-facing planes of `region`, padded by `pad`. `sun_travel` is the direction light
/// travels (the shadow block's sun_dir); a caster lies towards the sun, -sun_travel.
pub fn caster_planes(region: &Region, sun_travel: Vec3, pad: f32) -> Vec<[f32; 4]> {
    let to_sun = -sun_travel.normalize_or_zero();
    region
        .planes
        .iter()
        .filter(|p| Vec3::new(p[0], p[1], p[2]).dot(to_sun) >= 0.0)
        .map(|p| [p[0], p[1], p[2], p[3] + pad])
        .collect()
}

/// True when every corner of this frame's receiver region (camera-relative to `cam`) lies
/// inside `stamp`'s planes by at least the stamp's footprint padding: then the layer drawn with
/// that stamp still holds every caster this frame's slice needs.
pub fn stamp_covers(stamp: &Stamp, corners: &[Vec3; 8], cam: Vec3) -> bool {
    let shift = cam - stamp.cam;
    corners.iter().all(|c| {
        let p = *c + shift;
        stamp.planes.iter().all(|q| Vec3::new(q[0], q[1], q[2]).dot(p) + q[3] >= stamp.footprint)
    })
}

/// Re-express camera-relative planes relative to another origin (the shadow pass camera).
pub fn rebase(planes: &[[f32; 4]], from: Vec3, to: Vec3) -> Vec<[f32; 4]> {
    let delta = to - from;
    planes
        .iter()
        .map(|p| [p[0], p[1], p[2], p[3] + Vec3::new(p[0], p[1], p[2]).dot(delta)])
        .collect()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn view() -> (Mat4, Vec3) {
        let fwd = Vec3::new(0.0, 0.0, -1.0);
        let proj = Mat4::perspective_rh(1.2, 16.0 / 9.0, 0.5, 5000.0);
        (proj, fwd)
    }

    #[test]
    fn corner_rays_lie_on_the_frustum_edges() {
        let (vp, fwd) = view();
        let rays = corner_rays(vp, fwd).expect("rays");
        for r in rays {
            assert!((r.dot(fwd) - 1.0).abs() < 1e-4);
            let clip = vp * Vec4::new(r.x * 100.0, r.y * 100.0, r.z * 100.0, 1.0);
            assert!((clip.x / clip.w).abs() > 0.999 && (clip.y / clip.w).abs() > 0.999);
        }
    }

    // Brute force: every caster point that projects along the sun onto a receiver point in the
    // region must pass the caster planes (padding 0). Sweeps several sun directions.
    #[test]
    fn caster_planes_never_drop_a_caster_of_the_slice() {
        let (vp, fwd) = view();
        let rays = corner_rays(vp, fwd).unwrap();
        let region = tier_region(&rays, fwd, Some(80.0), 300.0);
        let mut seed = 12345u32;
        let mut rnd = || {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            (seed as f32 / u32::MAX as f32) * 2.0 - 1.0
        };
        for sun in [
            Vec3::new(0.3, -0.8, 0.2),
            Vec3::new(-0.1, -0.2, -0.97),
            Vec3::new(0.0, -0.3, 0.95),
            Vec3::new(0.9, -0.1, 0.0),
            Vec3::new(0.0, -1.0, 0.0),
        ] {
            let sun = sun.normalize();
            let planes = caster_planes(&region, sun, 0.0);
            assert!(!planes.is_empty());
            for _ in 0..4000 {
                let e = 80.0 + (rnd() * 0.5 + 0.5) * 220.0;
                let (u, v) = (rnd() * 0.5 + 0.5, rnd() * 0.5 + 0.5);
                let ray = rays[0].lerp(rays[1], u).lerp(rays[3].lerp(rays[2], u), v);
                let receiver = ray * e;
                let t = (rnd() * 0.5 + 0.5) * 2000.0;
                let caster = receiver - sun * t;
                for p in &planes {
                    let d = Vec3::new(p[0], p[1], p[2]).dot(caster) + p[3];
                    assert!(d >= -1e-2, "caster {caster:?} of receiver {receiver:?} dropped (sun {sun:?})");
                }
            }
        }
    }

    #[test]
    fn planes_cut_casters_behind_and_beside_the_slice() {
        let (vp, fwd) = view();
        let rays = corner_rays(vp, fwd).unwrap();
        let region = tier_region(&rays, fwd, Some(80.0), 300.0);
        // Sun high and behind the camera: the far plane faces it, so beyond-far casters go.
        let planes = caster_planes(&region, Vec3::new(0.0, -0.9, -0.4).normalize(), 0.0);
        let behind_far = Vec3::new(0.0, 0.0, -500.0);
        assert!(planes.iter().any(|p| Vec3::new(p[0], p[1], p[2]).dot(behind_far) + p[3] < 0.0));
    }

    #[test]
    fn stamp_covers_tracks_camera_motion() {
        let (vp, fwd) = view();
        let rays = corner_rays(vp, fwd).unwrap();
        let region = tier_region(&rays, fwd, Some(80.0), 300.0);
        let stamp = Stamp { planes: caster_planes(&region, Vec3::new(0.0, -0.9, -0.4).normalize(), 10.0),
                            cam: Vec3::ZERO, footprint: 4.0 };
        assert!(stamp_covers(&stamp, &region.corners, Vec3::ZERO));
        assert!(stamp_covers(&stamp, &region.corners, Vec3::new(0.0, 0.0, -5.0)));
        assert!(!stamp_covers(&stamp, &region.corners, Vec3::new(0.0, 0.0, -50.0)));
    }
}
