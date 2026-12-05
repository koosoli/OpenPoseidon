<#  WP-TILE-STAGES: ONE cold start at Braunschweig with the per-stage tile timers. A fresh Earth cache and a fresh BC
    cache (so every elevation tile, GLO-30 block and WorldCover block is fetched), the material ground (the default),
    one pose 50 m over the ground. The run ends as soon as the pyramid logs "every wanted tile resident" (plus a short
    settle for the cover reads that waited for blocks) -- one screenshot, then the game is killed. A hard ceiling
    (-MaxSec) kills a run that never gets there. The stage breakdown is read from the log:
    "Earth tile stages (...)" and "Earth cover:" lines, copied into receipt.json.

    Run under scripts/with-game-lock.sh (exclusive: it times work):
      LOCK_OWNER=tile-stages bash scripts/with-game-lock.sh powershell -NoProfile -File scripts/Capture-EarthTileStages.ps1 ...
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$Run,
    [Parameter(Mandatory)][string]$CacheDirectory, # a FRESH directory: it is the cold start
    [Parameter(Mandatory)][string]$OutDirectory,
    [string]$GroveCache = '',
    [double]$Latitude = 52.2645,
    [double]$Longitude = 10.5235,
    [string]$Pose = 'town50:6590:6140:50:16:-20',
    [int]$MaxSec = 420,
    [int]$SettleSec = 20,
    [int]$Hour = 12
)
$ErrorActionPreference = 'Stop'
if (-not $env:LOCK_OWNER) { throw 'Game lock required: run under scripts/with-game-lock.sh' }
$repo = Split-Path -Parent $PSScriptRoot
$game = 'D:/SteamLibrary/steamapps/common/ARMA Cold War Assault'
if (Get-Process OpenPoseidon, ColdWarAssault -ErrorAction SilentlyContinue) { throw 'A game is already running; not starting another' }
$exe = Get-Item $ExePath
$dll = Get-Item (Join-Path $exe.DirectoryName 'wgpu_renderer.dll')
$skewSec = [Math]::Abs(($exe.LastWriteTime - $dll.LastWriteTime).TotalSeconds)
if ($skewSec -gt 900) { throw "exe and dll are not a matched pair: $skewSec s apart" }

$out = Join-Path $OutDirectory ($Run + '-' + (Get-Date -Format yyyyMMdd-HHmmss))
$null = New-Item -ItemType Directory -Force -Path $out
$log = Join-Path $out 'engine.log'
$stderr = Join-Path $out 'stderr.log'
$world = & "$repo/scripts/Launch-WholeWorld.ps1" -PrepareOnly -CacheDirectory $CacheDirectory
$mission = Join-Path $CacheDirectory 'fixture/earth-preview.abel'
if (-not (Test-Path $mission)) { throw "Fixture mission missing: $mission" }

$settings = @{
    POSEIDON_WHOLE_WORLD            = '1'
    POSEIDON_EARTH_LATITUDE         = [string]$Latitude
    POSEIDON_EARTH_LONGITUDE        = [string]$Longitude
    POSEIDON_EARTH_CACHE            = $CacheDirectory
    POSEIDON_EARTH_IMAGERY_PROVIDER = 'esri'
    POSEIDON_EARTH_BC_CACHE_DIR     = (Join-Path $out 'bc')
    POSEIDON_EARTH_LIVE_WEATHER     = '0'
    WGR_GPU_SPIKE_MS                = '0'
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`n")

$receipt = [ordered]@{ run = $Run; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    head = (& git -C $repo rev-parse HEAD); dirty = @(& git -C $repo status --porcelain -uno); latitude = $Latitude; longitude = $Longitude
    pose = $Pose; shots = @(); residentAfterSec = $null; passed = $false }
$p = $null; $client = $null; $reader = $null; $writer = $null
function Require($ok, $msg) { if (-not $ok) { throw $msg } }
function Send($cmd)
{
    $writer.WriteLine(($cmd | ConvertTo-Json -Depth 10 -Compress))
    do { $line = $reader.ReadLine(); Require $line 'Harness disconnected'; $reply = $line | ConvertFrom-Json } while ($null -eq $reply.ok)
    Require $reply.ok $line
    return $reply
}
function Exec([string]$code) { $null = Send @{cmd = 'exec'; code = $code } }
function Eval([string]$code) { return [string](Send @{cmd = 'eval'; code = $code }).result }
function LogText()
{
    if (-not (Test-Path $log)) { return '' }
    $fs = [IO.FileStream]::new($log, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { return [IO.StreamReader]::new($fs).ReadToEnd() } finally { $fs.Dispose() }
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $first = $Pose.Split(':')
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', $first[1], $first[2], ([string]([double]$first[3] + 400)), $first[4], $first[5],
              '--test-world-hour', [string]$Hour, '--log-file', ('"' + $log + '"'))
    $started = [DateTime]::UtcNow
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError $stderr -PassThru
    $deadline = $started.AddSeconds($MaxSec)
    do {
        Require (-not $p.HasExited) 'Startup exited'
        $client = [Net.Sockets.TcpClient]::new()
        try { $client.Connect('127.0.0.1', $port) } catch { $client.Dispose(); $client = $null }
        if (-not $client) { Require ([DateTime]::UtcNow -lt $deadline) 'Startup deadline'; Start-Sleep -Milliseconds 250 }
    } while (-not $client)
    $stream = $client.GetStream(); $stream.ReadTimeout = 60000
    $reader = [IO.StreamReader]::new($stream)
    $writer = [IO.StreamWriter]::new($stream, [Text.UTF8Encoding]::new($false)); $writer.AutoFlush = $true
    while (([string](Send @{cmd = 'eval'; code = 'triSceneReady' }).result).Trim('"') -cne 'OK')
    {
        Require (-not $p.HasExited) 'Exited before scene ready'
        Require ([DateTime]::UtcNow -lt $deadline) 'Scene-ready deadline'
        Start-Sleep -Milliseconds 250
    }
    $sceneSec = ([DateTime]::UtcNow - $started).TotalSeconds
    Exec 'player allowDamage false;0 setRain 0;0 setOvercast 0;0 setFog 0'
    Exec ('triFreeFlyPose "' + $first[1] + ' ' + $first[2] + ' ' + ([double]$first[3] + 400) + ' ' + $first[4] + ' ' + $first[5] + '"')
    # the loaded clock starts when the scene is ready: the pyramid's own "s after start" in the log is from its creation
    $resident = $false
    while ([DateTime]::UtcNow -lt $deadline)
    {
        Require (-not $p.HasExited) 'Game exited while loading'
        if ((LogText) -match 'Earth heights: every wanted tile resident') { $resident = $true; break }
        Start-Sleep -Seconds 2
    }
    $receipt.residentAfterSec = [Math]::Round(([DateTime]::UtcNow - $started).TotalSeconds, 1)
    $receipt.sceneReadySec = [Math]::Round($sceneSec, 1)
    $receipt.resident = $resident
    Start-Sleep -Seconds $SettleSec # the cover reads that waited for blocks, and the upload budget draining
    $shot = Join-Path $out 'town50.png'
    $null = Send @{cmd = 'screenshot'; path = $shot }; Start-Sleep -Milliseconds 700
    $receipt.shots += $shot
    Write-Host ("SHOT " + $shot)
    $receipt.stageLines = @(Select-String -LiteralPath $log -Pattern 'Earth tile stages' | ForEach-Object { $_.Line })
    $receipt.tileLines = @(Select-String -LiteralPath $log -Pattern 'Earth tiles: (first view|plan loaded)|Earth heights: every wanted|Earth cover:' | ForEach-Object { $_.Line })
    $receipt.passed = $resident
}
finally
{
    if ($writer) { try { $writer.Dispose() } catch {} }
    if ($reader) { try { $reader.Dispose() } catch {} }
    if ($client) { try { $client.Dispose() } catch {} }
    if ($p -and -not $p.HasExited) { try { $p.Kill(); $p.WaitForExit(15000) } catch {} }
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') }
    $receipt | ConvertTo-Json -Depth 10 | Set-Content -Encoding utf8 (Join-Path $out 'receipt.json')
    Write-Host ("receipt : " + (Join-Path $out 'receipt.json'))
}
