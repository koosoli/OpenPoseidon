"""generate_undergrowth.py and build_forest_ground.py's colour calibration: the procedural plants are well formed in
the builder's frame, deterministic, and end in a few cards; the calibration hits its target in linear light
(python -m unittest test_forest_ground, from this folder)."""

import unittest

import numpy as np

import build_forest_ground as fg
import generate_undergrowth as ug

PLANTS = {
    "fern": lambda s: ug.fern(s, "t\\fern.paa"),
    "bush": lambda s: ug.bush(s, "t\\sprigs.paa"),
    "sapling": lambda s: ug.sapling(s, "t\\sprigs.paa", "t\\bark.paa"),
    "litter": lambda s: ug.litter(s, "t\\litter.paa", s % 4),
}


class UndergrowthTests(unittest.TestCase):
    def test_levels_are_well_formed(self):
        for kind, make in PLANTS.items():
            for seed in range(5):
                levels = make(seed)
                for lod in levels:
                    n = len(lod["pos"])
                    self.assertEqual(lod["nrm"].shape, (n, 3), kind)
                    self.assertEqual(lod["uv"].shape, (n, 2), kind)
                    self.assertTrue(np.all(lod["faces"] >= 0) and np.all(lod["faces"] < n), kind)
                    self.assertTrue(np.allclose(np.linalg.norm(lod["nrm"], axis=1), 1.0, atol=1e-6), kind)
                    self.assertTrue(np.all(lod["uv"] >= -1e-6) and np.all(lod["uv"][:, 0] <= 1 + 1e-6), kind)
                    self.assertEqual(len(lod["fmat"]), len(lod["faces"]), kind)
                    self.assertTrue(np.all(lod["fmat"] < len(lod["textures"])), kind)
                    # every plant grows from its base (a sprig's stem may start a little under it: the scatter lays
                    # the lowest point on the ground)
                    self.assertGreaterEqual(lod["pos"][:, 1].min(), -0.1, kind)
                # each level coarser than the last, ending in a few cards
                tris = ug.tris(levels)
                self.assertEqual(tris, sorted(tris, reverse=True), kind)
                self.assertLessEqual(tris[-1], 160, kind)
                # the plants sway as bushes and do not shadow from their near level
                if kind != "litter":
                    self.assertIn(("map", "bush"), levels[0]["props"], kind)

    def test_deterministic(self):
        for kind, make in PLANTS.items():
            a, b = make(7), make(7)
            for la, lb in zip(a, b):
                self.assertTrue(np.array_equal(la["pos"], lb["pos"]), kind)

    def test_litter_faces_up(self):
        lod = ug.litter(3, "t\\litter.paa", 1)[0]
        p = lod["pos"][lod["faces"]]
        cross = np.cross(p[:, 1] - p[:, 0], p[:, 2] - p[:, 0])
        # faces wound outward (seen from above), normals stored inward (down)
        self.assertTrue(np.all(cross[:, 1] > 0))
        self.assertTrue(np.all(lod["nrm"][:, 1] < 0))


class CalibrationTests(unittest.TestCase):
    def test_hits_target_in_linear_light(self):
        rng = np.random.default_rng(1)
        px = rng.integers(40, 200, (64, 64, 3)).astype(np.uint8)
        mask = np.zeros((64, 64), np.float32)
        mask[16:48, 16:48] = 1
        out, mean, k = fg.calibrate(px, mask, 0.03)
        lum = fg.to_linear(out.astype(np.float64)) @ np.array([0.2126, 0.7152, 0.0722])
        self.assertAlmostEqual(float((lum * mask).sum() / mask.sum()), 0.03, delta=0.002)
        self.assertLess(k, 1.0)


if __name__ == "__main__":
    unittest.main()
