"""OFP-BUILDINGS-V2 (@OP_FabBuildings): bake_object_set.py's `motif` entries -- a Fab (Megascans) scan laid over a
retail building texture's UV tile, the scan kept as it is (owner, 2026-11-23: no repainting, no heavy regrade). Called
by bake_object_set.bake(); not run alone.

roof_scan:  the roof scan once per retail UV tile (its ~19 tiles across match the retail's 18), turned a quarter so its
            rows run along v with the rounded ends toward -u, the retail's downslope.
pier_brick: the brick scan scaled to the retail pier's 10.5 cm courses (the faces' non-square texels included), its
            mortar lines on the retail course lines, one window per face of the pier.
scan_tile:  a plain wall scan, rx x ry copies over the output texture.

Every one: a LIGHT hue / brightness match to the retail mean (light_grade: `target`, `tone`, `hue`, `saturation`), a
subtle dirt overlay of our own noise (`dirt`), the scan's own normal map, and its displacement as the height in the
normal map's R, which the object parallax marches (the catalogue entry says "pom": true, EngineWgpu OBJECT-POM).
`--retail-dirt` (bake_object_set / build_fab_buildings) adds the retail texture's own dark dirt for a LOCAL comparison
build; that output is Bohemia-derived (APL-SA) mixed with Fab content and must never be committed or shipped.
"""

from __future__ import annotations

from pathlib import Path

import numpy as np
from PIL import Image

import ofp_building_motifs as M


def _load(sets: Path, name: str):
    co = np.asarray(Image.open(sets / f"{name}_co.jpg").convert("RGB"), np.float32) / 255.0
    arh = np.asarray(Image.open(sets / f"{name}_arh.png").convert("RGBA"), np.float32) / 255.0
    return M.srgb_to_lin(co), arh[..., 0], arh[..., 1], arh[..., 3]


def _sample(img, fy, fx):
    """Bilinear, wrapping sample of img (H, W[, C]) at float coords."""
    h, w = img.shape[:2]
    x0 = np.floor(fx).astype(np.int64)
    y0 = np.floor(fy).astype(np.int64)
    tx = (fx - x0).astype(np.float32)
    ty = (fy - y0).astype(np.float32)
    x0 %= w
    y0 %= h
    x1 = (x0 + 1) % w
    y1 = (y0 + 1) % h
    if img.ndim == 3:
        tx, ty = tx[..., None], ty[..., None]
    a = img[y0, x0] * (1 - tx) + img[y0, x1] * tx
    b = img[y1, x0] * (1 - tx) + img[y1, x1] * tx
    return a * (1 - ty) + b * ty


def bake_pier(e: dict, sets: Path, out: Path) -> None:
    hh = int(e.get("size", 2048))
    w = hh // 2
    seed = int(e.get("seed", 42))
    rng = np.random.default_rng(seed)
    co, ao_f, rough_f, h_f = _load(sets, e["base"])
    fn = h_f.shape[0]
    courses = int(e.get("courses", 14))
    pf = fn / courses
    q = h_f.mean(1)
    f = np.fft.rfft(q - q.mean())[courses]
    mortar0 = ((np.pi - np.angle(f)) / (2 * np.pi) * pf) % pf     # a mortar line of the set
    lay = M.pier_layout(w, hh, seed)
    po = M.PIER_COURSE * lay["sy"]                                  # output px per course
    sy = pf / po
    sx = sy * (lay["mx"] / lay["my"])                               # the faces' texels are not square
    face_x0 = np.where(lay["face"] == 0, M.PIER_FACES[0][0], M.PIER_FACES[1][0]) * lay["sx"]
    ox = np.where(lay["face"] == 0, 0.0, 0.43 * fn)
    oy = np.where(lay["face"] == 0, 0.0, 3 * pf)                    # another stretch of the scan, same phase
    Yo = lay["Y"] * lay["sy"]
    Xo = np.clip(lay["X"] * lay["sx"], None, None)
    u_out = lay["u"] * lay["sx"]
    fy = (Yo - M.PIER_COURSE0 * lay["sy"]) * sy + mortar0 + oy
    fx = u_out * sx + ox
    nohq = np.asarray(Image.open(sets / f"{e['base']}_nohq.png").convert("RGBA"), np.float32) / 255.0
    nmap = np.dstack([nohq[..., 3] * 2 - 1, nohq[..., 1] * 2 - 1, nohq[..., 2] * 2 - 1])
    smp = _sample(np.dstack([co, ao_f, h_f, nmap]), fy, fx)
    lin_f, ao, hn = smp[..., :3], smp[..., 3], smp[..., 4]
    # the scan's own normal map, its slopes rescaled to the output texel (sx / sy scan px per output px)
    kmax = max(float(np.max(sx)), float(sy))
    scan_n = np.dstack([smp[..., 5] * sx / kmax, smp[..., 6] * sy / kmax, smp[..., 7]])
    scan_n /= np.linalg.norm(scan_n, axis=2, keepdims=True)

    # the scan as it is: only a light hue / brightness match to the retail, and a subtle dirt overlay
    lin = light_grade(lin_f, e, M.PIER_MEAN)
    masks = M.pier_masks(w, hh, lay, seed + 5)
    soot = masks["soot"] * float(e.get("dirt", 0.35))
    if e.get("_retailDirt"):  # LOCAL ONLY: the retail pier's own black dirt (Bohemia-derived, never committed/shipped)
        rd = M.retail_dark_mask(Path(e["_retailDirt"]) / "2_sloup_cihl_n.png", (w, hh), False)
        soot = np.maximum(soot, np.clip(rd * float(e.get("retailDirt", 0.8)), 0, 1))
    masks["soot"] = soot
    Y = lin_f @ M.LUMA
    lin = M.apply_soot(lin, masks, strength=1.0, texture=np.clip(Y / max(float(Y.mean()), 1e-4) * 0.5, 0, 1))
    h = _height(hn, e)
    aos = float(e.get("aoStrength", 0.3))
    ao_all = 1 - aos + aos * ao
    lin = lin * ao_all[..., None]
    nrm = _strengthen(scan_n, e)
    rough = np.clip(0.9 + 0.05 * masks["soot"], 0, 1)
    _save(out, e["name"], lin, M.encode_nohq(nrm, h), M.encode_arh(ao_all, rough, h))


def light_grade(lin, e, retail_mean):
    """A LIGHT match to the retail: brightness (luma) toward the retail mean by `tone`, hue (channel ratios) by
    `hue`, saturation by `saturation`. Nothing is repainted: every structure of the scan stays."""
    sat = float(e.get("saturation", 1.0))
    if sat != 1.0:
        y = (lin @ M.LUMA)[..., None]
        lin = y + (lin - y) * sat
    tgt = M.srgb_to_lin(np.asarray(e.get("target", retail_mean), np.float32) / 255.0)
    mean = lin.reshape(-1, 3).mean(0)
    hue = float(e.get("hue", 0.3))
    ratio_t = tgt / max(float(tgt @ M.LUMA), 1e-4)
    ratio_m = mean / max(float(mean @ M.LUMA), 1e-4)
    lin = lin * ((ratio_t / np.maximum(ratio_m, 1e-4)) ** hue)
    # `contrast` > 1 spreads the scan's own tonal range around its mean luminance (owner on the slate roof, 2026-11-24:
    # "not enough contrast"): the brightness match below is a uniform scale and keeps every ratio, but a dark scan
    # pulled toward a dark retail mean sinks its range into the bottom of the display curve
    c = float(e.get("contrast", 1.0))
    if c != 1.0:
        y = lin @ M.LUMA
        ym = max(float(y.mean()), 1e-4)
        lin = lin * (np.clip(y / ym, 1e-3, None) ** (c - 1.0))[..., None]
    return M.tone_luma_to(lin, e.get("target", retail_mean), float(e.get("tone", 0.5)))


def bake_roof_scan(e: dict, sets: Path, out: Path) -> None:
    """The roof scan as it is, one copy per retail UV tile (its ~19 tiles across match the retail's 18), turned a
    quarter so its rows run along v with the rounded ends toward -u (the retail's downslope); light grade, subtle
    dirt, the scan's own normal map (rotated with it) and its displacement as the parallax height."""
    seed = int(e.get("seed", 41))
    rng = np.random.default_rng(seed)
    co, ao_f, rough_f, h_f = _load(sets, e["base"])
    nohq = np.asarray(Image.open(sets / f"{e['base']}_nohq.png").convert("RGBA"), np.float32) / 255.0
    rot = lambda a: np.ascontiguousarray(np.rot90(a, k=-1))   # out[y, x] = scan[N-1-x, y]: scan down -> out -x
    co, ao_f, h_f = rot(co), rot(ao_f), rot(h_f)
    nx_s, ny_s, nz = nohq[..., 3] * 2 - 1, nohq[..., 1] * 2 - 1, nohq[..., 2] * 2 - 1
    nx, ny, nz = rot(-ny_s), rot(nx_s), rot(nz)                # scan rows (y) became -x, scan x became y
    n = co.shape[0]
    s = float(e.get("normalStrength", 1.0))
    nrm = np.dstack([nx * s, ny * s, nz])
    nrm /= np.linalg.norm(nrm, axis=2, keepdims=True)
    lin = light_grade(co, e, M.ROOF_MEAN)
    # subtle dirt: broad patches and downslope streaks only (no shapes of our own over the scan's tiles)
    broad = M.fbm(n, n, 2.0, 4, rng)
    streak = M.fbm(n, n, 3.0, 3, rng, aniso=(0.25, 1.6))
    dirt = np.clip((0.6 * broad + 0.4 * streak - 0.5) * 3.0, 0, 1) * float(e.get("dirt", 0.3))
    if e.get("_retailDirt"):  # LOCAL ONLY (Bohemia-derived)
        rd = M.retail_dark_mask(Path(e["_retailDirt"]) / "tasky_p.png", (n, n), True)
        dirt = np.maximum(dirt, rd * float(e.get("retailDirt", 0.5)))
    dirt_col = M.srgb_to_lin(np.array([70, 46, 40], np.float32) / 255.0)
    lin = lin * (1 - dirt[..., None]) + (0.4 * lin + 0.6 * dirt_col) * dirt[..., None]
    aos = float(e.get("aoStrength", 0.3))
    lin = lin * (1 - aos + aos * ao_f)[..., None]
    h = 0.5 + 0.48 * h_f
    rough = np.clip(rough_f + 0.05 * dirt, 0, 1)
    _save(out, e["name"], lin, M.encode_nohq(nrm, h), M.encode_arh(ao_f, rough, h))


def bake_scan_tile(e: dict, sets: Path, out: Path) -> None:
    """A plain wall scan over a retail tile: `rx` x `ry` copies of the scan across the output (`out`: [w, h] px;
    fractions are fine along a clamped axis), so the scan's bricks keep their own proportions on the retail's
    texel grid; light grade, the scan's own normal map (its slopes rescaled to the output's texel size) and its
    displacement as the parallax height, a subtle dirt overlay."""
    w, hh = (int(v) for v in e["out"])
    rx, ry = float(e.get("rx", 1.0)), float(e.get("ry", 1.0))
    seed = int(e.get("seed", 43))
    rng = np.random.default_rng(seed)
    co, ao_f, rough_f, h_f = _load(sets, e["base"])
    nohq = np.asarray(Image.open(sets / f"{e['base']}_nohq.png").convert("RGBA"), np.float32) / 255.0
    fn = co.shape[0]
    X, Y = np.meshgrid((np.arange(w) + 0.5) / w, (np.arange(hh) + 0.5) / hh)
    # vPhase (scan px): shift so a row gap of a roof scan sits at v = 0 (ROOF-ANTITILE shuffles whole courses)
    fx, fy = X * rx * fn - 0.5, Y * ry * fn - 0.5 + float(e.get("vPhase", 0.0))
    nmap = np.dstack([nohq[..., 3] * 2 - 1, nohq[..., 1] * 2 - 1, nohq[..., 2] * 2 - 1])
    if e.get("rot90"):
        # a quarter turn so the scan's planks / corrugation run the way the retail texture's do
        rot = lambda a: np.ascontiguousarray(np.rot90(a, k=-1))  # out[y, x] = scan[N-1-x, y]
        co, ao_f, rough_f, h_f = rot(co), rot(ao_f), rot(rough_f), rot(h_f)
        nmap = rot(nmap)
        nmap = np.dstack([-nmap[..., 1], nmap[..., 0], nmap[..., 2]])
    stack = np.dstack([co, ao_f, h_f, rough_f, nmap])
    if e.get("antitile"):
        extras = []
        for ex in e.get("antitileScans", []):
            c2, a2, r2, h2 = _load(sets, ex["base"])
            nq2 = np.asarray(Image.open(sets / f"{ex['base']}_nohq.png").convert("RGBA"), np.float32) / 255.0
            n2 = np.dstack([nq2[..., 3] * 2 - 1, nq2[..., 1] * 2 - 1, nq2[..., 2] * 2 - 1])
            extras.append({"stack": np.dstack([c2, a2, h2, r2, n2]), "nmap": n2, "fn": c2.shape[0],
                           "share": ex.get("share", 0.3), **({"courses": ex["courses"]} if "courses" in ex else {})})
        e = {**e, "_extraStacks": extras}
        smp = _antitile_sample(stack, nmap, fx, fy, fn, e, rng)
    else:
        smp = _sample(stack, fy, fx)
    lin, ao, hn, rough = smp[..., :3], smp[..., 3], smp[..., 4], smp[..., 5]
    # scan px per output px along x / y: a slope per scan px becomes this much per output px
    kx, ky = rx * fn / w, ry * fn / hh
    nrm = np.dstack([smp[..., 6] * kx / max(kx, ky), smp[..., 7] * ky / max(kx, ky), smp[..., 8]])
    nrm = _strengthen(nrm, e)
    lin = light_grade(lin, e, e.get("target", [128, 110, 95]))
    broad = M.fbm(hh, w, 2.0, 4, rng, wrap=False)
    streak = M.fbm(hh, w, 3.0, 3, rng, aniso=(3.0, 0.2), wrap=False)
    dirt = np.clip((0.6 * broad + 0.4 * streak - 0.5) * 3.0, 0, 1) * float(e.get("dirt", 0.25))
    if e.get("_retailDirt"):  # LOCAL ONLY (Bohemia-derived)
        rd = M.retail_dark_mask(Path(e["_retailDirt"]) / (Path(e["retail"].replace("\\", "/")).stem + ".png"), (w, hh), True)
        dirt = np.maximum(dirt, rd * float(e.get("retailDirt", 0.6)))
    dirt_col = M.srgb_to_lin(np.array([40, 34, 30], np.float32) / 255.0)
    lin = lin * (1 - dirt[..., None]) + (0.4 * lin + 0.6 * dirt_col) * dirt[..., None]
    aos = float(e.get("aoStrength", 0.3))
    lin = lin * (1 - aos + aos * ao)[..., None]
    # `gapShade`: the joints between slates / tiles (the scan's low height) darker, from its own displacement
    gs = float(e.get("gapShade", 0.0))
    if gs > 0:
        lo = np.clip((np.percentile(hn, 35) - hn) / max(float(np.percentile(hn, 35) - np.percentile(hn, 2)), 1e-3), 0, 1)
        lin = lin * (1 - gs * lo)[..., None]
    if e.get("antitile"):
        lin = _macro(lin, {"macro": float(e.get("macro", 0.08))}, hh, w, rng, wrap=True)
    h = _height(hn, e)
    _save(out, e["name"], lin, M.encode_nohq(nrm, h), M.encode_arh(ao, np.clip(rough + 0.05 * dirt, 0, 1), h))


# WALL-ANTITILE (owner 2026-11-25: at real brick size the 10 x 10 damaged-plaster wall "visibly tiles"): image quilting
# (Efros & Freeman 2001) restricted so the brick courses stay horizontal and continuous. Every output row keeps the
# scan's own vertical phase (the tiled layout's fy), so a course never steps; only the horizontal source offset is
# chosen per patch (~0.25 m), the one whose overlap with the patches already laid (left, top, and the wrap at the
# far edges) differs least, picked at random among the near-best; the patch joins along a minimum-error seam (dynamic
# programming) in each overlap. The plaster-loss pattern is rearranged across the wall with no period, and every
# channel (colour, AO, height, roughness, normal) is copied through the same patches and seams, so the normal map
# and the parallax height stay registered with the albedo. Macro brightness variation (_macro) is laid on top.
def _min_seam(err):
    """Minimum-cost top-to-bottom path through err (H, W): returns, per row, the column index of the seam."""
    h, w = err.shape
    cost = err.copy()
    for y in range(1, h):
        prev = cost[y - 1]
        left = np.concatenate(([np.inf], prev[:-1]))
        right = np.concatenate((prev[1:], [np.inf]))
        cost[y] += np.minimum(np.minimum(left, prev), right)
    path = np.zeros(h, np.int64)
    path[-1] = int(np.argmin(cost[-1]))
    for y in range(h - 2, -1, -1):
        x = path[y + 1]
        lo, hi = max(0, x - 1), min(w, x + 2)
        path[y] = lo + int(np.argmin(cost[y, lo:hi]))
    return path


def _course_pitch(nmap, fn):
    """The scan's mean brick-course height (scan px), from the spacing of its mortar joints (where the row-mean y
    slope turns from rising to falling); fn / 14 when the joints are not found."""
    from scipy.ndimage import gaussian_filter1d
    r = gaussian_filter1d(nmap[..., 1].mean(1), 6, mode="wrap")
    z = [y for y in range(fn) if r[y - 1] > 0 and r[y] <= 0]
    gaps = np.diff(z + [z[0] + fn]) if len(z) > 2 else np.array([])
    good = gaps[(gaps > fn / 40) & (gaps < fn / 6)]
    n = int(round(fn / float(np.median(good)))) if len(good) else 14
    return fn / max(n, 1), n, (float(z[0]) if z else 0.0)


def _graded(stack, ref):
    """stack's colour (linear, per channel) and height matched in mean and spread to ref's exposed brick: ref's darker
    60 % (its plaster is the light part), so a brick scan takes the colour of the bricks under the plaster."""
    out = stack.copy()
    lum = ref[..., :3].mean(2)
    sel = lum <= np.percentile(lum, 60)
    for c in (0, 1, 2, 4):
        a, b = stack[..., c], ref[..., c][sel]
        out[..., c] = (a - a.mean()) / max(float(a.std()), 1e-4) * float(b.std()) + float(b.mean())
    out[..., :3] = np.clip(out[..., :3], 0, 1)
    return out


def _antitile_sample(stack, nmap, fx, fy, fn, e, rng):
    hh, w = fx.shape
    period = fx[0, 1] - fx[0, 0]                     # scan px per output px
    P = int(round(fn / period))                      # one scan period, output px
    pitch0, ncourse, phase0 = _course_pitch(nmap, fn)
    if e.get("courses"):  # the scan's courses when its joints are too broken up to count (plaster over them)
        ncourse = int(e["courses"])
        pitch0 = fn / ncourse
    B = int(e.get("patch", max(52, P // 4)))       # ~a quarter of the scan: 3-4 courses
    ov = max(4, B // 4)
    step = B - ov
    # the canvas: the scan laid out at the output's texel size, two periods each way (patches slice it, no wrap)
    n = 2 * P + B
    cy, cx = np.meshgrid((np.arange(n) + 0.5) * period - 0.5, (np.arange(n) + 0.5) * period - 0.5, indexing="ij")
    canvases = [_sample(stack, cy, cx)]
    shares = [1.0]
    # WALL-ANTITILE v2: more scans to quilt from, each scaled (uniformly, bricks keep their shape) so its course
    # height equals this scan's, its first mortar joint laid on this scan's, and its colour and height graded to it
    for ex in e.get("_extraStacks", []):
        pk, _, phk = _course_pitch(ex["nmap"], ex["fn"])
        if ex.get("courses"):
            pk = ex["fn"] / int(ex["courses"])
        k = pk / pitch0
        ek = _sample(ex["stack"], phk + (cy - phase0) * k, cx * k)
        canvases.append(_graded(ek, canvases[0]))
        shares.append(float(ex.get("share", 0.3)))
    shares = np.array(shares) / sum(shares)
    # where on the wall the extra scans are likelier: a low-frequency mask (~2-3 m blobs), so the wall gets stretches of
    # exposed brick and stretches of heavy plaster instead of one even speckle
    pref = M.fbm(hh, w, float(e.get("regionScale", 4.0)), 2, rng, wrap=True)
    pref = np.clip((pref - pref.mean()) / max(float(pref.std()), 1e-6) * 0.6 + 0.5, 0, 1)
    pref = pref * pref * (3 - 2 * pref)
    keys = [np.dstack([cv[..., :3].mean(2) * 2.0, cv[..., 4]]) for cv in canvases]
    out = np.zeros((hh, w, stack.shape[2]), np.float32)
    okey = np.zeros((hh, w, 2), np.float32)
    filled = np.zeros((hh, w), bool)
    # a candidate: horizontal offset c (any) and vertical shift by k whole courses, so every course stays level
    dys = [int(round(k * P / ncourse)) for k in range(ncourse)]
    ny, nx = int(np.ceil(hh / step)), int(np.ceil(w / step))
    chosen = {}
    for j in range(ny):
        for i in range(nx):
            y0, x0 = j * step, i * step
            ys = np.arange(y0, y0 + B) % hh
            xo = np.arange(x0, x0 + B) % w
            m = filled[np.ix_(ys, xo)]
            tgt = okey[np.ix_(ys, xo)]
            best, pick = np.inf, None
            if len(shares) > 1:
                q = float(pref[(y0 + B // 2) % hh, (x0 + B // 2) % w])
                # hard regions: only the extra scans where the mask is high, only this one where low, both between
                extra_share = float(np.clip((q - float(e.get("regionThreshold", 0.55))) / 0.2, 0.0, 1.0))
                pr = np.concatenate(([1.0 - extra_share], shares[1:] / shares[1:].sum() * extra_share))
            else:
                pr = shares
            cands = [(int(rng.integers(P)), dys[int(rng.integers(ncourse))], int(rng.choice(len(pr), p=pr)))
                     for _ in range(int(e.get("candidates", 150)))]
            for c, dy, si in cands:
                ry = (y0 + dy) % P
                # no plain continuation of a neighbour: that only rebuilds the tiling
                bad = False
                for nb, (dx_off, dy_off) in (((j, i - 1), (step, 0)), ((j - 1, i), (0, step))):
                    if nb in chosen:
                        pc, pry = chosen[nb]
                        if abs(((c - (pc + dx_off)) + P // 2) % P - P // 2) < P // 5 and                            abs(((ry - (pry + dy_off)) + P // 2) % P - P // 2) < P // 5:
                            bad = True
                if bad:
                    continue
                patch = keys[si][ry:ry + B, c:c + B]
                cost = ((patch - tgt) ** 2).sum(2)[m].mean() if m.any() else rng.random()
                if cost < best:
                    best, pick = cost, (c, ry, si)
            c, ry, si = pick
            chosen[(j, i)] = (c, ry)
            patch = canvases[si][ry:ry + B, c:c + B]
            pkey = keys[si][ry:ry + B, c:c + B]
            keep_new = ~m
            if m[:, :ov].any():
                err = ((pkey[:, :ov] - tgt[:, :ov]) ** 2).sum(2)
                cut = _min_seam(err)
                for r in range(B):
                    keep_new[r, cut[r]:] = True
            if m[:ov, :].any():
                err = ((pkey[:ov, :] - tgt[:ov, :]) ** 2).sum(2).T
                cut = _min_seam(err)
                for cc in range(B):
                    keep_new[:cut[cc], cc] = ~m[:cut[cc], cc]
            if i > 0 and j > 0:
                pass
            yy, xx = np.meshgrid(ys, xo, indexing="ij")
            out[yy[keep_new], xx[keep_new]] = patch[keep_new]
            okey[yy[keep_new], xx[keep_new]] = pkey[keep_new]
            filled[yy[keep_new], xx[keep_new]] = True
    nrm = out[..., 6:9]
    out[..., 6:9] = nrm / np.maximum(np.linalg.norm(nrm, axis=2, keepdims=True), 1e-6)
    print(f"{e['name']}: antitile quilting, period {P} px, {ncourse} courses per scan, patch {B} px, {ny}x{nx} patches, "
          f"{len(canvases)} scan(s)")
    return out


# Relief (owner 2026-11-24, "does not seem to have normals or parallax"): measured in game, both ran but moved the
# picture by 1-3 grey levels. The scan's full displacement now spans the whole parallax range (the object POM reads
# 1.0 of height as OBJECT_POM_DEPTH = 3.5 cm), and the scan's normals are steepened by `normalStrength` (default
# 1.8) -- a Megascans 2 m scan drawn over a 0.3-6 m retail tile loses most of its slope to the texel scale.
def _height(hn, e):
    r = float(e.get("relief", 0.96))
    return (1.0 - r) + r * hn


def _strengthen(n, e):
    s = float(e.get("normalStrength", 1.8))
    n = np.dstack([n[..., 0] * s, n[..., 1] * s, n[..., 2]])
    return n / np.linalg.norm(n, axis=2, keepdims=True)


def _macro(lin, e, h, w, rng, wrap=True):
    macro = float(e.get("macro", 0.1))
    if macro <= 0:
        return lin
    m1 = M.fourier_noise(h, w, 1, 3, rng, 32, wrap=wrap) * 2 - 1
    m2 = M.fourier_noise(h, w, 1, 3, rng, 32, wrap=wrap) * 2 - 1
    lin = lin * (1.0 + macro * m1)[..., None]
    return lin * (1.0 + 0.35 * macro * m2[..., None] * np.array([1.0, 0.2, -1.0], np.float32))


def _save(out: Path, name: str, lin, nohq, arh) -> None:
    co8 = np.clip(M.lin_to_srgb(lin) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(co8).save(out / f"{name}_co.png", optimize=True)
    Image.fromarray(nohq).save(out / f"{name}_nohq.png", optimize=True)
    Image.fromarray(arh).save(out / f"{name}_arh.png", optimize=True)
    print(f"{name}: motif {co8.shape[1]}x{co8.shape[0]}, mean sRGB {co8.reshape(-1, 3).mean(0).round(1)}")


def bake(e: dict, sets: Path, out: Path) -> None:
    {"roof_scan": bake_roof_scan, "scan_tile": bake_scan_tile, "pier_brick": bake_pier}[e["motif"]](e, sets, out)
