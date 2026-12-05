<# OFP-SNOW-EARTH / OFP-GROUND-EARTH A/B in ONE launch (after Capture-EarthGround3.ps1): the island ground before
   ("old": WGR_OFP_SNOW_EARTH=0, WGR_OFP_GROUND_EARTH=0) against the Whole World's rules on it ("new": both 1),
   switched per arm by triSetEnv (TerrainWgpu reads both every frame), in the order old new new old per pose.
   Each arm gets a screenshot and its GPU frame totals (WGR_GPU_SPIKE_MS=0, median of the two windows).

   Everon (dev-missions/ofp-ground-earth.eden, 17:30, low sun in the west), windowed 1280x720 under the --dev harness.
   -Poses "name:x:z:agl:azimuth:pitch[:snow metres],..."; x = 'shore' finds the coast west of z (terrain under 1.5 m).
   A pose with a snow depth deposits that much lying snow first (dev_snow), so it comes last.
   -Mod: the dist pack(s) to load over the game folder's (the new grass_dry set lives in @OP_VisualUpgrade).
   Nothing is written into the game folder or the owner's settings (private POSEIDON_USER_DIR, Grove cache read-only).

     LOCK_KIND=exclusive LOCK_OWNER=ofp-ground-earth bash scripts/with-game-lock.sh powershell -File
       scripts/Capture-OfpGroundEarth.ps1 -ExePath dist\x64-win-rwdi\OpenPoseidon.exe -Run ab -OutDirectory D:\...
#>
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$Run,
    [Parameter(Mandatory)][string]$OutDirectory,
    [string]$GroveCache = '',
    [string[]]$Mod = @(),
    [string]$Poses = 'forest_near:5120:4300:2:262:-25,forest_mid:5120:4300:5:82:-12,meadow_near:3500:4000:3:82:-25,meadow_mid:3500:4000:30:262:-12,shore:shore:4000:4:270:-18,rock_near:8125:2725:3:82:-25,rock_mid:8125:2725:15:262:-8,winter:8125:2725:30:180:-14:0.05',
    [int]$FirstLoadSec = 60,
    [int]$LoadSec = 14,
    [int]$WindowSec = 4,
    [string]$Arms = 'old,new'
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
$mission = Join-Path $repo 'dev-missions/ofp-ground-earth.eden'

$settings = @{
    WGR_GPU_SPIKE_MS     = '0'
    WGR_OFP_SNOW_EARTH   = '1'
    WGR_OFP_GROUND_EARTH = '1'
    OP_GROVE_GENERATE    = '0'
    POSEIDON_USER_DIR    = (Join-Path $out 'user')
}
if ($GroveCache) { $settings['OP_GROVE_CACHE'] = $GroveCache }
$saved = @{}
foreach ($k in $settings.Keys) { $saved[$k] = [Environment]::GetEnvironmentVariable($k, 'Process'); [Environment]::SetEnvironmentVariable($k, $settings[$k], 'Process') }
$null = New-Item -ItemType Directory -Force -Path $env:POSEIDON_USER_DIR
[IO.File]::WriteAllText((Join-Path $env:POSEIDON_USER_DIR 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")

$receipt = [ordered]@{ run = $Run; exe = $exe.FullName; exeTime = $exe.LastWriteTime.ToString('s'); dllTime = $dll.LastWriteTime.ToString('s')
    head = (& git -C $repo rev-parse HEAD); dirty = @(& git -C $repo status --porcelain -uno); mods = $Mod; poses = @(); shots = @(); passed = $false }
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
$armSwitches = @{ old = '0'; new = '1' }
function SetArm([string]$arm) { $v = $armSwitches[$arm]; SetEnv ('WGR_OFP_SNOW_EARTH=' + $v); SetEnv ('WGR_OFP_GROUND_EARTH=' + $v) }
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
    $ms = @(); $ter = @()
    for ($i = $n0; $i -lt $lines.Count; $i++)
    {
        if ($lines[$i] -match '^GPU_SPIKE t=([0-9.]+) total=([0-9.]+)')
        {
            $ms += [double]$Matches[2]
            # the main-view terrain (Region TerrainPrepass 31 + TerrainColor 32), when among the eight largest
            $t = 0.0
            foreach ($r in @(' 31=([0-9.]+)', ' 32=([0-9.]+)')) { if ($lines[$i] -match $r) { $t += [double]$Matches[1] } }
            $ter += $t
        }
    }
    return @{ gpu = $ms; terrain = $ter }
}
function Median($xs) { if (-not $xs -or $xs.Count -eq 0) { return $null }; $s = @($xs | Sort-Object); return $s[[int][Math]::Floor(($s.Count - 1) / 2)] }
function Shot([string]$name)
{
    $shot = Join-Path $out ($name + '.png')
    $null = Send @{cmd = 'screenshot'; path = $shot }; Start-Sleep -Milliseconds 700
    $receipt.shots += $shot
    Write-Host ("SHOT " + $shot)
}
function Height([double]$x, [double]$z)
{
    $r = Eval ('triTerrainHeight [' + $x + ',' + $z + ']')
    Require ($r -match '(-?[0-9.]+)') ('triTerrainHeight: ' + $r)
    return [double]$Matches[1]
}
try
{
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0); $listener.Start(); $port = $listener.LocalEndpoint.Port; $listener.Stop()
    $argv = @('--render=wgpu', '--window', '--dev', '--width', '1280', '--height', '720',
              '--harness', "$port", '--test-mission', ('"' + $mission + '"'),
              '--test-world-freefly', '4700', '3700', '400', '262', '-10', '--log-file', ('"' + $log + '"'))
    foreach ($m in $Mod) { $argv += @('--mod', ('"' + $m + '"')) }
    $receipt.argv = $argv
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
    Exec 'player allowDamage false;0 setRain 0;0 setOvercast 0;0 setFog 0;player setPos [4700, 3700, 0]'
    $firstPose = $true
    foreach ($spec in $Poses.Split(','))
    {
        $parts = $spec.Split(':')
        $name, $x, $z, $alt, $az, $pitch = $parts[0..5]
        if ($x -eq 'shore')
        {
            # walk west from the meadow until the ground is under 1.5 m, then step 30 m back inland
            $sx = 3500.0
            while ($sx -gt 0 -and (Height $sx ([double]$z)) -gt 1.5) { $sx -= 20.0 }
            Require ($sx -gt 0) 'no coast west of the meadow'
            $x = [string]($sx + 30.0)
        }
        if ($parts.Count -ge 7)
        {
            Send @{cmd = 'dev_snow'; action = 'enable' } | Out-Null
            Send @{cmd = 'dev_snow'; action = 'still' } | Out-Null
            Send @{cmd = 'dev_snow'; action = 'deposit'; metres = [double]$parts[6] } | Out-Null
        }
        $gh = Height ([double]$x) ([double]$z)
        $absAlt = $gh + [double]$alt
        Write-Host ("POSE " + $name + " x=" + $x + " ground=" + $gh + " camera=" + $absAlt)
        Exec ('triFreeFlyPose "[' + $x + ',' + $z + ',' + $absAlt + '] az ' + $az + ' el ' + $pitch + '"')
        SetArm 'new'
        Start-Sleep -Seconds ($(if ($firstPose) { $FirstLoadSec } else { $LoadSec }))
        $firstPose = $false
        Require (-not $p.HasExited) ('Game exited at pose ' + $name)
        $win = @{}; foreach ($a in $armSwitches.Keys) { $win[$a] = @{ gpu = @(); terrain = @() } }
        $shotDone = @{}
        $armList = @($Arms.Split(','))
        $order = $armList + @($armList[($armList.Count - 1)..0])
        foreach ($arm in $order)
        {
            SetArm $arm
            Start-Sleep -Seconds 2
            $w = Window $WindowSec
            $win[$arm].gpu += $w.gpu; $win[$arm].terrain += $w.terrain
            if (-not $shotDone[$arm]) { Shot ($name + '-' + $arm); $shotDone[$arm] = $true }
        }
        $entry = [ordered]@{ name = $name; x = [double]$x; z = [double]$z; alt = [double]$alt; ground = $gh; azimuth = [double]$az; pitch = [double]$pitch; arms = [ordered]@{} }
        foreach ($a in $armList) { $entry.arms[$a] = [ordered]@{ gpuMedian = (Median $win[$a].gpu); terrainMedian = (Median $win[$a].terrain); frames = $win[$a].gpu.Count } }
        $receipt.poses += $entry
        Write-Host ("POSE " + ($entry | ConvertTo-Json -Compress -Depth 5))
    }
    $receipt.lines = @(Select-String -LiteralPath $log -Pattern 'Ground PBR|panicked|Validation Error|shader' | Select-Object -First 40 | ForEach-Object { $_.Line })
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
