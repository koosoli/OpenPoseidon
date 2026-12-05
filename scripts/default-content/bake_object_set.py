"""TEX-UPGRADE: bake a retail OBJECT texture's replacement from committed CC0 ground-format sets.

Usage: python scripts/default-content/bake_object_set.py --spec content/default-packs/visual/object-upgrades.json \\
           --sets content/default-packs/visual/source/ground-pbr --out build/default-content/generated/objects

An object texture is mapped by the model's own UVs (the terrain's metre tiling and hex-tiling do not reach it), so the
anti-repeat work is baked: per entry, `repeats` x `repeats` copies of the base set make one super-tile of `size` px
(default 2048; a retail texture stretched over a whole rock gets more, smaller repeats), a variant set is laid in by wrapped low-frequency noise with a height blend (its own patches, no seam),
a wrapped macro field varies brightness and hue across the super-tile, and the albedo is graded toward the retail
texture's mean colour (`target`, sRGB, `tone` 0..1) so the island keeps its colours. Outputs per entry:

  <name>_co.png    albedo, sRGB, the set's AO multiplied in (aoStrength)
  <name>_nohq.png  the engine's _nohq layout: R = HEIGHT (the object shader's parallax reads R; 0 = no relief),
                   G = y down (DirectX), B = z, A = x
  <name>_arh.png   the set's AO / roughness / height, tiled and blended like the rest, in ground-pbr.json's ARH layout
                   (R = AO, G = roughness, B = A = height): OFP-MATERIALS binds it in the SMDI lane by name

Everything wraps: the noise fields are whole-number Fourier sums over the super-tile, so the result tiles exactly as
the retail texture did.

OFP-BUILDINGS-V2 (2026-11-23): an entry with `motif` is not a square repeat of a ground set but a remap of a
photographed TILE or BRICK set onto the retail texture's own layout (ofp_building_motifs.py): `roof_beaver` lays the
set's tile rows, one per retail row, squashed to the retail row rhythm and slid along so its tile joints fall on the
retail joints; `pier_brick` scales the set to the retail courses and lays it on the pier's two faces. The colour is
re-graded per tile / per layer to the retail palette (`target`, `tone`), our dirt overlay goes on top, the height
goes to the normal map's R as for every entry. `pack` names the pack an entry belongs to (default "visual",
@OP_VisualUpgrade); Build-DefaultContent.ps1 bakes only those, Build-FabBuildings.ps1 the "fab-buildings" ones.
"""

import argparse
import json
from pathlib import Path

import sys

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))


def wrapped_noise(size: int, lo: int, hi: int, rng: np.random.Generator, terms: int = 32) -> np.ndarray:
    u = np.arange(size, dtype=np.float32) / size
    x, y = np.meshgrid(u, u)
    f = np.zeros((size, size), np.float32)
    for _ in range(terms):
        fx, fy = rng.integers(-hi, hi + 1, 2)
        r = np.hypot(fx, fy)
        if r < lo or r > hi:
            continue
        f += (1.0 / r) * np.cos(2 * np.pi * (fx * x + fy * y) + rng.uniform(0, 2 * np.pi))
    f -= f.min()
    return f / max(f.max(), 1e-6)


def load_set(folder: Path, name: str, tile_px: int = 1024):
    def img(path, mode):
        im = Image.open(path).convert(mode)
        if im.width != tile_px:
            im = im.resize((tile_px, tile_px), Image.LANCZOS)
        return np.asarray(im, np.float32) / 255.0
    co = img(folder / f"{name}_co.jpg", "RGB")
    nohq = img(folder / f"{name}_nohq.png", "RGBA")
    arh = img(folder / f"{name}_arh.png", "RGBA")
    # back to a tangent-space vector, x right, y DOWN (DirectX rows), z out
    n = np.dstack([nohq[..., 3] * 2 - 1, nohq[..., 1] * 2 - 1, nohq[..., 2] * 2 - 1])
    return co, n, arh[..., 0], arh[..., 3], arh[..., 1]


def tile(a: np.ndarray, k: int) -> np.ndarray:
    reps = (k, k) + (1,) * (a.ndim - 2)
    return np.tile(a, reps)


def srgb_to_lin(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def lin_to_srgb(c):
    c = np.clip(c, 0, 1)
    return np.where(c <= 0.0031308, c * 12.92, 1.055 * np.power(c, 1 / 2.4) - 0.055)


def graded(co: np.ndarray, e: dict) -> np.ndarray:
    """One set's albedo in linear light, graded toward the retail mean (each set on its own, so a variant patch
    differs in structure, not in colour)."""
    lin = srgb_to_lin(co)
    if e.get("target"):
        tgt = srgb_to_lin(np.asarray(e["target"], np.float32) / 255.0)
        mean = lin.reshape(-1, 3).mean(0)
        lin = lin * ((tgt / np.maximum(mean, 1e-4)) ** float(e.get("tone", 0.7)))
    return lin


def bake(e: dict, sets: Path, out: Path) -> None:
    if e.get("motif"):
        import bake_building_motif
        bake_building_motif.bake(e, sets, out)
        return
    k = int(e.get("repeats", 2))
    rng = np.random.default_rng(int(e.get("seed", 7)))
    tile_px = int(e.get("size", 2048)) // k  # the super-tile stays `size` px: more repeats = smaller tiles
    co, n, ao, h, rough = load_set(sets, e["base"], tile_px)
    co = graded(co, e)
    co, n, ao, h, rough = tile(co, k), tile(n, k), tile(ao, k), tile(h, k), tile(rough, k)
    size = co.shape[0]
    if e.get("variant"):
        vco, vn, vao, vh, vrough = load_set(sets, e["variant"], tile_px)
        vco = graded(vco, e)
        vco, vn, vao, vh, vrough = (tile(a, k) for a in (vco, vn, vao, vh, vrough))
        # patches a little larger than one repeat; the height blend lets the higher set's stones win at the edge
        mask = wrapped_noise(size, 1, max(2, k + 1), rng)
        amount = float(e.get("amount", 0.4))
        t = np.clip((mask - (1.0 - amount)) * 6.0 + 0.5 + (vh - h) * 1.5, 0.0, 1.0)
        t = t * t * (3 - 2 * t)
        co = co * (1 - t[..., None]) + vco * t[..., None]
        n = n * (1 - t[..., None]) + vn * t[..., None]
        ao = ao * (1 - t) + vao * t
        h = h * (1 - t) + vh * t
        rough = rough * (1 - t) + vrough * t
    lin = co
    sat = float(e.get("saturation", 1.0))
    if sat != 1.0:
        y = (lin * np.array([0.2126, 0.7152, 0.0722], np.float32)).sum(-1, keepdims=True)
        lin = y + (lin - y) * sat
    # macro: brightness (+-macro) and a slight warm/cool hue swing over the super-tile
    macro = float(e.get("macro", 0.18))
    if macro > 0:
        m1 = wrapped_noise(size, 1, 3, rng) * 2 - 1
        m2 = wrapped_noise(size, 1, 3, rng) * 2 - 1
        lin = lin * (1.0 + macro * m1)[..., None]
        lin = lin * (1.0 + 0.35 * macro * m2[..., None] * np.array([1.0, 0.2, -1.0], np.float32))
    aos = float(e.get("aoStrength", 0.6))
    lin = lin * (1.0 - aos + aos * ao)[..., None]
    co8 = np.clip(lin_to_srgb(lin) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    Image.fromarray(co8, "RGB").save(out / f"{e['name']}_co.png", optimize=True)

    s = float(e.get("normalStrength", 1.0))
    n = np.dstack([n[..., 0] * s, n[..., 1] * s, n[..., 2]])
    n /= np.maximum(np.linalg.norm(n, axis=2, keepdims=True), 1e-6)
    enc = lambda v: np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    hp = np.clip(h, 0.0, 1.0)
    # the object parallax treats R == 0 at the undisplaced uv as "no height authored"; keep a floor of 2/255
    height = np.clip(hp * 253.0 + 2.5, 2, 255).astype(np.uint8)
    nohq = np.dstack([height, enc(n[..., 1]), enc(n[..., 2]), enc(n[..., 0])])
    Image.fromarray(nohq, "RGBA").save(out / f"{e['name']}_nohq.png", optimize=True)
    u8 = lambda v: np.clip(v * 255.0 + 0.5, 0, 255).astype(np.uint8)
    h8 = u8(hp)
    arh = np.dstack([u8(ao), u8(rough), h8, h8])
    Image.fromarray(arh, "RGBA").save(out / f"{e['name']}_arh.png", optimize=True)
    print(f"{e['name']}: {e['base']}+{e.get('variant')} x{k} -> {size}px, mean sRGB {co8.reshape(-1, 3).mean(0).round(1)}")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--spec", type=Path, required=True)
    ap.add_argument("--sets", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--only", default="")
    ap.add_argument("--retail-dirt", type=Path, default=None,
                    help="LOCAL ONLY: dir of decoded retail PNGs; motif entries overlay the retail's own dirt (never commit/ship)")
    ap.add_argument("--pack", default="visual", help="bake only the entries of this pack (an entry's `pack`, default visual)")
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    spec = json.loads(a.spec.read_text())
    for e in spec["sets"]:
        if a.only and e["name"] != a.only:
            continue
        if e.get("pack", "visual") != a.pack:
            continue
        if e.get("aliasOf"):  # reuses another entry's bake (build_fab_buildings.py)
            continue
        if a.retail_dirt:
            e["_retailDirt"] = str(a.retail_dirt)
        bake(e, a.sets, a.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
