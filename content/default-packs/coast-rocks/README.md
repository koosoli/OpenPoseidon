# @OP_CoastRocks

Rocks in the sea and on the beaches (COAST-ROCKS), and the snow elements (SNOW-ELEMENTS), for OpenPoseidon.

- `source/` is the converted, game-ready source (the development guidelines 1g): `scripts/default-content/convert_coast_rocks.py`
  made it from the raw Poly Haven downloads in `D:\OpenPoseidonAssets\polyhaven\` (fetched by `fetch_polyhaven.py`);
  each piece has three decimated visual levels (`meshes/*.npz`) and a 1024 texture with its normal map
  (`textures/<set>.jpg`, `<set>_normal.jpg`; every source model has one, all seven are used, the development guidelines 1f).
- `scripts/Build-CoastRocks.ps1` (`build_coast_rocks.py`) builds `op_coast_rocks.pbo`: the models, `coast_rocks.json`
  (placement, read by `CoastRocks.cpp`) and `snow_clutter.json` with the generated snow drifts (read by
  `TerrainWgpuSnowClutter.cpp`).

Switches (all off by default): `OP_COAST_ROCKS=1` (rocks along the coast, the wet waterline on objects and the
contact foam), `OP_COAST_ROCKS_DENSITY=<0..3>`, `WGR_COAST_WET=0` (rocks without the water-side shading),
`WGR_SNOW_ELEMENTS=1` (snow-covered rocks, shrubs and drifts while snow lies).

## Credits

All CC0 1.0 (https://polyhaven.com/license), no attribution required; credited anyway.

| piece | Poly Haven asset | author(s) | URL |
|---|---|---|---|
| boulder_01 | Boulder 01 | Rico Cilliers | https://polyhaven.com/a/boulder_01 |
| boulder_05 | Coast Rocks 05 | Rob Tuytel | https://polyhaven.com/a/coast_rocks_05 |
| stones_01 | Sand Rocks Small 01 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/sand_rocks_small_01 |
| outcrop_02 | Coast Land Rocks 02 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/coast_land_rocks_02 |
| outcrop_03 | Coast Land Rocks 03 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/coast_land_rocks_03 |
| shelf_04 | Coast Land Rocks 04 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/coast_land_rocks_04 |
| reef_03 | Coast Rocks 03 | Rob Tuytel, Rico Cilliers | https://polyhaven.com/a/coast_rocks_03 |

The snow drifts are generated (ours, GPL); their texture is the GROUND-PBR snow set (Poly Haven Snow 02, CC0). The
shrubs in `snow_clutter.json` are @OP_ForestGround's procedural bushes.
