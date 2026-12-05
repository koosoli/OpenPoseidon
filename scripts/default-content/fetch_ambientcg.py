"""Download ambientCG materials (CC0, https://docs.ambientcg.com/license/; public, no login) into the raw-asset folder,
one sub-folder per asset id: D:\\OpenPoseidonAssets\\ambientcg\\<id>\\ (the development guidelines rule 1g -- raw downloads never go into
the repository; convert_undergrowth.py turns them into the committed source).

    python fetch_ambientcg.py <id> [<id> ...] [--res 1K|2K|4K] [--dest D:\\OpenPoseidonAssets\\ambientcg]

Unpacks the asset's <id>_<res>-JPG.zip (Color, NormalGL, Opacity, Roughness ...) and writes info.json (name, URL, licence).
"""

import argparse
import io
import json
import os
import sys
import urllib.request
import zipfile
from pathlib import Path


def get(url):
    req = urllib.request.Request(url, headers={"User-Agent": "OpenPoseidon-asset-fetch/1"})
    with urllib.request.urlopen(req, timeout=180) as r:
        return r.read()


def fetch(asset, res, dest):
    out = dest / asset
    out.mkdir(parents=True, exist_ok=True)
    if not any(out.glob(f"{asset}_{res}-JPG_Color.jpg")):
        data = get(f"https://ambientcg.com/get?file={asset}_{res}-JPG.zip")
        with zipfile.ZipFile(io.BytesIO(data)) as z:
            for name in z.namelist():
                if name.lower().endswith((".jpg", ".png")) and "/" not in name:
                    (out / name).write_bytes(z.read(name))
    (out / "info.json").write_text(json.dumps({"id": asset, "url": f"https://ambientcg.com/view?id={asset}",
                                               "licence": "CC0 1.0 (https://docs.ambientcg.com/license/)",
                                               "author": "Lennart Demes (ambientCG)"}, indent=1))
    print(f"fetch_ambientcg: {asset} ({res}) -> {out}: {sorted(p.name for p in out.glob('*.jpg'))}")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("assets", nargs="+")
    ap.add_argument("--res", default="2K")
    ap.add_argument("--dest", type=Path, default=Path(os.environ.get("OP_AMBIENTCG_ASSETS",
                                                                     r"D:\OpenPoseidonAssets\ambientcg")))
    args = ap.parse_args()
    for a in args.assets:
        fetch(a, args.res, args.dest)
    return 0


if __name__ == "__main__":
    sys.exit(main())
