# Die Baeume selbst ansehen (owner, 2026-11-08: "alle aktuellen Baeume nebeneinander testen, aber auch einen Wald").
# Startet das Spiel aus bin\ gegen ..\Remastered, im Fenster, mit eigenem Benutzerverzeichnis user\ (deine
# %APPDATA%\CWR bleibt unberuehrt), im Freiflug (Maus/Tasten bewegen die Kamera).
#   -Modus reihe   alle Baumarten nebeneinander auf Malden (8 je Reihe, 16 m Abstand, echte Groesse)
#   -Modus wald    Everons Waldrand (Messpose "rand"), so wie im Spiel
#   -Blaetter      hybrid | solstice | solstice-lod: welches Wald-Paket (packs-ansicht\<name>\@OP_ForestUpgrade;
#                  ohne das: packs\@OP_ForestUpgrade, das der Testwaechter zuletzt installiert hat)
#   -Original      die Original-Baeume (OP_TREES=0) zum Vergleich
#   -OhneGrove     ohne Olis Grove-Waelder (@OP_GroveTrees/@OP_GroveSingles)
#   -Jahreszeit    sommer | herbst | winter | fruehling
param([ValidateSet('reihe', 'wald')][string]$Modus = 'reihe',
      [string]$Blaetter = '',
      [switch]$Original,
      [switch]$OhneGrove,
      [ValidateSet('sommer', 'herbst', 'winter', 'fruehling')][string]$Jahreszeit = 'sommer')
$ErrorActionPreference = 'Stop'
$here = $PSScriptRoot
$game = Join-Path $here '..\Remastered'
$exe = Join-Path $here 'bin\OpenPoseidon.exe'
if (Get-Process OpenPoseidon -ErrorAction SilentlyContinue) {
    Write-Host 'Es laeuft schon ein OpenPoseidon (Testwaechter misst?). Bitte spaeter noch einmal.'
    Read-Host 'Enter zum Schliessen'; exit 1
}
if (-not (Test-Path $exe)) { Write-Host "Kein Spiel in $exe"; Read-Host 'Enter zum Schliessen'; exit 1 }

$pack = Join-Path $here 'packs\@OP_ForestUpgrade'
if ($Blaetter -ne '') {
    # beim ersten Mal aus dem neuesten CI-ZIP der Variante (ZIPDIRS wie der Testwaechter) entpacken
    $pack = Join-Path $here "packs-ansicht\$Blaetter\@OP_ForestUpgrade"
    if (-not (Test-Path (Join-Path $pack 'AddOns\op_forest_upgrade.pbo'))) {
        $muster = @{ hybrid = 'OpenPoseidon-ForestUpgrade-MrDudeX-*.zip'; solstice = 'OpenPoseidon-ForestUpgrade-Solstice-*.zip'
            'solstice-lod' = 'OpenPoseidon-ForestUpgrade-SolsticeLod-*.zip' }[$Blaetter]
        if (-not $muster) { Write-Host "Unbekannte Variante $Blaetter (hybrid, solstice, solstice-lod)"; Read-Host 'Enter zum Schliessen'; exit 1 }
        $zip = @((Join-Path $here 'incoming'), 'H:\Downloads II') | ForEach-Object { Get-ChildItem $_ -Filter $muster -File -ErrorAction SilentlyContinue } |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
        if (-not $zip) { Write-Host "Kein Paket-ZIP $muster in incoming\ oder H:\Downloads II"; Read-Host 'Enter zum Schliessen'; exit 1 }
        Write-Host "Entpacke $($zip.Name) nach packs-ansicht\$Blaetter (einmalig, ~1 Minute) ..."
        New-Item -ItemType Directory -Force $pack | Out-Null
        Expand-Archive -LiteralPath $zip.FullName -DestinationPath $pack -Force
    }
}
# GROVE-TREES / GROVE-SINGLES (Oli, 15.11., Standard): Olis Grove-Studio-Waelder aus der Release grove-packs-20261115.
# Liegen sie neben dem Waechter (packs\) oder in H:\Downloads II\grove-packs, laedt das Spiel sie mit; -OhneGrove nicht.
# Ohne -Blaetter zeigt das Olis Stand (Grove); unser Paket @OP_ForestUpgrade kommt nur mit -Blaetter oder ohne Grove dazu.
$mods = @()
if (-not $OhneGrove) {
    foreach ($g in @('@OP_GroveTrees', '@OP_GroveSingles')) {
        $hit = @((Join-Path $here "packs\$g"), "H:\Downloads II\grove-packs\$g") | Where-Object { Test-Path (Join-Path $_ 'mod.json') } |
            Select-Object -First 1
        if ($hit) { $mods += $hit; Write-Host "Grove: $hit" } else { Write-Host "Grove: $g nicht gefunden (alte Waldbloecke)" }
    }
}
if ($Blaetter -ne '' -or $mods.Count -eq 0) { $mods = @($pack) + $mods }
$built = Join-Path $pack 'BUILT-FROM.txt'
Write-Host ("Spiel: " + ((Get-Content (Join-Path $here 'bin\BUILT-FROM.txt') -ErrorAction SilentlyContinue) -join ' '))
Write-Host ("Paket: " + ((Get-Content $built -ErrorAction SilentlyContinue) -join ' '))

$env:OP_TREES = $(if ($Original) { '0' } else { '1' })
$env:OP_TREE_SEASON = @{ sommer = 'summer'; herbst = 'autumn'; winter = 'winter'; fruehling = 'spring' }[$Jahreszeit]
# -Original: auch Olis Grove-Baeume aus (sonst gelten die Standards des Builds)
if ($Original) { $env:OP_GROVE_TREES = '0'; $env:OP_GROVE_SINGLES = '0' }
$env:POSEIDON_USER_DIR = Join-Path $here 'user'
$env:POSEIDON_NO_LLM = '1'
$q = [char]34
$argv = @('--render=wgpu', '--window', '--width=1920', '--height=1080', '--dev', '-nosplash',
    '--mod', ($q + ($mods -join ';') + $q), '--test-type', 'screenshot', '--screenshot-delay', '2000000000',
    '--screenshot', ($q + (Join-Path $here 'user\ansicht.png') + $q),
    '--log-file', ($q + (Join-Path $here 'user\ansicht.log') + $q))

if ($Modus -eq 'wald') {
    $argv += @('--test-mission', ($q + (Join-Path $here 'perf_field.eden') + $q), '--test-world-freefly', '5025', '3725', '145', '0', '-5')
} else {
    # Die Originalnamen: OP_TREES=1 leitet sie auf die generierten Baeume des Pakets um, OP_TREES=0 nicht.
    $arten = @('str buk', 'str habr', 'str briza', 'str osika', 'str dub', 'str javor', 'str kastan', 'str dub jiny',
        'str lipa', 'str jerabina', 'str vrba', 'str trnka', 'str krovisko vysoke', 'str_liskac', 'str_briza_kriva',
        'str_briza_rovna', 'str_topol', 'str_topol2', 'str_jablon', 'jablon', 'hrusen', 'hrusen2', 'str_fikovnik',
        'str_fikovnik2', 'str_fikovnik_ker', 'str smrk', 'str smrk ridky', 'str smrk dvoj', 'str smrk vysoky',
        'str smrk_medium', 'str jedle', 'str borovice', 'str borovice horska', 'str_pinie', 'str jalovec',
        'str_smrcicicek', 'str_smrcicicek_les')
    # 8 je Reihe, 16 m Abstand, die erste Reihe um x 5094 / z 3850, weitere Reihen nach Sueden (Azimut 180)
    $env:POSEIDON_TEST_MODEL_ROW = '16,8,5094,3850,180'
    $argv += @('--test-mission', ($q + (Join-Path $here 'baeume.abel') + $q), '--test-world-freefly', '5094', '3895', '18', '180', '-10')
    $env:POSEIDON_FREEFLY_AGL = '1'
    foreach ($a in $arten) { $argv += @('--test-model', ($q + "data3d\$a.p3d" + $q)) }
    Write-Host "$($arten.Count) Baumarten in Reihen zu 8 (von links nach rechts, vorne beginnend):"
    for ($i = 0; $i -lt $arten.Count; $i += 8) { Write-Host ('  ' + (($arten[$i..([math]::Min($i + 7, $arten.Count - 1))]) -join ' | ')) }
}
Write-Host ("Modus {0}, Baeume {1}, {2}" -f $Modus, $(if ($Original) { 'Original' } else { 'generiert' }), $Jahreszeit)
Write-Host 'Beenden: Spiel schliessen. Protokoll: user\ansicht.log'
Start-Process -FilePath $exe -WorkingDirectory $game -ArgumentList $argv | Out-Null
