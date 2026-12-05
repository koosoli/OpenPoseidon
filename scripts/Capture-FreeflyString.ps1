# Reproduce a pasted free-fly readout: load its world, set its date, time and weather, put the camera at its pose,
# take one screenshot. The readout is the Game tab's freefly line (engine/Poseidon/Dev/Debug/FreeflyPoseString.hpp):
#   new  freefly Everon(eden) [5018.82, 12033.21, 49.45] az 254.7 el -74.5 | 1985-06-12 14:30
#            | overcast 0.30 fog 0.10 rain 0.00 | type native | 1cb4ca5
#   old  freefly [5018.82, 12033.21, 49.45]  az 254.7  el -74.5  (active)
# An old line carries no world: -World (a CfgWorlds class, default eden) and -Hour fill in. Anything the line carries
# wins over the defaults. Windowed 1280x720; nothing is written into the game folder.
#
#   powershell -File scripts\Capture-FreeflyString.ps1 -Pose '<line>' -ParseOnly          # just show what it read
#   LOCK_KIND=shared LOCK_OWNER=freefly-repro bash scripts/with-game-lock.sh powershell -File scripts\Capture-FreeflyString.ps1 -Pose '<line>' -Tag x
#
# World types: native (a generated mission folder `repro.<class>`), testworld <file> (Arma 3 and co.: --test-world
# on devtest.abel; the .wrp is found under packages\*-compat\world or given with -TestWorld; mod from the line or
# -Mod), earth (handed to Capture-EarthPose.ps1 at the line's latitude/longitude). Rain has no launch lever: the
# mission's overcast drives it.
param([Parameter(Mandatory)][string]$Pose, [string]$Tag = 'freefly-repro', [string]$Exe = '',
      [string]$World = 'eden', [double]$Hour = -1, [string]$TestWorld = '', [string]$Mod = '',
      [int]$Wait = 90, [int]$TimeoutSec = 300, [switch]$ShowPanel, [string]$Cfg = '', [string]$CfgPatch = '', [switch]$ParseOnly, [switch]$InProcess, [string]$Set = '',
      [string]$Out = 'D:\OpenPoseidonAssets\captures\freefly-repro',
      [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture

function ConvertFrom-FreeflyString([string]$Text) {
    # Mirrors ParseFreeflyPoseString: the pose is read from the brackets on, so digits in a world name are harmless.
    $open = $Text.IndexOf('[')
    $close = if ($open -ge 0) { $Text.IndexOf(']', $open) } else { -1 }
    if ($close -lt 0) { throw "No [x, z, altitude] in '$Text'" }
    $num = '[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?'
    $xyz = [regex]::Matches($Text.Substring($open + 1, $close - $open - 1), $num)
    if ($xyz.Count -lt 3) { throw "Need three numbers in the brackets of '$Text'" }
    $rest = $Text.Substring($close + 1)
    $sections = $rest -split '\|'
    $az = [regex]::Match($sections[0], "(?<![A-Za-z])az\s+($num)")
    $el = [regex]::Match($sections[0], "(?<![A-Za-z])el\s+($num)")
    if (!$az.Success -or !$el.Success) { throw "No az/el after the brackets in '$Text'" }
    $r = [ordered]@{
        label = 'freefly'; world = ''; worldClass = ''
        x = [double]::Parse($xyz[0].Value, $inv); z = [double]::Parse($xyz[1].Value, $inv)
        altitude = [double]::Parse($xyz[2].Value, $inv)
        azimuth = [double]::Parse($az.Groups[1].Value, $inv); elevation = [double]::Parse($el.Groups[1].Value, $inv)
        hasDate = $false; year = 0; month = 0; day = 0; hour = 0; minute = 0
        hasGeo = $false; latitude = 0.0; longitude = 0.0
        hasWeather = $false; overcast = 0.0; fog = 0.0; rain = 0.0
        worldType = ''; mod = ''; build = ''
    }
    $head = $Text.Substring(0, $open).Trim()
    if ($head) {
        $parts = $head -split '\s+', 2
        $r.label = $parts[0]
        $w = if ($parts.Count -gt 1) { $parts[1].Trim() } else { '' }
        $m = [regex]::Match($w, '^(.*)\(([^()]*)\)$')
        if ($m.Success) { $r.world = $m.Groups[1].Value.Trim(); $r.worldClass = $m.Groups[2].Value.Trim() } else { $r.world = $w }
        if (!$r.worldClass) { $r.worldClass = $r.world }
        if (!$r.world) { $r.world = $r.worldClass }
    }
    foreach ($s in ($sections | Select-Object -Skip 1)) {
        $s = $s.Trim()
        if (!$s) { continue }
        $d = [regex]::Match($s, '^(\d+)-(\d+)-(\d+)\s+(\d+):(\d+)')
        $lat = [regex]::Match($s, "(?<![A-Za-z])lat\s+($num)"); $lon = [regex]::Match($s, "(?<![A-Za-z])lon\s+($num)")
        $oc = [regex]::Match($s, "(?<![A-Za-z])overcast\s+($num)")
        if ($d.Success) {
            $r.hasDate = $true; $r.year = [int]$d.Groups[1].Value; $r.month = [int]$d.Groups[2].Value
            $r.day = [int]$d.Groups[3].Value; $r.hour = [int]$d.Groups[4].Value; $r.minute = [int]$d.Groups[5].Value
        } elseif ($lat.Success -and $lon.Success) {
            $r.hasGeo = $true; $r.latitude = [double]::Parse($lat.Groups[1].Value, $inv); $r.longitude = [double]::Parse($lon.Groups[1].Value, $inv)
        } elseif ($oc.Success) {
            $r.hasWeather = $true; $r.overcast = [double]::Parse($oc.Groups[1].Value, $inv)
            $f = [regex]::Match($s, "(?<![A-Za-z])fog\s+($num)"); if ($f.Success) { $r.fog = [double]::Parse($f.Groups[1].Value, $inv) }
            $rn = [regex]::Match($s, "(?<![A-Za-z])rain\s+($num)"); if ($rn.Success) { $r.rain = [double]::Parse($rn.Groups[1].Value, $inv) }
        } elseif ($s.StartsWith('type ')) { $r.worldType = $s.Substring(5).Trim() }
        elseif ($s.StartsWith('mod ')) { $r.mod = $s.Substring(4).Trim() }
        elseif ($s.StartsWith('build ')) { $r.build = $s.Substring(6).Trim() }
        elseif ($s -match '^[0-9a-fA-F]{7,40}$') { $r.build = $s }
    }
    [pscustomobject]$r
}

$p = ConvertFrom-FreeflyString $Pose
if ($ParseOnly) { $p | ConvertTo-Json; return }
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }

$root = Split-Path $PSScriptRoot -Parent
if (!$Exe) { $Exe = Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$f = { param($v) ([double]$v).ToString('0.######', $inv) }
$worldClass = if ($p.worldClass) { $p.worldClass } else { $World }
$type = if ($p.worldType) { $p.worldType } elseif ($p.hasGeo) { 'earth' } else { 'native' }
$hourOfDay = if ($p.hasDate) { [math]::Min(23.99, $p.hour + $p.minute / 60.0) } else { $Hour }
$setList = @($Set -split ';' | Where-Object { $_ })
if ($p.hasDate) { $setList += ('POSEIDON_TEST_DATE={0:D4}-{1:D2}-{2:D2}' -f $p.year, $p.month, $p.day) }
if ($p.hasWeather) { $setList += @(('POSEIDON_TEST_OVERCAST=' + (& $f $p.overcast)), ('POSEIDON_TEST_FOG=' + (& $f $p.fog))) }
if ($p.build) {
    $head = (& git -C $root rev-parse --short=7 HEAD)
    if (!$head.StartsWith($p.build) -and !$p.build.StartsWith($head)) { Write-Warning "The line was copied from build $($p.build); this checkout is $head." }
}

if ($type -eq 'earth') {
    $earth = @('-File', (Join-Path $PSScriptRoot 'Capture-EarthPose.ps1'), '-Tag', $Tag, '-Lat', (& $f $p.latitude),
               '-Lon', (& $f $p.longitude), '-Alt', (& $f $p.altitude), '-Azimuth', (& $f $p.azimuth),
               '-Pitch', (& $f $p.elevation), '-Wait', "$Wait")
    if ($setList) { $earth += @('-Set', ($setList -join ';')) }
    if ($Exe) { $earth += @('-Exe', $Exe) }
    if ($p.hasDate) { Write-Warning 'Earth: Capture-EarthPose.ps1 keeps its own hour; the date/time of the line is not applied.' }
    & powershell -NoProfile @earth
    return
}

$outDir = Join-Path $Out $Tag
if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
$user = Join-Path $outDir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=4;`ndlssMode=-1;`nvsync=0;`n")
# -Cfg <graphics.cfg>: start from a COPY of the owner's settings (read only) so a look report is reproduced under the
# settings it was seen with; -CfgPatch 'dlssMode=-1;vsync=0' then overrides single keys in the copy.
if ($Cfg) {
    # a DIRECTORY (the owner's %APPDATA%\CWR) seeds the whole private user dir: every .cfg/.json, not only graphics.cfg
    if (Test-Path $Cfg -PathType Container) {
        Get-ChildItem $Cfg -File | Where-Object { $_.Extension -in '.cfg','.json','.ini' } | Copy-Item -Destination $user
        $Cfg = Join-Path $Cfg 'graphics.cfg'
    }
    $cfgText = Get-Content -Raw $Cfg
    foreach ($kv in ($CfgPatch -split ';' | Where-Object { $_ })) {
        $k, $v = $kv -split '=', 2
        if ($cfgText -match "(?m)^$([regex]::Escape($k.Trim()))=") { $cfgText = $cfgText -replace "(?m)^$([regex]::Escape($k.Trim()))=[^;

]*;", "$($k.Trim())=$($v.Trim());" }
        else { $cfgText += "$($k.Trim())=$($v.Trim());`n" }
    }
    [IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), $cfgText)
}
$env:POSEIDON_USER_DIR = $user
if (!$env:OP_GROVE_GENERATE) { $env:OP_GROVE_GENERATE = '0' }
foreach ($kv in $setList) { $k, $v = $kv -split '=', 2; Set-Item -Path ('Env:' + $k.Trim()) -Value $v.Trim() }
if ($ShowPanel) { $env:POSEIDON_PANEL_OPEN = '1'; $env:POSEIDON_PANEL_TAB = 'Game' }

$extra = @()
$modPaths = if ($Mod) { $Mod } else { $p.mod }
# A world from the ARMA CONTENT browser (Local Maps) is an OP_Local_<hash> class that exists only through the
# owner's saved descriptor; the line still says "type native". Launch it the way LocalMapsDisplay does:
# --test-world <worldPath> --map-archive-root <roots> on an Eden preview mission. The descriptor is only read.
$localMap = $null
if ($InProcess -and $worldClass -match '^OP_Local_[0-9a-f]{16}$') {
    # -InProcess: the way the owner reaches a saved mission on a local map (the world class IS the OP_Local id and the
    # same process switches from the menu's island to it), not the browser's child-process preview. The descriptor is
    # copied into the private user dir and POSEIDON_LOCAL_MAP_WORLD stands in for "selected in Local Content".
    $descDir0 = if ($env:OP_LOCAL_MAP_DIR) { $env:OP_LOCAL_MAP_DIR } else { Join-Path $env:APPDATA 'CWR\LocalMapWorlds' }
    New-Item -ItemType Directory -Force (Join-Path $user 'LocalMapWorlds') | Out-Null
    Copy-Item (Join-Path $descDir0 ($worldClass + '.json')) (Join-Path $user 'LocalMapWorlds')
    $env:POSEIDON_LOCAL_MAP_WORLD = $worldClass
}
elseif ($worldClass -match '^OP_Local_[0-9a-f]{16}$') {
    $descDir = if ($env:OP_LOCAL_MAP_DIR) { $env:OP_LOCAL_MAP_DIR } else { Join-Path $env:APPDATA 'CWR\LocalMapWorlds' }
    $desc = Join-Path $descDir ($worldClass + '.json')
    if (!(Test-Path $desc)) { throw "No descriptor $desc for $worldClass; set OP_LOCAL_MAP_DIR." }
    $localMap = Get-Content -Raw $desc | ConvertFrom-Json
    # A Reforger map launches exactly like the menu's Local Maps entry (LocalMapsDisplay.cpp): an Eden preview
    # mission, --test-world <archive root>, --reforger-world <world path>. Launched as a plain native mission
    # instead, the engine stops at "Select this terrain in Local Content" and the shot is the main menu.
    $type = 'localmap'
}
if ($type -eq 'localmap') {
    $mission = Join-Path $outDir 'LocalMapBrowser.Eden'
    New-Item -ItemType Directory -Force $mission | Out-Null
    $y = if ($p.hasDate) { $p.year } else { 1985 }; $mo = if ($p.hasDate) { $p.month } else { 6 }
    $dd = if ($p.hasDate) { $p.day } else { 21 }; $hh = if ($p.hasDate) { $p.hour } else { 12 }
    $mi = if ($p.hasDate) { $p.minute } else { 0 }
    $wx = if ($p.hasWeather) { & $f $p.overcast } else { '0.25' }; $fg = if ($p.hasWeather) { & $f $p.fog } else { '0' }
    [IO.File]::WriteAllText((Join-Path $mission 'mission.sqm'), ("version=11; class Mission { randomSeed=1; class Intel { resistanceWest=0; resistanceEast=1; " +
        "startWeather=$wx; weather=$wx; startFog=$fg; fog=$fg; year=$y; month=$mo; day=$dd; hour=$hh; minute=$mi; }; " +
        "class Groups { items=1; class Item0 { side=`"WEST`"; class Vehicles { items=1; " +
        "class Item0 { position[]={1000,0,1000}; azimut=0; id=0; side=`"WEST`"; vehicle=`"SoldierWB`"; " +
        "player=`"PLAYER COMMANDER`"; skill=0.6; }; }; }; }; };"))
    if ($localMap.enfusion) {
        $extra += @('--test-world', ('"' + $localMap.archiveRoot + '"'), '--reforger-world', ('"' + $localMap.worldPath + '"'))
        # ...and with the environment that launcher sets for its child (LocalMapsDisplay.cpp setDefault): without
        # POSEIDON_REFORGER_OBJECTS the world loads bare terrain and every object report is unreproducible.
        foreach ($kv in @('POSEIDON_REFORGER_OBJECTS=1', 'POSEIDON_REFORGER_MAX_MODELS=800',
                          'POSEIDON_REFORGER_NEAR_RADIUS=300', 'POSEIDON_REFORGER_MAX_OBJECTS=400000')) {
            $k, $v = $kv -split '=', 2
            if (!(Test-Path ('Env:' + $k))) { Set-Item -Path ('Env:' + $k) -Value $v }
        }
    } else {
        $extra += @('--test-world', ('"' + $localMap.worldPath + '"'), '--map-archive-root', ('"' + (@($localMap.archiveRoots) -join ';') + '"'))
    }
} elseif ($type -like 'testworld*') {
    $file = $type.Substring(9).Trim()
    if (!$TestWorld) {
        $main = (& git -C $root worktree list --porcelain | Select-Object -First 1) -replace '^worktree ', ''
        foreach ($base in @($root, $main)) {
            $hit = Get-ChildItem -Path (Join-Path $base 'packages') -Recurse -Filter $file -ErrorAction SilentlyContinue | Select-Object -First 1
            if ($hit) { $TestWorld = $hit.FullName; break }
        }
    }
    if (!$TestWorld) { throw "Cannot find $file; pass -TestWorld <path to the .wrp>." }
    $mission = Join-Path $GameDir 'dev-missions\devtest.abel'
    $extra += @('--test-world', ('"' + $TestWorld + '"'))
} elseif ($type -like 'reforger*') {
    $mission = Join-Path $GameDir 'dev-missions\devtest.abel'
    $extra += @('--reforger-world', ('"' + $type.Substring(8).Trim() + '"'))
} else {
    # Native: a one-soldier mission on the line's world, its Intel set to the line's date and sky. The freefly
    # block in GameApplication then sets the exact clock and weather again (POSEIDON_TEST_*), after the mission load.
    $mission = Join-Path $outDir ('repro.' + $worldClass)
    New-Item -ItemType Directory -Force $mission | Out-Null
    $y = if ($p.hasDate) { $p.year } else { 1985 }; $mo = if ($p.hasDate) { $p.month } else { 6 }
    $dd = if ($p.hasDate) { $p.day } else { 21 }; $hh = if ($p.hasDate) { $p.hour } else { [math]::Max(0, [int][math]::Floor($Hour)) }
    $mi = if ($p.hasDate) { $p.minute } else { 0 }
    $wx = if ($p.hasWeather) { & $f $p.overcast } else { '0' }; $fg = if ($p.hasWeather) { & $f $p.fog } else { '0' }
    $sqm = @"
version=11;
class Mission
{
    randomSeed=42;
    class Intel { year=$y; month=$mo; day=$dd; hour=$hh; minute=$mi; startWeather=$wx; weather=$wx; startFog=$fg; fog=$fg; };
    class Groups
    {
        items=1;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={$(& $f $p.x),0,$(& $f $p.z)}; azimut=0; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1; };
            };
        };
    };
};
class Intro { randomSeed=1; };
class OutroWin { randomSeed=2; };
class OutroLoose { randomSeed=3; };
"@
    [IO.File]::WriteAllText((Join-Path $mission 'mission.sqm'), $sqm)
}
if ($modPaths) { $extra += @('--mod', ('"' + $modPaths + '"')) }

$png = Join-Path $outDir 'shot.png'
$log = Join-Path $outDir 'engine.log'
$argv = @('--render', 'wgpu', '--window', '--dev', '--width', '1280', '--height', '720',
          '--test-mission', ('"' + $mission + '"'),
          '--test-world-freefly', (& $f $p.x), (& $f $p.z), (& $f $p.altitude), (& $f $p.azimuth), (& $f $p.elevation)) + $extra
if ($hourOfDay -ge 0) { $argv += @('--test-world-hour', (& $f $hourOfDay)) }
$argv += @('--auto-screenshot', ('"' + "${Wait}s:" + $png + '"'), '--log-file', ('"' + $log + '"'))
@{ pose = $Pose; parsed = $p; exe = $Exe; head = (& git -C $root rev-parse HEAD); set = $setList; argv = $argv } |
    ConvertTo-Json -Depth 4 | Set-Content (Join-Path $outDir 'provenance.json')
$proc = Start-Process -FilePath $Exe -WorkingDirectory $GameDir -PassThru -ArgumentList $argv
$null = $proc.Handle
try {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while (!$proc.HasExited -and (Get-Date) -lt $deadline -and !(Test-Path $png)) { Start-Sleep -Milliseconds 500 }
    Start-Sleep -Seconds 3
} finally { if (!$proc.HasExited) { $proc.Kill() } }
if ($proc.HasExited) { Write-Host ("game exit code 0x{0:X}" -f $proc.ExitCode) }
if (Test-Path $png) { Write-Host $png } else { throw "No screenshot; see $log" }
