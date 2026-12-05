@echo off
rem Tunnel-Film: ein Kurzfilm (reines Kameraskript, etwa 2 Minuten) durch die Fab-Tunnelanlage (@OP_TunnelFab).
rem Build MrDudeX-Tunnel (bin\, siehe bin\DEPLOYED-FROM.txt), Mission missions\tunnel-film.Eden (make_tunnel_film.py).
rem Erst baut sich die Anlage auf (Schwarzbild mit Titel, etwa 30 Sekunden), dann laeuft der Film von selbst.
rem Danach stehst du im Bahntunnel. Log: film.log in diesem Ordner. Der Testwaechter startet nichts, solange das Spiel laeuft.
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "BIN=%HERE%bin"
if not exist "%HERE%@OP_TunnelFab\AddOns\op_tunfab.pbo" (echo Das Fab-Paket fehlt: erst fab\4 Fab-Paket bauen.cmd & pause & exit /b 1)
rem Taschenlampen der KI aus: Die Engine schaltet sie unter der Erde von selbst ein (SoldierOldFlashlight.cpp), der Strahl
rem folgt der Blickrichtung und wackelt mit jeder Kopfbewegung -- im Film flackerten sieben Lichtkegel durch die Halle.
set POSEIDON_FLASHLIGHT=0
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%HERE%." --mod @OP_TunnelFab --test-mission "%HERE%missions\tunnel-film.Eden" --log-file "%HERE%film.log" %*
endlocal
