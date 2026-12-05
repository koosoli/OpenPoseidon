<#
.SYNOPSIS
    Stages the Grove Studio single-tree pack (@OP_GroveSingles) into dist\<preset>\assets\Mods, so Deploy.ps1 ships it.

.DESCRIPTION
    GROVE-SINGLES: every OFP single tree and bush outside the forest blocks as a Grove Studio tree, the stock
    collision, view and fire geometry kept (docs/handover/GROVE-WIND-BUSHES-GRASS-PLAN.md, "GROVE-SINGLES"). On by
    default; OP_GROVE_SINGLES=0 or the dev panel's Foliage tab turns it off. A separate pack from @OP_GroveTrees
    (the forest blocks), so the two are rebuilt independently.

    The pack is generated OUTSIDE this repository: Grove Studio exports the trees and
    scripts/default-content/build_grove_singles.py builds the archive. This script only copies the finished pack
    into dist.

    Source: -PackDir, else $env:OP_GROVE_SINGLES_PACK, else the accepted pack pinned in
    content/grove-packs/packs.json (local copy if it matches, else downloaded from the repository's GitHub release
    by scripts/Get-GrovePack.ps1). Without a pack it warns and leaves dist alone: the game then keeps the single
    trees it had before. A NEW accepted pack: upload it to a release and update packs.json -- do not edit a path here.
#>
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$PackDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$suffix = ($Preset -split '-')[-1]
$PackDir = & (Join-Path $PSScriptRoot 'Get-GrovePack.ps1') -Pack GroveSingles -PackDir $PackDir -EnvVar OP_GROVE_SINGLES_PACK
if (-not $PackDir) {
    Write-Warning "@OP_GroveSingles not staged (see the warning above; set OP_GROVE_SINGLES_PACK or run gh auth login)."
    return
}
$archive = Join-Path $PackDir 'AddOns\op_grove_singles.pbo'
$manifest = Join-Path $PackDir 'mod.json'
$stage = Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_GroveSingles"
New-Item -ItemType Directory -Force (Join-Path $stage 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $stage 'AddOns\op_grove_singles.pbo') -Force
$meta = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
# UTF-8 without a BOM: the engine's JSON reader does not skip one (Windows PowerShell's -Encoding utf8 writes it).
[IO.File]::WriteAllText((Join-Path $stage 'mod.json'), ($meta | ConvertTo-Json), (New-Object Text.UTF8Encoding $false))
"source: $PackDir`nstaged: $(Get-Date -Format s)" | Set-Content -LiteralPath (Join-Path $stage 'GENERATOR.txt') -Encoding utf8
Write-Host "Staged @OP_GroveSingles from $PackDir"
