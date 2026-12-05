"""Build the @OP_ForestUpgrade default content pack (Wald-Upgrade W6): our own trees for the stock str* tree
models, listed in the pack's own op_forest_upgrade\\models.json. ModelCache's ModelRedirect reads that manifest
after the visual pack's (op_ground_materials\\models.json), so for a stock model both name, ours wins. Every entry
is opt-in ("optin": "OP_TREES"): an installed pack changes nothing until OP_TREES=1.

Plain Python (numpy, Pillow; python-lzo optional): generate_trees.py writes the models and PNGs, paa_dxt5.py
encodes the textures, and the PBO is written here. No PoseidonTools needed, so the cloud session can build it.
(PoseidonTools' encoder cannot store the 4096x4096 leaf atlas: a DXT5 level of 16 MB does not fit the PAA
level's u24 size; paa_dxt5.py LZO-compresses that level or leaves it out.)

    python build_forest_upgrade.py --out <dist>/assets/Mods/@OP_ForestUpgrade --work build/forest-upgrade
"""

import argparse
import json
import os
import shutil
import struct
import subprocess
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import paa_dxt5

PREFIX = "op_forest_upgrade"
ARCHIVE = "op_forest_upgrade.pbo"
SOURCE = ROOT / "content/default-packs/forest-upgrade"
CARDS = ROOT / "content/default-packs/visual/tree-cards"
LEAVES = ROOT / "content/default-packs/visual/third-party/ez-tree/leaves"
BARK = ROOT / "content/default-packs/visual/tree-bark"
PRESETS = SOURCE / "presets"

# --generator poseidontools (PTREE-001, `PoseidonTools tree generate`): per stock tree model the ez-tree preset
# grown in its place, at the stock height (twice the half height of the stock LOD 0: generate_trees.py's TREES
# table for the first nine, the FOREST-VOX brick bounds Everon's game.log printed for the rest, 2026-11-05).
#
#   source: (preset, height m, bark, leaf sheet, leaf shape, kind, variants)
#
# leaf sheet = ez-tree's card sheet (MIT; its aspen sheet is autumn yellow, so the aspens, poplars and birches
# take the green ash sheet); leaf shape = the drawn single leaf of the individual-leaf LOD (TreeCommand
# DrawLeaf: oak lobed, ash lanceolate, aspen round, birch toothed ovate), None = the preset's leaf type;
# kind "conifer" = cards only, never individual leaves (needles are not drawn as leaves), and the pines
# are evergreen (TreeGenerator kEvergreenPhaseMark), so SEASON-LEAVES leaves them alone. Variants are picked
# per placement by ModelCache::VariantFor; the first nine keep three, the rest take two (pack size).
# Heights marked "est." are guesses for models not placed on Everon (Malden's fig trees and stone pine,
# the small spruces, the AF* copies), to be measured on their islands.
PTREE_SPECIES = {
    # Presets: ez-tree's, or one of ours in content/default-packs/forest-upgrade/presets (*.json: a Scots pine's bare
# trunk under a crown at the top, a stone pine's umbrella; pine needles, so evergreen). Picked so the grown crown
# is as wide as the stock tree's where a preset gets close (offline side views, 2026-11-05): str habr, str dub
# and str javor moved to oak_large, str osika to ash_medium, the spruces stay cones, the juniper a narrow column.
# TreeCommand --width can also fit a crown's width by scaling the limbs, but it thins the crown (the same leaves
# on longer limbs, rescaled to the height), so the pack does not use it.
# the first nine (Oli, PTREE-001, 2026-11-05); birch and aspen now draw their own leaf shapes
    "str buk": ("ash_medium", 16.3, "bark", "ash", None, "deciduous", 3),
    "str habr": ("oak_large", 13.2, "bark", "oak", None, "deciduous", 3),
    "str briza": ("ash_medium", 10.1, "bark-birch", "ash", "birch", "deciduous", 3),
    "str osika": ("ash_medium", 9.0, "bark-birch", "ash", "aspen", "deciduous", 3),
    "str dub": ("oak_large", 11.8, "bark", "oak", None, "deciduous", 3),
    "str javor": ("oak_large", 8.3, "bark", "oak", None, "deciduous", 3),
    "str kastan": ("oak_large", 22.4, "bark", "oak", None, "deciduous", 3),
    "str dub jiny": ("oak_large", 18.6, "bark", "oak", None, "deciduous", 3),
    "str lipa": ("ash_large", 19.1, "bark", "ash", None, "deciduous", 3),
    # the other broadleaves (owner, 2026-11-05: "alle verbleibenden Baumarten ... ueberarbeiten")
    "str jerabina": ("ash_medium", 10.2, "bark", "ash", "ash", "deciduous", 2),          # rowan
    "str vrba": ("ash_large", 11.3, "bark", "ash", "ash", "deciduous", 2),             # willow
    "str trnka": ("bush_1", 6.8, "bark", "ash", "birch", "deciduous", 2),               # blackthorn
    "str krovisko vysoke": ("bush_2", 7.3, "bark", "ash", "ash", "deciduous", 2),       # tall shrub
    "str_liskac": ("bush_2", 7.8, "bark", "ash", "aspen", "deciduous", 2),              # hazel
    "str_briza_kriva": ("ash_medium", 10.3, "bark-birch", "ash", "birch", "deciduous", 2),
    "str_briza_rovna": ("ash_medium", 11.0, "bark-birch", "ash", "birch", "deciduous", 2),  # est.
    "str_topol": ("aspen_large", 25.6, "bark", "ash", "aspen", "deciduous", 2),         # poplar
    "str_topol2": ("aspen_large", 22.9, "bark", "ash", "aspen", "deciduous", 2),
    "str_jablon": ("oak_large", 8.6, "bark", "ash", "birch", "deciduous", 2),           # apple
    "jablon": ("oak_large", 5.0, "bark", "ash", "birch", "deciduous", 2),
    "hrusen": ("ash_medium", 7.0, "bark", "ash", "birch", "deciduous", 2),               # pear
    "hrusen2": ("ash_medium", 6.8, "bark", "ash", "birch", "deciduous", 2),
    "str_fikovnik": ("oak_small", 7.0, "bark", "oak", "oak", "deciduous", 2),           # fig, est.
    "str_fikovnik2": ("oak_small", 7.0, "bark", "oak", "oak", "deciduous", 2),          # est.
    "str_fikovnik_ker": ("bush_1", 3.0, "bark", "oak", "oak", "deciduous", 2),          # est.
    # conifers: spruce, fir, pine, juniper (ez-tree's pine sheet, cards)
    "str smrk": ("pine_medium", 17.6, "bark", "pine", None, "conifer", 2),
    "str smrk ridky": ("pine_small", 17.6, "bark", "pine", None, "conifer", 2),
    "str smrk dvoj": ("pine_medium", 14.6, "bark", "pine", None, "conifer", 2),
    "str smrk vysoky": ("pine_medium", 26.9, "bark", "pine", None, "conifer", 2),
    "str smrk_medium": ("pine_medium", 12.0, "bark", "pine", None, "conifer", 2),       # est.
    "str jedle": ("pine_medium", 14.4, "bark", "pine", None, "conifer", 2),             # fir
    "str borovice": ("scots_pine.json", 11.7, "bark", "pine", None, "conifer", 2),           # pine
    "str borovice horska": ("scots_pine.json", 11.3, "bark", "pine", None, "conifer", 2),    # mountain pine
    "str_pinie": ("stone_pine.json", 13.0, "bark", "pine", None, "conifer", 2),         # stone pine, est.
    "str jalovec": ("pine_small", 2.8, "bark", "pine", None, "conifer", 2),                 # juniper
    "str_smrcicicek": ("pine_small", 3.5, "bark", "pine", None, "conifer", 2),          # est.
    "str_smrcicicek_les": ("pine_small", 3.5, "bark", "pine", None, "conifer", 2),      # est.
    # the AF copies of the conifers (same sizes as theirs, est.)
    "afstr smrk": ("pine_medium", 17.6, "bark", "pine", None, "conifer", 2),
    "afstr smrk ridky": ("pine_small", 17.6, "bark", "pine", None, "conifer", 2),
    "afstr jedle": ("pine_medium", 14.4, "bark", "pine", None, "conifer", 2),
    "afstr borovice": ("scots_pine.json", 11.7, "bark", "pine", None, "conifer", 2),
    "afstr borovice horska": ("scots_pine.json", 11.3, "bark", "pine", None, "conifer", 2),
}
# Not replaced: the snags and stumps (pahejl*, parez*: no crown), the bushes (ker*, krovi*: the visual pack's
# hedges), the grass tufts and the forest blocks (les*: FOREST-VOX).


# OP_TREE_LEAVES picks the nearest LOD of the broadleaves (INDIVIDUAL LEAVES, 2026-11-05; 100-tree grid on
# devtest.abel against SWV str dub, 3 interleaved rounds): "cards" (parity), "hybrid" (default: individual
# leaves outside a sparse card core, ~92k tris at LOD 0, +3.5 ms on that grid), "dense" (individual leaves
# only, ~162k tris, +4.7 ms). Only the nearest trees take the leaf LOD; the rest keep the card LODs. The
# conifers always take cards.
PTREE_LEAVES = {
    "hybrid": ["--individual-leaves", "--leaf-sprays", "0.6", "--leaves-per-spray", "8", "--leaf-length", "0.14",
               "--hybrid-cards", "0.3"],
    "dense": ["--individual-leaves", "--leaf-sprays", "1", "--leaves-per-spray", "14", "--leaf-corners", "4",
              "--leaf-length", "0.15"],
    # SOLSTICE-LEAVES (owner, 2026-11-08: the leaves of github.com/SamG-Coder/solstice, MIT, every leaf its own
    # geometry): Solstice's leaf mesh -- stalk, two rows folded along the midrib, curled tip, 8 triangles a side --
    # with the outline in the geometry, inside the drawn blade, so the alpha test cuts nothing; and NO spray
    # cards in the leaf LOD, whose alpha-tested overdraw (~500 m^2 a large oak) the hybrid pays. Fewer, larger
    # leaves keep the triangles at the hybrid's (~100k for oak_large against ~96k). Wind as every leaf here.
    "solstice": ["--individual-leaves", "--leaf-profile", "auto", "--leaf-sprays", "0.4", "--leaves-per-spray", "5",
                 "--leaf-length", "0.22", "--leaf-width", "0.55"],
    # LEAF-THIN (solstice-builder thin.rs, Nanite's area-preserving foliage simplification): the same leaves, and two
    # more leaf LODs instead of the nearest card LOD -- half and a quarter of the leaves, enlarged to the same leaf
    # area (oak_large 57.6k and 17.7k triangles at resolutions 2 and 4, no alpha-tested card area; the card LOD it
    # replaces: 16.7k triangles, 522 m^2 of cards). Cards from resolution 8 on.
    "solstice-lod": ["--individual-leaves", "--leaf-profile", "auto", "--leaf-sprays", "0.4", "--leaves-per-spray",
                     "5", "--leaf-length", "0.22", "--leaf-width", "0.55", "--leaf-thin", "2"],
}


def ptree_generate(tools, stage, optin, only=None):
    """The trees from PoseidonTools' generator: models, textures with their _nohq maps, and the manifest entries.
    `only` (OP_TREE_SPECIES, comma-separated stock names) limits the pack to those, for a quick look."""
    manifest = stage / "models.json"
    leaves_mode = os.environ.get("OP_TREE_LEAVES", "hybrid")
    for source, (preset, height, bark, sheet, shape, kind, variants) in PTREE_SPECIES.items():
        if only and source not in only:
            continue
        name = "tree_" + source.replace(" ", "_")
        shape_args = ["--params", str(PRESETS / preset)] if preset.endswith(".json") else ["--preset", preset]
        # Each species grows from its own seed (the stock name's CRC): two species on one preset -- the pears and
        # the birches, the oaks -- were the same tree at two heights. Its variants step on from there (+K*7919).
        shape_args += ["--seed", str(1000 + zlib.crc32(source.encode("ascii")) % 90000)]
        cmd = [str(tools), "tree", "generate", *shape_args, "--name", name, "--height", str(height),
               "--variants", str(variants), "--prefix", PREFIX, "-o", str(stage),
               "--leaf-texture", str(LEAVES / f"{sheet}.png"),
               "--bark-texture", str(BARK / f"{bark}.png"), "--bark-normal", str(BARK / f"{bark}-normal.png"),
               "--manifest", str(manifest), "--source", f"data3d\\{source}.p3d", "--optin", optin]
        if kind != "conifer":
            leaf_args = PTREE_LEAVES.get(leaves_mode, [])
            if leaf_args and shape:
                leaf_args = leaf_args + ["--leaf-shape", shape]
            cmd += leaf_args
        subprocess.run(cmd, check=True)


def dedupe_textures(stage):
    """One copy of every texture (with its _nohq) the species share, under a short name.

    PoseidonTools writes each tree's textures under the tree's own name (<name>_bark_co.paa, _leaves_ca, _leaf_ca),
    so 42 species carried 218 texture files (157 MB) although they come from two barks and four leaf sheets: every
    oak-bark tree had its own byte-identical bark. Identical pairs (texture + _nohq, by content) become one file,
    t<NN>_<kind>.paa; the models' face texture names are rewritten to it. That also shortens the name every face
    of an MLOD repeats (~30 bytes less per face). P3DM faces store the name as an asciiz string with no size field
    over them, so a whole-name replacement (NUL-bounded, prefix included) is a valid rewrite; every model is read
    back with mlod.read afterwards. OP_TREE_DEDUPE=0 keeps the per-tree names."""
    import hashlib
    import mlod
    textures = sorted(f for f in stage.glob("*.paa") if not f.stem.lower().endswith("_nohq"))
    before = sum(f.stat().st_size for f in stage.glob("*.paa"))
    groups = {}
    for tex in textures:
        nohq = tex.with_name(tex.stem + "_nohq.paa")
        key = hashlib.sha256(tex.read_bytes() + b"|" + (nohq.read_bytes() if nohq.is_file() else b"")).hexdigest()
        groups.setdefault(key, []).append(tex)
    rename = {}
    for i, (_, files) in enumerate(sorted(groups.items(), key=lambda kv: kv[1][0].name.lower())):
        first = files[0]
        stem = first.stem.lower()
        suffix = "_ca" if stem.endswith("_ca") else "_co" if stem.endswith("_co") else ""
        kind = "l" if stem.endswith("_leaves_ca") else "s" if stem.endswith("_leaf_ca") else "b" if "_bark" in stem else "x"
        new = f"t{i:03d}{kind}{suffix}"
        (stage / f"{new}.paa").write_bytes(first.read_bytes())
        if first.with_name(first.stem + "_nohq.paa").is_file():
            (stage / f"{new}_nohq.paa").write_bytes(first.with_name(first.stem + "_nohq.paa").read_bytes())
        for f in files:
            rename[f"{PREFIX}\\{f.name}".lower()] = f"{PREFIX}\\{new}.paa"
    for tex in textures:
        tex.unlink()
        nohq = tex.with_name(tex.stem + "_nohq.paa")
        if nohq.is_file():
            nohq.unlink()
    key = (PREFIX + "\\").encode("ascii")
    saved = 0
    for model in sorted(stage.glob("*.p3d")):
        data = model.read_bytes()
        found = set()
        at = 0
        while (at := data.find(key, at)) >= 0:
            end = data.find(b"\0", at)
            found.add(data[at:end])
            at = end
        size = len(data)
        for name in found:
            target = rename.get(name.decode("ascii").lower())
            if target:
                data = data.replace(name + b"\0", target.encode("ascii") + b"\0")
        mlod.read(data)  # still a well-formed P3DM model
        saved += size - len(data)
        model.write_bytes(data)
    after = sum(f.stat().st_size for f in stage.glob("*.paa"))
    print(f"textures: {len(textures)} -> {len(groups)} (with _nohq: {before / 1e6:.1f} -> {after / 1e6:.1f} MB), "
          f"models {saved / 1e6:.1f} MB smaller")


def pack_pbo(files, prefix):
    """OFP PBO: the product header entry carrying the prefix, one entry per file (stored, no packing), the empty
    terminator entry, then the data in entry order (as scripts/fusion/build_fusion.py writes it)."""
    def z(text):
        return text.encode("ascii") + b"\0"
    header = b"\0" + struct.pack("<5I", 0x56657273, 0, 0, 0, 0) + z("prefix") + z(prefix) + b"\0"
    ordered = sorted(files.items())
    for name, data in ordered:
        header += z(name) + struct.pack("<5I", 0, len(data), 0, 0, len(data))
    return header + b"\0" + bytes(20) + b"".join(data for _, data in ordered)


def write_pbo(path, files, prefix):
    """OFP PBO: the product header entry carrying the prefix, one entry per file (stored, no packing), the empty
    terminator entry, then the data in entry order (as scripts/fusion/build_fusion.py writes it). Streams each
    file from disk: the ~1.4 GB archive built in memory (twice, by the join) ran out of RAM beside other builds."""
    def z(text):
        return text.encode("ascii") + b"\0"
    ordered = sorted(files.items())
    header = b"\0" + struct.pack("<5I", 0x56657273, 0, 0, 0, 0) + z("prefix") + z(prefix) + b"\0"
    for name, src in ordered:
        size = src.stat().st_size
        header += z(name) + struct.pack("<5I", 0, size, 0, 0, size)
    with open(path, "wb") as out:
        out.write(header + b"\0" + bytes(20))
        for _, src in ordered:
            with open(src, "rb") as f:
                shutil.copyfileobj(f, out, 16 << 20)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", type=Path, required=True, help="the pack folder (gets mod.json, SOURCE.md, AddOns/)")
    ap.add_argument("--work", type=Path, required=True, help="scratch folder (emptied)")
    ap.add_argument("--optin", default="OP_TREES", help="env variable that switches the entries on")
    ap.add_argument("--generator", choices=("python", "poseidontools"), default="python",
                    help="generate_trees.py (default) or PoseidonTools' `tree generate` (PTREE-001)")
    ap.add_argument("--tools", type=Path, help="PoseidonTools.exe, for --generator poseidontools")
    ap.add_argument("--compress", action="store_true",
                    help="LZSS members (PoseidonTools pbo pack --compress; QFBank reads them): 622 MB -> 206 MB "
                         "for the first nine species (CI 2026-11-05). Needs --tools. Load time not measured yet.")
    args = ap.parse_args()
    if args.compress and (not args.tools or not args.tools.is_file()):
        raise SystemExit("--compress needs --tools <PoseidonTools.exe>")

    stage = args.work / "stage"
    png = args.work / "png"
    if args.work.exists():
        shutil.rmtree(args.work)
    stage.mkdir(parents=True)
    png.mkdir(parents=True)

    if args.generator == "poseidontools":
        if not args.tools or not args.tools.is_file():
            raise SystemExit("--generator poseidontools needs --tools <PoseidonTools.exe>")
        only = {x.strip() for x in os.environ.get("OP_TREE_SPECIES", "").split(",") if x.strip()}
        ptree_generate(args.tools, stage, args.optin, only or None)
    else:
        gen = [sys.executable, str(HERE / "generate_trees.py"), "--out", str(stage), "--prefix", PREFIX,
               "--bark", str(png / "tree_bark.png"), "--cards", str(CARDS), "--atlas", str(png / "tree_leaves.png")]
        subprocess.run(gen, check=True)

    manifest_path = stage / "models.json"
    manifest = json.loads(manifest_path.read_text())
    for entry in manifest["models"]:
        entry["optin"] = args.optin
        for path in [entry["model"]] + entry.get("variants", []):
            if not path.lower().startswith(PREFIX + "\\"):
                raise SystemExit(f"manifest entry outside {PREFIX}: {path}")
            if not (stage / path.split("\\", 1)[1]).is_file():
                raise SystemExit(f"manifest names a model that was not written: {path}")
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="ascii")
    if len(manifest_path.read_bytes()) > 65536:
        raise SystemExit("models.json is over 64 KB; ModelCache would ignore every entry")

    for image in sorted(png.glob("*.png")):
        (stage / (image.stem + ".paa")).write_bytes(paa_dxt5.paa_bytes(paa_dxt5.Image.open(image)))
        print(f"texture {image.stem}.paa")

    if args.generator == "poseidontools" and os.environ.get("OP_TREE_DEDUPE", "1") != "0":
        dedupe_textures(stage)

    # Every texture a model names must be in the pack, with its _nohq normal map beside it.
    names = {}
    for model in stage.glob("*.p3d"):
        data = model.read_bytes()
        at = 0
        key = (PREFIX + "\\").encode("ascii")
        while (at := data.find(key, at)) >= 0:
            end = data.find(b"\0", at)
            names[data[at:end].decode("ascii").lower()] = model.name
            at = end
    for tex in sorted(n for n in names if n.endswith(".paa")):
        for need in (tex, tex[:-4] + "_nohq.paa"):
            if not (stage / need.split("\\", 1)[1]).is_file():
                raise SystemExit(f"{names[tex]} names {tex}, but {need} is not in the pack")

    files = {f.name: f for f in sorted(stage.iterdir()) if f.is_file()}
    (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
    if args.compress:
        subprocess.run([str(args.tools), "pbo", "pack", "--compress", str(stage), str(args.out / "AddOns" / ARCHIVE),
                        "--prefix", PREFIX], check=True)
    else:
        write_pbo(args.out / "AddOns" / ARCHIVE, files, PREFIX)
    for meta in ("mod.json", "SOURCE.md"):
        shutil.copyfile(SOURCE / meta, args.out / meta)
    total = sum(f.stat().st_size for f in files.values())
    print(f"@OP_ForestUpgrade: {len(files)} files, {total / 1e6:.1f} MB -> {args.out / 'AddOns' / ARCHIVE}")


if __name__ == "__main__":
    main()
