<#
.SYNOPSIS
    Flag cloth evidence run: a row of flags in the wind, a fixed camera, frame timings and a
    burst of frames for a clip.

.DESCRIPTION
    Runs a build (default: this worktree's dist) against the game data -- nothing is deployed --
    on tests/perf/missions/lean_corner.Intro. Sets the overcast (the world wind model, GWind,
    takes its speed from it), plants -Flags flag poles with alternating textures in a row ahead
    of the player and parks a cutscene camera on them. Then:
      * a still of the scene (scene.png);
      * frame_performance sampled every 2 s over -MeasureSeconds (perf.json; scene.txt has the
        averages), so two runs of the same scene are an A/B;
      * -Frames screenshots as fast as the harness allows (clip\f###.png), for a clip. With
        -AccTime 0.2 game time runs at a fifth, so the ~6 shots a second become ~30 per game
        second and the clip plays at real speed at the clipFps scene.txt reports. (A desktop
        recorder is no use here: ffmpeg gdigrab sees the wgpu window as black.)
      * the engine log, which with OP_FLAG_CLOTH_STATS=1 carries the cloth's own cost lines.
    -ClothOff runs the same scene with OP_FLAG_CLOTH=0 (authored rigid flags, nothing simulated).
    -Scene Boat instead spawns Tidewater's lobster boat (OP_TidewaterBoat) on the lake of
    tests/perf/missions/lake_boat.eden with the camera on its ensign. The boat pack is the game
    folder's unless -ExtraArgs mounts another, e.g. '--mod','<dist>\assets\Mods\@OP_TidewaterBoat'
    (an explicit mod with a default pack's identity replaces it).

    Must run under the game lock; it takes it itself when LOCK_OWNER is not set.
#>
param(
    [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Bin = '',
    [string]$Label = 'cloth',
    [switch]$ClothOff,
    [int]$Flags = 6,
    [double]$Overcast = 0.75,
    [int]$MeasureSeconds = 15,
    [int]$Frames = 60,
    [double]$AccTime = 1.0,
    [ValidateSet('Flags', 'Boat')][string]$Scene = 'Flags',
    [string[]]$ExtraArgs = @(),
    [switch]$Visible
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
if (!$env:LOCK_OWNER) {
    $shellExe = Join-Path $PSHOME 'powershell.exe'
    $argv = @((Join-Path $PSScriptRoot 'with-game-lock.sh'), $shellExe.Replace('\', '/'), '-NoProfile', '-File', $PSCommandPath,
        '-GameDir', $GameDir, '-Label', $Label, '-Flags', "$Flags", '-Overcast', "$Overcast", '-MeasureSeconds', "$MeasureSeconds", '-Frames', "$Frames", '-AccTime', "$AccTime")
    if ($Bin) { $argv += @('-Bin', $Bin) }
    $argv += @('-Scene', $Scene)
    if ($ExtraArgs.Count) { $argv += @('-ExtraArgs', ($ExtraArgs -join ',')) }
    if ($ClothOff) { $argv += '-ClothOff' }
    if ($Visible) { $argv += '-Visible' }
    $env:LOCK_OWNER = 'flag cloth capture'
    try { & 'C:\Program Files\Git\bin\bash.exe' @argv; if ($LASTEXITCODE) { throw "Flag capture exited $LASTEXITCODE" } }
    finally { Remove-Item Env:LOCK_OWNER }
    return
}
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) { throw 'Game already running' }
$out = Join-Path $root ('build/flag-runs/' + (Get-Date -Format yyyyMMdd-HHmmss) + '-' + $Label)
New-Item -ItemType Directory -Force (Join-Path $out 'clip') | Out-Null
if (!$Bin) { $Bin = Join-Path $root 'dist/x64-win-rwdi' }
$exe = Join-Path $Bin 'OpenPoseidon.exe'
if (!(Test-Path $exe)) { throw "Missing build: $exe" }
$env:POSEIDON_USER_DIR = Join-Path $out 'user'
New-Item -ItemType Directory -Force $env:POSEIDON_USER_DIR | Out-Null
[IO.File]::WriteAllLines((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), @('qualityPreset=3;', 'dlssMode=0;', 'vsync=0;', 'fpsCap=0;'))
$env:OP_FLAG_CLOTH_STATS = '1'
if ($ClothOff) { $env:OP_FLAG_CLOTH = '0' } else { Remove-Item Env:OP_FLAG_CLOTH -ErrorAction SilentlyContinue }
# (through the lock's bash the list arrives as one comma-joined string)
$ExtraArgs = @($ExtraArgs | ForEach-Object { $_ -split ',' } | Where-Object { $_ })
$mission = Join-Path $root 'tests/perf/missions/lean_corner.Intro'
if ($Scene -eq 'Boat') { $mission = Join-Path $root 'tests/perf/missions/lake_boat.eden' }
$listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
$listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
$log = Join-Path $out 'engine.log'
$gameArgs = @('-C', ('"' + $GameDir + '"'), '--render=wgpu', '--window', '--no-dev', '--width', '1280', '--height', '720', '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'))
$gameArgs += @($ExtraArgs | ForEach-Object { if ($_ -match ' ') { '"' + $_ + '"' } else { $_ } })
$style = 'Hidden'
if ($Visible) { $style = 'Normal' }
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory $Bin -PassThru -WindowStyle $style `
    -RedirectStandardOutput (Join-Path $out 'stdout.txt') -RedirectStandardError (Join-Path $out 'stderr.txt')
$null = $p.Handle
try {
    $client = [Net.Sockets.TcpClient]::new()
    $deadline = [DateTime]::UtcNow.AddSeconds(90)
    while (!$client.Connected) {
        try { $client.Connect('127.0.0.1', $port) } catch {
            if ($p.HasExited -or [DateTime]::UtcNow -gt $deadline) { throw }
            Start-Sleep -Milliseconds 250
        }
    }
    $stream = $client.GetStream(); $stream.ReadTimeout = 30000
    $reader = [IO.StreamReader]::new($stream)
    $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    function Send($command) {
        $writer.WriteLine(($command | ConvertTo-Json -Compress))
        do { $line = $reader.ReadLine(); if ($null -eq $line) { throw 'Harness closed' }; $r = $line | ConvertFrom-Json } while ($null -eq $r.ok)
        if (!$r.ok) { throw $line }
        return $r
    }
    function Sqf($code) { $null = Send @{cmd = 'exec'; code = $code } }
    function Eval($code) { return (Send @{cmd = 'eval'; code = $code }).result }
    function Note($text) { Write-Output $text; Add-Content -LiteralPath (Join-Path $out 'scene.txt') -Value $text }

    Start-Sleep -Seconds 15
    Sqf ('0 setOvercast ' + $Overcast)
    if ($Scene -eq 'Boat') {
        # Open water between the mission's two BoatW; the ensign is on the stern, starboard, ~2 m up
        # (model ~[1.2, -0.2, -4.1]: the model is centred, Tidewater's waterline at y -2.05).
        Sqf 'twBoat = "OP_TidewaterBoat" createVehicle [7300, 6400, 0]; twBoat setDir 0'
        Start-Sleep -Seconds 6
        Note ('boat at ' + (Eval 'getPos twBoat') + ', dir ' + (Eval 'getDir twBoat') + ', ensign at ' + (Eval 'twBoat modelToWorld [1.2,-0.2,-4.2]'))
        # camSetTarget on the boat itself with a relative offset (south-east of it, above): the boat's
        # modelToWorld does not take its centred model offsets as expected (measured: [1.2,-0.2,-4.2] came
        # out 0.6 m from its origin), so no camera point is computed from them.
        Sqf 'flagCam = "camera" camCreate (getPos twBoat); flagCam camSetTarget twBoat; flagCam camSetRelPos [7,-11,3]; flagCam camSetFOV 0.45; flagCam camCommit 0; flagCam cameraEffect ["internal","back"]'
    } else {
        # A row of poles 26-32 m ahead, 7 m apart, staggered so none hides another.
        $textures = @('usa_vlajka.pac', 'rus_vlajka.pac', 'guba_vlajka.pac')
        for ($i = 0; $i -lt $Flags; $i++) {
            $x = ($i - ($Flags - 1) / 2.0) * 7.0
            $y = 26 + ($i % 2) * 6
            Sqf ("flag$i = ""FlagCarrier"" createVehicle (player modelToWorld [$x,$y,0]); flag$i setFlagTexture """ + $textures[$i % 3] + """")
        }
        Sqf 'flagCam = "camera" camCreate (player modelToWorld [0,2,4]); flagCam camSetTarget (player modelToWorld [0,29,6]); flagCam camSetFOV 0.6; flagCam camCommit 0; flagCam cameraEffect ["internal","back"]'
    }
    Start-Sleep -Seconds 8
    $null = Send @{cmd = 'screenshot'; path = (Join-Path $out 'scene.png') }
    Start-Sleep -Seconds 2

    # frame_performance reports a rolling window of at most 256 frames (~2 s here), so sample it
    # every 2 s and average: one window is too short to resolve anything below a millisecond.
    $samples = @()
    for ($t = 0; $t -lt $MeasureSeconds; $t += 2) {
        Start-Sleep -Seconds 2
        $samples += Send @{cmd = 'frame_performance' }
    }
    ($samples | ConvertTo-Json -Depth 8) | Set-Content -LiteralPath (Join-Path $out 'perf.json')
    $cpu = ($samples | ForEach-Object { $_.cpuFrameAverageMs } | Measure-Object -Average -Minimum -Maximum)
    $gpu = ($samples | ForEach-Object { ($_.regions | Where-Object { $_.name -eq 'GPU frame total' }).gpuMs } | Measure-Object -Average -Minimum -Maximum)
    Note ("cpu frame avg {0:f2} ms (windows {1:f2}..{2:f2}), gpu frame {3:f2} ms ({4:f2}..{5:f2}), {6} samples" -f `
        $cpu.Average, $cpu.Minimum, $cpu.Maximum, $gpu.Average, $gpu.Minimum, $gpu.Maximum, $samples.Count)

    # The harness manages ~6 screenshots a second. Slowing game time (the cloth steps on game
    # time) turns that into a real-time-looking clip: play it back at the clipFps it reports.
    Sqf ("setAccTime " + $AccTime)
    Start-Sleep -Seconds 1
    $sw = [Diagnostics.Stopwatch]::StartNew()
    for ($f = 0; $f -lt $Frames; $f++) {
        $null = Send @{cmd = 'screenshot'; path = (Join-Path $out ('clip/f{0:d3}.png' -f $f)) }
        Start-Sleep -Milliseconds 60
    }
    $secs = $sw.Elapsed.TotalSeconds
    Sqf 'setAccTime 1'
    Note ("clip: $Frames frames in {0:f2} s at accTime $AccTime -> clipFps {1:f1}" -f $secs, ($Frames / ($secs * $AccTime)))
    Start-Sleep -Seconds 2

    $null = Send @{cmd = 'exit' }
    if (!$p.WaitForExit(30000)) { throw 'Exit timed out' }
    Get-Content -LiteralPath $log | Select-String 'FLAG_CLOTH' | ForEach-Object { Note $_.Line }
    Write-Output "Flag capture complete: $out"
} finally {
    if ($client) { $client.Dispose() }
    if (!$p.HasExited) { Stop-Process -Id $p.Id; $p.WaitForExit() }
}
