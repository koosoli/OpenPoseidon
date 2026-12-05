# Credits

*Open Poseidon Engine* (community engine continuation, codename **Poseidon**) exists thanks
to the people and projects below.

## Bohemia Interactive

Developed and published by **[Bohemia Interactive](https://www.bohemia.net/)**.

The engine and game began life as **Operation Flashpoint: Cold War Crisis** (2001),
later re-released as **Arma: Cold War Assault**. This source release, and the
decision to make it available to the community under the GNU GPL, are the work of
Bohemia Interactive and the studio's original and ongoing development teams.

Our thanks to the original Operation Flashpoint / Cold War Crisis team, whose work
on the **Poseidon** engine — the foundation of Bohemia's later *Real Virtuality*
and *Enfusion* technology — is what you are reading here.

## Community engine lineage

Open Poseidon Engine is based on **[paavohuhtala/CWR-CE](https://github.com/paavohuhtala/CWR-CE)**,
Paavo Huhtala's fork of **[ofpisnotdead-com/CWR-CE](https://github.com/ofpisnotdead-com/CWR-CE)**,
the community continuation maintained by **Retro** and its contributors. That
project builds on Bohemia Interactive's original Poseidon/CWR source release.

We thank Paavo Huhtala, Retro and all upstream contributors for the engine work
on which this fork builds. This lineage credit complements the individual
ported-code and dependency credits below.

## The community

Thanks to the *Operation Flashpoint* / *Arma* modding and content-creation
community, who have kept this game alive for more than two decades and for whom this
release is intended.

Special thanks to Josef Šimánek, "simi", for development archaeology, codebase work, and preparation of this source release.

Thanks to the community testers:

- Petr "Killer14" Švarc
- Vojtěch "Hammer" Zatloukal
- Tony "TonyHawk" Bako
- Marek "Topal12" Lehečka
- Dr. Alex Mercer
- Inlesco
- t
- Foie
- Vojtěch "snw" Chaloupka
- Spez

The community continuation welcomes pull requests, ideas, fixes, ports, tests,
and documentation work in this repository.

## Third-party software

This project builds on open-source work. Per-component licenses are listed
in [`thirdparty/README.md`](thirdparty/README.md), and dependencies are declared in
[`vcpkg.json`](vcpkg.json). With thanks to the authors and maintainers of:

**Vendored in `thirdparty/`**

- **glad** — OpenGL function loader (David Herberth and contributors).
- **RenderDoc** in-application API header (Baldur Karlsson).
- **Khronos** `khrplatform.h` (The Khronos Group).
- **ONNX Runtime** 1.31.0 C API headers (Microsoft, MIT); its DLL is downloaded by `scripts/Build-Voice.ps1`.

**The local voice (`assets/voice`, downloaded by `scripts/Build-Voice.ps1`, not in git)**

- **Paradee-8M v1.2** text-to-speech model (Sahil Mahendrakar, Apache-2.0,
  https://huggingface.co/sahilmahendrakar/Paradee-8M-v1.2), distilled from **Kokoro-82M** (hexgrad, Apache-2.0).
  The voice "Puck" speaks Conquest's radio.
- **misaki** American pronunciation dictionaries (hexgrad, Apache-2.0, https://github.com/hexgrad/misaki).

**Resolved via vcpkg**

- **SDL3** — windowing, input, and platform abstraction (Sam Lantinga and the SDL team).
- **OpenAL Soft** — audio backend (Chris "kcat" Robinson and contributors).
- **Opus**, **libogg**, **libvorbis** — audio codecs (the Xiph.Org Foundation).
- **FreeType** — font rasterisation (David Turner, Robert Wilhelm, Werner Lemberg, and the FreeType Project).
- **curl** — networking/transfers (Daniel Stenberg and contributors).
- **cJSON** — JSON parsing (Dave Gamble and contributors).
- **CLI11** — command-line parsing (University of Cincinnati and contributors).
- **stb** — single-file utility headers (Sean Barrett).
- **mimalloc** — allocator (Microsoft / Daan Leijen).
- **enkiTS** — task scheduler (Doug Binks).
- **Dear ImGui** — developer/debug UI (Omar Cornut and contributors).
- **spdlog** — logging (Gabi Melman and contributors).

## Embedded algorithms

- **ISAAC** pseudo-random number generator by **Bob Jenkins** (public domain),
  with the `QTIsaac` C++ template implementation by **Quinn Tyler Jackson**.
- **RANMAR** random number generator C++ port by **Phil Linttell**, kept for
  legacy network compatibility.
- **CRC-32** table generation follows the implementation described in the
  `comp.compression` FAQ.
- Various numerical and fast-math routines in `engine/Poseidon/Foundation/Math`
  adapted from publicly published references.
- **Reflection fallback order** (REFLECT-VOL, `engine/WgpuRenderer/rust/src/gfx3d/reflect_volume.rs`):
  "one glossy ray per half-resolution pixel: screen space, then the volume, then sky" is the
  design stated by **Solstice** (`SamG-Coder/solstice`, `crates/solstice-render`, MIT). The idea
  is adapted onto our own voxel GI scene and probe volume; no Solstice code was copied.

---

*"ARMA" is a registered trademark of BOHEMIA INTERACTIVE a.s. "OPERATION FLASHPOINT" is a registered trademark of Electronic Arts Inc.
See [`LICENSE`](LICENSE) for information concerning trademarks. This credits file is
informational and does not constitute any grant and/or waiver of rights.*

## Ported code

### CWR-CE unit loadout commands

The `getUnitLoadout` and `setUnitLoadout` scripting commands and registration
tests were ported from
[jschmidt92/cwr_ce_source](https://github.com/jschmidt92/cwr_ce_source), commit
`04145d371be5ae59dded612fb73a28a3ed6254bf`, authored by **jschmidt92**.
The source branch `feature/unit-loadout-commands` was synchronized to
`ef884f9757b80081fa6376e328e95eddf7accb05`. This code is licensed under
GPL-3.0-or-later with the additional Section 7 terms in [LICENSE](LICENSE).
No game assets or binaries were imported.

### CWR-CE in-memory database

The database scripting commands, handle type, tests and scripting guide were
ported from [jschmidt92/cwr_ce_source](https://github.com/jschmidt92/cwr_ce_source),
commit `ed938b183cd5af91453b8df9b3236add57cd9e7f`, authored by **jschmidt92**.
The feature was reviewed against branch `feature/in-memory-database` at
`96bda9c`. It is licensed under GPL-3.0-or-later with the additional Section 7
terms in [LICENSE](LICENSE). No game assets or binaries were imported.

### VBS1 Remastered (sibling Poseidon fork)

Engine bug fixes were ported from **VBS1 Remastered**, a modified Poseidon engine by the
VBS1 Remastered authors (a private repository whose owner gave us access), built on Bohemia
Interactive's release 3.05. Ported: the dummy-wave clock (`7f39710`), the MP commander
locality fix (`e367673`, originally cwr issue #21 / CWR-CE #174), audio decode-task teardown
(`6300f26`), stereo spatialisation (`95fae09`), crash guards (`1531fd8`, `be42998`,
`4514370`), the orphan-KEY_UP button fix (`3d6a659`), MP explosion / channel-lock / leader
fixes (`e367673`, `4bb3e58`), the air-loss distance model (`f228b87`), the pooled voice
budget, ambient glide and MP-outside-mission silence (`7aa1038`), the smoke puff distance sort
(`80cb199`) and the blast shockwave (`60a1b09`). The mission editor's undo / redo, clipboard
kept in the profile, composition templates, mission check, the units' MP description and the
NATO map symbols / trigger zones come from its editor (`EditorOps`, `TacticalSymbols`,
`EditorUi`, read at `80cb199`), and so does the whole editor screen: its tool rail, browser,
mission tree, inspector and windows (`EditorUi`, `EditorWindows`, `UnitWindow`, `UiTheme`,
`UiShapes`), with its icons redrawn as vectors and its roles, camo, loadout and strikes left out. Each port commit names its source commit.
(`80cb199`) and the blast shockwave (`60a1b09`). The thermal imager's heat model and display
(`0c9ed90`, `6213e76`, `4023860`) were ported as technique, rewritten for the wgpu renderer
(VBS1R-THERMAL), and so was the thaw: rain and warmth melting lying snow into slush
and meltwater (`9eec9ef`, VBS1R-THAW). Each port commit names its source commit.
The code is GPL-3.0-or-later with the additional Section 7 terms in [LICENSE](LICENSE), the
same terms as ours. No game assets or binaries were imported. The audit is kept
with the development notes.

### Malprave (Dec's Poseidon fork)

The Sinkhole workstream (the development decision records) ports engine code from
*Malprave*, Dec's GPL fork of the same Poseidon source, with no shared git history. Each
port is listed here and in its decision record, with what was rewritten for this tree.

| Open Poseidon Engine change | Ported from (Malprave patch) |
| --- | --- |
| DDS masked uncompressed layouts, DXT2/DXT4, DXT1 punch-through (`DDSConverter.cpp`, `DdsImport.cpp`) | `ddsTextures.patch` |
| Object-cut terrain holes: `TerrainHoles.cpp` and the collision, LOS, explosion, AI, camera, sound, decal and GL33 hooks (wgpu drawing rewritten) | `terrainHole1`..`terrainHole8.patch` |
| Swimming engine, sea routes, boat boarding/exits and swimmer movement (wave following and drawn-water bridge adapted for this renderer; animation addon not included) | `swimming`, `swimBoatsAI`, `swimMoves`, `swimTurn`, `swimRoutes`, `swimAvoid`, `boatExits`; see `SINKHOLE-03-swimming-20261004.md` |
| Infantry hearing/report/order/suppression fixes, convoy/tank/aircraft/parachutist fixes, and optional spotting/hunting/exposure mechanisms | Malprave, a GPL-3.0-or-later fork of the same Poseidon upstream, as confirmed by the project owner. Selected behavior ideas were inspired by OpenXRay; no STALKER assets are included. |
| Diagnostics layer: `--diag` event log, `diag_*` harness commands, overlay (`engine/Poseidon/Dev/Diag/OpDiag*`, hooks in World / Shots / Collisions / Dammage / VehicleAICombat / SoldierOldMove / ExpressExt / SoundScene / VehicleTypes / OptionsUI / DebugOverlay / CrashHandler); Cry of Fear parts stripped, pause / step / camera / overlay rewritten for this tree (the development decision records) | `engine/Poseidon/Dev/Diag/MwDiag.cpp`, `MwDiag2.cpp`, `MwDiag7.cpp`, `MwDiag9.cpp`, `MwDiagHarness.cpp`, `MwDiagHarness2.cpp`, `MwDiagOverlay.cpp` (mwDiag) |
| Diagnostics re-import (DIAG-MP-01..06, 2026-11-30): OpDiag replaced by Open Malprave's grown mwDiag (event log, rewind, x-ray, skeleton, script profiler, 40 `diag_*` commands), its engine hooks, `GameStateExtDebugTools` / `GameStateExtMalpraveTests` `tri*` test commands (dev builds only, refused in multiplayer), sound overlay, dev panel World tab, CPU sampler, `tools/opdiag` scripts; imported by swzssr, integrated with `--diag-fixed-dt`, per-frame cost gates and multiplayer gates restored for this tree | Open Malprave `86b60ef1f`: `Dev/Diag/MwDiag*`, `Game/Commands/GameStateExtDebugTools.cpp`, `GameStateExtTestAudio.cpp`, `Dev/Debug/SoundOverlay`, `WorldDebugView`, `Dev/Diag/CpuSampler`, `tools/mwdiag` |

### EZ-Tree (dgreenheck/ez-tree)

`engine/WgpuRenderer/ProceduralTrees.cpp` (the owner's procedural-tree test, Map editor tab) is a
port of the tree generator in [EZ-Tree](https://github.com/dgreenheck/ez-tree), `src/lib/tree.js`,
`rng.js` and the presets in `src/lib/presets/` (oak, ash, aspen, pine, bush), MIT-licensed
(Copyright (c) 2024 Daniel Greenheck). Only code and preset numbers were ported; the bark and leaf
textures are generated procedurally and no EZ-Tree image is used.

The hedges of the visual pack (`scripts/default-content/generate_hedges.py`) are built from two
EZ-Tree leaf sheets, `src/app/public/textures/leaves/oak.png` and `ash.png` at commit
`dcf309bd86bd521083d9c70f01f2de45fdc7c457`, MIT-licensed, vendored unmodified with the licence in
`content/default-packs/visual/third-party/ez-tree/`.

### Tidewater (dgreenheck/tidewater)

The *Tidewater Native* water backend (`engine/WgpuRenderer/rust/src/water_tw/`) is a
source-faithful port of parts of [Tidewater](https://github.com/dgreenheck/tidewater),
commit `4811ba48d795197de5621985f404e765c0b7c0ef`, MIT-licensed. Only code was ported. The
foam and sea-detail textures are generated procedurally, and no Tidewater asset (audio,
models, textures, cloud noise files) is used.

| Open Poseidon Engine file | Ported from (Tidewater @ 4811ba48) |
| --- | --- |
| `water_tw/fft.rs` | `src/ocean/OceanFFT.js` |
| `water_tw/cdlod.rs` | `src/core/CDLOD.js` |
| `water_tw/textures.rs` | `src/ocean/SeaDetail.js` (`makeNoiseTexture`), `src/ocean/FoamTexture.js`, `src/util/Noise.js` (`mulberry32`) |
| `water_tw/tw_water.wgsl` | `src/ocean/WaterSurface.js`, `src/ocean/SeaDetail.js`, `src/ocean/WaterMaterial.js`, `src/core/CDLOD.js` |
| `water_tw/shore_field.rs` | `src/world/ShoreField.js` |
| `water_tw/tw_shore.wgsl` | `src/ocean/ShoreWaves.js`, `src/world/TerrainGPU.js` (`terrainShoreSample`), `src/engine/render/wgsl/common.js` (`perlin2`) |
| `water_tw/shore_sim.rs`, `water_tw/tw_sim.wgsl`, `water_tw/tw_sim_kernel.wgsl` | `src/ocean/ShoreSim.js` |
| `water_tw/lace.rs` | `src/ocean/SurfFoam.js` (`makeLaceTexture`, `laceData`) |
| `water_tw/tw_surf_foam.wgsl` | `src/ocean/SurfFoam.js` (the `SurfFoam` WGSL module) |
| `water_tw/breakers.rs`, `water_tw/tw_breakers_kernel.wgsl`, `water_tw/tw_lip.wgsl` | `src/ocean/Breakers.js` (crest finder, lip mesh and material, `buildStations`) |
| `terrain/shore_wet.rs`, the TW-WATER block of `terrain/terrain.wgsl` | `src/App.js` (`terrainWetness`), `src/world/Terrain.js` (wet sand, foam residue), `src/ocean/ShoreSim.js` (`shoreSimSandFoam`) |
| `water_tw/spray.rs`, `water_tw/tw_spray_common.wgsl`, `water_tw/tw_spray_emit.wgsl`, `water_tw/tw_spray_update.wgsl`, `water_tw/tw_spray.wgsl` | `src/fx/Spray.js` (particle ring, emitter API, update, sprite material), `src/ocean/Breakers.js` (`_emitCode`, `breakersSprayShadow`) |
| `water_tw/underwater.rs`, `water_tw/tw_underwater.wgsl` | `src/post/Underwater.js` (`underwaterMedium`, `underwaterComposite`) |
| `water_tw/caustics.rs`, `water_tw/tw_caustics_splat.wgsl`, `water_tw/tw_caustics.wgsl` | `src/ocean/Caustics.js` (`CausticLayer`, `_causticsSample`) |
| `water_tw/wake.rs`, `water_tw/tw_wake_kernel.wgsl`, `water_tw/tw_wake.wgsl` | `src/ocean/WakeSim.js` |
| `water_tw/boat_spray.rs` (with the boat bodies and CPU-emitted tail in `spray.rs` / `tw_spray_update.wgsl`) | `src/player/BoatSpray.js` — its contact model is noted in the source as being "after threejs-water-pro", a product by the same author; it is used here under Tidewater's MIT grant on the repository owner's decision |
| `FishSchools.cpp`, `FishSpeciesTable.inc` (wgpu renderer, the fish around the camera) | `src/world/fish/FishSpecies.js` (the species anatomy, generated into the table), `src/world/Fish.js` (behaviour rows, boids, flight from the swimmer) |
| `BeachCritters.cpp` (wgpu renderer, ghost crabs, hermit crabs and burrows) | `src/world/wildlife/CritterShapes.js` (the template and limb tables), `CritterBatch.js` (the gait joints and colours), `Crabs.js` (behaviour, sizes, speeds) |
| `ReefLife.cpp` (wgpu renderer, life on the sea floor around the camera) | `src/world/reef/ReefGeometry.js` (the builders and the organisms: meadow, sargassum, sea fan, sea rod, dome, mound, barrel, tubes, urchin, anemone, rubble), `src/world/Reef.js` (sizes, palettes, zonation) |
| `BirdFlocks.cpp` (wgpu renderer, the seabirds around the camera) | `src/world/wildlife/BirdShapes.js` (species and the template), `BirdPose.js` (wing articulation), `Flight.js` (flight model), `BirdBatch.js` (plumage), `Birds.js` (behaviours) |
| `EarthTreeDetail.cpp` (wgpu renderer, the whole-world trees near the camera) | `src/world/Vegetation.js` and `src/world/vegetation/PlantGeometry.js` (the broadleaf limbs, lobes and leaf-cluster cards, the conifer tiers, the outermost-first card order) |
| `engine/Poseidon/World/Entities/Vehicles/Misc/ShipTidewater.cpp` (the small-boat float and drive model) | `src/player/BoatController.js` |
| `BeachDebris.cpp` (wgpu renderer, shells, pebbles, driftwood and wrack on the beaches around the camera) | `src/world/debris/DebrisShapes.js` (shell, stone, driftwood and weed-mat shapes), `DebrisPlacement.js` (the wrack-line bands), `PebbleField.js` (the camera-following field) |
| `scripts/default-content/generate_materials.py` (`tidewater` sand albedo) | `src/world/Terrain.js` (the beach-sand palette, drifts, grain, trodden patches, shell grit) |

Written for Open Poseidon Engine, with no Tidewater counterpart (not ported; listed so the table above
reads as complete): `water_tw/impacts.rs` and `water_tw/tw_impact.wgsl` (shells and bullets on
the water, TW-WATER W8b), `water_tw/probe.rs` and `water_tw/tw_probe.wgsl` (the drawn surface
around the camera for the underwater split, W9a/W12d), `water_tw/tw_common.wgsl` and the
backend plumbing in `water_tw/mod.rs` / `water_backend.rs`.

```
MIT License

Copyright (c) 2026 DRG Software Solutions LLC

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### Particle Fluids (dgreenheck/threejs-particle-fluids)

The particle mud (`engine/WgpuRenderer/rust/src/mud/`, MUD-001) is a clean-room position-based
fluid written from the published methods (Macklin and Mueller, *Position Based Fluids*, 2013;
XPBD compliance; an implicit, Jacobi-solved viscosity), following the approach and loop
structure of [threejs-particle-fluids](https://github.com/dgreenheck/threejs-particle-fluids):
substeps with two constraint iterations, the one-sided density constraint C = rho/rho0 - 1, and
implicit viscosity in place of explicit XSPH (its `ViscositySolver`: x' = (b + rate sum w x) /
(1 + rate sum w), rate = nu dt 10 / h^2, honey near nu = 20). No source or asset of it is copied.
MIT License, Copyright (c) 2026 Daniel Greenheck (the full text is under Fire Pro below).

### Fire Pro (dgreenheck/threejs-fire-pro)

The volumetric fire (`engine/WgpuRenderer/rust/src/fire/`, FIRE-001) ports the solver and
renderer of [Fire Pro](https://github.com/dgreenheck/threejs-fire-pro) @ `c284f0b1` to wgpu,
on dense per-fire grids instead of its sparse bricks (see the shader headers for the details).
No Fire Pro asset (editor scenes, models, fonts, textures) is used.

| Open Poseidon Engine file | Ported from (Fire Pro @ c284f0b1) |
| --- | --- |
| `fire/fire_sim.wgsl` | `src/engine/shaders/fluid-advection.wgsl`, `fluid-scalar-transport.wgsl`, `fluid-field-evolution.wgsl`, `flame-common.wgsl`, `fluid-forces.wgsl`, `fluid-sources.wgsl`, `force-fields.wgsl`, `curl-noise.wgsl`, `solids.wgsl`, `pressure.wgsl` (the projection; Jacobi instead of its multigrid) |
| `fire/fire_march.wgsl` | `src/engine/shaders/volume-march.wgsl`, `fire-emission.wgsl` |
| `fire/mod.rs` (`blackbody_table`, the flame and preset numbers) | `src/engine/blackbody.ts`, `src/engine/flame.ts`, `editor/presets/campfire.json`, `src/library/options.ts` |

```
MIT License

Copyright (c) 2026 Daniel Greenheck

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### FableFlight (Whole World techniques)

The Whole World's keyless vector-tile content, and the further Whole World work packages, follow or port
[Rolandjg/fableflight](https://github.com/Rolandjg/fableflight), commit `6d79627c`, by **Rolandjg**,
MIT licence (Copyright (c) 2026 Rolandjg; full text and the list of files in
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) section 1.8). No FableFlight assets were imported.

### VBS1 Remastered job system (thread roles, TaskPool modes, lane verify)

From **VBS1 Remastered**, a modified Poseidon engine by the VBS1 Remastered authors, the job
system's debugging tools were ported (branch `perf/vbs1r-threads`): thread roles and
thread-ownership checks (`c600e3d`; `Foundation/Threads/ThreadRole.*`, the main-thread checks on
World, Landscape, GameState, FileCache and sound, and a wgpu counterpart of its GL call wrapper,
`engine/WgpuRenderer/RendererOwnerCheck.hpp`), TaskPool job handles and its serial and stress
modes (`c600e3d`), and the `_VERIFY` lane convention (`64ee384`, `19f46bd`, `9d98d93`;
`Core/LaneVerify.*`). GPL-3.0-or-later with the Section 7 terms in [LICENSE](LICENSE), the same
terms as ours; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) section 1.11c.

### VBS1 Remastered vehicle armour (penetration, ricochet, modules, spall)

From **VBS1 Remastered** (v2.3.5 and v2.6.1), the vehicle armour lane was ported (branch
`port/vbs1r-armour`): rounds against armour by plate thickness, slope and range, with penetration,
ricochet and no-penetration outcomes; and behind the plate the spall cone into the crew and the
engine / gun / turret-drive / fuel / ammunition modules, fire with automatic suppression, and the
ammunition blowout (a vented bustle against a carousel cook-off). The decisions, thresholds and cone
tables are the fork's; the code is ported and adapted to this tree (`World/Entities/Vehicles/Armor/`),
its effects go through the wgpu renderer (ImpactDebris bursts, volumetric FireVolumes), and the armour
data for the stock T-72 and M1A1 are our own (`ArmorData.cpp`). GPL-3.0-or-later with the Section 7
terms in [LICENSE](LICENSE), the same terms as ours.

### VBS1 Remastered treefx (trees break and fall)

From **VBS1 Remastered** (v2.4.1 trees break and fall, v2.5.9 knocked-over trees stay lit when far), the
method of a tree's fall was ported and adapted to our forest blocks (branch `port/vbs1r-tree-fall-2`;
`World/Scene/TreeFallMath.hpp`, `ForestTreeDestruct.cpp`, the break cut in `gpu_driven.wgsl`): a break point
by what hit the tree (a snapped trunk leaves a stump standing; thin trees and trees blown over from afar go
whole), the fall direction from the impulse, the top as a hinged body that tumbles, rolls and settles on the
terrain slope, with its butt sliding off the stump, and the cut of the model at the break. The fork's design is
`World/Scene/TreeFx.cpp`; what we took is its method, rewritten for our per-tree forest state, our wgpu
instance path and a fixed-step body that every machine computes the same. GPL-3.0-or-later with the Section 7
terms in [LICENSE](LICENSE), the same terms as ours.

## CWR-Physical Inventory

The graphical single-player inventory, grid model, item footprints and carrying-mass
helpers are adapted from the author-supplied **CWR-Physical Inventory** GPL source
donation received by the project owner in October 2026. The supplied licence is
GPL-3.0-or-later with this project's same Section 7 terms. Changes include current
engine integration, safe transfers, user-directory settings and built-in UI/icon
fallbacks. No donated binaries or separate game/icon assets are bundled.

The 17 default inventory icons are original AI-generated equipment illustrations,
created from written descriptions without donor or retail-game image inputs.
Source PNGs and runtime PAAs are versioned under assets/inventory; prompts and
hashes are recorded in content/inventory-icons. They use the project licence.

## Animation sources

The swim pack (`content/default-packs/swim`) takes motion from two outside sources; everything else in it is
keyed or generated by this project.

| Move | Source | Licence |
| --- | --- | --- |
| `tread` (treading water) | **Quaternius**, Universal Animation Library (free edition), clip `swim_idle_loop` as served by **ActionForge** (actionforge.app); retargeted onto the `MC` skeleton by `scripts/swim/retarget_glb.py` | CC0 1.0 (public domain) |
| the breaststroke's arms (`swim`, `swimlf`, `swimrf`) | **CMU Graphics Lab Motion Capture Database** (mocap.cs.cmu.edu), subject 126, trial 4 | free to copy, modify and redistribute (the database's terms) |

Neither needs attribution; they are credited because the project knows where its motion came from.

## Model sources

The battleship pack (`content/default-packs/battleship`) carries two warship models from Sketchfab, converted for the
engine by `scripts/default-content/export_sketchfab_ship.py` and `generate_sketchfab_ship.py` (scaled to 0.8 of the real
ships, the turrets cut out to train and fire, the guns laid level, the hull reduced to three detail levels, the Kirov's
deck helicopter left out). Both are licensed under Creative Commons Attribution 4.0, which allows redistribution and
changes with credit:

| Model | Author | Source | Licence |
| --- | --- | --- | --- |
| "USS New Jersey BB-62" | SB-129 | https://skfb.ly/pBCoy | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |
| "Kirov-class cruiser" | SB-129 | https://skfb.ly/pBNos | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |

"USS New Jersey BB-62" (https://skfb.ly/pBCoy) by SB-129 is licensed under Creative Commons Attribution
(http://creativecommons.org/licenses/by/4.0/). "Kirov-class cruiser" (https://skfb.ly/pBNos) by SB-129 is licensed under
Creative Commons Attribution (http://creativecommons.org/licenses/by/4.0/). Both have been modified as described above.
The pack's own battleship (`OP_Battleship`) is this project's work, generated by `generate_battleship.py`.

The rifles pack (`content/default-packs/rifles`) carries rifle models from Sketchfab in the retail M16's and AK47's places, converted
by `scripts/default-content/export_sketchfab_rifle.py` and `generate_rifle.py` (levelled, scaled to its real length, put
in the retail model's frame, reduced to four distance levels):

| Model | Author | Source | Licence |
| --- | --- | --- | --- |
| "M16 gun" | hwa021216 | https://sketchfab.com/3d-models/m16-gun-b0b838d9d187481f96bd9b60869220e3 | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |
| "Ak 47 (FREE MODEL)" | javadbayat | https://sketchfab.com/3d-models/ak-47-free-model-5fb2facca2a146beb1d1c9fa35b6a8ae | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |

This work is based on "M16 gun" (https://sketchfab.com/3d-models/m16-gun-b0b838d9d187481f96bd9b60869220e3) by hwa021216
(https://sketchfab.com/hwa021216) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).

This work is based on "Ak 47  (FREE MODEL)" (https://sketchfab.com/3d-models/ak-47-free-model-5fb2facca2a146beb1d1c9fa35b6a8ae)
by javadbayat (https://sketchfab.com/javadbayat) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).

The tanks pack (`content/default-packs/tanks`) carries tank models from Sketchfab as the visual levels of the retail
T-72 and M60, converted by `scripts/default-content/export_sketchfab_tank.py` and `generate_tank.py` (cut into the retail model's
animated parts, scaled to its real size, put in the retail model's frame, reduced to six levels):

| Model | Author | Source | Licence |
| --- | --- | --- | --- |
| "T72M1" | DustyMojito | https://sketchfab.com/3d-models/t72m1-e5c1edee1c27446c874bde41fa8c7911 | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |
| "M60 Patton Tank" | jesamabin | https://sketchfab.com/3d-models/m60-patton-tank-311239ed8cf44e29a1acd9d6a07fd9c2 | CC BY 4.0 (http://creativecommons.org/licenses/by/4.0/) |

This work is based on "T72M1" (https://sketchfab.com/3d-models/t72m1-e5c1edee1c27446c874bde41fa8c7911) by DustyMojito
(https://sketchfab.com/DustyMojito) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).

This work is based on "M60 Patton Tank" (https://sketchfab.com/3d-models/m60-patton-tank-311239ed8cf44e29a1acd9d6a07fd9c2)
by jesamabin (https://sketchfab.com/jesamabin) licensed under CC-BY-4.0 (http://creativecommons.org/licenses/by/4.0/).

The planes pack (A-10 models under CC BY-NC-SA 4.0) is not part of this source release.
