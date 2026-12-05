"""The tanks pack (@OP_Tanks): a better looking model in a retail tank's place, the retail model's every other level kept.

Build-time only. Reads the retail model (data3d\\<tank>.p3d, ODOL) with PoseidonFormats and writes an MLOD in which the
retail levels the engine uses for anything but drawing -- geometry and its mass, fire geometry, memory points, land
contact, hit points, the crew's interior views -- are copied exactly, and the visual levels are the new model's,
carrying the retail model's named parts (turret, gun, wheels, tracks, hatches, proxies) so the retail config animates
it (owner, 2026-10-31: "i would like to test to replace a stock tank or plane").

  python generate_tank.py --retail <t72.p3d> --dll <PoseidonFormats.dll> --out <dir> [--source <tanks source dir>]

Without --source the visual levels are the retail ones too: an exact copy, the check that the copying is faithful.

Coordinates: PoseidonFormats reports a model's points in the file's frame (the engine's mirrored on x and z: Ship's
flag frame, measured 2026-10-31) and its faces wound outward, for ODOL and MLOD alike; an MLOD stores the points as
they are and the faces wound inward; normals read inward and are written so (generate_battleship.lod_bytes). Written outward, the copied
T-72 was drawn inside out -- only its far walls, a flat slab on the grass.
"""

import argparse
import ctypes as C
import json
import os
import struct
import sys
from pathlib import Path

import numpy as np

PREFIX = "op_tanks"
TANKS = {
    # the retail vehicle class and model it replaces
    # (the V-46 diesel is a notorious smoker: owner, 2026-10-31, "a tank like that creates a lot of smoke just by driving")
    "t72": dict(cls="T72", retail="t72", name="T-72", smoke=4, base="RussianTank",
                crew_out="t72", hatch="t72", barrel_behind=-0.46, barrel_paint=("t72_4", (0.04, 0.26), (0.05, 0.55)),
                climb=0.85, out_gun_elev=13, row_above=0.16, climb_note="the T-72's vertical step"),
    # The US side's (owner, 2026-11-01: "redo one of the most used tanks from the us side ... the one that in conquest
    # mode the us army gets at start": Conquest's Armour squads). Its textures are a saturated green, the paint's
    # detail in the green channel alone (owner: "it looks a bit too saturated"): regraded to olive drab (paint), its
    # track's tile lifted from black to dark steel. Its barrel keeps its own texture (the model paints it).
    "m60": dict(cls="M60", retail="m60", name="M60", smoke=2, base="Tank",
                crew_out="m60", hatch="m60", barrel_behind=-0.95, barrel_paint=("m60_1", (0.47, 0.55), (0.03, 0.15)),
                paint=(50, 58, 38), track_lift=(12.0, 70.0),
                climb=0.91, out_gun_elev=10, out_turret_turn=30, row_above=0.10,
                climb_note="the M60's vertical step, 36 in"),
}
VISUAL_MAX = 1000.0  # resolutions under this are the visual levels; the rest are copied as they are
# export_sketchfab_tank.py's part codes -> the retail selections they belong to (the gun and the cupola turn with the
# turret; each wheel turns about its own selection's centre: TankType, Wheels in the config)
PARTS = {1: ("otocvez",), 2: ("otocvez", "otochlaven"), 3: ("otocvez", "otocvelitele"), 4: ("poklop_driver",),
         31: ("koll1",), 32: ("koll2",), 41: ("kolp1",), 42: ("kolp2",),
         # the tracks: Tank runs every point of them round its side's centre line (memory op_track_l_000 ...)
         50: ("op_track_l",), 51: ("op_track_r",),
         # the track band as OFP's and Arma 3's tanks have it: its texture scrolls (pasoffset), its piece under each
         # road wheel moves up and down with it (podkolo; TankType's Wheels upDownL/R pairs kolol i with podkolol i)
         52: ("pasoffsetl",), 53: ("pasoffsetp",)}
PARTS.update({10 + i: (f"kolol{i}",) for i in range(1, 7)})
PARTS.update({20 + i: (f"kolop{i}",) for i in range(1, 7)})
# (the band is one connected mesh; its row of points under road wheel i is podkolol/p i: band_wheel_rows)
# what the new visual levels keep of the retail ones: the muzzle flash, the crew's turned-out proxies, the flag and
# the lights, with their memberships of these selections
KEEP = ("zasleh", "l svetlo", "p svetlo")
# the crew's turned-out places, moved onto the new hull (metres, file frame): the retail driver's sat on the retail
# hull, whose roof at his hatch is 16 cm lower -- on the new one his eye was 18 cm inside the hull, the camera saw the
# hull from within and his head was under the plating (owner, 2026-11-01: "check if as driver the postion where one has
# the head out ... looks fine"). Raised so his eyes clear the roof by a head, his shoulders at the hatch's rim.
# (forward to the hatch's front half: the gun's mantlet overhangs its back half, and at the centre his eye looked into
# the mantlet's underside)
# (and down to 13 cm over the roof, his eye at the hatch's front edge: with the gun raised the mantlet hangs 21 cm over
# the roof at the hatch's back and 40 cm at its front; at 20 cm and 9 cm further back his head met the barrel, owner)
CREW_OUT_LIFT = {"t72": {"proxy:t72driverout.01": (-0.012, 0.25, -0.36)},
                 # the M60's: into its hatch's middle (11 cm left, 7 cm ahead of the retail seat; Blender top view of
                 # the model, 2026-11-01) and up onto its deck, 36 cm higher than the retail one's, eyes 15 cm over it
                 "m60": {"proxy:m60driverout.01": (0.112, 0.45, -0.07)}}
# The driver's hatch lid (the hull's faces wholly within its circle, file frame), its own part so the retail config's
# HatchDriver swings it open when he turns out (poklop_driver about osa_poklop_driver), and that axis: upright at the
# hinge on its left -- a T-72's driver's hatch swings sideways; measured on the Sketchfab model's top view, 2026-11-01.
# Turned out, his head and shoulders came up through the closed lid. The seat above moves to the hatch's centre.
BARREL_SIDES = (32, 24, 16, 12)  # the round barrel's sides in visual levels 0 .. 3 (round_barrel)
DRIVER_HATCH = {"t72": dict(centre=(-0.03, -0.015), radius=0.26, above=-0.78,
                           axis=[(-0.30, -0.73, -0.015), (-0.30, -0.43, -0.015)]),
                # the M60's: a D-shaped lid 0.58 wide ahead of the turret (its periscopes, ahead of it, stay), hinged
                # upright at its left rear
                "m60": dict(centre=(0.147, -0.779), radius=0.30, above=-1.42,
                            axis=[(0.45, -1.38, -0.70), (0.45, -1.00, -0.70)])}
# the new models' headlights: the centre of each lamp's glass (file frame), measured on the exported source -- the
# T-72's lamps' front faces, the M60's the round lamps on its fenders (Blender front view), 2026-11-01
HEADLIGHTS = {"t72": {"l": (0.95, -1.08, -1.231), "p": (-0.904, -1.087, -1.212)},
              "m60": {"l": (-1.042, -1.483, -1.289), "p": (1.351, -1.483, -1.289)}}
KEEP_MEMBERS = ("zasleh", "otochlaven", "otocvez", "otocvelitele", "l svetlo", "p svetlo")


class Reader:
    """A model's levels through PoseidonFormats (ctypes)."""

    def __init__(self, dll):
        os.add_dll_directory(os.path.dirname(os.path.abspath(dll)))
        d = self.d = C.CDLL(dll)
        d.pf_model_load.restype = C.c_void_p
        d.pf_model_load.argtypes = [C.c_char_p]
        for n in ("pf_lod_vertex_count", "pf_lod_face_count", "pf_lod_selection_count", "pf_lod_material_count",
                  "pf_lod_property_count"):
            getattr(d, n).argtypes = [C.c_void_p, C.c_int]
        for n in ("pf_model_lod_count", "pf_model_mass_count"):
            getattr(d, n).argtypes = [C.c_void_p]
        d.pf_model_lod_resolution.argtypes = [C.c_void_p, C.c_int]
        d.pf_model_lod_resolution.restype = C.c_float
        for n in ("pf_lod_get_vertices", "pf_lod_get_normals", "pf_lod_get_uvs"):
            getattr(d, n).argtypes = [C.c_void_p, C.c_int, C.POINTER(C.c_float)]
        for n in ("pf_lod_get_faces", "pf_lod_get_face_materials"):
            getattr(d, n).argtypes = [C.c_void_p, C.c_int, C.POINTER(C.c_int)]
        for n in ("pf_lod_get_vertex_flags", "pf_lod_get_face_flags"):
            getattr(d, n).argtypes = [C.c_void_p, C.c_int, C.POINTER(C.c_uint32)]
        for n in ("pf_lod_selection_name", "pf_lod_material_texture", "pf_lod_property_name", "pf_lod_property_value"):
            getattr(d, n).argtypes = [C.c_void_p, C.c_int, C.c_int]
            getattr(d, n).restype = C.c_char_p
        d.pf_lod_selection_vertex_count.argtypes = [C.c_void_p, C.c_int, C.c_int]
        d.pf_lod_selection_get_vertices.argtypes = [C.c_void_p, C.c_int, C.c_int, C.POINTER(C.c_int),
                                                    C.POINTER(C.c_float)]
        d.pf_model_get_mass.argtypes = [C.c_void_p, C.POINTER(C.c_float)]

    def load(self, path):
        d = self.d
        m = d.pf_model_load(str(path).encode())
        if not m:
            raise RuntimeError(f"cannot read {path}")
        mass = None
        if d.pf_model_mass_count(m):
            a = (C.c_float * d.pf_model_mass_count(m))()
            d.pf_model_get_mass(m, a)
            mass = np.array(a, dtype=np.float64)
        lods = []
        for l in range(d.pf_model_lod_count(m)):
            nv, nf = d.pf_lod_vertex_count(m, l), d.pf_lod_face_count(m, l)
            arr = lambda t, n: (t * max(n, 1))()  # noqa: E731
            p, nrm, uv = arr(C.c_float, 3 * nv), arr(C.c_float, 3 * nv), arr(C.c_float, 2 * nv)
            vf, fi, fm, ff = arr(C.c_uint32, nv), arr(C.c_int, 3 * nf), arr(C.c_int, nf), arr(C.c_uint32, nf)
            if nv:
                d.pf_lod_get_vertices(m, l, p)
                d.pf_lod_get_normals(m, l, nrm)
                d.pf_lod_get_uvs(m, l, uv)
                d.pf_lod_get_vertex_flags(m, l, vf)
            if nf:
                d.pf_lod_get_faces(m, l, fi)
                d.pf_lod_get_face_materials(m, l, fm)
                d.pf_lod_get_face_flags(m, l, ff)
            textures = [(d.pf_lod_material_texture(m, l, i) or b"").decode("latin-1")
                        for i in range(d.pf_lod_material_count(m, l))]
            sels = {}
            for s in range(d.pf_lod_selection_count(m, l)):
                k = d.pf_lod_selection_vertex_count(m, l, s)
                idx, w = arr(C.c_int, k), arr(C.c_float, k)
                if k:
                    d.pf_lod_selection_get_vertices(m, l, s, idx, w)
                sels[d.pf_lod_selection_name(m, l, s).decode("latin-1")] = sorted(set(list(idx)[:k]))
            props = [(d.pf_lod_property_name(m, l, i).decode("latin-1"), d.pf_lod_property_value(m, l, i).decode("latin-1"))
                     for i in range(d.pf_lod_property_count(m, l))]
            lods.append(dict(
                res=float(d.pf_model_lod_resolution(m, l)),
                pos=np.array(p, dtype=np.float64)[:3 * nv].reshape(-1, 3),
                nrm=np.array(nrm, dtype=np.float64)[:3 * nv].reshape(-1, 3),
                uv=np.array(uv, dtype=np.float64)[:2 * nv].reshape(-1, 2),
                vflags=np.array(vf, dtype=np.uint32)[:nv],
                faces=np.array(fi, dtype=np.int64)[:3 * nf].reshape(-1, 3),
                fmat=np.array(fm, dtype=np.int64)[:nf], fflags=np.array(ff, dtype=np.uint32)[:nf],
                textures=textures, sels=sels, props=props))
        return lods, mass


def mlod_level(lod, mass=None):
    """One P3DM level from a Reader level (file frame, faces as stored), with its selections, mass and properties."""
    pos, nrm, uv = lod["pos"], lod["nrm"], lod["uv"]
    faces = [list(f) for f in lod["faces"]]
    fmat, fflags = list(lod["fmat"]), list(lod["fflags"])
    fsel = {name: set() for name in lod["sels"]}
    # a proxy's triangle: ODOL keeps its points in the selection but no face; an MLOD proxy is a face
    for name, pts in lod["sels"].items():
        if name.lower().startswith("proxy:") and len(pts) == 3 and not any(set(f) == set(pts) for f in faces):
            faces.append(list(pts))
            fmat.append(-1)
            fflags.append(0)
    members = {name: set(pts) for name, pts in lod["sels"].items()}
    for fi, f in enumerate(faces):
        for name, pts in members.items():
            if all(v in pts for v in f):
                fsel[name].add(fi)
    np_, nf = len(pos), len(faces)
    out = [b"P3DM", struct.pack("<iiiiii", 28, 256, np_, max(np_, 1), nf, 0)]
    # (no point or face flags: ODOL's are the engine's clip flags and specials, an MLOD's mean other things -- copied,
    # 0xc800100 read as "on the land", and the whole T-72 was pressed flat onto the ground)
    out.append(b"".join(struct.pack("<fffI", *map(float, p), 0) for p in pos))
    nn = nrm if np_ else np.array([[0.0, 1.0, 0.0]])
    # (as read: PoseidonFormats gives a model's normals inward, the file's way, for ODOL and MLOD alike -- negated, the
    # copied T-72 was drawn black)
    out.append(b"".join(struct.pack("<fff", *map(float, n)) for n in nn))
    for fi, f in enumerate(faces):
        tex = lod["textures"][fmat[fi]] if 0 <= fmat[fi] < len(lod["textures"]) else ""
        rec = [struct.pack("<i", 3)]
        for i in range(4):
            if i < 3:
                v = int(f[(0, 2, 1)[i]])  # (PoseidonFormats reads faces outward; an MLOD stores them inward)
                rec.append(struct.pack("<iiff", v, v, float(uv[v][0]) if len(uv) else 0.0, float(uv[v][1]) if len(uv) else 0.0))
            else:
                rec.append(struct.pack("<iiff", 0, 0, 0.0, 0.0))
        rec.append(struct.pack("<I", 0))
        rec.append(tex.encode("latin-1") + b"\0" + b"\0")
        out.append(b"".join(rec))
    out.append(b"TAGG")
    for name, pts in lod["sels"].items():
        pay = bytearray(np_ + nf)
        for p in pts:
            pay[p] = 1
        for fi in fsel[name]:
            pay[np_ + fi] = 1
        out.append(b"\x01" + name.encode("latin-1") + b"\0" + struct.pack("<i", len(pay)) + bytes(pay))
    if mass is not None:
        pay = struct.pack(f"<{np_}f", *map(float, mass))
        out.append(b"\x01#Mass#\0" + struct.pack("<i", len(pay)) + pay)
    for k, v in lod["props"]:
        pay = k.encode("latin-1").ljust(64, b"\0") + v.encode("latin-1").ljust(64, b"\0")
        out.append(b"\x01#Property#\0" + struct.pack("<i", len(pay)) + pay)
    out.append(b"\x01#EndOfFile#\0" + struct.pack("<i", 0))
    out.append(struct.pack("<f", lod["res"]))
    return b"".join(out)


def band_wheel_rows(P, sels):
    """Arma 3's way (A3 MBT_02: podkolol3 is the wheel kolol3 and the 12 track points under it, podkolol3_hide): the
    band's points on its bottom run level with each road wheel's centre move up and down with that wheel, and the band
    between two wheels stretches from one row to the next. A band split into pieces under the wheels would open gaps."""
    P = np.asarray(P)
    for band, wheel, under in (("pasoffsetl", "kolol", "podkolol"), ("pasoffsetp", "kolop", "podkolop")):
        pts = np.array(sorted(set(sels.get(band, []))), dtype=np.int64)
        if not len(pts):
            continue
        for i in range(1, 7):
            w = sels.get(f"{wheel}{i}")
            if not w:
                continue
            c = P[w].mean(axis=0)
            q = P[pts]
            dz = np.abs(q[:, 2] - c[2])
            near = dz <= dz[q[:, 1] < c[1]].min() + 0.035 if (q[:, 1] < c[1]).any() else np.zeros(len(q), bool)
            rows = pts[near & (q[:, 1] < c[1])]
            sels[f"{under}{i}"] = sorted(set(sels.get(f"{under}{i}", [])) | set(rows.tolist()))


def round_barrel(pos, nrm, uv, img, part, axis, segments, behind=-0.46, texture=None):
    """The gun's barrel as a round tube (owner, 2026-11-01: "can me make the barel rounder? smooth the polygones?"): the
    Sketchfab barrel is a low tube of 8 to 12 uneven sides, its radius 8 to 12 cm round the gun's axis (memory usti /
    konec hlavne) with steps at the thermal sleeve's bands. Its faces wholly ahead of the mantlet (z < behind, file
    frame) are replaced by a surface of revolution about that axis with the same profile -- each ring of the original
    one station, at its mean radius about the axis -- `segments` sides, normals radial (smooth), each new point's
    texture coordinate taken from the original surface at its angle and station, and the muzzle a face down to its
    bore. With `texture` (an index) the tube is mapped onto a texture of its own instead (barrel_texture): u round it
    from its underside, v along it from the muzzle (0) to the mantlet (1). Triangles: (n, 3, 3) arrays as mesh.npz
    keeps them; returns them with the tube replaced."""
    ax, ay = axis
    gun = part == 2
    tube = gun & (pos[:, :, 2] < behind).all(axis=1)
    if not tube.any():
        return pos, nrm, uv, img, part
    T, U = pos[tube], uv[tube]
    G = T.reshape(-1, 3)
    r = np.hypot(G[:, 0] - ax, G[:, 1] - ay)
    # the stations: the rings' z, those within 4 mm one ring
    zs = np.sort(np.unique(np.round(G[:, 2], 3)))
    groups = []
    for z in zs:
        if groups and z - groups[-1][-1] < 0.004:
            groups[-1].append(z)
        else:
            groups.append([z])
    stations = []
    for g in groups:
        k = (G[:, 2] >= g[0] - 1e-4) & (G[:, 2] <= g[-1] + 1e-4) & (r > 0.06)
        if k.sum() >= 3:
            stations.append((float(np.mean(g)), float(np.mean(r[k]))))
    if len(stations) < 2:
        return pos, nrm, uv, img, part
    bore = float(r[G[:, 2] < stations[0][0] + 0.01].min()) if (G[:, 2] < stations[0][0] + 0.01).any() else 0.04
    # the original surface in (angle, z), to read its texture coordinates at any point of the new one
    th = np.arctan2(T[:, :, 1] - ay, T[:, :, 0] - ax)

    def uv_at(theta, z):
        best, out = 1e9, U[0, 0]
        for t in range(len(T)):
            a = th[t] - th[t, 0]
            a = (a + np.pi) % (2 * np.pi) - np.pi + th[t, 0]
            q = (theta - th[t, 0] + np.pi) % (2 * np.pi) - np.pi + th[t, 0]
            p = np.c_[a, T[t, :, 2]]
            d = np.array([q, z])
            m = np.array([p[1] - p[0], p[2] - p[0]]).T
            det = np.linalg.det(m)
            if abs(det) < 1e-12:
                continue
            l1, l2 = np.linalg.solve(m, d - p[0])
            l0 = 1 - l1 - l2
            err = -min(l0, l1, l2, 0.0)
            if err < best:
                best, out = err, l0 * U[t, 0] + l1 * U[t, 1] + l2 * U[t, 2]
                if err == 0.0:
                    break
        return out

    # the original faces' winding about the axis (outward or inward), kept
    c = T.mean(axis=1)
    radial = np.c_[c[:, 0] - ax, c[:, 1] - ay, np.zeros(len(c))]
    wind = np.sign(np.sum(np.cross(T[:, 1] - T[:, 0], T[:, 2] - T[:, 0]) * radial, axis=1).sum()) or 1.0
    nsign = np.sign(np.sum(nrm[tube].reshape(-1, 3)[:, :2] * (G[:, :2] - [ax, ay]), axis=1).sum()) or 1.0
    angles = np.linspace(-np.pi, np.pi, segments + 1)
    ring = lambda z, rad: [np.array([ax + rad * np.cos(a), ay + rad * np.sin(a), z]) for a in angles]
    tri_p, tri_n, tri_u = [], [], []

    def quad(p, n, u):
        for i0, i1, i2 in ((0, 1, 2), (0, 2, 3)):
            tri = [p[i0], p[i1], p[i2]]
            nn = [n[i0], n[i1], n[i2]]
            uu = [u[i0], u[i1], u[i2]]
            if np.dot(np.cross(tri[1] - tri[0], tri[2] - tri[0]), np.r_[tri[0][:2] - [ax, ay], 0]) * wind < 0:
                tri, nn, uu = tri[::-1], nn[::-1], uu[::-1]
            tri_p.append(tri), tri_n.append(nn), tri_u.append(uu)

    uvs = {}
    z_muzzle, z_back = stations[0][0], stations[-1][0]
    # (u 0 underneath, angle -90 degrees; it runs -0.25 .. 0.75 round the ring, the texture repeating, and the ring's
    # first and last points -- the same place, angle -180 and 180 -- are two points, so no face wraps the texture)
    u_round = (angles + np.pi / 2) / (2 * np.pi)
    for k, (z, rad) in enumerate(stations):
        if texture is None:
            uvs[k] = [uv_at(a, z) for a in angles]
        else:
            v = (z - z_muzzle) / (z_back - z_muzzle)
            uvs[k] = [np.array([u_round[i], v]) for i in range(len(angles))]
    for k in range(len(stations) - 1):
        (z0, r0), (z1, r1) = stations[k], stations[k + 1]
        p0, p1 = ring(z0, r0), ring(z1, r1)
        for i in range(segments):
            n0 = np.array([np.cos(angles[i]), np.sin(angles[i]), 0.0]) * nsign
            n1 = np.array([np.cos(angles[i + 1]), np.sin(angles[i + 1]), 0.0]) * nsign
            quad([p0[i], p0[i + 1], p1[i + 1], p1[i]], [n0, n1, n1, n0],
                 [uvs[k][i], uvs[k][i + 1], uvs[k + 1][i + 1], uvs[k + 1][i]])
    # the muzzle's face, from the tube down to the bore, and the bore a hand's breadth in
    z0, r0 = stations[0]
    face = np.array([0.0, 0.0, -1.0]) * nsign * -1
    pin, pout = ring(z0, bore), ring(z0, r0)
    pdeep = ring(z0 + 0.15, bore)
    for i in range(segments):
        u0 = uvs[0][i]
        quad([pout[i], pout[i + 1], pin[i + 1], pin[i]], [face] * 4, [u0] * 4)
        n0 = -np.array([np.cos(angles[i]), np.sin(angles[i]), 0.0]) * nsign
        quad([pin[i], pin[i + 1], pdeep[i + 1], pdeep[i]], [n0] * 4, [u0] * 4)
    new = len(tri_p)
    keep = ~tube
    pos = np.concatenate([pos[keep], np.array(tri_p)])
    nrm = np.concatenate([nrm[keep], np.array(tri_n)])
    uv = np.concatenate([uv[keep], np.array(tri_u, dtype=uv.dtype)])
    tex = int(np.bincount(img[tube]).argmax()) if texture is None else texture
    img = np.concatenate([img[keep], np.full(new, tex, img.dtype)])
    part = np.concatenate([part[keep], np.full(new, 2, part.dtype)])
    return pos, nrm, uv, img, part


def barrel_texture(source, key, out, atlas_name, u_range, v_range):
    """The barrel's own texture, 256 round x 2048 along (owner, 2026-11-01: "dont we have better textures for the
    barrel?" -- the Sketchfab model's barrel is a strip of flat grey in its atlas, while the turret beside it is painted
    and weathered): the turret roof's own paint and dirt (t72_4, at the same 2 mm a pixel), eight different patches of
    it cross-faded one into the next along the barrel and each closed round it the same way -- no mirroring and no
    repeat (mirrored, it read as a kaleidoscope repeating every 50 cm) -- grimier underneath (u 0 and 1), and sooted
    toward the muzzle (v 0), its end black-brown from the firing."""
    from PIL import Image
    atlas = np.asarray(Image.open(out / f"{atlas_name}.png").convert("RGB"), dtype=np.float32)  # (as regraded)
    h, w, _ = atlas.shape
    rng = np.random.default_rng(72)
    over = 64
    width, step = 256, 256
    fade = np.linspace(0.0, 1.0, over)

    def patch():
        # the turret roof, clear of its number and its edge
        x = int(rng.uniform(*u_range) * w)
        y = int(rng.uniform(*v_range) * h)
        p = atlas[y:y + step + over, x:x + width + over]
        # closed round: its last columns faded into its first
        ring = p[:, :width].copy()
        ring[:, :over] = p[:, :over] * fade[None, :, None] + p[:, width:width + over] * (1 - fade[None, :, None])
        return ring

    tex = patch()
    while tex.shape[0] < 2048 + over:
        nxt = patch()
        tex[-over:] = tex[-over:] * (1 - fade[:, None, None]) + nxt[:over] * fade[:, None, None]
        tex = np.concatenate([tex, nxt[over:]], 0)
    tex = tex[:2048]
    # a little of the dirt's contrast taken out: the turret's blotches, on a narrow barrel, read too strong
    mean = tex.reshape(-1, 3).mean(axis=0)
    tex = mean + (tex - mean) * 0.8
    u = (np.arange(256) + 0.5) / 256
    v = (np.arange(2048) + 0.5) / 2048
    under = np.cos(u * 2 * np.pi)                    # 1 underneath (u 0 and 1), -1 on top
    grime = 1.0 - 0.15 * np.clip(under, 0, 1) ** 2
    length = 4.02                                    # metres from the muzzle to the mantlet
    soot = np.exp(-(v * length) / 0.18)
    tex = tex * grime[None, :, None]
    soot_colour = np.array([28, 24, 21], np.float32)
    tex = tex * (1 - 0.9 * soot[:, None, None]) + soot_colour * 0.9 * soot[:, None, None]
    Image.fromarray(np.clip(tex, 0, 255).astype(np.uint8)).save(out / f"{key}_barrel.png")


def new_visual(src, key, level, retail_lod, moves=None):
    """A visual level from the exported source (export_sketchfab_tank.py) with the retail level's kept faces."""
    arr = np.load(src / "mesh.npz")
    meta = json.loads((src / "meta.json").read_text())
    tank = TANKS[key]
    textures = [f"{PREFIX}\\{t['name']}.paa" for t in meta["textures"]]
    if tank.get("barrel_paint"):
        textures.append(f"{PREFIX}\\{key}_barrel.paa")
    pos, nrm, uv = arr[f"pos{level}"].astype(np.float64), arr[f"nrm{level}"].astype(np.float64), arr[f"uv{level}"]
    img, part = arr[f"img{level}"], arr[f"part{level}"].copy()
    axis = meta["memory"].get("usti hlavne")
    if axis:
        pos, nrm, uv, img, part = round_barrel(pos, nrm, uv, img, part, (axis[0], axis[1]), BARREL_SIDES[min(level, 3)],
                                               behind=tank["barrel_behind"],
                                               texture=len(meta["textures"]) if tank.get("barrel_paint") else None)
    hatch = DRIVER_HATCH.get(tank.get("hatch"))
    if hatch:
        cx, cz = hatch["centre"]
        lid = (part == 0) & (np.hypot(pos[:, :, 0] - cx, pos[:, :, 2] - cz) < hatch["radius"]).all(axis=1) & \
            (pos[:, :, 1] > hatch["above"]).all(axis=1)
        part[lid] = 4
    index, P, N, U, faces, fmat, sels = {}, [], [], [], [], [], {}
    for t in range(len(pos)):
        ids = []
        for c in range(3):
            k = (int(part[t]),) + tuple(np.round(pos[t, c], 4)) + tuple(np.round(nrm[t, c], 2)) + tuple(np.round(uv[t, c], 4))
            if k not in index:
                index[k] = len(P)
                P.append(pos[t, c])
                N.append(nrm[t, c])
                U.append(uv[t, c])
                for name in PARTS.get(int(part[t]), ()):
                    sels.setdefault(name, []).append(index[k])
            ids.append(index[k])
        if len(set(ids)) < 3:
            continue
        faces.append(ids)
        fmat.append(int(img[t]))
    band_wheel_rows(P, sels)
    # the retail faces kept, their points added
    r = retail_lod
    keep_pts = set()
    for name, pts in r["sels"].items():
        if name in KEEP or name.lower().startswith("proxy:"):
            keep_pts.update(pts)
    remap = {}
    lift = {v: np.array(d) for name, d in CREW_OUT_LIFT.get(tank.get("crew_out"), {}).items()
            for v in r["sels"].get(name, [])}
    # (the headlights' glow faces moved with their light points onto the new lamps: build, HEADLIGHTS)
    lift.update({v: np.array(d) for name, d in (moves or {}).items() for v in r["sels"].get(name, [])})
    for v in sorted(keep_pts):
        remap[v] = len(P)
        P.append(r["pos"][v] + lift.get(v, 0.0))
        N.append(r["nrm"][v])
        U.append(r["uv"][v])
    for name, pts in r["sels"].items():
        if name in KEEP_MEMBERS or name.lower().startswith("proxy:"):
            sels.setdefault(name, []).extend(remap[v] for v in pts if v in remap)
    tex_base = len(textures)
    for fi, f in enumerate(r["faces"]):
        if all(v in remap for v in f):
            faces.append([remap[v] for v in f])
            fmat.append(tex_base + int(r["fmat"][fi]))
    return dict(res=r["res"], pos=np.array(P), nrm=np.array(N), uv=np.array(U), vflags=np.zeros(len(P), np.uint32),
                faces=np.array(faces, dtype=np.int64), fmat=np.array(fmat), fflags=np.zeros(len(faces), np.uint32),
                textures=textures + list(r["textures"]), sels={k: sorted(set(v)) for k, v in sels.items()},
                props=r["props"])


def build(reader, retail, source=None, key=None):
    lods, mass = reader.load(retail)
    if source is not None:
        meta = json.loads((source / "meta.json").read_text())
        visual = [i for i, l in enumerate(lods) if l["res"] < VISUAL_MAX]
        # the headlights: their light points (and the glow faces of the visual levels) from the retail lamps onto the
        # new model's -- left at the retail spot, the T-72's sat 30 cm inside its new lamp housing, which shadowed all
        # of its light (owner, 2026-11-01: "it looks likke the new t72 is not illuminating the ground"), and the M60's
        # floated in front of the hull
        mem = [l for l in lods if 1e14 < l["res"] < 1.5e15][0]
        moves = {}
        for side, lens in HEADLIGHTS.get(key, {}).items():
            pts, ends = mem["sels"].get(f"{side} svetlo", []), mem["sels"].get(f"konec {side} svetla", [])
            if not pts:
                continue
            old = mem["pos"][pts].mean(axis=0)
            new = np.array(lens) + [0.0, 0.0, -0.06]  # (6 cm ahead of the glass: outside the lamp's own faces)
            moves[f"{side} svetlo"] = new - old
            for v in pts:
                mem["pos"][v] = new
            for v in ends:
                mem["pos"][v] = mem["pos"][v] + (new - old)  # (the beam keeps the retail direction)
        for level, i in enumerate(visual):
            lods[i] = new_visual(source, key, min(level, len(meta["resolutions"]) - 1), lods[i], moves)
        # the memory points the new gun moves
        mem = [l for l in lods if 1e14 < l["res"] < 1.5e15][0]
        for name, p in meta["memory"].items():
            for v in mem["sels"].get(name, []):
                mem["pos"][v] = p
        hatch = DRIVER_HATCH.get(TANKS[key].get("hatch"))
        for v, p in zip(mem["sels"].get("osa_poklop_driver", []), hatch["axis"] if hatch else []):
            mem["pos"][v] = p
        # the land contact: a point under each road wheel, sprung each on its own (the retail T-72's six were three a
        # side, the front third of its track without one)
        if meta.get("wheel_contacts"):
            lc = [l for l in lods if 1.5e15 < l["res"] < 2.5e15][0]
            pts = np.array(meta["wheel_contacts"], dtype=np.float64)
            lc["pos"], lc["nrm"] = pts, np.tile([[0.0, 1.0, 0.0]], (len(pts), 1))
            lc["uv"], lc["vflags"] = np.zeros((len(pts), 2)), np.zeros(len(pts), np.uint32)
            lc["faces"], lc["fmat"], lc["fflags"] = np.zeros((0, 3), np.int64), np.zeros(0, np.int64), np.zeros(0, np.uint32)
            lc["sels"] = {}
        # the tracks' centre lines, a point each, in the order a ground point moves as the tank drives ahead; and
        # every wheel's axle (osa_<wheel>: TankType turns the wheel about it)
        add = [(f"op_track_{side}_{i:03d}", p) for side, path in meta.get("track_paths", {}).items()
               for i, p in enumerate(path)]
        add += list(meta.get("wheel_axles", {}).items())
        if add:
            base = len(mem["pos"])
            mem["pos"] = np.vstack([mem["pos"], np.array([p for _, p in add])])
            mem["nrm"] = np.vstack([mem["nrm"], np.tile([[0.0, 1.0, 0.0]], (len(add), 1))]) if len(mem["nrm"]) else                 np.tile([[0.0, 1.0, 0.0]], (len(mem["pos"]), 1))
            mem["uv"] = np.vstack([mem["uv"], np.zeros((len(add), 2))]) if len(mem["uv"]) else np.zeros((len(mem["pos"]), 2))
            mem["vflags"] = np.zeros(len(mem["pos"]), np.uint32)
            for k, (name, _) in enumerate(add):
                mem["sels"][name] = [base + k]
    centre_z = None
    if source is not None and meta.get("wheel_contacts"):
        centre_z = float(np.mean(np.array(meta["wheel_contacts"])[:, 2]))
    blobs = []
    for lod in lods:
        geometry = abs(lod["res"] - 1e13) < 1e9
        m = None
        if geometry and mass is not None:
            if len(mass) == len(lod["pos"]):
                m = mass
            else:
                # (the M60's binarised geometry repeats its points -- 102 read against 48 masses, and the tank came out
                # weightless: its springs carried nothing and setVelocity moved it like a ghost, 2026-11-01): the
                # retail total spread evenly over the distinct points, each repeat a share of its point's
                key_of = [tuple(np.round(p, 4)) for p in lod["pos"]]
                count = {k: key_of.count(k) for k in set(key_of)}
                m = np.array([float(mass.sum()) / len(count) / count[k] for k in key_of])
                # ... and tilted along the hull so the centre of mass is over the middle of its road wheels, as a real
                # tank's is (spread evenly, the M60's long gun box put it at the front wheel: 113 kN there, 0 at the
                # rear, POSEIDON_TANK_SUSPENSION_LOG)
                if centre_z is not None:
                    z = lod["pos"][:, 2]
                    zbar = float(np.sum(m * z) / m.sum())
                    var = float(np.sum(m * (z - zbar) ** 2) / m.sum())
                    b = (centre_z - zbar) / var if var > 1e-6 else 0.0
                    w = np.clip(1.0 + b * (z - zbar), 0.05, None)
                    m = m * w * (float(mass.sum()) / float(np.sum(m * w)))
        blobs.append(mlod_level(lod, m))
    return b"MLOD" + bytes([1, 1, 0, 0]) + struct.pack("<I", len(blobs)) + b"".join(blobs), lods


# Test obstacles for the tracks (owner, 2026-10-31: "while doing tracks work with an obsticle like a block or cyclinder
# and let it drive over it, the tracks need to move realisticly"): a concrete block and a steel pipe, lying across a
# tank's way. Fixed and solid (NonStrategic), each its own geometry and a texture of its own.
OBSTACLES = {
    # (across both tracks with room to spare, and high enough to see the hull climb: owner, 2026-10-31: "the obstacles
    # need to be longer ... make thicker abstackles")
    "op_block": dict(cls="OP_TestBlock", name="Concrete block (track test)", shape="box", size=(5.0, 0.5, 1.2),
                     colour=(0.56, 0.55, 0.52), mass=7000.0),
    "op_pipe": dict(cls="OP_TestPipe", name="Steel pipe (track test)", shape="cylinder", size=(5.0, 0.3, 0.3),
                    colour=(0.30, 0.31, 0.33), mass=3000.0),
}


def obstacle_lod(o, texture):
    """The obstacle's surface in the engine frame (outward counter-clockwise faces), its base on y 0."""
    sys.path.insert(0, str(Path(__file__).resolve().parent))
    import generate_battleship as gb  # noqa: E402  (the MLOD writer)
    lod = gb.Lod()
    w, h, d = o["size"]
    if o["shape"] == "box":
        corners = [(x, y, z) for x in (-w / 2, w / 2) for y in (0.0, h) for z in (-d / 2, d / 2)]
        quads = [(0, 1, 3, 2), (4, 6, 7, 5), (0, 4, 5, 1), (2, 3, 7, 6), (0, 2, 6, 4), (1, 5, 7, 3)]
        polys = [[np.array(corners[i]) for i in q] for q in quads]
    else:
        r, n = h, 16
        ring = [(r * np.cos(2 * np.pi * k / n), r + r * np.sin(2 * np.pi * k / n)) for k in range(n)]
        polys = [[np.array((x, y, z)) for x, (y, z) in ((-w / 2, ring[k]), (w / 2, ring[k]),
                                                       (w / 2, ring[(k + 1) % n]), (-w / 2, ring[(k + 1) % n]))]
                 for k in range(n)]
        polys.append([np.array((-w / 2, y, z)) for y, z in ring])
        polys.append([np.array((w / 2, y, z)) for y, z in ring])
    centre = np.array([0.0, h / 2 if o["shape"] == "box" else h, 0.0])
    for poly in polys:
        c = np.mean(poly, axis=0)
        nrm = np.cross(poly[1] - poly[0], poly[2] - poly[0])
        if nrm @ (c - centre) < 0:
            poly = poly[::-1]
            nrm = -nrm
        k = lod.normal(nrm)
        ids = [lod.point(p) for p in poly]
        for t in range(1, len(ids) - 1):
            a, b, cc = ids[0], ids[t], ids[t + 1]
            uv = [(float(poly[0][0] + poly[0][2]), float(poly[0][1])), (float(poly[t][0] + poly[t][2]), float(poly[t][1])),
                  (float(poly[t + 1][0] + poly[t + 1][2]), float(poly[t + 1][1]))]
            lod.faces.append(([a, b, cc], [k, k, k], uv, texture))
    return gb, lod


def build_obstacle(key, o, out):
    texture = f"{PREFIX}\\{key}"
    gb, visual = obstacle_lod(o, texture + ".paa")
    _, geometry = obstacle_lod(o, "")
    geometry.select(("Component01",), range(len(geometry.points)), range(len(geometry.faces)))
    mass = [o["mass"] / len(geometry.points)] * len(geometry.points)
    zero = np.zeros(3)
    # its roadway: the faces looking up, which a tank's land contact rides on (Landscape's GroundCollision), so the hull
    # climbs it -- the retail T-72's geometry starts 43 cm off the ground and passed over a 35 cm block untouched
    _, roadway = obstacle_lod(o, "")
    keep = [f for f in roadway.faces if (np.cross(roadway.points[f[0][1]] - roadway.points[f[0][0]],
                                                  roadway.points[f[0][2]] - roadway.points[f[0][0]]))[1] > 1e-6]
    roadway.faces = keep
    blobs = [gb.lod_bytes(visual, 1.0, zero), gb.lod_bytes(geometry, 1e13, zero, mass=mass),
             gb.lod_bytes(obstacle_lod(o, "")[1], 7e15, zero), gb.lod_bytes(roadway, 3e15, zero)]
    (out / f"{key}.p3d").write_bytes(b"MLOD" + bytes([1, 1, 0, 0]) + struct.pack("<I", len(blobs)) + b"".join(blobs))
    # a flat colour with a little grain
    rng = np.random.default_rng(7)
    px = (np.clip(np.array(o["colour"])[None, None, :] + rng.normal(0, 0.03, (64, 64, 1)), 0, 1) * 255).astype(np.uint8)
    write_png(out / f"{key}.png", px)


def write_png(path, rgb):
    import zlib
    h, w, _ = rgb.shape
    raw = b"".join(b"\0" + rgb[y].tobytes() for y in range(h))
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))


def config(keys):
    classes = "".join(f"""	// {TANKS[k]['name']}: the retail model's levels, its visual levels a Sketchfab model's (see the pack's README)
	class {TANKS[k]['cls']}: {TANKS[k]['base']}
	{{
		model = "\\{PREFIX}\\{k}";
		opExhaustSmoke = {TANKS[k].get('smoke', 1)}; // the exhaust's plume against the retail one (TankOrCar)
		opWheelDroop = 0.18; // a road wheel hangs this far below its rest (Arma 3's MBT_02: maxDroop 0.18; TankType)
		opWheelLift = 0.35; // and rises this far above it; past it, on its bump stop, it lifts the hull
		opSuspension = 1; // the hull rides on its road wheels, a spring and a damper each (Tank::SimulateSuspension)
		opSuspensionSag = 0.12; // a wheel's spring pressed in this far at rest (Arma 3's MBT_02: 3358 kg * g / 272000 N/m)
		opSuspensionDamping = 0.3; // the damper, a share of critical: the hull settles in a bounce or two
		opClimbHeight = {TANKS[k]['climb']}; // {TANKS[k]['climb_note']}; lower obstacles the tracks climb, not the hull's geometry hits
		opDriverOutGunElev = {TANKS[k]['out_gun_elev']}; // the gun raised over the turned-out driver's head (his hatch is under the gun)
		opDriverOutTurretTurn = {TANKS[k].get('out_turret_turn', 0)}; // and the turret turned this far off his hatch
		opTrackRowAbove = {TANKS[k]['row_above']}; // the band's row under a wheel this far above the ground at rest, when not sprung
		                        // (TankType; the T-72's measured with POSEIDON_TANK_WHEEL_LOG)
	}};
	// the retail model under a class of its own, beside the new one: the tanks' test ground compares the two
	class OP_{TANKS[k]['cls']}Stock: {TANKS[k]['cls']}
	{{
		scope = 1;
		model = "{TANKS[k]['retail']}";
		opExhaustSmoke = 1; // (the retail tank's own: a fair comparison)
		opWheelDroop = 0.05;
		opWheelLift = 0.3;
		opSuspension = 0;
		opDriverOutGunElev = 0;
		opDriverOutTurretTurn = 0;
	}};
""" for k in keys)
    obstacles = "".join(f"""	// {o['name']}: for driving a tank over (generate_tank.OBSTACLES)
	class {o['cls']}: NonStrategic
	{{
		scope = 2;
		vehicleClass = "Objects";
		displayName = "{o['name']}";
		model = "\\{PREFIX}\\{k}";
		armor = 100000;
		destrType = "DestructNo";
	}};
""" for k, o in OBSTACLES.items())
    return f"""// Generated by scripts/default-content/generate_tank.py -- do not edit by hand.
class CfgPatches
{{
	class {PREFIX}
	{{
		units[] = {{{", ".join('"' + c + '"' for c in [TANKS[k]['cls'] for k in keys] + [o['cls'] for o in OBSTACLES.values()])}}};
		weapons[] = {{}};
		requiredVersion = 0;
		requiredAddons[] = {{}};
	}};
}};
class CfgVehicles
{{
	class Tank;
	class RussianTank;
	class NonStrategic;
{classes}{obstacles}}};
"""


def write_texture(src, dst, tank, track):
    """A source texture into the pack, regraded where the tank asks: `paint` (RGB) recolours a saturated green paint
    to that colour, keeping its detail -- the M60's base colours carry it in the green channel alone, red and blue
    near 0 (owner, 2026-11-01: "it looks a bit too saturated") -- and leaves what is not that green (white stars,
    markings, bare steel) as it is; `track_lift` (offset, top) lifts the band's black tile to dark steel."""
    if not tank.get("paint") and not (track and tank.get("track_lift")):
        dst.write_bytes(src.read_bytes())
        return
    from PIL import Image
    a = np.asarray(Image.open(src).convert("RGB"), dtype=np.float32)
    if track:
        off, top = tank["track_lift"]
        grey = a.mean(axis=2, keepdims=True)
        a = off + grey / max(float(grey.max()), 1.0) * (top - off)
        a = np.repeat(a, 3, axis=2)
    else:
        r, g, b = a[..., 0], a[..., 1], a[..., 2]
        excess = g - np.maximum(r, b)                      # how green a pixel is beyond its grey
        paint_px = excess > 6
        ref = float(np.median(g[paint_px])) if paint_px.any() else 1.0
        colour = np.array(tank["paint"], np.float32)
        # (the detail's range compressed: scaled by the green alone, the lit half went to twice the colour, lime)
        recoloured = colour[None, None, :] * np.clip(g / ref, 0.0, 3.0)[..., None] ** 0.6
        # a pixel half green, half grey (a marking's edge) blends by how green it is into the grey under the green
        w = np.clip(excess / np.maximum(g, 1.0), 0, 1)[..., None]
        grey = np.minimum(r, b)[..., None]
        a = np.where(paint_px[..., None], recoloured * w + grey * (1 - w), a)
    Image.fromarray(np.clip(a, 0, 255).astype(np.uint8)).save(dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--retail", required=True, help="directory holding the retail models (<retail>.p3d)")
    ap.add_argument("--dll", required=True, help="PoseidonFormats.dll")
    ap.add_argument("--out", required=True)
    ap.add_argument("--source", help="content/default-packs/tanks/source (omit: an exact copy of the retail model)")
    a = ap.parse_args()
    out = Path(a.out)
    out.mkdir(parents=True, exist_ok=True)
    reader = Reader(a.dll)
    keys = list(TANKS)
    pngs, normals = [], []
    for key in keys:
        source = Path(a.source) / key if a.source and (Path(a.source) / key / "meta.json").exists() else None
        data, lods = build(reader, Path(a.retail) / f"{TANKS[key]['retail']}.p3d", source, key)
        (out / f"{key}.p3d").write_bytes(data)
        print(f"  {key}.p3d: {len(lods)} levels, " + ", ".join(f"{l['res']:g}:{len(l['faces'])}" for l in lods))
        if source is not None:
            for t in json.loads((source / "meta.json").read_text())["textures"]:
                write_texture(source / f"{t['name']}.png", out / f"{t['name']}.png", TANKS[key], t["name"].endswith("_track"))
                pngs.append(t["name"])
                if t.get("normal"):
                    # its normal map (import_normal_maps.py), bound by name: X_nohq.paa is X.paa's
                    (out / f"{t['name']}_nohq.png").write_bytes((source / f"{t['name']}_nohq.png").read_bytes())
                    normals.append(f"{t['name']}_nohq")
            if TANKS[key].get("barrel_paint"):
                atlas, u_range, v_range = TANKS[key]["barrel_paint"]
                barrel_texture(source, key, out, atlas, u_range, v_range)
                pngs.append(f"{key}_barrel")
    for key, o in OBSTACLES.items():
        build_obstacle(key, o, out)
        pngs.append(key)
    (out / "tanks.textures.json").write_text(json.dumps({"DXT1": pngs, "DXT5": normals}, indent=1))
    (out / "config.cpp").write_text(config(keys))
    print(f"Wrote {len(keys)} tank(s) to {out}")


if __name__ == "__main__":
    main()
