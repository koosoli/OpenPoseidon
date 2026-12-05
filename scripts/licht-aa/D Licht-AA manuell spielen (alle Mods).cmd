@echo off
rem Manueller Test Licht und Kantenglaettung (Prio 4): Gesamt-Build aus bin (Stand bin\BUILT-FROM.txt,
rem 0cdf2b6 = Horizont-MSAA, Rauch/Feuer-MSAA, Jitter-Sperre, weiche Schatten unter Wolken).
rem Spieldaten und Einstellungen aus Remastered; die EXE in Remastered wird NICHT angefasst.
rem Log: logs\manuell_<commit>.log (bitte nach dem Spielen nicht loeschen, ich werte es aus).
rem Nicht starten, solange der Testwaechter gerade einen Lauf macht (go.status).
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODSDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MODS=@OP_Fusion;@OP_Showcase;@OP_SizeProbe;@OP_Swim;@OP_VehicleActions;@OP_VisualUpgrade;@Islands;@MGS2_BigShell_Original;@Peugeot406;@Peugeot406_OP;@ADDONS;@ADDONS_2;@ADDONS_3;@ADDONS_4;@ADDONS_5;@BMW_M4GT3_OP;@MGS_Rex_v09;@Ka50;@Ka60;@Ka60_OP"
set "COMMIT=unbekannt"
for /f "tokens=2 delims==" %%c in ('findstr /b "commit=" "%HERE%bin\BUILT-FROM.txt"') do set "COMMIT=%%c"
if not exist "%HERE%logs" mkdir "%HERE%logs"
echo Build %COMMIT% - Licht/AA NEU (alle Mods). Log: logs\manuell_%COMMIT%.log
echo Tipp: Horizont-Treppen mit TAA vergleichen: Dev-Panel Graphics - FSR 1 aus, Temporal an.
cd /d "%GAME%"
start "" "%HERE%bin\OpenPoseidon.exe" --log-file "%HERE%logs\manuell_%COMMIT%.log" --mods-dir "%MODSDIR%" --mod "%MODS%" --vd 20000 --no-splash --nomap %*
endlocal
