@echo off
rem Manueller Tunnel-Test mit dem Fab-Tunnel (Demo-Karte des Fab-Pakets "Underground Tunnel", @OP_TunnelFab):
rem Build MrDudeX-Tunnel (bin\, siehe bin\BUILT-FROM.txt), Mission missions\tunnel-fab-manuell.Eden. Die Anlage baut
rem sich beim Start auf (2-4 Minuten, Schachtmitte 6400, 5200 auf Everon), danach stehst du im Bahntunnel.
rem Steuerung ueber das Funkmenue: 0 - 0 - 1..8 (Liste erscheint als Hinweis). Log: manuell.log in diesem Ordner.
rem Das alte Tunnel-Kit: "Tunnel-Kit manuell testen.cmd". Der Testwaechter startet nichts, solange das Spiel laeuft.
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "BIN=%HERE%bin"
if not exist "%BIN%\OpenPoseidon.exe" set "BIN=%CWA%\_OpenPoseidon-AiPath\bin"
if not exist "%HERE%@OP_TunnelFab\AddOns\op_tunfab.pbo" (echo Das Fab-Paket fehlt: erst fab\4 Fab-Paket bauen.cmd & pause & exit /b 1)
set "POSEIDON_AI_PATHLOG_HOUSE=1"
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%HERE%." --mod @OP_TunnelFab --test-mission "%HERE%missions\tunnel-fab-manuell.Eden" --log-file "%HERE%manuell.log" %*
endlocal
