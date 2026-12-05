# @OP_ForestUpgrade -- sources

Built by `scripts/default-content/build_forest_upgrade.py` (Windows: `scripts/Build-ForestUpgrade.ps1`; the CI
workflow `forest-pack-windows.yml` builds it the same way).

- **Models (default since 2026-11-05):** PoseidonTools `tree generate` (PTREE-001), whose growth model is a C++
  port of dgreenheck/ez-tree (MIT), one tree per stock tree model listed in `PTREE_SPECIES` (42 of them: every
  broadleaf and conifer of CWA Remastered's `Data3D`).
  - Presets: ez-tree's (MIT), and our own in `presets/` (`scots_pine.json`, `stone_pine.json`, written for this
    pack on 2026-11-05 in ez-tree's JSON format).
  - Leaf sheets: ez-tree's (`content/default-packs/visual/third-party/ez-tree`, MIT); the single leaves of the
    near LOD are drawn by TreeCommand itself.
- **Models (`--generator python`, the earlier route):** `scripts/default-content/generate_trees.py`, which grows
  branching trees per stock `str*` model.
  - Its growth structure is a port of SamG-Coder/BakedVoxelLighting `src/plant-growth.js` (MIT), as recorded in
    that script.
  - Its leaf-and-twig cards are our own Blender renders (`scripts/default-content/blender_leaf_cards.py`, in
    `content/default-packs/visual/tree-cards`).
- **Bark:** `content/default-packs/visual/tree-bark` (BakedVoxelLighting `public/textures`, MIT, see the
  `SOURCE.md` there).
- **Textures:** encoded by PoseidonTools (or, on the Python route, `scripts/default-content/paa_dxt5.py`, our own
  DXT5 writer); identical ones are stored once (`dedupe_textures`).

No content of another game. The trees replace only the look: each model keeps the stock behaviour class
through its own geometry, fire and view LODs. The replacements are listed in the pack's own
`op_forest_upgrade\models.json`, which `ModelCache` reads after the visual pack's manifest. Every entry names
`"optin": "OP_TREES"`; since 2026-11-05 the generated trees are on while the variable is unset, and
`OP_TREES=0` keeps the stock trees.
