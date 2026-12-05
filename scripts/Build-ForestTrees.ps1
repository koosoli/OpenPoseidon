param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [string]$GameDir)
# Stage the @OP_ForestTrees default content pack (FOREST-TREES): OFP's forest blocks rebuilt from generated trees
# (scripts/default-content/build_forest_trees.py, PoseidonTools `tree forest-block`). The stock blocks are read from
# the retail game's DTA\Data3D.pbo; without the retail game the pack is skipped. Opt-in at run time with
# OP_FOREST_TREES=1. FOREST-PROXY: this is the PER-TREE pack (--proxy-trees): blocks are proxy-only visual LOD 0 plus
# the stock Geometry/Fire/View/Paths LODs (collision, AI); every tree is its own GPU instance. Called by
# Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
. (Join-Path $PSScriptRoot 'CwaCommon.ps1')
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_ForestTrees"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the forest trees'}
if (!$GameDir) {$GameDir=Get-CwaRetailDir}
if (!$GameDir -or !(Test-Path -LiteralPath (Join-Path $GameDir 'DTA/Data3D.pbo'))) {
    Write-Warning 'No retail game (DTA\Data3D.pbo) found: the forest trees pack is skipped'
    return
}
& $Python "$PSScriptRoot/default-content/build_forest_trees.py" --tools $tools --game $GameDir --out $pack --proxy-trees `
    --work (Join-Path $root 'build/forest-trees')
if ($LASTEXITCODE -ne 0) {throw 'Forest trees packaging failed'}
Write-Host "Staged the forest trees: $pack"
