# LAWN runner (lawn/mod.rs): ONE launch visits the poses; every pose gets one shot per entry of -States, and
# WGR_LAWN (polled per frame) is set to that state before the shot by POSEIDON_SHOT_SETENV, so every pose carries a
# same-exe, same-streaming OFF/ON comparison. WGR_LAWN is set at launch (to the first state), so the layer is
# compiled in and baked in both arms; -Baseline launches WITHOUT it (the shader and layout as before) for the cost of
# compiling it in. A copy of Run-GrassPom.ps1 with the poses as a parameter.
#   LOCK_OWNER=lawn LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/perf/Run-Lawn.ps1 -Out <dir> -Run ab
# Needs distd-win-rwdi\OpenPoseidon.exe + wgpu_renderer.dll of ONE build; a private Grove cache with OP_GROVE_GENERATE=0.
param(
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string]$Run,
    [string]$Lever = 'WGR_LAWN',
    [string[]]$States = @('0', '1', '0', '1'),
    [string[]]$PoseNames = @('h10', 'h40', 'h150', 'eye'),
    [switch]$Look,
    [switch]$Baseline,
    # (powershell -File passes a list as ONE string: these split it)
    [string]$StatesCsv = '',
    [string]$PoseCsv = '',
    # Whole World (Earth) instead of Everon: the fixture world at -Latitude/-Longitude from -EarthCache (a COPY of the
    # owner's world-stream cache: the game writes tiles into it), poses in its local frame around 6400 6400.
    [switch]$Earth,
    [string]$EarthCache = '',
    [double]$Latitude = 46.6,
    [double]$Longitude = 8.1,
    [string]$ExtraEnv = '',
    [string]$GroveCache = 'D:\OPBuild\lawn\gcache',
    [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
)
$ErrorActionPreference = 'Stop'
if ($StatesCsv) { $States = $StatesCsv -split ',' }
if ($PoseCsv) { $PoseNames = $PoseCsv -split ',' }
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
    'h10'    = '5886.60 5843.48 10 51.5 -12'
    'h40'    = '5886.60 5843.48 40 51.5 -18'
    'h150'   = '5886.60 5843.48 150 51.5 -25'
    'eye'    = '8118.37 4108.41 1.7 90 -4'
    'meadow' = '8118.37 4108.41 1.7 90 -4'
    'field'  = '5886.60 5843.48 6.0 51.5 -16.8'
    'e2'     = '6400 6400 2 0 -6'
    'e40'    = '6400 6400 40 0 -18'
    'e150'   = '6400 6400 150 0 -25'
}
$poses = @($PoseNames | ForEach-Object { , @($_, $allPoses[$_]) })

$m = Join-Path $Out 'mission\lawn_h12.eden'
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
$load = if ($Earth) { 150 } else { 75 }    # app start -> first shot
$n = $States.Count
$times = @(); $names = @(); $setenv = @(); $poseList = @()
$t = $load
$k = 0
for ($p = 0; $p -lt $poses.Count; $p++) {
    if ($p -gt 0) { $t += $settle }
    for ($s = 0; $s -lt $n; $s++) {
        if ($s -gt 0) { $t += $gap }
        $times += $t
        $names += "$($poses[$p][0])_${s}_$($States[$s].Replace('+', 'p').Replace('=', '-'))"
        # after shot k: the next shot's state and pose
        $next = $States[($s + 1) % $n]
        # a state "v+NAME=x+..." also sets NAME=x with the lever
        $parts = $next -split '\+'
        $setenv += "${k}:$Lever=$($parts[0])"
        foreach ($extra in $parts[1..($parts.Count - 1)] | Where-Object { $_ -match '=' -and $parts.Count -gt 1 }) { $setenv += "${k}:$extra" }
        $np = if ($s -lt $n - 1) { $p } else { [math]::Min($p + 1, $poses.Count - 1) }
        $poseList += $poses[$np][1]
        $k++
    }
}
$envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0';
    WGR_GPU_REGIONS_ALL = '1'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_LOD_FIX = '0.05';
    OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0';
    POSEIDON_FREEFLY_POSES = ($poseList -join ';'); POSEIDON_SHOT_SETENV = ($setenv -join ';') }
if ($Look) { $envs['POSEIDON_WIND_OVERRIDE'] = '0 0 0' }
$worldArgs = @()
if ($Earth) {
    if (-not $EarthCache -or -not (Test-Path $EarthCache)) { throw 'Earth needs -EarthCache (a copy of world-stream)' }
    $world = & (Join-Path $repo 'scripts\Launch-WholeWorld.ps1') -PrepareOnly -CacheDirectory $EarthCache
    $m = Join-Path $EarthCache 'fixture\earth-preview.abel'
    $worldArgs = @('--test-world', ('"' + $world + '"'), '--test-world-hour', '12', '--vd', '20000')
    $envs['POSEIDON_WHOLE_WORLD'] = '1'
    $envs['POSEIDON_EARTH_LATITUDE'] = $Latitude.ToString([Globalization.CultureInfo]::InvariantCulture)
    $envs['POSEIDON_EARTH_LONGITUDE'] = $Longitude.ToString([Globalization.CultureInfo]::InvariantCulture)
    $envs['POSEIDON_EARTH_CACHE'] = $EarthCache
    $envs['POSEIDON_EARTH_IMAGERY_PROVIDER'] = 'esri'
}
if ($Baseline) { $envs.Remove('POSEIDON_SHOT_SETENV'); Remove-Item Env:WGR_LAWN -ErrorAction SilentlyContinue } else {
    $first = $States[0] -split '\+'
    $envs[$Lever] = $first[0]
    foreach ($extra in $first | Select-Object -Skip 1) { $kk, $vv = $extra -split '=', 2; $envs[$kk] = $vv }
}
foreach ($kv in ($ExtraEnv -split ';' | Where-Object { $_ -match '=' })) { $k, $v = $kv -split '=', 2; $envs[$k.Trim()] = $v.Trim() }
$d2 = $dir.Replace('\', '/')
$trig = (0..($times.Count - 1) | ForEach-Object { "$($times[$_])s:$d2/$($names[$_]).png" }) -join ','
$p0 = $poses[0][1].Split(' ')
$argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
    '--test-mission', ('"' + $m + '"')) + $worldArgs + @(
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
