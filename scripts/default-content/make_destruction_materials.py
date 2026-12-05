"""DESTRUCTION-MATERIALS (design notes, items 1, 3, 5): the texture -> breakable-material
table for every building and object texture the retail OFP/CWA worlds place, keyed by the RETAIL texture path.

Inputs are the retail data, extracted outside git (none of it is committed; only the derived table is):
  --inventory  JSON of every placed model's LOD sections (texture, triangles, flags), from `PoseidonTools terrain
               objects` over abel/cain/eden/intro/noe and `PoseidonTools model inspect -t --sections` per model
  --png        the textures decoded to PNG (`PoseidonTools image convert`), named <path with \\ as __>.png
Output: content/default-packs/visual/destruction-materials.json

Per texture:
  class        one of destruction-textures.json's fracture classes (concrete, brick, brick_plastered, plaster, wood,
               sheet_metal, stone, roof_tile) or glass / none (not a wall: foliage, roads, wire, decor). From the
               texture's name (Czech/English tokens, the same families as engine/WgpuRenderer/OfpMaterial.hpp), then the
               models that use it.
  atlas        true when the image splits into regions of clearly different colour statistics (a facade with windows,
               a door, timber trim); `wallRects` are then the UV rectangles of the dominant (wall) region, estimated
               from a 8x8 grid of the image -- always `confidence: low`. A uniform texture is one wall rect [0,0,1,1].
  wallThicknessM  the wall type's typical thickness (estimated; see wallTypes), null where not a wall
  dustRgb      the wall region's mean colour, lightened and desaturated toward dust (sRGB 0..255)
  interior     the interior kind of destruction-textures.json (masonry_farmhouse / masonry_townhouse /
               timber_outbuilding) the models suggest
  confidence   high (an explicit name token), medium (from the models), low (fallback or an estimated atlas)
"""

import argparse
import json
import re
from pathlib import Path

import numpy as np
from PIL import Image

BS = chr(92)

# texture-name tokens -> class, in order (the specific part first)
TOKENS = [
    ("glass", ["sklo", "skla", "glass"]),
    ("none", ["list", "jehl", "krovi", "bush", "leaf", "trava", "grass", "smrk", "borov", "strom", "kura", "kmen",
              "bark", "asfalt", "silnic", "cesta", "ces_", "sil_", "asf_", "road", "pletiv", "barbed", "drat",
              "ostnat", "lampa", "svetl", "znack", "cedul", "sign", "black_sum", "spina", "stin", "shadow",
              "vlajk", "flag", "latk", "plachta", "tarp", "obec", "tabul", "reklam", "cisla", "napis"]),
    ("roof_tile", ["strech", "taska", "tasky", "krytin", "roof", "sindel", "eternit", "kachl"]),
    ("sheet_metal", ["plech", "zelez", "kov", "metal", "rezav", "okap", "trubk", "roura", "nadrz", "kontejner", "zabradl",
                     "anten", "stozar", "cistern", "iron", "steel", "rust", "hangar", "garaz_vrata", "brana"]),
    ("wood", ["drev", "prkn", "planky", "tram", "wood", "plank", "lavick", "plot", "dvere", "stodol", "srub",
              "bedn", "fence", "door", "futra", "telegraf", "barabiz", "bouda", "kurnik", "seno", "podlaha_prkna"]),
    ("brick", ["cihl", "cihel", "brick", "zdivo", "komin"]),
    ("stone", ["kamen", "skal", "rock", "stone", "dlazb", "zula", "mramor", "pomnik", "zidk", "podezdiv", "piskov"]),
    ("concrete", ["beton", "concrete", "panel", "blok", "cement", "jezek", "bunkr", "bunker", "silo", "most"]),
    ("plaster", ["tapet", "strop", "_in.", "_in_", "stena_in", "stenain", "interier"]),
    ("brick_plastered", ["omit", "zed", "stena", "fasad", "dum", "domek", "domy", "mesto", "kostel", "kaple",
                         "hospoda", "budov", "hruzdum", "majak", "statek", "kasarn", "skola", "nadrazi"]),
]
MODEL_TOKENS = [
    ("wood", ["stodol", "barabiz", "bouda", "kurnik", "seno", "chata", "srub", "posed", "plot"]),
    ("concrete", ["panel", "blok", "bunkr", "bunker", "silo", "most", "jezek", "beton"]),
    ("sheet_metal", ["hangar", "plech", "kontejner", "cistern", "garaz"]),
    ("brick_plastered", ["dum", "domek", "domy", "mesto", "kostel", "kaple", "hospoda", "budov", "hous", "majak",
                         "statek", "kasarn", "skola", "nadrazi", "fabrika", "tovarn", "zamek", "hrad"]),
    ("stone", ["zidk", "zed", "skal", "kamen", "rock", "helfenburg", "hrad", "cimbur", "pomnik"]),
]

# Item 3: layer build-up per wall type (outer -> inner), interior colour, physics (item 5). Thicknesses are the
# common build-ups of the 1980s central-European buildings OFP depicts (estimated, not measured from the models).
WALL_TYPES = {
    "brick_plastered": {"layers": [["render", 0.025, "plaster"], ["core", 0.40, "brick"], ["inner_plaster", 0.015, "plaster"]],
                        "interiorRgb": [196, 188, 170], "densityKgM3": 1800, "break": "brittle"},
    "brick": {"layers": [["core", 0.30, "brick"], ["inner_plaster", 0.015, "plaster"]],
              "interiorRgb": [190, 182, 166], "densityKgM3": 1800, "break": "brittle"},
    "concrete": {"layers": [["skin", 0.01, "concrete"], ["core", 0.20, "concrete"], ["inner_plaster", 0.01, "plaster"]],
                 "interiorRgb": [184, 182, 176], "densityKgM3": 2400, "break": "brittle"},
    "plaster": {"layers": [["plaster", 0.015, "plaster"], ["core", 0.10, "brick"], ["plaster", 0.015, "plaster"]],
                "interiorRgb": [200, 194, 180], "densityKgM3": 1400, "break": "brittle"},
    "stone": {"layers": [["core", 0.50, "stone"], ["inner_plaster", 0.02, "plaster"]],
              "interiorRgb": [170, 164, 150], "densityKgM3": 2500, "break": "brittle"},
    "wood": {"layers": [["boards", 0.025, "wood"], ["frame_gap", 0.10, "none"], ["inner_boards", 0.02, "wood"]],
             "interiorRgb": [120, 92, 64], "densityKgM3": 550, "break": "splintering"},
    "sheet_metal": {"layers": [["sheet", 0.002, "sheet_metal"]], "interiorRgb": [80, 80, 78], "densityKgM3": 7850,
                    "break": "bending"},
    "roof_tile": {"layers": [["tiles", 0.02, "roof_tile"], ["battens", 0.04, "wood"]], "interiorRgb": [110, 86, 62],
                  "densityKgM3": 1900, "break": "brittle"},
    "glass": {"layers": [["pane", 0.004, "glass"]], "interiorRgb": None, "densityKgM3": 2500, "break": "shatter"},
}
INTERIOR = {"wood": "timber_outbuilding", "sheet_metal": "timber_outbuilding", "concrete": "masonry_townhouse"}


def stem(path: str) -> str:
    return path.split(BS)[-1].rsplit(".", 1)[0]


def by_tokens(name: str, table):
    for cls, toks in table:
        if any(t in name for t in toks):
            return cls
    return None


def analyse(png: Path):
    im = Image.open(png).convert("RGBA")
    a = np.asarray(im.resize((64, 64), Image.BOX), np.float32) / 255.0
    rgb, alpha = a[..., :3], a[..., 3]
    g = 8
    cells = a.reshape(g, 64 // g, g, 64 // g, 4).mean(axis=(1, 3))
    crgb, calpha = cells[..., :3], cells[..., 3]
    # cluster the cells greedily by colour (distance in sRGB 0..1), alpha-cut cells are their own region
    flat = crgb.reshape(-1, 3)
    opaque = calpha.reshape(-1) > 0.6
    labels = -np.ones(flat.shape[0], int)
    centres = []
    for i in np.argsort(-opaque.astype(int)):
        if not opaque[i]:
            continue
        for k, c in enumerate(centres):
            if np.linalg.norm(flat[i] - c) < 0.12:
                labels[i] = k
                break
        else:
            centres.append(flat[i].copy())
            labels[i] = len(centres) - 1
    counts = np.bincount(labels[labels >= 0], minlength=max(len(centres), 1)) if centres else np.array([0])
    share = counts / max(labels.size, 1)
    dominant = int(np.argmax(counts)) if centres else -1
    big = int((share > 0.12).sum())
    clear = float((alpha < 0.5).mean())
    # an atlas: two or more large regions that are clearly different (not a plank's grain or a stain), or cut-outs
    # (window holes) in an otherwise opaque texture
    sep = 0.0
    if big >= 2:
        order = np.argsort(-share)
        sep = float(np.linalg.norm(centres[order[0]] - centres[order[1]]))
    atlas = bool((big >= 2 and sep > 0.22 and share.max(initial=0) < 0.8) or (0.05 < clear < 0.6))
    # the wall region: the colour mode of the opaque, not-dark cells (dark cells are openings, shadows, trim) --
    # the cell with the most neighbours in colour within 0.2 -- and every cell that close to it
    lum = flat @ np.array([0.2126, 0.7152, 0.0722])
    cand = opaque & (lum > 0.12)
    if not cand.any():
        cand = opaque if opaque.any() else np.ones_like(opaque)
    dist = np.linalg.norm(flat[:, None, :] - flat[None, :, :], axis=2)
    near = (dist < 0.2) & cand[None, :]
    # weighted toward the brighter areas: rendered and painted walls are the light surface of an OFP atlas, the
    # dark bands are roof shadow, sky fill and openings
    density = np.where(cand, near.sum(axis=1) * np.clip(lum * 2.5, 0.25, 1.5), -1)
    mode = int(np.argmax(density))
    member = near[mode] & cand
    mask = member.reshape(g, g)
    labels = np.where(member, 0, -1)
    dominant = 0
    wall_rgb = flat[labels == dominant].mean(axis=0) if dominant >= 0 else rgb.reshape(-1, 3).mean(axis=0)
    return atlas, mask, wall_rgb, clear


def rects(mask: np.ndarray):
    """Greedy maximal rectangles over the dominant cells (UV, v down, 0..1)."""
    g = mask.shape[0]
    left = mask.copy()
    out = []
    while left.any():
        ys, xs = np.nonzero(left)
        y0, x0 = ys[0], xs[0]
        x1 = x0
        while x1 + 1 < g and left[y0, x1 + 1]:
            x1 += 1
        y1 = y0
        while y1 + 1 < g and left[y1 + 1, x0:x1 + 1].all():
            y1 += 1
        left[y0:y1 + 1, x0:x1 + 1] = False
        if (x1 - x0 + 1) * (y1 - y0 + 1) >= 4:
            out.append([round(x0 / g, 3), round(y0 / g, 3), round((x1 + 1) / g, 3), round((y1 + 1) / g, 3)])
    return out[:8]


def dust(rgb, cls):
    lum = float(np.dot(rgb, [0.2126, 0.7152, 0.0722]))
    grey = np.array([min(1.0, lum * 1.25 + 0.08)] * 3)
    mix = {"wood": 0.15, "sheet_metal": 0.6, "glass": 0.8}.get(cls, 0.4)
    d = rgb * (1 - mix) + grey * mix
    return [int(round(v * 255)) for v in np.clip(d, 0, 1)]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--inventory", type=Path, required=True, help="texset.json: texture -> {tris, models, flags, placed}")
    ap.add_argument("--png", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()
    tex = json.loads(a.inventory.read_text())
    entries = []
    stats = {}
    for path in sorted(tex):
        info = tex[path]
        name = stem(path)
        cls = by_tokens(name, TOKENS)
        conf = "high" if cls else None
        models = info["models"]
        if cls is None and ("okn" in name or "window" in name):
            cls, conf = "glass", "medium"  # refined below: an opaque window texture is a facade
        if cls is None:
            votes = [by_tokens(stem(m), MODEL_TOKENS) or ("brick_plastered" if BS + "hous" + BS in m else None)
                     for m in models]
            votes = [v for v in votes if v]
            if votes:
                cls = max(set(votes), key=votes.count)
                conf = "medium"
            else:
                cls, conf = "none", "low"
        png = a.png / (path.replace(BS, "__") + ".png")
        atlas, wall_rects, rgb, clear = False, [[0, 0, 1, 1]], np.array([0.5, 0.5, 0.5]), 0.0
        if png.exists():
            atlas, mask, rgb, clear = analyse(png)
            if cls == "glass" and conf == "medium" and clear < 0.05:
                cls = "brick_plastered"  # a window texture with no transparency: the facade around painted panes
            if atlas and cls not in ("none", "glass"):
                wall_rects = rects(mask) or [[0, 0, 1, 1]]
                conf = "low"
        e = {"path": path, "class": cls}
        if cls in ("none",):
            e["confidence"] = conf
            e["models"] = len(models)
            entries.append(e)
            stats[cls] = stats.get(cls, 0) + 1
            continue
        wt = WALL_TYPES.get(cls, {})
        e["atlas"] = atlas
        e["wallRects"] = wall_rects
        e["wallThicknessM"] = round(sum(l[1] for l in wt.get("layers", [])), 3) if wt else None
        e["dustRgb"] = dust(np.asarray(rgb), cls)
        mt = " ".join(stem(m) for m in models)
        e["interior"] = INTERIOR.get(cls, "masonry_townhouse" if "mesto" in mt or "budov" in mt else "masonry_farmhouse")
        e["confidence"] = conf
        e["models"] = len(models)
        entries.append(e)
        stats[cls] = stats.get(cls, 0) + 1
    out = {
        "api": 1,
        "comment": "DESTRUCTION-MATERIALS (design notes items 1, 3, 5): every texture the "
                   "retail OFP/CWA worlds (abel, cain, eden, intro, noe) place on a non-vegetation object, keyed by its "
                   "retail path (a replacement keeps it as `source` in material-overrides.json). Generated by "
                   "scripts/default-content/make_destruction_materials.py from the retail data (not in git). class = a "
                   "fracture class of destruction-textures.json, or glass / none (not a wall). wallRects = UV rects "
                   "[u0, v0, u1, v1] (v down) of the wall surface; estimated from the image for atlases (confidence low). "
                   "wallThicknessM / wallTypes / densityKgM3 / break are typical build-ups, estimated. dustRgb sRGB. "
                   "interior = a destruction-textures.json interior kind. aliases: old -> new texture paths if one is "
                   "ever renamed.",
        "aliases": {},
        "wallTypes": {k: {"layers": [{"name": l[0], "thicknessM": l[1], "class": l[2]} for l in v["layers"]],
                          "interiorRgb": v["interiorRgb"], "densityKgM3": v["densityKgM3"], "break": v["break"]}
                      for k, v in WALL_TYPES.items()},
        "textures": entries,
    }
    a.out.write_text(json.dumps(out, indent=1) + "\n")
    print(len(entries), stats)
    print("low confidence:", sum(1 for e in entries if e["confidence"] == "low"),
          "atlas:", sum(1 for e in entries if e.get("atlas")))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
