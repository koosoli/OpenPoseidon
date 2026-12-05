@echo off
rem Schritt 4: die Modelle binarisieren (ODOL) und alles als PBO packen -> ..\@OP_TunnelFab\AddOns\op_tunfab.pbo
rem Nur kompiliert, wie the development guidelines 1g fuer Fab-Inhalte verlangt. Danach: "5 Fab-Test starten.cmd".
setlocal enabledelayedexpansion
set "TOOLS=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\_EXTRA\tools\PoseidonTools.exe"
set "STAGE=%~dp0..\fab-stage"
set "SRC=%~dp0..\fab-pack-src"
set "MOD=%~dp0..\@OP_TunnelFab"
if not exist "%TOOLS%" (echo PoseidonTools nicht gefunden: %TOOLS% & pause & exit /b 1)
if not exist "%STAGE%\config.cpp" (echo Erst Schritt 3 ausfuehren. & pause & exit /b 1)
if not exist "%SRC%" mkdir "%SRC%"
if not exist "%MOD%\AddOns" mkdir "%MOD%\AddOns"
for %%F in ("%STAGE%\*.p3d") do (
  "%TOOLS%" model convert "%%F" "%SRC%\%%~nxF" || (echo FEHLER bei %%~nxF & pause & exit /b 1)
)
copy /y "%STAGE%\*.paa" "%SRC%\" >nul
copy /y "%STAGE%\config.cpp" "%SRC%\" >nul
copy /y "%STAGE%\*.sqs" "%SRC%\" >nul
copy /y "%STAGE%\LICENSE-FAB.md" "%SRC%\" >nul
"%TOOLS%" pbo pack "%SRC%" "%MOD%\AddOns\op_tunfab.pbo" --prefix op_tunfab || (echo FEHLER beim Packen & pause & exit /b 1)
copy /y "%STAGE%\LICENSE-FAB.md" "%MOD%\" >nul
echo.
echo Fertig: %MOD%\AddOns\op_tunfab.pbo
echo Die Ordner fab-stage und fab-pack-src enthalten unkompilierte Daten des Assets: nicht weitergeben, nicht in git.
pause
