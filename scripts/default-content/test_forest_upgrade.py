"""build_forest_upgrade.py: the texture de-duplication keeps every model well formed and pointed at one copy of
each shared texture (python -m unittest test_forest_upgrade, from this folder)."""

import struct
import tempfile
import unittest
from pathlib import Path

import build_forest_upgrade as fu
import mlod


def model(textures):
    """A one-LOD P3DM model with one triangle per texture name."""
    lod = mlod.Lod()
    lod.point_count = 3
    lod.points = b"".join(struct.pack("<fffI", *p, 0) for p in ((0, 0, 0), (1, 0, 0), (0, 1, 0)))
    lod.normals = struct.pack("<fff", 0, 0, 1)
    lod.header = struct.pack("<iiiiii", 28, 256, 3, 1, len(textures), 0)[4:] + b"\0" * 4
    for tex in textures:
        lod.faces.append(dict(n=3, corners=[(0, 0, 0.0, 0.0), (1, 0, 1.0, 0.0), (2, 0, 0.0, 1.0), (0, 0, 0.0, 0.0)],
                              flags=0, texture=tex, material=""))
    lod.resolution = 1.0
    return mlod.write(b"MLOD\x01\x01\0\0", [lod])


class DedupeTests(unittest.TestCase):
    def test_shared_textures_collapse_and_faces_follow(self):
        with tempfile.TemporaryDirectory() as tmp:
            stage = Path(tmp)
            p = fu.PREFIX + "\\"
            for name in ("tree_a", "tree_bb_longer_name"):
                (stage / f"{name}.p3d").write_bytes(model([p + f"{name}_leaves_ca.paa", p + f"{name}_bark_co.paa", ""]))
                (stage / f"{name}_leaves_ca.paa").write_bytes(b"LEAVES")
                (stage / f"{name}_leaves_ca_nohq.paa").write_bytes(b"NQ")
                (stage / f"{name}_bark_co.paa").write_bytes(b"BARK")
                (stage / f"{name}_bark_co_nohq.paa").write_bytes(b"BNQ")
            # same leaf texture, different normal map: stays its own texture
            (stage / "tree_c.p3d").write_bytes(model([p + "tree_c_leaves_ca.paa"]))
            (stage / "tree_c_leaves_ca.paa").write_bytes(b"LEAVES")
            (stage / "tree_c_leaves_ca_nohq.paa").write_bytes(b"OTHER")
            fu.dedupe_textures(stage)
            paa = sorted(f.name for f in stage.glob("*.paa"))
            self.assertEqual(len([n for n in paa if not n.endswith("_nohq.paa")]), 3)
            self.assertFalse(any(n.startswith("tree_") for n in paa))
            refs = {}
            for m in stage.glob("*.p3d"):
                _, lods, _ = mlod.read(m.read_bytes())
                refs[m.stem] = [f["texture"] for f in lods[0].faces]
            self.assertEqual(refs["tree_a"], refs["tree_bb_longer_name"])
            self.assertEqual(refs["tree_a"][2], "")
            self.assertNotEqual(refs["tree_c"][0], refs["tree_a"][0])
            for names in refs.values():
                for tex in filter(None, names):
                    file = stage / tex.split("\\", 1)[1]
                    self.assertTrue(file.is_file(), tex)
                    self.assertTrue(file.with_name(file.stem + "_nohq.paa").is_file(), tex)


if __name__ == "__main__":
    unittest.main()
