<#  EARTH-FLICKER A/B in ONE launch of a matched exe+dll pair: a scripted freefly flight over Braunschweig -- a straight
    line at ~300 m over the ground, then a low pass at ~60 m -- flown three times: a warm-up (not counted; it fills the
    disk caches along the path so neither arm pays for the first fetch), then WGR_EARTH_STREAM_HOLD=0 (the old
    behaviour) and =1 (the fix), switched by triSetEnv. WGR_EARTH_FLICKER_TRACE=1 prints, per frame, the index counts
    of the buildings, roads and ROADS2 ribbons drawn and the cars (stderr "EARTH_FLICKER ..."); per arm the script
    counts the frames with nothing drawn, the drops from drawn to nothing, the longest gap, and the set changes.
    Each arm takes the same screenshots at the same points of the path.

    Run under scripts/with-game-lock.sh. -CacheDirectory is a prepared Earth cache that is not the owner's.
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
    [double]$Ground = 75,       # Braunschweig's ground over the sea (the poses' altitude is absolute)
    [double]$HighAgl = 300,
    [double]$LowAgl = 60,
    [double]$HighSec = 18,
    [double]$LowSec = 12,
    [double]$HighSpeed = 70,    # m/s
    [double]$LowSpeed = 35,
    [double]$Azimuth = 30,
    [int]$FirstLoadSec = 90,
    [int]$ArmLoadSec = 25,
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
    POSEIDON_EARTH_BC_CACHE_DIR     = $(if ($BcCache) { $BcCache } else { Join-Path $out 'bc' })
    POSEIDON_EARTH_CONTENT_OVERPASS = 'https://overpass-api.de/api/interpreter'
    POSEIDON_EARTH_CONTENT_VECTOR   = '0'
    POSEIDON_EARTH_BUILDINGS        = '1'
    POSEIDON_EARTH_FEATURES         = '1'
    POSEIDON_EARTH_LIVE_WEATHER     = '0'
    WGR_GRASS                       = '0'
    WGR_EARTH_FLICKER_TRACE         = '1'
    WGR_EARTH_STREAM_HOLD           = '1'
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nmsaaSamples=4;`ndlssMode=0;`nvsync=0;`n")

$receipt = [ordered]@{ run = $Run; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    head = (& git -C $repo rev-parse HEAD); dirty = @(& git -C $repo status --porcelain -uno); arms = [ordered]@{}; shots = @(); passed = $false }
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
    $null = Send @{cmd = 'screenshot'; path = $shot }
    $receipt.shots += $shot
    Write-Host ("SHOT " + $shot)
}
$rad = $Azimuth * [Math]::PI / 180
$dirX = [Math]::Sin($rad); $dirZ = [Math]::Cos($rad)
# the path: (x, z, altitude, pitch) at flight time t
function PoseAt([double]$t)
{
    $x0 = 6400 - $dirX * 600; $z0 = 6400 - $dirZ * 600
    if ($t -le $HighSec)
    {
        $d = $HighSpeed * $t
        return @(($x0 + $dirX * $d), ($z0 + $dirZ * $d), ($Ground + $HighAgl), -25)
    }
    $d = $HighSpeed * $HighSec + $LowSpeed * ($t - $HighSec)
    # 3 s of descent into the low pass
    $k = [Math]::Min(1.0, ($t - $HighSec) / 3.0)
    return @(($x0 + $dirX * $d), ($z0 + $dirZ * $d), ($Ground + $HighAgl + ($LowAgl - $HighAgl) * $k), (-25 + 13 * $k))
}
function SetPose([double]$t)
{
    $q = PoseAt $t
    # invariant culture: on a German Windows '{0:F1}' writes a decimal comma, and the pose parser then reads
    # "6100,0 5880,0 375,0" as x 6100, z 0, altitude 5880 (the first run flew at 6 km)
    $text = [string]::Format([Globalization.CultureInfo]::InvariantCulture, '{0:F1} {1:F1} {2:F1} {3:F1} {4:F1}', $q[0], $q[1], $q[2], $Azimuth, $q[3])
    Exec ('triFreeFlyPose "' + $text + '"')
}
function Fly([string]$arm, [bool]$shots)
{
    $total = $HighSec + $LowSec
    $shotAt = @(4.0, 12.0, 17.0, 23.0, 28.0)
    $next = 0
    $n0 = (StderrLines).Count
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $paused = 0.0
    while ($true)
    {
        $t = $clock.Elapsed.TotalSeconds - $paused
        if ($t -ge $total) { break }
        if ($shots -and $next -lt $shotAt.Count -and $t -ge $shotAt[$next])
        {
            # the same point of the path in every arm; the flight clock stops while the shot is taken
            $s0 = $clock.Elapsed.TotalSeconds
            SetPose $shotAt[$next]
            Start-Sleep -Milliseconds 400
            Shot ($arm + '-' + ('{0:00}' -f [int]$shotAt[$next]) + 's')
            $paused += $clock.Elapsed.TotalSeconds - $s0
            $next++
            continue
        }
        SetPose $t
        Start-Sleep -Milliseconds 15
    }
    $lines = StderrLines
    $rows = @()
    for ($i = $n0; $i -lt $lines.Count; $i++)
    {
        if ($lines[$i] -match '^EARTH_FLICKER t=([0-9.]+) cam=\S+ patch=(\d+) bld=(\d+) road=(\d+) roads2=(\d+) cars=(\d+)')
        {
            $rows += [pscustomobject]@{ t = [double]$Matches[1]; patch = [long]$Matches[2]; bld = [long]$Matches[3]
                road = ([long]$Matches[4] + [long]$Matches[5]); cars = [long]$Matches[6] }
        }
    }
    $stat = [ordered]@{ frames = $rows.Count; patches = @($rows | Select-Object -ExpandProperty patch -Unique).Count }
    foreach ($key in 'bld', 'road', 'cars')
    {
        $zero = 0; $drops = 0; $changes = 0; $gap = 0.0; $gapMax = 0.0; $seen = $false; $prev = $null; $zeroAt = $null
        foreach ($r in $rows)
        {
            $v = $r.$key
            if ($v -gt 0) { if ($null -ne $zeroAt) { $gapMax = [Math]::Max($gapMax, $r.t - $zeroAt); $zeroAt = $null }; $seen = $true }
            elseif ($seen)
            {
                $zero++
                if ($null -ne $prev -and $prev -gt 0) { $drops++; $zeroAt = $r.t }
            }
            if ($null -ne $prev -and $v -ne $prev) { $changes++ }
            $prev = $v
        }
        if ($null -ne $zeroAt -and $rows.Count) { $gapMax = [Math]::Max($gapMax, $rows[-1].t - $zeroAt) }
        $stat[$key] = [ordered]@{ zeroFrames = $zero; drops = $drops; longestGapMs = [Math]::Round(1000 * $gapMax); changes = $changes
            min = ($rows | Measure-Object -Property $key -Minimum).Minimum; max = ($rows | Measure-Object -Property $key -Maximum).Maximum }
    }
    $dts = @(); for ($i = 1; $i -lt $rows.Count; $i++) { $dts += 1000 * ($rows[$i].t - $rows[$i - 1].t) }
    $sorted = @($dts | Sort-Object)
    if ($sorted.Count) { $stat['frameMedianMs'] = [Math]::Round($sorted[[int](($sorted.Count - 1) / 2)], 1); $stat['frameMaxMs'] = [Math]::Round($sorted[-1], 1) }
    return $stat
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $q = PoseAt 0
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--vd', '20000',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $world + '"'),
              '--test-world-freefly', ('{0:F0}' -f $q[0]), ('{0:F0}' -f $q[1]), ('{0:F0}' -f $q[2]), [string]$Azimuth, [string]$q[3],
              '--test-world-hour', [string]$Hour, '--log-file', ('"' + $log + '"'))
    $p = Start-Process $exe.FullName -WorkingDirectory $game -WindowStyle Hidden `
         -ArgumentList $argv -RedirectStandardOutput (Join-Path $out 'stdout.log') -RedirectStandardError $stderr -PassThru
    $deadline = [DateTime]::UtcNow.AddSeconds(300)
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
    SetPose 0
    Start-Sleep -Seconds $FirstLoadSec
    foreach ($arm in 'warmup', 'hold0', 'hold1')
    {
        Exec ('triSetEnv "WGR_EARTH_STREAM_HOLD=' + $(if ($arm -eq 'hold0') { '0' } else { '1' }) + '"')
        if ($arm -ne 'warmup') { SetPose 0; Start-Sleep -Seconds $ArmLoadSec }
        Require (-not $p.HasExited) ('Game exited before ' + $arm)
        $stat = Fly $arm ($arm -ne 'warmup')
        $receipt.arms[$arm] = $stat
        Write-Host ("ARM " + $arm + " " + ($stat | ConvertTo-Json -Compress -Depth 5))
    }
    $receipt.buildingSets = @(Select-String -LiteralPath $log -Pattern 'Earth cached buildings: cell').Count
    $receipt.featureSets = @(Select-String -LiteralPath $log -Pattern 'Earth cached feature kind 0').Count
    $receipt.roads2Sets = @(Select-String -LiteralPath $log -Pattern 'Earth roads2: ').Count
    $receipt.errors = @(Select-String -LiteralPath $log -Pattern 'panicked|Validation Error' | ForEach-Object { $_.Line })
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
