//! GROVE-REEDS: common reed (Phragmites australis) clumps for the Grove singles pack, so OFP's reed models
//! (`ker rakosi`, Nogova's `dd_rakosi`, `dd_rakosi02`) are Grove too (docs/handover/GROVE-WIND-BUSHES-GRASS-PLAN.md).
//!
//! Solstice grows trees from a trunk; a reed bed is the opposite shape (hundreds of unbranched culms from a
//! rhizome), so it is not a species of the tree model but its own small generator here, writing the same game
//! export as `poseidon::export_game`: a four-level P3D ladder (near, mid, far, very far) plus a Geometry LOD, one
//! alpha-tested atlas `<name>_twigs_ca.paa` with its `_nohq` (named as Grove's twig atlas on purpose: the renderer
//! then gives the reeds exactly the Grove leaf lighting -- leaf grade WGR_GROVE_LEAF_PALETTE, no leaf glow, no
//! near-field ambient lift, cutout class; as `_reed_ca` they took the generic leaf path and drew neon), BRANCH-WIND data in the second UV set (every culm,
//! blade and plume is a branch of `branch_wind::Table`, so the engine swings each culm on its own phase and
//! the blades and plumes flutter on it), and the stem-to-tip LEAF-FLUTTER weight on blades and plumes.
//!
//! - near: every culm as two crossed ribbons, 4-8 leaf blades (tapered, arching, twisted ribbons, the shape
//!   from the atlas' alpha), a feathery panicle as two crossed bent cards on most culms;
//! - mid: the tallest culms with fewer blades, inside a lattice of reed-bed cards;
//! - far / very far: reed-bed cards only (baked here from a patch of near-level culms, CPU raster, the
//!   card's depth in `_nohq` R as the twig cards carry it);
//! - every face is written twice (front and back, each with its own normal: `facepairs`).
//!
//! All textures are painted procedurally here (no photo source, nothing to license). Deterministic: own
//! integer RNG, transcendentals through `detmath`.
#[allow(unused_imports)]
use crate::detmath::DetMath as _;
use crate::branch_wind::Table;
use crate::gamelod::{linear, raster, srgb_byte};
use crate::mq::{vec2, vec3, Vec2, Vec3};
use crate::poseidon::{paa, paa_with, write_lod_uv1, Surface};
use crate::tree::{Branch, Part, V};
use block_compression::CompressionVariant;
use image::RgbaImage;
use serde_json::{json, Value};
use std::path::Path;

pub const PRESET: &str = "grove-reed";
const EDGE: u32 = 1024;
/// Visual LOD resolutions written (the singles builder re-labels them with the recipe's).
const RESOLUTIONS: [f32; 4] = [0.2, 0.8, 2.0, 6.0];

// ---- atlas layout (pixels of the 1024 atlas) ---------------------------------------------------------------
const BLADE_W: u32 = 32;
const BLADE_H: u32 = 512;
const BLADES: u32 = 12; // x 0..384
const BLADE_HALF_PX: f32 = 13.5; // the widest point of a blade in its column
const STEM_X: u32 = 384;
const STEM_W: u32 = 16;
const STEMS: u32 = 2; // x 384..416
const STEM_HALF_PX: f32 = 5.5;
const PLUME_X: u32 = 512;
const PLUME_W: u32 = 128;
const PLUME_H: u32 = 256;
const PLUMES: u32 = 8; // 4 x 2 cells at x 512..1024, y 0..512
const CARD_Y: u32 = 512;
const CARD_PX: u32 = 512;
const CARDS: u32 = 2;
/// A card cell covers CARD_SPAN x CARD_SPAN metres of a reed patch at REF_HEIGHT (plume tips included).
const CARD_SPAN: f32 = 2.9;
const CARD_PATCH_HALF: f32 = 1.15; // culms stand within +-this of the card centre
const REF_HEIGHT: f32 = 2.6;

fn uv(x: f32, y: f32) -> Vec2 {
    vec2(x / EDGE as f32, y / EDGE as f32)
}

// ---- description ----------------------------------------------------------------------------------------------

/// A reed clump: read from a `.species` file of `key = value` lines (`#` comments), every key optional.
#[derive(Clone, Debug, serde::Serialize)]
pub struct Desc {
    /// x and z extent of the clump (m): the stock model's visual box
    pub footprint: [f32; 2],
    /// the tallest culm with its plume (m)
    pub height: f32,
    /// culms per square metre of the near level, before the budget caps it
    pub density: f32,
    /// tussocks the culms crowd around
    pub clumps: u32,
    /// share of culms with a plume
    pub plumes: f32,
    /// how far the culms lean (share of their height)
    pub lean: f32,
    /// share of yellowed and dry blades
    pub dry: f32,
    /// blades per culm (near level)
    pub blades: [u32; 2],
    /// blade length (m) at REF_HEIGHT
    pub blade_length: [f32; 2],
    /// blade width (m)
    pub blade_width: f32,
}

impl Default for Desc {
    fn default() -> Self {
        Desc {
            footprint: [3.0, 3.0],
            height: 2.6,
            density: 26.,
            clumps: 4,
            plumes: 0.72,
            lean: 0.07,
            dry: 0.22,
            blades: [5, 8],
            blade_length: [0.28, 0.46],
            blade_width: 0.03,
        }
    }
}

impl Desc {
    pub fn parse(text: &str) -> Result<Self, String> {
        let mut d = Desc::default();
        for (n, line) in text.lines().enumerate() {
            let line = line.split('#').next().unwrap_or("").trim();
            if line.is_empty() {
                continue;
            }
            let (key, value) = line.split_once('=').ok_or(format!("line {}: expected key = value", n + 1))?;
            let nums: Vec<f32> = value
                .split_whitespace()
                .map(|v| v.parse::<f32>().map_err(|_| format!("line {}: bad number {v}", n + 1)))
                .collect::<Result<_, _>>()?;
            let need = |k: usize| -> Result<(), String> {
                if nums.len() == k { Ok(()) } else { Err(format!("line {}: {} wants {k} number(s)", n + 1, key.trim())) }
            };
            match key.trim() {
                "footprint" => { need(2)?; d.footprint = [nums[0], nums[1]]; }
                "height" => { need(1)?; d.height = nums[0]; }
                "density" => { need(1)?; d.density = nums[0]; }
                "clumps" => { need(1)?; d.clumps = nums[0].max(1.) as u32; }
                "plumes" => { need(1)?; d.plumes = nums[0]; }
                "lean" => { need(1)?; d.lean = nums[0]; }
                "dry" => { need(1)?; d.dry = nums[0]; }
                "blades" => { need(2)?; d.blades = [nums[0] as u32, nums[1].max(nums[0]) as u32]; }
                "blade_length" => { need(2)?; d.blade_length = [nums[0], nums[1]]; }
                "blade_width" => { need(1)?; d.blade_width = nums[0]; }
                other => return Err(format!("line {}: unknown reed key {other}", n + 1)),
            }
        }
        d.validate()?;
        Ok(d)
    }

    fn validate(&self) -> Result<(), String> {
        let ok = self.footprint.iter().all(|f| (0.3..=30.).contains(f))
            && (0.5..=8.).contains(&self.height)
            && (1. ..=200.).contains(&self.density)
            && (0. ..=1.).contains(&self.plumes)
            && (0. ..=1.).contains(&self.dry)
            && (0. ..=0.5).contains(&self.lean)
            && self.blades[1] <= 16
            && self.blade_length[0] > 0.02
            && self.blade_length[1] < 2.
            && (0.003..=0.1).contains(&self.blade_width);
        if ok { Ok(()) } else { Err("reed description out of range".into()) }
    }
}

// ---- RNG ------------------------------------------------------------------------------------------------------

struct Rng(u64);
impl Rng {
    fn new(seed: u64) -> Self {
        Rng(seed ^ 0x5DEE_CE66_D1CE_4E5B)
    }
    fn next(&mut self) -> u32 {
        // splitmix64
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        (z ^ (z >> 31)) as u32
    }
    fn f(&mut self) -> f32 {
        (self.next() >> 8) as f32 / 16_777_216.
    }
    fn range(&mut self, a: f32, b: f32) -> f32 {
        a + (b - a) * self.f()
    }
    fn below(&mut self, n: u32) -> u32 {
        ((self.f() * n as f32) as u32).min(n.saturating_sub(1))
    }
}

fn hash2(x: i32, y: i32, s: u32) -> f32 {
    let mut h = (x as u32).wrapping_mul(0x8DA6_B343) ^ (y as u32).wrapping_mul(0xD816_3841) ^ s.wrapping_mul(0xCB1A_B31F);
    h ^= h >> 13;
    h = h.wrapping_mul(0x5bd1_e995);
    h ^= h >> 15;
    (h & 0xFFFF) as f32 / 65535.
}

fn smoothstep(a: f32, b: f32, x: f32) -> f32 {
    let t = ((x - a) / (b - a)).clamp(0., 1.);
    t * t * (3. - 2. * t)
}

// ---- the plant ------------------------------------------------------------------------------------------------

#[derive(Clone)]
struct Blade {
    t: f32,
    az: f32,
    elev: f32,
    len: f32,
    width: f32,
    droop: f32,
    twist: f32,
    /// the blade's roll about its own axis at the sheath (0 = face up): reed leaves hang turned every way
    roll: f32,
    col: u32,
}

#[derive(Clone)]
struct Plume {
    len: f32,
    width: f32,
    nod: f32,
    az: f32,
    cell: u32,
}

#[derive(Clone)]
struct Culm {
    base: Vec3,
    height: f32,
    lean: Vec3,
    az: f32,
    col: u32,
    radius: f32,
    blades: Vec<Blade>,
    plume: Option<Plume>,
}

impl Culm {
    fn at(&self, t: f32) -> Vec3 {
        self.base + Vec3::Y * (self.height * t) + self.lean * t.d_powf(1.6)
    }
    fn tangent(&self, t: f32) -> Vec3 {
        (self.at((t + 0.02).min(1.)) - self.at((t - 0.02).max(0.))).normalize_or(Vec3::Y)
    }
}

/// Blade colour columns: 0..7 fresh green, 7..10 yellow-green, 10..12 dry.
fn blade_column(rng: &mut Rng, dry: f32) -> u32 {
    let r = rng.f();
    if r < dry * 0.45 {
        10 + rng.below(2)
    } else if r < dry {
        7 + rng.below(3)
    } else {
        rng.below(7)
    }
}

/// The culms of one clump. `region`: semi-axes of the ellipse the culm bases stand in; `drift`: the
/// horizontal direction the bed leans and the plumes nod to (a prevailing wind).
fn grow(desc: &Desc, rng: &mut Rng, count: usize, region: Vec2, drift: Vec3, height: f32) -> Vec<Culm> {
    let tussocks: Vec<Vec2> = (0..desc.clumps.max(1))
        .map(|_| {
            let a = rng.range(0., std::f32::consts::TAU);
            let r = rng.f().sqrt() * 0.55;
            vec2(a.d_cos() * r * region.x, a.d_sin() * r * region.y)
        })
        .collect();
    let scale = height / REF_HEIGHT;
    let mut culms = Vec::with_capacity(count);
    let mut guard = 0;
    while culms.len() < count && guard < count * 50 {
        guard += 1;
        let c = tussocks[rng.below(tussocks.len() as u32) as usize];
        // a soft clump: the sum of two uniforms is a cheap bell
        let o = vec2(rng.range(-1., 1.) + rng.range(-1., 1.), rng.range(-1., 1.) + rng.range(-1., 1.)) * 0.42;
        let p = c + vec2(o.x * region.x, o.y * region.y);
        let (ex, ez) = (p.x / region.x, p.y / region.y);
        let e = ex * ex + ez * ez;
        if e > 1. {
            continue;
        }
        let rn = e.sqrt();
        // taller in the middle of the bed, a ragged fringe of younger culms at the edge
        let h = height * (1. - 0.26 * rn * rn) * rng.range(0.66, 1.0).d_powf(0.7) * 0.9;
        let outward = vec3(p.x / region.x.max(0.1), 0., p.y / region.y.max(0.1)) * 0.5;
        let jitter = vec3(rng.range(-1., 1.), 0., rng.range(-1., 1.));
        let lean = (drift * 0.55 + outward * rn + jitter * 0.6) * (desc.lean * h);
        let n_blades = desc.blades[0] + rng.below(desc.blades[1] - desc.blades[0] + 1);
        let mut az = rng.range(0., std::f32::consts::TAU);
        let blades = (0..n_blades)
            .map(|k| {
                // distichous: alternate sides up the culm, the upper blades shorter
                az += std::f32::consts::PI + rng.range(-0.5, 0.5);
                let t = 0.14 + 0.66 * (k as f32 + rng.range(0., 0.8)) / n_blades as f32;
                // blades swing to lie downwind (a reed's leaf turns on its sheath)
                let toward = drift.z.d_atan2(drift.x);
                let mut d = az - toward;
                while d > std::f32::consts::PI { d -= std::f32::consts::TAU; }
                while d < -std::f32::consts::PI { d += std::f32::consts::TAU; }
                Blade {
                    t,
                    az: toward + d * 0.72,
                    elev: rng.range(0.45, 1.05),
                    len: rng.range(desc.blade_length[0], desc.blade_length[1]) * scale * (1.1 - 0.35 * t),
                    width: desc.blade_width * rng.range(0.8, 1.15),
                    droop: rng.range(0.25, 0.65),
                    twist: rng.range(-0.9, 0.9),
                    roll: rng.range(-1.2, 1.2),
                    col: blade_column(rng, desc.dry + 0.25 * t * desc.dry),
                }
            })
            .collect();
        let plume = (rng.f() < desc.plumes * (0.55 + 0.6 * (h / height))).then(|| Plume {
            len: rng.range(0.14, 0.24) * scale,
            width: rng.range(0.045, 0.075) * scale,
            nod: rng.range(0.15, 0.55),
            az: rng.range(0., std::f32::consts::TAU),
            cell: rng.below(PLUMES),
        });
        let plume_len = plume.as_ref().map_or(0., |p| p.len * 0.9);
        culms.push(Culm {
            base: vec3(p.x, -0.06, p.y),
            height: (h - plume_len).max(0.4),
            lean,
            az: rng.range(0., std::f32::consts::TAU),
            col: u32::from(rng.f() < 0.3),
            radius: rng.range(0.004, 0.0065) * scale.max(0.6),
            blades,
            plume,
        });
    }
    culms
}

// ---- meshing --------------------------------------------------------------------------------------------------

/// Per vertex, what its BRANCH-WIND code is made of.
#[derive(Clone, Copy)]
struct Wind {
    branch: u32,
    anchor: Vec3,
    tip: Option<f32>,
    key: u32,
}

#[derive(Default)]
struct Mesh {
    part: Part,
    wind: Vec<Wind>,
}

/// Up-weighted normal: a reed bed is lit as a canopy, not as edge-on cards.
fn lit(n: Vec3, up: f32) -> Vec3 {
    (n + Vec3::Y * up).normalize_or(Vec3::Y)
}

impl Mesh {
    fn vertex(&mut self, p: Vec3, n: Vec3, uv: Vec2, w: Wind) -> u32 {
        self.part.v.push(V { p, n, c: [1.; 4], uv, branch: w.branch });
        self.wind.push(w);
        self.part.v.len() as u32 - 1
    }

    /// A strip: rows of (centre, half-width vector, u-centre offset .. , v) written on both sides, each side
    /// counter-clockwise from its own normal (`facepairs`). `face`: the strip's own normal per row; `up`: how
    /// far the written normals lean to +y.
    #[allow(clippy::too_many_arguments)]
    fn strip(&mut self, rows: &[(Vec3, Vec3, f32, f32, f32)], face: &[Vec3], up: f32, branch: u32,
             tips: Option<&[f32]>, key: u32, anchor_rows: Option<&[Vec3]>) {
        for side in [1f32, -1.] {
            let first = self.part.v.len() as u32;
            for (k, &(c, hw, u0, u1, v)) in rows.iter().enumerate() {
                let n = lit(face[k] * side, up);
                let w = |p: Vec3| Wind {
                    branch,
                    anchor: anchor_rows.map_or(p, |a| a[k]),
                    tip: tips.map(|t| t[k]),
                    key,
                };
                self.vertex(c - hw, n, vec2(u0, v), w(c - hw));
                self.vertex(c + hw, n, vec2(u1, v), w(c + hw));
            }
            for k in 0..rows.len() as u32 - 1 {
                let (a, b, c, d) = (first + 2 * k, first + 2 * k + 1, first + 2 * k + 3, first + 2 * k + 2);
                for tri in [[a, b, c], [a, c, d]] {
                    let [pa, pb, pc] = tri.map(|i| self.part.v[i as usize].p);
                    let nn = (face[k as usize] + face[k as usize + 1]) * side;
                    let f = (pb - pa).cross(pc - pa);
                    self.part.i.extend(if f.dot(nn) >= 0. { tri } else { [tri[0], tri[2], tri[1]] });
                }
            }
        }
    }

    fn triangles(&self) -> usize {
        self.part.i.len() / 3
    }
}

/// Branch ids of a set of culms: 0 = the clump root, then per culm its culm, its blades, its plume.
struct Ids {
    culm: Vec<u32>,
    blade: Vec<Vec<u32>>,
    plume: Vec<u32>,
}

fn blade_points(c: &Culm, b: &Blade, segs: usize) -> Vec<Vec3> {
    let start = c.at(b.t);
    let dir = vec3(b.elev.d_cos() * b.az.d_cos(), b.elev.d_sin(), b.elev.d_cos() * b.az.d_sin());
    (0..=segs)
        .map(|k| {
            let s = k as f32 / segs as f32;
            start + (dir * s + Vec3::Y * (-b.droop * s * s)) * b.len
        })
        .collect()
}

fn plume_points(c: &Culm, p: &Plume, segs: usize) -> Vec<Vec3> {
    let t = c.tangent(1.);
    let side = vec3(c.lean.x, 0., c.lean.z).normalize_or(vec3(p.az.d_cos(), 0., p.az.d_sin()));
    let tip = c.at(1.) - t * (0.06 * p.len);
    (0..=segs)
        .map(|k| {
            let s = k as f32 / segs as f32;
            tip + (t * (s - 0.45 * p.nod * s * s) + side * (p.nod * s * s)) * p.len
        })
        .collect()
}

fn culm_points(c: &Culm, segs: usize) -> Vec<Vec3> {
    (0..=segs).map(|k| c.at(k as f32 / segs as f32)).collect()
}

fn branches(culms: &[Culm], cards: &[(Vec3, Vec3)]) -> (Vec<Branch>, Ids, Vec<u32>) {
    let mut out = vec![Branch { parent: None, points: vec![[0., -0.1, 0.], [0., 0.05, 0.]], radii: vec![0.3, 0.3] }];
    let mut ids = Ids { culm: vec![], blade: vec![], plume: vec![] };
    let arr = |p: &[Vec3]| p.iter().map(|q| q.to_array()).collect::<Vec<_>>();
    for c in culms {
        let ci = out.len();
        out.push(Branch { parent: Some(0), points: arr(&culm_points(c, 8)), radii: vec![c.radius, c.radius * 0.6] });
        ids.culm.push(ci as u32);
        let mut bl = vec![];
        for b in &c.blades {
            bl.push(out.len() as u32);
            out.push(Branch { parent: Some(ci), points: arr(&blade_points(c, b, 6)), radii: vec![0.002, 0.001] });
        }
        ids.blade.push(bl);
        ids.plume.push(match &c.plume {
            Some(p) => {
                out.push(Branch { parent: Some(ci), points: arr(&plume_points(c, p, 4)), radii: vec![0.002, 0.001] });
                out.len() as u32 - 1
            }
            None => ci as u32,
        });
    }
    // a reed-bed card swings as one culm about its foot
    let card_ids = cards
        .iter()
        .map(|&(foot, top)| {
            out.push(Branch { parent: Some(0), points: vec![foot.to_array(), top.to_array()], radii: vec![0.006, 0.003] });
            out.len() as u32 - 1
        })
        .collect();
    (out, ids, card_ids)
}

/// Detail of one level's culms.
#[derive(Clone, Copy)]
struct Detail {
    culm_segs: usize,
    blade_segs: usize,
    max_blades: usize,
    plume_segs: usize,
    /// the plume as two crossed cards (else one)
    plume_cross: bool,
}

const NEAR: Detail = Detail { culm_segs: 3, blade_segs: 3, max_blades: 16, plume_segs: 2, plume_cross: true };
const MID: Detail = Detail { culm_segs: 2, blade_segs: 2, max_blades: 3, plume_segs: 1, plume_cross: true };

fn tris_per_culm(c: &Culm, d: Detail) -> usize {
    let blades = c.blades.len().min(d.max_blades);
    2 * (2 * 2 * d.culm_segs + blades * 2 * d.blade_segs + c.plume.as_ref().map_or(0, |_| {
        (if d.plume_cross { 2 } else { 1 }) * 2 * d.plume_segs
    }))
}

fn mesh_culm(m: &mut Mesh, c: &Culm, ci: usize, ids: &Ids, d: Detail, key: u32) {
    // the culm: two crossed ribbons
    let pts = culm_points(c, d.culm_segs);
    let cu = (STEM_X + STEM_W * c.col) as f32 + STEM_W as f32 * 0.5;
    let half_u = STEM_W as f32 * 0.5;
    for k in 0..2 {
        let a = c.az + k as f32 * std::f32::consts::FRAC_PI_2;
        let across = vec3(a.d_cos(), 0., a.d_sin());
        let mut rows = vec![];
        let mut face = vec![];
        for (j, &p) in pts.iter().enumerate() {
            let t = j as f32 / d.culm_segs as f32;
            let tan = c.tangent(t);
            let w = (across - tan * across.dot(tan)).normalize_or(Vec3::X);
            // the column's full width over the painted culm's: the geometry covers the column
            let r = c.radius * (1. - 0.45 * t) * (half_u / STEM_HALF_PX);
            let v = uv(0., BLADE_H as f32 * (1. - t)).y;
            rows.push((p, w * r, uv(cu - half_u, 0.).x, uv(cu + half_u, 0.).x, v));
            face.push(w.cross(tan).normalize_or(Vec3::Z));
        }
        m.strip(&rows, &face, 0.2, ids.culm[ci], None, key, None);
    }
    // the blades: tapered by geometry as well as by the atlas' alpha (less overdraw)
    for (bi, b) in c.blades.iter().enumerate().take(d.max_blades) {
        let pts = blade_points(c, b, d.blade_segs);
        let cu = (BLADE_W * b.col) as f32 + BLADE_W as f32 * 0.5;
        let px_per_m = BLADE_HALF_PX / (b.width * 0.5);
        let mut rows = vec![];
        let mut face = vec![];
        let mut tips = vec![];
        for (j, &p) in pts.iter().enumerate() {
            let s = j as f32 / d.blade_segs as f32;
            let tan = if j + 1 < pts.len() { pts[j + 1] - p } else { p - pts[j - 1] }.normalize_or(Vec3::Y);
            let flat = Vec3::Y.cross(tan).normalize_or(Vec3::X);
            // twist about the blade's own axis
            let (sn, cs) = (b.roll + b.twist * s).d_sin_cos();
            let n0 = tan.cross(flat).normalize_or(Vec3::Y);
            let w = (flat * cs + n0 * sn).normalize_or(flat);
            let mut n = w.cross(tan).normalize_or(Vec3::Y);
            if n.y < 0. {
                n = -n;
            }
            // conservative over the neighbouring rows: the profile is concave, its chord would cut the tip
            let ds = 1. / d.blade_segs as f32;
            let prof = [s - ds, s, s + ds].iter().map(|&x| blade_profile(x.clamp(0., 1.))).fold(0., f32::max);
            let half_px = (prof * BLADE_HALF_PX + 1.5).min(BLADE_W as f32 * 0.5);
            let hw = half_px / px_per_m;
            let v = uv(0., BLADE_H as f32 * (1. - s)).y;
            rows.push((p, w * hw, uv(cu - half_px, 0.).x, uv(cu + half_px, 0.).x, v));
            face.push(n);
            tips.push(s);
        }
        m.strip(&rows, &face, 0.25, ids.blade[ci][bi], Some(&tips), key.wrapping_add(bi as u32 * 3 + 1), None);
    }
    // the panicle
    if let Some(pl) = &c.plume {
        let pts = plume_points(c, pl, d.plume_segs);
        let col = pl.cell % 4;
        let row = pl.cell / 4;
        let (x0, x1) = ((PLUME_X + PLUME_W * col) as f32, (PLUME_X + PLUME_W * (col + 1)) as f32);
        let (y0, y1) = ((PLUME_H * row) as f32, (PLUME_H * (row + 1)) as f32);
        for k in 0..if d.plume_cross { 2 } else { 1 } {
            let a = pl.az + k as f32 * std::f32::consts::FRAC_PI_2;
            let across = vec3(a.d_cos(), 0., a.d_sin());
            let mut rows = vec![];
            let mut face = vec![];
            let mut tips = vec![];
            for (j, &p) in pts.iter().enumerate() {
                let s = j as f32 / d.plume_segs as f32;
                let tan = if j + 1 < pts.len() { pts[j + 1] - p } else { p - pts[j - 1] }.normalize_or(Vec3::Y);
                let w = (across - tan * across.dot(tan)).normalize_or(Vec3::X);
                rows.push((p, w * (pl.width * 0.5), uv(x0 + 1., 0.).x, uv(x1 - 1., 0.).x, uv(0., y1 - (y1 - y0) * s).y));
                face.push(w.cross(tan).normalize_or(Vec3::Z));
                tips.push(s);
            }
            m.strip(&rows, &face, 0.3, ids.plume[ci], Some(&tips), key.wrapping_add(97 + k), None);
        }
    }
}

/// A row of reed-bed cards along `dir` through `centre`, `len` long, each card `scale` x the baked patch.
fn card_line(centre: Vec3, dir: Vec3, len: f32, scale: f32) -> Vec<(Vec3, Vec3)> {
    let step = 2. * CARD_PATCH_HALF * scale * 0.92;
    let n = ((len / step).round() as i32).max(1);
    let first = -(n - 1) as f32 * 0.5 * step;
    (0..n).map(|k| (centre + dir * (first + k as f32 * step), dir)).collect()
}

fn mesh_cards(m: &mut Mesh, cards: &[(Vec3, Vec3)], ids: &[u32], scale: f32, seed: u32) {
    let half = CARD_SPAN * 0.5 * scale;
    let height = CARD_SPAN * scale;
    for (k, &(foot, dir)) in cards.iter().enumerate() {
        let cell = (seed.wrapping_add(k as u32 * 7) >> 1) % CARDS;
        let x0 = (CARD_PX * cell) as f32;
        let face = vec3(-dir.z, 0., dir.x);
        let rows = [
            (foot + Vec3::Y * -0.04, dir * half, uv(x0 + 1., 0.).x, uv(x0 + CARD_PX as f32 - 1., 0.).x, uv(0., (CARD_Y + CARD_PX) as f32 - 1.).y),
            (foot + Vec3::Y * (height * 0.5), dir * half, uv(x0 + 1., 0.).x, uv(x0 + CARD_PX as f32 - 1., 0.).x,
             uv(0., CARD_Y as f32 + CARD_PX as f32 * 0.5).y),
            (foot + Vec3::Y * height, dir * half, uv(x0 + 1., 0.).x, uv(x0 + CARD_PX as f32 - 1., 0.).x, uv(0., CARD_Y as f32 + 1.).y),
        ];
        let foot_anchor = [foot, foot + Vec3::Y * (height * 0.5), foot + Vec3::Y * height];
        m.strip(&rows, &[face; 3], 0.5, ids[k], None, k as u32, Some(&foot_anchor));
    }
}

// ---- textures -------------------------------------------------------------------------------------------------

/// Blade half-width (0..1 of the widest) at `t` from the base (0) to the tip (1): a clasping base, broadest low
/// down, a long fine point.
fn blade_profile(t: f32) -> f32 {
    (1. - t).max(0.).d_powf(0.6) * (0.78 + 0.22 * smoothstep(0., 0.12, t))
}

const BLADE_COLOURS: [[f32; 3]; BLADES as usize] = [
    [92., 106., 50.],
    [100., 112., 56.],
    [86., 100., 46.],
    [106., 114., 60.],
    [82., 96., 48.],
    [98., 108., 58.],
    [110., 116., 62.],
    [118., 116., 66.],
    [112., 110., 64.],
    [128., 116., 74.],
    [140., 124., 86.],
    [126., 110., 76.],
];
const STEM_COLOURS: [[f32; 3]; STEMS as usize] = [[100., 104., 62.], [134., 120., 82.]];
/// (core, highlight) per plume cell: purple-brown, rust-brown, tawny, tan; no silver (owner 2026-11-17: no white).
const PLUME_COLOURS: [([f32; 3], [f32; 3]); PLUMES as usize] = [
    ([82., 62., 58.], [112., 90., 80.]),
    ([92., 70., 62.], [124., 100., 86.]),
    ([104., 82., 66.], [136., 112., 90.]),
    ([116., 96., 74.], [148., 126., 100.]),
    ([126., 106., 80.], [156., 136., 106.]),
    ([98., 76., 66.], [130., 106., 92.]),
    ([120., 100., 78.], [152., 130., 104.]),
    ([110., 88., 72.], [142., 118., 96.]),
];

struct Atlas {
    color: RgbaImage,
    normal: RgbaImage,
}

fn nohq(inner: f32, n: Vec3) -> [u8; 4] {
    let n = vec3(n.x, n.y, n.z.max(0.05)).normalize();
    let b = |c: f32| ((c * 0.5 + 0.5) * 255.).round().clamp(0., 255.) as u8;
    [(inner * 255.).round().clamp(0., 255.) as u8, b(n.y), b(n.z), b(n.x)]
}

fn rgb(c: [f32; 3], k: f32) -> [u8; 3] {
    c.map(|x| (x * k).round().clamp(0., 255.) as u8)
}

fn paint_blades(a: &mut Atlas) {
    for i in 0..BLADES {
        let base = BLADE_COLOURS[i as usize];
        let sheath = [124., 118., 72.];
        let dry_tip = [138., 122., 84.];
        let tip_amount = [0.15, 0.3, 0.1, 0.45, 0.2, 0.25, 0.5, 0.6, 0.4, 0.7, 0.2, 0.2][i as usize];
        for y in 0..BLADE_H {
            let t = 1. - (y as f32 + 0.5) / BLADE_H as f32;
            let half = blade_profile(t) * BLADE_HALF_PX;
            let mut c = base;
            let ks = 1. - smoothstep(0., 0.1, t);
            let kt = smoothstep(0.7, 1.0, t) * tip_amount;
            for ch in 0..3 {
                c[ch] = c[ch] * (1. - ks * 0.6) + sheath[ch] * ks * 0.6;
                c[ch] = c[ch] * (1. - kt) + dry_tip[ch] * kt;
            }
            for x in 0..BLADE_W {
                let d = (x as f32 + 0.5 - BLADE_W as f32 * 0.5).abs();
                let cover = (half - d + 0.5).clamp(0., 1.);
                let rel = if half > 0.3 { (d / half).min(1.) } else { 1. };
                // midrib, parallel veins, a darker margin, a little mottling
                let rib = if d < 1.0 { 1.12 } else { 1. };
                let vein = 1. + 0.045 * (d * 2.3 + i as f32).d_sin();
                let margin = 0.9 + 0.1 * (1. - rel * rel);
                let speck = 0.96 + 0.08 * hash2(x as i32, (y / 3) as i32, i);
                let k = rib * vein * margin * speck;
                let px = rgb(c, k);
                let (gx, gy) = (BLADE_W * i + x, y);
                a.color.put_pixel(gx, gy, image::Rgba([px[0], px[1], px[2], (cover * 255.).round() as u8]));
                // folded along the midrib (a shallow V)
                let side = if x as f32 + 0.5 < BLADE_W as f32 * 0.5 { -1. } else { 1. };
                a.normal.put_pixel(gx, gy, image::Rgba(nohq(0., vec3(side * 0.35 * rel.sqrt(), 0., 1.))));
            }
        }
    }
}

fn paint_stems(a: &mut Atlas) {
    for i in 0..STEMS {
        let base = STEM_COLOURS[i as usize];
        for y in 0..BLADE_H {
            let t = 1. - (y as f32 + 0.5) / BLADE_H as f32;
            // nodes: a darker ring every ~1/7 of the culm, the internodes longer up the culm
            let node_t = (t * 7.).fract();
            let node = if node_t < 0.04 || node_t > 0.985 { 0.72 } else { 1. };
            let up = 1. + 0.12 * t;
            for x in 0..STEM_W {
                let d = (x as f32 + 0.5 - STEM_W as f32 * 0.5).abs();
                let cover = (STEM_HALF_PX - d + 0.5).clamp(0., 1.);
                let rel = (d / STEM_HALF_PX).min(1.);
                let k = node * up * (0.86 + 0.14 * (1. - rel * rel)) * (0.97 + 0.06 * hash2(x as i32, y as i32, 77 + i));
                let px = rgb(base, k);
                let gx = STEM_X + STEM_W * i + x;
                a.color.put_pixel(gx, y, image::Rgba([px[0], px[1], px[2], (cover * 255.).round() as u8]));
                let side = if x as f32 + 0.5 < STEM_W as f32 * 0.5 { -1. } else { 1. };
                a.normal.put_pixel(gx, y, image::Rgba(nohq(0., vec3(side * 0.8 * rel, 0., 1.))));
            }
        }
    }
}

/// A feathery panicle: a nodding rachis, a few hundred fine branchlets with spikelets, silky hairs at their ends.
fn paint_plumes(a: &mut Atlas) {
    for cell in 0..PLUMES {
        let (core, light) = PLUME_COLOURS[cell as usize];
        let (w, h) = (PLUME_W as usize, PLUME_H as usize);
        let mut acc = vec![[0f32; 4]; w * h]; // rgb (linear) premultiplied, coverage
        let mut rng = Rng::new(0x9A1C + cell as u64 * 131);
        let nod = rng.range(-14., 14.);
        let axis = |t: f32| vec2(w as f32 * 0.5 + nod * t * t, h as f32 - 3. - t * (h as f32 - 10.));
        let profile = |t: f32| (std::f32::consts::PI * t.d_powf(0.7)).d_sin().max(0.).d_powf(0.8) * (w as f32 * 0.43);
        let mut dot = |p: Vec2, r: f32, c: [f32; 3], alpha: f32| {
            let (x0, x1) = ((p.x - r - 1.).floor() as i32, (p.x + r + 1.).ceil() as i32);
            let (y0, y1) = ((p.y - r - 1.).floor() as i32, (p.y + r + 1.).ceil() as i32);
            for y in y0.max(0)..=y1.min(h as i32 - 1) {
                for x in x0.max(0)..=x1.min(w as i32 - 1) {
                    let d = vec2(x as f32 + 0.5, y as f32 + 0.5).distance(p);
                    let cov = (r - d + 0.5).clamp(0., 1.) * alpha;
                    if cov <= 0. { continue; }
                    let o = &mut acc[y as usize * w + x as usize];
                    let keep = 1. - cov;
                    for ch in 0..3 { o[ch] = o[ch] * keep + linear(c[ch] as u8) * cov; }
                    o[3] = o[3] * keep + cov;
                }
            }
        };
        let mix = |a: [f32; 3], b: [f32; 3], t: f32| [0, 1, 2].map(|i| a[i] * (1. - t) + b[i] * t);
        // branchlets
        for _ in 0..260 {
            let t0 = rng.range(0.02, 0.96);
            let side = if rng.f() < 0.5 { -1. } else { 1. };
            let len = profile(t0) * rng.range(0.55, 1.08) + 3.;
            let mut p = axis(t0);
            let mut d = vec2(side * rng.range(0.55, 0.95), -rng.range(0.45, 0.95)).normalize();
            let steps = (len / 1.2) as usize;
            let tint = rng.range(0., 1.);
            for s in 0..steps {
                let f = s as f32 / steps.max(1) as f32;
                p += d * 1.2;
                // branchlets curve up toward the plume's tip and droop at the end
                d = (d + vec2(nod * 0.0015 + rng.range(-0.08, 0.08), -0.02 + 0.05 * f)).normalize();
                let c = mix(core, light, (f * 0.8 + tint * 0.4).min(1.));
                dot(p, 0.55, c, 1.0);
                // spikelets
                if s % 3 == 2 {
                    dot(p + vec2(rng.range(-1.2, 1.2), rng.range(-1.2, 1.2)), 0.9, mix(core, light, tint * 0.5), 1.0);
                }
                // silky hairs toward the ends (the plume's sheen)
                if f > 0.55 && rng.f() < 0.6 {
                    let hair = p + vec2(rng.range(-2.5, 2.5), rng.range(-2.5, 1.0));
                    dot(hair, 0.5, light, 0.75);
                }
            }
        }
        // the rachis
        for s in 0..400 {
            let t = s as f32 / 400.;
            dot(axis(t), 1.1 * (1. - 0.6 * t), core, 1.0);
        }
        let (cx, cy) = ((PLUME_X + PLUME_W * (cell % 4)) as usize, (PLUME_H * (cell / 4)) as usize);
        let fill = linear(core[0] as u8);
        for y in 0..h {
            for x in 0..w {
                let o = acc[y * w + x];
                let c = if o[3] > 1e-3 { [o[0] / o[3], o[1] / o[3], o[2] / o[3]] } else { [fill, linear(core[1] as u8), linear(core[2] as u8)] };
                let alpha = (o[3] * 1.15).min(1.);
                a.color.put_pixel((cx + x) as u32, (cy + y) as u32,
                    image::Rgba([srgb_byte(c[0]), srgb_byte(c[1]), srgb_byte(c[2]), (alpha * 255.).round() as u8]));
                let n = vec3(hash2(x as i32, y as i32, 5) - 0.5, hash2(x as i32, y as i32, 9) - 0.5, 1.4);
                a.normal.put_pixel((cx + x) as u32, (cy + y) as u32, image::Rgba(nohq(0., n)));
            }
        }
    }
}

/// Reed-bed cards: a patch of near-level culms (fixed seeds, REF_HEIGHT) seen from the side, rasterised into
/// the card cells: clean albedo, coverage in alpha, normal and the patch depth (+ low in the bed) in `_nohq`.
fn bake_cards(a: &mut Atlas, desc: &Desc) {
    const SS: usize = 2;
    let n = CARD_PX as usize * SS;
    for cell in 0..CARDS {
        let mut rng = Rng::new(0xCA4D_0000 + cell as u64 * 7919);
        let drift = vec3(0.6, 0., 0.25).normalize();
        let mut d = desc.clone();
        d.clumps = 3;
        let region = vec2(CARD_PATCH_HALF - 0.12, 0.42);
        // a card stands for several rows of the bed: twice the bed's density in its 0.84 m depth
        let count = (2. * CARD_PATCH_HALF * 0.84 * desc.density * if cell == 0 { 2.4 } else { 1.9 }) as usize;
        let culms = grow(&d, &mut rng, count, region, drift, REF_HEIGHT * 1.06);
        let (_, ids, _) = branches(&culms, &[]);
        let mut m = Mesh::default();
        for (ci, c) in culms.iter().enumerate() {
            mesh_culm(&mut m, c, ci, &ids, NEAR, 0);
        }
        let mut depth = vec![f32::MIN; n * n];
        let mut col = vec![[0f32; 3]; n * n];
        let mut nrm = vec![Vec3::Z; n * n];
        let mut inner = vec![0f32; n * n];
        let zr = (-0.6f32, 0.6f32);
        let project = |p: Vec3| {
            (vec2((p.x + CARD_SPAN * 0.5) / CARD_SPAN * n as f32, (CARD_SPAN - p.y) / CARD_SPAN * n as f32), p.z)
        };
        let src = a.color.clone();
        for tri in m.part.i.chunks_exact(3) {
            let vs = [0, 1, 2].map(|k| m.part.v[tri[k] as usize]);
            let [pa, pb, pc] = vs.map(|v| project(v.p));
            raster(pa, pb, pc, |x, y, l0, l1, l2| {
                if x >= n || y >= n { return; }
                let i = y * n + x;
                let z = pa.1 * l0 + pb.1 * l1 + pc.1 * l2;
                if z <= depth[i] { return; }
                let t = vs[0].uv * l0 + vs[1].uv * l1 + vs[2].uv * l2;
                let sx = ((t.x * EDGE as f32) as u32).min(EDGE - 1);
                let sy = ((t.y * EDGE as f32) as u32).min(EDGE - 1);
                let s = src.get_pixel(sx, sy);
                if s[3] < 128 { return; }
                depth[i] = z;
                col[i] = [linear(s[0]), linear(s[1]), linear(s[2])];
                let mut nn = (vs[0].n * l0 + vs[1].n * l1 + vs[2].n * l2).normalize_or(Vec3::Z);
                if nn.z < 0. { nn.z = -nn.z; }
                nrm[i] = nn;
                let height = (CARD_SPAN - (y as f32 + 0.5) / n as f32 * CARD_SPAN) / REF_HEIGHT;
                let back = 1. - ((z - zr.0) / (zr.1 - zr.0)).clamp(0., 1.);
                inner[i] = (back * 0.75 + (1. - height).clamp(0., 1.).d_powf(2.) * 0.45).min(1.);
            });
        }
        let (cx, cy) = (CARD_PX * cell, CARD_Y);
        let fallback = [linear(110), linear(124), linear(60)];
        for ty in 0..CARD_PX as usize {
            for tx in 0..CARD_PX as usize {
                let (mut c, mut nn, mut dd, mut k) = ([0f32; 3], Vec3::ZERO, 0f32, 0);
                for sy in 0..SS {
                    for sx in 0..SS {
                        let i = (ty * SS + sy) * n + tx * SS + sx;
                        if depth[i] > f32::MIN {
                            k += 1;
                            for ch in 0..3 { c[ch] += col[i][ch]; }
                            nn += nrm[i];
                            dd += inner[i];
                        }
                    }
                }
                let (c, nn, dd) = if k > 0 {
                    (c.map(|x| x / k as f32), nn.normalize_or(Vec3::Z), dd / k as f32)
                } else {
                    (fallback, Vec3::Z, 0.)
                };
                let alpha = (k as f32 / (SS * SS) as f32 * 255.).round() as u8;
                a.color.put_pixel(cx + tx as u32, cy + ty as u32, image::Rgba([srgb_byte(c[0]), srgb_byte(c[1]), srgb_byte(c[2]), alpha]));
                a.normal.put_pixel(cx + tx as u32, cy + ty as u32, image::Rgba(nohq(dd, nn)));
            }
        }
    }
}

fn atlas(desc: &Desc) -> Atlas {
    let mut a = Atlas {
        // transparent texels carry a reed green, so mips and BC blocks never pull in black
        color: RgbaImage::from_pixel(EDGE, EDGE, image::Rgba([104, 124, 52, 0])),
        normal: RgbaImage::from_pixel(EDGE, EDGE, image::Rgba(nohq(0., Vec3::Z))),
    };
    paint_blades(&mut a);
    paint_stems(&mut a);
    paint_plumes(&mut a);
    bake_cards(&mut a, desc);
    a
}

// ---- the export -----------------------------------------------------------------------------------------------

pub struct Levels {
    meshes: Vec<Mesh>,
    branches: Vec<Branch>,
}

fn build(desc: &Desc, seed: u32, budgets: &[usize]) -> Levels {
    let mut rng = Rng::new(seed as u64 * 2_654_435_761 + 17);
    let (ax, az) = (desc.footprint[0] * 0.5, desc.footprint[1] * 0.5);
    let overhang = (desc.blade_length[1] * desc.height / REF_HEIGHT * 0.55).min(0.45);
    let region = vec2((ax - overhang).max(0.25), (az - overhang).max(0.25));
    let area = std::f32::consts::PI * region.x * region.y;
    let da = rng.range(0., std::f32::consts::TAU);
    let drift = vec3(da.d_cos(), 0., da.d_sin());
    let budget = |k: usize, d: usize| budgets.get(k).copied().unwrap_or(d);
    let mut culms = grow(desc, &mut rng, ((desc.density * area) as usize).max(6), region, drift, desc.height);
    // the near level: as many culms as the budget allows (every culm is a near culm; the rest are not grown)
    let mut near_n = 0;
    let mut tris = 0;
    for c in &culms {
        let t = tris_per_culm(c, NEAR);
        if tris + t > budget(0, 16_000) && near_n > 0 {
            break;
        }
        tris += t;
        near_n += 1;
    }
    culms.truncate(near_n);
    let scale = desc.height / (REF_HEIGHT * 1.06 + 0.25);
    let lines = |frac: f32, cross: bool| {
        let mut out = vec![];
        let (lx, lz) = (2. * ax * 0.86, 2. * az * 0.86);
        if cross {
            out.extend(card_line(Vec3::ZERO, Vec3::X, lx, scale));
            out.extend(card_line(Vec3::ZERO, Vec3::Z, lz, scale));
        } else {
            for s in [-1., 1.] {
                out.extend(card_line(vec3(0., 0., s * az * frac), Vec3::X, lx * 0.95, scale));
                out.extend(card_line(vec3(s * ax * frac, 0., 0.), Vec3::Z, lz * 0.95, scale));
            }
        }
        out
    };
    let mid_cards = [lines(0.38, false), lines(0., true)].concat();
    let far_cards = [lines(0.3, false), lines(0., true)].concat();
    let vfar_cards = lines(0., true);
    let all_cards: Vec<(Vec3, Vec3)> = [&mid_cards[..], &far_cards[..], &vfar_cards[..]].concat();
    let card_feet: Vec<(Vec3, Vec3)> =
        all_cards.iter().map(|&(f, _)| (f, f + Vec3::Y * (CARD_SPAN * scale))).collect();
    let (branches, ids, card_ids) = branches(&culms, &card_feet);
    let key = seed.wrapping_mul(2_246_822_519);

    let mut near = Mesh::default();
    for (ci, c) in culms.iter().enumerate() {
        mesh_culm(&mut near, c, ci, &ids, NEAR, key.wrapping_add(ci as u32 * 13));
    }
    // mid: the tallest culms (the plumes and the silhouette) inside the card lattice
    let mut order: Vec<usize> = (0..culms.len()).collect();
    order.sort_by(|&a, &b| (culms[b].height + culms[b].plume.as_ref().map_or(0., |p| p.len)).total_cmp(
        &(culms[a].height + culms[a].plume.as_ref().map_or(0., |p| p.len))).then(a.cmp(&b)));
    let mut mid = Mesh::default();
    let (c0, c1) = (0, mid_cards.len());
    mesh_cards(&mut mid, &mid_cards, &card_ids[c0..c1], scale, seed);
    for &ci in &order {
        if mid.triangles() + tris_per_culm(&culms[ci], MID) > budget(1, 1_600) {
            break;
        }
        mesh_culm(&mut mid, &culms[ci], ci, &ids, MID, key.wrapping_add(ci as u32 * 13));
    }
    let mut far = Mesh::default();
    mesh_cards(&mut far, &far_cards, &card_ids[c1..c1 + far_cards.len()], scale, seed);
    let mut vfar = Mesh::default();
    mesh_cards(&mut vfar, &vfar_cards, &card_ids[c1 + far_cards.len()..], scale, seed.wrapping_add(1));
    // the near level's core: the very far level's crossed reed-bed cards stand among the culms, so a bed reads as
    // dense as its mid level (a few dozen culms cannot); same ids, so they sway as the very far cards do
    mesh_cards(&mut near, &vfar_cards, &card_ids[c1 + far_cards.len()..], scale, seed.wrapping_add(2));
    Levels { meshes: vec![near, mid, far, vfar], branches }
}

fn uv1_of(table: &Table, m: &Mesh) -> Vec<[f32; 2]> {
    m.wind.iter().map(|w| table.encode(w.branch as usize, w.anchor, w.tip, w.key)).collect()
}

fn collision(desc: &Desc) -> Part {
    let mut part = Part::default();
    let (x, z) = (desc.footprint[0] * 0.3, desc.footprint[1] * 0.3);
    for (k, &(px, py, pz)) in [(-x, 0., -z), (x, 0., -z), (x, 0., z), (-x, 0., z), (-x, 1., -z), (x, 1., -z), (x, 1., z), (-x, 1., z)]
        .iter()
        .enumerate()
    {
        part.v.push(V { p: vec3(px, py * desc.height * 0.6, pz), n: Vec3::Y, c: [1.; 4], uv: Vec2::ZERO, branch: k as u32 });
    }
    part.i.extend([0, 2, 1, 0, 3, 2, 4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7]);
    part
}

pub fn export(desc: &Desc, seed: u32, budgets: &[usize], prefix: &str, path: &Path) -> Result<Value, String> {
    let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("").to_ascii_lowercase();
    if stem.is_empty() || !stem.bytes().all(|b| b.is_ascii_alphanumeric() || b"_-".contains(&b)) {
        return Err("Poseidon filenames must contain only letters, digits, underscores or hyphens.".into());
    }
    if prefix.is_empty() || prefix.contains('/') {
        return Err("The prefix must be a PBO prefix such as op_grove_singles".into());
    }
    let dir = path.parent().unwrap_or(Path::new("."));
    let tex = dir.join(format!("{stem}_twigs_ca.paa"));
    let tex_n = dir.join(format!("{stem}_twigs_ca_nohq.paa"));
    let surface = Surface { texture: format!("{prefix}\\{stem}_twigs_ca.paa"), material: String::new() };
    let empty = Surface { texture: String::new(), material: String::new() };
    let levels = build(desc, seed, budgets);
    let table = Table::new(&levels.branches);
    let mut model = b"MLOD\x01\x01\x00\x00".to_vec();
    model.extend((levels.meshes.len() as u32 + 2).to_le_bytes());
    let none = Part::default();
    let mut counts = vec![];
    for (k, m) in levels.meshes.iter().enumerate() {
        // GROVE-REEDS: the near level's blades and plumes are pieces; facepairs since both sides are written
        let props = vec![("facepairs", "1".to_string())];
        write_lod_uv1(&mut model, &m.part, &none, &surface, &empty, RESOLUTIONS[k], true, &props, true, &uv1_of(&table, m), &[]);
        let level = ["near", "mid", "far", "very far"][k];
        counts.push(json!({"level": level, "resolution": RESOLUTIONS[k],
            "triangles": m.triangles(), "vertices": m.part.v.len()}));
    }
    // the ShadowBuffer sentinel level: the mid level (the singles builder keeps the stock model's own instead)
    let m = &levels.meshes[1];
    write_lod_uv1(&mut model, &m.part, &none, &surface, &empty, 11000.0, true, &[], true, &uv1_of(&table, m), &[]);
    write_lod_uv1(&mut model, &collision(desc), &none, &empty, &empty, 1.0e13, true, &[], false, &[], &[]);
    let a = atlas(desc);
    if std::env::var_os("GROVE_DEBUG_PNG").is_some() {
        a.color.save(dir.join(format!("{stem}_twigs_ca.png"))).map_err(|e| e.to_string())?;
        a.normal.save(dir.join(format!("{stem}_twigs_ca_nohq.png"))).map_err(|e| e.to_string())?;
    }
    crate::tree::write(&tex, paa_with(a.color, CompressionVariant::BC3, true, true))?;
    crate::tree::write(&tex_n, paa(a.normal, CompressionVariant::BC3, false))?;
    crate::tree::write(path, &model)?;
    let asset = json!({
        "path": path, "format": "MLOD 1.1 / P3DM", "kind": "reed", "description": desc, "seed": seed,
        "pboPrefix": prefix, "levels": counts, "texture": surface.texture,
        "sidecars": [tex, tex_n],
    });
    crate::tree::write(&dir.join(format!("{stem}_poseidon.json")), serde_json::to_vec_pretty(&asset).unwrap())?;
    Ok(asset)
}

/// `grove-gen --headless --preset grove-reed [--species-file F] ...`: the same command line the pack driver
/// gives every tree (`--twig-cards`, `--near-leaves` and the tree-only switches are accepted and ignored).
pub fn headless(args: &[String]) -> Result<(), String> {
    use crate::agent::option;
    let mut desc = match option(args, "--species-file") {
        Some(f) => Desc::parse(&std::fs::read_to_string(&f).map_err(|e| format!("{f}: {e}"))?).map_err(|e| format!("{f}: {e}"))?,
        None => Desc::default(),
    };
    if let Some(v) = option(args, "--height") {
        desc.height = v.parse().map_err(|_| "Invalid height")?;
        desc.validate()?;
    }
    if option(args, "--lod").as_deref() != Some("game") {
        return Err("grove-gen writes the game ladder only: pass --lod game".into());
    }
    let seed: u32 = option(args, "--seed").unwrap_or_else(|| "1".into()).parse().map_err(|_| "Invalid seed")?;
    let budgets: Vec<usize> = match option(args, "--budgets") {
        Some(v) => v.split(',').map(|n| n.trim().parse::<usize>().map_err(|_| "Invalid --budgets")).collect::<Result<_, _>>()?,
        None => vec![16_000, 1_600],
    };
    if args.iter().any(|a| a == "--inspect") {
        let levels = build(&desc, seed, &budgets);
        let stats: Vec<Value> = levels.meshes.iter().map(|m| json!({"triangles": m.triangles(), "vertices": m.part.v.len()})).collect();
        println!("{}", json!({"reed": desc, "levels": stats, "branches": levels.branches.len()}));
        return Ok(());
    }
    let out = std::path::PathBuf::from(option(args, "--out").unwrap_or_else(|| "exports/reed.p3d".into()));
    if out.extension().and_then(|x| x.to_str()) != Some("p3d") {
        return Err("--lod game writes a Poseidon .p3d".into());
    }
    let prefix = option(args, "--prefix").unwrap_or_else(|| "grove_reed".into());
    let asset = export(&desc, seed, &budgets, &prefix, &out)?;
    println!("{}", json!({"ok": true, "files": [asset]}));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reed_export_is_deterministic_within_budget_and_carries_branch_wind() {
        let desc = Desc::parse("footprint = 4.4 3.0\nheight = 2.7\n").unwrap();
        let a = build(&desc, 7, &[12_000, 1_600]);
        let b = build(&desc, 7, &[12_000, 1_600]);
        assert_eq!(a.meshes[0].part.v.len(), b.meshes[0].part.v.len());
        assert!(a.meshes[0].part.v.iter().zip(&b.meshes[0].part.v).all(|(x, y)| x.p == y.p && x.uv == y.uv));
        assert!(a.meshes[0].triangles() <= 12_000 && a.meshes[0].triangles() > 4_000, "{}", a.meshes[0].triangles());
        assert!(a.meshes[1].triangles() <= 1_600);
        assert!(a.meshes[2].triangles() < a.meshes[1].triangles() && a.meshes[3].triangles() <= a.meshes[2].triangles());
        let table = Table::new(&a.branches);
        let uv1 = uv1_of(&table, &a.meshes[0]);
        assert!(uv1.iter().all(|u| u[1] <= -16.0 && u[0].is_finite()), "every vertex in the Grove wind band");
        for m in &a.meshes {
            assert!(m.part.v.iter().all(|v| v.uv.x >= 0. && v.uv.x <= 1. && v.uv.y >= 0. && v.uv.y <= 1.));
            assert!(m.part.v.iter().all(|v| v.p.y > -0.2 && v.p.y < 3.2 && v.p.x.abs() < 2.6 && v.p.z.abs() < 2.0));
        }
    }

    #[test]
    fn unknown_keys_are_refused() {
        assert!(Desc::parse("footprint = 1 2 3").is_err());
        assert!(Desc::parse("colour = 1").is_err());
        assert!(Desc::parse("# only a comment\n").is_ok());
    }
}
