"""Compare two feature cells (Overpass vs OpenFreeMap): count and length per kind, each way clipped to the cell.

python scripts/fableflight_compare_cells.py <cache>/content-stream/features/<lat>_<lon>.json ...
"""
import json, math, sys, collections
def clip(a,b,S,W,N,E):
    t0,t1=0.0,1.0
    dx=b['lon']-a['lon']; dy=b['lat']-a['lat']
    for p_,q_ in ((-dx,a['lon']-W),(dx,E-a['lon']),(-dy,a['lat']-S),(dy,N-a['lat'])):
        if p_==0:
            if q_<0: return 0
            continue
        r=q_/p_
        if p_<0: t0=max(t0,r)
        else: t1=min(t1,r)
        if t0>t1: return 0
    return t1-t0
def stats(p):
    d = json.load(open(p, encoding='utf-8'))
    la,lo=[int(x) for x in p.split('/')[-1][:-5].split('_')]
    S,W=la*.02,lo*.02; N,E=S+.02,W+.02
    c = collections.Counter(); L = collections.Counter()
    for e in d['elements']:
        t = e.get('tags', {}); g = e.get('geometry') or []
        k = None
        if 'highway' in t:
            hw = t['highway']
            if t.get('bridge','no')!='no' or t.get('tunnel','no')!='no' or hw in ('construction','proposed','steps') or t.get('area')=='yes': continue
            path = hw in ('path','footway','cycleway','track','bridleway')
            k = 'unpaved' if (path or t.get('surface') in ('unpaved','gravel','dirt','ground','sand')) else 'paved'
        elif t.get('waterway') in ('river','stream','canal','drain','ditch'): k='waterway'
        elif t.get('natural')=='water' or t.get('landuse')=='reservoir' or t.get('waterway')=='riverbank': k='water'
        elif t.get('landuse')=='forest' or t.get('natural')=='wood': k='forest'
        if not k: continue
        c[k]+=1
        for a,b in zip(g,g[1:]):
            L[k]+=clip(a,b,S,W,N,E)*math.hypot((b['lat']-a['lat'])*111320,(b['lon']-a['lon'])*111320*math.cos(math.radians(a['lat'])))
    return c, L
for p in sys.argv[1:]:
    c,L = stats(p)
    print(p.split('/')[-3], {k:(c[k], round(L[k])) for k in sorted(c)})
