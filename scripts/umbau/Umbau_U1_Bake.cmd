@echo off
rem WGPU-Umbau U1, Build bin_18f6636 (U1a/b/d/f + Olis Linie c8c57e4).
rem Im Profil des Eigentuemers (FSR 1, kein DLSS) ist WGR_SKIN_BAKE aus -> Figuren VS-geskinnt, U1a/U1d greifen nur mit Bake.
rem Arme Gefecht: aus | bake (WGR_SKIN_BAKE=1) | bakeu1 (Bake + U1a/U1b/U1d/U1f).
rem Arme Big Shell (starr, keine Figuren): aus | u1 (U1b + U1f).
rem 1) Diagnose 1920x1080 (A4-Zaehlung, GPU-Regionen, CPU-Zeiten): Gefecht drei Arme + GI aus, Big Shell zwei Arme.
rem 2) Gefecht je Arm 2x 1920x1080, 1x 2560x1080, 1x 5120x1440; Big Shell je Arm 2x 1920x1080, 1x 2560, 1x 5120.
rem 3) Bilder Everon + Big Shell 1920x1080: u1-Arm 2x (Rauschgrenze), aus.
rem 4) GI-Kosten (Olis e9aed85): Gefecht + Big Shell 1920x1080 mit WGR_GI_VOXEL=0 WGR_SSGI=0 gegen Standard.
rem Ca. 130 Min. Ergebnis: logs\u1c_*.log, shots\u1c_*
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MIS=%USERPROFILE%\Documents\Cold War Assault\missions"
set "MODDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "BS=--mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original""
set "B=bin_18f6636"
set POSEIDON_FPS_CAP=0
set POSEIDON_VSYNC=0
set WGR_FRAME_STATS=1
cd /d "%GAME%"
set WGR_DIRECT_CLASS=1
set WGR_GPU_REGIONS_ALL=1
set WGR_RENDER_CALL_CPU_TIMINGS=1
set WGR_SUBMIT_SPLIT=1
call :drei u1c_ge_1920_diag 1920 1080
set WGR_GI_VOXEL=0
set WGR_SSGI=0
call :flug u1c_ge_1920_diag_gi0 1920 1080
set WGR_GI_VOXEL=
set WGR_SSGI=
call :zwei u1c_bs_1920_diag 1920 1080
set WGR_DIRECT_CLASS=
set WGR_GPU_REGIONS_ALL=
set WGR_RENDER_CALL_CPU_TIMINGS=
set WGR_SUBMIT_SPLIT=
call :drei u1c_ge_1920_1 1920 1080
call :zwei u1c_bs_1920_1 1920 1080
call :drei u1c_ge_1920_2 1920 1080
call :zwei u1c_bs_1920_2 1920 1080
call :drei u1c_ge_2560 2560 1080
call :zwei u1c_bs_2560 2560 1080
call :drei u1c_ge_5120 5120 1440
call :zwei u1c_bs_5120 5120 1440
call :bakeu1
call :bilder u1c_eb_u1_1 EveronBilder.eden -
call :bilder u1c_eb_u1_2 EveronBilder.eden -
call :bilder u1c_bsb_u1_1 BigShellBilder.Intro bs
call :bilder u1c_bsb_u1_2 BigShellBilder.Intro bs
call :aus
call :bilder u1c_eb_aus EveronBilder.eden -
call :bilder u1c_bsb_aus BigShellBilder.Intro bs
set WGR_GI_VOXEL=0
set WGR_SSGI=0
call :flug u1c_ge_1920_gi0_1 1920 1080
call :flugbs u1c_bs_1920_gi0 1920 1080
call :flug u1c_ge_1920_gi0_2 1920 1080
set WGR_GI_VOXEL=
set WGR_SSGI=
call :flug u1c_ge_1920_gi1 1920 1080
call :flugbs u1c_bs_1920_gi1 1920 1080
cd /d "%HERE%"
echo Fertig.
endlocal
goto :eof

:aus
set WGR_SKIN_BAKE=
set WGR_BATCH_BAKED=
set WGR_PREPASS_BATCH=
set WGR_SHADOW_BATCH_BAKED=
set WGR_SHADOW_MULTI=
goto :eof

:bake
call :aus
set WGR_SKIN_BAKE=1
goto :eof

:bakeu1
call :bake
set WGR_BATCH_BAKED=1
set WGR_PREPASS_BATCH=1
set WGR_SHADOW_BATCH_BAKED=1
set WGR_SHADOW_MULTI=1
goto :eof

:u1
call :aus
set WGR_PREPASS_BATCH=1
set WGR_SHADOW_MULTI=1
goto :eof

:drei
rem Gefecht: %1 Praefix, %2 Breite, %3 Hoehe
call :aus
call :flug %1_aus %2 %3
call :bake
call :flug %1_bake %2 %3
call :bakeu1
call :flug %1_bakeu1 %2 %3
call :aus
goto :eof

:zwei
rem Big Shell: %1 Praefix, %2 Breite, %3 Hoehe
call :aus
call :flugbs %1_aus %2 %3
call :u1
call :flugbs %1_u1 %2 %3
call :aus
goto :eof

:flug
echo %1 %2x%3 ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width %2 --height %3 -nosplash --test-mission "%MIS%\EveronGefecht.eden" --timeout 220 --log-file "%HERE%logs\%1.log"
goto :eof

:flugbs
echo %1 %2x%3 Big Shell ...
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width %2 --height %3 -nosplash --mods-dir "%MODDIR%" --mod "@MGS2_BigShell_Original" --test-mission "%MIS%\BigShellFlug.Intro" --timeout 260 --log-file "%HERE%logs\%1.log"
goto :eof

:bilder
rem %1 Name, %2 Mission, %3 bs = Big-Shell-Mod
set "EXTRA="
if "%3"=="bs" set "EXTRA=%BS%"
echo %1 ...
set "S=%HERE%shots\%1"
if not exist "%S%" mkdir "%S%"
start "" /wait "%HERE%%B%\OpenPoseidon.exe" --render wgpu --window --width 1920 --height 1080 -nosplash %EXTRA% --test-mission "%MIS%\%2" --timeout 140 --log-file "%HERE%logs\%1.log" --auto-screenshot "33s:%S%\1.png,46s:%S%\2.png,58s:%S%\3.png,70s:%S%\4.png,82s:%S%\5.png"
goto :eof
