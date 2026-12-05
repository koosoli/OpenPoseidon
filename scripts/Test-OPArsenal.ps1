<#
.SYNOPSIS
    Open Poseidon's own arsenal (engine/Poseidon/UI/OPArsenal): its self-test. Every item the loaded content
    has is put on the arsenal mission's player once, through the arsenal screen's own path, and read back.

.DESCRIPTION
    Starts the build windowed at 1280x720 (hidden) on the arsenal mission (assets\arsenal), with
    OP_ARSENAL_SELFTEST=1: the arsenal opens on the player and, 1.5 s later, goes through every category.
    Per category it counts the items put on, read back (hasWeapon, uniform, vest, headgear, goggles,
    backpack, hmd, primaryWeaponItems, assignedItems, magazines, items) and, where there is one, whether the
    worn model was found. The result is <user dir>\Config\op-arsenal-selftest.txt; the last line is

      OPARSENAL ok=[...] n=[...] model=[...] categories=[...] total=ok/n pose=before/after/restored game=...

    -Game CWA | Arma1 | Arma2 | Arma3  which content is mounted (the Arma folders as on the owner's PCs; -ArmaRoot
                                        overrides). Arma 3 runs the VR scene with an Arma 3 soldier.

    Nothing is deployed. Takes the game lock itself (shared slot) when LOCK_OWNER is not set.
#>
param(
    [string]$GameDir = 'H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered', # fonts, dtaExt, assets
    [string]$Bin = '',
    [ValidateSet('CWA', 'Arma1', 'Arma2', 'Arma3')][string]$Game = 'CWA',
    [string]$ArmaRoot = '',
    [int]$Seconds = 600
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $PSScriptRoot 'with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath,
        '-GameDir', $GameDir, '-Game', $Game, '-Seconds', "$Seconds")
    if ($Bin) { $argv += @('-Bin', $Bin) }
    if ($ArmaRoot) { $argv += @('-ArmaRoot', $ArmaRoot) }
    $env:LOCK_OWNER = 'op-arsenal-selftest'
    $env:LOCK_KIND = 'shared' # a functional test, not a timing run
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; exit $LASTEXITCODE }
    finally { Remove-Item Env:LOCK_OWNER }
}
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }

$steam = Split-Path $GameDir -Parent
if ((Split-Path $GameDir -Leaf) -eq 'Remastered') { $steam = Split-Path $steam -Parent } # ...\common\ARMA Cold War Assault\Remastered
$armaRoots = @{ Arma1 = (Join-Path $steam 'ARMA Gold'); Arma2 = (Join-Path $steam 'Arma 2'); Arma3 = (Join-Path $steam 'Arma 3') }
$sceneRel = $(if ($Game -eq 'Arma3') { 'assets\arsenal\OPArsenalA3.VR\mission.sqm' } else { 'assets\arsenal\OPArsenal.Intro\mission.sqm' })
# the build's own assets (<bin>\assets, or <folder>\assets for <folder>\bin), else the repo's
$mission = @((Join-Path $Bin $sceneRel), (Join-Path (Split-Path $Bin -Parent) $sceneRel), (Join-Path $root $sceneRel)) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (!$mission) { $mission = Join-Path $Bin $sceneRel }
if (!(Test-Path $mission)) { throw "Missing arsenal mission: $mission" }

$out = Join-Path $root ('build/op-arsenal/' + (Get-Date -Format yyyyMMdd-HHmmss) + "-$Game")
New-Item -ItemType Directory -Force $out | Out-Null
$env:POSEIDON_USER_DIR = Join-Path $out 'user'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
$env:POSEIDON_NO_LLM = '1'
$env:OP_ARSENAL_SELFTEST = '1'
$result = Join-Path $env:POSEIDON_USER_DIR 'Config\op-arsenal-selftest.txt'
$log = Join-Path $out 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--no-dev', '--width', '1280', '--height', '720',
    '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'))
if ($Game -ne 'CWA') {
    $armaRoot = if ($ArmaRoot) { $ArmaRoot } else { $armaRoots[$Game] }
    $gameArgs += @(('--' + $Game.ToLower()), ('"' + $armaRoot + '"'))
}
Write-Host "OP arsenal self-test ($Game): $exe"
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null = $p.Handle
try {
    $deadline = (Get-Date).AddSeconds($Seconds)
    while (!(Test-Path $result) -or !(Select-String -Path $result -Pattern '^OPARSENAL ok=' -Quiet)) {
        if ($p.HasExited) { throw "The game ended (exit $($p.ExitCode)) before the self-test wrote $result; see $log" }
        if ((Get-Date) -gt $deadline) { throw "No self-test result after $Seconds s; see $log" }
        Start-Sleep -Seconds 2
    }
}
finally {
    if (!$p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
Get-Content $result | ForEach-Object { Write-Host $_ }
Copy-Item $result (Join-Path $out 'op-arsenal-selftest.txt')
Write-Host "Log: $log"
