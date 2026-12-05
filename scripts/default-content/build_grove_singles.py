"""Build the @OP_GroveSingles content pack (GROVE-SINGLES): every OFP single tree and bush outside the forest blocks
as a Grove Studio tree (owner, 2026-11-15: "i want all ofp trees replaced, dont forget we have a generator that can
help do that"). Grass tufts (`ker trs travy*`) are NOT touched (the owner likes the grass).

Grove Studio (GPL-3.0-or-later, https://github.com/koosoli/Grove-Studio) grows each species from its open-grown
`solstice-cwa-*` preset with the forest pack's ladder (`--twig-cards --near-leaves N`: opaque leaf pieces near,
baked twig cards mid / far / very far). `PoseidonTools tree single` then puts the tree on the stock model's trunk,
sized to the stock tree, and keeps every special LOD of the stock model (Geometry with its mass and map type, View
and Fire Geometry, Memory, LandContact ...), so collisions, AI view blocking and bullets are the stock model's.
Several seeds per species are written as ModelCache geometry variants (`_op<k>`, picked per placement).

It is a SEPARATE pack from @OP_GroveTrees (the forest blocks the look agent rebuilds): its own prefix, archive and
models.json (ModelCache reads it after op_grove_trees'), opt-in key OP_GROVE_SINGLES.

    python build_grove_singles.py --grove <grove-studio.exe> --tools <PoseidonTools.exe>
        --game "<ARMA Cold War Assault>" --out <dist>/assets/Mods/@OP_GroveSingles --work <scratch>
        [--only "str smrk,str_liskac"] [--stage 1]

The stock models are read from the game's own DTA\\Data3D.pbo and AddOns\\O.pbo (never committed).
"""

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
import os
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build_grove_trees import PHOTO_BARK_DIR, TWIG_RES  # noqa: E402

PREFIX = "op_grove_singles"
ARCHIVE = "op_grove_singles.pbo"
OPTIN = "OP_GROVE_SINGLES"

# Near level sizes in P3D faces (Grove --near-leaves caps the opaque leaf pieces; a preset with fewer keeps all of
# them). Broadleaves as the forest's trees (150k): fewer thins the crown into a few enlarged leaves. Conifers take no
# near-leaves level at all: thinning a 770k-face open-grown spruce drew bare grey skeletons with needle dots.
NEAR = {"tree": 150000, "conifer": 0, "small": 0, "shrub": 40000, "bush": 30000, "hedge": 30000, "bare": 20000}
# Conifers draw their twig cards from 0 m (no near-leaves level), so their atlas keeps its 2048 top level.
TWIG_FULL = {"conifer", "small"}
# Conifer sprays bake flat horizontal cards; as the near level they read as edge-on streaks at eye height. Grove
# (claude/grove-all) turns such cards to at least this angle from horizontal (GROVE_CARD_TILT_DEG).
CARD_TILT = {"conifer": "40", "small": "40"}
BUDGETS = {"tree": "8000,3000,900,250", "conifer": "8000,2500,600,200", "small": "6000,2000,500,150",
           "shrub": "5000,1800,600,150", "bush": "3000,1200,400,100", "hedge": "3000,1200,400,100",
           "bare": "6000,2000,400,200"}
# Per kind, extra `tree single` arguments: bushes and hedges are fitted to the stock box (Grove's lowest height is
# 3 m; a 1.3 m bush is grown at 3 m and maturity 0.5, then scaled); hedges are a ROW of shrubs along the stock
# hedge's long axis; snags keep only the wood.
# Solstice bush at 1.6x leaf density: at the default the scaled-up shrubs read thin and see-through.
GROVE_EXTRA = {"shrub": ["--density", "1.6"], "bush": ["--density", "1.6"], "hedge": ["--density", "1.6"]}
# Broadleaves are fitted to the stock footprint (at most x1.15); bushes and hedges per axis (x1.6).
# Trees fit isotropically (one factor for x and z): an anisotropic stretch smeared the twig cards sideways (s8).
FIT_DEFAULT = ["--fit-width", "--fit-iso", "--max-width-ratio", "1.15"]
# Conifers are not widened at all: their twig cards are the near level and any sideways stretch reads as streaks.
SINGLE_EXTRA = {"conifer": [], "small": [], "shrub": ["--fit-width"], "bush": ["--fit-width"], "hedge": ["--fit-width", "--row", "auto"],
                "bare": ["--bare", *FIT_DEFAULT]}
# A snag has no cards: its very far level (two whole-tree cards) would draw nothing, so it keeps the far wood.
TREE_LODS = {"bare": ["0", "1", "2", "2"]}

# stock model -> (Grove preset, family, kind, seeds, stage). Family picks the photo bark; kind the ladder.
# Counts are the placements on Everon + Malden + Kolgujev (+ Nogova), B0 census (GROVE-WIND-BUSHES-GRASS-PLAN.md).
SINGLES = {
    # stage 1: the six biggest families
    "data3d\\str smrk.p3d": ("solstice-cwa-smrk", "spruce", "conifer", 3, 1),                  # 15,162
    "data3d\\str smrk ridky.p3d": ("solstice-cwa-smrk-ridky@single-spruce-sparse","spruce", "conifer", 3, 1),      # 12,357
    "data3d\\str smrk_medium.p3d": ("solstice-cwa-smrk-medium", "spruce", "conifer", 2, 1),    # 4,001
    "data3d\\str smrk dvoj.p3d": ("solstice-cwa-smrk-dvoj", "spruce", "conifer", 2, 1),        # 594
    "data3d\\str smrk vysoky.p3d": ("solstice-cwa-smrk-vysoky", "spruce", "conifer", 2, 1),    # 134
    "data3d\\afstr smrk.p3d": ("solstice-cwa-alp-smrk", "spruce", "conifer", 2, 1),            # 604
    "data3d\\afstr smrk ridky.p3d": ("solstice-cwa-alp-smrk-ridky@single-spruce-sparse","spruce", "conifer", 2, 1),  # 524
    "data3d\\str borovice.p3d": ("solstice-cwa-borovice@single-pine-open", "pine", "conifer", 3, 1),            # 10,518
    "data3d\\str borovice horska.p3d": ("solstice-cwa-borovice-horska@single-pine-open", "pine", "conifer", 2, 1),  # 4,104
    "data3d\\str_pinie.p3d": ("solstice-cwa-jalovec@single-cypress", "pine", "conifer", 2, 1),  # 711 (OFP draws a cypress-like column)
    "data3d\\afstr borovice.p3d": ("solstice-cwa-alp-borovice@single-pine-open", "pine", "conifer", 2, 1),      # 560
    "data3d\\afstr borovice horska.p3d": ("solstice-cwa-alp-borovice-horska@single-pine-open", "pine", "conifer", 2, 1),  # 303
    "data3d\\str_smrcicicek.p3d": ("solstice-fir", "spruce", "small", 3, 1),  # 10,045 (the cwa preset is a bare skeleton)
    "data3d\\str_liskac.p3d": ("solstice-bush", "hazel", "shrub", 3, 1),                 # 7,784
    "data3d\\str_fikovnik_ker.p3d": ("solstice-bush", "fig", "shrub", 3, 1),       # 6,713
    "data3d\\str_fikovnik.p3d": ("solstice-cwa-lipa", "fig", "tree", 2, 1),                # 3,963
    "data3d\\str_fikovnik2.p3d": ("solstice-oak", "fig", "tree", 2, 1),              # 1,618
    "data3d\\str jedle.p3d": ("solstice-cwa-jedle", "fir", "conifer", 3, 1),                   # 4,518
    "data3d\\afstr jedle.p3d": ("solstice-cwa-alp-jedle", "fir", "conifer", 2, 1),             # 1,344
    # stage 2: every other Everon / Malden / Kolgujev tree name
    "data3d\\str habr.p3d": ("solstice-cwa-habr", "hornbeam", "tree", 2, 2),                   # 4,386
    "data3d\\str osika.p3d": ("solstice-cwa-osika", "aspen", "tree", 2, 2),                    # 4,374
    "data3d\\str jalovec.p3d": ("solstice-cwa-jalovec", "juniper", "small", 2, 2),             # 3,272
    "data3d\\oliva.p3d": ("solstice-oak", "fruit", "tree", 2, 2),                    # 3,074 (no olive preset: a gnarled apple form)
    "data3d\\str briza.p3d": ("solstice-cwa-briza", "birch", "tree", 2, 2),                    # 2,661
    "data3d\\str krovisko vysoke.p3d": ("solstice-bush", "shrub", "shrub", 2, 2),  # 2,492
    "data3d\\str buk.p3d": ("solstice-cwa-buk", "beech", "tree", 2, 2),                        # 1,954
    "data3d\\str_jablon.p3d": ("solstice-oak", "fruit", "tree", 2, 2),                  # 1,808
    "data3d\\str_briza_rovna.p3d": ("solstice-cwa-briza-rovna", "birch", "tree", 2, 2),        # 1,209
    "data3d\\str trnka.p3d": ("solstice-bush", "shrub", "shrub", 2, 2),                   # 1,119
    "data3d\\jablon.p3d": ("solstice-cwa-dub-v1", "fruit", "tree", 2, 2),                   # 717
    "data3d\\str dub.p3d": ("solstice-old_oak", "oak", "tree", 2, 2),                          # 444 (Solstice old oak, SOLSTICE-PORTS 4)
    "data3d\\str_briza_kriva.p3d": ("solstice-cwa-briza-kriva", "birch", "tree", 1, 2),        # 320
    "data3d\\str kastan.p3d": ("solstice-cwa-kastan", "oak", "tree", 1, 2),                    # 253
    "data3d\\str javor.p3d": ("solstice-cwa-javor", "maple", "tree", 1, 2),                    # 232
    "data3d\\str dub jiny.p3d": ("solstice-old_oak", "oak", "tree", 1, 2),                     # 230
    "data3d\\str vrba.p3d": ("solstice-willow", "willow", "tree", 1, 2),                       # 187 (Solstice weeping willow)
    "data3d\\sakura.p3d": ("solstice-cwa-lipa-v1", "fruit", "tree", 1, 2),                  # 157 (no cherry preset: the pear form)
    "data3d\\str jerabina.p3d": ("solstice-cwa-jerabina", "beech", "tree", 1, 2),              # 66
    "data3d\\str_topol.p3d": ("solstice-cwa-topol", "oak", "tree", 1, 2),                      # 40
    "data3d\\str_topol2.p3d": ("solstice-cwa-topol2", "oak", "tree", 1, 2),                    # 39
    "data3d\\str lipa.p3d": ("solstice-cwa-lipa", "lime", "tree", 1, 2),                       # 42
    "data3d\\hrusen.p3d": ("solstice-cwa-lipa", "fruit", "tree", 1, 2),                   # 21
    "data3d\\hrusen2.p3d": ("solstice-cwa-lipa-v1", "fruit", "tree", 1, 2),                 # 36
    # stage 3: bushes, snags, hedges (low forms: Grove grows them at 3 m, the tool fits them to the stock box)
    "data3d\\ker listnac.p3d": ("solstice-bush", "shrub", "bush", 2, 3),                 # 6,237
    "data3d\\ker pichlavej.p3d": ("solstice-bush", "shrub", "bush", 1, 3),                # 642
    "data3d\\ker buxus.p3d": ("solstice-bush", "shrub", "bush", 1, 3),                         # 455
    "data3d\\ker s bobulema.p3d": ("solstice-bush", "shrub", "bush", 1, 3),     # 434
    "data3d\\ker deravej.p3d": ("solstice-bush", "shrub", "bush", 1, 3),               # 393
    "data3d\\pahejl borovice.p3d": ("solstice-cwa-borovice", "pine", "bare", 1, 3),            # 366
    "data3d\\pahejl borovice2.p3d": ("solstice-cwa-borovice-v1", "pine", "bare", 1, 3),        # 163
    "data3d\\pahejl smrk.p3d": ("solstice-cwa-smrk-ridky", "spruce", "bare", 1, 3),            # 104
    "data3d\\krovi3.p3d": ("solstice-bush", "shrub", "hedge", 2, 3),                     # 13,385
    "data3d\\krovi2.p3d": ("solstice-bush", "shrub", "hedge", 2, 3),                      # 11,831
    "data3d\\krovi_bigest.p3d": ("solstice-bush", "shrub", "hedge", 2, 3),      # 7,238
    "data3d\\krovi4.p3d": ("solstice-bush", "shrub", "hedge", 2, 3),                  # 6,715
    "data3d\\krovi.p3d": ("solstice-bush", "shrub", "hedge", 1, 3),                    # 2,795
    "data3d\\krovi_long.p3d": ("solstice-bush", "shrub", "hedge", 1, 3),                 # 1,701
    # stage 4: Nogova (Resistance o\tree\*: no CWA names, the nearest presets)
    "o\\tree\\smrk_maly.p3d": ("solstice-cwa-smrk-medium", "spruce", "conifer", 3, 4),         # 21,859
    "o\\tree\\smrk_siroky.p3d": ("solstice-cwa-smrk", "spruce", "conifer", 2, 4),              # 6,969
    "o\\tree\\smrk_velky.p3d": ("solstice-cwa-smrk-vysoky", "spruce", "conifer", 2, 4),        # 2,679
    "o\\tree\\javor02.p3d": ("solstice-cwa-javor-v1", "maple", "tree", 2, 4),                  # 8,312
    "o\\tree\\javor01.p3d": ("solstice-cwa-javor", "maple", "tree", 2, 4),                     # 6,251
    "o\\tree\\dubfx.p3d": ("solstice-cwa-dub", "oak", "tree", 2, 4),                           # 5,784
    "o\\tree\\akat02.p3d": ("solstice-cwa-jerabina", "acacia", "tree", 2, 4),                  # 1,677 (no acacia: rowan, pinnate)
    "o\\tree\\akat03.p3d": ("solstice-cwa-jerabina-v1", "acacia", "tree", 1, 4),               # 1,388
    "o\\tree\\akat01.p3d": ("solstice-cwa-jerabina", "acacia", "tree", 1, 4),                  # 991
    "o\\tree\\akat02_kvety.p3d": ("solstice-cwa-jerabina-v1", "acacia", "tree", 1, 4),         # 145
    "o\\tree\\akat02s.p3d": ("solstice-cwa-jerabina", "acacia", "tree", 1, 4),                 # 91
    "o\\tree\\dd_borovice02.p3d": ("solstice-cwa-borovice@single-pine-open", "pine", "conifer", 1, 4),          # 217
    "o\\tree\\dd_borovice.p3d": ("solstice-cwa-borovice-v1", "pine", "conifer", 1, 4),         # 44
    "o\\tree\\les_singlestrom.p3d": ("solstice-cwa-smrk", "spruce", "conifer", 1, 4),          # 364
    "o\\tree\\dd_bush02d.p3d": ("solstice-bush", "shrub", "bush", 2, 4),                 # 27,602
    "o\\tree\\dd_bush01c.p3d": ("solstice-bush", "shrub", "bush", 2, 4),                  # 27,045
    "o\\tree\\dd_bush01b.p3d": ("solstice-bush", "shrub", "bush", 1, 4),              # 10,815
    "o\\tree\\dd_bush02.p3d": ("solstice-bush", "shrub", "bush", 1, 4),         # 9,650
    "o\\tree\\dd_bush03.p3d": ("solstice-bush", "shrub", "bush", 1, 4),                        # 7,560
    "o\\tree\\dd_bush02b.p3d": ("solstice-bush", "shrub", "bush", 1, 4),               # 4,709
    "o\\tree\\dd_bush01.p3d": ("solstice-bush", "shrub", "bush", 1, 4),                  # 4,604
    "o\\tree\\dd_bush02c.p3d": ("solstice-bush", "shrub", "bush", 1, 4),     # 4,129
    "o\\tree\\dd_bush02_s.p3d": ("solstice-bush", "shrub", "bush", 1, 4),                      # 2,729
    "o\\tree\\dd_bush01d_s.p3d": ("solstice-bush", "shrub", "bush", 1, 4),                # 1,968
    "o\\tree\\dd_bush03b_s.p3d": ("solstice-bush", "shrub", "bush", 1, 4),                     # 288
}

# Photo bark (content/default-packs/forest-trees/source/textures, CC0) per family: the forest pack's (GROVE-BARK).
FAMILY_BARK = {"spruce": "fir_bark", "fir": "fir_bark", "pine": "pine_bark", "hazel": "beech_bark", "fig": "beech_bark",
               "beech": "beech_bark", "oak": "oak_bark", "birch": "birch_bark", "hornbeam": "hornbeam_bark",
               "lime": "oak_bark", "maple": "oak_bark", "aspen": "birch_bark", "willow": "oak_bark",
               "fruit": "oak_bark", "juniper": "pine_bark", "shrub": "beech_bark", "acacia": "oak_bark"}


def stem_of(source):
    return source.split("\\")[-1][:-4].replace(" ", "_").lower()


def run(cmd, **kw):
    return subprocess.run([str(c) for c in cmd], check=True, **kw)


def photo_bark(tools, family, tree_base, trees):
    """Grove's `<tree>_bark_co.paa` (+ _nohq) replaced by the family's photo bark (as build_grove_trees.photo_bark)."""
    from PIL import Image  # noqa: PLC0415

    src = PHOTO_BARK_DIR / FAMILY_BARK[family]
    run([tools, "image", "convert", "-f", "DXT1", str(src) + ".jpg", trees / f"{tree_base}_bark_co.paa"],
        stdout=subprocess.DEVNULL)
    r, g, b = Image.open(str(src) + "_normal.jpg").convert("RGB").split()
    png = trees / f"{tree_base}_bark_co_nohq.png"
    Image.merge("RGBA", (Image.new("L", r.size, 0), g, b, r)).save(png)
    run([tools, "image", "convert", "-f", "DXT5", png, trees / f"{tree_base}_bark_co_nohq.paa"], stdout=subprocess.DEVNULL)
    png.unlink()


def drop_top_mip(path):
    """A PAA with its largest mip level removed (Grove's own masked mip chain kept below it): the 2048 twig atlas
    becomes 1024 (a quarter of the memory). PAA: u16 type, optional GGAT taggs, u16 palette size, then levels of
    (u16 w, u16 h, u24 size, data), a zero (w, h) ending the chain (Grove's writer, poseidon.rs paa_with)."""
    data = path.read_bytes()
    at = 2
    while data[at:at + 4] == b"GGAT":
        size = int.from_bytes(data[at + 8:at + 12], "little")
        at += 12 + size
    palette = int.from_bytes(data[at:at + 2], "little")
    at += 2 + 3 * palette
    w = int.from_bytes(data[at:at + 2], "little")
    size = int.from_bytes(data[at + 4:at + 7], "little")
    if w < 1024 or data[at + 7 + size:at + 9 + size] == b"\0\0":
        return
    path.write_bytes(data[:at] + data[at + 7 + size:])


def stock_info(tools, model):
    out = run([tools, "tree", "single", "--stock", model, "--info"], stdout=subprocess.PIPE, text=True).stdout
    return json.loads(out.strip().splitlines()[-1])


def dedupe_textures(stage):
    """One copy of every texture (with its _nohq) that several trees share by content (the photo barks of a family),
    under `d<NNN>_<kind>.paa`; the kind suffix (bark_co, leaves_co, twigs_ca ...) is kept because the renderer keys
    Grove's materials on it (TextureWgpu.hpp: "grove" in the path + the suffix)."""
    textures = sorted(f for f in stage.glob("*.paa") if not f.stem.lower().endswith("_nohq"))
    groups = {}
    for tex in textures:
        nohq = tex.with_name(tex.stem + "_nohq.paa")
        key = hashlib.sha256(tex.read_bytes() + b"|" + (nohq.read_bytes() if nohq.is_file() else b"")).hexdigest()
        groups.setdefault(key, []).append(tex)
    rename = {}
    for i, (_, files) in enumerate(sorted(groups.items(), key=lambda kv: kv[1][0].name.lower())):
        if len(files) < 2:
            continue
        first = files[0]
        kind = first.stem.lower().rsplit("_", 2)
        new = f"d{i:03d}_{kind[-2]}_{kind[-1]}"
        (stage / f"{new}.paa").write_bytes(first.read_bytes())
        if first.with_name(first.stem + "_nohq.paa").is_file():
            (stage / f"{new}_nohq.paa").write_bytes(first.with_name(first.stem + "_nohq.paa").read_bytes())
        for f in files:
            rename[f"{PREFIX}\\{f.name}".lower()] = f"{PREFIX}\\{new}.paa"
            f.unlink()
            if f.with_name(f.stem + "_nohq.paa").is_file():
                f.with_name(f.stem + "_nohq.paa").unlink()
    key = (PREFIX + "\\").encode("ascii")
    for model in sorted(stage.glob("*.p3d")):
        data = model.read_bytes()
        found = set()
        at = 0
        while (at := data.find(key, at)) >= 0:
            end = data.find(b"\0", at)
            found.add(data[at:end])
            at = end
        for name in found:
            target = rename.get(name.decode("ascii").lower())
            if target:
                data = data.replace(name + b"\0", target.encode("ascii") + b"\0")
        model.write_bytes(data)
    return len(rename)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--grove", type=Path, required=True, help="grove-studio.exe")
    ap.add_argument("--tools", type=Path, required=True, help="PoseidonTools.exe (with `tree single`)")
    ap.add_argument("--game", type=Path, required=True, help="the game folder (DTA\\Data3D.pbo, AddOns\\O.pbo)")
    ap.add_argument("--out", type=Path, required=True, help="the pack folder (gets mod.json, README.md, AddOns/)")
    ap.add_argument("--work", type=Path, required=True, help="scratch folder (emptied)")
    ap.add_argument("--only", default="", help="comma-separated stock file names (e.g. 'str smrk,str_liskac')")
    ap.add_argument("--stage", type=int, default=99, help="only the entries of this stage and earlier")
    ap.add_argument("--seeds", type=int, default=0, help="seeds per species (0 = the table's)")
    ap.add_argument("--twig-full", action="store_true", help="keep the 2048 twig atlas (default: its 1024 mip)")
    ap.add_argument("--report", type=Path, help="write the per-model triangle counts as JSON")
    ap.add_argument("--species", type=Path, help="the generator's species/singles folder (presets written NAME@FILE)")
    ap.add_argument("--reuse-trees", action="store_true", help="keep the Grove exports already in <work>/trees")
    ap.add_argument("--jobs", type=int, default=1, help="exports and rebuilds run in parallel (GROVE-INGAME-GEN)")
    args = ap.parse_args()

    tools = args.tools
    stage, trees, stock = args.work / "stage", args.work / "trees", args.work / "stock"
    for d in (stage, stock) if args.reuse_trees else (args.work,):
        if d.exists():
            shutil.rmtree(d)
    for d in (stage, trees, stock):
        d.mkdir(parents=True, exist_ok=True)
    only = {x.strip().lower() for x in args.only.split(",") if x.strip()}
    chosen = {s: v for s, v in SINGLES.items()
              if v[4] <= args.stage and (not only or s.split("\\")[-1][:-4].lower() in only)}
    if not chosen:
        raise SystemExit("nothing selected")

    archives = {"data3d": args.game / "DTA" / "Data3D.pbo", "o": args.game / "AddOns" / "O.pbo"}
    for source in chosen:
        root, inner = source.split("\\", 1)
        run([tools, "pbo", "extract", "-f", inner, archives[root], stock / root], stdout=subprocess.DEVNULL)

    for source in chosen:
        root, inner = source.split("\\", 1)
        if not (stock / root / inner).is_file():
            raise SystemExit(f"{source}: not found in {archives[root]}")
    # GROVE-INGAME-GEN: every (stock model, seed) is independent -- its Grove export, photo bark and `tree single`
    # write only their own files -- so they run in parallel; the manifest and report are assembled in table order.
    pool = ThreadPoolExecutor(max_workers=max(1, args.jobs))
    heights = dict(zip(chosen, pool.map(lambda s: stock_info(tools, stock / s.split("\\", 1)[0] / s.split("\\", 1)[1])["height"], chosen)))
    jobs = [(source, k) for source, v in chosen.items() for k in range(args.seeds or v[3])]

    def build(job):
        source, k = job
        preset, family, kind, _seeds, _stage = chosen[source]
        root, inner = source.split("\\", 1)
        stock_model = stock / root / inner
        height = heights[source]
        stem = stem_of(source)
        seed = 7000 + zlib.crc32(source.encode("ascii")) % 90000 + 7919 * k
        base = f"{stem}_g{k}"
        grow = min(40.0, max(3.0, height))
        if not (args.reuse_trees and (trees / f"{base}.p3d").is_file()):
            # shrubs grow at their own preset height (a 7.5 m hazel grown at 7.5 m is a lanky sapling) and are fitted
            height_args = [] if kind == "shrub" else ["--height", f"{grow:.2f}"]
            if preset == "solstice-bush":  # its height is a 0.25..0.65 scale: the largest form for the big shrubs
                height_args = ["--height", "0.65" if height >= 3.5 else "0.45"]
            name, _, species = preset.partition("@")
            if species:
                if not args.species:
                    raise SystemExit(f"{source}: {preset} needs --species")
                height_args += ["--species-file", args.species / f"{species}.species"]
            run([args.grove, "--headless", "--preset", name, "--seed", seed, *height_args, "--lod", "game",
                 "--prefix", PREFIX, "--out", trees / f"{base}.p3d", "--twig-cards", "--budgets", BUDGETS[kind],
                 *(["--near-leaves", NEAR[kind]] if NEAR.get(kind) else []), *GROVE_EXTRA.get(kind, [])], stdout=subprocess.DEVNULL,
                 env={**os.environ, "GROVE_CARD_TILT_DEG": CARD_TILT.get(kind, "0")})
            photo_bark(tools, family, base, trees)
            if not args.twig_full and kind not in TWIG_FULL:
                for t in (f"{base}_twigs_ca.paa", f"{base}_twigs_ca_nohq.paa"):
                    drop_top_mip(trees / t)
        out_name = f"gs_{stem}" + (f"_op{k}" if k else "") + ".p3d"
        res = run([tools, "tree", "single", "--stock", stock_model, "--tree", trees / f"{base}.p3d",
                   "-o", stage / out_name, "--resolutions", *TWIG_RES, "--tree-lods", *TREE_LODS.get(kind, ["0", "1", "2", "3"]),
                   *SINGLE_EXTRA.get(kind, FIT_DEFAULT)],
                  stdout=subprocess.PIPE, text=True).stdout
        line = next(x for x in res.splitlines() if x.startswith(out_name))
        return out_name, line, {"source": source, "preset": preset, "seed": seed, "stockHeight": height,
                                "triangles": [int(p.split()[2]) for p in line.split(";")[1:] if p.strip().startswith("LOD")]}

    manifest = {"api": 1, "models": []}
    report = {}
    written = {}
    for (source, _k), (out_name, line, entry) in zip(jobs, pool.map(build, jobs)):
        print(line)
        report[out_name] = entry
        written.setdefault(source, []).append(f"{PREFIX}\\{out_name}")
    pool.shutdown()
    for source in chosen:
        manifest["models"].append({"source": source, "model": written[source][0], "variants": written[source][1:],
                                   "optin": OPTIN})

    # The textures the models name, each with its _nohq (the development guidelines 1f).
    names = set()
    key = (PREFIX + "\\").encode("ascii")
    for model in stage.glob("*.p3d"):
        data = model.read_bytes()
        at = 0
        while (at := data.find(key, at)) >= 0:
            end = data.find(b"\0", at)
            names.add(data[at:end].decode("ascii").lower())
            at = end
    for tex in sorted(n for n in names if n.endswith(".paa")):
        for need in (tex, tex[:-4] + "_nohq.paa"):
            src = trees / need.split("\\", 1)[1]
            if not src.is_file():
                raise SystemExit(f"a model names {tex}, but {need} was not exported")
            shutil.copyfile(src, stage / src.name)
    shared = dedupe_textures(stage)

    text = json.dumps(manifest, indent=1) + "\n"
    if len(text.encode("ascii")) > 65536:
        raise SystemExit("models.json is over 64 KB; ModelCache would ignore every entry")
    (stage / "models.json").write_text(text, encoding="ascii")
    (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
    run([tools, "pbo", "pack", "--compress", stage, args.out / "AddOns" / ARCHIVE, "--prefix", PREFIX],
        stdout=subprocess.DEVNULL)
    (args.out / "mod.json").write_text(json.dumps({
        "name": "OpenPoseidon Grove Singles",
        "version": "0.1.0",
        "defaultContentApi": "1",
        "description": "OFP's single trees and bushes as Grove Studio trees (GROVE-SINGLES), stock collision, view and "
                       "fire geometry kept. OP_GROVE_SINGLES=0 turns it off.",
    }, indent=2) + "\n", encoding="ascii")
    (args.out / "README.md").write_text(
        "# @OP_GroveSingles\n\nOFP's single trees and bushes rebuilt from Grove Studio trees "
        "(https://github.com/koosoli/Grove-Studio, GPL-3.0-or-later; Solstice trees, leaves and barks, MIT; CC0 photo "
        "barks). Built by scripts/default-content/build_grove_singles.py.\n", encoding="ascii")
    if args.report:
        args.report.write_text(json.dumps(report, indent=1) + "\n")
    total = (args.out / "AddOns" / ARCHIVE).stat().st_size
    print(f"@OP_GroveSingles: {len(chosen)} stock models, {len(report)} models, {len(list(stage.iterdir()))} files "
          f"({shared} shared textures), {total / 1e6:.1f} MB -> {args.out / 'AddOns' / ARCHIVE}")


if __name__ == "__main__":
    main()
