# @OP_ForestGround

Mossy rocks, tree stumps, a fallen dead trunk, pine roots and dry branches, and procedural undergrowth -- ferns, low
bushes, saplings and leaf litter -- on the forest floor (owner, 2026-11-06: "exchange some of forest ground", then
"fix and extend"). Opt-in until the owner has seen it:

- **`OP_FOREST_GROUND=1`**: the rocks and deadwood, in clusters (a log with rocks, branches and ferns), and Malden's
  mossy `Kamen*` rocks;
- **`OP_UNDERGROWTH=1`**: the ferns, bushes, saplings and leaf litter.

**Where it goes.** Everon places no loose rocks at all, and its forest floor is the inside of the 50 m forest squares
(`les ctverec*`, `les_su_ctver*`). The pack's `op_forest_ground\models.json` gives those squares ground scatter sets
(`scatter_sets`; engine: `ModelCache::Scatter`, `Landscape::PlaceGroundScatter` in `GroundScatter.cpp`). When a world
loads, each set lays a few pieces inside every square, more in a band along each side that borders open ground (a
forest edge or a clearing: no forest model beyond it, `scatter_forest`) and along the roads through it (kept off the
road, `scatter_roads`). Pieces are picked by an interior or an edge weight, so ferns and bushes gather in the light at
edges, clearings and paths and stay sparse under the canopy; an anchor with a `cluster` brings satellites round it.
Each piece has its own yaw and scale. Everything is hashed from the square's position: every machine places the same.
Everon's every square is a pair of models (`_t1`/`_t2`, 4.6 m apart); the second of a pair is skipped. Malden's loose
rocks (`Kamen1..5_zula/piskovec/piskovec2`) take a mossy rock as their visual levels, fitted to the retail rock's box;
their retail geometry, fire and view levels are kept (read from the retail `Data3D.pbo` at build).

**Colour.** The scans' albedo is physically calibrated, but the scene is lit and exposed for OFP's dark-authored
textures, so a scan at its own albedo renders pale and sandy in sun. The builder scales every photo texture in linear
light so the texels its model uses average a target luminance (`build_forest_ground.py` `ALBEDO`).

**Undergrowth.** Every shape is generated (`scripts/default-content/generate_undergrowth.py`, seeded): ferns are 7-13
arched fronds round a crown, bushes and saplings are leafy sprig cards round an ellipsoid (the hedges' method), litter
is a slightly domed card of fallen leaves. Plants carry `map=bush` (wind sway, rounded crown normals, the foliage look,
a per-instance tint); their levels end in a few cards. Only the photographs are third-party, all CC0 (below). The
sprig atlas is composed by `convert_undergrowth.py` from single nettle leaves stamped along a drawn stem; the litter
atlas is four differently cut patches of one leaf photo, so no two cards share an outline.

**Floor pieces (FLOOR-3D).** Small 3D pieces on the forest floor around the camera, so the ground itself reads as
3D: twig bundles (`fl_twigs_*`, 3-8 bent tapering sticks), moss cushions (`fl_moss_*`), low litter mounds
(`fl_mound_*`, textured with the GROUND-PBR forest floor photograph at its own 1.5 m repeat) and pebble clusters
(`fl_pebbles_*`, 3-6 of the scanned mossy rocks shrunk to 4-16 cm and half sunk), plus `dry_branches` at a quarter
of its size. Shapes are generated (`scripts/default-content/generate_floor_debris.py`, seeded); the moss texture is
generated too (value noise); the other textures are the CC0 photos below. They are not world objects: the pack's
`op_forest_groundloor_clutter.json` lists them for the WGPU renderer's near-camera ring
(`TerrainWgpuFloorClutter.cpp`), render-only GPU instances in 4 m cells within 14-22 m on forest ground. On with
**`WGR_FLOOR_CLUTTER=1`** (and `OP_FOREST_GROUND` not `0`).

**Source.** `source/` is the converted, game-ready form (the development guidelines rule 1g): `meshes/<piece>.npz` (three decimated
levels per scanned piece), `textures/<set>.jpg` (1024, AO multiplied in) and `<set>_normal.jpg` (1024, OpenGL; the
builder writes `<set>_nohq.paa`), `pieces.json`, and `undergrowth/<name>.jpg`, `_alpha.jpg`, `_normal.jpg`. The raw
downloads stay in `D:\OpenPoseidonAssets\polyhaven` and `D:\OpenPoseidonAssets\ambientcg`.

- `scripts/default-content/fetch_polyhaven.py <ids> --res 2k [--maps Alpha]` and `fetch_ambientcg.py <ids>` download
  them (public APIs, no login).
- `scripts/default-content/convert_forest_ground.py` (Blender headless, `forest_ground_lods_blender.py`) and
  `convert_undergrowth.py` write `source/`.
- `scripts/Build-ForestGround.ps1` (`build_forest_ground.py`) builds `assets/Mods/@OP_ForestGround/AddOns/op_forest_ground.pbo`.

## Credits

All assets are **CC0 1.0** (public domain, no attribution required). They are credited here anyway.

| Pieces | Asset | Author | URL |
| --- | --- | --- | --- |
| `mossrock_01`..`06` | Rock Moss Set 01 | Kless Gyzen | https://polyhaven.com/a/rock_moss_set_01 |
| `mossrock_07`..`13` | Rock Moss Set 02 | Kless Gyzen | https://polyhaven.com/a/rock_moss_set_02 |
| `stump_01` | Tree Stump 01 | Rob Tuytel | https://polyhaven.com/a/tree_stump_01 |
| `stump_02` | Tree Stump 02 | Rob Tuytel | https://polyhaven.com/a/tree_stump_02 |
| `dead_trunk` | Dead Tree Trunk | Rob Tuytel | https://polyhaven.com/a/dead_tree_trunk |
| `pine_roots` | Pine Roots | Rob Tuytel | https://polyhaven.com/a/pine_roots |
| `dry_branches` | Dry Branches Medium 01 | Rico Cilliers | https://polyhaven.com/a/dry_branches_medium_01 |
| `fern_*` (texture only) | Fern 02 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/fern_02 |
| `bush_*`, `sapling_*` leaves (texture only) | Nettle Plant | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/nettle_plant |
| `sapling_*` bark (texture only) | Pine Sapling Small | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/pine_sapling_small |
| `fl_mound_*` (texture only) | Forest Leaves 04 | Rob Tuytel | https://polyhaven.com/a/forest_leaves_04 |
| `fl_twigs_*` (texture only) | Pine Sapling Small (bark) | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/pine_sapling_small |
| `fl_pebbles_*` | Rock Moss Set 01 / 02 (shrunk) | Kless Gyzen | https://polyhaven.com/a/rock_moss_set_01 |
| `litter_*` (texture only) | Scattered Leaves 007 | ambientCG (Lennart Demes) | https://ambientcg.com/view?id=ScatteredLeaves007 |

Poly Haven licence: https://polyhaven.com/license. ambientCG licence: https://docs.ambientcg.com/license/.
