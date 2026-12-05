# @OP_Jet

An F-16C as a plane of its own, `OP_F16` (owner, 2026-11-21: "SmartImposter has also a jet. Can you port that and make
it possible in the whole world rendering menu to spawn inside the jet in the air"). The WHOLE WORLD menu's
**Start in the jet (in the air)** (off by default, kept in `world-stream/whole-world-jet.cfg`) puts the player in it,
level at 1500 m above the ground at 250 m/s.

- **Model:** `scripts/default-content/f16/make_f16.py` + `f16_paint.py`, our re-implementation of SmartImposter's
  procedural F-16C generator (MIT, Copyright (c) 2026 SamG-Coder; THIRD_PARTY_NOTICES.md 1.8b). It is built from
  published dimensions and a digitised three-view, entirely in code: no third-party model or texture files.
- **Source here:** `source/f16` (mesh.npz, meta.json, the skin's albedo and `_nohq` normal map, the flat materials), from
  `export_f16_plane.py` run on make_f16.py's output. Regenerate (Blender) only when the model changes:

  ```
  blender -b --factory-startup --python scripts/default-content/f16/make_f16.py -- <tmp>
  blender -b --factory-startup --python scripts/default-content/f16/export_f16_plane.py -- <tmp> content/default-packs/jet/source
  ```
- **Pack:** `scripts/Build-Jet.ps1` (`generate_jet.py`): every level of the retail Su-25 (`AddOns\su25.pbo`) but the
  visual ones and the pilot's view is kept -- geometry and its mass, fire geometry, memory points, land contact -- so it
  flies with the engine's own flight model (`Airplane`) and the Su-25's config; the flaperons, stabilators and rudder move
  as the Su-25's ailerons, elevators and rudder, on hinges measured on the F-16. Its `maxSpeed` is 1470 km/h.
- **Known limits:** the F-16 is built in flight with no landing gear, so on a runway it rests 0.6 m above the ground on
  the Su-25's invisible wheels; its collision geometry is the Su-25's (14.4 m span against the F-16's 9.45 m); the
  Su-25's Ch-29 missiles are not hung (the F-16 carries its own AIM-120 shapes on the wing tips, not as weapons).
