@echo off
rem Schritt 1: das gekaufte Tunnel-Paket aus Unreal 5.3 als FBX/TGA exportieren.
rem Die .uproject-Datei des Unreal-Projekts, in das du das Fab-Paket hinzugefuegt hast, auf diese Datei ziehen
rem (oder als Parameter angeben). Content-Ordner unten anpassen, falls er anders heisst. OP_UE_MAP leer lassen:
rem die Demo-Karte des Pakets wird selbst gesucht (Anordnung, Lichter, Abziehbilder -> layout.json).
setlocal
set "UE=C:\Program Files\Epic Games\UE_5.3\Engine\Binaries\Win64\UnrealEditor-Cmd.exe"
set "OP_UE_SRC=/Game/UndergroundTunnel"
set "OP_UE_MAP="
set "OP_UE_OUT=H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export"
if "%~1"=="" (echo Bitte die .uproject-Datei auf diese .cmd ziehen. & pause & exit /b 1)
if not exist "%UE%" (echo Unreal 5.3 nicht gefunden: %UE% - Pfad oben in dieser Datei anpassen. & pause & exit /b 1)
echo Export von %OP_UE_SRC% nach %OP_UE_OUT% ...
"%UE%" "%~1" -run=pythonscript -script="%~dp0..\src\ue_export_tunnel.py" -unattended -nosplash
echo.
echo Fertig. Bericht: %OP_UE_OUT%\export.log  (dort auch meshes.json mit den Groessen der Teile)
pause
