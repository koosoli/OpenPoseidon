"""Fab-Tunnel: die Texturen der Demo-Karte aus den ORIGINAL-Texturen des Unreal-Exports (TGA, volle Aufloesung).

Laeuft auf dem PC, wo der Export liegt (ue-export\\textures, ~11 GB): keine Verkleinerung fuer die Uebertragung, kein JPG.
Farbkarten: volle Aufloesung bis 4096, deckend als DXT1 (wie Unreal BC1), mit Alpha (Abziehbilder, Gitter) als DXT5
bis 2048 (ein 4K-DXT5-Level passt nicht in die u24-Groesse der PAA ohne LZO). Farbton und Verdeckung (AO aus ORM)
werden wie in fab_demo.py eingerechnet. Normalen als _nohq (DXT5, G = y, B = z, A = x) bis 2048.
Farbvarianten (z. B. MI_Prop_Oildrum01c) nehmen ihre eigene Farbtextur (T_Oildrum01c_Albedo), wo es sie gibt.
    python fab_textures.py <ue-export> <stage> [teil teile]      (liest stage\\texplan.json; fertige Dateien bleiben)

14.11. (Knotengraph aus Unreal, ue_material_graph.py -> <ue-export>\\matgraph*\\matgraph.json): wie Unreal rechnet
  * die Farbkorrektur der Textur-Assets (AdjustBrightness/-Saturation/-BrightnessCurve, z. B. T_ConcreteWall01b x 2,
    T_Detail_Concrete01a x 2): HSV im linearen Raum, Helligkeit auf 1 begrenzt -- der Export schreibt die Quelle
    ohne sie;
  * M_Env_Basic: DetailTexturing (Engine-Funktion) = clamp(Diffuse * lerp(1, 0.5 + Detail(UV * Scale), Intensitaet)),
    zweimal (Detail und Detail 2), gemischt mit Alpha der Farbtextur * "Alpha Blend Strength". Das ist der Schmutz
    der Fab-Waende; ohne ihn waren sie gleichmaessig sauber. Die Alpha-Maske ist hier KEINE Deckkraft (frueher:
    UNDER, ueber T_ConcreteWall06c gelegt) -- sie waehlt die Detailtextur.
  Die Nass- und Staubparameter der Instanzen ("Wet Albedo Multiplier" ...) benutzt M_Env_Basic nicht; Staub nur auf
  nach oben zeigenden Flaechen (Normalen-z, "Slope") -- hier nicht eingerechnet.
  OP_FAB_TEX_NEU=1: alle Farbtexturen neu bauen, die das betrifft (sonst bleiben fertige Dateien).
"""
import json
import os
import re
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
import fab_demo as fd  # noqa: E402
import paa_dxt5  # noqa: E402

MAX_BASE = int(os.environ.get("OP_FAB_MAX_BASE", "4096"))  # 20.11.: ue2op.py --max-textur (ein PBO muss < 2 GB bleiben)
MAX_ALPHA = min(2048, MAX_BASE)
MAX_NRM = min(int(os.environ.get("OP_FAB_MAX_NRM", "2048")), 2048)


def tex(texdir, stem):
    if not stem:
        return None
    for ext in (".tga", ".png", ".TGA"):
        p = texdir / (stem + ext)
        if p.exists():
            return p
    return None


def load(p, size=None):
    im = Image.open(p).convert("RGBA")
    if size and im.size != size:
        # Farbe und Alpha getrennt verkleinern: Pillow rechnet RGBA beim resize vormultipliziert -- wo Alpha 0 ist
        # (T_Detail_Concrete02a_Albedo: Alpha ueberall 0, die Maske von T_ConcreteWall01a), wurde die Farbe schwarz
        rgb = im.convert("RGB").resize(size, Image.LANCZOS)
        a = im.getchannel("A").resize(size, Image.LANCZOS)
        im = Image.merge("RGBA", (*rgb.split(), a))
    return np.asarray(im).copy()


def fit(size, cap):
    w, h = size
    f = min(1.0, cap / max(w, h))
    return max(4, int(w * f)), max(4, int(h * f))


def variant(stem, mat, base):
    """T_Oildrum01a_Albedo + MI_Prop_Oildrum01c (Basis 01a) -> T_Oildrum01c_Albedo."""
    if not stem or mat == base:
        return stem
    a, b = re.search(r"(\d\d)([a-z])$", base), re.search(r"(\d\d)([a-z])$", mat)
    if not a or not b:
        return stem
    return re.sub(a.group(1) + a.group(2) + r"(?=_|$)", b.group(1) + b.group(2), stem, count=1)


def height(texdir, orm, size):
    """Hoehe fuer das Parallax-Mapping: nur der H-Kanal einer ORMH-Karte (Alpha). Auf 2..255 gespreizt (die Engine nimmt R < 0,004 als 'keine Hoehe')."""
    p = tex(texdir, orm)
    if not p:
        return None, ""
    im = load(p, size)
    src = "H (ORMH)"
    h = im[..., 3].astype(np.float32)
    if h.max() - h.min() < 8:
        # Keine echte Hoehe: kein Parallax. (Frueher die Verdeckung AO als Ersatz -- 09.11.: das gab auf Ziegel- und
        # Betonwaenden dunkle Sprenkel und Streifen und kostete die Grafikkarte das Parallax-Marschieren auf jeder
        # Tunnelwand; Unreal nimmt dort auch keine Hoehe.)
        return None, ""
    lo, hi = np.percentile(h, 2), np.percentile(h, 98)
    if hi - lo < 4:
        return None, ""
    return (np.clip((h - lo) / (hi - lo), 0, 1) * 253 + 2).astype(np.uint8), src


UE = {"inst": {}, "adj": {}, "master_tex": {}}


def ue_extra(exp):
    """matgraph.json mit den meisten Instanzen laden: je Instanz Master und Texturparameter (Instanz vor Master-Vorgabe),
    je Textur die Farbkorrektur."""
    best = None
    for f in sorted(list(exp.glob("matgraph*.json")) + list(exp.glob("matgraph*/matgraph.json"))):
        try:
            g = json.loads(f.read_text(encoding="utf-8"))
        except Exception:  # noqa: BLE001
            continue
        if best is None or len(g.get("instances", {})) > len(best.get("instances", {})):
            best = g
    if not best:
        return
    for mpath, mres in best.get("masters", {}).items():
        d = {}

        def walk(n):
            if not isinstance(n, dict):
                return
            if n.get("parameter_name") and n.get("texture"):
                d.setdefault(n["parameter_name"], n["texture"].split("/")[-1].split(".")[0])
            for k in n.get("in") or []:
                walk(k)
        for lab in ("BaseColor", "Normal", "Roughness", "Opacity"):
            walk(mres.get(lab))
        UE["master_tex"][mpath.split("/")[-1].split(".")[0]] = d
    for name, ch in best.get("instances", {}).items():
        master = ch[-1]["name"] if ch else ""
        tp = {}
        for st in ch:
            for k, v in st.get("texture_parameter_values") or []:
                if v:
                    tp.setdefault(k, str(v).split("/")[-1].split(".")[0])
        for k, v in UE["master_tex"].get(master, {}).items():
            tp.setdefault(k, v)
        UE["inst"][name] = {"master": master, "tex": tp}
    for t, v in best.get("textures", {}).items():
        UE["adj"][t] = (float(v.get("adjust_brightness", 1) or 1), float(v.get("adjust_saturation", 1) or 1),
                        float(v.get("adjust_brightness_curve", 1) or 1))


def adjust(stem, lin):
    """Farbkorrektur eines Textur-Assets auf lineares RGB (Unreal: HSV, V auf 1 begrenzt)."""
    b, sat, curve = UE["adj"].get(stem, (1.0, 1.0, 1.0))
    if b == 1.0 and sat == 1.0 and curve == 1.0:
        return lin, False
    v = lin.max(-1, keepdims=True)
    if sat != 1.0:
        lin = v - (v - lin) * sat
    vn = np.clip(v, 0, None) ** curve if curve != 1.0 else v
    vn = np.clip(vn * b, 0, 1)
    lin = np.where(v > 1e-6, lin * (vn / np.maximum(v, 1e-6)), lin)
    return lin, True


def detail_layer(texdir, stem, scale, size):
    """Detailtextur (linear, korrigiert), auf size gekachelt mit UV * scale."""
    p = tex(texdir, stem)
    if not p or scale <= 0:
        return None
    w, h = size
    tw, th = max(4, int(round(w / scale))), max(4, int(round(h / scale)))
    d = load(p, (tw, th))[..., :3].astype(np.float32) / 255.0
    d, _ = adjust(stem, d ** 2.2)
    reps = (int(np.ceil(h / th)), int(np.ceil(w / tw)), 1)
    return np.tile(d, reps)[:h, :w]


def detail_bake(m, base_mat, texdir, rgb, alpha, notes, short):
    """M_Env_Basic: DetailTexturing zweimal, gemischt mit alpha * Alpha Blend Strength. rgb = Diffuse (linear, Tint)."""
    info = UE["inst"].get(m) or UE["inst"].get(base_mat)
    if not info or info["master"] != "M_Env_Basic":
        return rgb, False
    sc = MATS.get(base_mat, {}).get("_scalars", {})
    i1, i2 = float(sc.get("Detail Diffuse Intensity", 0)), float(sc.get("Detail 2 Diffuse Intensity", 0))
    abs_ = float(sc.get("Alpha Blend Strength", 1.0))
    if i1 == 0 and i2 == 0:
        return rgb, False
    size = (rgb.shape[1], rgb.shape[0])
    outs = []
    for key, inten, skey in (("DetailDiffuse (T2d)", i1, "Detail Scale"), ("Detail 2 Diffuse", i2, "Detail 2 Scale")):
        d = detail_layer(texdir, info["tex"].get(key), float(sc.get(skey, 1.0)), size) if inten else None
        outs.append(rgb if d is None else np.clip(rgb * (1.0 + inten * (d - 0.5)), 0, 1))
    a = np.clip(alpha * abs_, 0, 1)[..., None]
    res = outs[0] * (1 - a) + outs[1] * a
    notes.append(f"{short}: Detail {info['tex'].get('DetailDiffuse (T2d)')} x{i1:g} (Kachel {sc.get('Detail Scale', 1):g}), "
                 f"Detail 2 {info['tex'].get('Detail 2 Diffuse')} x{i2:g}, Mischung Alpha x {abs_:g}; "
                 f"mittlere Helligkeit {rgb.mean():.3f} -> {res.mean():.3f}")
    return res, True


MATS = {}


def build_decal(e, texdir, out, notes):
    """Abziehbild (fab_demo.add_decals): Farbe und Deckkraft wie der Knotengraph von M_Decal_Deferred / M_Decal_Basic."""
    d, short = e["decal"], e["short"]
    if d["kind"] == "water":
        # dunkles, leicht durchsichtiges Wasser; der Glanz kommt aus fab_rvmat.py (UEWater)
        rgba = np.zeros((64, 64, 4), np.uint8)
        rgba[..., :3] = (np.power(np.array(d["color"], np.float32), 1 / 2.2) * 255 + 0.5).astype(np.uint8)
        rgba[..., 3] = int(d.get("alpha", 0.85) * 255)
        (out / f"{short}.paa").write_bytes(paa_dxt5.paa_bytes(rgba, dxt1=False))
        notes.append(f"{short}: Wasser {d['color']} Deckkraft {d.get('alpha', 0.85)}")
        return
    if d["kind"] == "deferred":
        p = tex(texdir, d["albedo"])
        if not p:
            notes.append(f"{short}: Abziehbild ohne {d['albedo']}")
            return
        rgba = load(p, fit(Image.open(p).size, MAX_ALPHA))
        lin, _ = adjust(d["albedo"], (rgba[..., :3].astype(np.float32) / 255.0) ** 2.2)
        lin *= np.array(d.get("tint", [1, 1, 1]), np.float32)[None, None, :]
        rgba[..., :3] = np.clip(np.power(np.clip(lin, 0, 1), 1 / 2.2) * 255 + 0.5, 0, 255).astype(np.uint8)
        # Deckkraft = Alpha der Albedo (schon in rgba[..., 3])
    else:
        pm, pg = tex(texdir, d["mask"]), tex(texdir, d["grunge"])
        if not pm:
            notes.append(f"{short}: Abziehbild ohne {d['mask']}")
            return
        size = fit(Image.open(pm).size, 1024)
        mask = load(pm, size)[..., int(d.get("channel", 0))].astype(np.float32) / 255.0
        h = np.zeros_like(mask)
        if pg:
            g = load(pg, size)[..., 0].astype(np.float32) / 255.0
            ox, oy = d.get("offset", [0, 0])[:2]
            sx, sy = int(round(ox * size[0])) % size[0], int(round(oy * size[1])) % size[1]
            h = np.roll(np.roll(g, -sy, axis=0), -sx, axis=1)  # UV + Offset
        a = mask * (1.0 - np.clip(h - 1.0 + 2.0 * float(d.get("transition", 0.45)), 0, 1))
        col = np.clip(np.array(d.get("tint", [1, 1, 1]), np.float32), 0, 1)
        rgba = np.zeros((size[1], size[0], 4), np.uint8)
        rgba[..., :3] = (np.power(col, 1 / 2.2) * 255 + 0.5).astype(np.uint8)
        rgba[..., 3] = np.clip(a * 255 + 0.5, 0, 255).astype(np.uint8)
    (out / f"{short}.paa").write_bytes(paa_dxt5.paa_bytes(rgba, dxt1=False))
    notes.append(f"{short}: Abziehbild {d['kind']} {d.get('albedo') or d.get('mask')} "
                 f"{'Kanal ' + 'RGB'[int(d.get('channel', 0))] if d['kind'] == 'text' else ''} {rgba.shape[1]}x{rgba.shape[0]}, "
                 f"Deckkraft im Mittel {rgba[..., 3].mean() / 255:.2f}")


def build(e, mats, texdir, out, notes):
    if e.get("decal"):
        return build_decal(e, texdir, out, notes)
    m, L, short = e["mat"], e["layer"], e["short"]
    base, nrm, orm, tint = fd.mat_layers(mats.get(e["base"], {}))[L]
    if m != e["base"]:
        vb = variant(base, m, e["base"])
        if tex(texdir, vb):
            notes.append(f"{short}: Farbvariante {m} mit {vb}")
            base = vb
    if m == "MI_Emissive_White01a" or not tex(texdir, base):
        col = (255, 255, 255) if m == "MI_Emissive_White01a" else ((105, 98, 90) if "Debris" in m else (128, 128, 128))
        rgba = np.zeros((8, 8, 4), np.uint8)
        if e.get("aus"):
            col = tuple(int(c * float(e.get("dunkel", 1.0))) for c in col)
        rgba[...] = col + (255,)
        (out / f"{short}.paa").write_bytes(paa_dxt5.paa_bytes(rgba, dxt1=True))
        notes.append(f"{short}: {m} ohne Farbtextur, Farbe {col}")
        return
    src = tex(texdir, base)
    size0 = Image.open(src).size
    rgba = load(src, fit(size0, MAX_BASE))
    if rgba[..., :3].max() < 8:
        sub = fd.BLANK_SUB.get(base)
        if sub and tex(texdir, sub):
            rgba = load(tex(texdir, sub), fit(Image.open(tex(texdir, sub)).size, MAX_BASE))
            notes.append(f"{short}: {base} leer, ersetzt durch {sub}")
        else:
            col = next((c for k, c in fd.BLANK_COL.items() if k in m), (120, 120, 118))
            rgba[...] = col + (255,)
            notes.append(f"{short}: {base} leer, Farbe {col}")
    size = (rgba.shape[1], rgba.shape[0])
    a = rgba[..., 3].astype(np.float32) / 255.0
    a_src = a.copy()
    info = UE["inst"].get(m) or UE["inst"].get(e["base"])
    basic = bool(info and info["master"] == "M_Env_Basic")
    if not basic and not fd.alpha_ok(m) and (a < 0.5).mean() > 0.2 and tex(texdir, fd.UNDER.get(base)):
        under = load(tex(texdir, fd.UNDER[base]), size)[..., :3].astype(np.float32)
        rgba[..., :3] = (rgba[..., :3] * a[..., None] + under * (1 - a[..., None])).astype(np.uint8)
        notes.append(f"{short}: {base} ueber {fd.UNDER[base]} gelegt")
    alpha = fd.alpha_ok(m) and rgba[..., 3].min() <= 200
    if not alpha:
        rgba[..., 3] = 255
    rgb, adj = adjust(base, (rgba[..., :3].astype(np.float32) / 255.0) ** 2.2)
    if adj:
        notes.append(f"{short}: Farbkorrektur von {base} {UE['adj'][base]}")
    rgb = rgb * tint[None, None, :]
    rgb, _ = detail_bake(m, e["base"], texdir, rgb, a_src, notes, short)
    sc = mats.get(e["base"], {}).get("_scalars", {})
    em = float(sc.get("Emissve Strength", sc.get("Emissive Strength", 0.0)))
    if e.get("tint") is not None:
        # Korbglas (18.11.): hell leuchtend bzw. rot leuchtend -- Farbe des Glases mal Faktor je Kanal
        rgb = np.clip(rgb * np.asarray(e["tint"], np.float32), 0, 1 if rgb.max() <= 1.0 else 255)
        notes.append(f"{short}: Korbglas, Farbe x {e['tint']}")
    if e.get("aus"):
        # Aus-Fassung einer Lampe (fab_demo LAMP, 15.11.): kein Leuchten; das Glas dunkel wie eine erloschene Birne
        rgb = rgb * float(e.get("dunkel", 1.0))
        notes.append(f"{short}: Lampe aus, Helligkeit x {e.get('dunkel', 1.0):g}")
    elif em > 0 and (m.endswith("_Light") or "Emissive" in m):
        # Leuchtglas (11.11., Eigentuemer: "fast alle Lampen schwarz statt mit einer Licht-Textur"): Unreal zeichnet
        # es als Farbe x Emissive-Staerke (5) und ohne Verdeckung. Hier lag die AO der Karte (im Lampenkorb fast 0)
        # darauf -- das Glas wurde schwarz. Jetzt: keine AO, Farbe x Staerke (weich begrenzt), wie ein Leuchtmittel.
        rgb = 1.0 - np.exp(-rgb * min(em, 6.0) * 1.2)
        notes.append(f"{short}: {m} leuchtet (Emissive {em:g}): ohne AO, aufgehellt")
        orm = None
    if orm and tex(texdir, orm):
        ao = load(tex(texdir, orm), size)[..., 0].astype(np.float32) / 255.0
        if ao.mean() > 0.05:
            rgb *= ao[..., None]
    rgba[..., :3] = np.clip(np.power(np.clip(rgb, 0, 1), 1 / 2.2) * 255 + 0.5, 0, 255).astype(np.uint8)
    del rgb
    if alpha:
        rgba = np.asarray(Image.fromarray(rgba).resize(fit(size, MAX_ALPHA), Image.LANCZOS)).copy()
    (out / f"{short}.paa").write_bytes(paa_dxt5.paa_bytes(rgba, dxt1=not alpha))
    if nrm and tex(texdir, nrm):
        n = load(tex(texdir, nrm), fit(Image.open(tex(texdir, nrm)).size, MAX_NRM))
        nohq = fd.normal_nohq(n)
        h, hs = height(texdir, orm, (n.shape[1], n.shape[0]))
        if h is not None:  # Parallax (POM) der Engine: Hoehe im ROT-Kanal der _nohq, 0 = keine
            nohq[..., 0] = h
            notes.append(f"{short}: Parallax-Hoehe aus {hs}")
        (out / f"{short}_nohq.hoehe").write_text(hs or "keine")
        (out / f"{short}_nohq.paa").write_bytes(paa_dxt5.paa_bytes(nohq))
    notes.append(f"{short}: {m} {L} {base} {rgba.shape[1]}x{rgba.shape[0]} {'DXT5' if alpha else 'DXT1'}"
                 + (f", Normalen {nrm}" if nrm else ""))


def main():
    exp, stage = Path(sys.argv[1]), Path(sys.argv[2])
    part, parts = (int(sys.argv[3]), int(sys.argv[4])) if len(sys.argv) > 4 else (0, 1)
    mats = json.loads((exp / "materials.json").read_text())
    MATS.update(mats)
    if os.environ.get("OP_FAB_ALPHA_EXPORT") == "1":  # ue2op.py: Blend-Modus aus dem Export statt Namensliste
        fd.ALPHA_MATS.update(k for k, v in mats.items() if isinstance(v, dict) and v.get("_alpha"))
    ue_extra(exp)
    neu = os.environ.get("OP_FAB_TEX_NEU", "0") == "1"
    plan = json.loads((stage / "texplan.json").read_text())
    texdir = exp / "textures"
    notes = []
    for e in plan[part::parts]:
        betroffen = neu and (UE["adj"].get(fd.mat_layers(mats.get(e["base"], {}))[e["layer"]][0], (1, 1, 1)) != (1, 1, 1)
                             or ((UE["inst"].get(e["mat"]) or UE["inst"].get(e["base"]) or {}).get("master") == "M_Env_Basic"
                                 and any(mats.get(e["base"], {}).get("_scalars", {}).get(k, 0)
                                         for k in ("Detail Diffuse Intensity", "Detail 2 Diffuse Intensity"))))
        if (stage / f"{e['short']}.paa").exists() and not betroffen:
            # schon gebaut (vor der Parallax-Hoehe?): nur die _nohq neu, einmal
            mark = stage / f"{e['short']}_nohq.hoehe"
            _, nrm, orm, _ = fd.mat_layers(mats.get(e["base"], {}))[e["layer"]]
            if mark.exists() or not tex(texdir, nrm):
                continue
            n = load(tex(texdir, nrm), fit(Image.open(tex(texdir, nrm)).size, MAX_NRM))
            nohq = fd.normal_nohq(n)
            h, hs = height(texdir, orm, (n.shape[1], n.shape[0]))
            if h is not None:
                nohq[..., 0] = h
            (stage / f"{e['short']}_nohq.paa").write_bytes(paa_dxt5.paa_bytes(nohq))
            mark.write_text(hs or "keine")
            print(f"{e['short']} nohq neu ({hs or 'ohne Hoehe'})", flush=True)
            continue
        t0 = time.time()
        build(e, mats, texdir, stage, notes)
        print(f"{e['short']} {time.time() - t0:.0f}s {notes[-1] if notes else ''}", flush=True)
    with open(stage / f"texturen-{part}.txt", "a", encoding="utf-8") as f:
        f.write("\n".join(notes) + "\n")


if __name__ == "__main__":
    main()
