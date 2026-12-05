//! IMPACT-001: chips, splinters and sparks a round or a blast knocks out of a surface.
//!
//! The engine reports each impact as one burst (`wgr_add_debris_bursts`, `WgrDebrisBurst`): where,
//! the surface normal, the round's flight, how many pieces and how big, the surface's colour and a
//! material shape (flakes for plaster and tiles, splinters for wood, sparks for metal). This module
//! turns every burst into individual pieces on the CPU -- a deterministic expansion from the
//! burst's own position, so a replay or a second client throws the same chips -- and writes them
//! into a GPU ring of `slots` pieces. `debris.wgsl` does the rest: flight, bounces off the scene
//! depth and the terrain, rest, fade, and the draw.
//!
//! Cost is bounded by the ring, not by the fight: one 64-wide compute dispatch over the ring and
//! one instanced draw of 24 vertices a slot (free slots collapse in the vertex shader). A heavy
//! battle recycles the oldest pieces instead of growing. Nothing here feeds back into the
//! simulation: the pieces are looks only, so multiplayer needs no message for them.
//!
//! Switches: `WGR_DEBRIS=0` off; `WGR_DEBRIS_SLOTS` (ring size, default 16384, power of two not
//! required); `WGR_DEBRIS_LIFE` (seconds a piece lies before it fades, default 40);
//! `WGR_DEBRIS_DRAW` (draw distance m, default 220); `WGR_DEBRIS_PER_FRAME` (new pieces a frame at
//! most, default 6000); `WGR_DEBRIS_GLOW` (hot fragments' glow gain, default 18).

use std::time::Instant;

mod clouds;

const PIECE_STRIDE: u64 = 96;

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, bytemuck::Pod, bytemuck::Zeroable)]
pub struct DebrisParams {
    pub a: [f32; 4],
    pub hm: [f32; 4],
    pub c: [f32; 4],
    pub d: [f32; 4],
    /// P0-4: x spark-colour gain (WGR_SPARK_COLOR, 0 = SPARK-P1's), y blast air rise (WGR_SPARK_AIR), zw unused
    pub e: [f32; 4],
}

/// One impact, as the engine reports it (`WgrDebrisBurst`, 96 bytes).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, bytemuck::Pod, bytemuck::Zeroable)]
pub struct DebrisBurst {
    /// world position (m), w: pieces
    pub pos_count: [f32; 4],
    /// surface normal (unit, out of the surface on the side the round came from), w: median launch speed (m/s)
    pub normal_speed: [f32; 4],
    /// the round's flight direction (unit), w: spread (0 a tight jet out of the hole .. 1 a hemisphere).
    /// P6 (BREAK): a NEGATIVE w is a break burst -- a piece of a breakable pillar coming loose. Then xyz is
    /// the piece's own direction of flight, normal_speed.w its speed, and -w the scatter cone's half-angle
    /// (radians): see `Fracture`.
    pub dir_spread: [f32; 4],
    /// the surface's colour (sRGB 0..1), w: the largest piece's half-extent (m); negative for a burst
    /// of lumps (IMPACT-004): every piece between half of that size and all of it
    pub color_size: [f32; 4],
    /// x elongation (1 = chunky, 3 = splinter), y flatness (1 = chunky, 0.3 = flake), z share of
    /// pieces that are hot sparks (0..1), w restitution (0..1)
    pub material: [f32; 4],
    /// x positional jitter radius (m), y life scale (1 = WGR_DEBRIS_LIFE), z dust (DUST-001: 0 none,
    /// 2 a rifle round's bush, 7 a grenade's), w detail by distance (0..1; 0 is read as 1); a NEGATIVE w
    /// is ground dust (a blast's dust ring, BlastWaves::EmitDust): the ground's colour, not masonry powder
    pub extra: [f32; 4],
}

/// One piece in the ring (debris.wgsl `Piece`).
#[repr(C)]
#[derive(Clone, Copy, Debug, Default, bytemuck::Pod, bytemuck::Zeroable)]
struct Piece {
    pos: [f32; 4],
    vel: [f32; 4],
    rot: [f32; 4],
    look: [f32; 4],
    shape: [f32; 4],
    state: [f32; 4],
}

fn env_f32(name: &str, default: f32) -> f32 {
    std::env::var(name).ok().and_then(|v| v.trim().parse().ok()).unwrap_or(default)
}

/// MrDudeX's spark look (SPARK-VIS + BLAST-SPARKS of 2026-11-19: sparks of 4-8 mm drawn at least
/// ~1.5 px wide, at least three a burst, born at four / eight times the glow and cooling slower).
/// Owner, 2026-11-20: his look stays OFF by default until it is accepted. WGR_SPARK_VIS=1 turns this
/// on alone; WGR_DUDEX_VFX=1 turns on all of his smoke/fire/spark look at once.
pub(crate) fn spark_vis() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| {
        let on = |n: &str| std::env::var(n).ok().map(|v| v.trim() != "0" && !v.trim().is_empty());
        on("WGR_SPARK_VIS").or_else(|| on("WGR_DUDEX_VFX")).unwrap_or(false)
    })
}

pub fn enabled_from_env() -> bool {
    std::env::var("WGR_DEBRIS").map(|v| v.trim() != "0").unwrap_or(true)
}

/// A small deterministic generator (splitmix32-style) for the expansion.
struct Rng(u32);
impl Rng {
    fn next(&mut self) -> f32 {
        self.0 = self.0.wrapping_add(0x9e37_79b9);
        let mut z = self.0;
        z = (z ^ (z >> 16)).wrapping_mul(0x85eb_ca6b);
        z = (z ^ (z >> 13)).wrapping_mul(0xc2b2_ae35);
        z ^= z >> 16;
        (z >> 8) as f32 / 16_777_216.0
    }
    fn unit(&mut self) -> [f32; 3] {
        let z = self.next() * 2.0 - 1.0;
        let a = self.next() * std::f32::consts::TAU;
        let r = (1.0 - z * z).max(0.0).sqrt();
        [r * a.cos(), z, r * a.sin()]
    }
}

fn norm(v: [f32; 3]) -> [f32; 3] {
    let l = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]).sqrt();
    if l < 1.0e-6 { [0.0, 1.0, 0.0] } else { [v[0] / l, v[1] / l, v[2] / l] }
}
fn dot(a: [f32; 3], b: [f32; 3]) -> f32 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
fn add(a: [f32; 3], b: [f32; 3], s: f32) -> [f32; 3] {
    [a[0] + b[0] * s, a[1] + b[1] * s, a[2] + b[2] * s]
}
fn srgb_to_linear(c: f32) -> f32 {
    let c = c.clamp(0.0, 1.0);
    if c <= 0.04045 { c / 12.92 } else { ((c + 0.055) / 1.055).powf(2.4) }
}

/// The seed of a burst: its position at millimetre resolution, so the same impact throws the
/// same pieces on every machine.
fn burst_seed(b: &DebrisBurst) -> u32 {
    let q = |v: f32| (v * 1000.0).floor() as i64 as u32;
    q(b.pos_count[0]).wrapping_mul(73_856_093) ^ q(b.pos_count[1]).wrapping_mul(19_349_663) ^ q(b.pos_count[2]).wrapping_mul(83_492_791)
}

/// P6 (VFX audit, "Bruch -> Partikel"; ue-vfx-quellcode-analyse 3.3, the Chaos break-data emitter): what a
/// piece that breaks loose throws off. The splinters inherit a share of the piece's own velocity and add a
/// random push inside a cone about it; their speed ends up between a floor and a ceiling. Every value
/// can be set in vfx-effekte.txt or the environment (E9):
///   WGR_DEBRIS_FRACTURE        1    0: break bursts throw nothing (the pillar's pieces still fall)
///   WGR_FRACTURE_INHERIT       0.65 share of the piece's velocity a splinter keeps
///   WGR_FRACTURE_PUSH_MIN/MAX  1.5 / 6   m/s, the random push
///   WGR_FRACTURE_SPEED_MIN/MAX 0.3 / 12  m/s, the splinter's speed after both
///   WGR_FRACTURE_SPARK_LIFE    0.35 s, the longest a break spark burns (short: 40 % to all of it)
#[derive(Clone, Copy, Debug)]
struct Fracture {
    on: bool,
    inherit: f32,
    push: (f32, f32),
    speed: (f32, f32),
    spark_life: f32,
}

impl Fracture {
    fn from_tuning() -> Self {
        use crate::fx_tuning::f32_value;
        let push_lo = f32_value("WGR_FRACTURE_PUSH_MIN", 1.5, 0.0, 50.0);
        let speed_lo = f32_value("WGR_FRACTURE_SPEED_MIN", 0.3, 0.0, 50.0);
        Fracture {
            on: f32_value("WGR_DEBRIS_FRACTURE", 1.0, 0.0, 1.0) > 0.5,
            inherit: f32_value("WGR_FRACTURE_INHERIT", 0.65, 0.0, 2.0),
            push: (push_lo, f32_value("WGR_FRACTURE_PUSH_MAX", 6.0, 0.0, 50.0).max(push_lo)),
            speed: (speed_lo, f32_value("WGR_FRACTURE_SPEED_MAX", 12.0, 0.0, 80.0).max(speed_lo)),
            spark_life: f32_value("WGR_FRACTURE_SPARK_LIFE", 0.35, 0.02, 2.0),
        }
    }
}

impl Default for Fracture {
    fn default() -> Self {
        Fracture { on: true, inherit: 0.65, push: (1.5, 6.0), speed: (0.3, 12.0), spark_life: 0.35 }
    }
}

/// A unit direction inside the cone of half-angle `cone` about `axis` (unit), uniform over its cap.
fn in_cone(axis: [f32; 3], cone: f32, rng: &mut Rng) -> [f32; 3] {
    let c = cone.clamp(0.0, std::f32::consts::PI).cos();
    let z = 1.0 - rng.next() * (1.0 - c);
    let a = rng.next() * std::f32::consts::TAU;
    let r = (1.0 - z * z).max(0.0).sqrt();
    let u = norm(if axis[1].abs() < 0.9 { [axis[2], 0.0, -axis[0]] } else { [1.0, 0.0, 0.0] });
    let w = [axis[1] * u[2] - axis[2] * u[1], axis[2] * u[0] - axis[0] * u[2], axis[0] * u[1] - axis[1] * u[0]];
    norm([
        axis[0] * z + (u[0] * a.cos() + w[0] * a.sin()) * r,
        axis[1] * z + (u[1] * a.cos() + w[1] * a.sin()) * r,
        axis[2] * z + (u[2] * a.cos() + w[2] * a.sin()) * r,
    ])
}

/// Expands one burst into its pieces (appended to `out`, at most `budget`). Public for the tests.
fn expand(b: &DebrisBurst, life: f32, budget: usize, out: &mut Vec<Piece>) {
    if b.dir_spread[3] < 0.0 {
        expand_with(b, life, budget, &Fracture::from_tuning(), out);
    } else {
        expand_with(b, life, budget, &Fracture::default(), out);
    }
}

fn expand_with(b: &DebrisBurst, life: f32, budget: usize, fr: &Fracture, out: &mut Vec<Piece>) {
    // P6: a break burst (negative spread) -- see `Fracture`
    let fracture = b.dir_spread[3] < 0.0;
    if fracture && !fr.on {
        return;
    }
    let count = (b.pos_count[3].max(0.0) as usize).min(budget);
    if count == 0 {
        return;
    }
    let mut rng = Rng(burst_seed(b));
    let at = [b.pos_count[0], b.pos_count[1], b.pos_count[2]];
    let n = norm([b.normal_speed[0], b.normal_speed[1], b.normal_speed[2]]);
    let fly = norm([b.dir_spread[0], b.dir_spread[1], b.dir_spread[2]]);
    // the ricochet direction: the flight mirrored in the surface
    let refl = add(fly, n, -2.0 * dot(fly, n));
    let base = norm(add(n, refl, 0.45));
    let spread = b.dir_spread[3].clamp(0.0, 1.0);
    let speed = b.normal_speed[3].max(0.0);
    // IMPACT-004: a burst of lumps says so with a negative size
    let lumps = b.color_size[3] < 0.0;
    let smax = b.color_size[3].abs().clamp(0.002, 1.0);
    let smin = (smax * 0.12).max(0.0015);
    let albedo = [srgb_to_linear(b.color_size[0]), srgb_to_linear(b.color_size[1]), srgb_to_linear(b.color_size[2])];
    let (elong, flat, spark_share, rest) = (
        b.material[0].clamp(0.5, 5.0),
        b.material[1].clamp(0.15, 1.5),
        b.material[2].clamp(0.0, 1.0),
        b.material[3].clamp(0.0, 0.9),
    );
    let jitter = b.extra[0].max(0.0);
    // at most 1: Debris::live_until counts on no piece outliving WGR_DEBRIS_LIFE x 1.3
    let life_scale = if b.extra[1] > 0.0 { b.extra[1].min(1.0) } else { 1.0 };
    // a tangent frame of the surface, for the jitter
    let t0 = norm(if n[1].abs() < 0.9 { [n[2], 0.0, -n[0]] } else { [1.0, 0.0, 0.0] });
    let t1 = [n[1] * t0[2] - n[2] * t0[1], n[2] * t0[0] - n[0] * t0[2], n[0] * t0[1] - n[1] * t0[0]];
    // SPARK-VIS: a burst that strikes sparks at all strikes at least three (a rifle round on concrete
    // threw a dozen chips at a fifth sparks -- two at best, often none; r49 showed none 0.15 s on)
    // SPARK-P1 (course 3.10): an impact strikes 4-6 sparks with a chance of 0.8, not a share of its chips.
    // SPARK-P1 is part of MrDudeX's spark look: WGR_SPARK_VIS=1 / WGR_DUDEX_VFX=1 only. Off, every line
    // below gives the pieces of before (a share of the chips are sparks, dark glowing chips), and the
    // random numbers are drawn in the same order as before, so the default look is unchanged piece for piece.
    let vis = spark_vis();
    let sure = if vis && spark_share > 0.0 && spark_share < 0.99 && !lumps {
        if rng.next() < 0.8 { 4 + (rng.next() * 2.99) as usize } else { 0 }
    } else {
        0
    };
    // P6: a break's sparks come on top of its splinters (4-6 with p 0.8, as an impact's), not in their place
    let count = if fracture { (count + sure).min(budget) } else { count };
    // P6: the piece's own velocity, and the cone the splinters scatter in about it (about the break's
    // normal when the piece hardly moves)
    let inherited = [fly[0] * speed, fly[1] * speed, fly[2] * speed];
    let cone_axis = if speed > 0.1 { fly } else { n };
    let cone = (-b.dir_spread[3]).min(std::f32::consts::FRAC_PI_2);
    for i in 0..count {
        // size: a power law, many fine chips and a few big ones; lumps are all of a size
        let t = if lumps { 0.45 + 0.55 * rng.next() } else { rng.next().powi(3) };
        let spark = if vis { spark_share > 0.99 || i < sure } else { rng.next() < spark_share };
        let mut size = smin + (smax - smin) * t;
        // BLAST-SPARKS (MrDudeX, 2026-11-16: "es kommen immer noch keine Funken"): a burst that is all
        // sparks is an explosion's (Collisions.cpp). A metal spark is 3 mm and lives a twentieth of a
        // second -- under a pixel from 14 m (r35b). A blast's hot fragments are drawn as glowing streaks
        // of 2-5 cm that burn a few tenths of a second, as the references show them.
        let blast_spark = spark && spark_share > 0.99;
        // SPARK-STREAK (2026-11-21): a spark is drawn as the glowing line it smears (debris.wgsl
        // vs_streak); its size is now the line's width, a few millimetres, the shader keeping it a
        // pixel wide however far it is. (Before: 2-5 cm solids for a blast, 4-8 mm for a round --
        // "sehr grobe Polygon Stücke", owner.)
        // SPARK-P1 (2026-11-23, VFX audit P1, course values "Pyro 05"): an explosion's embers 0.5-1 cm,
        // an impact's sparks 1-3 cm sprites in the course -- drawn here as streaks, so 0.8-1.6 cm wide.
        if blast_spark {
            // (WGR_SPARK_VIS / WGR_DUDEX_VFX off: the 2-5 cm glowing solids of before)
            size = if vis { 0.005 + 0.005 * rng.next() } else { 0.02 + 0.03 * rng.next() };
        } else if spark && !vis {
            size = size.min(0.004) * 0.6 + 0.0008;
        } else if spark {
            size = 0.004 + 0.004 * rng.next();
        }
        // direction: a cone about the surface normal and the ricochet, never into the wall
        let mut d = norm(add(base, rng.unit(), spread * 1.3));
        // (a break burst's direction is set below, from the piece's own flight)
        let into = dot(d, n);
        if into < 0.08 {
            d = norm(add(d, n, 0.08 - into + 0.05));
        }
        // the big pieces leave slower than the fine spall, sparks fastest
        // (r73: a blast's sparks at up to 70 m/s drew lines across the whole sky; the reference's leave at
        // 10-25 m/s and arc down within a few metres)
        // (SPARK-P1: an explosion's embers leave at 6-22 m/s whatever the charge -- the audit's rocket hit,
        // 8-25 m/s, the course's 2.5-5 for a small burst)
        let mut v = if blast_spark && vis {
            6.0 + 16.0 * rng.next()
        } else if fracture {
            0.0
        } else {
            speed * (0.35 + 1.3 * rng.next()) * (1.25 - 0.7 * t) * if spark { 1.6 } else { 1.0 }
        };
        if fracture {
            // P6: 65 % of the piece's velocity, plus 1.5-6 m/s inside 30 degrees of it, the sum held to
            // 0.3-12 m/s (a break spark the faster half of the push)
            let d2 = in_cone(cone_axis, cone, &mut rng);
            let r = rng.next();
            let push = fr.push.0 + (fr.push.1 - fr.push.0) * if spark { 0.5 + 0.5 * r } else { r };
            let w = add([inherited[0] * fr.inherit, inherited[1] * fr.inherit, inherited[2] * fr.inherit], d2, push);
            let ws = (w[0] * w[0] + w[1] * w[1] + w[2] * w[2]).sqrt();
            v = ws.clamp(fr.speed.0, fr.speed.1);
            d = if ws > 1.0e-4 { [w[0] / ws, w[1] / ws, w[2] / ws] } else { d2 };
        }
        let r = jitter * rng.next().sqrt();
        let a = rng.next() * std::f32::consts::TAU;
        let mut p = add(at, t0, r * a.cos());
        p = add(p, t1, r * a.sin());
        p = add(p, n, (size * 0.6).max(0.01));
        let axis = rng.unit();
        let spin = (3.0 + 25.0 * rng.next()) * (0.02 / size.max(0.003)).clamp(0.4, 6.0);
        let shade = 0.85 + 0.3 * rng.next();
        // a spark drawn as a streak (SPARK-STREAK + SPARK-P1, MrDudeX's look only)
        let streak = vis && spark;
        let col = if streak {
            // SPARK-P1: a spark's own tail colour, between bright orange and dark red-orange (course 3.1)
            let warm = rng.next();
            [1.0 - 0.15 * warm, 0.55 - 0.32 * warm, 0.16 - 0.11 * warm]
        } else if spark {
            [0.05, 0.04, 0.03]
        } else {
            [albedo[0] * shade, albedo[1] * shade, albedo[2] * shade]
        };
        let fine = size < 0.01;
        // SPARK-P1: an ember lives 3-6 s, one in ten up to 8 (the course's nested random); an impact's spark
        // 0.5-1 s. (The old shares of WGR_DEBRIS_LIFE burned out in a few tenths: "grobe Polygon Stücke".)
        let lifetime = if streak && blast_spark {
            if rng.next() < 0.1 { 4.0 + 4.0 * rng.next() } else { 3.0 + 3.0 * rng.next() }.min(life * 1.25)
        } else if spark && fracture {
            // P6: a break spark is short, a flash off the broken edge
            fr.spark_life * (0.4 + 0.6 * rng.next())
        } else if streak {
            0.5 + 0.5 * rng.next()
        } else {
            life * life_scale * (0.7 + 0.6 * rng.next())
                * if blast_spark { 0.3 } else if spark { 0.05 } else if fine { 0.35 } else { 1.0 }
        };
        let h = rng.next();
        out.push(Piece {
            pos: [p[0], p[1], p[2], 0.0],
            vel: [d[0] * v, d[1] * v, d[2] * v, if streak { lifetime } else { lifetime.max(0.4) }],
            // (a streak has no spin: rot.x says which kind it is, 1 an ember, 0 an impact's spark)
            rot: if streak {
                [if blast_spark { 1.0 } else { 0.0 }, 0.0, 0.0, 0.0]
            } else {
                [axis[0], axis[1], axis[2], rng.next() * std::f32::consts::TAU]
            },
            look: [col[0], col[1], col[2], size],
            // a streak's y: its share of gravity (embers 15-45 %, course 3.1; an impact's 60-100 %), z: its
            // curl force (m/s^2: an explosion's 6-15, an impact's 1-3)
            shape: if streak {
                [
                    0.0,
                    if blast_spark { 0.15 + 0.3 * rng.next() } else { 0.6 + 0.4 * rng.next() },
                    if blast_spark { 6.0 + 9.0 * rng.next() } else { 1.0 + 2.0 * rng.next() },
                    h,
                ]
            } else {
                [
                    if blast_spark { spin * 0.15 } else { spin },
                    if blast_spark { 5.0 } else { elong * (0.8 + 0.4 * rng.next()) },
                    if blast_spark { 0.3 } else { flat * (0.8 + 0.4 * rng.next()) },
                    h,
                ]
            },
            // (a blast spark is born at three times the glow, so it still burns 0.3 s on; r47,
            // 2026-11-19: a hand grenade's sparks were there 0.2 s on but too dim to find from 12 m
            // even with the volumes off -- born at eight, they burn bright through the first half second)
            // (WGR_SPARK_VIS off: the glow of before, 3 and 1, and no SPARK-STREAK -- a spark stays a
            // chip, state.x 0; on: state.x 3, a streak, debris.wgsl vs_streak)
            state: if streak {
                [
                    3.0,
                    if blast_spark { 8.0 } else { 4.0 },
                    // (an ember lands and stays: restitution 0, friction 10 in the course; an impact's skips)
                    if blast_spark { 0.0 } else { 0.3 + 0.2 * rng.next() },
                    if blast_spark { 1.0 } else { 0.3 },
                ]
            } else {
                [
                    0.0,
                    if blast_spark { 3.0 } else if spark { 1.0 } else { 0.0 },
                    rest * (0.75 + 0.5 * rng.next()),
                    0.45,
                ]
            },
        });
    }
}

/// DUST-001: the bush of dust a hit throws out (debris.wgsl `vs_puff`): fingers of balls radiating
/// from the hit about the surface normal, each finger a chain of balls that the air stops at
/// different distances, plus a few slow ones in the core. Deterministic like `expand`.
/// DUST-005: with `streamers_only` the bush itself is left to the simulated cloud (clouds.rs), and
/// only a blast's ropes of dust are made of balls.
/// P0-4 (force-field-vfx-threejs sparks.js, MIT): the sparks' HDR orange instead of a white-yellow head; the gain
/// (1 = the old head's luminance at full heat). WGR_SPARK_COLOR (1.5 since the owner's verdict of 2026-11-24), 0: off.
fn spark_color() -> f32 {
    crate::fx_tuning::f32_value("WGR_SPARK_COLOR", 1.5, 0.0, 8.0)
}

/// P0-4 part 2: how fast the blast's hot air rises and carries the embers (m/s). WGR_SPARK_AIR (3 since the owner's
/// verdict of 2026-11-24), 0: the embers fly ballistic as before.
fn spark_air() -> f32 {
    crate::fx_tuning::f32_value("WGR_SPARK_AIR", 3.0, 0.0, 20.0)
}

fn blast_ropes() -> bool {
    static ON: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *ON.get_or_init(|| std::env::var("WGR_DUST_BLAST_ROPES").map(|v| v.trim() == "1").unwrap_or(!crate::fire::dudex_vfx()))
}

fn expand_dust(b: &DebrisBurst, budget: usize, streamers_only: bool, out: &mut Vec<Piece>) {
    let amount = b.extra[2];
    if amount <= 0.0 || budget == 0 || (streamers_only && amount < 6.0) {
        return;
    }
    let detail = if b.extra[3] != 0.0 { b.extra[3].abs().min(1.0) } else { 1.0 };
    let ground = b.extra[3] < 0.0;
    let mut rng = Rng(burst_seed(b) ^ 0x5bd1_e995);
    let at = [b.pos_count[0], b.pos_count[1], b.pos_count[2]];
    let n = norm([b.normal_speed[0], b.normal_speed[1], b.normal_speed[2]]);
    let fly = norm([b.dir_spread[0], b.dir_spread[1], b.dir_spread[2]]);
    let refl = add(fly, n, -2.0 * dot(fly, n));
    let base = norm(add(n, refl, 0.25));
    // a rifle round (amount 2) is the unit: the bush's reach and its balls grow with the root of the amount
    let q = (amount / 2.0).sqrt().clamp(0.5, 4.0);
    // r9: a grenade's bush of a few 35 cm balls read as balloons -- a bigger bush has MORE balls, each
    // only a little bigger (the root of q), not the same number of big ones
    let fingers = (((9.0 + 7.0 * q.powf(1.5)) * (0.25 + 0.75 * detail)).round() as usize).clamp(3, 56);
    let per_finger = if detail > 0.5 { 4 } else { 2 };
    // r8 (2026-11-11): balls of 3.4 cm on a 30 cm reach merged into one lump; the reference's bush is
    // open -- separate fingers of small lumps, half a metre across after 0.2 s. Fewer balls far away,
    // each a little bigger, so the bush keeps its volume.
    let ball = 0.021 * q.sqrt() / detail.max(0.2).powf(0.75);
    let reach = 0.42 * q;
    let drag = 6.0;
    let albedo = [srgb_to_linear(b.color_size[0]), srgb_to_linear(b.color_size[1]), srgb_to_linear(b.color_size[2])];
    // pulverised masonry is far paler than the face it came off (reference: off-white on a grey-brown wall)
    let pale = [0.62, 0.59, 0.54];
    // ROCKET-006 (r76): a blast's ropes are soot and burnt plaster, not powder -- lit by the sun, pale
    // ropes radiating from the hit read as a white starburst over the fireball (as its cloud did, clouds.rs)
    let soot_share = if clouds::blast_soot() {
        let t = ((amount - 6.0) / 14.0).clamp(0.0, 1.0);
        0.7 * t * t * (3.0 - 2.0 * t)
    } else {
        0.0
    };
    let soot = [0.075, 0.066, 0.056];
    let pale = [
        pale[0] + (soot[0] - pale[0]) * soot_share,
        pale[1] + (soot[1] - pale[1]) * soot_share,
        pale[2] + (soot[2] - pale[2]) * soot_share,
    ];
    let albedo = [
        albedo[0] * (1.0 - soot_share),
        albedo[1] * (1.0 - soot_share),
        albedo[2] * (1.0 - soot_share),
    ];
    let origin = add(at, n, 0.05);
    let mut push = |dir: [f32; 3], speed: f32, size: f32, rng: &mut Rng, out: &mut Vec<Piece>| {
        if out.len() >= budget {
            return;
        }
        let shade = 0.92 + 0.16 * rng.next();
        // a blast's ground dust is the earth it was raised from, not the paler powder of a wall
        let own = if ground { 0.85 } else { 0.25 };
        let col = [
            (albedo[0] * own + pale[0] * (1.0 - own)) * shade,
            (albedo[1] * own + pale[1] * (1.0 - own)) * shade,
            (albedo[2] * own + pale[2] * (1.0 - own)) * shade,
        ];
        let start = add(origin, dir, size * 0.5);
        let life = (2.2 + 1.4 * rng.next()) * q.sqrt().min(1.6);
        out.push(Piece {
            pos: [start[0], start[1], start[2], 0.0],
            vel: [dir[0] * speed, dir[1] * speed, dir[2] * speed, life],
            rot: [origin[0], origin[1], origin[2], reach],
            look: [col[0], col[1], col[2], size],
            shape: [1.5 + 0.5 * rng.next(), drag * (0.85 + 0.3 * rng.next()), 0.18 + 0.14 * rng.next(), rng.next()],
            state: [2.0, 0.0, 0.0, 0.0],
        });
    };
    for _ in 0..if streamers_only { 0 } else { fingers } {
        // anywhere in the half space in front of the wall, a little toward the ricochet
        let mut d = norm(add(base, rng.unit(), 1.15));
        let into = dot(d, n);
        if into < 0.06 {
            d = norm(add(d, n, 0.06 - into + 0.04));
        }
        let length = 0.45 + 0.75 * rng.next();
        for j in 0..per_finger {
            let frac = (j + 1) as f32 / per_finger as f32;
            let speed = reach * drag * length * frac * (0.9 + 0.2 * rng.next());
            let size = ball * (0.9 + 0.3 * frac) * (0.6 + 0.7 * rng.next());
            push(d, speed, size, &mut rng, out);
        }
    }
    for _ in 0..if streamers_only { 0 } else { 3 } {
        let d = norm(add(n, rng.unit(), 0.6));
        let d = if dot(d, n) < 0.1 { n } else { d };
        push(d, reach * drag * 0.15, ball * 1.6, &mut rng, out);
    }
    // DUST-003: a blast's streamers (reference: rocket on a wall -- every thrown fragment drags a
    // rope of dust behind it and the ropes hang in the air as arcs). Each streamer is the path of
    // one fragment, origin + d v t + g t^2 / 2, with balls sent to points along it: a ball's speed
    // is its point's distance times its drag, so the air stops it there.
    // ROCKET-008 (r77, 2026-11-23): even sooted, the ropes radiating from a blast stood in the sun as a pale starburst
    // over the fireball for half a second (r76b, WGR_DUST=0: gone, and the hit read like the reference). The willow
    // of soot is now the fire solver's (FIRE-PARCELS: each parcel smokes along its path), so the ropes are off;
    // WGR_DUST_BLAST_ROPES=1 brings them back.
    if amount >= 6.0 && blast_ropes() {
        // ROCKET-002 (2026-11-21, RedefineFX rocket launcher frame by frame): forty to sixty ropes, not a
        // dozen -- the willow of grey-white streamers IS the look of the hit -- thinner, and thrown
        // further, so they arc out two to four metres and droop. Part of MrDudeX's look: WGR_DUDEX_VFX=1 only;
        // off, the dozen ropes of DUST-003.
        let dudex = crate::fire::dudex_vfx();
        let streamers = if dudex {
            (((amount * 1.6).round() as usize).clamp(4, 48) as f32 * (0.3 + 0.7 * detail)).round() as usize
        } else {
            (((amount * 0.6).round() as usize).clamp(4, 20) as f32 * (0.3 + 0.7 * detail)).round() as usize
        };
        let per = if dudex { if detail > 0.5 { 9 } else { 5 } } else if detail > 0.5 { 7 } else { 4 };
        for _ in 0..streamers {
            // out of the wall and upward: the ones thrown down end on the ground at once
            let mut d = norm(add(base, rng.unit(), 1.0));
            d = norm([d[0], d[1] + 0.35, d[2]]);
            if dot(d, n) < 0.1 {
                d = norm(add(d, n, 0.2));
            }
            let v0 = (2.5 + 2.5 * rng.next()) * q.sqrt();
            let flight = if dudex { 0.4 } else { 0.35 } + 0.3 * rng.next();
            for k in 0..per {
                let t = flight * (k + 1) as f32 / per as f32;
                let point = [d[0] * v0 * t, d[1] * v0 * t - 4.9 * t * t, d[2] * v0 * t];
                let dist = (point[0] * point[0] + point[1] * point[1] + point[2] * point[2]).sqrt().max(0.05);
                let dir = [point[0] / dist, point[1] / dist, point[2] / dist];
                let size = ball * if dudex { 0.4 + 0.2 * rng.next() } else { 0.55 + 0.25 * rng.next() } * (1.1 - 0.5 * t / flight);
                let before = out.len();
                push(dir, dist * drag, size, &mut rng, out);
                // the rope is thrown, not puffed: one drag for the whole rope, so its balls arrive together
                if let Some(p) = out.get_mut(before) {
                    let speed = dist * drag;
                    p.vel[0] = dir[0] * speed;
                    p.vel[1] = dir[1] * speed;
                    p.vel[2] = dir[2] * speed;
                    p.shape[1] = drag;
                    p.rot[3] = reach.max(dist);
                }
            }
        }
    }
}

pub struct Debris {
    layout: wgpu::BindGroupLayout,
    update: wgpu::ComputePipeline,
    draw: wgpu::RenderPipeline,
    mask: wgpu::RenderPipeline,
    // DUST-001: the dust balls live in the ring's upper part [slots, slots + dust_slots)
    draw_dust: wgpu::RenderPipeline,
    mask_dust: wgpu::RenderPipeline,
    draw_streak: wgpu::RenderPipeline,
    mask_streak: wgpu::RenderPipeline,
    dust_slots: u32,
    dust_head: u32,
    dust_until: f32,
    dust_scratch: Vec<Piece>,
    mask_dust_live: bool,
    // DUST-005: the bushes of dust as simulated clouds; None with WGR_DUST=0 or WGR_DUST_CLOUDS=0
    clouds: Option<clouds::DustClouds>,
    mask_input: Option<(wgpu::BindGroup, u32)>,
    params: wgpu::Buffer,
    pieces: wgpu::Buffer,
    dummy_height: wgpu::TextureView,
    dummy_depth: wgpu::TextureView,
    slots: u32,
    head: u32,
    live_hint: bool,
    // the clock after which every piece written so far has expired (life x 1.3 at most, plus the fade)
    live_until: f32,
    pending: Vec<DebrisBurst>,
    scratch: Vec<Piece>,
    last: Option<Instant>,
    clock: f32,
    frame: u32,
    initialised: bool,
    life: f32,
    draw_distance: f32,
    per_frame: usize,
    glow: f32,
    emitted: u64,
}

impl Debris {
    pub fn new(
        device: &wgpu::Device,
        camera_layout: &wgpu::BindGroupLayout,
        color_format: wgpu::TextureFormat,
        sample_count: u32,
    ) -> Self {
        let storage_entry = |binding: u32| wgpu::BindGroupLayoutEntry {
            binding,
            visibility: wgpu::ShaderStages::COMPUTE | wgpu::ShaderStages::VERTEX,
            ty: wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Storage { read_only: false },
                has_dynamic_offset: false,
                min_binding_size: None,
            },
            count: None,
        };
        let layout = device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
            label: Some("wgr_debris_layout"),
            entries: &[
                wgpu::BindGroupLayoutEntry {
                    binding: 0,
                    visibility: wgpu::ShaderStages::COMPUTE | wgpu::ShaderStages::VERTEX_FRAGMENT,
                    ty: wgpu::BindingType::Buffer {
                        ty: wgpu::BufferBindingType::Uniform,
                        has_dynamic_offset: false,
                        min_binding_size: None,
                    },
                    count: None,
                },
                // vertex-stage read_write storage: VERTEX_WRITABLE_STORAGE is required already (GPU grass)
                storage_entry(1),
                wgpu::BindGroupLayoutEntry {
                    binding: 2,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Float { filterable: false },
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
                wgpu::BindGroupLayoutEntry {
                    binding: 3,
                    visibility: wgpu::ShaderStages::COMPUTE,
                    ty: wgpu::BindingType::Texture {
                        sample_type: wgpu::TextureSampleType::Depth,
                        view_dimension: wgpu::TextureViewDimension::D2,
                        multisampled: false,
                    },
                    count: None,
                },
            ],
        });
        let mut composer = crate::shaders::build_composer();
        let shader =
            crate::shaders::make_module(device, &mut composer, "wgr_debris_shader", include_str!("debris.wgsl"), "debris/debris.wgsl");
        let pl = device.create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
            label: Some("wgr_debris_pl"),
            bind_group_layouts: &[Some(camera_layout), Some(&layout)],
            immediate_size: 0,
        });
        let linear = if color_format == wgpu::TextureFormat::Rgba16Float { 1.0 } else { 0.0 };
        let debug_view = if std::env::var("WGR_DEBRIS_DEBUG").map(|v| v.trim() == "1").unwrap_or(false) { 1.0 } else { 0.0 };
        let consts: &[(&str, f64)] =
            &[("linear", linear), ("debug_view", debug_view), ("spark_vis", if spark_vis() { 1.0 } else { 0.0 })];
        let update = device.create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
            label: Some("wgr_debris_update"),
            layout: Some(&pl),
            module: &shader,
            entry_point: Some("cs_update"),
            compilation_options: wgpu::PipelineCompilationOptions { constants: consts, ..Default::default() },
            cache: crate::pipeline_cache::get(device),
        });
        let make_draw = |label: &str, vs: &str, fs: &str, target: wgpu::ColorTargetState, depth: bool, write: bool, samples: u32| {
            device.create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(label),
                layout: Some(&pl),
                vertex: wgpu::VertexState {
                    module: &shader,
                    entry_point: Some(vs),
                    compilation_options: wgpu::PipelineCompilationOptions { constants: consts, ..Default::default() },
                    buffers: &[],
                },
                primitive: wgpu::PrimitiveState {
                    topology: wgpu::PrimitiveTopology::TriangleList,
                    cull_mode: None,
                    ..Default::default()
                },
                depth_stencil: depth.then(|| wgpu::DepthStencilState {
                    format: crate::gfx3d::depth_format(device),
                    depth_write_enabled: Some(write),
                    depth_compare: Some(wgpu::CompareFunction::GreaterEqual),
                    stencil: wgpu::StencilState::default(),
                    bias: wgpu::DepthBiasState::default(),
                }),
                multisample: wgpu::MultisampleState { count: samples, ..Default::default() },
                fragment: Some(wgpu::FragmentState {
                    module: &shader,
                    entry_point: Some(fs),
                    compilation_options: wgpu::PipelineCompilationOptions { constants: consts, ..Default::default() },
                    targets: &[Some(target)],
                }),
                multiview_mask: None,
                cache: crate::pipeline_cache::get(device),
            })
        };
        let draw = make_draw(
            "wgr_debris_draw",
            "vs_chip",
            "fs_chip",
            wgpu::ColorTargetState { format: color_format, blend: None, write_mask: wgpu::ColorWrites::ALL },
            true,
            false,
            sample_count,
        );
        let mask = make_draw("wgr_debris_mask", "vs_chip", "fs_chip_mask", crate::water_tw::spray::mask_target(), false, false, 1);
        // SPARK-STREAK: sparks are light, added to the scene (no alpha, no sort)
        let additive = wgpu::BlendState {
            color: wgpu::BlendComponent {
                src_factor: wgpu::BlendFactor::One,
                dst_factor: wgpu::BlendFactor::One,
                operation: wgpu::BlendOperation::Add,
            },
            alpha: wgpu::BlendComponent {
                src_factor: wgpu::BlendFactor::Zero,
                dst_factor: wgpu::BlendFactor::One,
                operation: wgpu::BlendOperation::Add,
            },
        };
        let draw_streak = make_draw(
            "wgr_debris_streak",
            "vs_streak",
            "fs_streak",
            wgpu::ColorTargetState { format: color_format, blend: Some(additive), write_mask: wgpu::ColorWrites::ALL },
            true,
            false,
            sample_count,
        );
        let mask_streak =
            make_draw("wgr_debris_streak_mask", "vs_streak", "fs_streak_mask", crate::water_tw::spray::mask_target(), false, false, 1);
        // the dust writes depth (per fragment, the ball's own): the balls cut into each other
        let draw_dust = make_draw(
            "wgr_debris_dust",
            "vs_puff",
            "fs_puff",
            wgpu::ColorTargetState { format: color_format, blend: None, write_mask: wgpu::ColorWrites::ALL },
            true,
            true,
            sample_count,
        );
        let mask_dust =
            make_draw("wgr_debris_dust_mask", "vs_puff", "fs_puff_mask", crate::water_tw::spray::mask_target(), false, false, 1);
        let slots = (env_f32("WGR_DEBRIS_SLOTS", 16384.0) as u32).clamp(1024, 262_144);
        let dust_slots = if std::env::var("WGR_DUST").map(|v| v.trim() == "0").unwrap_or(false) {
            0
        } else {
            (env_f32("WGR_DUST_SLOTS", 16384.0) as u32).clamp(256, 131_072)
        };
        let clouds = (dust_slots > 0 && !std::env::var("WGR_DUST_CLOUDS").map(|v| v.trim() == "0").unwrap_or(false))
            .then(|| clouds::DustClouds::new(device, camera_layout, color_format, sample_count));
        let params = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_debris_params"),
            size: std::mem::size_of::<DebrisParams>() as u64,
            usage: wgpu::BufferUsages::UNIFORM | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let pieces = device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("wgr_debris_pieces"),
            size: (slots + dust_slots.max(1)) as u64 * PIECE_STRIDE,
            usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
            mapped_at_creation: false,
        });
        let tex = |label: &str, format: wgpu::TextureFormat| {
            device
                .create_texture(&wgpu::TextureDescriptor {
                    label: Some(label),
                    size: wgpu::Extent3d { width: 1, height: 1, depth_or_array_layers: 1 },
                    mip_level_count: 1,
                    sample_count: 1,
                    dimension: wgpu::TextureDimension::D2,
                    format,
                    usage: wgpu::TextureUsages::TEXTURE_BINDING,
                    view_formats: &[],
                })
                .create_view(&wgpu::TextureViewDescriptor::default())
        };
        Self {
            layout,
            update,
            draw,
            mask,
            draw_dust,
            mask_dust,
            draw_streak,
            mask_streak,
            dust_slots,
            dust_head: 0,
            dust_until: 0.0,
            dust_scratch: Vec::new(),
            mask_dust_live: false,
            clouds,
            mask_input: None,
            params,
            pieces,
            dummy_height: tex("wgr_debris_dummy_height", wgpu::TextureFormat::R32Float),
            dummy_depth: tex("wgr_debris_dummy_depth", wgpu::TextureFormat::Depth32Float),
            slots,
            head: 0,
            live_hint: false,
            live_until: 0.0,
            pending: Vec::new(),
            scratch: Vec::new(),
            last: None,
            clock: 0.0,
            frame: 0,
            initialised: false,
            life: env_f32("WGR_DEBRIS_LIFE", 40.0).clamp(1.0, 600.0),
            draw_distance: env_f32("WGR_DEBRIS_DRAW", 220.0).clamp(20.0, 2000.0),
            per_frame: env_f32("WGR_DEBRIS_PER_FRAME", 6000.0).clamp(64.0, 100_000.0) as usize,
            glow: env_f32("WGR_DEBRIS_GLOW", 18.0).max(0.0),
            emitted: 0,
        }
    }

    /// This frame's impacts (added to whatever has not been written yet).
    pub fn add_bursts(&mut self, bursts: &[DebrisBurst]) {
        // a runaway caller cannot grow this without bound: a frame keeps its first 512 impacts
        let room = 512usize.saturating_sub(self.pending.len());
        self.pending.extend(bursts.iter().take(room).copied());
    }

    /// Whether this frame has anything to simulate or draw (anything ever thrown, or new impacts).
    pub fn wants_frame(&self) -> bool {
        self.live_hint || !self.pending.is_empty()
    }

    /// Pieces emitted since start.
    pub fn emitted(&self) -> u64 {
        self.emitted
    }

    fn write_pending(&mut self, queue: &wgpu::Queue) {
        if self.pending.is_empty() {
            return;
        }
        self.scratch.clear();
        self.dust_scratch.clear();
        let budget = self.per_frame.min(self.slots as usize);
        let dust_budget = (self.per_frame / 2).min(self.dust_slots as usize);
        let mut cloud_until = 0.0f32;
        for b in self.pending.drain(..) {
            let left = budget.saturating_sub(self.scratch.len());
            if left > 0 {
                expand(&b, self.life, left, &mut self.scratch);
            }
            if self.dust_slots > 0 {
                expand_dust(&b, dust_budget, self.clouds.is_some(), &mut self.dust_scratch);
            }
            if let Some(clouds) = self.clouds.as_mut() {
                if let Some(until) = clouds.add(&b, self.clock) {
                    cloud_until = cloud_until.max(until);
                }
            }
        }
        if cloud_until > 0.0 {
            self.live_hint = true;
            self.live_until = self.live_until.max(cloud_until + 0.1);
        }
        let mut dust_written = 0usize;
        while dust_written < self.dust_scratch.len() {
            let room = (self.dust_slots - self.dust_head) as usize;
            let n = room.min(self.dust_scratch.len() - dust_written);
            queue.write_buffer(
                &self.pieces,
                (self.slots + self.dust_head) as u64 * PIECE_STRIDE,
                bytemuck::cast_slice(&self.dust_scratch[dust_written..dust_written + n]),
            );
            dust_written += n;
            self.dust_head = (self.dust_head + n as u32) % self.dust_slots;
        }
        if dust_written > 0 {
            // a ball lives 5.8 s at most (3.6 s x 1.6)
            self.dust_until = self.clock + 6.5;
        }
        let mut written = 0usize;
        while written < self.scratch.len() {
            let room = (self.slots - self.head) as usize;
            let n = room.min(self.scratch.len() - written);
            queue.write_buffer(
                &self.pieces,
                self.head as u64 * PIECE_STRIDE,
                bytemuck::cast_slice(&self.scratch[written..written + n]),
            );
            written += n;
            self.head = (self.head + n as u32) % self.slots;
        }
        self.emitted += (written + dust_written) as u64;
        self.live_hint = true;
        if written > 0 {
            self.live_until = self.live_until.max(self.clock + self.life * 1.4 + 3.0);
        }
        self.live_until = self.live_until.max(self.dust_until);
    }

    /// Writes this frame's new pieces, simulates one step and draws. Same contract as
    /// `LeafFall::record`: `target`/`depth` the main world segment's colour and depth (read only).
    #[allow(clippy::too_many_arguments)]
    pub fn record(
        &mut self,
        device: &wgpu::Device,
        queue: &wgpu::Queue,
        encoder: &mut wgpu::CommandEncoder,
        target: &wgpu::TextureView,
        depth: &wgpu::TextureView,
        scene_depth: Option<&wgpu::TextureView>,
        camera: &wgpu::BindGroup,
        camera_offset: u32,
        terrain: &crate::terrain::Terrain,
    ) {
        // VFX-VIDEO: real time, or the capture's pinned game-time step (frame_clock.rs)
        let dt = crate::frame_clock::frame_dt(&mut self.last, 1.0 / 60.0).clamp(0.0, 0.1);
        self.clock += dt;
        self.frame = self.frame.wrapping_add(1);
        if !self.initialised {
            let free = vec![Piece { pos: [0.0, 0.0, 0.0, -1.0], ..Default::default() }; (self.slots + self.dust_slots.max(1)) as usize];
            queue.write_buffer(&self.pieces, 0, bytemuck::cast_slice(&free));
            self.initialised = true;
        }
        self.write_pending(queue);
        // every piece written so far has run its life: back to costing nothing
        if self.live_hint && self.clock > self.live_until {
            self.live_hint = false;
        }
        // Nothing alive: no dispatch and no draw at all (a quiet mission pays nothing).
        if !self.live_hint {
            self.mask_input = None;
            return;
        }
        let tp = terrain.params();
        let have_ground = terrain.has_heightmap();
        let p = DebrisParams {
            a: [dt, self.clock, (self.frame % 1_000_000) as f32, (self.slots + self.dust_slots) as f32],
            hm: [tp.world_origin.x, tp.world_origin.y, tp.terrain_grid, if have_ground { 1.0 } else { 0.0 }],
            c: [
                tp.hm_width.max(1) as f32,
                tp.hm_height.max(1) as f32,
                if scene_depth.is_some() { 1.0 } else { 0.0 },
                self.draw_distance,
            ],
            d: [9.81, 0.6, 2.0, self.glow],
            e: [spark_color(), spark_air(), 0.0, 0.0],
        };
        queue.write_buffer(&self.params, 0, bytemuck::bytes_of(&p));
        let height = if have_ground { terrain.heightmap_view() } else { self.dummy_height.clone() };
        let bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
            label: Some("wgr_debris_bind"),
            layout: &self.layout,
            entries: &[
                wgpu::BindGroupEntry { binding: 0, resource: self.params.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 1, resource: self.pieces.as_entire_binding() },
                wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&height) },
                wgpu::BindGroupEntry {
                    binding: 3,
                    resource: wgpu::BindingResource::TextureView(scene_depth.unwrap_or(&self.dummy_depth)),
                },
            ],
        });
        {
            let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
                label: Some("wgr_debris_update"),
                timestamp_writes: None,
            });
            pass.set_pipeline(&self.update);
            pass.set_bind_group(0, camera, &[camera_offset]);
            pass.set_bind_group(1, &bind, &[]);
            pass.dispatch_workgroups((self.slots + self.dust_slots).div_ceil(64), 1, 1);
        }
        let dust_live = self.dust_slots > 0 && self.clock <= self.dust_until;
        if dust_live {
            // DUST-001: the dust first, writing depth, so the chips behind a ball are hidden by it.
            // Its own bind group, without the scene depth: at 1x the snapshot IS the live depth
            // target, which cannot be sampled and written in one pass (only the update reads it).
            let dust_bind = device.create_bind_group(&wgpu::BindGroupDescriptor {
                label: Some("wgr_debris_dust_bind"),
                layout: &self.layout,
                entries: &[
                    wgpu::BindGroupEntry { binding: 0, resource: self.params.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 1, resource: self.pieces.as_entire_binding() },
                    wgpu::BindGroupEntry { binding: 2, resource: wgpu::BindingResource::TextureView(&height) },
                    wgpu::BindGroupEntry { binding: 3, resource: wgpu::BindingResource::TextureView(&self.dummy_depth) },
                ],
            });
            let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
                label: Some("wgr_debris_dust"),
                color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                    view: target,
                    depth_slice: None,
                    resolve_target: None,
                    ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
                })],
                depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                    view: depth,
                    depth_ops: Some(wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store }),
                    stencil_ops: None,
                }),
                timestamp_writes: None,
                occlusion_query_set: None,
                multiview_mask: None,
            });
            pass.set_pipeline(&self.draw_dust);
            pass.set_bind_group(0, camera, &[camera_offset]);
            pass.set_bind_group(1, &dust_bind, &[]);
            pass.draw(0..6, self.slots..self.slots + self.dust_slots);
        }
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_debris_draw"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: target,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: Some(wgpu::RenderPassDepthStencilAttachment {
                view: depth,
                depth_ops: None,
                stencil_ops: None,
            }),
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.draw);
        pass.set_bind_group(0, camera, &[camera_offset]);
        pass.set_bind_group(1, &bind, &[]);
        pass.draw(0..24, 0..self.slots);
        // SPARK-STREAK: only MrDudeX's spark look makes streaks (state.x 3); off, there is none to draw
        if spark_vis() {
            pass.set_pipeline(&self.draw_streak);
            pass.draw(0..6, 0..self.slots);
        }
        // DUST-005: the clouds last, blended over the chips and the scene
        if let Some(clouds) = self.clouds.as_mut() {
            clouds.draw(device, queue, &mut pass, camera, camera_offset, self.clock, scene_depth);
        }
        drop(pass);
        self.mask_dust_live = dust_live;
        self.mask_input = Some((bind, camera_offset));
    }

    /// The pieces into the upscalers' reactive mask (they write no motion vectors).
    pub fn draw_mask(&mut self, encoder: &mut wgpu::CommandEncoder, mask: &wgpu::TextureView, camera: &wgpu::BindGroup) {
        let Some((bind, offset)) = self.mask_input.take() else { return };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("wgr_debris_mask"),
            color_attachments: &[Some(wgpu::RenderPassColorAttachment {
                view: mask,
                depth_slice: None,
                resolve_target: None,
                ops: wgpu::Operations { load: wgpu::LoadOp::Load, store: wgpu::StoreOp::Store },
            })],
            depth_stencil_attachment: None,
            timestamp_writes: None,
            occlusion_query_set: None,
            multiview_mask: None,
        });
        pass.set_pipeline(&self.mask);
        pass.set_bind_group(0, camera, &[offset]);
        pass.set_bind_group(1, &bind, &[]);
        pass.draw(0..24, 0..self.slots);
        if spark_vis() {
            pass.set_pipeline(&self.mask_streak);
            pass.draw(0..6, 0..self.slots);
        }
        if self.mask_dust_live {
            pass.set_pipeline(&self.mask_dust);
            pass.draw(0..6, self.slots..self.slots + self.dust_slots);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rifle_burst() -> DebrisBurst {
        DebrisBurst {
            pos_count: [100.0, 5.0, 200.0, 20.0],
            normal_speed: [0.0, 0.0, -1.0, 6.0],
            dir_spread: [0.0, 0.0, 1.0, 0.5],
            color_size: [0.6, 0.55, 0.5, 0.02],
            material: [1.0, 0.6, 0.0, 0.3],
            extra: [0.02, 1.0, 0.0, 0.0],
        }
    }

    #[test]
    fn abi_sizes() {
        assert_eq!(std::mem::size_of::<DebrisParams>(), 80); // (P0-4: + e)
        assert_eq!(std::mem::size_of::<DebrisBurst>(), 96);
        assert_eq!(std::mem::size_of::<Piece>() as u64, PIECE_STRIDE);
    }

    #[test]
    fn expansion_is_deterministic_and_leaves_the_wall() {
        let b = rifle_burst();
        let (mut a, mut c) = (Vec::new(), Vec::new());
        expand(&b, 40.0, 1000, &mut a);
        expand(&b, 40.0, 1000, &mut c);
        assert_eq!(a.len(), 20);
        assert_eq!(bytemuck::cast_slice::<Piece, u8>(&a), bytemuck::cast_slice::<Piece, u8>(&c));
        for p in &a {
            // every piece starts in front of the wall and moves away from it
            assert!(p.pos[2] < 200.0, "piece behind the wall: {:?}", p.pos);
            assert!(p.vel[2] < 0.0, "piece flies into the wall: {:?}", p.vel);
            assert!(p.look[3] <= 0.02 + 1e-6 && p.look[3] > 0.0);
        }
    }

    #[test]
    fn budget_is_respected() {
        let mut b = rifle_burst();
        b.pos_count[3] = 5000.0;
        let mut out = Vec::new();
        expand(&b, 40.0, 300, &mut out);
        assert_eq!(out.len(), 300);
    }

    #[test]
    fn lumps_are_all_of_a_size() {
        // IMPACT-004: a negative size is a burst of lumps, none smaller than about half the largest
        let mut b = rifle_burst();
        b.pos_count[3] = 200.0;
        b.color_size[3] = -0.04;
        let mut out = Vec::new();
        expand(&b, 40.0, 5000, &mut out);
        assert_eq!(out.len(), 200);
        assert!(out.iter().all(|p| p.look[3] > 0.019 && p.look[3] <= 0.04));
    }

    #[test]
    fn most_pieces_are_small() {
        let mut b = rifle_burst();
        b.pos_count[3] = 2000.0;
        let mut out = Vec::new();
        expand(&b, 40.0, 5000, &mut out);
        let small = out.iter().filter(|p| p.look[3] < 0.01).count();
        assert!(small * 2 > out.len(), "{small} of {} below 1 cm", out.len());
    }

    fn break_burst() -> DebrisBurst {
        // P6: a piece of a pillar leaving at 4 m/s out of the face (+x), 10 splinters, sparks asked for
        DebrisBurst {
            pos_count: [10.0, 1.5, 20.0, 10.0],
            normal_speed: [1.0, 0.0, 0.0, 4.0],
            dir_spread: [1.0, 0.0, 0.0, -30.0f32.to_radians()],
            color_size: [0.42, 0.42, 0.41, 0.02],
            material: [1.4, 0.6, 0.5, 0.3],
            extra: [0.05, 1.0, 0.0, 1.0],
        }
    }

    #[test]
    fn break_burst_inherits_the_pieces_flight_and_keeps_its_speeds() {
        let fr = Fracture::default();
        let mut seen_sparks = 0;
        let mut seen_bursts = 0;
        for k in 0..64 {
            let mut b = break_burst();
            b.pos_count[0] += k as f32 * 0.37;
            let mut out = Vec::new();
            expand_with(&b, 40.0, 1000, &fr, &mut out);
            let sparks = out.iter().filter(|p| p.state[0] == 3.0).count();
            let splinters = out.len() - sparks;
            assert_eq!(splinters, 10, "the splinters asked for, sparks on top");
            assert!(sparks == 0 || (4..=6).contains(&sparks), "{sparks} sparks");
            seen_sparks += usize::from(sparks > 0);
            seen_bursts += 1;
            for p in &out {
                let v = (p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]).sqrt();
                assert!(v >= 0.3 - 1e-4 && v <= 12.0 + 1e-4, "speed {v}");
                // 0.65 x 4 m/s along +x plus at most 6 m/s within 30 degrees of +x: always forward
                assert!(p.vel[0] > 0.0, "splinter against the piece's flight: {:?}", p.vel);
                if p.state[0] == 3.0 {
                    assert!(p.vel[3] <= fr.spark_life + 1e-4, "break spark burns {} s", p.vel[3]);
                }
            }
        }
        // p 0.8: most bursts strike sparks, not all
        assert!(seen_sparks > seen_bursts / 2 && seen_sparks < seen_bursts, "{seen_sparks} of {seen_bursts}");
        // a piece at rest: the splinters scatter about the break's normal at the push's speed
        let mut b = break_burst();
        b.normal_speed[3] = 0.0;
        let mut out = Vec::new();
        expand_with(&b, 40.0, 1000, &fr, &mut out);
        assert!(out.iter().all(|p| p.vel[0] > 0.0));
        // switched off: nothing; the budget holds
        let off = Fracture { on: false, ..fr };
        let mut none = Vec::new();
        expand_with(&break_burst(), 40.0, 1000, &off, &mut none);
        assert!(none.is_empty());
        let mut capped = Vec::new();
        expand_with(&break_burst(), 40.0, 3, &fr, &mut capped);
        assert_eq!(capped.len(), 3);
        // an ordinary impact is not touched by the break path
        let (mut a, mut c) = (Vec::new(), Vec::new());
        expand(&rifle_burst(), 40.0, 1000, &mut a);
        expand_with(&rifle_burst(), 40.0, 1000, &Fracture { on: false, inherit: 0.0, ..fr }, &mut c);
        assert_eq!(bytemuck::cast_slice::<Piece, u8>(&a), bytemuck::cast_slice::<Piece, u8>(&c));
    }

    #[test]
    fn dust_bush_leaves_the_wall_and_scales_with_the_round() {
        let mut b = rifle_burst();
        let mut none = Vec::new();
        expand_dust(&b, 1000, false, &mut none);
        assert!(none.is_empty(), "no dust asked for, none made");
        b.extra[2] = 2.0;
        let (mut rifle, mut again) = (Vec::new(), Vec::new());
        expand_dust(&b, 1000, false, &mut rifle);
        expand_dust(&b, 1000, false, &mut again);
        assert_eq!(bytemuck::cast_slice::<Piece, u8>(&rifle), bytemuck::cast_slice::<Piece, u8>(&again));
        assert!((50..=80).contains(&rifle.len()), "{} balls for a rifle round", rifle.len());
        for p in &rifle {
            assert_eq!(p.state[0], 2.0);
            assert!(p.vel[2] < 0.0 && p.pos[2] < 200.0, "dust into the wall: {:?} {:?}", p.pos, p.vel);
            // the air stops the fastest ball within the bush's reach (v / drag), well under a metre
            let v = (p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]).sqrt();
            assert!(v / p.shape[1] < 0.75, "ball flies {} m", v / p.shape[1]);
            assert!(p.vel[3] >= 2.0 && p.vel[3] <= 6.0);
        }
        // a grenade's bush reaches further with bigger balls; far away there are fewer balls
        b.extra[2] = 7.0;
        let mut blast = Vec::new();
        expand_dust(&b, 1000, false, &mut blast);
        assert!(blast[0].rot[3] > rifle[0].rot[3] * 1.5 && blast.len() > rifle.len());
        // its streamers reach metres out, and still never into the wall
        let far_out = blast.iter().map(|p| (p.vel[0] * p.vel[0] + p.vel[1] * p.vel[1] + p.vel[2] * p.vel[2]).sqrt() / p.shape[1]).fold(0.0f32, f32::max);
        // (ROCKET-002: the ropes fly a little longer, to droop -- up to about five metres)
        // (ROCKET-008: the ropes only with WGR_DUST_BLAST_ROPES=1; without them the bush alone stays within metres)
        if blast_ropes() {
            assert!(far_out > 1.5 && far_out < 5.5, "streamers reach {far_out} m");
        } else {
            assert!(far_out < 1.5, "no ropes, yet the bush reaches {far_out} m");
        }
        assert!(blast.iter().all(|p| p.vel[2] < 0.0), "a streamer into the wall");
        b.extra[2] = 2.0;
        b.extra[3] = 0.2;
        let mut far = Vec::new();
        expand_dust(&b, 1000, false, &mut far);
        assert!(far.len() * 2 < rifle.len(), "{} far against {}", far.len(), rifle.len());
        // and the budget holds
        let mut capped = Vec::new();
        expand_dust(&b, 5, false, &mut capped);
        assert_eq!(capped.len(), 5);
    }

    #[test]
    fn the_shader_composes_and_validates() {
        let mut composer = crate::shaders::build_composer();
        let module = composer
            .make_naga_module(naga_oil::compose::NagaModuleDescriptor {
                source: include_str!("debris.wgsl"),
                file_path: "debris/debris.wgsl",
                shader_defs: crate::shaders::shader_defs(),
                ..Default::default()
            })
            .unwrap_or_else(|e| panic!("debris.wgsl: {}", e.emit_to_string(&composer)));
        let info = naga::valid::Validator::new(naga::valid::ValidationFlags::all(), naga::valid::Capabilities::all())
            .validate(&module)
            .expect("debris.wgsl validates");
        // r71 (2026-11-21): vs_streak read the scene depth and the fog in the vertex stage, which the
        // layouts do not bind there -- the pipeline was invalid and every frame came out black. A vertex
        // entry point may use only the frame block (group 0 binding 0), the params and the pieces.
        for (i, ep) in module.entry_points.iter().enumerate() {
            if ep.stage != naga::ShaderStage::Vertex {
                continue;
            }
            let ep_info = info.get_entry_point(i);
            for (handle, var) in module.global_variables.iter() {
                if ep_info[handle].is_empty() {
                    continue;
                }
                if let Some(b) = &var.binding {
                    let allowed = (b.group == 0 && b.binding == 0) || (b.group == 1 && (b.binding == 0 || b.binding == 1));
                    assert!(allowed, "{} uses group {} binding {} in the vertex stage", ep.name, b.group, b.binding);
                }
            }
        }
    }
}
