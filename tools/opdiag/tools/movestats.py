"""movestats.py (Claude, CoF port chat, job 87): movement quality of the CoF monsters in a Malprave debug-build run
around the Dum_mesto2 house test spot (mwchase / mwstairs missions). Per monster:
  flicker        move changes less than 0.1 s apart (a visible animation stutter), split chasing / not chasing
  turnSpot       turn-on-the-spot moves started
  unstick        cofChase6 unstick events
  door           seconds within 2.5 m of a door of the house, and of that, seconds slower than 0.5 m/s (a stall)
  stairsOk       every sample between the floors lies on the stair ramp
  python movestats.py <events.jsonl> [...]
"""
import json, math, sys
CX, CZ, D = 9704.71, 1572.04, math.radians(14.8969)
GROUND = 13.06
DOORS_MODEL = [(-5.04, 1.93), (5.04, 1.93)]   # Paths LOD "in1" (west), "in2" (east)


def to_world(mx, mz):
    return CX + mx * math.cos(D) + mz * math.sin(D), CZ - mx * math.sin(D) + mz * math.cos(D)


def to_local(x, z):
    dx, dz = x - CX, z - CZ
    return dx * math.cos(D) - dz * math.sin(D), dx * math.sin(D) + dz * math.cos(D)


DOORS = [to_world(*p) for p in DOORS_MODEL]


def main(paths):
    for path in paths:
        E = [json.loads(l) for l in open(path, encoding='utf-8', errors='replace')]
        units = sorted({e['unit']['name'] for e in E if isinstance(e.get('unit'), dict) and e['unit'].get('cls', '').startswith('CoFS')})
        print('==', path)
        tot = dict(flick=0, turns=0, unstick=0, door=0.0, stall=0.0)
        for u in units:
            ch = [(e['t'], e.get('what')) for e in E if e['ev'] == 'chase' and e['unit']['name'] == u]
            def chasing(t):
                s = False
                for tt, w in ch:
                    if tt <= t and w != 'unstick':
                        s = w not in ('stop_no_target', 'stop_blocked')
                return s
            mv = [e for e in E if e['ev'] == 'move' and e['unit']['name'] == u]
            fl = [b for a, b in zip(mv, mv[1:]) if b['t'] - a['t'] < 0.1]
            flc = sum(1 for b in fl if chasing(b['t']))
            turns = sum(1 for e in mv if 'turn' in e['to'])
            uns = sum(1 for t, w in ch if w == 'unstick')
            tr = [e for e in E if e['ev'] == 'trail' and e['unit']['name'] == u]
            atdoor = lambda e: (e['unit']['pos'][2] - GROUND < 1.2 and   # ground level only (upstairs is above the doors)
                                min(math.hypot(e['unit']['pos'][0] - x, e['unit']['pos'][1] - z) for x, z in DOORS) < 2.5)
            door = sum(0.25 for e in tr if atdoor(e))
            stall = sum(0.25 for e in tr if atdoor(e) and e['speed'] < 0.5 and 'attack' not in e['move'])
            bad = 0
            for e in tr:
                mx, mz = to_local(*e['unit']['pos'][:2])
                h = e['unit']['pos'][2] - GROUND
                if abs(mx) < 5 and abs(mz) < 9.5 and 0.4 < h < 3.2 and not (-2.3 < mx < 1.9 and -1.7 < mz < 1.7):
                    bad += 1
            print('  %-20s flicker %3d (chasing %d, not %d)  turnSpot %3d  unstick %2d  door %5.2f s stall %5.2f s  stairsOk %s'
                  % (u, len(fl), flc, len(fl) - flc, turns, uns, door, stall, 'yes' if bad == 0 else 'NO (%d)' % bad))
            tot['flick'] += len(fl); tot['turns'] += turns; tot['unstick'] += uns; tot['door'] += door; tot['stall'] += stall
        deaths = ['%s %.1f' % (e['unit']['name'], e['t']) for e in E if e['ev'] == 'death']
        # a chaser standing still next to its live target for more than 5 s (the job 87 "blocked" deadlock)
        print('  total: flicker %(flick)d, turnSpot %(turns)d, unstick %(unstick)d, door %(door).2f s, stall %(stall).2f s' % tot,
              '| deaths:', ', '.join(deaths))


if __name__ == '__main__':
    main(sys.argv[1:])
