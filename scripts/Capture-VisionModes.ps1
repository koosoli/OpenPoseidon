<#
.SYNOPSIS
    Sits the player in a tank's gunner seat, presses N through the vehicle vision modes and
    screenshots each one (normal -> night vision -> thermal white hot -> thermal black hot -> normal).

.DESCRIPTION
    Runs the exe from this worktree's dist\ (not the game folder), against the retail data, in a 1280x720
    window. Stock OFP vehicles have night vision from their config and no thermal imager, so
    OP_VEHICLE_VISION=nv,ti (dev override, VisionModes.cpp) gives the tank the thermal modes too.
    Wrap the call in scripts/with-game-lock.sh.
#>
param(
    [string]$Label = 'vision-modes',
    [string]$Vehicle = 'T72',
    [string]$Hour = '1',
    [string]$VehicleVision = 'nv,ti',
    [string]$GameData = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault',
    [string]$Out = 'D:\OpenPoseidonAssets\captures\vehicle-vision-modes',
    [int]$TimeoutSeconds = 240
)
$ErrorActionPreference = 'Stop'
$repoRoot = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $repoRoot 'dist\x64-win-rwdi\OpenPoseidon.exe'
if (-not (Test-Path -LiteralPath $exe)) { throw "Not built: $exe" }

$runDir = Join-Path $Out $Label
if (Test-Path -LiteralPath $runDir) { Remove-Item -LiteralPath $runDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $runDir | Out-Null
$mission = Join-Path $runDir 'mission.abel'
Copy-Item -Path (Join-Path $repoRoot 'tests\perf\missions\perf_abel.abel') -Destination $mission -Recurse
$sqm = Join-Path $mission 'mission.sqm'
(Get-Content -LiteralPath $sqm -Raw) -replace 'hour=12;', "hour=$Hour;" | Set-Content -LiteralPath $sqm -Encoding ASCII

$press = @'
triKeyDown 17
~0.3
triKeyUp 17
~2
'@
$sqs = @"
~2
_veh = "$Vehicle" createVehicle [7800, 10100, 0]
_veh setPos [7800, 10100, 0]
_veh setFuel 0
~1
player moveInGunner _veh
~2
_veh switchCamera "GUNNER"
~3
logInfo format ["VM start mode=%1 veh=%2", currentVisionMode player, typeOf (vehicle player)]
triScreenshot "0_normal"
~1
$press
logInfo format ["VM after N#1 mode=%1", currentVisionMode player]
triScreenshot "1_after_N1"
~1
$press
logInfo format ["VM after N#2 mode=%1", currentVisionMode player]
triScreenshot "2_after_N2"
~1
$press
logInfo format ["VM after N#3 mode=%1", currentVisionMode player]
triScreenshot "3_after_N3"
~1
$press
logInfo format ["VM after N#4 mode=%1", currentVisionMode player]
triScreenshot "4_after_N4"
~1
logInfo "VM done"
exit
"@
[IO.File]::WriteAllText((Join-Path $mission 'init.sqs'), ($sqs -replace "`r`n", "`n"), [Text.Encoding]::ASCII)

$log = Join-Path $runDir 'run.log'
$env:TRI_OUTPUT_DIR = $runDir
$env:OP_VEHICLE_VISION = $VehicleVision
$gameArgs = @('-C', ('"' + $GameData + '"'), '--render=wgpu', '--window', '--width=1280', '--height=720',
    '--test-mission', ('"' + $mission + '"'), '--log-file', ('"' + $log + '"'), '--log-level', 'info')
$p = Start-Process -FilePath $exe -ArgumentList $gameArgs -WorkingDirectory (Split-Path $exe) -PassThru
$deadline = (Get-Date).AddSeconds($TimeoutSeconds)
while (-not $p.HasExited -and (Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 2
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern 'VM done' -Quiet)) { break }
}
Start-Sleep -Seconds 2
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
if (Test-Path $log) { Select-String -Path $log -Pattern 'VM |\[vision\]|\[tri\] triScreenshot' | ForEach-Object { $_.Line } } else { 'no log written' }
Get-ChildItem $runDir -Filter *.png | ForEach-Object { $_.FullName }
