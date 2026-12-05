# Burst of consecutive screenshots of a fixed freefly pose on a Reforger local map (owner's sun-flicker report), under
# the owner's own settings copied read-only into a private user dir. Frames come from the mission's own SQS
# (triScreenshot every ~0.1 s after the world is up), so the camera never moves; each Shot stalls ~170 ms, so the
# frames are consecutive captures, not adjacent rendered frames -- compare arms against each other, same method.
#   LOCK_KIND=shared LOCK_OWNER=sun bash scripts/with-game-lock.sh powershell -File scripts/Capture-SunBurst.ps1 -Tag dlss-on -CfgPatch 'vsync=0' -Set 'WGR_SSS_ALL=1'
param([string]$Tag = 'sun', [string]$Exe = '', [int]$Frames = 24, [int]$Delay = 70, [string]$Set = '', [string]$CfgPatch = 'vsync=0',
      [string]$Pose = '6421.32 6363.93 159.33 85 6', [string]$Overcast = '0', [double]$Hour = 7.5, [int]$Day = 10, [string]$MapId = 'OP_Local_f12e3293b33133d2',
      [string]$Out = 'D:\OpenPoseidonAssets\captures\sun-flicker', [int]$TimeoutSec = 420,
      [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$inv = [Globalization.CultureInfo]::InvariantCulture
if (!$Exe) { $Exe = Join-Path $GameDir 'OpenPoseidon.exe' }
$outDir = Join-Path $Out $Tag
if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
$user = Join-Path $outDir 'user'; New-Item -ItemType Directory -Force $user | Out-Null
$src = Join-Path $env:APPDATA 'CWR'
Get-ChildItem $src -File | Where-Object { $_.Extension -in '.cfg', '.json', '.ini' } | Copy-Item -Destination $user
$cfg = Get-Content -Raw (Join-Path $user 'graphics.cfg')
foreach ($kv in ($CfgPatch -split ';' | Where-Object { $_ })) {
    $k, $v = $kv -split '=', 2; $k = $k.Trim()
    if ($cfg -match "(?m)^$([regex]::Escape($k))=") { $cfg = $cfg -replace "(?m)^$([regex]::Escape($k))=[^;\r\n]*;", "$k=$($v.Trim());" } else { $cfg += "$k=$($v.Trim());`n" }
}
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), $cfg)
$env:POSEIDON_USER_DIR = $user; $env:TRI_OUTPUT_DIR = $outDir
if (!$env:OP_GROVE_GENERATE) { $env:OP_GROVE_GENERATE = '0' }
foreach ($kv in ($Set -split ';' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; Set-Item -Path ('Env:' + $k.Trim()) -Value $v.Trim() }
$desc = Get-Content -Raw (Join-Path $src "LocalMapWorlds\$MapId.json") | ConvertFrom-Json
foreach ($kv in @('POSEIDON_REFORGER_OBJECTS=1', 'POSEIDON_REFORGER_MAX_MODELS=800', 'POSEIDON_REFORGER_NEAR_RADIUS=300', 'POSEIDON_REFORGER_MAX_OBJECTS=400000')) {
    $k, $v = $kv -split '=', 2; if (!(Test-Path ('Env:' + $k))) { Set-Item -Path ('Env:' + $k) -Value $v }
}
$mission = Join-Path $outDir 'LocalMapBrowser.Eden'; New-Item -ItemType Directory -Force $mission | Out-Null
[IO.File]::WriteAllText((Join-Path $mission 'mission.sqm'), ('version=11; class Mission { randomSeed=1; class Intel { resistanceWest=0; resistanceEast=1; startWeather=' + $Overcast + '; weather=' + $Overcast + '; startFog=0; fog=0; year=1985; month=5; day=' + $Day + '; hour=' + [int][math]::Floor($Hour) + '; minute=' + [int][math]::Round(($Hour - [math]::Floor($Hour)) * 60) + '; }; ' +
    'class Groups { items=1; class Item0 { side="WEST"; class Vehicles { items=1; class Item0 { position[]={1000,0,1000}; azimut=0; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; skill=0.6; init="this allowDamage false;[] exec ""shots.sqs"""; }; }; }; }; };'))
$secs = [string]::Format($inv, '{0}', $Delay / 1000.0)
[IO.File]::WriteAllText((Join-Path $mission 'shots.sqs'), "~30`n_i = 0`n#s`ntriScreenshot format [""f%1"", _i]`n~$secs`n_i = _i + 1`n? _i < $Frames : goto ""s""`ntriEndTest`n")
$p = $Pose -split '\s+'
$argv = @('--render', 'wgpu', '--window', '--dev', '--width', '1280', '--height', '720', '--test-mission', ('"' + $mission + '"'),
          '--test-world-freefly', $p[0], $p[1], $p[2], $p[3], $p[4], '--test-world-hour', [string]::Format($inv, '{0}', $Hour),
          '--test-world', ('"' + $desc.archiveRoot + '"'), '--reforger-world', ('"' + $desc.worldPath + '"'), '--log-file', ('"' + (Join-Path $outDir 'engine.log') + '"'))
@{ exe = $Exe; head = (& git -C (Split-Path $PSScriptRoot -Parent) rev-parse HEAD); set = $Set; cfgPatch = $CfgPatch; argv = $argv } | ConvertTo-Json | Set-Content (Join-Path $outDir 'provenance.json')
$proc = Start-Process -FilePath $Exe -WorkingDirectory $GameDir -PassThru -ArgumentList $argv
$null = $proc.Handle
try {
    $deadline = (Get-Date).AddSeconds($TimeoutSec)
    while (!$proc.HasExited -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 500 }
} finally { if (!$proc.HasExited) { $proc.Kill() } }
Write-Host ("{0} frames in {1}" -f @(Get-ChildItem $outDir -Filter *.png).Count, $outDir)
