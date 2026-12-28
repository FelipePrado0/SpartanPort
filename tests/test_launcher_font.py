"""The title font (Cinzel Black): the packages ship it with its license."""
import unittest

from paths import ROOT


class FontFileTest(unittest.TestCase):
    def test_windows_package_ships_the_font(self):
        script = (ROOT / 'packaging' / 'windows' / 'package.sh').read_text(encoding='utf-8')
        copies = [line for line in script.splitlines()
                  if 'launcher/Cinzel-Black.ttf' in line and '"$dest/launcher/"' in line]
        self.assertTrue(copies, 'package.sh must copy launcher/Cinzel-Black.ttf into $dest/launcher/')

    def test_packages_ship_the_font_license(self):
        # SIL OFL 1.1: the license text travels with the font.
        self.assertTrue((ROOT / 'launcher' / 'OFL-Cinzel.txt').is_file())
        for script, dest in (('windows/package.sh', '"$dest/launcher/"'), ('linux/build.sh', '$share/launcher/')):
            text = (ROOT / 'packaging' / script).read_text(encoding='utf-8')
            self.assertTrue([line for line in text.splitlines() if 'launcher/OFL-Cinzel.txt' in line and dest in line], script)

    def test_linux_package_ships_the_font(self):
        script = (ROOT / 'packaging' / 'linux' / 'build.sh').read_text(encoding='utf-8')
        copies = [line for line in script.splitlines()
                  if 'launcher/Cinzel-Black.ttf' in line and '$share/launcher/' in line]
        self.assertTrue(copies, 'build.sh must copy launcher/Cinzel-Black.ttf into $share/launcher/')


if __name__ == '__main__':
    unittest.main()
