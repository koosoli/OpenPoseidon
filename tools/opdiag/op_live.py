"""Talk to the Open Poseidon game being played (from Open Malprave), through the game's own harness (Claude, 19 Nov 2026).

Dec, 19 Nov 2026: "You can start live testing again. Make sure open malprave test has screenshot ability inbuilt so
you can take from it directly and anything else" / "I thought original malprave had that ability?" - it has: the
harness (HarnessServer, ported from Malprave with mwDiag) is in BOTH exes and takes a screenshot from the game's own
picture, runs script, and (Diag exe) every diag_* command.  It only listens when the game is started with
`--harness <port>` (localhost only).  This tool starts the game that way and talks to it.

    python op_live.py launch [--diag] [--mission <dir.eden>] [-- extra args]
                                   start the game with the harness on port 47811 (refuses if one is running)
    python op_live.py shot [name]  a screenshot from the game itself -> <game>\\_mw\\live\\<name>.png (path printed)
    python op_live.py eval <sqf>   evaluate script, print the result      (e.g.  eval "getPos player")
    python op_live.py exec <sqf>   run script statements
    python op_live.py status       is it listening; mission time, the player's place, what he is in
    python op_live.py cmd <json>   any harness command ({"cmd":"diag_inspect","unit":"player"} - Diag exe)

<game>\\Open Malprave Live.bat starts the game the same way for Dec, so any game he starts can be looked at.
Script notes (CWA): no single quotes; see the om-testing skill / docs/DEBUG-TOOLS.md for the tri* commands.
"""
import json
import os
import socket
import subprocess
import sys
import time

GAME = r'G:\CWA-OLI'
PORT = 47811
LIVE = os.path.join(GAME, '_mw', 'live')


def running():
    out = subprocess.run(['tasklist'], capture_output=True, text=True).stdout.lower()
    return [n for n in ('open malprave.exe', 'open malprave diag.exe') if n in out]


def send(obj, timeout=30.0):
    with socket.create_connection(('127.0.0.1', PORT), timeout=5.0) as s:
        s.settimeout(timeout)
        s.sendall((json.dumps(obj) + '\n').encode('utf-8'))
        buf = b''
        while True:
            chunk = s.recv(65536)
            if not chunk:
                raise ConnectionError('the harness closed the connection')
            buf += chunk
            while b'\n' in buf:
                line, buf = buf.split(b'\n', 1)
                if not line.strip():
                    continue
                r = json.loads(line)
                if 'ok' in r:  # (events have no 'ok')
                    return r


def listening():
    try:
        socket.create_connection(('127.0.0.1', PORT), timeout=1.0).close()
        return True
    except OSError:
        return False


def main(argv):
    if not argv:
        print(__doc__)
        return 1
    what, rest = argv[0], argv[1:]
    if what == 'launch':
        if running():
            print('already running:', ', '.join(running()), '- not starting another')
            return 1
        diag = '--diag' in rest
        extra = rest[rest.index('--') + 1:] if '--' in rest else []
        exe = os.path.join(GAME, 'OpenPoseidon.exe')
        args = [exe, '--harness', str(PORT)]
        if '--mission' in rest:
            args += ['--test-mission', rest[rest.index('--mission') + 1]]
        if diag and '--diag' not in extra:
            # mwDiag (3D overlay: diag_skeleton lines, labels, shot paths) is only on with an output folder;
            # without it diag_draw / diag_skeleton draw nothing (19 Nov 2026)
            args += ['--diag', os.path.join(GAME, '_mw', 'diag_live'), '--diag-draw']
        subprocess.Popen(args + extra, cwd=GAME)
        for _ in range(240):
            if listening():
                print('launched %s, harness on %d' % (os.path.basename(exe), PORT))
                return 0
            time.sleep(0.5)
        print('launched, but the harness did not answer in 2 minutes')
        return 1
    if not listening():
        print('no game listening on %d: start it with "op_live.py launch"' % PORT)
        return 1
    if what == 'shot':
        os.makedirs(LIVE, exist_ok=True)
        name = rest[0] if rest else time.strftime('live-%Y%m%d-%H%M%S')
        path = os.path.join(LIVE, name + '.png')
        if os.path.exists(path):
            os.remove(path)
        r = send({'cmd': 'screenshot', 'path': path})
        if not r.get('ok'):
            print('failed:', r)
            return 1
        for _ in range(50):  # (written with the next frame)
            if os.path.exists(path) and os.path.getsize(path) > 0:
                break
            time.sleep(0.1)
        print(path if os.path.exists(path) else 'asked, but no file yet: ' + path)
        return 0
    if what in ('eval', 'exec'):
        r = send({'cmd': what, 'code': ' '.join(rest)})
        print(r.get('result', r))
        return 0 if r.get('ok') else 1
    if what == 'status':
        code = 'format ["time %1 | pos %2 | in %3 | glass %4", time, getPos player, typeOf vehicle player, triLensDrops]'
        r = send({'cmd': 'eval', 'code': code})
        print(r.get('result', r))
        return 0
    if what == 'cmd':
        r = send(json.loads(' '.join(rest)))
        print(json.dumps(r, indent=1))
        return 0 if r.get('ok') else 1
    print(__doc__)
    return 1


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
