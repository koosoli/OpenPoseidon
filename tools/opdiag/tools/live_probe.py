r"""Log units' state from a game Dec is playing (Claude, Open Malprave, 18 Nov 2026).

Starts the game full screen with the test harness port open (--harness), then every `step` seconds asks it for each
unit of a list - its move, heading, position, damage, can-stand - and writes one line per sample to <out>. Dec plays
normally; nothing is sent but these questions. Stops when the game exits.

    python live_probe.py <exe name> <mission dir> <out file> [step=0.1] [units=e1,e2,e3,e4,f2]
"""
import json
import os
import socket
import subprocess
import sys
import time

GAME = 'G:/CWA-OLI'
EXE, MISSION, OUT = sys.argv[1], sys.argv[2], sys.argv[3]
STEP = float(sys.argv[4]) if len(sys.argv) > 4 else 0.1
UNITS = (sys.argv[5] if len(sys.argv) > 5 else 'e1,e2,e3,e4,f2').split(',')

s = socket.socket()
s.bind(('127.0.0.1', 0))
port = s.getsockname()[1]
s.close()
p = subprocess.Popen([os.path.join(GAME, EXE), '-nosplash', '--harness', str(port), '--test-mission', MISSION],
                     cwd=GAME)
c = None
for _ in range(600):
    try:
        c = socket.create_connection(('127.0.0.1', port), timeout=30)
        break
    except OSError:
        if p.poll() is not None:
            sys.exit('game exited')
        time.sleep(0.25)
f = c.makefile('rw', encoding='utf-8', newline='\n')


def ask(code):
    f.write(json.dumps({'cmd': 'eval', 'code': code}) + '\n')
    f.flush()
    while True:
        line = f.readline()
        if not line:
            raise EOFError
        r = json.loads(line)
        if r.get('ok') is not None:
            return r.get('result')


# one array per unit; a unit not there (deleted) gives "" for its move - no script error
parts = ['[time]'] + ['[triMoveName %s, getDir %s, getPos %s, damage %s, canStand %s]' % (u, u, u, u, u) for u in UNITS]
code = '[' + ', '.join(parts) + ']'
out = open(OUT, 'w', encoding='utf-8')
out.write('# units: %s\n' % ','.join(UNITS))
n = 0
try:
    while p.poll() is None:
        t = time.time()
        try:
            out.write(str(ask(code)) + '\n')
        except (EOFError, OSError):
            break
        n += 1
        if n % 50 == 0:
            out.flush()
        time.sleep(max(0.0, STEP - (time.time() - t)))
finally:
    out.close()
print('samples', n)
