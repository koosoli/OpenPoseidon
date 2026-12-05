# Megaplants (Quixel, Fab) -> OpenPoseidon, and the comparison with Grove/SWV

Scripts only. Every exported, converted or packed file stays under `D:\OpenPoseidonAssets\fab\megaplants\` (Fab
Standard License, the development guidelines 1g): never in git.

| step | script | what |
|---|---|---|
| 1 | (owner) | Epic Launcher: add the Fab packs to a UE 5.8 project (`D:\OPBuild\megaplants-ue\MegaplantsExport`) |
| 2 | `ue_export_megaplants.py` | in `UnrealEditor-Cmd.exe <uproject> -run=pythonscript -script=<this> -unattended -nosplash -AllowCommandletRendering`: every finished plant (`<Pack>_01/<Name>_A..D`, skeletal meshes next to the PVE asset), its Nanite Assembly read through `nanite_settings.export_text()` (the struct is not exposed to Python by name), every part mesh as FBX, textures as TGA, `assembly.json` / `materials.json` / `meshes.json` |
| 3 | `mp_flatten.py` | each plant composed into one mesh per LOD (npz for ue2op): parts decimated once per ratio (VTK DecimatePro, then leaf thinning / quadric bark below its floor), placed at the assembly nodes; foliage written two-sided |
| 4 | `../tunnel/src/ue2op.py --schritte 2-6` | textures, rvmat, MLOD objects with the npz LODs, `@OP_Megaplants` (set `OP_UE_MAXV=5000000 OP_UE_LOD_AB=100000000`, `--gross-m 100`: trees are not walkable tiles) |
| 5 | `mp_compare.py` | `@OP_MPCompare` (classes with the STOCK `str buk` / `ker rakosi` model, so the run's redirect draws Grove or SWV) and one Everon mission per arm, `poses.json` |
| 6 | `Run-MPCompare.ps1` | one launch per arm x rep inside `scripts/with-game-lock.sh` (exclusive), freefly 1280x720, game-folder exe |
| 7 | `mp_parse.py` | GPU frame per pose (median) and the tree census from the runs |

Traps found on the way (2026-11-17):
- The skeletal-mesh FBX exporter asserts (`SkinnedMeshComponent.cpp` MeshObject) under `-nullrhi`; pass
  `-AllowCommandletRendering`. Git Bash rewrites `/Game/...` paths: `MSYS_NO_PATHCONV=1`, Windows paths for `-script`.
- The FBX holds only the base mesh (stems/trunk). Beech A is 165 k own triangles but 22.2 M with its 315 branch
  instances; reed A 10.7 k vs 1.64 M (flower plumes are 260-280 k triangles each).
- FBX import suffixes a material used twice in one mesh (`MI_..._Foliage_1`): mapped back in `mp_flatten.py`.
- Leaves are single sheets and the foliage material is opaque, not two-sided: culled from behind unless doubled.
- The reed's stems share the foliage material: thinning keeps pieces over 1 m and scales only pieces under 0.3 m.
- The empty block of the object census at (6262, 9862) is the Everon lagoon; the site is the meadow (5886, 5843).
