# SPDX-License-Identifier: GPL-3.0-or-later
# Technique after SmartImposter (c) its authors, MIT (D:/OPRef/SmartImposter, README "The ground blends twelve
# scanned surfaces"); see THIRD_PARTY_NOTICES.md.
"""EARTH-GROUND3: the second half of the Whole World ground-material atlas (layers 8..15).

The engine stacks assets/earth/ground/earth_ground3_layers.png (2048 x 2048, made here) under
earth_ground_layers.png (Prepare-EarthGroundMaterials.py) into one 2048 x 4096 texture, so atlas layer i is at
column i % 4, rows 2 (i // 4) and 2 (i // 4) + 1 of 512-texel tiles, exactly as before. Same encoding as the first
half: top tile RGB = colour detail / 2 (linear, mean 1 over a wide wrap blur), A = height (the set's displacement
map, stretched over its 0.5th..99.5th percentile: the parallax march and the height blend read it); bottom tile RG =
OpenGL normal xy * 0.5 + 0.5, B = cavity / 2, A = 1.

Layers (local slot = atlas layer - 8):
  8 moss         CC0 sparse_grass          Fab: Mossy Grass
  9 dry grass    CC0 withered_grass        Fab: Dried Grass
 10 cliff        CC0 cliff_side (strata)
 11 snow         CC0 snow_02
 12 scree        CC0 rock_ground
 13 lichen rock  CC0 lichen_rock
 14 pebbles      CC0 river_small_rocks     Fab: Beach Pebbles
 15 wet grass    CC0 grass_ground          Fab: Wet Grass Ground

The CC0 atlas (Poly Haven, CC0 1.0) ships in git. The Megascans slots (Fab Standard License, the development guidelines rule 1g) are
written ONLY as a compiled blob, --fab-out (earth_ground3_fab.bin: "EG3F", u32 count, then per slot u32 slot and
512 x 1024 RGBA8 = the two tiles), which build_fab_ground.py packs into @OP_FabGround's op_fab_ground.pbo; the
engine overlays it on the CC0 atlas when that pack is mounted. Never commit the Fab sources or a PNG of them.

    python scripts/Prepare-EarthGround3.py [--cc0 D:/OpenPoseidonAssets/cc0-ground] [--fab D:/OpenPoseidonAssets/fab]
                                           [--out assets/earth/ground] [--fab-out <dir>]
"""
import argparse
import io
import json
import pathlib
import struct
import zipfile

import numpy as np
from PIL import Image

TILE = 512
# EARTH-MATERIAL-GROUND (round 2, owner 2026-11-30: "the same as SmartImposter, fab.com textures when we are near"): the
# Megascans sets for the FIRST half of the atlas too (Prepare-EarthGroundMaterials.py's CC0 layers 0..6), after
# SmartImposter's catalog.rs GROUND_LAYERS (Uncut_Grass, Rock_Cliff, Forest_Floor, ...). Atlas layer -> Fab listing
# folder. Round 3: 1 soil (Ploughed Soil) and 4 sand (Beach Sand) too, and two layers past the second half, 16 glacier
# ice (Icelandic Glacier) and 17 snow cliff (Snow Cliff): the engine adds two tile rows for 16..19, whose CC0 stand-ins
# are the snow and cliff scans (EngineWgpu EarthGroundMaterials), so they exist in the Fab blob alone.
FAB_FIRST_HALF = {0: "Uncut Grass", 1: "Ploughed Soil", 2: "Rough Rock Wall", 3: "Asphalt", 4: "Beach Sand",
                  5: "Forest Floor", 6: "Cobblestone", 16: "Icelandic Glacier", 17: "Snow Cliff"}
# local slot -> (name, CC0 set, Fab listing folder or None)
SLOTS = [
    ("moss", "sparse_grass", "Mossy Grass"),
    ("dry_grass", "withered_grass", "Dried Grass"),
    ("cliff", "cliff_side", "Rock Wall"),
    ("snow", "snow_02", "Fresh Windswept Snow"),
    ("scree", "rock_ground", "Icelandic Gravel"),  # SmartImposter's scree
    ("lichen_rock", "lichen_rock", "Lichened Rock Wall"),
    ("pebbles", "river_small_rocks", "Beach Pebbles"),
    ("wet_grass", "grass_ground", "Wet Grass Ground"),
]


def to_tile(im, mode):
    if im.mode in ("I;16", "I;16B", "I", "F"):
        a = np.asarray(im, dtype=np.float64)
        a = (a - a.min()) / max(a.max() - a.min(), 1e-6)
        # (as 32-bit float: some Pillow versions cannot resample 16-bit images)
        im = Image.fromarray(a.astype(np.float32), mode="F")
        im = im.resize((TILE, TILE), Image.LANCZOS)
        return np.clip(np.asarray(im, dtype=np.float64), 0.0, 1.0)
    im = im.convert(mode).resize((TILE, TILE), Image.LANCZOS)
    return np.asarray(im, dtype=np.float64) / 255.0


def srgb_to_linear(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def wrap_blur(a, radius, passes=3):
    out = a.copy()
    k = 2 * radius + 1
    for _ in range(passes):
        for axis in (0, 1):
            c = np.cumsum(np.concatenate([np.take(out, range(-radius - 1, 0), axis=axis), out,
                                          np.take(out, range(0, radius), axis=axis)], axis=axis), axis=axis)
            hi = np.take(c, range(k, k + out.shape[axis]), axis=axis)
            lo = np.take(c, range(0, out.shape[axis]), axis=axis)
            out = (hi - lo) / k
    return out


def encode(colour_srgb, height, normal_gl, ao, rough=None):
    colour = srgb_to_linear(colour_srgb)
    # the lightness detail in full, the hue detail held to +-30 %: a channel per channel ratio blew up where a scan's
    # channel is nearly black (Megascans Forest Floor's blue, mean 0.005), and drew purple speckles on the floor
    lw = np.array([0.2126, 0.7152, 0.0722])
    lum = np.maximum((colour * lw).sum(-1), 1e-4)
    lum_d = lum / np.maximum(wrap_blur(lum[..., None], TILE // 16)[..., 0], 1e-4)
    chroma = colour / lum[..., None]
    chroma_d = np.clip(chroma / np.maximum(wrap_blur(chroma, TILE // 16), 1e-3), 0.7, 1.3)
    detail = lum_d[..., None] * chroma_d
    for _ in range(4):
        detail = np.clip(detail / detail.reshape(-1, 3).mean(0), 0.0, 2.0)
    lo, hi = np.percentile(height, 0.5), np.percentile(height, 99.5)
    h = np.clip((height - lo) / max(hi - lo, 1e-6), 0.0, 1.0)
    cavity = np.clip(ao / np.maximum(wrap_blur(ao, TILE // 16), 1e-3), 0.0, 2.0)
    top = np.dstack([detail * 0.5, h])
    # A: the scan's roughness where it has one (Megascans), else 1
    bottom = np.dstack([normal_gl[..., 0], normal_gl[..., 1], cavity * 0.5, rough if rough is not None else np.ones_like(h)])
    mean = srgb_to_linear(colour_srgb).reshape(-1, 3).mean(0)
    return top, bottom, [round(float(x), 4) for x in mean]


def cc0_set(root, folder):
    d = root / folder
    pick = lambda key: next(iter(sorted(d.glob(f"{folder}_{key}_2k.png"))))
    colour = to_tile(Image.open(pick("diff")), "RGB")
    disp = to_tile(Image.open(pick("disp")), "L")
    normal = to_tile(Image.open(pick("nor_gl")), "RGB")
    ao = to_tile(Image.open(pick("arm")), "RGB")[..., 0]
    return encode(colour, disp if disp.ndim == 2 else disp[..., 0], normal, ao)


def fab_set(root, listing):
    z = zipfile.ZipFile(next(iter(sorted((root / listing).glob("*_2k.zip")))))
    def get(key, mode):
        name = next(n for n in z.namelist() if n.endswith(f"_{key}.jpg") or n.endswith(f"_{key}.exr") or n.endswith(f"_{key}.png"))
        return to_tile(Image.open(io.BytesIO(z.read(name))), mode)
    try:
        disp = get("Displacement", "L")
    except StopIteration:  # (Beach Sand ships a bump map alone)
        disp = get("Bump", "L")
    try:
        rough = get("Roughness", "L")
    except StopIteration:
        rough = None
    return encode(get("BaseColor", "RGB"), disp if disp.ndim == 2 else disp[..., 0], get("Normal", "RGB"), get("AO", "L"), rough)


def to_u8(a):
    return np.clip(np.round(a * 255.0), 0, 255).astype(np.uint8)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cc0", default="D:/OpenPoseidonAssets/cc0-ground")
    ap.add_argument("--fab", default="D:/OpenPoseidonAssets/fab")
    ap.add_argument("--out", default=str(pathlib.Path(__file__).resolve().parent.parent / "assets/earth/ground"))
    ap.add_argument("--fab-out", default=None, help="directory for earth_ground3_fab.bin (NOT the repository)")
    a = ap.parse_args()
    cc0, fab, out = pathlib.Path(a.cc0), pathlib.Path(a.fab), pathlib.Path(a.out)
    atlas = np.zeros((4 * TILE, 4 * TILE, 4))
    manifest = []
    fab_tiles = []
    for i, (name, folder, listing) in enumerate(SLOTS):
        top, bottom, mean = cc0_set(cc0, folder)
        cx, ry = (i % 4) * TILE, 2 * (i // 4) * TILE
        atlas[ry:ry + TILE, cx:cx + TILE] = top
        atlas[ry + TILE:ry + 2 * TILE, cx:cx + TILE] = bottom
        entry = {"layer": 8 + i, "name": name, "source": f"polyhaven/{folder} (CC0)", "mean_linear": mean}
        if listing and a.fab_out:
            ftop, fbottom, fmean = fab_set(fab, listing)
            fab_tiles.append((8 + i, to_u8(np.concatenate([ftop, fbottom], axis=0))))
            entry["fab"] = f"Quixel Megascans '{listing}' (Fab Standard License, @OP_FabGround only)"
        manifest.append(entry)
        print(entry)
    Image.fromarray(to_u8(atlas)).save(out / "earth_ground3_layers.png", optimize=True)
    (out / "earth_ground3_layers.json").write_text(json.dumps({"tile": TILE, "columns": 4, "first_layer": 8,
                                                               "layers": manifest}, indent=1) + "\n")
    if a.fab_out:
        for layer, listing in sorted(FAB_FIRST_HALF.items()):
            ftop, fbottom, fmean = fab_set(fab, listing)
            fab_tiles.append((layer, to_u8(np.concatenate([ftop, fbottom], axis=0))))
            print({"layer": layer, "fab": listing, "mean_linear": fmean})
        dst = pathlib.Path(a.fab_out)
        dst.mkdir(parents=True, exist_ok=True)
        # "EG3G": the slot is the ATLAS layer (0..19 but 7; "EG3F" held layers 8..15 as 0..7)
        with open(dst / "earth_ground3_fab.bin", "wb") as f:
            f.write(b"EG3G" + struct.pack("<I", len(fab_tiles)))
            for slot, px in fab_tiles:
                f.write(struct.pack("<I", slot))
                f.write(px.tobytes())
        print("Fab blob:", dst / "earth_ground3_fab.bin", len(fab_tiles), "slots")


if __name__ == "__main__":
    main()
