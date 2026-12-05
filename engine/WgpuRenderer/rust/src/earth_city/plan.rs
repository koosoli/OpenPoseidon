// SPDX-License-Identifier: GPL-3.0-or-later
// Portions ported from SmartImposter (c) 2026 SamG-Coder, MIT; see THIRD_PARTY_NOTICES.md (section 1.11).
//
// EARTH-CITIES: the street plan of a procedural town on the Whole World ground, after SmartImposter PR 12
// (`src/globe/city.rs`, `src/city.rs`, commit 1a6861b): a grid of streets every BX x BY m whose lines are moved
// by a hash of their number, every 6th / 5th one an arterial (22 m kerb to kerb with sidewalks, the others
// 14 m), the blocks between them zoned and cut into lots. Every decision is an integer hash of the block and lot
// numbers, so any part of the engine can work out the same town with no shared state, and the ground shader
// (gfx3d shader3d.wgsl `ec_*`, under EARTH_CITIES) draws the same streets. KEEP THE TWO IN STEP.
//
// What is ours, not SmartImposter's: PR 12 lays its plan on one hand-made city (Miami: a list of downtown cores,
// a spiral turn round its river, hand-placed avenues). Here the plan covers every town on Earth. The plane is
// the web-mercator square of a REGION (1024 zoom-19 tiles, ~78 km at the equator) scaled to metres at its middle
// row, so the shader works out plan coordinates from the zoom-19 position it already has (exact in f32: an
// integer tile and a small fraction); the hashes take the region's number, so neighbouring regions differ. Where
// a town is and how dense comes from ESA WorldCover (the mask, mod.rs), not from cores: density by the share
// of built-up land round a block, at two scales.
#![allow(dead_code)]

/// Street lines every BX m (the north-south streets, x = i BX) and BY m (east-west).
pub const BX: f64 = 128.0;
pub const BY: f64 = 104.0;
/// Arterials: every 6th north-south street, every 5th east-west one.
pub const ART_X: i64 = 6;
pub const ART_Y: i64 = 5;
/// A region's side in zoom-19 tiles.
pub const REGION_TILES: f64 = 1024.0;
/// Zoom-19 tiles round the world.
pub const Z19: f64 = 524288.0;
/// The equator's length (m), web mercator's.
pub const CIRCUMFERENCE: f64 = 40_075_016.685_578_5;
/// Fixed-point steps of the plan's inverse warp (the shader's ec_to_plan the same).
pub const WARP_STEPS: usize = 5;

/// Half the width of a street (kerb to kerb plus sidewalks), and its sidewalk.
pub fn half_width(arterial: bool) -> f64 {
    if arterial { 11.0 } else { 7.0 }
}
pub fn sidewalk(arterial: bool) -> f64 {
    if arterial { 4.0 } else { 3.0 }
}

/// The plan's integer hash (SmartImposter globe.rchit cHash).
pub fn ihash(mut x: u32) -> u32 {
    x ^= x >> 16;
    x = x.wrapping_mul(0x7feb_352d);
    x ^= x >> 15;
    x = x.wrapping_mul(0x846c_a68b);
    x ^ (x >> 16)
}

/// A region of the plan: its numbers, the zoom-19 tile of its middle and metres per zoom-19 tile there.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Region {
    pub rx: i32,
    pub ry: i32,
    /// ihash of the region's numbers: mixed into every block hash
    pub key: u32,
    pub mid19: [f64; 2],
    pub metres: f64,
}

impl Region {
    pub fn new(rx: i32, ry: i32) -> Self {
        let key = ihash((rx as u32).wrapping_mul(0x27d4_eb2f) ^ ihash(ry as u32));
        let mid19 = [(rx as f64 + 0.5) * REGION_TILES, (ry as f64 + 0.5) * REGION_TILES];
        Region { rx, ry, key, mid19, metres: metres_per_tile(mid19[1]) }
    }
    /// The region a zoom-19 position is in.
    pub fn at(p19: [f64; 2]) -> Self {
        Region::new((p19[0] / REGION_TILES).floor() as i32, (p19[1] / REGION_TILES).floor() as i32)
    }
    /// Zoom-19 position -> the region's plane (m, x east, y north; the city's plane before the warp).
    pub fn to_plane(&self, p19: [f64; 2]) -> (f64, f64) {
        ((p19[0] - self.mid19[0]) * self.metres, -(p19[1] - self.mid19[1]) * self.metres)
    }
    pub fn to_z19(&self, x: f64, y: f64) -> [f64; 2] {
        [self.mid19[0] + x / self.metres, self.mid19[1] - y / self.metres]
    }
    /// Hash of block (i, j) and a salt (SmartImposter's `bh`, with the region's key).
    pub fn bh(&self, i: i64, j: i64, salt: u32) -> u32 {
        ihash(
            (i as i32 as u32).wrapping_mul(0x9E37_79B1)
                ^ ihash((j as i32 as u32).wrapping_add(salt.wrapping_mul(0x85EB_CA6B)))
                ^ self.key,
        )
    }
    /// ... as a number in [0, 1).
    pub fn bu(&self, i: i64, j: i64, salt: u32) -> f64 {
        (self.bh(i, j, salt) >> 8) as f64 / 16_777_216.0
    }
    /// The street lines: every BX / BY m, each moved by up to +-12 / +-10 m (blocks of different sizes).
    pub fn line_x(&self, i: i64) -> f64 {
        i as f64 * BX + (self.bu(i, 0, 40) - 0.5) * 24.0
    }
    pub fn line_y(&self, j: i64) -> f64 {
        j as f64 * BY + (self.bu(0, j, 41) - 0.5) * 20.0
    }
    /// The block (i, j) a plan point is in.
    pub fn cell(&self, x: f64, y: f64) -> (i64, i64) {
        let mut i = (x / BX).floor() as i64;
        if x < self.line_x(i) {
            i -= 1;
        } else if x >= self.line_x(i + 1) {
            i += 1;
        }
        let mut j = (y / BY).floor() as i64;
        if y < self.line_y(j) {
            j -= 1;
        } else if y >= self.line_y(j + 1) {
            j += 1;
        }
        (i, j)
    }
    /// The inside of block (i, j) (between the sidewalks): x0, y0, width, height.
    pub fn interior(&self, i: i64, j: i64) -> (f64, f64, f64, f64) {
        let x0 = self.line_x(i) + half_width(art_x(i));
        let x1 = self.line_x(i + 1) - half_width(art_x(i + 1));
        let y0 = self.line_y(j) + half_width(art_y(j));
        let y1 = self.line_y(j + 1) - half_width(art_y(j + 1));
        (x0, y0, x1 - x0, y1 - y0)
    }
    /// House lot `l` of `n` on side `row` of block (i, j) whose interior is `w` wide: where it starts along the
    /// block and how wide it is. The lines between lots move up to 18% of a lot either way.
    pub fn house_lot(&self, i: i64, j: i64, row: usize, l: usize, n: usize, w: f64) -> (f64, f64) {
        let lw = w / n as f64;
        let line = |k: usize| {
            k as f64 * lw
                + if k > 0 && k < n { (self.bu(i, j, 7300 + row as u32 * 32 + k as u32) - 0.5) * 0.36 * lw } else { 0.0 }
        };
        (line(l), line(l + 1) - line(l))
    }
    /// A house lot's front yard (m from its street): 4.5 to 9.5 m, lot by lot.
    pub fn front_yard(&self, i: i64, j: i64, lot: u32) -> f64 {
        4.5 + 5.0 * self.bu(i, j, 7400 + lot)
    }
}

pub fn art_x(i: i64) -> bool {
    i.rem_euclid(ART_X) == 0
}
pub fn art_y(j: i64) -> bool {
    j.rem_euclid(ART_Y) == 0
}

/// Metres per zoom-19 tile at a zoom-19 row (web mercator's scale there).
pub fn metres_per_tile(y19: f64) -> f64 {
    let lat = (std::f64::consts::PI * (1.0 - 2.0 * y19 / Z19)).sinh().atan();
    CIRCUMFERENCE * lat.cos() / Z19
}

/// Latitude / longitude (degrees) -> zoom-19 tile coordinates.
pub fn z19(latitude: f64, longitude: f64) -> [f64; 2] {
    let p = latitude.clamp(-85.0511, 85.0511).to_radians();
    [(longitude + 180.0) / 360.0 * Z19, (1.0 - p.tan().asinh() / std::f64::consts::PI) * 0.5 * Z19]
}
pub fn lat_lon(p19: [f64; 2]) -> (f64, f64) {
    let lat = (std::f64::consts::PI * (1.0 - 2.0 * p19[1] / Z19)).sinh().atan().to_degrees();
    (lat, p19[0] / Z19 * 360.0 - 180.0)
}

// ---- the plan bends: a smooth warp from the plan (where the grid is straight) to the region's plane, so the
// streets curve over a few hundred metres and the blocks are never quite square (SmartImposter's `warp` less its
// spiral round Miami's river). The shader's ec_warp is the same.
pub fn warp(x: f64, y: f64) -> (f64, f64) {
    (
        50.0 * (y / 330.0 + 1.3).sin() + 18.0 * (y / 140.0 + x / 500.0 + 0.4).sin(),
        40.0 * (x / 380.0 + 2.1).sin() + 15.0 * (x / 150.0 + y / 520.0 + 2.9).sin(),
    )
}
/// Plan -> the region's plane.
pub fn to_world(x: f64, y: f64) -> (f64, f64) {
    let w = warp(x, y);
    (x + w.0, y + w.1)
}
/// The region's plane -> the plan. Fixed-point steps (q = c - warp(q)), not SmartImposter's Newton's: the warp's
/// slope is under 0.35, so five steps land within ~0.2 m at a quarter of the cost, and the shader does the same
/// five (Newton's with a numerical Jacobian is five warps a step, per pixel).
pub fn to_plan(x: f64, y: f64) -> (f64, f64) {
    let (mut qx, mut qy) = (x, y);
    for _ in 0..WARP_STEPS {
        let w = warp(qx, qy);
        qx = x - w.0;
        qy = y - w.1;
    }
    (qx, qy)
}
/// How much the warp turns the plan's axes at a plan point (rad, from east towards north): buildings turn with
/// their streets.
pub fn twist(x: f64, y: f64) -> f64 {
    let (a1, a0) = (to_world(x + 1.0, y), to_world(x - 1.0, y));
    let (b1, b0) = (to_world(x, y + 1.0), to_world(x, y - 1.0));
    let (j00, j10) = ((a1.0 - a0.0) * 0.5, (a1.1 - a0.1) * 0.5);
    let (j01, j11) = ((b1.0 - b0.0) * 0.5, (b1.1 - b0.1) * 0.5);
    0.5 * (j10.atan2(j00) + (-j01).atan2(j11))
}

// ---- zones and lots

/// What the land cover says round a block (mod.rs CityMask::sample): the share of built-up land over ~600 m and
/// ~3 km, and whether its middle is dry land.
#[derive(Clone, Copy, Debug, Default)]
pub struct Cover {
    pub near: f64,
    pub wide: f64,
    pub land: bool,
}

/// Below this near share there is no town (no streets, no buildings). The shader's EC_TOWN_LO the same.
pub const TOWN_LO: f64 = 0.16;

/// Block zones: 0 houses, 1 shops and walk-ups, 2 apartment and office blocks, 3 towers. SmartImposter zones by a
/// downtown core's strength; with no cores this takes the built-up share at two scales, so a village stays houses
/// however packed its middle is and only a big city's core reaches towers. Arterial frontage lifts some house
/// blocks to shops (SmartImposter's rule).
pub fn zone(r: &Region, i: i64, j: i64, c: Cover) -> u32 {
    let d = c.near + (r.bu(i, j, 1) - 0.5) * 0.12;
    let mut z = if d > 0.9 && c.wide > 0.62 {
        3
    } else if d > 0.72 && c.wide > 0.34 {
        2
    } else if d > 0.5 {
        1
    } else {
        0
    };
    if z == 0 && (art_x(i) || art_x(i + 1) || art_y(j) || art_y(j + 1)) && r.bu(i, j, 6) < 0.6 && c.near > 0.3 {
        z = 1;
    }
    z
}

/// Archetype classes; a variant id is (class << VARIANT_CLASS_SHIFT) | variant within the class.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord, Hash)]
#[repr(u8)]
pub enum Class {
    House = 0,
    LowRise = 1,
    MidRise = 2,
    Tower = 3,
}
/// Bits of an archetype variant id. 12 (brief: at least 10): 4 classes x 1024 variants each.
pub const VARIANT_BITS: u32 = 12;
pub const VARIANT_CLASS_SHIFT: u32 = 10;
pub const VARIANTS_PER_CLASS: u32 = 1 << VARIANT_CLASS_SHIFT;
pub fn variant_id(class: Class, k: u32) -> u16 {
    (((class as u32) << VARIANT_CLASS_SHIFT) | (k & (VARIANTS_PER_CLASS - 1))) as u16
}
pub fn variant_class(id: u16) -> Class {
    match (id as u32) >> VARIANT_CLASS_SHIFT {
        0 => Class::House,
        1 => Class::LowRise,
        2 => Class::MidRise,
        _ => Class::Tower,
    }
}

/// A building's lot: its footprint's middle in the plan (m), half extents along the plan's axes, height (m),
/// the archetype variant, its quarter turn (0..3: which way its front faces) and its block.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Lot {
    pub x: f64,
    pub y: f64,
    pub hx: f64,
    pub hy: f64,
    pub height: f32,
    pub variant: u16,
    pub quarter: u8,
    pub zone: u8,
    pub i: i64,
    pub j: i64,
}

/// House lots: two rows back to back, each lot facing its street, about 21 m wide.
pub const HOUSE_LOT: f64 = 21.0;

/// Is block (i, j) of zone z a surface car park round its buildings (SmartImposter's parking_block)?
pub fn parking_block(r: &Region, z: u32, i: i64, j: i64) -> bool {
    (z == 1 && r.bu(i, j, 8) < 0.08) || (z == 2 && r.bu(i, j, 3) < 0.04)
}

/// The lots of block (i, j) in zone `z`, appended to `out`. `dry(x, y)`: is a plan point built-up dry land (the
/// mask's built-up class there): a lot whose middle is not stays empty, so the real coast, rivers, parks and
/// fields shape the town (SmartImposter: buildings only where the 10 m land cover says built-up and dry).
/// Every choice is a hash of the block and lot: the same lots whoever asks. A simplification of SmartImposter's
/// block_plan, which fits a catalogue of 70-odd modelled archetypes to each lot; here the lot is the building's
/// footprint and the variant id picks its look.
pub fn block_lots(r: &Region, i: i64, j: i64, z: u32, dry: &mut dyn FnMut(f64, f64) -> bool, out: &mut Vec<Lot>) {
    let (x0, y0, w, h) = r.interior(i, j);
    if w < 20.0 || h < 20.0 {
        return;
    }
    let mut push = |lot: Lot, dry: &mut dyn FnMut(f64, f64) -> bool| {
        if dry(lot.x, lot.y) {
            out.push(lot);
        }
    };
    match z {
        0 => {
            // houses in two rows facing their streets: south row the street at y0, north row at y0 + h
            let n = (w / HOUSE_LOT).floor().max(1.0) as usize;
            let depth = h * 0.5;
            for row in 0..2usize {
                for l in 0..n {
                    let lot = (row * n + l) as u32;
                    let (ls, lw) = r.house_lot(i, j, row, l, n, w);
                    if r.bu(i, j, 900 + lot) < 0.08 {
                        continue; // an empty lot, a garden
                    }
                    let front = r.front_yard(i, j, lot);
                    let along = (lw - 6.0).clamp(6.0, 13.0) * (0.8 + 0.2 * r.bu(i, j, 910 + lot));
                    let deep = (8.0 + 6.0 * r.bu(i, j, 920 + lot)).min(depth - front - 3.0);
                    if deep < 5.0 {
                        continue;
                    }
                    // the driveway side (SmartImposter's drive_right) pushes the house to the other
                    let drive_right = r.bu(i, j, 30 + lot) < 0.5;
                    let side = if drive_right { -1.5 } else { 1.5 };
                    let x = x0 + ls + lw * 0.5 + side;
                    let y = if row == 0 { y0 + front + deep * 0.5 } else { y0 + h - front - deep * 0.5 };
                    let storeys = if r.bu(i, j, 930 + lot) < 0.3 { 1.0 } else { 2.0 };
                    push(
                        Lot {
                            x,
                            y,
                            hx: along * 0.5,
                            hy: deep * 0.5,
                            height: (storeys * 3.0 + 2.2) as f32,
                            variant: variant_id(Class::House, r.bh(i, j, 10 + lot)),
                            quarter: if row == 0 { 0 } else { 2 },
                            zone: 0,
                            i,
                            j,
                        },
                        dry,
                    );
                }
            }
        }
        1 => {
            // shops and walk-ups: 2-4 buildings along the block's longer side, set back from car parks
            let park = parking_block(r, 1, i, j);
            let along_x = w >= h;
            let (len, dep) = if along_x { (w, h) } else { (h, w) };
            let n = 2 + (r.bh(i, j, 50) % 3) as usize;
            for row in 0..2usize {
                if park && row == 1 {
                    continue;
                }
                for l in 0..n {
                    let lot = (row * n + l) as u32;
                    let lw = len / n as f64;
                    let bw = lw - 2.0 - 3.0 * r.bu(i, j, 60 + lot);
                    let bd = (dep * 0.5 - 3.0).min(14.0 + 8.0 * r.bu(i, j, 70 + lot));
                    let a = lw * (l as f64 + 0.5);
                    let b = if row == 0 { 1.0 + bd * 0.5 } else { dep - 1.0 - bd * 0.5 };
                    let (x, y, hx, hy) = if along_x { (x0 + a, y0 + b, bw * 0.5, bd * 0.5) } else { (x0 + b, y0 + a, bd * 0.5, bw * 0.5) };
                    let storeys = 1.0 + (r.bh(i, j, 80 + lot) % 4) as f64;
                    let q = if along_x { if row == 0 { 0 } else { 2 } } else if row == 0 { 3 } else { 1 };
                    push(Lot { x, y, hx, hy, height: (storeys * 3.4 + 1.0) as f32, variant: variant_id(Class::LowRise, r.bh(i, j, 90 + lot)), quarter: q, zone: 1, i, j }, dry);
                }
            }
        }
        2 => {
            // apartment and office blocks: one or two slabs or a courtyard ring of four
            let storeys = |s: u32| 4.0 + (r.bh(i, j, s) % 7) as f64;
            if r.bu(i, j, 100) < 0.45 && w > 60.0 && h > 60.0 {
                let t = 13.0 + 4.0 * r.bu(i, j, 101);
                let s = storeys(102);
                let ring = [
                    (x0 + w * 0.5, y0 + 2.0 + t * 0.5, w * 0.5 - 2.0, t * 0.5, 0u8),
                    (x0 + w * 0.5, y0 + h - 2.0 - t * 0.5, w * 0.5 - 2.0, t * 0.5, 2),
                    (x0 + 2.0 + t * 0.5, y0 + h * 0.5, t * 0.5, h * 0.5 - 2.0 - t, 3),
                    (x0 + w - 2.0 - t * 0.5, y0 + h * 0.5, t * 0.5, h * 0.5 - 2.0 - t, 1),
                ];
                for (k, (x, y, hx, hy, q)) in ring.into_iter().enumerate() {
                    push(Lot { x, y, hx, hy, height: (s * 3.2) as f32, variant: variant_id(Class::MidRise, r.bh(i, j, 110 + k as u32)), quarter: q, zone: 2, i, j }, dry);
                }
            } else {
                let along_x = w >= h;
                let (len, dep) = if along_x { (w, h) } else { (h, w) };
                let rows = if parking_block(r, 2, i, j) { 1 } else { 2 };
                for row in 0..rows {
                    let bd = (dep * 0.5 - 6.0).clamp(10.0, 18.0);
                    let bl = len - 8.0 - 20.0 * r.bu(i, j, 120 + row as u32);
                    let b = if row == 0 { 4.0 + bd * 0.5 } else { dep - 4.0 - bd * 0.5 };
                    let (x, y, hx, hy) = if along_x { (x0 + len * 0.5, y0 + b, bl * 0.5, bd * 0.5) } else { (x0 + b, y0 + len * 0.5, bd * 0.5, bl * 0.5) };
                    let s = storeys(130 + row as u32);
                    push(Lot { x, y, hx, hy, height: (s * 3.2) as f32, variant: variant_id(Class::MidRise, r.bh(i, j, 140 + row as u32)), quarter: if row == 0 { 0 } else { 2 }, zone: 2, i, j }, dry);
                }
            }
        }
        _ => {
            // towers on plazas: one, or two on a long block, square-ish footprints of 24-40 m
            let two = w.max(h) > 110.0 && r.bu(i, j, 200) < 0.5;
            let n = if two { 2 } else { 1 };
            for k in 0..n {
                let side = (24.0 + 16.0 * r.bu(i, j, 210 + k)).min(w.min(h) - 16.0);
                if side < 16.0 {
                    continue;
                }
                let (x, y) = if !two {
                    (x0 + w * 0.5, y0 + h * 0.5)
                } else if w >= h {
                    (x0 + w * (0.27 + 0.46 * k as f64), y0 + h * 0.5)
                } else {
                    (x0 + w * 0.5, y0 + h * (0.27 + 0.46 * k as f64))
                };
                let storeys = 14.0 + 30.0 * r.bu(i, j, 220 + k).powi(2);
                push(Lot { x, y, hx: side * 0.5, hy: side * (0.4 + 0.15 * r.bu(i, j, 230 + k)), height: (storeys * 3.4) as f32, variant: variant_id(Class::Tower, r.bh(i, j, 240 + k)), quarter: (r.bh(i, j, 250 + k) % 4) as u8, zone: 3, i, j }, dry);
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    // shader3d.wgsl ec_hash must give these too (the constants and shifts are written twice)
    #[test]
    fn hash_is_smartimposters() {
        assert_eq!(ihash(0), 0);
        assert_eq!(ihash(1), 0x6889_90c0);
        assert_eq!(ihash(12345), 0x912e_fcf7);
        // and does not degenerate on neighbouring blocks
        let r = Region::new(270, 172);
        let a: Vec<u32> = (0..8).map(|i| r.bh(i, 0, 40)).collect();
        let mut s = a.clone();
        s.sort();
        s.dedup();
        assert_eq!(s.len(), a.len());
    }

    #[test]
    fn cells_are_between_their_lines() {
        let r = Region::new(270, 172);
        for k in 0..2000 {
            let x = (k as f64 * 37.7) % 9000.0 - 4500.0;
            let y = (k as f64 * 53.1) % 9000.0 - 4500.0;
            let (i, j) = r.cell(x, y);
            assert!(r.line_x(i) <= x && x < r.line_x(i + 1), "x {x} in {i}");
            assert!(r.line_y(j) <= y && y < r.line_y(j + 1), "y {y} in {j}");
        }
    }

    #[test]
    fn the_warp_inverts() {
        for k in 0..400 {
            let x = (k as f64 * 113.3) % 40000.0 - 20000.0;
            let y = (k as f64 * 71.9) % 40000.0 - 20000.0;
            let (wx, wy) = to_world(x, y);
            let (px, py) = to_plan(wx, wy);
            assert!((px - x).abs() < 0.3 && (py - y).abs() < 0.3, "{x},{y} -> {px},{py}");
        }
    }

    #[test]
    fn regions_round_trip() {
        let p = z19(48.137, 11.575); // Munich
        let r = Region::at(p);
        let (x, y) = r.to_plane(p);
        let q = r.to_z19(x, y);
        assert!((q[0] - p[0]).abs() < 1e-9 && (q[1] - p[1]).abs() < 1e-9);
        let (la, lo) = lat_lon(p);
        assert!((la - 48.137).abs() < 1e-9 && (lo - 11.575).abs() < 1e-9);
        // a zoom-19 tile at 48 degrees is ~51 m
        assert!((r.metres - 51.1).abs() < 1.0, "{}", r.metres);
    }

    #[test]
    fn variant_ids_keep_their_class() {
        assert!(VARIANT_BITS >= 10);
        for c in [Class::House, Class::LowRise, Class::MidRise, Class::Tower] {
            for k in [0u32, 1, 1023, 0xFFFF_FFFF] {
                let id = variant_id(c, k);
                assert_eq!(variant_class(id), c);
                assert!((id as u32) < (1 << VARIANT_BITS));
            }
        }
    }

    #[test]
    fn lots_stay_inside_their_block() {
        let r = Region::new(270, 172);
        let mut out = Vec::new();
        for z in 0..4 {
            for i in -20..20 {
                for j in -20..20 {
                    out.clear();
                    block_lots(&r, i, j, z, &mut |_, _| true, &mut out);
                    let (x0, y0, w, h) = r.interior(i, j);
                    for l in &out {
                        assert!(l.x - l.hx >= x0 - 0.01 && l.x + l.hx <= x0 + w + 0.01, "zone {z} block {i},{j}: {l:?}");
                        assert!(l.y - l.hy >= y0 - 0.01 && l.y + l.hy <= y0 + h + 0.01, "zone {z} block {i},{j}: {l:?}");
                        assert!(l.hx > 1.0 && l.hy > 1.0 && l.height > 2.0);
                    }
                    // the same lots whoever asks
                    let mut again = Vec::new();
                    block_lots(&r, i, j, z, &mut |_, _| true, &mut again);
                    assert_eq!(out, again);
                }
            }
        }
    }
}
