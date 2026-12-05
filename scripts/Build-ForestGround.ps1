param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [string]$GameDir)
# Stage the @OP_ForestGround default content pack: Poly Haven's CC0 mossy rocks, stumps, a dead trunk, roots and dry
# branches scattered on the forest squares' floor, and mossy visual levels for the retail Kamen* rocks
# (scripts/default-content/build_forest_ground.py, from content/default-packs/forest-ground/source). Opt-in at run time
# with OP_FOREST_GROUND=1. Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
. (Join-Path $PSScriptRoot 'CwaCommon.ps1')
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_ForestGround"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
$dll=Join-Path $root "build/$Preset/engine/PoseidonFormats/PoseidonFormats.dll"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the forest ground'}
if (!$GameDir) {$GameDir=Get-CwaRetailDir}
# (the Kamen* rocks keep their retail levels: without the retail game or PoseidonFormats.dll they stay stock, and the
#  forest scatter is built all the same)
$retailArgs=@()
if ($GameDir -and (Test-Path -LiteralPath (Join-Path $GameDir 'DTA/Data3D.pbo')) -and (Test-Path -LiteralPath $dll)) {
    $retailArgs=@('--retail', $GameDir, '--dll', $dll)
}
& $Python "$PSScriptRoot/default-content/build_forest_ground.py" --tools $tools --out $pack @retailArgs
if ($LASTEXITCODE -ne 0) {throw 'Forest ground packaging failed'}
Write-Host "Staged the forest ground: $pack"
