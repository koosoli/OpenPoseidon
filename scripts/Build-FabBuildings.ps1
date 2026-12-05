param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python', [switch]$Rebuild, [string]$Tools,
      [string]$Converted=$(if ($env:OP_FAB_BUILDINGS_CONVERTED) {$env:OP_FAB_BUILDINGS_CONVERTED} else {'D:\OpenPoseidonAssets\fab\converted-buildings'}))
# Stage the @OP_FabBuildings pack (OFP-BUILDINGS-V2, variant A): Quixel Megascans roof tiles and painted brick laid on
# the retail layout of data\tasky_p.pac and data\2_sloup_cihl_n.pac, Fab Standard License (the development guidelines rule 1g,
# content/fab-packs/fab-buildings/LICENSE-FAB.md). The repository holds only the COMPILED archive
# (AddOns/op_fab_buildings.pbo: DXT PAAs and a materials-extra.json merged over @OP_VisualUpgrade's catalogue,
# prefix op_fab_buildings, which PoseidonTools refuses to unpack); a normal build copies it into dist. -Rebuild (owner's
# machine only) recompiles it from convert_fab_buildings.py's output in $Converted.
# NOT in the default pack list: mount it with --mod "assets\Mods\@OP_FabBuildings"; WGR_TEX_UPGRADE_BUILDINGS_FAB=0 off.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$source=Join-Path $root 'content/fab-packs/fab-buildings'
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_FabBuildings"
if (!$Tools) {$Tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"}
if ($Rebuild) {
    if (!(Test-Path -LiteralPath (Join-Path $Converted 'fpier_brick_co.jpg'))) {throw "No converted Fab buildings at $Converted (run convert_fab_buildings.py)"}
    if (!(Test-Path -LiteralPath $Tools)) {throw 'Build PoseidonTools before compiling the Fab buildings pack'}
    & $Python "$PSScriptRoot/default-content/build_fab_buildings.py" --tools $Tools --converted $Converted --out $source
    if ($LASTEXITCODE -ne 0) {throw 'Fab buildings compilation failed'}
}
$archive=Join-Path $source 'AddOns/op_fab_buildings.pbo'
if (!(Test-Path -LiteralPath $archive)) {Write-Warning "No compiled Fab buildings pack at $archive -- skipped"; return}
New-Item -ItemType Directory -Force (Join-Path $pack 'AddOns') | Out-Null
foreach ($a in Get-ChildItem -LiteralPath (Join-Path $source 'AddOns') -Filter 'op_fab_*.pbo') {Copy-Item -LiteralPath $a.FullName -Destination (Join-Path $pack ('AddOns/' + $a.Name)) -Force}
foreach ($f in @('mod.json','LICENSE-FAB.md')) {Copy-Item -LiteralPath (Join-Path $source $f) -Destination (Join-Path $pack $f) -Force}
$now=[DateTime]::UtcNow
foreach ($f in (@(Get-ChildItem -LiteralPath (Join-Path $pack 'AddOns') -Filter 'op_fab_*.pbo' | ForEach-Object {'AddOns/' + $_.Name}) + @('mod.json','LICENSE-FAB.md'))) {(Get-Item -LiteralPath (Join-Path $pack $f)).LastWriteTimeUtc=$now}
Write-Host "Staged the Fab buildings: $pack (a default pack since 2026-11-24)"
