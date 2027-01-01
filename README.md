# Open Poseidon Engine

<p align="center">
  <img src="screenshots/OpenPoseidonEngine.png" alt="Open Poseidon Engine logo" width="360">
</p>

**Open Poseidon Engine is an open-source Arma engine: a fork of the open-source
*Arma: Cold War Assault* (*Operation Flashpoint*, 2001) engine, modernised for today.**

Open Poseidon Engine brings modern engine features to Operation Flashpoint / Arma:
Cold War Assault: WGPU/Vulkan rendering, a whole-Earth world you can fly from the
ground into space, volumetric fire, smoke, fog and clouds, an FFT ocean with
underwater life, Box3D physics with ragdolls, new infantry animations,
experimental Arma 1, 2 and 3 missions with their own menus, and squad mates you
can talk to through a language model. It is a community continuation of the
original engine, with expanded gameplay, terrain editing and content support.
It requires your own game data and is not a complete game or an official
Bohemia Interactive product.

[![Sponsor on GitHub](https://img.shields.io/badge/Sponsor-GitHub%20Sponsors-ea4aaa?logo=githubsponsors&logoColor=white)](https://github.com/sponsors/koosoli)
[![Buy Me a Coffee](https://img.shields.io/badge/Buy%20me%20a%20coffee-support-ffdd00?logo=buymeacoffee&logoColor=black)](https://buymeacoffee.com/koosoli)

**Website:** <https://koosoli.github.io/OpenPoseidon/> (features, videos, gallery)

**Community:** [Facebook group](https://www.facebook.com/groups/1570865414587379/)

> [!TIP]
> **Don't want to compile? Ready-to-play Windows builds are waiting for you.**
> Sponsors get access to our private builds repository,
> [OpenPoseidon-Builds](https://github.com/OpenPoseidon/OpenPoseidon-Builds/releases),
> with tested, precompiled releases. Become a member through
> [GitHub Sponsors](https://github.com/sponsors/koosoli) for a small monthly
> contribution: you get the builds and directly help fund the project's
> development, testing and build distribution. Building from source stays free,
> and your rights under the software licences are the same either way.

**Open Poseidon Engine** is a modernization-focused fork of the classic Poseidon engine
behind *Arma: Cold War Assault* / *Operation Flashpoint: Cold War Crisis*.
Its goal is simple: make this landmark 2001 game feel as modern as possible
while preserving compatibility with the original assets, data formats, missions,
and gameplay.

> This is an independent community project and is not an official Bohemia
> Interactive product.

## Videos

The [OpenPoseidonEngine playlist on YouTube](https://www.youtube.com/playlist?list=PLLTD3UF6q-F8) (9 videos): new assets, Conquest mode, whole-world rendering, Tidewater, physics and snow, NPC chat and more.

<p align="center">
  <a href="https://www.youtube.com/watch?v=F8TvtaL1yws&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/F8TvtaL1yws/hqdefault.jpg" alt="Open Poseidon - New Assets" width="32%"></a>
  <a href="https://www.youtube.com/watch?v=KjLibv8S9OI&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/KjLibv8S9OI/hqdefault.jpg" alt="Open Poseidon - Conquest Mode" width="32%"></a>
  <a href="https://www.youtube.com/watch?v=3t8yJT155cw&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/3t8yJT155cw/hqdefault.jpg" alt="Open Poseidon - Whole World Rendering" width="32%"></a>
  <a href="https://www.youtube.com/watch?v=ztxHAaOBrno&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/ztxHAaOBrno/hqdefault.jpg" alt="Open Poseidon - Whole World Rendering v2" width="32%"></a>
  <a href="https://www.youtube.com/watch?v=4_CRKipe2aY&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/4_CRKipe2aY/hqdefault.jpg" alt="Open Poseidon - Tidewater boat and whales" width="32%"></a>
  <a href="https://www.youtube.com/watch?v=WYRXWZ7GCT4&list=PLLTD3UF6q-F8"><img src="https://img.youtube.com/vi/WYRXWZ7GCT4/hqdefault.jpg" alt="Open Poseidon - NPC Chat" width="32%"></a>
</p>

## Playing a precompiled build

1. **You need the original game.** Open Poseidon runs on top of your own copy of
   *Arma: Cold War Assault* (Steam or GOG) or *Operation Flashpoint*. It does not
   include the game's data, so the game must be installed first.
2. **Unpack the download** and **drag its contents into the game's installation
   folder**, next to the game's own `.exe`: `OpenPoseidon.exe`,
   `wgpu_renderer.dll` and the `assets` folder. Nothing of the original game is
   overwritten, and the original game still starts as before.
3. **Start `OpenPoseidon.exe`** from that folder. If Windows reports a missing
   `MSVCP140` or `VCRUNTIME140` file, install Microsoft's
   [Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).
4. **Optional, for the modern main and options menus:** install the free
   *Arma: Cold War Assault Remastered Demo* from Steam, then run
   `assets\Install-Menus.cmd` once. It copies the Demo's menu resources into the
   `assets` folder. Without it the game uses the classic menus.

To play Arma 1, 2, 3, DayZ or Reforger content you also need those games
installed; their files are loaded in place from their own folders.

## What Open Poseidon Engine adds

Open Poseidon Engine develops a modern [wgpu](https://wgpu.rs/)-based renderer alongside
the legacy OpenGL renderer, while retaining original OFP content and gameplay.
The current engine includes:

**Highlights at a glance**

- **New Conquest mode:** command a whole war on Everon from a strategy camera, or drop
  into any of your soldiers and fight it yourself.
- **AI that no longer sees through cover:** trees, bushes, tall grass and snow now hide a
  soldier from the AI the way they hide him from a player.
- **Forests of high-detail Grove trees** (about 400,000 triangles per tree), carried by
  Nanite-like clustered level of detail and GPU-driven culling. Trees break and fall
  when hit.
- **Parallax mapping on the ground:** every ground texture, road and forest floor has
  real relief, and boot prints press into it.
- **Real vehicle tracks:** wheels and tracks leave ruts and dust trails in dry soil and
  ruts in mud.
- **Depth of field** for optics, menus and cinematic views.
- **A new mission editor** in the style of VBS1 Remastered, with undo/redo, compositions
  and a mission check; the classic editor is still there.
- **Ray tracing (new):** on GPUs with hardware ray queries (Vulkan ray query or Direct3D 12
  DXR 1.1: RTX 20 series and newer, Radeon RX 6000 and newer, Intel Arc) the sun shadow near the
  camera and the diffuse global illumination are ray traced, so sunlight bouncing through a window
  lights a room and bounce light takes the colour of the surfaces. Automatic where supported;
  `WGR_RAYTRACING=0` turns it off. Other GPUs keep the screen-space and probe paths.
- **Ray-traced lighting is part of a wider look:** volumetric clouds and fog,
  a Tidewater ocean, and the Earth as a whole world you can fly around.
- **Arma 1, 2, 3, Reforger and DayZ content** loads from the original game folders,
  including Arma 3 gear, ammunition, sounds and an arsenal.

<p align="center">
  <img src="screenshots/conquest-1.jpg" alt="Conquest mode: a tank advancing through a field with the strategy HUD" width="49%"> <img src="screenshots/raytraced-interior.jpg" alt="Ray-traced indirect light: sunlight through a doorway lighting a room" width="49%">
  <br><em>Conquest mode · Ray-traced indirect light indoors</em>
</p>

<p align="center">
  <img src="screenshots/raytraced-cafe.jpg" alt="Ray tracing: low evening sun through the windows of a village pub" width="100%">
  <img src="screenshots/raytraced-bedroom.jpg" alt="Ray tracing: daylight enters a village house only through its windows and door" width="100%">
  <br><em>Ray tracing: evening sun through the windows of a village pub · daylight enters only through windows and doors</em>
</p>

The screenshots below are development captures using locally installed game content; imported maps and assets are not included with the engine.

#### Worlds and content

> **No conversion, no copying.** Arma 1, 2, 3, DayZ and Reforger content loads
> straight from the original game's own installation folder. Point the engine at
> your installed game and play it in place: nothing is converted into a separate
> copy beforehand, and none of those games' files ship with Open Poseidon.

<p align="center">
  <img src="screenshots/arma3-mission.png" alt="An Arma 3 mission paused on its native menu, with an Arma 3 vehicle and base" width="49%"> <img src="screenshots/wholeworldrendering.png" alt="The Earth seen from orbit, with the day/night line across Europe" width="49%">
  <br><em>Arma 3 mission with its own pause menu · Whole-world rendering</em>
</p>

- **Arma 1, 2 and 3 missions (experimental):** missions and campaigns from your
  own Arma installations start from their native main menus, pause screens and
  mission dialogs, with their own weapons, sounds, voices, animals, scripted
  state machines and conversations. Arma 1 support is the furthest along: its
  missions bring their own weapons, sights, magazines, shot sounds, vehicles with
  their own sounds and gun points, the Arma 1 equipment slots and its stringtables,
  and Arma 1 units, vehicles and objects can be placed in the mission editor. Many missions play from start to finish; others
  still stop at missing script commands or content.
- **Whole-world rendering:** fly from the ground to orbit over the whole Earth,
  built from real elevation and imagery streamed at runtime. Mountains cast
  shadows across the ground, the sea is drawn out to the horizon, valleys fill
  with fog and snowlines follow the season. A real-time Moon has its own relief and
  craters, and the Earth hangs in its sky. A scripted ICBM can be flown across the
  globe with a follow camera. The near ground is Creative Commons material scans picked
  by land cover (with parallax relief), elevation comes from 30 m GLO-30 data, coastlines,
  roads with car traffic, building facades, ground snow and the prevailing wind follow
  real data, and jets leave contrails.
  Arma 3 content adds its own gear (uniforms, vests, backpacks, goggles, night vision and
  head items are worn and drawn), per-container inventory, hit points from the weapon
  and vehicle configs, face animation and lip sync on Arma 3 heads, and the optic on a
  weapon's top slot. Arma 2 and 3 weapons recoil on their own curves and fire with their
  own per-round shot sounds; Arma 1 crews look through their own optics. Arma 3 rounds
  carry Arma 3's own damage, flight, fire modes, rate of fire and muzzle velocity, with
  every layer of the shot sound, reloads, dry clicks, hits and fly-by cracks; hits reach
  a soldier's hit zones and can leave him unconscious, and ropes and sling loading work
  from script.
- **Open Poseidon Arsenal:** a Virtual Arsenal screen for building a loadout from the
  installed Arma 1, 2 and 3 equipment, with weapons and magazines, uniforms, vests,
  backpacks, headgear and the Face and Voice tabs, shown on a live soldier.
<p align="center">
  <img src="screenshots/conquest-2.jpg" alt="Conquest mode: a warship offshore and the deploy panel" width="49%"> <img src="screenshots/conquest-3.jpg" alt="Conquest mode: tanks advancing through fields and a flower meadow" width="49%">
  <br><em>Conquest mode: deploy panel and warship · tanks in the meadow</em>
</p>

- **Conquest mode (new, default content pack):** a full war on Everon that mixes a
  real-time strategy commander with the first-person soldier, started from the main
  menu. Two sides fight over the island's villages with base building, production
  queues, supply lines, and Resistance and civilians caught in between.
  - *Command from above or fight on the ground:* a strategy camera with squad cards and
    an assets list, orders by map or push-to-talk radio, and at any moment you can drop
    into any of your soldiers and play him yourself; when you leave him he rejoins his
    squad under the AI.
  - *Support:* air strikes, A-10 air cover that holds a point low with its gun,
    paradrops and helicopter pickups, and the guns of a walkable battleship (USS New
    Jersey for BLUFOR, Kirov for OPFOR) whose helm you can take.
  - *Commanders:* the built-in AI plans for both sides; an optional language-model
    commander reviews that plan, keeps or changes it, and speaks its radio traffic in
    its own words (the standard plan stands if it does not answer in time).
  - Saved games carry the whole war, and the mode runs in multiplayer.
- **Arma 1, 2, 3, Reforger and DayZ terrains:** locally installed worlds load
  with their own buildings, vegetation, roads, materials and far-distance trees.
  Reforger worlds stream natively. Imported terrain opens in the native OFP mission
  editor with OFP units.
- **Island Editor and OFP Fusion:** a terrain editor with no object limit, and an
  archipelago built from all five locally installed classic islands.

<p align="center">
  <img src="screenshots/moon.jpg" alt="Cratered lunar ground with the Earth above the horizon" width="49%"> <img src="screenshots/reforger.jpg" alt="A Reforger landscape of fields, forests and coast from the air" width="49%">
  <br><em>The Moon, with the Earth in its sky · Arma Reforger terrain</em>
</p>

#### Rendering

<p align="center">
  <img src="screenshots/GTAO.png" alt="Ambient occlusion and directional light inside a building" width="49%"> <img src="screenshots/newshadowsystem.png" alt="Village lights and shadows in rainy night conditions" width="49%">
  <br><em>GTAO and interior shading · Night lighting and shadows</em>
</p>

- **Vulkan rendering through WGPU:** Vulkan support on Windows and Linux,
  alongside Direct3D 12 on Windows. The active API depends on the platform,
  GPU and driver.
- **GTAO:** screen-space ambient occlusion and bent-normal ambient shading,
  with live developer controls and diagnostic views.
- **Global illumination (GI):** a local irradiance probe grid combines indirect
  sky lighting with coloured sunlight bounced from nearby surfaces.
- **Lighting and shadows:** dynamic sun/local-light shadows, contact shadows,
  muzzle illumination, atmospheric light scattering and script-created lights
  (Arma 2/3 light commands).
- **Vehicle paint and reflections:** clear-coat paint that reflects the sky and
  the lit ground, with screen-space reflections; glass, chrome and instruments
  are told apart from paint.
- **Volumetric clouds and procedural sky:** overcast controls shared with Zeus,
  stars, the Milky Way and cloud shadows affecting terrain, objects, grass and water.
- **Layered volumetric fog:** adjustable lower/upper heights, density, patchiness,
  valley/mountain presets, live controls, reset and a legacy-fog option. Local
  light scattering supports night lights and the player's torch.
- **Grove trees and forests:** every Operation Flashpoint tree and bush is replaced by a
  procedurally grown tree from the bundled Grove generator, with mixed stands by
  region, seasonal leaves (autumn litter, bare winter crowns), wind-driven leaf flutter
  and falling leaves, a baked crown shadow, and far forests drawn as voxel and
  impostor layers. Each tree carries about 400,000 triangles, and the renderer was
  reworked to carry whole forests of them with Nanite-like techniques (clustered
  geometry with per-cluster level of detail and GPU-driven culling). A forest floor of
  real material scans with parallax relief, undergrowth and mossy rocks sits under them.

  <img src="screenshots/grove-forest.jpg" alt="Looking up through a dense Grove forest, light falling between tall trunks over undergrowth" width="70%">

<p align="center">
  <img src="screenshots/parallax-mapping.jpg" alt="Parallax-mapped desert sand ripples" width="70%">
  <br><em>Parallax mapping: desert sand ripples</em>
</p>

- **Ground and surface materials:** photo-based ground for the classic islands with
  parallax relief on every ground type, boot prints and vehicle ruts that press into
  it, parallax road surfaces with wear and patches, and scanned building, rock and
  wall textures with normals. Rain wets streets, vehicles and windows.
- **Ray-traced sun shadows, diffuse GI and volume reflections:** on GPUs that support
  ray queries the sun shadow near the camera and indirect light are traced; reflections
  fall back to the voxel GI scene instead of the sky. Other GPUs use the screen-space
  and cascade paths unchanged.
- **GPU-driven trees:** dense forests, including Arma 3 and DayZ vegetation, are
  culled and drawn on the GPU.
- **Upscaling:** AMD FSR 1 and an optional local NVIDIA DLSS integration.
  The proprietary NGX SDK/runtime is not bundled; distributable builds disable
  DLSS. Its availability depends on build configuration and compatible hardware.

<p align="center">
  <img src="screenshots/volumetricfog.png" alt="Low fog layers across island valleys" width="70%">
  <br><em>Layered volumetric fog</em>
</p>

#### Fire, smoke and destruction

<p align="center">
  <img src="screenshots/volumetric-crators-newfire-smoke.png" alt="A burning wreck under a black smoke column beside a fresh impact crater" width="70%">
  <br><em>Volumetric fire, smoke and an impact crater</em>
</p>

- **Volumetric fire and smoke:** a new fire and smoke system. Explosions start with a
  fireball, wrecks burn with flames that lean in the wind, and black smoke columns
  rise, drift and linger long after the fire. Smoke has buoyancy and wind
  response, self-shadowing and scene shadows, and room/portal-aware containment
  against walls, floors and ceilings, with flow through doorways. Containment
  depends on the building geometry/topology available to the engine.
- **Volumetric impact craters:** explosions dig real craters into the terrain,
  with thrown-out earth around the rim.
- **Explosions:** fireballs that break into fingers of fire, soot-grey smoke and
  dust ropes, shock waves that bend the picture, push parachutes and light objects,
  and screen shake. Falling pillars and walls shed splinters, sparks and dust.
- **Holes in walls:** bullets and explosions break physical holes into walls.
- **Destructible terrain and editor:** brush deformation, small cuts,
  horizontal caves/tunnels, sinkholes, straight and tank trenches, and excavation
  selection/rotation/deletion. This extends terrain holes; it is not a general
  voxel-world simulation.
- **Trees fall:** a tree hit by a vehicle or a blast breaks and falls, taking its crown
  and shadow with it (ported from VBS1 Remastered).
- **Vehicles:** dust ruts in dry soil and a dust film on vehicles, smoke launchers and
  infrared decoy flares, thermal imaging with a material heat model, snow melt
  and meltwater, and missiles that stay visible at speed.
- **Combat effects:** muzzle flashes that light the shooter and the surroundings,
  ground explosions, snow bullet tracks and helicopter ground downwash particles.

<p align="center">
  <img src="screenshots/destrucableterrain.jpg" alt="Deep terrain deformation near a village road" width="70%">
  <br><em>Destructible terrain</em>
</p>

#### Water, weather and wildlife

<p align="center">
  <img src="screenshots/wildlife.jpg" alt="Schools of fish over a rocky sea floor below the wave surface" width="49%"> <img src="screenshots/newocean.png" alt="Tidewater ocean waves and shoreline" width="49%">
  <br><em>Procedural fish schools · Tidewater ocean</em>
</p>

- **Tidewater ocean:** FFT waves, shoreline wetness, reflections, foam, wakes,
  spray, underwater rendering and caustics; projectile/explosion and helicopter
  interactions. Boats are rigid bodies that float at a real draft on the drawn
  waves and leave ripples.
- **Procedurally generated wildlife and coastline:** schools of fish gather around
  you under water. The sea floor has real depth, rocks and corals, and beaches
  get rippled sand, stones and driftwood. Surf, gulls, terns and whales are heard
  around the coast.
- **Water zones:** rooms and shafts can be dry, sealed or flooded with their own water
  level (script commands such as `addWaterZone`, `setWaterZoneLevel`): no sea in dry
  rooms, correct swimming and an underwater view inside.
- **Procedural grass:** travelling gust fronts, spatial wind variation,
  meadow plants and flowers in the near ring, configurable coverage and player/vehicle/explosion/downwash interactions.
- **Weather and puddles:** rain collects in puddles with ripples and drains away
  again, with wet ground and clothing, surface snow and terrain contact depressions.
- **Snow depth and deformation:** compressed foot/vehicle tracks and projectile
  marks in depth-bearing ground snow, alongside roof and vegetation snow cover.
- **Mud:** MudRunner-style mud with ruts, rolling resistance and mud thrown from
  wheels and tank tracks.

<p align="center">
  <img src="screenshots/puddles.png" alt="A rain puddle with ripples on rippled beach sand, with stones and driftwood" width="32%"> <img src="screenshots/volumetricsnow.png" alt="Snow cover with compressed vehicle tracks" width="32%"> <img src="screenshots/newgrass.png" alt="Procedural grass across a rolling meadow" width="32%">
  <br><em>Rain puddles, beach sand and driftwood · Snow depth and vehicle tracks · Wind-driven procedural grass</em>
</p>

#### Soldiers, AI and gameplay

<p align="center">
  <img src="screenshots/box3d.png" alt="Box3D wall and rigid-body test scene" width="70%">
  <br><em>Box3D physics</em>
</p>

- **NPC chat (experimental):** talk to your squad, nearby soldiers, civilians and
  HQ by typing or by voice. A language model of your choice answers in character,
  using a live picture of the situation and the mission briefing. Hosted
  providers and fully local models (Ollama or any OpenAI-compatible server) are
  supported. Replies are spoken in 3D at the speaker, or over the radio. Orders
  you give in plain words (follow, hold, move, cover, engage, get in and more)
  run through the game's own commands; model output is never run as script. API
  keys stay on your computer.
- **New infantry animations:** seamless reloading while walking, leaning around
  corners (Q/E), jumping with a soft landing, swimming, and diving and surfacing.
- **AI senses:** soldiers see through a field-of-view model that counts grass, snow,
  foliage and bushes between them and a target, and stock missions keep the 2001 view
  distance. A field-of-view fan tool in the developer panel shows what an AI sees.
- **Improved AI:** gunfire hearing/reporting, immediate orders and near-miss
  suppression. Soldiers remember where danger came from and search there, turn
  on whoever is shooting at them, look out from cover, avoid cover where a
  squad mate was hit and run from live grenades. Optional gradual spotting and
  cover/flank/search behavior. Behavior switches are configuration-dependent;
  this is not a universal new navigation system or complete replacement AI.
- **Physical inventory (single player):** open with **Tab ↹** on foot (**O** in vehicle control seats) for vicinity cargo,
  drag/drop, equipped slots and weight/volume budgets; **K** opens inventory
  settings, including optional bearing callouts, a bearing readout and
  grenade-launcher ground-range estimates. Includes 17 original realistic
  equipment icons; addon pictures and labelled tiles remain fallbacks.
  Multiplayer keeps classic Gear; Dev Tools and Zeus are disabled in multiplayer.
- **Box3D physics and articulated ragdolls:** jointed character bodies, death and
  explosion reactions, and bullet reactivation of supported runtime corpses.
  Automatic ragdolls default to on, with a Physics developer-tab toggle.
- **Firing from vehicles (FFV):** personal-rifle fire from configured passenger
  seats, aiming arcs, reload and action-menu Ready/Stow controls. Stock Jeep
  coverage is validated; other seats, weapon families and multiplayer are limited.
- **Steam Audio (default audio backend):** Valve's Steam Audio places every
  3D sound around you with binaural (HRTF) spatialisation, so headphones tell
  you where a shot or an engine is. Sounds are muffled by terrain and buildings
  between you and the source, rooms and surroundings add their own reverb, and
  diving brings underwater sound. The sea has its own soundscape: surf wave by
  wave, gulls, terns, whales and boat engines. The classic OpenAL backend
  remains available.

#### Engine and tools

- **Satellite terrain textures (satmaps):** authored satellite layers and an
  automatic classic-world far-colour bake incorporating static roofs/vegetation.
  This is a ground colour representation, not a replacement for live object LODs.
- **Local content browser and editor:** terrain discovery for installed Arma
  1/2/3, DayZ and Reforger content, partial format conversion and selected vehicle
  bridges.
- **Streaming and developer tools:** geometry/residency work, GPU timings,
  debug views, test harnesses and Zeus freefly/unit placement.
- **Mission editor:** the VBS1 Remastered style mission editor (undo/redo, composition
  templates, mission check, NATO tactical symbols and trigger zones) is the default;
  the classic editor stays selectable.
- **Load times and streaming:** the world's models are parsed and converted on worker
  threads, shader pipelines are cached on disk and warmed behind the loading screen,
  and the far-forest atlases are block-compressed with a disk cache.
- **Multithreading:** enkiTS worker jobs for selected terrain/cache, texture
  conversion and audio work, plus asynchronous streaming and pipeline builds.
  This does not imply that every simulation/rendering operation runs on its own thread.

These features are at different stages of acceptance. Dense/aerial fog can still
show visible patterns; strong torch shafts are not visually accepted. Ragdoll
tests cover 37 locally present stock models, with two Camel pilot post-hit
settlement failures and remaining posture/save/network/budget limits. Weather
materials and modern-game material/LOD conversion still need visual refinement.
There is no claim of universal addon-rig support or complete modern-game import.
Arma 1, 2 and 3 missions are experimental: some still stop at missing script
commands or content, and they need your own Arma installations. Whole-world
rendering streams public elevation and imagery data and needs an internet
connection. NPC chat needs a language-model provider or a local model server of
your choice.

## Project lineage

Open Poseidon Engine is a fork of [paavohuhtala/CWR-CE](https://github.com/paavohuhtala/CWR-CE),
which is itself a fork of [ofpisnotdead-com/CWR-CE](https://github.com/ofpisnotdead-com/CWR-CE).
That community project continues Bohemia Interactive's official source release of
the original Poseidon engine. This fork builds on the work of all of those
projects and the Operation Flashpoint / Arma community that has kept the game
alive for more than two decades.

Ideas, algorithms and some code were adapted, with credit, from other open projects:
the VBS1 Remastered fork of the Poseidon engine (editor, thermal imaging, snow melt,
dust ruts, job system and render techniques), SmartImposter and SmartImposter-WebGPU
(Whole World ground, cities, roads, impostors, canopy shading, lawn), Tidewater
(ocean, whale and sea sounds), Grove Studio and Solstice (procedural trees), and the
Jendersie and d'Eon cloud phase function. Models and textures from Poly Haven, Fab
and Sketchfab authors are credited in [CREDITS.md](CREDITS.md) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

### Step-by-step Guides

See [BUILDING.md](BUILDING.md) for building this repository. The upstream project also has step-by-step guides for
[Linux](https://github.com/ofpisnotdead-com/CWR-CE/blob/main/docs/build/linux.md) and
[Windows](https://github.com/ofpisnotdead-com/CWR-CE/blob/main/docs/build/win.md).

### Development Builds

Precompiled Windows builds are available to sponsors in
[OpenPoseidon-Builds](https://github.com/OpenPoseidon/OpenPoseidon-Builds/releases);
become a member through [GitHub Sponsors](https://github.com/sponsors/koosoli) to get access.

## Support the project

Much of this work involves long-running renderer development, testing on legacy
assets, and AI-assisted code exploration. If you would like to support the work,
funds go toward API usage and direct development costs for Open Poseidon Engine.

Use the GitHub Sponsors or Buy Me a Coffee buttons above to support the project.

## Quick start

### Requirements

- [Clang](https://clang.llvm.org/)
- [CMake](https://cmake.org/)
- [Ninja](https://ninja-build.org/)
- [vcpkg](https://vcpkg.io/)

### Build the Windows client with default content

Install the original game first. Use a full checkout of the repository and run
the following commands in PowerShell from the repository root.

```powershell
winget install Ccache.Ccache Kitware.CMake LLVM.LLVM Ninja-build.Ninja PolarGoose.ClangFormat
winget install Microsoft.VisualStudio.BuildTools --custom '"--add Microsoft.VisualStudio.Workload.VCTools;includeRecommended"'
```

Set up [vcpkg](https://learn.microsoft.com/en-us/vcpkg/get_started/get-started?pivots=shell-powershell)
and set `VCPKG_ROOT` to your vcpkg checkout. Install [Rust with Cargo](https://rustup.rs/)
and [Python 3](https://www.python.org/downloads/windows/). Open a fresh Developer
PowerShell so the Windows SDK tools, including `mt.exe`, are on your path.

```powershell
python -m pip install numpy pillow scipy
.\scripts\Build.ps1 -Preset win-x64-clang-rwdi -Target PoseidonGame
```

[Build.ps1](scripts/Build.ps1) builds the game and PoseidonTools, then runs
[Build-DefaultContent.ps1](scripts/Build-DefaultContent.ps1). Let packaging finish.
Building only the CMake target `PoseidonGame` skips the generated packs. The game
can still start without the grass and forest floor materials that provide
parallax relief.

### Check the build and install it

For the preset above, check these files before copying. The checks cover the
renderer, a grass blade texture, the ground material pack and the Grove tree generator.

```powershell
$dist = '.\dist\x64-win-rwdi'
foreach ($file in @(
    'OpenPoseidon.exe'
    'wgpu_renderer.dll'
    'assets\grass\meadow-grass-blade-0.png'
    'assets\Mods\@OP_VisualUpgrade\AddOns\op_ground_materials.pbo'
    'assets\grove\grove-gen.exe'
)) {
    $path = Join-Path $dist $file
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) { throw "Missing $path" }
}
```

1. Close the game. Back up any existing Open Poseidon installation or custom assets.
2. From `dist/x64-win-rwdi/`, copy `OpenPoseidon.exe`, the runtime DLLs
   (including `wgpu_renderer.dll`) and the **entire `assets` folder** into the
   game directory next to the original game executable. Preserve subfolders.
   For an update, replace the matching Open Poseidon files together.
3. Launch `OpenPoseidon.exe`. Allow time for Grove to generate trees on first
   use. If the terrain looks flat, check that the material pack above exists
   under the installed game's `assets` folder too.

The [default packs](content/default-packs/README.md) include textures, models
and other enhancements. Some packs require separately installed game data or
explicit activation. See the [packaging script](scripts/Build-DefaultContent.ps1)
for these conditions. A source build does not include the original game or
content from other Arma titles.

### CMake only (development)

Use this shorter build when you already have the content or only need the
binaries. For an SDK error such as `CMAKE_MT-NOTFOUND`, check that `mt.exe`
is available in your Developer PowerShell.

```powershell
cmake --preset win-x64-clang-rwdi
cmake --build build/win-x64-clang-rwdi --target PoseidonGame
```

On macOS, use the matching `macos-arm64-clang-rwdi` or `macos-x64-clang-rwdi` preset.

- [Apps](apps/README.md) - executable targets
- [Engine](engine/README.md) - engine libraries and Rust Trident tooling
- [Master server tools](mserver/README.md) - Rust service and CLI crates
- [Tests](tests/README.md) - test source trees; CI currently compiles them only
- `cmake/` - presets, toolchains, vcpkg triplets, and overlay ports
- `docs/` - auxiliary documentation
- `docker/` - container support for service and runtime environments
- `packages/` - ignored local game data staging area
- `resources/` - application icon resources
- `thirdparty/` - vendored third-party headers and sources

For Linux, use the matching `linux-x64-clang-rwdi` preset.

### Run with the WGPU renderer

Copy both the executable and `wgpu_renderer.dll` from the build output to a local
game installation, then launch from that installation directory:

```powershell
.\OpenPoseidon.exe --render wgpu --window --dev
```

Both binaries must come from the same build. Game data is separate from this
repository; the free
[*Arma: Cold War Assault Remastered* Demo](https://store.steampowered.com/app/4819000/Arma_Cold_War_Assault_Remastered_Demo/)
is suitable for local testing.

## Repository layout

- [apps](apps/README.md) — executable targets
- [engine](engine/README.md) — engine libraries and rendering backends
- [mserver](mserver/README.md) — master-server tools
- [tests](tests/README.md) — test source trees
- `cmake/` — presets, toolchains, and vcpkg configuration
- `resources/` — application resources
- `thirdparty/` — vendored third-party sources and headers

## Source, brand, and game data

The source code in this repository is licensed under the
[GNU GPL v3.0 or later](LICENSE), with additional terms under Section 7.

`ARMA`, `Operation Flashpoint`, their logos, and related marks are not granted by
this repository and remain the property of their respective owners. Models,
textures, sounds, missions, voices, and other game data are separate from this
repository and are distributed under the
[Arma Public License Share Alike](https://www.bohemia.net/community/licenses/arma-public-license-share-alike).

See [CREDITS.md](CREDITS.md), [CONTRIBUTING.md](CONTRIBUTING.md), and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) for more information.
The compiled binaries need game data to run. You can obtain the **free demo game
data** or the paid full game on Steam or GOG:

- *Arma: Cold War Assault Remastered* demo on Steam: <https://store.steampowered.com/app/4819000>
- *Arma: Cold War Assault Remastered* full game on Steam: <https://store.steampowered.com/app/65790>
- *Arma: Cold War Assault Remastered* full game on GOG: <https://www.gog.com/en/game/arma_cold_war_assault>

The full game data ships with the retail game. Whatever you do with assets is
governed by the APL-SA linked above; whatever you do with this source is governed by
the GPL with additional terms per Section 7 in [`LICENSE`](LICENSE).

## Contributing

This is the community continuation of the official source release. Pull requests,
bug reports, ports, tooling improvements, documentation updates, and development
ideas are welcome here.

Please use issues for bugs and proposals, and open pull requests for source,
build, test, or documentation changes. See [`CONTRIBUTING.md`](CONTRIBUTING.md)
for contribution guidelines.
