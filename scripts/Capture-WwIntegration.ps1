<# WW-INTEGRATION (2026-12-03): ONE launch, Braunschweig at 2 / 50 / 300 / 1500 m (satellite photo from above, POM at 2 m,
   road seating, towns), then the Harz forest under the canopy (3 shots moving ~50 m forward: the distant floor must not
   change as the camera approaches). Per pose the forest-shadow switches "on" (default) against "off"
   (WGR_EARTH_CANOPY_SHADE / GROUND_FAR_SHADOW / CANOPY_ALT = 0) by triSetEnv, each with its GPU median/p99.
   Run under scripts/with-game-lock.sh (exclusive: it times frames).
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
    [double]$HarzAgl = 3,
    [double]$HarzPitch = -2,
    [switch]$HarzOnly,
    [double]$HarzLatitude = 51.775,
    [double]$HarzLongitude = 10.61,
    [int]$FirstLoadSec = 90,
    [int]$LoadSec = 40,
    [int]$WindowSec = 4,
    [int]$Hour = 12,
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
if ($skewSec -gt 900) { Write-Host "NOTE exe and dll $skewSec s apart (same worktree build, dll relinked by a second build pass)" }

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
    POSEIDON_EARTH_BUILDINGS        = '1'
    POSEIDON_EARTH_FEATURES         = '1'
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
    $first = @('x','6590','6100','2','16','-12')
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
    $here = ([string]$Latitude) + ':' + ([string]$Longitude)
    $offSw = @('WGR_EARTH_CANOPY_SHADE', 'WGR_EARTH_GROUND_FAR_SHADOW', 'WGR_EARTH_CANOPY_ALT')
    function SetForest([string]$v) { foreach ($k in $offSw) { SetEnv ($k + '=' + $v) } }
    function GoTo($x, $z, $alt, $az, $pitch)
    {
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + ([double]$alt + 400) + ' ' + $az + ' ' + $pitch + '"')
        $gh = $null
        for ($try = 0; $try -lt 60 -and $null -eq $gh; $try++)
        {
            $r = Eval ('earthGroundHeight [' + $x + ',' + $z + ']')
            if ($r -match '(-?[0-9.]+)') { $gh = [double]$Matches[1] } else { Start-Sleep -Seconds 1 }
        }
        Require ($null -ne $gh) 'no ground height'
        Exec ('triFreeFlyPose "' + $x + ' ' + $z + ' ' + ($gh + [double]$alt) + ' ' + $az + ' ' + $pitch + '"')
        return $gh
    }
    $first = $true
    foreach ($spec in $(if ($HarzOnly) { @('bs50:6590:6140:50:16:-20') } else { @('bs2:6590:6100:2:16:-12', 'bs50:6590:6140:50:16:-20', 'bs300:6590:6140:300:16:-25', 'bs1500:6590:6140:1500:16:-35') }))
    {
        $q = $spec.Split(':'); $name = $q[0]
        $gh = GoTo $q[1] $q[2] $q[3] $q[4] $q[5]
        Write-Host ("POSE " + $name + " ground=" + $gh)
        Start-Sleep -Seconds ($(if ($first) { $FirstLoadSec } else { $LoadSec }))
        $first = $false
        Require (-not $p.HasExited) ('Game exited at ' + $name)
        $w = Window $WindowSec
        Shot $name
        $receipt.poses += [ordered]@{ name = $name; gpuMedian = (Median $w.gpu); gpuP99 = (P99 $w.gpu); frames = $w.gpu.Count }
        Write-Host ("GPU " + $name + " median=" + (Median $w.gpu) + " frames=" + $w.gpu.Count)
    }
    # the Harz forest: relocate from 500 m, then down under the crowns
    $r = Eval ('triEarthLocation [' + $HarzLatitude + ',' + $HarzLongitude + ',500]')
    Write-Host ("RELOCATE " + $r)
    Require ($r -notmatch 'FAIL') ('triEarthLocation: ' + $r)
    Start-Sleep -Seconds 5
    $z0 = 6400
    foreach ($step in 0, 1, 2)
    {
        $z = $z0 + 50 * $step
        $gh = GoTo 6400 $z $HarzAgl 0 $HarzPitch
        Write-Host ("POSE harz" + $step + " z=" + $z + " ground=" + $gh)
        Start-Sleep -Seconds ($(if ($step -eq 0) { $FirstLoadSec } else { 25 }))
        Require (-not $p.HasExited) 'Game exited in the Harz'
        SetForest '1'; Start-Sleep -Seconds 2
        $w = Window $WindowSec
        Shot ('harz' + $step + '-on')
        $on = [ordered]@{ name = 'harz' + $step + '-on'; gpuMedian = (Median $w.gpu); gpuP99 = (P99 $w.gpu); frames = $w.gpu.Count }
        SetForest '0'; Start-Sleep -Seconds 2
        $w = Window $WindowSec
        Shot ('harz' + $step + '-off')
        $off = [ordered]@{ name = 'harz' + $step + '-off'; gpuMedian = (Median $w.gpu); gpuP99 = (P99 $w.gpu); frames = $w.gpu.Count }
        SetForest '1'
        $receipt.poses += $on; $receipt.poses += $off
        Write-Host ("GPU harz" + $step + " on=" + $on.gpuMedian + " off=" + $off.gpuMedian)
    }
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

