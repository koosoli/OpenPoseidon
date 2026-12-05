# WORLD-LEAK regression harness (owner 2026-11-23): an Arma 1 world (Sahrani) and then an OFP world (Everon) in ONE
# launch, as the owner does from the menu. The previous world's trees used to stand in the next world's sky.
# Shots: sara_forest (Sahrani), then POSEIDON_SHOT_SWITCH_WORLD switches to Eden and everon_* look out to the horizon.
# PASS = the log's "World switch residue" line reads 0 for every field after the release, and no
# "survived the release" warning. Run only through scripts/with-game-lock.sh (LOCK_KIND=shared is enough: a look).
#   LOCK_KIND=shared LOCK_OWNER="world-leak" scripts/with-game-lock.sh powershell -File scripts\world\Capture-WorldSwitchLeak.ps1 -Out D:\OpenPoseidonAssets\captures\world-leak\after
# Private Grove cache (OP_GROVE_CACHE, OP_GROVE_GENERATE=0): the owner's is never touched. Freefly, windowed 1280x720.
param(
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Exe = '',
    [string]$GroveCache = 'D:\OPBuild\world-leak\gcache'
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) { $Exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
# The Arma 1 data lives in the main checkout's packages\ (gitignored), not in a worktree.
$a1 = Join-Path $repo 'packages\a1-compat'
if (-not (Test-Path "$a1\world\sara\sara.wrp")) {
    $main = (& git -C $repo worktree list --porcelain | Select-Object -First 1) -replace '^worktree ', ''
    $a1 = Join-Path $main 'packages\a1-compat'
}
if (-not (Test-Path "$a1\world\sara\sara.wrp")) { throw "no Sahrani at $a1\world\sara\sara.wrp" }
$mission = Join-Path $game 'dev-missions\devtest.abel'
# name, X, Z, Y (above ground, POSEIDON_FREEFLY_AGL=1), azimuth, elevation
$poses = @(
    @('sara_forest', 11183, 10733, 150, 110, -8),
    @('everon_north', 6400, 6400, 120, 0, -3),
    @('everon_east', 6400, 6400, 120, 90, -3),
    @('everon_south', 6400, 6400, 120, 180, -3),
    @('everon_west', 6400, 6400, 120, 270, -3)
)
$times = @(75, 150, 158, 166, 174) # Everon loads after shot 0
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[1]) $($p[2]) $($p[3]) $($p[4]) $($p[5])" }
$envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $GroveCache;
    POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    POSEIDON_SHOT_SWITCH_WORLD = '0:Eden' }
foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
New-Item -ItemType Directory -Force $Out | Out-Null
$trig = @()
for ($i = 0; $i -lt $poses.Count; $i++) { $trig += "$($times[$i])s:$Out\$($poses[$i][0]).png" }
$p0 = $poses[0]
$log = Join-Path $Out 'game.log'
$argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
    '--test-mission', ('"' + $mission + '"'),
    '--test-world', ('"' + "$a1\world\sara\sara.wrp" + '"'), '--addon-root', ('"' + "$a1\addons" + '"'),
    '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])", '--test-world-hour', '12',
    '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
    '--log-file', ('"' + $log + '"'), '--log-level', 'info')
$p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
    -RedirectStandardOutput (Join-Path $Out 'out.txt') -RedirectStandardError (Join-Path $Out 'err.txt')
$deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + 180)
try {
    while (-not $p.HasExited) {
        if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content (Join-Path $Out 'TIMEOUT'); break }
        Start-Sleep -Seconds 2
    }
} finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
$lines = @(Select-String -Path $log -Pattern 'World switch residue|survived the release|Far instance tier:|POSEIDON_SHOT_SWITCH_WORLD' | ForEach-Object { $_.Line })
$lines | Set-Content (Join-Path $Out 'residue.txt')
$lines | ForEach-Object { Write-Host $_ }
$residue = @($lines | Where-Object { $_ -match 'World switch residue' })
if ($residue.Count -eq 0) { Write-Host 'FAIL: no world switch happened (no residue line)'; exit 2 }
$leaked = @($residue | Where-Object { $_ -notmatch 'after retained 0 proxy parents 0 far 0 clutter 0 far proxy rows 0$' })
if ($leaked.Count -gt 0) { Write-Host "FAIL: the previous world survived the switch"; exit 1 }
Write-Host 'PASS: nothing of the previous world survived the switch'
