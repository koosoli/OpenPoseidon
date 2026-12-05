"""A/B sheets and GPU deltas for Capture-FogToneExposure.ps1 runs.

    python scripts/look/fog_tone_sheet.py <runs dir> <out dir>

Per scene and pose: the first `base` shot against the first shot of each other state, side by side,
with red boxes around the regions that differ (luma difference > 6/255 after a 9 px blur, connected
components on a 1/8 mask, the largest few drawn on both halves). GPU: per state pair, the ABBA mean
of the timer rows 53 (god rays + froxel fog) and 56 (tonemap resolve + local-exposure grid) and the
frame total (row 25), from the per-shot metrics files.
"""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter
from scipy import ndimage

ROWS = {25: "frame", 53: "godrays+froxel", 56: "tonemap+local exp"}


def boxes_for(a, b, thresh=6.0, max_boxes=6):
    la = np.asarray(a.convert("L").filter(ImageFilter.GaussianBlur(4)), dtype=np.float32)
    lb = np.asarray(b.convert("L").filter(ImageFilter.GaussianBlur(4)), dtype=np.float32)
    diff = np.abs(la - lb)
    h, w = diff.shape
    s = 8
    small = diff[: h // s * s, : w // s * s].reshape(h // s, s, w // s, s).mean(axis=(1, 3))
    mask = ndimage.binary_dilation(small > thresh, iterations=2)
    lab, n = ndimage.label(mask)
    found = []
    for i, sl in enumerate(ndimage.find_objects(lab)):
        if sl is None:
            continue
        area = int((lab[sl] == i + 1).sum())
        if area < 6:
            continue
        y0, y1 = sl[0].start * s, sl[0].stop * s
        x0, x1 = sl[1].start * s, sl[1].stop * s
        found.append((area, (x0, y0, x1, y1)))
    found.sort(reverse=True)
    return [b for _, b in found[:max_boxes]], float(diff.mean())


def sheet(off_png, on_png, title, out_png):
    a = Image.open(off_png).convert("RGB")
    b = Image.open(on_png).convert("RGB")
    boxes, mean = boxes_for(a, b)
    w, h = a.size
    canvas = Image.new("RGB", (w * 2 + 10, h + 34), (20, 20, 20))
    for i, img in enumerate((a, b)):
        im = img.copy()
        d = ImageDraw.Draw(im)
        for bx in boxes:
            d.rectangle(bx, outline=(255, 0, 0), width=3)
        canvas.paste(im, (i * (w + 10), 34))
    d = ImageDraw.Draw(canvas)
    d.text((8, 10), "OFF  " + os.path.basename(off_png), fill=(230, 230, 230))
    d.text((w + 18, 10), "ON  " + os.path.basename(on_png) + f"   {title}   mean |dL| {mean:.2f}/255", fill=(230, 230, 230))
    canvas.save(out_png, quality=92)
    return mean, len(boxes)


def rows(metrics):
    d = json.load(open(metrics))
    out = {}
    for r in d.get("gpu_timings_ms", []):
        if r["index"] in ROWS:
            out[ROWS[r["index"]]] = r["milliseconds"]
    return out


def main(runs, out):
    os.makedirs(out, exist_ok=True)
    report = []
    for scene in sorted(os.listdir(runs)):
        sd = os.path.join(runs, scene)
        prov = os.path.join(sd, "provenance.json")
        if not os.path.isfile(prov):
            continue
        p = json.load(open(prov, encoding="utf-8-sig"))
        shots = p["shots"]
        report.append(f"## {scene}  exe {p.get('exeTime')}  head {p.get('head')}")
        poses = []
        for s in shots:
            pose = s["name"].rsplit("_", 2)[0]
            if pose not in poses:
                poses.append(pose)
        for pose in poses:
            mine = [(k, s) for k, s in enumerate(shots) if s["name"].rsplit("_", 2)[0] == pose]
            base = next(((k, s) for k, s in mine if s["state"] == "base"), None)
            if base is None:
                continue
            base_png = os.path.join(sd, base[1]["name"] + ".png")
            seen = set()
            for k, s in mine:
                st = s["state"]
                if st == "base" or st in seen:
                    continue
                seen.add(st)
                on_png = os.path.join(sd, s["name"] + ".png")
                if not (os.path.isfile(base_png) and os.path.isfile(on_png)):
                    report.append(f"- {pose} {st}: missing png")
                    continue
                name = f"{scene}_{pose}_{st}.jpg"
                mean, nb = sheet(base_png, on_png, f"{scene} / {pose} / {st}", os.path.join(out, name))
                # ABBA timing: every base shot and every shot of this state at this pose
                tb, ts = [], []
                for kk, ss in mine:
                    m = os.path.join(sd, f"metrics_{kk}.json")
                    if not os.path.isfile(m):
                        continue
                    if ss["state"] == "base":
                        tb.append(rows(m))
                    elif ss["state"] == st:
                        ts.append(rows(m))
                line = f"- {pose} {st}: sheet {name}, mean |dL| {mean:.2f}, boxes {nb}"
                if tb and ts:
                    parts = []
                    for key in ROWS.values():
                        va = [r[key] for r in tb if key in r and r[key] >= 0]
                        vb = [r[key] for r in ts if key in r and r[key] >= 0]
                        if va and vb:
                            parts.append(f"{key} {np.mean(va):.3f} -> {np.mean(vb):.3f} ({np.mean(vb) - np.mean(va):+.3f} ms, n={len(va)}/{len(vb)})")
                        elif vb:
                            parts.append(f"{key} gated -> {np.mean(vb):.3f}")
                    line += "; " + "; ".join(parts)
                report.append(line)
    text = "\n".join(report)
    open(os.path.join(out, "report.md"), "w", encoding="utf-8").write(text + "\n")
    print(text)


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
