#define_import_path canopy_go
// CANOPY-GO: light through a stand of tree crowns nobody resolves, from areas alone.
//
// A forest seen or lit from far enough away that single crowns do not matter is a share of crown and a share
// of ground, each partly in the sun. For crowns standing at random (a Boolean model of spheroids) those shares
// follow from how many crowns a ray crosses on its way out of the stand (Li and Strahler 1992; the kernel form
// of Wanner, Li and Strahler 1995):
//
//   index            crown area seen from straight above per m2 of ground; cover from above = 1 - exp(-index)
//   aspect           crown height over crown width (1 = a ball, 2 = twice as tall as wide)
//   crossings(t)     index * sqrt(1 + (aspect * tan t)^2)      t = the ray's angle from the vertical
//   ground a ray reaches                                       exp(-crossings)
//   ground seen AND in the sun                                 exp(-(crossings(sun) + crossings(view) - overlap))
//
// The overlap term is the part of one crown's shadow that the viewer's own line of sight already hides; it is
// what makes a stand brighter with the sun at the viewer's back (the hotspot).
//
// Source of the idea and of the check against a ray tracer (84 views, three sun heights):
// SamG-Coder/SmartImposter-WebGPU (MIT), canopy-study/REPORT.md and harness/src/techniques/canopy_go.wgsl.
// Rewritten here, no code copied. No bindings: any shader may import it. The CPU mirror and its Monte Carlo
// check are in canopy_go_tests.rs.

const GO_PI: f32 = 3.14159265;

// Canopy cover seen from straight above (0..1) -> crown cover index.
fn go_cover_index(cover: f32) -> f32 {
    return -log(1.0 - clamp(cover, 0.0, 0.999));
}

// Mean number of crowns a ray crosses, for the tangent of its angle from the vertical.
fn go_crossings(index: f32, aspect: f32, tan_zenith: f32) -> f32 {
    let t = aspect * tan_zenith;
    return index * sqrt(1.0 + t * t);
}

// Share of the forest floor the crowns shade [0,1] at a sun height given as sin(elevation). With aspect 1
// this is 1 - (1 - cover)^(1 / sin e), the FOREST-SHADOW-BAND / WW-CANOPY-SUN curve; taller crowns shade
// more of the floor as the sun sinks. The sun height has the same floor (0.15) as that curve.
fn go_floor_shade(cover: f32, aspect: f32, sun_sin: f32) -> f32 {
    let s = clamp(sun_sin, 0.15, 1.0);
    let tan_zenith = sqrt(max(1.0 - s * s, 0.0)) / s;
    return 1.0 - exp(-go_crossings(go_cover_index(cover), aspect, tan_zenith));
}

// Overlap of one crown's sun shadow and view shadow on the ground, in crown areas. ts, tv: tan of the sun's
// and the view's angle from the vertical, already multiplied by the aspect; cos_phi, sin_phi: the azimuth
// between the direction to the sun and the direction to the viewer; lift: height of the crown's centre above
// the ground over half the crown's height (1 = crowns that touch the ground).
fn go_overlap(ts: f32, tv: f32, cos_phi: f32, sin_phi: f32, lift: f32) -> f32 {
    let sec_sum = sqrt(1.0 + ts * ts) + sqrt(1.0 + tv * tv);
    let apart2 = max(ts * ts + tv * tv - 2.0 * ts * tv * cos_phi, 0.0);
    let cross = ts * tv * sin_phi;
    let c = clamp(lift * sqrt(apart2 + cross * cross) / sec_sum, 0.0, 1.0);
    let t = acos(c);
    return (t - sin(t) * c) * sec_sum / GO_PI;
}

// What a pixel over the stand is made of. The three shares add up to 1.
struct GoMix {
    crown: f32,        // crowns, lit or not
    ground_sun: f32,   // ground the viewer sees that the sun reaches too
    ground_shade: f32, // ground the viewer sees in the crowns' shade
}

// tan_sun, tan_view: tan of the angle from the vertical (over sloping ground: measured from the slope's
// normal); cos_phi, sin_phi as in go_overlap.
fn go_mix(index: f32, aspect: f32, lift: f32, tan_sun: f32, tan_view: f32, cos_phi: f32, sin_phi: f32) -> GoMix {
    let ts = aspect * tan_sun;
    let tv = aspect * tan_view;
    let sec_s = sqrt(1.0 + ts * ts);
    let sec_v = sqrt(1.0 + tv * tv);
    let seen = exp(-index * sec_v);
    let both = min(exp(-index * (sec_s + sec_v - go_overlap(ts, tv, cos_phi, sin_phi, lift))), seen);
    var m: GoMix;
    m.crown = 1.0 - seen;
    m.ground_sun = both;
    m.ground_shade = seen - both;
    return m;
}
