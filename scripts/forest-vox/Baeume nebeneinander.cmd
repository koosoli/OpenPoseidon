@echo off
rem Alle Baumarten nebeneinander (Malden), Freiflug. Optional: hybrid / solstice / solstice-lod, original, herbst ...
rem   Beispiele:  "Baeume nebeneinander.cmd" solstice      "Baeume nebeneinander.cmd" hybrid original
setlocal
set B=
set O=
set G=
set J=sommer
for %%a in (%*) do (
  if /i "%%a"=="original" (set O=-Original) else if /i "%%a"=="ohnegrove" (set G=-OhneGrove) else if /i "%%a"=="herbst" (set J=herbst) else if /i "%%a"=="winter" (set J=winter) else if /i "%%a"=="fruehling" (set J=fruehling) else (set B=-Blaetter %%a)
)
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0Baeume-ansehen.ps1" -Modus reihe %B% %O% -Jahreszeit %J% %G%
if errorlevel 1 pause
