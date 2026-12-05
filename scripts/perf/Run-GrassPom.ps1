# GRASS-POM runner: ONE launch per run visits the Everon grass poses; every pose gets one shot per entry of
# -States, and the lever (-Lever, polled per frame) is set to that state before the shot by POSEIDON_SHOT_SETENV,
# so every pose carries a same-exe, same-streaming comparison. Step 0 prices the grass rings with
#   -Lever WGR_GRASS_RING_SKIP -States 0,2,0,1,4,0,7     (1 near, 2 mid, 4 far skipped; 0 = all drawn)
# and the layer A/B is -Lever WGR_GRASS_POM_LAYER -States 0,1,0 (run "ab") / 1,0,1 (run "ba").
# Run only inside the EXCLUSIVE lock, nothing else compiling:
#   LOCK_OWNER=grass-pom LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/perf/Run-GrassPom.ps1 -Out <dir> -Run rings ...
# Needs dist\x64-win-rwdi\OpenPoseidon.exe + wgpu_renderer.dll of ONE build; a private Grove cache with OP_GROVE_GENERATE=0.
param(
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$Run,
    [string]$Lever = 'WGR_GRASS_RING_SKIP',
    [string[]]$States = @('0', '2', '0', '1', '4', '0', '7'),
    [string[]]$PoseNames = @('meadow', 'field'),
    [switch]$Look,
    [string]$GroveCache = 'D:\OPBuild\grass-pom\gcache',
    [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe'
$dll = Join-Path $repo 'dist\x64-win-rwdi\wgpu_renderer.dll'
foreach ($f in $exe, $dll) { if (-not (Test-Path $f)) { throw "missing $f" } }
$dt = [math]::Abs(((Get-Item $exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
if ($dt -gt 30) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
$commit = (git -C $repo rev-parse --short HEAD).Trim()

# X Z AGL az el. The soldier (the player, moved by init.sqs) stands 130 m north of the meadow camera: inside the
# layer's band once the mid ring ends at ~120 m, so the layer's missing cover at his feet is on the sheet.
$allPoses = [ordered]@{
    'meadow'  = '8118.37 4108.41 1.7 90 -4'
    'field'   = '5886.60 5843.48 6.0 51.5 -16.8'
    'crest'   = '8118.37 4108.41 0.6 200 1'
    'edge'    = '5025.31 4000.47 1.7 0 0'
    'soldier' = '8118.37 4108.41 1.7 0 -1'
}
$poses = @($PoseNames | ForEach-Object { , @($_, $allPoses[$_]) })

$m = Join-Path $Out 'mission\gp_h12.eden'
New-Item -ItemType Directory -Force $m | Out-Null
Copy-Item (Join-Path $repo 'scripts\forest-vox\perf_field.eden\mission.sqm') (Join-Path $m 'mission.sqm') -Force
"~2`r`nplayer setPos [8118.37, 4238.41, 0]`r`nplayer setDir 180`r`n" | Set-Content -Encoding ascii (Join-Path $m 'init.sqs')
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')

$dir = Join-Path $Out $Run
if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $Run (done)"; exit 0 }
if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
New-Item -ItemType Directory -Force $dir | Out-Null
$settle = if ($Look) { 14 } else { 16 }   # first shot of a pose after the teleport
$gap = if ($Look) { 4 } else { 10 }        # between the shots of a pose
$load = 75                                 # app start -> first shot
$n = $States.Count
$times = @(); $names = @(); $setenv = @(); $poseList = @()
$t = $load
$k = 0
for ($p = 0; $p -lt $poses.Count; $p++) {
    if ($p -gt 0) { $t += $settle }
    for ($s = 0; $s -lt $n; $s++) {
        if ($s -gt 0) { $t += $gap }
        $times += $t
        $names += "$($poses[$p][0])_${s}_$($States[$s])"
        # after shot k: the next shot's state and pose
        $next = $States[($s + 1) % $n]
        $setenv += "${k}:$Lever=$next"
        $np = if ($s -lt $n - 1) { $p } else { [math]::Min($p + 1, $poses.Count - 1) }
        $poseList += $poses[$np][1]
        $k++
    }
}
$envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0';
    WGR_GPU_REGIONS_ALL = '1'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_LOD_FIX = '0.05';
    OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0'; $Lever = $States[0];
    POSEIDON_FREEFLY_POSES = ($poseList -join ';'); POSEIDON_SHOT_SETENV = ($setenv -join ';') }
if ($Look) { $envs['POSEIDON_WIND_OVERRIDE'] = '0 0 0' }
$d2 = $dir.Replace('\', '/')
$trig = (0..($times.Count - 1) | ForEach-Object { "$($times[$_])s:$d2/$($names[$_]).png" }) -join ','
$p0 = $poses[0][1].Split(' ')
$argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
    '--test-mission', ('"' + $m + '"'),
    '--test-world-freefly', $p0[0], $p0[1], $p0[2], $p0[3], $p0[4],
    '--auto-screenshot', ('"' + $trig + '"'),
    '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
    '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
# no compiler beside a timing run: wait up to 30 min for 20 quiet s
$quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
    $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
    if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
    Start-Sleep -Seconds 2
}
$other = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' })
if ($other.Count -gt 0) { throw 'another OpenPoseidon is running; not launching beside it' }
Write-Host "== $Run, $($times.Count) shots, last at $($times[-1]) s"
foreach ($key in $envs.Keys) { Set-Item "Env:$key" $envs[$key] }
$t0 = Get-Date
$proc = Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru `
    -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
$deadline = (Get-Date).AddSeconds($times[-1] + 150)
try {
    while (-not $proc.HasExited) {
        $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name } | ForEach-Object { $_.Name })
        if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
        $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $proc.Id })
        if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
        if ((Get-Date) -gt $deadline) { Stop-Process -Id $proc.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
        Start-Sleep -Seconds 2
    }
} finally {
    if (-not $proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
    foreach ($key in $envs.Keys) { Remove-Item "Env:$key" -ErrorAction SilentlyContinue }
}
@("start $($t0.ToString('o'))", "commit $commit", "run $Run lever=$Lever states=$($States -join ',')",
  ("env " + (($envs.Keys | Sort-Object | ForEach-Object { "$_=$($envs[$_])" }) -join ' ')),
  ("shots " + ($names -join ' '))) | Set-Content (Join-Path $dir 'arm.txt')
Write-Host 'done'
