param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [switch]$Rebuild,
      [string]$Converted=$(if ($env:OP_FAB_SNOW_CONVERTED) {$env:OP_FAB_SNOW_CONVERTED} else {'D:\OpenPoseidonAssets\fab\converted-snow'}))
# Stage the @OP_FabSnow pack: Quixel Megascans snow surfaces, snow-covered rocks and a snow bank under the Fab Standard
# License (the development guidelines rule 1g, content/fab-packs/fab-snow/LICENSE-FAB.md). The repository holds only the COMPILED archive
# (content/fab-packs/fab-snow/AddOns/op_fab_snow.pbo, prefix op_fab_snow, which PoseidonTools refuses to unpack); a
# normal build copies it into dist. -Rebuild (owner's machine only) recompiles it from convert_fab_snow.py's output.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/fab-packs/fab-snow'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_FabSnow"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if ($Rebuild) {
    if (!(Test-Path -LiteralPath (Join-Path $Converted 'pieces.json'))) {throw "No converted Fab snow at $Converted (run convert_fab_snow.py)"}
    if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before compiling the Fab snow pack'}
    & $Python "$PSScriptRoot/default-content/build_fab_snow.py" --tools $tools --out $source --converted $Converted
    if ($LASTEXITCODE -ne 0) {throw 'Fab snow compilation failed'}
}
$archive=Join-Path $source 'AddOns/op_fab_snow.pbo'
if (!(Test-Path -LiteralPath $archive)) {Write-Warning "No compiled Fab snow pack at $archive -- skipped"; return}
New-Item -ItemType Directory -Force (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $pack 'AddOns/op_fab_snow.pbo') -Force
Copy-Item -LiteralPath (Join-Path $source 'mod.json') -Destination (Join-Path $pack 'mod.json') -Force
Copy-Item -LiteralPath (Join-Path $source 'LICENSE-FAB.md') -Destination (Join-Path $pack 'LICENSE-FAB.md') -Force
$now=[DateTime]::UtcNow
foreach ($f in @('AddOns/op_fab_snow.pbo','mod.json','LICENSE-FAB.md')) {(Get-Item -LiteralPath (Join-Path $pack $f)).LastWriteTimeUtc=$now}
Write-Host "Staged the Fab snow: $pack"
