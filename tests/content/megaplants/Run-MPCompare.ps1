# MEGAPLANTS-COMPARE: Megaplants vs Grove vs SWV, one launch per arm x rep, freefly poses, 1280x720 window.
# Game-folder exe (no deploy). Per-frame GPU totals from WGR_GPU_TRACE_REGIONS on stderr (mp_parse.py), one PNG per pose.
# Run ONLY inside the lock:
#   LOCK_OWNER=megaplants LOCK_KIND=exclusive bash scripts/with-game-lock.sh powershell -File <this> -Out <dir> -Arms ...
# Arms: look_grove look_swv (look mission, 8 poses) | none grove swv mp mpeq (timing mission, 4 poses).
# Inputs: mp_compare.py output (<Cmp>\@OP_MPCompare, <Cmp>\missions) and the ue2op add-on (<Pack>).
param(
    [Parameter(Mandatory)][string]$Out,
    [Parameter(Mandatory)][string[]]$Arms,
    [int]$Rep = 1,
    [string]$Cmp = 'D:\OpenPoseidonAssets\fab\megaplants\compare',
    [string]$Pack = 'D:\OpenPoseidonAssets\fab\megaplants\ue2op\@OP_Megaplants',
    [int]$LoadSeconds = 90,
    [int]$Gap = 16
)
$ErrorActionPreference = 'Stop'
$Arms = @($Arms -join ',' -split ',')
$Game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$exe = Join-Path $Game 'OpenPoseidon.exe'
$stamp = (Get-Content (Join-Path $Game 'DEPLOYED-FROM.txt') -Raw).Trim()
$swv = @{ OP_TREES = '0'; OP_GROVE_SINGLES = '0' }
$specs = @{
    look_grove = @{ Mission = 'look'; Env = @{ WGR_GRASS = '0' } }   # look arms: no engine grass (it hides the reeds)
    look_swv   = @{ Mission = 'lookstock'; Env = @{ OP_TREES = '0'; OP_GROVE_SINGLES = '0'; WGR_GRASS = '0' } }
    none       = @{ Mission = 'none'; Env = @{} }
    grove      = @{ Mission = 'stock'; Env = @{} }
    swv        = @{ Mission = 'stock'; Env = $swv }
    mp         = @{ Mission = 'mp'; Env = @{} }
    mpeq       = @{ Mission = 'mpeq'; Env = @{} }
}
# poses (name, x, z, agl, az, el) at the real site, written by mp_compare.py
$pj = Get-Content (Join-Path $Cmp 'poses.json') -Raw | ConvertFrom-Json
$poseSets = @{ look = @($pj.look); timing = @($pj.timing) }
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
foreach ($arm in $Arms) {
    $spec = $specs[$arm]
    $set = if ($spec.Mission -like 'look*') { 'look' } else { 'timing' }
    $poses = $poseSets[$set]
    $n = $poses.Count
    $gapA = if ($set -eq 'look') { 12 } else { $Gap }
    $dir = Join-Path $Out "${arm}_r$Rep"
    if (Test-Path (Join-Path $dir 'arm.txt')) { Write-Host "skip $dir"; continue }
    if (Test-Path (Join-Path $Out 'STOP')) { Write-Host 'STOP file'; break }
    if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
    New-Item -ItemType Directory -Force $dir | Out-Null
    $times = 0..($n - 1) | ForEach-Object { $LoadSeconds + $_ * $gapA }
    $p0 = $poses[0]
    $rest = @($poses | Select-Object -Skip 1 | ForEach-Object { "$($_[1]) $($_[2]) $($_[3]) $($_[4]) $($_[5])" })
    $envs = @{ POSEIDON_NO_LLM = '1'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1';
        WGR_TREE_CENSUS = '1'; POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1';
        WGR_GPU_TRACE_REGIONS = ((0..94) -join ','); POSEIDON_FREEFLY_POSES = ($rest -join ';') }
    foreach ($k in $spec.Env.Keys) { $envs[$k] = $spec.Env[$k] }
    $d2 = $dir.Replace('\', '/')
    $trig = (0..($n - 1) | ForEach-Object { "$($times[$_])s:$d2/$($poses[$_][0]).png" }) -join ','
    $m = Join-Path $Cmp "missions\mpcmp_$($spec.Mission).eden"
    $mods = (Join-Path $Cmp '@OP_MPCompare') + ';' + $Pack
    $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
        '--test-mission', ('"' + $m + '"'),
        '--test-world-freefly', "$($p0[1])", "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])",
        '--auto-screenshot', $trig, '--mod', ('"' + $mods + '"'),
        '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
        '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
    Write-Host "== $arm rep $Rep ($set, $n poses)"
    $waitUntil = (Get-Date).AddMinutes(10)
    while ($true) {
        if (@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' }).Count -gt 0) {
            'other game before launch' | Set-Content (Join-Path $dir 'CONTENDED'); throw 'another OpenPoseidon runs' }
        $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name -or $_.Name -like 'wgpu_renderer-*' })
        if ($c.Count -eq 0 -or (Get-Date) -gt $waitUntil) { break }
        ((Get-Date).ToString('HH:mm:ss') + ' waiting for compilers') | Add-Content (Join-Path $Out 'prewait.log')
        Start-Sleep -Seconds 10
    }
    foreach ($k in $envs.Keys) { Set-Item "Env:$k" $envs[$k] }
    $t0 = Get-Date
    $p = Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru `
        -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
    $deadline = (Get-Date).AddSeconds($times[$n - 1] + 150)
    $peak = 0
    while (-not $p.HasExited) {
        try { $ws = (Get-Process -Id $p.Id -ErrorAction Stop).WorkingSet64; if ($ws -gt $peak) { $peak = $ws } } catch {}
        $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name -or $_.Name -like 'wgpu_renderer-*' } | ForEach-Object { $_.Name })
        if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
        if (@(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $p.Id }).Count -gt 0) {
            'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
        if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
        Start-Sleep -Seconds 2
    }
    foreach ($k in $envs.Keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    @("start $($t0.ToString('o'))", "stamp $stamp", "arm $arm rep $Rep set $set", "mission $m", "mods $mods",
      "gap $gapA load $LoadSeconds poses $(($poses | ForEach-Object { $_[0] }) -join ',')",
      "peak_working_set_mb $([int]($peak / 1MB))",
      ("env " + (($envs.Keys | Where-Object { $_ -ne 'WGR_GPU_TRACE_REGIONS' } | Sort-Object | ForEach-Object { "$_=$($envs[$_])" }) -join ' ')),
      "argv $($argv -join ' ')") | Set-Content (Join-Path $dir 'arm.txt')
    Start-Sleep -Seconds 3
}
Write-Host 'done'
