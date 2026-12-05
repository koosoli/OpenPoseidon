# assets\arsenal: the arsenal's own scenes

Open Poseidon's Virtual Arsenal (`engine/Poseidon/UI/OPArsenal`) opens from the main menu's
**ARSENAL** entry into one of these missions; its `init.sqs` opens the arsenal on the player
(`opArsenal player`), and the action menu's "Arsenal" opens it again once closed.

- `OPArsenal.Intro` -- CWA's desert island, a CWA soldier (CWA alone, `--arma1`, `--arma2`).
- `OPArsenalA3.VR` -- Arma 3's VR world and an Arma 3 soldier (`--arma3`): Arma 3's uniforms need
  an Arma 3 body.

Own work, no game data. Deployed by `scripts/Deploy.ps1` (assets/arsenal), shipped by
`scripts/Package-Share.ps1` with the rest of dist\assets.

`icons\` -- the arsenal's tab icons (one per category, white silhouettes the engine tints), drawn by
`scripts/default-content/make_arsenal_icons.py` from simple shapes (own work, CC0); `.png` is the
source, `.paa` (DXT5, `paa_dxt5.py`) what the game loads.
