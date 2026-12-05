# @OP_FabBuildings: licence

**This folder is NOT covered by OpenPoseidon's GPL-3.0 licence.**

`AddOns/op_fab_buildings.pbo` contains game-ready (compiled) textures made from third-party textures licensed to the
project owner from Fab (https://www.fab.com) under the **Fab Standard License**, governed by the Fab End User License
Agreement (https://www.fab.com/eula). They are included **only as part of OpenPoseidon / CWA-CE** and may be used only
to play OpenPoseidon.

- You may **not extract, export, convert or reuse** these assets, or any part of them, on their own or in any other
  project. The OpenPoseidon tools refuse to unpack this archive (prefix `op_fab_*`).
- You may not redistribute this folder except as part of an unmodified OpenPoseidon distribution.
- Only the compiled archive is in this repository. The source downloads are not, and never will be.

If you want to use these assets yourself, get them from Fab under your own licence.

The textures contain no Bohemia Interactive data: they are laid on the retail textures' UV tiles from measured numbers
(row and course spacing), and their dirt is our own noise (`scripts/default-content/ofp_building_motifs.py`).

## Credits

All assets are by **Quixel Megascans**, from Fab, free listings under the Standard License. Search the listing titles
on fab.com.

| Texture | Listing | Used for |
| --- | --- | --- |
| `fab_brick_pier` | Flaked Painted Brick Wall (vhqkddj) | `data\2_sloup_cihl_n.pac` |
| `fab_brick_ruin`, `fab_brick_ruin_total` | Brick Wall (th4kbhcdy) | `data\zbor_dum_zdivo.pac`, `data\zbor_dum_total_zdivo.pac` |
| `fab_stone_wall` | Rough Stone Wall (uimlcgun) | `data\kameny.pac` |
| `fab_floor_boards` | Old Wooden Floor (tlincdog) | `data\podlaha_prkna_h.pac` |
| `fab_planks_worn` | Worn Wooden Planks (tjtkfjkfw) | `data\prkna_dalsi.pac` |
| `fab_planks_dark` | Painted Wooden Planks (umemaben) | `data\k1_stara_prkna.pac` |
| `fab_boards_rough` | Wood Planks (throbglfw) | `data\drevo_dirkate.pac` |
| `fab_concrete`, `fab_concrete_top` | Dirty Concrete Wall (xevkfgos) | `data\beton_universal.pac`, `data\beton_top.pac` |
| `fab_plaster` | Old Plaster Wall (tijmbbeo) | `data\dum2_patro_stena.pac` |
| `fab_plaster_damaged` | Damaged Brick Wall Plaster (vcvodh0), quilted with Brick Wall Worn (sexkaitb) | `data\omlacena_bocni_zed.pac` |
| `fab_metal_corrugated` | Rusty Corrugated Metal Sheet (vcrhcjq) | `data\c_s_stecha_plech.pac` |
| `fab_roof_clay` | Red Roof Tiles (tfqnfggs) | `data\tasky_p.pac` (laid per roof face in metres, "align": "downslope") |
| `fab_roof_clay_dark` | Red Roof Tiles (tfqnfggs) | `data\tasky_tmavsi.pac`, `data\tasky_tmavsi90.pac`; `fab_roof_clay` also serves `o\hous\strecha_tasky.pac`, `data\tasky_p90.pac` |
| `fab_roof_clay_aged` | Red Roof Tiles (tfrneges) | `data\tasky_hnus.pac`, `data\tasky_hnus90.pac` |
| `fab_roof_slate` | Slate Roof (tbjjcgor) | `data\kostel_strecha.pac`, `data\kostel_t_strecha.pac`, `data\strazni_vez_strecha_.pac` |
| `fab_concrete_stained` | Stained Concrete Wall (vcrhdja) | `o\hous\zalchat_beton.pac` |
| `fab_concrete_rough` | Rough Concrete (pkfgh0) | `o\hous\dumpod_beton.pac` |
| `fab_plaster_wall` | Old Plaster Wall (tijmbbeo) | `o\hous\zidka01.pac` |

The roofs are in the second archive, `AddOns/op_fab_roofs.pbo` (same licence, same terms).
