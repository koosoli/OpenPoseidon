//! Trees and bushes, grown from a [`Species`] description.
//!
//! A plant is a trunk that carries levels of branches, each level spiralling around its parent at
//! the golden angle as real shoots do, and the last level carries leaves. Every stem is a tube of
//! its own, starting inside its parent as branches do in production tree models. That keeps each
//! one a separate piece, which the cluster builder can thin out with distance like a leaf.
//!
//! The crown's outline comes from how long the trunk's branches are at each height, which is how
//! species differ most at a glance: a rounded oak, a narrow birch, a wide bush. Conifers carry
//! their branches in whorls, rings of several at one height, rather than in a spiral.
//!
//! Each species names its [`Bark`] and [`LeafKind`], which decide both the textures to use and
//! the outline each leaf is built with.

#[allow(unused_imports)]
use crate::detmath::DetMath as _;
use super::bark::BARK_REPEAT;
use super::leaf::{LeafKind, LEAF_VARIANTS};
pub use super::species::{Crown, Leaves, Level, Species};
use super::Rng;
use crate::field::smoothstep;
use glam::{Quat, Vec2, Vec3};
use solstice_builder::{Mesh, Vertex};
use std::f32::consts::TAU;

/// The golden angle, at which successive shoots spiral around a stem.
const GOLDEN_ANGLE: f32 = 2.399_963;

/// A grown plant: wood and leaves, which take different materials.
pub struct Plant {
    pub wood: Mesh,
    pub leaves: Mesh,
    /// The youngest shoots, for a species whose [`Species::twigs`] are another colour than its
    /// bark. Empty otherwise. (Upstream Solstice `Plant::twigs`, tree.rs:204-212.)
    pub twigs: Mesh,
    pub branches: Vec<Branch>,
}

/// The actual growth hierarchy and vertex ownership before any mesh simplification.
pub struct Branch {
    pub parent: Option<usize>,
    pub points: Vec<Vec3>,
    pub radii: Vec<f32>,
    /// Vertices in `Plant::wood`, or in `Plant::twigs` when `twig` is set.
    pub wood_vertices: std::ops::Range<usize>,
    pub leaf_vertices: std::ops::Range<usize>,
    /// The stem is one of the youngest shoots, in `Plant::twigs`.
    pub twig: bool,
}

/// A stem as a curve: points along it, the radius at each, and the direction it grows there.
struct Stem {
    points: Vec<Vec3>,
    radii: Vec<f32>,
    length: f32,
}

impl Stem {
    /// Point, direction and radius at `t` of the way along.
    fn at(&self, t: f32) -> (Vec3, Vec3, f32) {
        let segments = self.points.len() - 1;
        let x = (t.clamp(0.0, 1.0) * segments as f32).min(segments as f32 - 1.0e-4);
        let i = x as usize;
        let f = x - i as f32;
        let point = self.points[i].lerp(self.points[i + 1], f);
        let direction = (self.points[i + 1] - self.points[i]).normalize_or(Vec3::Y);
        let radius = self.radii[i] + (self.radii[i + 1] - self.radii[i]) * f;
        (point, direction, radius)
    }
}

/// How finely a stem is divided along its length, in metres: about three of its widths, so that
/// bends stay smooth, but never so fine that twigs cost more than the leaves they carry.
fn ring_spacing(radius: f32, length: f32) -> f32 {
    (radius * 6.0).clamp(0.12, 0.6).min(length / 2.0)
}

/// Grows one stem by marching along it, turning a little at each step.
#[allow(clippy::too_many_arguments)]
fn grow(
    rng: &mut Rng,
    start: Vec3,
    direction: Vec3,
    length: f32,
    radius: f32,
    tip_radius: f32,
    level: &Level,
) -> Stem {
    let step = if level.reach > 0.0 { 0.3_f32.min(length / 2.0) } else { ring_spacing(radius, length) };
    let segments = ((length / step).ceil() as usize).max(2);
    let step = length / segments as f32;
    let mut points = vec![start];
    let mut radii = vec![radius];
    let mut direction = direction.normalize();
    let mut point = start;
    let mut grown = 0.0;
    for i in 1..=segments {
        let t = i as f32 / segments as f32;
        let wander = Vec3::new(rng.signed(), rng.signed() * 0.5, rng.signed()) * level.gnarl;
        direction = (direction
            + (wander + Vec3::Y * level.upturn - Vec3::Y * level.droop * t * 2.0) * step)
            .normalize();
        point += direction * step;
        if level.reach > 0.0 && point.y < 0.12 && i > 2 { break; }
        grown += step;
        points.push(point);
        radii.push(radius + (tip_radius - radius) * t.d_powf(0.8));
    }
    Stem {
        points,
        radii,
        length: grown,
    }
}

impl Species {
    /// Grows one plant. Different seeds give different plants of the same species.
    pub fn grow(&self, seed: u32) -> Plant {
        self.grow_with_juvenile_foliage(seed, 0.0)
    }

    /// Optionally retain leaves on developing nonterminal shoots, including the young leader.
    /// A strength of zero reproduces the upstream mature plant exactly.
    pub fn grow_with_juvenile_foliage(&self, seed: u32, strength: f32) -> Plant {
        let mut rng = Rng::new(seed, 7);
        let trunk_level = Level {
            upturn: 0.02,
            gnarl: self.trunk_gnarl,
            ..Level::default()
        };
        let lean = Vec3::new(rng.signed(), 0.0, rng.signed()) * 0.05;
        let trunk = grow(
            &mut rng,
            Vec3::ZERO - Vec3::Y * self.trunk_radius,
            Vec3::Y + lean,
            self.height + self.trunk_radius,
            self.trunk_radius,
            self.trunk_radius * 0.25,
            &trunk_level,
        );

        let mut stems = vec![trunk];
        let mut parents = vec![None];
        let mut generation = vec![0usize];
        for (depth, level) in self.levels.iter().enumerate() {
            let mut next = Vec::new();
            for &parent_index in &generation {
                let parent_length = stems[parent_index].length;
                let span = level.span.1 - level.span.0;
                let count = (parent_length * span * level.per_metre).round().max(1.0) as usize;
                let mut positions = shoot_positions(level, count, &mut rng);
                // Solstice's specimen trees continue their branch tips with near-straight
                // shoots (upstream tree.rs:151-156). Grove's other library species keep their
                // shape unless their species text says `terminal on`.
                let has_terminal = self.terminal.unwrap_or(matches!(self.leaves.kind, LeafKind::Willow | LeafKind::Oak))
                    && depth > 0 && level.span.1 >= 0.95 && level.whorl == 0;
                if has_terminal { positions.push((0.985, rng.range(0.0, TAU))); }
                let terminal_index = positions.len().saturating_sub(1);
                for (index, (t, spin)) in positions.into_iter().enumerate() {
                    let (point, along, parent_radius) = stems[parent_index].at(t);
                    let mut side = perpendicular(along, spin);
                    if level.flatten > 0.0 {
                        side = flatten_side(side, along, level.flatten, spray_hash(seed, parent_index as u32, index as u32));
                    }
                    let along_span = ((t - level.span.0) / span.max(1.0e-6)).clamp(0.0, 1.0);
                    let angle = if has_terminal && index == terminal_index {
                        rng.range(4.0, 16.0)
                    } else {
                        level.angle.0 + (level.angle.1 - level.angle.0) * along_span
                            + rng.signed() * 10.0
                    };
                    let angle = angle.to_radians();
                    let direction = along * angle.d_cos() + side * angle.d_sin();
                    let mut length = parent_length * level.length * rng.range(0.75, 1.2);
                    if depth == 0 {
                        length *= self.crown.envelope(along_span);
                    } else {
                        length *= 1.0 - level.taper * along_span;
                    }
                    if level.reach > 0.0 {
                        let drop = point.y - level.reach * rng.range(0.55, 1.6);
                        length = length.min(drop.max(0.25));
                    }
                    if length < 0.03 {
                        continue;
                    }
                    let radius = (parent_radius * level.radius).max(0.003);
                    let stem = grow(
                        &mut rng,
                        point,
                        direction,
                        length,
                        radius,
                        (radius * 0.2).max(0.0015),
                        level,
                    );
                    next.push(stems.len());
                    stems.push(stem);
                    parents.push(Some(parent_index));
                }
            }
            generation = next;
        }

        let mut wood = Mesh::default();
        let mut twigs = Mesh::default();
        let twig_radius = self.twigs.map_or(0.0, |(below, _)| below);
        // GROVE-LOOK2 round 6: leaf clumps with gaps (Leaves::clump), decided before the wood so a pruned
        // bare shoot (round 7, Leaves::clump_prune) grows no tube either.
        let bare = clump_gaps(&stems, &generation, &self.leaves, seed);
        let prune = self.leaves.clump_prune > 0.5;
        let mut bare = bare;
        if prune {
            // a limb all of whose shoots went bare is a bare stick too: prune it with them (children come after
            // their parent in `stems`, so one backward pass carries it down to the first leafy ancestor)
            let mut kids = vec![0usize; stems.len()];
            let mut bare_kids = vec![0usize; stems.len()];
            for index in (1..stems.len()).rev() {
                if kids[index] > 0 && kids[index] == bare_kids[index] { bare[index] = true; }
                if let Some(p) = parents[index] {
                    kids[p] += 1;
                    if bare[index] { bare_kids[p] += 1; }
                }
            }
        }
        let mut branches = Vec::with_capacity(stems.len());
        for (index, stem) in stems.iter().enumerate() {
            let flare = if index == 0 { self.root_flare } else { 0.0 };
            let twig = stem.radii[0] < twig_radius;
            let mesh = if twig { &mut twigs } else { &mut wood };
            let start = mesh.vertices.len();
            if prune && bare[index] {
                // grown into a scratch mesh and dropped, so the random stream (and every other stem) is unchanged
                add_tube(&mut Mesh::default(), stem, flare, &mut rng);
            } else {
                add_tube(mesh, stem, flare, &mut rng);
            }
            branches.push(Branch { parent: parents[index], points: stem.points.clone(), radii: stem.radii.clone(), wood_vertices: start..mesh.vertices.len(), leaf_vertices: 0..0, twig });
        }

        let crown_center = crown_center(&stems, &generation);
        // GROVE-LOOK2 round 6: leaf clumps with gaps (Leaves::clump). The leafy shoots whose middle lies where a
        // crown-space noise field is lowest stay bare; the kept ones carry their leaves, so the leaf area is
        // the same but grows in clumps with sky between them (sun flecks under a closed canopy, holes and a
        // darker interior in a crown seen from outside). `bare` is decided above, with the wood.
        let mut clumped = self.leaves;
        if self.leaves.clump > 0.0 {
            let kept = generation.iter().filter(|&&i| !bare[i]).count().max(1);
            let full = generation.len() as f32 / kept as f32;
            clumped.per_metre *= 1.0 + (full - 1.0) * self.leaves.clump_keep;
        }
        let mut leaves = Mesh::default();
        for &index in &generation {
            let start = leaves.vertices.len();
            if bare[index] {
                branches[index].leaf_vertices = start..start;
                continue;
            }
            add_leaves(
                &mut leaves,
                &stems[index],
                &clumped,
                crown_center,
                spray_hash(seed, parents[index].unwrap_or(index) as u32, 0x5eed),
                &mut rng,
            );
            branches[index].leaf_vertices = start..leaves.vertices.len();
        }
        if strength > 0.0 {
            let strength = strength.clamp(0.0, 1.0);
            let mut terminal = vec![false; stems.len()];
            for &index in &generation { terminal[index] = true; }
            for index in 0..stems.len() {
                if terminal[index] || (index == 0 && self.leaves.kind == LeafKind::Needles) { continue; }
                // Stably phase in developing shoots rather than placing leaves abruptly on
                // every older branch when maturity moves just below 100%.
                let mut h = (index as u32).wrapping_mul(0x9e3779b1) ^ seed ^ 0x85ebca6b;
                h ^= h >> 16; h = h.wrapping_mul(0x7feb352d); h ^= h >> 15;
                if (h as f32 / u32::MAX as f32) >= strength || bare[index] { continue; }
                let mut young_leaves = self.leaves;
                young_leaves.per_metre *= 0.22;
                let start = leaves.vertices.len();
                add_leaves(&mut leaves, &stems[index], &young_leaves, crown_center, spray_hash(seed, index as u32, 0x5eed), &mut rng);
                branches[index].leaf_vertices = start..leaves.vertices.len();
            }
        }
        Plant { wood, leaves, twigs, branches }
    }
}

/// GROVE-LOOK2 round 6: which stems stay bare for `leaves.clump` (indexed like `stems`; all false when off).
/// A 2-octave Perlin field over the stem's middle (feature size `clump_size` m); the lowest `clump` share of
/// the leafy shoots, ranked by it, is left bare, so exactly that share opens whatever the field's spread.
fn clump_gaps(stems: &[Stem], leafy: &[usize], leaves: &Leaves, seed: u32) -> Vec<bool> {
    let mut bare = vec![false; stems.len()];
    if leaves.clump <= 0.0 || leafy.len() < 4 {
        return bare;
    }
    let field = |p: Vec3| {
        let q = Vec3::new(p.x, p.y / leaves.clump_vertical, p.z) / leaves.clump_size;
        crate::noise::perlin(q, seed ^ 0x6c75_6d70, None) + 0.5 * crate::noise::perlin(q * 2.03, seed ^ 0x6761_7073, None)
    };
    let mut ranked: Vec<(f32, usize)> = leafy.iter().map(|&i| (field(stems[i].at(0.6).0), i)).collect();
    ranked.sort_by(|a, b| a.0.total_cmp(&b.0));
    let drop = ((leafy.len() as f32) * leaves.clump).round() as usize;
    for &(_, i) in ranked.iter().take(drop) {
        bare[i] = true;
    }
    bare
}

/// OpenPoseidon GROVE-FROM-MEGAPLANTS: a stable hash for per-spray decisions that must not touch the random
/// stream (so every key at 0 grows the same plant, byte for byte).
fn spray_hash(seed: u32, a: u32, b: u32) -> u32 {
    let mut h = seed ^ a.wrapping_mul(0x9e37_79b1) ^ b.wrapping_mul(0x85eb_ca6b);
    h ^= h >> 16;
    h = h.wrapping_mul(0x7feb_352d);
    h ^= h >> 15;
    h = h.wrapping_mul(0x846c_a68b);
    h ^ (h >> 16)
}

/// OpenPoseidon GROVE-FROM-MEGAPLANTS S1 (`level flatten=`): turns a shoot's direction round its parent (`side`,
/// perpendicular to `along`) towards the nearer of the parent's two horizontal sides, by `flatten`, with a
/// +-15 degree stagger from `hash` (Megaplants Stagger 0.27). Upright parents keep the spiral: the weight fades
/// out between 45 and 60 degrees above the horizontal.
fn flatten_side(side: Vec3, along: Vec3, flatten: f32, hash: u32) -> Vec3 {
    let across = along.cross(Vec3::Y);
    let horizontal = across.length();
    let weight = flatten * smoothstep(0.5, 0.71, horizontal);
    if weight <= 0.0 {
        return side;
    }
    let across = across / horizontal;
    let target = if side.dot(across) >= 0.0 { across } else { -across };
    let stagger = ((hash & 0xffff) as f32 / 65535.0 * 2.0 - 1.0) * 15f32.to_radians();
    let target = Quat::from_axis_angle(along, stagger) * target;
    let angle = side.cross(target).dot(along).d_atan2(side.dot(target));
    (Quat::from_axis_angle(along, angle * weight) * side).normalize()
}

/// Where shoots leave their parent: `(fraction along it, angle around it)` for each of `count`.
fn shoot_positions(level: &Level, count: usize, rng: &mut Rng) -> Vec<(f32, f32)> {
    let span = level.span.1 - level.span.0;
    let mut positions = Vec::with_capacity(count);
    if level.whorl > 0 {
        // Rings of shoots at one height, each ring turned against the last.
        let per_ring = level.whorl as usize;
        let rings = count.div_ceil(per_ring).max(1);
        for ring in 0..rings {
            let t = level.span.0 + span * (ring as f32 + rng.range(0.35, 0.65)) / rings as f32;
            let start = rng.range(0.0, TAU);
            for k in 0..per_ring {
                let spin = start + (k as f32 + rng.signed() * 0.15) / per_ring as f32 * TAU;
                positions.push((t + rng.signed() * 0.004, spin));
            }
        }
    } else {
        let mut spin = rng.range(0.0, TAU);
        for k in 0..count {
            spin += GOLDEN_ANGLE;
            positions.push((
                level.span.0 + span * (k as f32 + rng.range(0.2, 0.8)) / count as f32,
                spin,
            ));
        }
    }
    positions
}

/// A unit vector perpendicular to `axis`, turned `angle` around it.
fn perpendicular(axis: Vec3, angle: f32) -> Vec3 {
    let reference = if axis.y.abs() < 0.9 { Vec3::Y } else { Vec3::X };
    let first = axis.cross(reference).normalize();
    Quat::from_axis_angle(axis, angle) * first
}

/// The middle of where the leaves are.
fn crown_center(stems: &[Stem], leafy: &[usize]) -> Vec3 {
    let mut sum = Vec3::ZERO;
    let mut count = 0.0;
    for &index in leafy {
        for &p in &stems[index].points {
            sum += p;
            count += 1.0;
        }
    }
    if count > 0.0 {
        sum / count
    } else {
        Vec3::ZERO
    }
}

/// A stem's surface: rings of vertices along its curve, closing to a point at its tip.
fn add_tube(mesh: &mut Mesh, stem: &Stem, root_flare: f32, rng: &mut Rng) {
    // Thick stems need more sides to show a round silhouette and gentle irregularity.
    let sides = (((stem.radii[0] * TAU / 0.035) as usize).clamp(3, 16)
        + ((stem.radii[0] - 0.09).max(0.0) * 60.0) as usize).min(40);
    let thick = smoothstep(0.06, 0.2, stem.radii[0]);
    // Bark wraps a whole number of times, so its seam matches.
    let around = (stem.radii[0] * TAU / BARK_REPEAT).round().max(1.0) * BARK_REPEAT;
    let lobes = rng.range(0.0, TAU);
    let base = mesh.vertices.len() as u32;

    // Frames carried along the curve without twisting.
    let mut normal = perpendicular((stem.points[1] - stem.points[0]).normalize_or(Vec3::Y), 0.0);
    let mut distance = 0.0;
    let rings = stem.points.len();
    for i in 0..rings {
        let tangent = if i + 1 < rings {
            (stem.points[i + 1] - stem.points[i]).normalize_or(Vec3::Y)
        } else {
            (stem.points[i] - stem.points[i - 1]).normalize_or(Vec3::Y)
        };
        if i > 0 {
            distance += stem.points[i].distance(stem.points[i - 1]);
        }
        normal = (normal - tangent * normal.dot(tangent)).normalize_or(perpendicular(tangent, 0.0));
        let binormal = tangent.cross(normal);
        let tip = i + 1 == rings;
        // The trunk spreads into buttresses where it meets the ground.
        let height = stem.points[i].y;
        let flare = root_flare * (1.0 - smoothstep(0.0, 1.2, height)).powi(2);
        for j in 0..=sides {
            let theta = j as f32 / sides as f32 * TAU;
            let buttress = 1.0 + flare * (0.6 + 0.4 * (theta * 5.0 + lobes).d_cos());
            let outward = normal * theta.d_cos() + binormal * theta.d_sin();
            // Sample on a circle so the texture seam also closes geometrically. Derive
            // the offsets from the existing stem seed, preserving subsequent growth RNG.
            let lump = if thick > 0.0 {
                let (c, s) = (theta.d_cos(), theta.d_sin());
                let broad = Vec3::new(c * 1.3, distance * 0.9 + lobes * 13.7, s * 1.3);
                let fine = Vec3::new(c * 3.1, distance * 2.6 + lobes * 29.1, s * 3.1);
                1.0 + thick * (0.075 * crate::noise::fbm(broad, 3, 97)
                    + 0.03 * crate::noise::fbm(fine, 2, 98))
            } else { 1.0 };
            let radius = if tip { 0.0 } else { stem.radii[i] * buttress * lump };
            mesh.vertices.push(Vertex {
                position: stem.points[i] + outward * radius,
                normal: outward,
                uv: Vec2::new(j as f32 / sides as f32 * around, distance),
            });
        }
    }
    // Follow the actual irregular surface when lighting a thick stem. Compute a smooth
    // finite-difference normal at both UV seam copies, using the same wrapped neighbours.
    if thick > 0.0 {
        let row = sides + 1;
        let offset = base as usize;
        let mut normals = Vec::with_capacity(rings * row);
        for i in 0..rings {
            for j in 0..=sides {
                let k = j % sides;
                let prev = (k + sides - 1) % sides;
                let next = (k + 1) % sides;
                let pos = |r: usize, c: usize| mesh.vertices[offset + r * row + c].position;
                let across = pos(i, next) - pos(i, prev);
                let along = pos((i + 1).min(rings - 1), k) - pos(i.saturating_sub(1), k);
                let outward = mesh.vertices[offset + i * row + j].normal;
                let candidate = across.cross(along).normalize_or(outward);
                normals.push(if candidate.dot(outward) < 0.0 { -candidate } else { candidate });
            }
        }
        for (vertex, normal) in mesh.vertices[offset..offset + rings * row].iter_mut().zip(normals) {
            vertex.normal = normal;
        }
    }
    let row = sides as u32 + 1;
    for i in 0..rings as u32 - 1 {
        for j in 0..sides as u32 {
            let a = base + i * row + j;
            let (b, c, d) = (a + 1, a + row + 1, a + row);
            mesh.indices.extend_from_slice(&[a, b, c, a, c, d]);
        }
    }
}

/// Leaves along a stem, alternating around it, with a few at its tip.
fn add_leaves(mesh: &mut Mesh, stem: &Stem, leaves: &Leaves, crown: Vec3, spray: u32, rng: &mut Rng) {
    let count = (stem.length * leaves.per_metre).round().max(1.0) as usize;
    let total: f32 = leaves.variants.iter().sum();
    let pick_variant = |mut pick: f32| {
        let mut variant = 0;
        while variant + 1 < LEAF_VARIANTS as usize && pick >= leaves.variants[variant] {
            pick -= leaves.variants[variant];
            variant += 1;
        }
        variant
    };
    // GROVE-FROM-MEGAPLANTS S4: the spray's own variant (a hash, not the random stream)
    let spray_variant = pick_variant((spray >> 8) as f32 / 16_777_216.0 * total);
    let mut spin = rng.range(0.0, TAU);
    for k in 0..count {
        // Mostly towards the tip, where the newest growth is.
        let t = 0.25 + 0.75 * ((k as f32 + rng.unit()) / count as f32).d_powf(0.7);
        let (point, along, radius) = stem.at(t);
        spin += GOLDEN_ANGLE;
        let mut side = perpendicular(along, spin);
        if leaves.face_up > 0.0 {
            // GROVE-FROM-MEGAPLANTS S1: leaves to the shoot's two horizontal sides, lying in the spray
            side = flatten_side(side, along, leaves.face_up, spray_hash(spray, k as u32, 0x1eaf));
        }
        let out = (along * leaves.lean + side).normalize();
        let length = rng.range(leaves.length.0, leaves.length.1);
        let mut variant = pick_variant(rng.unit() * total);
        if leaves.variant_by_shoot > 0.0
            && ((spray_hash(spray, k as u32, 0xc010) & 0xffff) as f32 / 65536.0) < leaves.variant_by_shoot
        {
            variant = spray_variant;
        }
        // Leaves turn their faces to the sky, give or take.
        let roll = rng.signed() * (0.6 + (0.26 - 0.6) * leaves.face_up);
        add_leaf(
            mesh,
            point + side * radius,
            out,
            length,
            leaves,
            roll,
            variant as u32,
            crown,
        );
    }
}

/// Angle between a needle and its shoot.
const NEEDLE_ANGLE: f32 = 0.95;
/// Distance between fans of needles along each side of a shoot, in metres.
const NEEDLE_SPACING: f32 = 0.03;

/// A shoot's needles, splayed out either side of it in a flat spray, as on a fir. Each triangle
/// is a fan of several needles: as wide as the spacing where it leaves the shoot, so the fans
/// cover the shoot between them, and drawn to a point. The atlas draws the needles in each
/// fan. Fans are separate pieces, so the cluster builder thins them with distance and widens
/// the ones it keeps, like any other leaf.
#[allow(clippy::too_many_arguments)]
fn add_needle_spray(
    mesh: &mut Mesh,
    base: Vec3,
    axis: Vec3,
    length: f32,
    leaves: &Leaves,
    roll: f32,
    variant: u32,
    crown: Vec3,
) {
    let up_ish = (Vec3::Y - axis * axis.dot(Vec3::Y)).normalize_or(perpendicular(axis, 0.0));
    let face = Quat::from_axis_angle(axis, roll) * up_ish;
    let side = axis.cross(face).normalize();
    let curl = |s: f32| -face * (s * s * length * leaves.kind.curl());
    let lit = |at: Vec3| {
        let out = (at - crown).normalize_or(face);
        (face * (1.0 - leaves.crown_normals) + out * leaves.crown_normals).normalize()
    };
    let u = |across: f32| (variant as f32 + 0.5 + across * 0.47) / LEAF_VARIANTS as f32;
    let per_side = ((length / NEEDLE_SPACING).round() as usize).max(2);
    for i in 0..per_side {
        let s = (i as f32 + 0.5) / per_side as f32;
        let root = base + axis * (s * length) + curl(s);
        // Needles shorten towards the shoot's tip, where they are newest.
        let needle = length * leaves.width * (1.0 - 0.45 * s);
        for sign in [1.0, -1.0] {
            // Alternate sides are offset half a spacing, as needles spiral round a real shoot.
            let root = root + axis * (sign * 0.25 * NEEDLE_SPACING);
            let direction = (axis * NEEDLE_ANGLE.d_cos() + side * (sign * NEEDLE_ANGLE.d_sin())
                - face * 0.12)
                .normalize();
            let tip = root + direction * needle;
            let first = mesh.vertices.len() as u32;
            let half = NEEDLE_SPACING * 0.5;
            for (position, across, v) in [
                (root - axis * half, -sign, 0.0),
                (root + axis * half, sign, 0.0),
                (tip, 0.0, 1.0),
            ] {
                mesh.vertices.push(Vertex {
                    position,
                    normal: lit(position),
                    uv: Vec2::new(u(across), v),
                });
            }
            // Counter-clockwise seen from the face, whichever side the needle is on.
            if sign > 0.0 {
                mesh.indices
                    .extend_from_slice(&[first, first + 2, first + 1]);
            } else {
                mesh.indices
                    .extend_from_slice(&[first, first + 1, first + 2]);
            }
        }
    }
}

/// One leaf: a stalk point, two rows folded along the midrib, and a tip, curling down a little.
#[allow(clippy::too_many_arguments)]
fn add_leaf(
    mesh: &mut Mesh,
    base: Vec3,
    axis: Vec3,
    length: f32,
    leaves: &Leaves,
    roll: f32,
    variant: u32,
    crown: Vec3,
) {
    let kind = leaves.kind;
    let crown_normals = leaves.crown_normals;
    if kind == LeafKind::Needles {
        add_needle_spray(mesh, base, axis, length, leaves, roll, variant, crown);
        return;
    }
    let up_ish = (Vec3::Y - axis * axis.dot(Vec3::Y)).normalize_or(perpendicular(axis, 0.0));
    let face = Quat::from_axis_angle(axis, roll) * up_ish;
    let side = axis.cross(face).normalize();
    let width = length * leaves.width;
    let half_width = |s: f32| width * kind.half_width(s);
    let curl = |s: f32| -face * (s * s * length * kind.curl());
    let u = |across: f32| (variant as f32 + 0.5 + across * 0.47) / LEAF_VARIANTS as f32;
    let lit = |n: Vec3, at: Vec3| {
        let out = (at - crown).normalize_or(n);
        (n * (1.0 - crown_normals) + out * crown_normals).normalize()
    };

    let first = mesh.vertices.len() as u32;
    mesh.vertices.push(Vertex {
        position: base,
        normal: lit(face, base),
        uv: Vec2::new(u(0.0), 0.0),
    });
    let rows = kind.rows();
    for &s in rows {
        let center = base + axis * (s * length) + curl(s);
        let half = half_width(s);
        let fold = face * (half * kind.fold());
        for (across, offset, tilt) in [
            (-1.0, -side * half, side),
            (0.0, -fold, Vec3::ZERO),
            (1.0, side * half, -side),
        ] {
            let position = center + offset;
            let normal = (face + tilt * 0.35).normalize();
            mesh.vertices.push(Vertex {
                position,
                normal: lit(normal, position),
                uv: Vec2::new(u(across * half / (width * 0.5)), s),
            });
        }
    }
    let tip = base + axis * length + curl(1.0);
    mesh.vertices.push(Vertex {
        position: tip,
        normal: lit(face, tip),
        uv: Vec2::new(u(0.0), 1.0),
    });

    // Counter-clockwise seen from the face: the stalk's two triangles, two pairs between each
    // row and the next, and the tip's two.
    let stalk = first;
    let row = |k: u32| (first + 1 + k * 3, first + 2 + k * 3, first + 3 + k * 3);
    let count = rows.len() as u32;
    let point = first + 1 + count * 3;
    let (l0, c0, r0) = row(0);
    mesh.indices
        .extend_from_slice(&[stalk, c0, l0, stalk, r0, c0]);
    for k in 0..count - 1 {
        let (l0, c0, r0) = row(k);
        let (l1, c1, r1) = row(k + 1);
        mesh.indices
            .extend_from_slice(&[l0, c0, c1, l0, c1, l1, c0, r0, r1, c0, r1, c1]);
    }
    let (l1, c1, r1) = row(count - 1);
    mesh.indices
        .extend_from_slice(&[l1, c1, point, c1, r1, point]);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn bounds(mesh: &Mesh) -> (Vec3, Vec3) {
        mesh.vertices
            .iter()
            .fold((Vec3::MAX, Vec3::MIN), |(lo, hi), v| {
                (lo.min(v.position), hi.max(v.position))
            })
    }

    #[test]
    fn a_broadleaf_tree_has_the_shape_and_size_asked_for() {
        let species = Species::oak();
        let plant = species.grow(0);
        let (lo, hi) = bounds(&plant.wood);
        assert!(
            hi.y > species.height * 0.9 && hi.y < species.height * 1.4,
            "top at {}",
            hi.y
        );
        // A rounded crown is wide, but narrower than it is tall.
        let spread = (hi.x - lo.x).max(hi.z - lo.z);
        assert!(
            spread > species.height * 0.35 && spread < species.height * 1.3,
            "spread {spread}"
        );
        let leaves = plant.leaves.triangle_count() / 8;
        assert!((8_000..60_000).contains(&leaves), "{leaves} leaves");
        let wood = plant.wood.triangle_count();
        assert!(wood < 120_000, "{wood} wood triangles");
    }

    #[test]
    fn surfaces_face_the_way_their_triangles_wind() {
        let plant = Species::oak().grow(1);
        for mesh in [&plant.wood, &plant.leaves] {
            let mut wrong = 0;
            let mut total = 0;
            for triangle in mesh.indices.chunks_exact(3) {
                let [a, b, c] = [0, 1, 2].map(|i| mesh.vertices[triangle[i] as usize]);
                let face = (b.position - a.position).cross(c.position - a.position);
                if face.length() < 1.0e-12 {
                    continue;
                }
                total += 1;
                if face.dot(a.normal + b.normal + c.normal) <= 0.0 {
                    wrong += 1;
                }
            }
            assert!(
                wrong * 100 < total,
                "{wrong} of {total} triangles face against their normals"
            );
        }
    }

    #[test]
    fn the_same_seed_grows_the_same_plant() {
        let species = Species::bush();
        assert_eq!(
            species.grow(3).leaves.vertices,
            species.grow(3).leaves.vertices
        );
        assert_ne!(
            species.grow(3).leaves.vertices,
            species.grow(4).leaves.vertices
        );
    }

    #[test]
    fn every_species_grows_to_its_height_within_budget() {
        for name in Species::names() {
            let species = Species::by_name(name).unwrap();
            let plant = species.grow(0);
            let (lo, hi) = bounds(&plant.wood);
            let spread = (hi.x - lo.x).max(hi.z - lo.z);
            let leaves = plant.leaves.triangle_count();
            let wood = plant.wood.triangle_count();
            println!(
                "{name}: top {:.1} m, spread {spread:.1} m, {leaves} leaf and {wood} wood triangles",
                hi.y
            );
            assert!(hi.y > species.height * 0.85, "{name} top at {}", hi.y);
            assert!(
                leaves > 16_000 && leaves < 700_000,
                "{name}: {leaves} leaf triangles"
            );
            assert!(wood < 150_000, "{name}: {wood} wood triangles");
        }
        assert!(Species::by_name("baobab").is_none());
    }

    #[test]
    fn a_fir_is_a_narrow_cone_and_a_birch_is_slimmer_than_an_oak() {
        let shape = |species: Species| {
            let plant = species.grow(2);
            let (lo, hi) = bounds(&plant.leaves);
            let width = (hi.x - lo.x).max(hi.z - lo.z);
            // Width of the crown in its top third against its bottom third.
            let third = |from: f32, to: f32| {
                let (mut a, mut b) = (f32::MAX, f32::MIN);
                for v in &plant.leaves.vertices {
                    let y = (v.position.y - lo.y) / (hi.y - lo.y);
                    if y >= from && y < to {
                        a = a.min(v.position.x);
                        b = b.max(v.position.x);
                    }
                }
                b - a
            };
            (width / hi.y, third(0.67, 1.0) / third(0.0, 0.33))
        };
        let (fir_ratio, fir_taper) = shape(Species::fir());
        let (birch_ratio, _) = shape(Species::birch());
        let (oak_ratio, _) = shape(Species::oak());
        assert!(fir_taper < 0.6, "fir tapers to {fir_taper}");
        assert!(fir_ratio < 0.7, "fir is {fir_ratio} as wide as tall");
        assert!(
            birch_ratio < oak_ratio,
            "birch {birch_ratio}, oak {oak_ratio}"
        );
    }
}
