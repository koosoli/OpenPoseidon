#!/usr/bin/env python3
"""VFX-VIDEO: turn triCaptureFrames frame sequences into MP4 videos (needs ffmpeg on PATH).

A capture folder (TRI_OUTPUT_DIR of one run) holds sequences named <prefix>_0000.<png|jpg|bmp>,
<prefix>_0001..., e.g. video_r_0000.png .. video_r_0189.png from dev-missions/rocket-video.eden.
Frames are 1/30 game second apart, so 30 fps plays at real speed.

Single mode -- one MP4 per prefix, optional caption:
    python scripts/vfx/frames_to_mp4.py D:/caps/E3                  -> D:/caps/E3/video_r.mp4, video_s.mp4
    python scripts/vfx/frames_to_mp4.py D:/caps/E3 --label E3 --out D:/videos

Compare mode -- several folders (arms) tiled side by side / stacked / in a grid, one caption per tile:
    python scripts/vfx/frames_to_mp4.py --compare D:/caps/E0=E0 D:/caps/E3=E3 --out D:/videos
    python scripts/vfx/frames_to_mp4.py --compare A=alt B=neu --layout vertical
    python scripts/vfx/frames_to_mp4.py --compare E0 E1 E2 E3 --cols 2      (labels = folder names)
  writes <out>/compare_<prefix>.mp4 for every prefix present in all folders.

H.264 (libx264, -preset veryfast, -crf 20, yuv420p) at 30 fps unless --fps/--crf/--preset say otherwise.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

FRAME_RE = re.compile(r"^(?P<prefix>.+)_(?P<num>\d{4,})\.(?P<ext>png|jpg|jpeg|bmp)$", re.IGNORECASE)


class Sequence:
    def __init__(self, folder: Path, prefix: str, ext: str, numbers: list[int], digits: int):
        self.folder = folder
        self.prefix = prefix
        self.ext = ext
        self.numbers = sorted(numbers)
        self.digits = digits

    @property
    def start(self) -> int:
        return self.numbers[0]

    @property
    def pattern(self) -> str:
        return str(self.folder / f"{self.prefix}_%0{self.digits}d.{self.ext}")

    @property
    def length(self) -> int:
        """Frames in the video: first to last number, gaps included."""
        return self.numbers[-1] - self.numbers[0] + 1

    def gaps(self) -> list[int]:
        have = set(self.numbers)
        return [n for n in range(self.numbers[0], self.numbers[-1] + 1) if n not in have]



def find_sequences(folder: Path) -> dict[str, Sequence]:
    groups: dict[tuple[str, str], list[tuple[int, int]]] = {}
    for entry in folder.iterdir():
        m = FRAME_RE.match(entry.name)
        if not m or not entry.is_file():
            continue
        key = (m["prefix"], m["ext"])
        groups.setdefault(key, []).append((int(m["num"]), len(m["num"])))
    sequences: dict[str, Sequence] = {}
    for (prefix, ext), items in sorted(groups.items()):
        digits = {d for _, d in items}
        if len(digits) != 1:
            print(f"warning: {folder}/{prefix}_*.{ext}: mixed number widths, skipped", file=sys.stderr)
            continue
        if prefix in sequences:  # same prefix in two formats: keep the longer one
            if len(items) <= len(sequences[prefix].numbers):
                continue
        sequences[prefix] = Sequence(folder, prefix, ext, [n for n, _ in items], digits.pop())
    return sequences


def default_font() -> str | None:
    for candidate in (
        Path(os.environ.get("WINDIR", "C:/Windows")) / "Fonts" / "arial.ttf",
        Path("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"),
        Path("/System/Library/Fonts/Supplemental/Arial.ttf"),
    ):
        if candidate.is_file():
            return str(candidate)
    return None  # let ffmpeg/fontconfig pick one


def ff_escape(value: str) -> str:
    """Escape a value for use inside a filtergraph option (drawtext text / fontfile)."""
    out = value.replace("\\", "/") if re.match(r"^[A-Za-z]:\\", value) else value
    for ch in ("\\", ":", "'", ",", ";", "[", "]"):
        out = out.replace(ch, "\\" + ch)
    return out


def drawtext(label: str, font: str | None, size: int) -> str:
    opts = [
        f"text='{ff_escape(label)}'",
        f"fontsize={size}",
        "fontcolor=white",
        "box=1",
        "boxcolor=black@0.55",
        "boxborderw=8",
        "x=16",
        "y=16",
        "expansion=none",
    ]
    if font:
        opts.insert(0, f"fontfile='{ff_escape(font)}'")
    return "drawtext=" + ":".join(opts)


def encoder_args(args: argparse.Namespace) -> list[str]:
    return [
        "-c:v", "libx264", "-preset", args.preset, "-crf", str(args.crf),
        "-pix_fmt", "yuv420p", "-movflags", "+faststart",
    ]


def input_args(seq: Sequence, fps: float, temp_dir: Path) -> list[str]:
    if not seq.gaps():
        return ["-framerate", str(fps), "-start_number", str(seq.start), "-i", seq.pattern]
    # A missing frame would end ffmpeg's numbered-image input there. Feed a concat list
    # instead that shows the previous picture for every missing number, so the timing holds.
    have = set(seq.numbers)
    lines = ["ffconcat version 1.0"]
    last = seq.numbers[0]
    for n in range(seq.numbers[0], seq.numbers[-1] + 1):
        if n in have:
            last = n
        path = (seq.folder / f"{seq.prefix}_{last:0{seq.digits}d}.{seq.ext}").resolve().as_posix()
        lines += [f"file '{path}'", f"duration {1.0 / fps:.6f}"]
    lines.append(lines[-2])  # the concat demuxer drops the last entry's duration
    listing = temp_dir / f"{seq.folder.name}_{seq.prefix}.ffconcat"
    listing.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return ["-f", "concat", "-safe", "0", "-i", str(listing)]


def check(seq: Sequence) -> None:
    gaps = seq.gaps()
    if gaps:
        shown = ", ".join(str(g) for g in gaps[:10]) + (" ..." if len(gaps) > 10 else "")
        print(
            f"warning: {seq.folder.name}/{seq.prefix}: {len(gaps)} missing frame(s) ({shown}); "
            "each is filled with the frame before it",
            file=sys.stderr,
        )


def run(cmd: list[str], dry: bool) -> int:
    print(" ".join(f'"{c}"' if " " in c else c for c in cmd))
    if dry:
        return 0
    return subprocess.run(cmd).returncode


def scale_filter(width: int | None) -> str:
    # libx264 + yuv420p need even sizes
    if width:
        return f"scale={width}:-2:flags=lanczos"
    return "scale=trunc(iw/2)*2:trunc(ih/2)*2"


def single(args: argparse.Namespace, ffmpeg: str) -> int:
    folder = Path(args.folders[0])
    sequences = find_sequences(folder)
    if args.prefix:
        sequences = {p: s for p, s in sequences.items() if p in args.prefix}
    if not sequences:
        print(f"no frame sequences (<prefix>_0000.png/jpg/bmp) in {folder}", file=sys.stderr)
        return 1
    out_dir = Path(args.out) if args.out else folder
    out_dir.mkdir(parents=True, exist_ok=True)
    font = args.font or default_font()
    temp_dir = Path(tempfile.mkdtemp(prefix="frames_to_mp4_"))
    failed = 0
    for prefix, seq in sequences.items():
        check(seq)
        filters = [scale_filter(args.width)]
        if args.label:
            filters.append(drawtext(args.label, font, args.font_size))
        out = out_dir / f"{prefix}{args.suffix}.mp4"
        cmd = [ffmpeg, "-hide_banner", "-loglevel", "error", "-y", *input_args(seq, args.fps, temp_dir),
               "-vf", ",".join(filters), *encoder_args(args), "-r", str(args.fps),
               "-frames:v", str(seq.length), str(out)]
        print(f"{prefix}: {len(seq.numbers)} frames -> {out}")
        failed += run(cmd, args.dry_run) != 0
    return 1 if failed else 0


def parse_arm(spec: str) -> tuple[Path, str]:
    # "D:/caps/E3=E3" -> folder, label; a Windows drive colon is not a separator
    if "=" in spec:
        folder, label = spec.rsplit("=", 1)
    else:
        folder, label = spec, Path(spec.rstrip("/\\")).name
    return Path(folder), label


def grid(n: int, layout: str, cols: int | None) -> tuple[int, int]:
    if layout == "horizontal":
        return n, 1
    if layout == "vertical":
        return 1, n
    c = cols or (n if n <= 3 else (2 if n == 4 else 3))
    return c, (n + c - 1) // c


def compare(args: argparse.Namespace, ffmpeg: str) -> int:
    arms = [parse_arm(a) for a in args.folders]
    if len(arms) < 2:
        print("--compare needs at least two folders", file=sys.stderr)
        return 1
    found = [find_sequences(folder) for folder, _ in arms]
    common = sorted(set.intersection(*(set(f) for f in found)))
    if args.prefix:
        common = [p for p in common if p in args.prefix]
    if not common:
        print("no prefix present in every folder", file=sys.stderr)
        return 1
    out_dir = Path(args.out) if args.out else arms[0][0].parent
    out_dir.mkdir(parents=True, exist_ok=True)
    font = args.font or default_font()
    cols, rows = grid(len(arms), args.layout, args.cols)
    temp_dir = Path(tempfile.mkdtemp(prefix="frames_to_mp4_"))
    tile_w = (args.tile_width or 640) // 2 * 2
    tile_h = round(tile_w * 9 / 16 / 2) * 2
    failed = 0
    for prefix in common:
        seqs = [f[prefix] for f in found]
        for s in seqs:
            check(s)
        cmd = [ffmpeg, "-hide_banner", "-loglevel", "error", "-y"]
        for s in seqs:
            cmd += input_args(s, args.fps, temp_dir)
        chains = []
        for i, (_, label) in enumerate(arms):
            # every tile the same size (16:9 box, picture fitted and padded), its caption on top
            chain = (f"[{i}:v]scale={tile_w}:{tile_h}:flags=lanczos:force_original_aspect_ratio=decrease,"
                     f"pad={tile_w}:{tile_h}:(ow-iw)/2:(oh-ih)/2,setsar=1")
            if label:
                chain += "," + drawtext(label, font, args.font_size)
            chains.append(chain + f"[t{i}]")
        positions = []
        for i in range(len(arms)):
            c, r = i % cols, i // cols
            x = "0" if c == 0 else "+".join(["w0"] * c)
            y = "0" if r == 0 else "+".join(["h0"] * r)
            positions.append(f"{x}_{y}")
        fill = ":fill=black" if cols * rows != len(arms) else ""
        stack = "".join(f"[t{i}]" for i in range(len(arms)))
        graph = ";".join(chains) + f";{stack}xstack=inputs={len(arms)}:layout={'|'.join(positions)}:shortest=1{fill}[v]"
        out = out_dir / f"compare_{prefix}{args.suffix}.mp4"
        cmd += ["-filter_complex", graph, "-map", "[v]", *encoder_args(args), "-r", str(args.fps),
                "-frames:v", str(min(s.length for s in seqs)), str(out)]
        print(f"{prefix}: {len(arms)} arms, {cols}x{rows} tiles of {tile_w}x{tile_h} -> {out}")
        failed += run(cmd, args.dry_run) != 0
    return 1 if failed else 0


def main(argv: list[str] | None = None) -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("folders", nargs="+", help="capture folder (single mode) or folder[=label] per arm (--compare)")
    p.add_argument("--compare", action="store_true", help="tile several folders into one video per prefix")
    p.add_argument("--layout", choices=("grid", "horizontal", "vertical"), default="grid",
                   help="compare: side by side, stacked, or a grid (default; 2-3 arms side by side, 4 as 2x2)")
    p.add_argument("--cols", type=int, help="compare grid: columns")
    p.add_argument("--tile-width", type=int, help="compare: width of each tile in pixels (default 640)")
    p.add_argument("--label", help="single: caption burnt into the top-left corner, e.g. E3")
    p.add_argument("--prefix", action="append", help="only this prefix (repeatable), e.g. video_r")
    p.add_argument("--out", help="output folder (single: the capture folder; compare: the first folder's parent)")
    p.add_argument("--suffix", default="", help="appended to the file name, e.g. _E3")
    p.add_argument("--fps", type=float, default=30.0, help="frames per second (30 = real speed at 1/30 s per frame)")
    p.add_argument("--crf", type=int, default=20)
    p.add_argument("--preset", default="veryfast")
    p.add_argument("--width", type=int, help="single: scale to this width (height follows)")
    p.add_argument("--font", help="TTF for captions (default: Arial on Windows, else fontconfig's)")
    p.add_argument("--font-size", type=int, default=32)
    p.add_argument("--ffmpeg", default=os.environ.get("FFMPEG", "ffmpeg"), help="ffmpeg executable")
    p.add_argument("--dry-run", action="store_true", help="print the ffmpeg commands only")
    args = p.parse_args(argv)

    ffmpeg = shutil.which(args.ffmpeg) or (args.ffmpeg if Path(args.ffmpeg).is_file() else None)
    if not ffmpeg and not args.dry_run:
        print(f"ffmpeg not found ({args.ffmpeg}); install it or pass --ffmpeg <path>", file=sys.stderr)
        return 2
    ffmpeg = ffmpeg or args.ffmpeg
    if args.compare:
        return compare(args, ffmpeg)
    if len(args.folders) != 1:
        print("single mode takes one folder; use --compare for several", file=sys.stderr)
        return 1
    return single(args, ffmpeg)


if __name__ == "__main__":
    sys.exit(main())
