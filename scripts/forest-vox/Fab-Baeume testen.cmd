@echo off
rem FAB-TREES: die Fab-Baeume (Paket packs\@OP_FabTrees) selbst ansehen, mit dem Build in bin\ und dem Spiel
rem aus ..\Remastered (wie die Messung). Eigenes Benutzerverzeichnis user\: deine %%APPDATA%%\CWR bleibt unberuehrt.
rem   Doppelklick                           Sommer, Fab-Baeume an
rem   "Fab-Baeume testen.cmd" herbst          Herbst (auch: winter, fruehling, sommer)
rem   "Fab-Baeume testen.cmd" sommer aus      zum Vergleich ohne Fab-Baeume (dann die generierten)
rem Nicht starten, solange ein Testwaechter misst: es darf nur ein Spiel laufen.
setlocal
tasklist /fi "imagename eq OpenPoseidon.exe" | find /i "OpenPoseidon.exe" >NUL && (echo Es laeuft schon ein OpenPoseidon ^(Testwaechter?^). Bitte spaeter. & pause & exit /b 1)
set OP_TREES=1
set OP_FAB_TREES=1
if /i "%~2"=="aus" set OP_FAB_TREES=0
set OP_TREE_SEASON=
if /i "%~1"=="herbst" set OP_TREE_SEASON=autumn
if /i "%~1"=="winter" set OP_TREE_SEASON=winter
if /i "%~1"=="fruehling" set OP_TREE_SEASON=spring
set WGR_FOREST_VOX=1
set POSEIDON_USER_DIR=%~dp0user
cd /d "%~dp0..\Remastered"
start "" "%~dp0bin\OpenPoseidon.exe" --render=wgpu --window --dev --mod "%~dp0packs\@OP_ForestUpgrade;%~dp0packs\@OP_FabTrees"
