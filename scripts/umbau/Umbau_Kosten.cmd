@echo off
rem WGPU-Umbau: Kosten je Neuerung seit ee4b0dd, Build bin_f87d205 (Olis Linie 267824d + UMBAU-M1).
rem Hauptbildschirm seit 04.11. mittags: Samsung G9 (32:9) -> nur Vergleiche innerhalb dieses Auftrags.
rem Arme (je eine Neuerung aus, Rest Standard): basis | gi_voxel | ssgi | cloudms | sunrad | localpcss | forestvox | alleaus
rem 1) Diagnose 1920x1080 mit GPU-Regionen: Gefecht basis + alleaus.
rem 2) Gefecht 1920x1080 je Arm 2x, Big Shell 1920x1080 je Arm 1x.
rem Ca. 100 Min. Ergebnis: logs\k_*.log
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
set WGR_GPU_REGIONS_ALL=1
set WGR_RENDER_CALL_CPU_TIMINGS=1
call :basis
call :flug k_ge_diag_basis
call :alleaus
call :flug k_ge_diag_alleaus
call :basis
set WGR_GPU_REGIONS_ALL=
set WGR_RENDER_CALL_CPU_TIMINGS=
for %%I in (1 2) do (
  call :runde ge %%I
)
call :runde bs 1
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:runde
rem %1 ge|bs, %2 Lauf
call :basis
call :lauf %1 basis %2
set WGR_GI_VOXEL=0
call :lauf %1 gi_voxel %2
call :basis
set WGR_SSGI=0
call :lauf %1 ssgi %2
call :basis
set WGR_CLOUD_COMPOSITE_MS=0
call :lauf %1 cloudms %2
call :basis
set WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266
call :lauf %1 sunrad %2
call :basis
set WGR_LOCAL_PCSS=0
call :lauf %1 localpcss %2
call :basis
set WGR_FOREST_VOX=0
call :lauf %1 forestvox %2
call :alleaus
call :lauf %1 alleaus %2
call :basis
goto :eof

:lauf
if "%1"=="bs" (call :flugbs k_bs_%2_%3) else (call :flug k_ge_%2_%3)
goto :eof

:basis
set WGR_GI_VOXEL=
set WGR_SSGI=
set WGR_CLOUD_COMPOSITE_MS=
set WGR_CLOUD_SUN_ANGULAR_RADIUS=
set WGR_LOCAL_PCSS=
set WGR_FOREST_VOX=
goto :eof

:alleaus
set WGR_GI_VOXEL=0
set WGR_SSGI=0
set WGR_CLOUD_COMPOSITE_MS=0
set WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266
set WGR_LOCAL_PCSS=0
set WGR_FOREST_VOX=0
goto :eof

:flug
echo %1 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\%1.log"
goto :eof

:flugbs
echo %1 Big Shell ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash --mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original" --test-mission "%MIS%\BigShellFlug.Intro" --timeout 260 --log-file "%HERE%logs\%1.log"
goto :eof
