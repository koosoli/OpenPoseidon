@echo off
rem Vergleich: derselbe Build, aber die neuen Licht/AA-Wege abgeschaltet (Wolken und Rauch ueber MSAA
rem wie vorher, Schatten unter Wolken nicht weicher, TAA ohne Anti-Flimmern, RCAS ohne Rauschterm,
rem alle lokalen Schattenkacheln 256x256 statt der grossen Taschenlampen-Kachel). Jitter-Sperre, weiche
rem Schatten lokaler Lichter und die schnellere Lichtschleife (LIGHT-LIN, bildgleich) bleiben an.
rem Spieldaten und Einstellungen aus Remastered; die EXE in Remastered wird NICHT angefasst.
rem Log: logs\manuell_alt_<commit>.log (bitte nach dem Spielen nicht loeschen, ich werte es aus).
rem Nicht starten, solange der Testwaechter gerade einen Lauf macht (go.status).
setlocal
set "HERE=%~dp0"
set "GAME=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Remastered"
set "MODSDIR=H:\SteamLibrary\steamapps\common\ARMA Cold War Assault\Mods"
set "MODS=@OP_Fusion;@OP_Showcase;@OP_SizeProbe;@OP_Swim;@OP_VehicleActions;@OP_VisualUpgrade;@Islands;@MGS2_BigShell_Original;@Peugeot406;@Peugeot406_OP;@ADDONS;@ADDONS_2;@ADDONS_3;@ADDONS_4;@ADDONS_5;@BMW_M4GT3_OP;@MGS_Rex_v09;@Ka50;@Ka60;@Ka60_OP"
set "COMMIT=unbekannt"
for /f "tokens=2 delims==" %%c in ('findstr /b "commit=" "%HERE%bin\BUILT-FROM.txt"') do set "COMMIT=%%c"
if not exist "%HERE%logs" mkdir "%HERE%logs"
set "WGR_CLOUD_COMPOSITE_MS=0"
set "WGR_SMOKE_COMPOSITE_MS=0"
set "WGR_CLOUD_SUN_ANGULAR_RADIUS=0.266"
set "WGR_TAAU_ANTIFLICKER=0"
set "WGR_RCAS_DENOISE=0"
set "WGR_LOCAL_SHADOW_HERO=0"
echo Build %COMMIT% - Licht/AA ALT zum Vergleich (alle Mods). Log: logs\manuell_alt_%COMMIT%.log
cd /d "%GAME%"
start "" "%HERE%bin\OpenPoseidon.exe" --log-file "%HERE%logs\manuell_alt_%COMMIT%.log" --mods-dir "%MODSDIR%" --mod "%MODS%" --vd 20000 --no-splash --nomap %*
endlocal
