@echo off
rem Manueller Test: Fab-Tunnel mit dem neuen Tunnel-Licht (Licht-AA).
rem Fab-Tunnel (@OP_TunnelFab aus _OpenPoseidon-Tunnel) mit dem Licht-AA-Build in bin\ (siehe bin\BUILT-FROM.txt;
rem gebraucht wird Gesamt 5b0cdae oder neuer; der Testwaechter spielt ihn ein).
rem Mission: missions\tunnel-fab-manuell.Eden in diesem Ordner (mit Nebel im Aktionsmenue; sonst die aus
rem _OpenPoseidon-Tunnel) -- die Anlage baut sich beim Start auf (2-4 Min.),
rem danach stehst du im Bahntunnel. Funkmenue 0-0-1..8 (0-0-8 = Leuchten an/aus).
rem Tunnel-Look (Licht-AA, Stand 12.11., gemessen gegen die Fab-Bilder 02/09/21/22/23): kuehle Schatten, Farben ungedaempft (Saettigung 0),
rem Gaenge dunkler und waermer (Belichtungsziel 0,02, Weissabgleich +0,2; Runde 15, 14.11.), Belichtung hoechstens 1,5-fach, leichter blaugruener Nebel (Staerke 0,2, Owner 13.11.), Vignette 0,35, Filmkorn 0,03.
rem Nebel im Spiel einstellen: Aktionsmenue 'Nebel staerker/schwaecher' (0,1-Schritte, 0 = aus, 1 = voller Fab-Vergleich),
rem im Entwicklerfenster (Strg+^) Reiter Tonemap "Underground haze", oder per Skript  setTunnelHaze 0.4 .
rem Braucht Gesamt bcfddbd oder neuer (Dunst-Fix, LAMP-CORE). Die Lampen selbst (kleine Quelle 0,1 m, 3-fach, 6 m
rem Reichweite, rote Signallampen 0,2) kommen erst mit einem neuen Fab-Paket; siehe docs\handover\LAMP-CORE.md.
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "TUN=%CWA%\_OpenPoseidon-Tunnel"
set "BIN=%HERE%bin"
set "MIS=%HERE%missions\tunnel-fab-manuell.Eden"
if not exist "%MIS%\mission.sqm" set "MIS=%TUN%\missions\tunnel-fab-manuell.Eden"
if not exist "%TUN%\@OP_TunnelFab\AddOns\op_tunfab.pbo" (echo Das Fab-Paket fehlt in _OpenPoseidon-Tunnel & pause & exit /b 1)
findstr /c:"commit=" "%BIN%\BUILT-FROM.txt"
findstr /c:"commit=bcfddbd" "%BIN%\BUILT-FROM.txt" >nul || (echo Hinweis: gemessen wurde mit Gesamt bcfddbd. Ein aelterer Build kann mit Dunst schwarz werden.)
set "WGR_CAVE_VIGNETTE=0.35"
set "WGR_CAVE_GRAIN=0.03"
set "WGR_CAVE_TONE_SHADOW_R=0.6"
set "WGR_CAVE_TONE_SHADOW_G=0.95"
set "WGR_CAVE_TONE_SHADOW_B=1.2"
set "WGR_CAVE_DESAT=0"
set "WGR_CAVE_WHITE_TEMP=0.2"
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
if not exist "%HERE%logs" mkdir "%HERE%logs"
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%TUN%" --mod @OP_TunnelFab --test-mission "%MIS%" --log-file "%HERE%logs\tunnel_manuell.log" %*
endlocal
