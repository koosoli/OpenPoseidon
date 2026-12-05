# @OP_Battleship

A battleship of our own, `OP_Battleship` (a `BigShip`) and its flagged versions `OP_Battleship_US` and
`OP_Battleship_SU`, for Conquest's warships (owner, 2026-10-27: "build the big
battle ship with new hull"). The game's own `BigShip` is a hull the size of an armoured car; from the command view it
could not be seen at all.

## Provenance

The ship is **code, not an asset**: `scripts/default-content/generate_battleship.py` lofts the hull from its station
curves and builds the turrets, superstructure, funnels and masts from primitives; its textures (hull paint, teak deck,
plating, roofs, flat colours) are procedural. No model, texture or drawing of any game or other source is used. Own
work of the OpenPoseidon project, GPL like the generator.

`scripts/Build-Battleship.ps1` (run by `Build-DefaultContent.ps1`) runs the generator and packs
`Mods/@OP_Battleship/AddOns/op_battleship.pbo` (prefix `op_battleship`) under `assets/`.

## The ship

* 168 m overall, 24 m beam; a raked stem and flared forecastle, a cruiser stern; three triple turrets (A and B forward,
  X aft, B and X superfiring), six twin secondary turrets, a tower bridge with its director and open bridge, two raked
  funnels, a tripod mainmast; a helipad on the quarterdeck; Measure 22 style paint (dark hull to the lowest deck edge,
  haze grey above, deck-blue roofs, teak decks).
* Flags: a flag proxy (`proxy:flag_alone_big.01`, named as the retail LST names it) at the main masthead. The engine flies the
  ship's side's flag there as cloth (Ship::GetShownFlagTexture, safety/claude/flag-cloth-v2: crewed, the commander's
  side; empty, the class's): `OP_Battleship_US` is side 1 (the US flag), `OP_Battleship_SU` side 0 (the Soviet flag),
  the base class side 2 (the Resistance's). Conquest gives WEST the US ship and EAST the Soviet one (config
  `<SIDE>warship`).
* At the helm (owner, 2026-10-28: "make that the gunship can be controlled by the player"): board from the main deck
  abreast the bridge or the helipad (a swimmer from alongside); the helmsman stands on the open bridge (the 1100 view
  LOD) and is not drawn; the third-person view sits behind and above her (`extCameraPosition`). Throttle and rudder
  set her speed (to 50 km/h) and rate of turn (to 3 degrees a second) at a big ship's pace (`Ship::SteerBigShip`; the
  2001 thrust model moved her 4 m in 30 s). Up to 12 passengers.
* The deck: the weather decks, house tops and helipad are a roadway; men stepping out walk on it and are carried
  (Ship::CarryRiders), also when Conquest sails her (`Ship::MoveCarrying`).
* The helicopter: Conquest puts the side's helicopter (`<SIDE>warshipHelicopter`: UH60, Mi17) on the pad once the hull
  has settled. It is lashed there (`Ship::Park`, held at its place on the deck, ignored by the hull's collisions)
  until someone takes its controls; then it is carried until it lifts off.
* LODs: three visual (13.9k / 6.6k / 3.1k triangles), the helm view, geometry and fire geometry (24 boxes, 6000 t), a roadway on
  the decks and house tops, memory points for the turrets and the bridge eye (`pilot`).
* Guns (owner, 2026-10-28: "make sure the canons can rotate and fire"): the three main turrets are a battery
  (`ShipBattery.cpp`): selections `op_turret_N` / `op_guns_N` turning about the memory axes `op_turret_N_axis` /
  `op_guns_N_axis`, each gun's `op_muzzle_N_K` / `op_breech_N_K`; config `batteryArc` (150 degrees each way of rest)
  and `batterySound[]`, and `GunFire` / `GunClouds` scaled up to a battleship's blast. Conquest's naval barrage trains
  them on the target (12 degrees a second), lays the guns for the range, and fires turret by turret -- flash, smoke,
  report, recoil -- with each round landing when its time of flight is up. Only the machine running the war (the
  server, or single player) animates them: a multiplayer client sees the turrets at rest.
* Floating: at 6000 t it is Ship.cpp's big-ship model, which floats the hull on patches at its lowest point with a rest
  draft of 4 x GeometrySphere / 80 (4.27 m here). The generator puts the keel that far under the design waterline, so
  the boot topping sits on the sea.
* Damage: `armor = 1000` like `BigShip`: two `LaserGuidedBomb`s (or an air strike) sink it.

## Testing

`scripts/Test-ConquestFeatures.ps1 -Only N` (section N-naval) puts both sides' warships on station with their
flags and helicopters, sails the WEST one (the helicopter must keep its place), fires her guns and sinks her; captures
`warship*.png`. `-Only S` (S-shipboard): a soldier takes the helm and drives and turns her with the keys (third person,
`ship-helm*.png`), steps out onto the deck and walks on it (`ship-deck*.png`). To look at the model
outside the game: `python scripts/default-content/generate_battleship.py --out <dir> --preview <dir>` also writes the
finest LOD as OBJ with its textures.

## Third-party models

Two of the pack's warships are Sketchfab models, licensed under Creative Commons Attribution 4.0
(http://creativecommons.org/licenses/by/4.0/), which allows redistribution and changes with credit. Their source data is
in `source/<ship>/` (made from the downloaded GLB by `scripts/default-content/export_sketchfab_ship.py`), turned into the
models at build time by `scripts/default-content/generate_sketchfab_ship.py`.

* `OP_NewJersey` (WEST's choice): "USS New Jersey BB-62" (https://skfb.ly/pBCoy) by SB-129 is licensed under Creative
  Commons Attribution (http://creativecommons.org/licenses/by/4.0/).
* `OP_Kirov` (EAST's choice): "Kirov-class cruiser" (https://skfb.ly/pBNos) by SB-129 is licensed under Creative Commons
  Attribution (http://creativecommons.org/licenses/by/4.0/).

Changes made to both: scaled to 0.8 of the real ship's length; turned into the engine's frame; the main turrets cut out
of the hull so they train and fire (the guns laid level); the hull reduced to three detail levels; the textures kept as
they are; the Kirov's own Ka-27 left out (Conquest parks the side's helicopter on the pad). Collision boxes, the deck
roadway, memory points and the flag mount are generated by this project. Neither licence carries a NonCommercial or
NoDerivatives term.

In Conquest (owner, 2026-10-28) WEST can build the New Jersey or `OP_Battleship_US`, EAST the Kirov or
`OP_Battleship_SU`; all three play alike (price, build time, armour, barrage), only their looks differ.
