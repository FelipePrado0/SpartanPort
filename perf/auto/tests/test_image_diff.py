import math
import os
import sys
import tempfile
import unittest

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))
import image_diff  # noqa: E402


class ImageDiffTest(unittest.TestCase):
    def test_identical_images(self):
        a = np.full((4, 4, 3), 100, dtype=np.int16)
        result = image_diff.compare(a, a.copy())
        self.assertEqual(result["max"], 0)
        self.assertTrue(math.isinf(result["psnr"]))
        self.assertEqual(result["over_threshold"], 0.0)

    def test_one_pixel_differs(self):
        a = np.zeros((4, 4, 3), dtype=np.int16)
        b = a.copy()
        b[1, 2, 0] = 40
        result = image_diff.compare(a, b, threshold=8)
        self.assertEqual(result["max"], 40)
        self.assertAlmostEqual(result["over_threshold"], 1 / 16)
        self.assertLess(result["psnr"], 40)

    def test_sizes_must_match(self):
        with self.assertRaises(ValueError):
            image_diff.compare(np.zeros((2, 2, 3)), np.zeros((2, 3, 3)))

    def test_cli_fails_below_min_psnr(self):
        with tempfile.TemporaryDirectory() as d:
            a, b, m = (os.path.join(d, n) for n in ("a.png", "b.png", "m.png"))
            Image.new("RGB", (8, 8), (0, 0, 0)).save(a)
            Image.new("RGB", (8, 8), (60, 0, 0)).save(b)
            self.assertEqual(image_diff.main([a, b, "--min-psnr", "30", "--map", m]), 1)
            self.assertTrue(os.path.exists(m))
            self.assertEqual(image_diff.main([a, a, "--min-psnr", "30"]), 0)


if __name__ == "__main__":
    unittest.main()
