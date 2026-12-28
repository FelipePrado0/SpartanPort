"""The packages keep the settings the player has in the port folder."""
import unittest

from paths import ROOT


class PortableSettingsMigrationTest(unittest.TestCase):
    def test_packaging_scripts_preserve_portable_files(self):
        package_sh = (ROOT / 'packaging/windows/package.sh').read_text(encoding='utf-8')
        self.assertIn('! -name settings.json ! -name game_icon.ico', package_sh)
        self.assertIn('-o -iname settings.json \\\n    -o -iname game_icon.ico', package_sh)

        smoke_test = (ROOT / 'packaging/windows/smoke-test.ps1').read_text(encoding='utf-8')
        self.assertIn("'settings.json', 'game_icon.ico'", smoke_test)


if __name__ == '__main__':
    unittest.main()
