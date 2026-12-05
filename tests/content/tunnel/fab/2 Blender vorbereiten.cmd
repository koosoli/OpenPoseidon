@echo off
rem Schritt 2: Blender oeffnet sich mit den Zielen OP_tunnel_* (Hilfslinien unseres Tunnel-Kits) und allen
rem exportierten Fab-Teilen in der Sammlung "Fab Import". Dann die passenden Teile auf die Hilfslinien setzen und
rem mit Strg+P an das jeweilige Ziel haengen; als .blend speichern (z. B. H:\OpenPoseidonAssets\fab\underground-tunnel\tunnel.blend).
setlocal
set "BLENDER=H:\SteamLibrary\steamapps\common\Blender\blender.exe"
set "EXPORT=H:\OpenPoseidonAssets\fab\underground-tunnel\ue-export"
if not exist "%BLENDER%" (echo Blender nicht gefunden: %BLENDER% - Pfad oben anpassen. & pause & exit /b 1)
start "" "%BLENDER%" --python "%~dp0..\src\blender_tunnel_fab.py" -- vorbereiten "%EXPORT%"
