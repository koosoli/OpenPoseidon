<# Measures how many Earth imagery tiles a fixed low-altitude moving route COMPLETES from a cold cache.

   Why this metric: an aborted transfer writes no .part and no .tile, so completed tiles on disk per
   fixed route measures the 2026-10-31 abort defect directly -- and, unlike the new `aborted` counter,
   it works on a build that predates the counters, so before and after legs are comparable.

   Two modes:
     -ExpectedCommit <sha>              measures the INSTALLED game-folder build (rule 0 stamp check).
     -ExePath <exe> -SourceCommit <sha> measures an arbitrary matched exe+dll pair, e.g. a worktree
                                        build, for a single-variable A/B that no deploy can give.

   Run under scripts/with-game-lock.sh. Stops only the process it starts. Never touches the owner's
   real imagery cache: POSEIDON_EARTH_CACHE points at a per-leg scratch directory, wiped per leg.
#>
[CmdletBinding()]
param(
    [string]$ExpectedCommit = '',
    [string]$ExePath = '',
    [string]$SourceCommit = '',
    [Parameter(Mandatory)][string]$Leg,
    [double]$Latitude = 46.6,
    [double]$Longitude = 8.1,
    [double]$AltitudeM = 300,      # threshold is 5% of height, so 15 m -> every step bumps the view version
    [double]$StepM = 25,
    [int]$StepMs = 250,            # 25 m / 250 ms = 100 m/s, an aircraft at low level
    [int]$Seconds = 120
)
$ErrorActionPreference = 'Stop'
if (-not $env:LOCK_OWNER) { throw 'Game lock required: run under scripts/with-game-lock.sh' }
if (-not $ExpectedCommit -and -not $ExePath) { throw 'Pass -ExpectedCommit (installed build) or -ExePath (arbitrary pair)' }

$repo = Split-Path -Parent $PSScriptRoot
$game = 'D:/SteamLibrary/steamapps/common/ARMA Cold War Assault'

if (Get-Process OpenPoseidon, ColdWarAssault -ErrorAction SilentlyContinue) { throw 'A game is already running; existing game preserved' }

$stamp = (Get-Content (Join-Path $game 'DEPLOYED-FROM.txt') -Raw).Trim()
if ($ExePath)
{
    # An arbitrary pair: the exe's OWN directory must hold the dll, because Windows resolves a
    # non-system dll from the application directory, not the working directory. A pair from two
    # different commits is the silent failure this guards against.
    $exe = Get-Item $ExePath
    $dll = Join-Path $exe.DirectoryName 'wgpu_renderer.dll'
    if (-not (Test-Path $dll)) { throw "No wgpu_renderer.dll beside $ExePath -- an unpaired exe crashes on launch with Entry Point Not Found" }
    $dll = Get-Item $dll
    if (-not $SourceCommit) { throw 'Pass -SourceCommit so the receipt records what this pair was built from' }
    $measuring = "$ExePath (built from $SourceCommit)"
}
else
{
    # Rule 0: establish what is installed before measuring anything.
    if (-not $stamp.Contains($ExpectedCommit)) { throw "Installed source differs: DEPLOYED-FROM says '$stamp', expected '$ExpectedCommit'" }
    $exe = Get-Item (Join-Path $game 'OpenPoseidon.exe')
    $dll = Get-Item (Join-Path $game 'wgpu_renderer.dll')
    $measuring = "installed: $stamp"
}
$skewSec = [Math]::Abs(($exe.LastWriteTime - $dll.LastWriteTime).TotalSeconds)
if ($skewSec -gt 900) { throw "exe and dll are not a matched pair: $skewSec s apart (mismatched-but-loadable is the silent failure)" }

$out = Join-Path $repo ('build/earth-imagery-route/' + $Leg + '-' + (Get-Date -Format yyyyMMdd-HHmmss))
$null = New-Item -ItemType Directory -Force -Path $out
$cache = Join-Path $repo ('build/earth-imagery-route/cache-' + $Leg)                 # fresh per leg: a genuinely cold cache
if (Test-Path $cache) { Remove-Item -Recurse -Force $cache }
$null = New-Item -ItemType Directory -Force -Path $cache
$log = Join-Path $out 'engine.log'

function TileCount([string]$root)
{
    $dir = Join-Path $root 'imagery'
    if (-not (Test-Path $dir)) { return 0 }
    return @(Get-ChildItem $dir -Recurse -Filter '*.tile' -ErrorAction SilentlyContinue).Count
}

$world = & "$repo/scripts/Launch-WholeWorld.ps1" -PrepareOnly -CacheDirectory $cache
$mission = Join-Path $cache 'fixture/earth-preview.abel'
if (-not (Test-Path $mission)) { throw "Fixture mission missing: $mission" }
$baselineTiles = TileCount $cache

$settings = @{
    POSEIDON_WHOLE_WORLD            = '1'
    POSEIDON_EARTH_LATITUDE         = [string]$Latitude
    POSEIDON_EARTH_LONGITUDE        = [string]$Longitude
    POSEIDON_EARTH_CACHE            = $cache
    POSEIDON_EARTH_IMAGERY_PROVIDER = 'esri'
    WGR_GRASS                       = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`nfpsCap=60;`n")

$receipt = @{
    leg = $Leg; measuring = $measuring; installedStampAtRun = $stamp
    exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    sourceCommit = $SourceCommit
    route = @{ latitude = $Latitude; longitude = $Longitude; altitudeM = $AltitudeM; stepM = $StepM; stepMs = $StepMs; seconds = $Seconds }
    baselineTiles = $baselineTiles; passed = $false
}
$p = $null; $client = $null; $reader = $null; $writer = $null
function Require($ok, $msg) { if (-not $ok) { throw $msg } }
function Send($cmd)
{
    $writer.WriteLine(($cmd | ConvertTo-Json -Depth 10 -Compress))
    do { $line = $reader.ReadLine(); Require $line 'Harness disconnected'; $reply = $line | ConvertFrom-Json } while ($null -eq $reply.ok)
    Require $reply.ok $line
    return $reply
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', '6400', '6400', [string]$AltitudeM, '90', '-10',
              '--test-world-hour', '12', '--log-file', ('"' + $log + '"'))
    # Working directory is the game folder so the game data is found; the dll still comes from the
    # exe's own directory, which is why the pairing check above matters.
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError (Join-Path $out 'stderr.log') -PassThru

    $deadline = [DateTime]::UtcNow.AddSeconds(180)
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
    Require (-not (Select-String -Path $log -Pattern 'Cannot load --test-world|Critical error' -Quiet)) 'Test world failed to load'
    $null = Send @{cmd = 'exec'; code = 'player allowDamage false;0 setRain 0;0 setOvercast .15;0 setFog 0' }

    Start-Sleep -Seconds 20
    $settledTiles = TileCount $cache
    $receipt.settledTiles = $settledTiles

    $steps = [int][Math]::Floor(($Seconds * 1000.0) / $StepMs)
    $culture = [Globalization.CultureInfo]::InvariantCulture
    $x = 6400.0
    $started = [DateTime]::UtcNow
    for ($i = 0; $i -lt $steps; $i++)
    {
        Require (-not $p.HasExited) ('Game exited during the route at step ' + $i)
        $x += $StepM
        $pose = 'triFreeFlyPose "' + $x.ToString('R', $culture) + ' 6400 ' + $AltitudeM.ToString('R', $culture) + ' 90 -10"'
        $null = Send @{cmd = 'exec'; code = $pose }
        Start-Sleep -Milliseconds $StepMs
    }
    $receipt.routeSeconds = [Math]::Round(([DateTime]::UtcNow - $started).TotalSeconds, 1)
    $receipt.travelledM = $x - 6400.0

    Start-Sleep -Seconds 10
    $receipt.finalTiles = TileCount $cache
    $receipt.tilesCompletedOnRoute = $receipt.finalTiles - $settledTiles
    $null = Send @{cmd = 'screenshot'; path = (Join-Path $out 'route-end.png') }
    Start-Sleep -Seconds 2

    $counters = @(Select-String -LiteralPath $log -Pattern 'Earth imagery tiles' | ForEach-Object { $_.Line })
    if ($counters.Count -eq 0) { $counters = @(Select-String -LiteralPath (Join-Path $out 'stderr.log') -Pattern 'Earth imagery tiles' | ForEach-Object { $_.Line }) }
    $receipt.counterLines = $counters
    # Those lines go to stderr, not the engine log. Checking only the log reported 0 while the real
    # count was 29 and 27, which would have hidden an unfair network between legs.
    $errorSources = @($log, (Join-Path $out 'stderr.log')) | Where-Object { Test-Path $_ }
    $receipt.httpsErrors = @(Select-String -LiteralPath $errorSources -Pattern 'Earth imagery HTTPS').Count
    $receipt.fallbackEpisodes = @(Select-String -LiteralPath $errorSources -Pattern 'not answering').Count
    $receipt.passed = $true
}
finally
{
    if ($writer) { try { $writer.Dispose() } catch {} }
    if ($reader) { try { $reader.Dispose() } catch {} }
    if ($client) { try { $client.Dispose() } catch {} }
    if ($p -and -not $p.HasExited) { try { $p.Kill(); $p.WaitForExit(15000) } catch {} }
    foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k], 'Process') }
    $receipt | ConvertTo-Json -Depth 10 | Set-Content -Encoding utf8 (Join-Path $out 'receipt.json')
    Write-Host ''
    Write-Host ("LEG            : " + $Leg)
    Write-Host ("MEASURING      : " + $measuring)
    Write-Host ("baseline tiles : " + $receipt.baselineTiles)
    Write-Host ("after settle   : " + $receipt.settledTiles)
    Write-Host ("after route    : " + $receipt.finalTiles)
    Write-Host ("COMPLETED ON ROUTE : " + $receipt.tilesCompletedOnRoute) -ForegroundColor Cyan
    Write-Host ("travelled m    : " + $receipt.travelledM)
    Write-Host ("https errors   : " + $receipt.httpsErrors)
    foreach ($line in $receipt.counterLines) { Write-Host ("counter        : " + $line) }
    Write-Host ("receipt        : " + (Join-Path $out 'receipt.json'))
}
