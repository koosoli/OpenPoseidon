#!/usr/bin/env python3
"""GRASS-PLANTS: build the near-ring meadow plant cards from CC0 Poly Haven plant models.

    python scripts/build_grass_plant_atlas.py --source D:/OpenPoseidonAssets/polyhaven --survey D:/tmp/cards
    python scripts/build_grass_plant_atlas.py --source D:/OpenPoseidonAssets/polyhaven
    python scripts/build_grass_plant_atlas.py --source D:/OpenPoseidonAssets/polyhaven --check

Each card is one Poly Haven plant variant (Poly Haven lays several side by side in one glTF),
rasterised here in software -- no Blender needed -- from its glTF: orthographic, seen from the
side and 12 degrees above, ALBEDO only (the base-colour texel, the game lights it), alpha from the
model's own opacity map, the plant's base on the card's bottom edge. 2x supersampled, colour
dilated into the transparent texels so the mip chain does not pull a dark fringe in.

The game loads assets/grass/plants/plant-<k>.png (RGBA, 512x512) as extra layers behind the
photo-clump layers of the tuft atlas, only under WGR_GRASS_PLANTS=1 (TerrainWgpu::UploadGrassTuft).
The per-card world size and kind live in the shader table PLANT_CARDS (grass.wgsl); `--check`
verifies both that the PNGs are reproducible and that the shader table matches PLANTS below.

The sources are NOT in git (raw downloads live under D:/OpenPoseidonAssets/polyhaven/<asset>/);
all of them are CC0 (polyhaven.com/license).
"""

from __future__ import annotations

import argparse
import base64
import hashlib
import json
import math
import pathlib
import re
import struct
import sys
from io import BytesIO

import numpy as np
from PIL import Image

ROOT = pathlib.Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "assets" / "grass" / "plants"
SHADER = ROOT / "engine" / "WgpuRenderer" / "rust" / "src" / "grass" / "grass.wgsl"
RECIPE_VERSION = 1
RES = 512
SS = 2
ELEVATION_DEG = 12.0

# (asset, object index in the glTF scene, kind, world scale, dry) -> one layer each, in this order.
# kind: 0 low broadleaf / clover, 1 flower, 2 tall seed-head grass, 3 rosette, 4 dry stalk.
# `scale` brings a Poly Haven specimen to the size the plant stands in a Central-European hay
# meadow (it has to clear the OFP blade layer to be seen at all); `dry` swaps the model's albedo
# for its *_dry_diff map (grass_medium_01 ships one): ripe straw stalks from the same geometry.
# Chosen from the --survey contact sheet; indices are the glTF scene's root order.
PLANTS: list[tuple[str, int, int, float, bool]] = [
    # low broadleaf / clover: wood-sorrel trefoils (clover-like, two with pink flowers), dock leaves
    ("shrub_sorrel_01", 2, 0, 2.6, False),
    ("shrub_sorrel_01", 4, 0, 2.6, False),
    ("shrub_sorrel_01", 5, 0, 2.6, False),
    ("weed_plant_02", 0, 0, 1.3, False),
    ("weed_plant_02", 3, 0, 1.3, False),
    # rosettes: dandelion in flower and without
    ("dandelion_01", 0, 3, 1.6, False),
    ("dandelion_01", 1, 3, 1.6, False),
    ("dandelion_01", 3, 3, 1.6, False),
    # wildflowers: yellow (celandine ~ buttercup, stinkkruid buttons), white (heliophila stars),
    # pink-purple (periwinkle ~ knapweed / campion height)
    ("celandine_01", 2, 1, 2.0, False),
    ("celandine_01", 3, 1, 2.0, False),
    ("flower_stinkkruid", 1, 1, 1.8, False),
    ("flower_heliophila", 1, 1, 1.0, False),
    ("flower_heliophila", 2, 1, 1.4, False),
    ("periwinkle_plant", 0, 1, 1.6, False),
    ("periwinkle_plant", 4, 1, 1.8, False),
    # tall seed-head grasses standing above the blade layer
    ("grass_medium_01", 3, 2, 2.2, False),
    ("grass_medium_01", 4, 2, 2.0, False),
    ("grass_medium_01", 5, 2, 2.2, False),
    # dry stalks: the same seeding culms with the dry albedo
    ("grass_medium_01", 4, 4, 2.0, True),
    ("grass_medium_01", 15, 4, 2.6, True),
]

ALPHA_FILES = ("_alpha_2k.png", "_opacity_2k.png", "_alpha_2k.jpg")


def _accessor(gltf, blob, index):
    acc = gltf["accessors"][index]
    view = gltf["bufferViews"][acc["bufferView"]]
    comps = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[acc["type"]]
    dtype = {5126: np.float32, 5125: np.uint32, 5123: np.uint16, 5121: np.uint8}[acc["componentType"]]
    offset = view.get("byteOffset", 0) + acc.get("byteOffset", 0)
    stride = view.get("byteStride", 0)
    item = np.dtype(dtype).itemsize * comps
    if stride and stride != item:
        raw = np.frombuffer(blob, np.uint8, count=stride * acc["count"], offset=offset).reshape(acc["count"], stride)
        return raw[:, :item].copy().view(dtype).reshape(acc["count"], comps)
    return np.frombuffer(blob, dtype, count=acc["count"] * comps, offset=offset).reshape(acc["count"], comps)


def _node_matrix(node):
    if "matrix" in node:
        return np.asarray(node["matrix"], np.float64).reshape(4, 4).T
    t = np.asarray(node.get("translation", [0, 0, 0]), np.float64)
    x, y, z, w = node.get("rotation", [0, 0, 0, 1])
    s = np.asarray(node.get("scale", [1, 1, 1]), np.float64)
    r = np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)],
    ])
    m = np.eye(4)
    m[:3, :3] = r * s
    m[:3, 3] = t
    return m


def _find(folder: pathlib.Path, uri: str) -> pathlib.Path:
    """The glTF's image, or the same map as a PNG beside the glTF (older downloads)."""
    name = pathlib.PurePosixPath(uri)
    for cand in (folder / uri, folder / name.name, folder / name.with_suffix(".png").name):
        if cand.is_file():
            return cand
    raise SystemExit(f"{folder}: no {uri}")


class Model:
    def __init__(self, source: pathlib.Path, asset: str, dry: bool = False):
        folder = source / asset
        path = folder / f"{asset}_2k.gltf"
        self.gltf = json.loads(path.read_text())
        uri = self.gltf["buffers"][0]["uri"]
        self.blob = base64.b64decode(uri.split(",", 1)[1]) if uri.startswith("data:") else (folder / uri).read_bytes()
        mat = self.gltf["materials"][0]
        tex = mat["pbrMetallicRoughness"]["baseColorTexture"]["index"]
        img = self.gltf["images"][self.gltf["textures"][tex]["source"]]["uri"]
        if dry:
            img = f"{asset}_dry_diff_2k.png"
        self.albedo = np.asarray(Image.open(_find(folder, img)).convert("RGB"), np.float32)
        alpha = next((d / f"{asset}{s}" for s in ALPHA_FILES for d in (folder / "textures", folder)
                      if (d / f"{asset}{s}").is_file()), None)
        if alpha is None:
            raise SystemExit(f"{asset}: no alpha map in {folder / 'textures'}")
        a = Image.open(alpha).convert("L").resize(self.albedo.shape[1::-1], Image.BILINEAR)
        self.alpha = np.asarray(a, np.float32) / 255.0
        self.roots = self.gltf["scenes"][0]["nodes"]

    def triangles(self, root_index: int):
        pos, uv = [], []
        stack = [(self.roots[root_index], np.eye(4))]
        while stack:
            n, parent = stack.pop()
            node = self.gltf["nodes"][n]
            m = parent @ _node_matrix(node)
            for c in node.get("children", []):
                stack.append((c, m))
            if "mesh" not in node:
                continue
            for prim in self.gltf["meshes"][node["mesh"]]["primitives"]:
                p = _accessor(self.gltf, self.blob, prim["attributes"]["POSITION"]).astype(np.float64)
                t = _accessor(self.gltf, self.blob, prim["attributes"]["TEXCOORD_0"]).astype(np.float64)
                idx = _accessor(self.gltf, self.blob, prim["indices"]).reshape(-1, 3).astype(np.int64)
                p = (np.c_[p, np.ones(len(p))] @ m.T)[:, :3]
                pos.append(p[idx])
                uv.append(t[idx])
        return np.concatenate(pos), np.concatenate(uv)


def rasterise(model: Model, root_index: int, scale: float = 1.0):
    """RGBA card + its full side in metres (the base sits on the bottom edge)."""
    tri, uv = model.triangles(root_index)
    tri = tri * scale
    e = math.radians(ELEVATION_DEG)
    right = np.array([1.0, 0.0, 0.0])
    up = np.array([0.0, math.cos(e), -math.sin(e)])
    fwd = np.array([0.0, -math.sin(e), -math.cos(e)])
    sx, sy, sz = tri @ right, tri @ up, tri @ fwd
    lo_x, hi_x, lo_y, hi_y = sx.min(), sx.max(), sy.min(), sy.max()
    side = max(hi_x - lo_x, hi_y - lo_y) * 1.02
    n = RES * SS
    cx = (lo_x + hi_x) / 2
    px = (sx - cx) / side * n + n / 2
    py = n - (sy - lo_y) / side * n - 0.5 * SS  # base one texel above the bottom edge
    depth = np.full((n, n), np.inf, np.float32)
    rgb = np.zeros((n, n, 3), np.float32)
    cov = np.zeros((n, n), np.float32)
    th, tw = model.albedo.shape[:2]
    for k in range(len(tri)):
        x, y, z = px[k], py[k], sz[k]
        x0, x1 = int(max(math.floor(x.min()), 0)), int(min(math.ceil(x.max()), n - 1))
        y0, y1 = int(max(math.floor(y.min()), 0)), int(min(math.ceil(y.max()), n - 1))
        if x1 < x0 or y1 < y0:
            continue
        d = (y[1] - y[2]) * (x[0] - x[2]) + (x[2] - x[1]) * (y[0] - y[2])
        if abs(d) < 1e-12:
            continue
        gx, gy = np.meshgrid(np.arange(x0, x1 + 1) + 0.5, np.arange(y0, y1 + 1) + 0.5)
        w0 = ((y[1] - y[2]) * (gx - x[2]) + (x[2] - x[1]) * (gy - y[2])) / d
        w1 = ((y[2] - y[0]) * (gx - x[2]) + (x[0] - x[2]) * (gy - y[2])) / d
        w2 = 1.0 - w0 - w1
        inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if not inside.any():
            continue
        u = w0 * uv[k, 0, 0] + w1 * uv[k, 1, 0] + w2 * uv[k, 2, 0]
        v = w0 * uv[k, 0, 1] + w1 * uv[k, 1, 1] + w2 * uv[k, 2, 1]
        ti = np.clip((v % 1.0) * th, 0, th - 1).astype(np.int64)
        tj = np.clip((u % 1.0) * tw, 0, tw - 1).astype(np.int64)
        a = model.alpha[ti, tj]
        zz = w0 * z[0] + w1 * z[1] + w2 * z[2]
        sub_d = depth[y0:y1 + 1, x0:x1 + 1]
        keep = inside & (a >= 0.5) & (zz < sub_d)
        if not keep.any():
            continue
        sub_d[keep] = zz[keep]
        rgb[y0:y1 + 1, x0:x1 + 1][keep] = model.albedo[ti[keep], tj[keep]]
        cov[y0:y1 + 1, x0:x1 + 1][keep] = 1.0
    # 2x2 box down: colour weighted by coverage, alpha = coverage fraction.
    c = cov.reshape(RES, SS, RES, SS).sum((1, 3))
    col = (rgb * cov[..., None]).reshape(RES, SS, RES, SS, 3).sum((1, 3)) / np.maximum(c, 1e-6)[..., None]
    alpha = c / (SS * SS)
    col = _dilate(col, alpha > 0)
    out = np.dstack([np.clip(col + 0.5, 0, 255), np.clip(alpha * 255 + 0.5, 0, 255)]).astype(np.uint8)
    return out, side, (hi_y - lo_y)


def _dilate(col: np.ndarray, valid: np.ndarray, rounds: int = 24) -> np.ndarray:
    col = col.copy()
    valid = valid.copy()
    for _ in range(rounds):
        if valid.all():
            break
        acc = np.zeros_like(col)
        cnt = np.zeros(valid.shape, np.float32)
        for dy, dx in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            sv = np.roll(valid, (dy, dx), (0, 1))
            acc += np.roll(col, (dy, dx), (0, 1)) * sv[..., None]
            cnt += sv
        grow = (~valid) & (cnt > 0)
        col[grow] = acc[grow] / cnt[grow][:, None]
        valid |= grow
    if not valid.all():
        col[~valid] = col[valid].mean(0)
    return col


def survey(source: pathlib.Path, out: pathlib.Path, assets: list[str]) -> None:
    out.mkdir(parents=True, exist_ok=True)
    tiles = []
    for asset in assets:
        model = Model(source, asset)
        for i in range(len(model.roots)):
            rgba, side, height = rasterise(model, i)
            Image.fromarray(rgba).save(out / f"{asset}-{i}.png")
            tiles.append((f"{asset}-{i} h{height:.2f}m", rgba))
            print(f"  {asset}-{i}: card {side:.2f} m, plant height {height:.2f} m", flush=True)
    cols = 8
    rows = math.ceil(len(tiles) / cols)
    sheet = Image.new("RGB", (cols * 256, rows * 276), (120, 140, 190))
    from PIL import ImageDraw
    draw = ImageDraw.Draw(sheet)
    for k, (label, rgba) in enumerate(tiles):
        im = Image.fromarray(rgba).resize((256, 256), Image.LANCZOS)
        x, y = (k % cols) * 256, (k // cols) * 276
        sheet.paste(im, (x, y + 20), im)
        draw.text((x + 4, y + 4), label, fill=(0, 0, 0))
    sheet.save(out / "survey.png")
    print(f"survey sheet: {out / 'survey.png'}")


def build(source: pathlib.Path):
    models: dict[tuple[str, bool], Model] = {}
    outputs, table = [], []
    for k, (asset, index, kind, scale, dry) in enumerate(PLANTS):
        if (asset, dry) not in models:
            models[(asset, dry)] = Model(source, asset, dry)
        model = models[(asset, dry)]
        rgba, side, height = rasterise(model, index, scale)
        buffer = BytesIO()
        Image.fromarray(rgba).save(buffer, format="PNG", optimize=False, compress_level=6)
        outputs.append((f"plant-{k}.png", buffer.getvalue()))
        table.append((round(side, 3), kind))
    return outputs, table


def shader_table(table) -> str:
    rows = ", ".join(f"vec2<f32>({side:.3f}, {float(kind):.1f})" for side, kind in table)
    return f"const PLANT_CARDS = array<vec2<f32>, {len(table)}>({rows});"


def main(argv: list[str]) -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=pathlib.Path, required=True, help="Poly Haven download folder")
    parser.add_argument("--survey", type=pathlib.Path, help="render every variant of every asset here instead")
    parser.add_argument("--assets", nargs="*", default=[])
    parser.add_argument("--check", action="store_true", help="verify without writing")
    args = parser.parse_args(argv)
    if args.survey:
        survey(args.source, args.survey, args.assets)
        return 0
    outputs, table = build(args.source)
    want = shader_table(table)
    src = SHADER.read_text(encoding="utf-8")
    have = re.search(r"const PLANT_CARDS = array<vec2<f32>, \d+>\([^;]*\);", src)
    print(f"recipe v{RECIPE_VERSION}, {len(outputs)} cards")
    print(f"  shader table: {'ok' if have and have.group(0) == want else 'DRIFT -> ' + want}")
    drift = not (have and have.group(0) == want)
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    for name, data in outputs:
        path = OUT_DIR / name
        if args.check:
            state = "ok" if path.is_file() and path.read_bytes() == data else "DRIFT"
            drift = drift or state == "DRIFT"
        else:
            path.write_bytes(data)
            state = "written"
        print(f"  {name:<14} {len(data):7} bytes  {hashlib.sha256(data).hexdigest()[:16]}  {state}")
    return 1 if (drift and args.check) else 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
