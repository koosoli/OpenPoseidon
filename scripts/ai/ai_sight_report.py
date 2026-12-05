"""AI-SIGHT report: red-boxed eye-view captures and the rendered visibility of each target.

Each case of Run-AISightCases.ps1 leaves <case>_shown.png and <case>_hidden.png, taken from the
observer's eye at the same instant except that the target is hidden in the second. The pixels that
differ inside the target's projected box are what a player at the AI's eye could see of him.

    python scripts/ai/ai_sight_report.py <run dir with off/ and on/> <output dir> [--fov 0.25]

Writes <output>/<case>.png (shown frame, red box, 4x inset of the box) and prints a table joining
the rendered numbers with the AI's (cases.jsonl of both arms).
"""
import argparse
import json
import pathlib

import numpy as np
from PIL import Image, ImageDraw

BODY_W = 0.8  # m, seen head-on


def load(p):
    return np.asarray(Image.open(p).convert("RGB")).astype(np.int16)


def viewport(img):
    # the harness screenshot letterboxes the 3D view inside the window: find the non-black rectangle
    lit = img.max(axis=2) > 6
    rows, cols = np.where(lit.any(axis=1))[0], np.where(lit.any(axis=0))[0]
    if len(rows) == 0:
        return 0, 0, img.shape[1], img.shape[0]
    return int(cols[0]), int(rows[0]), int(cols[-1]) + 1, int(rows[-1]) + 1


def box_for(vp, dist, head, fov):
    # camera FOV is tan(horizontal half angle); the camera aims at the body centre
    x0, y0, x1, y1 = vp
    ppm = ((x1 - x0) / 2) / (max(dist, 1.0) * fov)
    h = max(head + 0.15, 0.3) * ppm
    w = BODY_W * ppm
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    pad = 3
    return int(cx - w / 2 - pad), int(cy - h / 2 - pad), int(cx + w / 2 + pad), int(cy + h / 2 + pad)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("run")
    ap.add_argument("out")
    ap.add_argument("--fov", type=float, default=0.25)
    ap.add_argument("--arm", default="on", help="arm whose frames are annotated (frames do not depend on the AI switch)")
    a = ap.parse_args()
    run = pathlib.Path(a.run)
    out = pathlib.Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    recs = {}
    for arm in ("off", "on"):
        f = run / arm / "cases.jsonl"
        if f.exists():
            for line in f.read_text(encoding="utf-8").splitlines():
                r = json.loads(line)
                recs.setdefault(r["case"], {})[arm] = r
    rows = []
    # one viewport per run: a night frame is too dark to find its own edges
    vps = {}
    for arm in ("off", "on"):
        frames = sorted((run / arm).glob("*_shown.png"))
        if frames:
            acc = None
            for p in frames:
                img = load(p)
                acc = img if acc is None else np.maximum(acc, img)
            vps[arm] = viewport(acc)
    for case, arms in recs.items():
        r = arms.get(a.arm) or next(iter(arms.values()))
        shown = run / r["arm"] / f"{case}_shown.png"
        hidden = run / r["arm"] / f"{case}_hidden.png"
        rendered = None
        if shown.exists() and hidden.exists():
            s, h = load(shown), load(hidden)
            H, W = s.shape[:2]
            dist = float(r["probeStart"]["dist"]) if r.get("probeStart") else float(r["dist"])
            head = float(r.get("headAboveGround", 1.6))
            x0, y0, x1, y1 = box_for(vps.get(r["arm"]) or viewport(s), dist, head, a.fov)
            x0, y0, x1, y1 = max(x0, 0), max(y0, 0), min(x1, W - 1), min(y1, H - 1)
            d = np.abs(s - h).max(axis=2)
            roi = d[y0:y1, x0:x1]
            changed = int((roi > 16).sum())
            # the same measure on an equal box beside the target: wind and noise, the floor
            bx = min(x1 + (x1 - x0) * 2, W - 1)
            floor = int((d[y0:y1, x1 + (x1 - x0):bx] > 16).sum()) if bx > x1 + (x1 - x0) else 0
            area = max(roi.size, 1)
            rendered = dict(changed=changed, floor=floor, area=area, frac=round(max(changed - floor, 0) / area, 3))
            img = Image.fromarray(s.astype(np.uint8))
            dr = ImageDraw.Draw(img)
            dr.rectangle([x0, y0, x1, y1], outline=(255, 0, 0), width=2)
            crop = img.crop((max(x0 - 20, 0), max(y0 - 20, 0), min(x1 + 20, W), min(y1 + 20, H)))
            crop = crop.resize((crop.width * 4, crop.height * 4), Image.NEAREST)
            if crop.width < W // 2 and crop.height < H // 2:
                img.paste(crop, (W - crop.width - 8, 8))
                ImageDraw.Draw(img).rectangle([W - crop.width - 8, 8, W - 8, 8 + crop.height], outline=(255, 0, 0), width=2)
            off, on = arms.get("off"), arms.get("on")
            lab = f"{case}  rendered {rendered['frac']:.0%} of box"
            if off:
                lab += f" | OFF know {off['knowsMax']} fired {int(off['fired'])}"
            if on:
                lab += f" | ON know {on['knowsMax']} fired {int(on['fired'])}"
            ImageDraw.Draw(img).rectangle([0, H - 22, W, H], fill=(0, 0, 0))
            ImageDraw.Draw(img).text((6, H - 18), lab, fill=(255, 255, 255))
            img.save(out / f"{case}.png")
        rows.append((case, arms, rendered))
    hdr = "case | rendered | arm | know>0 s | know>=1.5 s | max | fired | 1st shot s | landView | foliage | sensorVis | tacFog | layerFog | lux | dark"
    print(hdr)
    for case, arms, rendered in rows:
        for arm in ("off", "on"):
            r = arms.get(arm)
            if not r:
                continue
            p = r.get("probe5s") or r.get("probeStart") or {}
            print(" | ".join(str(v) for v in (
                case, rendered["frac"] if rendered else "-", arm, r["knowsAbout0"], r["knowsAbout15"], r["knowsMax"], int(r["fired"]),
                r["firstShot"], round(p.get("landView", -1), 2), round(p.get("foliage", -1), 3), round(p.get("sensorVisibility", -1), 2),
                round(p.get("tacticalFogVis", -1), 2), round(p.get("layeredFog", -1), 2), round(p.get("lux", -1), 4), round(p.get("darkness", -1), 3))))


if __name__ == "__main__":
    main()
