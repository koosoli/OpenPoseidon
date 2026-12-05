param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [switch]$Rebuild, [string]$Tools,
      [string]$Converted=$(if ($env:OP_FAB_GROUND_CONVERTED) {$env:OP_FAB_GROUND_CONVERTED} else {'D:\OpenPoseidonAssets\fab\converted-ground'}))
# Stage the @OP_FabGround pack: Quixel Megascans cliff, moor, peat and road surfaces under the Fab Standard License
# (the development guidelines rule 1g, content/fab-packs/fab-ground/LICENSE-FAB.md). The repository holds only the COMPILED archive
# (content/fab-packs/fab-ground/AddOns/op_fab_ground.pbo: DXT PAAs and a ground_pbr.json merged over the CC0 catalog,
# prefix op_fab_ground, which PoseidonTools refuses to unpack); a normal build copies it into dist. -Rebuild (owner's
# machine only) recompiles it from convert_fab_ground.py's output in $Converted. Opt-in at run time:
# WGR_FAB_GROUND=1 (ground sets), WGR_ROAD_PBR=2 (roads).
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/fab-packs/fab-ground'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_FabGround"
if (!$Tools) {$Tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"}
if ($Rebuild) {
    if (!(Test-Path -LiteralPath (Join-Path $Converted 'fcliff_wall_co.jpg'))) {throw "No converted Fab ground at $Converted (run convert_fab_ground.py)"}
    if (!(Test-Path -LiteralPath $Tools)) {throw 'Build PoseidonTools before compiling the Fab ground pack'}
    & $Python "$PSScriptRoot/default-content/build_fab_ground.py" --tools $Tools --converted $Converted --out $source
    if ($LASTEXITCODE -ne 0) {throw 'Fab ground compilation failed'}
}
$archive=Join-Path $source 'AddOns/op_fab_ground.pbo'
if (!(Test-Path -LiteralPath $archive)) {Write-Warning "No compiled Fab ground pack at $archive -- skipped"; return}
New-Item -ItemType Directory -Force (Join-Path $pack 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $pack 'AddOns/op_fab_ground.pbo') -Force
foreach ($f in @('mod.json','LICENSE-FAB.md')) {Copy-Item -LiteralPath (Join-Path $source $f) -Destination (Join-Path $pack $f) -Force}
$now=[DateTime]::UtcNow
foreach ($f in @('AddOns/op_fab_ground.pbo','mod.json','LICENSE-FAB.md')) {(Get-Item -LiteralPath (Join-Path $pack $f)).LastWriteTimeUtc=$now}
Write-Host "Staged the Fab ground: $pack"
