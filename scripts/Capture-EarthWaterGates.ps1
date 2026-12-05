<# WP-WATER-GATES capture of ONE arm in one launch of a matched exe+dll pair. -Arm old runs with the three gates off
   (POSEIDON_EARTH_STEEP_WATER, _DESERT_WATER, _RESERVOIR_WATER = 0), -Arm new with them on; run it once for each arm
   (the cover atlas is baked once a tile is resident, so an arm is a launch). Per pose a screenshot name-arm.png and the
   "Earth water gates:" lines of the log (texels re-read per tile) in receipt.json.
   -Poses "name:x:z:agl:azimuth:pitch:lat:lon[:skipHours],..." (local metres round the pose's own origin, 6400 6400; the height is
   above the ground). Run under scripts/with-game-lock.sh (exclusive). -CacheDirectory is a prepared Earth cache that is
   not the owner's; missing blocks are fetched into it by the engine.
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$Run,
    [Parameter(Mandatory)][string]$CacheDirectory,
    [Parameter(Mandatory)][string]$OutDirectory,
    [string]$BcCache = '',
    [string]$GroveCache = '',
    [double]$Latitude = 52.2645,
    [double]$Longitude = 10.5235,
    [string]$Arm = 'new',
    [string]$Poses = 'alps:6400:6400:1500:20:-25:46.56:8.06,mead:6400:6400:1500:90:-30:36.12:-114.80:9,badwater:6400:6400:1500:0:-30:36.23:-116.77',
    [int]$FirstLoadSec = 150,
    [int]$LoadSec = 120,
    [int]$Hour = 12,
    [string]$Tint = '0.5'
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

$out = Join-Path $OutDirectory ($Run + '-' + $Arm + '-' + (Get-Date -Format yyyyMMdd-HHmmss))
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
    POSEIDON_EARTH_BC_CACHE_DIR     = $(if ($BcCache) { $BcCache } else { Join-Path $out 'bc' })
    POSEIDON_EARTH_LIVE_WEATHER     = '0'
    WGR_GPU_SPIKE_MS                = '0'
    WGR_EARTH_MATERIAL_GROUND       = '1'
    POSEIDON_EARTH_STEEP_WATER      = $(if ($Arm -eq 'new') { '1' } else { '0' })
    POSEIDON_EARTH_DESERT_WATER     = $(if ($Arm -eq 'new') { '1' } else { '0' })
    POSEIDON_EARTH_RESERVOIR_WATER  = $(if ($Arm -eq 'new') { '1' } else { '0' })
    WGR_EARTH_MATERIAL_TINT         = $Tint
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`n")

$receipt = [ordered]@{ run = $Run; arm = $Arm; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    head = (& git -C $repo rev-parse HEAD); dirty = @(& git -C $repo status --porcelain -uno); latitude = $Latitude; longitude = $Longitude
    poses = @(); shots = @(); passed = $false }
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
function SetEnv([string]$kv) { Exec ('triSetEnv "' + $kv + '"') }
function StderrLines()
{
    if (-not (Test-Path $stderr)) { return @() }
    $fs = [IO.FileStream]::new($stderr, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { $text = [IO.StreamReader]::new($fs).ReadToEnd() } finally { $fs.Dispose() }
    return @($text -split "`r?`n")
}
function Shot([string]$name)
{
    $shot = Join-Path $out ($name + '.png')
    $null = Send @{cmd = 'screenshot'; path = $shot }; Start-Sleep -Milliseconds 700
    $receipt.shots += $shot
    Write-Host ("SHOT " + $shot)
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $first = $Poses.Split(',')[0].Split(':')
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', $first[1], $first[2], ([string]([double]$first[3] + 400)), $first[4], $first[5],
              '--test-world-hour', [string]$Hour, '--log-file', ('"' + $log + '"'))
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError $stderr -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(300)
    $hardStop = [DateTime]::UtcNow.AddMinutes(15) # owner rule: a game run has a hard limit, and quits after its last shot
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
    $firstPose = $true
    $here = ([string]$Latitude) + ':' + ([string]$Longitude)
    $lastSpec = $null
    foreach ($spec in $Poses.Split(','))
    {
        $parts = $spec.Split(':')
        $name, $x, $z, $alt, $az, $pitch = $parts[0..5]
        $moved = $false
        if ($parts.Count -ge 8 -and ($parts[6] + ':' + $parts[7]) -ne $here)
        {
            # (it refuses a low camera: relocate from 500 m, the pose below puts the camera down)
            $r = Eval ('triEarthLocation [' + $parts[6] + ',' + $parts[7] + ',500]')
            Write-Host ("RELOCATE " + $r)
            Require ($r -notmatch 'FAIL') ('triEarthLocation: ' + $r)
            # and that the origin really moved there (the first run stayed in Braunschweig without a word)
            Require ($r -match 'latitude=(-?[0-9.]+) longitude=(-?[0-9.]+)') ('triEarthLocation: no location in ' + $r)
            Require ([Math]::Abs([double]$Matches[1] - [double]$parts[6]) -lt 0.01 -and [Math]::Abs([double]$Matches[2] - [double]$parts[7]) -lt 0.01) ('relocation did not reach ' + $parts[6] + ',' + $parts[7] + ': ' + $r)
            $here = $parts[6] + ':' + $parts[7]
            $moved = $true
            Start-Sleep -Seconds 5
            # the clock is the launch place's: a ninth field moves it (Nevada at noon is 9 hours after Braunschweig noon)
            if ($parts.Count -ge 9) { Exec ('skipTime ' + $parts[8]); Start-Sleep -Seconds 3 }
        }
        # the height above the ground: the camera first well above it, then down once the ground there is known
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + ([double]$alt + 400) + ' ' + $az + ' ' + $pitch + '"')
        $gh = $null
        for ($try = 0; $try -lt 60 -and $null -eq $gh; $try++)
        {
            $r = Eval ('earthGroundHeight [' + $x + ',' + $z + ']')
            if ($r -match '(-?[0-9.]+)') { $gh = [double]$Matches[1] } else { Start-Sleep -Seconds 1 }
        }
        Require ($null -ne $gh) ('no ground height at pose ' + $name)
        $absAlt = $gh + [double]$alt
        Write-Host ("POSE " + $name + " ground=" + $gh + " camera=" + $absAlt)
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + $absAlt + ' ' + $az + ' ' + $pitch + '"')
        Start-Sleep -Seconds ($(if ($firstPose -or $moved) { $FirstLoadSec } else { $LoadSec }))
        $firstPose = $false
        Require (-not $p.HasExited) ('Game exited at pose ' + $name)
        Require ([DateTime]::UtcNow -lt $hardStop) 'Hard 15 minute limit reached'
        Shot ($name + '-' + $Arm)
        Start-Sleep -Seconds 30
        Shot ($name + '-' + $Arm + '-b')
        $receipt.poses += [ordered]@{ name = $name; x = [double]$x; z = [double]$z; agl = [double]$alt; ground = $gh; azimuth = [double]$az; pitch = [double]$pitch }
    }
    $receipt.coverLines = @(Select-String -LiteralPath $log -Pattern 'Earth cover:' | Select-Object -Last 3 | ForEach-Object { $_.Line })
    $receipt.gateLines = @(Select-String -LiteralPath $log -Pattern 'Earth water gates:' | ForEach-Object { $_.Line })
    $receipt.gateTiles = $receipt.gateLines.Count
    $receipt.lookLines = @(Select-String -LiteralPath $log -Pattern 'panicked|Validation Error' | ForEach-Object { $_.Line })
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
