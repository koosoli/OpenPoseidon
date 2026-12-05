"""Build the @OP_GroveTrees content pack (GROVE-TREES): OFP's forest blocks as FOREST-PROXY blocks of trees
from the owner's tree generator, Grove Studio (GPL-3.0-or-later, https://github.com/koosoli/Grove-Studio).

Grove grows each species with Solstice's growth model and writes it with its game LOD ladder (`--lod game`:
near <= 150k triangles, mid ~30k, far ~6.5k with clustered spray cards, very far ~1.5k; the wood simplified
with meshoptimizer). `PoseidonTools tree forest-block --proxy-trees` then rebuilds each stock block as one
proxy per trunk (FOREST-PROXY, see docs/handover/FOREST-TREES-HANDOVER.md "Per-tree API") plus the FOREST-VOX
union level, exactly as build_forest_trees.py does for our own generated trees.

The redirects are in the pack's own op_grove_trees\\models.json, opt-in: OP_GROVE_TREES=1 switches them on
(default OFF). ModelCache reads that manifest after op_forest_trees', so with both on the Grove trees win.

    python build_grove_trees.py --grove <grove-studio.exe> --species <Grove>/species/forest
        --tools dist/x64-win-rwdi/PoseidonTools.exe --game "<ARMA Cold War Assault>"
        --out dist/x64-win-rwdi/assets/Mods/@OP_GroveTrees --work build/grove-trees

The stock blocks are read from the game's own DTA\\Data3D.pbo (never committed).
"""

import argparse
import json
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from build_forest_trees import BLOCKS, CLUSTER, COHESION, INTERIOR_FLOOR, INTERIOR_HEIGHT, VARIATION  # noqa: E402

PREFIX = "op_grove_trees"
ARCHIVE = "op_grove_trees.pbo"
OPTIN = "OP_GROVE_TREES"

# name: (Grove base species, species file under --species, seed)
TREES = {
    "beech_a": ("solstice-cwa-buk", "forest-beech.species", 5101),
    "beech_b": ("solstice-cwa-buk", "forest-beech.species", 5102),
    "oak_a": ("solstice-cwa-dub", "forest-oak.species", 5301),
    "oak_b": ("solstice-cwa-dub", "forest-oak.species", 5302),
    "birch_a": ("solstice-cwa-briza", "forest-birch.species", 5201),
    "spruce_a": ("solstice-cwa-smrk", "forest-spruce.species", 4101),
    "spruce_b": ("solstice-cwa-smrk", "forest-spruce.species", 4202),
    "pine_a": ("solstice-cwa-borovice", "forest-pine.species", 4404),
    "lime_a": ("solstice-cwa-lipa", "forest-lime.species", 5401),
}
# The species groups of build_forest_trees' MIXES that Grove has (no hornbeam or saplings yet).
MIXES = {
    "everon": {"spruce_a": 1.4, "spruce_b": 1.3, "pine_a": 1.4, "beech_a": 2.0, "beech_b": 1.7, "oak_a": 1.5,
               "oak_b": 1.1, "birch_a": 1.7, "lime_a": 0.9},
    "everon_edge": {"spruce_a": 1.0, "spruce_b": 0.6, "pine_a": 1.3, "beech_a": 1.6, "beech_b": 1.2,
                    "oak_a": 1.4, "oak_b": 1.0, "birch_a": 2.4, "lime_a": 0.8},
    "malden": {"pine_a": 2.6, "beech_a": 1.1, "beech_b": 0.8, "oak_a": 1.3, "oak_b": 0.9, "birch_a": 1.4,
               "lime_a": 0.6},
}
# GROVE-BARK: the photo bark (content/default-packs/forest-trees/source/textures, CC0, see its README.md) each Grove
# tree wears instead of its Solstice bake. Solstice's beech and fir barks are flat procedural greys (beech 0.24 linear,
# no relief at 512 px: sRGB 133 +-3), which under the canopy read as white-grey poles; the photo barks are the ones
# our own forest trees wear, with their normal maps (the development guidelines 1f). Lime has no photo bark of its own: oak's.
PHOTO_BARK = {"beech": "beech_bark", "oak": "oak_bark", "birch": "birch_bark", "spruce": "fir_bark", "pine": "pine_bark",
              "lime": "oak_bark"}
PHOTO_BARK_DIR = HERE.parents[1] / "content" / "default-packs" / "forest-trees" / "source" / "textures"


def photo_bark(tools, name, trees):
    """Replace Grove's `<name>_bark_co.paa` and its `_nohq` with the species' photo bark (DXT1 colour; DXT5 normal
    in the engine's _nohq layout: R 0, G y, B z, A x, as TreeCommand WriteNohq writes it)."""
    from PIL import Image  # noqa: PLC0415 (only this option needs Pillow)

    src = PHOTO_BARK_DIR / PHOTO_BARK[name.split("_")[0]]
    subprocess.run([tools, "image", "convert", "-f", "DXT1", str(src) + ".jpg", str(trees / f"{name}_bark_co.paa")],
                   check=True, stdout=subprocess.DEVNULL)
    r, g, b = Image.open(str(src) + "_normal.jpg").convert("RGB").split()
    nohq_png = trees / f"{name}_bark_co_nohq.png"
    Image.merge("RGBA", (Image.new("L", r.size, 0), g, b, r)).save(nohq_png)
    subprocess.run([tools, "image", "convert", "-f", "DXT5", str(nohq_png), str(trees / f"{name}_bark_co_nohq.paa")],
                   check=True, stdout=subprocess.DEVNULL)
    nohq_png.unlink()


# Reforger-style unique-triangle budgets (near,mid,far,veryfar) per species group for --twig-cards (GROVE-TWIG-CARDS).
TWIG_BUDGETS = {"oak": "8000,3000,900,250", "beech": "8000,3000,900,250", "lime": "8000,3000,900,250",
                "birch": "9000,3500,1000,270", "spruce": "6000,2000,400,200", "pine": "6000,2000,400,200"}


# Grove's ladder (near, mid, far, very far) per variant LOD; the resolutions put the 150k near level within
# ~10 m, mid to ~29 m, far to ~86 m and very far beyond (k ~0.035 at LOD_FIX 0.05), up to FOREST-VOX at 8.75.
TREE_LODS = ["0", "1", "2", "3"]
BLOCK_RES = ["0.2", "0.35", "1.0", "3.0"]
SHADOW_COARSER = "1"
# --opaque-leaves: the near level (a cluster DAG in the renderer) out to FOREST-VOX (287.5 m), the very far
# sprays only beyond it (~340 m: the shadows of distant trees). The near level casts its own shadow (cut per
# cluster from the eye, WGR_CLUSTER_LOD_SHADOW_PX), so no shadowcoarser.
OPAQUE_RES = ["0.2", "12.0"]
# --twig-cards (GROVE-TWIG-FIX 2026-11-14): BLOCK_RES above was tuned for the 150k-face near level and put the
# twig ladder's very far level (2 crossed whole-tree cards + 1 flat card, baked trunk) at ~86 m and the far
# level at ~29 m -- a forest seen from 60-100 m was drawn as flat pale cut-outs (measured: lod_inv_width
# 0.044-0.073 at the Everon poses, so very far began at 60-100 m). Twig levels are cheap (8k/3k/900/60
# faces), so they keep Reforger-like ranges: mid from ~25 m, far from ~60 m, very far from ~190 m (k ~0.031,
# lod_inv_width 0.045), still under FOREST-VOX at 8.75.
TWIG_RES = ["0.2", "0.8", "2.0", "6.0"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--grove", type=Path, required=True, help="grove-studio.exe")
    ap.add_argument("--species", type=Path, required=True, help="Grove's species/forest folder")
    ap.add_argument("--tools", type=Path, required=True, help="PoseidonTools.exe")
    ap.add_argument("--game", type=Path, required=True, help="the game folder (its DTA\\Data3D.pbo has the blocks)")
    ap.add_argument("--out", type=Path, required=True, help="the pack folder (gets mod.json, README.md, AddOns/)")
    ap.add_argument("--work", type=Path, required=True, help="scratch folder (emptied)")
    ap.add_argument("--block-res", nargs="+", default=BLOCK_RES, help="the variants' LOD resolutions")
    ap.add_argument("--blocks", default="", help="comma-separated subset of BLOCKS (default all)")
    # 2026-11-08: three crown variants of 9 trees with a 150k near level grew the GPU geometry pool past wgpu's
    # 4 GB buffer limit (wgr_geo_pool_vbuf 4352 MB: nothing drew). One variant per tree; the trees already differ
    # by seed, and every placement keeps its own yaw, lean and scale.
    ap.add_argument("--variants", default="1", help="crown-asymmetry variants per tree (forest-block --variants)")
    ap.add_argument("--budgets", default="", help="Grove --budgets near,mid,far,veryfar (default: Grove's ladder)")
    # GROVE-OPAQUE (docs/handover/GROVE-TREES.md): Grove's `--opaque-leaves` two-level trees, a near level of opaque
    # leaf pieces the renderer reduces per cluster (`clusterfoliage`) from 0 m to OPAQUE_RES[1], then the very far
    # spray level (which also casts the shadows) to FOREST-VOX.
    ap.add_argument("--opaque-leaves", action="store_true", help="Grove --opaque-leaves trees (two levels, see above)")
    ap.add_argument("--opaque-shadow-coarser", action="store_true",
                    help="with --opaque-leaves: the near level casts from the very far sprays (shadowcoarser) instead of its own cut")
    ap.add_argument("--as-forest-trees", action="store_true",
                    help="write it as @OP_ForestTrees' stand-in (prefix op_forest_trees, OP_FOREST_TREES) for an A/B "
                         "with an exe that predates the op_grove_trees manifest; the rendering path is the same")
    ap.add_argument("--grove-barks", action="store_true",
                    help="keep Grove's own Solstice bark bakes instead of the photo barks (GROVE-BARK, see PHOTO_BARK)")
    # GROVE-TWIG-CARDS (docs/handover/GROVE-TWIG-CARDS.md): Grove's `--twig-cards` ladder, leafy twigs baked into one
    # `<tree>_twigs_ca.paa` atlas (+ `_nohq`) and drawn as alpha-test cards at Reforger-style triangle budgets.
    ap.add_argument("--twig-cards", action="store_true",
                    help="Grove --twig-cards trees at the TWIG_BUDGETS (or --budgets); needs Grove Studio 9baff60 or later")
    # GROVE-PARITY (docs/handover/GROVE-PARITY.md, 2026-11-14): planar twig cards cannot draw single crisp leaves up
    # close (streaks at grazing angles, one bake per twig, pale stems); the near level goes back to the default
    # ladder's opaque leaf pieces (`clusterfoliage`, reduced per cluster by the renderer) at N P3D faces, and only
    # mid, far and very far stay twig cards. Needs Grove Studio with `--near-leaves` (branch claude/near-leaves).
    ap.add_argument("--near-leaves", type=int, default=0,
                    help="with --twig-cards: near level = opaque leaf pieces at this many P3D faces (e.g. 150000)")
    ap.add_argument("--jobs", type=int, default=1, help="Grove exports run in parallel (GROVE-INGAME-GEN)")
    args = ap.parse_args()
    if args.near_leaves and not args.twig_cards:
        raise SystemExit("--near-leaves needs --twig-cards")
    global PREFIX, ARCHIVE, OPTIN, TREE_LODS, SHADOW_COARSER
    if args.opaque_leaves:
        TREE_LODS = ["0", "1"]
        SHADOW_COARSER = "1" if args.opaque_shadow_coarser else "0"
        if args.block_res == BLOCK_RES:
            args.block_res = OPAQUE_RES
    if args.near_leaves:
        # GROVE-LOOK2 (GROVE-REVIEW-FABLE step 2): the near leaves cast their own shadow (cascade 0), so the
        # leaf-on-leaf and leaf-on-trunk shadows match the crown that is drawn; the cards no longer stand in.
        SHADOW_COARSER = "1" if args.opaque_shadow_coarser else "0"
    if args.twig_cards and args.block_res == BLOCK_RES:
        args.block_res = TWIG_RES
    if args.as_forest_trees:
        PREFIX, ARCHIVE, OPTIN = "op_forest_trees", "op_forest_trees.pbo", "OP_FOREST_TREES"

    tools = str(args.tools)
    if args.work.exists():
        shutil.rmtree(args.work)
    stage, trees, stock = args.work / "stage", args.work / "trees", args.work / "stock"
    for d in (stage, trees, stock):
        d.mkdir(parents=True)

    blocks = {b: v for b, v in BLOCKS.items() if not args.blocks or b in args.blocks.split(",")}
    needed = {name for _b, (_s, kind) in blocks.items() for name in MIXES[kind]}

    def grow(name):
        base, species, seed = TREES[name]
        subprocess.run([str(args.grove), "--headless", "--preset", base, "--species-file", str(args.species / species),
                        "--seed", str(seed), "--lod", "game", "--prefix", PREFIX,
                        "--out", str(trees / f"{name}.p3d"),
                        *(["--budgets", args.budgets] if args.budgets
                          else ["--budgets", TWIG_BUDGETS[name.split("_")[0]]] if args.twig_cards else []),
                        *(["--twig-cards"] if args.twig_cards else []),
                        *(["--near-leaves", str(args.near_leaves)] if args.near_leaves else []),
                        *(["--opaque-leaves"] if args.opaque_leaves else [])], check=True, stdout=subprocess.DEVNULL)
        if not args.grove_barks:
            photo_bark(tools, name, trees)

    # GROVE-INGAME-GEN: the trees share nothing, so they grow in parallel (each export writes only its own files)
    with ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        list(pool.map(grow, sorted(needed)))

    data3d = args.game / "DTA" / "Data3D.pbo"
    for block in blocks:
        subprocess.run([tools, "pbo", "extract", "-f", block + ".p3d", str(data3d), str(stock)], check=True,
                       stdout=subprocess.DEVNULL)

    manifest = stage / "models.json"
    for block, (seed, kind) in blocks.items():
        out_name = "gb_" + block.replace(" ", "_") + ".p3d"
        cmd = [tools, "tree", "forest-block", "--stock", str(stock / (block + ".p3d")), "-o", str(stage / out_name),
               "--seed", str(seed), "--tree-lods", *TREE_LODS, "--resolutions", *args.block_res,
               "--manifest", str(manifest), "--source", f"data3d\\{block}.p3d", "--model", f"{PREFIX}\\{out_name}",
               "--optin", OPTIN, "--cluster", CLUSTER, "--cluster-cohesion", COHESION,
               "--interior", INTERIOR_HEIGHT, "--interior-floor", INTERIOR_FLOOR, *VARIATION,
               "--shadow-coarser", SHADOW_COARSER, "--proxy-trees", "--proxy-prefix", PREFIX, "--variants", args.variants]
        for name, weight in MIXES[kind].items():
            cmd += ["--tree", f"{trees / (name + '.p3d')}={weight}"]
        subprocess.run(cmd, check=True)

    # The textures the blocks and variants name, each with its _nohq (the development guidelines 1f).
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

    text = json.loads(manifest.read_text())
    manifest.write_text(json.dumps(text, indent=2) + "\n", encoding="ascii")
    (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
    subprocess.run([tools, "pbo", "pack", "--compress", str(stage), str(args.out / "AddOns" / ARCHIVE),
                    "--prefix", PREFIX], check=True, stdout=subprocess.DEVNULL)
    (args.out / "mod.json").write_text(json.dumps({
        "name": "OpenPoseidon Grove Trees",
        "version": "0.1.0",
        "defaultContentApi": "1",
        "description": "OFP's forest blocks as per-tree instances of Grove Studio trees (GROVE-TREES)"
                       + (", baked twig-card ladder" if args.twig_cards else "") + ". Opt-in: OP_GROVE_TREES=1.",
    }, indent=2) + "\n", encoding="ascii")
    (args.out / "README.md").write_text(
        "# @OP_GroveTrees\n\nForest blocks rebuilt as FOREST-PROXY blocks of Grove Studio trees "
        "(https://github.com/koosoli/Grove-Studio, GPL-3.0-or-later; Solstice trees, leaves and barks, MIT).\n"
        "Built by scripts/default-content/build_grove_trees.py. Opt-in: OP_GROVE_TREES=1.\n", encoding="ascii")
    total = (args.out / "AddOns" / ARCHIVE).stat().st_size
    print(f"@OP_GroveTrees: {len(list(stage.iterdir()))} files, {total / 1e6:.1f} MB -> {args.out / 'AddOns' / ARCHIVE}")


if __name__ == "__main__":
    main()
