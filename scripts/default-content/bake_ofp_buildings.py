"""Upscale installed OFP building textures and derive relief from their original shapes."""

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageFilter


UPSCALE = 8
NORMAL_SCALE = 2.35 * (UPSCALE / 4)
LUMA = np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
ROUGHNESS = {"roof": 0.86, "wood": 0.84, "whitewash": 0.91, "plaster": 0.91}


def pixels(image):
    return np.asarray(image, dtype=np.float32) / 255


def encode(values):
    return np.rint(np.clip(values, 0, 1) * 255).astype(np.uint8)


def filter_pixels(values, filters, pad, wraps):
    padding = ((pad, pad), (pad, pad)) + ((0, 0),) * (values.ndim - 2)
    image = Image.fromarray(encode(np.pad(values, padding, mode="wrap" if wraps else "edge")))
    for kernel in filters:
        image = image.filter(kernel)
    return pixels(image)[pad:-pad, pad:-pad]


def blur(values, radius, wraps):
    return filter_pixels(values, (ImageFilter.GaussianBlur(radius),), int(np.ceil(radius * 4)), wraps)


def enlarge(values, size):
    return pixels(Image.fromarray(encode(values)).resize(size, Image.Resampling.LANCZOS))


def roof_height(luma, wraps):
    # Closing fills the narrow dark joints between tile faces while tracking
    # darker and lighter tiles. Subtract the original to isolate each outline
    # at retail resolution, before there are any interpolated texels.
    luma = blur(luma, 0.55, wraps)
    closed = filter_pixels(luma, (ImageFilter.MaxFilter(7), ImageFilter.MinFilter(7)), 6, wraps)
    joint = np.clip((closed - luma - 0.035) / 0.13, 0, 1)
    joint = joint * joint * (3 - 2 * joint)
    return 0.68 - 0.34 * joint


def bake(binding, inputs, output):
    retail = binding["source"].rsplit("\\", 1)[-1]
    with Image.open(inputs / f"{Path(retail).stem}.png") as original:
        original = original.convert("RGB")
        size = (original.width * UPSCALE, original.height * UPSCALE)
        native = pixels(original)

    kind = binding["detail"]
    wraps = binding.get("tile", False)
    color = enlarge(native, size)
    edges = color - blur(color, 2.4, wraps)
    color = np.clip(color + 0.33 * edges, 0, 1)

    luma = native @ LUMA
    if kind == "roof":
        structure = roof_height(luma, wraps)
    else:
        smooth = blur(luma, 0.65, wraps)
        structure = np.clip(0.62 + 1.85 * (smooth - blur(smooth, 1.8, wraps)), 0, 1)
    h = blur(enlarge(structure, size), 1.45, wraps)
    if wraps:
        dx = (np.roll(h, -1, 1) - np.roll(h, 1, 1)) * 0.5
        dy = (np.roll(h, -1, 0) - np.roll(h, 1, 0)) * 0.5
    else:
        dy, dx = np.gradient(h)
    normal = np.dstack((-NORMAL_SCALE * dx, -NORMAL_SCALE * dy, np.ones_like(h)))
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)

    roughness = ROUGHNESS[kind]
    if kind == "plaster":
        # Keep the timber door separate inside the retail barn atlas.
        y = np.arange(size[1], dtype=np.float32)[:, None] / size[1]
        x = np.arange(size[0], dtype=np.float32)[None, :] / size[0]
        door = (x >= 0.382) & (x <= 0.582) & (y >= 0.384)
        roughness = np.where(door, ROUGHNESS["wood"], roughness)

    # R=0 disables legacy parallax. The packed ARH retains the height.
    nohq = np.dstack((np.zeros_like(h), 0.5 + 0.5 * normal[..., 1], normal[..., 2],
                      0.5 + 0.5 * normal[..., 0]))
    ao = np.clip(0.84 + 0.19 * h, 0, 1)
    roughness = np.clip(roughness + 0.13 * (0.65 - h), 0, 1)
    arh = np.dstack((ao, roughness, np.ones_like(h), h))
    name = binding["name"]
    Image.fromarray(encode(color)).save(output / f"{name}_co.png")
    Image.fromarray(encode(nohq)).save(output / f"{name}_nohq.png")
    Image.fromarray(encode(arh)).save(output / f"{name}_arh.png")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("spec", "inputs", "out"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    for binding in json.loads(args.spec.read_text(encoding="utf-8"))["sets"]:
        bake(binding, args.inputs, args.out)


if __name__ == "__main__":
    main()
