@echo off
rem WGPU-Umbau Phase B, Hebel B1 (UMBAU-B1, WGR_OBJ_GROUP_LAST): A/B im selben Build bin_8a2096c.
rem Referenz 1920x1080, dazu 2560x1080 und 5120x1440 (Vorgabe des Eigentuemers).
rem 1) Gefecht 1920x1080: an/aus abwechselnd je 2x, mit submit-Aufteilung (WGR_SUBMIT_SPLIT=1).
rem 2) Gefecht, Malden, Big Shell in 2560x1080 und 5120x1440, an/aus.
rem 3) Bilder Everon + Big Shell 1920x1080: an, an (Rauschgrenze), aus.
rem Peugeot-Mission nicht hier (beendet sich nicht selbst, --timeout wird nicht ausgewertet).
rem Ca. 75 Min. Ergebnis: logs\b1_*.log, shots\b1_*
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "B=bin_8a2096c"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
set WGR_SLOW_BLOCK_MS=45
set WGR_SUBMIT_SPLIT=1
cd /d "%GAME%"
set EXTRA=
for %%I in (1 2) do (
  set WGR_OBJ_GROUP_LAST=
  call :flug b1_ge_1920_an_%%I EveronGefecht.eden 220 1920 1080
  set WGR_OBJ_GROUP_LAST=0
  call :flug b1_ge_1920_aus_%%I EveronGefecht.eden 220 1920 1080
)
for %%R in (2560x1080 5120x1440) do call :paar b1_ge EveronGefecht.eden 220 %%R
for %%R in (1920x1080 2560x1080 5120x1440) do call :paar b1_ma MaldenFlug.abel 220 %%R
set EXTRA=--mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original"
for %%R in (1920x1080 2560x1080 5120x1440) do call :paar b1_bs BigShellFlug.Intro 260 %%R
set WGR_SUBMIT_SPLIT=
set WGR_OBJ_GROUP_LAST=
call :bilder b1_bsb_an1 BigShellBilder.Intro
call :bilder b1_bsb_an2 BigShellBilder.Intro
set WGR_OBJ_GROUP_LAST=0
call :bilder b1_bsb_aus BigShellBilder.Intro
set EXTRA=
set WGR_OBJ_GROUP_LAST=
call :bilder b1_eb_an1 EveronBilder.eden
call :bilder b1_eb_an2 EveronBilder.eden
set WGR_OBJ_GROUP_LAST=0
call :bilder b1_eb_aus EveronBilder.eden
set WGR_OBJ_GROUP_LAST=
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:paar
rem %1 Praefix, %2 Mission, %3 Timeout, %4 BxH -- je einmal an und aus
for /f "tokens=1,2 delims=x" %%a in ("%4") do (
  set WGR_OBJ_GROUP_LAST=
  call :flug %1_%%a_an %2 %3 %%a %%b
  set WGR_OBJ_GROUP_LAST=0
  call :flug %1_%%a_aus %2 %3 %%a %%b
)
set WGR_OBJ_GROUP_LAST=
goto :eof

:flug
echo %1 %4x%5 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width %4 --height %5 -nosplash %EXTRA% --test-mission "%MIS%\%2" --timeout %3 --log-file "%HERE%logs\%1.log"
goto :eof

:bilder
echo %1 ...
set "S=%HERE%shots\%1"
if not exist "%S%" mkdir "%S%"
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash %EXTRA% --test-mission "%MIS%\%2" --timeout 140 --log-file "%HERE%logs\%1.log" --auto-screenshot "33s:%S%\1.png,46s:%S%\2.png,58s:%S%\3.png,70s:%S%\4.png,82s:%S%\5.png"
goto :eof
