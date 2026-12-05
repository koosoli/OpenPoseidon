"""ARMA-GRASS A/B sheet: one row per pose, one column per arm, GPU frame ms under each tile.

Red boxes: where the first two arms differ most (the clutter that moved), drawn on every tile of the row.
  python scripts/look/arma_grass_sheet.py --runs D:/OpenPoseidonAssets/captures/sahrani-grass/runs \
      --arms before,after,proc --out D:/OpenPoseidonAssets/captures/sahrani-grass/ab-sheet.jpg
Row sources: <runs>/<world>_<arm>/<pose>.png (+ metrics_<k>.json from --capture-metrics), and optional
--extra 'label=dirA|dirB|dirC' rows of single shots (shot.png) without metrics.
"""
import argparse
import json
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

TW, TH = 640, 360


def gpu_ms(run: Path, pose: str):
    shots = sorted(run.glob("*.png"), key=lambda p: p.stat().st_mtime)
    names = [p.stem for p in shots]
    if pose not in names:
        return None
    k = names.index(pose)
    cand = run / f"metrics_{k}.json"
    if cand.exists():
        total, grass = None, 0.0
        for e in json.loads(cand.read_text()).get("gpu_timings_ms", []):
            if not isinstance(e, dict) or e.get("milliseconds", -1) <= 0:
                continue
            if e.get("name") == "GPU frame total":
                total = float(e["milliseconds"])
            elif "grass" in e.get("name", "").lower() and not e.get("container"):
                grass += float(e["milliseconds"])
        return (total, grass) if total else None
    return None


def diff_box(a: Image.Image, b: Image.Image):
    x = np.asarray(a.convert("L").resize((160, 90)), dtype=np.float32)
    y = np.asarray(b.convert("L").resize((160, 90)), dtype=np.float32)
    d = np.abs(x - y) > 18
    if d.sum() < 12:
        return None
    # keep the densest region: rows/cols whose changed count is above a fifth of the peak
    rows = d.sum(1)
    cols = d.sum(0)
    r = np.where(rows > rows.max() * 0.2)[0]
    c = np.where(cols > cols.max() * 0.2)[0]
    s = TW / 160.0
    return (c.min() * s, r.min() * s, (c.max() + 1) * s, (r.max() + 1) * s)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--runs", required=True)
    ap.add_argument("--arms", default="before,after,proc")
    ap.add_argument("--rows", default="", help="world:pose,... (default: every pose png of the first arm)")
    ap.add_argument("--extra", action="append", default=[], help="label=shotA|shotB|shotC, put first")
    ap.add_argument("--note", default="")
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    runs = Path(a.runs)
    arms = a.arms.split(",")
    rows = []  # (label, [image paths], [ms])
    for e in a.extra:
        label, paths = e.split("=", 1)
        rows.append((label, [Path(p) for p in paths.split("|")], [None] * len(arms)))
    if a.rows:
        want = [r.split(":") for r in a.rows.split(",")]
    else:
        want = []
        for d in sorted(runs.glob(f"*_{arms[0]}")):
            world = d.name[: -len(arms[0]) - 1]
            for p in sorted(d.glob("*.png"), key=lambda p: p.stat().st_mtime):
                want.append((world, p.stem))
    for world, pose in want:
        paths = [runs / f"{world}_{arm}" / f"{pose}.png" for arm in arms]
        rows.append((pose, paths, [gpu_ms(runs / f"{world}_{arm}", pose) for arm in arms]))
    font = ImageFont.truetype("arial.ttf", 18) if Path("C:/Windows/Fonts/arial.ttf").exists() else ImageFont.load_default()
    head = 30
    sheet = Image.new("RGB", (TW * len(arms), head + len(rows) * (TH + 26)), (20, 20, 20))
    dr = ImageDraw.Draw(sheet)
    for i, arm in enumerate(arms):
        dr.text((i * TW + 8, 6), arm + ("  " + a.note if i == 0 and a.note else ""), fill=(255, 255, 255), font=font)
    for r, (label, paths, ms) in enumerate(rows):
        y = head + r * (TH + 26)
        imgs = [Image.open(p).convert("RGB").resize((TW, TH)) if p.exists() else Image.new("RGB", (TW, TH)) for p in paths]
        box = diff_box(imgs[0], imgs[1]) if len(imgs) > 1 else None
        for i, im in enumerate(imgs):
            if box:
                d2 = ImageDraw.Draw(im)
                d2.rectangle(box, outline=(255, 0, 0), width=3)
            sheet.paste(im, (i * TW, y))
            t = label + (f"   GPU {ms[i][0]:.2f} ms (grass {ms[i][1]:.2f})" if ms[i] else "")
            dr.text((i * TW + 8, y + TH + 3), t, fill=(230, 230, 230), font=font)
    Path(a.out).parent.mkdir(parents=True, exist_ok=True)
    sheet.save(a.out, quality=90)
    print(a.out)


if __name__ == "__main__":
    main()
