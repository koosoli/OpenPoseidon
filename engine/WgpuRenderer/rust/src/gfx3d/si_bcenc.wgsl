// FAR-FOREST-SI impostor atlases, block compression (WGR_SI_BC). A WGSL port of SmartImposter's
// bcenc.comp (SamG-Coder/SmartImposter, MIT, @8aefbfd), rewritten: one thread per 4x4 block,
// four outputs in one dispatch.
//   albedo  rgba8 (sqrt albedo, AO)              -> BC3  (colour = albedo, alpha = AO)
//   normal  nd.xy (octahedral, [-1,1])           -> BC5  (x*0.5+0.5, y*0.5+0.5)
//   depth   nd.z (height [-1,1]), nd.w coverage  -> BC5  (z*0.5+0.5, coverage)
//   vis     rgba8 (a, spread, b.y, b.z)          -> BC3  (colour = yzw, alpha = x)
// Texels with zero coverage are left out of the endpoint fit so silhouette blocks keep their
// precision (their values are never visible: coverage 0 means "no surface"). Output rows are padded
// to row_blocks blocks (a multiple of 16: copy_buffer_to_texture wants 256-byte rows).

struct Params {
    blocks: vec2<u32>,
    row_blocks: u32,
    offset: u32,
};

@group(0) @binding(0) var<uniform> params: Params;
@group(0) @binding(1) var src_a: texture_2d<f32>;
@group(0) @binding(2) var src_b: texture_2d<f32>;
@group(0) @binding(3) var src_c: texture_2d<f32>;
@group(0) @binding(4) var<storage, read_write> out_albedo: array<vec4<u32>>;
@group(0) @binding(5) var<storage, read_write> out_normal: array<vec4<u32>>;
@group(0) @binding(6) var<storage, read_write> out_depth: array<vec4<u32>>;
@group(0) @binding(7) var<storage, read_write> out_vis: array<vec4<u32>>;

fn put_index(w: ptr<function, vec2<u32>>, bit: u32, idx: u32) {
    // a 3-bit index at bit position `bit` of a 64-bit value held as two words
    if (bit >= 32u) {
        (*w).y = (*w).y | (idx << (bit - 32u));
    } else {
        (*w).x = (*w).x | (idx << bit);
        if (bit > 29u) {
            (*w).y = (*w).y | (idx >> (32u - bit));
        }
    }
}

// BC4 / BC3-alpha block, 8-value mode.
fn bc4(v: array<f32, 16>, valid: array<bool, 16>) -> vec2<u32> {
    var mn = 1.0;
    var mx = 0.0;
    var any_valid = false;
    for (var i = 0u; i < 16u; i++) {
        if (valid[i]) {
            mn = min(mn, v[i]);
            mx = max(mx, v[i]);
            any_valid = true;
        }
    }
    if (!any_valid) {
        mn = 0.0;
        mx = 0.0;
    }
    var e0 = u32(round(clamp(mx, 0.0, 1.0) * 255.0));
    var e1 = u32(round(clamp(mn, 0.0, 1.0) * 255.0));
    if (e0 == e1) {
        if (e0 < 255u) {
            e0 += 1u;
        } else {
            e1 -= 1u;
        }
    }
    let f0 = f32(e0) / 255.0;
    let f1 = f32(e1) / 255.0;
    var w = vec2<u32>(e0 | (e1 << 8u), 0u);
    for (var i = 0u; i < 16u; i++) {
        let t = clamp((v[i] - f1) / (f0 - f1), 0.0, 1.0) * 7.0;
        let p = u32(round(t)); // 0 = e1 .. 7 = e0
        var idx = 8u - p;
        if (p == 7u) {
            idx = 0u;
        } else if (p == 0u) {
            idx = 1u;
        }
        put_index(&w, 16u + 3u * i, idx);
    }
    return w;
}

fn pack565(c: vec3<f32>) -> u32 {
    let q = vec3<u32>(round(clamp(c, vec3<f32>(0.0), vec3<f32>(1.0)) * vec3<f32>(31.0, 63.0, 31.0)));
    return (q.x << 11u) | (q.y << 5u) | q.z;
}
fn unpack565(p: u32) -> vec3<f32> {
    return vec3<f32>(f32((p >> 11u) & 31u) / 31.0, f32((p >> 5u) & 63u) / 63.0, f32(p & 31u) / 31.0);
}

// BC1 colour block in 4-colour mode (inside BC3 the endpoint order does not select a mode). Endpoints
// from the principal axis of the valid texels (power iteration on the covariance), clamped to their
// extent along it and inset by 1/16, then each texel to its nearest palette entry.
fn bc1(c: array<vec3<f32>, 16>, valid: array<bool, 16>) -> vec2<u32> {
    var mn = vec3<f32>(1.0);
    var mx = vec3<f32>(0.0);
    var mean = vec3<f32>(0.0);
    var n = 0.0;
    for (var i = 0u; i < 16u; i++) {
        if (valid[i]) {
            mn = min(mn, c[i]);
            mx = max(mx, c[i]);
            mean += c[i];
            n += 1.0;
        }
    }
    if (n < 0.5) {
        mn = vec3<f32>(0.0);
        mx = vec3<f32>(0.0);
    } else {
        mean = mean / n;
    }
    // principal axis
    var axis = mx - mn;
    if (n > 1.5) {
        var cov_a = vec3<f32>(0.0);
        var cov_b = vec3<f32>(0.0); // xx xy xz / yy yz zz as two vec3
        var xx = 0.0; var xy = 0.0; var xz = 0.0; var yy = 0.0; var yz = 0.0; var zz = 0.0;
        for (var i = 0u; i < 16u; i++) {
            if (valid[i]) {
                let d = c[i] - mean;
                xx += d.x * d.x; xy += d.x * d.y; xz += d.x * d.z;
                yy += d.y * d.y; yz += d.y * d.z; zz += d.z * d.z;
            }
        }
        cov_a = vec3<f32>(xx, xy, xz);
        cov_b = vec3<f32>(yy, yz, zz);
        var v = axis;
        if (dot(v, v) < 1e-12) {
            v = vec3<f32>(1.0, 1.0, 1.0);
        }
        for (var k = 0; k < 4; k++) {
            v = vec3<f32>(
                dot(cov_a, v),
                cov_a.y * v.x + cov_b.x * v.y + cov_b.y * v.z,
                cov_a.z * v.x + cov_b.y * v.y + cov_b.z * v.z,
            );
            let l = length(v);
            if (l < 1e-12) {
                break;
            }
            v = v / l;
        }
        if (dot(v, v) > 0.5) {
            axis = v;
        }
    }
    var lo = 1e9;
    var hi = -1e9;
    for (var i = 0u; i < 16u; i++) {
        if (valid[i]) {
            let t = dot(c[i] - mean, axis);
            lo = min(lo, t);
            hi = max(hi, t);
        }
    }
    var p_hi = mx;
    var p_lo = mn;
    if (n > 0.5 && dot(axis, axis) > 1e-12) {
        p_hi = clamp(mean + axis * hi, vec3<f32>(0.0), vec3<f32>(1.0));
        p_lo = clamp(mean + axis * lo, vec3<f32>(0.0), vec3<f32>(1.0));
    }
    let inset = (p_hi - p_lo) / 16.0;
    let ea = pack565(p_hi - inset);
    let eb = pack565(p_lo + inset);
    let q0 = unpack565(ea);
    let q1 = unpack565(eb);
    var pal = array<vec3<f32>, 4>(q0, q1, (2.0 * q0 + q1) / 3.0, (q0 + 2.0 * q1) / 3.0);
    var idx = 0u;
    for (var i = 0u; i < 16u; i++) {
        var best = 0u;
        var bd = 1e9;
        for (var k = 0u; k < 4u; k++) {
            let d = c[i] - pal[k];
            let dd = dot(d, d);
            if (dd < bd) {
                bd = dd;
                best = k;
            }
        }
        idx |= best << (2u * i);
    }
    return vec2<u32>(ea | (eb << 16u), idx);
}

@compute @workgroup_size(8, 8)
fn cs_encode(@builtin(global_invocation_id) gid: vec3<u32>) {
    if (gid.x >= params.blocks.x || gid.y >= params.blocks.y) {
        return;
    }
    let dims = vec2<i32>(textureDimensions(src_a));
    let base = vec2<i32>(gid.xy) * 4;
    var col_a: array<vec3<f32>, 16>;
    var ao: array<f32, 16>;
    var nx: array<f32, 16>;
    var ny: array<f32, 16>;
    var dz: array<f32, 16>;
    var cv: array<f32, 16>;
    var col_v: array<vec3<f32>, 16>;
    var va: array<f32, 16>;
    var valid: array<bool, 16>;
    var all16: array<bool, 16>;
    for (var i = 0u; i < 16u; i++) {
        // texels past the level's edge repeat the edge texel (a level can be smaller than its block)
        let p = min(base + vec2<i32>(i32(i & 3u), i32(i >> 2u)), dims - vec2<i32>(1));
        let a = textureLoad(src_a, p, 0);
        let b = textureLoad(src_b, p, 0);
        let v = textureLoad(src_c, p, 0);
        col_a[i] = a.rgb;
        ao[i] = a.a;
        nx[i] = b.x * 0.5 + 0.5;
        ny[i] = b.y * 0.5 + 0.5;
        dz[i] = clamp(b.z * 0.5 + 0.5, 0.0, 1.0);
        cv[i] = b.w;
        col_v[i] = v.yzw;
        va[i] = v.x;
        valid[i] = b.w > 0.0;
        all16[i] = true;
    }
    let slot = params.offset + gid.y * params.row_blocks + gid.x;
    let a_alpha = bc4(ao, valid);
    let a_col = bc1(col_a, valid);
    out_albedo[slot] = vec4<u32>(a_alpha, a_col);
    out_normal[slot] = vec4<u32>(bc4(nx, valid), bc4(ny, valid));
    // coverage keeps its zeros: fit it over all texels
    out_depth[slot] = vec4<u32>(bc4(dz, valid), bc4(cv, all16));
    let v_alpha = bc4(va, all16);
    let v_col = bc1(col_v, all16);
    out_vis[slot] = vec4<u32>(v_alpha, v_col);
}
