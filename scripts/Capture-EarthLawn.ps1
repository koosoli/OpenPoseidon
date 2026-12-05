<# EARTH-GROUND-POM v2, EARTH-LAWN and the Earth grass in ONE launch of a matched exe+dll pair (after
   Capture-EarthGround3.ps1). Timed arms, switched per arm by triSetEnv, in the order a b c d d c b a per pose:
     old     the 2026-11-21 ground relief (WGR_EARTH_GROUND_POM_V2=0), no lawn, grass on
     pom     the 2026-11-29 relief (V2=1), no lawn, grass on
     lawn    V2 relief + the parallax grass layer on the Earth ground (WGR_EARTH_LAWN=1), grass on
     nograss V2 relief, no lawn, no blades (WGR_GRASS=0): pom - nograss is the blades' cost
   then two untimed shots: dbgold / dbg, the relief's debug view (WGR_EARTH_POM_DEBUG=1: red the march's shift,
   10 cm = full; green its self-shadow; blue where it ran) for the old and the new relief.
   Each timed arm gets a screenshot and its GPU totals (WGR_GPU_SPIKE_MS=0).

   -Poses "name:x:z:agl:azimuth:pitch[:lat:lon],..." (local metres round the origin 6400, 6400; the height is ABOVE THE
   GROUND there, earthGroundHeight, so 2 m close-ups work anywhere).

   Run under scripts/with-game-lock.sh (exclusive: it times frames). -CacheDirectory is a prepared Earth cache that is
   not the owner's. %LOCALAPPDATA% is redirected under -OutDirectory: the run writes nothing of the owner's.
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
    [string]$Poses = 'town50:6590:6140:50:16:-20,town5:6590:6100:5:16:-12',
    [int]$FirstLoadSec = 90,
    [int]$LoadSec = 40,
    [int]$WindowSec = 4,
    [int]$Hour = 12,
    [string]$Arms = 'old,pom,lawn,nograss',
    [string]$ShotArms = 'dbgold,dbg'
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
    WGR_GRASS                       = '1'
    WGR_EARTH_GROUND_POM_V2         = '1'
    WGR_EARTH_LAWN                  = '0'
    WGR_EARTH_POM_DEBUG             = '0'
    WGR_GPU_SPIKE_MS                = '0'
    WGR_EARTH_GROUND2               = '1'
    WGR_EARTH_LOOK_TIMING           = '1'
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
    LOCALAPPDATA                    = (Join-Path $OutDirectory 'localappdata')
    WGR_LAWN_CACHE_DIR              = (Join-Path $OutDirectory 'lawn-cache')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
$null = New-Item -ItemType Directory -Force -Path $env:LOCALAPPDATA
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
    old     = @{ V2 = '0'; Lawn = '0'; Grass = '1'; Dbg = '0' }
    pom     = @{ V2 = '1'; Lawn = '0'; Grass = '1'; Dbg = '0' }
    lawn    = @{ V2 = '1'; Lawn = '1'; Grass = '1'; Dbg = '0' }
    nograss = @{ V2 = '1'; Lawn = '0'; Grass = '0'; Dbg = '0' }
    dbgold  = @{ V2 = '0'; Lawn = '0'; Grass = '1'; Dbg = '1' }
    dbg     = @{ V2 = '1'; Lawn = '0'; Grass = '1'; Dbg = '1' }
    all     = @{ V2 = '1'; Lawn = '1'; Grass = '1'; Dbg = '0' }
}
function SetArm([string]$arm)
{
    $s = $armSwitches[$arm]
    SetEnv ('WGR_EARTH_GROUND_POM_V2=' + $s.V2); SetEnv ('WGR_EARTH_LAWN=' + $s.Lawn)
    SetEnv ('WGR_GRASS=' + $s.Grass); SetEnv ('WGR_EARTH_POM_DEBUG=' + $s.Dbg)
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
              '--test-world-freefly', $first[1], $first[2], ([string]([double]$first[3] + 400)), $first[4], $first[5],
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
        # everything on while it loads, so each arm's data is built (the ribbons, the lane graph, the class tile)
        SetArm 'all'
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
        foreach ($arm in @($ShotArms.Split(',') | Where-Object { $_ }))
        {
            SetArm $arm
            Start-Sleep -Seconds 2
            Shot ($name + '-' + $arm)
        }
        $entry = [ordered]@{ name = $name; x = [double]$x; z = [double]$z; alt = [double]$alt; ground = $gh; azimuth = [double]$az; pitch = [double]$pitch; arms = [ordered]@{} }
        foreach ($a in $armList)
        {
            $entry.arms[$a] = [ordered]@{ gpuMedian = (Median $win[$a].gpu); gpuP99 = (P99 $win[$a].gpu); frameMedian = (Median $win[$a].dt)
                frameMax = (Max $win[$a].dt); lookMainMax = (Max $win[$a].main); frames = $win[$a].gpu.Count }
        }
        $receipt.poses += $entry
        Write-Host ("POSE " + ($entry | ConvertTo-Json -Compress -Depth 5))
    }
    # the new main-thread work over the WHOLE run (road rebuilds and uploads included), and any producer-window wait
    $allMain = @(); foreach ($l in (StderrLines)) { if ($l -match '^EARTH_LOOK main_max=([0-9.]+)') { $allMain += [double]$Matches[1] } }
    $receipt.lookMainMaxRun = (Max $allMain); $receipt.lookMainSamples = $allMain.Count
    $receipt.roads2WindowWaits = @(Select-String -LiteralPath $log -Pattern "opened late by 'Earth roads2").Count
    $receipt.slowFrames = @(Select-String -LiteralPath $log -Pattern 'Wgpu slow frame' | ForEach-Object { $_.Line })
    Write-Host ("RUN lookMainMaxRun=" + $receipt.lookMainMaxRun + " samples=" + $allMain.Count + " roads2WindowWaits=" + $receipt.roads2WindowWaits)
    $receipt.groundWindowWaits = @(Select-String -LiteralPath $log -Pattern "opened late by 'Earth ground").Count
    $receipt.lookLines = @(Select-String -LiteralPath $log -Pattern 'Earth ground|Earth grass|Wgpu lawn|Wgpu grass|panicked|Validation Error' | ForEach-Object { $_.Line })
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
