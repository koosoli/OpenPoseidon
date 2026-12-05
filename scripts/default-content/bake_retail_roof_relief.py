"""ROOF-RELIEF: relief for the RETAIL roof textures, derived from the retail texture itself (Bohemia-derived, APL-SA:
the output ships only in @OP_RetailHD, built from the owner's own install by scripts/Build-RetailHDPack.ps1).

    python bake_retail_roof_relief.py --spec <retail-roof-relief.json> --inputs <decoded retail PNGs> --out <dir>

The albedo stays the original (a plain 2x resample, no sharpening, so the look and the UVs are exactly the retail
ones); only a height field and its normal map are added:
  * the dark joints between tiles are found by a morphological closing of the luminance (the joint is where the
    closed image is brighter than the original), at 2x so the outline is not one texel wide;
  * every tile body becomes a rounded dome: height rises with the distance from the nearest joint, as a quarter
    circle over the tile's half size, so the tile edges round off and the joints sit deep;
  * the normal map comes from that height; the height rides the normal map's R, which the object parallax (POM with
    its sun self-shadow) reads when the catalogue entry says "pom": true.
No downslope step is added: OFP maps the same roof texture 90 degrees apart on different faces, so a direction baked
into the texture would be wrong on some of them; the symmetric domes are right on all.
"""

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

LUMA = np.array([0.2126, 0.7152, 0.0722], np.float32)


def bake(e, inputs: Path, out: Path):
    stem = Path(e["source"].replace("\\", "/")).stem
    im = Image.open(inputs / f"{stem}.png").convert("RGB")
    s = int(e.get("scale", 2))
    big = im.resize((im.width * s, im.height * s), Image.BICUBIC)
    a = np.asarray(big, np.float32) / 255.0
    L = ndimage.gaussian_filter(a @ LUMA, 0.6 * s, mode="wrap")
    k = int(e.get("closing", 5)) * s // 2 * 2 + 1
    closed = ndimage.grey_closing(L, size=(k, k), mode="wrap")
    joint = np.clip((closed - L - float(e.get("jointThreshold", 0.03))) / float(e.get("jointRange", 0.12)), 0, 1)
    joint = ndimage.gaussian_filter(joint, 0.5 * s, mode="wrap")
    body = joint < 0.5
    # distance from the nearest joint, wrapped (the textures tile)
    tiled = np.tile(body, (3, 3))
    dist = ndimage.distance_transform_edt(tiled)[body.shape[0]:2 * body.shape[0], body.shape[1]:2 * body.shape[1]]
    r = max(float(np.percentile(dist[body], 90)), 1.0)
    t = np.clip(dist / r, 0, 1)
    dome = np.sqrt(1.0 - (1.0 - t) ** 2)              # quarter circle: rounded edges, flat crown
    h = 0.15 + 0.8 * dome * (1.0 - 0.6 * joint)
    h = ndimage.gaussian_filter(h, 0.7 * s, mode="wrap")
    # normal from the height; full height range = OBJECT_POM_DEPTH (3.5 cm) over the texture's texel scale, made
    # visible with normalStrength in texels
    st = float(e.get("normalStrength", 6.0))
    dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * 0.5
    dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * 0.5
    n = np.dstack([-dx * st, -dy * st, np.ones_like(h)])
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    enc = lambda v: np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    hr = np.clip(h * 253.0 + 2.5, 2, 255).astype(np.uint8)
    nohq = np.dstack([hr, enc(n[..., 1]), enc(n[..., 2]), enc(n[..., 0])])
    big.save(out / f"{e['name']}_co.png")
    Image.fromarray(nohq, "RGBA").save(out / f"{e['name']}_nohq.png")
    # OFP-MATERIALS: the ARH map the specular lane reads (R = AO, G = roughness, B = A = height). Fired clay tile
    # body ~0.55 roughness; joints (moss, grit, the gap) rough and occluded; dirt darker than the local mean rougher.
    local = ndimage.gaussian_filter(L, 6 * s, mode="wrap")
    cav = np.clip(L / np.maximum(local, 1e-3), 0, 2)
    rough = np.clip(0.55 + 0.35 * joint + 0.2 * (1.0 - cav), 0.3, 1.0)
    ao = np.clip(1.0 - 0.55 * joint, 0, 1) * np.clip(0.75 + 0.25 * dome, 0, 1)
    u8 = lambda v: np.clip(v * 255.0 + 0.5, 0, 255).astype(np.uint8)
    h8 = u8(np.clip(h, 0, 1))
    Image.fromarray(np.dstack([u8(ao), u8(rough), h8, h8]), "RGBA").save(out / f"{e['name']}_arh.png")
    print(f"{e['name']}: {im.width}x{im.height} -> {big.width}x{big.height}, joints {100 * joint.mean():.0f}% "
          f"tile radius {r / s:.1f} retail px")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    for name in ("spec", "inputs", "out"):
        ap.add_argument(f"--{name}", type=Path, required=True)
    a = ap.parse_args()
    a.out.mkdir(parents=True, exist_ok=True)
    for e in json.loads(a.spec.read_text(encoding="utf-8"))["sets"]:
        bake(e, a.inputs, a.out)


if __name__ == "__main__":
    main()
