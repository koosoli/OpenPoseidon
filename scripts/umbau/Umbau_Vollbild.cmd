@echo off
rem WGPU-Umbau: Fenster gegen exklusives Vollbild (Eigentuemer-Freigabe 06.11.), Build bin_f87d205.
rem Hauptbildschirm Samsung G9 (HDR an, NVIDIA-Overlay an). Gleicher Build, gleiches Profil, 1920x1080.
rem Gefecht je Modus 2x, Big Shell je Modus 1x, abwechselnd. Ca. 25 Min. Ergebnis: logs\vb_*.log
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "B=bin_f87d205"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
cd /d "%GAME%"
for %%I in (1 2) do (
  call :flug vb_ge_fenster_%%I --window
  call :flug vb_ge_vollbild_%%I "--display-mode exclusive"
)
call :flugbs vb_bs_fenster_1 --window
call :flugbs vb_bs_vollbild_1 "--display-mode exclusive"
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:flug
echo %1 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu %~2 --width 1920 --height 1080 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\%1.log"
goto :eof

:flugbs
echo %1 Big Shell ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu %~2 --width 1920 --height 1080 -nosplash --mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original" --test-mission "%MIS%\BigShellFlug.Intro" --timeout 260 --log-file "%HERE%logs\%1.log"
goto :eof
