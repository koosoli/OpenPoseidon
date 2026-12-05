@echo off
rem Manueller Tunnel-Test: Build MrDudeX-Tunnel (bin\, siehe bin\BUILT-FROM.txt) mit dem Tunnel-Kit v2 und der
rem Mission missions\tunnel-manuell.Eden (baut das Tunnelnetz selbst auf, Deckenleuchten an).
rem Steuerung im Spiel ueber das Funkmenue: 0 - 0 - 1..0 (Liste erscheint beim Start als Hinweis).
rem Spieldaten aus ..\Remastered (wird nicht veraendert). Log: manuell.log in diesem Ordner (mit KI-Weg-Protokoll).
rem Fenster statt Vollbild: diese Datei mit --window aufrufen. Der Testwaechter startet nichts, solange das Spiel laeuft.
setlocal
set "HERE=%~dp0"
set "CWA=%HERE%.."
set "BIN=%HERE%bin"
if not exist "%BIN%\OpenPoseidon.exe" set "BIN=%CWA%\_OpenPoseidon-AiPath\bin"
set "POSEIDON_AI_PATHLOG_HOUSE=1"
cd /d "%BIN%"
start "" "%BIN%\OpenPoseidon.exe" -C "%CWA%\Remastered" --render=wgpu --mods-dir "%HERE%." --mod @OP_TunnelKit --test-mission "%HERE%missions\tunnel-manuell.Eden" --log-file "%HERE%manuell.log" %*
endlocal
