@echo off
rem Wie F, aber ohne die neue Tunnel-Optik: WGR_CAVE_LOOK=0 (Belichtung, Bloom, Farbgebung wie vorher), WGR_TUNNEL_HAZE=0 (kein Dunst). Das Gluehen der Lampenglaeser bleibt.
rem Fab-Tunnel (@OP_TunnelFab aus _OpenPoseidon-Tunnel) mit dem Licht-AA-Build in bin\ (siehe bin\BUILT-FROM.txt;
rem gebraucht wird Gesamt 9ae94c8 oder neuer, den der Testwaechter mit Auftrag b einspielt).
rem Mission: _OpenPoseidon-Tunnel\missions\tunnel-fab-manuell.Eden -- die Anlage baut sich beim Start auf (2-4 Min.),
rem danach stehst du im Bahntunnel. Funkmenue 0-0-1..8 (0-0-8 = Leuchten an/aus).
rem Neu im Tunnel (Licht-AA, 09.11.): dunklere Belichtung, Farbgebung (Schatten blaugruen, Licht warm), Dunst mit
rem Lichtschleiern um die Lampen, gluehende Lampenglaeser mit Bloom. Lichtkegel und enge Unreal-Reichweite erst,
rem wenn das Fab-Paket mit dem neuen fab_demo.py neu gebaut ist.
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "TUN=%CWA%\_OpenPoseidon-Tunnel"
set "BIN=%HERE%bin"
if not exist "%TUN%\@OP_TunnelFab\AddOns\op_tunfab.pbo" (echo Das Fab-Paket fehlt in _OpenPoseidon-Tunnel & pause & exit /b 1)
findstr /c:"commit=" "%BIN%\BUILT-FROM.txt"
findstr /c:"commit=9ae94c8" "%BIN%\BUILT-FROM.txt" >nul || (echo Achtung: in bin\ liegt noch nicht der neue Build 9ae94c8 -- der Testwaechter muss erst Auftrag b laufen lassen. & pause)
set "WGR_CAVE_LOOK=0"
set "WGR_TUNNEL_HAZE=0"
if not exist "%HERE%logs" mkdir "%HERE%logs"
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%TUN%" --mod @OP_TunnelFab --test-mission "%TUN%\missions\tunnel-fab-manuell.Eden" --log-file "%HERE%logs\tunnel_manuell_alt.log" %*
endlocal
