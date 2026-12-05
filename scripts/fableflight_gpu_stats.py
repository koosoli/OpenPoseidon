"""GPU frame statistics from a capture's stderr (WGR_GPU_SPIKE_MS=0 prints every frame's GPU total).

python scripts/fableflight_gpu_stats.py <capture dir> [--last SECONDS | --window FROM TO]
Takes the frames of the last SECONDS (default 20) before the first screenshot, prints median / p95 / worst.
"""
import pathlib
import re
import statistics
import sys

d = pathlib.Path(sys.argv[1])
last = float(sys.argv[sys.argv.index("--last") + 1]) if "--last" in sys.argv else 20.0
rows = []
for line in (d / "stderr.txt").read_text(errors="replace").splitlines():
    m = re.match(r"GPU_SPIKE t=(\d+) total=([\d.]+)", line)
    if m:
        rows.append((float(m.group(1)) / 1000.0, float(m.group(2))))
if not rows:
    print(f"{d.name}: no GPU frames (WGR_GPU_SPIKE_MS unset?)")
    sys.exit(1)
if "--window" in sys.argv:
    # seconds after the process start, as the screenshot triggers count them (first GPU frame ~ start)
    a = float(sys.argv[sys.argv.index("--window") + 1]); b = float(sys.argv[sys.argv.index("--window") + 2])
    t0 = rows[0][0]
    window = [ms for t, ms in rows if t0 + a <= t <= t0 + b]
else:
    end = rows[-1][0]
    # stop a few seconds before the end so the screenshot stall and shutdown are not in the window
    end -= 4.0
    window = [ms for t, ms in rows if end - last <= t <= end]
window.sort()
p95 = window[min(len(window) - 1, int(len(window) * 0.95))]
print(f"{d.name}: {len(window)} frames, GPU median {statistics.median(window):.2f} ms, p95 {p95:.2f} ms, worst {window[-1]:.2f} ms")
