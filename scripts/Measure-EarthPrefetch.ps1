<# Measures the Earth tile pyramid's two loading aids in ONE launch of a matched exe+dll pair:

   1. The first view's imagery load time ("Earth tiles: first view loaded in X s"), which the BC1 slot cache
      (EarthBcCache.hpp) shortens: run once with an empty -BcDirectory (cold), once more with the same one (warm).
   2. Prefetch along the motion (EarthMotionLead.hpp) in fast flight: legs flown at -SpeedMs over ground the imagery
      cache has never seen, each with POSEIDON_EARTH_PREFETCH set by triSetEnv, scored by the tile probe
      (POSEIDON_EARTH_TILE_PROBE): how long after the camera passes over a point its sharpest tile arrives.

   -Legs "name:prefetch:z:x0:x1,..." (local metres; x is east). Keep every x within 32 km of 6400 (the free-flight
   recenter distance), or the local frame moves under the route.

   Run under scripts/with-game-lock.sh. Never touches the owner's caches: -CacheDirectory is a prepared copy (hard
   links are fine: tiles are only ever replaced by rename) and -BcDirectory a scratch directory.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$SourceCommit,
    [Parameter(Mandatory)][string]$Run,
    [Parameter(Mandatory)][string]$CacheDirectory,
    [Parameter(Mandatory)][string]$BcDirectory,
    [Parameter(Mandatory)][string]$OutDirectory,
    [double]$Latitude = 38.72,
    [double]$Longitude = -9.14,
    [double]$AltitudeM = 400,
    [double]$SpeedMs = 300,
    [int]$StepMs = 250,
    [string]$Legs = 'off:0:6400:14400:26400,on:1:6400:26400:37400',
    # The variable each leg's second field sets (triSetEnv): the prefetch by default; POSEIDON_EARTH_FETCH_QUEUE for
    # the download queue's A/B (EarthImageryTiles::Want).
    [string]$Switch = 'POSEIDON_EARTH_PREFETCH'
)
$ErrorActionPreference = 'Stop'
if (-not $env:LOCK_OWNER) { throw 'Game lock required: run under scripts/with-game-lock.sh' }
$repo = Split-Path -Parent $PSScriptRoot
$game = 'D:/SteamLibrary/steamapps/common/ARMA Cold War Assault'
if (Get-Process OpenPoseidon, ColdWarAssault -ErrorAction SilentlyContinue) { throw 'A game is already running; existing game preserved' }

$exe = Get-Item $ExePath
$dll = Join-Path $exe.DirectoryName 'wgpu_renderer.dll'
if (-not (Test-Path $dll)) { throw "No wgpu_renderer.dll beside $ExePath" }
$dll = Get-Item $dll
$skewSec = [Math]::Abs(($exe.LastWriteTime - $dll.LastWriteTime).TotalSeconds)
if ($skewSec -gt 900) { throw "exe and dll are not a matched pair: $skewSec s apart" }

$out = Join-Path $OutDirectory ($Run + '-' + (Get-Date -Format yyyyMMdd-HHmmss))
$null = New-Item -ItemType Directory -Force -Path $out
$null = New-Item -ItemType Directory -Force -Path $BcDirectory
$log = Join-Path $out 'engine.log'
$bcBefore = @(Get-ChildItem $BcDirectory -Recurse -Filter '*.bc1' -ErrorAction SilentlyContinue).Count

$world = & "$repo/scripts/Launch-WholeWorld.ps1" -PrepareOnly -CacheDirectory $CacheDirectory
$mission = Join-Path $CacheDirectory 'fixture/earth-preview.abel'
if (-not (Test-Path $mission)) { throw "Fixture mission missing: $mission" }

$settings = @{
    POSEIDON_WHOLE_WORLD            = '1'
    POSEIDON_EARTH_LATITUDE         = [string]$Latitude
    POSEIDON_EARTH_LONGITUDE        = [string]$Longitude
    POSEIDON_EARTH_CACHE            = $CacheDirectory
    POSEIDON_EARTH_IMAGERY_PROVIDER = 'esri'
    POSEIDON_EARTH_BC_CACHE_DIR     = $BcDirectory
    POSEIDON_EARTH_PREFETCH         = '1'
    WGR_GRASS                       = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`nfpsCap=60;`n")

$receipt = [ordered]@{ run = $Run; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    sourceCommit = $SourceCommit; bcEntriesBefore = $bcBefore; speedMs = $SpeedMs; altitudeM = $AltitudeM; legs = @(); passed = $false }
$p = $null; $client = $null; $reader = $null; $writer = $null
function Require($ok, $msg) { if (-not $ok) { throw $msg } }
function Send($cmd)
{
    $writer.WriteLine(($cmd | ConvertTo-Json -Depth 10 -Compress))
    do { $line = $reader.ReadLine(); Require $line 'Harness disconnected'; $reply = $line | ConvertFrom-Json } while ($null -eq $reply.ok)
    Require $reply.ok $line
    return $reply
}
function SetEnv([string]$assignment) { $null = Send @{cmd = 'exec'; code = ('triSetEnv "' + $assignment + '"') } }
$culture = [Globalization.CultureInfo]::InvariantCulture
function Pose([double]$x, [double]$z) {
    $null = Send @{cmd = 'exec'; code = ('triFreeFlyPose "' + $x.ToString('R', $culture) + ' ' + $z.ToString('R', $culture) + ' ' + $AltitudeM.ToString('R', $culture) + ' 90 -10"') }
}
function LogLines([string]$pattern) {
    $sources = @($log, (Join-Path $out 'stderr.log')) | Where-Object { Test-Path $_ }
    return @(Select-String -LiteralPath $sources -Pattern $pattern | ForEach-Object { $_.Line })
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', '6400', '6400', [string]$AltitudeM, '90', '-10',
              '--test-world-hour', '12', '--log-file', ('"' + $log + '"'))
    $launched = [DateTime]::UtcNow
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError (Join-Path $out 'stderr.log') -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(240)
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
    $null = Send @{cmd = 'exec'; code = 'player allowDamage false;0 setRain 0;0 setOvercast .15;0 setFog 0' }

    # 1. the first view's load
    $loadDeadline = [DateTime]::UtcNow.AddSeconds(180)
    while (-not (LogLines 'first view loaded in')) { Require ([DateTime]::UtcNow -lt $loadDeadline) 'First view never loaded'; Start-Sleep -Milliseconds 500 }
    $receipt.firstViewLoaded = @(LogLines 'first view loaded in')[0]
    $null = Send @{cmd = 'screenshot'; path = (Join-Path $out 'start.png') }
    Start-Sleep -Seconds 3

    # 2. the flight legs
    $step = $SpeedMs * $StepMs / 1000.0
    foreach ($spec in $Legs.Split(','))
    {
        $name, $prefetch, $z, $x0, $x1 = $spec.Split(':')
        $z = [double]$z; $x = [double]$x0; $x1 = [double]$x1
        SetEnv ($Switch + '=' + $prefetch)
        Pose $x $z
        Start-Sleep -Seconds 6 # the leg's first ground, for both arms alike
        SetEnv ('POSEIDON_EARTH_TILE_PROBE=' + $Run + '-' + $name)
        $started = [DateTime]::UtcNow
        $next = $started
        while ($x -lt $x1)
        {
            Require (-not $p.HasExited) ('Game exited during leg ' + $name)
            $x += $step
            Pose $x $z
            $next = $next.AddMilliseconds($StepMs)
            $wait = ($next - [DateTime]::UtcNow).TotalMilliseconds
            if ($wait -gt 0) { Start-Sleep -Milliseconds ([int]$wait) }
        }
        $seconds = ([DateTime]::UtcNow - $started).TotalSeconds
        Start-Sleep -Seconds 12 # late tiles land; a still camera drops no probes
        SetEnv 'POSEIDON_EARTH_TILE_PROBE='
        Start-Sleep -Seconds 1
        $null = Send @{cmd = 'screenshot'; path = (Join-Path $out ($name + '-end.png')) }
        $receipt.legs += [ordered]@{ name = $name; prefetch = $prefetch; arm = ($Switch + '=' + $prefetch); z = $z; x0 = [double]$x0; x1 = $x1; seconds = [Math]::Round($seconds, 1)
            metresPerSecond = [Math]::Round(($x1 - [double]$x0) / $seconds, 1) }
    }
    Start-Sleep -Seconds 2
    $receipt.probeFinal = @(LogLines 'Earth tile probe .*FINAL')
    $receipt.encodeLines = LogLines 'EncodeSlot .* ms over'
    $receipt.counterLines = LogLines 'Earth imagery tiles'
    $receipt.switch = $Switch
    $receipt.httpsErrors = @(LogLines 'Earth imagery HTTPS').Count
    $receipt.passed = $true
}
finally
{
    if ($writer) { try { $writer.Dispose() } catch {} }
    if ($reader) { try { $reader.Dispose() } catch {} }
    if ($client) { try { $client.Dispose() } catch {} }
    if ($p -and -not $p.HasExited) { try { $p.Kill(); $p.WaitForExit(15000) } catch {} }
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') }
    $receipt.bcEntriesAfter = @(Get-ChildItem $BcDirectory -Recurse -Filter '*.bc1' -ErrorAction SilentlyContinue).Count
    $receipt | ConvertTo-Json -Depth 10 | Set-Content -Encoding utf8 (Join-Path $out 'receipt.json')
    Write-Host ("RUN        : " + $Run + "  (" + $exe.FullName + ", " + $SourceCommit + ")")
    Write-Host ("FIRST VIEW : " + $receipt.firstViewLoaded)
    foreach ($l in $receipt.probeFinal) { Write-Host ("PROBE      : " + $l) }
    foreach ($l in $receipt.legs) { Write-Host ("LEG        : " + ($l | ConvertTo-Json -Compress)) }
    foreach ($l in $receipt.encodeLines | Select-Object -Last 1) { Write-Host ("ENCODE     : " + $l) }
    Write-Host ("BC entries : " + $receipt.bcEntriesBefore + " -> " + $receipt.bcEntriesAfter)
    Write-Host ("receipt    : " + (Join-Path $out 'receipt.json'))
}
