@echo off
rem Fab-Demo-Karte (fab_demo.py): baut die ganze Demo-Anlage des Fab-Pakets auf Everon auf und testet sie mit Bildern.
rem Ergebnis: ..\ergebnis\fabdemo-...\ergebnis.txt und Bilder. Der Testwaechter muss laufen.
(echo TEST=fabdemo& echo TAG=fabdemo-%DATE:~6,4%%DATE:~3,2%%DATE:~0,2%-%TIME:~0,2%%TIME:~3,2%) > "%~dp0..\request.txt"
echo Auftrag gestellt.
pause
