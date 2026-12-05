param([string]$Preset='win-x64-clang-rwdi', [string]$Python='python')
# Stage the @OP_CoastRocks default content pack: Poly Haven's CC0 shore-rock scans laid along the coast by the engine
# (CoastRocks.cpp), from content/default-packs/coast-rocks/source (scripts/default-content/build_coast_rocks.py).
# Opt-in at run time with OP_COAST_ROCKS=1. Called by Build-DefaultContent.ps1; Deploy.ps1 installs the result.
$ErrorActionPreference='Stop'
if ($Preset -notmatch '^win-x64-clang-(rwdi|rel|dbg)$') {throw 'Unsupported content staging preset'}
$root=Split-Path $PSScriptRoot -Parent
$suffix=($Preset -split '-')[-1]
$pack=Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_CoastRocks"
$tools=Join-Path $root "dist/x64-win-$suffix/PoseidonTools.exe"
if (!(Test-Path -LiteralPath $tools)) {throw 'Build PoseidonTools before packaging the coast rocks'}
& $Python "$PSScriptRoot/default-content/build_coast_rocks.py" --tools $tools --out $pack
if ($LASTEXITCODE -ne 0) {throw 'Coast rocks packaging failed'}
Write-Host "Staged the coast rocks: $pack"
