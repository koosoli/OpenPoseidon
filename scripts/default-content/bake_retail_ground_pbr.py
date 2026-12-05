"""OFP-GROUND-PBR: authored-style PBR companions for every RETAIL OFP ground texture, derived from the texture itself
(Bohemia-derived, APL-SA: the output ships only in @OP_RetailHD, built from the owner's own install by
scripts/Build-RetailHDPack.ps1; nothing here is committed as pixels).

    python bake_retail_ground_pbr.py --tools <PoseidonTools.exe> --retail <CWA folder> --spec <retail-ground-pbr.json>
                                     --out <pack stage dir> [--work <temp dir>] [--jobs 6] [--png]

For each world in the spec the terrain's texture list (PoseidonTools terrain textures) names the ground layers; each
is extracted from its island archive (prefix\\name -> Dta\\<prefix>.pbo or AddOns\\<prefix>.pbo), decoded, and gets
two maps beside it, keyed by its retail path (eden\\plpltntn.pac -> ground\\eden_plpltntn_arh.paa / _nohq.paa):

  * HEIGHT by frequency separation (the Materialize idea, BoundingBoxSoftware/Materialize, MIT -- reimplemented,
    no code copied): the luminance is split into difference-of-Gaussian bands at 0.5..8 texels, wrapped (the layers
    tile), and the bands are summed with weights that favour the clod / stone scale; the image's broad shading
    (a darker half of a transition tile) is the lowest band and gets almost no weight, so it does not become a slope.
    Dark is low, as in a photograph lit from above.
  * NORMAL from that height (central differences, wrapped), scaled per texture to one RMS tilt, so a smooth layer
    and a busy one read the same strength; in the terrain's _nohq convention (A = +dh/du, G = -dh/dv, the frame
    TerrainWgpu.cpp's own relief uses).
  * AO: the cavity of the height against its 3- and 8-texel neighbourhood (crevices between clods and stones darken);
    the same cavity, divided by its mean, as an albedo factor in A (x2 in the shader: contrast only, mean 1).
  * ROUGHNESS per texel, from what the texel is (v2, 2026-11-29): dry tops rough -- grass 0.96, bare soil 0.93,
    clods 0.95 -- and only the damp share glossier: dark crevices to 0.72, mud patches 0.84, stones 0.8..0.86.
ARH = R ao, G roughness, B height, A the albedo cavity / 2.
"""

import argparse
import json
import subprocess
import sys
import shutil
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

LUMA = np.array([0.2126, 0.7152, 0.0722], np.float32)


def smooth(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def derive(rgb: np.ndarray):
    """rgb: HxWx3 float sRGB 0..1 -> (arh HxWx4 u8, nohq HxWx4 u8, stats)"""
    h_px, w_px = rgb.shape[:2]
    scale = w_px / 128.0  # retail Everon layers are 128 px per 50 m cell, Nogova's 256
    # DXT blocks: a light smoothing before anything reads gradients
    rgb_s = ndimage.gaussian_filter(rgb, (0.6 * scale, 0.6 * scale, 0), mode="wrap")
    L = rgb_s @ LUMA
    # --- height: weighted difference-of-Gaussian bands (frequency separation)
    sigmas = [0.5, 1.0, 2.0, 4.0, 8.0, 16.0]
    weights = [0.35, 0.8, 1.0, 0.75, 0.4, 0.12]
    blurred = [ndimage.gaussian_filter(L, s * scale, mode="wrap") for s in sigmas]
    hgt = np.zeros_like(L)
    prev = L
    for b, wgt in zip(blurred, weights):
        hgt += wgt * (prev - b)
        prev = b
    sd = max(float(hgt.std()), 1e-4)
    height = np.clip(0.5 + hgt / (5.0 * sd), 0.0, 1.0)  # +-2.5 sd fill the range
    # --- normal: from the FINE bands only (0.5..2 texels: clods, pebbles, tufts). One retail texel is ~0.4 m of
    # ground, so the coarse bands are metre-sized mounds; lit as normals they read as craters and blobs across a
    # whole field (first A/B, 2026-11-28). RMS tilt fixed per texture, so every layer reads the same.
    # v2 (2026-11-29, owner: "the glare makes the ground texture look flat"): ~9 degrees, was ~4. A Reforger ground
    # NHO (dirt_01, soil_2x2_01, crop_field_01, forestconiferous_base) tilts 0.23..0.42 RMS per axis; 0.07 in total
    # left the sun lobe on a plane, a uniform sheen over the photo.
    fine = (L - blurred[0]) * 0.35 + (blurred[0] - blurred[1]) * 0.8 + (blurred[1] - blurred[2]) * 0.5
    hs = ndimage.gaussian_filter(fine, 0.5 * scale, mode="wrap")
    du = (np.roll(hs, -1, 1) - np.roll(hs, 1, 1)) * 0.5
    dv = (np.roll(hs, -1, 0) - np.roll(hs, 1, 0)) * 0.5
    rms = max(float(np.sqrt(np.mean(du * du + dv * dv))), 1e-5)
    k = 0.16 / rms
    n = np.dstack([du * k, -dv * k, np.ones_like(hs)])
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    # --- AO: cavity against the neighbourhood, at the clod (1.5 texel) and the clump (4 texel) scale.
    # v2: was 0.5 x one scale, clipped at 0.7 -- a mean of 0.95, and the shader takes half of it: no cavity at all.
    around = ndimage.gaussian_filter(height, 1.5 * scale, mode="wrap")
    around2 = ndimage.gaussian_filter(height, 4.0 * scale, mode="wrap")
    cavity = np.clip((around - height) * 2.5 + (around2 - height) * 1.2, 0.0, 1.0)
    ao = np.clip(1.0 - 0.65 * cavity, 0.35, 1.0)
    # the same cavity as an ALBEDO factor (ARH alpha, x2 in the shader), divided by its own mean so it only moves
    # contrast: the mips average it to 1 and the distant ground keeps its brightness. 0.63 .. 1.07 of the colour.
    cav_rel = 1.0 + 0.6 * (ao / max(float(ao.mean()), 1e-3) - 1.0)
    # --- roughness: what the texel is, classified on a softer copy so the DXT blocks do not become patches
    rgb_c = ndimage.gaussian_filter(rgb, (1.1 * scale, 1.1 * scale, 0), mode="wrap")
    mx = rgb_c.max(axis=2)
    mn = rgb_c.min(axis=2)
    sat = (mx - mn) / np.maximum(mx, 1e-4)
    lum = rgb_c @ LUMA
    green = smooth(0.0, 0.05, rgb_c[..., 1] - np.maximum(rgb_c[..., 0], rgb_c[..., 2]) * 0.97) * smooth(0.06, 0.18, sat)
    grey = (1.0 - smooth(0.08, 0.2, sat)) * (1.0 - green)
    # mud / wet earth / ruts: darker than its surroundings and of low saturation, not grass. v2: RELATIVE darkness
    # only -- the absolute rule (lum < 0.22) made whole dark layers glossy, and OFP's soil is dark: the v1 mean was
    # 0.85, under the 0.9 floor every other game's ground keeps, so OFP alone glared.
    local = ndimage.gaussian_filter(lum, 6.0 * scale, mode="wrap")
    darker = smooth(0.0, 0.12, (local - lum) / np.maximum(local, 1e-3))
    lowsat = 1.0 - smooth(0.25, 0.45, sat)
    mud = (1.0 - green) * lowsat * darker
    # stones: grey and raised; busy soil (clods): high local variance outside the grass
    raised = smooth(0.5, 0.75, height)
    stone = grey * smooth(0.1, 0.22, lum) * (0.4 + 0.6 * raised)
    var = ndimage.gaussian_filter((L - ndimage.gaussian_filter(L, 1.5 * scale, mode="wrap")) ** 2, 2.0 * scale, mode="wrap")
    busy = smooth(0.0004, 0.003, var) * (1.0 - green)
    bright = smooth(0.55, 0.75, lum)  # white sand, snow, bright concrete: fully rough, as the albedo class had them
    # v2 (Reforger / A3 ground): the dry tops are rough -- dry soil 0.93, clods 0.95, grass 0.96 -- and only what is
    # damp is glossier: the dark crevices (cavity x relative darkness) down to 0.72, broad mud patches to 0.84,
    # smooth stones to 0.8. Per texel, so the lobe lands on the wet hollows and stones, not as one sheen.
    damp = mud * smooth(0.05, 0.35, cavity)
    r = np.full_like(lum, 0.93)
    r = r + 0.02 * busy
    r = r * (1.0 - green) + (0.96 + 0.01 * busy) * green
    r = r * (1.0 - stone) + (0.86 - 0.06 * raised) * stone
    r = r * (1.0 - 0.7 * mud) + 0.84 * 0.7 * mud
    r = r * (1.0 - damp) + 0.72 * damp
    r = r * (1.0 - bright) + 0.97 * bright
    r = np.clip(ndimage.gaussian_filter(r, 0.6 * scale, mode="wrap"), 0.6, 0.98)
    u8 = lambda v: np.clip(v * 255.0 + 0.5, 0, 255).astype(np.uint8)
    arh = np.dstack([u8(ao), u8(r), u8(height), u8(0.5 * cav_rel)])
    enc = lambda v: np.clip((v * 0.5 + 0.5) * 255.0 + 0.5, 0, 255).astype(np.uint8)
    nohq = np.dstack([u8(height), enc(n[..., 1]), enc(n[..., 2]), enc(n[..., 0])])
    return arh, nohq, (float(r.mean()), float(r.min()), float(r.max()), float(np.percentile(r, 10)))


def key_of(name: str) -> str:
    stem = name.replace("/", "\\").lower().rsplit(".", 1)[0]
    return stem.replace("\\", "_")


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    if p.returncode != 0:
        raise RuntimeError(f"{' '.join(map(str, cmd))}: {p.stdout[-400:]} {p.stderr[-400:]}")
    return p.stdout


def world_textures(tools, retail: Path, world, work: Path):
    wrp = retail / world["wrp"]
    if "archive" in world:
        dest = work / ("wrp_" + world["name"])
        run([tools, "pbo", "extract", str(retail / world["archive"]), str(dest), "--filter", Path(world["wrp"]).name])
        found = list(dest.rglob(Path(world["wrp"]).name))
        if not found:
            raise RuntimeError(f"{world['wrp']} not in {world['archive']}")
        wrp = found[0]
    names = []
    for line in run([tools, "terrain", "textures", str(wrp)]).splitlines():
        parts = line.split()
        if len(parts) == 2 and parts[0].isdigit():
            names.append(parts[1].lower())
    return names


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--tools", required=True)
    ap.add_argument("--retail", type=Path, required=True)
    ap.add_argument("--spec", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--work", type=Path)
    ap.add_argument("--jobs", type=int, default=6)
    ap.add_argument("--png", action="store_true", help="also keep the PNGs (review sheets)")
    ap.add_argument("--only", default="", help="comma-separated world names (testing)")
    a = ap.parse_args()
    spec = json.loads(a.spec.read_text(encoding="utf-8"))
    work = Path(tempfile.mkdtemp(prefix="ogp_", dir=a.work)) if a.work else Path(tempfile.mkdtemp(prefix="ogp_"))
    out = a.out / "ground"
    out.mkdir(parents=True, exist_ok=True)
    try:
        wanted = {}
        only = {w for w in a.only.split(",") if w}
        for world in spec["worlds"]:
            if only and world["name"] not in only:
                continue
            for name in world_textures(a.tools, a.retail, world, work):
                prefix = name.split("\\", 1)[0]
                if "\\" not in name or prefix in spec.get("skipPrefixes", []):
                    continue
                wanted.setdefault(prefix, set()).add(name)
        jobs = []
        seen = set()
        for prefix, names in sorted(wanted.items()):
            archive = None
            for sub in ("Dta", "AddOns"):
                for f in (a.retail / sub).glob("*.pbo"):
                    if f.stem.lower() == prefix:
                        archive = f
            if archive is None:
                raise RuntimeError(f"no archive for prefix {prefix}")
            dest = work / prefix
            run([a.tools, "pbo", "extract", str(archive), str(dest), "--filter", ".pa"])
            files = {}
            for f in dest.rglob("*.pa?"):
                files[f.relative_to(dest).as_posix().lower().rsplit(".", 1)[0]] = f
            for name in sorted(names):
                stem = name.split("\\", 1)[1].replace("\\", "/").rsplit(".", 1)[0]
                if stem not in files:
                    print(f"  missing in {archive.name}: {name}", file=sys.stderr)
                    continue
                if key_of(name) not in seen:  # eden\tn.paa and eden\tn.pac are one layer
                    seen.add(key_of(name))
                    jobs.append((name, files[stem]))

        def one(job):
            name, src = job
            key = key_of(name)
            png = work / "png" / f"{key}.png"
            png.parent.mkdir(exist_ok=True)
            run([a.tools, "image", "convert", str(src), str(png)])
            with Image.open(png) as im:
                rgb = np.asarray(im.convert("RGB"), np.float32) / 255.0
            arh, nohq, st = derive(rgb)
            res = []
            for suffix, img in (("arh", arh), ("nohq", nohq)):
                p = work / "png" / f"{key}_{suffix}.png"
                Image.fromarray(img).save(p)
                run([a.tools, "image", "convert", str(p), str(out / f"{key}_{suffix}.paa"), "--format", "DXT5"])
                res.append(p)
            if a.png:
                keep = a.out / "png"
                keep.mkdir(exist_ok=True)
                for p in [png] + res:
                    shutil.copy2(p, keep / p.name)
            for p in [png] + res:
                p.unlink()
            return name, st

        stats = []
        with ThreadPoolExecutor(max(1, a.jobs)) as pool:
            for name, st in pool.map(one, jobs):
                stats.append((name, st))
        means = np.array([s[1][0] for s in stats]) if stats else np.zeros(1)
        print(f"OFP-GROUND-PBR: {len(stats)} retail ground layers -> {out} "
              f"(roughness mean {means.mean():.3f}, layers {means.min():.3f}..{means.max():.3f})")
        (out / "index.json").write_text(json.dumps({"api": 1, "layers": sorted(key_of(n) for n, _ in stats)}, indent=0),
                                        encoding="utf-8")
    finally:
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
