param([string]$Preset = 'win-x64-clang-rwdi', [string]$Python = 'python',
      [string]$SwvSource = 'D:\OpenPoseidonAssets\@SW_Vegetation_Y_Remastered',
      [string]$RetailDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
      [switch]$LocalRetailBuildingTextures)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') { throw 'Unsupported content staging preset' }
$suffix = ($Preset -split '-')[-1]
$dist = Join-Path $root "dist/x64-win-$suffix"
$tools = Join-Path $dist 'PoseidonTools.exe'
if (!(Test-Path -LiteralPath $tools)) { throw 'Build PoseidonTools before packaging default content' }
$source = Join-Path $root 'content/default-packs/visual'
$generated = Join-Path $root 'build/default-content/generated'
$stage = Join-Path $root 'build/default-content/pbo-source'
# Engine feature packs are staged under assets\Mods (the game ships as exe + dll + assets\).
$pack = Join-Path $dist 'assets/Mods/@OP_VisualUpgrade'
New-Item -ItemType Directory -Force $stage, (Join-Path $pack 'AddOns') | Out-Null
# Clear building maps left by the earlier default-pack preview. The retail
# upscales are generated into the separate APL-SA @OP_RetailHD pack below.
$retailBuildings = (Get-Content -LiteralPath "$source/retail-building-upscales.json" -Raw | ConvertFrom-Json).sets
foreach ($building in $retailBuildings) {
    foreach ($kind in 'co', 'nohq', 'arh') {
        $preview = Join-Path $stage "$($building.name)_$kind.paa"
        if (Test-Path -LiteralPath $preview -PathType Leaf) { Remove-Item -LiteralPath $preview }
    }
}

& $Python "$PSScriptRoot/default-content/generate_materials.py" --spec "$source/materials.json" --out $generated --size 1024
if ($LASTEXITCODE -ne 0) { throw 'Material generation failed' }
# Explicitly verified source identities only; no filename heuristic.
$expected = @('config.cpp','materials.json')
foreach ($material in @('road_asphalt','sand','gravel')) {
    foreach ($kind in @('co','nohq')) {
        $name = "${material}_$kind"
        & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format DXT5
        if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $name" }
        $expected += "$name.paa"
    }
}
& $tools image convert "$generated/sand_detail_nohq.png" "$stage/sand_detail_nohq.paa" --format DXT5
if ($LASTEXITCODE -ne 0) { throw 'Sand detail normal encoding failed' }
$expected += 'sand_detail_nohq.paa'
# GROUND-PBR (WGR_GROUND_PBR=1): photographed CC0 ground sets tiled in metres by the terrain shader
# (ground-pbr.json). Their converted 1K sources are committed under source/ground-pbr (the development guidelines 1g;
# import_ground_pbr.py made them from the Poly Haven downloads); here they become PAA. ARH is DXT5:
# its alpha is the height the parallax (GROUND-POM) marches and the height blend reads.
# GROUND-PBR-ROCK (2026-11-07): the rock, gravel and sand sets (WGR_GROUND_PBR_ROCK / _GRAVEL / _SAND).
$groundPbrSets = @('forest_litter','forest_moss','forest_leaves',
    'rock_moss','rock_face','rock_ground',
    'gravel_pebbles','gravel_dry',
    'sand_dense','sand_coast','sand_beach',
    'grass_soil','grass_sparse','grass_leafy','field_soil','field_dry','dirt_trodden','dirt_park','dirt_stony',
    'cliff_strata','cliff_face','cliff_dark','moor_tundra','moor_dry','peat_humus','peat_soil',
    'roads_asphalt','roads_dirt',
    # ROAD-ASPHALT2 (WGR_ROAD_ASPHALT2): the runway tiles' rebuilt asphalt (make_asphalt2.py)
    'road_asphalt2',
    # GROUND-PBR-SNOW (2026-11-07, WGR_GROUND_PBR_SNOW=1): the snow cover's photographed sets
    'snow_crust','snow_field','snow_ice')
foreach ($set in $groundPbrSets) {
    foreach ($kind in @(@('co','jpg','DXT1'), @('nohq','png','DXT5'), @('arh','png','DXT5'))) {
        $name = "${set}_$($kind[0])"
        & $tools image convert "$source/source/ground-pbr/$name.$($kind[1])" "$stage/$name.paa" --format $kind[2]
        if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $name" }
        $expected += "$name.paa"
    }
}
# ROAD-ASPHALT2 (WGR_ROAD_ASPHALT2): the road models' rebuilt asphalt (make_asphalt2.py, material-overrides.json):
# silnice.paa's tile (DXT1) and asfaltka.paa's with its soft verge alpha (DXT5); both normals carry the parallax
# height in R, the object shader's height channel.
foreach ($f in @(@('road_asphalt2r_co','jpg','DXT1'), @('road_asphalt2r_nohq','png','DXT5'),
                 @('road_asphalt2v_co','png','DXT5'), @('road_asphalt2v_nohq','png','DXT5'))) {
    & $tools image convert "$source/source/ground-pbr/$($f[0]).$($f[1])" "$stage/$($f[0]).paa" --format $f[2]
    if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $($f[0])" }
    $expected += "$($f[0]).paa"
}
Copy-Item -LiteralPath "$source/ground-pbr.json" -Destination "$stage/ground_pbr.json" -Force
$expected += 'ground_pbr.json'
# OFP-MATERIALS (WGR_OFP_MATERIALS=1): the curated family table over EngineWgpuOfpMaterial.cpp's built-in rules.
Copy-Item -LiteralPath "$source/ofp-materials.json" -Destination "$stage/ofp_materials.json" -Force
$expected += 'ofp_materials.json'
# TEX-UPGRADE (2026-11-21): retail OBJECT textures (rocks, cliffs, walls) replaced by super-tiles baked from the CC0
# ground-format sets (object-upgrades.json); material-overrides.json binds them (upgradeSwitch, default ON). The
# normal map's R channel carries the height the object shader's parallax reads.
$objectOut = Join-Path $generated 'objects'
& $Python "$PSScriptRoot/default-content/bake_object_set.py" --spec "$source/object-upgrades.json" `
    --sets "$source/source/ground-pbr" --out $objectOut
if ($LASTEXITCODE -ne 0) { throw 'Object texture bake failed' }
foreach ($set in (Get-Content -Raw "$source/object-upgrades.json" | ConvertFrom-Json).sets) {
    if ($set.pack -and $set.pack -ne 'visual') { continue }  # e.g. "fab-buildings": the separate Fab pack bakes those
    # arh: the set's AO / roughness / height for the OFP-MATERIALS lane (WGR_OFP_MATERIALS=1), found by name
    foreach ($kind in @(@('co','DXT1'), @('nohq','DXT5'), @('arh','DXT5'))) {
        $name = "$($set.name)_$($kind[0])"
        & $tools image convert "$objectOut/$name.png" "$stage/$name.paa" --format $kind[1]
        if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $name" }
        $expected += "$name.paa"
    }
}
# Denser hedges for the stock krovi* models (generate_hedges.py) and the redirect manifest the
# engine's ModelCache reads (models.json). Their leaves are ez-tree's oak and ash sheets (MIT,
# third-party/ez-tree), one atlas, DXT5 with a narrow soft rim (an anti-aliased cutout).
& $Python "$PSScriptRoot/default-content/generate_hedges.py" --out "$generated/hedges" --prefix op_ground_materials `
    --leaves "$source/third-party/ez-tree/leaves" --atlas "$generated/hedge_leaves.png"
if ($LASTEXITCODE -ne 0) { throw 'Hedge generation failed' }
& $tools image convert "$generated/hedge_leaves.png" "$stage/hedge_leaves.paa" --format DXT5
if ($LASTEXITCODE -ne 0) { throw 'Hedge leaf atlas encoding failed' }
$expected += 'hedge_leaves.paa'
# The trees and bushes of SW Vegetation Y Remastered (import_swv_vegetation.py; used with its author's
# permission, owner 2026-11-01), with our per-branch wind, into their own op_swv.pbo. The mod is not in
# the repository: it is read from $SwvSource and skipped, with a warning, where that is absent. Its
# redirects append to the hedges' models.json, on by default (owner accepted them 2026-11-01).
# (generate_trees.py, our own generated trees, is kept but no longer built.)
$swvStage = Join-Path $root 'build/default-content/op_swv'
$swvPbo = Join-Path $pack 'AddOns/op_swv.pbo'
if (Test-Path -LiteralPath $SwvSource) {
    & $Python "$PSScriptRoot/default-content/import_swv_vegetation.py" --swv $SwvSource --retail $RetailDir `
        --tools $tools --work (Join-Path $root 'build/default-content/swv-work') --out $swvStage `
        --manifest "$generated/hedges/models.json"
    if ($LASTEXITCODE -ne 0) { throw 'SW Vegetation import failed' }
    & $tools pbo pack $swvStage $swvPbo --prefix op_swv
    if ($LASTEXITCODE -ne 0) { throw 'SW Vegetation PBO packaging failed' }
} else {
    Write-Warning "SW Vegetation not found at $SwvSource; the pack ships without its trees"
    if (Test-Path -LiteralPath $swvPbo) { Remove-Item -LiteralPath $swvPbo }
}
foreach ($file in Get-ChildItem -LiteralPath "$generated/hedges" -File) {
    Copy-Item -LiteralPath $file.FullName -Destination "$stage/$($file.Name)" -Force
    $expected += $file.Name
}
# Fracture surfaces and optional interiors use the same one-metre tile convention.
$destructionCatalog = Get-Content -LiteralPath "$source/destruction-textures.json" -Raw | ConvertFrom-Json
$destructionSets = @($destructionCatalog.fracture.PSObject.Properties.Value)
foreach ($interior in $destructionCatalog.interiors.PSObject.Properties.Value) {
    $destructionSets += $interior.PSObject.Properties.Value
}
foreach ($set in ($destructionSets | Sort-Object -Unique)) {
    foreach ($map in @(@('co','jpg','DXT1'), @('nohq','png','DXT5'), @('arh','png','DXT5'))) {
        $name = "$($set)_$($map[0])"
        & $tools image convert "$source/source/destruction/$name.$($map[1])" "$stage/$name.paa" --format $map[2]
        if ($LASTEXITCODE -ne 0) { throw "PAA encoding failed: $name" }
        $expected += "$name.paa"
    }
}
Copy-Item -LiteralPath "$source/destruction-textures.json" -Destination "$stage/destruction-textures.json" -Force
$expected += 'destruction-textures.json'
# BREAK-MAT-1: the building material tables StructureMaterial.cpp reads at run time -- Oli's generated
# destruction-materials.json (read only, regenerated by make_destruction_materials.py) and MrDudeX's correction list
# destruction-materials-mrdudex.json (wins over Oli's). Missing in the pack, the engine falls back to its name rules.
foreach ($name in @('destruction-materials.json', 'destruction-materials-mrdudex.json')) {
    Copy-Item -LiteralPath "$source/$name" -Destination "$stage/$name" -Force
    $expected += $name
}
Copy-Item -LiteralPath "$source/config.cpp" -Destination "$stage/config.cpp" -Force
Copy-Item -LiteralPath "$source/material-overrides.json" -Destination "$stage/materials.json" -Force
foreach ($file in Get-ChildItem -LiteralPath $stage -Force) {
    if ($file.PSIsContainer -or $file.Name -notin $expected) { throw "Unexpected staging content: $($file.FullName)" }
}
& $tools pbo pack $stage "$pack/AddOns/op_ground_materials.pbo" --prefix op_ground_materials
if ($LASTEXITCODE -ne 0) { throw 'Ground material PBO packaging failed' }
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged road and terrain integration package: $pack"
if ($LocalRetailBuildingTextures) {
    & "$PSScriptRoot/Build-LocalOFPBuildingTextures.ps1" -Preset $Preset -Python $Python -RetailDir $RetailDir
}
& "$PSScriptRoot/Build-VehicleActions.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-Swim.ps1" -Preset $Preset
& "$PSScriptRoot/Build-VFXWeapons.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-Conquest.ps1" -Preset $Preset
& "$PSScriptRoot/Build-TidewaterBoat.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-TidewaterWildlife.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-ForestSound.ps1" -Preset $Preset
& "$PSScriptRoot/Build-Thunder.ps1" -Preset $Preset
& "$PSScriptRoot/Build-Battleship.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-Rifles.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-Tanks.ps1" -Preset $Preset -Python $Python
& "$PSScriptRoot/Build-Planes.ps1" -Preset $Preset -Python $Python
# The F-16C on the Su-25's levels (OP_F16): WHOLE WORLD's "Start in the jet (in the air)".
& "$PSScriptRoot/Build-Jet.ps1" -Preset $Preset -Python $Python
# Our own trees for the stock tree models (W6), in their own pack and manifest, opt-in (OP_TREES=1).
& "$PSScriptRoot/Build-ForestUpgrade.ps1" -Preset $Preset -Python $Python
# Poly Haven's CC0 rocks, stumps and deadwood on the forest floor, on by default (OP_FOREST_GROUND=0 off).
& "$PSScriptRoot/Build-ForestGround.ps1" -Preset $Preset -Python $Python
# Poly Haven's CC0 shore rocks in the shallows, the surf and on the beaches, opt-in (OP_COAST_ROCKS=1).
& "$PSScriptRoot/Build-CoastRocks.ps1" -Preset $Preset -Python $Python
# Quixel Megascans forest-ground pieces (Fab, compiled archive only, LICENSE-FAB.md), on by default (OP_FAB_FOREST=0 off).
& "$PSScriptRoot/Build-FabForest.ps1" -Preset $Preset -Python $Python
# Quixel Megascans snow (Fab, compiled archive only, LICENSE-FAB.md) for GROUND-PBR-SNOW and the snow elements.
& "$PSScriptRoot/Build-FabSnow.ps1" -Preset $Preset -Python $Python
# Quixel Megascans cliff, moor, peat and road surfaces (Fab, compiled archive only, LICENSE-FAB.md); opt-in at run time
# (WGR_FAB_GROUND=1 ground sets, WGR_ROAD_PBR=2 roads). Shipped since 2026-11-15; before that it was never staged.
& "$PSScriptRoot/Build-FabGround.ps1" -Preset $Preset -Python $Python
# OFP-BUILDINGS-V2, variant A: Megascans roof tiles and painted brick on the retail layout (Fab, compiled archive only,
# LICENSE-FAB.md). Staged into dist but NOT a default pack: --mod "assets\Mods\@OP_FabBuildings".
& "$PSScriptRoot/Build-FabBuildings.ps1" -Preset $Preset -Python $Python
# The Megaplants trees' form with our own leaf and bark (Fab, compiled archive only, LICENSE-FAB.md), opt-in (OP_FAB_TREES=1).
& "$PSScriptRoot/Build-FabTrees.ps1" -Preset $Preset -Python $Python
# FOREST-TREES: the forest blocks rebuilt from generated trees, opt-in (OP_FOREST_TREES=1).
& "$PSScriptRoot/Build-ForestTrees.ps1" -Preset $Preset -Python $Python -GameDir $RetailDir
# GROVE-TREES (the Grove forest blocks) and GROVE-SINGLES (every single tree and bush) are no longer shipped: the
# game grows them on its first start (GROVE-INGAME-GEN M2). This stages the generator, recipes, species and barks into
# assets\grove; Build-GrovePacks.ps1 -Packs builds the packs here too, -Download stages the pinned release packs.
& "$PSScriptRoot/Build-GrovePacks.ps1" -Preset $Preset -Python $Python -GameDir $RetailDir
& "$PSScriptRoot/Build-InventoryIcons.ps1" -Preset $Preset
$menuStage = Join-Path $dist 'assets/menu/RoughSea.Intro'
New-Item -ItemType Directory -Force $menuStage | Out-Null
foreach ($name in @('mission.sqm','init.sqs')) {
    Copy-Item -LiteralPath (Join-Path $root "content/menu/RoughSea.Intro/$name") -Destination (Join-Path $menuStage $name) -Force
}
Write-Host 'Staging alone is not visual/runtime acceptance. No original game archive was modified.'
