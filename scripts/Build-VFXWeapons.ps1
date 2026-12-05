param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python')
# VFX project (MrDudeX, 2026-11-21): stage the @OP_VFXWeapons default content pack -- content/default-packs/vfx-weapons
# (config.cpp: the test weapons after the RedefineFX destruction playground; the launcher's model from
# generate_vfx_launcher.py) packed as
# assets/Mods/@OP_VFXWeapons/AddOns/op_vfx_weapons.pbo (prefix "op_vfx_weapons"), its mod.json and its test mission.
# Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/default-packs/vfx-weapons'
$stage=Join-Path $root 'build/vfx-weapons/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_VFXWeapons"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging VFXWeapons'}
if (Test-Path -LiteralPath $stage) {Remove-Item -LiteralPath $stage -Recurse -Force}
New-Item -ItemType Directory -Force $stage, (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath "$source/config.cpp" -Destination "$stage/config.cpp"
# the launcher's own model and its two textures (generate_vfx_launcher.py)
$generated=Join-Path $root 'build/vfx-weapons/generated'
if (Test-Path -LiteralPath $generated) {Remove-Item -LiteralPath $generated -Recurse -Force}
& $Python "$PSScriptRoot/default-content/generate_vfx_launcher.py" --out $generated
if ($LASTEXITCODE -ne 0) {throw 'Launcher model generation failed'}
Copy-Item -LiteralPath "$generated/op_vfx_launcher.p3d" -Destination "$stage/op_vfx_launcher.p3d"
foreach ($name in @('op_vfx_launcher_body','op_vfx_launcher_glow')) {
    & $tools image convert "$generated/$name.png" "$stage/$name.paa" --format DXT1
    if ($LASTEXITCODE -ne 0) {throw "PAA encoding failed: $name"}
}
& $tools pbo pack $stage "$pack/AddOns/op_vfx_weapons.pbo" --prefix op_vfx_weapons
if ($LASTEXITCODE -ne 0) {throw 'VFXWeapons packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
New-Item -ItemType Directory -Force "$pack/Missions/OpenPoseidon" | Out-Null
foreach ($mission in @('vfx-raketenwerfer.eden')) {
    Copy-Item -LiteralPath "$root/dev-missions/$mission" -Destination "$pack/Missions/OpenPoseidon" -Recurse -Force
}
Write-Host "Staged VFX test weapons: $pack"
