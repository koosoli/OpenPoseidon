# @OP_ForestTrees -- OFP's forest blocks rebuilt from generated trees (FOREST-TREES)

Everon's forest is not single trees: it is 6,273 placements of three block models (`les ctverec pruchozi_t1`,
`_t2`, `les trojuhelnik pruchozi`), each one model of ~40 trunks under a few crown cards; Malden's is 1,424
placements of `les_su_ctver_pruhozi_t1`, `_t2` and `les_su_trojuhelnik`. This pack rebuilds each block's visual
LODs with a generated tree standing on every trunk of the block's Geometry LOD (`PoseidonTools tree forest-block`,
`engine/Poseidon/Asset/Formats/Procedural/ForestBlock.cpp`). The block's Geometry, Paths, View and Fire Geometry
LODs are copied unchanged, so collisions, AI sight and bullets behave as with the stock forest.

Species: spruce (three forest-grown heights), Scots pine, beech (two heights) and birch. Everon's squares are
spruce with beech in stands and some pine and birch; its triangles (the forest edges) carry more birch; Malden's
dry forest is pine and beech with some birch. Species grow in stands (`--cluster`), not salt and pepper.

Built by `scripts/default-content/build_forest_trees.py` (Windows: `scripts/Build-ForestTrees.ps1`). The stock
blocks are read from the game's own `DTA\Data3D.pbo` at build time; nothing of the retail data is committed.

**Switch:** the redirects in `op_forest_trees\models.json` are opt-in. `OP_FOREST_TREES=1` turns them on;
unset or `0` keeps today's forest (the SW Vegetation blocks where that pack is installed, else the stock ones).

## Credits and licences

| Asset | Author / source | Licence | Used as |
|---|---|---|---|
| Fir Tree 01 (`fir_tree_01`): twig | Poly Haven, https://polyhaven.com/a/fir_tree_01 | CC0 | `source/textures/fir_spray*` |
| Bark 014 (fir bark scan) | ambientCG, https://ambientcg.com/view?id=Bark014 | CC0 | `fir_bark*` |
| Pine Bark (`pine_bark`) | Poly Haven, https://polyhaven.com/a/pine_bark | CC0 | `pine_bark*` |
| Tree Bark 03 (`tree_bark_03`) | Poly Haven, https://polyhaven.com/a/tree_bark_03 | CC0 | `beech_bark*` |
| Bark Brown 02 (`bark_brown_02`) | Poly Haven, https://polyhaven.com/a/bark_brown_02 | CC0 | `oak_bark*` |
| Bark 005 (smooth grey bark scan) | ambientCG, https://ambientcg.com/view?id=Bark005 | CC0 | `hornbeam_bark*` |
| Bark 007 (cracked bark scan) | ambientCG, https://ambientcg.com/view?id=Bark007 | CC0 | the fissures inside `birch_bark*` |
| Leaf Set 024 (beech-shaped leaves) | ambientCG, https://ambientcg.com/view?id=LeafSet024 | CC0 | `beech_spray*` (laid on a drawn twig by `make_leaf_sprays.py`) |
| Leaf Set 009 (birch-shaped leaves) | ambientCG, https://ambientcg.com/view?id=LeafSet009 | CC0 | `birch_spray*` (same) |
| Birch bark | drawn by `scripts/default-content/make_birch_bark.py` over Bark 007 | this repository's licence | `birch_bark*` |
| ez-tree growth model, presets and leaf sheets | Dan Greenheck, https://github.com/dgreenheck/ez-tree | MIT | the trees (`tree generate`), `pine` and `oak` sheets (`oak_spray_normal.png` is ours, from the sheet) |

Raw downloads live in `D:\OpenPoseidonAssets\polyhaven\` (2K) and `D:\OpenPoseidonAssets\ambientcg\` (1K PNG zips)
and never in git; `scripts/default-content/convert_forest_trees.py` (bark, fir spray) and `make_leaf_sprays.py`
(broadleaf sprays) write the files in `source/textures` from them.
