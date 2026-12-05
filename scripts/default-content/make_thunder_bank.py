"""THUNDER-SOUND: cut the @OP_Thunder bank from CC0 field recordings (Freesound).

    python scripts/default-content/make_thunder_bank.py [--src D:/OpenPoseidonAssets/sfx/thunder-cc0-freesound]

The sources are the Freesound "HQ preview" Ogg files of the sounds listed in BANK (all CC0 1.0, see
content/default-packs/thunder/source/CREDITS.md); they are not in the repository, the cut clips are.
For each clip: one strike out of the recording (from just before its onset until it has rolled away
into the background), mono, a 25 Hz high-pass (wind and handling rumble), a 10 ms fade in and a
1.5 s fade out, the loudest second at -20 dBFS RMS but the peak no higher than -6 dBFS, Vorbis.
The game picks a clip by distance (near / mid / far) and varies it (Lightning.cpp,
RenderThunderFromClips).
"""

import argparse
import os
import sys

import numpy as np
import scipy.signal as ss
import soundfile as sf

# (band, Freesound id, file, author, title, the strike's loudest moment in the recording (s), max length (s))
BANK = [
    ("near", 717907, "717907_97550-hq.ogg", "TRP", "230713 Thunder, close crack crash big, mixpre6 AT875r EM272s, Stratford ON 2am", 0.75, 20.0),
    ("near", 574412, "574412_97550-hq.ogg", "TRP", "Thunder big crack explosive close ms 77mel 190903", 3.0, 15.0),
    ("near", 717909, "717909_97550-hq.ogg", "TRP", "230724 Thunder, close crack light rain, mixpreroof, Toronto 5pm", 4.0, 18.0),
    ("near", 585151, "585151_97550-hq.ogg", "TRP", "210828 Thunder, two big claps, urban, TORONTO 8pm", 3.5, 18.0),
    ("mid", 567945, "567945_97550-hq.ogg", "TRP", "200817 Thunder, pretty close crack 4pm", 1.75, 15.0),
    ("mid", 576965, "576965_97550-hq.ogg", "TRP", "Thunder, med clap, rain, Stratford, 10", 1.25, 18.0),
    ("mid", 717888, "717888_97550-hq.ogg", "TRP", "230812 Thunder, med crack, rain stops dry rolling, Stratford 9am", 0.75, 18.0),
    ("mid", 717860, "717860_97550-hq.ogg", "TRP", "230626 Thunder, med cracks dry, roof, EM272s, Toronto 2am", 71.5, 18.0),
    ("far", 577317, "577317_97550-hq.ogg", "TRP", "Thunder, dry distant rolling, field, NOTL, 2011", 41.25, 22.0),
    ("far", 717890, "717890_97550-hq.ogg", "TRP", "230823 Thunder, dry distant rolling, R-07 EM272s, Stratford 12pm", 133.75, 22.0),
    ("far", 567728, "567728_97550-hq.ogg", "TRP", "200602 Thunder, distant rolling low-pass filter", 2.25, 22.0),
    ("far", 717845, "717845_97550-hq.ogg", "TRP", "230405 Thunder DRY rolling distant low rumbles, roof, EM272s, Toronto", 2.5, 22.0),
]

TARGET_RMS_DB = -20.0
PEAK_CAP_DB = -6.0


def level_db(x, sr, win):
    n = max(1, int(win * sr))
    c = np.concatenate(([0.0], np.cumsum(x * x)))
    i = np.arange(len(x))
    a = np.clip(i - n // 2, 0, len(x))
    b = np.clip(i + n - n // 2, 0, len(x))
    p = (c[b] - c[a]) / np.maximum(b - a, 1)
    return 10 * np.log10(p + 1e-12)


def cut(x, sr, t_peak, max_len):
    lv = level_db(x, sr, 0.05)
    slow = level_db(x, sr, 0.5)
    floor = np.percentile(level_db(x, sr, 0.25)[:: int(0.05 * sr)], 10)
    a = max(0, int((t_peak - 0.25) * sr))
    b = min(len(x), int((t_peak + 0.75) * sr))
    pk = a + int(np.argmax(lv[a:b]))
    # onset: walking back from the loudest point, the last moment the strike was not yet there
    thr = max(floor + 8.0, lv[pk] - 40.0)
    i = pk
    lo = max(0, pk - int(4.0 * sr))
    while i > lo and lv[i] > thr:
        i -= int(0.005 * sr)
    start = max(0, i - int(0.08 * sr))
    # end: rolled away into the background for 1.5 s (or the length cap)
    hold = int(1.5 * sr)
    end = min(len(x), start + int(max_len * sr))
    j = pk
    quiet = 0
    while j < end:
        if slow[j] < floor + 5.0:
            quiet += int(0.01 * sr)
            if quiet >= hold:
                end = j
                break
        else:
            quiet = 0
        j += int(0.01 * sr)
    return start, end, floor


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--src", default="D:/OpenPoseidonAssets/sfx/thunder-cc0-freesound")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "..", "content", "default-packs", "thunder", "source"))
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    counts = {}
    for band, fsid, fname, author, title, t_peak, max_len in BANK:
        x, sr = sf.read(os.path.join(args.src, fname), always_2d=True)
        m = x.mean(axis=1)
        start, end, floor = cut(m, sr, t_peak, max_len)
        y = m[start:end].copy()
        sos = ss.butter(2, 25.0, "highpass", fs=sr, output="sos")
        y = ss.sosfilt(sos, y)
        fi = int(0.01 * sr)
        y[:fi] *= np.linspace(0.0, 1.0, fi)
        fo = min(len(y), int(1.5 * sr))
        y[len(y) - fo:] *= 0.5 + 0.5 * np.cos(np.linspace(0.0, np.pi, fo))
        win = int(1.0 * sr)
        loud = max(np.sqrt(np.mean(y[i:i + win] ** 2)) for i in range(0, max(1, len(y) - win), win // 4))
        g = 10 ** (TARGET_RMS_DB / 20) / max(loud, 1e-9)
        peak = np.abs(y).max() * g
        cap = 10 ** (PEAK_CAP_DB / 20)
        if peak > cap:
            g *= cap / peak
        y *= g
        counts[band] = counts.get(band, 0) + 1
        out = os.path.join(args.out, f"{band}_{counts[band]}.ogg")
        # in small blocks: libsndfile's Vorbis encoder crashes on one large write
        with sf.SoundFile(out, "w", samplerate=sr, channels=1, format="OGG", subtype="VORBIS") as f:
            for i in range(0, len(y), 4096):
                f.write(y[i:i + 4096].astype(np.float32))
        print(f"{os.path.basename(out)}: freesound {fsid} {t_peak:7.2f}s -> [{start/sr:.2f}, {end/sr:.2f}] "
              f"{len(y)/sr:.1f}s sr={sr} peak={20*np.log10(np.abs(y).max()):.1f}dBFS "
              f"loudest-1s={20*np.log10(loud*g):.1f}dBFS floor={floor:.0f}dB")
    return 0


if __name__ == "__main__":
    sys.exit(main())
