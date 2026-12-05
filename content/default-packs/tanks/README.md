# @OP_Tanks

Better tank models in the retail tanks' places (owner, 2026-10-31: "i would like to test to replace a stock tank or
plane"). Each keeps the retail vehicle class, its config and every level of the retail model the engine uses for
anything but drawing -- geometry and its mass, fire geometry, memory points, land contact, hit points, the crew's
interior views -- so it drives, fights and takes hits as the retail tank does. Only the visual levels are new, carrying
the retail model's named parts (`otocvez` turret, `otochlaven` gun, `otocvelitele` cupola, `kolol1`..`6` /
`kolop1`..`6` road wheels, `koll1/2` / `kolp1/2` idlers and sprockets) so the retail config turns them; the retail muzzle
flash, crew proxies, flag and lights are kept with them. The gun's memory points (`usti hlavne`, `konec hlavne`,
`osahlavne`) are moved onto the new barrel.

| Retail class | Model | Source data |
| --- | --- | --- |
| `T72` | T-72 (T72M1) | `source/t72` |
| `M60` | M60 (M60 Patton Tank) | `source/m60` |

Built by `scripts/Build-Tanks.ps1`: `scripts/default-content/export_sketchfab_tank.py` (Blender, from the downloaded
glTF) writes `source/<tank>`; `scripts/default-content/generate_tank.py` reads the retail `data3d\<tank>.p3d` from the
game's `DTA\Data3D.pbo` with PoseidonFormats and writes the MLOD. Without `source/` it writes the retail model unchanged,
which is how the copying itself is checked (Z-tank against Z-tank-retail in `scripts/Test-ConquestFeatures.ps1`).

Not yet: the tracks are the model's own links and stay still (the retail tracks scroll their texture, `pasoffset`), the
suspension does not lift them under the wheels (`podkolo`), and the hatches do not open (`poklop_*`). The new model is
real size, 0.35 m longer at each end than the retail one, whose geometry (collision, hits) it keeps.

## Third-party models

This work is based on "T72M1" (https://sketchfab.com/3d-models/t72m1-e5c1edee1c27446c874bde41fa8c7911) by DustyMojito
(https://sketchfab.com/DustyMojito) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/). Modified: cut
into the retail T-72's animated parts, scaled to the T-72's 6.88 m hull, put in the retail model's frame, reduced to six
visual levels, the retail model's other levels added.

This work is based on "M60 Patton Tank" (https://sketchfab.com/3d-models/m60-patton-tank-311239ed8cf44e29a1acd9d6a07fd9c2)
by jesamabin (https://sketchfab.com/jesamabin) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).
Modified: cut into the retail M60's animated parts, its left idler mirrored to the right, scaled to the M60's 0.66 m
road wheels, put in the retail model's frame, reduced to five visual levels, its green paint regraded to olive drab, its
barrel rebuilt round, the retail model's other levels added.
