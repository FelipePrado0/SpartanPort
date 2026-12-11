# SPDX-License-Identifier: GPL-2.0-or-later
"""tools/make_ultrawide_patch.py: the aspect ratio floats it writes (needs capstone)."""
import struct
import sys
import unittest
from pathlib import Path

try:
    import capstone  # noqa: F401
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / 'tools'))
    import make_ultrawide_patch as tool
except ImportError:  # the tool needs capstone
    tool = None


@unittest.skipIf(tool is None, 'capstone is not installed')
class AspectFloatsTests(unittest.TestCase):
    def test_both_floats_are_the_aspect_ratio(self):
        for width, height in ((3440, 1440), (1920, 1200), (1600, 900), (5120, 1440)):
            data = tool.aspect_floats(width / height)
            self.assertEqual(data[:4], data[4:], (width, height))
            self.assertEqual(data[:4], struct.pack('<f', width / height))

    def test_4_3_does_not_hit_the_games_letterbox_test(self):
        # The game letterboxes to 16:9 when the second float is exactly 4/3 (function at 0x56fc60), so for 4:3 it is
        # one unit in the last place above: first and second differ by 1 in their integer form.
        for width, height in ((1280, 960), (1440, 1080), (1920, 1440), (2048, 1536), (2560, 1920)):
            data = tool.aspect_floats(width / height)
            first, second = struct.unpack('<II', data)
            self.assertEqual(first, struct.unpack('<I', struct.pack('<f', 4 / 3))[0])
            self.assertEqual(second, first + 1, (width, height))
            self.assertNotEqual(data[4:], struct.pack('<f', 4 / 3))


@unittest.skipIf(tool is None, 'capstone is not installed')
class FieldOfViewFactorTests(unittest.TestCase):
    def test_without_scale_it_is_the_shape(self):
        self.assertAlmostEqual(tool.field_of_view_factor(3440 / 1440), 3440 / 1440 / (16 / 9))
        self.assertEqual(tool.field_of_view_factor(3440 / 1440, fov=1.5), 1.5)

    def test_scale_multiplies_the_ultrawide_factor(self):
        base = 3440 / 1440 / (16 / 9)
        for scale in (0.5, 0.9, 1.1, 1.5):
            self.assertAlmostEqual(tool.field_of_view_factor(3440 / 1440, scale=scale), base * scale)
        self.assertAlmostEqual(tool.field_of_view_factor(5120 / 1440, scale=1.1), 2.0 * 1.1)

    def test_scale_multiplies_an_explicit_factor_too(self):
        self.assertAlmostEqual(tool.field_of_view_factor(1080 / 1920, fov=0.6, scale=1.1), 0.66)

    def test_narrower_than_16_9_has_no_factor_of_its_own(self):
        self.assertEqual(tool.field_of_view_factor(1920 / 1200, scale=1.1), 1.1)
        self.assertEqual(tool.field_of_view_factor(16 / 9, scale=1.2), 1.2)

    def test_projection_model(self):
        # The cameras build x = 2/t, y = 2A/t from the tangent t of the horizontal half angle (docstring of the
        # tool). With t * k and the new aspect A = W/H: the vertical tangent is t * k / A. At 16:9 it is t * 0.5625;
        # the ultrawide k keeps exactly that, and the player's scale then multiplies it and the horizontal one.
        t = 0.8
        for width, height in ((3440, 1440), (5120, 1440), (2560, 1080)):
            aspect = width / height
            base_vertical = t / (16 / 9)
            k = tool.field_of_view_factor(aspect)
            self.assertAlmostEqual(t * k / aspect, base_vertical)
            for scale in (0.8, 1.1, 1.3):
                k_scaled = tool.field_of_view_factor(aspect, scale=scale)
                self.assertAlmostEqual(t * k_scaled / aspect, base_vertical * scale)
                self.assertAlmostEqual(2 / (t * k_scaled), 2 / (t * k) / scale)

    def test_scale_is_clamped(self):
        self.assertEqual(tool.field_of_view_factor(16 / 9, scale=9), 1.5)
        self.assertEqual(tool.field_of_view_factor(16 / 9, scale=0), 0.5)


if __name__ == '__main__':
    unittest.main()
