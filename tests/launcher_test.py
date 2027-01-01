"""The launcher's ringfit.ini editing and option tables: python tests/launcher_test.py"""
import contextlib
import io
import subprocess
import re
import sys
import tempfile
import time
import unittest
import unittest.mock
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from launcher import options as opt      # noqa: E402
from launcher import app, paths, prepare, ringview, settings, setupwin   # noqa: E402

EXAMPLE = '# window_size = 1920x1080\n# fullscreen = 0\n[input]\n# bind_a = key:e\nlang = en-US\n'


class IniTest(unittest.TestCase):
    def test_set_activates_commented_line_in_place(self):
        ini = settings.Ini('x.ini', EXAMPLE)
        ini.set('fullscreen', 1)
        self.assertEqual(ini.lines[1], 'fullscreen = 1')
        self.assertEqual(ini.get('fullscreen'), '1')

    def test_set_rewrites_active_line_and_keeps_others(self):
        ini = settings.Ini('x.ini', EXAMPLE)
        ini.set('lang', 'de')
        self.assertEqual(ini.lines[-1], 'lang = de')
        self.assertEqual(len(ini.lines), 5)

    def test_unknown_key_is_appended_and_prefix_is_read(self):
        ini = settings.Ini('x.ini', 'RFA_FOV = 90\n')
        self.assertEqual(ini.get('fov'), '90')
        ini.set('prompts', 'xbox')
        self.assertEqual(ini.lines[-1], 'prompts = xbox')

    def test_unset_comments_out_and_get_falls_back(self):
        ini = settings.Ini('x.ini', 'bind_a = key:q, pad:default\n')
        ini.unset('bind_a')
        self.assertIsNone(ini.get('bind_a'))
        self.assertEqual(ini.lines[0], '# bind_a = key:q, pad:default')

    def test_unchanged_value_does_not_dirty(self):
        ini = settings.Ini('x.ini', 'fov = 100\n')
        ini.set('fov', 100)
        self.assertFalse(ini.dirty)

    def test_load_copies_example_and_save_round_trips(self):
        with tempfile.TemporaryDirectory() as d:
            (Path(d) / 'ringfit.ini.example').write_text(EXAMPLE)
            ini = settings.Ini.load(d)
            ini.set('output_res', '2560x1080')
            ini.save()
            again = settings.Ini.load(d)
            self.assertEqual(again.get('output_res'), '2560x1080')
            self.assertEqual(again.get('lang'), 'en-US')


class OptionsTest(unittest.TestCase):
    def test_resolution_limits(self):
        self.assertEqual(opt.parse_resolution('3440x1440'), (3440, 1440))
        self.assertIsNone(opt.parse_resolution('640x360'))
        self.assertIsNone(opt.parse_resolution('abc'))

    def test_every_listed_resolution_is_valid_and_has_its_shape(self):
        for shape, sizes in opt.RESOLUTIONS.items():
            for s in sizes:
                self.assertIsNotNone(opt.parse_resolution(s))
                self.assertEqual(opt.aspect_of(s), shape)

    def test_key_names(self):
        self.assertEqual(opt.key_name('W'), 'w')
        self.assertEqual(opt.key_name('Shift_L'), 'lshift')
        self.assertEqual(opt.key_name('KP_5'), 'num5')
        self.assertIsNone(opt.key_name('F1'))
        self.assertIsNone(opt.key_name('F11'))

    def test_bind_parts(self):
        for name, line, keys, pads in (
                ('a', None, None, None), ('a', 'e, space', ['e', 'space'], None), ('a', 'key:e, pad:default', ['e'], None),
                ('a', 'key:e', ['e'], []), ('a', 'none', [], []), ('a', 'pad:east', [], ['east']),
                ('a', 'key:default, pad:l', None, ['l']), ('rstick_up', 'key:i', ['i'], None),
                ('rstick_up', 'none', [], None), ('rstick_up', 'i, pad:none', ['i'], []),
                ('shake', 'g, pad:touchpad', ['g'], ['touchpad'])):
            with self.subTest(name=name, line=line):
                self.assertEqual(opt.split_bind(name, line), (keys, pads))
                self.assertEqual(opt.split_bind(name, opt.join_bind(name, keys, pads)), (keys, pads)
                                 if keys is not None or pads is None else (opt.DEFAULT_KEYS[name].split(', '), pads))

    def test_a_key_change_keeps_the_controllers_input(self):
        keys, pads = opt.split_bind('zr', 'key:f, pad:rpaddle1')
        self.assertEqual(opt.join_bind('zr', ['k'], pads), 'k, pad:rpaddle1')
        self.assertEqual(opt.join_bind('zr', None, ['r']), 'f, x, pad:r')

    def test_describe_bind(self):
        self.assertEqual(opt.describe_keys('a', None), 'Default')
        self.assertEqual(opt.describe_keys('a', 'key:e, space, pad:default'), 'E, space')
        self.assertEqual(opt.describe_keys('a', 'none'), 'Unbound')
        self.assertEqual(opt.describe_pads('a', 'pad:zr'), 'Right trigger')
        self.assertEqual(opt.describe_pads('a', 'none'), 'None')

    def test_inputs_are_the_games(self):
        source = (Path(__file__).resolve().parent.parent / 'runtime' / 'input_map.c').read_text(encoding='utf-8')
        names = source[source.index('pad_names[PAD_COUNT]'):source.index('key_names[KEY_COUNT]')]
        self.assertEqual(set(re.findall(r'"(\w+)"', names)), set(opt.PAD_INPUTS) - {'default', 'none'})
        self.assertEqual(set(opt.DEFAULT_KEYS), {n for n, _ in opt.BINDABLE})


class SectionTest(unittest.TestCase):
    def test_a_new_binding_goes_into_the_input_section(self):
        ini = settings.Ini('x.ini', '[input]\n# rumble = 1\n\n[mods]\n# mods_dir = mods\n')
        ini.set('bind_zr', 'space')
        self.assertEqual(ini.lines, ['[input]', '# rumble = 1', 'bind_zr = space', '', '[mods]', '# mods_dir = mods'])


LINE = 'joycon left=ready right=ready ring=on flex=0.500 tilt=-12.5 lbuttons=400000 rbuttons=1'


class RingTest(unittest.TestCase):
    def test_parse(self):
        s = ringview.parse('joycon left=busy right=ready ring=on flex=1.7 tilt=-12.5 lbuttons=0 rbuttons=101')
        self.assertEqual((s.left, s.right, s.ring, s.flex, s.tilt), ('busy', 'ready', 'on', 1.0, -12.5))
        self.assertEqual(s.buttons, ('A', 'ZL'))
        self.assertTrue(s.ring_ready)
        self.assertEqual(ringview.parse('joycon off').source, 'off')
        for bad in ('', 'usage: ringfit', 'joycon left=ready', LINE.replace('ready', 'magic'), LINE.replace('0.500', 'nan')):
            self.assertIsNone(ringview.parse(bad))

    def test_advice(self):
        def ring(line):
            return ringview.advice(ringview.parse(line))[1][1]
        self.assertEqual(ring(LINE), 'on')
        self.assertEqual(ring(LINE.replace('ring=on', 'ring=absent')), 'wait')
        self.assertEqual(ring(LINE.replace('right=ready', 'right=none')), 'off')
        for source in ('off', 'no_game', 'failed'):
            self.assertEqual(len(ringview.advice(ringview.Status(source=source))), 1)

    def test_monitor(self):
        """A stand-in for ringfit.exe: prints a line, waits for stdin to close, as joycon_status_main does."""
        m = ringview.Monitor()
        m.start(Path('nowhere') / 'ringfit.exe')
        self.assertEqual(m.status.source, 'no_game')
        code = f"import sys; print({LINE!r}, flush=True); sys.stdin.read()"
        with tempfile.TemporaryDirectory() as d:
            real = ringview.subprocess.Popen
            started = []

            def popen(args, **kw):
                started.append(real([sys.executable, '-c', code], **kw))
                return started[-1]
            exe = Path(d) / 'ringfit.exe'
            exe.write_text('')
            with unittest.mock.patch.object(ringview.subprocess, 'Popen', popen):
                m.start(exe)
            self.assertTrue(ringview.wait_for(m, 10, lambda s: s.ring == 'on').ring_ready)
            m.stop()
            self.assertEqual(started[0].poll(), 0)   # it ended by itself, not killed


class SetupTest(unittest.TestCase):
    def test_lines(self):
        self.assertEqual(setupwin.read_line('progress 0.42 Compiling the game\n'), ('progress', 0.42, 'Compiling the game'))
        self.assertEqual(setupwin.read_line('wrong-input update Choose 1.2.0.'), ('error', 'update', 'Choose 1.2.0.'))
        self.assertEqual(setupwin.read_line('Not enough space'), ('text', None, 'Not enough space'))
        self.assertEqual(setupwin.command({'game': 'a b.nup', 'update': ''})[-1], '--game=a b.nup')

    def test_progress_never_goes_back(self):
        out = io.StringIO()
        lines = prepare.Lines(out)
        for value in (0.1, 0.5, 0.3, 0.3, 1):
            lines(value, 'x')
        self.assertEqual(out.getvalue().split('\n')[:-1],
                         ['progress 0.10 x', 'progress 0.50 x', 'progress 1.00 x'])

    def test_first_settings_avoid_languages_without_fonts(self):
        with tempfile.TemporaryDirectory() as d:
            ini, example = Path(d) / 'ringfit.ini', Path(d) / 'example'
            example.write_text(EXAMPLE.replace('lang = en-US', '# lang = de'), encoding='utf-8')
            for locale, fonts, want in (('ko-KR', False, 'en-US'), ('zh_TW.UTF-8', False, 'en-US'),
                                        ('ko-KR', True, None), ('de-DE', False, None), ('', False, None)):
                with contextlib.redirect_stdout(io.StringIO()):
                    prepare.first_settings(ini, example, locale, fonts)
                self.assertEqual(settings.Ini.load(d).get('lang'), want)

    @unittest.skipUnless(sys.platform.startswith('linux'), 'process groups')
    def test_a_cancel_ends_the_tools_too(self):
        from installer import steps
        nested = 'import subprocess, sys; subprocess.Popen(["sleep", "60"], start_new_session=True); ' \
                 'print("up", flush=True); subprocess.run(["sleep", "60"])'
        for own in (False, True):
            p = subprocess.Popen([sys.executable, '-c', nested], stdout=subprocess.PIPE, start_new_session=own)
            p.stdout.readline()
            time.sleep(0.2)
            below = steps.descendants(p.pid)
            self.assertEqual(len(below), 2)
            steps.kill_tree(p)
            p.wait(5)
            p.stdout.close()
            time.sleep(0.3)
            running = [q for q in below if Path(f'/proc/{q}/stat').exists()
                       and Path(f'/proc/{q}/stat').read_text().rpartition(')')[2].split()[0] != 'Z']
            self.assertEqual(running, [])

    def test_built_needs_this_release(self):
        with tempfile.TemporaryDirectory() as d:
            game = Path(d)
            prepare.game_exe(game).write_bytes(b'exe')
            (game / 'romfs-index.bin').write_bytes(b'')
            (game / prepare.STATE).write_text('{"release": "1.0+abc", "exe_size": 3}')
            self.assertTrue(prepare.built(game, '1.0+abc'))
            self.assertFalse(prepare.built(game, '1.1+def'))
            prepare.game_exe(game).write_bytes(b'cut')
            (game / prepare.STATE).write_text('{"release": "1.0+abc", "exe_size": 9}')
            self.assertFalse(prepare.built(game, '1.0+abc'))

    def test_updated_release_does_not_start_the_old_build(self):
        with tempfile.TemporaryDirectory() as d:
            root, game = Path(d) / 'release', Path(d) / 'game'
            root.mkdir(), game.mkdir()
            prepare.game_exe(game).write_bytes(b'exe')
            (game / 'romfs-index.bin').write_bytes(b'')
            (game / prepare.STATE).write_text('{"release": "0.2.0", "exe_size": 3}')
            with unittest.mock.patch.multiple(paths, root=lambda: root, is_release=lambda: True, game_dir=lambda: game):
                (root / 'VERSION').write_text('0.2.0\n')
                self.assertEqual(app.first_game_dir(), game)
                (root / 'VERSION').write_text('0.2.1\n')
                self.assertIsNone(app.first_game_dir())
                self.assertEqual(app.first_game_dir(str(game)), game)   # --game names a folder: taken as it is


if __name__ == '__main__':
    unittest.main()
