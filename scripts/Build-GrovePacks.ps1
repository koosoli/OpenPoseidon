<#
.SYNOPSIS
    Stages the Grove tree generator into dist\<preset>\assets\grove, so the game grows its Grove trees itself;
    optionally builds the two packs here as well.

.DESCRIPTION
    GROVE-INGAME-GEN (docs/handover/GROVE-INGAME-GEN.md). The Grove packs (@OP_GroveTrees, @OP_GroveSingles) are no
    longer shipped: the game generates them on its first start into the player's cache (engine GroveCache, driver
    Asset/Formats/Procedural/GrovePack.cpp). This script stages what it needs:

        assets\grove\grove-gen.exe        engine/GroveGen (cargo build --release -p grove-gen)
        assets\grove\recipes\*.json       content/grove/recipes
        assets\grove\species\             engine/GroveGen/species
        assets\grove\barks\               the CC0 photo barks (content/default-packs/forest-trees/source/textures)

    -Packs also builds both packs now, with `PoseidonTools grove build` (the same driver the game runs), into
    build\grove-packs\gen\<pack>\<key> (reused while the key is unchanged) and stages them into dist\assets\Mods as a
    prebuilt fallback. -Download stages the pinned release packs instead (Stage-Grove*.ps1, Get-GrovePack.ps1).
#>
param(
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$Python = 'python', # unused since the native driver (kept for callers)
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [ValidateSet('Both', 'GroveTrees', 'GroveSingles')] [string]$Pack = 'Both',
    [int]$Jobs = [Math]::Max(1, [Math]::Min(6, [Environment]::ProcessorCount - 2)),
    # also build the packs now (else the game grows them on its first start)
    [switch]$Packs,
    # stage the pinned release packs (the old way) in addition
    [switch]$Download,
    # regenerate even when the key is unchanged
    [switch]$Force,
    # only generate into -OutRoot (no dist staging of the packs); prints the pack folders
    [switch]$NoStage,
    # PoseidonTools.exe to use (default: the preset's dist)
    [string]$Tools,
    # where generated packs and work folders go (default: build\grove-packs)
    [string]$OutRoot
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$suffix = ($Preset -split '-')[-1]
$dist = Join-Path $root "dist/x64-win-$suffix"
$tools = if ($Tools) { $Tools } else { Join-Path $dist 'PoseidonTools.exe' }
if (-not $OutRoot) { $OutRoot = Join-Path $root 'build/grove-packs' }
$selected = if ($Pack -eq 'Both') { @('GroveTrees', 'GroveSingles') } else { @($Pack) }
$recipeOf = @{ GroveTrees = 'trees.json'; GroveSingles = 'singles.json' }

# 1. the generator (release profile: unoptimised it is ~50x slower)
if (!(Get-Command cargo -ErrorAction SilentlyContinue)) { Write-Warning 'Grove: no cargo, generator not staged'; return }
$targetDir = if ($env:CARGO_TARGET_DIR) { $env:CARGO_TARGET_DIR } else { Join-Path $root 'target' }
# Native tools write progress to stderr; under 'Stop' Windows PowerShell turns that into a terminating error.
$ErrorActionPreference = 'Continue'
& cargo build --release -p grove-gen --manifest-path (Join-Path $root 'Cargo.toml')
if ($LASTEXITCODE -ne 0) { Write-Warning 'grove-gen build failed; generator not staged'; return }
$grove = Join-Path $targetDir 'release\grove-gen.exe'

# 2. assets\grove
$inputs = Join-Path $dist 'assets/grove'
if (Test-Path -LiteralPath $inputs) { Remove-Item -Recurse -Force -LiteralPath $inputs }
New-Item -ItemType Directory -Force (Join-Path $inputs 'recipes'), (Join-Path $inputs 'barks') | Out-Null
Copy-Item -LiteralPath $grove -Destination (Join-Path $inputs 'grove-gen.exe')
Copy-Item -Path (Join-Path $root 'content/grove/recipes/*.json') -Destination (Join-Path $inputs 'recipes')
Copy-Item -Recurse -LiteralPath (Join-Path $root 'engine/GroveGen/species') -Destination (Join-Path $inputs 'species')
Get-ChildItem -LiteralPath (Join-Path $root 'content/default-packs/forest-trees/source/textures') -File |
    Where-Object { $_.Name -match '_bark(_normal)?\.jpg$' } |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $inputs 'barks') }
Write-Host "Grove: generator staged in $inputs (the game grows the trees on its first start)"

if ($Download) {
    foreach ($p in $selected) { & (Join-Path $PSScriptRoot "Stage-$p.ps1") -Preset $Preset }
}
if (-not $Packs) { return }

# 3. -Packs: both packs now, with the game's own driver
if (!(Test-Path -LiteralPath $tools)) { Write-Warning "Grove: no $tools (build PoseidonTools first)"; return }
if (!(Test-Path -LiteralPath (Join-Path $GameDir 'DTA\Data3D.pbo'))) { Write-Warning "Grove: no game data at $GameDir"; return }
$hash = [Security.Cryptography.SHA256]::Create()
$parts = New-Object System.Collections.Generic.List[string]
foreach ($f in @(Get-ChildItem -LiteralPath $inputs -Recurse -File | Sort-Object FullName) + @(Get-Item -LiteralPath $tools)) {
    $name = if ($f.FullName.StartsWith($inputs)) { $f.FullName.Substring($inputs.Length) } else { $f.Name }
    $parts.Add($name + ' ' + (Get-FileHash -LiteralPath $f.FullName -Algorithm SHA256).Hash)
}
foreach ($a in @('DTA\Data3D.pbo', 'AddOns\O.pbo')) {
    $f = Get-Item -LiteralPath (Join-Path $GameDir $a)
    $parts.Add("$a $($f.Length) $($f.LastWriteTimeUtc.Ticks)")
}
$keyText = $parts -join "`n"
$key = (-join ($hash.ComputeHash([Text.Encoding]::UTF8.GetBytes($keyText)) | ForEach-Object { $_.ToString('x2') })).Substring(0, 16)
foreach ($p in $selected) {
    $folder = "@OP_$p"
    $out = Join-Path $OutRoot "gen/$p/$key"
    if ($Force -or !(Test-Path -LiteralPath (Join-Path $out 'COMPLETE'))) {
        $sw = [Diagnostics.Stopwatch]::StartNew()
        & $tools grove build --recipe (Join-Path $inputs "recipes/$($recipeOf[$p])") --grove (Join-Path $inputs 'grove-gen.exe') `
            --species (Join-Path $inputs 'species') --barks (Join-Path $inputs 'barks') --game $GameDir `
            --out (Join-Path $out $folder) --work (Join-Path $OutRoot "work-$p") --jobs $Jobs | Select-Object -Last 2
        if ($LASTEXITCODE -ne 0) { Write-Warning "$p generation failed"; continue }
        Set-Content -LiteralPath (Join-Path $out 'KEY.txt') -Value $keyText -Encoding ascii
        Set-Content -LiteralPath (Join-Path $out 'COMPLETE') -Value "$key $(Get-Date -Format s) $([int]$sw.Elapsed.TotalSeconds) s" -Encoding ascii
        Write-Host "$p generated in $([int]$sw.Elapsed.TotalSeconds) s -> $out"
    } else {
        Write-Host "$p up to date ($key)"
    }
    if ($NoStage) { Join-Path $out $folder; continue }
    & (Join-Path $PSScriptRoot "Stage-$p.ps1") -Preset $Preset -PackDir (Join-Path $out $folder)
}
