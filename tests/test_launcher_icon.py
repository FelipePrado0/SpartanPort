"""The icon the Windows programs and the launcher share."""
import unittest

from paths import ROOT

OWN_ICO = ROOT / 'launcher' / 'spartanport.ico'


class WindowIconTest(unittest.TestCase):
    def test_icon_has_every_windows_size(self):
        sizes = [int.from_bytes(OWN_ICO.read_bytes()[6 + 16 * i:7 + 16 * i], 'little') or 256
                 for i in range(int.from_bytes(OWN_ICO.read_bytes()[4:6], 'little'))]
        self.assertEqual(sorted(sizes), [16, 24, 32, 48, 64, 128, 256])


if __name__ == '__main__':
    unittest.main()
