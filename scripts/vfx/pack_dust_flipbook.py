"""DUST-005: packs the four dust flipbook atlases (Solstice's tools/vfx/dust_flipbook.py:
<name>_a/_b/_fa/_fb.png, 8 x 6 frames, straight alpha, sRGB) into the blob the renderer embeds
(engine/WgpuRenderer/rust/src/debris/dust_impact.rgba.z): halved to 1024 x 768, the colours
multiplied by the coverage on the light itself and encoded as sRGB again, the four layers one
after another as RGBA8, zlib-compressed.

    python3 scripts/vfx/pack_dust_flipbook.py <dir with impact_*.png> <out file>
"""
import sys
import zlib

import numpy as np
from PIL import Image


def decode(c):
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def encode(l):
    return np.where(l <= 0.0031308, l * 12.92, 1.055 * np.maximum(l, 1e-9) ** (1 / 2.4) - 0.055)


def layer(path):
    px = np.asarray(Image.open(path).convert("RGBA"), np.float32) / 255.0
    cover = px[..., 3:4]
    light = decode(px[..., :3]) * cover
    both = np.concatenate([light, cover], axis=2)
    h, w, _ = both.shape
    half = both.reshape(h // 2, 2, w // 2, 2, 4).mean(axis=(1, 3))
    out = np.concatenate([encode(half[..., :3]), half[..., 3:4]], axis=2)
    return (np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8)


src, out = sys.argv[1], sys.argv[2]
layers = [layer(f"{src}/impact_{k}.png") for k in ("a", "b", "fa", "fb")]
assert all(l.shape == (768, 1024, 4) for l in layers), [l.shape for l in layers]
blob = zlib.compress(b"".join(l.tobytes() for l in layers), 9)
open(out, "wb").write(blob)
print(len(blob), "bytes")
