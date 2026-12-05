# @OP_FabSnow: licence

**This folder is NOT covered by OpenPoseidon's GPL-3.0 licence.**

`AddOns/op_fab_snow.pbo` contains game-ready (compiled) versions of third-party textures and 3D models licensed to
the project owner from Fab (https://www.fab.com) under the **Fab Standard License**, governed by the Fab End User
License Agreement (https://www.fab.com/eula). They are included **only as part of OpenPoseidon / CWA-CE** and may be
used only to play OpenPoseidon.

- You may **not extract, export, convert or reuse** these assets, or any part of them, on their own or in any other
  project. The OpenPoseidon tools refuse to unpack this archive (prefix `op_fab_*`) or export its models
  (`op_licence=fab-standard`).
- You may not redistribute this folder except as part of an unmodified OpenPoseidon distribution.
- The assets may not be used with generative AI.
- Only the compiled archive is in this repository. The source downloads are not, and never will be.

If you want to use these assets yourself, get them from Fab under your own licence.

## Credits

All assets are by **Quixel Megascans**, from Fab, free listings under the Standard License (acquired 2026-11-07).

| Piece | Listing | URL |
| --- | --- | --- |
| `fs_windswept` (snow, base) | Fresh Windswept Snow | https://www.fab.com/listings/6ac5c478-8f2c-47cc-88e1-ac36aac010c8 |
| `fs_fresh` (snow, variant) | Fresh Snow | https://www.fab.com/listings/6b239c80-a0e3-48a4-a9bd-fdbb47ad539e |
| `fs_icy` (snow, icy patches) | Icy Road | https://www.fab.com/listings/2af106f2-8841-4aa8-bb4b-8d77799116a5 |
| `fs_grass` (thin snow, base) | Snow On Grass | https://www.fab.com/listings/c87aa6ac-be54-4307-9b95-34150aeb1db5 |
| `fs_trampled` (thin snow, variant) | Trampled Snow | https://www.fab.com/listings/9fc0937c-dead-4ff8-8879-43c02affa3cf |
| `fs_dirty` (thin snow, variant2) | Dirty Snow | https://www.fab.com/listings/bf92471a-caf2-4661-b899-a7ae96067175 |
| `snowy_rocks` | Snowy Rocks Pile | https://www.fab.com/listings/04274b83-2102-4255-9fca-37117e6a2045 |
| `rocky_snow` | Rocky Snow Pile | https://www.fab.com/listings/0c6bddcc-8949-4e2d-bb42-0fb27c00121d |
| `snow_bank` | Snow Embankment | https://www.fab.com/listings/3d107ff1-74c8-47ae-82b5-c5e9e2146beb |

(Windswept Snowy Stones, https://www.fab.com/listings/3a3c3231-76c5-417e-a133-16851b9be193, was downloaded but its
"2k_ue_mid" archive holds a flat 2 m card, not a model: not used.)

## How it is made

Not reproducible from this repository by design. On the owner's machine, from the downloads in
`D:\OpenPoseidonAssets\fab`:

    python scripts/default-content/convert_fab_snow.py     # -> D:\OpenPoseidonAssets\fab\converted-snow
    .\scripts\Build-FabSnow.ps1 -Rebuild                   # -> content/fab-packs/fab-snow/AddOns/op_fab_snow.pbo

The archive holds DXT PAA textures, binarised ODOL models and two JSON manifests only. In game its `ground_pbr.json`
replaces the CC0 snow set (`snow`) and adds the thin/pressed snow (`snowthin`) of GROUND-PBR-SNOW, and its
`snow_clutter.json` adds the rocks and the bank to the SNOW-ELEMENTS ring. Each surface's displacement (or Bump) is
the parallax height (the development guidelines 1f2).
