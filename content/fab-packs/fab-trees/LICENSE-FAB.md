# @OP_FabTrees: licence

**This folder is NOT covered by OpenPoseidon's GPL-3.0 licence.**

`AddOns/op_fab_trees.pbo` contains game-ready (compiled) trees whose form -- trunk and limbs, and where and how each
twig hangs, and the outline of its leaves -- is taken from third-party 3D models licensed to the project owner from
Fab (https://www.fab.com) under the **Fab Standard License**, governed by the Fab End User License Agreement
(https://www.fab.com/eula). Their colours, bark and leaf texture are OpenPoseidon's own. They are included **only as
part of OpenPoseidon / CWA-CE** and may be used only to play OpenPoseidon.

- You may **not extract, export, convert or reuse** these trees, or any part of them, on their own or in any other
  project. The OpenPoseidon tools refuse to unpack this archive (prefix `op_fab_*`) or export its models
  (`op_licence=fab-standard`).
- You may not redistribute this folder except as part of an unmodified OpenPoseidon distribution.
- The source models may not be used with generative AI (the listings are marked "Allows usage with AI: No"). The
  conversion is a fixed geometric one (`scripts/default-content/convert_fab_trees.py`); nothing generative is involved.
- Only the compiled archive is in this repository. The source downloads and the converter's output are not, and
  never will be.

If you want to use these trees yourself, get them from Fab under your own licence.

## Credits

All source models are by **Quixel Megaplants**, from Fab, free listings under the Standard License (acquired
2026-11-06).

| Species | Replaces (stock) | Listing | URL |
| --- | --- | --- | --- |
| beech | `str buk`, `str habr` | Megaplants: European Beech | https://www.fab.com/listings/cefe5722-9c31-4aa2-9ee2-e5426610d5e6 |
| maple | `str javor`, `str lipa` | Megaplants: Norway Maple Forest | https://www.fab.com/listings/e789ad04-cf79-4973-adb0-85c794d77144 |
| aspen | `str osika`, `str_topol`, `str_topol2` | Megaplants: European Aspen | https://www.fab.com/listings/ffa90e1a-e420-43d6-ade3-daa4bc189a0a |
| birch | `str briza`, `str_briza_kriva`, `str_briza_rovna` | Megaplants: Silver Birch | https://www.fab.com/listings/94262633-61ed-4f4b-993e-dbc24af3e6ba |
| oak | `str dub`, `str dub jiny`, `str kastan` | Megaplants: English Oak | https://www.fab.com/listings/83642c38-7661-4df1-8629-0422e1898d26 |
| willow | `str vrba` | Megaplants: Goat Willow | https://www.fab.com/listings/7186b73d-7bca-4095-b195-15f050262c64 |
| pine | `str borovice`, `str borovice horska` | Megaplants: Baltic Pine | https://www.fab.com/listings/a2b04e81-5075-479f-a9d2-4940022f330a |

The Black Alder (https://www.fab.com/listings/9257b627-e37a-4112-82c7-4a99c1a8aec6) and the Common Hazel
(https://www.fab.com/listings/27ded0d2-8bb2-4e44-a795-3a35725af218) are converted but not assigned to a stock tree, so
the archive holds neither. A species whose conversion fails is left out of the archive; `trees-report.json` beside it lists
what the archive holds.

## How it is made

Not reproducible from this repository by design. On the owner's machine, from the downloads in
`D:\OpenPoseidonAssets\fab`:

    python scripts/default-content/convert_fab_trees.py --assets D:\OpenPoseidonAssets\fab --out D:\OpenPoseidonAssets\fab\converted\trees
    .\scripts\Build-FabTrees.ps1 -Rebuild -Tools <PoseidonTools.exe>    # -> content/fab-packs/fab-trees/AddOns/op_fab_trees.pbo

The converter reads each tree's wind skeleton (trunk and limbs, radii measured from the trunk mesh) and its twig
placements, and draws one twig card per species with OpenPoseidon's procedural leaf; PoseidonTools' tree generator
(`tree generate --skeleton`) meshes them with its own LODs, wind and seasons, stamps `op_licence=fab-standard`, and
the builder compiles every model to ODOL and packs the PBO. A normal build copies the committed archive into
`assets/Mods/@OP_FabTrees`. In game the trees replace the stock ones when **`OP_FAB_TREES=1`** is set.
