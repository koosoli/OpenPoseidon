"""Auswertung einer FOREST-VOX-Messung (ergebnis/<TAG>/ des Testwaechters), unabhaengig von median.csv.

    python auswertung.py <ergebnisordner> [--bilder] [--serien]

Liest je Lauf metrics.json und game.log und gibt je Aufloesung/Pose/Arm den Median aus: GPU-Bildzeit
("GPU frame total"), 3D-Farbpass, Vorpass, fps, p95, gebackene Bricks, Umleitungen, dazu die Differenz zum
Arm "aus" derselben Aufloesung und Pose. Nicht gemessene Regionen (-1 ms) und kontaminierte Laeufe zaehlen
nicht. --bilder legt je Aufloesung/Pose eine Kontaktbogen-Datei vergleich_<res>_<pose>.jpg an (ein Bild je
Arm, erste Wiederholung) und gibt die mittlere Helligkeitsabweichung jedes Arms gegen "aus" aus.
"""

import argparse
import json
import re
import statistics as st
import sys
from pathlib import Path

POSES = ("nah", "rand", "luft", "baum_nah", "baum_dicht")


def parse_name(name):
    # Posen koennen selbst einen Unterstrich haben (baum_nah): die bekannte Pose gewinnt.
    m = re.match(r"^(\d+x\d+)_(.+)_(\d+)$", name)
    if not m:
        return None
    res, mid, rep = m.groups()
    for pose in sorted(POSES, key=len, reverse=True):
        if mid.startswith(pose + "_"):
            return res, pose, mid[len(pose) + 1:], int(rep)
    return None


def read_run(d):
    j = json.loads((d / "metrics.json").read_text(encoding="utf-8-sig"))
    g = {x["name"]: x["milliseconds"] for x in j.get("gpu_timings_ms", []) if x.get("milliseconds", -1) >= 0}
    c = j.get("cpu_frame_phases_ms") or {}
    log = (d / "game.log").read_text(errors="replace") if (d / "game.log").exists() else ""
    live = re.search(r"FOREST-VOX live: (\d+) brick", log)
    redir = re.search(r"Model redirects: (\d+) stock models replaced", log)
    return {"gpu": g.get("GPU frame total"), "col": g.get("[container] 3D colour sub-pass"),
            "pre": g.get("[container] Prepass pass total"), "fps": c.get("avg_fps"), "p95": c.get("frame_p95"),
            "bricks": int(live.group(1)) if live else 0, "redir": int(redir.group(1)) if redir else 0,
            "bad": (d / "KONTAMINIERT").exists() or (d / "TIMEOUT").exists()}


def med(values):
    v = [x for x in values if x is not None]
    return st.median(v) if v else None


def fmt(x, nd=2):
    return "" if x is None else f"{x:.{nd}f}"


def serien(ordner):
    """Sichtpruefung: 8 Bilder im Abstand von 0,5 s je Arm und Pose. Die mittlere absolute Aenderung von Bild
    zu Bild (0..255, Graustufen) misst, wie viel sich bewegt: Kronen im Wind, fallendes Laub, Schatten."""
    from PIL import Image, ImageChops, ImageDraw, ImageStat
    for d in sorted(p for p in ordner.iterdir() if p.is_dir() and p.name.startswith("sicht_")):
        frames = sorted(d.glob("serie_*.png"))
        if len(frames) < 2:
            continue
        imgs = [Image.open(f).convert("RGB") for f in frames]
        diffs = [ImageStat.Stat(ImageChops.difference(a, b).convert("L")).mean[0] for a, b in zip(imgs, imgs[1:])]
        w = 480
        h = int(imgs[0].height * w / imgs[0].width)
        sheet = Image.new("RGB", (w * 4, (h + 18) * ((len(imgs) + 3) // 4)), (20, 20, 20))
        draw = ImageDraw.Draw(sheet)
        for i, im in enumerate(imgs):
            x, y = (i % 4) * w, (i // 4) * (h + 18)
            sheet.paste(im.resize((w, h)), (x, y + 18))
            draw.text((x + 4, y + 3), f"{d.name}  t+{0.5 * i:.1f} s", fill=(255, 255, 255))
        sheet.save(ordner / f"{d.name}_streifen.jpg", quality=85)
        small = [im.resize((w * 2, h * 2)) for im in imgs]
        small[0].save(ordner / f"{d.name}.gif", save_all=True, append_images=small[1:], duration=500, loop=0)
        print(f"{d.name};bildaenderung_mittel={sum(diffs) / len(diffs):.2f};je_schritt=" +
              " ".join(f"{x:.2f}" for x in diffs))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("ordner", type=Path)
    ap.add_argument("--bilder", action="store_true")
    ap.add_argument("--serien", action="store_true",
                    help="je Sichtpruefung (sicht_*) einen Streifen der 8 Bilder, ein GIF und die mittlere "
                         "Bildaenderung zwischen aufeinanderfolgenden Bildern (Wind, fallendes Laub)")
    args = ap.parse_args()
    if args.serien:
        serien(args.ordner)
    groups = {}
    for d in sorted(p for p in args.ordner.iterdir() if p.is_dir()):
        key = parse_name(d.name)
        if not key or not (d / "metrics.json").exists():
            continue
        res, pose, arm, rep = key
        groups.setdefault((res, pose, arm), []).append((rep, d, read_run(d)))
    if not groups:
        sys.exit(f"keine Laeufe in {args.ordner}")
    rows = {}
    for key, runs in groups.items():
        ok = [r for _, _, r in runs if not r["bad"]]
        rows[key] = dict(n=len(ok), runs=len(runs), **{k: med([r[k] for r in ok]) for k in ("gpu", "col", "pre", "fps", "p95")},
                         bricks=max((r["bricks"] for r in ok), default=0), redir=max((r["redir"] for r in ok), default=0),
                         each=[r["gpu"] for r in ok])
    print("aufloesung;pose;arm;laeufe;gpu_ms;d_gpu_vs_aus;farbe_ms;vorpass_ms;fps;p95_ms;bricks;umleitungen;gpu_je_lauf")
    for (res, pose, arm) in sorted(rows):
        r = rows[(res, pose, arm)]
        base = rows.get((res, pose, "aus"))
        d = r["gpu"] - base["gpu"] if base and r["gpu"] is not None and base["gpu"] is not None else None
        print(";".join([res, pose, arm, f"{r['n']}/{r['runs']}", fmt(r["gpu"]), ("+" if d and d > 0 else "") + fmt(d),
                        fmt(r["col"]), fmt(r["pre"]), fmt(r["fps"], 1), fmt(r["p95"]), str(r["bricks"]), str(r["redir"]),
                        " ".join(fmt(x) for x in r["each"])]))
    if args.bilder:
        from PIL import Image, ImageDraw, ImageStat
        by_pose = {}
        for (res, pose, arm), runs in groups.items():
            first = min(runs, key=lambda t: t[0])[1] / "shot.png"
            if first.exists():
                by_pose.setdefault((res, pose), []).append((arm, first))
        for (res, pose), shots in sorted(by_pose.items()):
            shots.sort(key=lambda t: (t[0] != "aus", t[0]))
            imgs = [(arm, Image.open(p).convert("RGB")) for arm, p in shots]
            w = 640
            h = int(imgs[0][1].height * w / imgs[0][1].width)
            sheet = Image.new("RGB", (w * len(imgs), h + 24), (20, 20, 20))
            draw = ImageDraw.Draw(sheet)
            ref = next((im for arm, im in imgs if arm == "aus"), None)
            for i, (arm, im) in enumerate(imgs):
                sheet.paste(im.resize((w, h)), (i * w, 24))
                note = arm
                if ref is not None and arm != "aus" and im.size == ref.size:
                    dl = ImageStat.Stat(im.convert("L")).mean[0] - ImageStat.Stat(ref.convert("L")).mean[0]
                    note += f"  Helligkeit {dl:+.1f}"
                draw.text((i * w + 6, 5), note, fill=(255, 255, 255))
            out = args.ordner / f"vergleich_{res}_{pose}.jpg"
            sheet.save(out, quality=88)
            print(f"Bild: {out}")


if __name__ == "__main__":
    main()
