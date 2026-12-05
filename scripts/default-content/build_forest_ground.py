"""Build the @OP_ForestGround default content pack: Poly Haven's CC0 mossy rocks, stumps, a dead trunk, roots and dry
branches, and procedural undergrowth (ferns, low bushes, saplings, leaf litter; generate_undergrowth.py, CC0 photo
textures) on the forest floor (owner, 2026-11-06: "exchange some of forest ground", then "fix and extend"), from the
committed source in content/default-packs/forest-ground/source (convert_forest_ground.py's and convert_undergrowth.py's
output). The same builder compiles the Fab pack (Build-FabForest.ps1 -Rebuild: --prefix op_fab_forest).

Where the forest floor is: Everon places no loose rocks at all (eden.wrp has no Kamen*/skala), and its forest floor is
the inside of the forest squares (les ctverec*, 50 m blocks). So the pieces are a ground SCATTER around those squares
(models.json "scatter_sets", ModelCache::Scatter, laid by Landscape::PlaceGroundScatter, GroundScatter.cpp): a few
inside each square, more along the sides that border open ground (forest edges and clearings) and along the roads
through it, in clusters -- a log with rocks, branches and ferns -- rather than a uniform spread. The squares themselves
stay as they are (SW Vegetation's or the retail ones).

Colour. The scans' albedo is physically calibrated (Rock Moss Set 02 samples at sRGB ~80, 0.08 linear), but the scene
is lit and exposed for OFP's dark-authored textures (SWV bark and the forest floor read sRGB ~35-55), so sunlit a scan
came out pale and sandy -- three times the floor's brightness; the first version's 0.7 gain in sRGB was only x0.46 in
light. Every photo texture is now scaled IN LINEAR LIGHT so that the texels its model actually uses (the UV islands, or
the alpha coverage) average a target luminance (ALBEDO), hue and contrast kept.

Malden's loose rocks (data3d\\Kamen1..5_zula/piskovec, ~600 placed) take a mossy rock as their visual levels, fitted
to the retail rock's box; every other level of the retail rock (geometry, fire, view) is kept, read from the retail
Data3D.pbo with PoseidonFormats (--retail, --dll; skipped without them).

Every entry is opt-in until the owner has seen it: OP_FOREST_GROUND=1 (rocks and deadwood, with their ferns and
bushes), OP_UNDERGROWTH=1 (the undergrowth and litter), OP_FAB_FOREST=1 (the Fab pack).

    python build_forest_ground.py --tools <PoseidonTools.exe> --out <dist>/assets/Mods/@OP_ForestGround
        [--retail <game dir> --dll <PoseidonFormats.dll>]
"""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from generate_tank import mlod_level  # noqa: E402
import generate_undergrowth as ug  # noqa: E402
import generate_floor_debris as fd  # noqa: E402

SOURCE = ROOT / "content/default-packs/forest-ground"
PREFIX = "op_forest_ground"
OPTIN = "OP_FOREST_GROUND"
OPTIN_UNDERGROWTH = "OP_UNDERGROWTH"
LOD_RES = (0.5, 2.0, 5.0)  # the scanned pieces' visual levels (as the hedges have them)
RES_GEOMETRY = 1e13
VISUAL_MAX = 1000.0
# the forest SQUARES (stock names) the islands place: the scatter's owners
SQUARES = ["les ctverec", "les ctverec dark", "les ctverec mlazi", "les ctverec pruchozi_t1", "les ctverec pruchozi_t2",
           "les_su_ctver", "les_su_ctver_mlaz", "les_su_ctver_pruhozi", "les_su_ctver_pruhozi_t1",
           "les_su_ctver_pruhozi_t2"]
# more forest: not owners (only half a triangle's footprint is forest), but not open ground either -- a square's side
# against one of these is not a forest edge
FOREST = ["les trojuhelnik", "les trojuhelnik dark", "les trojuhelnik mlazi", "les trojuhelnik pruchozi",
          "les trojuhelnik pruchozi_t1", "les trojuhelnik pruchozi_t2", "les_su_troj", "les_su_troj_mlaz",
          "les_su_troj_pruhozi"]
# road models (name fragments): kept clear, and their verges count as open ground
ROADS = ["cesta", "silnice", "asfaltka", "asfatlka"]
# Malden's loose rocks (retail names, lower case as Data3D.pbo stores them) -> the mossy rock whose visual levels they take
KAMEN = {f"kamen{k}_{kind}": f"mossrock_{m:02d}"
         for kind, picks in (("zula", (1, 2, 4, 5, 6)), ("piskovec", (7, 9, 10, 11, 13)), ("piskovec2", (8, 12, 3, 7, 9)))
         for k, m in zip(range(1, 6), picks)}
# target mean LINEAR luminance of the texels a model uses (see the docstring). Measured against the scene: sunlit at
# 11:00 an albedo of 0.03 renders like Everon's forest floor (~sRGB 120), the moss a little darker, lichen lighter.
ALBEDO = {"rock": 0.024, "wood": 0.024, "moss": 0.030, "fern": 0.020, "sprigs": 0.019, "bark": 0.022, "litter": 0.020,
          "floor_moss": 0.028, "floor_litter": 0.045}
# saturation in linear light (1 = as photographed). The renderer's foliage look (map=bush) lifts leaves toward lime, and
# Scattered Leaves is an autumn photo: both are brought toward the summer forest's olive and dead-brown.
SATURATION = {"rock": 0.8, "fern": 0.72, "sprigs": 0.75, "litter": 0.45}
ROCK_SINK = 0.15  # rocks sink this share of their height: a scan's base is rounded, and must not float on a slope


def kind_of(key):
    if key.startswith(("mossrock", "ledge_rock", "cliff")):
        return "rock"
    if key.startswith(("moss_small", "embankment")):
        return "moss"
    return "wood"


def piece_lod(arr, level, scale, res, texture, fit=None):
    """One visual level from the converted mesh (PoseidonFormats' frame: faces outward, normals inward): its base at
    y 0 and centred on x/z, or fitted into the box `fit` (lo, hi)."""
    pos = arr[f"pos{level}"].astype(np.float64).reshape(-1, 3) * scale
    nrm = arr[f"nrm{level}"].astype(np.float64).reshape(-1, 3)
    lo, hi = pos.min(0), pos.max(0)
    if fit is None:
        pos -= np.array([(lo[0] + hi[0]) / 2, lo[1], (lo[2] + hi[2]) / 2])
    else:
        flo, fhi = fit
        k = (fhi - flo) / np.maximum(hi - lo, 1e-6)
        pos = (pos - lo) * k + flo
        nrm = nrm / k  # (normals under a non-uniform scale: the inverse transpose)
        nrm /= np.maximum(np.linalg.norm(nrm, axis=1, keepdims=True), 1e-9)
    n = len(pos)
    return dict(res=res, pos=pos, nrm=nrm, uv=arr[f"uv{level}"].astype(np.float64).reshape(-1, 2),
                vflags=np.zeros(n, np.uint32), faces=np.arange(n, dtype=np.int64).reshape(-1, 3),
                fmat=np.zeros(n // 3, np.int64), fflags=np.zeros(n // 3, np.uint32), textures=[texture], sels={},
                props=[])


def box_geometry(pos):
    """A collision box over the lower 70 % of the piece's visual extent, inset 15 % (one convex component)."""
    lo, hi = pos.min(0).copy(), pos.max(0).copy()
    inset = (hi - lo) * 0.15
    lo[[0, 2]] += inset[[0, 2]]
    hi[[0, 2]] -= inset[[0, 2]]
    hi[1] = lo[1] + (hi[1] - lo[1]) * 0.7
    c = np.array([[x, y, z] for x in (lo[0], hi[0]) for y in (lo[1], hi[1]) for z in (lo[2], hi[2])])
    quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
    centre = c.mean(0)
    faces = []
    for a, b, cc, d in quads:
        for f in ((a, b, cc), (a, cc, d)):
            out = np.dot(np.cross(c[f[1]] - c[f[0]], c[f[2]] - c[f[0]]), c[f[0]] - centre) > 0
            faces.append(f if out else (f[0], f[2], f[1]))  # (outward, as PoseidonFormats reads)
    return dict(res=RES_GEOMETRY, pos=c, nrm=np.tile([0.0, -1.0, 0.0], (8, 1)), uv=np.zeros((8, 2)),
                vflags=np.zeros(8, np.uint32), faces=np.array(faces, np.int64), fmat=np.full(12, -1, np.int64),
                fflags=np.zeros(12, np.uint32), textures=[], sels={"component01": list(range(8))},
                props=[("dammage", "no")])


def mlod(lods):
    blobs = [mlod_level(l, np.full(len(l["pos"]), 250.0) if l["res"] == RES_GEOMETRY and not l.get("retail") else None)
             for l in lods]
    return b"MLOD" + bytes([1, 1, 0, 0]) + len(blobs).to_bytes(4, "little") + b"".join(blobs)


# ---------------------------------------------------------------- textures
def to_linear(c):
    c = c / 255.0
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def to_srgb(l):
    l = np.clip(l, 0.0, 1.0)
    return np.where(l <= 0.0031308, l * 12.92, 1.055 * l ** (1 / 2.4) - 0.055) * 255.0


def calibrate(px, mask, target, saturation=1.0):
    """Scale `px` (sRGB) in linear light so the texels under `mask` average `target` luminance (and scale its
    saturation about each texel's luminance)."""
    lin = to_linear(px.astype(np.float64))
    lum = lin @ np.array([0.2126, 0.7152, 0.0722])
    lin = lum[..., None] + (lin - lum[..., None]) * saturation
    w = mask.astype(np.float64)
    mean = (lum * w).sum() / max(w.sum(), 1e-9)
    k = target / max(mean, 1e-6)
    return np.clip(to_srgb(lin * k), 0, 255).astype(np.uint8), mean, k


def uv_mask(uv_sets, size):
    """The texels a mesh samples: its level-0 UV triangles drawn into a mask (v down, as the engine reads)."""
    im = Image.new("L", size)
    d = ImageDraw.Draw(im)
    for uv in uv_sets:
        for t in uv.reshape(-1, 3, 2):
            d.polygon([(float(u) * size[0], float(v) * size[1]) for u, v in t], fill=255)
    return np.asarray(im, np.float32) / 255


def height_from_normal(n):
    """OBJECT-POM (the development guidelines 1f2): a relief height 0..1 integrated from an OpenGL normal map (uint8 RGB, y up) when the
    download has no displacement: the slopes -nx/nz, -ny/nz integrated in the frequency domain (Frankot-Chellappa,
    periodic), the lowest frequencies damped (a UV atlas has no meaning across its islands, only locally), stretched
    over the 1st..99th percentile."""
    v = n.astype(np.float64) / 255.0 * 2.0 - 1.0
    nz = np.maximum(v[..., 2], 0.2)
    p, q = -v[..., 0] / nz, v[..., 1] / nz  # (image rows run down: OpenGL y up is -d/drow)
    h, w = p.shape
    fy = np.fft.fftfreq(h)[:, None]
    fx = np.fft.fftfreq(w)[None, :]
    denom = (2 * np.pi) ** 2 * (fx ** 2 + fy ** 2)
    denom[0, 0] = 1.0
    H = (-1j * 2 * np.pi * fx * np.fft.fft2(p) - 1j * 2 * np.pi * fy * np.fft.fft2(q)) / denom
    H *= 1.0 - np.exp(-(fx ** 2 + fy ** 2) / (2 * (10.0 / max(h, w)) ** 2))  # (local relief only: an atlas's islands
    #  do not join, and their seams would ring as bowls and spikes)
    H *= np.exp(-(fx ** 2 + fy ** 2) / (2 * 0.12 ** 2))  # (and no single-texel speckle)
    H[0, 0] = 0.0
    z = np.real(np.fft.ifft2(H)) / max(h, w)
    lo, hi = np.percentile(z, 3), np.percentile(z, 97)
    return np.clip((z - lo) / max(hi - lo, 1e-9), 0.0, 1.0)


def write_texture(name, colour, stage, tools, tmp, target, mask=None, alpha=None, normal=None, saturation=1.0,
                  height=None):
    """<name>.paa (DXT1, or DXT5 with an alpha) and <name>_nohq.paa (DXT5, the engine's layout: G = y down, B = z,
    A = x), the colour calibrated to `target` over `mask` (default: the alpha's coverage, else everything).
    OBJECT-POM (the development guidelines 1f2): the _nohq's free R carries a relief height for the object parallax -- `height` a
    displacement image (the Megascans download's), else integrated from the normal map (height_from_normal)."""
    px = np.asarray(Image.open(colour).convert("RGB"), np.uint8)
    a = None
    if alpha is not None:
        a = np.asarray(Image.open(alpha).convert("L").resize(px.shape[1::-1], Image.LANCZOS), np.float32) / 255
        if mask is None:
            mask = (a > 0.5).astype(np.float32)
    if mask is None:
        mask = np.ones(px.shape[:2], np.float32)
    elif mask.shape != px.shape[:2]:
        mask = np.asarray(Image.fromarray((mask * 255).astype(np.uint8)).resize(px.shape[1::-1]), np.float32) / 255
    px, mean, k = calibrate(px, mask, target, saturation)
    jobs = []
    if a is not None:
        # a narrow soft rim (as the hedges' leaves): an anti-aliased cutout the renderer softens, not a blend
        t = np.clip((a - 0.3) / 0.4, 0, 1)
        rgba = np.dstack([px, (t * t * (3 - 2 * t) * 255).astype(np.uint8)])
        png = Path(tmp) / f"{name}.png"
        Image.fromarray(rgba).save(png)
        jobs.append((png, f"{name}.paa", "DXT5"))
    else:
        png = Path(tmp) / f"{name}.png"
        Image.fromarray(px).save(png)
        jobs.append((png, f"{name}.paa", "DXT1"))
    if normal is not None and Path(normal).exists():
        n = np.asarray(Image.open(normal).convert("RGB").resize(px.shape[1::-1], Image.LANCZOS), np.uint8)
        o = np.zeros(n.shape[:2] + (4,), np.uint8)
        o[..., 1] = 255 - n[..., 1]  # (OpenGL y up -> DirectX down)
        o[..., 2] = n[..., 2]
        o[..., 3] = n[..., 0]
        if height is not None and Path(height).exists():
            hm = np.asarray(Image.open(height).convert("F").resize(px.shape[1::-1], Image.LANCZOS), np.float64)
            lo, hi = np.percentile(hm, 1), np.percentile(hm, 99)
            hm = np.clip((hm - lo) / max(hi - lo, 1e-9), 0.0, 1.0)
        else:
            hm = height_from_normal(n)
        o[..., 0] = np.clip(hm * 255.0 + 0.5, 0, 255).astype(np.uint8)
        png = Path(tmp) / f"{name}_nohq.png"
        Image.fromarray(o).save(png)
        jobs.append((png, f"{name}_nohq.paa", "DXT5"))
    for png, out, fmt in jobs:
        subprocess.run([str(tools), "image", "convert", str(png), str(stage / out), "--format", fmt], check=True,
                       stdout=subprocess.DEVNULL)
    print(f"  texture {name}: mean linear {mean:.3f} -> {target:.3f} (x{k:.2f}){', alpha' if a is not None else ''}"
          f"{', normal' if normal is not None and Path(normal).exists() else ''}")
    return [j[1] for j in jobs]


def kamen_models(args, pieces, stage, tmp):
    """Malden's loose rocks: the retail levels kept, the visual ones a mossy rock fitted to the retail box."""
    if not args.retail or not args.dll or not (args.retail / "DTA" / "Data3D.pbo").exists() or not args.dll.exists():
        print("@OP_ForestGround: no --retail/--dll -- Malden's Kamen* rocks left stock")
        return []
    from generate_tank import Reader
    reader = Reader(str(args.dll))
    entries = []
    for stock, key in KAMEN.items():
        if key not in pieces:
            continue
        out = Path(tmp) / "retail"
        out.mkdir(exist_ok=True)
        subprocess.run([str(args.tools), "pbo", "extract", "-f", f"{stock}.p3d", str(args.retail / "DTA" / "Data3D.pbo"),
                        str(out)], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        hits = [p for p in out.rglob("*.p3d") if p.stem.lower() == stock.lower()]
        if not hits:
            continue
        lods, mass = reader.load(hits[0])
        visual = [l for l in lods if l["res"] < VISUAL_MAX]
        if not visual:
            continue
        fit = (visual[0]["pos"].min(0), visual[0]["pos"].max(0))
        p = pieces[key]
        new = []
        for i, l in enumerate(lods):
            if l["res"] < VISUAL_MAX:
                level = min(sum(1 for v in visual if v["res"] < l["res"]), len(LOD_RES) - 1)
                new.append(piece_lod(p["arr"], level, 1.0, l["res"], p["texture"], fit=fit))
            else:
                new.append(dict(l, retail=True))
        blobs = [mlod_level(l, mass if l["res"] == RES_GEOMETRY and mass is not None and len(mass) == len(l["pos"])
                            else None) for l in new]
        name = stock.lower()
        (stage / f"{name}.p3d").write_bytes(b"MLOD" + bytes([1, 1, 0, 0]) + len(blobs).to_bytes(4, "little")
                                            + b"".join(blobs))
        entries.append({"source": f"data3d\\{name}.p3d", "model": f"{PREFIX}\\{name}.p3d", "optin": OPTIN})
    print(f"@OP_ForestGround: {len(entries)} retail Kamen* rocks take mossy visual levels")
    return entries


# ---------------------------------------------------------------- placement
def scanned_pieces(key, model, height, sink, prefix):
    """The scatter entries of one scanned piece: the anchors it makes and the satellites it serves as."""
    m = f"{prefix}\\{key}.p3d"
    s = lambda **kw: dict(model=m, sink=round(sink, 3), **kw)  # noqa: E731
    if key.startswith("mossrock"):
        out = [s(weight=1.0, edge_weight=1.4, scale=[0.7, 1.35], tags=["rock"],
                 cluster=dict(count=[2, 5], radius=[1.4, 3.2], tags=["smallrock", "branch", "fern"]))]
        # the same rock small, round a log or a boulder
        out.append(s(weight=0, edge_weight=0, scale=[0.22, 0.45], tags=["smallrock"]))
        return out
    if key.startswith("stump"):
        return [s(weight=1.5, edge_weight=1.5, scale=[0.85, 1.3], tags=["stump"],
                  cluster=dict(count=[2, 4], radius=[0.9, 2.4], tags=["branch", "fern", "smallrock"]))]
    if key == "dead_trunk":
        return [s(weight=2.0, edge_weight=2.5, scale=[1.2, 1.8], tags=["log"],
                  cluster=dict(count=[3, 6], radius=[1.2, 3.6], tags=["branch", "smallrock", "fern", "bush"]))]
    if key in ("pine_roots", "dry_branches"):
        return [s(weight=0.6, edge_weight=0.6, scale=[0.8, 1.5], tags=["branch"])]
    # Fab
    if key.startswith(("ledge_rock", "cliff")):
        return [s(weight=1.0 if key.startswith("ledge") else 0.35, edge_weight=1.4, scale=[0.8, 1.25], tags=["rock"],
                  cluster=dict(count=[2, 4], radius=[1.8, 4.0], tags=["moss"]))]
    return [s(weight=1.0, edge_weight=1.3, scale=[0.8, 1.3], tags=["moss"])]


def main():
    global PREFIX, OPTIN
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tools", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--retail", type=Path)
    ap.add_argument("--dll", type=Path)
    # the private-licence variant (@OP_FabForest, the development guidelines rule 1g, Fab): its own source outside git, prefix op_fab_*
    # (which the tools refuse to unpack), opt-in variable, models marked op_licence=fab-standard, no undergrowth
    ap.add_argument("--source", type=Path, default=SOURCE / "source")
    ap.add_argument("--prefix", default=PREFIX)
    ap.add_argument("--optin", default=OPTIN)
    ap.add_argument("--mod-json", type=Path, default=SOURCE / "mod.json")
    ap.add_argument("--licence-property", help="op_licence value stamped on every model (fab-standard)")
    ap.add_argument("--no-kamen", action="store_true", help="leave the retail Kamen* rocks to the CC0 pack")
    ap.add_argument("--no-undergrowth", action="store_true")
    ap.add_argument("--no-floor", action="store_true", help="leave out the FLOOR-3D near-camera pieces")
    ap.add_argument("--binarise", action="store_true",
                    help="convert every model to ODOL in the archive (PoseidonTools model convert)")
    args = ap.parse_args()
    PREFIX, OPTIN = args.prefix, args.optin
    archive = PREFIX + ".pbo"
    src = args.source
    spec = json.loads((src / "pieces.json").read_text(encoding="utf-8"))
    undergrowth = not args.no_undergrowth and (src / "undergrowth" / "fern.jpg").exists()

    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / "stage"
        stage.mkdir()
        pieces, debris, files = {}, [], []
        # each texture's mask: every piece that uses it, its level-0 UV islands
        arrs = {key: np.load(src / p["mesh"]) for key, p in spec["pieces"].items()}
        by_texture = {}
        for key, p in spec["pieces"].items():
            by_texture.setdefault(p["texture"], []).append(key)
        print(f"{PREFIX}: textures")
        for tex, keys in by_texture.items():
            colour = src / "textures" / f"{tex}.jpg"
            size = Image.open(colour).size
            files += write_texture(tex, colour, stage, args.tools, tmp, ALBEDO[kind_of(keys[0])],
                                   mask=uv_mask([arrs[k]["uv0"] for k in keys], size),
                                   normal=src / "textures" / f"{tex}_normal.jpg",
                                   saturation=SATURATION.get(kind_of(keys[0]), 1.0),
                                   height=src / "textures" / f"{tex}_disp.png")
        print(f"{PREFIX}: scanned pieces")
        for key, p in spec["pieces"].items():
            arr = arrs[key]
            texture = f"{PREFIX}\\{p['texture']}.paa"
            lods = [piece_lod(arr, k, p["scale"], res, texture) for k, res in enumerate(LOD_RES)]
            # OBJECT-POM (the development guidelines 1f2): rocks get parallax from the height in their normal map's R
            if kind_of(key) == "rock":
                for lod in lods:
                    lod["props"] = list(lod["props"]) + [("objectpom", "1")]
            if p["solid"]:
                lods.append(box_geometry(lods[0]["pos"]))
            if args.licence_property:
                for lod in lods:
                    lod["props"] = list(lod["props"]) + [("op_licence", args.licence_property)]
            (stage / f"{key}.p3d").write_bytes(mlod(lods))
            height = float(lods[0]["pos"][:, 1].max())
            sink = max(p["sink"], ROCK_SINK * height) if key.startswith("mossrock") else p["sink"]
            if key.startswith(("moss_small", "embankment")):
                sink = 0.0  # (flat moss sheets: sunk, all but their bank went under the ground -- the "X")
            pieces[key] = dict(arr=arr, texture=texture)
            debris += scanned_pieces(key, f"{PREFIX}\\{key}.p3d", height, sink, PREFIX)
            print(f"  {key}: {' / '.join(str(len(l['faces'])) for l in lods[:3])} tris, height {height:.2f} m, "
                  f"sink {sink:.2f} m, collision {p['solid']}")

        sets = {}
        if undergrowth:
            ugsrc = src / "undergrowth"
            print(f"{PREFIX}: undergrowth textures")
            for name in ("fern", "sprigs", "bark", "litter"):
                alpha = ugsrc / f"{name}_alpha.jpg"
                files += write_texture(f"ug_{name}", ugsrc / f"{name}.jpg", stage, args.tools, tmp, ALBEDO[name],
                                       alpha=alpha if alpha.exists() else None, normal=ugsrc / f"{name}_normal.jpg",
                                       saturation=SATURATION.get(name, 1.0))
            tex = {n: f"{PREFIX}\\ug_{n}.paa" for n in ("fern", "sprigs", "bark", "litter")}
            plants = {}
            for i in range(6):
                plants[f"fern_{i}"] = ug.fern(1000 + i, tex["fern"])
            for i in range(4):
                plants[f"bush_{i}"] = ug.bush(2000 + i, tex["sprigs"])
            for i in range(3):
                plants[f"sapling_{i}"] = ug.sapling(3000 + i, tex["sprigs"], tex["bark"])
            for i in range(8):
                plants[f"litter_{i}"] = ug.litter(4000 + i, tex["litter"], i % 4)
            print(f"{PREFIX}: undergrowth models")
            for key, lods in plants.items():
                (stage / f"{key}.p3d").write_bytes(mlod(lods))
                lo, hi = lods[0]["pos"].min(0), lods[0]["pos"].max(0)
                print(f"  {key}: {' / '.join(map(str, ug.tris(lods)))} tris, {np.round(hi - lo, 2)} m")
            m = lambda k: f"{PREFIX}\\{k}.p3d"  # noqa: E731
            # ferns and bushes round the debris (a log with ferns): satellites only in its set
            debris += [dict(model=m(f"fern_{i}"), weight=0, edge_weight=0, tilt=0.3, scale=[0.7, 1.1], tags=["fern"])
                       for i in range(6)]
            debris += [dict(model=m(f"bush_{i}"), weight=0, edge_weight=0, tilt=0.15, scale=[0.6, 1.0], tags=["bush"])
                       for i in range(4)]
            # undergrowth: ferns in patches, dense in the light at edges, clearings and paths, sparse under the canopy
            sets["undergrowth"] = dict(
                name="undergrowth", count=3, spacing=3.0, margin=1.0,
                edge=dict(count=14, band=10.0, outside=3.0), road=dict(count=3, clear=2.0, band=7.0),
                pieces=[dict(model=m(f"fern_{i}"), weight=2.0, edge_weight=4.0, tilt=0.3, scale=[0.75, 1.3],
                             tags=["fern"], cluster=dict(count=[1, 3], radius=[0.7, 1.8], tags=["fern"]))
                        for i in range(6)]
                + [dict(model=m(f"bush_{i}"), weight=0.25, edge_weight=3.0, tilt=0.15, scale=[0.7, 1.3], tags=["bush"])
                   for i in range(4)]
                + [dict(model=m(f"sapling_{i}"), weight=0.4, edge_weight=1.5, tilt=0.0, scale=[0.7, 1.3],
                        tags=["sapling"]) for i in range(3)])
            # litter: cards of fallen leaves, mostly under the canopy
            sets["litter"] = dict(
                name="litter", count=4, spacing=4.0, margin=1.0, edge=dict(count=1, band=6.0, outside=0.0),
                road=dict(count=0, clear=1.5, band=1.5),
                pieces=[dict(model=m(f"litter_{i}"), weight=1.0, edge_weight=0.5, tilt=1.0, sink=-0.015,
                             scale=[0.8, 1.3]) for i in range(8)])
        if undergrowth and not args.no_floor:
            files += floor_pieces(stage, args.tools, tmp, arrs, spec)
        if undergrowth and (src / "undergrowth" / "rich_shrubs.jpg").exists():
            files += rich_pieces(stage, args.tools, tmp, src / "undergrowth")
        sets["debris"] = dict(name=PREFIX + "-debris", count=2, spacing=10.0, margin=2.0,
                              edge=dict(count=2, band=8.0, outside=2.0), road=dict(count=1, clear=2.5, band=8.0),
                              pieces=debris)
        entries = [{"source": f"data3d\\{name}.p3d", "optin": OPTIN, "scatter": ["debris"]} for name in SQUARES]
        if undergrowth:
            entries += [{"source": f"data3d\\{name}.p3d", "optin": OPTIN_UNDERGROWTH, "scatter": ["undergrowth", "litter"]}
                        for name in SQUARES]
        if not args.no_kamen:
            entries += kamen_models(args, pieces, stage, tmp)
        manifest = json.dumps({"api": 1, "scatter_forest": [f"data3d\\{n}.p3d" for n in FOREST], "scatter_roads": ROADS,
                               "scatter_sets": sets, "models": entries}, indent=1)
        json.loads(manifest)
        (stage / "models.json").write_text(manifest)
        if args.binarise:
            binarise(stage, args.tools)
        (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
        subprocess.run([str(args.tools), "pbo", "pack", str(stage), str(args.out / "AddOns" / archive), "--prefix",
                        PREFIX], check=True, stdout=subprocess.DEVNULL)
    (args.out / "mod.json").write_bytes(args.mod_json.read_bytes())
    size = (args.out / "AddOns" / archive).stat().st_size
    print(f"{PREFIX}: {len(pieces)} scanned pieces{', undergrowth' if undergrowth else ''}, {len(SQUARES)} squares, "
          f"{size / 1e6:.1f} MB -> {args.out}")
    return 0


def floor_pieces(stage, tools, tmp, arrs, spec):
    """FLOOR-3D (generate_floor_debris.py): twig bundles, moss cushions, litter mounds and pebble clusters for the
    renderer's near-camera ring (TerrainWgpuFloorClutter.cpp, WGR_FLOOR_CLUTTER=1), and floor_clutter.json. The bark
    texture is the undergrowth's and the rocks' the scanned rocks' (both written above)."""
    files = []
    print(f"{PREFIX}: floor pieces (FLOOR-3D)")
    # moss: generated (ours); litter: the GROUND-PBR forest floor photograph (CC0, Poly Haven Forest Leaves 04)
    colour, normal = fd.moss_texture()
    Image.fromarray(colour).save(Path(tmp) / "fl_moss_src.png")
    Image.fromarray(normal).save(Path(tmp) / "fl_moss_src_normal.png")
    files += write_texture("fl_moss", Path(tmp) / "fl_moss_src.png", stage, tools, tmp, ALBEDO["floor_moss"],
                           normal=Path(tmp) / "fl_moss_src_normal.png")
    gp = ROOT / "content/default-packs/visual/source/ground-pbr"
    nohq = np.asarray(Image.open(gp / "forest_litter_nohq.png").convert("RGBA"), np.uint8)
    gl = np.dstack([nohq[..., 3], 255 - nohq[..., 1], nohq[..., 2]])  # back to OpenGL (x, y up, z)
    Image.fromarray(gl).save(Path(tmp) / "fl_litter_src_normal.png")
    files += write_texture("fl_litter", gp / "forest_litter_co.jpg", stage, tools, tmp, ALBEDO["floor_litter"],
                           normal=Path(tmp) / "fl_litter_src_normal.png", saturation=0.7)
    tex = lambda n: f"{PREFIX}\\{n}.paa"  # noqa: E731
    models = {}
    for i in range(6):
        models[f"fl_twigs_{i}"] = fd.twigs(5000 + i, tex("ug_bark"))
    for i in range(4):
        models[f"fl_moss_{i}"] = fd.moss(6000 + i, tex("fl_moss"))
    for i in range(4):
        models[f"fl_mound_{i}"] = fd.mound(7000 + i, tex("fl_litter"), 1.5)
    # pebbles: the scanned rocks' middle and far levels, centred, base at 0, one rock set per cluster
    rocks = {}
    for key, p in spec["pieces"].items():
        if not key.startswith("mossrock"):
            continue
        a = arrs[key]
        lv = []
        for level in (1, 2):
            pos = a[f"pos{level}"].astype(np.float64).reshape(-1, 3)
            lo, hi = pos.min(0), pos.max(0)
            pos = pos - np.array([(lo[0] + hi[0]) / 2, lo[1], (lo[2] + hi[2]) / 2])
            lv += [pos, a[f"nrm{level}"].astype(np.float64).reshape(-1, 3),
                   a[f"uv{level}"].astype(np.float64).reshape(-1, 2)]
        rocks.setdefault(p["texture"], []).append(lv)
    names = sorted(rocks)
    for i in range(6):
        t = names[i % len(names)]
        models[f"fl_pebbles_{i}"] = fd.pebbles(8000 + i, rocks[t], tex(t))
    for key, lods in models.items():
        if key.startswith("fl_pebbles"):  # OBJECT-POM (the development guidelines 1f2): the pebbles carry the scanned rocks' textures
            for lod in lods:
                lod["props"] = list(lod.get("props", [])) + [("objectpom", "1")]
        (stage / f"{key}.p3d").write_bytes(mlod(lods))
        lo, hi = lods[0]["pos"].min(0), lods[0]["pos"].max(0)
        print(f"  {key}: {' / '.join(map(str, fd.tris(lods)))} tris, {np.round(hi - lo, 2)} m")
    m = lambda k: f"{PREFIX}\\{k}.p3d"  # noqa: E731
    pieces = ([dict(model=m(f"fl_twigs_{i}"), weight=3.0, scale=[0.8, 1.3], sink=0.003, tilt=1.0, range=16)
               for i in range(6)]
              + [dict(model=m("dry_branches"), weight=1.0, scale=[0.22, 0.4], sink=0.01, tilt=1.0, range=20)]
              + [dict(model=m(f"fl_moss_{i}"), weight=2.0, scale=[0.8, 1.4], sink=0.02, tilt=1.0, range=18)
                 for i in range(4)]
              + [dict(model=m(f"fl_mound_{i}"), weight=1.2, scale=[0.8, 1.3], sink=0.03, tilt=1.0, range=22)
                 for i in range(4)]
              + [dict(model=m(f"fl_pebbles_{i}"), weight=1.5, scale=[0.8, 1.3], sink=0.0, tilt=0.7, range=14)
                 for i in range(6)])
    manifest = json.dumps({"api": 1, "optin": OPTIN, "pieces": pieces}, indent=1)
    json.loads(manifest)
    (stage / "floor_clutter.json").write_text(manifest)
    return files


# UNDERGROWTH-RICH: each texture's target linear albedo and saturation (as ALBEDO / SATURATION above)
RICH_TEXTURES = {"rich_shrubs": (0.034, 0.85), "rich_herbs": (0.040, 0.9), "rich_grass": (0.045, 0.75),
                 "rich_spruce": (0.022, 0.9), "rich_fungi": (0.060, 0.9), "rich_drift": (0.040, 0.5), "rich_wild": (0.045, 0.95)}


def rich_pieces(stage, tools, tmp, ugsrc):
    """UNDERGROWTH-RICH (generate_undergrowth_rich.py, convert_undergrowth_rich.py): the extra species for the
    renderer's second near-camera ring (TerrainWgpuFloorClutter.cpp, OP_UNDERGROWTH_RICH=1), and
    undergrowth_rich.json. Per piece: weight, scale, sink, tilt, range (m), patch (m, the species' clump size; pieces
    of one group share their patches), inner / edge / outside weight multipliers."""
    import generate_undergrowth_rich as ur
    files = []
    print(f"{PREFIX}: undergrowth rich textures")
    for name, (target, sat) in RICH_TEXTURES.items():
        alpha = ugsrc / f"{name}_alpha.jpg"
        files += write_texture(f"ug_{name}", ugsrc / f"{name}.jpg", stage, tools, tmp, target,
                               alpha=alpha if alpha.exists() else None, normal=ugsrc / f"{name}_normal.jpg",
                               saturation=sat)
    # DAMP PATCHES (owner 2026-11-11: hard-edged litter plates): the litter photograph was an opaque square card. Now each
    # of its four windows carries a ragged soft-edged outline in the alpha (cu.blotch: noisy radius, clumpy rim; the
    # renderer's cutout path anti-aliases it with alpha-to-coverage), so a patch fades into the ground. OP_DAMP_SOFT=0
    # at pack build keeps the old opaque card.
    import os
    import convert_undergrowth as cu
    soft = os.environ.get("OP_DAMP_SOFT", "1") != "0"
    gp = ROOT / "content/default-packs/visual/source/ground-pbr"
    nohq = np.asarray(Image.open(gp / "forest_litter_nohq.png").convert("RGBA"), np.uint8)
    Image.fromarray(np.dstack([nohq[..., 3], 255 - nohq[..., 1], nohq[..., 2]])).save(Path(tmp) / "ug_damp_src_normal.png")
    alpha_png = None
    if soft:
        rng = np.random.default_rng(4242)
        half = 512
        at = np.zeros((2 * half, 2 * half), np.float32)
        for k in range(4):
            at[(k // 2) * half:(k // 2 + 1) * half, (k % 2) * half:(k % 2 + 1) * half] = cu.blotch(rng, half)
        alpha_png = Path(tmp) / "ug_damp_alpha.png"
        Image.fromarray((at * 255).astype(np.uint8)).save(alpha_png)
    files += write_texture("ug_damp", gp / "forest_litter_co.jpg", stage, tools, tmp, ALBEDO["floor_litter"],
                           alpha=alpha_png, normal=Path(tmp) / "ug_damp_src_normal.png", saturation=0.7)
    t = {n: f"{PREFIX}\\ug_{n}.paa" for n in RICH_TEXTURES}
    fern, bark = f"{PREFIX}\\ug_fern.paa", f"{PREFIX}\\ug_bark.paa"
    # DEADWOOD bark (round 10, owner: readable fallen wood): the same bark photo, weathered -- ~2.7x the living bark's
    # albedo and greyed, so a fallen branch reads against the dark litter
    files += write_texture("ug_deadwood", ugsrc / "bark.jpg", stage, tools, tmp, 0.06,
                           normal=ugsrc / "bark_normal.jpg", saturation=0.45)
    dead = f"{PREFIX}\\ug_deadwood.paa"
    blades = json.loads((ugsrc / "rich_grass.json").read_text())["blades"]
    models, pieces = {}, []

    LEAFY = {"bilberry", "holly", "beech", "hazel", "bramble", "sorrel", "sorrel_carpet", "ivy_carpet", "celandine",
             "anemone", "bracken", "fern_low", "wild"}

    def add(group, key, lods, **kw):
        # FOREST-INTERIOR (owner: darker the lower down, less sunlight reaches there): ambient from 0.35 at the
        # ground (0.85) to 1 at 1.8 m, per vertex (EngineWgpu `forestinterior=<height> <floor>`; WGR_FOREST_INTERIOR=0 off)
        for lod in lods:
            lod["props"] = list(lod.get("props", [])) + [("undergrowthinterior", "1.8 0.85")]
            if group in LEAFY:  # waxy leaves: a sun highlight (EngineWgpu LEAFSPEC), broken up by the leaf normal maps
                # round 10: 0.4 was ~8x a leaf's F0 (0.04 x the lobe's 1.35 at power 26) over albedos of 0.02-0.045,
                # so a sunlit card's highlight outshone its diffuse ~10x and the plants (bracken first) read as
                # glowing white clumps from round 6 on
                lod["props"].append(("leafspec", "0.05 26"))
        models[key] = lods
        pieces.append(dict(model=f"{PREFIX}\\{key}.p3d", group=group, **kw))

    for i in range(5):
        add("bracken", f"ur_bracken_{i}", ur.bracken(9000 + i, fern), weight=0.7, scale=[0.8, 1.25], tilt=0.15,
            range=80, patch=16, inner=0.6, edge=1.6, outside=1.2, thin=0.25)
    for i in range(4):  # (round 11) thin: a quarter of the ferns dropped deep inside the forest
        add("fern_low", f"ur_fern_low_{i}", ur.fern_low(9100 + i, fern), weight=0.6, scale=[0.8, 1.3], tilt=0.3,
            range=45, patch=9, inner=1.3, edge=0.7, thin=0.25)
    for i in range(4):
        add("bilberry", f"ur_bilberry_{i}", ur.shrub(9200 + i, t["rich_shrubs"], 0, (0.25, 0.45), 40.0),
            weight=10.0, scale=[1.2, 2.0], tilt=0.4, range=55, patch=11, inner=1.0, edge=1.0)
    for i in range(3):
        add("holly", f"ur_holly_{i}", ur.shrub(9300 + i, t["rich_shrubs"], 3, (0.7, 1.5), 22.0, shadow=True),
            weight=5.0, scale=[1.0, 1.5], tilt=0.1, range=80, patch=12, inner=1.0, edge=0.5)
    for i in range(3):
        add("beech", f"ur_beech_{i}", ur.sapling(9400 + i, t["rich_shrubs"], bark, 1), weight=2.0,
            scale=[1.0, 1.7], tilt=0.0, range=80, patch=22, inner=0.8, edge=1.2)
    for i in range(4):  # hazel-like: tall broadleaf shrub, head high
        add("hazel", f"ur_hazel_{i}", ur.shrub(9450 + i, t["rich_shrubs"], 1, (1.0, 1.6), 20.0, shadow=True),
            weight=5.0, scale=[1.0, 1.4], tilt=0.1, range=80, patch=11, inner=1.0, edge=0.7)
    for i in range(3):
        add("spruce", f"ur_spruce_{i}", ur.spruce(9500 + i, t["rich_spruce"], bark), weight=0.8, scale=[0.7, 1.3],
            tilt=0.0, range=80, patch=22, inner=0.7, edge=1.2)
    for i in range(4):
        add("bramble", f"ur_bramble_{i}", ur.bramble(9600 + i, t["rich_shrubs"], bark), weight=3.0,
            scale=[0.6, 1.0], tilt=0.3, range=60, patch=9, inner=0.3, edge=2.0, outside=1.6)
    for i in range(4):
        add("sorrel", f"ur_sorrel_{i}", ur.herbs(9700 + i, t["rich_herbs"], 0, height=(0.08, 0.16), count=(10, 20)),
            weight=5.0, scale=[0.8, 1.3], tilt=0.8, range=32, patch=7, inner=1.4, edge=0.5)
    # carpets (owner: "packed with different plants"): low, wide ground cover that fills between the taller plants
    for i in range(3):
        add("sorrel_carpet", f"ur_sorrel_carpet_{i}",
            ur.herbs(9720 + i, t["rich_herbs"], 0, spread=(0.9, 1.7), height=(0.05, 0.1), count=(16, 28)),
            weight=4.0, scale=[0.8, 1.3], tilt=0.9, range=30, patch=8, inner=1.4, edge=0.6)
    for i in range(3):
        add("ivy_carpet", f"ur_ivy_carpet_{i}",
            ur.herbs(9820 + i, t["rich_herbs"], 2, spread=(0.9, 1.8), height=(0.05, 0.1), count=(16, 26)),
            weight=4.0, scale=[0.8, 1.3], tilt=0.9, range=30, patch=9, inner=1.3, edge=0.6)
    for i in range(3):
        add("celandine", f"ur_celandine_{i}", ur.herbs(9750 + i, t["rich_herbs"], 1), weight=1.5,
            scale=[0.8, 1.2], tilt=0.7, range=30, patch=9, inner=1.0, edge=0.7)
    for i in range(3):
        add("anemone", f"ur_anemone_{i}", ur.herbs(9800 + i, t["rich_herbs"], 2), weight=1.5,
            scale=[0.8, 1.2], tilt=0.7, range=30, patch=10, inner=1.0, edge=0.8)
    for i in range(4):
        add("grass", f"ur_grass_{i}", ur.grass(9900 + i, t["rich_grass"], blades), weight=3.0, scale=[0.8, 1.3],
            tilt=0.3, range=45, patch=10, inner=0.45, edge=1.5, outside=2.2)
    for i in range(3):
        add("fungi", f"ur_fungi_{i}", ur.fungi(9950 + i, t["rich_fungi"], i % 3), weight=1.0, scale=[0.8, 1.3],
            sink=0.005, tilt=0.6, range=22, patch=6, inner=1.2, edge=0.2)
    for i in range(4):
        add("drift", f"ur_drift_{i}", ur.drift(9980 + i, t["rich_drift"], i % 4), weight=2.0, scale=[0.8, 1.3],
            sink=-0.012, tilt=1.0, range=50, patch=11, inner=1.2, edge=0.6)
    # leaf litter and fallen twigs between the shrubs (owner 2026-11-07: dapples on leaf litter, twigs)
    for i in range(6):
        add("litter_mat", f"ur_litter_mat_{i}", ur.litter_mat(9990 + i, t["rich_drift"], i % 4), weight=4.0,
            scale=[0.8, 1.3], sink=-0.01, tilt=1.0, range=40, patch=8, inner=1.3, edge=0.8)
    for i in range(4):
        add("twigs", f"ur_twigs_{i}", ur.twigs(9970 + i, dead), weight=2.0, scale=[0.8, 1.3], sink=-0.005, tilt=1.0,
            range=30, patch=0, perm2=0.15, inner=1.2, edge=0.8)
    # WILD PLANTS (owner 2026-11-07: "wild plants like in the reference"): the grass agent's CC0 Poly Haven plant cards,
    # low broadleaf clumps through the forest floor (sorrel, weed plant, celandine, periwinkle)
    for idx in range(10):
        for v in range(2):
            add("wild", f"ur_wild_{idx}_{v}", ur.wild(9700 + 31 * idx + v, t["rich_wild"], idx), weight=1.6,
                scale=[0.8, 1.4], tilt=0.8, range=32, patch=8, inner=1.4, edge=0.8)
    # DEADWOOD (owner 2026-11-07: "the forest floor is still too clean"): fallen forked branches, logs, stumps, damp patches
    moss = f"{PREFIX}\\fl_moss.paa"
    litter = f"{PREFIX}\\ug_damp.paa"
    for i in range(6):
        add("branches", f"ur_branch_{i}", ur.branch(9300 + 7 * i, dead, moss), weight=5.0, scale=[0.8, 1.2], sink=-0.01,
            tilt=1.0, range=50, patch=0, perm2=0.125, clear=0.6, inner=1.3, edge=0.8)
    for i in range(4):
        add("logs", f"ur_log_{i}", ur.log(9400 + 11 * i, dead, moss), weight=0.7, scale=[0.9, 1.1], sink=0.04,
            tilt=1.0, range=70, patch=0, perm2=0.0067, clear=1.0, inner=1.3, edge=0.8)
    for i in range(3):
        add("stumps", f"ur_stump_{i}", ur.stump(9500 + 13 * i, dead, moss), weight=1.4, scale=[0.8, 1.3], sink=0.03,
            tilt=0.0, range=60, patch=0, perm2=0.0067, inner=1.3, edge=0.8)
    for i in range(4):
        add("damp", f"ur_damp_{i}", ur.litter_mat(9600 + 17 * i, litter, i % 4), weight=3.0, scale=[0.8, 1.4],
            sink=-0.012, tilt=1.0, range=45, patch=9, inner=1.4, edge=0.6)
    print(f"{PREFIX}: undergrowth rich models")
    for key, lods in models.items():
        (stage / f"{key}.p3d").write_bytes(mlod(lods))
        lo, hi = lods[0]["pos"].min(0), lods[0]["pos"].max(0)
        print(f"  {key}: {' / '.join(map(str, ug.tris(lods)))} tris, {np.round(hi - lo, 2)} m")
    manifest = json.dumps({"api": 1, "optin": "OP_UNDERGROWTH_RICH", "pieces": pieces}, indent=1)
    json.loads(manifest)
    (stage / "undergrowth_rich.json").write_text(manifest)
    return files


def binarise(stage, tools):
    """Every MLOD in the stage converted to ODOL in place (PoseidonTools model convert)."""
    for p3d in sorted(stage.glob("*.p3d")):
        odol = p3d.with_suffix(".odol.p3d")
        r = subprocess.run([str(tools), "model", "convert", str(p3d), str(odol)],
                           capture_output=True, text=True)
        if r.returncode != 0 or not odol.exists():
            raise SystemExit(f"binarise: {p3d.name}: {r.stdout[-400:]} {r.stderr[-400:]}")
        odol.replace(p3d)
    print(f"  binarised {len(list(stage.glob('*.p3d')))} models to ODOL")


if __name__ == "__main__":
    sys.exit(main())
