import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

from paths import ROOT
sys.path.insert(0, str(ROOT))
import run


class UnicodePreparationTest(unittest.TestCase):
    def test_captured_preparation_output_uses_utf8_despite_gbk_environment(self):
        with tempfile.TemporaryDirectory() as directory:
            scripts = Path(directory) / 'scripts'
            scripts.mkdir()
            (scripts / 'mods.py').write_text("print('Game\\u00ae/\\u00e7')\n", encoding='utf-8')
            with patch.object(run, 'PORT', Path(directory)), \
                    patch.dict(os.environ, {'PYTHONIOENCODING': 'gbk'}):
                self.assertEqual(run.run_script('mods.py', capture=True), 'Game\u00ae/\u00e7\n')


if __name__ == '__main__':
    unittest.main()
