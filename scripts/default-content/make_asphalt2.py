"""ROAD-ASPHALT2: rebuild a tileable asphalt from a CC0 scan, procedurally, with no repeat and no mirror.

Usage: python scripts/default-content/make_asphalt2.py <polyhaven asphalt_02 dir> [--out <dir>] [--retail <asfaltka.png>]

Source: Poly Haven "Asphalt 02" (Rob Tuytel, CC0 1.0, https://polyhaven.com/a/asphalt_02), a 3 m scan whose
2K maps (diff, disp, rough, ao) sit in D:\\OpenPoseidonAssets\\polyhaven\\asphalt_02 (never committed, the development guidelines 1g).

The set before (roads_asphalt, tile_road_set.py) was that scan MIRROR-tiled to the road's UV tile: its long
cracks showed as a kaleidoscope down every road and across the runway. This builds the surface again instead:

  * only the scan's crack-free aggregate is used: the cracks (dark, narrow, below their neighbourhood) are
    masked, and patches whose window touches the mask are never picked;
  * the patches (0.55 m, random quarter-turn) are scattered over a jittered grid of the OUTPUT tile and
    blended with a steep window, so the result wraps exactly and nothing repeats inside it;
  * a wrapped low-frequency field adds the binder / aggregate balance, coarser and finer stone, at 0.3..1.5 m;
  * the normal map is derived from the synthesised height (metres), so it agrees with the parallax;
  * cracks, wheel paths, patches, edge dirt and the large-scale variation are NOT baked: the shaders lay them
    in world space (asphalt.wgsl), so no tile carries a mark that could repeat.

Writes into content/default-packs/visual/source/ground-pbr (the committed 1K/2K sources Build-DefaultContent.ps1
encodes):
  road_asphalt2_{co.jpg,nohq.png,arh.png}    the runway / ground set, 3.0 m square at 1024 (terrain kind 12)
  road_asphalt2r_{co.jpg,nohq.png}           silnice.paa's UV tile, 9.1 x 6.25 m at 2048 x 1024; the nohq
                                             carries the height in R (the object shader's parallax channel)
  road_asphalt2v_{co.png,nohq.png}           asfaltka.paa's tile, the same, with the retail alpha profile
                                             across the road (its soft edges into the verge), RGBA
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path("content/default-packs/visual/source/ground-pbr")
SRC_METRES = 3.0  # Poly Haven asphalt_02: 3 m across its 2K maps
RELIEF_M = 0.006  # aggregate relief depth the normal map is derived for (the catalog's pomDepth)


def load(folder: Path, key: str, mode: str) -> np.ndarray:
    p = next(p for p in sorted(folder.iterdir()) if key in p.name)
    img = Image.open(p)
    if mode == "F":
        a = np.asarray(img, dtype=np.float32)
        if a.ndim == 3:
            a = a[..., 0]
        return a / (65535.0 if a.max() > 255 else 255.0)
    return np.asarray(img.convert(mode), dtype=np.float32) / 255.0


def box_blur(a: np.ndarray, r: int) -> np.ndarray:
    """Wrapped box blur along both axes (integral image), radius r pixels."""
    out = a
    for axis in (0, 1):
        c = np.cumsum(np.concatenate([np.take(out, range(-r - 1, 0), axis=axis), out,
                                      np.take(out, range(0, r), axis=axis)], axis=axis), axis=axis)
        n = out.shape[axis]
        hi = np.take(c, range(2 * r + 1, 2 * r + 1 + n), axis=axis)
        lo = np.take(c, range(0, n), axis=axis)
        out = (hi - lo) / (2 * r + 1)
    return out


def crack_mask(lum: np.ndarray) -> np.ndarray:
    """1 where the scan has a crack (or a dark stain): its 4 mm mean darker than the 4 cm neighbourhood over a
    1.5 cm blob (single dark stones of the grain do not qualify), grown by 3.5 cm."""
    local = box_blur(lum, 27)
    dark = (box_blur(lum, 3) < local - 0.06).astype(np.float32)
    m = box_blur(dark, 10) > 0.2
    return box_blur(m.astype(np.float32), 24) > 0.02


def wrapped_noise(h: int, w: int, fmin: int, fmax: int, rng: np.random.Generator, terms: int = 40) -> np.ndarray:
    """Smooth noise that wraps on an h x w tile: whole-number Fourier terms between fmin and fmax cycles, -1..1."""
    y, x = np.meshgrid(np.arange(h, dtype=np.float32) / h, np.arange(w, dtype=np.float32) / w, indexing="ij")
    f = np.zeros((h, w), np.float32)
    for _ in range(terms):
        fx, fy = rng.integers(-fmax, fmax + 1, 2)
        r = np.hypot(fx, fy)
        if r < fmin or r > fmax:
            continue
        f += np.cos(2 * np.pi * (fx * x + fy * y) + rng.uniform(0, 2 * np.pi)) / r
    f -= f.mean()
    return f / max(np.abs(f).max(), 1e-6)


def synthesise(maps: dict, ok: np.ndarray, metres: tuple, px_per_m: float, seed: int) -> dict:
    """Scatter crack-free scan patches over a wrapped (mx x my metre) tile at px_per_m."""
    rng = np.random.default_rng(seed)
    W, H = int(round(metres[0] * px_per_m)), int(round(metres[1] * px_per_m))
    src_ppm = maps["diff"].shape[1] / SRC_METRES
    scale = px_per_m / src_ppm
    patch_m, step_m = 0.55, 0.32
    P = int(round(patch_m * px_per_m)) | 1
    S = int(round(patch_m * src_ppm))
    win1 = np.sin(np.linspace(0, np.pi, P)) ** 2
    window = (np.outer(win1, win1) ** 3).astype(np.float32) + 1e-6
    acc = {k: np.zeros((H, W) + maps[k].shape[2:], np.float32) for k in maps}
    means = {k: maps[k].mean(axis=(0, 1)) for k in ("diff", "rough", "ao")}
    stds = {k: float(np.std(maps[k])) for k in ("diff", "disp")}
    wsum = np.zeros((H, W), np.float32)
    n_src = maps["diff"].shape[0]
    # candidate patch corners: windows with no crack in them
    okw = box_blur(ok.astype(np.float32), S // 2) > 0.999
    cand = np.argwhere(okw[S // 2:n_src - S // 2, S // 2:n_src - S // 2])
    nx, ny = int(np.ceil(W / (step_m * px_per_m))), int(np.ceil(H / (step_m * px_per_m)))
    for j in range(ny):
        for i in range(nx):
            cy, cx = cand[rng.integers(len(cand))]
            rot = int(rng.integers(4))
            ox = int((i + rng.uniform(-0.35, 0.35)) * W / nx) - P // 2
            oy = int((j + rng.uniform(-0.35, 0.35)) * H / ny) - P // 2
            ys = (np.arange(P) + oy) % H
            xs = (np.arange(P) + ox) % W
            for k, m in maps.items():
                src = m[cy:cy + S, cx:cx + S]
                rsz = lambda c: np.asarray(Image.fromarray(np.ascontiguousarray(c, np.float32), "F")
                                           .resize((P, P), Image.LANCZOS), np.float32)
                if src.ndim == 2:
                    t = rsz(src)
                else:
                    t = np.stack([rsz(src[..., c]) for c in range(src.shape[2])], axis=-1)
                t = np.rot90(t, rot)
                if k in means:
                    # each patch to the scan's mean level: no patch-sized light or dark blotch
                    t = t - t.mean(axis=(0, 1)) + means[k]
                if k in stds:
                    # and toward the scan's grain contrast (height fully, colour halfway): no rectangle of smoother
                    # or coarser grain beside its neighbours
                    sd = float(np.std(t))
                    g = np.clip(stds[k] / max(sd, 1e-6), 0.5, 2.0) ** (1.0 if k == "disp" else 0.5)
                    mu = t.mean(axis=(0, 1))
                    t = mu + (t - mu) * g
                wt = window if t.ndim == 2 else window[..., None]
                acc[k][np.ix_(ys, xs)] += t * wt
            wsum[np.ix_(ys, xs)] += window
    out = {}
    for k, a in acc.items():
        out[k] = a / (wsum if a.ndim == 2 else wsum[..., None])
    # the steep window still averages two patches at a seam, which flattens the grain there: restore the
    # local contrast about a 6 cm mean to the scan's own (per map, measured on the scan)
    for k in ("diff", "disp"):
        a = out[k]
        r = max(2, int(0.06 * px_per_m))
        mean = box_blur(a if a.ndim == 2 else a.mean(-1), r)
        if a.ndim == 3:
            mean = mean[..., None]
        src = maps[k]
        sm = box_blur(src if src.ndim == 2 else src.mean(-1), max(2, int(0.06 * src_ppm)))
        if src.ndim == 3:
            sm = sm[..., None]
        k_src = np.std(src - sm)
        k_out = np.std(a - mean)
        out[k] = mean + (a - mean) * (k_src / max(k_out, 1e-6))
    # coarser stone and binder-rich areas at 0.3..1.5 m (wraps): a little tone and relief
    lf = wrapped_noise(H, W, max(1, int(metres[0] / 1.5)), int(metres[0] / 0.3) + 1, rng)
    out["diff"] = out["diff"] * (1.0 + 0.035 * lf[..., None])
    out["disp"] = out["disp"] + 0.6 * float(np.std(out["disp"])) * lf  # a gentle swell under the grain
    out["rough"] = out["rough"] - 0.03 * lf
    return out


def normal_from_height(h_m: np.ndarray, ppm_x: float, ppm_y: float) -> np.ndarray:
    dx = (np.roll(h_m, -1, axis=1) - np.roll(h_m, 1, axis=1)) * ppm_x / 2.0
    dy = (np.roll(h_m, -1, axis=0) - np.roll(h_m, 1, axis=0)) * ppm_y / 2.0
    # OpenGL (y up): rows run down the image, so +row is -y
    n = np.stack([-dx, dy, np.ones_like(dx)], axis=-1)
    return n / np.linalg.norm(n, axis=-1, keepdims=True)


def enc(v: np.ndarray) -> np.ndarray:
    return np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)


def u8(a: np.ndarray) -> np.ndarray:
    return np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8)


def write_set(out: Path, name: str, s: dict, size: tuple, metres: tuple, height_in_r: bool, alpha=None, arh=True):
    W, H = size
    rs = lambda a: np.asarray(Image.fromarray(a.astype(np.float32), "F").resize((W, H), Image.LANCZOS), np.float32)
    colour = np.stack([rs(s["diff"][..., c]) for c in range(3)], -1)
    disp = rs(s["disp"])
    lo, hi = np.percentile(disp, 0.5), np.percentile(disp, 99.5)
    hn = np.clip((disp - lo) / max(hi - lo, 1e-6), 0.0, 1.0)
    n = normal_from_height(hn * RELIEF_M, W / metres[0], H / metres[1])
    nohq = np.zeros((H, W, 4), np.uint8)
    nohq[..., 0] = u8(hn) if height_in_r else 0
    nohq[..., 1] = enc(-n[..., 1])  # DirectX y down
    nohq[..., 2] = enc(n[..., 2])
    nohq[..., 3] = enc(n[..., 0])
    Image.fromarray(nohq, "RGBA").save(out / f"{name}_nohq.png", optimize=True)
    if alpha is not None:
        a = np.asarray(Image.fromarray(np.ascontiguousarray(alpha.reshape(1, -1), np.float32), "F")
                       .resize((W, 1), Image.LANCZOS), np.float32)
        rgba = np.dstack([u8(colour), np.repeat(u8(np.clip(a, 0, 1)), H, axis=0)])
        Image.fromarray(rgba, "RGBA").save(out / f"{name}_co.png", optimize=True)
    else:
        Image.fromarray(u8(colour)).save(out / f"{name}_co.jpg", quality=93, subsampling=0)
    if arh:
        ao, rough = rs(s["ao"]), rs(s["rough"])
        h8 = u8(hn)
        Image.fromarray(np.dstack([u8(ao), u8(rough), h8, h8]), "RGBA").save(out / f"{name}_arh.png", optimize=True)
    mean = (u8(colour).reshape(-1, 3).mean(0)).round(1)
    print(f"{name}: {W}x{H} for {metres[0]} x {metres[1]} m, mean sRGB {mean}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("asset", type=Path)
    ap.add_argument("--out", type=Path, default=OUT)
    ap.add_argument("--retail", type=Path, default=None,
                    help="the retail asfaltka.paa as PNG (its alpha profile across the road); without it a 3 %% fade")
    ap.add_argument("--seed", type=int, default=2311)
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    maps = {"diff": load(a.asset, "_diff_", "RGB"), "disp": load(a.asset, "_disp_", "F"),
            "rough": load(a.asset, "_rough_", "L"), "ao": load(a.asset, "_ao_", "L")}
    # the height's slow undulation (the scan's tilt and its 5 cm+ swell) is not aggregate: patches carrying it
    # read as stepped blotches, so only the aggregate relief is kept (high-passed at 4 cm, zero mean)
    d = maps["disp"]
    maps["disp"] = d - box_blur(d, int(0.04 * d.shape[1] / SRC_METRES))
    lum = maps["diff"] @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    ok = ~crack_mask(lum)
    print(f"scan: {100.0 * (1.0 - ok.mean()):.1f} % masked as crack")
    # the runway / ground set: 3 m, hex-tiled by the terrain shader
    g = synthesise(maps, ok, (3.0, 3.0), 1024 / 3.0, a.seed)
    write_set(a.out, "road_asphalt2", g, (1024, 1024), (3.0, 3.0), height_in_r=False)
    # the road models' UV tile (materials.json road_asphalt: 9.1 m across u, 6.25 m along v)
    r = synthesise(maps, ok, (9.1, 6.25), 260.0, a.seed + 1)
    write_set(a.out, "road_asphalt2r", r, (2048, 1024), (9.1, 6.25), height_in_r=True, arh=False)
    if a.retail is not None and a.retail.exists():
        prof = np.asarray(Image.open(a.retail).convert("RGBA"), np.float32)[..., 3].mean(0) / 255.0
    else:
        u = np.linspace(0, 1, 256)
        prof = np.clip(np.minimum(u, 1 - u) / 0.03, 0, 1)
    v = synthesise(maps, ok, (9.1, 6.25), 260.0, a.seed + 2)
    write_set(a.out, "road_asphalt2v", v, (2048, 1024), (9.1, 6.25), height_in_r=True, alpha=prof, arh=False)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
