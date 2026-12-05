<# EARTH-LOOK A/B in ONE launch of a matched exe+dll pair (after scripts/Capture-EarthCoast.ps1): EARTH-ROADS2,
   EARTH-GROUND2 and EARTH-TRAFFIC are armed at start (set to 0) and switched per arm by triSetEnv. Per pose the arms
   base / roads2 / ground2 / traffic / all run in the order b r g t a a t g r b, so drift in the scene does not land on
   one arm; each arm gets a screenshot, its GPU totals (WGR_GPU_SPIKE_MS=0), its frame intervals and the worst frame of
   the new main-thread work (WGR_EARTH_LOOK_TIMING=1, "EARTH_LOOK main_max=" on stderr).

   -Poses "name:x:z:alt:azimuth:pitch[:lat:lon],..." (local metres round the origin 6400, 6400; altitude absolute).
   -NightPose: after the poses, the last pose at night (skipTime), traffic off and on (shots only).
   EARTH-SNOW / EARTH-BAYS (SmartImposter PR 13-15 port): arms snow (WGR_EARTH_SNOW), bays (WGR_EARTH_BAYS) and si (both);
   snowold is snow with the weather cover maps drawn every frame (WGR_WEATHER_COVER_REUSE=0, PERF-EARTH-SNOW);
   -SkipHours moves the clock after start (6096: 11 May -> 20 January, --test-world-hour fixes the date), -Overcast sets
   the sky (0 clear; 0.5-0.7 broken cumulus, clouds in each other's shadow).

   Run under scripts/with-game-lock.sh (exclusive: it times frames). -CacheDirectory is a prepared Earth cache that is
   not the owner's.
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
    [string]$Poses = 'bs550:6400:6400:550:30:-35,bs50:6590:6140:125:16:-20,bs5:6590:6100:84:16:-12,philly50:6505:6070:65:9:-18:39.9526:-75.1652',
    [int]$FirstLoadSec = 90,
    [int]$LoadSec = 40,
    [int]$WindowSec = 4,
    [int]$Hour = 12,
    [int]$NightSkip = 11,
    [string]$Arms = 'base,roads2,ground2,traffic,all',
    [int]$SkipHours = 0,
    [double]$Overcast = 0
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
    WGR_GPU_SPIKE_MS                = '0'
    WGR_EARTH_ROADS2                = '0'
    WGR_EARTH_GROUND2               = '0'
    WGR_EARTH_TRAFFIC               = '0'
    WGR_EARTH_SNOW                  = '0'
    WGR_EARTH_BAYS                  = '0'
    WGR_EARTH_LOOK_TIMING           = '1'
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
$armSwitches = @{
    base    = @{ R = '0'; G = '0'; T = '0'; S = '0'; B = '0' }
    roads2  = @{ R = '1'; G = '0'; T = '0'; S = '0'; B = '0' }
    ground2 = @{ R = '0'; G = '1'; T = '0'; S = '0'; B = '0' }
    traffic = @{ R = '0'; G = '0'; T = '1'; S = '0'; B = '0' }
    all     = @{ R = '1'; G = '1'; T = '1'; S = '0'; B = '0' }
    snow    = @{ R = '0'; G = '0'; T = '0'; S = '1'; B = '0' }
    snowold = @{ R = '0'; G = '0'; T = '0'; S = '1'; B = '0'; W = '0' }
    bays    = @{ R = '0'; G = '0'; T = '0'; S = '0'; B = '1' }
    si      = @{ R = '0'; G = '0'; T = '0'; S = '1'; B = '1' }
    load    = @{ R = '1'; G = '1'; T = '1'; S = '1'; B = '1' }
}
function SetArm([string]$arm)
{
    $s = $armSwitches[$arm]
    SetEnv ('WGR_EARTH_ROADS2=' + $s.R); SetEnv ('WGR_EARTH_GROUND2=' + $s.G); SetEnv ('WGR_EARTH_TRAFFIC=' + $s.T)
    SetEnv ('WGR_EARTH_SNOW=' + $s.S); SetEnv ('WGR_EARTH_BAYS=' + $s.B)
    # PERF-EARTH-SNOW: arm snowold draws the weather cover maps every frame, as before the reuse (WGR_WEATHER_COVER_REUSE)
    SetEnv ('WGR_WEATHER_COVER_REUSE=' + $(if ($s.W) { $s.W } else { '1' }))
}
function StderrLines()
{
    if (-not (Test-Path $stderr)) { return @() }
    $fs = [IO.FileStream]::new($stderr, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::ReadWrite)
    try { $text = [IO.StreamReader]::new($fs).ReadToEnd() } finally { $fs.Dispose() }
    return @($text -split "`r?`n")
}
function Window([int]$seconds)
{
    $n0 = (StderrLines).Count
    Start-Sleep -Seconds $seconds
    $lines = StderrLines
    $ms = @(); $dt = @(); $main = @(); $last = $null
    for ($i = $n0; $i -lt $lines.Count; $i++)
    {
        if ($lines[$i] -match '^GPU_SPIKE t=([0-9.]+) total=([0-9.]+)')
        {
            $ms += [double]$Matches[2]
            $t = [double]$Matches[1]
            if ($null -ne $last) { $dt += ($t - $last) }
            $last = $t
        }
        elseif ($lines[$i] -match '^EARTH_LOOK main_max=([0-9.]+)') { $main += [double]$Matches[1] }
    }
    return @{ gpu = $ms; dt = $dt; main = $main }
}
function Median($xs) { if (-not $xs -or $xs.Count -eq 0) { return $null }; $s = @($xs | Sort-Object); return $s[[int][Math]::Floor(($s.Count - 1) / 2)] }
function P99($xs) { if (-not $xs -or $xs.Count -eq 0) { return $null }; $s = @($xs | Sort-Object); return $s[[int][Math]::Floor(0.99 * ($s.Count - 1))] }
function Max($xs) { if (-not $xs -or $xs.Count -eq 0) { return $null }; return ($xs | Measure-Object -Maximum).Maximum }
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
              '--test-world-freefly', $first[1], $first[2], $first[3], $first[4], $first[5],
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
    Exec ('player allowDamage false;0 setRain 0;0 setOvercast ' + [string]$Overcast + ';0 setFog 0')
    if ($SkipHours -gt 0) { Exec ('skipTime ' + $SkipHours); Start-Sleep -Seconds 3 }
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
        }
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + $alt + ' ' + $az + ' ' + $pitch + '"')
        # everything on while it loads, so each arm's data is built (the ribbons, the lane graph, the class tile)
        SetArm 'load'
        Start-Sleep -Seconds ($(if ($firstPose -or $moved) { $FirstLoadSec } else { $LoadSec }))
        $firstPose = $false
        $lastSpec = $parts
        Require (-not $p.HasExited) ('Game exited at pose ' + $name)
        $win = @{}
        foreach ($a in $armSwitches.Keys) { $win[$a] = @{ gpu = @(); dt = @(); main = @() } }
        $shotDone = @{}
        $armList = @($Arms.Split(','))
        $order = $armList + @($armList[($armList.Count - 1)..0])
        foreach ($arm in $order)
        {
            SetArm $arm
            Start-Sleep -Seconds 2
            $w = Window $WindowSec
            $win[$arm].gpu += $w.gpu; $win[$arm].dt += $w.dt; $win[$arm].main += $w.main
            if (-not $shotDone[$arm]) { Shot ($name + '-' + $arm); $shotDone[$arm] = $true }
        }
        $entry = [ordered]@{ name = $name; x = [double]$x; z = [double]$z; alt = [double]$alt; azimuth = [double]$az; pitch = [double]$pitch; arms = [ordered]@{} }
        foreach ($a in $armList)
        {
            $entry.arms[$a] = [ordered]@{ gpuMedian = (Median $win[$a].gpu); gpuP99 = (P99 $win[$a].gpu); frameMedian = (Median $win[$a].dt)
                frameMax = (Max $win[$a].dt); lookMainMax = (Max $win[$a].main); frames = $win[$a].gpu.Count }
        }
        $receipt.poses += $entry
        Write-Host ("POSE " + ($entry | ConvertTo-Json -Compress -Depth 5))
    }
    if ($NightSkip -gt 0 -and $lastSpec)
    {
        Exec ('skipTime ' + $NightSkip)
        Start-Sleep -Seconds 8
        SetArm 'roads2'; Start-Sleep -Seconds 3; Shot ($lastSpec[0] + '-night-roads2')
        SetArm 'all'; Start-Sleep -Seconds 3; Shot ($lastSpec[0] + '-night-all')
    }
    # the new main-thread work over the WHOLE run (road rebuilds and uploads included), and any producer-window wait
    $allMain = @(); foreach ($l in (StderrLines)) { if ($l -match '^EARTH_LOOK main_max=([0-9.]+)') { $allMain += [double]$Matches[1] } }
    $receipt.lookMainMaxRun = (Max $allMain); $receipt.lookMainSamples = $allMain.Count
    $receipt.roads2WindowWaits = @(Select-String -LiteralPath $log -Pattern "opened late by 'Earth roads2").Count
    $receipt.slowFrames = @(Select-String -LiteralPath $log -Pattern 'Wgpu slow frame' | ForEach-Object { $_.Line })
    Write-Host ("RUN lookMainMaxRun=" + $receipt.lookMainMaxRun + " samples=" + $allMain.Count + " roads2WindowWaits=" + $receipt.roads2WindowWaits)
    $receipt.lookLines = @(Select-String -LiteralPath $log -Pattern 'Earth roads2|Earth traffic|Earth ground|Earth snow|Earth bays|Earth detail trees|panicked|Validation Error' | ForEach-Object { $_.Line })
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
