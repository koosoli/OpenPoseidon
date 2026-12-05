# @OP_VFXWeapons

Test weapons for the VFX project (owner, 2026-11-21): the six weapons of RedefineFX's "Niagara MCP 5.9" destruction
playground (Jesse Pitela), rebuilt so the effects can be tried in the game -- the rocket launcher first, then pillar
destruction, heat laser, laser wall cutting, radial demolition gun and gravity gun.

| Class | What it is |
| --- | --- |
| `OP_VFX_RocketLauncher` | Rifle-held launcher, 12 rockets a magazine, about one a second |
| `OP_VFX_Rocket` (CfgAmmo) | Slow (35-55 m/s), unguided rocket glowing yellow-orange (`opLightColor`), a LAW's blast |

Own classes only, no retail class changed. The launcher's model is the pack's own, made from boxes and tubes by
`scripts/default-content/generate_vfx_launcher.py` (dark gunmetal, orange light strips), in the M16's weapon frame.
Built by `scripts/Build-VFXWeapons.ps1`; the test mission `dev-missions/vfx-raketenwerfer.eden` ships in the pack.

No third-party content. The reference clip is used for analysis only and is not part of the pack.
