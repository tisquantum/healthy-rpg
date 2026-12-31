"""recomplauncher.json against the code it describes: python tests/recomplauncher_test.py

Every setting it writes must be a key runtime/cfg.c knows, with a value the key takes, in the section where the game's
own menu and ringfit.ini.example put it (RecompLauncher reads a key only in the section it names), and every default
must be the game's.
"""
import json
import re
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
from launcher import options as opt   # noqa: E402

DOC = json.loads((ROOT / 'recomplauncher.json').read_text(encoding='utf-8'))
CFG = (ROOT / 'runtime' / 'cfg.c').read_text(encoding='utf-8')
KNOWN = set(re.findall(r'"([A-Z0-9_]+)"', CFG[CFG.index('known[]'):CFG.index('sections[]')]))
SECTIONS = dict(re.findall(r'\{"([A-Z0-9_]+)", "([a-z ]+)"\}', CFG[CFG.index('sections[]'):CFG.index('metas[]')]))
METAS = {k: (d, c) for k, d, c in re.findall(r'\{"([A-Z0-9_]+)", "([^"]*)", (?:"([^"]*)"|NULL)', CFG[CFG.index('metas[]'):])}


def example_sections():
    out, section = {}, None
    for line in (ROOT / 'ringfit.ini.example').read_text(encoding='utf-8').splitlines():
        if line.startswith('['):
            section = line.strip('[]')
        m = re.match(r'#?\s*([a-z0-9_]+) = ', line)
        if m:
            out.setdefault(m[1].upper(), section)
    return out


class ManifestTest(unittest.TestCase):
    def values(self):
        """(section/key, value) of every choice, slider end and default."""
        for s in DOC['settings']:
            for c in s.get('choices', []):
                yield from c['set'].items()
            if 'slider' in s:
                yield from ((s['slider']['key'], s['slider']['format'] % s['slider'][e]) for e in ('min', 'max'))
            yield from s.get('defaults', {}).items()
            yield from s.get('when', {}).items()

    def test_keys_and_sections(self):
        example = example_sections()
        keys = {k for k, _ in self.values()}
        for s in DOC['settings']:
            keys |= {a['key'] for a in s.get('bindings', {}).get('actions', [])}
        for full in keys:
            section, key = full.split('/')
            key = key.upper()
            with self.subTest(key=full):
                self.assertIn(key, KNOWN)
                self.assertEqual(section, SECTIONS.get(key, section))
                if not key.startswith('BIND_'):
                    self.assertEqual(section, example[key])

    def test_values_fit(self):
        for full, value in self.values():
            default, choices = METAS.get(full.split('/')[1].upper(), ('', None))
            if not choices or value == default or full.startswith('input/bind_'):
                continue
            with self.subTest(key=full, value=value):
                span = re.fullmatch(r'(-?[\d.]+)\.\.(-?[\d.]+)', choices)
                if span:
                    self.assertTrue(float(span[1]) <= float(value) <= float(span[2]))
                else:
                    self.assertIn(value, choices.split('|'))

    def test_defaults_are_the_games(self):
        for s in DOC['settings']:
            for full, value in s.get('defaults', {}).items():
                key = full.split('/')[1].upper()
                if key in METAS and not key.startswith('BIND_'):
                    self.assertEqual(value, METAS[key][0], full)

    def test_resolution_switches_the_patch(self):
        """The launcher's rule: any size but the game's own needs patch_output (runtime/resolution.c)."""
        for c in next(s for s in DOC['settings'] if s['id'] == 'output_res')['choices']:
            size = c['set']['display/output_res']
            self.assertIsNotNone(opt.parse_resolution(size))
            self.assertEqual(c['set']['display/patch_output'], str(int(size != opt.GAME_RES)))

    def test_bindings(self):
        b = next(s for s in DOC['settings'] if 'bindings' in s)['bindings']
        self.assertEqual({a['key'] for a in b['actions']}, {'input/bind_' + n for n, _ in opt.BINDABLE})
        for full, keys in next(s for s in DOC['settings'] if 'bindings' in s)['defaults'].items():
            self.assertEqual(keys, opt.DEFAULT_KEYS[full.removeprefix('input/bind_')])
        key_names = (ROOT / 'runtime' / 'input_map.c').read_text(encoding='utf-8')
        for name in b['names'].values():
            name = name.removeprefix('pad:')
            if len(name) > 1 and not re.fullmatch(r'f\d+', name):
                self.assertIn(f'"{name}"', key_names)

    def test_wrong_input_names_are_inputs(self):
        ids = {i['id'] for i in DOC['inputs']}
        source = (ROOT / 'tools' / 'game_source.py').read_text(encoding='utf-8')
        self.assertLessEqual(set(re.findall(r"WrongInput\('(\w+)'", source)), ids)
        used = set(re.findall(r'\{input:(\w+)\}', json.dumps(DOC['prepare'])))
        self.assertEqual(used, ids)


if __name__ == '__main__':
    unittest.main()
