"""The launcher's ringfit.ini editing and option tables: python tests/launcher_test.py"""
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from launcher import options as opt      # noqa: E402
from launcher import settings            # noqa: E402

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

    def test_describe_bind(self):
        self.assertEqual(opt.describe_bind(None), 'Default')
        self.assertEqual(opt.describe_bind('key:e, pad:default'), 'E')
        self.assertEqual(opt.describe_bind('none'), 'Unbound')


if __name__ == '__main__':
    unittest.main()
