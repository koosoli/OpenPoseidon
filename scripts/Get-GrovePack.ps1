<#
.SYNOPSIS
    Returns a local folder holding a Grove tree pack (AddOns\<archive> + mod.json), downloading it if needed.

.DESCRIPTION
    The Grove Studio packs are generated outside the repository and are too large for git, so each accepted pack
    is a GitHub release asset, pinned by sha256 in content/grove-packs/packs.json. Resolution order:
      1. -PackDir, or the environment variable named by -EnvVar
      2. the generating machine's local copy ("local" in packs.json), when its archive matches the pinned sha256
      3. the download cache build\grove-packs\<version>\<folder> (verified)
      4. download the release assets with the gh CLI into that cache (needs `gh auth login` with access to the
         repository), verify both sha256 values, and use it
    Returns $null (with a warning) when none of these works; the caller then leaves dist alone.
#>
param(
    [Parameter(Mandatory)] [ValidateSet('GroveTrees', 'GroveSingles')] [string]$Pack,
    [string]$PackDir,
    [string]$EnvVar,
    # skip the generating machine's local copy (tests the download path)
    [switch]$NoLocal
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$cfg = Get-Content -LiteralPath (Join-Path $root 'content/grove-packs/packs.json') -Raw | ConvertFrom-Json
$p = $cfg.packs.$Pack

function Test-PackDir([string]$dir, [bool]$checkSha) {
    if (-not $dir) { return $false }
    $a = Join-Path $dir ('AddOns\' + $p.archive)
    if (!(Test-Path -LiteralPath $a) -or !(Test-Path -LiteralPath (Join-Path $dir 'mod.json'))) { return $false }
    if ($checkSha) { return (Get-FileHash -LiteralPath $a -Algorithm SHA256).Hash -ieq $p.pboSha256 }
    return $true
}

if (-not $PackDir -and $EnvVar) { $PackDir = [Environment]::GetEnvironmentVariable($EnvVar) }
if ($PackDir) {
    if (Test-PackDir $PackDir $false) { return $PackDir }
    Write-Warning "$Pack pack not found at $PackDir"
    return $null
}
if (-not $NoLocal -and (Test-PackDir $p.local $true)) { return $p.local }

$cache = Join-Path $root ("build\grove-packs\" + $p.version + '\' + $p.folder)
if (Test-PackDir $cache $true) { return $cache }

if (-not (Get-Command gh -ErrorAction SilentlyContinue)) {
    Write-Warning "$Pack $($p.version): no local copy and no gh CLI to download release $($p.release) from $($cfg.repository)."
    return $null
}
$tmp = Join-Path $root ("build\grove-packs\download-" + $p.version)
New-Item -ItemType Directory -Force $tmp | Out-Null
Write-Host "Downloading $Pack $($p.version) from $($cfg.repository) release $($p.release) ..."
& gh release download $p.release -R $cfg.repository -p $p.pboAsset -p $p.modAsset -D $tmp --clobber
if ($LASTEXITCODE -ne 0) { Write-Warning "$Pack download failed (gh exit $LASTEXITCODE)"; return $null }
$pbo = Join-Path $tmp $p.pboAsset
$mod = Join-Path $tmp $p.modAsset
if ((Get-FileHash -LiteralPath $pbo -Algorithm SHA256).Hash -ine $p.pboSha256 -or
    (Get-FileHash -LiteralPath $mod -Algorithm SHA256).Hash -ine $p.modSha256) {
    Write-Warning "$Pack download does not match the sha256 pinned in content/grove-packs/packs.json; not used."
    return $null
}
New-Item -ItemType Directory -Force (Join-Path $cache 'AddOns') | Out-Null
Move-Item -LiteralPath $pbo -Destination (Join-Path $cache ('AddOns\' + $p.archive)) -Force
Move-Item -LiteralPath $mod -Destination (Join-Path $cache 'mod.json') -Force
Write-Host "Cached $Pack $($p.version) in $cache"
return $cache
