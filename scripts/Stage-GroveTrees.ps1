<#
.SYNOPSIS
    Stages the Grove Studio forest pack (@OP_GroveTrees) into dist\<preset>\assets\Mods, so Deploy.ps1 ships it.

.DESCRIPTION
    GROVE-TREES has been the default tree set since 2026-11-15 (OP_GROVE_TREES=0 turns it off). The pack is
    generated OUTSIDE this repository: Grove Studio exports the trees and
    scripts/default-content/build_grove_trees.py builds the archive (see docs/handover/GROVE-LOOK2.md). This
    script only copies the finished pack into dist.

    Source: -PackDir, else $env:OP_GROVE_PACK, else the accepted pack pinned in content/grove-packs/packs.json
    (local copy if it matches, else downloaded from the repository's GitHub release by scripts/Get-GrovePack.ps1).
    Without a pack it warns and leaves dist alone: the game then runs with the forest blocks it had before.
    A NEW accepted pack: upload it to a release and update packs.json -- do not edit a path here.
#>
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$PackDir
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$suffix = ($Preset -split '-')[-1]
$PackDir = & (Join-Path $PSScriptRoot 'Get-GrovePack.ps1') -Pack GroveTrees -PackDir $PackDir -EnvVar OP_GROVE_PACK
if (-not $PackDir) {
    Write-Warning "@OP_GroveTrees not staged (see the warning above; set OP_GROVE_PACK or run gh auth login)."
    return
}
$archive = Join-Path $PackDir 'AddOns\op_grove_trees.pbo'
$manifest = Join-Path $PackDir 'mod.json'
$stage = Join-Path $root "dist/x64-win-$suffix/assets/Mods/@OP_GroveTrees"
New-Item -ItemType Directory -Force (Join-Path $stage 'AddOns') | Out-Null
Copy-Item -LiteralPath $archive -Destination (Join-Path $stage 'AddOns\op_grove_trees.pbo') -Force
$meta = Get-Content -LiteralPath $manifest -Raw | ConvertFrom-Json
$meta.description = 'OFP''s forest blocks as per-tree Grove Studio trees (GROVE-TREES). On by default; OP_GROVE_TREES=0 or the dev panel''s Foliage tab turns it off.'
# UTF-8 without a BOM: the engine's JSON reader does not skip one (Windows PowerShell's -Encoding utf8 writes it).
[IO.File]::WriteAllText((Join-Path $stage 'mod.json'), ($meta | ConvertTo-Json), (New-Object Text.UTF8Encoding $false))
"source: $PackDir`nstaged: $(Get-Date -Format s)" | Set-Content -LiteralPath (Join-Path $stage 'GENERATOR.txt') -Encoding utf8
Write-Host "Staged @OP_GroveTrees from $PackDir"
