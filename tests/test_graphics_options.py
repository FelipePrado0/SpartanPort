import json
import re
import tempfile
import unittest
from pathlib import Path

import paths  # noqa: F401 (puts scripts/ on sys.path)
import graphics_options as g


class GraphicsOptionsTest(unittest.TestCase):
    def test_glyphs_and_anisotropy_survive_restart_and_recover_after_failure(self):
        options, _ = g.prepare(self.ini, self.state, environment={'SPARTAN_GLYPH_STYLE': 'xbox'})
        self.assertEqual(options['glyph_style'], 'xbox')
        g.write_keys(self.ini, {'glyph_style': 'keyboard', 'anisotropy': '16', 'restart_unconfirmed': '1'})
        options, reverted = g.prepare(self.ini, self.state, environment={'SPARTAN_GLYPH_STYLE': 'xbox'})
        self.assertFalse(reverted)
        self.assertEqual(g.environment(options)['SPARTAN_GLYPH_STYLE'], 'keyboard')
        self.assertEqual(g.environment(options)['SPARTAN_ANISOTROPY'], '16')
        restored, reverted = g.prepare(self.ini, self.state)
        self.assertTrue(reverted)
        self.assertEqual((restored['glyph_style'], restored['anisotropy']), ('xbox', '0'))

    def test_invalid_glyphs_and_anisotropy_fall_back_to_defaults(self):
        options = g.startup_options({'glyph_style': 'bad', 'anisotropy': '3'})
        self.assertEqual((options['glyph_style'], options['anisotropy']), ('off', '0'))

    def test_monitor_and_hdr_are_shared_and_recovered_after_a_failed_restart(self):
        self.ini.write_text('monitor=0\nhdr=0\n', encoding='utf-8')
        good, _ = g.prepare(self.ini, self.state)
        self.assertEqual(g.environment(good)['SPARTAN_MONITOR'], '0')
        g.write_keys(self.ini, {'monitor': '2', 'hdr': '1', 'restart_unconfirmed': '1'})
        tried, reverted = g.prepare(self.ini, self.state)
        self.assertFalse(reverted)
        self.assertEqual(g.environment(tried)['SPARTAN_HDR'], '1')
        restored, reverted = g.prepare(self.ini, self.state)
        self.assertTrue(reverted)
        self.assertEqual((restored['monitor'], restored['hdr']), ('0', '0'))

    def test_legacy_launch_choices_are_migrated_once_and_ini_wins_on_restart(self):
        options, _ = g.prepare(self.ini, self.state, environment={'SPARTAN_MONITOR': '2', 'SPARTAN_HDR': '1'})
        self.assertEqual((options['monitor'], options['hdr']), ('2', '1'))
        g.write_keys(self.ini, {'monitor': '0', 'hdr': '0'})
        options, _ = g.prepare(self.ini, self.state, environment={'SPARTAN_MONITOR': '2', 'SPARTAN_HDR': '1'})
        self.assertEqual((options['monitor'], options['hdr']), ('0', '0'))

    def test_invalid_monitor_and_hdr_fall_back_safely(self):
        for value in ('-1', 'bad', '2147483648', '1' * 100, '²'):
            self.assertEqual(g.startup_options({'monitor': value})['monitor'], '')
        self.assertEqual(g.startup_options({'hdr': 'bad'})['hdr'], '0')

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.ini = Path(self.temp.name) / 'spartanport.ini'
        self.state = Path(self.temp.name) / 'state.json'

    def tearDown(self):
        self.temp.cleanup()

    def test_defaults_and_invalid_values(self):
        self.ini.write_text(
            'render_resolution=invalid\nengine_fps=300\nstale_readback=yes\n',
            encoding='utf-8',
        )
        options, reverted = g.prepare(self.ini, self.state)
        self.assertFalse(reverted)
        self.assertEqual(
            options,
            {
                'render_resolution': 'native',
                'engine_fps': '120',
                'deferred_readback': '1',
                'stale_readback': '1',
                'async_shaders': '1',
                'monitor': '',
                'hdr': '0',
                'glyph_style': 'off',
                'anisotropy': '0',
            },
        )

    def test_corrupt_state_file_preserves_current_settings(self):
        self.ini.write_text(
            'render_resolution=1440p\nengine_fps=240\n',
            encoding='utf-8',
        )
        self.state.write_text('{invalid json', encoding='utf-8')

        options, reverted = g.prepare(self.ini, self.state)

        self.assertFalse(reverted)
        self.assertEqual(options['render_resolution'], '1440p')
        self.assertEqual(options['engine_fps'], '240')

    def test_corrupt_state_file_preserves_current_settings(self):
        self.ini.write_text('render_resolution=1440p\nengine_fps=240\n', encoding='utf-8')
        self.state.write_text('{invalid json', encoding='utf-8')

        options, reverted = g.prepare(self.ini, self.state)

        self.assertFalse(reverted)
        self.assertEqual(options['render_resolution'], '1440p')
        self.assertEqual(options['engine_fps'], '240')

    def test_8k_selection_replaces_previous_resolution(self):
        options = g.startup_options({'render_resolution': '8K'})
        self.assertEqual(options['render_resolution'], '8K')
        self.assertEqual(g.SIZES['8K'], (7680, 4320))
        self.assertEqual(g.resolution_label('8K'), '8K · 7680 × 4320 · 16:9 (beta)')
        names = g.patch_names(['Resolution Patch - 4K', g.TEXTURE_FIX], options)
        self.assertEqual([n for n in names if n.startswith(g.RESOLUTION_PREFIX)],
                         ['Resolution Patch - 8K'])
        self.assertNotIn(g.TEXTURE_FIX, names)

    def test_write_keys_keeps_other_lines(self):
        self.ini.write_text(
            '# comment\nshow_fps=1\nengine_fps=60\n',
            encoding='utf-8',
        )
        g.write_keys(self.ini, {'engine_fps': '240', 'vsync': '0'})
        self.assertEqual(
            self.ini.read_text(encoding='utf-8'),
            '# comment\nshow_fps=1\nengine_fps=240\nvsync=0\n',
        )

    def test_unconfirmed_restart_is_tried_once_then_reverted(self):
        self.ini.write_text(
            'render_resolution=1440p\nengine_fps=120\n',
            encoding='utf-8',
        )
        good, _ = g.prepare(self.ini, self.state)
        g.write_keys(
            self.ini,
            {
                'render_resolution': '4K',
                'engine_fps': '240',
                'restart_unconfirmed': '1',
            },
        )

        tried, reverted = g.prepare(self.ini, self.state)
        self.assertFalse(reverted)
        self.assertEqual(
            (tried['render_resolution'], tried['engine_fps']),
            ('4K', '240'),
        )

        back, reverted = g.prepare(self.ini, self.state)
        self.assertTrue(reverted)
        self.assertEqual(back, good)

        ini = g.read_ini(self.ini)
        self.assertEqual(
            (ini['render_resolution'], ini['restart_unconfirmed']),
            ('1440p', '0'),
        )

    def test_confirmed_restart_becomes_the_last_good(self):
        g.prepare(self.ini, self.state)
        g.write_keys(
            self.ini,
            {'engine_fps': '240', 'restart_unconfirmed': '1'},
        )
        g.prepare(self.ini, self.state)
        g.write_keys(self.ini, {'restart_unconfirmed': '0'})
        g.prepare(self.ini, self.state)

        self.assertEqual(
            json.loads(self.state.read_text())['last_good']['engine_fps'],
            '240',
        )

    def test_patch_names(self):
        launcher = [
            'Bug Fix - Texture Corruption Fix',
            'Frame Rate Patch - 120 FPS',
            'Skip Any Video With X Button',
        ]
        options = g.startup_options(
            {'render_resolution': '1440p', 'engine_fps': '240'}
        )
        self.assertEqual(
            g.patch_names(launcher, options),
            [
                'Skip Any Video With X Button',
                'Resolution Patch - 1440p',
                'Frame Rate Patch - 240 FPS',
            ],
        )

        # The engine rate changes live (in-game menu, R3 + L1 + R1): every launch takes the
        # highest frame rate patch, even for 60 or 100 FPS.
        native = g.startup_options({'engine_fps': '60'})
        self.assertEqual(
            g.patch_names(
                ['Resolution Patch - 4K', 'Skip Any Video With X Button'],
                native,
            ),
            [
                'Bug Fix - Texture Corruption Fix',
                'Skip Any Video With X Button',
                'Frame Rate Patch - 240 FPS',
            ],
        )
        self.assertEqual(g.startup_options({'engine_fps': '100'})['engine_fps'], '100')

    def test_resolution_labels_show_the_size_and_aspect_ratio(self):
        self.assertEqual(g.resolution_label('native'), 'Native · 1920 × 1080 · 16:9')
        self.assertEqual(g.resolution_label('480p'), '480p · 854 × 480 · 16:9')
        self.assertEqual(g.resolution_label('900p'), '900p · 1600 × 900 · 16:9')
        self.assertEqual(g.resolution_label('3440x1440'), '3440 × 1440 · 21:9')  # confirmed in game: not beta
        self.assertEqual(g.resolution_label('2560x1080'), '2560 × 1080 · 21:9 (beta)')
        self.assertEqual(g.resolution_label('5120x1440'), '5120 × 1440 · 32:9')
        self.assertEqual(g.resolution_label('2560x1600'), '2560 × 1600 · 16:10')
        self.assertEqual(g.resolution_label('1280x800'), '1280 × 800 · 16:10')  # the Steam Deck's screen, tested
        self.assertEqual(g.resolution_label('1280x960'), '1280 × 960 · 4:3')
        self.assertEqual(g.resolution_label('1920x1440'), '1920 × 1440 · 4:3')
        self.assertEqual(g.resolution_label('2048x1536'), '2048 × 1536 · 4:3 (beta)')
        self.assertEqual(g.resolution_label('3840x1080'), '3840 × 1080 · 32:9')  # a mod's size, not beta
        self.assertEqual(g.resolution_label('1600x1200'), '1600 × 1200 · 4:3')
        self.assertEqual(g.resolution_label('custom'), 'custom')
        # Only the sizes nobody has confirmed in game are beta; the 16:9 ones are not.
        self.assertEqual([r for r in g.RESOLUTIONS if g.resolution_label(r).endswith('(beta)')],
                         list(g.BETA_RESOLUTIONS))

    def test_every_built_in_resolution_has_a_patch(self):
        import patches
        xml = Path(__file__).resolve().parent.parent / 'patches' / 'CUSA01623.xml'
        self.assertEqual(sorted(r for r in g.RESOLUTIONS if r != 'native'), sorted(patches.resolution_names([xml])))

    def test_900p_is_the_built_in_size_between_720p_and_1440p(self):
        # #238: 900p (1600x900) sits between 720p and 1440p, with its own resolution patch.
        self.assertEqual(g.RESOLUTIONS.index('900p'), 3)
        self.assertEqual(g.SIZES['900p'], (1600, 900))
        import xml.etree.ElementTree as ET
        xml = Path(__file__).resolve().parent.parent / 'patches' / 'CUSA01623.xml'
        names = {m.get('Name') for m in ET.parse(xml).getroot().iter('Metadata')}
        self.assertIn('Resolution Patch - 900p', names)

    def test_resolutions_of_enabled_mods(self):
        # A mod's "Resolution Patch - <size>" is a render resolution only while its mod is on.
        self.assertEqual(g.resolutions(), g.RESOLUTIONS)
        self.assertEqual(g.resolutions(['3840x1080', '4K']), g.RESOLUTIONS + ('3840x1080',))
        ini = {'render_resolution': '3840x1080', 'engine_fps': '60'}
        self.assertEqual(g.startup_options(ini)['render_resolution'], 'native')
        options = g.startup_options(ini, ['3840x1080'])
        self.assertEqual(options['render_resolution'], '3840x1080')
        self.assertEqual(g.patch_names(['Bug Fix - Texture Corruption Fix'], options),
                         ['Resolution Patch - 3840x1080', 'Frame Rate Patch - 240 FPS'])

    def test_a_confirmed_mod_resolution_is_restored_while_its_mod_is_on(self):
        with tempfile.TemporaryDirectory() as folder:
            ini, state = Path(folder) / 'spartanport.ini', Path(folder) / 'state.json'
            g.write_keys(ini, {'render_resolution': '3840x1080', 'engine_fps': '60'})
            tried, _ = g.prepare(ini, state, ['3840x1080'])
            self.assertEqual(tried['render_resolution'], '3840x1080')
            g.write_keys(ini, {'render_resolution': '4K', 'restart_unconfirmed': '1'})
            self.assertEqual(g.prepare(ini, state, ['3840x1080'])[0]['render_resolution'], '4K')  # attempt
            options, reverted = g.prepare(ini, state, ['3840x1080'])  # the restart never confirmed
            self.assertTrue(reverted)
            self.assertEqual(options['render_resolution'], '3840x1080')

    def test_engine_rate_100_for_100hz_displays(self):
        self.assertIn(100, g.ENGINE_FPS)
        options = g.startup_options({'render_resolution': 'native', 'engine_fps': '100'})
        self.assertEqual(options['engine_fps'], '100')
        # 100 is written live over the 240 FPS patch (spartanport_settings.cpp SyncEngineFps).
        self.assertEqual(g.patch_names(['Bug Fix - Texture Corruption Fix'], options),
                         ['Bug Fix - Texture Corruption Fix', 'Frame Rate Patch - 240 FPS'])
        for saved in ('90', '75', '30', '240'):  # the in-game slider's rates
            self.assertEqual(g.startup_options({'engine_fps': saved})['engine_fps'], saved)
        for saved in ('29', '241', '-60', 'ninety', '75.5'):
            self.assertEqual(g.startup_options({'engine_fps': saved})['engine_fps'], '120')

    def test_engine_rate_180_for_high_refresh_displays(self):
        self.assertEqual(g.ENGINE_FPS, (60, 100, 120, 144, 180, 240))
        options = g.startup_options({'render_resolution': 'native', 'engine_fps': '180'})
        self.assertEqual(options['engine_fps'], '180')
        self.assertIn('Frame Rate Patch - 240 FPS', g.patch_names([], options))

    def test_engine_rate_144_for_144hz_displays(self):
        self.assertIn(144, g.ENGINE_FPS)
        options = g.startup_options({'render_resolution': 'native', 'engine_fps': '144'})
        self.assertEqual(options['engine_fps'], '144')
        self.assertEqual(g.patch_names(['Bug Fix - Texture Corruption Fix'], options),
                         ['Bug Fix - Texture Corruption Fix', 'Frame Rate Patch - 240 FPS'])

    def test_applied_engine_fps(self):
        self.assertEqual(
            g.applied_engine_fps(
                ['Skip Any Video With X Button', 'Frame Rate Patch - 240 FPS']
            ),
            240,
        )
        self.assertEqual(
            g.applied_engine_fps(['Frame Rate Patch - 120 FPS']),
            120,
        )
        self.assertEqual(
            g.applied_engine_fps(['Frame Rate Patch - 100 FPS']),
            100,
        )
        self.assertEqual(g.applied_engine_fps(['Frame Rate Patch - 144 FPS']), 144)
        self.assertEqual(
            g.applied_engine_fps(['Bug Fix - Texture Corruption Fix']),
            60,
        )
        self.assertEqual(g.applied_engine_fps([]), 60)

    def test_environment(self):
        env = g.environment(
            g.startup_options({'stale_readback': '0'})
        )
        self.assertEqual(
            env,
            {
                'SPARTAN_DEFERRED_READBACK': '1',
                'SPARTAN_STALE_READBACK': '0',
                'SPARTAN_ASYNC_SHADERS': '1',
                'SPARTAN_MONITOR': '',
                'SPARTAN_HDR': '0',
                'SPARTAN_GLYPH_STYLE': 'off',
                'SPARTAN_ANISOTROPY': '0',
            },
        )


class WindowSizeTest(unittest.TestCase):
    def test_the_game_knows_the_launcher_sizes(self):
        """gpu/shim/spartanport_graphics.h ResolutionSizes, which sizes the window, matches SIZES."""
        header = (paths.ROOT / 'gpu' / 'shim' / 'spartanport_graphics.h').read_text(encoding='utf-8')
        found = {name: (int(w), int(h)) for name, w, h in re.findall(r'\{"(\w+)", \{(\d+), (\d+)\}\}', header)}
        self.assertEqual(found, g.SIZES)



class AspectRatioTest(unittest.TestCase):
    """The launcher's Aspect ratio filter: the render resolutions of one aspect ratio."""

    def test_aspect_of_a_resolution(self):
        self.assertEqual([g.aspect_of(r) for r in ('native', '720p', '1360x768', '1280x800', '3440x1440',
                                                   '5120x1440', '1280x960', '5120x2160')],
                         ['16:9', '16:9', '16:9', '16:10', '21:9', '32:9', '4:3', '21:9'])
        self.assertEqual(g.aspect_of('1280x1024'), '5:4')  # a mod's size outside the named ones

    def test_aspects_in_a_fixed_order_with_the_others_last(self):
        self.assertEqual(g.aspects(g.RESOLUTIONS), ['16:9', '16:10', '21:9', '32:9', '48:9', '4:3', '9:16', '3:4', '5:8'])
        self.assertEqual(g.resolutions_for('48:9', g.RESOLUTIONS), ['11520x2160'])  # #719
        self.assertEqual(g.resolutions_for('9:16', g.RESOLUTIONS), ['1080x1920'])  # #591
        self.assertEqual(g.resolutions_for('3:4', g.RESOLUTIONS), ['1080x1440'])
        self.assertEqual(g.resolutions_for('5:8', g.RESOLUTIONS), ['1200x1920'])
        self.assertEqual(g.aspects(g.resolutions(('1280x1024',))), ['16:9', '16:10', '21:9', '32:9', '48:9', '4:3', '9:16', '3:4', '5:4', '5:8'])

    def test_resolutions_of_an_aspect_smallest_first_native_on_top(self):
        self.assertEqual(g.resolutions_for('16:9', g.RESOLUTIONS),
                         ['native', '480p', '720p', '1360x768', '900p', '1440p', '1800p', '4K', '5120x2880', '8K'])
        self.assertEqual(g.resolutions_for('16:10', g.RESOLUTIONS), ['1280x800', '1440x900', '1920x1200', '2560x1600', '2880x1800'])
        self.assertEqual(g.resolutions_for('4:3', g.RESOLUTIONS),
                         ['1280x960', '1440x1080', '1920x1440', '2048x1536', '2560x1920'])

    def test_switching_aspect_keeps_the_closest_size(self):
        self.assertEqual(g.closest_resolution('16:10', '1440p', g.RESOLUTIONS), '2560x1600')
        self.assertEqual(g.closest_resolution('4:3', 'native', g.RESOLUTIONS), '1440x1080')
        self.assertEqual(g.closest_resolution('16:9', '1280x800', g.RESOLUTIONS), '1360x768')
        self.assertEqual(g.closest_resolution('16:10', '1440x900', g.RESOLUTIONS), '1440x900')  # already of it

    def test_labels_without_the_aspect_ratio_for_the_filtered_list(self):
        self.assertEqual(g.resolution_label('1800p', aspect=False), '1800p · 3200 × 1800')
        self.assertEqual(g.resolution_label('2560x1080', aspect=False), '2560 × 1080 (beta)')
        self.assertEqual(g.resolution_label('1800p'), '1800p · 3200 × 1800 · 16:9')  # elsewhere it stays


class SteamDeckTest(unittest.TestCase):
    """The Steam Deck starts at its own 1280 x 800 screen (#855); everything else stays native."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.dmi = Path(self.temp.name)

    def tearDown(self):
        self.temp.cleanup()

    def dmi_names(self, vendor, product):
        (self.dmi / 'sys_vendor').write_text(vendor + '\n', encoding='utf-8')
        (self.dmi / 'product_name').write_text(product + '\n', encoding='utf-8')

    def test_lcd_and_oled_models_default_to_1280x800(self):
        for product in ('Jupiter', 'Galileo'):
            with self.subTest(product=product):
                self.dmi_names('Valve', product)
                self.assertTrue(g.steam_deck(self.dmi))
                self.assertEqual(g.default_render_resolution(self.dmi), '1280x800')

    def test_other_machines_stay_native(self):
        self.dmi_names('LENOVO', 'Jupiter')
        self.assertEqual(g.default_render_resolution(self.dmi), 'native')
        self.dmi_names('Valve', 'Other')
        self.assertEqual(g.default_render_resolution(self.dmi), 'native')

    def test_no_dmi_names_stays_native(self):  # Windows, containers, macOS
        self.assertFalse(g.steam_deck(self.dmi / 'missing'))
        self.assertEqual(g.default_render_resolution(self.dmi / 'missing'), 'native')

    def test_the_default_resolution_is_a_built_in_one(self):
        self.assertIn(g.STEAM_DECK_RESOLUTION, g.RESOLUTIONS)
        self.assertIn(g.STEAM_DECK_RESOLUTION, g.TESTED_RESOLUTIONS)
        self.assertEqual(g.aspect_of(g.STEAM_DECK_RESOLUTION), '16:10')

    def test_upscale_render_size_follows_the_preset_scale(self):
        # Native AA (0), Quality (1), Balanced (2), Performance (3), Ultra Performance (4), Ultra Quality (5)
        self.assertEqual(g.upscale_render_size(1, (1920, 1080)), (1280, 720))
        self.assertEqual(g.upscale_render_size(2, (1920, 1080)), (1130, 636))
        self.assertEqual(g.upscale_render_size(3, (1920, 1080)), (960, 540))
        self.assertEqual(g.upscale_render_size(4, (1920, 1080)), (640, 360))
        self.assertEqual(g.upscale_render_size(5, (1920, 1080)), (1476, 830))
        self.assertEqual(g.upscale_render_size(4, (1280, 720)), (640, 360))
        for preset in range(6):
            w, h = g.upscale_render_size(preset, (2560, 1440))
            self.assertEqual((w % 2, h % 2), (0, 0))
        self.assertIsNone(g.upscale_render_size(9, (1920, 1080)))
        self.assertIsNone(g.upscale_render_size('x', (1920, 1080)))

    def test_upscale_render_size_matches_the_shared_table(self):
        # tests/upscale_render_sizes.txt: the launcher (Rust) and the game's menus (C++) read it too.
        table = Path(__file__).with_name('upscale_render_sizes.txt').read_text().splitlines()
        rows = [list(map(int, line.split())) for line in table if line.strip() and not line.startswith('#')]
        self.assertGreaterEqual(len(rows), 10)
        for preset, ow, oh, rw, rh in rows:
            self.assertEqual(g.upscale_render_size(preset, (ow, oh)), (rw, rh), (preset, ow, oh))

    def test_upscale_render_size_goes_above_the_games_1080p(self):
        self.assertEqual(g.upscale_render_size(5, (2560, 1440)), (1970, 1108))
        self.assertEqual(g.upscale_render_size(1, (3840, 2160)), (2560, 1440))
        self.assertEqual(g.upscale_render_size(5, (3840, 2160)), (2954, 1662))

    def test_the_scene_is_never_the_display_size(self):
        # At the game's own 1920x1080 (or the output size) the game composites straight into the
        # display buffer, before the upscaler can run: 2 pixels short instead.
        self.assertEqual(g.upscale_render_size(0, (1920, 1080)), (1904, 1072))
        self.assertEqual(g.upscale_render_size(0, (2560, 1440)), (2558, 1438))
        self.assertEqual(g.upscale_render_size(0, (3840, 2160)), (3838, 2158))
        self.assertEqual(g.upscale_render_size(3, (3840, 2160)), (1904, 1072))

    def test_upscaler_output_is_the_chosen_render_resolution(self):
        on = {'SPARTAN_EXPERIMENTAL_UPSCALER': '1'}
        ini = {'upscaler': 'fsr3', 'preset': '1', 'render_resolution': '1440p', 'output_res': '1280x720'}
        self.assertEqual(g.upscaler_render_size(ini, on), (1706, 960, (2560, 1440)))
        self.assertEqual(g.upscaler_render_size({**ini, 'render_resolution': 'native'}, on), (1280, 720, (1920, 1080)))
        self.assertEqual(g.upscaler_render_size({**ini, 'preset': '0'}, on), (2558, 1438, (2560, 1440)))
        self.assertIsNone(g.upscaler_render_size(ini, {}))
        self.assertIsNone(g.upscaler_render_size({**ini, 'upscaler': 'off'}, on))

    def test_resolution_patch_for_any_size_matches_the_built_in_ones(self):
        builtin = (Path(__file__).resolve().parents[1] / 'patches' / 'CUSA01623.xml').read_text(encoding='utf-8')
        lines = lambda text: re.findall(r'<Line [^>]*/>', text)
        for name, size in (('720p', (1280, 720)), ('1440p', (2560, 1440)), ('4K', (3840, 2160)),
                           ('8K', (7680, 4320))):
            block = re.search(rf'Name="Resolution Patch - {name}".*?</Metadata>', builtin, re.S)
            self.assertEqual(lines(g.resolution_patch_xml(*size)), lines(block.group(0)), name)
        self.assertIn('Name="Resolution Patch - 1280x720"', g.resolution_patch_xml(1280, 720))

    def test_resolution_patch_takes_the_smallest_template_that_fits(self):
        # The Video Arena (0x7cd918) grows with the template: 2.25 GiB up to 1080p, then 1440p, 4K, 8K.
        arena = lambda xml: re.search(r'Address="0x007cd918" Value="([0-9a-f]+)"', xml).group(1)
        self.assertEqual(arena(g.resolution_patch_xml(1918, 1078)), '00000090')
        self.assertEqual(arena(g.resolution_patch_xml(1970, 1108)), '000000b0')
        self.assertEqual(arena(g.resolution_patch_xml(2954, 1662)), '000000f0')
        self.assertEqual(arena(g.resolution_patch_xml(5118, 2878)), '000000ff')
        xml = g.resolution_patch_xml(2954, 1662)
        for value in ('8a0b0000', '7e060000', '8a0b', '7e06', 'c5050000', '3f030000'):
            self.assertIn(f'Value="{value}"', xml)

if __name__ == '__main__':
    unittest.main()
