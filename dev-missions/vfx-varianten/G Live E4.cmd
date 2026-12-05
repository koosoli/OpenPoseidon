@echo off
rem VFX-Variante E4 (Lauf r104, Build ab 20a7842): Epic-Licht + Schwaden (VORT 6, SMALL 4)
rem Live-Test: du stehst als Soldat vor dem Cafe in Morton mit VFX-Raketenwerfer, Handgranaten und Munitionskiste
rem (wie F VFX selbst schiessen). Werte dieser Variante: varianten\E4.txt - waehrend des Spiels aenderbar.
rem Nicht starten, solange ein Test laeuft (go.status) oder ein anderes Spiel offen ist.
set "POSEIDON_USER_DIR=%~dp0user-neu"
set "WGR_FX_FILE=%~dp0varianten\E4.txt"
set "POSEIDON_SMOKE_LIFETIME_SCALE=1"
set "POSEIDON_SMOKE_LOOK_ALPHA=0.6"
call "%~dp0D VFX manuell spielen.cmd" --render wgpu --test-mission "%~dp0missions\vfx-schiessen.eden" %*
