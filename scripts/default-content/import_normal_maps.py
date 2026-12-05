"""A Sketchfab model's normal maps into its exported source folder (owner, 2026-11-02: "normals should always be used if
they are available"). The exporters (export_sketchfab_tank.py, export_sketchfab_rifle.py) wrote each material's base
colour only; this reads the same download's glTF, finds each exported texture's material by name (meta.json) and writes
its normal map beside it as <name>_nohq.png -- the engine binds X_nohq.paa as X.paa's normal map (EngineWgpu legacy
enhancement) -- in the engine's layout, as export_sketchfab_plane.py does: G = y (DirectX's, down), B = z, A = x. The
meshes and their UVs are untouched. meta.json's textures get "normal": true where one was written.

  python import_normal_maps.py <source dir with meta.json> <the download: scene.gltf, its folder, or the .zip>
"""

import io
import json
import sys
import zipfile
from pathlib import Path

import numpy as np
from PIL import Image


# At most 2048 a side: a 4096 normal map as DXT5 (21 MB) does not load ("Wgpu: texture ...t72_3_nohq.paa has no
# uploadable image ... draws on the white fallback", 2026-11-02), and a white normal map lights the part wrong
MAX_SIZE = 2048


def open_gltf(path):
    """The glTF's JSON and a reader for the files beside it."""
    p = Path(path)
    if p.suffix.lower() == ".zip":
        z = zipfile.ZipFile(p)
        name = next(n for n in z.namelist() if n.endswith(".gltf"))
        base = name.rsplit("/", 1)[0] + "/" if "/" in name else ""
        return json.loads(z.read(name)), lambda uri: z.read(base + uri)
    if p.is_dir():
        p = p / "scene.gltf"
    return json.loads(p.read_text(encoding="utf-8")), lambda uri: (p.parent / uri).read_bytes()


def main():
    source, download = Path(sys.argv[1]), sys.argv[2]
    gltf, read = open_gltf(download)
    meta = json.loads((source / "meta.json").read_text(encoding="utf-8"))
    by_name = {m.get("name", ""): m for m in gltf.get("materials", [])}
    written = 0
    for t in meta["textures"]:
        # (Blender suffixes a repeated material name: "Hull.001")
        m = by_name.get(t.get("material", "")) or by_name.get(t.get("material", "").rsplit(".", 1)[0])
        if not m or "normalTexture" not in m:
            t.pop("normal", None)
            continue
        uri = gltf["images"][gltf["textures"][m["normalTexture"]["index"]]["source"]]["uri"]
        img = Image.open(io.BytesIO(read(uri.replace("%20", " ")))).convert("RGB")
        if max(img.size) > MAX_SIZE:
            img = img.resize((min(img.size[0], MAX_SIZE), min(img.size[1], MAX_SIZE)), Image.LANCZOS)
        px = np.asarray(img, dtype=np.uint8)
        nohq = np.zeros(px.shape[:2] + (4,), np.uint8)
        nohq[..., 1] = 255 - px[..., 1]  # (glTF's y up -> DirectX's down)
        nohq[..., 2] = px[..., 2]
        nohq[..., 3] = px[..., 0]
        Image.fromarray(nohq).save(source / f"{t['name']}_nohq.png")
        t["normal"] = True
        written += 1
        print(f"  {t['name']}_nohq.png: {t['material']}'s {uri} ({px.shape[1]}x{px.shape[0]})")
    (source / "meta.json").write_text(json.dumps(meta, indent=1), encoding="utf-8", newline="\n")
    print(f"{written} normal map(s) for {source.name}")


if __name__ == "__main__":
    main()
