# op-test-steps.ps1 (from Open Malprave's mw-test-steps.ps1): -Exe (default OpenPoseidon.exe), -Extra (more engine
# arguments), and two step fields for the OpDiag commands (in every Open Poseidon dev build):
#   cmd   - any harness command object ({"cmd":"diag_inspect","unit":"zd"}); the reply goes to responses.jsonl
#   after - real seconds to wait after the previous step instead of waiting for mission time t
#           (needed while the mission clock is frozen by diag_pause)
# Harness test: launches <GameDir>\OpenPoseidon.exe (default G:\CWA-OLI) on a test mission with the
# TCP harness, then plays a step list (JSON: [{t, exec, down[], up[], shot}, ...], t = mission seconds):
#   exec  - SQF run through the harness (fire and forget)
#   down  - SDL scancodes pressed and held;  up - scancodes released
#   shot  - screenshot name (_mw\shots-<Label>\<shot>.png)
# The cutscene cinema border (black bars from a test mission's camCreate/cameraEffect camera, plus the
# widescreen pillarbox) is switched off every mission second and before each screenshot; -KeepBorder keeps it.
# -Probe (an SQF expression) is evaluated every -ProbeStep mission seconds into probe.txt.
# mwDiag9 checks (job 163), written to problems.txt and the console:
#   BOOT   - the mission clock must start within 25 s; if not (e.g. a class missing from the mission's addOns[]:
#            "Access denied" and the mission stays behind the main menu) the run stops with the engine.log lines
#   PROBE  - the first probe result must not be <null> / empty (job 161's probe used a command CWA lacks and failed
#            every second unnoticed): the error is reported and probing stops
#   XRAY   - with the debug exe, diag_xray {auto:true} is sent at the start: roofs / walls / trees around every
#            watched unit stay hidden (wireframe) for the whole run; -NoXray turns it off, -XrayRadius sets it (8 m)
#   SCRIPT - script errors in engine.log are counted at the end
#   GAME   - a lost connection (the game exited or crashed mid-run: e.g. the player died, which ends a test mission)
#            is reported with the last mission time instead of a bare .NET exception
param([string]$Label = 'mw', [string]$Mission, [string]$Steps, [string]$GameDir = 'G:\CWA-OLI',
      [string]$Probe = '', [string]$ProbeFile = '', [double]$ProbeStep = 0.5, [double]$Until = 0, [string[]]$Extra = @(), [string]$Exe = 'OpenPoseidon.exe', [switch]$KeepBorder,
      [switch]$NoXray, [double]$XrayRadius = 8, [switch]$NoMission, [int]$Width = 1280, [int]$Height = 720,
      [switch]$NoFreezeShots)
# (20 Nov 2026) shots on the Diag exe freeze the game for the capture (diag_pause / screenshot / diag_resume): a capture
# takes 0.3-0.5 s of real time, and with the game running a dense shot list fell further and further behind - a shot
# named 5.8 s was taken at 8.0 s. Frozen, each picture is AT its step's time and the capture costs the game nothing.
# -NoFreezeShots: the old way (a live capture). Steps are waited for at 15 ms within 0.3 s of their time.
$freezeShots = (-not $NoFreezeShots)
$ErrorActionPreference = 'Stop'
if ($ProbeFile) { $Probe = (Get-Content $ProbeFile -Raw).Trim() }   # a file: quotes and spaces survive the command line
$root = $PSScriptRoot
$work = Join-Path $GameDir '_mw'
$out = Join-Path $work "shots-$Label"
New-Item -ItemType Directory -Force $out | Out-Null
Get-ChildItem $out -File | Remove-Item -Force
$log = Join-Path $out 'engine.log'
$probeLog = Join-Path $out 'probe.txt'
$stepLog = Join-Path $out 'steps.txt'
$respLog = Join-Path $out 'responses.jsonl'
$probLog = Join-Path $out 'problems.txt'
function Problem([string]$m) { Write-Host "PROBLEM: $m"; Add-Content -Path $probLog -Value $m }
$plan = @((Get-Content $Steps -Raw | ConvertFrom-Json) | ForEach-Object { $_ })   # unroll (PS 5.1 returns the array as one item)
$running = @(Get-Process -Name 'OpenPoseidon', 'PoseidonGame' -ErrorAction SilentlyContinue)
if ($running.Count) { throw "Open Poseidon is already running (pid $($running.Id -join ',')): not starting a second instance" }
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$exe = Join-Path $GameDir $Exe
Write-Host "exe: $exe $((Get-Item $exe).LastWriteTime.ToString('s'))"
$stampFile = Join-Path $GameDir 'DEPLOYED-FROM.txt'   # the debug exe has its own stamp
if (Test-Path $stampFile) { $st = (Get-Content $stampFile -Raw).Trim(); if ($st.Length -gt 400) { $st = $st.Substring(0, 400) + ' ...' }; Write-Host "stamp: $st" }
# -NoMission: no --test-mission (a multiplayer client: -Extra '--connect','127.0.0.1','--mp-assign','WEST:1')
$missionArgs = if ($NoMission) { @() } else { @('--test-mission', ('"' + $Mission + '"')) }
$p = Start-Process -FilePath $exe -WorkingDirectory $GameDir -PassThru -ArgumentList (@(
    '-nosplash', '--window', '--width', "$Width", '--height', "$Height", '--harness', "$port") + $missionArgs + @(
    '--log-file', ('"' + $log + '"')) + $Extra)
$null = $p.Handle
. (Join-Path $root 'fg.ps1'); Bring-GameToFront $p
$client = $null
try {
    $client = [Net.Sockets.TcpClient]::new(); $deadline = [DateTime]::UtcNow.AddSeconds(150)
    while (!$client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
    Write-Host "harness connected on $port"
    # keep the game window pinned on top for the whole test: fg.ps1 lifts it only once, at window creation,
    # and from the hidden watcher job it can end up behind other windows again
    $p.Refresh()
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
        [MwFg.W]::ShowWindow($p.MainWindowHandle, 9) | Out-Null
        [MwFg.W]::SetWindowPos($p.MainWindowHandle, [IntPtr](-1), 0, 0, 0, 0, 0x0043) | Out-Null   # HWND_TOPMOST
        Write-Host "window pinned on top"
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 30000
    $reader = [IO.StreamReader]::new($stream)
    $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    function Send($c) {
        $writer.WriteLine(($c | ConvertTo-Json -Compress))
        do { $line = $reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
        return $r
    }
    function Now() { return [double](((Send @{cmd = 'eval'; code = 'time' }).result) -replace '[^0-9.]', '') }
    # a game window that loses focus pauses the mission clock: bring it back, give up after 90 s
    $script:lastT = -1.0; $script:lastMove = [DateTime]::UtcNow; $script:lastLift = [DateTime]::UtcNow
    function Watch([double]$t) {
        if ($t -gt $script:lastT) { $script:lastT = $t; $script:lastMove = [DateTime]::UtcNow; return }
        $idle = ([DateTime]::UtcNow - $script:lastMove).TotalSeconds
        if ($idle -gt 3 -and ([DateTime]::UtcNow - $script:lastLift).TotalSeconds -gt 3) {
            Write-Host "clock stalled at $t for $([int]$idle) s: bringing the window back"
            Bring-GameToFront $p 5; $script:lastLift = [DateTime]::UtcNow
        }
        if ($idle -gt 90) { throw "mission clock stalled at $t" }
    }
    # BOOT: the mission clock has to start (a mission that failed StartAutoTest runs behind the main menu)
    $bootT0 = [DateTime]::UtcNow; $t0 = 0.0
    do { Start-Sleep -Milliseconds 250; try { $t0 = Now } catch { $t0 = 0.0 } } while ($t0 -lt 0.2 -and ([DateTime]::UtcNow - $bootT0).TotalSeconds -lt 25)
    # job 164: a mission whose classes are not in addOns[] still runs its clock - behind the main menu - so the clock
    # alone can't tell; the engine says it in the log
    $bootErr = $null
    if (Test-Path $log) { $bootErr = Select-String -Path $log -Pattern 'StartAutoTest could not boot|Access denied' | Select-Object -First 1 }
    if ($bootErr) {
        Problem "BOOT: $($bootErr.Line.Trim()) - the mission is running behind the main menu (classes missing from addOns[]?)"
        throw 'mission did not boot'
    }
    if ($t0 -lt 0.2) {
        Problem "BOOT: mission time still $t0 after 25 s - the mission did not start (missing addOns[] entry? see engine.log)"
        if (Test-Path $log) { Select-String -Path $log -Pattern 'Access denied|StartAutoTest|addOns|Cannot|ERRR' | Select-Object -First 8 | ForEach-Object { Problem "  log: $($_.Line)" } }
        throw 'mission did not start'
    }
    if (!$NoXray) {
        $r = Send @{cmd = 'diag_xray'; auto = $true; radius = $XrayRadius }
        Add-Content -Path $stepLog -Value ('0.0 auto x-ray ' + ($r | ConvertTo-Json -Compress))
    }
    $script:probeChecked = $false
    $script:nextProbe = 0.0
    $script:nextBorder = 0.0
    function NoBorder() { if (!$KeepBorder) { $null = Send @{cmd = 'exec'; code = 'showCinemaBorder false' } } }
    function Tick([double]$t) {
        Watch $t
        if ($t -ge $script:nextBorder) { NoBorder; $script:nextBorder = $t + 1.0 }
        if ($Probe -and $t -ge $script:nextProbe) {
            $r = Send @{cmd = 'eval'; code = $Probe }
            $pr = ($r.result | ConvertTo-Json -Compress -Depth 6)
            Add-Content -Path $probeLog -Value (('{0:0.0}' -f $t) + ' ' + $pr)
            if (!$script:probeChecked) {
                $script:probeChecked = $true
                if ($null -eq $r.result -or "$($r.result)" -eq '' -or "$($r.result)" -match '^<null>$|^"?<null>"?$') {
                    $err = ''
                    if (Test-Path $log) { $err = (Select-String -Path $log -Pattern 'Script error' | Select-Object -Last 1).Line }
                    Problem "PROBE: the first probe returned $pr - probing stopped. $err"
                    $script:Probe = ''
                }
            }
            $script:nextProbe = $t + $ProbeStep
        }
    }
    $held = @{}
    foreach ($s in $plan) {
        if ($null -ne $s.after) { Start-Sleep -Milliseconds ([int](1000 * [double]$s.after)); $t = Now }
        else { do { Start-Sleep -Milliseconds $(if (([double]$s.t - $t) -lt 0.3) { 15 } else { 100 }); $t = Now; Tick $t } while ($t -lt [double]$s.t) }
        $what = @()
        if ($s.exec) { $null = Send @{cmd = 'exec'; code = [string]$s.exec }; $what += "exec $($s.exec)" }
        foreach ($k in @($s.up)) { if ($null -ne $k) { $null = Send @{cmd = 'key_up'; sc = [int]$k }; $held.Remove([int]$k); $what += "up $k" } }
        foreach ($k in @($s.down)) { if ($null -ne $k) { $null = Send @{cmd = 'key'; sc = [int]$k; hold = $true }; $held[[int]$k] = 1; $what += "down $k" } }
        if ($s.cmd) {
            $r = Send $s.cmd
            Add-Content -Path $respLog -Value ('{"t":' + ('{0:0.00}' -f $t) + ',"cmd":' + ($s.cmd | ConvertTo-Json -Compress -Depth 10) + ',"resp":' + ($r | ConvertTo-Json -Compress -Depth 30) + '}')
            $what += "cmd $($s.cmd.cmd)"
        }
        if ($s.shot) {
            if ($freezeShots) { $null = Send @{cmd = 'diag_pause' } }
            NoBorder; Start-Sleep -Milliseconds 150; $null = Send @{cmd = 'screenshot'; path = (Join-Path $out ($s.shot + '.png')) }
            if ($freezeShots) { $null = Send @{cmd = 'diag_resume' } }
            $what += "shot $($s.shot)"
        }
        $line = ('{0:0.0} ' -f $t) + ($what -join '; ')
        Add-Content -Path $stepLog -Value $line; Write-Host "  $line"
    }
    foreach ($k in @($held.Keys)) { $null = Send @{cmd = 'key_up'; sc = [int]$k } }
    if (Test-Path $log) {
        $se = @(Select-String -Path $log -Pattern 'Script error')
        if ($se.Count) { Problem "SCRIPT: $($se.Count) script errors in engine.log, first: $($se[0].Line)" }
    }
    while ($Until -gt 0 -and $t -lt $Until) { Start-Sleep -Milliseconds 200; $t = Now; Tick $t }
    try { $null = Send @{cmd = 'exit' } } catch {}
    if (!$p.WaitForExit(30000)) { $p.Kill() }
} catch {
    $msg = "$_"
    if ($msg -match 'transport connection|Harness closed|aborted|forcibly closed') {
        Problem ("GAME: the connection was lost at mission time {0:0.0} - the game exited or crashed (player killed? see engine.log / events.jsonl)" -f $script:lastT)
    }
    throw
} finally {
    if ($client) { $client.Dispose() }
    if (!$p.HasExited) { $p.Kill() }
    Write-Host "game exit code: $($p.ExitCode)"
}
