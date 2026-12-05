<# EARTH-COAST A/B in ONE launch of a matched exe+dll pair: for each pose, the coast off and on (POSEIDON_EARTH_COAST
   by triSetEnv, which overrides WGR_EARTH_COAST), a screenshot of each, and GPU frame times (WGR_GPU_SPIKE_MS=0:
   every frame's GPU total on stderr) over ABBA windows, so drift in the scene does not land on one arm.

   -Poses "name:x:z:alt:azimuth:pitch[:lat:lon],..." -- local metres round the origin (6400, 6400 = -Latitude,
   -Longitude), the altitude absolute (freefly), azimuth in degrees from north, pitch down negative. Keep x, z within
   32 km of 6400. A pose with lat:lon moves the origin there first (triEarthLocation) and waits -FirstLoadSec.

   Run under scripts/with-game-lock.sh (exclusive: it times frames). -CacheDirectory is a prepared copy of the Earth
   cache (hard links are fine); the owner's own cache is never touched. Outputs off.png / on.png per pose and
   receipt.json with the frame times.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$SourceCommit,
    [Parameter(Mandatory)][string]$Run,
    [Parameter(Mandatory)][string]$CacheDirectory,
    [Parameter(Mandatory)][string]$OutDirectory,
    [double]$Latitude = 54.1823,
    [double]$Longitude = 7.8856,
    [string]$Poses = 'p500:7600:6900:500:250:-18,p5k:9500:9500:5000:225:-45,p20k:6400:6400:20000:135:-38,p100k:6400:6400:100000:135:-50',
    [int]$FirstLoadSec = 60,
    [int]$LoadSec = 35,
    [int]$WindowSec = 4,
    [int]$Hour = 12
)
$ErrorActionPreference = 'Stop'
if (-not $env:LOCK_OWNER) { throw 'Game lock required: run under scripts/with-game-lock.sh' }
$repo = Split-Path -Parent $PSScriptRoot
$game = 'D:/SteamLibrary/steamapps/common/ARMA Cold War Assault'
if (Get-Process OpenPoseidon, ColdWarAssault -ErrorAction SilentlyContinue) { throw 'A game is already running; existing game preserved' }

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
    POSEIDON_EARTH_COAST            = '0'
    WGR_GPU_SPIKE_MS                = '0'
    WGR_GRASS                       = '0'
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`nfpsCap=60;`n")

$receipt = [ordered]@{ run = $Run; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    sourceCommit = $SourceCommit; latitude = $Latitude; longitude = $Longitude; poses = @(); passed = $false }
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
function SetCoast([string]$v) { Exec ('triSetEnv "POSEIDON_EARTH_COAST=' + $v + '"') }
$culture = [Globalization.CultureInfo]::InvariantCulture
function F([double]$v) { return $v.ToString('R', $culture) }
# (the game holds stderr open for writing: read it shared)
function StderrLines()
{
    if (-not (Test-Path $stderr)) { return @() }
    $fs = [IO.FileStream]::new($stderr, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { $text = [IO.StreamReader]::new($fs).ReadToEnd() } finally { $fs.Dispose() }
    return @($text -split "`r?`n")
}
# GPU totals of the frames in one window (the GPU_SPIKE lines that appeared meanwhile)
function GpuWindow([int]$seconds)
{
    $n0 = (StderrLines).Count
    Start-Sleep -Seconds $seconds
    $lines = StderrLines
    $ms = @()
    for ($i = $n0; $i -lt $lines.Count; $i++)
    {
        if ($lines[$i] -match '^GPU_SPIKE .* total=([0-9.]+)') { $ms += [double]$Matches[1] }
    }
    return $ms
}
function Median($xs) { if (-not $xs -or $xs.Count -eq 0) { return $null }; $s = @($xs | Sort-Object); return $s[[int][Math]::Floor(($s.Count - 1) / 2)] }
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $first = $Poses.Split(',')[0].Split(':')
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', $first[1], $first[2], $first[3], $first[4], $first[5],
              '--test-world-hour', [string]$Hour, '--log-file', ('"' + $log + '"'))
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError $stderr -PassThru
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
    Exec 'player allowDamage false;0 setRain 0;0 setOvercast 0;0 setFog 0'
    # the ocean grid loads (and downloads once) the first time the coast is on: start it now, then off again
    SetCoast '1'; Start-Sleep -Seconds 12; SetCoast '0'
    $firstPose = $true
    $here = ([string]$Latitude) + ':' + ([string]$Longitude)
    foreach ($spec in $Poses.Split(','))
    {
        $parts = $spec.Split(':')
        $name, $x, $z, $alt, $az, $pitch = $parts[0..5]
        $moved = $false
        if ($parts.Count -ge 8 -and ($parts[6] + ':' + $parts[7]) -ne $here)
        {
            Exec ('triEarthLocation [' + $parts[6] + ',' + $parts[7] + ',' + $alt + ']')
            $here = $parts[6] + ':' + $parts[7]
            $moved = $true
            Start-Sleep -Seconds 5
        }
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + $alt + ' ' + $az + ' ' + $pitch + '"')
        Start-Sleep -Seconds ($(if ($firstPose -or $moved) { $FirstLoadSec } else { $LoadSec }))
        $firstPose = $false
        Require (-not $p.HasExited) ('Game exited at pose ' + $name)
        $times = @{ '0' = @(); '1' = @() }
        foreach ($arm in @('0', '1', '1', '0'))
        {
            SetCoast $arm
            Start-Sleep -Seconds 2
            $times[$arm] += GpuWindow $WindowSec
            $shot = Join-Path $out ($name + '-' + $(if ($arm -eq '1') { 'on' } else { 'off' }) + '.png')
            if (-not (Test-Path $shot)) { $null = Send @{cmd = 'screenshot'; path = $shot }; Start-Sleep -Milliseconds 500 }
        }
        $entry = [ordered]@{ name = $name; x = [double]$x; z = [double]$z; alt = [double]$alt; azimuth = [double]$az; pitch = [double]$pitch
            gpuOffMedian = (Median $times['0']); gpuOnMedian = (Median $times['1']); gpuOffFrames = $times['0'].Count; gpuOnFrames = $times['1'].Count }
        $receipt.poses += $entry
        Write-Host ("POSE " + ($entry | ConvertTo-Json -Compress))
    }
    $receipt.coastLines = @(Select-String -LiteralPath $log -Pattern 'Earth (coast|ocean)' | ForEach-Object { $_.Line })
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
    Write-Host ("receipt : " + (Join-Path $out 'receipt.json'))
}
