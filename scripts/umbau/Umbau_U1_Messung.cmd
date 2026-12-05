@echo off
rem WGPU-Umbau U1a/U1b/U1d (WGR_BATCH_BAKED=1, WGR_PREPASS_BATCH=1, WGR_SHADOW_BATCH_BAKED=1): A/B im selben Build bin_5f32e77, Profil des Eigentuemers unveraendert.
rem Referenz 1920x1080, dazu 2560x1080 und 5120x1440.
rem 1) Analyse 1920x1080 mit Zaehlung (UMBAU-A4), GPU-Regionen, CPU-Zeiten: Gefecht, Big Shell, Malden je aus/an.
rem 2) Gefecht + Big Shell 1920x1080 aus/an je 2x ohne Diagnose; Malden; 2560x1080 und 5120x1440 aus/an.
rem 3) Bilder Big Shell + Everon 1920x1080: an, an (Rauschgrenze), aus.
rem Ca. 85 Min. Ergebnis: logs\u1_*.log, shots\u1_*
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "BS=--mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original""
set "B=bin_5f32e77"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
cd /d "%GAME%"
set WGR_DIRECT_CLASS=1
set WGR_GPU_REGIONS_ALL=1
set WGR_RENDER_CALL_CPU_TIMINGS=1
set WGR_SUBMIT_SPLIT=1
call :paar u1_ge_1920_diag EveronGefecht.eden 220 1920 1080 -
call :paar u1_bs_1920_diag BigShellFlug.Intro 260 1920 1080 bs
call :paar u1_ma_1920_diag MaldenFlug.abel 220 1920 1080 -
set WGR_DIRECT_CLASS=
set WGR_GPU_REGIONS_ALL=
set WGR_RENDER_CALL_CPU_TIMINGS=
set WGR_SUBMIT_SPLIT=
for %%I in (1 2) do (
  call :paar u1_ge_1920_%%I EveronGefecht.eden 220 1920 1080 -
  call :paar u1_bs_1920_%%I BigShellFlug.Intro 260 1920 1080 bs
)
call :paar u1_ma_1920 MaldenFlug.abel 220 1920 1080 -
call :paar u1_ge_2560 EveronGefecht.eden 220 2560 1080 -
call :paar u1_bs_2560 BigShellFlug.Intro 260 2560 1080 bs
call :paar u1_ge_5120 EveronGefecht.eden 220 5120 1440 -
call :paar u1_bs_5120 BigShellFlug.Intro 260 5120 1440 bs
call :an
call :bilder u1_bsb_an1 BigShellBilder.Intro bs
call :bilder u1_bsb_an2 BigShellBilder.Intro bs
call :bilder u1_eb_an1 EveronBilder.eden -
call :bilder u1_eb_an2 EveronBilder.eden -
call :aus
call :bilder u1_bsb_aus BigShellBilder.Intro bs
call :bilder u1_eb_aus EveronBilder.eden -
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:an
set WGR_BATCH_BAKED=1
set WGR_PREPASS_BATCH=1
set WGR_SHADOW_BATCH_BAKED=1
goto :eof

:aus
set WGR_BATCH_BAKED=
set WGR_PREPASS_BATCH=
set WGR_SHADOW_BATCH_BAKED=
goto :eof

:paar
rem %1 Praefix, %2 Mission, %3 Timeout, %4 Breite, %5 Hoehe, %6 bs = Big-Shell-Mod
call :aus
call :flug %1_aus %2 %3 %4 %5 %6
call :an
call :flug %1_an %2 %3 %4 %5 %6
call :aus
goto :eof

:flug
set "EXTRA="
if "%6"=="bs" set "EXTRA=%BS%"
echo %1 %4x%5 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width %4 --height %5 -nosplash %EXTRA% --test-mission "%MIS%\%2" --timeout %3 --log-file "%HERE%logs\%1.log"
goto :eof

:bilder
set "EXTRA="
if "%3"=="bs" set "EXTRA=%BS%"
echo %1 ...
set "S=%HERE%shots\%1"
if not exist "%S%" mkdir "%S%"
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash %EXTRA% --test-mission "%MIS%\%2" --timeout 140 --log-file "%HERE%logs\%1.log" --auto-screenshot "33s:%S%\1.png,46s:%S%\2.png,58s:%S%\3.png,70s:%S%\4.png,82s:%S%\5.png"
goto :eof
