#!/usr/bin/env python3
"""GRASS-LOOK2: build the near-LOD blade layers from Poly Haven's grass_medium_02 (CC0).

    python scripts/build_grass_blade_atlas_look2.py --source D:/OpenPoseidonAssets/polyhaven/grass_medium_02
    python scripts/build_grass_blade_atlas_look2.py --source ... --check

Same contract as build_grass_blade_atlas.py (deterministic, no manual step), different source:
grass_medium_02 is a 2K sheet of ten photographed meadow-grass blades (green, curling, with dry
tips and flecks, two dead ones). The renderer wants 8 OPAQUE layers of 64x256, tip at row 0
(blade_uv.y = 0 at the tip): the ribbon geometry is the silhouette, the layer the surface.

Each blade is UNWRAPPED: walked along its long axis from its widest cross-section, following one
contiguous mask run per row (a forked tip or a crossing neighbour would otherwise pull background
into the ribbon), and every cross-section resampled to the full layer width with an 8% inset so
the alpha fringe never becomes the ribbon edge. The narrow end is the tip.

The sources are NOT in git (docs/assets/source-registry.yaml records URL, licence and hashes);
the eight derived PNGs are, in assets/grass/look2/.
"""

from __future__ import annotations

import argparse
import hashlib
import pathlib
import sys
from collections import deque
from io import BytesIO

import numpy as np
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[1]
SOURCE_ID = "polyhaven-grass-medium-02"
OUT_DIR = ROOT / "assets" / "grass" / "look2"
RECIPE_VERSION = 1
LAYER_W, LAYER_H, LAYERS = 64, 256, 8
ALPHA_THRESHOLD = 128
MIN_AREA_COARSE = 500  # components on the 4x-reduced mask; drops specks and fringe islands
MAX_CENTRE_JUMP = 40  # source px a blade's centre may move between rows before it is "lost"

# Layer -> blade, by the blade's rank when sorted by (area desc, x). The ABI groups layers
# 0..3 grass, 4..5 weed (broad), 6..7 flower stem (thin): see blade_atlas.rs SPECIES_*.
#   rank: 0 broad forked  1 long stock  2 fine  3 tall wisp  4/5 short broad  6 dead straw
#         7 thin wavy (dry)  8 short  9 hair-thin (dry)
# The dead straw blade (6) is left out: LOOK2 makes dead blades procedurally per blade.
LAYER_RANKS = (2, 1, 0, 3, 4, 8, 7, 9)


def components(mask: np.ndarray, step: int = 4) -> tuple[np.ndarray, list[int]]:
    """8-connected labelling on a reduced mask (deterministic BFS, row-major seed order)."""
    small = mask[::step, ::step]
    labels = np.zeros(small.shape, np.int32)
    areas: list[tuple[int, int, int]] = []
    count = 0
    for y in range(small.shape[0]):
        for x in range(small.shape[1]):
            if not small[y, x] or labels[y, x]:
                continue
            count += 1
            queue = deque([(y, x)])
            labels[y, x] = count
            area, min_x = 0, x
            while queue:
                cy, cx = queue.popleft()
                area += 1
                min_x = min(min_x, cx)
                for dy in (-1, 0, 1):
                    for dx in (-1, 0, 1):
                        yy, xx = cy + dy, cx + dx
                        if 0 <= yy < small.shape[0] and 0 <= xx < small.shape[1] and small[yy, xx] and not labels[yy, xx]:
                            labels[yy, xx] = count
                            queue.append((yy, xx))
            areas.append((area, min_x, count))
    full = np.repeat(np.repeat(labels, step, 0), step, 1)[: mask.shape[0], : mask.shape[1]]
    ranked = [n for area, min_x, n in sorted(areas, key=lambda a: (-a[0], a[1])) if area >= MIN_AREA_COARSE]
    return full, ranked


def runs(row: np.ndarray) -> list[tuple[int, int]]:
    xs = np.flatnonzero(row)
    if xs.size < 2:
        return []
    cuts = np.flatnonzero(np.diff(xs) > 1)
    return [(int(s[0]), int(s[-1])) for s in np.split(xs, cuts + 1) if s.size >= 2]


def unwrap(albedo: np.ndarray, blade: np.ndarray) -> np.ndarray:
    ys, xs = np.nonzero(blade)
    if (xs.max() - xs.min()) > (ys.max() - ys.min()):  # lying blade: walk columns
        blade = blade.T
        albedo = albedo.transpose(1, 0, 2)
    y0, y1 = int(np.flatnonzero(blade.any(1))[0]), int(np.flatnonzero(blade.any(1))[-1])
    start = int(np.argmax(blade.sum(1)))
    spans: dict[int, tuple[int, int]] = {}
    for direction in (-1, 1):
        prev = None
        y = start if direction == -1 else start + 1
        while y0 <= y <= y1:
            row_runs = runs(blade[y])
            if row_runs:
                if prev is None:
                    pick = max(row_runs, key=lambda r: (r[1] - r[0], -r[0]))
                else:
                    centre = (prev[0] + prev[1]) / 2
                    pick = min(row_runs, key=lambda r: (abs((r[0] + r[1]) / 2 - centre), r[0]))
                    if abs((pick[0] + pick[1]) / 2 - centre) > MAX_CENTRE_JUMP:
                        break
                spans[y] = pick
                prev = pick
            y += direction
    rows, widths = [], []
    for y in range(min(spans), max(spans) + 1):
        if y not in spans:
            rows.append(None)
            widths.append(0.0)
            continue
        lo, hi = spans[y][0] + 0.5, spans[y][1] - 0.5
        inset = (hi - lo) * 0.08
        u = np.linspace(lo + inset, hi - inset, LAYER_W)
        xi = np.clip(np.round(u).astype(np.int64), 0, albedo.shape[1] - 1)
        rows.append(albedo[y, xi].astype(np.float32))
        widths.append(hi - lo)
    last = None
    for i, row in enumerate(rows):  # a row the walk skipped repeats its neighbour
        if row is None:
            rows[i] = last
        else:
            last = row
    first = next(r for r in rows if r is not None)
    image = np.stack([first if r is None else r for r in rows])
    w = np.asarray(widths, np.float32)
    n = max(len(w) // 8, 1)
    if w[:n].mean() > w[-n:].mean():  # the wide end is the root: put the narrow tip at row 0
        image = image[::-1]
    out = Image.fromarray(np.clip(image + 0.5, 0, 255).astype(np.uint8)).resize((LAYER_W, LAYER_H), Image.LANCZOS)
    rgba = np.dstack([np.asarray(out), np.full((LAYER_H, LAYER_W), 255, np.uint8)])
    return rgba


def build(source: pathlib.Path) -> list[tuple[str, bytes]]:
    albedo = np.asarray(Image.open(source / "grass_medium_02_diff_2k.png").convert("RGB"))
    mask = np.asarray(Image.open(source / "grass_medium_02_alpha_2k.png").convert("L")) >= ALPHA_THRESHOLD
    labels, ranked = components(mask)
    if len(ranked) <= max(LAYER_RANKS):
        raise SystemExit(f"only {len(ranked)} blades found in {source}, need {max(LAYER_RANKS) + 1}")
    outputs = []
    for layer, rank in enumerate(LAYER_RANKS):
        rgba = unwrap(albedo, (labels == ranked[rank]) & mask)
        buffer = BytesIO()
        Image.fromarray(rgba).save(buffer, format="PNG", optimize=False, compress_level=6)
        outputs.append((f"meadow-grass-blade-{layer}.png", buffer.getvalue()))
    return outputs


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=pathlib.Path, required=True,
                        help="folder holding grass_medium_02_diff_2k.png and grass_medium_02_alpha_2k.png")
    parser.add_argument("--check", action="store_true", help="verify without writing")
    args = parser.parse_args(argv)
    outputs = build(args.source)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    print(f"recipe v{RECIPE_VERSION}, source {SOURCE_ID}")
    drift = False
    for name, data in outputs:
        path = OUT_DIR / name
        digest = hashlib.sha256(data).hexdigest()
        if args.check:
            state = "ok" if path.is_file() and path.read_bytes() == data else "DRIFT"
            drift = drift or state == "DRIFT"
        else:
            path.write_bytes(data)
            state = "written"
        print(f"  {name:<28} {len(data):7} bytes  {digest[:16]}  {state}")
    return 1 if drift else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
