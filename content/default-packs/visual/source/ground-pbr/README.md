# GROUND-PBR source textures

Photographed ground sets the WGPU terrain tiles in metres (`terrain.wgsl` `ground_pbr`, catalog
`../../ground-pbr.json`, on by default, `WGR_GROUND_PBR=0` turns it off). Converted from the raw downloads in
`D:\OpenPoseidonAssets\polyhaven\<asset>\` (never committed) by
`scripts/default-content/import_ground_pbr.py`; `scripts/Build-DefaultContent.ps1` encodes them into
`op_ground_materials.pbo`.

Per set, at 1024 x 1024:

| file | content |
|---|---|
| `<set>_co.jpg` | albedo, sRGB |
| `<set>_nohq.png` | normal map in the engine's `_nohq` layout: G = y down (DirectX), B = z, A = x |
| `<set>_arh.png` | R = ambient occlusion, G = roughness, B = A = height (16-bit displacement, 0.5th..99.5th percentile; the shader reads A, encoded DXT5, for the height blend and the parallax) |

| set | used for | source | author | real size | licence |
|---|---|---|---|---|---|
| `forest_litter` | forest floor (Everon `pl`, Malden `pb`): leaf litter, needles, twigs over soil | [Forest Leaves 04](https://polyhaven.com/a/forest_leaves_04) | Rob Tuytel | 1.5 m | [CC0 1.0](https://polyhaven.com/license) |
| `forest_moss` | the forest floor's moss patches (variant, 47 m noise) | [Forest Leaves 02](https://polyhaven.com/a/forest_leaves_02) | Rob Tuytel | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `forest_leaves` | stands of dark broadleaf litter (variant2, 173 m noise) | [Forest Leaves 03](https://polyhaven.com/a/forest_leaves_03) | Rob Tuytel | 2.3 m | [CC0 1.0](https://polyhaven.com/license) |
| `grass_soil` | the ground under the grass blades (Everon tn/tv, Malden tt/tv/p4; `WGR_GROUND_PBR_GRASS=1`): dry grass, roots, dirt | [Grass Ground](https://polyhaven.com/a/grass_ground) | Charlotte Baglioni | 2.5 m | [CC0 1.0](https://polyhaven.com/license) |
| `grass_sparse` | sparse grass on bare soil (grass variant, 47 m noise) | [Sparse Grass](https://polyhaven.com/a/sparse_grass) | Amal Kumar | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `grass_leafy` | green leafy turf (grass variant2, 173 m noise) | [Leafy Grass](https://polyhaven.com/a/leafy_grass) | Charlotte Baglioni | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `field_soil` | ploughed, cloddy field soil (Everon pol; `WGR_GROUND_PBR_FIELD=1`) | [Farm Soil](https://polyhaven.com/a/farm_soil) | Amal Kumar | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `field_dry` | dry crusted field soil (field variant) | [Dry Mud Field 001](https://polyhaven.com/a/dry_mud_field_001) | Rob Tuytel, Rico Cilliers | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `dirt_trodden` | trodden compact soil with footprints (Everon sp/zbh; `WGR_GROUND_PBR_DIRT=1`) | [Brown Mud 02](https://polyhaven.com/a/brown_mud_02) | Rob Tuytel | 1.3 m | [CC0 1.0](https://polyhaven.com/license) |
| `dirt_park` | dry dirt with litter (dirt variant) | [Park Dirt](https://polyhaven.com/a/park_dirt) | Christopher Melani | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `dirt_stony` | stony dirt (dirt variant2) | [Stony Dirt Path](https://polyhaven.com/a/stony_dirt_path) | eye-candy.xyz | 2.2 m | [CC0 1.0](https://polyhaven.com/license) |

GROUND-PBR-ROCK (2026-11-07): the rock, gravel and sand kinds, each off until `WGR_GROUND_PBR_ROCK` /
`WGR_GROUND_PBR_GRAVEL` / `WGR_GROUND_PBR_SAND` = 1 (`WGR_GROUND_PBR_HARD=1` all three). Picked offline from
the Poly Haven candidates (lit previews; `docs/handover/GROUND-PBR-ROCK.md` has the candidate table).

| set | used for | source | author | real size | licence |
|---|---|---|---|---|---|
| `rock_moss` | rock (Everon `st`/`ss`, Malden `sh`/`s3`): lichened grey stone with deep relief | [Mossy Rock](https://polyhaven.com/a/mossy_rock) | Rob Tuytel | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_face` | the rock's cracked plates (variant, 47 m noise) | [Rock Face 04](https://polyhaven.com/a/rock_face_04) | Dimitrios Savva | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_ground` | rubble and grit between the outcrops (variant2, 173 m noise) | [Rocks Ground 02](https://polyhaven.com/a/rocks_ground_02) | Rob Tuytel | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `gravel_pebbles` | gravel / shingle (Everon `sz`): rounded mixed pebbles | [Ganges River Pebbles](https://polyhaven.com/a/ganges_river_pebbles) | Amal Kumar | 2.16 m | [CC0 1.0](https://polyhaven.com/license) |
| `gravel_dry` | coarser angular stones (variant) | [Dry River Pebbles](https://polyhaven.com/a/dry_river_pebbles) | Amal Kumar | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `sand_dense` | sand (Everon `ps`, Malden `pi`) with GENERATED wind ripples in its height and normal (`import_ground_pbr.py --ripples 0.09 --metres 1.8 --ripple-amount 0.45 --ripple-depth 0.03`) | [Dense Sand](https://polyhaven.com/a/dense_sand) | Dimitrios Savva | 1.8 m | [CC0 1.0](https://polyhaven.com/license) |
| `sand_coast` | coarse beach sand with grit and shell (variant) | [Coast Sand 02](https://polyhaven.com/a/coast_sand_02) | Rob Tuytel | 15 m | [CC0 1.0](https://polyhaven.com/license) |
| `sand_beach` | rippled dune sand (variant2) | [Aerial Beach 01](https://polyhaven.com/a/aerial_beach_01) | Rob Tuytel | 30 m | [CC0 1.0](https://polyhaven.com/license) |
| `snow_crust` | wind-crusted snow (GROUND-PBR-SNOW base; generated sastrugi added by import_ground_pbr.py --ripples 0.45) | [Snow 02](https://polyhaven.com/a/snow_02) | Rob Tuytel | 2 m | [CC0 1.0](https://polyhaven.com/license) |
| `snow_field` | wind-shaped snow field (variant) | [Snow Field Aerial](https://polyhaven.com/a/snow_field_aerial) | Rob Tuytel | 24 m | [CC0 1.0](https://polyhaven.com/license) |
| `snow_ice` | icy patches (variant2) | [Ice 004](https://ambientcg.com/view?id=Ice004) | ambientCG (Lennart Demes) | 3 m | [CC0 1.0](https://docs.ambientcg.com/license/) |

ROAD-ASPHALT2 (2026-11-21, `WGR_ROAD_ASPHALT2`, default on): the asphalt REBUILT, not converted (`scripts/default-content/make_asphalt2.py <polyhaven asphalt_02 dir> --retail <asfaltka.png>`): the scan's cracks are masked and its crack-free aggregate is scattered in 0.55 m patches (random quarter-turns, steep blend window, wrapped) over new tiles, the normal map derived from the rebuilt height. Cracks, wheel paths, repairs, verge soil and the large-scale tone are laid by the shaders in world metres (`asphalt.wgsl`). The set before (`roads_asphalt`, `tile_road_set.py`) mirror-tiled the same scan, and its cracks showed as a kaleidoscope down every road.

| set | used for | source | author | real size | licence |
|---|---|---|---|---|---|
| `road_asphalt2` | the runway tiles (Everon `rw*`, kind 12; hex-tiled, 1024) | [Asphalt 02](https://polyhaven.com/a/asphalt_02) | Rob Tuytel | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `road_asphalt2r` | `silnice.paa` roads (material-overrides.json): the road tile, 9.1 m across u x 6.25 m along v at 2048 x 1024; the nohq carries the parallax height in R | [Asphalt 02](https://polyhaven.com/a/asphalt_02) | Rob Tuytel | 9.1 x 6.25 m | [CC0 1.0](https://polyhaven.com/license) |
| `road_asphalt2v` | `asfaltka.paa` roads: the same, with the retail texture's alpha profile across the road (its soft verges), RGBA | [Asphalt 02](https://polyhaven.com/a/asphalt_02) | Rob Tuytel | 9.1 x 6.25 m | [CC0 1.0](https://polyhaven.com/license) |

Visual target (owner's example, not used and not bought): Quixel Megascans "Forest Terrain" on Fab,
https://www.fab.com/listings/8a8981c4-bb94-4184-84b7-6c70d7c75ef1 -- free only as UEFN reference
without source files. The sets above are the CC0 equivalents: brown litter, needles and twigs over
soil, moss, decomposing leaves.

CC0 asks for no credit; it is given anyway. Both sets ship their normal maps (the development guidelines 1f).

TEX-UPGRADE (2026-11-21): sets for retail OBJECT textures (rocks, cliffs, a dry-stone wall). Same format and converter
(`import_ground_pbr.py`); `scripts/default-content/bake_object_set.py` bakes them into super-tiles (repeats, variant
patches, macro variation, the height in the normal map's R channel for the object parallax) as
`../../object-upgrades.json` lists, and `material-overrides.json` binds them (`upgradeSwitch`, default on).

| set | used for | source | author | real size | licence |
|---|---|---|---|---|---|
| `wall_drystone` | dry-stone walls (`data\kamennazed`, Everon/Malden `zed_kamenna`) | [Broken Wall](https://polyhaven.com/a/broken_wall) | Rob Tuytel | 3.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_pale` | pale weathered rock (`data\skala_piskovec2`: skala, skala_new, kamen*_zula) | [Rock Boulder Dry](https://polyhaven.com/a/rock_boulder_dry) | Dimitrios Savva, Rico Cilliers | 1.8 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_grey` | its variant patches | [Rock 08](https://polyhaven.com/a/rock_08) | Rob Tuytel | 1.5 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_quarry` | dark rock (`data\skala_piskovec3`: Kolgujev skala_newk) | [Quarry Wall 02](https://polyhaven.com/a/quarry_wall_02) | Dimitrios Savva | 1.8 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_lichen` | lichen patches on the Nogova slate cliffs (`o\skal\kamen04`, variant of `cliff_dark`) | [Rock Wall 02](https://polyhaven.com/a/rock_wall_02) | Rob Tuytel | 2.0 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_orange` | Nogova sandstone rocks (`o\skal\kamen05`: skala3_*) | [Rock 06](https://polyhaven.com/a/rock_06) | Rob Tuytel | 1.5 m | [CC0 1.0](https://polyhaven.com/license) |
| `rock_brown` | its variant patches | [Rock 05](https://polyhaven.com/a/rock_05) | Rob Tuytel | 1.5 m | [CC0 1.0](https://polyhaven.com/license) |
