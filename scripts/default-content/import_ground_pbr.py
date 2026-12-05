"""GROUND-PBR: convert a Poly Haven (CC0) ground set into the committed game-ready source.

Usage: python scripts/default-content/import_ground_pbr.py <polyhaven asset dir> <out dir> <name> [--size 1024]

The raw download (D:\\OpenPoseidonAssets\\polyhaven\\<asset>\\, never committed, the development guidelines 1g) holds the
2K maps from https://polyhaven.com (diff / diffuse, nor_gl, rough, ao, disp). This writes, at --size:

  <name>_co.jpg    albedo, sRGB
  <name>_nohq.png  the normal map in the engine's _nohq layout (R 0, G = y DOWN (DirectX), B = z,
                   A = x), as import_normal_maps.py and import_cc0_ground.py write it (the development guidelines 1f)
  <name>_arh.png   R = ambient occlusion, G = roughness, B = A = height (the 16-bit displacement
                   stretched over its 0.5th..99.5th percentile in float, then rounded once, so the
                   height blend and the parallax (GROUND-POM) get the full range; A is the channel the
                   shader reads: DXT5 alpha keeps 8-bit endpoints per block, DXT1 blue had 5 bits
                   shared with the two other channels' block fit)

--ripples <wavelength m> --metres <repeat m> --ripple-amount <0..1> --ripple-depth <m> (GROUND-PBR-ROCK, sand):
adds wind ripples to the height and the normal map, generated here (our own, GPL): an asymmetric ripple
profile (gentle stoss, steep lee) along a fixed wind direction, with a whole number of crests across the
tile so it still wraps, bent and faded by wrapped low-frequency noise. --ripple-depth is the relief depth
the catalog gives the set (pomDepth), so the normal map's ripples match the parallax's.

Build-DefaultContent.ps1 encodes them into op_ground_materials.pbo (DXT1 / DXT5 / DXT5); the terrain
shader tiles them in metres (terrain.wgsl ground_pbr, catalog ground-pbr.json).
"""

import argparse
from pathlib import Path

import numpy as np
from PIL import Image


def find(folder: Path, *keys: str) -> Path:
    for key in keys:
        hits = sorted(p for p in folder.iterdir() if key in p.name.lower() and p.suffix.lower() in (".png", ".jpg"))
        if hits:
            return hits[0]
    raise SystemExit(f"{folder}: no map matching {keys}")


def load_float(path: Path, size: int) -> np.ndarray:
    """A single-channel map at full precision (16-bit PNG kept 16-bit), resized in float."""
    img = Image.open(path)
    if img.mode in ("I;16", "I;16B", "I"):
        a = np.asarray(img, dtype=np.float32) / 65535.0
    elif img.mode == "F":
        a = np.asarray(img, dtype=np.float32)
    else:
        a = np.asarray(img.convert("L"), dtype=np.float32) / 255.0
    return np.asarray(Image.fromarray(a, "F").resize((size, size), Image.LANCZOS), np.float32)


def load(path: Path, size: int, mode: str) -> np.ndarray:
    img = Image.open(path)
    if img.mode in ("I;16", "I;16B", "I", "F"):
        a = np.asarray(img, dtype=np.float32)
        a = a / (65535.0 if a.max() > 255 else 255.0)
        img = Image.fromarray(np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8), "L")
    img = img.convert(mode).resize((size, size), Image.LANCZOS)
    return np.asarray(img, np.uint8)


def wrapped_noise(size: int, freqs: int, rng: np.random.Generator) -> np.ndarray:
    """Smooth noise that wraps: a sum of whole-number Fourier terms, 0..1."""
    u = np.arange(size, dtype=np.float32) / size
    x, y = np.meshgrid(u, u)
    f = np.zeros((size, size), np.float32)
    for _ in range(24):
        fx, fy = rng.integers(-freqs, freqs + 1, 2)
        if fx == 0 and fy == 0:
            continue
        amp = 1.0 / np.hypot(fx, fy)
        f += amp * np.cos(2 * np.pi * (fx * x + fy * y) + rng.uniform(0, 2 * np.pi))
    f -= f.min()
    return f / max(f.max(), 1e-6)


def ripples(size: int, metres: float, wavelength: float, seed: int):
    """Wind ripples over one repeat: height 0..1 and its gradient (per metre, per unit height)."""
    rng = np.random.default_rng(seed)
    # a whole number of crests across the tile along a fixed direction (wraps exactly)
    crests = metres / wavelength
    cx, cy = round(crests * 0.8), round(crests * 0.6)
    u = np.arange(size, dtype=np.float32) / size
    x, y = np.meshgrid(u, u)
    warp = wrapped_noise(size, 3, rng) * 2.0 - 1.0
    phase = 2 * np.pi * (cx * x + cy * y) + warp * 2.6
    # asymmetric profile: a long gentle stoss and a short lee (a skewed sine), crests sharpened
    t = phase / (2 * np.pi)
    t = t - np.floor(t)
    prof = np.where(t < 0.72, t / 0.72, (1.0 - t) / 0.28)
    prof = prof * prof * (3 - 2 * prof)
    # ripples fade in patches and break where the noise says so (trodden, sheltered)
    fade = np.clip((wrapped_noise(size, 2, rng) - 0.25) / 0.5, 0.0, 1.0)
    fade = fade * fade * (3 - 2 * fade)
    r = prof * (0.35 + 0.65 * fade)
    # gradient by wrapped central differences, per metre of ground
    dx = (np.roll(r, -1, axis=1) - np.roll(r, 1, axis=1)) * size / (2.0 * metres)
    dy = (np.roll(r, -1, axis=0) - np.roll(r, 1, axis=0)) * size / (2.0 * metres)
    return r.astype(np.float32), (dx.astype(np.float32), dy.astype(np.float32))


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("asset", type=Path)
    ap.add_argument("out", type=Path)
    ap.add_argument("name")
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--ripples", type=float, default=0.0, help="ripple wavelength in metres (0 = none)")
    ap.add_argument("--metres", type=float, default=0.0, help="the set's repeat in metres (for --ripples)")
    ap.add_argument("--ripple-amount", type=float, default=0.5, help="share of the height range the ripples take")
    ap.add_argument("--ripple-depth", type=float, default=0.03, help="the catalog's pomDepth for this set, metres")
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--height-from-normal", action="store_true",
                    help="integrate the height from the normal map (a scan whose only height is a flat Bump)")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    size = a.size

    colour = load(find(a.asset, "_diff_", "_diffuse_", "_col_", "_color_", "_color.", "_basecolor."), size, "RGB")
    Image.fromarray(colour).save(a.out / f"{a.name}_co.jpg", quality=93, subsampling=0)

    n = load(find(a.asset, "_nor_gl_", "_normalgl.", "_normal."), size, "RGB").astype(np.float32) / 255.0 * 2.0 - 1.0
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
    enc = lambda v: np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    nohq = np.zeros((size, size, 4), np.uint8)
    nohq[..., 1] = enc(-n[..., 1])  # OpenGL y up -> DirectX y down
    nohq[..., 2] = enc(n[..., 2])
    nohq[..., 3] = enc(n[..., 0])
    Image.fromarray(nohq, "RGBA").save(a.out / f"{a.name}_nohq.png", optimize=True)

    # (ambientCG sets name their maps _Color / _NormalGL / _Roughness / _Displacement and may ship no AO: white;
    #  Megascans surfaces _BaseColor / _Normal (OpenGL) / _AO / _Displacement, or only _Bump for the height)
    try:
        ao = load(find(a.asset, "_ao_", "_ambientocclusion.", "_ao."), size, "L")
    except SystemExit:
        ao = np.full((size, size), 255, np.uint8)
    rough = load(find(a.asset, "_rough_", "_roughness."), size, "L")
    if a.height_from_normal:
        import sys
        sys.path.insert(0, str(Path(__file__).resolve().parent))
        from build_forest_ground import height_from_normal
        disp = height_from_normal(np.clip((n * 0.5 + 0.5) * 255.0, 0, 255)).astype(np.float32)
    else:
        disp = load_float(find(a.asset, "_disp_", "_height_", "_displacement.", "_bump."), size)
    lo, hi = np.percentile(disp, 0.5), np.percentile(disp, 99.5)
    hn = np.clip((disp - lo) / max(hi - lo, 1e-6), 0.0, 1.0)
    if a.ripples > 0.0:
        if a.metres <= 0.0:
            raise SystemExit("--ripples needs --metres")
        r, (gx, gy) = ripples(size, a.metres, a.ripples, a.seed)
        k = a.ripple_amount
        hn = (1.0 - k) * hn + k * r
        # the ripples' own slope (metres per metre) on top of the photographed normal (UDN blend)
        amp = k * a.ripple_depth
        n[..., 0] -= gx * amp
        n[..., 1] += gy * amp  # n is OpenGL (y up); the image's rows run down
        n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
        nohq[..., 1] = enc(-n[..., 1])
        nohq[..., 2] = enc(n[..., 2])
        nohq[..., 3] = enc(n[..., 0])
        Image.fromarray(nohq, "RGBA").save(a.out / f"{a.name}_nohq.png", optimize=True)
    height = np.clip(hn * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(np.dstack([ao, rough, height, height]), "RGBA").save(a.out / f"{a.name}_arh.png", optimize=True)

    mean = colour.reshape(-1, 3).mean(0)
    print(f"{a.name}: {a.asset.name} at {size}, mean sRGB {mean.round(1)}, rough {rough.mean():.0f}, ao {ao.mean():.0f}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
