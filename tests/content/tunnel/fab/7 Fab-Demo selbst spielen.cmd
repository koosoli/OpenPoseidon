@echo off
rem Fab-Demo-Karte zum Selberspielen: baut die Anlage auf, stellt dich in den Bahntunnel und laesst das Spiel offen.
rem Der Schacht (Treppe und Aufzug nach oben) liegt 38 m westlich. Der Testwaechter muss laufen.
(echo TEST=fabdemo& echo MANUELL=1& echo SHOTS=0& echo TAG=fabdemo-selbst-%DATE:~6,4%%DATE:~3,2%%DATE:~0,2%-%TIME:~0,2%%TIME:~3,2%) > "%~dp0..\request.txt"
echo Auftrag gestellt. Das Spiel startet gleich.
pause
