# Compares the screenshots of a run with a baseline folder.
#   python imgdiff.py <baseline dir> <run dir> [--max-mean 2.0] [--max-changed 1.0] [--report-only]
# For each png present in both: the mean absolute difference per channel (0..255) and the
# share of pixels that moved by more than 12.  Exit code 1 if any image is over a limit
# (unless --report-only), 2 if an image is missing from the run.
# With --stats it also prints each run image's mean brightness and how much of it is near
# black / near white, for "is the night dark, is the day not blown out" checks.
import os
import sys

from PIL import Image, ImageChops, ImageStat

args = [a for a in sys.argv[1:] if not a.startswith('--')]
opts = sys.argv[1:]


def opt(name, default):
    return float(opts[opts.index(name) + 1]) if name in opts else default


base, run = args[0], args[1]
max_mean, max_changed = opt('--max-mean', 2.0), opt('--max-changed', 1.0)
report_only, stats = '--report-only' in opts, '--stats' in opts
worst = 0
names = sorted(n for n in os.listdir(base) if n.lower().endswith('.png'))
if not names:
    print('no baseline images in', base)
    sys.exit(2)
for n in names:
    p = os.path.join(run, n)
    if not os.path.exists(p):
        print('MISSING  %s' % n)
        worst = max(worst, 2)
        continue
    a, b = Image.open(os.path.join(base, n)).convert('RGB'), Image.open(p).convert('RGB')
    if a.size != b.size:
        print('SIZE     %s %s vs %s' % (n, a.size, b.size))
        worst = max(worst, 1)
        continue
    d = ImageChops.difference(a, b)
    mean = sum(ImageStat.Stat(d).mean) / 3
    grey = d.convert('L')
    changed = sum(grey.histogram()[13:]) * 100.0 / (a.size[0] * a.size[1])
    # the film look has animated grain: it never repeats exactly
    limit = max(max_mean, 5.0) if 'film_look' in n else max_mean
    bad = mean > limit or changed > max_changed
    line = '%s %-22s mean %.2f  changed %.2f%%' % ('DIFF    ' if bad else 'same    ', n, mean, changed)
    if stats:
        g = b.convert('L')
        h = g.histogram()
        total = float(b.size[0] * b.size[1])
        line += '  | brightness %.0f  dark %.0f%%  blown %.1f%%' % (ImageStat.Stat(g).mean[0], sum(h[:16]) * 100 / total, sum(h[250:]) * 100 / total)
    print(line)
    if bad and not report_only:
        worst = max(worst, 1)
sys.exit(worst)
