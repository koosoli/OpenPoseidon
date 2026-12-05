# OpenPoseidon F-16C skin painter (used by make_f16.py in this directory).
#
# This file is a re-implementation, written for OpenPoseidon, of f16_paint.py from SmartImposter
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
"""Procedural skin for the F-16C.

The atlas (4096 x 8192, 256 px per metre) holds four orthographic drawings of the aircraft: from
above (T), from below (B), from the left (L) and from the right (R). make_f16.py gives every face
the drawing it looks at, so all painting here happens in aircraft coordinates (x aft from the tip
of the radome, y to the right, z up, metres). Order per drawing: base scheme, markings, wear,
panel lines and fasteners. paint() returns base colour, ORM (occlusion, roughness, metal) and a
tangent-space normal map, rows bottom to top as Blender stores pixels.

Pure numpy; no file or network access.
"""
import math

import numpy as np

PX_PER_M = 256.0
ATLAS_W, ATLAS_H = 4096, 8192
X_START = -0.45                     # aircraft x of the atlas' first column
# drawing -> (first atlas row, lowest y or z it shows, number of rows)
DRAWINGS = {'T': (0, -5.125, 2624), 'B': (2624, -5.125, 2624), 'L': (5248, -1.2, 1280), 'R': (6528, -1.2, 1280)}

# scheme greys, sRGB: FS 36118 upper, 36270 nose/fin/outer, 36375 lower
GREY_DARK = np.array((0.345, 0.365, 0.385), np.float32)
GREY_MID = np.array((0.46, 0.485, 0.505), np.float32)
GREY_LIGHT = np.array((0.57, 0.595, 0.615), np.float32)
GREY_RADOME = np.array((0.43, 0.445, 0.45), np.float32)
HOT_METAL = np.array((0.37, 0.355, 0.34), np.float32)
MARKING = np.array((0.25, 0.265, 0.28), np.float32)
FORMATION_LIGHT = np.array((0.70, 0.73, 0.50), np.float32)
COCKPIT_FLOOR = np.array((0.07, 0.075, 0.08), np.float32)
# fuselage frame stations that get a circumferential seam
FRAME_STATIONS = (1.89, 2.40, 3.07, 4.29, 5.04, 5.73, 6.41, 7.02, 7.67, 8.60, 9.72, 10.63, 11.55, 12.26, 12.78, 13.12)


def uv(region, a, b):
    """Atlas texture coordinate of aircraft point (a = x, b = y for T/B or z for L/R) in a drawing."""
    row0, b_low, _ = DRAWINGS[region]
    return ((a - X_START) * PX_PER_M / ATLAS_W, (row0 + (b - b_low) * PX_PER_M) / ATLAS_H)


def smooth_edge(d, width):
    t = np.clip(0.5 + d / width, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


# ------------------------------------------------------------------ noise and raster primitives
def value_noise(shape, cell_rows, cell_cols, rng):
    """Smoothly interpolated lattice noise in 0..1 with cells of cell_rows x cell_cols pixels."""
    rows, cols = shape
    lattice = rng.random((int(rows / cell_rows) + 3, int(cols / cell_cols) + 3)).astype(np.float32)
    fr = np.arange(rows, dtype=np.float32) / cell_rows
    fc = np.arange(cols, dtype=np.float32) / cell_cols
    ir, ic = fr.astype(np.int32), fc.astype(np.int32)
    tr, tc = fr - ir, fc - ic
    tr = (tr * tr * (3 - 2 * tr))[:, None]
    tc = (tc * tc * (3 - 2 * tc))[None, :]
    lo, hi = lattice[ir], lattice[ir + 1]
    top = lo[:, ic] * (1 - tc) + lo[:, ic + 1] * tc
    bottom = hi[:, ic] * (1 - tc) + hi[:, ic + 1] * tc
    return top * (1 - tr) + bottom * tr


def fractal_noise(shape, cell, rng, octaves=4):
    acc = np.zeros(shape, np.float32)
    weight, weights = 1.0, 0.0
    for _ in range(octaves):
        acc += weight * value_noise(shape, cell, cell, rng)
        weights += weight
        weight *= 0.5
        cell = max(cell / 2.0, 1.5)
    return acc / weights


def box_blur(img, radius):
    out = img
    for axis in (0, 1):
        acc = np.zeros_like(out)
        for k in range(-radius, radius + 1):
            acc += np.roll(out, k, axis=axis)
        out = acc / (2 * radius + 1)
    return out


def draw_polyline(mask, pts, width=1.6, value=1.0):
    """Anti-aliased polyline into mask; pts are (column, row) pixel positions."""
    rows, cols = mask.shape
    hw = 0.5 * width
    for (c0, r0), (c1, r1) in zip(pts[:-1], pts[1:]):
        pieces = int(math.hypot(c1 - c0, r1 - r0) / 200.0) + 1     # keep the bounding boxes small
        for i in range(pieces):
            a0, b0 = c0 + (c1 - c0) * i / pieces, r0 + (r1 - r0) * i / pieces
            a1, b1 = c0 + (c1 - c0) * (i + 1) / pieces, r0 + (r1 - r0) * (i + 1) / pieces
            ca = max(int(math.floor(min(a0, a1) - hw - 1)), 0)
            cb = min(int(math.ceil(max(a0, a1) + hw + 2)), cols)
            ra = max(int(math.floor(min(b0, b1) - hw - 1)), 0)
            rb = min(int(math.ceil(max(b0, b1) + hw + 2)), rows)
            if ca >= cb or ra >= rb:
                continue
            cc = np.arange(ca, cb, dtype=np.float32)[None, :]
            rr = np.arange(ra, rb, dtype=np.float32)[:, None]
            dx, dy = a1 - a0, b1 - b0
            len2 = dx * dx + dy * dy
            t = np.clip(((cc - a0) * dx + (rr - b0) * dy) / len2, 0.0, 1.0) if len2 > 1e-9 else 0.0
            dist = np.hypot(cc - (a0 + t * dx), rr - (b0 + t * dy))
            window = mask[ra:rb, ca:cb]
            np.maximum(window, value * np.clip(hw + 0.5 - dist, 0.0, 1.0), out=window)


def draw_dots(mask, pts, spacing):
    """Fastener heads at a fixed pixel spacing along a polyline."""
    rows, cols = mask.shape
    col_list, row_list, carry = [], [], 0.0
    for (c0, r0), (c1, r1) in zip(pts[:-1], pts[1:]):
        seg = math.hypot(c1 - c0, r1 - r0)
        if seg < 1e-6:
            continue
        t = np.arange(carry, seg, spacing)
        carry = (t[-1] + spacing - seg) if len(t) else carry - seg
        col_list.append(c0 + (c1 - c0) * t / seg)
        row_list.append(r0 + (r1 - r0) * t / seg)
    if not col_list:
        return
    ci = np.rint(np.concatenate(col_list)).astype(np.int64)
    ri = np.rint(np.concatenate(row_list)).astype(np.int64)
    keep = (ci >= 1) & (ci < cols - 1) & (ri >= 1) & (ri < rows - 1)
    ci, ri = ci[keep], ri[keep]
    mask[ri, ci] = 1.0
    for dr, dc in ((0, 1), (0, -1), (1, 0), (-1, 0)):
        np.maximum.at(mask, (ri + dr, ci + dc), 0.3)


def fill_polygon(mask, poly, value=1.0, supersample=3):
    """Even-odd polygon fill with supersampled coverage; poly in pixels."""
    poly = np.asarray(poly, np.float32)
    rows, cols = mask.shape
    ca = max(int(math.floor(poly[:, 0].min())) - 1, 0)
    cb = min(int(math.ceil(poly[:, 0].max())) + 2, cols)
    ra = max(int(math.floor(poly[:, 1].min())) - 1, 0)
    rb = min(int(math.ceil(poly[:, 1].max())) + 2, rows)
    if ca >= cb or ra >= rb:
        return
    ss = supersample
    cc = (np.arange((cb - ca) * ss, dtype=np.float32) + 0.5) / ss + ca - 0.5
    rr = (np.arange((rb - ra) * ss, dtype=np.float32) + 0.5) / ss + ra - 0.5
    inside = np.zeros((len(rr), len(cc)), bool)
    for (xa, ya), (xb, yb) in zip(poly, np.roll(poly, -1, axis=0)):
        if ya == yb:
            continue
        crosses = (ya > rr) != (yb > rr)
        x_at = xa + (rr - ya) * (xb - xa) / (yb - ya)
        inside ^= crosses[:, None] & (cc[None, :] < x_at[:, None])
    coverage = inside.reshape(rb - ra, ss, cb - ca, ss).mean(axis=(1, 3)).astype(np.float32)
    window = mask[ra:rb, ca:cb]
    np.maximum(window, value * coverage, out=window)


class Drawing:
    """One of the four views: views into the shared atlas arrays plus helpers in aircraft metres."""

    def __init__(self, region, albedo, rough, metal, height):
        self.region = region
        self.row0, self.b0, self.n = DRAWINGS[region]
        rows = slice(self.row0, self.row0 + self.n)
        self.alb, self.rough, self.metal, self.height = albedo[rows], rough[rows], metal[rows], height[rows]
        self.x = (X_START + (np.arange(ATLAS_W, dtype=np.float32) + 0.5) / PX_PER_M)[None, :]
        self.b = (self.b0 + (np.arange(self.n, dtype=np.float32) + 0.5) / PX_PER_M)[:, None]
        self.shape = (self.n, ATLAS_W)
        self.lines = np.zeros(self.shape, np.float32)
        self.rivets = np.zeros(self.shape, np.float32)
        self.plan = region in 'TB'
        self.panels = []

    def to_px(self, pts):
        return [((a - X_START) * PX_PER_M - 0.5, (b - self.b0) * PX_PER_M - 0.5) for a, b in pts]

    def line(self, pts, width=1.5, value=1.0):
        draw_polyline(self.lines, self.to_px(pts), width, value)

    def rivet(self, pts, spacing=0.05):
        draw_dots(self.rivets, self.to_px(pts), spacing * PX_PER_M)

    def panel(self, a0, b0, a1, b1, r=0.05, width=1.4, rivets=True):
        """Access panel: rounded outline and a fastener row 28 mm inside it."""
        a0, a1, b0, b1 = min(a0, a1), max(a0, a1), min(b0, b1), max(b0, b1)
        self.panels.append((a0, b0, a1, b1))
        for inset, outline in ((0.0, True), (0.028, False)):
            rr = max(r - inset, 0.005)
            pts = []
            for ca, cb, start in ((a1 - r, b1 - r, 0), (a0 + r, b1 - r, 90), (a0 + r, b0 + r, 180), (a1 - r, b0 + r, 270)):
                for t in np.linspace(math.radians(start), math.radians(start + 90), 5):
                    pts.append((ca + rr * math.cos(t), cb + rr * math.sin(t)))
            pts.append(pts[0])
            if outline:
                self.line(pts, width)
            elif rivets:
                self.rivet(pts, 0.04)

    def mask(self):
        return np.zeros(self.shape, np.float32)

    def polygon(self, m, pts, value=1.0):
        fill_polygon(m, self.to_px(pts), value)

    def tint(self, m, colour, alpha=1.0):
        a = (m * alpha)[..., None]
        self.alb *= 1.0 - a
        self.alb += a * np.asarray(colour, np.float32)

    def text(self, m, tris, ca, cb, height, mirrored=False):
        """Font triangles centred on (ca, cb), scaled so the glyphs are `height` metres tall."""
        flat = tris.reshape(-1, 2)
        lo, hi = flat.min(axis=0), flat.max(axis=0)
        scale = height / (hi[1] - lo[1])
        mid = 0.5 * (lo + hi)
        sx = -1.0 if mirrored else 1.0
        for tri in tris:
            self.polygon(m, [(ca + sx * (p[0] - mid[0]) * scale, cb + (p[1] - mid[1]) * scale) for p in tri])


# ------------------------------------------------------------------ base scheme
def paint_scheme(D, G, rng):
    x, b = D.x, D.b
    spray = 0.035 * (fractal_noise(D.shape, 90, rng, 2) - 0.5)          # freehand demarcation
    col = np.empty(D.shape + (3,), np.float32)
    col[:] = GREY_MID
    if D.region == 'T':
        ab = np.abs(b)
        y_dark = np.where(x < 10.7, np.clip(1.9 + 0.25 * (x - 7.0), 1.7, 2.6), 1.12)
        dark = smooth_edge(x - (2.1 + 2.3 * ab) + spray, 0.10) * smooth_edge(y_dark - ab + spray, 0.12) * smooth_edge(12.9 - x + spray, 0.10)
        col += dark[..., None] * (GREY_DARK - GREY_MID)
    elif D.region == 'B':
        light = smooth_edge(x - 4.25, 0.05) * np.ones_like(np.abs(b))
        col += light[..., None] * (GREY_LIGHT - GREY_MID)
    else:
        # side demarcation, matching the top drawing along the shoulder
        z_line = np.where(x < 3.13, 0.62 + (3.13 - x) * 2.0, np.where(x < 3.7, 0.62 + (x - 3.13) * (0.18 - 0.62) / 0.57, 0.18))
        on_fin = smooth_edge(b - 1.06, 0.02) * smooth_edge(x - 9.0, 0.05)
        dark = smooth_edge(b - z_line + spray, 0.08) * smooth_edge(12.9 - x + spray, 0.10) * (1.0 - on_fin)
        light = (1.0 - smooth_edge(b - 0.18 + spray, 0.08)) * smooth_edge(x - 4.25, 0.05)
        col += dark[..., None] * (GREY_DARK - GREY_MID) + light[..., None] * (GREY_LIGHT - GREY_MID)
    radome = (x < 1.89).astype(np.float32) * np.ones_like(b)
    col += radome[..., None] * (GREY_RADOME - col)
    D.alb[:] = col
    D.rough[:] = 0.56 - 0.06 * radome
    # bare metal: the pitot boom's foot, and the aft end round the nozzle
    boom = (x < 0.24).astype(np.float32) * np.ones_like(b)
    D.alb += boom[..., None] * (np.array((0.52, 0.53, 0.54), np.float32) - D.alb)
    if D.plan:
        bare = smooth_edge(x - 12.78, 0.006) * smooth_edge(0.70 - np.abs(b), 0.01)
    else:
        bare = smooth_edge(x - 12.78, 0.006) * (1.0 - smooth_edge(0.075 - np.abs(b - 0.22), 0.01)) * (b < 1.0) * (b > -0.5)
    heat = value_noise(D.shape, 30, 110, rng)
    rings = 0.5 + 0.5 * np.sin((x - 12.78) * 21.0 + 3.0 * heat)          # heat tint, straw to blue
    metal_col = HOT_METAL[None, None, :] * (0.85 + 0.25 * heat[..., None]) + np.array((0.02, 0.0, -0.03), np.float32) * (rings[..., None] - 0.5) * 2.0
    D.alb += bare[..., None] * (metal_col - D.alb)
    D.metal[:] = np.maximum(0.92 * bare, 0.85 * boom)
    D.rough += np.maximum(bare, boom) * (0.40 - D.rough)
    if D.region == 'T':                                                   # cockpit floor seen through the glass
        cw = np.interp(x, G['can_w'].x, G['can_w'].v, left=0.0, right=0.0)
        floor = smooth_edge(cw - 0.035 - np.abs(b), 0.01) * (x > 2.5) * (x < 5.95)
        D.alb += floor[..., None] * (COCKPIT_FLOOR - D.alb)
        D.rough += floor * (0.85 - D.rough)


# ------------------------------------------------------------------ panel lines and fasteners
def wing_and_tail_lines(D, G):
    half, y_shelf, y_lef, y_fl = G['HALF'], G['Y_SHELF'], G['Y_LEF0'], G['Y_FL1']
    lef_h, fl_h, xle, xte = G['le_hinge'], G['fl_hinge'], G['x_le'], G['x_te']
    for s in (-1.0, 1.0):
        D.line([(lef_h(y), s * y) for y in (y_lef, half)], 2.2)
        D.line([(fl_h(y), s * y) for y in (y_shelf, y_fl)], 2.2)
        D.line([(fl_h(y), s * y) for y in (y_fl, half - 0.03)], 1.3)
        D.line([(fl_h(y_fl), s * y_fl), (xte(y_fl), s * y_fl)], 2.2)
        D.line([(xle(y_lef) - 0.1, s * y_lef), (lef_h(y_lef), s * y_lef)], 2.0)
        D.line([(7.0, s * y_shelf), (13.9, s * y_shelf)], 1.5)
        for y in (1.75, 2.3, 2.85, 3.4, 3.95):                           # wing ribs
            D.line([(lef_h(y), s * y), (fl_h(y), s * y)], 1.2)
            for o in (-0.03, 0.03):
                D.rivet([(lef_h(y + o) + 0.03, s * (y + o)), (fl_h(y + o) - 0.03, s * (y + o))])
        D.line([(xle(4.47), s * 4.47), (xte(4.47), s * 4.47)], 1.3)
        for f in (0.04, 0.2, 0.36, 0.52, 0.68, 0.84, 0.96):              # spars
            D.rivet([(lef_h(y) + f * (fl_h(y) - lef_h(y)), s * y) for y in (1.42, 4.45)])
        for f in (0.35, 0.75):
            D.rivet([(xle(y) + f * (lef_h(y) - xle(y)), s * y) for y in (y_lef + 0.04, half - 0.04)])
        D.rivet([(fl_h(y) + 0.5 * (xte(y) - fl_h(y)), s * y) for y in (y_shelf + 0.04, y_fl - 0.04)])
        # stabilator
        t_le, t_te, t_y1 = G['tail_le'], G['tail_te'], G['TAIL_Y1']
        D.line([(t_le(y) + 0.14, s * y) for y in (y_shelf, t_y1)], 1.3)
        for y in (1.32, 2.0, 2.70):
            D.line([(t_le(y) + (0.14 if y < 2.6 else 0.0), s * y), (t_te(y), s * y)], 1.2)
        for f in (0.3, 0.5, 0.7, 0.9):
            D.rivet([(t_le(y) + 0.14 + f * (t_te(y) - t_le(y) - 0.14), s * y) for y in (y_shelf + 0.04, 2.66)])


def panel_layout(D, G):
    y_edge, z_top, z_bot = G['y_edge'], G['z_top'], G['z_bot']
    for xf in FRAME_STATIONS:
        w = 2.4 if xf in (1.89, 12.78) else 1.4
        if D.plan:
            yb = min(float(y_edge(xf)), G['Y_SHELF'] if xf > 6.8 else 9.0)
            D.line([(xf, -yb), (xf, yb)], w)
            D.rivet([(xf + 0.03, -yb), (xf + 0.03, yb)])
        else:
            D.line([(xf, float(z_bot(xf))), (xf, float(z_top(xf)))], w)
            D.rivet([(xf + 0.03, float(z_bot(xf))), (xf + 0.03, float(z_top(xf)))])
    for f in (-0.45, 0.0, 0.45):                                          # radome lightning strips
        xs = np.linspace(0.30, 1.6, 12)
        if D.plan:
            D.line([(xx, f * float(y_edge(xx))) for xx in xs], 1.3, 0.55)
        else:
            D.line([(xx, 0.5 * (float(z_top(xx)) + float(z_bot(xx))) + f * 0.5 * (float(z_top(xx)) - float(z_bot(xx)))) for xx in xs], 1.3, 0.55)
    # projection seams of the fuselage get a panel line, so they read as joints
    top = ([p for p in G['seams']['top'] if 0.4 < p[0] < 5.70], [p for p in G['seams']['top'] if 10.66 < p[0] < 12.74])
    bottom = ([p for p in G['seams']['bottom'] if 0.4 < p[0] < 4.25], [p for p in G['seams']['bottom'] if 6.65 < p[0] < 12.74])
    runs = top if D.region == 'T' else bottom if D.region == 'B' else top + bottom
    for run in runs:
        for sgn in ((-1.0, 1.0) if D.plan else (1.0,)):
            D.line([(p[0], sgn * p[1]) if D.plan else (p[0], p[2]) for p in run], 1.4)
    if D.plan:
        wing_and_tail_lines(D, G)
    if D.region == 'T':
        for s in (-1.0, 1.0):
            D.line([(6.0, s * 0.17), (11.0, s * 0.17)], 1.3)
            D.line([(6.0, s * 0.46), (7.67, s * 0.46)], 1.3)
            D.line([(11.55, s * 0.79), (12.78, s * 0.79)], 1.3)
            for i in range(5):
                for ya, yb in ((0.22, 0.48), (0.52, 0.78)):
                    D.panel(7.75 + 0.385 * i, s * ya, 7.75 + 0.385 * i + 0.34, s * yb)
            for j in range(2):
                for ya, yb in ((0.21, 0.40), (0.44, 0.62), (0.66, 0.80)):
                    D.panel(9.80 + 0.84 * j, s * ya, 9.80 + 0.84 * j + 0.78, s * yb)
            D.panel(5.78, s * 0.56, 6.38, s * 0.95, 0.06)
            D.panel(6.47, s * 0.20, 6.98, s * 0.70, 0.05)
            D.panel(12.95, s * 0.70, 13.88, s * 1.03, 0.01, 2.0, rivets=False)
            D.line([(12.95, s * 0.86), (13.88, s * 0.86)], 1.2)
        D.panel(1.95, -0.20, 2.38, 0.20)
        D.line([(7.72, -0.10), (8.40, -0.07), (8.40, 0.07), (7.72, 0.10), (7.72, -0.10)], 1.5)
        D.panel(7.80, -0.035, 8.20, 0.035, 0.02, rivets=False)
    elif D.region == 'B':
        D.panel(4.95, -0.14, 6.05, 0.14, 0.04, 2.0)
        D.line([(4.95, 0.0), (6.05, 0.0)], 1.5)
        D.panel(1.95, -0.25, 2.9, 0.25)
        D.line([(9.72, 0.0), (12.78, 0.0)], 1.3)
        for s in (-1.0, 1.0):
            D.panel(7.30, s * 0.12, 9.00, s * 0.55, 0.06, 2.0)
            D.line([(8.2, s * 0.12), (8.2, s * 0.55)], 1.3)
            D.line([(7.3, s * 0.10), (9.72, s * 0.10)], 1.2)
            D.line([(9.72, s * 0.36), (12.78, s * 0.36)], 1.3)
            D.line([(4.4, s * 0.30), (7.3, s * 0.30)], 1.2)
            D.panel(9.85, s * 0.40, 10.6, s * 0.55)
            D.panel(6.3, s * 0.34, 7.1, s * 0.55)
            for yp, xa, xb in ((1.80, 7.1, 9.5), (3.05, 8.3, 9.66)):     # pylon footprints
                D.panel(xa, s * yp - 0.045, xb, s * yp + 0.045, 0.03, rivets=False)
            D.panel(12.95, s * 0.70, 13.88, s * 1.03, 0.01, 2.0, rivets=False)
    else:
        D.panel(1.98, -0.04, 2.36, 0.42)
        D.panel(2.50, 0.38, 3.02, 0.63, 0.05)
        D.panel(3.12, 0.40, 4.22, 0.70, 0.06)
        D.line([(6.41, 0.62), (12.26, 0.62)], 1.3)
        D.line([(7.67, 0.82), (9.72, 0.82)], 1.2)
        D.line([(4.45, -0.33), (7.30, -0.33)], 1.3)
        D.line([(5.5, -0.04), (7.3, -0.04)], 1.2)
        D.panel(7.30, -0.46, 8.98, -0.10, 0.06, 1.8)
        D.line([(9.72, -0.12), (12.78, -0.12)], 1.3)
        D.panel(10.75, -0.36, 11.45, -0.16)
        D.panel(9.85, 0.34, 10.55, 0.56)
        # fin and rudder
        z0, zr0, zr1, z1 = G['FIN']
        f_le, f_te, f_h = G['fin_le'], G['fin_te'], G['fin_hinge']
        D.line([(f_le(z) + 0.12, z) for z in (z0, 3.41)], 1.3)
        D.line([(f_h(z), z) for z in (zr0, zr1)], 2.2)
        for z in (zr0, zr1):
            D.line([(f_h(z), z), (f_te(z), z)], 2.2)
        for z in (1.95, 2.45, 2.95):
            D.line([(f_le(z) + 0.12, z), (f_h(z), z)], 1.2)
            D.rivet([(f_le(z) + 0.15, z + 0.03), (f_h(z) - 0.03, z + 0.03)])
        D.line([(f_le(3.41), 3.41), (f_te(3.41), 3.41)], 1.5)
        D.line([(11.11, z0), (13.66, z0)], 1.5)
        D.line([(9.2, 1.04), (13.6, 1.04)], 1.3)
        for xv in (11.6, 12.4, 13.2):
            D.line([(xv, 1.04), (xv, z0)], 1.2)
        for off in (0.45, 0.80, 1.15):
            z_end = min(3.38, z0 + (12.83 - 11.11 - off - 0.08) / (1.134 - 0.684))
            if z_end > zr0 + 0.2:
                D.rivet([(f_le(z) + off, z) for z in (zr0, z_end)])
        D.rivet([(f_h(z) + 0.5 * (f_te(z) - f_h(z)), z) for z in (zr0 + 0.04, zr1 - 0.04)])


def bake_panel_layout(D, rng):
    # every access panel was refinished on its own: a slightly different shade
    for a0, b0, a1, b1 in D.panels:
        ca, cb = int((a0 - X_START) * PX_PER_M) + 1, int((a1 - X_START) * PX_PER_M)
        ra, rb = int((b0 - D.b0) * PX_PER_M) + 1, int((b1 - D.b0) * PX_PER_M)
        if 0 <= ra < rb <= D.n and ca < cb:
            D.alb[ra:rb, ca:cb] *= 1.0 + rng.uniform(-0.05, 0.035)
            D.rough[ra:rb, ca:cb] += rng.uniform(-0.04, 0.04)
    halo = np.clip(box_blur(D.lines, 6) * 3.0, 0.0, 1.0)
    # chipped paint along the panel edges, primer showing through
    chips = np.clip(value_noise(D.shape, 2.2, 3.5, rng) * value_noise(D.shape, 30, 60, rng) * 3.0 - 1.25, 0.0, 1.0) * halo * (1.0 - D.metal)
    D.tint(chips, (0.60, 0.62, 0.56), 0.55)
    D.alb *= ((1.0 - 0.55 * D.lines) * (1.0 - 0.22 * D.rivets) * (1.0 - 0.15 * halo))[..., None]
    D.rough += 0.15 * D.lines + 0.05 * halo
    D.height -= D.lines + 0.5 * D.rivets


# ------------------------------------------------------------------ markings
def roundel(D, m, ca, cb, r, up, squash=1.0):
    """Low-visibility star-and-bar: disc and bars filled, star left unpainted."""
    ua, ub = up
    ra, rb = ub, -ua
    at = lambda u, v: (ca + u * ra + v * squash * ua, cb + u * rb + v * squash * ub)
    shape = D.mask()
    D.polygon(shape, [at(r * math.cos(t), r * math.sin(t)) for t in np.linspace(0, 2 * math.pi, 48, endpoint=False)])
    for s in (-1.0, 1.0):
        D.polygon(shape, [at(s * 0.97 * r, 0.309 * r), at(s * 2.0 * r, 0.309 * r), at(s * 2.0 * r, -0.191 * r), at(s * 0.97 * r, -0.191 * r)])
    star = D.mask()
    pts = []
    for k in range(10):
        rad = r if k % 2 == 0 else 0.382 * r
        pts.append(at(rad * math.sin(math.radians(36 * k)), rad * math.cos(math.radians(36 * k))))
    D.polygon(star, pts)
    np.maximum(m, shape * (1.0 - star), out=m)


def paint_markings(D, G, rng):
    m, lights = D.mask(), D.mask()
    if D.region == 'T':
        roundel(D, m, 9.15, -3.0, 0.31, (-1.0, 0.0))
        for s in (-1.0, 1.0):                                             # on the 45-degree shoulder
            roundel(D, m, 11.2, s * 0.40, 0.16, (0.0, -s), 0.77)
    elif D.region == 'B':
        roundel(D, m, 9.2, 2.42, 0.24, (-1.0, 0.0))
    if D.plan:
        for s in (-1.0, 1.0):
            D.polygon(lights, [(9.75, s * 4.38), (10.35, s * 4.38), (10.35, s * 4.43), (9.75, s * 4.43)])
    else:
        mirrored = D.region == 'R'
        glyphs = G['text']
        D.text(m, glyphs('SI'), 13.02, 2.50, 0.46, mirrored)
        D.text(m, glyphs('AF 26'), 12.36, 2.13, 0.10, mirrored)
        D.text(m, glyphs('016'), 12.42, 1.88, 0.25, mirrored)
        # ejection-seat warning triangle, rescue arrow, intake stencils
        D.polygon(m, [(3.30, 0.72), (3.44, 0.72), (3.37, 0.60)], 0.9)
        D.polygon(m, [(3.62, 0.70), (3.86, 0.70), (3.86, 0.73), (3.94, 0.675), (3.86, 0.62), (3.86, 0.65), (3.62, 0.65)], 0.8)
        for z in (-0.50, -0.14):
            D.polygon(m, [(4.50, z), (4.80, z), (4.80, z + 0.02), (4.50, z + 0.02)], 0.8)
        D.polygon(lights, [(2.02, 0.385), (2.62, 0.385), (2.62, 0.43), (2.02, 0.43)])
        D.polygon(lights, [(11.75, 0.50), (12.35, 0.50), (12.35, 0.545), (11.75, 0.545)])
        f_le = G['fin_le']
        D.polygon(lights, [(f_le(2.50) + 0.16, 2.50), (f_le(2.50) + 0.22, 2.50), (f_le(2.98) + 0.22, 2.98), (f_le(2.98) + 0.16, 2.98)])
        # fin cap and the squadron band
        band, rim, cap = D.mask(), D.mask(), D.mask()
        f_le, f_te = G['fin_le'], G['fin_te']
        D.polygon(cap, [(f_le(3.41), 3.41), (f_te(3.41), 3.41), (f_te(3.60), 3.60), (f_le(3.60), 3.60)])
        D.tint(cap, (0.52, 0.53, 0.525), 0.85)
        D.polygon(band, [(f_le(3.12), 3.12), (f_te(3.12), 3.12), (f_te(3.30), 3.30), (f_le(3.30), 3.30)])
        for z in (3.12, 3.30):
            D.polygon(rim, [(f_le(z), z - 0.012), (f_te(z), z - 0.012), (f_te(z), z + 0.012), (f_le(z), z + 0.012)])
        D.tint(band, (0.13, 0.19, 0.36), 0.92)
        D.tint(rim, (0.72, 0.73, 0.72), 0.9)
        nav = D.mask()
        D.polygon(nav, [(4.95 + 0.04 * math.cos(t), -0.30 + 0.03 * math.sin(t)) for t in np.linspace(0, 2 * math.pi, 16, endpoint=False)])
        D.tint(nav, (0.10, 0.55, 0.25) if mirrored else (0.65, 0.08, 0.06), 1.0)
        D.rough -= 0.3 * nav
    # servicing stencils: short rows of dashes
    stencil = D.mask()
    for _ in range(70):
        a = rng.uniform(2.0, 12.5)
        b = rng.uniform(-0.9, 0.9) if D.plan else rng.uniform(-0.55, 0.95)
        for row in range(int(rng.integers(1, 4))):
            c = a
            for _ in range(int(rng.integers(2, 6))):
                wd = rng.uniform(0.02, 0.07)
                draw_polyline(stencil, D.to_px([(c, b - 0.022 * row), (c + wd, b - 0.022 * row)]), 1.3, 0.75)
                c += wd + 0.015
    lum = D.alb.mean(axis=-1)
    D.tint(stencil, MARKING, 0.55)
    D.tint(m * (lum > 0.46), MARKING, 0.9)
    D.tint(m * (lum <= 0.46), GREY_MID, 0.75)
    D.tint(lights, FORMATION_LIGHT, 0.95)
    D.rough -= 0.2 * lights


# ------------------------------------------------------------------ wear
def weathering(D, G, rng):
    x, b = D.x, D.b
    broad = 0.6 * G['along'][None, :] + 0.4 * fractal_noise(D.shape, 320, rng, 4)
    grain = value_noise(D.shape, 2.5, 2.5, rng)
    streaks = np.clip(value_noise(D.shape, 6, 420, rng) * value_noise(D.shape, 24, 700, rng) * 3.2 - 0.95, 0.0, 1.0)
    dirt = np.clip(fractal_noise(D.shape, 150, rng, 3) * 2.2 - 0.75, 0.0, 1.0)
    painted = 1.0 - D.metal
    shade = 1.0 + painted * (0.13 * (broad - 0.5) + 0.035 * (grain - 0.5))
    for _ in range(28):                                                   # touched-up rectangles
        a0, w = rng.uniform(1.0, 13.3), rng.uniform(0.15, 0.7)
        if D.plan:
            b0, h = rng.uniform(-4.4, 4.4), rng.uniform(0.12, 0.6)
        else:
            b0, h = rng.uniform(-0.6, 3.2), rng.uniform(0.1, 0.4)
        ca, cb = int((a0 - X_START) * PX_PER_M), int((a0 + w - X_START) * PX_PER_M)
        ra, rb = int((b0 - D.b0) * PX_PER_M), int((b0 + h - D.b0) * PX_PER_M)
        if 0 <= ra < rb <= D.n:
            shade[ra:rb, ca:cb] *= 1.0 + rng.uniform(-0.045, 0.04)
    D.alb *= shade[..., None]
    grime = np.array((0.55, 0.55, 0.55), np.float32)
    D.alb *= 1.0 - (0.16 * (0.6 * streaks + 0.5 * dirt) * painted)[..., None] * (1.0 - grime)
    if D.region == 'B':                                                   # oily belly centre
        oil = smooth_edge(0.42 - np.abs(b), 0.3) * smooth_edge(x - 5.0, 1.0) * (0.35 + 0.4 * streaks + 0.4 * dirt) * painted
        D.alb *= 1.0 - 0.30 * oil[..., None] * np.array((0.85, 0.95, 1.1), np.float32)
        D.rough -= 0.12 * oil
    if D.region == 'T':                                                   # boot scuffs on strakes and wing roots
        walkway = smooth_edge(np.abs(b) - 0.55, 0.2) * smooth_edge(1.55 - np.abs(b), 0.3) * smooth_edge(x - 4.4, 0.6) * smooth_edge(9.6 - x, 0.8)
        scuff = np.clip(fractal_noise(D.shape, 40, rng, 3) * 2.4 - 0.9, 0.0, 1.0) * walkway * painted
        D.alb *= 1.0 - 0.11 * scuff[..., None]
        D.rough += 0.08 * scuff
    if D.region == 'L':                                                   # M61 gun port and its soot
        port = D.mask()
        D.polygon(port, [(4.86 + 0.20 * math.cos(t), 0.455 + 0.045 * math.sin(t)) for t in np.linspace(0, 2 * math.pi, 28, endpoint=False)])
        soot = np.exp(-(np.clip(x - 4.9, 0.0, None) / 1.1) ** 2 - ((b - 0.47 - 0.02 * (x - 4.9)) / 0.075) ** 2) * (x > 4.75)
        D.alb *= 1.0 - (0.45 * soot * (0.6 + 0.4 * streaks))[..., None]
        D.tint(port, (0.03, 0.03, 0.03), 1.0)
        D.height -= 2.0 * port
    if D.region != 'T':                                                   # fluid leaks blown aft
        for _ in range(9):
            a0 = rng.uniform(4.8, 12.3)
            b0 = rng.uniform(-0.45, 0.45) if D.plan else rng.uniform(-0.40, 0.10)
            length = rng.uniform(0.4, 1.4)
            wide = rng.uniform(0.010, 0.025)
            strength = rng.uniform(0.08, 0.20)
            ca, cb = int((a0 - X_START) * PX_PER_M), int((a0 + 3.0 * length - X_START) * PX_PER_M)
            ra = max(int((b0 - 4 * wide - D.b0) * PX_PER_M), 0)
            rb = min(int((b0 + 4 * wide - D.b0) * PX_PER_M), D.n)
            dx, db = x[:, ca:cb] - a0, b[ra:rb] - b0
            smear = np.exp(-(db / (wide * (1.0 + 0.8 * dx / length))) ** 2) * np.exp(-dx / length) * np.clip(dx / 0.03, 0.0, 1.0)
            smear = smear * strength * painted[ra:rb, ca:cb]
            D.alb[ra:rb, ca:cb] *= 1.0 - smear[..., None] * np.array((0.85, 0.95, 1.1), np.float32)
            D.rough[ra:rb, ca:cb] -= 0.25 * smear
    # heat-darkened paint ahead of the bare metal, eroded leading edges
    hot = smooth_edge(x - 12.1, 0.7) * painted * (np.abs(b) < 0.8 if D.plan else b < 1.0)
    D.alb *= 1.0 - 0.14 * hot[..., None]
    if D.plan:
        erosion = D.mask()
        for s in (-1.0, 1.0):
            draw_polyline(erosion, D.to_px([(G['x_le'](y) + 0.012, s * y) for y in (G['Y_LEF0'], G['HALF'])]), 5.0)
            draw_polyline(erosion, D.to_px([(G['tail_le'](y) + 0.012, s * y) for y in (G['Y_SHELF'], G['TAIL_Y1'])]), 4.0)
        erosion *= 0.35 + 0.65 * value_noise(D.shape, 3, 30, rng)
        D.tint(erosion, (0.66, 0.67, 0.67), 0.45)
        D.rough -= 0.1 * erosion
    D.rough += painted * (0.10 * (broad - 0.5) + 0.10 * streaks + 0.08 * dirt)


def paint(G):
    """G: the airframe description from make_f16.py. Returns dict(albedo, orm, normal), (H, W, 3) in 0..1."""
    rng = np.random.default_rng(16)
    G = dict(G, along=fractal_noise((1, ATLAS_W), 320, rng, 4)[0])
    albedo = np.empty((ATLAS_H, ATLAS_W, 3), np.float32)
    albedo[:] = GREY_MID
    rough = np.full((ATLAS_H, ATLAS_W), 0.55, np.float32)
    metal = np.zeros((ATLAS_H, ATLAS_W), np.float32)
    height = np.zeros((ATLAS_H, ATLAS_W), np.float32)
    for region in 'TBLR':
        D = Drawing(region, albedo, rough, metal, height)
        paint_scheme(D, G, rng)
        paint_markings(D, G, rng)
        weathering(D, G, rng)
        panel_layout(D, G)
        bake_panel_layout(D, rng)
        print('painted drawing', region, flush=True)
    gx = 0.5 * (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1))
    gy = 0.5 * (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0))
    normal = np.stack([-gx * 1.4, -gy * 1.4, np.ones_like(gx)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True)
    orm = np.stack([np.ones_like(rough), np.clip(rough, 0.05, 1.0), np.clip(metal, 0.0, 1.0)], axis=-1)
    return dict(albedo=np.clip(albedo, 0.0, 1.0), orm=orm, normal=normal * 0.5 + 0.5)
