<# EARTH-MATERIAL-GROUND A/B in ONE launch of a matched exe+dll pair (after Capture-EarthGround3.ps1): the photograph
   ground ("photo") against the material-first ground ("mat", WGR_EARTH_MATERIAL_GROUND=1) and the material ground with
   EARTH-HORIZON-TREES drawn ("trees"; built in every arm, drawn only in this one), switched per arm by triSetEnv, in
   the order photo mat trees trees mat photo per pose. Each arm gets a screenshot and its GPU totals (WGR_GPU_SPIKE_MS=0)
   and frame intervals; the main-thread worst frame of the Earth-look work rides along (WGR_EARTH_LOOK_TIMING=1).

   -Poses "name:x:z:agl:azimuth:pitch[:lat:lon],..." (local metres round the origin 6400, 6400; the height is ABOVE THE
   GROUND there, earthGroundHeight, so 2 m close-ups work anywhere).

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
    [string]$Poses = 'town50:6590:6140:50:16:-20,town5:6590:6100:5:16:-12',
    [int]$FirstLoadSec = 90,
    [int]$LoadSec = 40,
    [int]$WindowSec = 4,
    [int]$Hour = 12,
    [string]$Arms = 'photo,mat,trees',
    [string]$Tint = '0',
    [string]$FabBlob = '',  # a private, not yet packed earth_ground3_fab.bin (WGR_EARTH_FAB_BLOB); never the repository
    [switch]$Bs2Diagnosis   # the round-2 bs2 photo-arm diagnosis shots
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
    POSEIDON_EARTH_LIVE_WEATHER     = '0'
    WGR_GPU_SPIKE_MS                = '0'
    WGR_EARTH_LOOK_TIMING           = '1'
    WGR_EARTH_HORIZON_TREES         = '1'
    WGR_EARTH_HORIZON_TREES_DRAW    = '0'
    WGR_EARTH_MATERIAL_GROUND       = '1'   # (round 4: launched as the default ground, so the cold start is the material's)
    WGR_EARTH_MATERIAL_TINT         = $Tint
    WGR_EARTH_MATERIAL_PROFILE      = '0'
    OP_GROVE_GENERATE               = '0'
    POSEIDON_USER_DIR               = (Join-Path $out 'user')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
if ($FabBlob) { $settings['WGR_EARTH_FAB_BLOB'] = $FabBlob }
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
# (round 3: matnolay = the material ground without its scan layings, matcov = the cover read alone, the photograph
# shown -- the cost split, WGR_EARTH_MATERIAL_PROFILE 1 and 2)
$armSwitches = @{
    photo    = @{ M = '0'; T = '0'; P = '0' }
    mat      = @{ M = '1'; T = '0'; P = '0' }
    trees    = @{ M = '1'; T = '1'; P = '0' }
    all      = @{ M = '1'; T = '1'; P = '0' }
    matnolay = @{ M = '1'; T = '0'; P = '1' }
    matcov   = @{ M = '1'; T = '0'; P = '2' }
}
function SetArm([string]$arm)
{
    SetEnv ('WGR_EARTH_MATERIAL_GROUND=' + $armSwitches[$arm].M); SetEnv ('WGR_EARTH_HORIZON_TREES_DRAW=' + $armSwitches[$arm].T)
    SetEnv ('WGR_EARTH_MATERIAL_PROFILE=' + $armSwitches[$arm].P)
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
        # (round 4: the photograph is fetched only while something shows it; the photo arm's tiles are fetched
        # during the load, the material arms then read none of them)
        SetEnv 'WGR_EARTH_MATERIAL_TINT=1'
        Start-Sleep -Seconds ($(if ($firstPose -or $moved) { $FirstLoadSec } else { $LoadSec }))
        SetEnv ('WGR_EARTH_MATERIAL_TINT=' + $Tint)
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
            if (-not $shotDone[$arm] -and $arm -notlike 'mat?*') { Shot ($name + '-' + $arm); $shotDone[$arm] = $true }
            elseif ($arm -like 'mat?*') { }
            elseif ($arm -eq 'photo') { Shot ($name + '-photo-end') } # the photo arm again ~30 s later: a capture artefact or not
        }
        # the bs2 diagnosis (coordinator 2026-11-30: the photo arm's ground at 2 m was a dark void): the photo arm with
        # one suspect switched off at a time, each shot after 3 s
        if ($name -eq 'bs2' -and $Bs2Diagnosis)
        {
            SetArm 'photo'
            foreach ($d in @(@('nolawn', 'WGR_EARTH_LAWN=0', 'WGR_EARTH_LAWN='), @('noground2', 'WGR_EARTH_GROUND2=0', 'WGR_EARTH_GROUND2=1'),
                             @('nocoast', 'POSEIDON_EARTH_COAST=0', 'POSEIDON_EARTH_COAST=1')))
            {
                SetEnv $d[1]; Start-Sleep -Seconds 3; Shot ($name + '-photo-' + $d[0]); SetEnv $d[2]
            }
            Start-Sleep -Seconds 2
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
    $receipt.tileLines = @(Select-String -LiteralPath $log -Pattern 'Earth tiles: (first view|plan loaded)|Earth heights: every wanted' | ForEach-Object { $_.Line })
    $receipt.coverLines = @(Select-String -LiteralPath $log -Pattern 'Earth cover:' | Select-Object -Last 3 | ForEach-Object { $_.Line })
    $receipt.slowFrames = @(Select-String -LiteralPath $log -Pattern 'Wgpu slow frame' | ForEach-Object { $_.Line })
    Write-Host ("RUN lookMainMaxRun=" + $receipt.lookMainMaxRun + " samples=" + $allMain.Count)
    $receipt.groundWindowWaits = @(Select-String -LiteralPath $log -Pattern "opened late by 'Earth ground").Count
    $receipt.lookLines = @(Select-String -LiteralPath $log -Pattern 'Earth ground|panicked|Validation Error' | ForEach-Object { $_.Line })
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
