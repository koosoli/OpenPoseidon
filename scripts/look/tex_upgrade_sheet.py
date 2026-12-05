"""TEX-UPGRADE A/B sheet: rows = poses, columns = today | new, red box around where the two differ.

Usage: python scripts/look/tex_upgrade_sheet.py --today <run dir> --new <run dir> --out ab-sheet.jpg [--poses a,b,c]
         [--labels a=text,b=text]

The box is found, not drawn by hand: the absolute difference of the two shots (blurred, thresholded) and its
bounding box; the same pose's metrics (GPU frame ms, from --capture-metrics) are printed under each tile when present.
"""

import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


def gpu_ms(run: Path, pose: str):
    """(GPU frame total, objects 'ops pre-water') of the shot: metrics_<k>.json, k = the shot's order by time."""
    shots = sorted(run.glob("*.png"), key=lambda p: p.stat().st_mtime)
    names = [p.stem for p in shots]
    if pose not in names:
        return None
    p = run / f"metrics_{names.index(pose)}.json"
    if not p.exists():
        return None
    g = json.loads(p.read_text()).get("gpu_timings_ms", [])
    find = lambda n: next((x["milliseconds"] for x in g if x["name"] == n), -1.0)
    return find("GPU frame total"), find("[container] ops pre-water")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--today", type=Path, required=True)
    ap.add_argument("--new", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--poses", default="")
    ap.add_argument("--labels", default="")
    ap.add_argument("--ms", default="", help="pose=today/new GPU ms text, comma separated")
    ap.add_argument("--width", type=int, default=760)
    a = ap.parse_args()
    poses = [p for p in a.poses.split(",") if p] or sorted(p.stem for p in a.new.glob("*.png"))
    labels = dict(kv.split("=", 1) for kv in a.labels.split(",") if "=" in kv)
    ms = dict(kv.split("=", 1) for kv in a.ms.split(",") if "=" in kv)
    W = a.width
    H = W * 9 // 16
    head = 22
    sheet = Image.new("RGB", (2 * W + 12, len(poses) * (H + head) + 30), "white")
    d = ImageDraw.Draw(sheet)
    d.text((6, 6), f"TEX-UPGRADE   left: today ({a.today.name})   right: new ({a.new.name})   red: where they differ", fill="black")
    for i, pose in enumerate(poses):
        y = 30 + i * (H + head)
        A = Image.open(a.today / f"{pose}.png").convert("RGB")
        B = Image.open(a.new / f"{pose}.png").convert("RGB")
        diff = np.abs(np.asarray(A, np.float32) - np.asarray(B, np.float32)).sum(-1)
        m = Image.fromarray(np.clip(diff * 4, 0, 255).astype(np.uint8)).filter(ImageFilter.BoxBlur(6))
        mask = np.asarray(m) > 40
        sx, sy = W / A.width, H / A.height
        ga, gb = gpu_ms(a.today, pose), gpu_ms(a.new, pose)
        gtxt = f"GPU {ga[0]:.2f} -> {gb[0]:.2f} ms (objects {ga[1]:.2f} -> {gb[1]:.2f})" if ga and gb else ""
        txt = f"{pose}  {labels.get(pose, '')}  {ms.get(pose, gtxt)}"
        d.text((6, y + 4), txt, fill="black")
        for j, im in enumerate((A, B)):
            x = 6 + j * (W + 0)
            sheet.paste(im.resize((W, H)), (x, y + head))
            if mask.any():
                ys, xs = np.nonzero(mask)
                box = (x + xs.min() * sx, y + head + ys.min() * sy, x + xs.max() * sx, y + head + ys.max() * sy)
                d.rectangle(box, outline=(230, 20, 20), width=3)
    sheet.save(a.out, quality=88)
    print(a.out)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
