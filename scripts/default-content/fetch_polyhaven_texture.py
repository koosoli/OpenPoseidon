"""Download a Poly Haven (CC0) texture set's 2K maps into D:\\OpenPoseidonAssets\\polyhaven\\<asset>\\ (never committed).

Usage: python scripts/default-content/fetch_polyhaven_texture.py <asset> [<asset> ...] [--root D:\\OpenPoseidonAssets\\polyhaven]

Writes <asset>_{diff,nor_gl,rough,ao,disp}_2k.png and info.json (the API's asset record: name, authors, licence
is CC0 for every Poly Haven asset), the layout import_ground_pbr.py and import_object_pbr.py read.
"""

import argparse
import json
import urllib.request
from pathlib import Path

UA = {"User-Agent": "asset-fetch"}
MAPS = {"Diffuse": "diff", "nor_gl": "nor_gl", "Rough": "rough", "AO": "ao", "Displacement": "disp"}


def get(url: str) -> bytes:
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=120) as r:
        return r.read()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("assets", nargs="+")
    ap.add_argument("--root", type=Path, default=Path(r"D:\OpenPoseidonAssets\polyhaven"))
    ap.add_argument("--res", default="2k")
    a = ap.parse_args()
    for asset in a.assets:
        out = a.root / asset
        out.mkdir(parents=True, exist_ok=True)
        files = json.loads(get(f"https://api.polyhaven.com/files/{asset}"))
        info = json.loads(get(f"https://api.polyhaven.com/info/{asset}"))
        (out / "info.json").write_text(json.dumps(info, indent=1))
        for key, short in MAPS.items():
            if key not in files:
                print(f"{asset}: no {key}")
                continue
            url = files[key][a.res]["png"]["url"]
            dst = out / f"{asset}_{short}_{a.res}.png"
            if not dst.exists():
                dst.write_bytes(get(url))
        print(f"{asset}: {sorted(p.name for p in out.iterdir())}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
