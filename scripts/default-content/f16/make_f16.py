# OpenPoseidon F-16C generator (Blender 4.3, background mode).
#
# This file is a re-implementation, written for OpenPoseidon, of make_f16.py from SmartImposter
# (https://github.com/SamG-Coder/SmartImposter, commit fe2ac7cca5a1),
# Copyright (c) 2026 SamG-Coder, which is published under the MIT License:
#
#   Permission is hereby granted, free of charge, to any person obtaining a copy of this software
#   and associated documentation files (the "Software"), to deal in the Software without
#   restriction, including without limitation the rights to use, copy, modify, merge, publish,
#   distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
#   Software is furnished to do so, subject to the following conditions:
#
#   The above copyright notice and this permission notice shall be included in all copies or
#   substantial portions of the Software.
#
#   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
#   BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
#   NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
#   DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
#   OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
#
# SPDX-License-Identifier: GPL-3.0-or-later
"""Procedural F-16C: geometry from published dimensions and a digitised three-view, painted skin,
glTF export.

    blender -b --factory-startup --python scripts/default-content/f16/make_f16.py -- <out_dir> [--no-paint]

Writes, inside <out_dir> only: f16c.glb (textures embedded) and the skin maps f16c_albedo.png,
f16c_orm.png, f16c_normal.png. --no-paint reuses maps already present in <out_dir>.

Data sources (as in the original): wing span 30 ft, root chord 16.5 ft, tip chord 3.5 ft, 40 deg
leading-edge sweep, NACA 64A204 (the 64A210 table with thickness scaled to 4 %), 3 deg washout;
length 15.03 m with the pitot probe, span over the tip launchers 9.45 m. The outlines (side profile,
plan, widths) come from the Wikimedia Commons three-view "Lockheed F-16A Fighting Falcon 3-view line
drawing.svg" scaled to the published length. Cross sections between the outlines, cockpit, intake
and nozzle interiors and the paint are made up to look right, not measured. No landing gear, no
pilot; the pylons are empty.

Frames. Building happens in aircraft axes: x aft from the radome tip, y right, z up (metres). In
Blender the origin is moved to the centre of gravity with the nose towards -Y and Z up; the glTF
exporter (+Y up) turns that into: +X = aircraft left, +Y = up, +Z = forward (nose). Every control
surface is its own object whose origin sits on its hinge line; the hinge axis is stored on the
object as glTF extras ("hinge_axis", unit vector in glTF axes) and printed at the end.
"""
import math
import os
import sys

import bmesh
import bpy
import numpy as np
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))   # our own f16_paint.py, next to this file
import f16_paint as skin  # noqa: E402

FT = 0.3048

# ------------------------------------------------------------------ published data
SPAN = 30.0 * FT                    # reference span, without the tip launchers
HALF = SPAN / 2
C_ROOT = 16.5 * FT                  # chord at the centre line
C_TIP = 3.5 * FT
SWEEP_LE = math.radians(40.0)
WASHOUT = 3.0                       # degrees at the tip
LENGTH = 15.03                      # probe tip to the fin cap's trailing edge
TAIL_ANHEDRAL = math.radians(10.0)

# ------------------------------------------------------------------ measured on the three-view
PROBE = 0.30                        # pitot probe ahead of the radome
X_WING = 5.62                       # wing leading edge at the centre line
Z_WING = 0.24                       # wing plane = strake edge height
X_NOZ0, X_NOZ1 = 13.48, 14.25       # nozzle petals start / end
Z_ENG = 0.285                       # engine axis height
Y_SHELF = 1.044                     # body edge aft of the wing: flaperon and stabilator roots
Y_LEF0 = 1.35                       # strake / wing leading-edge junction
Y_FL1 = 3.61                        # outboard end of the flaperon
MAC = 11.32 * FT
_Y_MAC = SPAN / 6.0 * (1 + 2 * C_TIP / C_ROOT) / (1 + C_TIP / C_ROOT)
X_CG = X_WING + _Y_MAC * math.tan(SWEEP_LE) + 0.35 * MAC    # 35 % MAC
Z_CG = 0.20

# NACA 64A210 coordinates (UIUC / airfoiltools "naca64a210-il"), upper surface TE->LE then lower LE->TE
NACA_64A210 = """1.000000 0.000210 0.950270 0.007850 0.900520 0.015510 0.850740 0.023010 0.800760 0.030370
0.750630 0.037020 0.700540 0.043100 0.650420 0.048520 0.600280 0.053230 0.550120 0.057140
0.499940 0.060140 0.449750 0.062080 0.399550 0.062740 0.349350 0.061920 0.299170 0.059840
0.249000 0.056560 0.198850 0.052000 0.148740 0.045920 0.098680 0.037920 0.073690 0.032880
0.048740 0.026850 0.023870 0.018950 0.011530 0.013420 0.006650 0.010440 0.004240 0.008560
0.000000 0.000000 0.005760 -0.007440 0.008350 -0.008860 0.013470 -0.011000 0.026130 -0.014730
0.051260 -0.019630 0.076310 -0.023160 0.101320 -0.026000 0.151260 -0.030300 0.201150 -0.033400
0.251000 -0.035540 0.300830 -0.036880 0.350650 -0.037440 0.400450 -0.037160 0.450250 -0.035800
0.500060 -0.033540 0.549880 -0.030620 0.599720 -0.027190 0.649580 -0.023420 0.699460 -0.019440
0.749370 -0.015420 0.799240 -0.011670 0.849260 -0.008590 0.899480 -0.005710 0.949740 -0.002950
1.000000 -0.000210"""
_PTS = np.array(NACA_64A210.split(), dtype=float).reshape(-1, 2)
_I_LE = int(np.argmin(_PTS[:, 0]))
_UPPER, _LOWER = _PTS[: _I_LE + 1][::-1], _PTS[_I_LE:]


def naca_64a204(xc):
    """Upper / lower ordinates per unit chord: 64A210 camber line, half-thickness scaled by 0.4."""
    yu = np.interp(xc, _UPPER[:, 0], _UPPER[:, 1])
    yl = np.interp(xc, _LOWER[:, 0], _LOWER[:, 1])
    camber, half_t = 0.5 * (yu + yl), 0.5 * (yu - yl) * 0.4
    return camber + np.maximum(half_t, 1e-4), camber - np.maximum(half_t, 1e-4)


def biconvex(t):
    """Symmetric biconvex section of thickness ratio t with a slightly blunted nose (tail surfaces)."""
    def section(xc):
        h = np.maximum(2.0 * t * xc * (1.0 - xc) + 0.12 * t * np.sqrt(np.clip(xc, 0, 1)) * (1.0 - xc), 1e-4)
        return h, -h
    return section


def chord(y):
    return C_ROOT + (C_TIP - C_ROOT) * abs(y) / HALF


def x_le(y):
    return X_WING + abs(y) * math.tan(SWEEP_LE)


def x_te(y):
    return x_le(y) + chord(y)


def le_hinge(y):
    """x of the leading-edge flap hinge line."""
    return x_le(y) + 0.62 + (0.33 - 0.62) * (abs(y) - Y_LEF0) / (HALF - Y_LEF0)


def fl_hinge(y):
    """x of the flaperon hinge line (carried on to the tip as the wing box's rear spar)."""
    return x_te(y) - (0.89 + (0.47 - 0.89) * (abs(y) - Y_SHELF) / (Y_FL1 - Y_SHELF))


# ------------------------------------------------------------------ outline tables
class Curve:
    """Piecewise-linear table of (x, value) resampled at 1 cm, then Gaussian-smoothed (sigma in m).
    keep: below this x the raw table is kept, blending into the smoothed one over 0.5 m."""

    def __init__(self, table, sigma=0.12, keep=None):
        tab = np.array(table, float)
        self.x = np.arange(tab[0, 0], tab[-1, 0] + 0.005, 0.01)
        raw = np.interp(self.x, tab[:, 0], tab[:, 1])
        val = raw
        if sigma > 0:
            n = int(3 * sigma / 0.01)
            kernel = np.exp(-0.5 * (np.arange(-n, n + 1) * 0.01 / sigma) ** 2)
            smoothed = np.convolve(np.pad(raw, n, mode='edge'), kernel / kernel.sum(), mode='valid')
            if keep is not None:
                w = np.clip((self.x - keep) / 0.5, 0.0, 1.0)
                smoothed = raw * (1 - w) + smoothed * w
            val = smoothed
        self.v = val

    def __call__(self, x):
        return np.interp(x, self.x, self.v)


# plan half-width: radome, forebody, strake, then the shelf alongside the engine
Y_EDGE = Curve([(0.00, 0.006), (0.14, 0.023), (0.25, 0.046), (0.365, 0.091), (0.48, 0.137), (0.59, 0.194), (0.71, 0.240),
                (0.82, 0.274), (0.94, 0.320), (1.05, 0.354), (1.16, 0.377), (1.28, 0.411), (1.39, 0.434), (1.51, 0.451),
                (1.62, 0.462), (1.73, 0.479), (1.85, 0.491), (1.96, 0.502), (2.08, 0.514), (2.19, 0.525), (2.31, 0.536),
                (2.42, 0.548), (2.53, 0.565), (2.65, 0.616), (2.76, 0.633), (2.88, 0.650), (2.99, 0.673), (3.10, 0.690),
                (3.33, 0.713), (3.56, 0.736), (3.79, 0.753), (4.02, 0.770), (4.245, 0.800), (4.47, 0.833), (4.70, 0.873),
                (4.93, 0.924), (5.16, 0.981), (5.39, 1.044), (5.61, 1.113), (5.84, 1.187), (6.07, 1.244), (6.30, 1.290),
                (6.53, 1.335), (6.76, 1.352), (7.3, 1.20), (8.0, 1.10), (9.0, 1.05), (10.56, Y_SHELF), (13.48, Y_SHELF)],
               0.05, keep=0.5)
# top line (the deck the canopy sits on) and bottom line in side view
Z_TOP = Curve([(0.0, 0.004), (0.05, 0.04), (0.16, 0.055), (0.27, 0.09), (0.39, 0.148), (0.50, 0.194), (0.62, 0.24), (0.73, 0.285),
               (0.84, 0.331), (0.96, 0.377), (1.07, 0.411), (1.19, 0.445), (1.30, 0.485), (1.415, 0.525), (1.53, 0.559),
               (1.64, 0.593), (1.76, 0.628), (1.87, 0.650), (1.985, 0.673), (2.10, 0.70), (2.21, 0.725), (2.33, 0.742),
               (2.44, 0.765), (2.8, 0.80), (3.5, 0.87), (4.2, 0.95), (4.8, 1.03), (5.4, 1.12), (5.9, 1.17), (6.1, 1.155),
               (6.5, 1.125), (7.0, 1.06), (7.5, 1.03), (12.26, 1.03), (12.75, 0.95), (13.48, 0.85)], 0.08, keep=0.4)
Z_BOT = Curve([(0.0, -0.004), (0.16, -0.011), (0.27, -0.017), (0.39, -0.046), (0.50, -0.063), (0.62, -0.08), (0.73, -0.091),
               (0.96, -0.114), (1.19, -0.131), (1.4, -0.137), (1.8, -0.13), (2.15, -0.114), (2.44, -0.10), (2.9, -0.063),
               (3.13, -0.046), (3.47, -0.03), (3.93, 0.0), (4.27, 0.017), (4.4, 0.02), (5.0, 0.07), (5.64, 0.137), (5.87, 0.19),
               (6.0, 0.21), (6.15, 0.21), (6.3, -0.2), (6.45, -0.55), (6.6, -0.64), (7.0, -0.62), (7.7, -0.605),
               (8.7, -0.58), (9.9, -0.555), (10.2, -0.55), (11.57, -0.485), (12.75, -0.38), (13.48, -0.27)], 0.08, keep=0.4)
# height of the core's greatest width, and of the strake / shelf edge
Z_MID = Curve([(0.0, 0.0), (0.5, 0.065), (1.0, 0.135), (1.5, 0.20), (2.0, 0.25), (2.44, 0.255), (2.7, Z_WING), (9.0, Z_WING),
               (11.0, 0.27), (12.75, Z_ENG), (13.48, 0.29)], 0.15, keep=0.5)
Z_EDGE = Curve([(0.0, 0.0), (0.5, 0.065), (1.0, 0.135), (1.5, 0.20), (2.0, 0.25), (2.44, 0.255), (2.7, Z_WING), (10.5, Z_WING),
                (11.5, 0.225), (13.48, 0.22)], 0.15, keep=0.5)
# upper core half-width, lower core (box) half-width and its widest height
W_CORE = Curve([(0.0, 0.56), (2.4, 0.56), (4.0, 0.58), (5.0, 0.62), (6.0, 0.72), (7.0, 0.76), (9.0, 0.76), (10.5, 0.73),
                (11.5, 0.69), (12.75, 0.65), (13.48, 0.56)], 0.2)
W_BOX = Curve([(0.0, 0.56), (6.15, 0.56), (6.6, 0.70), (9.5, 0.70), (10.5, 0.69), (11.5, 0.67),
               (12.75, 0.65), (13.48, 0.56)], 0.1)
Z_BOX = Curve([(0.0, 0.0), (0.5, 0.065), (1.0, 0.135), (1.5, 0.20), (2.0, 0.25), (2.44, 0.255), (2.7, Z_WING), (6.15, Z_WING),
               (6.6, 0.08), (10.5, 0.08), (11.5, 0.16), (12.75, Z_ENG), (13.48, 0.29)], 0.15, keep=0.5)
# superellipse exponents of the upper and lower core
N_TOP = Curve([(0.0, 2.0), (1.9, 2.0), (2.5, 3.0), (5.0, 3.2), (6.5, 1.75), (10.5, 1.75), (12.75, 2.0), (13.48, 2.0)], 0.25)
N_BOT = Curve([(0.0, 2.0), (2.5, 2.0), (6.15, 2.2), (6.6, 4.4), (9.5, 4.4), (10.5, 3.5), (11.5, 2.6),
               (12.75, 2.0), (13.48, 2.0)], 0.2)
# shelf edge half-thickness and the rise of the shelf above / below its edge at the centre line
H_EDGE = Curve([(0.0, 0.0), (2.5, 0.0), (2.7, 0.004), (6.6, 0.004), (7.2, 0.05), (10.4, 0.05), (10.7, 0.07), (13.0, 0.06),
                (13.48, 0.05)], 0.05)
HR_TOP = Curve([(0.0, 0.0), (2.4, 0.0), (2.7, 0.18), (5.0, 0.33), (6.8, 0.50), (10.5, 0.45), (11.5, 0.25), (13.48, 0.18)], 0.15)
HR_BOT = Curve([(0.0, 0.0), (2.4, 0.0), (2.7, 0.12), (5.0, 0.20), (6.8, 0.28), (10.5, 0.28), (11.5, 0.22), (13.48, 0.16)], 0.15)

# canopy: plan half-width and top line
CAN_W = Curve([(2.44, 0.0), (2.50, 0.12), (2.56, 0.24), (2.74, 0.36), (2.94, 0.405), (3.24, 0.434), (3.67, 0.44), (4.13, 0.43),
               (4.59, 0.37), (4.93, 0.30), (5.27, 0.22), (5.61, 0.13), (5.90, 0.04), (5.98, 0.0)], 0.04)
CAN_T = Curve([(2.44, 0.765), (2.556, 0.827), (2.67, 0.919), (2.78, 1.004), (2.90, 1.084), (3.01, 1.153), (3.13, 1.21),
               (3.24, 1.267), (3.355, 1.312), (3.47, 1.352), (3.58, 1.381), (3.70, 1.415), (3.81, 1.438), (3.93, 1.449),
               (4.04, 1.461), (4.27, 1.461), (4.38, 1.455), (4.50, 1.449), (4.61, 1.438), (4.72, 1.426), (4.84, 1.409),
               (4.95, 1.381), (5.07, 1.369), (5.18, 1.347), (5.295, 1.324), (5.41, 1.301), (5.52, 1.278), (5.64, 1.255),
               (5.75, 1.22), (5.865, 1.198), (5.98, 1.17)], 0.04)

# vertical fin in side view: root, rudder bottom, rudder top, fin top
FIN_Z0, FIN_ZR0, FIN_ZR1, FIN_Z1 = 1.45, 1.50, 3.38, 3.58


def fin_le(z):
    return 11.11 + (z - FIN_Z0) * (13.53 - 11.11) / (FIN_Z1 - FIN_Z0)


def fin_te(z):
    return 13.66 + (z - FIN_Z0) * (14.60 - 13.66) / (3.41 - FIN_Z0)


def fin_hinge(z):
    return 12.83 + (z - FIN_Z0) * (14.17 - 12.83) / (3.41 - FIN_Z0)


# stabilator in plan
TAIL_Y1, TAIL_Z = 2.807, 0.22


def tail_le(y):
    return 11.81 + (abs(y) - Y_SHELF) * (13.40 - 11.81) / (TAIL_Y1 - Y_SHELF)


def tail_te(y):
    return 14.23 - max(abs(y) - 2.53, 0.0) * 0.23 / (TAIL_Y1 - 2.53)


# ------------------------------------------------------------------ mesh building blocks
# A "part" is (verts, faces) in aircraft axes.
def loft(rings, caps=True):
    """Quads between consecutive closed rings of equal length, optionally capped at both ends."""
    n = len(rings[0])
    verts = [tuple(p) for ring in rings for p in ring]
    faces = [(i * n + j, i * n + (j + 1) % n, (i + 1) * n + (j + 1) % n, (i + 1) * n + j)
             for i in range(len(rings) - 1) for j in range(n)]
    if caps:
        faces.append(tuple(range(n - 1, -1, -1)))
        faces.append(tuple(range((len(rings) - 1) * n, len(rings) * n)))
    return verts, faces


def sheet(rows):
    """Open quad sheet through rows of points (no wrap-around)."""
    n = len(rows[0])
    verts = [tuple(p) for row in rows for p in row]
    faces = [(i * n + j, i * n + j + 1, (i + 1) * n + j + 1, (i + 1) * n + j)
             for i in range(len(rows) - 1) for j in range(n - 1)]
    return verts, faces


def join(parts):
    verts, faces = [], []
    for v, f in parts:
        base = len(verts)
        verts += v
        faces += [tuple(i + base for i in face) for face in f]
    return verts, faces


def mirrored(part):
    """Reflect across the centre plane (y -> -y), keeping faces outward."""
    v, f = part
    return [(x, -y, z) for x, y, z in v], [tuple(reversed(face)) for face in f]


def with_mirror(part):
    return join([part, mirrored(part)])


def airfoil_ring(le_point, c, f_start, f_end, section, thickness_dir, twist=0.0, m=16):
    """Closed loop round a lifting-surface section between chord fractions f_start..f_end. Chord runs
    along +x from le_point, thickness along thickness_dir; twist (deg) about the quarter chord."""
    s = 0.5 - 0.5 * np.cos(np.linspace(0.0, math.pi, m))          # cosine spacing
    xc = f_start + (f_end - f_start) * s
    up, lo = section(xc)
    u = np.concatenate([xc, xc[::-1]]) * c
    v = np.concatenate([up, lo[::-1]]) * c
    a = math.radians(twist)
    q = 0.25 * c
    u_t = q + (u - q) * math.cos(a) + v * math.sin(a)
    v_t = -(u - q) * math.sin(a) + v * math.cos(a)
    origin, tdir = np.array(le_point, float), np.array(thickness_dir, float)
    return origin[None, :] + u_t[:, None] * np.array([1.0, 0.0, 0.0])[None, :] + v_t[:, None] * tdir[None, :]


def revolve(profile, seg=32, axis_z=0.0, axis_y=0.0):
    """Surface of revolution of (x, radius) pairs about a line parallel to x through (axis_y, axis_z)."""
    rings = []
    for x, r in profile:
        a = np.linspace(0, 2 * math.pi, seg, endpoint=False)
        rings.append(np.stack([np.full(seg, x), axis_y + r * np.cos(a), axis_z + r * np.sin(a)], axis=1))
    return loft(rings)


def block(x0, x1, hw, z0, z1, y0=0.0):
    return loft([np.array([(x, y0 - hw, z1), (x, y0 + hw, z1), (x, y0 + hw, z0), (x, y0 - hw, z0)]) for x in (x0, x1)])


def superellipse_ring(x, hw, z_top, z_mid, z_bot, n_top, n_bot, seg=44):
    """Section of half-width hw, widest at z_mid; superellipse exponent n_top above and n_bot below."""
    a = np.linspace(0, 2 * math.pi, seg, endpoint=False)
    ca, sa = np.cos(a), np.sin(a)
    n = np.where(sa >= 0, n_top, n_bot)
    y = hw * np.sign(ca) * np.abs(ca) ** (2.0 / n)
    z = z_mid + np.where(sa >= 0, z_top - z_mid, z_mid - z_bot) * np.sign(sa) * np.abs(sa) ** (2.0 / n)
    return np.stack([np.full(seg, x), y, z], axis=1)


# ------------------------------------------------------------------ fuselage
def soft_max(a, b, k):
    """Polynomial smooth maximum with blend width k."""
    if k <= 1e-6:
        return np.maximum(a, b)
    h = np.maximum(k - np.abs(a - b), 0.0) / k
    return np.maximum(a, b) + h * h * k * 0.25


_SECTION_CACHE = {}
SILL = 0.075                        # canopy sill: glass edge in to the cockpit rim
TUB_DEPTH = 0.42


def canopy_halfwidth(x):
    return float(CAN_W(x)) if 2.44 <= x <= 5.98 else 0.0


def _smoothstep01(t):
    t = min(max(t, 0.0), 1.0)
    return t * t * (3.0 - 2.0 * t)


def cockpit_depth_factor(x):
    """1 inside the cockpit opening (glare shield to behind the seat), 0 outside."""
    return _smoothstep01((x - 3.30) / 0.12) * _smoothstep01((4.92 - x) / 0.10)


def fuselage_material(centre, normal):
    """Material slot for a fuselage face: 1 (cockpit) inside the tub, else 0 (skin)."""
    inside = cockpit_depth_factor(centre[0]) > 0.02 and abs(centre[1]) < canopy_halfwidth(centre[0]) - SILL + 0.002
    return 1 if inside else 0


def body_section(x, n=500):
    """Half section at station x as two height fields over y in 0..edge (top zu, bottom zl).

    The core (fuselage proper: superellipse above and below its widest height) is blended with a
    shelf (strake ahead of the wing, tailplane shelf behind it). Returns
    (y, zu, zl, y_upper_join, y_lower_join, cockpit_rim, deck) where the joins are where the core
    wall meets the shelf and deck is zu before the cockpit tub is cut in."""
    key = round(float(x), 4)
    if key in _SECTION_CACHE:
        return _SECTION_CACHE[key]
    ye = float(Y_EDGE(x))
    wc, wb = min(float(W_CORE(x)), ye), min(float(W_BOX(x)), ye)
    zt, zb, zm, ze, zmb = float(Z_TOP(x)), float(Z_BOT(x)), float(Z_MID(x)), float(Z_EDGE(x)), float(Z_BOX(x))
    nt, nb, he = float(N_TOP(x)), float(N_BOT(x)), float(H_EDGE(x))
    # samples across the half width; extra ones close to the core walls, where a superellipse
    # gains most of its height in the last millimetres
    y = ye * (0.5 - 0.5 * np.cos(np.linspace(0.0, math.pi, n)))
    near = np.concatenate([w * (1.0 - np.logspace(-0.5, -7.0, 90)) for w in (wc, wb)])
    y = np.unique(np.concatenate([y, near[(near > 0.0) & (near < ye)]]))
    s = y / ye
    # upper surface
    core = np.where(y < wc, zm + (zt - zm) * (1.0 - np.clip(y / wc, 0, 1) ** nt) ** (1.0 / nt), zm - 3.0)
    shelf = ze + he + float(HR_TOP(x)) * (1.0 - s) ** 1.3
    zu = soft_max(core, shelf, 0.14 * min(max((ye - wc) / 0.15, 0.0), 1.0))
    y_up = wc                                          # exact core/shelf join, by fixed-point iteration
    for _ in range(4):
        sh = ze + he + float(HR_TOP(x)) * (1.0 - y_up / ye) ** 1.3
        r = (sh - zm) / max(zt - zm, 1e-6)
        y_up = wc * (1.0 - min(max(r, 0.0), 0.999) ** nt) ** (1.0 / nt)
    y_up = min(y_up, ye * (1.0 - 1e-6))
    # cockpit tub let into the deck
    rim = min(max(canopy_halfwidth(x) - SILL, 0.3 * wc), 0.8 * y_up)
    deck = zu
    depth = TUB_DEPTH * cockpit_depth_factor(x)
    if depth > 1e-4:
        t = np.clip((y - (rim - 0.03)) / 0.03, 0.0, 1.0)
        t = t * t * (3.0 - 2.0 * t)
        zu = np.where(y < rim, (zu[0] - depth) * (1.0 - t) + zu * t, zu)
    # lower surface
    core = np.where(y < wb, zmb - (zmb - zb) * (1.0 - np.clip(y / wb, 0, 1) ** nb) ** (1.0 / nb), zmb + 3.0)
    shelf = ze - he - float(HR_BOT(x)) * (1.0 - s) ** 1.3
    zl = -soft_max(-core, -shelf, 0.10 * min(max((ye - wb) / 0.15, 0.0), 1.0))
    y_lo = wb
    for _ in range(4):
        sh = ze - he - float(HR_BOT(x)) * (1.0 - y_lo / ye) ** 1.3
        r = (zmb - sh) / max(zmb - zb, 1e-6)
        y_lo = wb * (1.0 - min(max(r, 0.0), 0.999) ** nb) ** (1.0 / nb)
    y_lo = min(max(y_lo, 1e-4), ye * (1.0 - 1e-6))
    _SECTION_CACHE[key] = (y, zu, np.minimum(zl, zu), y_up, y_lo, rim, deck)
    return _SECTION_CACHE[key]


def deck_height(x, y=0.0):
    """Upper body surface height (the deck, ignoring the cockpit cut-out)."""
    sec = body_section(min(max(x, 0.0), X_NOZ0))
    return float(np.interp(abs(y), sec[0], sec[6]))


def belly_height(x, y=0.0):
    ys, _, zl = body_section(min(max(x, 0.0), X_NOZ0))[:3]
    return float(np.interp(abs(y), ys, zl))


def resample_by_length(y, z, m, crowd=0):
    """m points along a polyline, evenly by arc length; crowd +1 bunches them at the end, -1 at the start."""
    d = np.concatenate([[0.0], np.cumsum(np.hypot(np.diff(y), np.diff(z)))])
    t = np.linspace(0.0, 1.0, m)
    if crowd > 0:
        t = 1.0 - (1.0 - t) ** 1.7
    elif crowd < 0:
        t = t ** 1.7
    return np.interp(t * d[-1], d, y), np.interp(t * d[-1], d, z)


def fuselage(nr=10, nc=17, ns=13, ms=11, mc=21):
    """The whole body as one skin. Each ring carries a vertex on the cockpit rim and on the upper and
    lower core/shelf joins so these lines run cleanly along the body. Returns (part, per-face atlas
    region index into 'TBLR', seam polylines for the painter)."""
    xs = np.concatenate([np.linspace(0.0, 0.3, 9)[:-1], np.linspace(0.3, 2.0, 30)[:-1], np.arange(2.0, X_NOZ0, 0.06), [X_NOZ0]])
    rings = []
    for x in xs:
        y, zu, zl, y_up, y_lo, rim = body_section(x)[:6]

        def piece(z, a, b, reverse=False):
            inner = (y > a + 1e-9) & (y < b - 1e-9)
            py = np.concatenate([[a], y[inner], [b]])
            pz = np.concatenate([[np.interp(a, y, z)], z[inner], [np.interp(b, y, z)]])
            return (py[::-1], pz[::-1]) if reverse else (py, pz)
        y_end = y[-1]
        spans = [resample_by_length(*piece(zu, 0.0, rim), nr),               # top: centre -> rim
                 resample_by_length(*piece(zu, rim, y_up), nc, 1),           # rim -> core/shelf join
                 resample_by_length(*piece(zu, y_up, y_end), ns, -1),        # join -> edge
                 resample_by_length(*piece(zl, y_lo, y_end, True), ms, 1),   # bottom: edge -> join
                 resample_by_length(*piece(zl, 0.0, y_lo, True), mc, -1)]    # join -> centre
        half = []
        for k, (py, pz) in enumerate(spans):
            half += list(zip(py, pz))[(1 if k in (1, 2, 4) else 0):]       # drop shared end points
        rings.append(np.array([(x, a, b) for a, b in half] + [(x, -a, b) for a, b in half[-2:0:-1]]))
    verts, faces = loft(rings, caps=False)          # open aft end: the nozzle sits there
    faces.append(tuple(range(len(rings[0]) - 1, -1, -1)))
    # Atlas drawing per face. Choosing by face normal zig-zags where the surface turns slowly, so the
    # seams follow vertex rows: on top, a row on the forebody / engine-bay shoulder and the crease in
    # between; below, a row at the turn of the bilge.
    R = np.array(rings)
    bottom_centre = (R.shape[1] + 2) // 2 - 1
    crease, edge, low = nr + nc - 2, nr + nc + ns - 3, nr + nc + ns + ms - 3

    def top_row(x):
        return (nr - 1) + (4 if x < 5.73 else nc - 1 if x < 10.63 else 5)
    bottom_row = low + 12
    regions = []
    for i in range(len(R) - 1):
        xm = 0.5 * (xs[i] + xs[i + 1])
        for j in range(R.shape[1]):
            right = j < bottom_centre
            jr = j if right else 2 * bottom_centre - 1 - j
            side = 3 if right else 2
            if jr < top_row(xm) or crease <= jr < edge:
                regions.append(0)
            elif jr < crease or jr == edge or low <= jr < bottom_row:
                regions.append(side)
            else:
                regions.append(1)
    regions.append(0)                               # the nose cap
    seams = dict(top=[tuple(R[i, top_row(xs[i])]) for i in range(len(R))],
                 bottom=[tuple(R[i, bottom_row]) for i in range(len(R))])
    return (verts, faces), regions, seams


# ------------------------------------------------------------------ the other parts
SPEEDBRAKE_HINGE_X = 13.90


def speedbrake():
    """Right split speed brake, closed: the aft end of the shelf beside the nozzle."""
    rows = []
    for x, t, y_out in ((13.40, 0.13, 1.045), (13.50, 0.10, 1.04), (13.65, 0.06, 1.035), (13.90, 0.012, 1.02)):
        rows.append(np.array([(x, 0.50, 0.22 + t), (x, y_out, 0.22 + 0.6 * t), (x, y_out, 0.22 - 0.6 * t), (x, 0.50, 0.22 - t)]))
    return loft(rows), (SPEEDBRAKE_HINGE_X, 0.76, 0.22)


def wing_parts():
    """Right wing: (fixed box, (leading-edge flap, hinge point), (flaperon, hinge point))."""
    def ring(y, fa, fb):
        c = chord(y)
        a = fa if isinstance(fa, float) else (fa(y) - x_le(y)) / c
        b = fb if isinstance(fb, float) else (fb(y) - x_le(y)) / c
        return airfoil_ring((x_le(y), y, Z_WING), c, a, b, naca_64a204, (0, 0, 1), -WASHOUT * y / HALF, m=18)

    def panel(y0, y1, fa, fb, n=6):
        return loft([ring(y, fa, fb) for y in np.linspace(y0, y1, n)])

    box = join([panel(0.85, Y_SHELF, 0.0, 1.0, 2), panel(Y_SHELF, Y_LEF0, 0.0, fl_hinge, 3),
                panel(Y_LEF0, Y_FL1, le_hinge, fl_hinge, 9), panel(Y_FL1, HALF, le_hinge, 1.0, 5)])
    lef = panel(Y_LEF0, HALF, 0.0, le_hinge, 12)
    flaperon = panel(Y_SHELF, Y_FL1, fl_hinge, 1.0, 9)
    return box, (lef, (le_hinge(Y_LEF0), Y_LEF0, Z_WING)), (flaperon, (fl_hinge(Y_SHELF), Y_SHELF, Z_WING))


def tip_launcher_and_aim120():
    """Right wing-tip launcher rail with an AIM-120 (3.66 m long, 0.178 m diameter)."""
    x0, x1, ya, yb = 8.11, 10.77, HALF - 0.012, 4.74
    yc = 0.5 * (ya + yb)
    rail = loft([np.array([(x, yc - hw, Z_WING + t), (x, yc + hw, Z_WING + t), (x, yc + hw, Z_WING - t), (x, yc - hw, Z_WING - t)])
                 for x, hw, t in ((x0, 0.012, 0.012), (x0 + 0.22, 0.5 * (yb - ya), 0.058), (x1 - 0.5, 0.5 * (yb - ya), 0.058), (x1, 0.03, 0.02))])
    ym, zm, r, xm = yb + 0.089 + 0.012, Z_WING - 0.005, 0.089, 7.60
    body = revolve([(xm, 0.004), (xm + 0.10, 0.036), (xm + 0.28, 0.068), (xm + 0.55, r), (xm + 0.82, r), (xm + 0.90, r), (xm + 1.35, r),
                    (xm + 1.43, r), (xm + 3.60, r), (xm + 3.66, 0.07)], 18, zm, ym)
    fins = []
    for xf, root, fin_span, tip in ((xm + 1.55, 0.62, 0.175, 0.05), (xm + 3.24, 0.36, 0.225, 0.20)):
        for k in range(4):
            a = math.radians(45 + 90 * k)
            out = np.array([0.0, math.cos(a), math.sin(a)])
            off = np.array([0.0, -math.sin(a), math.cos(a)]) * 0.006
            axis = np.array([0.0, ym, zm])
            quad = [axis + out * (r - 0.01) + [xf, 0, 0], axis + out * (r + fin_span) + [xf + root - tip, 0, 0],
                    axis + out * (r + fin_span) + [xf + root, 0, 0], axis + out * (r - 0.01) + [xf + root, 0, 0]]
            fins.append(loft([np.array([v + off for v in quad]), np.array([v - off for v in quad])]))
    return rail, body, join(fins)


def missile_material(centre, normal):
    """0 body, 1 radome, 2 yellow (warhead) band, 3 brown (motor) band."""
    x = centre[0]
    return 1 if x < 8.14 else 2 if 8.42 < x < 8.50 else 3 if 8.95 < x < 9.03 else 0


def stabilator():
    """Right all-moving tailplane and its pivot."""
    rings = []
    tdir = (0.0, math.sin(TAIL_ANHEDRAL), math.cos(TAIL_ANHEDRAL))
    for y in (1.0, Y_SHELF, 1.4, 1.8, 2.2, 2.53, 2.67, TAIL_Y1):
        s = (y - 1.0) / (TAIL_Y1 - 1.0)
        z = TAIL_Z - (y - Y_SHELF) * math.tan(TAIL_ANHEDRAL)
        rings.append(airfoil_ring((tail_le(y), y, z), tail_te(y) - tail_le(y), 0.0, 1.0, biconvex(0.055 - 0.02 * s), tdir))
    return loft(rings), (13.25, Y_SHELF, TAIL_Z)


def fin_parts():
    """(fixed fin with its dorsal fillet and root fairing, (rudder, hinge point))."""
    def ring(z, fa, fb):
        s = (z - FIN_Z0) / (FIN_Z1 - FIN_Z0)
        c = fin_te(z) - fin_le(z)
        a = fa if isinstance(fa, float) else (fa(z) - fin_le(z)) / c
        b = fb if isinstance(fb, float) else (fb(z) - fin_le(z)) / c
        return airfoil_ring((fin_le(z), 0.0, z), c, a, b, biconvex(0.05 - 0.018 * s), (0, 1, 0), m=14)

    def panel(za, zb, fa, fb, n):
        return loft([ring(z, fa, fb) for z in np.linspace(za, zb, n)])

    fin = join([panel(1.38, FIN_ZR0, 0.0, 1.0, 2), panel(FIN_ZR0, FIN_ZR1, 0.0, fin_hinge, 9), panel(FIN_ZR1, FIN_Z1, 0.0, 1.0, 3)])
    rudder = panel(FIN_ZR0, FIN_ZR1, fin_hinge, 1.0, 9)
    top = Curve([(9.10, 1.0), (9.18, 1.03), (11.11, 1.45), (13.58, 1.45), (13.70, 1.36)], 0.03)
    hw = Curve([(9.10, 0.012), (10.6, 0.05), (11.3, 0.12), (13.3, 0.13), (13.70, 0.10)], 0.08)
    rings = []
    for x in np.linspace(9.10, 13.70, 60):
        a = np.linspace(0.0, math.pi, 13)
        zb = deck_height(x) - 0.06
        rings.append(np.stack([np.full(13, x), hw(x) * np.sign(np.cos(a)) * np.abs(np.cos(a)) ** (2 / 3.5),
                               zb + (top(x) - zb) * np.sin(a) ** (2 / 3.5)], axis=1))
    return join([fin, loft(rings)]), (rudder, (fin_hinge(FIN_ZR0), 0.0, FIN_ZR0))


def ventral_fin():
    """Right ventral fin, canted out 15 degrees."""
    cant = math.radians(15.0)
    span_dir = np.array([0.0, math.sin(cant), -math.cos(cant)])
    tdir = (0.0, math.cos(cant), math.sin(cant))
    root = np.array([10.18, 0.47, -0.36])
    rings = []
    for s in np.linspace(0.0, 1.0, 4):
        le = 0.36 * s                                   # 30-degree leading edge
        c = 1.39 - le
        r = airfoil_ring(root + span_dir * (0.70 * s) + np.array([le, 0, 0]), c, 0.0, 1.0, biconvex(0.035), tdir, m=8)
        k = (r[:, 0] - (root[0] + le)) / c
        rings.append(r - span_dir[None, :] * (0.20 * s * k)[:, None])   # slanted tip, deeper at the front
    return loft(rings)


def intake():
    """Chin intake: (fairing + splitter + diverter, duct + nose-gear strut, engine face disc)."""
    #          x      hw      z_top   z_mid   z_bot   n_top n_bot
    shell = [(4.285, 0.512, -0.088, -0.20, -0.598, 5.0, 2.4), (4.31, 0.535, -0.068, -0.20, -0.617, 5.0, 2.4),
             (4.40, 0.555, -0.060, -0.185, -0.630, 5.0, 2.5), (4.70, 0.60, 0.02, -0.12, -0.655, 4.5, 3.0),
             (5.10, 0.655, 0.14, -0.02, -0.667, 4.0, 3.7), (5.50, 0.697, 0.26, 0.10, -0.667, 4.0, 4.4),
             (6.10, 0.699, 0.26, 0.09, -0.660, 4.0, 4.4), (6.60, 0.697, 0.20, 0.08, -0.637, 4.0, 4.4)]
    duct = [(4.285, 0.512, -0.088, -0.20, -0.598, 5.0, 2.4), (4.31, 0.488, -0.108, -0.21, -0.580, 5.0, 2.4),
            (4.60, 0.47, -0.10, -0.20, -0.59, 4.5, 2.4), (5.40, 0.42, -0.02, -0.15, -0.55, 3.5, 2.4),
            (6.10, 0.38, 0.10, -0.10, -0.42, 2.5, 2.2)]
    outer = loft([superellipse_ring(*s) for s in shell], caps=False)
    inner = loft([superellipse_ring(*s) for s in duct], caps=False)
    face = loft([superellipse_ring(6.08, 0.38, 0.10, -0.10, -0.42, 2.5, 2.2), superellipse_ring(6.10, 0.38, 0.10, -0.10, -0.42, 2.5, 2.2)])
    splitter = loft([np.array([(x, -hw, -0.058), (x, hw, -0.058), (x, hw, -0.074), (x, -hw, -0.074)])
                     for x, hw in ((4.02, 0.26), (4.07, 0.40), (4.16, 0.47), (4.31, 0.515), (4.5, 0.53))])
    diverter = loft([np.array([(x, -hw, 0.06), (x, hw, 0.06), (x, hw, -0.07), (x, -hw, -0.07)])
                     for x, hw in ((4.14, 0.004), (4.45, 0.20), (4.75, 0.30), (5.2, 0.34))])
    strut = loft([np.array([(x, -hw, -0.04), (x, hw, -0.04), (x, hw, -0.60), (x, -hw, -0.60)])
                  for x, hw in ((4.72, 0.002), (4.86, 0.014), (5.5, 0.014))])
    return join([outer, splitter, diverter]), join([inner, strut]), face


def canopy(m=25):
    """Bubble canopy and its fixed aft fairing as one open sheet."""
    rows = []
    for x in np.linspace(2.47, 5.95, 64):
        cw, ct = float(CAN_W(x)), float(CAN_T(x))
        zb = deck_height(x, cw) - 0.025
        a = np.linspace(0.0, math.pi, m)
        rows.append(np.stack([np.full(m, x), cw * np.sign(np.cos(a)) * np.abs(np.cos(a)) ** (2 / 2.3),
                              zb + max(ct - zb, 0.01) * np.sin(a) ** (2 / 2.3)], axis=1))
    return sheet(rows)


def canopy_material(centre, normal):
    """0 glass, 1 frame: the face rows along each sill, the bow behind the seat and both ends."""
    x, y, _ = centre
    sill = (abs(y) / max(canopy_halfwidth(x), 1e-3)) ** 1.15 > 0.96
    return 1 if (sill or 4.76 < x < 4.87 or x < 2.51 or x > 5.80) else 0


def body_wall_y(x, z):
    """Outermost y of the upper body surface that still reaches height z."""
    sec = body_section(x)
    above = np.nonzero(sec[6] >= z)[0]
    return float(sec[0][above[-1]]) if len(above) else 0.0


def gun_fairing():
    """Blister over the M61 on the left side, aft of the port."""
    rings = []
    for x in np.linspace(4.98, 6.45, 16):
        t = (x - 4.98) / (6.45 - 4.98)
        r = 0.085 * math.sin(math.pi * min(t * 1.7, 0.5 + 0.5 * t)) ** 0.7 + 0.002
        zc = 0.455 + 0.03 * t
        yc = -(body_wall_y(x, zc) - 0.45 * r)
        a = np.linspace(0, 2 * math.pi, 12, endpoint=False)
        rings.append(np.stack([np.full(12, x), yc + 0.75 * r * np.cos(a), zc + r * np.sin(a)], axis=1))
    return loft(rings)


def cockpit_parts():
    """Visible cockpit: glare shield + HUD, instrument panel, consoles, seat. {material: part}."""
    deck = deck_height
    floor = lambda x: deck_height(x) - TUB_DEPTH * cockpit_depth_factor(x)
    rim = lambda x: canopy_halfwidth(x) - SILL
    rings = []
    for x, hw, h in ((2.66, 0.20, 0.03), (2.85, 0.27, 0.09), (3.20, 0.31, 0.15), (3.50, 0.31, 0.18), (3.56, 0.29, 0.16)):
        a = np.linspace(0.0, math.pi, 13)
        rings.append(np.stack([np.full(13, x), hw * np.sign(np.cos(a)) * np.abs(np.cos(a)) ** (2 / 3.0),
                               deck(x) - 0.03 + (h + 0.03) * np.sin(a) ** (2 / 3.0)], axis=1))
    glare_shield = loft(rings)
    z = deck(3.5) + 0.16
    hud_frame = join([block(3.41, 3.425, 0.005, z, z + 0.17, y0=s * 0.085) for s in (-1, 1)] + [block(3.36, 3.50, 0.095, z - 0.02, z + 0.015)])
    hud_glass = ([(3.46, -0.08, z + 0.015), (3.46, 0.08, z + 0.015), (3.39, 0.08, z + 0.19), (3.39, -0.08, z + 0.19)], [(0, 1, 2, 3)])
    zp = deck(3.47)
    panel = join([block(3.44, 3.50, rim(3.47) + 0.01, floor(3.52) + 0.10, zp + 0.10),
                  block(3.50, 3.80, 0.085, floor(3.65) - 0.01, floor(3.65) + 0.27)])
    quad = lambda x, y0, y1, z0, z1: ([(x, y0, z0), (x, y1, z0), (x, y1, z1), (x, y0, z1)], [(0, 1, 2, 3)])
    screens = join([quad(3.503, s * 0.225, s * 0.075, zp - 0.20, zp - 0.05) for s in (-1, 1)] + [quad(3.503, -0.05, 0.05, zp - 0.02, zp + 0.06)])
    dials = join([quad(3.502, -0.055, 0.055, zp - 0.21, zp - 0.05)] + [quad(3.502, s * 0.33, s * 0.245, zp - 0.17, zp - 0.07) for s in (-1, 1)])
    xs = np.linspace(3.50, 4.82, 9)
    consoles = with_mirror(loft([np.array([(x, rim(x) - 0.14, deck(x) - 0.17), (x, rim(x) + 0.02, deck(x) - 0.17),
                                           (x, rim(x) + 0.02, floor(x) - 0.01), (x, rim(x) - 0.14, floor(x) - 0.01)]) for x in xs]))
    zc = deck(4.0) - 0.17
    controls = join([block(3.99, 4.03, 0.014, zc, zc + 0.10, y0=rim(4.0) - 0.07),          # side stick (right)
                     block(3.98, 4.05, 0.022, zc + 0.10, zc + 0.16, y0=rim(4.0) - 0.07),
                     block(3.86, 3.98, 0.03, zc, zc + 0.07, y0=-(rim(3.9) - 0.07))])       # throttle (left)
    # ACES II style seat: pan, back reclined (x grows 0.5 per metre of height), headrest
    zf = floor(4.2)
    z0, z1 = zf + 0.15, deck(4.7) + 0.30
    lean = lambda zz: 4.38 + 0.50 * (zz - z0)

    def slab(za, zb, back, front, hw, y0=0.0):
        return loft([np.array([(lean(zz) - front, y0 - hw, zz), (lean(zz) - front, y0 + hw, zz), (lean(zz) + back, y0 + hw, zz),
                               (lean(zz) + back, y0 - hw, zz)]) for zz in (za, zb)])
    seat = join([block(3.98, 4.44, 0.205, zf - 0.01, zf + 0.20), slab(z0, z1, 0.10, 0.0, 0.21),
                 block(4.50, 4.92, 0.30, deck(4.7) - 0.25, deck(4.7) - 0.02)])
    cushion = join([block(4.00, 4.40, 0.18, zf + 0.20, zf + 0.245), slab(z0 + 0.06, z1 - 0.22, 0.0, 0.035, 0.175),
                    slab(z1 - 0.19, z1 - 0.01, 0.0, 0.05, 0.13)])
    straps = join([slab(z0 + 0.10, z1 - 0.24, -0.035, 0.045, 0.024, y0=s * 0.075) for s in (-1, 1)] +
                  [block(4.02, 4.36, 0.024, zf + 0.245, zf + 0.255, y0=s * 0.10) for s in (-1, 1)])
    handle = join([block(3.955, 3.985, 0.055, zf + 0.20, zf + 0.29), block(3.955, 3.985, 0.035, zf + 0.29, zf + 0.31)])
    return {'cockpit': join([glare_shield, hud_frame, panel]), 'hud': hud_glass, 'screen': screens, 'dial': dials,
            'console': join([consoles, controls]), 'seat': seat, 'cushion': cushion, 'strap': straps, 'handle': handle}


def pylon(y, xa, xb, drop=0.36, thick=0.075):
    """Underwing pylon at span station y (right wing), from xa to xb."""
    rings = []
    for dz, fa, fb in ((0.0, 0.0, 0.0), (-0.55 * drop, 0.10, 0.02), (-drop, 0.24, 0.07)):
        x0, x1 = xa + fa * (xb - xa), xb - fb * (xb - xa)
        r = airfoil_ring((x0, y, Z_WING + dz), x1 - x0, 0.0, 1.0, biconvex(thick / (x1 - x0)), (0, 1, 0), m=10)
        if dz == 0.0:      # the top ring follows the washed-out wing chord
            r[:, 2] = Z_WING + (r[:, 0] - (x_le(y) + 0.25 * chord(y))) * math.sin(math.radians(WASHOUT * y / HALF))
        rings.append(r)
    return loft(rings)


def engine_annulus(x0, x1, r0, r1, seg=30):
    """Flat ring (rectangular cross-section) around the engine axis."""
    rings = []
    for a in np.linspace(0.0, 2 * math.pi, seg + 1):
        c, sn = math.cos(a), math.sin(a)
        rings.append(np.array([(x, r * c, Z_ENG + r * sn) for x, r in ((x0, r0), (x0, r1), (x1, r1), (x1, r0))]))
    return loft(rings, caps=False)


def nozzle(petals=15):
    """(outer petals, inner petals, afterburner duct, cone + flame holders + struts)."""
    def petal_ring(x, r, step):
        pts = []
        for k in range(petals):
            for f, rr in ((0.02, r), (0.25, r), (0.48, r), (0.70, r), (0.74, r - step), (0.98, r - step)):
                a = 2 * math.pi * (k + f) / petals
                pts.append((x, rr * math.cos(a), Z_ENG + rr * math.sin(a)))
        return np.array(pts)
    outer = loft([petal_ring(X_NOZ0 - 0.03, 0.566, 0.004), petal_ring(X_NOZ0 + 0.20, 0.552, 0.012),
                  petal_ring(X_NOZ1, 0.44, 0.012), petal_ring(X_NOZ1, 0.425, 0.010)], caps=False)
    inner = loft([petal_ring(X_NOZ1, 0.425, 0.010), petal_ring(13.95, 0.375, 0.008), petal_ring(13.50, 0.46, 0.006),
                  petal_ring(12.95, 0.50, 0.0)], caps=False)
    wall = lambda x: np.array([(x, 0.50 * math.cos(a), Z_ENG + 0.50 * math.sin(a)) for a in np.linspace(0.0, 2 * math.pi, 30, endpoint=False)])
    duct = join([loft([wall(12.40), wall(12.96)], caps=False), revolve([(12.40, 0.50), (12.42, 0.50)], 30, Z_ENG)])
    cone = revolve([(12.42, 0.26), (12.75, 0.20), (13.05, 0.09), (13.22, 0.012)], 20, Z_ENG)
    struts = []
    for k in range(8):
        a = 2 * math.pi * (k + 0.5) / 8
        d, w = np.array([0.0, math.cos(a), math.sin(a)]), np.array([0.0, -math.sin(a), math.cos(a)]) * 0.009
        c = np.array([0.0, 0.0, Z_ENG])
        struts.append(loft([np.array([c + d * r + w + [12.86, 0, 0], c + d * r - w + [12.86, 0, 0],
                                      c + d * r - w + [12.95, 0, 0], c + d * r + w + [12.95, 0, 0]]) for r in (0.10, 0.50)]))
    holder = join([engine_annulus(12.90, 12.96, 0.215, 0.255), engine_annulus(12.90, 12.96, 0.365, 0.405), cone] + struts)
    return outer, inner, duct, holder


def blade_antenna(x, y, z, length, height, up=1.0, t=0.012):
    rings = []
    for s in (0.0, 0.6, 1.0):
        c = length * (1.0 - 0.55 * s)
        x0 = x + 0.45 * length * s
        zz = z + up * height * s - up * 0.03 * (s == 0.0)
        tt = t * (1.0 - 0.5 * s)
        rings.append(np.array([(x0, y, zz), (x0 + 0.4 * c, y + tt, zz), (x0 + c, y, zz), (x0 + 0.4 * c, y - tt, zz)]))
    return loft(rings)


def small_details():
    """Antennas, AoA probes and the arrester hook."""
    parts = [blade_antenna(6.72, 0.0, deck_height(6.8), 0.34, 0.24), blade_antenna(5.25, 0.0, -0.667, 0.30, 0.20, up=-1.0),
             blade_antenna(9.0, 0.0, belly_height(9.1), 0.26, 0.16, up=-1.0)]
    for y in (-0.19, -0.065, 0.065, 0.19):          # IFF antennas ahead of the windscreen
        parts.append(blade_antenna(2.20, y, deck_height(2.24, y), 0.11, 0.065, t=0.004))
    for s in (-1, 1):                               # angle-of-attack probes on the radome
        ye = float(Y_EDGE(1.62))
        parts.append(revolve([(1.50, 0.002), (1.62, 0.016), (1.66, 0.016)], 8, float(Z_MID(1.62)), s * (ye + 0.012)))
    parts.append(loft([np.array([(x, -0.03, belly_height(x) - 0.005), (x, 0.03, belly_height(x) - 0.005),
                                 (x, 0.02, belly_height(x) - 0.06), (x, -0.02, belly_height(x) - 0.06)]) for x in (11.7, 12.3, 12.95)]))
    return join(parts)


def fin_cap():
    """Light and antenna fairings at the fin tip."""
    cap = loft([np.array([(x, -hw, FIN_Z1 + h), (x, hw, FIN_Z1 + h), (x, hw, FIN_Z1 - 0.01), (x, -hw, FIN_Z1 - 0.01)])
                for x, hw, h in ((13.60, 0.012, 0.0), (13.9, 0.03, 0.035), (14.55, 0.03, 0.035), (14.74, 0.012, 0.0))])
    aft = revolve([(14.42, 0.03), (14.50, 0.042), (14.68, 0.042), (14.73, 0.02)], 10, 3.33)
    return join([cap, aft])


def pitot_probe():
    return revolve([(-PROBE, 0.004), (-0.06, 0.008), (0.04, 0.014)], 8, 0.0)


# ------------------------------------------------------------------ materials
MATERIALS = {
    # name: (base colour sRGB, metallic, roughness, alpha)
    'paint_mid': ((0.50, 0.525, 0.545), 0.0, 0.55, 1.0),
    'frame': ((0.33, 0.35, 0.37), 0.0, 0.55, 1.0),
    'nozzle': ((0.21, 0.195, 0.185), 0.75, 0.5, 1.0),
    'burner': ((0.11, 0.10, 0.095), 0.2, 0.7, 1.0),
    'holder': ((0.34, 0.31, 0.28), 0.3, 0.6, 1.0),
    'ceramic': ((0.50, 0.47, 0.42), 0.0, 0.7, 1.0),
    'duct': ((0.80, 0.81, 0.80), 0.0, 0.35, 1.0),
    'dark': ((0.03, 0.03, 0.032), 0.0, 0.8, 1.0),
    'cockpit': ((0.07, 0.075, 0.08), 0.0, 0.8, 1.0),
    'seat': ((0.10, 0.105, 0.11), 0.0, 0.7, 1.0),
    'cushion': ((0.20, 0.23, 0.17), 0.0, 0.9, 1.0),
    'strap': ((0.52, 0.50, 0.42), 0.0, 0.85, 1.0),
    'handle': ((0.80, 0.62, 0.08), 0.0, 0.5, 1.0),
    'console': ((0.115, 0.12, 0.125), 0.0, 0.65, 1.0),
    'screen': ((0.01, 0.03, 0.025), 0.0, 0.08, 1.0),
    'dial': ((0.025, 0.025, 0.028), 0.0, 0.25, 1.0),
    'paint_light': ((0.57, 0.595, 0.615), 0.0, 0.55, 1.0),
    'hud': ((0.60, 0.78, 0.68), 0.0, 0.03, 0.12),
    'canopy': ((0.40, 0.34, 0.24), 1.0, 0.04, 0.18),        # gold-tinted canopy glass
    'missile': ((0.70, 0.71, 0.72), 0.0, 0.45, 1.0),
    'missile_fin': ((0.55, 0.56, 0.57), 0.0, 0.5, 1.0),
    'missile_nose': ((0.86, 0.85, 0.82), 0.0, 0.3, 1.0),
    'band_yellow': ((0.80, 0.62, 0.10), 0.0, 0.5, 1.0),
    'band_brown': ((0.38, 0.22, 0.12), 0.0, 0.5, 1.0),
    'metal': ((0.42, 0.43, 0.44), 0.7, 0.4, 1.0),
}
SKIN_MAPS = {}      # 'albedo' / 'orm' / 'normal' -> png path inside out_dir


def srgb_to_linear(c):
    return tuple(((v + 0.055) / 1.055) ** 2.4 if v > 0.04045 else v / 12.92 for v in c)


def get_material(name):
    if name in bpy.data.materials:
        return bpy.data.materials[name]
    mat = bpy.data.materials.new(name)
    if bpy.app.version < (5, 0, 0):             # node trees are always on from Blender 5.0
        mat.use_nodes = True
    bsdf = mat.node_tree.nodes.get('Principled BSDF')
    if name == 'skin':
        nt = mat.node_tree

        def image_node(key, colour):
            node = nt.nodes.new('ShaderNodeTexImage')
            node.image = bpy.data.images.load(SKIN_MAPS[key])
            if not colour:
                node.image.colorspace_settings.name = 'Non-Color'
            return node
        nt.links.new(image_node('albedo', True).outputs['Color'], bsdf.inputs['Base Color'])
        split = nt.nodes.new('ShaderNodeSeparateColor')
        nt.links.new(image_node('orm', False).outputs['Color'], split.inputs[0])
        nt.links.new(split.outputs[1], bsdf.inputs['Roughness'])
        nt.links.new(split.outputs[2], bsdf.inputs['Metallic'])
        nmap = nt.nodes.new('ShaderNodeNormalMap')
        nt.links.new(image_node('normal', False).outputs['Color'], nmap.inputs['Color'])
        nt.links.new(nmap.outputs['Normal'], bsdf.inputs['Normal'])
        return mat
    col, metallic, roughness, alpha = MATERIALS[name]
    bsdf.inputs['Base Color'].default_value = (*srgb_to_linear(col), 1.0)
    bsdf.inputs['Metallic'].default_value = metallic
    bsdf.inputs['Roughness'].default_value = roughness
    bsdf.inputs['Alpha'].default_value = alpha
    if name == 'screen':                            # the displays glow faintly
        bsdf.inputs['Emission Color'].default_value = (0.04, 0.20, 0.14, 1.0)
        bsdf.inputs['Emission Strength'].default_value = 0.15
    if alpha < 1.0:
        mat.surface_render_method = 'BLENDED'
    mat.diffuse_color = (*col, alpha)
    return mat


# ------------------------------------------------------------------ Blender objects
def to_blender(p):
    """Aircraft axes -> Blender (x = left, y = aft, z = up), origin at the centre of gravity."""
    return Vector((-p[1], p[0] - X_CG, p[2] - Z_CG))


def to_aircraft(v):
    """Blender position (relative to the CG) -> aircraft axes."""
    return (v.y + X_CG, -v.x, v.z + Z_CG)


def gltf_point(p):
    """Aircraft point -> glTF (+X left, +Y up, +Z forward), origin at the CG."""
    return (-p[1], p[2] - Z_CG, X_CG - p[0])


def gltf_dir(d):
    n = math.sqrt(sum(c * c for c in d)) or 1.0
    return (-d[1] / n, d[2] / n, -d[0] / n)


def make_object(name, part, mats='skin', origin=None, projection='auto', pick=None, flat=False, sharp=38.0, regions=None):
    """Mesh object from a part in aircraft axes. 'skin' faces get atlas UVs from the drawing they are
    projected into: projection 'auto' (by face normal), 'plan' (top/bottom only), 'side' (left/right
    only), or an explicit per-face index into 'TBLR' via regions. With several materials, pick(centre,
    normal) in aircraft axes returns the slot of each face."""
    verts, faces = part
    o = to_blender(origin) if origin is not None else Vector((0, 0, 0))
    me = bpy.data.meshes.new(name)
    me.from_pydata([tuple(to_blender(v) - o) for v in verts], [], faces)
    bm = bmesh.new()
    bm.from_mesh(me)
    region_layer = None
    if regions is not None:
        region_layer = bm.faces.layers.int.new('region')
        for f, r in zip(bm.faces, regions):
            f[region_layer] = r
    bmesh.ops.remove_doubles(bm, verts=bm.verts, dist=2e-5)
    bmesh.ops.dissolve_degenerate(bm, edges=bm.edges, dist=1e-5)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    names = list(mats) if isinstance(mats, (list, tuple)) else [mats]
    local_to_air = lambda p: (p.y + o.y + X_CG, -(p.x + o.x), p.z + o.z + Z_CG)
    uv_layer = bm.loops.layers.uv.new('atlas') if 'skin' in names and SKIN_MAPS else None
    for f in bm.faces:
        f.smooth = not flat
        n = (f.normal.y, -f.normal.x, f.normal.z)
        if pick is not None:
            f.material_index = pick(local_to_air(f.calc_center_median()), n)
        if uv_layer is not None and names[f.material_index] == 'skin':
            if region_layer is not None:
                region = 'TBLR'[f[region_layer]]
            elif projection == 'plan' or (projection == 'auto' and abs(n[2]) > 0.55):
                region = 'T' if n[2] >= 0 else 'B'
            else:
                region = 'L' if n[1] < 0 else 'R'
            for loop in f.loops:
                x, y, z = local_to_air(loop.vert.co)
                loop[uv_layer].uv = skin.uv(region, x, y if region in 'TB' else z)
    for e in bm.edges:
        if len(e.link_faces) == 2 and e.calc_face_angle(0.0) > math.radians(sharp):
            e.smooth = False
    bm.to_mesh(me)
    bm.free()
    for n in names:
        me.materials.append(get_material(n))
    ob = bpy.data.objects.new(name, me)
    ob.location = o
    bpy.context.scene.collection.objects.link(ob)
    return ob


def set_hinge(ob, axis_aircraft, kind):
    """Record a control surface's hinge on the object (exported as glTF extras)."""
    ob['control_surface'] = kind
    ob['hinge_axis'] = list(gltf_dir(axis_aircraft))          # glTF axes
    ob['hinge_pivot'] = list(gltf_point(to_aircraft(ob.location)))


def build():
    for ob in list(bpy.data.objects):
        bpy.data.objects.remove(ob, do_unlink=True)
    root = bpy.data.objects.new('F-16C', None)
    bpy.context.scene.collection.objects.link(root)
    obs = []
    left = lambda p: (p[0], -p[1], p[2])

    body, regions = fuselage()[:2]
    obs.append(make_object('fuselage', body, ['skin', 'cockpit'], pick=fuselage_material, sharp=100.0, regions=regions))

    brake, brake_hinge = speedbrake()
    sb_r = make_object('speedbrake_R', brake, origin=brake_hinge, projection='plan')
    sb_l = make_object('speedbrake_L', mirrored(brake), origin=left(brake_hinge), projection='plan')
    obs += [sb_r, sb_l]
    set_hinge(sb_r, (0.0, 1.0, 0.0), 'speedbrake')
    set_hinge(sb_l, (0.0, -1.0, 0.0), 'speedbrake')

    obs.append(make_object('gun_fairing', gun_fairing()))

    box, (lef, lef_hinge), (flaperon, fl_hinge_pt) = wing_parts()
    obs.append(make_object('wing', with_mirror(box), projection='plan'))
    lef_axis = (le_hinge(HALF) - le_hinge(Y_LEF0), HALF - Y_LEF0, 0.0)
    fl_axis = (fl_hinge(Y_FL1) - fl_hinge(Y_SHELF), Y_FL1 - Y_SHELF, 0.0)
    for side, mesh, hinge, axis in (('R', lef, lef_hinge, lef_axis), ('L', mirrored(lef), left(lef_hinge), left(lef_axis))):
        ob = make_object('leading_edge_flap_' + side, mesh, origin=hinge, projection='plan')
        set_hinge(ob, axis, 'leading_edge_flap')
        obs.append(ob)
    for side, mesh, hinge, axis in (('R', flaperon, fl_hinge_pt, fl_axis), ('L', mirrored(flaperon), left(fl_hinge_pt), left(fl_axis))):
        ob = make_object('flaperon_' + side, mesh, origin=hinge, projection='plan')
        set_hinge(ob, axis, 'flaperon')
        obs.append(ob)

    rail, missile, fins = tip_launcher_and_aim120()
    obs.append(make_object('wingtip_launchers', with_mirror(rail), 'paint_mid'))
    obs.append(make_object('aim120_missiles', with_mirror(missile), ['missile', 'missile_nose', 'band_yellow', 'band_brown'], pick=missile_material))
    obs.append(make_object('aim120_fins', with_mirror(fins), 'missile_fin'))

    tail, pivot = stabilator()
    c10, s10 = math.cos(TAIL_ANHEDRAL), math.sin(TAIL_ANHEDRAL)
    for side, mesh, pv, axis in (('R', tail, pivot, (0.0, c10, -s10)), ('L', mirrored(tail), left(pivot), (0.0, -c10, -s10))):
        ob = make_object('stabilator_' + side, mesh, origin=pv, projection='plan')
        set_hinge(ob, axis, 'stabilator')
        obs.append(ob)

    fin, (rudder, rudder_hinge) = fin_parts()
    obs.append(make_object('fin', fin, projection='side'))
    ob = make_object('rudder', rudder, origin=rudder_hinge, projection='side')
    set_hinge(ob, (fin_hinge(FIN_ZR1) - fin_hinge(FIN_ZR0), 0.0, FIN_ZR1 - FIN_ZR0), 'rudder')
    obs.append(ob)
    obs.append(make_object('ventral_fins', with_mirror(ventral_fin()), projection='side'))
    obs.append(make_object('fin_cap', fin_cap(), 'paint_mid'))

    fairing, duct, face = intake()
    obs.append(make_object('intake', fairing))
    obs.append(make_object('intake_duct', duct, 'duct'))
    obs.append(make_object('engine_face', face, 'dark'))

    obs.append(make_object('canopy', canopy(), ['canopy', 'frame'], pick=canopy_material))
    for mat, part in cockpit_parts().items():
        obs.append(make_object('cockpit' if mat == 'cockpit' else 'cockpit_' + mat, part, mat))

    pylons = join([pylon(1.80, 7.03, 9.50, thick=0.06), pylon(3.05, 8.24, 9.66, drop=0.30, thick=0.05)])
    obs.append(make_object('pylons', with_mirror(pylons), 'paint_light'))

    outer, inner, burner, holder = nozzle()
    obs.append(make_object('nozzle', outer, 'nozzle', sharp=30.0))
    obs.append(make_object('nozzle_inner', inner, 'ceramic', sharp=30.0))
    obs.append(make_object('afterburner_duct', burner, 'burner'))
    obs.append(make_object('flame_holder', holder, 'holder'))
    obs.append(make_object('antennas', small_details(), 'paint_mid'))
    obs.append(make_object('pitot_probe', pitot_probe(), 'metal'))
    for ob in obs:
        ob.parent = root
    return root, obs


def measure(obs):
    lo, hi = Vector((1e9,) * 3), Vector((-1e9,) * 3)
    tris = 0
    for ob in obs:
        ob.data.calc_loop_triangles()
        tris += len(ob.data.loop_triangles)
        for v in ob.data.vertices:
            p = ob.location + v.co
            lo, hi = Vector(map(min, lo, p)), Vector(map(max, hi, p))
    return lo, hi, tris


# ------------------------------------------------------------------ skin
def font_triangles(text):
    """Triangulated outline of a line of text in font units (for the stencilled markings)."""
    cu = bpy.data.curves.new('text', 'FONT')
    cu.body = text
    for path in ('C:/Windows/Fonts/bahnschrift.ttf', 'C:/Windows/Fonts/arialbd.ttf'):
        if os.path.exists(path):
            try:
                cu.font = bpy.data.fonts.load(path, check_existing=True)
                break
            except Exception:
                pass
    ob = bpy.data.objects.new('text', cu)
    bpy.context.scene.collection.objects.link(ob)
    dg = bpy.context.evaluated_depsgraph_get()
    dg.update()
    ev = ob.evaluated_get(dg)
    me = ev.to_mesh()
    me.calc_loop_triangles()
    tris = np.array([[(me.vertices[i].co.x, me.vertices[i].co.y) for i in t.vertices] for t in me.loop_triangles], dtype=np.float32)
    ev.to_mesh_clear()
    bpy.data.objects.remove(ob, do_unlink=True)
    bpy.data.curves.remove(cu)
    return tris


def write_png(path, rgb, colour):
    """(H, W, 3) array in 0..1, row 0 at the bottom, as an 8-bit PNG."""
    h, w = rgb.shape[:2]
    img = bpy.data.images.new(os.path.basename(path), w, h, alpha=False)
    if not colour:
        img.colorspace_settings.name = 'Non-Color'
    px = np.ones((h, w, 4), np.float32)
    px[..., :3] = rgb
    img.pixels.foreach_set(px.ravel())
    img.filepath_raw = path
    img.file_format = 'PNG'
    img.save()
    bpy.data.images.remove(img)


def paint_skin(out_dir):
    airframe = dict(y_edge=Y_EDGE, z_top=Z_TOP, z_bot=Z_BOT, x_le=x_le, x_te=x_te, chord=chord, le_hinge=le_hinge, fl_hinge=fl_hinge,
                    fin_le=fin_le, fin_te=fin_te, fin_hinge=fin_hinge, tail_le=tail_le, tail_te=tail_te, text=font_triangles,
                    HALF=HALF, Y_SHELF=Y_SHELF, Y_LEF0=Y_LEF0, Y_FL1=Y_FL1, Z_WING=Z_WING, TAIL_Y1=TAIL_Y1,
                    FIN=(FIN_Z0, FIN_ZR0, FIN_ZR1, FIN_Z1), can_w=CAN_W, seams=fuselage()[2])
    maps = skin.paint(airframe)
    for key, colour in (('albedo', True), ('orm', False), ('normal', False)):
        SKIN_MAPS[key] = os.path.join(out_dir, f'f16c_{key}.png')
        write_png(SKIN_MAPS[key], maps.pop(key), colour)
        print('wrote', SKIN_MAPS[key], flush=True)


def main():
    argv = sys.argv[sys.argv.index('--') + 1:] if '--' in sys.argv else []
    if not argv or argv[0].startswith('--'):
        raise SystemExit('usage: blender -b --factory-startup --python make_f16.py -- <out_dir> [--no-paint]')
    out_dir = os.path.abspath(argv[0])
    os.makedirs(out_dir, exist_ok=True)
    if '--no-paint' in argv:
        for key in ('albedo', 'orm', 'normal'):
            SKIN_MAPS[key] = os.path.join(out_dir, f'f16c_{key}.png')
    else:
        paint_skin(out_dir)
    root, obs = build()
    lo, hi, tris = measure(obs)
    print(f'F-16C: {len(obs)} objects, {tris} triangles')
    print(f'  length {hi.y - lo.y:.2f} m (published {LENGTH}), span {hi.x - lo.x:.2f} m (9.45 over the launchers, ~10.0 with missiles), '
          f'height {hi.z - lo.z:.2f} m; fin tip {hi.z + Z_CG:.2f} m above the nose, belly {-(lo.z + Z_CG):.2f} m below it')
    print(f'  centre of gravity at x = {X_CG:.3f} m, z = {Z_CG:.3f} m; wing leading edge at the centre line x = {X_WING:.2f} m')
    for ob in obs:
        mats = ','.join(m.name for m in ob.data.materials)
        line = f'  object {ob.name:22s} tris {len(ob.data.loop_triangles):6d}  materials {mats}'
        if 'hinge_axis' in ob:
            p, a = ob['hinge_pivot'], ob['hinge_axis']
            line += f'  pivot(glTF) ({p[0]:+.3f}, {p[1]:+.3f}, {p[2]:+.3f})  axis(glTF) ({a[0]:+.4f}, {a[1]:+.4f}, {a[2]:+.4f})'
        print(line)
    print('  materials:', ', '.join(m.name for m in bpy.data.materials if m.users))
    path = os.path.join(out_dir, 'f16c.glb')
    bpy.ops.export_scene.gltf(filepath=path, export_format='GLB', export_yup=True, export_extras=True,
                              export_image_format='JPEG', export_jpeg_quality=90)
    print('wrote', path, os.path.getsize(path), 'bytes')


main()
