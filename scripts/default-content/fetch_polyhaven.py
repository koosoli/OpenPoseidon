"""Download Poly Haven models (CC0, https://polyhaven.com/license; public API, no login) as glTF into the raw-asset
folder, one sub-folder per asset id: D:\\OpenPoseidonAssets\\polyhaven\\<id>\\ (the development guidelines rule 1g -- raw downloads
never go into the repository; convert_forest_ground.py turns them into the committed source).

    python fetch_polyhaven.py <id> [<id> ...] [--res 1k|2k|4k] [--dest D:\\OpenPoseidonAssets\\polyhaven]

Writes the .gltf, its .bin and textures as the API lists them, plus info.json (the asset's name, authors, dimensions).
"""

import argparse
import json
import os
import sys
import urllib.request
from pathlib import Path

API = "https://api.polyhaven.com"


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "OpenPoseidon-asset-fetch/1"})
    with urllib.request.urlopen(req, timeout=120) as r:
        return r.read()


def fetch(asset, res, dest, maps=()):
    files = json.loads(get(f"{API}/files/{asset}"))
    gltf = files["gltf"][res]["gltf"]
    out = dest / asset
    out.mkdir(parents=True, exist_ok=True)
    jobs = [(gltf["url"], out / Path(gltf["url"]).name)]
    jobs += [(v["url"], out / rel) for rel, v in gltf["include"].items()]
    # maps the glTF does not reference (a plant's Alpha, a sapling's twig_alpha): jpg into textures/
    for m in maps:
        if m in files and res in files[m] and "jpg" in files[m][res]:
            url = files[m][res]["jpg"]["url"]
            jobs.append((url, out / "textures" / Path(url).name))
    for url, path in jobs:
        if path.exists() and path.stat().st_size > 0:
            continue
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(get(url))
    (out / "info.json").write_text(json.dumps(json.loads(get(f"{API}/info/{asset}")), indent=1))
    print(f"fetch_polyhaven: {asset} ({res}): {len(jobs)} files -> {out}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("assets", nargs="+")
    ap.add_argument("--res", default="1k")
    ap.add_argument("--maps", nargs="*", default=[], help="extra texture maps (e.g. Alpha twig_alpha), as jpg")
    ap.add_argument("--dest", type=Path, default=Path(os.environ.get("OP_POLYHAVEN_ASSETS",
                                                                     r"D:\OpenPoseidonAssets\polyhaven")))
    args = ap.parse_args()
    for a in args.assets:
        fetch(a, args.res, args.dest, args.maps)
    return 0


if __name__ == "__main__":
    sys.exit(main())
