# LICHT-AA A/B-Messung (Prio 4: Licht & Kantenglaettung) fuer den Haupt-PC.
#
# Laeuft mit einem CI-Build (OpenPoseidon.exe + wgpu_renderer.dll aus dem Gesamt-ZIP) in .\bin neben
# diesem Skript, gegen die Spieldaten in -Game. Mit -UserDir laeuft das Spiel mit eigenem
# Benutzerverzeichnis (go.ps1 kopiert die graphics.cfg des Spielers dorthin: seine Einstellungen,
# sein Profil bleibt unberuehrt). Die MSAA-Faelle zeigen nur etwas, wenn dort MSAA an ist.
#
# Arme:   alt = die neuen Wege aus: WGR_CLOUD_COMPOSITE_MS=0 (Wolken ueber MSAA wie vorher),
#               WGR_SMOKE_COMPOSITE_MS=0 (Rauch/Feuer wie vorher),
#               WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266 (Schatten werden unter Wolken nicht weicher),
#               WGR_TAAU_ANTIFLICKER=0, WGR_RCAS_DENOISE=0 (TAA wie am 07.11.),
#               WGR_LOCAL_SHADOW_HERO=0 (alle lokalen Schattenkacheln 256^2)
#         neu = ausgelieferter Zustand (alles an)
#         ohne_wolkenms|ohne_rauchms|ohne_weich|ohne_flicker|ohne_hero|ohne_stabil = "neu" mit genau einer Neuerung aus (Kosten je Neuerung)
#         Nicht abschaltbar (laufen in beiden Armen): Jitter-Sperre, weiche Schatten lokaler Lichter,
#         LIGHT-LIN (Lichtfarben einmal je Bild linearisiert; bildgleich, nur schneller).
# Szenen (Everon, Freiflug, Fenster):
#         horizont  10:00, Bewoelkung 0,55; Waldrand mit Fernblick, Blick leicht ueber den Horizont
#                   (Baum- und Huegelkanten vor Wolken: AA-HORIZON)
#         schatten  11:00, Bewoelkung 0,45; im Wald, Blick schraeg nach unten (Halbschatten: LIGHT-SOFT)
#         nacht     23:00, LKW mit Scheinwerfern (wie dev-missions\freefly-lights.eden); nur Arm "neu",
#                   nur erste Aufloesung (Kosten und Bild der weichen Schatten lokaler Lichter)
#         fahrzeuge Eden 23:00, OFP-Fahrzeuge mit Licht in einer Reihe (Phase 1.6)
#         krater    Eden 12:00, Soldat liegt in einem frischen Granatkrater (Phase 4.3, BLACK-UG)
#         nogova    Nogova 23:00, Bewoelkung 0,8 und Regen, zwei Soldaten mit Taschenlampe
#                   (POSEIDON_FLASHLIGHT_AI_NIGHT=1) im Dorf mit Strassenlaternen, wo Oliver am 08.11.
#                   gespielt hat (Kamera 7846 4425): Nachtkosten (LIGHT-LIN) und Taschenlampenschatten
#                   (LIGHT-HERO); in -RefOnly, also nur erste Aufloesung
# Ergebnis: <OutRoot>\ mit je Lauf metrics.json, regions.csv, game.log, shot.png sowie summary.csv
#           und median.csv (Median je Aufloesung/Szene/Arm). Ein Lauf, waehrend dessen ein zweites
#           OpenPoseidon lief, zaehlt nicht. fehler.txt listet wgpu-Validierungsfehler aus den Logs.
param(
    [string]$Bin = (Join-Path $PSScriptRoot 'bin'),
    [string]$Game = 'H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered',
    [string[]]$Res = @('1920x1080', '2560x1080', '5120x1440'),
    [int]$Reps = 2,
    [int]$Seconds = 30,
    [string[]]$Szenen = @('horizont', 'schatten', 'nacht'),  # dazu waehlbar: nogova
    [string[]]$Arms = @('alt', 'neu'),
    # Szenen, die nur in der ersten Aufloesung von -Res laufen.
    [string[]]$RefOnly = @('nacht', 'nogova'),
    [string]$OutRoot = '',
    [string]$UserDir = '',
    [int]$WaitFree = 0,
    [string]$StopFile = '',
    [string]$CwaRoot = '',
    [double]$StaleHours = 8,
    # request.running des eigenen Waechters: waehrend gewartet wird, heisst er request.wartet (siehe go.ps1).
    [string]$OwnMarker = '',
    # Phase 1.3 (Flimmer-Mass): nach shot.png noch so viele Bilder im Abstand von -SerieAbstand Sekunden
    # (serie_01.png ...). Die Kamera steht; was sich zwischen den Bildern aendert, ist Flimmern.
    [int]$Serie = 0,
    [double]$SerieAbstand = 0.05
)
$ErrorActionPreference = 'Stop'

$exe = Join-Path $Bin 'OpenPoseidon.exe'
$dll = Join-Path $Bin 'wgpu_renderer.dll'
foreach ($f in @($exe, $dll)) { if (!(Test-Path -LiteralPath $f)) { throw "Fehlt: $f (CI-ZIP nach .\bin entpacken)" } }
if (!(Test-Path -LiteralPath $Game)) { throw "Spielordner fehlt: $Game" }
if ((Get-Item $exe).LastWriteTimeUtc.ToString('yyyyMMddHH') -ne (Get-Item $dll).LastWriteTimeUtc.ToString('yyyyMMddHH')) {
    Write-Warning 'OpenPoseidon.exe und wgpu_renderer.dll haben unterschiedliche Zeitstempel - stammen sie aus demselben ZIP?'
}

function Test-SiblingBusy {
    if ($CwaRoot -eq '') { return $false }
    $limit = (Get-Date).AddHours(-$StaleHours)
    $own = (Resolve-Path $PSScriptRoot).Path
    foreach ($d in Get-ChildItem $CwaRoot -Directory -Filter '_OpenPoseidon-*' -ErrorAction SilentlyContinue) {
        if ($d.FullName -eq $own) { continue }
        foreach ($n in @('request.running', 'auftrag.running')) {
            $f = Join-Path $d.FullName $n
            if ((Test-Path $f) -and ((Get-Item $f).LastWriteTime -gt $limit)) { return $true }
        }
    }
    return $false
}
# Aufruf durch eine aeltere go.ps1 ohne -OwnMarker, deren Marker gerade request.wartet heisst: trotzdem
# zurueckholen, damit der Lauf fuer andere Waechter sichtbar ist und watch.ps1 ihn am Ende vorfindet.
if ($OwnMarker -eq '' -and (Test-Path (Join-Path $PSScriptRoot 'request.wartet'))) { $OwnMarker = Join-Path $PSScriptRoot 'request.running' }
$ownWaitMarker = if ($OwnMarker -ne '') { Join-Path (Split-Path $OwnMarker -Parent) 'request.wartet' } else { '' }
function Set-OwnMarker([bool]$running) {
    if ($OwnMarker -eq '') { return }
    if ($running) { if (Test-Path $ownWaitMarker) { Move-Item $ownWaitMarker $OwnMarker -Force } }
    else { if (Test-Path $OwnMarker) { Move-Item $OwnMarker $ownWaitMarker -Force } }
}
function Wait-Free {
    $deadline = (Get-Date).AddSeconds($WaitFree)
    $said = $false
    while ($true) {
        while ((Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue) -or (Test-SiblingBusy)) {
            if ($WaitFree -le 0) { throw 'Es laeuft bereits ein OpenPoseidon oder ein anderer Testwaechter. Bitte erst beenden.' }
            if ((Get-Date) -gt $deadline) { Set-OwnMarker $true; throw "Nach $WaitFree s laeuft immer noch ein fremdes OpenPoseidon oder ein anderer Waechter." }
            # Beim Warten den eigenen Marker freigeben, sonst wartet ein anderer Waechter auf uns (Verklemmung).
            Set-OwnMarker $false
            if (-not $said) { Write-Host 'Warte auf ein laufendes OpenPoseidon / einen anderen Waechter ...'; $said = $true }
            Start-Sleep -Seconds 10
        }
        if ($OwnMarker -eq '' -or -not (Test-Path $ownWaitMarker)) { Set-OwnMarker $true; return }
        Set-OwnMarker $true
        Start-Sleep -Seconds 10
        if (-not (Test-SiblingBusy) -and -not (Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue)) { return }
    }
}
Wait-Free
if ($UserDir -ne '') {
    New-Item -ItemType Directory -Force -Path $UserDir | Out-Null
    $env:POSEIDON_USER_DIR = $UserDir
}

$stamp = Get-Date -Format 'yyyyMMdd-HHmm'
$outRoot = if ($OutRoot -ne '') { $OutRoot } else { Join-Path $PSScriptRoot "ergebnis_$stamp" }
New-Item -ItemType Directory -Force -Path $outRoot | Out-Null

# Testmissionen: hier erzeugt, damit der Ordner ohne das Repo auskommt.
$missionDir = Join-Path $outRoot 'missionen'
function New-Mission([string]$name, [string]$body, [string]$world = 'eden') {
    $d = Join-Path $missionDir "$name.$world"
    New-Item -ItemType Directory -Force -Path $d | Out-Null
    [IO.File]::WriteAllText((Join-Path $d 'mission.sqm'), $body.Replace("`r`n", "`n"))
    return $d
}
function Day-Mission([int]$hour, [string]$overcast) {
@"
version=11;
class Mission
{
    randomSeed=1234;
    class Intel { year=1985; month=6; day=21; hour=$hour; minute=0; startWeather=$overcast; forecastWeather=$overcast; startFog=0; forecastFog=0; };
    class Groups
    {
        items=1;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={6532.0,0.0,6466.0}; azimut=280.0; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1.0; init="this allowDamage false;0 setOvercast $overcast;0 setRain 0;0 setFog 0"; };
            };
        };
    };
};
class Intro { randomSeed=1; class Intel { }; };
class OutroWin { randomSeed=2; class Intel { }; };
class OutroLoose { randomSeed=3; class Intel { }; };
"@
}
$nightBody = @"
version=11;
class Mission
{
    randomSeed=42;
    class Intel { year=1985; month=6; day=21; hour=23; minute=0; startWeather=0; startFog=0; };
    class Groups
    {
        items=1;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=3;
                class Item0 { position[]={5092.6,16.33,4040}; azimut=180; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1; };
                class Item1 { position[]={5092.6,16.33,4022}; azimut=0; id=1; side="WEST"; vehicle="Truck5t"; skill=1; init="lightTruck=this; this setFuel 0"; };
                class Item2 { position[]={5094.6,16.33,4020}; id=2; side="WEST"; vehicle="SoldierWB"; skill=1; init="this setBehaviour ""SAFE""; this moveInDriver lightTruck; this disableAI ""MOVE"""; };
            };
        };
    };
};
class Intro { randomSeed=1; };
class OutroWin { randomSeed=2; };
class OutroLoose { randomSeed=3; };
"@
# Phase 1.6 (Grundsatz 22.10.): alte OFP-Fahrzeuge bei Nacht, je eine eigene Gruppe mit Besatzung (SAFE = Licht an;
# eine Gruppe darf hoechstens 12 Sitze haben), in einer Reihe
# zur Kamera gewandt: Jeep, Lkw, M113, M1 Abrams, UH-60. Alt gegen neu: Lichtkegel und Helligkeit muessen
# gleich bleiben, nur die Schattenkante darf weicher werden.
$fahrzeugBody = @"
version=11;
class Mission
{
    randomSeed=42;
    class Intel { year=1985; month=6; day=21; hour=23; minute=0; startWeather=0; startFog=0; };
    class Groups
    {
        items=6;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5092.6,16.33,4000}; azimut=0; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1; init="this allowDamage false"; };
            };
        };
        class Item1
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5078,16.33,4030}; azimut=180; id=1; side="WEST"; vehicle="Jeep"; leader=1; skill=1; init="this setFuel 0; this setBehaviour ""SAFE""; (driver this) disableAI ""MOVE"""; };
            };
        };
        class Item2
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5087,16.33,4030}; azimut=180; id=2; side="WEST"; vehicle="Truck5t"; leader=1; skill=1; init="this setFuel 0; this setBehaviour ""SAFE""; (driver this) disableAI ""MOVE"""; };
            };
        };
        class Item3
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5097,16.33,4030}; azimut=180; id=3; side="WEST"; vehicle="M113"; leader=1; skill=1; init="this setFuel 0; this setBehaviour ""SAFE""; (driver this) disableAI ""MOVE"""; };
            };
        };
        class Item4
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5107,16.33,4030}; azimut=180; id=4; side="WEST"; vehicle="M1Abrams"; leader=1; skill=1; init="this setFuel 0; this setBehaviour ""SAFE""; (driver this) disableAI ""MOVE"""; };
            };
        };
        class Item5
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5120,16.33,4030}; azimut=180; id=5; side="WEST"; vehicle="UH60"; leader=1; skill=1; init="this setFuel 0; this setBehaviour ""SAFE""; (driver this) disableAI ""MOVE"""; };
            };
        };
    };
};
class Intro { randomSeed=1; };
class OutroWin { randomSeed=2; };
class OutroLoose { randomSeed=3; };
"@
# Phase 4.3 (BLACK-UG): Mittag, ein Soldat liegt in einem frischen Krater. Bei 2 s schlaegt eine 120-mm-Granate
# 3 m neben ihm ein, bei 5 s wird er in die Kratermitte gelegt; die Kamera schaut 6 m schraeg von oben.
# Vorher war der Liegende schwarz wie bei Nacht; geprueft wird der Anteil fast schwarzer Pixel.
$kraterBody = @"
version=11;
class Mission
{
    randomSeed=4321;
    class Intel { year=1985; month=6; day=21; hour=12; minute=0; startWeather=0; forecastWeather=0; startFog=0; forecastFog=0; };
    class Groups
    {
        items=2;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5025,0,3700}; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1; init="this allowDamage false"; };
            };
        };
        class Item1
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={5091,0,4060}; id=1; side="WEST"; vehicle="SoldierWB"; leader=1; skill=1; text="liegt"; init="this allowDamage false; this setUnitPos ""DOWN""; this disableAI ""MOVE"""; };
            };
        };
    };
    class Sensors
    {
        items=2;
        class Item0
        {
            position[]={5025,0,3700}; a=0; b=0; interruptable=1; age="UNKNOWN";
            expCond="time > 2";
            expActiv="kr = ""Shell120"" createVehicle [5094, 4060, 0]";
            class Effects {};
        };
        class Item1
        {
            position[]={5025,0,3700}; a=0; b=0; interruptable=1; age="UNKNOWN";
            expCond="time > 5";
            expActiv="liegt setPos [5094, 4060, 0]";
            class Effects {};
        };
    };
};
class Intro { randomSeed=1; };
class OutroWin { randomSeed=2; };
class OutroLoose { randomSeed=3; };
"@
# Nogova bei Nacht und Regen: zwei Soldaten mit Taschenlampe vor den Haeusern, Strassenlaternen an.
# Der Trigger setzt nach 3 s um: das naechste Haus suchen, beide Soldaten 9 m vor seine Mitte stellen
# und es anleuchten lassen, die Freiflugkamera 6 m hinter sie (Augenhoehe, Blick aufs Haus;
# triFreeFlyPose). So zeigt das Bild eine Hauswand im Lampenlicht wie bei Oliver, ohne die
# Hauskoordinaten vorher zu kennen.
$nogovaBody = @"
version=11;
class Mission
{
    randomSeed=77;
    class Intel { year=1985; month=6; day=21; hour=23; minute=0; startWeather=0.8; forecastWeather=0.8; startFog=0; forecastFog=0; };
    class Groups
    {
        items=2;
        class Item0
        {
            side="WEST";
            class Vehicles
            {
                items=1;
                class Item0 { position[]={7820,0,4400}; azimut=0; id=0; side="WEST"; vehicle="SoldierWB"; player="PLAYER COMMANDER"; leader=1; skill=1; init="this allowDamage false;0 setOvercast 0.8;0 setRain 0.6;0 setFog 0"; };
            };
        };
        class Item1
        {
            side="WEST";
            class Vehicles
            {
                items=2;
                class Item0 { position[]={7848,0,4431}; azimut=0; id=1; side="WEST"; vehicle="SoldierWB"; leader=1; skill=1; text="lampA"; init="this setBehaviour ""SAFE""; this disableAI ""MOVE"""; };
                class Item1 { position[]={7843,0,4430}; azimut=35; id=2; side="WEST"; vehicle="SoldierWB"; skill=1; text="lampB"; init="this setBehaviour ""SAFE""; this disableAI ""MOVE"""; };
            };
        };
    };
    class Sensors
    {
        items=1;
        class Item0
        {
            position[]={7820,0,4400};
            a=0; b=0; interruptable=1; age="UNKNOWN";
            expCond="time > 3";
            expActiv="nb = nearestBuilding lampA; nqp = getPos nb; nqq = getPos lampA; nqd = ((nqp select 0) - (nqq select 0)) atan2 ((nqp select 1) - (nqq select 1)); lampA setPos [(nqp select 0) - 9 * sin nqd + 1.2 * cos nqd, (nqp select 1) - 9 * cos nqd - 1.2 * sin nqd, 0]; lampB setPos [(nqp select 0) - 9 * sin nqd - 1.2 * cos nqd, (nqp select 1) - 9 * cos nqd + 1.2 * sin nqd, 0]; lampA setDir nqd; lampB setDir nqd; lampA doWatch [nqp select 0, nqp select 1, 1.5]; lampB doWatch [nqp select 0, nqp select 1, 1.5]; nqcx = (nqp select 0) - 15 * sin nqd; nqcz = (nqp select 1) - 15 * cos nqd; lichtPose = format [""%1 %2 %3 %4 -4"", nqcx, nqcz, (triTerrainHeight [nqcx, nqcz]) + 1.9, nqd]; lichtPoseOk = triFreeFlyPose lichtPose";
            class Effects {};
        };
    };
};
class Intro { randomSeed=1; };
class OutroWin { randomSeed=2; };
class OutroLoose { randomSeed=3; };
"@
$allScenes = [ordered]@{
    horizont = @{ mission = (New-Mission 'licht_horizont' (Day-Mission 10 '0.55')); pose = @('5025', '3725', '145', '0', '2') }
    # Ueber Wiese und Baumgruppen schraeg nach unten (06.11.: die Waldpose 5200 4250 80 lag in einer Krone).
    schatten = @{ mission = (New-Mission 'licht_schatten' (Day-Mission 11 '0.45')); pose = @('5025', '3725', '145', '0', '-35') }
    nacht    = @{ mission = (New-Mission 'licht_nacht' $nightBody); pose = @('5092', '3950', '65', '0', '-25') }
    krater   = @{ mission = (New-Mission 'licht_krater' $kraterBody); pose = @('5094', '4054', '6', '0', '-40')
                  env = @{ POSEIDON_FREEFLY_AGL = '1' } }
    # Kamera hinter der Reihe auf der Wiese (vor ihr steht ein Haus): Ruecklichter und die Lichtkegel nach vorn.
    fahrzeuge = @{ mission = (New-Mission 'licht_fahrzeuge' $fahrzeugBody); pose = @('5099', '4064', '5', '180', '-14')
                   env = @{ POSEIDON_FREEFLY_AGL = '1' } }
    # Hinter den beiden Soldaten, etwa auf Augenhoehe, Blick in ihre Lichtrichtung.
    # Startpose nur bis zur Umsetzung nach 3 s (Trigger oben); --vd 20000 wie in Olivers Startdatei
    # (sonst leben nur ~22 statt ~500 Laternenlichter).
    nogova   = @{ mission = (New-Mission 'licht_nogova' $nogovaBody 'noe'); pose = @('7845', '4422', '24', '10', '-8')
                  env = @{ POSEIDON_FLASHLIGHT_AI_NIGHT = '1' }; args = @('--vd', '20000') }
}
$allArms = [ordered]@{
    alt = @{ WGR_CLOUD_COMPOSITE_MS = '0'; WGR_SMOKE_COMPOSITE_MS = '0'; WGR_CLOUD_SUN_ANGULAR_RADIUS = '0.266'
             WGR_TAAU_ANTIFLICKER = '0'; WGR_RCAS_DENOISE = '0'; WGR_LOCAL_SHADOW_HERO = '0'
             WGR_LOCAL_SHADOW_STABLE = $null; WGR_LOCAL_SHADOW_STATS = '1' }
    neu = @{ WGR_CLOUD_COMPOSITE_MS = $null; WGR_SMOKE_COMPOSITE_MS = $null; WGR_CLOUD_SUN_ANGULAR_RADIUS = $null
             WGR_TAAU_ANTIFLICKER = $null; WGR_RCAS_DENOISE = $null; WGR_LOCAL_SHADOW_HERO = $null
             WGR_LOCAL_SHADOW_STABLE = $null; WGR_LOCAL_SHADOW_STATS = '1' }
}
# Einzeln abgeschaltet (Plan 18.11., Phase 1.2: Kosten je Neuerung): "neu" mit genau einer Neuerung aus.
foreach ($einzel in @(
        @('ohne_wolkenms', @{ WGR_CLOUD_COMPOSITE_MS = '0' }),
        @('ohne_rauchms', @{ WGR_SMOKE_COMPOSITE_MS = '0' }),
        @('ohne_weich', @{ WGR_CLOUD_SUN_ANGULAR_RADIUS = '0.266' }),
        @('ohne_flicker', @{ WGR_TAAU_ANTIFLICKER = '0'; WGR_RCAS_DENOISE = '0' }),
        @('ohne_hero', @{ WGR_LOCAL_SHADOW_HERO = '0' }),
        # Phase 4.4: LOCAL-SHADOW-STABLE aus (alte Zuordnung der Schattenkacheln), Kosten und Bild im Vergleich.
        @('ohne_stabil', @{ WGR_LOCAL_SHADOW_STABLE = '0'; WGR_LOCAL_SHADOW_STATS = '1' }))) {
    $m = @{}; foreach ($k in $allArms.neu.Keys) { $m[$k] = $null }
    foreach ($k in $einzel[1].Keys) { $m[$k] = $einzel[1][$k] }
    $allArms[$einzel[0]] = $m
}
foreach ($n in $Szenen) { if (-not $allScenes.Contains($n)) { throw "Unbekannte Szene: $n" } }
foreach ($n in $Arms) { if (-not $allArms.Contains($n)) { throw "Unbekannter Arm: $n" } }
$sceneMap = [ordered]@{}; foreach ($n in $Szenen) { $sceneMap[$n] = $allScenes[$n] }
$armMap = [ordered]@{}; foreach ($n in $Arms) { $armMap[$n] = $allArms[$n] }

$built = Join-Path $Bin 'BUILT-FROM.txt'
@{ built = $(if (Test-Path $built) { Get-Content $built } else { 'unbekannt' })
   exe = (Get-FileHash $exe).Hash; dll = (Get-FileHash $dll).Hash; game = $Game
   userDir = $(if ($UserDir -ne '') { $UserDir } else { 'Spieler-Standard' })
   graphics = $(if ($UserDir -ne '' -and (Test-Path (Join-Path $UserDir 'graphics.cfg'))) { Get-Content (Join-Path $UserDir 'graphics.cfg') } else { 'Spieler-Standard' })
   szenen = $Szenen; arms = $Arms; res = $Res; reps = $Reps
   started = (Get-Date).ToString('s') } | ConvertTo-Json | Set-Content (Join-Path $outRoot 'herkunft.json')

$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1' }
function Set-Env([hashtable]$vars) {
    foreach ($k in $vars.Keys) {
        if ($null -eq $vars[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
        else { Set-Item "Env:$k" $vars[$k] }
    }
}

function Get-ShotSpec([string]$dir) {
    $inv = [Globalization.CultureInfo]::InvariantCulture
    $spec = @("${Seconds}s:" + (Join-Path $dir 'shot.png'))
    for ($k = 1; $k -le $Serie; $k++) {
        $t = ($Seconds + $k * $SerieAbstand).ToString('0.###', $inv)
        $spec += "${t}s:" + (Join-Path $dir ('serie_{0:D2}.png' -f $k))
    }
    return ($spec -join ',')
}

function Invoke-Run([string]$name, [string]$w, [string]$h, [string]$mission, [string[]]$pose, [int]$limit, [string[]]$extra = @()) {
    $dir = Join-Path $outRoot $name
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $argv = @('--render=wgpu', '--window', "--width=$w", "--height=$h", '--dev', '-nosplash',
        '--test-mission', ('"' + $mission + '"'), '--test-world-freefly') + $pose + @(
        '--auto-screenshot', ('"' + (Get-ShotSpec $dir) + '"'),
        '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
        '--log-file', ('"' + (Join-Path $dir 'game.log') + '"')) + $extra
    Wait-Free
    Write-Host ("{0,-40} {1}x{2}" -f $name, $w, $h)
    $p = Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru
    $deadline = (Get-Date).AddSeconds($limit)
    $foreign = $false
    while (-not $p.HasExited) {
        if (Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue | Where-Object { $_.Id -ne $p.Id }) { $foreign = $true }
        if ((Get-Date) -gt $deadline) {
            Write-Warning "$name haengt - wird beendet"
            Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue
            'timeout' | Set-Content (Join-Path $dir 'TIMEOUT')
            break
        }
        Start-Sleep -Seconds 2
    }
    if ($foreign) {
        Write-Warning "$name kontaminiert: ein zweites OpenPoseidon lief mit"
        'zweites OpenPoseidon waehrend des Laufs' | Set-Content (Join-Path $dir 'KONTAMINIERT')
    }
    Start-Sleep -Seconds 3
    return $dir
}

function Read-Metrics([string]$dir) {
    $m = Join-Path $dir 'metrics.json'
    # Mit -Serie schreibt --capture-metrics eine Datei je Bild (metrics_0.json ...): die erste zaehlt.
    if (!(Test-Path $m)) { $m = Join-Path $dir 'metrics_0.json' }
    if (!(Test-Path $m)) { return $null }
    $j = Get-Content $m -Raw | ConvertFrom-Json
    # milliseconds = -1 heisst "in diesem Bild nicht gemessen" (Wasser-FFT, Planar, leere Kaskaden):
    # nicht mitzaehlen, sonst wird die Summe negativ (erster Lauf 06.11.).
    $valid = @($j.gpu_timings_ms | Where-Object { $_.milliseconds -ge 0 })
    $top = @($valid | Where-Object { $_.contained_by -eq -1 })
    $gpu = ($top | Measure-Object -Property milliseconds -Sum).Sum
    $sum = { param($pattern) ($valid | Where-Object { $_.name -match $pattern } | Measure-Object -Property milliseconds -Sum).Sum }
    $j.gpu_timings_ms | Select-Object index, name, milliseconds, contained_by, container |
        Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $dir 'regions.csv')
    $fps = $null; $cpu = $null
    if ($j.cpu_frame_phases_ms) { $fps = $j.cpu_frame_phases_ms.avg_fps; $cpu = $j.cpu_frame_phases_ms.frame_avg }
    $bad = (Test-Path (Join-Path $dir 'KONTAMINIERT')) -or (Test-Path (Join-Path $dir 'TIMEOUT'))
    return [pscustomobject]@{ gpu_frame_ms = $gpu; wolken_ms = (& $sum '^Sky: cloud composite$')
        rauch_ms = (& $sum '^(Smoke volume|Fire: march)'); schatten_ms = (& $sum '^(Shadow cascade|Shadows: local)')
        avg_fps = $fps; cpu_frame_ms = $cpu; bad = $bad }
}

$rows = New-Object System.Collections.Generic.List[object]
try {
    Set-Env $common
    foreach ($r in $Res) {
        $w, $h = $r.Split('x')
        foreach ($sn in $sceneMap.Keys) {
            if ($RefOnly -contains $sn -and $r -ne $Res[0]) { continue }
            for ($rep = 1; $rep -le $Reps; $rep++) {
                # Arme abwechselnd, damit Drift (Waerme, Hintergrund) alle gleich trifft.
                foreach ($an in $armMap.Keys) {
                    if ($StopFile -ne '' -and (Test-Path $StopFile)) { throw 'STOP: Messung abgebrochen' }
                    if ($sn -eq 'nacht' -and $an -ne 'neu') { continue }
                    Set-Env $armMap[$an]
                    $sceneEnv = @{ POSEIDON_FLASHLIGHT_AI_NIGHT = $null; POSEIDON_FREEFLY_AGL = $null }
                    if ($sceneMap[$sn].env) { foreach ($k in $sceneMap[$sn].env.Keys) { $sceneEnv[$k] = $sceneMap[$sn].env[$k] } }
                    Set-Env $sceneEnv
                    $name = "${r}_${sn}_${an}_$rep"
                    $extra = @(); if ($sceneMap[$sn].args) { $extra = $sceneMap[$sn].args }
                    $dir = Invoke-Run $name $w $h $sceneMap[$sn].mission $sceneMap[$sn].pose ($Seconds + 150) $extra
                    $m = Read-Metrics $dir
                    $rows.Add([pscustomobject]@{ lauf = $name; aufloesung = $r; szene = $sn; arm = $an; wdh = $rep
                        gpu_frame_ms = $(if ($m) { $m.gpu_frame_ms } else { $null })
                        wolken_ms = $(if ($m) { $m.wolken_ms } else { $null })
                        rauch_ms = $(if ($m) { $m.rauch_ms } else { $null })
                        schatten_ms = $(if ($m) { $m.schatten_ms } else { $null })
                        fps = $(if ($m) { $m.avg_fps } else { $null })
                        cpu_frame_ms = $(if ($m) { $m.cpu_frame_ms } else { $null })
                        kontaminiert = $(if ($m) { $m.bad } else { $true }) })
                    $rows | Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $outRoot 'summary.csv')
                }
            }
        }
    }
}
finally {
    Set-Env $allArms.neu
    Set-Env @{ POSEIDON_FLASHLIGHT_AI_NIGHT = $null; POSEIDON_FREEFLY_AGL = $null }
}

# Validierungsfehler der neuen MSAA-Pipelines o. ae. aus allen Logs sammeln.
Get-ChildItem $outRoot -Recurse -Filter 'game.log' -ErrorAction SilentlyContinue |
    Select-String -Pattern 'Validation Error|panicked at|DeviceLost|wgpu error' |
    ForEach-Object { "$($_.Path): $($_.Line)" } | Set-Content (Join-Path $outRoot 'fehler.txt')

$mid = { param($a) if ($a.Count -eq 0) { $null } elseif ($a.Count % 2) { $a[[int][math]::Floor($a.Count / 2)] } else { ($a[$a.Count / 2 - 1] + $a[$a.Count / 2]) / 2 } }
$med = foreach ($g in ($rows | Where-Object { $null -ne $_.gpu_frame_ms -and -not $_.kontaminiert } | Group-Object aufloesung, szene, arm)) {
    $col = { param($n) @($g.Group | ForEach-Object { [double]$_.$n } | Sort-Object) }
    $f = $g.Group[0]
    [pscustomobject]@{ aufloesung = $f.aufloesung; szene = $f.szene; arm = $f.arm; laeufe = $g.Count
        gpu_frame_ms = [math]::Round((& $mid (& $col 'gpu_frame_ms')), 2)
        wolken_ms = [math]::Round((& $mid (& $col 'wolken_ms')), 3)
        rauch_ms = [math]::Round((& $mid (& $col 'rauch_ms')), 3)
        schatten_ms = [math]::Round((& $mid (& $col 'schatten_ms')), 3) }
}
$med | Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $outRoot 'median.csv')
$med | Format-Table -AutoSize | Out-String | Write-Host
Write-Host "Fertig. Ergebnis: $outRoot"
