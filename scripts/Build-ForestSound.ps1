param([string]$Preset='win-x64-clang-rwdi')
# Stage the @OP_ForestSound default content pack: the forest day loop (content/default-packs/forest-sound) and the
# CfgEnvSounds >> Trees day override, packed as Mods/@OP_ForestSound/AddOns/op_forest_sound.pbo (prefix "op_forest_sound").
# The ogg is committed (made by scripts/default-content/make_forest_day_sound.py). Called by Build-DefaultContent.ps1.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/default-packs/forest-sound'
$stage=Join-Path $root 'build/forest-sound/pack-source'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_ForestSound"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the forest sound'}
if (Test-Path -LiteralPath $stage) {Remove-Item -LiteralPath $stage -Recurse -Force}
New-Item -ItemType Directory -Force $stage, (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath "$source/config.cpp" -Destination "$stage/config.cpp"
Copy-Item -LiteralPath "$source/source/forest_day.ogg" -Destination "$stage/forest_day.ogg"
Copy-Item -LiteralPath "$source/source/CREDITS.md" -Destination "$stage/CREDITS.md"
& $tools pbo pack $stage "$pack/AddOns/op_forest_sound.pbo" --prefix op_forest_sound
if ($LASTEXITCODE -ne 0) {throw 'Forest sound packaging failed'}
Copy-Item -LiteralPath "$source/mod.json" -Destination "$pack/mod.json" -Force
Write-Host "Staged the forest day sound: $pack"
