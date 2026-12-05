@echo off
rem Schritt 5: derselbe KI-Test wie mit dem eigenen Kit, mit den Fab-Teilen (OP_TunnelFab*). Ohne Bilder: die
rem Pruefung liest nur Positionen. Ergebnis: ..\ergebnis\fab-...\ergebnis.txt. Der Testwaechter muss laufen.
(echo TAG=fab-%DATE:~6,4%%DATE:~3,2%%DATE:~0,2%-%TIME:~0,2%%TIME:~3,2%& echo FAB=1& echo SHOTS=0) > "%~dp0..\request.txt"
echo Auftrag gestellt.
pause
