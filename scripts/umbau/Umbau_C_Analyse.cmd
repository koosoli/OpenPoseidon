@echo off
rem WGPU-Umbau nach B1: was begrenzt das Gefecht jetzt? Build bin_268d74d (MrDudeX-wgpu-umbau, Olis Linie mit R.6 + B1).
rem Grafikprofil des Eigentuemers unveraendert (MSAA 4x, Upscaler 67 %).
rem 1) Gefecht 1920x1080 / 2560x1080 / 5120x1440 mit allen GPU-Regionen, Render-Thread-CPU, submit-Aufteilung.
rem 2) Gefecht 960x540 (CPU-Grenze), 1920x1080 ohne Schatten, ohne Gras (GPU-Hebel), je mit Regionen.
rem 3) Gefecht 1920x1080 zweimal ohne Diagnose (Rauschgrenze der fps).
rem Ca. 25 Min. Ergebnis: logs\c_*.log
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "B=bin_268d74d"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
set WGR_SLOW_BLOCK_MS=45
cd /d "%GAME%"
call :flug c_ge_1920_plain 1920 1080
call :flug c_ge_1920_plain2 1920 1080
set WGR_GPU_REGIONS_ALL=1
set WGR_RENDER_CALL_CPU_TIMINGS=1
set WGR_SUBMIT_SPLIT=1
call :flug c_ge_1920 1920 1080
call :flug c_ge_2560 2560 1080
call :flug c_ge_5120 5120 1440
call :flug c_ge_960 960 540
set WGR_SHADOW_MAPS=0
call :flug c_ge_1920_noshadow 1920 1080
set WGR_SHADOW_MAPS=
set WGR_GRASS=0
call :flug c_ge_1920_nograss 1920 1080
set WGR_GRASS=
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:flug
echo %1 %2x%3 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width %2 --height %3 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\%1.log"
goto :eof
