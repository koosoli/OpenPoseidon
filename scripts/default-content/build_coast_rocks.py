"""Build the @OP_CoastRocks default content pack: Poly Haven's CC0 shore-rock scans (boulders, stone beds, outcrops,
shelves and a reef) for the coast (owner, 2026-11-07: "add some rocks into the ocean and beach"), from the committed
source in content/default-packs/coast-rocks/source (convert_coast_rocks.py's output).

The models are built as the forest ground's are (build_forest_ground.py: three visual levels, the scan's normal map as
_nohq, a collision box on the solid pieces, the colour calibrated in linear light); the placement is the engine's
(Landscape::PlaceCoastRocks, CoastRocks.cpp), by the terrain's height over the sea, its slope and its surface, from
coast_rocks.json: every piece's zones (sea, surf, beach, outcrop; satellite = round an anchor), weight, scale, sink
(share of its height under the ground) and tilt (0 upright .. 1 on the slope), and how many satellites it brings.

Opt-in until the owner has seen it: OP_COAST_ROCKS=1.

    python build_coast_rocks.py --tools <PoseidonTools.exe> --out <dist>/assets/Mods/@OP_CoastRocks
"""

import argparse
import json
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np
from PIL import Image

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import build_forest_ground as bfg  # noqa: E402

SOURCE = ROOT / "content/default-packs/coast-rocks"
PREFIX = "op_coast_rocks"
OPTIN = "OP_COAST_ROCKS"
# target mean linear luminance of the texels a rock uses: a touch lighter than the forest's mossy rock (0.024), as
# weathered shore granite is, and still darker than the beach sand it lies on
ALBEDO = 0.045
SATURATION = 0.75
# piece -> its anchor entry (zones, weight, scale, sink, tilt, satellites) and its satellite entry (scale, sink), or None
PLACEMENT = {
    "boulder_01": (dict(zones=["sea", "surf", "beach"], weight=3.0, scale=[0.6, 1.7], sink=[0.1, 0.3], tilt=0.4,
                        cluster=[1, 4]), dict(scale=[0.2, 0.55], sink=[0.1, 0.3], tilt=0.5, weight=3.0)),
    "boulder_05": (dict(zones=["sea", "surf", "beach", "outcrop"], weight=3.0, scale=[0.5, 1.2], sink=[0.1, 0.3],
                        tilt=0.5, cluster=[1, 3]), dict(scale=[0.15, 0.4], sink=[0.1, 0.3], tilt=0.5, weight=2.0)),
    "stones_01": (dict(zones=["surf", "beach"], weight=2.0, scale=[0.8, 1.3], sink=[0.0, 0.05], tilt=0.9),
                  dict(scale=[0.5, 0.9], sink=[0.0, 0.05], tilt=0.9, weight=2.0)),
    "outcrop_02": (dict(zones=["outcrop", "sea"], weight=1.5, scale=[0.6, 1.2], sink=[0.05, 0.2], tilt=0.7,
                        cluster=[2, 5]), None),
    "outcrop_03": (dict(zones=["outcrop", "sea"], weight=1.5, scale=[0.6, 1.2], sink=[0.05, 0.2], tilt=0.7,
                        cluster=[2, 5]), None),
    "shelf_04": (dict(zones=["outcrop", "surf"], weight=1.0, scale=[0.6, 1.1], sink=[0.1, 0.3], tilt=0.9,
                      cluster=[1, 3]), None),
    "reef_03": (dict(zones=["sea", "outcrop"], weight=0.25, scale=[0.5, 0.9], sink=[0.3, 0.5], tilt=0.8,
                     cluster=[2, 4]), None),
}


GROUND_PBR = ROOT / "content/default-packs/visual/source/ground-pbr"
SNOW_ALBEDO = 0.55  # the drifts' snow, linear: below the terrain snow's, as the scene is exposed for it


def drift_mesh(seed, length, width, height, texture, res):
    """A snow drift (ours, generated): an elongated mound on an elliptical footprint, steeper on its lee side
    (+z), with a little wind-carved roughness, as one visual level. Grid triangles, the snow texture tiled at 2 m."""
    rng = np.random.default_rng(seed)
    nx, nz = (24, 12) if res < 1.0 else (12, 6) if res < 4.0 else (6, 4)
    xs = np.linspace(-length / 2, length / 2, nx + 1)
    zs = np.linspace(-width / 2, width / 2, nz + 1)
    X, Z = np.meshgrid(xs, zs, indexing="ij")
    phase = rng.uniform(0, 6.28, 3)
    r2 = (2 * X / length) ** 2 + (2 * Z / width) ** 2
    lee = np.where(Z > 0, 1.0 + 0.6 * (2 * Z / width), 1.0)  # (steeper toward the lee edge)
    H = height * np.clip(1 - r2 * lee, 0, None) ** 1.3
    H *= 1 + 0.12 * np.sin(X * 3.1 + phase[0]) * np.sin(Z * 2.3 + phase[1]) + 0.06 * np.sin(X * 7.7 + phase[2])
    P = np.stack([X, H, Z], -1)
    # normals of the height field (y up), per vertex
    gx = np.gradient(H, xs, axis=0)
    gz = np.gradient(H, zs, axis=1)
    N = np.stack([-gx, np.ones_like(H), -gz], -1)
    N /= np.linalg.norm(N, axis=-1, keepdims=True)
    pos, nrm, uv = [], [], []
    for i in range(nx):
        for j in range(nz):
            a, b, c, d = (i, j), (i + 1, j), (i + 1, j + 1), (i, j + 1)
            for tri in ((a, c, b), (a, d, c)):  # (outward: cross(b - a, c - a) points up)
                for v in tri:
                    pos.append(P[v])
                    nrm.append(-N[v])  # (inward, as PoseidonFormats reads)
                    uv.append([P[v][0] / 2.0, P[v][2] / 2.0])
    pos, nrm, uv = np.array(pos), np.array(nrm), np.array(uv)
    n = len(pos)
    return dict(res=res, pos=pos, nrm=nrm, uv=uv, vflags=np.zeros(n, np.uint32), faces=np.arange(n).reshape(-1, 3),
                fmat=np.zeros(n // 3, np.int64), fflags=np.zeros(n // 3, np.uint32), textures=[texture], sels={},
                props=[])


def snow_elements(stage, tools, tmp):
    """SNOW-ELEMENTS (TerrainWgpuSnowClutter.cpp, WGR_SNOW_ELEMENTS=1): snow drifts (generated, the GROUND-PBR snow
    photograph as their texture) and snow_clutter.json: this pack's boulders and stone beds and the forest ground's
    procedural bushes on open ground, each with its lee drift, and drifts along the lee walls of buildings."""
    nohq = np.asarray(Image.open(GROUND_PBR / "snow_crust_nohq.png").convert("RGBA"), np.uint8)
    gl = np.dstack([nohq[..., 3], 255 - nohq[..., 1], nohq[..., 2]])  # back to OpenGL (x, y up, z)
    Image.fromarray(gl).save(Path(tmp) / "snow_drift_src_normal.png")
    bfg.write_texture("snow_drift", GROUND_PBR / "snow_crust_co.jpg", stage, tools, tmp, SNOW_ALBEDO,
                      normal=Path(tmp) / "snow_drift_src_normal.png", saturation=0.6)
    tex = f"{PREFIX}\\snow_drift.paa"
    drifts = []
    for i, (length, width, height) in enumerate([(3.0, 1.6, 0.45), (3.4, 1.4, 0.35), (2.6, 1.8, 0.55)]):
        lods = [drift_mesh(9000 + i, length, width, height, tex, res) for res in bfg.LOD_RES]
        (stage / f"snow_drift_{i}.p3d").write_bytes(bfg.mlod(lods))
        drifts.append(dict(model=f"{PREFIX}\\snow_drift_{i}.p3d", length=length, scale=[0.85, 1.2], sink=0.04))
        print(f"  snow_drift_{i}: {' / '.join(str(len(l['faces'])) for l in lods)} tris, {length} x {width} x {height} m")
    m = lambda k: f"{PREFIX}\\{k}.p3d"  # noqa: E731
    pieces = [dict(model=m("boulder_01"), weight=3.0, scale=[0.35, 1.1], sink=0.2, tilt=0.4, drift=0.8),
              dict(model=m("boulder_05"), weight=2.0, scale=[0.25, 0.6], sink=0.2, tilt=0.5, drift=0.8),
              dict(model=m("stones_01"), weight=1.5, scale=[0.5, 0.9], sink=0.03, tilt=0.9, drift=0.2)]
    # low shrubs: the forest ground's procedural bushes (@OP_ForestGround, CC0 photo textures)
    pieces += [dict(model=f"op_forest_ground\\bush_{i}.p3d", weight=1.0, scale=[0.6, 1.0], sink=0.0, tilt=0.15,
                    drift=0.6) for i in range(4)]
    manifest = json.dumps({"api": 1, "pieces": pieces, "drifts": drifts}, indent=1)
    json.loads(manifest)
    (stage / "snow_clutter.json").write_text(manifest)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--tools", required=True, type=Path)
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--binarise", action="store_true")
    args = ap.parse_args()
    src = SOURCE / "source"
    spec = json.loads((src / "pieces.json").read_text(encoding="utf-8"))
    archive = PREFIX + ".pbo"
    with tempfile.TemporaryDirectory() as tmp:
        stage = Path(tmp) / "stage"
        stage.mkdir()
        arrs = {key: np.load(src / p["mesh"]) for key, p in spec["pieces"].items()}
        by_texture = {}
        for key, p in spec["pieces"].items():
            by_texture.setdefault(p["texture"], []).append(key)
        print(f"{PREFIX}: textures")
        for tex, keys in by_texture.items():
            colour = src / "textures" / f"{tex}.jpg"
            bfg.write_texture(tex, colour, stage, args.tools, tmp, ALBEDO,
                              mask=bfg.uv_mask([arrs[k]["uv0"] for k in keys], Image.open(colour).size),
                              normal=src / "textures" / f"{tex}_normal.jpg", saturation=SATURATION)
        print(f"{PREFIX}: pieces")
        entries = []
        for key, p in spec["pieces"].items():
            if key not in PLACEMENT:
                continue
            texture = f"{PREFIX}\\{p['texture']}.paa"
            lods = [bfg.piece_lod(arrs[key], k, p["scale"], res, texture) for k, res in enumerate(bfg.LOD_RES)]
            # OBJECT-POM (the development guidelines 1f2): parallax from the height in the normal map's R (integrated from the scan's
            # normal map: the Poly Haven glTF downloads carry no displacement)
            for lod in lods:
                lod["props"] = list(lod["props"]) + [("objectpom", "1")]
            if p["solid"]:
                lods.append(bfg.box_geometry(lods[0]["pos"]))
            (stage / f"{key}.p3d").write_bytes(bfg.mlod(lods))
            model = f"{PREFIX}\\{key}.p3d"
            anchor, satellite = PLACEMENT[key]
            entries.append(dict(model=model, **anchor))
            if satellite:
                entries.append(dict(model=model, zones=["satellite"], **satellite))
            size = lods[0]["pos"].max(0) - lods[0]["pos"].min(0)
            print(f"  {key}: {' / '.join(str(len(l['faces'])) for l in lods[:3])} tris, {np.round(size, 2)} m, "
                  f"collision {p['solid']}")
        manifest = json.dumps({"api": 1, "optin": OPTIN, "pieces": entries}, indent=1)
        json.loads(manifest)
        (stage / "coast_rocks.json").write_text(manifest)
        snow_elements(stage, args.tools, tmp)
        if args.binarise:
            bfg.binarise(stage, args.tools)
        (args.out / "AddOns").mkdir(parents=True, exist_ok=True)
        subprocess.run([str(args.tools), "pbo", "pack", str(stage), str(args.out / "AddOns" / archive), "--prefix",
                        PREFIX], check=True, stdout=subprocess.DEVNULL)
    (args.out / "mod.json").write_bytes((SOURCE / "mod.json").read_bytes())
    size = (args.out / "AddOns" / archive).stat().st_size
    print(f"{PREFIX}: {len(entries)} entries, {size / 1e6:.1f} MB -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
