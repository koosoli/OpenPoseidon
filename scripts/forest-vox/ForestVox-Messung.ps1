# FOREST-VOX A/B-Messung (Wald-Voxel-Volumen) fuer den Haupt-PC.
#
# Laeuft mit einem CI-Build (OpenPoseidon.exe + wgpu_renderer.dll aus dem ZIP des Branches
# MrDudeX-wgpu-forest-vox) in .\bin neben diesem Skript, gegen die Spieldaten in -Game.
# Die Grafikeinstellungen des Spielers bleiben unangetastet (graphics.cfg wird NICHT geschrieben).
#
# Alle Schalter werden ausdruecklich gesetzt: seit Olis bf99cf54 (04.11.) ist FOREST-VOX standard-
# maessig AN und das Material-Licht ebenso; "nicht gesetzt" hiesse dort also "an". =0/=1 meinen in
# alten und neuen Builds dasselbe.
# Arme:   aus            = WGR_FOREST_VOX=0
#         an             = WGR_FOREST_VOX=1 (mit Leerraum-Ueberspringen und Material-Licht)
#         an_ohneSkip    = WGR_FOREST_VOX=1, WGR_FOREST_VOX_SKIP=0 (ohne Leerraum-Ueberspringen; seit
#                          05.11. Standard, in neuen Builds gleich "an")
#         an_mitSkip     = WGR_FOREST_VOX=1, WGR_FOREST_VOX_SKIP=1 (mit Ueberspringen; auf Anforderung)
#         an_ohneMaterial= WGR_FOREST_VOX=1, WGR_FOREST_VOX_MATERIAL=0 (ohne Material-Licht; in Builds
#                          vor bf99cf54 gleich "an"; nur auf Anforderung, nur 1920x1080)
#         an_baeume      = WGR_FOREST_VOX=1, WGR_FOREST_VOX_TREES=1 (auch Einzelbaeume/Buesche;
#                          nur 1920x1080)
#   Darstellungsmodi (claude/wald-gesamtplan.md 2a; nur auf Anforderung, nur 1920x1080):
#         orig           = OP_HEDGES=0, WGR_FOREST_VOX=0: keine Modell-Umleitungen des Visual-Packs (SW-Vegetation-Baeume,
#                          umgezielte Waldbloecke, Hecken) -> Original-Modelle, "Original pur"
#         orig_an        = OP_HEDGES=0 + WGR_FOREST_VOX=1: Original-Waldbloecke als Volumen
#         orig_an_baeume = OP_HEDGES=0 + WGR_FOREST_VOX=1 + WGR_FOREST_VOX_TREES=1:
#                          "Originaloptik + Effekte" (auch Original-Einzelbaeume als Volumen)
#   W6-E1 (nahe Baeume, auf Anforderung, Pose baum_nah): an_hart (WGR_FOLIAGE_A2C=0), karten (OP_TREES=1,
#         eigene Baeume), karten_1s (+ WGR_CROWN_DOUBLE_SIDED=0), karten_hart (+ WGR_FOLIAGE_A2C=0).
#         Ohne Visual-Pack im Spielordner sind orig* gleich aus/an/an_baeume; ob es geladen war,
#         steht je Lauf in summary.csv (umleitungen = Zahl aus "Model redirects: N" im game.log).
#   Prozedurale Baeume (PTREE-001/LEAFFALL-001, mit MODS=packs\@OP_ForestUpgrade): stock, stock_ohneLaub,
#         ptree, ptree_ohneLaub, ptree_vox, ptree_laubsturm, ptree_herbst, ptree_winter, ptree_datum (siehe $allArms).
#         Alle Arme ausser ptree_datum setzen OP_TREE_SEASON (Standard summer), unabhaengig vom Missionsdatum.
#         Jeder Arm ohne eigene Baeume setzt OP_TREES=0 (seit 3310ebcd sind sie sonst an).
#   Sichtpruefung: -SmokeArms/-SmokePoses (Bildserie, 8 Bilder im Abstand von 0,5 s).
#   Vor jedem Lauf: nvidia-smi.txt im Laufordner; fremde GPU-Nutzer (-GpuBusyPct) werden abgewartet,
#         waehrend des Laufs machen sie ihn kontaminiert (GPU-FREMD.txt).
# Posen (Freiflug, Everon, aus docs/handover/FOREST-VOX-HANDOVER.md):
#         nah  5200 4250  80  0   3   (im Wald; prueft das 250-m-Gate)
#         rand 5025 3725 145  0  -5   (Waldrand mit Fernblick)
#         luft 4500 2700 350 25 -15   (von oben; Blockgitter-Streifen)
#         baum_nah 6038 5800 90 0 5 / baum_dicht 6038 5807 90 0 15 (Einzelbaum "str buk" aus 18 / 11 m)
# Aufloesungen: 1920x1080 (Referenz), 2560x1080, 5120x1440, im Fenster.
# Zusaetzlich: ein Flug ueber die 250-m-Naht (nur "an", 1920x1080), 16 Bilder fuer die Sichtpruefung.
#
# Ergebnis: .\ergebnis_<Zeit>\ mit je Lauf metrics.json, game.log, shot.png sowie
#           summary.csv (alle Laeufe) und median.csv (Median je Aufloesung/Pose/Arm).
#           Ein Lauf, waehrend dessen ein zweites OpenPoseidon lief, steht als kontaminiert=True
#           in summary.csv und zaehlt nicht in median.csv.
# Der Testwaechter (watch.ps1/go.ps1) ruft dieses Skript mit -OutRoot, -UserDir, -WaitFree und
# -StopFile auf; per Doppelklick laeuft es wie bisher.
param(
    [string]$Bin = (Join-Path $PSScriptRoot 'bin'),
    # Standard: der Remastered-Ordner neben diesem Ordner (Haupt-PC H:\..., Laptop C:\Program Files (x86)\...).
    [string]$Game = (Join-Path (Split-Path $PSScriptRoot -Parent) 'Remastered'),
    [string[]]$Res = @('1920x1080', '2560x1080', '5120x1440'),
    [int]$Reps = 2,
    [int]$Seconds = 40,
    [switch]$NoSeam,
    [string[]]$Poses = @('nah', 'rand', 'luft'),
    [string[]]$Arms = @('aus', 'an', 'an_baeume'),
    # Arme, die nur in der ersten Aufloesung von -Res laufen (Referenz).
    [string[]]$RefOnlyArms = @('an_ohneMaterial', 'an_baeume', 'an_baeume_ohneMaterial', 'an_baeume_mitMaterial', 'orig', 'orig_an', 'orig_an_baeume', 'an_hart', 'karten', 'karten_1s', 'karten_hart'),
    [string]$OutRoot = '',
    # Privates Benutzerverzeichnis (POSEIDON_USER_DIR); leer = das normale des Spielers.
    [string]$UserDir = '',
    # Sekunden, die auf ein fremdes OpenPoseidon gewartet wird (0 = sofort abbrechen).
    [int]$WaitFree = 0,
    # Existiert diese Datei, endet die Messung nach dem laufenden Lauf.
    [string]$StopFile = '',
    # CWA-Ordner: vor jedem Lauf auch auf andere _OpenPoseidon-*-Waechter mitten in einem Auftrag
    # warten (request.running / auftrag.running juenger als StaleHours), damit die Messung nicht in
    # deren Pausen zwischen zwei Laeufen hineinstartet. Leer = nur auf Spielprozesse achten.
    [string]$CwaRoot = '',
    [double]$StaleHours = 8,
    # LOD-Regler festhalten (POSEIDON_LOD_FIX): sonst schwankt lod_inv_width je Lauf (0,012..0,067)
    # und verschiebt, wie viel Wald Volumen ist und welche Baum-LODs gezeichnet werden -- die Arme
    # waeren nicht vergleichbar. 0.05 wie Olis Kostenmessung (FOREST-VOX-HANDOVER.md); leer = Regler
    # wie im Spiel.
    [string]$LodFix = '0.05',
    # Zusaetzliche Mod-Ordner fuer --mod (Semikolon-getrennt), z. B. das Paket @OP_ForestUpgrade fuer W6-E1
    # aus dem Waechter-Ordner, ohne es in den Spielordner zu legen. Leer = keine.
    [string]$Mods = '',
    # Sichtpruefung (Bildserie statt Messung): je Arm in -SmokeArms und Pose in -SmokePoses ein Lauf in
    # der ersten Aufloesung mit 8 Bildern im Abstand von 0,5 s ab -Seconds (fallendes Laub, Blatt-Flattern,
    # Schatten im Wind). Leer = keine.
    [string[]]$SmokeArms = @(),
    [string[]]$SmokePoses = @('baum_nah', 'baum_dicht'),
    # Ein anderer Prozess mit mehr als so viel Prozent 3D-Last auf der GPU (Windows-Leistungsdaten je
    # Prozess, dazu nvidia-smi) gilt als fremder GPU-Nutzer: vor dem Lauf wird gewartet, waehrend des
    # Laufs ist er kontaminiert. Am 05.11. hat ein zweites Spiel (Ride-Win64-Shipping.exe) eine A/B von
    # Oli wertlos gemacht (65-137 ms in beiden Armen). 0 = nicht pruefen.
    [double]$GpuBusyPct = 15
)
$ErrorActionPreference = 'Stop'
$inv = [Globalization.CultureInfo]::InvariantCulture
# go.ps1 reicht eine leere Liste als $null durch (eine Funktion, die @() liefert, liefert $null)
$SmokeArms = @($SmokeArms | Where-Object { $_ })
$SmokePoses = @($SmokePoses | Where-Object { $_ })
$RefOnlyArms = @($RefOnlyArms | Where-Object { $_ })

$exe = Join-Path $Bin 'OpenPoseidon.exe'
$dll = Join-Path $Bin 'wgpu_renderer.dll'
foreach ($f in @($exe, $dll)) { if (!(Test-Path -LiteralPath $f)) { throw "Fehlt: $f (CI-ZIP nach .\bin entpacken)" } }
if (!(Test-Path -LiteralPath $Game)) { throw "Spielordner fehlt: $Game" }
if ((Get-Item $exe).LastWriteTimeUtc.ToString('yyyyMMddHH') -ne (Get-Item $dll).LastWriteTimeUtc.ToString('yyyyMMddHH')) {
    Write-Warning 'OpenPoseidon.exe und wgpu_renderer.dll haben unterschiedliche Zeitstempel - stammen sie aus demselben ZIP?'
}
# Ein Spiel zur Zeit: ein fremdes OpenPoseidon (Spieler oder andere Sitzung) wird abgewartet.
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
# Fremde GPU-Nutzer: 3D/Compute-Last je Prozess aus den Windows-Leistungsdaten (WMI-Klasse, auf deutschem
# Windows gleich benannt, anders als die Leistungsindikator-Pfade). dwm/csrss zeichnen den Desktop und
# zaehlen nicht. Ohne die Klasse bleibt nvidia-smi: GPU-Last insgesamt, nur solange kein eigenes Spiel laeuft.
$nvsmi = (Get-Command nvidia-smi -ErrorAction SilentlyContinue).Source
function Get-GpuUsers([int[]]$exclude = @()) {
    if ($GpuBusyPct -le 0) { return @() }
    $by = @{}
    try {
        foreach ($r in Get-CimInstance Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine -ErrorAction Stop) {
            if ($r.Name -match '^pid_(\d+)_.*engtype_(3D|Compute)') { $p = [int]$matches[1]; $by[$p] = [double]$by[$p] + [double]$r.UtilizationPercentage }
        }
    } catch {
        if ($nvsmi -and $exclude.Count -eq 0) {
            $u = (& $nvsmi --query-gpu=utilization.gpu --format=csv,noheader,nounits 2>$null | Select-Object -First 1)
            if ($u -and [double]$u -ge $GpuBusyPct) { return @("GPU $u % (nvidia-smi)") }
        }
        return @()
    }
    @(foreach ($p in $by.Keys) {
        if ($exclude -contains $p -or $by[$p] -lt $GpuBusyPct) { continue }
        $n = (Get-Process -Id $p -ErrorAction SilentlyContinue).ProcessName
        if (-not $n -or $n -in @('dwm', 'csrss', 'Idle', 'System')) { continue }
        '{0} (pid {1}) {2:N0} %' -f $n, $p, $by[$p]
    })
}
function Save-NvidiaSmi([string]$file) {
    if ($nvsmi) { & $nvsmi 2>&1 | Out-File -Encoding utf8 $file; & $nvsmi --query-gpu=name,utilization.gpu,memory.used,temperature.gpu,clocks.sm,power.draw --format=csv 2>&1 | Out-File -Append -Encoding utf8 $file }
}
function Wait-Free {
    $deadline = (Get-Date).AddSeconds($WaitFree)
    $said = $false
    while ($true) {
        $gpu = @()
        $busy = (Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue) -or (Test-SiblingBusy)
        if (-not $busy) {
            # zweimal im Abstand von 3 s: ein kurzer Ausschlag (Fenster neu zeichnen) haelt nicht auf
            $gpu = @(Get-GpuUsers)
            if ($gpu.Count) { Start-Sleep -Seconds 3; $gpu = @(Get-GpuUsers) }
        }
        if (-not $busy -and $gpu.Count -eq 0) { return }
        $what = if ($gpu.Count) { 'fremder GPU-Nutzer: ' + ($gpu -join ', ') } else { 'OpenPoseidon oder anderer Waechter' }
        if ($WaitFree -le 0) { throw "Belegt ($what). Bitte erst beenden." }
        if ((Get-Date) -gt $deadline) { throw "Nach $WaitFree s immer noch belegt ($what)." }
        if (-not $said) { Write-Host "Warte: $what ..."; $said = $true }
        Start-Sleep -Seconds 10
    }
}
$null = Get-GpuUsers  # die formatierten Leistungsdaten brauchen eine erste Abfrage als Bezug
Wait-Free
if ($UserDir -ne '') {
    New-Item -ItemType Directory -Force -Path $UserDir | Out-Null
    $env:POSEIDON_USER_DIR = $UserDir
}

$mission = Join-Path $PSScriptRoot 'perf_field.eden'
if (!(Test-Path -LiteralPath (Join-Path $mission 'mission.sqm'))) { throw "Mission fehlt: $mission\mission.sqm" }

$stamp = Get-Date -Format 'yyyyMMdd-HHmm'
$outRoot = if ($OutRoot -ne '') { $OutRoot } else { Join-Path $PSScriptRoot "ergebnis_$stamp" }
New-Item -ItemType Directory -Force -Path $outRoot | Out-Null
$built = Join-Path $Bin 'BUILT-FROM.txt'
# Welche Inhaltspakete der Spielordner hat: die Modell-Umleitungen (SW-Vegetation-Baeume, Waldbloecke,
# Hecken) kommen aus dem Visual-Pack, und davon haengt ab, was FOREST-VOX backt.
$packs = @(foreach ($d in @('assets\Mods', 'Mods')) {
    $root = Join-Path $Game $d
    if (Test-Path $root) {
        Get-ChildItem $root -Directory -Filter '@OP_*' -ErrorAction SilentlyContinue | ForEach-Object {
            $pbos = @(Get-ChildItem $_.FullName -Recurse -Filter '*.pbo' -File -ErrorAction SilentlyContinue)
            "{0}\{1}: {2} PBO, {3:N0} KB, neueste {4}" -f $d, $_.Name, $pbos.Count, (($pbos | Measure-Object Length -Sum).Sum / 1KB),
                $(if ($pbos) { ($pbos | Sort-Object LastWriteTime -Descending | Select-Object -First 1).LastWriteTime.ToString('s') } else { '-' })
        }
    }
})
# [IO.File]::ReadAllLines statt Get-Content: dessen Zeilen tragen PSPath & Co., die ConvertTo-Json in
# Windows PowerShell 5 als Objekte mitschreibt.
@{ built = $(if (Test-Path $built) { [IO.File]::ReadAllLines($built) } else { 'unbekannt' })
   exe = (Get-FileHash $exe).Hash; dll = (Get-FileHash $dll).Hash; game = $Game
   userDir = $(if ($UserDir -ne '') { $UserDir } else { 'Spieler-Standard' })
   graphics = $(if ($UserDir -ne '' -and (Test-Path (Join-Path $UserDir 'graphics.cfg'))) { [IO.File]::ReadAllLines((Join-Path $UserDir 'graphics.cfg')) } else { 'Spieler-Standard' })
   packs = $(if ($packs) { $packs } else { 'keine @OP_*-Pakete' })
   lodFix = $(if ($LodFix -ne '') { $LodFix } else { 'Regler (wie im Spiel)' })
   mods = $(if ($Mods -ne '') { $Mods } else { 'keine' })
   poses = $Poses; arms = $Arms; res = $Res; reps = $Reps; smokeArms = $SmokeArms; smokePoses = $SmokePoses
   gpu = $(if ($nvsmi) { @(& $nvsmi --query-gpu=name,driver_version,memory.total --format=csv,noheader 2>$null) } else { 'nvidia-smi fehlt' })
   started = (Get-Date).ToString('s') } | ConvertTo-Json | Set-Content (Join-Path $outRoot 'herkunft.json')

$allPoses = [ordered]@{
    nah  = @('5200', '4250', '80', '0', '3')
    rand = @('5025', '3725', '145', '0', '-5')
    luft = @('4500', '2700', '350', '25', '-15')
    # Einzelbaum ("str buk" bei x 6038,7 / z 5817,6, Boden 87,6 m) aus ~18 m, fuer W6-E1
    baum_nah = @('6038', '5800', '90', '0', '5')
    # derselbe Baum aus ~11 m, leicht nach oben: Einzelblaetter, Blattfarbe, fallendes Laub vor dem Himmel
    baum_dicht = @('6038', '5807', '90', '0', '15')
}
# Jeder Arm setzt ALLE Schalter in $armKeys (nicht genannte = nicht gesetzt = Build-Standard), ausser
# OP_TREES: seit Olis 3310ebcd (05.11.) sind die generierten Baeume des Pakets @OP_ForestUpgrade ohne
# OP_TREES an. Damit "Original-Baeume" in alten und neuen Builds dasselbe heisst, setzt jeder Arm
# OP_TREES=0, wenn er die eigenen Baeume nicht ausdruecklich will (OP_TREES=1). Ohne geladenes Paket
# (MODS) aendert OP_TREES nichts.
$armKeys = @('WGR_FOREST_VOX', 'WGR_FOREST_VOX_SKIP', 'WGR_FOREST_VOX_MATERIAL', 'WGR_FOREST_VOX_TREES', 'OP_HEDGES', 'OP_TREES',
    'WGR_CROWN_DOUBLE_SIDED', 'WGR_FOLIAGE_A2C', 'WGR_FOREST_VOX_TREE_MATERIAL', 'WGR_LEAF_FALL', 'WGR_LEAF_FALL_RATE', 'WGR_LEAF_FALL_REF',
    'OP_TREE_SEASON', 'OP_FAB_TREES')
# OP_TREE_SEASON ebenso: SEASON-LEAVES nimmt sonst das Missionsdatum, und perf_field.eden spielt am
# 9. April (Tag 99: 55 % Laub). Gemessen wird der volle Sommer-Kronenstand, also der teuerste Fall;
# ptree_datum zeigt das Missionsdatum, ptree_herbst/ptree_winter die Jahreszeiten.
function Arm([hashtable]$set) {
    $h = @{}
    foreach ($k in $armKeys) { $h[$k] = $null }
    $h.OP_TREES = '0'
    $h.OP_FAB_TREES = '0'
    $h.OP_TREE_SEASON = 'summer'
    foreach ($k in $set.Keys) { $h[$k] = $set[$k] }
    return $h
}
$allArms = [ordered]@{
    aus             = Arm @{ WGR_FOREST_VOX = '0' }
    an              = Arm @{ WGR_FOREST_VOX = '1' }
    an_ohneSkip     = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_SKIP = '0' }
    an_mitSkip      = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_SKIP = '1' }
    an_ohneMaterial = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_MATERIAL = '0' }
    an_baeume       = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_TREES = '1' }
    # Tonfrage Einzelbaeume: die Original-str*-Baeume tragen Material-Diffus ~0,25, das Material-Licht
    # (Standard seit bf99cf54) daempft damit die Sonne im Volumen auf ein Viertel.
    # seit dem 05.11. bekommen Einzelbaeume das Material-Licht nicht mehr; =1 gibt es ihnen zurueck
    an_baeume_mitMaterial  = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_TREES = '1'; WGR_FOREST_VOX_TREE_MATERIAL = '1' }
    an_baeume_ohneMaterial = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_TREES = '1'; WGR_FOREST_VOX_MATERIAL = '0' }
    orig            = Arm @{ WGR_FOREST_VOX = '0'; OP_HEDGES = '0' }
    orig_an         = Arm @{ WGR_FOREST_VOX = '1'; OP_HEDGES = '0' }
    orig_an_baeume  = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOREST_VOX_TREES = '1'; OP_HEDGES = '0' }
    # W6-E1 (claude/wald-w6-einzelblatt-entwurf.md): Kosten naher Baeume. karten* brauchen das Paket
    # @OP_ForestUpgrade (MODS), sonst sind sie gleich "an".
    an_hart         = Arm @{ WGR_FOREST_VOX = '1'; WGR_FOLIAGE_A2C = '0' }
    karten          = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1' }
    karten_1s       = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_CROWN_DOUBLE_SIDED = '0' }
    karten_hart     = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_FOLIAGE_A2C = '0' }
    # PTREE-001 / LEAFFALL-001 (docs/handover/PROCEDURAL-TREES-HANDOVER.md), mit MODS=packs\@OP_ForestUpgrade:
    #   stock           Original-Baeume (OP_TREES=0), fallendes Laub an (Standard)
    #   stock_ohneLaub  dazu WGR_LEAF_FALL=0: was das fallende Laub kostet
    #   ptree           generierte Baeume (hybride Einzelblaetter), fallendes Laub an
    #   ptree_ohneLaub  dazu WGR_LEAF_FALL=0
    #   ptree_vox       dazu WGR_FOREST_VOX_TREES=1: generierte Baeume in der Ferne als Volumen
    #   ptree_laubsturm Sichtpruefung: 10-mal so viel Laub, auch bei wenig Wind (nicht zum Messen)
    #   ptree_herbst / ptree_winter   OP_TREE_SEASON (weniger Blaetter; erst ab dem Build, der es kennt)
    #   stock_1s / ptree_1s  dazu WGR_CROWN_DOUBLE_SIDED=0 (Cutouts mit Rueckseiten-Culling): die generierten
    #                   Baeume haben jede Karte und jedes Blatt zweimal (Vorder- und Rueckseite, deckungsgleich),
    #                   und der GPU-Pfad zeichnet Cutouts ohne Culling -- (ptree - ptree_1s) - (stock - stock_1s)
    #                   ist, was die doppelten Seiten kosten (06.11.)
    stock           = Arm @{ WGR_FOREST_VOX = '1' }
    stock_ohneLaub  = Arm @{ WGR_FOREST_VOX = '1'; WGR_LEAF_FALL = '0' }
    ptree           = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1' }
    ptree_ohneLaub  = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_LEAF_FALL = '0' }
    ptree_vox       = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_FOREST_VOX_TREES = '1' }
    ptree_laubsturm = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_LEAF_FALL_RATE = '600'; WGR_LEAF_FALL_REF = '0.2' }
    ptree_herbst    = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_TREE_SEASON = 'autumn' }
    ptree_winter    = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_TREE_SEASON = 'winter' }
    # FAB-TREES (06.11.): die Megaplants-Form mit unseren Blaettern und Rinde (Paket @OP_FabTrees, MODS=...;
    # packs\@OP_FabTrees), ueber den generierten Baeumen (OP_TREES=1 fuer die Arten ohne Fab-Baum)
    fab             = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_FAB_TREES = '1' }
    fab_1s          = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_FAB_TREES = '1'; WGR_CROWN_DOUBLE_SIDED = '0' }
    fab_herbst      = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_FAB_TREES = '1'; OP_TREE_SEASON = 'autumn' }
    ptree_datum     = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; OP_TREE_SEASON = $null }
    stock_1s        = Arm @{ WGR_FOREST_VOX = '1'; WGR_CROWN_DOUBLE_SIDED = '0' }
    ptree_1s        = Arm @{ WGR_FOREST_VOX = '1'; OP_TREES = '1'; WGR_CROWN_DOUBLE_SIDED = '0' }
}
foreach ($n in $Poses) { if (-not $allPoses.Contains($n)) { throw "Unbekannte Pose: $n" } }
foreach ($n in $Arms + $SmokeArms) { if (-not $allArms.Contains($n)) { throw "Unbekannter Arm: $n" } }
foreach ($n in $SmokePoses) { if ($SmokeArms.Count -and -not $allPoses.Contains($n)) { throw "Unbekannte Pose: $n" } }
# (eigene Namen: PowerShell unterscheidet nicht zwischen $poses und dem Parameter $Poses)
$poseMap = [ordered]@{}; foreach ($n in $Poses) { $poseMap[$n] = $allPoses[$n] }
$armMap = [ordered]@{}; foreach ($n in $Arms) { $armMap[$n] = $allArms[$n] }
$common = @{ POSEIDON_NO_LLM = '1'; POSEIDON_VSYNC = '0'; POSEIDON_FPS_CAP = '0'; WGR_GPU_REGIONS_ALL = '1'
    POSEIDON_LOD_FIX = $(if ($LodFix -ne '') { $LodFix } else { $null }) }

function Set-Env([hashtable]$vars) {
    foreach ($k in $vars.Keys) {
        if ($null -eq $vars[$k]) { Remove-Item "Env:$k" -ErrorAction SilentlyContinue }
        else { Set-Item "Env:$k" $vars[$k] }
    }
}

# Ein Lauf: startet das Spiel im Freiflug, nimmt Bilder (das letzte schliesst das Spiel) und
# schreibt metrics.json beim jeweiligen Bild. Haengt ein Lauf, wird er nach Frist beendet.
function Invoke-Run([string]$name, [string]$w, [string]$h, [string[]]$pose, [string]$shots, [int]$limit) {
    $dir = Join-Path $outRoot $name
    New-Item -ItemType Directory -Force -Path $dir | Out-Null
    $argv = @('--render=wgpu', '--window', "--width=$w", "--height=$h", '--dev', '-nosplash',
        '--test-mission', ('"' + $mission + '"'), '--test-world-freefly') + $pose + @(
        '--auto-screenshot', ('"' + $shots.Replace('{d}', $dir) + '"'),
        '--capture-metrics', ('"' + (Join-Path $dir 'metrics.json') + '"'),
        '--log-file', ('"' + (Join-Path $dir 'game.log') + '"'))
    if ($Mods -ne '') { $argv += @('--mod', ('"' + $Mods + '"')) }
    Wait-Free
    Save-NvidiaSmi (Join-Path $dir 'nvidia-smi.txt')
    Write-Host ("{0,-40} {1}x{2}" -f $name, $w, $h)
    $p = Start-Process -FilePath $exe -WorkingDirectory $Game -ArgumentList $argv -PassThru
    # Statt nur zu warten alle 2 s nachsehen, ob ein ZWEITES OpenPoseidon laeuft: zwei Spiele
    # nehmen sich gegenseitig die GPU, und der Lauf misst dann nichts Brauchbares. Alle 10 s dazu
    # die GPU-Last der anderen Prozesse.
    $deadline = (Get-Date).AddSeconds($limit)
    $foreign = $false
    $gpuForeign = @()
    $tick = 0
    while (-not $p.HasExited) {
        if (Get-Process -Name OpenPoseidon -ErrorAction SilentlyContinue | Where-Object { $_.Id -ne $p.Id }) { $foreign = $true }
        $tick++
        if ($tick % 5 -eq 0) { $g = @(Get-GpuUsers @($p.Id)); if ($g.Count) { $gpuForeign += $g } }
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
    if ($gpuForeign.Count) {
        # zwei Proben derselben Art sind kein Zufall mehr; eine einzelne wird nur vermerkt
        $names = @($gpuForeign | ForEach-Object { ($_ -split ' \(pid')[0] } | Group-Object | Sort-Object Count -Descending)
        ($gpuForeign | Select-Object -Unique) | Set-Content (Join-Path $dir 'GPU-FREMD.txt')
        if ($names[0].Count -ge 2) {
            Write-Warning "$name kontaminiert: fremder GPU-Nutzer ($($names[0].Name))"
            "fremder GPU-Nutzer waehrend des Laufs: $(($gpuForeign | Select-Object -Unique) -join '; ')" | Add-Content (Join-Path $dir 'KONTAMINIERT')
        }
    }
    Start-Sleep -Seconds 3
    return $dir
}

function Read-Metrics([string]$dir) {
    $m = Join-Path $dir 'metrics.json'
    if (!(Test-Path $m)) { return $null }
    $j = Get-Content $m -Raw | ConvertFrom-Json
    # Nicht gemessene Regionen stehen mit -1 ms in der Datei (am 05.11. ergab die Summe deshalb -30 ms).
    $valid = @($j.gpu_timings_ms | Where-Object { $_.milliseconds -ge 0 })
    $total = $valid | Where-Object { $_.name -eq 'GPU frame total' } | Select-Object -First 1
    $gpu = if ($total) { $total.milliseconds } else { ($valid | Where-Object { $_.contained_by -eq -1 } | Measure-Object -Property milliseconds -Sum).Sum }
    $colour = $valid | Where-Object { $_.name -eq '[container] 3D colour sub-pass' } | Select-Object -First 1
    $vox = if ($colour) { $colour.milliseconds } else { ($valid | Where-Object { $_.name -match 'colour|color' -and -not $_.container } | Measure-Object -Property milliseconds -Sum).Sum }
    $pre = $valid | Where-Object { $_.name -eq '[container] Prepass pass total' } | Select-Object -First 1
    $j.gpu_timings_ms | Select-Object index, name, milliseconds, contained_by, container |
        Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $dir 'regions.csv')
    $fps = $null; $cpu = $null
    $p95 = $null
    if ($j.cpu_frame_phases_ms) { $fps = $j.cpu_frame_phases_ms.avg_fps; $cpu = $j.cpu_frame_phases_ms.frame_avg; $p95 = $j.cpu_frame_phases_ms.frame_p95 }
    $log = Join-Path $dir 'game.log'
    $live = Select-String -Path $log -Pattern 'FOREST-VOX live' -SimpleMatch -Quiet -ErrorAction SilentlyContinue
    # Visual-Pack geladen? ("Model redirects: N stock models replaced ..."; fehlt die Zeile, gab es kein Pack)
    $redir = Select-String -Path $log -Pattern 'Model redirects: (\d+) stock models replaced' -ErrorAction SilentlyContinue | Select-Object -First 1
    $redirects = if ($redir) { [int]$redir.Matches[0].Groups[1].Value } else { 0 }
    $bricks = @(Select-String -Path $log -Pattern 'FOREST-VOX brick .*: far level' -ErrorAction SilentlyContinue).Count
    $refused = @(Select-String -Path $log -Pattern 'FOREST-VOX brick refused' -SimpleMatch -ErrorAction SilentlyContinue).Count
    $bad = (Test-Path (Join-Path $dir 'KONTAMINIERT')) -or (Test-Path (Join-Path $dir 'TIMEOUT'))
    return [pscustomobject]@{ gpu_frame_ms = $gpu; colour_regions_ms = $vox; prepass_ms = $(if ($pre) { $pre.milliseconds } else { $null })
        avg_fps = $fps; cpu_frame_ms = $cpu; frame_p95_ms = $p95; vox_live = [bool]$live
        redirects = $redirects; bricks = $bricks; refused = $refused; bad = $bad }
}

$rows = New-Object System.Collections.Generic.List[object]
try {
    Set-Env $common
    foreach ($r in $Res) {
        $w, $h = $r.Split('x')
        foreach ($pn in $poseMap.Keys) {
            for ($rep = 1; $rep -le $Reps; $rep++) {
                # Arme abwechselnd, damit Drift (Waerme, Hintergrund) alle gleich trifft.
                foreach ($an in $armMap.Keys) {
                    if ($StopFile -ne '' -and (Test-Path $StopFile)) { throw 'STOP: Messung abgebrochen' }
                    if ($RefOnlyArms -contains $an -and $r -ne $Res[0]) { continue }
                    Set-Env $armMap[$an]
                    $name = "${r}_${pn}_${an}_$rep"
                    $dir = Invoke-Run $name $w $h $poseMap[$pn] ("${Seconds}s:{d}\shot.png") ($Seconds + 150)
                    $m = Read-Metrics $dir
                    $rows.Add([pscustomobject]@{ lauf = $name; aufloesung = $r; pose = $pn; arm = $an; wdh = $rep
                        gpu_frame_ms = $(if ($m) { $m.gpu_frame_ms } else { $null })
                        farbe_ms = $(if ($m) { $m.colour_regions_ms } else { $null })
                        fps = $(if ($m) { $m.avg_fps } else { $null })
                        cpu_frame_ms = $(if ($m) { $m.cpu_frame_ms } else { $null })
                        p95_ms = $(if ($m) { $m.frame_p95_ms } else { $null })
                        vorpass_ms = $(if ($m) { $m.prepass_ms } else { $null })
                        vox_aktiv = $(if ($m) { $m.vox_live } else { $false })
                        umleitungen = $(if ($m) { $m.redirects } else { $null })
                        bricks = $(if ($m) { $m.bricks } else { $null })
                        abgelehnt = $(if ($m) { $m.refused } else { $null })
                        kontaminiert = $(if ($m) { $m.bad } else { $true }) })
                    $rows | Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $outRoot 'summary.csv')
                }
            }
        }
    }
    if (!$NoSeam) {
        # Naht-Flug: 300 m suedlich der Rand-Pose starten und ab 30 s mit 10 m/s nach Norden
        # fliegen; alle 2 s ein Bild. Ein "Ploppen" zeigt sich als Sprung zwischen zwei Bildern.
        Set-Env $allArms['an']
        $env:POSEIDON_FREEFLY_DRIFT = '0,10,30'
        $spec = (0..15 | ForEach-Object { ((30 + 2 * $_).ToString($inv)) + 's:{d}\naht_' + ('{0:D2}' -f $_) + '.png' }) -join ','
        Invoke-Run 'naht_1920x1080_an' '1920' '1080' @('5025', '3425', '145', '0', '-5') $spec 260 | Out-Null
        Remove-Item Env:POSEIDON_FREEFLY_DRIFT -ErrorAction SilentlyContinue
    }
    if ($SmokeArms.Count) {
        $w, $h = $Res[0].Split('x')
        $spec = (0..7 | ForEach-Object { (($Seconds + 0.5 * $_).ToString($inv)) + 's:{d}\serie_' + ('{0:D2}' -f $_) + '.png' }) -join ','
        foreach ($pn in $SmokePoses) {
            foreach ($an in $SmokeArms) {
                if ($StopFile -ne '' -and (Test-Path $StopFile)) { throw 'STOP: Messung abgebrochen' }
                Set-Env $allArms[$an]
                Invoke-Run "sicht_$($Res[0])_${pn}_$an" $w $h $allPoses[$pn] $spec ($Seconds + 150) | Out-Null
            }
        }
    }
}
finally {
    $reset = @{ POSEIDON_FREEFLY_DRIFT = $null }
    foreach ($k in $armKeys) { $reset[$k] = $null }
    Set-Env $reset
}

# Median je Aufloesung/Pose/Arm (zwei Wiederholungen: Mittel der beiden).
$med = foreach ($g in ($rows | Where-Object { $null -ne $_.gpu_frame_ms -and -not $_.kontaminiert } | Group-Object aufloesung, pose, arm)) {
    $v = @($g.Group | ForEach-Object { [double]$_.gpu_frame_ms } | Sort-Object)
    $c = @($g.Group | ForEach-Object { [double]$_.farbe_ms } | Sort-Object)
    $mid = { param($a) if ($a.Count % 2) { $a[[int][math]::Floor($a.Count / 2)] } else { ($a[$a.Count / 2 - 1] + $a[$a.Count / 2]) / 2 } }
    $f = $g.Group[0]
    [pscustomobject]@{ aufloesung = $f.aufloesung; pose = $f.pose; arm = $f.arm; laeufe = $v.Count
        gpu_frame_ms = [math]::Round((& $mid $v), 2); farbe_ms = [math]::Round((& $mid $c), 2) }
}
$med | Export-Csv -NoTypeInformation -Delimiter ';' -Path (Join-Path $outRoot 'median.csv')
$med | Format-Table -AutoSize | Out-String | Write-Host
Write-Host "Fertig. Ergebnis: $outRoot"
