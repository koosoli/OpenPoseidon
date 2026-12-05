"""Build the @OP_ForestTrees content pack (FOREST-TREES): OFP's forest blocks rebuilt from generated trees.

Everon's forest is 6,273 placements of three block models (`les ctverec pruchozi_t1/_t2`, `les trojuhelnik
pruchozi`), each ONE model holding ~40 trunks under a few crown cards. This pack replaces each block's visual LODs
with a generated tree on every trunk (PoseidonTools `tree forest-block`, ForestBlock.cpp), keeping the block's
Geometry, Paths, View and Fire Geometry LODs, so the game plays exactly as before. The redirects are listed in the
pack's own op_forest_trees\\models.json, opt-in: OP_FOREST_TREES=1 switches them on (default off until the owner
approves).

    python build_forest_trees.py --tools dist/x64-win-rwdi/PoseidonTools.exe --game "<ARMA Cold War Assault>"
        --out dist/x64-win-rwdi/assets/Mods/@OP_ForestTrees --work build/forest-trees

The stock blocks are read from the game's own DTA\\Data3D.pbo (never committed); the trees grow from the presets
and textures under content/default-packs/forest-trees/source (CC0 / MIT, see its README.md).
"""

import argparse
import hashlib
import json
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
from build_forest_upgrade import pack_pbo  # noqa: E402

PREFIX = "op_forest_trees"
ARCHIVE = "op_forest_trees.pbo"
OPTIN = "OP_FOREST_TREES"
PACK = ROOT / "content/default-packs/forest-trees"
SOURCE = PACK / "source"
EZ_LEAVES = ROOT / "content/default-packs/visual/third-party/ez-tree/leaves"
UPGRADE_PRESETS = ROOT / "content/default-packs/forest-upgrade/presets"

# The trees a block grows. name: (preset, height m, bark, leaf sheet, leaf normal, extra generate args)
# Presets: ez-tree's built-ins or a JSON under source/presets (ours) or forest-upgrade's presets.
# TREES-QUALITY (2026-11-07): every tree's trunk flares at the root (--root-flare, buttress lobes); the per-species
# amount is the last field's.
FLARE = {"spruce": ["--root-flare", "0.55", "--root-flare-height", "0.5"],
         "pine": ["--root-flare", "0.4", "--root-flare-height", "0.45"],
         "beech": ["--root-flare", "0.7", "--root-flare-height", "0.6", "--root-flare-lobes", "6"],
         "oak": [],  # forest_oak.json carries its own
         "birch": ["--root-flare", "0.35", "--root-flare-height", "0.4", "--root-flare-lobes", "4"]}
TREES = {
    "spruce_a": ("forest_spruce.json", 22.0, "fir_bark", "fir_spray", "fir_spray_normal", ["--seed", "4101"] + FLARE["spruce"]),
    "spruce_b": ("forest_spruce.json", 25.0, "fir_bark", "fir_spray", "fir_spray_normal", ["--seed", "4202"] + FLARE["spruce"]),
    "spruce_c": ("forest_spruce.json", 27.0, "fir_bark", "fir_spray", "fir_spray_normal", ["--seed", "4303"] + FLARE["spruce"]),
    "pine_a": ("scots_pine.json:thin", 22.0, "pine_bark", "pine", None, ["--seed", "4404"] + FLARE["pine"]),
    # broadleaves: ambientCG LeafSet024/LeafSet009 sprays (make_leaf_sprays.py), photo barks (convert_forest_trees.py),
    # our own birch bark over a photo scan (make_birch_bark.py), ez-tree's oak sheet with our normal map
    "beech_a": ("forest_beech.json", 25.0, "beech_bark", "beech_spray", "beech_spray_normal", ["--seed", "5101"] + FLARE["beech"]),
    "beech_b": ("forest_beech.json", 28.0, "beech_bark", "beech_spray", "beech_spray_normal", ["--seed", "5102"] + FLARE["beech"]),
    "oak_a": ("forest_oak.json", 24.0, "oak_bark", "oak", "oak_spray_normal", ["--seed", "5301"] + FLARE["oak"]),
    "birch_a": ("forest_birch.json", 20.0, "birch_bark", "birch_spray", "birch_spray_normal", ["--seed", "5201"] + FLARE["birch"]),
    # TREES-QUALITY round 2 (owner: "have some trees with a thick trunk; don't make it look like a monoculture"):
    # age classes (preset:VARIANT, see VARIANTS) -- old veterans with 2-3x the trunk, a big flare and a wider,
    # taller crown; young thin trees -- and a hornbeam-like species (beech form, more upright and twiggy, smooth
    # grey ambientCG Bark005, the beech spray darker).
    "beech_v": ("forest_beech.json:veteran", 31.0, "beech_bark", "beech_spray", "beech_spray_normal",
                ["--seed", "5111", "--root-flare", "0.8", "--root-flare-height", "0.9", "--root-flare-lobes", "6"]),
    "beech_y": ("forest_beech.json:young", 14.0, "beech_bark", "beech_spray", "beech_spray_normal",
                ["--seed", "5121"] + FLARE["birch"]),
    "oak_v": ("forest_oak.json:veteran", 28.0, "oak_bark", "oak", "oak_spray_normal",
              ["--seed", "5311", "--root-flare", "0.85", "--root-flare-height", "1.0", "--root-flare-lobes", "7"]),
    "hornbeam_a": ("forest_beech.json:hornbeam", 20.0, "hornbeam_bark", "beech_spray", "beech_spray_normal",
                   ["--seed", "5401", "--leaf-gain", "0.6"] + FLARE["beech"]),
    "hornbeam_y": ("forest_beech.json:hornbeam_young", 12.0, "hornbeam_bark", "beech_spray", "beech_spray_normal",
                   ["--seed", "5411", "--leaf-gain", "0.6"] + FLARE["birch"]),
    # Saplings and pole trees, 3-8 m (owner: "add some younger trees to the forest, make it look more real"). Their
    # labels share the group "sapling", so the stand cells (CLUSTER) gather them into regeneration patches --
    # the look of young growth filling a canopy gap -- instead of one sapling here and there.
    "sapling_beech": ("forest_beech.json:sapling", 6.0, "beech_bark", "beech_spray", "beech_spray_normal",
                      ["--seed", "5131"]),
    "sapling_hornbeam": ("forest_beech.json:sapling_hornbeam", 4.5, "hornbeam_bark", "beech_spray",
                         "beech_spray_normal", ["--seed", "5421", "--leaf-gain", "0.6"]),
    "sapling_oak": ("forest_oak.json:sapling", 5.0, "oak_bark", "oak", "oak_spray_normal", ["--seed", "5321"]),
    "sapling_birch": ("forest_birch.json:sapling", 7.5, "birch_bark", "birch_spray", "birch_spray_normal",
                      ["--seed", "5221"]),
    "sapling_spruce": ("forest_spruce.json:sapling_conifer", 3.8, "fir_bark", "fir_spray", "fir_spray_normal",
                       ["--seed", "4111"]),
    "birch_y": ("forest_birch.json:young", 13.0, "birch_bark", "birch_spray", "birch_spray_normal",
                ["--seed", "5211", "--root-flare", "0.25", "--root-flare-height", "0.3", "--root-flare-lobes", "4"]),
}
# Preset variants: (JSON path, multiplier) pairs applied to the base preset; "+" adds instead of multiplying.
VARIANTS = {
    "veteran": [("branch.radius.0", 1.7), ("branch.length.1", 1.35), ("branch.length.2", 1.15),
                ("branch.children.0", "+3"), ("branch.start.1", 0.85), ("branch.gnarliness.0", 1.6)],
    "thin": [("branch.radius.0", 0.7)],
    "young": [("branch.radius.0", 0.55), ("branch.length.1", 0.7), ("branch.children.0", "-3"),
              ("leaves.count", "-3"), ("branch.start.1", 1.15)],
    "hornbeam": [("branch.radius.0", 0.8), ("branch.angle.1", 0.7), ("branch.children.0", "+4"),
                 ("branch.children.2", "+1"), ("branch.gnarliness.0", 2.5), ("branch.gnarliness.2", 1.5),
                 ("leaves.size", 0.8), ("leaves.count", "+2"), ("branch.start.1", 0.85)],
    "sapling": [("branch.radius.0", 0.4), ("branch.length.1", 0.55), ("branch.children.0", "-4"),
                ("leaves.size", 0.6), ("branch.start.1", 0.7)],
    "sapling_hornbeam": [("branch.radius.0", 0.35), ("branch.angle.1", 0.7), ("branch.length.1", 0.5),
                         ("branch.gnarliness.0", 2.5), ("leaves.size", 0.5), ("branch.start.1", 0.6)],
    "sapling_conifer": [("branch.radius.0", 0.45), ("branch.start.1", 0.25), ("branch.length.1", 0.55),
                        ("branch.children.0", "-30")],
    "hornbeam_young": [("branch.radius.0", 0.45), ("branch.angle.1", 0.7), ("branch.children.0", "+1"),
                       ("branch.gnarliness.0", 2.5), ("leaves.size", 0.8), ("branch.length.1", 0.7)],
}
# TREES-QUALITY: a block shows its trees' LOD 2 next to the camera (TREE_LODS), whose default trunk had 4 sides and
# its crown 8 % of the leaf cards merged into big flat cards. Per tree LOD (1/4/8/16/32 m): the trunk's least radial
# sides and ring stride, and the crown's card share and coverage (0 = the generator's default).
QUALITY = ["--trunk-sides", "20", "16", "16", "10", "6", "--trunk-stride", "1", "1", "1", "2", "3",
           # round 3 (owner: near cards "read as flat sheets"): LOD 2 keeps half the sprays, merged less, so no
           # single card fills the view next to the camera
           "--lod-leaf-share", "0", "0", "0.5", "0.12", "0", "--lod-leaf-coverage", "0", "0", "0.85", "0.85", "0",
           # round 2 (owner: leaves "as contrasty as the reference"): brighter sunlit leaves (the reference's leaf
           # luminance p90 is ~100/255, ours read ~65); the tone atlas keeps the inner cards dark.
           "--leaf-gain", "0.75",
           # round 3: the deep-crown tone tiles reach 0.22 (was 0.52) -- the reference's shaded leaves sit at
           # p10 ~20/255 against p90 ~100; the crown-depth tone, not a global multiply, puts cards on them
           "--leaf-tone-darkest", "0.22",
           # round 4: only the deepest 30 % of the cards go dark (round 3's every-card tone pulled the sunlit p90
           # from ~100 to ~70); limbs get 8 sides near (a veteran's 3-sided limb read as a big pale card)
           "--leaf-tone-dark-share", "0.3", "--limb-sides", "10", "8", "8", "0", "0"]

# The mix of trees on a block's trunks (weights), per kind of forest.
# conifer: the first build (spruce and Scots pine only), kept for A/B measurements.
# everon: Everon's mixed forest -- mostly spruce, beech in stands, pine, birch more at the edges (the triangles).
# malden: Malden's dry forest (`les_su_*`) -- pine and beech, a little birch, no spruce.
MIXES = {
    "conifer": {"spruce_a": 3.0, "spruce_b": 3.0, "spruce_c": 2.0, "pine_a": 1.0},
    # TREES-QUALITY round 2 (owner: thick veterans, no monoculture, younger trees): no species group above ~30 % of
    # a mix; veterans (beech_v, oak_v) ~12 %, young ~25 % (pole trees beech_y/hornbeam_y/birch_y ~10 %, saplings
    # 3-8 m ~15 %, more on the edges).
    "everon": {"spruce_a": 1.1, "spruce_b": 0.9, "spruce_c": 0.7, "pine_a": 1.4, "beech_a": 1.7, "beech_b": 1.0,
               "beech_v": 1.1, "beech_y": 0.7, "oak_a": 1.5, "oak_v": 1.1, "hornbeam_a": 1.4, "hornbeam_y": 0.5,
               "birch_a": 1.1, "birch_y": 0.6, "sapling_beech": 0.8, "sapling_hornbeam": 0.6, "sapling_oak": 0.4,
               "sapling_birch": 0.4, "sapling_spruce": 0.6},
    "everon_edge": {"spruce_a": 0.9, "spruce_b": 0.7, "pine_a": 1.3, "beech_a": 1.3, "beech_v": 0.8, "beech_y": 0.7,
                    "oak_a": 1.3, "oak_v": 1.1, "hornbeam_a": 1.0, "hornbeam_y": 0.6, "birch_a": 1.6, "birch_y": 0.8,
                    "sapling_beech": 0.8, "sapling_hornbeam": 0.7, "sapling_oak": 0.5, "sapling_birch": 0.9,
                    "sapling_spruce": 0.6},
    "malden": {"pine_a": 2.6, "beech_a": 1.4, "beech_v": 0.6, "beech_y": 0.5, "oak_a": 1.4, "oak_v": 0.8,
               "hornbeam_a": 0.9, "birch_a": 0.9, "birch_y": 0.5, "sapling_oak": 0.5, "sapling_beech": 0.5,
               "sapling_birch": 0.4},
}
# block: (seed, its mix with --species mixed)
BLOCKS = {
    "les ctverec pruchozi_t1": (11, "everon"),
    "les ctverec pruchozi_t2": (12, "everon"),
    "les trojuhelnik pruchozi": (13, "everon_edge"),
    "les_su_ctver_pruhozi_t1": (21, "malden"),
    "les_su_ctver_pruhozi_t2": (22, "malden"),
    "les_su_trojuhelnik": (23, "malden"),
}
# Species stands (ForestBlock --cluster): cells this many metres across prefer one species group, with
# COHESION's odds (owner 2026-11-07: "more patches of pine trees" -- larger, purer stands). A block model is
# shared by every placement, so a stand cannot outgrow its 50 m block: 25 m cells give up to a quarter-block
# stand, and the overlapping t1/t2 pair share the same cells.
# TREES-QUALITY round 2 (owner: "don't make it look like a monoculture"): clumped patches of a few trees in a
# mixed stand instead of near-pure quarter blocks -- 12 m cells, 0.4 cohesion (a cell's lead species ~55-60 %).
CLUSTER = "12"
COHESION = "0.4"
# Per-tree variation (ForestBlock): scale +-25 %, a lean of up to 5 degrees, crowns up to 20 % lopsided.
VARIATION = ["--scale-min", "0.75", "--scale-max", "1.25", "--lean-max", "5", "--crown-asym", "0.2"]
# FOREST-INTERIOR: the trees' ambient rises from INTERIOR_FLOOR at the ground to 1 at INTERIOR_HEIGHT m
# (owner: "those trees need to be darker below where sunlight is not reaching").
INTERIOR_HEIGHT = "16"
INTERIOR_FLOOR = "0.35"
# Block visual LOD -> tree visual LOD index (the trees' LODs are 1/4/8/16/32 m), and the block's resolutions.
# TREES-QUALITY step 4 (measured 2026-11-08: the dense near level reached ~170 m at 2/6/12 and cost +80..98 ms):
# the dense crown only within ~35 m (switch at r1 / k, k ~0.035 at LOD_FIX 0.05), the mid crown (tree LOD 3,
# 12 % of the cards) to ~100 m, then tree LOD 4; the last level stays at 12 for FOREST-VOX's far threshold.
TREE_LODS = ["2", "3", "4", "4"]
BLOCK_RES = ["0.5", "1.2", "3.5", "12"]
# Shadows: the nearest block LOD casts from the next coarser one (`shadowcoarser`, cull.wgsl).
SHADOW_COARSER = "1"
# TREES-OPT: LOD 0 gathered by 12.5 m cells (ForestBlock --lod-cells). The block's LOD is chosen from its near edge,
# so every block within ~60 m drew the whole dense level; the renderer now skips the cells wholly past the fade band
# or outside the frustum (EngineWgpu / cull.wgsl TREE-LOD-CELLS), where TREE-LOD-FADE rejected every pixel anyway.
LOD_CELLS = "12.5"


def quality_args(extra):
    """QUALITY, without its leaf gain when the tree sets its own (CLI11 refuses an option given twice)."""
    if "--leaf-gain" not in extra:
        return QUALITY
    at = QUALITY.index("--leaf-gain")
    return QUALITY[:at] + QUALITY[at + 2:]


def derive_preset(preset, work):
    """`base.json:variant` -> a JSON in work/presets with VARIANTS[variant] applied; else the preset unchanged."""
    if ":" not in preset:
        return preset_args(preset)
    base, variant = preset.split(":", 1)
    path = Path(preset_args(base)[1])
    data = json.loads(path.read_text())
    for key, op in VARIANTS[variant]:
        *parents, leaf = key.split(".")
        node = data
        for k in parents:
            node = node[k]
        if isinstance(op, str):
            node[leaf] = max(0, node[leaf] + int(op)) if isinstance(node[leaf], int) else node[leaf] + float(op)
        else:
            node[leaf] = node[leaf] * op
    out = work / "presets" / f"{path.stem}_{variant}.json"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(data, indent=1))
    return ["--params", str(out)]


def preset_args(preset):
    if preset.endswith(".json"):
        for folder in (SOURCE / "presets", UPGRADE_PRESETS):
            if (folder / preset).is_file():
                return ["--params", str(folder / preset)]
        raise SystemExit(f"preset {preset} not found")
    return ["--preset", preset]


def texture(name):
    for ext in (".png", ".jpg"):
        p = SOURCE / "textures" / (name + ext)
        if p.is_file():
            return p
    p = EZ_LEAVES / (name + ".png")
    if p.is_file():
        return p
    raise SystemExit(f"texture {name} not found")


def dedupe_textures(trees):
    """Trees grown from the same bark and leaf sheet write byte-identical textures under their own names
    (spruce_a/b/c_leaves_ca.paa). Point every tree at the first copy: a block LOD then has one section per
    distinct texture instead of one per tree kind (fewer draws in every view), and the pack is smaller. The
    names are rewritten in place in the tree models, so only names of the same length are merged (spruce_a/b,
    beech_a/b); anything else keeps its own copy. The engine finds `<name>_nohq.paa` from the face name, so
    merging the colour texture merges its normal map with it (when that is identical too)."""
    by_hash = {}
    for paa in sorted(trees.glob("*.paa")):
        if paa.stem.lower().endswith("_nohq"):
            continue
        nohq = paa.with_name(paa.stem + "_nohq.paa")
        digest = hashlib.sha1(paa.read_bytes() + (nohq.read_bytes() if nohq.is_file() else b"")).hexdigest()
        by_hash.setdefault(digest, []).append(paa.name)
    renames = {}
    for names in by_hash.values():
        first = names[0]
        for other in names[1:]:
            if len(other) == len(first):
                renames[f"{PREFIX}\\{other}".encode("ascii")] = f"{PREFIX}\\{first}".encode("ascii")
    if not renames:
        return
    for model in trees.glob("*.p3d"):
        data = model.read_bytes()
        new = data
        for old, to in renames.items():
            new = new.replace(old, to)
        if new != data:
            model.write_bytes(new)
    print(f"textures: {len(renames)} duplicate(s) merged")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tools", type=Path, required=True, help="PoseidonTools.exe")
    ap.add_argument("--game", type=Path, required=True, help="the game folder (its DTA\\Data3D.pbo has the blocks)")
    ap.add_argument("--out", type=Path, required=True, help="the pack folder (gets mod.json, README.md, AddOns/)")
    ap.add_argument("--work", type=Path, required=True, help="scratch folder (emptied)")
    ap.add_argument("--tree-lods", nargs="+", default=TREE_LODS, help="tree visual LOD per block LOD")
    ap.add_argument("--proxy-trees", action=argparse.BooleanOptionalAction, default=False,
                    help="FOREST-PROXY: every tree its own instance (block = proxies + a coarse FOREST-VOX level)")
    ap.add_argument("--lod-cells", default=LOD_CELLS, help="LOD 0 cell size in metres (0 = one section per texture)")
    ap.add_argument("--block-res", nargs="+", default=BLOCK_RES, help="the block's visual LOD resolutions")
    ap.add_argument("--block-args", default="", help="extra `tree forest-block` arguments (space separated)")
    ap.add_argument("--tree-args", default="", help="extra `tree generate` arguments for every tree")
    ap.add_argument("--quality", action=argparse.BooleanOptionalAction, default=True,
                    help="TREES-QUALITY near-LOD trunks and crowns (default on; --no-quality = the first look)")
    ap.add_argument("--compress", action=argparse.BooleanOptionalAction, default=True,
                    help="LZSS-compress the PBO members (default on; --no-compress = stored)")
    ap.add_argument("--species", choices=["mixed", "conifer"], default="mixed",
                    help="mixed: per-world mixes with broadleaves (default); conifer: the first spruce/pine build")
    ap.add_argument("--blocks", default="", help="comma-separated subset of BLOCKS (default all)")
    args = ap.parse_args()

    tools = str(args.tools)
    if args.work.exists():
        shutil.rmtree(args.work)
    stage = args.work / "stage"
    trees = args.work / "trees"
    stock = args.work / "stock"
    for d in (stage, trees, stock):
        d.mkdir(parents=True)

    blocks = {b: v for b, v in BLOCKS.items() if not args.blocks or b in args.blocks.split(",")}
    mix_of = {b: MIXES["conifer" if args.species == "conifer" else kind] for b, (_s, kind) in blocks.items()}
    needed = {name for mix in mix_of.values() for name in mix}
    for name, (preset, height, bark, sheet, leaf_normal, extra) in TREES.items():
        if name not in needed:
            continue
        if leaf_normal:
            extra = extra + ["--leaf-normal", str(texture(leaf_normal))]
        cmd = [tools, "tree", "generate", *derive_preset(preset, args.work), "--name", name, "--height", str(height),
               "--prefix", PREFIX, "-o", str(trees), "--no-gameplay-lods",
               "--leaf-texture", str(texture(sheet)), "--bark-texture", str(texture(bark)),
               "--bark-normal", str(texture(bark + "_normal")), "--report", str(trees / f"{name}.json"),
               *(quality_args(extra) if args.quality else []), *extra,
               *args.tree_args.split()]
        subprocess.run(cmd, check=True)
    dedupe_textures(trees)

    data3d = args.game / "DTA" / "Data3D.pbo"
    for block in blocks:
        subprocess.run([tools, "pbo", "extract", "-f", block + ".p3d", str(data3d), str(stock)], check=True,
                       stdout=subprocess.DEVNULL)
        src = stock / (block + ".p3d")
        if not src.is_file():
            raise SystemExit(f"{block}.p3d is not in {data3d}")

    manifest = stage / "models.json"
    for block, (seed, _kind) in blocks.items():
        out_name = "fb_" + block.replace(" ", "_") + ".p3d"
        cmd = [tools, "tree", "forest-block", "--stock", str(stock / (block + ".p3d")), "-o", str(stage / out_name),
               "--seed", str(seed), "--tree-lods", *args.tree_lods, "--resolutions", *args.block_res,
               "--manifest", str(manifest), "--source", f"data3d\\{block}.p3d", "--model", f"{PREFIX}\\{out_name}",
               "--optin", OPTIN, *(["--cluster", CLUSTER, "--cluster-cohesion", COHESION] if args.species == "mixed" else []),
               "--interior", INTERIOR_HEIGHT, "--interior-floor", INTERIOR_FLOOR, *VARIATION,
               "--shadow-coarser", SHADOW_COARSER, "--lod-cells", args.lod_cells,
               *(["--proxy-trees", "--proxy-prefix", PREFIX] if args.proxy_trees else []),
               *args.block_args.split()]
        for name, weight in mix_of[block].items():
            cmd += ["--tree", f"{trees / (name + '.p3d')}={weight}"]
        subprocess.run(cmd, check=True)

    # The textures the blocks name, each with its _nohq.
    for paa in trees.glob("*.paa"):
        shutil.copyfile(paa, stage / paa.name)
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
            if not (stage / need.split("\\", 1)[1]).is_file():
                raise SystemExit(f"a block names {tex}, but {need} is not in the pack")
    for paa in list(stage.glob("*.paa")):
        if f"{PREFIX}\\{paa.name}".lower() not in names and not paa.stem.lower().endswith("_nohq"):
            paa.unlink()

    text = json.loads(manifest.read_text())
    manifest.write_text(json.dumps(text, indent=2) + "\n", encoding="ascii")
    files = {f.name: f.read_bytes() for f in sorted(stage.iterdir()) if f.is_file()}
    (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
    if args.compress:
        # round 4: 1.2 GB stored -> LZSS members (QFBank reads them, as @OP_ForestUpgrade's --compress); the
        # bulk is block geometry (LOD 2 ~1.1 M faces), not textures (~50 MB)
        subprocess.run([tools, "pbo", "pack", "--compress", str(stage), str(args.out / "AddOns" / ARCHIVE),
                        "--prefix", PREFIX], check=True, stdout=subprocess.DEVNULL)
    else:
        (args.out / "AddOns" / ARCHIVE).write_bytes(pack_pbo(files, PREFIX))
    for meta in ("mod.json", "README.md"):
        shutil.copyfile(PACK / meta, args.out / meta)
    total = (args.out / "AddOns" / ARCHIVE).stat().st_size
    print(f"@OP_ForestTrees: {len(files)} files, {total / 1e6:.1f} MB -> {args.out / 'AddOns' / ARCHIVE}")


if __name__ == "__main__":
    main()
