# @OP_FabForest: licence

**This folder is NOT covered by OpenPoseidon's GPL-3.0 licence.**

`AddOns/op_fab_forest.pbo` contains game-ready (compiled) versions of third-party 3D models and textures licensed to
the project owner from Fab (https://www.fab.com) under the **Fab Standard License**, governed by the Fab End User
License Agreement (https://www.fab.com/eula). They are included **only as part of OpenPoseidon / CWA-CE** and may be
used only to play OpenPoseidon.

- You may **not extract, export, convert or reuse** these assets, or any part of them, on their own or in any other
  project. The OpenPoseidon tools refuse to unpack this archive (prefix `op_fab_*`) or export its models
  (`op_licence=fab-standard`).
- You may not redistribute this folder except as part of an unmodified OpenPoseidon distribution.
- The assets may not be used with generative AI (the listings are marked "Allows usage with AI: No").
- Only the compiled archive is in this repository. The source downloads are not, and never will be.

If you want to use these assets yourself, get them from Fab under your own licence.

## Credits

All assets are by **Quixel Megascans**, from Fab, free listings under the Standard License (acquired 2026-11-06).

| Piece | Listing | URL |
| --- | --- | --- |
| `moss_small` | Nordic Forest Ledge Moss Small 02 | https://www.fab.com/listings/aa3c1bba-0534-46dc-99a0-1087c027f70f |
| `embankment_a` | Mossy Embankment | https://www.fab.com/listings/dc18ad21-15ab-4966-a052-b4da3ed52fa1 |
| `embankment_b` | Mossy Embankment | https://www.fab.com/listings/65c47533-5367-41d9-bc3b-ea02ea917f78 |
| `ledge_rock` | Nordic Forest Ledge Rock Large | https://www.fab.com/listings/7ecc46cf-6b02-4976-b17d-523d3b61f180 |
| `cliff_outcrop` | Nordic Forest Cliff Large (scaled to a quarter) | https://www.fab.com/listings/3630ed15-8b52-4f4e-a11f-0c0e85ba0b05 |

## How it is made

Not reproducible from this repository by design. On the owner's machine, from the downloads in
`D:\OpenPoseidonAssets\fab`:

    python scripts/default-content/convert_fab_forest.py          # -> D:\OpenPoseidonAssets\fab\converted
    .\scripts\Build-FabForest.ps1 -Rebuild                         # -> content/fab-packs/fab-forest/AddOns/op_fab_forest.pbo

The archive holds binarised ODOL models (`PoseidonTools model convert`, which compiles the owner's intermediate MLOD
and refuses a compiled `op_licence=fab-standard` model) and DXT PAA textures only.
A normal build copies the committed archive into `assets/Mods/@OP_FabForest`. In game it is a ground scatter on the
forest squares (as `@OP_ForestGround` does), opt-in with **`OP_FAB_FOREST=1`**.
