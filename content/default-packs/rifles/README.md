# @OP_Rifles

Better rifle models in the retail rifles' places (owner, 2026-10-31: "can we replace the standard riffle in ofp with a
better one ... maybe right mouse click will use the real guns 3d iron sight"). Each keeps the retail weapon class, its
ballistics and ammunition; only the model changes, and the weapon aims through the model's own iron sights (the engine's
3D sights: `optics3D`, from the memory point `eye` behind the rear sight) instead of the retail 2D overlay.

| Retail class | Model | Source data |
| --- | --- | --- |
| `M16` | M16A2 | `source/m16a2` |
| `AK47` | AK-47 | `source/ak47` |

Built by `scripts/Build-Rifles.ps1`: `scripts/default-content/export_sketchfab_rifle.py` (Blender, from the downloaded
GLB) writes `source/<rifle>`; `scripts/default-content/generate_rifle.py` makes the model (the retail model's frame, its
memory points, its muzzle flash, a first-person level with every triangle and four distance levels) and `config.cpp`.

## Third-party models

This work is based on "M16 gun" (https://sketchfab.com/3d-models/m16-gun-b0b838d9d187481f96bd9b60869220e3) by hwa021216
(https://sketchfab.com/hwa021216) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/). Modified:
turned muzzle forward, scaled to the M16A2's 1006 mm, put in the retail M16's frame, reduced to four distance levels,
memory points and the retail muzzle flash added. (It replaced "M16 A2 Rifle" by DoubleyouW, 23.6k triangles, which the
owner found too coarse: this one has 87.5k.)

This work is based on "Ak 47  (FREE MODEL)" (https://sketchfab.com/3d-models/ak-47-free-model-5fb2facca2a146beb1d1c9fa35b6a8ae)
by javadbayat (https://sketchfab.com/javadbayat) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).
Modified: the sling and a loose cartridge left out, turned muzzle forward, scaled to the AK-47's 880 mm, put in the retail
AK47's frame (data3dk_47_proxy.p3d), its steel's metalness baked into the colour (the engine draws no PBR), reduced
to four distance levels, memory points and the retail muzzle flash added.
