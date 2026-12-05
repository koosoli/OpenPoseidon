@echo off
rem Wie F, aber mit dem Look der Unreal-Vorlage statt der eigenen Farbgebung: Farbkorrektur unter der Erde
rem (TUNNEL-GRADE / setTunnelGrade) mit der LUT der Vorlage T_LUT_Grading (Staerke 0,96), Belichtungs-Bias -2,5 EV,
rem Saettigung Rot 0,59, Vignette 0,53. Die eigene Cave-Farbgebung (Split-Tone, Weissabgleich, Vignette) ist dafuer
rem neutral; Belichtungsziel, Belichtungsgrenze, Nebel und Filmkorn sind wie in F, damit F gegen H nur die Farbe vergleicht.
rem (Der Buchstabe G ist schon "Tunnel alter Look zum Vergleich".)
rem Braucht einen Build mit TUNNEL-GRADE (MrDudeX-licht-aa-grade adee997 oder neuer); ein aelterer kennt die Werte nicht
rem und zeigt dann den Look von F ohne Farbgebung. Im Log steht bei Erfolg "TUNNEL-GRADE: LUT ... (256x16) loaded".
rem LUT: die Unreal-Exportdatei ue-export\textures\T_LUT_Grading.tga. Gesucht wird in _OpenPoseidon-Tunnel\ue-export,
rem im Spielordner\ue-export und unter H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export (dort legt ueexport.ps1
rem den Export ab). Anderer Ort: vor dem Start  set "OP_TUNNEL_LUT=<voller Pfad zur .tga>".
rem Im Spiel anders einstellen: setTunnelGrade ["<pfad>", 0.96, -2.5, [0.59, 1, 1, 1], 0.53]  -- setTunnelGrade [] = aus.
rem Funkmenue 0-0-1..8 wie in F (0-0-8 = Leuchten an/aus).
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "TUN=%CWA%\_OpenPoseidon-Tunnel"
set "BIN=%HERE%bin"
set "MIS=%HERE%missions\tunnel-fab-manuell.Eden"
if not exist "%MIS%\mission.sqm" set "MIS=%TUN%\missions\tunnel-fab-manuell.Eden"
if not exist "%TUN%\@OP_TunnelFab\AddOns\op_tunfab.pbo" (echo Das Fab-Paket fehlt in _OpenPoseidon-Tunnel & pause & exit /b 1)
set "LUTREL=ue-export\textures\T_LUT_Grading.tga"
if not defined OP_TUNNEL_LUT if exist "%TUN%\%LUTREL%" set "OP_TUNNEL_LUT=%TUN%\%LUTREL%"
if not defined OP_TUNNEL_LUT if exist "%CWA%\%LUTREL%" set "OP_TUNNEL_LUT=%CWA%\%LUTREL%"
if not defined OP_TUNNEL_LUT if exist "H:\OpenPoseidonAssets\fab\underground-tunnel\%LUTREL%" set "OP_TUNNEL_LUT=H:\OpenPoseidonAssets\fab\underground-tunnel\%LUTREL%"
if not defined OP_TUNNEL_LUT (echo Die LUT %LUTREL% wurde nicht gefunden -- ohne LUT nur Bias, Saettigung und Vignette. Pfad mit OP_TUNNEL_LUT setzen. & pause)
findstr /c:"commit=" "%BIN%\BUILT-FROM.txt"
rem --- wie F ---
set "WGR_CAVE_GRAIN=0.03"
set "WGR_CAVE_EXPOSURE_KEY=0.02"
set "WGR_CAVE_EXPOSURE_MAX=1.5"
set "WGR_TUNNEL_HAZE=1"
set "WGR_TUNNEL_HAZE_STRENGTH=0.2"
set "WGR_TUNNEL_HAZE_WITHOUT_SKY=1"
set "WGR_TUNNEL_HAZE_COLOR_R=0.0015"
set "WGR_TUNNEL_HAZE_COLOR_G=0.0040"
set "WGR_TUNNEL_HAZE_COLOR_B=0.0050"
set "WGR_TUNNEL_HAZE_SIGMA=0.1"
set "WGR_TUNNEL_HAZE_AMBIENT=6"
set "WGR_TUNNEL_HAZE_VEIL=1"
set "WGR_TUNNEL_HAZE_VEIL_CLAMP=0.3"
rem --- eigene Cave-Farbgebung neutral (F: Split-Tone, Vignette 0,35, Weissabgleich +0,2) ---
set "WGR_CAVE_GRADE=0"
set "WGR_CAVE_DESAT=0"
set "WGR_CAVE_VIGNETTE=0"
set "WGR_CAVE_WHITE_TEMP=0"
rem --- Farbkorrektur der Unreal-Vorlage ---
set "WGR_TUNNEL_GRADE=1"
if defined OP_TUNNEL_LUT set "WGR_TUNNEL_GRADE_LUT_FILE=%OP_TUNNEL_LUT%"
set "WGR_TUNNEL_GRADE_LUT=0.96"
set "WGR_TUNNEL_GRADE_BIAS=-2.5"
set "WGR_TUNNEL_GRADE_SAT_R=0.59"
set "WGR_TUNNEL_GRADE_SAT_G=1"
set "WGR_TUNNEL_GRADE_SAT_B=1"
set "WGR_TUNNEL_GRADE_VIGNETTE=0.53"
if not exist "%HERE%logs" mkdir "%HERE%logs"
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%TUN%" --mod @OP_TunnelFab --test-mission "%MIS%" --log-file "%HERE%logs\tunnel_manuell_vorlage.log" %*
endlocal
