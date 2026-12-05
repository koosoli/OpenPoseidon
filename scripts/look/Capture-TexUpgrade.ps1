# TEX-UPGRADE capture: ONE launch per arm visits Nogova (the start world), Everon, Malden and Kolgujev
# (POSEIDON_SHOT_SWITCH_WORLD) at fixed freefly poses (heights above ground, POSEIDON_FREEFLY_AGL=1).
# Every shot writes its own metrics (GPU regions). Object-texture overrides are read once per launch, so every arm
# is its own launch. Run only through scripts/with-game-lock.sh (LOCK_KIND=exclusive when the GPU ms count):
#   LOCK_OWNER=tex-upgrade bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/look/Capture-TexUpgrade.ps1 `
#       -Out D:\OpenPoseidonAssets\captures\tex-upgrade\runs -PoseSet audit -Arms 'today=WGR_TEX_UPGRADE=0;new=-' -Mod <pack>
# Arms: name=ENV=V,ENV=V ('-' = no extra env). -Exe defaults to this worktree's dist build.
param(
    [string]$Out = 'D:\OpenPoseidonAssets\captures\tex-upgrade\runs',
    [string]$PoseSet = 'audit',
    [string[]]$Arms = @('today=-'),
    [int]$Reps = 1,
    [string]$Exe = '',
    [string]$GroveCache = 'D:\OPBuild\tex-upgrade\gcache',
    [string]$Mod = ''   # a mod folder to mount (--mod), e.g. a scratch @OP_VisualUpgrade with the arm's pack
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not $Exe) {
    $cand = @(Get-ChildItem (Join-Path $repo 'dist') -Recurse -Filter OpenPoseidon.exe -ErrorAction SilentlyContinue)
    if ($cand.Count -lt 1) { throw 'no OpenPoseidon.exe under dist' }
    $Exe = $cand[0].FullName
}
$dll = Join-Path (Split-Path $Exe) 'wgpu_renderer.dll'
$dt = [math]::Abs(((Get-Item $Exe).LastWriteTime - (Get-Item $dll).LastWriteTime).TotalMinutes)
if ($dt -gt 60) { throw "exe and dll differ by $([int]$dt) min: not one build (the development guidelines rule 0)" }
$commit = (git -C $repo rev-parse --short HEAD).Trim()
$game = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault'
$mission = Join-Path $repo 'tests\perf\missions\perf_town.noe'
# world, name, X, Z, AGL, azimuth (0 = north), elevation. The first pose is the --test-world-freefly pose on Nogova
# (the player is grounded there): a high one.
$sets = @{
    'audit' = @(
        @('Noe', 'noe_town_mid', 10875, 3050, 30, 20, -20),
        @('Noe', 'noe_cliff_mid', 1211, 4215, 4, 0, -3),
        @('Noe', 'noe_cliff_close', 1211, 4238, 2, 0, 0),
        @('Noe', 'noe_street', 5375, 6600, 1.8, 0, -3),
        @('Eden', 'eden_town', 5125, 10340, 1.8, 0, -3),
        @('Eden', 'eden_town_mid', 5125, 10250, 30, 0, -20),
        @('Eden', 'eden_stonewall', 1358, 6029, 1.8, 270, -6),
        @('Eden', 'eden_rock', 9237, 1030, 3, 0, 0),
        @('Abel', 'abel_town', 5875, 3600, 1.8, 0, -3),
        @('Abel', 'abel_rock', 1948, 2160, 3, 0, 0),
        @('Abel', 'abel_boulders', 3908, 8318, 2, 0, -5),
        @('Cain', 'cain_town', 5625, 6850, 1.8, 0, -3),
        @('Cain', 'cain_rock', 1769, 7255, 3, 0, 0)
    )
    # per replaced texture: ~3 m, ~15 m, ~80 m
    'ab' = @(
        @('Noe', 'slate_80m', 7130, 11170, 10, 180, -3),
        @('Noe', 'slate_15m', 7120.5, 11100, 2, 180, 3),
        @('Noe', 'slate_3m', 7120.5, 11089, 1.8, 180, 0),
        @('Noe', 'sandstone_80m', 1211, 4172, 8, 0, -3),
        @('Noe', 'sandstone_15m', 1211, 4237, 2, 0, 3),
        @('Noe', 'sandstone_3m', 1211, 4246, 1.8, 0, 8),
        @('Eden', 'stonewall_80m', 1432, 6029, 10, 270, -6),
        @('Eden', 'stonewall_15m', 1367, 6029, 1.8, 270, -3),
        @('Eden', 'stonewall_3m', 1355, 6029, 1.8, 270, -5),
        @('Abel', 'pale_80m', 1948.5, 2105, 8, 0, -2),
        @('Abel', 'pale_15m', 1948.5, 2170, 2, 0, 3),
        @('Abel', 'pale_3m', 1948.5, 2181, 1.8, 0, 5),
        @('Cain', 'dark_80m', 1769, 7200, 15, 0, -5),
        @('Cain', 'dark_15m', 1769, 7266, 3, 0, 3),
        @('Cain', 'dark_3m', 1769, 7277, 2, 0, 5)
    )
}
if ($Arms.Count -eq 1 -and $Arms[0].Contains(';')) { $Arms = $Arms[0].Split(';') }   # bash -> powershell -File passes one string
$poses = $sets[$PoseSet]
if (-not $poses) { throw "unknown pose set $PoseSet" }
$times = @(); $switch = @()
$t = 50
for ($i = 0; $i -lt $poses.Count; $i++) {
    if ($i -gt 0) {
        if ($poses[$i][0] -ne $poses[$i - 1][0]) { $switch += "$($i - 1):$($poses[$i][0])"; $t += 50 } else { $t += 10 }
    }
    $times += $t
}
$rest = @()
for ($i = 1; $i -lt $poses.Count; $i++) { $p = $poses[$i]; $rest += "$($p[2]) $($p[3]) $($p[4]) $($p[5]) $($p[6])" }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_LOAD_PREPARSE = '0'; OP_GROVE_GENERATE = '0'; OP_GROVE_CACHE = $GroveCache;
    POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1'; POSEIDON_WIND_OVERRIDE = '0 0 0';
    POSEIDON_FREEFLY_DRIFT = '0,0,0'; POSEIDON_FREEFLY_AGL = '1'; POSEIDON_FREEFLY_POSES = ($rest -join ';');
    POSEIDON_SHOT_SWITCH_WORLD = ($switch -join ';') }
New-Item -ItemType Directory -Force $Out | Out-Null
$compilerNames = @('clang', 'clang-cl', 'clang++', 'cl', 'rustc', 'cargo', 'ninja', 'lld-link', 'link')
for ($rep = 1; $rep -le $Reps; $rep++) {
    foreach ($spec in $Arms) {
        $arm, $envs = $spec.Split('=', 2)
        $keys = @()
        foreach ($k in $common.Keys) { Set-Item "Env:$k" $common[$k] }
        if ($envs -and $envs -ne '-') { foreach ($kv in $envs.Split(',')) { $k, $v = $kv.Split('=', 2); Set-Item "Env:$k" $v; $keys += $k } }
        $dir = Join-Path $Out "${PoseSet}_${arm}_$rep"
        $last = $poses[$poses.Count - 1][1]
        if (Test-Path (Join-Path $dir "$last.png")) { foreach ($k in $keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }; continue }
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
        New-Item -ItemType Directory -Force $dir | Out-Null
        $trig = @()
        for ($i = 0; $i -lt $poses.Count; $i++) { $trig += "$($times[$i])s:$dir\$($poses[$i][1]).png" }
        $p0 = $poses[0]
        $argv = @('--render=wgpu', '--window', '--width=1280', '--height=720', '--dev', '-nosplash',
            '--test-mission', ('"' + $mission + '"'), '--test-world-freefly', "$($p0[2])", "$($p0[3])", "$($p0[4])", "$($p0[5])", "$($p0[6])",
            '--auto-screenshot', ('"' + ($trig -join ',') + '"'),
            '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
            '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'), '--log-level', 'info')
        if ($Mod) { $argv += @('--mod', ('"' + $Mod + '"')) }
        $quiet = 0; $waitEnd = (Get-Date).AddMinutes(30)
        while ($quiet -lt 20 -and (Get-Date) -lt $waitEnd) {
            $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name })
            if ($c.Count -gt 0) { $quiet = 0 } else { $quiet += 2 }
            Start-Sleep -Seconds 2
        }
        $other = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -in @('OpenPoseidon', 'ColdWarAssault', 'PoseidonGame') })
        if ($other.Count -gt 0) { throw 'another game instance is running; not launching beside it' }
        Write-Host "$PoseSet $arm rep $rep"
        $t0 = Get-Date
        $p = Start-Process -FilePath $Exe -WorkingDirectory $game -ArgumentList $argv -PassThru `
            -RedirectStandardOutput (Join-Path $dir 'out.txt') -RedirectStandardError (Join-Path $dir 'err.txt')
        $deadline = (Get-Date).AddSeconds($times[$times.Count - 1] + 150)
        try {
            while (-not $p.HasExited) {
                $c = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $compilerNames -contains $_.Name } | ForEach-Object { $_.Name })
                if ($c.Count -gt 0) { ((Get-Date).ToString('HH:mm:ss') + ' ' + ($c -join ',')) | Add-Content (Join-Path $dir 'COMPILERS') }
                $o = @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.Name -eq 'OpenPoseidon' -and $_.Id -ne $p.Id })
                if ($o.Count -gt 0) { 'other game' | Add-Content (Join-Path $dir 'CONTENDED') }
                if ((Get-Date) -gt $deadline) { Stop-Process -Id $p.Id -Force; 'timeout' | Set-Content (Join-Path $dir 'TIMEOUT'); break }
                Start-Sleep -Seconds 2
            }
        } finally {
            if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
        }
        @("start $($t0.ToString('o'))", "commit $commit", "exe $Exe", "arm $spec") | Set-Content (Join-Path $dir 'arm.txt')
        Start-Sleep -Seconds 3
        foreach ($k in $keys) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
    }
}
Write-Host 'done'
