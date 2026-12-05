@echo off
rem Olis Stand selbst spielen: der Build in bin\ (Olis perf/reforger-render-hitches, siehe bin\BUILT-FROM.txt) mit seinen
rem Grove-Baeumen (@OP_GroveTrees = Waldbloecke, @OP_GroveSingles = Einzelbaeume, Bueschen, Hecken) und dem Spiel aus
rem ..\Remastered. Normaler Start mit Hauptmenue (Editor, Missionen). Eigenes Benutzerverzeichnis user\: deine
rem %%APPDATA%%\CWR bleibt unberuehrt.
rem   Doppelklick                              Sommer, Grove-Baeume an
rem   "Olis Baeume testen.cmd" herbst          Herbst (auch: winter, fruehling, sommer)
rem   "Olis Baeume testen.cmd" sommer aus      zum Vergleich ohne Grove-Baeume (die Baeume vorher)
rem Nicht starten, solange ein Testwaechter misst: es darf nur ein Spiel laufen.
setlocal
tasklist /fi "imagename eq OpenPoseidon.exe" | find /i "OpenPoseidon.exe" >NUL && (echo Es laeuft schon ein OpenPoseidon ^(Testwaechter?^). Bitte spaeter. & pause & exit /b 1)
set G=
for %%d in ("%~dp0packs" "H:\Downloads II\grove-packs") do if not defined G if exist "%%~d\@OP_GroveTrees\mod.json" set "G=%%~d"
if not defined G (echo Grove-Pakete nicht gefunden ^(packs\ oder H:\Downloads II\grove-packs^). & pause & exit /b 1)
set OP_GROVE_TREES=1
set OP_GROVE_SINGLES=1
rem die fertigen Pakete nehmen, nicht beim Start selbst erzeugen (dafuer fehlen bin\ Olis Generator-Daten)
set OP_GROVE_GENERATE=0
if /i "%~2"=="aus" (set OP_GROVE_TREES=0& set OP_GROVE_SINGLES=0)
set OP_TREE_SEASON=
if /i "%~1"=="herbst" set OP_TREE_SEASON=autumn
if /i "%~1"=="winter" set OP_TREE_SEASON=winter
if /i "%~1"=="fruehling" set OP_TREE_SEASON=spring
set POSEIDON_USER_DIR=%~dp0user
type "%~dp0bin\BUILT-FROM.txt"
echo Grove-Pakete: %G%
cd /d "%~dp0..\Remastered"
start "" "%~dp0bin\OpenPoseidon.exe" --render=wgpu --window --dev --mod "%G%\@OP_GroveTrees;%G%\@OP_GroveSingles"
