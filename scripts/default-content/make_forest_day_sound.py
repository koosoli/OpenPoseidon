"""Forest day loop for @OP_ForestSound: mp3 -> mono 44.1 kHz Vorbis, 110 s, 3 s equal-power crossfade at the loop point,
RMS normalised to -24 dBFS (peak <= -1 dBFS). Usage: make_forest_day_sound.py <in.mp3> <out.ogg>"""
import sys, numpy as np, soundfile as sf
src, dst = sys.argv[1], sys.argv[2]
d, sr = sf.read(src, always_2d=True)
assert sr == 44100
m = d.mean(axis=1)
N, X = int(110 * sr), int(3 * sr)
seg = m[:N]
t = np.linspace(0, np.pi / 2, X)
out = np.concatenate([seg[:X] * np.sin(t) + seg[N - X:] * np.cos(t), seg[X:N - X]])
out *= 10 ** (-24 / 20) / np.sqrt((out ** 2).mean())
pk = abs(out).max()
if pk > 10 ** (-1 / 20):
    out *= 10 ** (-1 / 20) / pk
# a second at a time: libsndfile's Vorbis encoder overflows the stack on one long write
with sf.SoundFile(dst, "w", sr, 1, format="OGG", subtype="VORBIS") as f:
    for i in range(0, len(out), sr):
        f.write(out[i:i + sr])
print(len(out) / sr, "s rms", np.sqrt((out ** 2).mean()), "peak", abs(out).max())
