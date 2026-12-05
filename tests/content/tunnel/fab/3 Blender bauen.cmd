@echo off
rem Schritt 3: die gespeicherte .blend auf diese Datei ziehen. Schreibt Modelle (MLOD), Texturen (PAA) und
rem config.cpp nach ..\fab-stage und einen Bericht (bericht.txt: Dreiecke je Teil, Texturen, fehlende Normalen).
setlocal
set "BLENDER=H:\SteamLibrary\steamapps\common\Blender\blender.exe"
if "%~1"=="" (echo Bitte die .blend-Datei auf diese .cmd ziehen. & pause & exit /b 1)
"%BLENDER%" "%~1" --background --python "%~dp0..\src\blender_tunnel_fab.py" -- bauen "%~dp0..\fab-stage" --max-dreiecke 0 --max-textur 4096
echo.
type "%~dp0..\fab-stage\bericht.txt"
pause
