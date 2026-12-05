<#
.SYNOPSIS
    LOAD CANARY: load OFP Everon and native Reforger Everon with a given exe+DLL pair and compare
    world load time and object counts against tests/canary/load-baseline.json.
.DESCRIPTION
    Why this exists (owner, 2026-11-17: "make sure this does not happen again"). Three regressions
    reached the owner in one week and none of them was visible to anything that ran:
      1. CLUSTER-LOD-STATIC default-on (68b78e089) added 14-25 s to every world load. Only GPU
         frame time was measured.
      2. MAT-LEGACY-RVMAT (c8d119a2f) wrote an unlocked std::unordered_map from task-pool workers;
         the native Reforger load hung in world.load (fixed 96c70612a). Unit tests ran one thread.
      3. The 2026-11-14 Arma Reforger Steam update moved Everon's trees into Eden.wst; the loader
         read 123,234 placements instead of 1,233,078 (fixed a4ccd987c). Nothing compared counts.
    And the deploy smoke only booted the game. This loads both worlds the way a player does and
    fails on the three symptoms: load time, a world.load hang, and object counts.

    Inside ONE exclusive game-lock hold (run it through scripts/check-load-canary.sh, or from
    Deploy.ps1 which already holds the lock):
      (A) OFP Everon      --test-mission tests/canary/missions/ofp.Eden
      (B) Reforger Everon --test-world <Reforger>\addons --reforger-world worlds/eden, with the
          environment the main menu's Local Maps launch sets (LocalMapsDisplay.cpp:
          POSEIDON_REFORGER_OBJECTS=1 MAX_MODELS=800 NEAR_RADIUS=300 MAX_OBJECTS=400000) and its
          freefly pose 5176 3985 20.5 90 5.
    Windowed 1280x720, one instance at a time, an isolated user dir with a fixed graphics profile.
    The pair is copied out of -Exe's folder first, so the run never holds the build's dist\ DLL
    open, and both files' SHA-256 are recorded so Deploy.ps1 can prove it deploys what was tested.

    Exit code: 0 PASS, 1 WARN, 2 FAIL (also for a script error: a canary that could not run did not pass).
.PARAMETER Exe
    The OpenPoseidon.exe to test; its wgpu_renderer.dll (and other DLLs) are taken from the same
    folder. Default: dist\x64-win-<suffix>\OpenPoseidon.exe of -Preset, i.e. the build about to be deployed.
.PARAMETER ExtraEnv
    Extra environment for both runs as NAME=value pairs (comma-separated or repeated), e.g.
    WGR_CLUSTER_LOD=1 -- an A/B arm or a catch demo. Strings, so it survives powershell -File.
.PARAMETER Warm
    Load each world once first and discard it (fills the cluster-LOD / Grove / texture caches).
    Without it a run that reports cold caches is repeated once automatically.
.PARAMETER Record
    Write the measured numbers as the new baseline. Only from a known-good build, and say which in -Note.
.EXAMPLE
    bash scripts/check-load-canary.sh
.EXAMPLE
    bash scripts/check-load-canary.sh -Exe 'D:\OPBuild\x\dist\x64-win-rwdi\OpenPoseidon.exe' -ExtraEnv WGR_CLUSTER_LOD=1
#>
[CmdletBinding()]
param(
    [string]$Exe,
    [string]$Preset = 'win-x64-clang-rwdi',
    [string]$GameDir,
    [string]$Baseline,
    [string[]]$Worlds = @('ofp', 'reforger'),   # ofp, reforger or both (comma-separated survives -File)
    [Alias('Env')][string[]]$ExtraEnv = @(),
    [ValidateRange(60, 600)][int]$TimeoutSeconds = 180,
    # How long to wait for compiler processes outside the lock to finish before measuring anyway.
    [ValidateRange(0, 1800)][int]$QuietWaitSeconds = 120,
    [switch]$Warm,
    [switch]$Record,
    [string]$Note = '',
    [string]$Out,
    [string]$ReforgerRoot = 'C:\Program Files (x86)\Steam\steamapps\common\Arma Reforger'
,
    # world=logpath pairs: score existing logs against the baseline without launching anything
    [string[]]$ScoreLog = @()
)

$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path $PSScriptRoot -Parent
$script:verdictRank = @{ PASS = 0; SKIPPED = 0; WARN = 1; FAIL = 2 }

function Write-Banner([string]$text, [string]$color)
{
    Write-Host ('=' * 78) -ForegroundColor $color
    Write-Host $text -ForegroundColor $color
    Write-Host ('=' * 78) -ForegroundColor $color
}

try
{
    . "$PSScriptRoot\CwaCommon.ps1"
    $extra = [ordered]@{}
    foreach ($pair in @($ExtraEnv | ForEach-Object { $_ -split ',' } | Where-Object { $_ }))
    {
        if ($pair -notmatch '^\s*([A-Za-z_][A-Za-z0-9_]*)=(.*)$') { throw "-ExtraEnv wants NAME=value, not '$pair'" }
        $extra[$matches[1]] = $matches[2]
    }
    $Worlds = @($Worlds | ForEach-Object { $_ -split ',' } | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ })
    foreach ($w in $Worlds) { if ($w -notin @('ofp', 'reforger')) { throw "-Worlds takes ofp and/or reforger, not '$w'" } }
    $scoreLogs = [ordered]@{}
    foreach ($pair in @($ScoreLog | ForEach-Object { $_ -split ',' } | Where-Object { $_ })) { $w, $p = $pair -split '=', 2; $scoreLogs[$w.Trim().ToLower()] = $p }
    if ($scoreLogs.Count) { $Worlds = @($scoreLogs.Keys) }
    # ---------------------------------------------------------------- preconditions
    if (!$scoreLogs.Count) {
    if (!$env:LOCK_OWNER) { throw 'Run through scripts/check-load-canary.sh (or scripts/with-game-lock.sh, LOCK_KIND=exclusive): load timings are worthless beside another game instance.' }
    if ($env:LOCK_KIND -eq 'shared') { throw 'The load canary measures time: it needs LOCK_KIND=exclusive, not shared.' }
    if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { throw 'An OpenPoseidon instance is already running; the canary will not measure beside it (and never stops a process it did not start).' }
    }
    if (!$GameDir) { $GameDir = Get-CwaRetailDir }
    if (!$GameDir -or !(Test-Path -LiteralPath $GameDir)) { throw "Game folder not found ($GameDir). Pass -GameDir." }
    if (!$Baseline) { $Baseline = Join-Path $repoRoot 'tests\canary\load-baseline.json' }
    if (!$Out) { $Out = Join-Path $repoRoot ('build\load-canary\' + (Get-Date -Format 'yyyyMMdd-HHmmss')) }
    New-Item -ItemType Directory -Force $Out | Out-Null
    if (!$scoreLogs.Count) {
    if (!$Exe) { $Exe = Join-Path $repoRoot ("dist\x64-win-" + ($Preset -split '-')[-1] + '\OpenPoseidon.exe') }
    $Exe = (Resolve-Path -LiteralPath $Exe).Path
    $srcDir = Split-Path $Exe -Parent
    if (!(Test-Path -LiteralPath (Join-Path $srcDir 'wgpu_renderer.dll'))) { throw "No wgpu_renderer.dll beside $Exe -- the canary tests the exe+DLL PAIR." }

    # ---------------------------------------------------------------- the pair, copied
    $bin = Join-Path $Out 'bin'
    New-Item -ItemType Directory -Force $bin | Out-Null
    Copy-Item -LiteralPath $Exe -Destination (Join-Path $bin 'OpenPoseidon.exe') -Force
    foreach ($dll in Get-ChildItem -LiteralPath $srcDir -Filter '*.dll' -File) { Copy-Item -LiteralPath $dll.FullName -Destination $bin -Force }
    $runExe = Join-Path $bin 'OpenPoseidon.exe'
    $hashes = [ordered]@{
        exe = (Get-FileHash -LiteralPath $Exe -Algorithm SHA256).Hash
        dll = (Get-FileHash -LiteralPath (Join-Path $srcDir 'wgpu_renderer.dll') -Algorithm SHA256).Hash
    }
    } else { $hashes = [ordered]@{ exe = '(scored logs)'; dll = '(scored logs)' }; $bin = $null }

    # An isolated profile: the owner's graphics settings must not move the numbers.
    $user = Join-Path $repoRoot 'build\load-canary\user'
    if (!(Test-Path -LiteralPath (Join-Path $user 'graphics.cfg')))
    {
        New-Item -ItemType Directory -Force $user | Out-Null
        & "$PSScriptRoot\Write-BenchmarkGraphics.ps1" -UserDir $user -DlssMode 0
    }

    $base = $null
    if (Test-Path -LiteralPath $Baseline) { $base = Get-Content -LiteralPath $Baseline -Raw | ConvertFrom-Json }
    elseif (!$Record) { throw "No baseline at $Baseline (record one with -Record from a known-good build)." }

    $reforgerAddons = Join-Path $ReforgerRoot 'addons'
    $reforgerBuild = $null
    $manifest = Join-Path (Split-Path (Split-Path $ReforgerRoot -Parent) -Parent) 'appmanifest_1874880.acf'
    if (Test-Path -LiteralPath $manifest)
    {
        $m = Select-String -LiteralPath $manifest -Pattern '"buildid"\s+"(\d+)"' | Select-Object -First 1
        if ($m) { $reforgerBuild = $m.Matches[0].Groups[1].Value }
    }

    # Inherited engine switches change what is measured; name them instead of guessing later.
    $inherited = @(Get-ChildItem Env: | Where-Object { $_.Name -match '^(WGR_|POSEIDON_|OP_)' -and $_.Name -ne 'POSEIDON_GAME_LOCK' -and !$extra.Contains($_.Name) } |
        ForEach-Object { "$($_.Name)=$($_.Value)" })

    # ---------------------------------------------------------------- one run
    function Read-NewText([string]$path, [ref]$offset)
    {
        if (!(Test-Path -LiteralPath $path)) { return '' }
        $fs = [IO.File]::Open($path, 'Open', 'Read', 'ReadWrite, Delete')
        try
        {
            if ($fs.Length -le $offset.Value) { return '' }
            $fs.Seek($offset.Value, 'Begin') | Out-Null
            $buf = New-Object byte[] ($fs.Length - $offset.Value)
            $n = $fs.Read($buf, 0, $buf.Length)
            $offset.Value += $n
            return [Text.Encoding]::UTF8.GetString($buf, 0, $n)
        }
        finally { $fs.Dispose() }
    }

    function Stop-Mine([System.Diagnostics.Process]$proc)
    {
        # Only the process this script started, and anything it spawned.
        if (!$proc) { return }
        $kids = @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($proc.Id)" -ErrorAction SilentlyContinue)
        foreach ($k in $kids) { Stop-Process -Id $k.ProcessId -Force -ErrorAction SilentlyContinue }
        if (!$proc.HasExited) { Stop-Process -Id $proc.Id -Force -ErrorAction SilentlyContinue }
        $proc.WaitForExit(15000) | Out-Null
    }

    function Invoke-World([string]$world, [string]$tag)
    {
        $log = Join-Path $Out "$world-$tag.log"
        $runEnv = @{ POSEIDON_USER_DIR = $user }
        if ($world -eq 'ofp')
        {
            $mission = Join-Path $repoRoot 'tests\canary\missions\ofp.Eden'
            $argv = @('--test-mission', $mission)
        }
        else
        {
            $mission = Join-Path $repoRoot 'tests\canary\missions\reforger.Eden'
            # LocalMapsDisplay.cpp: the menu's Local Maps launch of Reforger Everon.
            $argv = @('--test-mission', $mission, '--test-world', $reforgerAddons,
                      '--test-world-freefly', '5176', '3985', '20.5', '90', '5', '--reforger-world', 'worlds/eden')
            $runEnv.POSEIDON_REFORGER_OBJECTS = '1'
            $runEnv.POSEIDON_REFORGER_MAX_MODELS = '800'
            $runEnv.POSEIDON_REFORGER_NEAR_RADIUS = '300'
            $runEnv.POSEIDON_REFORGER_MAX_OBJECTS = '400000'
        }
        foreach ($k in $extra.Keys) { $runEnv[$k] = [string]$extra[$k] }
        $argv += @('--display-mode', 'windowed', '--width', '1280', '--height', '720', '--dev', '--log-file', $log)
        $argLine = ($argv | ForEach-Object { if ($_ -match '[\s"]') { '"' + ($_ -replace '"', '\"') + '"' } else { $_ } }) -join ' '

        # A compile beside the run doubles a load time (2026-11-18: the same binary measured 52 s, then
        # 81 s with a PoseidonGame build running outside the lock). Wait a little for quiet; whatever is
        # still busy is recorded, and Compare-World does not FAIL a time measured on a busy machine.
        $quietSw = [Diagnostics.Stopwatch]::StartNew()
        $busy = Get-BusyCount
        if ($busy -gt 0) { Write-Host "  $world : $busy compiler process(es) running outside the lock; waiting up to $QuietWaitSeconds s for quiet" }
        while ($busy -gt 0 -and $quietSw.Elapsed.TotalSeconds -lt $QuietWaitSeconds) { Start-Sleep -Seconds 5; $busy = Get-BusyCount }
        $maxBusy = $busy

        $saved = @{}
        foreach ($k in $runEnv.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $runEnv[$k], 'Process') }
        $sw = [Diagnostics.Stopwatch]::StartNew()
        try { $proc = Start-Process -FilePath $runExe -ArgumentList $argLine -WorkingDirectory $GameDir -PassThru }
        finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') } }

        $state = 'TIMEOUT'; $offset = 0L; $text = New-Object Text.StringBuilder
        $watchdogAt = $null; $lastGrowth = $sw.Elapsed.TotalSeconds; $wallMs = $null; $tail = ''; $polls = 0
        try
        {
            while ($sw.Elapsed.TotalSeconds -lt $TimeoutSeconds)
            {
                Start-Sleep -Milliseconds 500
                if ((++$polls % 10) -eq 0) { $maxBusy = [math]::Max($maxBusy, (Get-BusyCount)) }
                $chunk = Read-NewText $log ([ref]$offset)
                if ($chunk) { [void]$text.Append($chunk); $lastGrowth = $sw.Elapsed.TotalSeconds }
                # only the new text (plus a line's worth of the old, for a marker split across reads)
                $all = $tail + $chunk
                $tail = if ($all.Length -gt 400) { $all.Substring($all.Length - 400) } else { $all }
                if (!$watchdogAt -and $all -match "WatchDog: scope 'world\.load") { $watchdogAt = $sw.Elapsed.TotalSeconds }
                if ($all -match 'panicked at|UNHANDLED EXCEPTION|wgr_create failed') { $state = 'CRASH'; break }
                if ($all -match 'Mission start phase: StartAutoTest total')
                {
                    $wallMs = [int]$sw.Elapsed.TotalMilliseconds
                    $state = 'READY'
                    # the load's own summary lines land just after; then stop
                    Start-Sleep -Seconds 3
                    break
                }
                if ($proc.HasExited) { $state = 'EXITED'; break }
                # A load that has tripped the watchdog AND stopped writing is wedged (RFG-CRASH looked
                # exactly like this: last line, then silence, for five minutes).
                if ($watchdogAt -and ($sw.Elapsed.TotalSeconds - $lastGrowth) -gt 45) { $state = 'HANG'; break }
            }
            if ($state -eq 'TIMEOUT' -and $watchdogAt) { $state = 'HANG' }
        }
        finally { Stop-Mine $proc }
        [void]$text.Append((Read-NewText $log ([ref]$offset)))
        $m = Get-LoadMetrics $text.ToString()
        $m.state = $state
        $m.wallMs = $wallMs
        $m.watchdog = [bool]$watchdogAt
        $m.log = $log
        $m.seconds = [math]::Round($sw.Elapsed.TotalSeconds, 1)
        $m.busy = $maxBusy
        return $m
    }

    function Get-BusyCount
    {
        @(Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match '^(clang-cl|clang|clang\+\+|rustc|cl|link|lld-link|ld\.lld)$' }).Count
    }

    function Get-LoadMetrics([string]$all)
    {
        $m = [ordered]@{ counts = [ordered]@{} }
        $ready = $all.IndexOf('Mission start phase: StartAutoTest total')
        $load = if ($ready -ge 0) { $all.Substring(0, $ready) } else { $all }
        $last = { param($pattern, $src) $r = [regex]::Matches($src, $pattern); if ($r.Count) { $r[$r.Count - 1] } else { $null } }
        $x = & $last "World load phase: Landscape::LoadData (\d+) ms" $load;   if ($x) { $m.loadDataMs = [int]$x.Groups[1].Value }
        $x = & $last "SwitchLandscape total (\d+) ms" $load;                   if ($x) { $m.switchMs = [int]$x.Groups[1].Value }
        $x = & $last "StartAutoTest total (\d+) ms" $all;                      if ($x) { $m.readyMs = [int]$x.Groups[1].Value }
        $x = & $last "InitObjectVehicles: scanned (\d+) object slots in \d+x\d+ land cells \((\d+) primary, (\d+) with a resolved shape, (\d+) named a class\) in \d+ ms; promoted (\d+) to buildings" $load
        if ($x)
        {
            $m.counts.objectSlots = [int]$x.Groups[1].Value
            $m.counts.resolvedShapes = [int]$x.Groups[3].Value
            $m.counts.namedClass = [int]$x.Groups[4].Value
            $m.counts.buildings = [int]$x.Groups[5].Value
        }
        $x = & $last "RFG-WST (\d+) world statics .*? beside (\d+) placements of the \.ent" $load
        if ($x) { $m.counts.wstStatics = [int]$x.Groups[1].Value; $m.counts.entPlacements = [int]$x.Groups[2].Value }
        $x = & $last "Enfusion native load: (\d+) placements, (\d+) with a prefab GUID, (\d+) resolved to (\d+) distinct meshes" $load
        if ($x)
        {
            $m.counts.placements = [int]$x.Groups[1].Value
            $m.counts.resolved = [int]$x.Groups[3].Value
            $m.counts.distinctMeshes = [int]$x.Groups[4].Value
            if (!$m.counts.Contains('wstStatics')) { $m.counts.wstStatics = 0; $m.counts.entPlacements = $m.counts.placements }
        }
        $x = & $last "STREAMING -- (\d+) placements binned" $load;            if ($x) { $m.counts.binned = [int]$x.Groups[1].Value }
        $m.clusterHits = [regex]::Matches($load, 'CLUSTER-LOD .*\(cache hit').Count
        $m.clusterBuilt = [regex]::Matches($load, 'CLUSTER-LOD .*\(built').Count
        $m.groveGenerated = [regex]::Matches($load, 'Grove: generating').Count
        $m.errr = [regex]::Matches($load, '\[ERRR\]').Count
        # ROAD-LOAD: RoadType's model-space cut of the road meshes (Roads.cpp "Road models:" line) and the
        # start-up pipeline prewarm (gfx3d pipeline_keys.rs). Absent = did not run, not zero.
        $x = & $last "Road models: (\d+) cut to a ([\d.]+) m grid" $load;      if ($x) { $m.roadModelsCut = [int]$x.Groups[1].Value; $m.roadGrid = [double]$x.Groups[2].Value }
        $x = & $last "Road models: (\d+) not cut" $load;                       if ($x) { $m.roadModelsUncut = [int]$x.Groups[1].Value }
        $x = & $last "pipeline prewarm: (\d+) recorded variants queued" $load; if ($x) { $m.prewarmQueued = [int]$x.Groups[1].Value }
        $m.cold = ($m.clusterBuilt -gt 0 -or $m.groveGenerated -gt 0)
        return $m
    }

    # ---------------------------------------------------------------- compare
    function Compare-World([string]$world, $m, $b)
    {
        $reasons = New-Object Collections.Generic.List[string]
        $verdict = 'PASS'
        $raise = { param($v, $why) $reasons.Add("$v $why"); if ($script:verdictRank[$v] -gt $script:verdictRank[$script:cmpVerdict]) { $script:cmpVerdict = $v } }
        $script:cmpVerdict = 'PASS'
        switch ($m.state)
        {
            'HANG'    { & $raise 'FAIL' "HANG: world.load watchdog fired and the load never finished (killed after $($m.seconds) s)" }
            'TIMEOUT' { & $raise 'FAIL' "TIMEOUT: not in the mission after $TimeoutSeconds s" }
            'CRASH'   { & $raise 'FAIL' 'CRASH: panic / unhandled exception in the log' }
            'EXITED'  { & $raise 'FAIL' 'EXITED before the mission started' }
        }
        # (a baseline that itself takes > 30 s trips the watchdog every time; the time check covers it)
        if ($m.state -eq 'READY' -and $m.watchdog -and !($b -and $b.worlds.$world.loadDataMs -gt 25000)) { & $raise 'WARN' 'world.load watchdog fired (load > 30 s) though it finished' }
        if ($b)
        {
            $t = $b.tolerances
            $timeFail = 'FAIL'
            if ($m.busy -gt 0)
            {
                $timeFail = 'WARN'
                $reasons.Add("NOTE machine busy: up to $($m.busy) compiler process(es) outside the game lock during the run -- a time FAIL is reported as WARN; counts and hangs still FAIL. Re-run when quiet.")
            }
            foreach ($key in @('loadDataMs', 'readyMs'))
            {
                $bv = $b.worlds.$world.$key
                if ($m.state -ne 'READY' -or $null -eq $bv) { continue }
                $mv = $m[$key]
                if ($null -eq $mv) { & $raise 'FAIL' "$key missing from the log"; continue }
                $delta = $mv - $bv
                if ($delta -gt [math]::Max($bv * $t.timeFailPct / 100.0, $t.timeFloorMs)) { & $raise $timeFail ("{0} {1:N1} s vs baseline {2:N1} s (+{3:N0} %, fail > +{4} %)" -f $key, ($mv / 1000), ($bv / 1000), (100.0 * $delta / [math]::Max($bv, 1)), $t.timeFailPct) }
                elseif ($delta -gt [math]::Max($bv * $t.timeWarnPct / 100.0, $t.timeFloorMs)) { & $raise 'WARN' ("{0} {1:N1} s vs baseline {2:N1} s (+{3:N0} %, warn > +{4} %)" -f $key, ($mv / 1000), ($bv / 1000), (100.0 * $delta / [math]::Max($bv, 1)), $t.timeWarnPct) }
            }
            if ($m.state -eq 'READY')
            {
                foreach ($p in $b.worlds.$world.counts.PSObject.Properties)
                {
                    $bv = [double]$p.Value
                    if (!$m.counts.Contains($p.Name)) { & $raise 'FAIL' "count '$($p.Name)' missing from the log (baseline $($p.Value))"; continue }
                    $mv = [double]$m.counts[$p.Name]
                    if ($bv -gt 0 -and $mv -lt $bv * (1 - $t.countFailPct / 100.0)) { & $raise 'FAIL' ("{0} {1:N0} vs baseline {2:N0} ({3:N1} %): objects are missing" -f $p.Name, $mv, $bv, (100.0 * ($mv - $bv) / $bv)) }
                    elseif ([math]::Abs($mv - $bv) -gt [math]::Max(1, $bv * $t.countWarnPct / 100.0)) { & $raise 'WARN' ("{0} {1:N0} vs baseline {2:N0} ({3:+0.0;-0.0} %)" -f $p.Name, $mv, $bv, (100.0 * ($mv - $bv) / [math]::Max($bv, 1))) }
                }
                # ROAD-LOAD (owner, Everon 5258/4035, 2026-11-24): a road piece of 4 vertices pinned to the
                # terrain on the GPU runs under the ground on a rise and vanishes; RoadType cuts the road models
                # to a 3 m grid. A load that built roads but did not cut them brings the hole back silently.
                if ($world -eq 'ofp')
                {
                    if ($null -ne $m.roadModelsUncut) { & $raise 'FAIL' "road models NOT cut for the GPU conform ($($m.roadModelsUncut) models): whole road pieces go missing on rises (ROAD-LOAD; WGR_ROAD_DENSIFY_M=0 set?)" }
                    elseif ($null -eq $m.roadModelsCut) { & $raise 'FAIL' "no 'Road models: N cut' line: the road-model cut did not run (ROAD-LOAD)" }
                    elseif ($m.roadGrid -gt 3.5) { & $raise 'FAIL' ("road models cut to a {0:N2} m grid, coarser than 3.5 m: gaps on rises come back (ROAD-LOAD)" -f $m.roadGrid) }
                    if ($null -eq $m.prewarmQueued) { & $raise 'WARN' "no 'pipeline prewarm' line: object pipelines compile only when first drawn, roads can appear 20-60 s late after a shader change (ROAD-LOAD)" }
                }
                $be = $b.worlds.$world.errr
                if ($null -ne $be -and $m.errr -gt 2 * $be + 50) { & $raise 'WARN' "ERRR lines during load: $($m.errr) vs baseline $be" }
            }
            if ($world -eq 'reforger' -and $b.reforgerBuildId -and $reforgerBuild -and $b.reforgerBuildId -ne $reforgerBuild)
            {
                & $raise 'WARN' "Arma Reforger DATA CHANGED: Steam buildid $($b.reforgerBuildId) -> $reforgerBuild. A count failure may be the data, not the code (2026-11-14: Eden.ent -> Eden.wst). Make the loader follow it, then re-record."
            }
        }
        if ($m.cold) { $reasons.Add("NOTE cold caches in the measured run (cluster-LOD built $($m.clusterBuilt), Grove generated $($m.groveGenerated))") }
        return @{ verdict = $script:cmpVerdict; reasons = $reasons }
    }

    # ---------------------------------------------------------------- run
    $results = [ordered]@{}
    $budget = [Diagnostics.Stopwatch]::StartNew()
    Write-Host "LOAD CANARY: $Exe"
    Write-Host "  pair sha256: exe $($hashes.exe.Substring(0,12)) dll $($hashes.dll.Substring(0,12)); game data $GameDir; Reforger buildid $reforgerBuild"
    if ($extra.Count) { Write-Host ("  extra env: " + (($extra.Keys | ForEach-Object { "$_=$($extra[$_])" }) -join ' ')) }
    if ($inherited.Count) { Write-Host ("  inherited engine env (also applies): " + ($inherited -join ' ')) -ForegroundColor Yellow }
    foreach ($world in $Worlds)
    {
        if ($world -eq 'reforger' -and !(Test-Path -LiteralPath $reforgerAddons -PathType Container))
        {
            $results[$world] = @{ verdict = 'SKIPPED'; reasons = @("SKIPPED (no Reforger install at $ReforgerRoot)"); metrics = $null }
            continue
        }
        if ($Warm) { Write-Host "  $world : warm-up run (discarded)"; $null = Invoke-World $world 'warm' }
        Write-Host "  $world : measuring"
        if ($scoreLogs.Count) {
            $m = Get-LoadMetrics ([IO.File]::ReadAllText($scoreLogs[$world]))
            $m.state = if ([IO.File]::ReadAllText($scoreLogs[$world]) -match 'StartAutoTest total') { 'READY' } elseif ([IO.File]::ReadAllText($scoreLogs[$world]) -match "WatchDog: scope 'world.load") { 'HANG' } else { 'EXITED' }
            $m.watchdog = [IO.File]::ReadAllText($scoreLogs[$world]) -match "WatchDog: scope 'world.load"; $m.log = $scoreLogs[$world]; $m.seconds = 0; $m.wallMs = $null
            $results[$world] = Compare-World $world $m $base; $results[$world].metrics = $m; continue
        }
        $m = Invoke-World $world 'run'
        $warmRerun = $false
        if ($m.state -eq 'READY' -and $m.cold -and !$Warm)
        {
            Write-Host "  $world : caches were cold (cluster-LOD built $($m.clusterBuilt), Grove generated $($m.groveGenerated)); measuring again warm"
            $m = Invoke-World $world 'rerun'
            $warmRerun = $true
        }
        $c = if ($Record) { @{ verdict = 'PASS'; reasons = @('recorded as baseline') } } else { Compare-World $world $m $base }
        if ($warmRerun) { $c.reasons = @($c.reasons) + 'NOTE measured on a warm re-run (first run had cold caches)' }
        $results[$world] = @{ verdict = $c.verdict; reasons = @($c.reasons); metrics = $m }
    }

    # ---------------------------------------------------------------- report
    $overall = 'PASS'
    foreach ($r in $results.Values) { if ($script:verdictRank[$r.verdict] -gt $script:verdictRank[$overall]) { $overall = $r.verdict } }
    Write-Host ''
    Write-Host ('{0,-9} {1,-7} {2,-7} {3,10} {4,10} {5,10}  {6}' -f 'world', 'verdict', 'state', 'LoadData', 'ready', 'base', 'counts (measured / baseline)')
    foreach ($world in $results.Keys)
    {
        $r = $results[$world]; $m = $r.metrics
        if (!$m) { Write-Host ('{0,-9} {1,-7} {2}' -f $world, $r.verdict, ($r.reasons -join '; ')); continue }
        $bw = if ($base) { $base.worlds.$world } else { $null }
        $fmt = { param($ms) if ($null -eq $ms) { '-' } else { '{0:N1} s' -f ($ms / 1000) } }
        $counts = @($m.counts.Keys | ForEach-Object { $bc = if ($bw) { $bw.counts.$_ } else { $null }; if ($null -ne $bc) { "$_ $($m.counts[$_])/$bc" } else { "$_ $($m.counts[$_])" } }) -join ', '
        $color = switch ($r.verdict) { 'FAIL' { 'Red' } 'WARN' { 'Yellow' } default { 'Green' } }
        Write-Host ('{0,-9} {1,-7} {2,-7} {3,10} {4,10} {5,10}  {6}' -f $world, $r.verdict, $m.state, (& $fmt $m.loadDataMs), (& $fmt $m.readyMs),
            (& $fmt $(if ($bw) { $bw.loadDataMs } else { $null })), $counts) -ForegroundColor $color
        Write-Host ("          caches: cluster-LOD hit $($m.clusterHits) built $($m.clusterBuilt), Grove generated $($m.groveGenerated); ERRR during load $($m.errr); compilers beside it $($m.busy); wall to mission $(& $fmt $m.wallMs); log $($m.log)")
        foreach ($why in $r.reasons) { Write-Host "          $why" -ForegroundColor $color }
    }
    Write-Host ("total {0:N0} s" -f $budget.Elapsed.TotalSeconds)

    # The copied pair is ~200 MB and every run makes one; its hashes are what is kept.
    if ($bin) { Remove-Item -LiteralPath $bin -Recurse -Force -ErrorAction SilentlyContinue }
    $flat = @(foreach ($w in $results.Keys) { foreach ($why in $results[$w].reasons) { if ($why -match '^(FAIL|WARN|SKIPPED)') { "${w}: $why" } } })
    $summary = [ordered]@{
        verdict = $overall; reasons = $flat; exe = $Exe; sha256 = $hashes; gameDir = $GameDir; reforgerBuildId = $reforgerBuild
        env = $extra; inheritedEnv = $inherited; time = (Get-Date -Format 's'); worlds = $results
    }
    $summary | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $Out 'result.json') -Encoding utf8
    Copy-Item -LiteralPath (Join-Path $Out 'result.json') -Destination (Join-Path $repoRoot 'build\load-canary\last.json') -Force

    if ($Record)
    {
        $notReady = @($results.Keys | Where-Object { $results[$_].metrics -and $results[$_].metrics.state -ne 'READY' })
        if ($notReady.Count) { throw "Refusing to record a baseline: $($notReady -join ', ') did not load." }
        $busyRuns = @($results.Keys | Where-Object { $results[$_].metrics -and $results[$_].metrics.busy -gt 0 })
        if ($busyRuns.Count) { throw "Refusing to record a baseline: compilers were running beside $($busyRuns -join ', '). Record on a quiet machine." }
        $savedPreference = $ErrorActionPreference; $ErrorActionPreference = 'Continue'
        $head = (& git -C $repoRoot rev-parse --short HEAD 2>$null)
        $ErrorActionPreference = $savedPreference
        $worldsOut = [ordered]@{}
        foreach ($world in $results.Keys)
        {
            $m = $results[$world].metrics
            if (!$m) { if ($base -and $base.worlds.$world) { $worldsOut[$world] = $base.worlds.$world }; continue }
            $worldsOut[$world] = [ordered]@{ loadDataMs = $m.loadDataMs; readyMs = $m.readyMs; errr = $m.errr; counts = $m.counts }
        }
        $doc = [ordered]@{
            '//' = 'Load canary baseline (scripts/Check-LoadCanary.ps1). Re-record only from a known-good build, and say why in the commit.'
            recorded = (Get-Date -Format 'yyyy-MM-dd HH:mm'); note = $Note; canaryRepoHead = $head
            exeSha256 = $hashes.exe; reforgerBuildId = $reforgerBuild
            tolerances = [ordered]@{ timeWarnPct = 20; timeFailPct = 50; timeFloorMs = 2000; countWarnPct = 1; countFailPct = 5 }
            worlds = $worldsOut
        }
        $doc | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $Baseline -Encoding utf8
        Write-Host "Baseline written: $Baseline"
    }

    switch ($overall)
    {
        'FAIL' { Write-Banner 'LOAD CANARY: FAIL -- see the reasons above' 'Red'; exit 2 }
        'WARN' { Write-Banner 'LOAD CANARY: WARN -- loads, but slower or different than the baseline' 'Yellow'; exit 1 }
        default { Write-Host 'LOAD CANARY: PASS' -ForegroundColor Green; exit 0 }
    }
}
catch
{
    Write-Banner "LOAD CANARY: FAIL -- the canary could not run: $($_.Exception.Message)" 'Red'
    exit 2
}
