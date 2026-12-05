@echo off
rem WGPU-Umbau B2 (UMBAU-B2, WGR_PARALLEL_FINISH=1): A/B im selben Build bin_ee4b0dd, Profil des Eigentuemers unveraendert.
rem Referenz 1920x1080, dazu 2560x1080 und 5120x1440. Big Shell ist render-thread-begrenzt (finish 6,6 ms).
rem 1) Big Shell + Gefecht 1920x1080: aus/an abwechselnd je 2x (mit submit-Aufteilung).
rem 2) Malden 1920x1080, Big Shell + Gefecht 2560x1080 und 5120x1440: aus/an.
rem 3) Bilder Big Shell + Everon 1920x1080: an, an (Rauschgrenze), aus.
rem Ca. 70 Min. Ergebnis: logs\b2_*.log, shots\b2_*
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "BS=--mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original""
set "B=bin_ee4b0dd"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
set WGR_SUBMIT_SPLIT=1
cd /d "%GAME%"
for %%I in (1 2) do (
  call :paar b2_bs_1920_%%I BigShellFlug.Intro 260 1920 1080 bs
  call :paar b2_ge_1920_%%I EveronGefecht.eden 220 1920 1080 -
)
call :paar b2_ma_1920 MaldenFlug.abel 220 1920 1080 -
call :paar b2_bs_2560 BigShellFlug.Intro 260 2560 1080 bs
call :paar b2_ge_2560 EveronGefecht.eden 220 2560 1080 -
call :paar b2_bs_5120 BigShellFlug.Intro 260 5120 1440 bs
call :paar b2_ge_5120 EveronGefecht.eden 220 5120 1440 -
set WGR_SUBMIT_SPLIT=
set WGR_PARALLEL_FINISH=1
call :bilder b2_bsb_an1 BigShellBilder.Intro bs
call :bilder b2_bsb_an2 BigShellBilder.Intro bs
call :bilder b2_eb_an1 EveronBilder.eden -
call :bilder b2_eb_an2 EveronBilder.eden -
set WGR_PARALLEL_FINISH=
call :bilder b2_bsb_aus BigShellBilder.Intro bs
call :bilder b2_eb_aus EveronBilder.eden -
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:paar
rem %1 Praefix, %2 Mission, %3 Timeout, %4 Breite, %5 Hoehe, %6 bs = Big-Shell-Mod
set WGR_PARALLEL_FINISH=
call :flug %1_aus %2 %3 %4 %5 %6
set WGR_PARALLEL_FINISH=1
call :flug %1_an %2 %3 %4 %5 %6
set WGR_PARALLEL_FINISH=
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
