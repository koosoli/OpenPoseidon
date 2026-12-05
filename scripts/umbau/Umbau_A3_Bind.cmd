@echo off
rem UMBAU-A3: wie oft wird das Bindless-Array je Bild gebunden? Build bin_08c1b38, 1920x1080, Profil unveraendert.
rem Gefecht + Big Shell mit WGR_BIND_STATS=1 und WGR_SUBMIT_SPLIT=1. Ca. 6 Min. Ergebnis: logs\a3_*.log
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "B=bin_08c1b38"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
set WGR_BIND_STATS=1
set WGR_SUBMIT_SPLIT=1
cd /d "%GAME%"
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\a3_ge.log"
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original" --test-mission "%MIS%\BigShellFlug.Intro" --timeout 260 --log-file "%HERE%logs\a3_bs.log"
cd /d "%HERE%"
endlocal
