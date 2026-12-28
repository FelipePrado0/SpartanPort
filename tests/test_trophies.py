# SPDX-License-Identifier: GPL-2.0-or-later
"""The saves folder the AppImage gives the game (packaging/linux/AppRun), where the trophy texts go."""

import os
import shutil
import sys
import tempfile
import unittest
from pathlib import Path


class TrophyEnvironmentAndPersistence(unittest.TestCase):
    def setUp(self):
        self.folder = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, str(self.folder), True)

    @unittest.skipIf(sys.platform == 'win32', 'AppRun is Linux/POSIX only')
    def test_apprun_environment_default_xdg(self):
        import subprocess
        root = Path(__file__).resolve().parent.parent
        appdir = self.folder / 'AppDir'
        share = appdir / 'usr' / 'share' / 'spartanport'
        share.mkdir(parents=True)
        launcher_bin = share / 'spartanport-launcher'
        launcher_bin.write_text('#!/bin/sh\necho SPARTAN_DATA_DIR=$SPARTAN_DATA_DIR\necho SPARTAN_USER_DIR=$SPARTAN_USER_DIR\n')
        launcher_bin.chmod(0o755)

        apprun = appdir / 'AppRun'
        apprun.write_text((root / 'packaging/linux/AppRun').read_text())
        apprun.chmod(0o755)

        env = os.environ.copy()
        fake_home = self.folder / 'fake_home'
        fake_home.mkdir()
        env['HOME'] = str(fake_home)
        env.pop('SPARTAN_DATA_DIR', None)
        env.pop('SPARTAN_USER_DIR', None)
        env.pop('XDG_DATA_HOME', None)

        res = subprocess.run([str(apprun)], env=env, capture_output=True, text=True, check=True)
        lines = dict(l.split('=', 1) for l in res.stdout.strip().splitlines() if '=' in l)

        expected_data = str(fake_home / '.local' / 'share' / 'spartanport')
        expected_user = str(fake_home / '.local' / 'share' / 'spartanport' / 'user')
        self.assertEqual(lines['SPARTAN_DATA_DIR'], expected_data)
        self.assertEqual(lines['SPARTAN_USER_DIR'], expected_user)
        self.assertTrue(Path(expected_user).is_dir())

    @unittest.skipIf(sys.platform == 'win32', 'AppRun is Linux/POSIX only')
    def test_apprun_environment_paths_with_spaces(self):
        import subprocess
        root = Path(__file__).resolve().parent.parent
        space_home = self.folder / 'User With Spaces'
        space_home.mkdir()

        appdir = self.folder / 'AppDir'
        share = appdir / 'usr' / 'share' / 'spartanport'
        share.mkdir(parents=True)
        launcher_bin = share / 'spartanport-launcher'
        launcher_bin.write_text('#!/bin/sh\necho SPARTAN_USER_DIR=$SPARTAN_USER_DIR\n')
        launcher_bin.chmod(0o755)

        apprun = appdir / 'AppRun'
        apprun.write_text((root / 'packaging/linux/AppRun').read_text())
        apprun.chmod(0o755)

        env = os.environ.copy()
        env['HOME'] = str(space_home)
        env.pop('SPARTAN_DATA_DIR', None)
        env.pop('SPARTAN_USER_DIR', None)
        env.pop('XDG_DATA_HOME', None)

        res = subprocess.run([str(apprun)], env=env, capture_output=True, text=True, check=True)
        lines = dict(l.split('=', 1) for l in res.stdout.strip().splitlines() if '=' in l)

        expected_space_user = str(space_home / '.local' / 'share' / 'spartanport' / 'user')
        self.assertEqual(lines['SPARTAN_USER_DIR'], expected_space_user)
        self.assertTrue(Path(expected_space_user).is_dir())

    @unittest.skipIf(sys.platform == 'win32', 'AppRun is Linux/POSIX only')
    def test_apprun_preserves_external_spartan_user_dir(self):
        import subprocess
        root = Path(__file__).resolve().parent.parent
        custom_external = self.folder / 'external_user_dir'
        custom_external.mkdir()

        appdir = self.folder / 'AppDir'
        share = appdir / 'usr' / 'share' / 'spartanport'
        share.mkdir(parents=True)
        launcher_bin = share / 'spartanport-launcher'
        launcher_bin.write_text('#!/bin/sh\necho SPARTAN_USER_DIR=$SPARTAN_USER_DIR\n')
        launcher_bin.chmod(0o755)

        apprun = appdir / 'AppRun'
        apprun.write_text((root / 'packaging/linux/AppRun').read_text())
        apprun.chmod(0o755)

        env = os.environ.copy()
        env['SPARTAN_USER_DIR'] = str(custom_external)

        res = subprocess.run([str(apprun)], env=env, capture_output=True, text=True, check=True)
        lines = dict(l.split('=', 1) for l in res.stdout.strip().splitlines() if '=' in l)
        self.assertEqual(lines['SPARTAN_USER_DIR'], str(custom_external))


if __name__ == '__main__':
    unittest.main()
