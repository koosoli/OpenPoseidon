# GroveGen: Grove Studio's tree generator in OpenPoseidon

GROVE-INGAME-GEN (docs/handover/GROVE-INGAME-GEN.md). The game export of Grove Studio, so the Grove tree packs are
built from the species text in this repository instead of being downloaded.

## Provenance

| path | from | license |
|---|---|---|
| `src/tree.rs`, `gamelod.rs`, `twigs.rs`, `mips.rs`, `poseidon.rs`, `catalog.rs`, `reference.rs`, `branch_wind.rs` | Grove Studio (owner's own, https://github.com/koosoli/grove-studio): 27a48bc + claude/grove-look7 14f0fc6 f3213bc 90853f1 0492481 + claude/grove-all 8d45ba8 f139378 a80c2a2 + claude/branch-wind 25bd3a7 | GPL-3.0-or-later |
| `src/agent.rs` | Grove Studio `src/agent.rs`, only `headless` for `--lod game` | GPL-3.0-or-later |
| `src/preview.rs` | Grove Studio `src/preview.rs`, only `leaf_rgba` and `leaf_surface_maps` | GPL-3.0-or-later |
| `species/` | Grove Studio `species/forest`, `species/singles` | GPL-3.0-or-later |
| `vendor/solstice-procgen` | Grove Studio's vendored Solstice procgen (SamG-Coder, MIT) | MIT |
| `vendor/solstice-asset`, `vendor/solstice-builder` | Solstice rev c347879d8f6b97a850db004ecfd6a9c5cf29768b (were git dependencies) | MIT |

Changes against Grove Studio 8d45ba8, kept minimal so the output stays byte-identical:

- `macroquad::prelude::` -> `crate::mq::` (a re-export of glam 0.30; the export used only macroquad's glam types).
- `log.rs` writes to stderr instead of `%LOCALAPPDATA%\Grove Studio\grove-studio.log`.
- No GUI, preview renderer (wgpu), grass, garden, ambience or MCP server.
- Determinism (GROVE-INGAME-GEN): every transcendental float call is `x.d_sin()` etc. (`src/detmath.rs` and a copy in
  each vendored Solstice crate: pure-Rust libm), glam's `libm` feature is on, and `gamelod.rs`'s trunk span map is a
  BTreeMap. Output differs from grove-studio's by float rounding; it is the same on every machine.
- GROVE-FROM-MEGAPLANTS (`design notes`), every one off by default and byte-identical at 0
  (keep them through a re-sync): `vendor/solstice-procgen/src/foliage/species.rs` reads and writes `level ...
  flatten=` and `leaves ... face_up= variant_by_shoot=` (`variant_by=shoot|leaf`); `foliage/tree.rs` `flatten_side`,
  `spray_hash` (shoots and leaves turned into their parent's horizontal plane, a spray's own colour variant, without
  touching the random stream); `src/twigs.rs` `ladder_with_sprays` / `spray_levels` (`--spray-level`: one plate per
  flat spray at mid and far, the classic far kept as `Ladder::shadow`); `src/poseidon.rs` `--leaf-thickness` (a vein
  and thickness mask in the leaf `_nohq` R). Variant species `species/forest-s1` (flat sprays only) and
  `species/forest-s3` (plus the Megaplants growth numbers) are not used by the default recipes.

- GROVE-TAPER (2026-11-18, not in Grove Studio): `src/twigs.rs` `image_flip`: a card drawing a representative group's
  image is mirrored to that card's own root side and up (they disagreed about half the time, which drew conifer limbs
  thick and cut open at the OUTER end of the card). Changes every twig-card level, so both packs regenerate once.

## This folder is the source of truth

The game grows its Grove trees from exactly what is in the repository: `engine/GroveGen` (the generator),
`engine/GroveGen/species` (species text) and `content/grove/recipes/*.json` (which stock model becomes which tree,
seeds, budgets, LOD ladder, photo bark). There are no baked packs to update any more. To change a tree:

- **a species' shape** (crown, levels, leaves, bark): edit its `.species` file here, or the preset's text in
  `src/catalog.rs` (the `solstice-*` presets). A recipe names a preset and, with `NAME@FILE` (singles) or
  `"species"` (forest), a species file that replaces the preset's text.
- **which preset a stock model gets, seeds, variants, budgets, near-leaf cap, fit**: `content/grove/recipes/
  singles.json` (`models`, `kinds`) and `trees.json` (`trees`, `mixes`, `blocks`, `forestBlock`).
- **generator behaviour** (meshing, LOD ladder, twig-card bake, P3D/PAA writing): `src/*.rs`. Grove Studio's names
  are kept, so a change can still be compared with or carried back to Grove Studio.
- Check: `cargo build --release -p grove-gen`, then `PoseidonTools grove build` (see GrovePack.hpp) for the pack and
  a look capture. Every change to these files changes the game's cache key, so every player regenerates once.
- When a change alters the C++ side's output for the same inputs (`ForestBlock.cpp`, `GrovePack.cpp`), bump
  `kGroveDriverRevision` in `engine/Poseidon/Asset/Formats/Procedural/GrovePack.hpp`.

### Re-syncing from Grove Studio (until everyone works here)

Generator work still happens on local Grove Studio branches (`claude/grove-all`, `claude/grove-look7`, ...). Only
**accepted** generator commits are carried over (the main session decides; a pack pinned in
`content/grove-packs/packs.json` names its generator commit). For each accepted commit:

1. In the Grove Studio checkout: `git diff <last synced>..<accepted> -- src/tree.rs src/gamelod.rs src/twigs.rs
   src/mips.rs src/poseidon.rs src/catalog.rs src/reference.rs src/preview.rs src/agent.rs vendor/solstice-procgen
   species/` -- the files this crate takes.
2. Apply it here: the seven modules verbatim (then `macroquad::prelude::` -> `crate::mq::`); `preview.rs` only
   inside `leaf_rgba` / `leaf_surface_maps`; `agent.rs` only new `--lod game` options in `headless`; species files
   as they are; recipe changes (new presets, budgets) into `content/grove/recipes`, not the Python scripts.
3. Record the new revision in `src/agent.rs` `GENERATOR` and in the provenance table below.
4. Gate: since the determinism change (libm instead of the C runtime, `src/detmath.rs`) grove-gen's bytes differ
   from grove-studio's by float rounding, so the gate is: the patch applies to the generator logic (keep the `d_*`
   calls -- a new `.sin()` etc. must be written `.d_sin()`), `PoseidonTools grove build` of both packs, and a look
   capture against the accepted pack at the GROVE-LOOK2 / GROVE-SINGLES poses.

## Use

    cargo build --release -p grove-gen
    grove-gen --headless --preset solstice-cwa-buk --species-file species/forest/forest-beech.species --seed 5101
              --lod game --prefix op_grove_trees --twig-cards --budgets 8000,3000,900,250 --near-leaves 150000
              --out beech_a.p3d

Same options as `grove-studio --headless --lod game`. The packs: `scripts/Build-GrovePacks.ps1` (run by
`scripts/Build-DefaultContent.ps1`).
