"""Tunnel-Film: alle Geraeusche und die Musik rechnerisch erzeugt (MrDudeX, 13.11.2026) -- keine fremden Aufnahmen.

    python film_sounds.py <zielordner>        (braucht numpy und ffmpeg mit libvorbis)

wind.ogg      Wind an der Oberflaeche (20 s, nahtlos)
tunnel.ogg    Tunnel: tiefes Rauschen der Lueftung, Tropfen mit Hall, fernes Metall (24 s, nahtlos)
aufzug.ogg    Aufzug: Motor, Rattern der Fuehrung (17 s), am Ende Schlag beim Aufsetzen
schlag.ogg    einzelner Metallschlag mit Hall (Tor, Aufsetzen)
musik.ogg     dunkle Flaeche in d-Moll, langsam an- und abschwellend (125 s)
"""
import subprocess
import sys
import wave
from pathlib import Path

import numpy as np

SR = 44100
rng = np.random.default_rng(1311)


def noise(n):
    return rng.standard_normal(n)


def lowpass(x, fc):
    """Einpoliger Tiefpass, mehrfach angewandt = weicher."""
    a = np.exp(-2 * np.pi * fc / SR)
    y = np.empty_like(x)
    acc = 0.0
    b = 1 - a
    for i in range(len(x)):  # kurz genug (einige 100000 Werte)
        acc = a * acc + b * x[i]
        y[i] = acc
    return y


def fft_band(x, lo, hi, soft=0.3):
    """Bandpass im Frequenzraum (nahtlos, da periodisch)."""
    X = np.fft.rfft(x)
    f = np.fft.rfftfreq(len(x), 1 / SR)
    g = np.clip((f - lo * (1 - soft)) / (lo * soft + 1e-9), 0, 1) * np.clip((hi * (1 + soft) - f) / (hi * soft + 1e-9), 0, 1)
    return np.fft.irfft(X * g, len(x))


def reverb(x, secs=2.8, wet=0.5, tail=True, damp=3500):
    """Faltungshall mit abklingendem, gedaempftem Rauschen (grosser Betonraum)."""
    n = int(secs * SR)
    t = np.arange(n) / SR
    ir = noise(n) * np.exp(-t * 6.9 / secs)
    ir = fft_band(ir, 80, damp)
    ir[: int(0.012 * SR)] *= 0.2
    ir /= np.sqrt(np.sum(ir ** 2))
    m = len(x) + (n if tail else 0)
    N = 1 << int(np.ceil(np.log2(len(x) + n)))
    y = np.fft.irfft(np.fft.rfft(x, N) * np.fft.rfft(ir, N), N)[:m]
    d = np.zeros(m)
    d[: len(x)] = x
    return (1 - wet) * d + wet * y


def wrap_reverb(x, **kw):
    """Hall fuer nahtlose Schleifen: der Nachhall laeuft in den Anfang hinein."""
    y = reverb(x, tail=True, **kw)
    out = y[: len(x)].copy()
    rest = y[len(x):]
    out[: len(rest)] += rest[: len(out)]
    return out


def norm(x, peak=0.8):
    return x / (np.max(np.abs(x)) + 1e-9) * peak


def fade(x, a=0.02, b=0.05):
    n1, n2 = int(a * SR), int(b * SR)
    x = x.copy()
    x[:n1] *= np.linspace(0, 1, n1)
    x[-n2:] *= np.linspace(1, 0, n2)
    return x


def clang(f0, dur, seed):
    """Metallschlag: unharmonische Teiltoene, schnell abklingend."""
    r = np.random.default_rng(seed)
    t = np.arange(int(dur * SR)) / SR
    y = np.zeros_like(t)
    for k, ratio in enumerate([1.0, 2.76, 5.4, 8.93, 13.34, 18.6]):
        y += r.uniform(0.4, 1.0) / (k + 1) * np.sin(2 * np.pi * f0 * ratio * t + r.uniform(0, 6)) * np.exp(-t * (2.0 + 1.6 * k) / dur * 3)
    y += 0.5 * fft_band(r.standard_normal(len(t)), 300, 4000) * np.exp(-t * 60)
    return y


def drip(seed):
    r = np.random.default_rng(seed)
    t = np.arange(int(0.09 * SR)) / SR
    f = r.uniform(900, 1900)
    return np.sin(2 * np.pi * (f + 2500 * t) * t) * np.exp(-t * 55) * r.uniform(0.5, 1.0)


def wind():
    n = 20 * SR
    t = np.arange(n) / SR
    base = fft_band(noise(n), 90, 700)
    gust = 0.55 + 0.45 * np.sin(2 * np.pi * t / 10 + 1.0) * np.sin(2 * np.pi * t / 20) ** 2
    hiss = fft_band(noise(n), 1500, 5000) * (0.25 + 0.2 * np.sin(2 * np.pi * t / 5 + 2))
    rumble = fft_band(noise(n), 30, 90) * 1.5
    return norm(base * gust + 0.35 * hiss + rumble * 0.6, 0.55)


def tunnel():
    n = 24 * SR
    t = np.arange(n) / SR
    air = fft_band(noise(n), 40, 260) * (0.8 + 0.2 * np.sin(2 * np.pi * t / 12))
    hum = 0.10 * np.sin(2 * np.pi * 50 * t) + 0.06 * np.sin(2 * np.pi * 100 * t + 0.4) + 0.03 * np.sin(2 * np.pi * 150 * t)
    hum *= 0.8 + 0.2 * np.sin(2 * np.pi * t / 8)
    dry = np.zeros(n)
    for k, at in enumerate([1.3, 3.9, 4.6, 8.2, 11.7, 12.4, 15.1, 18.8, 20.3, 22.5]):
        d = drip(k)
        i = int(at * SR)
        dry[i:i + len(d)] += d * 0.5
    for k, (at, f0) in enumerate([(6.4, 140), (16.6, 95)]):  # fernes Metall
        c = clang(f0, 1.6, 40 + k) * 0.22
        i = int(at * SR)
        dry[i:i + len(c)] += c
    wet = wrap_reverb(dry, secs=3.6, wet=0.75, damp=2600)
    return norm(0.9 * air + hum + 1.4 * wet, 0.6)


def aufzug():
    dur = 17.0
    n = int(dur * SR)
    t = np.arange(n) / SR
    env = np.clip(t / 1.2, 0, 1) * np.clip((15.4 - t) / 0.8, 0, 1)
    f = 46 + 26 * env
    ph = 2 * np.pi * np.cumsum(f) / SR
    motor = (np.sin(ph) + 0.5 * np.sin(2 * ph + 0.3) + 0.3 * np.sin(3 * ph) + 0.18 * np.sin(7 * ph)) * env
    whine = 0.12 * np.sin(2 * np.pi * np.cumsum(380 + 240 * env) / SR) * env
    rattle = np.zeros(n)
    k = 0
    at = 1.0
    while at < 15.2:  # Fuehrungsrollen ueber die Schienenstoesse
        c = clang(520 + 80 * (k % 3), 0.18, 100 + k) * 0.16
        i = int(at * SR)
        rattle[i:i + len(c)] += c[: n - i]
        at += 0.62 + 0.05 * np.sin(k)
        k += 1
    cable = fft_band(noise(n), 800, 3000) * 0.06 * env
    dry = 0.55 * motor + whine + rattle + cable
    c = clang(70, 1.4, 7) * 0.9  # Aufsetzen
    i = int(15.5 * SR)
    dry[i:i + len(c)] += c[: n - i]
    return norm(fade(reverb(dry, secs=2.6, wet=0.45, tail=False, damp=3000), 0.05, 0.6), 0.75)


def schlag():
    return norm(fade(reverb(clang(62, 1.5, 3), secs=3.2, wet=0.6, damp=2400), 0.002, 0.8), 0.8)


def musik():
    dur = 125.0
    n = int(dur * SR)
    t = np.arange(n) / SR
    y = np.zeros(n)
    # d-Moll: D2 A2 D3 F3 A3, spaeter B-Dur-Farbe (Bb2) und zurueck
    def pad(freq, a0, a1, amp, detune=0.4):
        e = np.clip((t - a0) / 9.0, 0, 1) * np.clip((a1 - t) / 10.0, 0, 1)
        e = e * e * (3 - 2 * e)
        s = np.zeros(n)
        for d in (-detune, 0.0, detune):
            for h, w in ((1, 1.0), (2, 0.35), (3, 0.16), (4, 0.07)):
                s += w * np.sin(2 * np.pi * (freq + d) * h * t + rng.uniform(0, 6))
        trem = 0.85 + 0.15 * np.sin(2 * np.pi * t / rng.uniform(7, 11) + rng.uniform(0, 6))
        return amp * e * trem * s
    D2, A2, Bb2, D3, F3, A3, C4, D4 = 73.42, 110.0, 116.54, 146.83, 174.61, 220.0, 261.63, 293.66
    y += pad(D2, 0, 125, 1.0)
    y += pad(A2, 6, 60, 0.6)
    y += pad(D3, 12, 125, 0.5)
    y += pad(F3, 24, 70, 0.42)
    y += pad(Bb2, 58, 96, 0.6)
    y += pad(F3 * 1.0, 60, 96, 0.3)
    y += pad(A3, 40, 110, 0.3)
    y += pad(A2, 94, 125, 0.6)
    y += pad(D4, 96, 122, 0.16)
    y += pad(C4, 70, 94, 0.12)
    sub = np.sin(2 * np.pi * 36.71 * t) * 0.5 * (0.6 + 0.4 * np.sin(2 * np.pi * t / 16))
    y += sub * np.clip(t / 6, 0, 1) * np.clip((dur - t) / 8, 0, 1)
    for at in (0.5, 44.0, 100.0):  # tiefe Schlaege an den Szenenwechseln (Titel, Abfahrt, Schluss)
        tt = np.arange(int(5 * SR)) / SR
        boom = np.sin(2 * np.pi * (58 * np.exp(-tt * 1.2) + 30) * tt) * np.exp(-tt * 1.1)
        i = int(at * SR)
        y[i:i + len(boom)] += 2.2 * boom[: n - i]
    y = fft_band(y, 28, 2400, 0.4)
    y = reverb(y, secs=4.5, wet=0.4, tail=False, damp=2200)
    return norm(fade(y, 2.0, 7.0), 0.7)


def save(name, x, out):
    wav = out / (name + ".wav")
    pcm = (np.clip(x, -1, 1) * 32767).astype("<i2")
    with wave.open(str(wav), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(SR)
        w.writeframes(pcm.tobytes())
    subprocess.run(["ffmpeg", "-y", "-loglevel", "error", "-i", str(wav), "-c:a", "libvorbis", "-q:a", "5", str(out / (name + ".ogg"))], check=True)
    wav.unlink()
    print(f"{name}.ogg  {len(x) / SR:.1f} s")


if __name__ == "__main__":
    out = Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    for name, fn in (("wind", wind), ("tunnel", tunnel), ("aufzug", aufzug), ("schlag", schlag), ("musik", musik)):
        save(name, fn(), out)
