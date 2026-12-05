#!/usr/bin/env python3
"""Fab-Kamerapositionen vermessen (14.11.).

Die Vergleichsposen (tunneloptik-posen-fab.txt) sind von Hand geschaetzt. Dieses Skript

  gen  <posen-fab.txt> <out-posen.txt> [--schritt 1.0 --vor 2 --seit 2 --hoehe 0.5,0,-0.5]
       schreibt fuer jedes Fab-Bild ein Gitter von Augpunkten um die Schaetzung, jeder als Weitwinkelbild
       (110 Grad, gleiche Blickrichtung), dazu zwei Eichbilder (gleiches Auge, um 20 Grad gedreht).
  fit  <posen-fab.txt> <bilderordner> <fab-ordner> <out-posen.txt> [--bericht bericht.txt]
       sucht je Weitwinkelbild Gier, Nick und Sichtfeld, die das Fab-Bild am besten treffen (Kanten der
       Geometrie, lichtunabhaengig normiert), nimmt das beste Auge und schreibt die vermessene Pose im
       Format der Tunnel-Sitzung (Fab-Bild;Auge x;y;z;Ziel x;y;z;Sichtfeld).

Lochkamera: bei festem Auge ist jede Blickrichtung und jedes Sichtfeld eine Umrechnung des Weitwinkelbildes,
deshalb braucht nur der Augpunkt Spielbilder. camSetFov ist tan(halber Winkel); die Eichbilder messen, welcher
horizontale Winkel 110 Grad in diesem Build wirklich ergibt.
"""
import argparse, math, os, sys
import numpy as np

WIDE = 110.0
CAL_YAW = 20.0


def read_poses(path):
    out = []
    for line in open(path, encoding='utf-8'):
        l = line.split('#', 1)[0].strip()
        if ';' not in l:
            continue
        f = [x.strip() for x in l.split(';')]
        v = [float(x) for x in f[1:8]]
        out.append((f[0], np.array(v[0:3]), np.array(v[3:6]), v[6]))
    return out


def basis(d):
    """Kamera-Basis aus Blickrichtung d (Spiel: x, y = Hoehe, z): rechts, oben, vorn."""
    fwd = d / np.linalg.norm(d)
    up0 = np.array([0.0, 1.0, 0.0])
    right = np.cross(up0, fwd)  # Vorzeichen per Eichung geprueft (rechts im Bild = +right)
    right /= np.linalg.norm(right)
    up = np.cross(fwd, right)
    return right, up, fwd


def rot_dir(d, yaw, pitch):
    """d um yaw (Grad, nach rechts) und pitch (Grad, nach oben) drehen."""
    r, u, f = basis(d)
    cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
    cp, sp = math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
    return f * cp * cy + r * cp * sy + u * sp


def fmt(v):
    return ('%.3f' % v).rstrip('0').rstrip('.')


def gen(a):
    poses = read_poses(a.posen)
    hs = [float(x) for x in a.hoehe.split(',')]
    lines = ['# Posensuche (posensuche.py gen, Schritt %g m): je Fab-Bild ein Augengitter, Weitwinkel %g Grad' % (a.schritt, WIDE)]
    for name, eye, tgt, fov in poses:
        d = tgt - eye
        r, u, f = basis(d)
        fh = np.array([f[0], 0.0, f[2]]); fh /= np.linalg.norm(fh)
        rh = np.array([r[0], 0.0, r[2]]); rh /= np.linalg.norm(rh)
        n = 0
        for i in range(-a.vor, a.vor + 1):
            for j in range(-a.seit, a.seit + 1):
                for h in hs:
                    e = eye + fh * i * a.schritt + rh * j * a.schritt + np.array([0, h, 0])
                    t = e + d
                    lines.append('%sv%+dr%+dh%+d;%s;%s;%g' % (name, i, j, int(round(h * 10)),
                                 ';'.join(fmt(x) for x in e), ';'.join(fmt(x) for x in t), WIDE))
                    n += 1
        print(name, n, 'Augen')
    # Eichung: erstes Fab-Auge, geradeaus und 20 Grad nach rechts
    name, eye, tgt, fov = poses[0]
    d = tgt - eye
    for k, yaw in (('a', 0.0), ('b', CAL_YAW)):
        t = eye + rot_dir(d, yaw, 0.0) * np.linalg.norm(d)
        lines.append('99eich%s;%s;%s;%g' % (k, ';'.join(fmt(x) for x in eye), ';'.join(fmt(x) for x in t), WIDE))
    open(a.out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print(len(lines) - 1, 'Posen ->', a.out)


# ---------------------------------------------------------------- Bildvergleich
def load_gray(path, w):
    from PIL import Image
    im = Image.open(path).convert('RGB')
    h = int(round(w * im.height / im.width))
    a = np.asarray(im.resize((w, h), Image.BILINEAR), dtype=np.float32) / 255.0
    lum = 0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2]
    return np.log(lum + 0.01)


def blur(x, s):
    from scipy.ndimage import gaussian_filter
    return gaussian_filter(x, s)


def features(g):
    """Lichtunabhaengige Kantenkarte: lokal normierte Log-Helligkeit -> Gradient (gx, gy) / Betrag."""
    m = blur(g, 6)
    sd = np.sqrt(blur((g - m) ** 2, 6)) + 0.05
    n = (g - m) / sd
    gx = np.zeros_like(n); gy = np.zeros_like(n)
    gx[:, 1:-1] = n[:, 2:] - n[:, :-2]
    gy[1:-1, :] = n[2:, :] - n[:-2, :]
    mag = np.sqrt(gx * gx + gy * gy) + 1e-6
    w = np.minimum(mag, 3.0)
    return gx / mag * w, gy / mag * w


def sample(img, x, y):
    from scipy.ndimage import map_coordinates
    return map_coordinates(img, [y, x], order=1, mode='constant', cval=np.nan)


def view_coords(W, H, tan_f, yaw, pitch, Ww, Hw, tan_w):
    """Pixelgitter der Fab-Ansicht (W x H, horiz. tan_f, um yaw/pitch gegen das Weitbild gedreht) ->
    Koordinaten im Weitbild (Ww x Hw, horiz. tan_w)."""
    xs = (np.arange(W) + 0.5) / W * 2 - 1
    ys = (np.arange(H) + 0.5) / H * 2 - 1
    X, Y = np.meshgrid(xs * tan_f, -ys * tan_f * H / W)
    cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
    cp, sp = math.cos(math.radians(pitch)), math.sin(math.radians(pitch))
    # Strahl im Fab-Kamerarahmen (x rechts, y oben, z vorn) -> Weitbild-Rahmen: erst pitch, dann yaw
    x0, y0, z0 = X, Y, np.ones_like(X)
    y1 = y0 * cp + z0 * sp; z1 = -y0 * sp + z0 * cp; x1 = x0
    x2 = x1 * cy + z1 * sy; z2 = -x1 * sy + z1 * cy; y2 = y1
    ok = z2 > 1e-3
    u = np.where(ok, x2 / z2, 9) / tan_w
    v = np.where(ok, y2 / z2, 9) / (tan_w * Hw / Ww)
    px = (u + 1) / 2 * Ww - 0.5
    py = (1 - v) / 2 * Hw - 0.5
    return px, py


def score(fab_fx, fab_fy, wide_fx, wide_fy, px, py):
    sx = sample(wide_fx, px, py); sy = sample(wide_fy, px, py)
    ok = ~np.isnan(sx)
    if ok.mean() < 0.97:
        return -1.0
    a = np.concatenate([fab_fx[ok], fab_fy[ok]]); b = np.concatenate([sx[ok], sy[ok]])
    a = a - a.mean(); b = b - b.mean()
    return float((a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-9))


def search(fab, wide, tan_w, fov0, coarse=True, start=None):
    ffx, ffy = fab; wfx, wfy = wide
    H, W = ffx.shape; Hw, Ww = wfx.shape
    best = (-2, None)
    if start is None:
        yaws = np.arange(-24, 24.1, 3); pitches = np.arange(-18, 18.1, 3)
        fovs = [fov0 * k for k in (0.7, 0.8, 0.9, 1.0, 1.1, 1.2, 1.35)]
    else:
        y0, p0, f0 = start
        yaws = y0 + np.arange(-2.4, 2.41, 0.6); pitches = p0 + np.arange(-2.4, 2.41, 0.6)
        fovs = [f0 * k for k in (0.94, 0.97, 1.0, 1.03, 1.06)]
    for fv in fovs:
        tf = math.tan(math.radians(fv / 2))
        for yw in yaws:
            for pt in pitches:
                px, py = view_coords(W, H, tf, yw, pt, Ww, Hw, tan_w)
                s = score(ffx, ffy, wfx, wfy, px, py)
                if s > best[0]:
                    best = (s, (float(yw), float(pt), float(fv)))
    return best


def calib(folder, w):
    a = features(load_gray(os.path.join(folder, 'vgl-99eicha.png'), w))
    b = features(load_gray(os.path.join(folder, 'vgl-99eichb.png'), w))
    H, W = a[0].shape
    best = (-2, None, 1)
    # b ist um 20 Grad gedreht (Vorzeichen im Bild unbekannt): Bildpunkte von b liegen in a bei +-20 Grad.
    for sign in (1, -1):
     for tw in np.arange(1.0, 2.2, 0.01):
        crop = math.tan(math.radians(20.0))  # Ausschnitt von b: +-20 Grad horizontal
        px, py = view_coords(W // 2, H // 2, crop, sign * CAL_YAW, 0.0, W, H, tw)
        # Ausschnitt aus b (geradeaus, gleiches tan) gegen a an Stelle yaw+20
        qx, qy = view_coords(W // 2, H // 2, crop, 0.0, 0.0, W, H, tw)
        sa = sample(a[0], px, py); sb = sample(b[0], qx, qy)
        sa2 = sample(a[1], px, py); sb2 = sample(b[1], qx, qy)
        ok = ~(np.isnan(sa) | np.isnan(sb))
        if ok.mean() < 0.9:
            continue
        x = np.concatenate([sa[ok], sa2[ok]]); y = np.concatenate([sb[ok], sb2[ok]])
        x = x - x.mean(); y = y - y.mean()
        s = float((x * y).sum() / (np.sqrt((x * x).sum() * (y * y).sum()) + 1e-9))
        if s > best[0]:
            best = (s, float(tw), sign)
    return best


def fit(a):
    poses = read_poses(a.posen)
    W = a.breite
    s_cal, tan_w, ysign = calib(a.bilder, W * 2)
    rep = ['Eichung: tan_w=%.3f (110 Grad Soll %.3f), Gier-Vorzeichen %+d, Guete %.3f' % (
        tan_w, math.tan(math.radians(WIDE / 2)), ysign, s_cal)]
    print(rep[0])
    files = os.listdir(a.bilder)
    out = ['# Vermessene Fab-Posen (posensuche.py fit, %s): Fab-Bild;Auge x;y;z;Ziel x;y;z;Sichtfeld' % os.path.basename(a.bilder)]
    for name, eye, tgt, fov in poses:
        if a.befehl:  # Posendatei aus einem frueheren fit: Sichtfeld ist der camSetFov-Winkel, nicht der Bildwinkel
            fov = 2 * math.degrees(math.atan(math.tan(math.radians(fov / 2)) * tan_w / math.tan(math.radians(WIDE / 2))))
        fab = features(load_gray(os.path.join(a.fab, name + '.jpg'), W))
        cands = sorted(f for f in files if f.startswith('vgl-%sv' % name))
        res = []
        for fn in cands:
            wide = features(load_gray(os.path.join(a.bilder, fn), W * 2))
            s, prm = search(fab, wide, tan_w, fov)
            res.append((s, fn, prm, wide))
        res.sort(key=lambda r: -r[0])
        top = []
        for s, fn, prm, wide in res[:4]:
            s2, prm2 = search(fab, wide, tan_w, fov, start=prm)
            top.append((s2, fn, prm2))
        top.sort(key=lambda r: -r[0])
        s, fn, (yw, pt, fv) = top[0]
        tag = fn[len('vgl-'):-len('.png')]
        # Auge aus dem Gitternamen zurueckrechnen
        import re
        # TunnelOptik macht aus '+' im Dateinamen '_' (Safe)
        m = re.match(r'%sv([+_-]\d+)r([+_-]\d+)h([+_-]\d+)' % re.escape(name), tag.replace('_', '+'))
        i, j, h = int(m.group(1)), int(m.group(2)), int(m.group(3)) / 10.0
        d = tgt - eye
        r, u, f = basis(d)
        fh = np.array([f[0], 0, f[2]]); fh /= np.linalg.norm(fh)
        rh = np.array([r[0], 0, r[2]]); rh /= np.linalg.norm(rh)
        e = eye + fh * i * a.schritt + rh * j * a.schritt + np.array([0, h, 0])
        nd = rot_dir(d, ysign * yw, pt)
        t = e + nd * 10.0
        # Sichtfeld fuer camSetFov: camSetFov-tan * tan_w/tan(55) = Bild-tan (Eichung), also Bild-tan / Faktor
        fov_cmd = 2 * math.degrees(math.atan(math.tan(math.radians(fv / 2)) * math.tan(math.radians(WIDE / 2)) / tan_w))
        out.append('%s;%s;%s;%s' % (name, ';'.join(fmt(x) for x in e), ';'.join(fmt(x) for x in t), fmt(fov_cmd)))
        line = '%s: bestes Auge %s (vor %+d, seitlich %+d, Hoehe %+.1f m), Gier %+.1f, Nick %+.1f, Sichtfeld %.1f (Befehl %.1f), Guete %.3f; Zweite: %s' % (
            name, tag, i, j, h, yw, pt, fv, fov_cmd, s, ', '.join('%s %.3f' % (x[1][4:-4], x[0]) for x in res[1:4]))
        print(line, flush=True); rep.append(line)
        # Sichtpruefung: Fab | bester Ausschnitt aus dem Weitbild
        if a.bericht:
            from PIL import Image
            wb = Image.open(os.path.join(a.bilder, fn)).convert('RGB')
            Ww, Hw = wb.size
            fb = Image.open(os.path.join(a.fab, name + '.jpg')).convert('RGB').resize((640, 360))
            px, py = view_coords(640, 360, math.tan(math.radians(fv / 2)), yw, pt, Ww, Hw, tan_w)
            arr = np.asarray(wb, dtype=np.float32)
            ch = [np.nan_to_num(sample(arr[..., c], px, py)) for c in range(3)]
            cut = Image.fromarray(np.clip(np.stack(ch, -1), 0, 255).astype(np.uint8))
            sheet = Image.new('RGB', (1290, 360)); sheet.paste(fb, (0, 0)); sheet.paste(cut, (650, 0))
            sheet.save(os.path.splitext(a.bericht)[0] + '-%s.jpg' % name, quality=85)
    open(a.out, 'w', encoding='utf-8').write('\n'.join(out) + '\n')
    if a.bericht:
        open(a.bericht, 'w', encoding='utf-8').write('\n'.join(rep) + '\n')


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest='cmd', required=True)
    g = sp.add_parser('gen'); g.add_argument('posen'); g.add_argument('out')
    g.add_argument('--schritt', type=float, default=1.0); g.add_argument('--vor', type=int, default=2)
    g.add_argument('--seit', type=int, default=2); g.add_argument('--hoehe', default='-0.5,0,0.5')
    f = sp.add_parser('fit'); f.add_argument('posen'); f.add_argument('bilder'); f.add_argument('fab'); f.add_argument('out')
    f.add_argument('--schritt', type=float, default=1.0); f.add_argument('--breite', type=int, default=160)
    f.add_argument('--bericht')
    f.add_argument('--befehl', action='store_true', help='Sichtfeld der Posendatei ist ein camSetFov-Winkel (fit-Ausgabe)')
    a = ap.parse_args()
    gen(a) if a.cmd == 'gen' else fit(a)


if __name__ == '__main__':
    main()
