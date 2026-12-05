"""OFP-BUILDINGS-V2: shared helpers for the @OP_FabBuildings bakes (bake_building_motif.py): the retail layout of the
brick pier, colour and noise helpers, and our own dirt masks.

    data\tasky_p.pac        red clay roof, beaver-tail tiles, 256 x 256, tiled
    data\2_sloup_cihl_n.pac whitewashed brick pier of the fences (plot_green_cihlsloup ...), 128 x 256, clamped

The layout is a handful of numbers MEASURED from the retail textures (row period and stagger, course height, the
pier's faces from the model's UVs); no retail pixels are read here, so nothing below is derived from Bohemia's data
(docs/licensing/RETAIL-DERIVED-ASSETS.md). The dirt is our own noise, calibrated to the retail dirt's measured coverage
and vertical profile (numbers only). retail_dark_mask() reads a decoded retail texture and is for LOCAL comparison
builds only.

Retail roof: 20 tile rows between x = 17 and 254 (period 11.85), 18 tiles per row along y (period 14.22), stagger half
  a tile; downslope is -x (statek_hl_bud runs u from 0.13 at the ridge to 0.0 at the eave).
Retail pier: two faces, u 0.007..0.495 and 0.504..0.993, 20 courses of 12.8 px from y = 11, a pier of 0.32 m x 2.1 m.
"""

from __future__ import annotations

import numpy as np

LUMA = np.array([0.2126, 0.7152, 0.0722], np.float32)

# --- measured retail layout (retail texture px) -------------------------------------------------------------------
ROOF_PX = 256
ROOF_X0 = 17.0                 # first tile column's end line
ROOF_P = 237.0 / 20.0          # column (row) period along x
ROOF_COLS = 20
ROOF_H = 256.0 / 18.0          # tile period along y
ROOF_OFF = (6.6, 13.8)         # tile centre phase, even / odd column
ROOF_BAND_END = 254.0          # the flat band's straight edge (wraps to x = 17)

PIER_W, PIER_HPX = 128, 256
PIER_FACES = ((0.9, 63.4), (64.5, 127.1))   # u 0.007..0.495, 0.504..0.993
PIER_COURSE0, PIER_COURSE = 11.0, 12.8
PIER_FACE_M, PIER_HEIGHT_M = 0.32, 2.1

# retail palette, measured (sRGB): per-tile mean and its spread / correlation; the band; the pier's tones
ROOF_TILE_MEAN = np.array([135.9, 94.3, 93.0], np.float32)
ROOF_TILE_STD = np.array([16.4, 9.9, 6.8], np.float32)
ROOF_TILE_CORR = np.array([[1.0, 0.94, 0.58], [0.94, 1.0, 0.80], [0.58, 0.80, 1.0]], np.float32)
ROOF_MEAN = np.array([105.9, 71.1, 72.5], np.float32)
ROOF_BAND = np.array([109.1, 81.9, 92.8], np.float32)
PIER_MEAN = np.array([139.0, 136.4, 124.1], np.float32)
PIER_LIME = np.array([170.0, 166.8, 154.8], np.float32)
PIER_MID = np.array([123.9, 121.5, 108.3], np.float32)
PIER_SOOT = np.array([25.0, 24.8, 16.0], np.float32)
# share of retail pier pixels darker than luma 60, by eighth of the height (top -> bottom), and overall
PIER_DARK_PROFILE = np.array([0.164, 0.135, 0.057, 0.079, 0.027, 0.026, 0.012, 0.038], np.float32)


# --- small helpers -------------------------------------------------------------------------------------------------
def srgb_to_lin(c):
    c = np.asarray(c, np.float32)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4).astype(np.float32)


def lin_to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055).astype(np.float32)


def hash01(*keys, seed: int = 0) -> np.ndarray:
    """Deterministic per-cell random in [0,1) from integer arrays (a cheap integer hash, like a shader's)."""
    h = np.uint64(seed * 0x9E3779B1 + 0x85EBCA6B)
    acc = np.full(np.broadcast(*keys).shape, h, np.uint64)
    for i, k in enumerate(keys):
        acc ^= (np.asarray(k).astype(np.int64).astype(np.uint64) + np.uint64(0x7F4A7C15 * (i + 1))) * np.uint64(0x9E3779B97F4A7C15)
        acc ^= acc >> np.uint64(29)
        acc *= np.uint64(0xBF58476D1CE4E5B9)
        acc ^= acc >> np.uint64(32)
    return ((acc >> np.uint64(11)).astype(np.float64) / float(1 << 53)).astype(np.float32)


def fourier_noise(h: int, w: int, lo: float, hi: float, rng, terms: int = 48, aniso=(1.0, 1.0), wrap=True):
    """Sum of cosines with whole-number frequencies (wraps exactly when wrap=True), 0..1. aniso scales the
    frequency along (x, y): aniso=(0.3, 1) makes blobs 3x longer along x."""
    u = (np.arange(w, dtype=np.float32) + 0.5) / w
    v = (np.arange(h, dtype=np.float32) + 0.5) / h
    f = np.zeros((h, w), np.float32)
    for _ in range(terms):
        ang = rng.uniform(0, 2 * np.pi)
        r = rng.uniform(lo, hi)
        fx, fy = r * np.cos(ang) * aniso[0], r * np.sin(ang) * aniso[1]
        if wrap:
            fx, fy = np.round(fx), np.round(fy)
            if fx == 0 and fy == 0:
                continue
        amp = 1.0 / max(np.hypot(fx, fy), 1.0)
        a = 2 * np.pi * fx * u + rng.uniform(0, 2 * np.pi)
        b = 2 * np.pi * fy * v
        # cos(a + b), separable: two outer products instead of a cosine per pixel
        f += amp * (np.outer(np.cos(b), np.cos(a)) - np.outer(np.sin(b), np.sin(a))).astype(np.float32)
    f -= f.min()
    return f / max(f.max(), 1e-6)


def fbm(h, w, base, octaves, rng, aniso=(1.0, 1.0), wrap=True, terms=40):
    out = np.zeros((h, w), np.float32)
    amp, tot = 1.0, 0.0
    for o in range(octaves):
        f = base * (2 ** o)
        out += amp * fourier_noise(h, w, f * 0.7, f * 1.4, rng, terms, aniso, wrap)
        tot += amp
        amp *= 0.55
    return out / tot


def white(h, w, rng):
    return rng.random((h, w), dtype=np.float32)


def blur(a, sigma, wrap=True):
    from scipy.ndimage import gaussian_filter
    if sigma <= 0:
        return a
    mode = "wrap" if wrap else "nearest"
    if a.ndim == 3:
        return np.dstack([gaussian_filter(a[..., i], sigma, mode=mode) for i in range(a.shape[2])])
    return gaussian_filter(a, sigma, mode=mode)


def coverage_threshold(field, share):
    """The value of `field` above which `share` of the pixels lie."""
    return float(np.quantile(field, 1.0 - share))


def normal_from_height(h, depth_px_x, depth_px_y, wrap=True):
    """Tangent normal (x right, y DOWN, z out) from a 0..1 height whose full range is depth_px_* pixels deep."""
    if wrap:
        dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * 0.5
        dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * 0.5
    else:
        dy, dx = np.gradient(h)
    n = np.dstack([-dx * depth_px_x, -dy * depth_px_y, np.ones_like(h)])
    return n / np.linalg.norm(n, axis=2, keepdims=True)


def cavity_ao(h, radii=((3, 2.0), (12, 1.2), (40, 0.6)), wrap=True):
    ao = np.ones_like(h)
    for r, k in radii:
        ao -= k * np.clip(blur(h, r, wrap) - h, 0, None)
    return np.clip(ao, 0.25, 1.0)


def encode_nohq(n, height):
    """The engine's _nohq layout: R = height (object parallax; floor 2/255 so it reads as authored), G = y down,
    B = z, A = x."""
    enc = lambda v: np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    r = np.clip(np.clip(height, 0, 1) * 253.0 + 2.5, 2, 255).astype(np.uint8)
    return np.dstack([r, enc(n[..., 1]), enc(n[..., 2]), enc(n[..., 0])])


def encode_arh(ao, rough, height):
    e = lambda v: np.clip(np.clip(v, 0, 1) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return np.dstack([e(ao), e(rough), e(height), e(height)])


def tone_luma_to(lin, target_srgb, tone):
    """Like tone_to, but only the brightness: the hue the caller chose stays."""
    if tone <= 0:
        return lin
    tgt = float(srgb_to_lin(np.asarray(target_srgb, np.float32) / 255.0) @ LUMA)
    mean = float((lin.reshape(-1, 3) @ LUMA).mean())
    return lin * ((tgt / max(mean, 1e-4)) ** tone)


def retail_dark_mask(path, size, wraps: bool):
    """LOCAL ONLY (Bohemia-derived, APL-SA; never commit or ship its output): the retail texture's own dark dirt
    (pixels well below their neighbourhood and dark overall), upscaled to `size` (w, h)."""
    from PIL import Image
    a = np.asarray(Image.open(path).convert("RGB"), np.float32) / 255.0
    L = a @ LUMA
    local = blur(L, 6, wraps)
    m = np.clip((local - L - 0.06) / 0.18, 0, 1) * np.clip((0.45 - L) / 0.25, 0, 1)
    im = Image.fromarray(np.uint8(m * 255)).resize(size, Image.BICUBIC)
    return blur(np.asarray(im, np.float32) / 255.0, 2.0, wraps)


def tone_to(lin, target_srgb, tone):
    """Grade a linear image's mean toward a retail mean (bake_object_set's `target` / `tone`)."""
    if tone <= 0:
        return lin
    tgt = srgb_to_lin(np.asarray(target_srgb, np.float32) / 255.0)
    mean = lin.reshape(-1, 3).mean(0)
    return lin * ((tgt / np.maximum(mean, 1e-4)) ** tone)


# --- roof layout ---------------------------------------------------------------------------------------------------
def roof_layout(n: int, seed: int = 21, end_depth: float = 0.42, jitter: float = 1.0):
    """Which beaver tail owns every output pixel, and where on it the pixel lies.

    Returns a dict of (n, n) arrays: col (0 = the flat band, 1..20 = tile columns), tile (index along y, -1 for the
    band), s (retail px from the tile's own rounded end, upslope), t (-1..1 across the tile), and gap (0..1, the
    joint between two tiles of a row). Overlap is resolved by order, not by a max blend: a pixel belongs to the
    most-upslope row whose rounded end it lies past (the row above always covers the row below), which is what makes
    the cusps between two rounded ends show the tile underneath.
    """
    scale = n / ROOF_PX
    x = (np.arange(n, dtype=np.float32) + 0.5) / scale
    y = (np.arange(n, dtype=np.float32) + 0.5) / scale
    X, Y = np.meshgrid(x, y)
    # x' = 0 at the band's straight edge; band [0, 19), column c (1..20) end line at 19 + (c-1) * P
    xp = (X - ROOF_BAND_END) % ROOF_PX
    band_w = ROOF_X0 + ROOF_PX - ROOF_BAND_END
    half = ROOF_H * 0.5

    def end_line(c):
        """x' of column c's end edge at every pixel (c may be 0 or 21: the band, straight)."""
        c = np.asarray(c)
        cc = np.clip(c, 1, ROOF_COLS)
        off = np.where((cc - 1) % 2 == 0, ROOF_OFF[0], ROOF_OFF[1])
        k = np.round((Y - off) / ROOF_H)
        t = (Y - (off + k * ROOF_H)) / half
        kk = k.astype(np.int32) % 18
        r1 = hash01(cc, kk, seed=seed)
        r2 = hash01(cc, kk, seed=seed + 1)
        r3 = hash01(cc, kk, seed=seed + 2)
        d = end_depth * half * (1.0 + 0.25 * jitter * (r1 - 0.5))
        tt = np.clip(np.abs(t) * (1.0 + 0.04 * jitter * (r2 - 0.5)), 0, 1)
        e = d * (1.0 - np.sqrt(np.clip(1.0 - tt * tt, 0, 1)))
        # chipped, hand-made edge: a little 1-D wobble along the end, different per tile
        e = e + jitter * 0.18 * (np.sin(Y * 2.9 + r3 * 40.0) * 0.6 + np.sin(Y * 7.3 + r1 * 31.0) * 0.4)
        base = band_w + (cc - 1) * ROOF_P + 0.35 * jitter * (r2 - 0.5)
        line = base + e
        line = np.where(c <= 0, 0.0, line)
        line = np.where(c > ROOF_COLS, float(ROOF_PX), line)
        return line, t, kk

    cb = np.floor((xp - band_w) / ROOF_P).astype(np.int32) + 1  # the column whose straight base is left of x'
    cb = np.clip(cb, 0, ROOF_COLS)
    owner = np.zeros_like(cb)
    best_line = np.zeros_like(xp)
    best_t = np.zeros_like(xp)
    best_k = np.full(cb.shape, -1, np.int32)
    for dc in (-1, 0, 1, 2):
        c = cb + dc
        line, t, kk = end_line(c)
        ok = (c >= 0) & (c <= ROOF_COLS) & (xp >= line) & (c >= owner)
        owner = np.where(ok, c, owner)
        best_line = np.where(ok, line, best_line)
        best_t = np.where(ok, t, best_t)
        best_k = np.where(ok, kk, best_k)
    s = xp - best_line
    # distance to the end of the row above (the shadow line under its rounded ends)
    up_line, _, _ = end_line(owner + 1)
    d_up = np.clip(up_line - xp, 0, None)
    band = owner == 0
    best_k = np.where(band, -1, best_k)
    best_t = np.where(band, 0.0, best_t)
    gap_w = 0.33 / half  # a ~0.33 px joint (about 1 cm) between two tiles of a row
    gap = np.clip((np.abs(best_t) - (1.0 - gap_w)) / gap_w, 0, 1)
    gap = np.where(band, 0.0, gap)
    return {"col": owner, "tile": best_k, "s": s.astype(np.float32), "t": best_t.astype(np.float32),
            "gap": gap.astype(np.float32), "d_up": d_up.astype(np.float32), "X": X, "Y": Y, "scale": scale}


def roof_tile_colours(lay, seed: int, spread: float = 1.0, keys=None):
    """Per-tile clay colour (linear) drawn from the retail per-tile distribution (mean, spread, correlation).
    keys: (row, tile) id arrays to use instead of the layout's own (variant A passes the scan's tiles)."""
    col, tile = keys if keys is not None else (lay["col"], np.maximum(lay["tile"], 0))
    z = np.stack([hash01(col, tile, seed=seed + i) for i in range(3)], -1)
    # uniform -> roughly normal (sum of the three is overkill; Box-Muller on two hashes per channel)
    z2 = np.stack([hash01(col, tile, seed=seed + 10 + i) for i in range(3)], -1)
    g = np.sqrt(-2 * np.log(np.clip(z, 1e-6, 1))) * np.cos(2 * np.pi * z2)
    g = np.clip(g, -2.2, 2.2)
    chol = np.linalg.cholesky(ROOF_TILE_CORR)
    srgb = ROOF_TILE_MEAN + spread * (g @ chol.T) * ROOF_TILE_STD
    lin = srgb_to_lin(np.clip(srgb, 0, 255) / 255.0)
    band = col == 0
    lin = np.where(band[..., None], srgb_to_lin(ROOF_BAND / 255.0)[None, None, :] * 1.08, lin)
    return lin.astype(np.float32)


def roof_weathering(n: int, lay, seed: int):
    """Our own dirt / lichen overlay for the roof (both variants): masks in 0..1.

    dirt  -- broad darker patches (the retail's purple-dark tiles: ~1 tile in 5) plus runoff streaks along the slope
    grime -- soot in the shadow line just below every rounded end, and in the joints
    lichen-- sparse crust spots, more where the dirt is
    """
    rng = np.random.default_rng(seed)
    broad = fbm(n, n, 2.0, 4, rng)
    streak = fbm(n, n, 3.0, 3, rng, aniso=(0.25, 1.6))   # long along x = downslope
    dirt = np.clip((0.6 * broad + 0.4 * streak - 0.52) * 3.0, 0, 1)
    # per-tile: a fifth of the tiles darker (the retail's dark tiles), more inside dirty patches
    keys = lay.get("keys", (lay["col"], np.maximum(lay["tile"], 0)))
    tile_r = hash01(keys[0], keys[1], seed=seed + 5)
    dark_tile = (tile_r < 0.12 + 0.25 * dirt).astype(np.float32) * (lay["col"] > 0)
    s = lay["s"]
    d_up = lay["d_up"]
    shadow = np.clip(1.0 - d_up / 3.2, 0, 1) ** 0.9                     # the soot line under the row above's ends
    drip = np.clip(1.0 - d_up / 4.0, 0, 1)                              # dirt washed down onto the tile below
    grime = np.clip(1.0 * shadow + 0.2 * drip + lay["gap"], 0, 1)
    # lichen: crusty clusters of small dots, in a few zones, more where it is dirty
    dots = white(n, n, rng)
    dots = blur((dots > 0.985).astype(np.float32), 1.3)
    cluster = fbm(n, n, 28.0, 2, rng, terms=64)
    lichen_zone = fbm(n, n, 3.0, 3, rng)
    lichen = np.clip(dots * 3.0, 0, 1) * np.clip((cluster - 0.55) * 6.0, 0, 1) * np.clip((lichen_zone + 0.4 * dirt - 0.5) * 4.0, 0, 1)
    lichen = np.clip(lichen + 0.5 * blur(lichen, 2.0), 0, 1)
    lichen *= (lay["col"] > 0)
    return {"dirt": dirt.astype(np.float32), "dark_tile": dark_tile, "grime": grime.astype(np.float32),
            "lichen": lichen.astype(np.float32), "streak": streak}


def apply_roof_weathering(lin, w, strength=1.0):
    """Dirt toward the retail's dark purple-brown, lichen crust grey-yellow, grime nearly black-red (the joints)."""
    dirt_col = srgb_to_lin(np.array([74, 48, 40], np.float32) / 255.0)
    grime_col = srgb_to_lin(np.array([36, 21, 17], np.float32) / 255.0)
    lichen_col = srgb_to_lin(np.array([150, 146, 112], np.float32) / 255.0)
    d = strength * np.clip(0.55 * w["dirt"] + 0.6 * w["dark_tile"], 0, 0.85)[..., None]
    out = lin * (1 - d) + (lin * 0.35 + dirt_col * 0.65) * d
    g = strength * 0.82 * w["grime"][..., None]
    out = out * (1 - g) + grime_col * g
    li = strength * 0.8 * w["lichen"][..., None]
    out = out * (1 - li) + lichen_col * li
    return out


# --- pier layout ---------------------------------------------------------------------------------------------------
def pier_layout(w: int, h: int, seed: int = 31, jitter: float = 1.0):
    """Faces, courses and bricks of the pier at output size (w, h).

    Returns dict: face (0/1), u (retail px from the face's left edge, clamped into the face), course, brick id,
    dist (distance to the brick's edge in METRES, negative in the joint), plus the face width in retail px.
    The bond: a 1.5-brick pier, so the head joint alternates between 20 cm and 12 cm from the face's left edge each
    course, and the opposite face is a course out of phase, as a real corner turns.
    """
    sx = w / PIER_W
    sy = h / PIER_HPX
    x = (np.arange(w, dtype=np.float32) + 0.5) / sx
    y = (np.arange(h, dtype=np.float32) + 0.5) / sy
    X, Y = np.meshgrid(x, y)
    face = (X >= (PIER_FACES[0][1] + PIER_FACES[1][0]) * 0.5).astype(np.int32)
    f0 = np.where(face == 0, PIER_FACES[0][0], PIER_FACES[1][0])
    f1 = np.where(face == 0, PIER_FACES[0][1], PIER_FACES[1][1])
    u = np.clip(X, f0, f1) - f0
    fw = f1 - f0
    m_per_px_x = PIER_FACE_M / (PIER_FACES[0][1] - PIER_FACES[0][0])
    m_per_px_y = PIER_HEIGHT_M / PIER_HPX
    yy = Y - PIER_COURSE0
    course = np.floor(yy / PIER_COURSE).astype(np.int32)
    v = yy - course * PIER_COURSE
    long_px = 0.20 / m_per_px_x
    j1 = np.where((course + face) % 2 == 0, long_px, fw - long_px)
    # per-course small jitter of the head joint (hand laid)
    j1 = j1 + jitter * 1.2 * (hash01(course, face, seed=seed) - 0.5)
    left = u < j1
    bx0 = np.where(left, 0.0, j1)
    bx1 = np.where(left, j1, fw)
    brick = course * 4 + face * 2 + (~left).astype(np.int32)
    bed = 0.011 / m_per_px_y      # bed joint, px
    headj = 0.010 / m_per_px_x    # head joint, px
    # brick edges (the face's outer edges are corners: no joint there, the brick turns)
    dl = np.where(bx0 <= 0.0, 1e3, (u - bx0) - headj * 0.5)
    dr = np.where(bx1 >= fw, 1e3, (bx1 - u) - headj * 0.5)
    dt = v - bed * 0.5
    db = (PIER_COURSE - v) - bed * 0.5
    dist = np.minimum(np.minimum(dl, dr) * m_per_px_x, np.minimum(dt, db) * m_per_px_y)
    corner = np.minimum(u, fw - u) * m_per_px_x  # metres from the pier's arris
    return {"face": face, "u": u, "v": v, "course": course, "brick": brick, "dist": dist.astype(np.float32),
            "corner": corner.astype(np.float32), "X": X, "Y": Y, "sx": sx, "sy": sy,
            "mx": m_per_px_x / sx, "my": m_per_px_y / sy}


def pier_masks(w: int, h: int, lay, seed: int, exposed: float = 0.14):
    """Our own limewash flaking and soot masks, calibrated to the retail pier's measured dark-pixel profile.

    lime   -- 1 where the limewash holds, 0 where it has flaked off to the brick (share `exposed`), flakes are
              broad horizontal sheets that follow the bed joints, more near the top and the arrises
    soot   -- the black patches: the retail's ~7 % of near-black pixels, 16 % in the top eighth falling to 1-4 %
              below, as horizontal streaks hugging the flake edges, plus a few round spalls
    grime  -- vertical rain streaks and an overall greying
    """
    rng = np.random.default_rng(seed)
    Yn = lay["Y"] / PIER_HPX
    warp = fbm(h, w, 3.0, 3, rng, wrap=False)
    flake_f = fbm(h, w, 7.0, 5, rng, aniso=(0.45, 1.6), wrap=False)
    flake_f = flake_f + 0.08 * (warp - 0.5)
    joint_near = np.exp(-np.clip(lay["dist"], 0, None) / 0.012)
    top_bias = np.interp(Yn, np.linspace(0.0625, 0.9375, 8), PIER_DARK_PROFILE / PIER_DARK_PROFILE.mean())
    arris = np.exp(-lay["corner"] / 0.02)
    field = flake_f + 0.06 * joint_near + 0.05 * (top_bias - 1.0) + 0.04 * arris
    thr = coverage_threshold(field, exposed)
    lime = np.clip((thr - field) / 0.012, 0, 1)
    # edge of a flake: within ~4 mm on the brick side
    from scipy.ndimage import distance_transform_edt
    edge_px = distance_transform_edt(lime < 0.5)
    edge = np.exp(-edge_px * lay["my"] / 0.0025) * (lime < 0.5)
    edge *= np.clip((fbm(h, w, 12.0, 2, rng, wrap=False) - 0.35) * 3.0, 0, 1)
    # soot, banded to the retail profile (eighths)
    blot = fbm(h, w, 14.0, 4, rng, aniso=(0.3, 2.2), wrap=False)
    sfield = blot + 0.45 * edge + 0.10 * (1 - lime) + 0.12 * joint_near
    soot = np.zeros_like(sfield)
    band = np.minimum((Yn * 8).astype(np.int32), 7)
    for b in range(8):
        sel = band == b
        t = float(np.quantile(sfield[sel], 1.0 - PIER_DARK_PROFILE[b]))
        soot[sel] = np.clip((sfield[sel] - t) / 0.03 + 0.5, 0, 1)
    # a few round spalls (the retail's two holes on the left face)
    spall = np.zeros_like(soot)
    for _ in range(5):
        cx, cy = rng.uniform(0.05, 0.95) * w, rng.uniform(0.25, 0.95) * h
        r = rng.uniform(0.012, 0.025) / lay["my"]
        d = np.hypot((lay["X"] * lay["sx"] - cx) * lay["mx"] / lay["my"], lay["Y"] * lay["sy"] - cy) / r
        spall = np.maximum(spall, np.clip(1.4 - d * (1 + 0.4 * blot), 0, 1))
    soot = np.maximum(soot, spall)
    rain = fbm(h, w, 4.0, 4, rng, aniso=(3.0, 0.15), wrap=False)
    grime = np.clip(0.55 * rain + 0.45 * blot, 0, 1)
    return {"lime": lime.astype(np.float32), "edge": edge.astype(np.float32), "soot": soot.astype(np.float32),
            "spall": spall.astype(np.float32), "grime": grime.astype(np.float32)}


def pier_brick_colour(lay, seed):
    """Weathered, soot-dulled brick (kept close to the retail's grey palette: the retail shows no red at all)."""
    r = np.stack([hash01(lay["brick"], seed=seed + i) for i in range(2)], -1)
    base = np.array([106, 92, 84], np.float32) * (0.85 + 0.3 * r[..., :1]) + np.array([0, 4, 6], np.float32) * r[..., 1:]
    return srgb_to_lin(np.clip(base, 0, 255) / 255.0)


def pier_lime_colour(lay, masks, face_tint=(0.97, 1.02)):
    """Limewash: the retail's bright tone, greyed by grime streaks toward its mid tone; face 0 slightly darker
    (the retail's left face is 4 % darker)."""
    lime = srgb_to_lin(PIER_LIME / 255.0)
    mid = srgb_to_lin(PIER_MID / 255.0)
    g = np.clip(masks["grime"] * 2.2 - 0.55, 0, 1)[..., None]
    out = lime * (1 - g) + mid * g
    tint = np.where(lay["face"] == 0, face_tint[0], face_tint[1])[..., None]
    return out * tint


def apply_soot(lin, masks, strength=0.9, texture=None):
    """Soot is not flat black: it carries the surface's own texture at a fraction of its brightness."""
    soot = srgb_to_lin(PIER_SOOT / 255.0)
    if texture is not None:
        soot = soot * (0.55 + 0.9 * texture)[..., None]
    s = strength * masks["soot"][..., None]
    return lin * (1 - s) + (soot + 0.06 * lin) * s
