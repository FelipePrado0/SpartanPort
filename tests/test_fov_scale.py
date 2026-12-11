"""The player's field of view (spartanport.ini fov_scale): scripts/patches.py scales the ultrawide entries' k."""
from paths import ROOT
import struct
import unittest

import graphics_options as g
from patches import compile_patches

SPARTAN = ROOT / 'patches/CUSA01623.xml'
SEGMENTS = [(0, 0x6000000)]


class FieldOfViewScaleTests(unittest.TestCase):
    K_OFFSET = 0x5c03c1 - 0x400000  # the K target of the 3440x1440 entry: the float32 the camera caves multiply by
    NAME = 'Resolution Patch - 3440x1440'

    def constant(self, scale):
        writes = dict(compile_patches(SPARTAN, [self.NAME], '01.02', SEGMENTS, fov_scale=scale))
        return struct.unpack('<f', writes[self.K_OFFSET])[0]

    def test_unscaled_k_is_the_shape_of_the_screen(self):
        self.assertEqual(self.constant(1.0), 3440 / 1440 / (16 / 9))  # 1.34375, exact in float32

    def test_scale_multiplies_k_it_does_not_replace_it(self):
        base = self.constant(1.0)
        for scale in (0.5, 0.8, 1.1, 1.25, 1.5):
            self.assertEqual(self.constant(scale), struct.unpack('<f', struct.pack('<f', base * scale))[0], scale)

    def test_scale_is_clamped_and_nan_is_ignored(self):
        base = self.constant(1.0)
        self.assertEqual(self.constant(9.0), self.constant(1.5))
        self.assertEqual(self.constant(0.01), self.constant(0.5))
        self.assertEqual(self.constant(float('nan')), base)

    def test_only_the_k_constant_changes(self):
        plain = compile_patches(SPARTAN, [self.NAME], '01.02', SEGMENTS)
        scaled = compile_patches(SPARTAN, [self.NAME], '01.02', SEGMENTS, fov_scale=1.2)
        self.assertEqual(len(plain), len(scaled))
        self.assertEqual([i for i, (a, b) in enumerate(zip(plain, scaled)) if a != b],
                         [i for i, (offset, _) in enumerate(plain) if offset == self.K_OFFSET])

    def test_entries_without_a_camera_cave_are_untouched(self):
        for name in ('Resolution Patch - 1920x1200', 'Resolution Patch - 4K'):
            self.assertEqual(compile_patches(SPARTAN, [name], '01.02', SEGMENTS),
                             compile_patches(SPARTAN, [name], '01.02', SEGMENTS, fov_scale=1.3), name)


class FovScaleOptionTests(unittest.TestCase):
    def test_ini_percent_and_plain_values(self):
        self.assertEqual(g.fov_scale({'fov_scale': '110'}, {}), 1.1)
        self.assertEqual(g.fov_scale({'fov_scale': '1.25'}, {}), 1.25)
        self.assertEqual(g.fov_scale({'fov_scale': '100'}, {}), 1.0)

    def test_environment_wins_over_the_ini(self):
        self.assertEqual(g.fov_scale({'fov_scale': '110'}, {'SPARTAN_FOV_SCALE': '90'}), 0.9)

    def test_unset_or_bad_is_neutral(self):
        for ini in ({}, {'fov_scale': ''}, {'fov_scale': 'wide'}, {'fov_scale': 'nan'}, {'fov_scale': 'inf'},
                    {'fov_scale': '-5'}, {'fov_scale': '0'}):
            self.assertEqual(g.fov_scale(ini, {}), 1.0, ini)


if __name__ == '__main__':
    unittest.main()
