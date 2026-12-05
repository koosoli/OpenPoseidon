# CULL-CELLS A/B (WGR_CULL_CELLS, polled per frame): ONE launch per rep visits Everon stand/inside/meadow/village/town,
# then Malden town and Nogova town (POSEIDON_SHOT_SWITCH_WORLD). Every pose gets three shots X, Y, X with the switch
# flipped between them by POSEIDON_SHOT_SETENV, so each pose carries a same-exe, same-streaming A/B (shots 1, 2) and a
# same-state control (shots 0, 2). Rep "ab" starts off, rep "ba" starts on, so a linear drift cancels in the mean.
# Run "look": wind 0, shots 3 s apart (the identity sheet) and WGR_CULL_CELLS_VERIFY=1 (in-frame identity check: COUNT
# also classifies every instance a cell skipped and logs how many it would have kept); no timing use.
# Run only inside the EXCLUSIVE lock, nothing else compiling:
#   LOCK_OWNER=cull-cells LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/perf/Run-CullCells.ps1 -Out D:\OpenPoseidonAssets\captures\cull-cells\runs
# Needs dist\x64-win-rwdi\OpenPoseidon.exe + wgpu_renderer.dll of ONE build; a private Grove cache (-GroveCache, a copy
# of complete packs) with OP_GROVE_GENERATE=0, so the owner's cache is untouched.
param(
    [Parameter(Mandatory)][string]$Out,
    [string[]]$Runs = @('ab', 'ba', 'look'),
    [string]$GroveCache = '',
    [string]$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not $GroveCache) { $GroveCache = Join-Path $repo 'build\gcache' }
$exe = Join-Path $repo 'dist\x64-win-rwdi\OpenPoseidon.exe'
$dll = Join-Path $repo 'dist\x64-win-rwdi\wgpu_renderer.dll'
foreach ($f in $exe, $dll) { if (-not (Test-Path $f)) { throw "missing $f" } }
$dt = [math]::Abs(((Get-Item $exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
if ($dt -gt 30) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
$commit = (git -C $repo rev-parse --short HEAD).Trim()

# name, X Z AGL az el (docs/handover/OFP-PERF.md poses; Malden/Nogova towns at eye height, level view)
$poses = @(
    @('stand', '5060.37 6040.41 1.7 20 0'),
    @('inside', '5077.43 6040.61 1.7 100 0'),
    @('meadow', '8118.37 4108.41 1.7 0 10'),
    @('village', '6748.37 5815.41 1.7 0 8'),
    @('town', '5120.37 3930.41 1.7 10 2'),
    @('mtown', '7800.37 10100.41 1.7 0 2'),
    @('ntown', '2402.37 9740.41 1.7 0 2')
)
$worldAt = @{ 5 = 'Abel'; 6 = 'Noe' }   # pose index -> world switched to before it

$m = Join-Path $Out 'mission\cc_h12.eden'
New-Item -ItemType Directory -Force $m | Out-Null
Copy-Item (Join-Path $repo 'scripts\forest-vox\perf_field.eden\mission.sqm') (Join-Path $m 'mission.sqm') -Force
"~2`r`nplayer setPos [6532, 6466, 0]`r`n" | Set-Content -Encoding ascii (Join-Path $m 'init.sqs')
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')

foreach ($run in $Runs) {
    $dir = Join-Path $Out $run
    if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $run (done)"; continue }
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $look = $run -eq 'look'
    $first = if ($run -eq 'ba') { '1' } else { '0' }
    $second = if ($first -eq '1') { '0' } else { '1' }
    $settle = if ($look) { 14 } else { 16 }   # first shot of a pose after the teleport
    $gap = if ($look) { 3 } else { 12 }        # between the three shots of a pose
    $load = 75                                 # app start -> first shot; also after a world switch
    $times = @(); $names = @(); $setenv = @(); $poseList = @(); $switch = @()
    $t = $load
    $k = 0
    for ($p = 0; $p -lt $poses.Count; $p++) {
        if ($p -gt 0) { $t += $(if ($worldAt.ContainsKey($p)) { $load } else { $settle }) }
        for ($s = 0; $s -lt 3; $s++) {
            if ($s -gt 0) { $t += $gap }
            $times += $t
            $state = if ($s -eq 1) { $second } else { $first }
            $names += "$($poses[$p][0])_${s}_$state"
            # after shot k: the next shot's state and pose
            $next = if ($s -eq 0) { $second } else { $first }
            $setenv += "${k}:WGR_CULL_CELLS=$next"
            $np = if ($s -lt 2) { $p } else { [math]::Min($p + 1, $poses.Count - 1) }
            $poseList += $poses[$np][1]
            if ($s -eq 2 -and $worldAt.ContainsKey($p + 1)) { $switch += "${k}:$($worldAt[$p + 1])" }
            $k++
        }
    }
    $envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0';
        WGR_GPU_REGIONS_ALL = '1'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_LOD_FIX = '0.05';
        OP_GROVE_CACHE = $GroveCache; OP_GROVE_GENERATE = '0'; WGR_CULL_CELLS = $first;
        POSEIDON_FREEFLY_POSES = ($poseList -join ';'); POSEIDON_SHOT_SETENV = ($setenv -join ';');
        POSEIDON_SHOT_SWITCH_WORLD = ($switch -join ';') }
    if ($look) { $envs['POSEIDON_WIND_OVERRIDE'] = '0 0 0'; $envs['WGR_CULL_CELLS_VERIFY'] = '1' }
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
    Write-Host "== $run (first state $first), $($times.Count) shots, last at $($times[-1]) s"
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
    @("start $($t0.ToString('o'))", "commit $commit", "run $run first=$first",
      ("env " + (($envs.Keys | Sort-Object | ForEach-Object { "$_=$($envs[$_])" }) -join ' ')),
      ("shots " + ($names -join ' '))) | Set-Content (Join-Path $dir 'arm.txt')
    Start-Sleep -Seconds 3
}
Write-Host 'done'
