param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [switch]$Rebuild,
      [string]$Converted=$(if ($env:OP_FAB_CONVERTED) {$env:OP_FAB_CONVERTED} else {'D:\OpenPoseidonAssets\fab\converted'}))
# Stage the @OP_FabForest pack: Quixel Megascans forest-ground pieces under the Fab Standard License (the development guidelines rule 1g,
# content/fab-packs/fab-forest/LICENSE-FAB.md). The repository holds only the COMPILED archive
# (content/fab-packs/fab-forest/AddOns/op_fab_forest.pbo: models, DXT PAAs, prefix op_fab_forest, which
# PoseidonTools refuses to unpack); a normal build copies it into dist. -Rebuild (owner's machine only) recompiles that
# archive from convert_fab_forest.py's output in $Converted. Opt-in at run time with OP_FAB_FOREST=1.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/fab-packs/fab-forest'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_FabForest"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if ($Rebuild) {
    if (!(Test-Path -LiteralPath (Join-Path $Converted 'pieces.json'))) {throw "No converted Fab assets at $Converted (run convert_fab_forest.py)"}
    if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before compiling the Fab forest pack'}
    & $Python "$PSScriptRoot/default-content/build_forest_ground.py" --tools $tools --out $source --source $Converted `
        --prefix op_fab_forest --optin OP_FAB_FOREST --mod-json (Join-Path $source 'mod.json') `
        --licence-property fab-standard --no-kamen --no-undergrowth --binarise
    if ($LASTEXITCODE -ne 0) {throw 'Fab forest compilation failed'}
}
$archive=Join-Path $source 'AddOns/op_fab_forest.pbo'
if (!(Test-Path -LiteralPath $archive)) {Write-Warning "No compiled Fab forest pack at $archive -- skipped"; return}
New-Item -ItemType Directory -Force (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $pack 'AddOns/op_fab_forest.pbo') -Force
Copy-Item -LiteralPath (Join-Path $source 'mod.json') -Destination (Join-Path $pack 'mod.json') -Force
Copy-Item -LiteralPath (Join-Path $source 'LICENSE-FAB.md') -Destination (Join-Path $pack 'LICENSE-FAB.md') -Force
# Copy-Item keeps the committed archive's own (old) write time; Deploy.ps1 judges staleness by the staged archive's
# time against its sources (mod.json, LICENSE-FAB.md), so stamp the staged copies with the time they were staged.
$now=[DateTime]::UtcNow
foreach ($f in @('AddOns/op_fab_forest.pbo','mod.json','LICENSE-FAB.md')) {(Get-Item -LiteralPath (Join-Path $pack $f)).LastWriteTimeUtc=$now}
Write-Host "Staged the Fab forest ground: $pack"
