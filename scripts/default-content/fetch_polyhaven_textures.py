"""Download Poly Haven TEXTURE sets (CC0, https://polyhaven.com/license; public API, no login) into the raw-asset folder,
one sub-folder per asset id: D:\\OpenPoseidonAssets\\polyhaven\\<id>\\ (the development guidelines rule 1g -- raw downloads never go
into the repository; import_ground_pbr.py turns them into the committed GROUND-PBR source). fetch_polyhaven.py does
the same for models (glTF).

    python fetch_polyhaven_textures.py <id> [<id> ...] [--res 2k] [--dest D:\\OpenPoseidonAssets\\polyhaven]

Writes <id>_diff_<res>.jpg, _nor_gl_ (jpg), _rough_ (jpg), _ao_ (jpg) and _disp_ (png, 16-bit where offered), plus
info.json (the asset's name, authors, dimensions).
"""

import argparse
import json
import os
import sys
import urllib.request
from pathlib import Path

API = "https://api.polyhaven.com"
MAPS = {"Diffuse": "jpg", "nor_gl": "jpg", "Rough": "jpg", "AO": "jpg", "Displacement": "png"}


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "OpenPoseidon-asset-fetch/1"})
    with urllib.request.urlopen(req, timeout=180) as r:
        return r.read()


def fetch(asset, res, dest):
    files = json.loads(get(f"{API}/files/{asset}"))
    out = dest / asset
    out.mkdir(parents=True, exist_ok=True)
    n = 0
    for m, ext in MAPS.items():
        entry = files.get(m, {}).get(res, {})
        f = entry.get(ext) or entry.get("jpg") or entry.get("png")
        if not f:
            continue
        path = out / Path(f["url"]).name
        if not (path.exists() and path.stat().st_size > 0):
            path.write_bytes(get(f["url"]))
        n += 1
    (out / "info.json").write_text(json.dumps(json.loads(get(f"{API}/info/{asset}")), indent=1))
    print(f"fetch_polyhaven_textures: {asset} ({res}): {n} maps -> {out}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("assets", nargs="+")
    ap.add_argument("--res", default="2k")
    ap.add_argument("--dest", type=Path, default=Path(os.environ.get("OP_POLYHAVEN_ASSETS",
                                                                     r"D:\OpenPoseidonAssets\polyhaven")))
    args = ap.parse_args()
    for a in args.assets:
        fetch(a, args.res, args.dest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
