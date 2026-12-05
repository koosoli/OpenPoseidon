# FABLEFLIGHT capture of one Whole World pose (design notes, section 4).
# Windowed 1280x720 under wgpu, the earth-preview fixture world, a fixed freefly camera (or on foot with -OnFoot),
# screenshots from a generated mission script after -Wait seconds. Nothing is written into the game folder.
#
# Content caches: -Cache names a capture cache directory. Imagery, elevation, land cover and Overture buildings are
# JUNCTIONED from the player's world-stream cache (warm, shared), while features/, content-stream/ and vector/ are
# the arm's own -- so a fresh -Cache is a cold start for roads and forests only, as the WP1 A/B needs.
#
# Run under the game lock (exclusive for anything timed):
#   LOCK_OWNER=fableflight bash scripts/with-game-lock.sh powershell -File scripts/Capture-EarthPose.ps1 `
#       -Tag farm-vector -Lat 52.30 -Lon 10.45 -OnFoot -Set 'POSEIDON_EARTH_CONTENT_VECTOR=1'
param([Parameter(Mandatory)][string]$Tag, [double]$Lat = 52.30, [double]$Lon = 10.45,
      [double]$Alt = 700, [double]$Pitch = -20, [double]$Azimuth = 30, [switch]$OnFoot,
      [int]$Wait = 120, [int]$Shots = 1, [int]$ShotGap = 3, [string]$Set = '', [string]$Exe = '', [string]$Cache = '',
      [string]$Out = 'D:\OpenPoseidonAssets\captures\fableflight', [int]$TimeoutSec = 400, [switch]$Fresh,
      [string]$ExtraSqs = '', [string]$ExtraSqsFile = '', [int]$DlssMode = -1, [int]$Msaa = 4, [string]$MissionDir = '', [string]$Mod = '', [switch]$Dev,
      [string]$GameDir = 'D:\SteamLibrary\steamapps\common\ARMA Cold War Assault')
$ErrorActionPreference = 'Stop'
if (!$env:LOCK_OWNER) { throw 'Use scripts/with-game-lock.sh' }
$root = Split-Path $PSScriptRoot -Parent
if (!$Exe) { $Exe = Join-Path $root 'dist\x64-win-rwdi\OpenPoseidon.exe' }
$player = Join-Path $env:LOCALAPPDATA 'OpenPoseidon\world-stream'
if (!$Cache) { $Cache = 'D:\OPBuild\fableflight\ww-cache\' + $Tag }
if ($Fresh -and (Test-Path $Cache)) { cmd /c "rd /s /q `"$Cache`"" | Out-Null }
New-Item -ItemType Directory -Force $Cache | Out-Null
foreach ($d in @('imagery', 'terrarium-z3', 'terrarium-z4', 'terrarium-z5', 'terrarium-z6', 'terrarium-z7', 'terrarium-z8',
                 'terrarium-z9', 'terrarium-z10', 'terrarium-z11', 'terrarium-z12', 'terrarium-z13', 'terrarium-z14',
                 'terrarium-z15', 'landcover', 'overture', 'buildings', 'surface', 'islands', 'fixture', 'tiles', 'heights')) {
    $src = Join-Path $player $d; $dst = Join-Path $Cache $d
    if ((Test-Path $src) -and !(Test-Path $dst)) { cmd /c "mklink /J `"$dst`" `"$src`"" | Out-Null }
}
foreach ($f in @('blue-marble-june-5400.jpg')) {
    $src = Join-Path $player $f; if ((Test-Path $src) -and !(Test-Path (Join-Path $Cache $f))) { Copy-Item $src $Cache }
}
"version = 2`nimagery = esri`nelevation = terrarium`ncontent = none`n" | Set-Content -Encoding ascii (Join-Path $Cache 'providers.cfg')

$outDir = Join-Path $Out $Tag
if (Test-Path $outDir) { Remove-Item -Recurse -Force $outDir }
$user = Join-Path $outDir 'user'
New-Item -ItemType Directory -Force $user | Out-Null
[IO.File]::WriteAllText((Join-Path $user 'graphics.cfg'), "qualityPreset=3;`nterrainDetail=4;`nmsaaSamples=$Msaa;`ndlssMode=$DlssMode;`nvsync=0;`n")
# the mission: the fixture's world and soldier, our own script
$mission = Join-Path $outDir 'earth-cap.abel'
New-Item -ItemType Directory -Force $mission | Out-Null
# -MissionDir: a start mission of its own (mission.sqm and its scripts), e.g. the WHOLE WORLD menu's jet start
# written by PoseidonTests "[ww-jet-fixture]"; its init.sqs is replaced by the capture's below (-ExtraSqs runs its parts).
if ($MissionDir) { Copy-Item (Join-Path $MissionDir '*') $mission }
else { Copy-Item (Join-Path $player 'fixture\earth-preview.abel\mission.sqm') $mission }
$extra = $ExtraSqs -replace '\|', "`n"  # -ExtraSqs lines are separated by |
if ($ExtraSqsFile) { $extra += "`n" + [IO.File]::ReadAllText($ExtraSqsFile) }  # a script too long or quoted for -ExtraSqs
$sqs = "; FABLEFLIGHT capture (scripts/Capture-EarthPose.ps1)`n$extra`n~$Wait`n_i = 0`n#shot`ntriScreenshot format [""shot%1"", _i]`n~$ShotGap`n_i = _i + 1`n? _i < $($Shots) : goto ""shot""`ntriEndTest`n"
[IO.File]::WriteAllText((Join-Path $mission 'init.sqs'), $sqs)

$env:POSEIDON_USER_DIR = $user
$env:TRI_OUTPUT_DIR = $outDir
$env:POSEIDON_WHOLE_WORLD = '1'
$env:POSEIDON_EARTH_CACHE = $Cache
$env:POSEIDON_EARTH_LATITUDE = "$Lat"
$env:POSEIDON_EARTH_LONGITUDE = "$Lon"
$env:POSEIDON_EARTH_IMAGERY_PROVIDER = 'esri'
$env:POSEIDON_EARTH_IMAGERY = ''
$env:POSEIDON_EARTH_FEATURES = '1'
$env:POSEIDON_EARTH_BUILDINGS = '1'
$env:WGR_GPU_SPIKE_MS = '0'
foreach ($kv in ($Set -split ';' | Where-Object { $_ })) {
    $k, $v = $kv -split '=', 2
    Set-Item -Path ("Env:" + $k.Trim()) -Value $v.Trim()
}
$log = Join-Path $outDir 'engine.log'
$wrp = Join-Path $player 'fixture\earth-preview.wrp'
# -Dev: the dev panel's harness seeds (POSEIDON_ZEUS_* through -Set) need the panel compiled in and running
$argv = @('--render', 'wgpu', '--window', $(if ($Dev) { '--dev' } else { '--no-dev' }), '--width', '1280', '--height', '720',
          '--test-mission', ('"' + $mission + '"'), '--test-world', ('"' + $wrp + '"'))
if (!$OnFoot) { $argv += @('--test-world-freefly', '6400', '6400', "$Alt", "$Azimuth", "$Pitch") }
# -Mod: a pack of this build's dist the game folder does not have (e.g. assets\Mods\@OP_Jet), mounted with --mod
if ($Mod) { $argv += @('--mod', ('"' + $Mod + '"')) }
$argv += @('--log-file', ('"' + $log + '"'))
@{exe = $Exe; exeHash = (Get-FileHash $Exe).Hash; dllHash = (Get-FileHash (Join-Path (Split-Path $Exe) 'wgpu_renderer.dll')).Hash
  head = (& git -C $root rev-parse HEAD); dirty = (& git -C $root status --porcelain -uno); cache = $Cache; set = $Set
  lat = $Lat; lon = $Lon; alt = $Alt; onFoot = [bool]$OnFoot; argv = $argv } | ConvertTo-Json | Set-Content (Join-Path $outDir 'provenance.json')
$started = Get-Date
$p = Start-Process -FilePath $Exe -WorkingDirectory $GameDir -WindowStyle Hidden -PassThru -ArgumentList $argv `
     -RedirectStandardOutput (Join-Path $outDir 'stdout.txt') -RedirectStandardError (Join-Path $outDir 'stderr.txt')
$null = $p.Handle
try {
    if (!$p.WaitForExit($TimeoutSec * 1000)) { Write-Host "Earth capture $Tag timed out" }
} finally { if (!$p.HasExited) { $p.Kill() } }
"elapsed {0:n0} s, exit {1}" -f ((Get-Date) - $started).TotalSeconds, $p.ExitCode | Tee-Object (Join-Path $outDir 'run.txt')
if (Test-Path $log) {
    Select-String -LiteralPath $log -Pattern 'Earth vector|Earth live weather|Earth ground materials|Earth cached feature|Earth photo|Overpass|panicked at|Validation Error|DeviceLost' |
        ForEach-Object { $_.Line } | Select-Object -First 80 | Tee-Object (Join-Path $outDir 'earth-log.txt')
}
Get-ChildItem $outDir -Filter *.png | ForEach-Object { Write-Host $_.FullName }
