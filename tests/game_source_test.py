"""tools/game_source.py on made-up copies (no game data): python tests/game_source_test.py (Python 3.14)

A small .nup and a small patched (BKTR) RomFS are built here, with random keys, and must come out as the same packed
image a plain folder with the same files gives.
"""
import hashlib
import io
import json
import os
import struct
import sys
import tempfile
import unittest
from compression import zstd
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import game_source as gs                                                   # noqa: E402
from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes   # noqa: E402

TITLE = 0x0100000000001000
EXEFS = {n: (n * 40).encode() for n in gs.NEEDED}
ROMFS = {'Pack/b.bin': os.urandom(1000), 'Pack/a.bin': b'a' * 4099, 'top.txt': b'x', 'empty': b''}


def packed(files):
    out = b''
    for name in sorted(files, key=str.encode):
        out += b'\0' * (-len(out) % 16) + files[name]
    return out


def expected():
    image = packed(ROMFS)
    return {'title_id': f'{TITLE:016X}', 'version': 0x50000, 'display_version': '1.2.0',
            'exefs_sha256': {n: hashlib.sha256(b).hexdigest() for n, b in EXEFS.items()},
            'romfs': {'size': len(image), 'sha256': hashlib.sha256(image).hexdigest()}}


def make_nup(version=0x50000, title=TITLE, damage=False):
    """One package: root directory with exefs/ and romfs/ (SPEC.md of a55uka/nup)."""
    pool, blob = b'', b''
    dirs, files, children = [], [], []   # dirs: (name, kids) ; kids: ('d'|'f', index)

    def name(text):
        nonlocal pool
        off = len(pool)
        pool += text.encode()
        return off, len(text.encode())

    def add_file(text, data):
        nonlocal blob
        packed_ = zstd.compress(data) if len(data) > 50 else data
        files.append((*name(text), len(data), len(blob), len(packed_), hashlib.sha256(data).digest(),
                      1 if len(data) > 50 else 0))
        blob += packed_
        return 'f', len(files) - 1

    def add_dir(text, kids):
        dirs.append((*name(text), kids))
        return 'd', len(dirs) - 1

    exefs = add_dir('exefs', [add_file(n, b) for n, b in EXEFS.items()])
    pack = add_dir('Pack', [add_file(n[5:], b) for n, b in ROMFS.items() if n.startswith('Pack/')])
    romfs = add_dir('romfs', [pack, *(add_file(n, b) for n, b in ROMFS.items() if '/' not in n)])
    root = add_dir('root', [exefs, romfs])
    drows = b''
    for off, n, kids in dirs:
        drows += struct.pack('<4IQ', off, n, len(children), len(kids), 0)
        children += [i if kind == 'd' else i + len(dirs) for kind, i in kids]
    base = 0x80
    frows = b''.join(struct.pack('<IIQQQ32sB15x', off, n, size, base + at, stored, sha, codec)
                     for off, n, size, at, stored, sha, codec in files)
    kids = struct.pack(f'<{len(children)}I', *children)
    package = struct.pack('<QIIIIB', title, root[1], exefs[1], romfs[1], version, 0).ljust(0x40, b'\0')
    pool_at = 0x30 + 0x40 + len(drows) + len(frows) + len(kids)
    toc = struct.pack('<4sIQQQQ', b'TOC\x01', 1, len(dirs), len(files), pool_at, len(pool)).ljust(0x30, b'\0')
    toc += package + drows + frows + kids + pool
    if damage:
        blob = blob[:10] + bytes([blob[10] ^ 1]) + blob[11:]
    total = base + len(blob) + len(toc)
    head = struct.pack('<4sI', b'NUP\x01', 1)
    head += struct.pack('<QQ32sQQII', base + len(blob), len(toc), hashlib.sha256(toc).digest(), base, total, 1, 0)
    return head.ljust(0x80, b'\0') + blob + toc


class NupTest(unittest.TestCase):
    def run_extract(self, data):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            (d / 'g.nup').write_bytes(data)
            gs.extract(d / 'out', d / 'g.nup', expected=expected())
            index = json.loads((d / 'out/romfs/index.json').read_text())
            self.assertTrue(gs.romfs_current(d / 'out', expected()))
            self.assertTrue(gs.exefs_current(d / 'out', expected()))
            return (d / 'out/romfs/romfs.bin').read_bytes(), index

    def refused(self, data, text, which='game'):
        with self.assertRaises(gs.WrongInput) as e:
            self.run_extract(data)
        self.assertEqual(e.exception.which, which)
        self.assertIn(text, str(e.exception))

    def test_reads_a_package(self):
        image, index = self.run_extract(make_nup())
        self.assertEqual(image, packed(ROMFS))
        self.assertEqual([f['path'] for f in index['files']], sorted(ROMFS, key=str.encode))
        for f in index['files']:
            self.assertEqual(image[f['offset']:f['offset'] + f['size']], ROMFS[f['path']])

    def test_refusals_say_why(self):
        self.refused(make_nup(title=0x0100000000009000), 'another game')
        self.refused(make_nup(version=0), '1.2.0')
        self.refused(make_nup(damage=True), 'damaged')
        self.refused(make_nup()[:-5], 'cut short')
        self.refused(b'hello, not a game', 'prod.keys', 'prod')   # taken for an .nsp, which needs keys first

    def test_folder(self):
        with tempfile.TemporaryDirectory() as d:
            d = Path(d)
            for sub, files in (('exefs', EXEFS), ('romfs', ROMFS)):
                for n, b in files.items():
                    (d / sub / n).parent.mkdir(parents=True, exist_ok=True)
                    (d / sub / n).write_bytes(b)
            gs.extract(d / 'out', d, expected=expected())
            self.assertEqual((d / 'out/romfs/romfs.bin').read_bytes(), packed(ROMFS))
            (d / 'romfs/top.txt').write_bytes(b'y')
            with self.assertRaises(gs.WrongInput):
                gs.extract(d / 'out2', d, expected=expected())
            self.assertFalse((d / 'out2/romfs/romfs.bin').exists())


class PatchTest(unittest.TestCase):
    """Section.read over a base section: pieces from the base, pieces from the patch with their own counters."""

    @staticmethod
    def ctr(key, nonce, offset, data):
        return Cipher(algorithms.AES(key), modes.CTR(nonce + (offset >> 4).to_bytes(8, 'big'))).encryptor().update(data)

    def section(self, key, plain, extra=b''):
        fs = bytearray(0x200)
        fs[0x140:0x148] = os.urandom(8)
        fs[:len(extra)] = extra or fs[:0]
        s = gs.Section.__new__(gs.Section)
        s.nca, s.key, s.start, s.size, s.fs, s.base = 0, key, 0, len(plain), fs, None
        return s

    def test_mixes_base_and_patch(self):
        base_key, key = os.urandom(16), os.urandom(16)
        old, new = os.urandom(0x400), os.urandom(0x200)
        base = self.section(base_key, old)
        base.f = io.BytesIO(self.ctr(base_key, bytes(base.fs[0x140:0x148][::-1]), 0, old))
        # virtual 0..0x100 from the base at 0x300, 0x100..0x270 from the patch at 0x20, 0x270..0x300 from the base at 0
        relocations = [(0, 0x300, 0), (0x100, 0x20, 1), (0x270, 0, 0)]
        blocks = [(0, 0, 7), (0x90, 0, 9)]   # the patch data changes its counter at 0x90

        def table(entries, fmt, end):
            rows = b''.join(struct.pack(fmt, *e) for e in entries)
            return (struct.pack('<IIQ', 0, 1, end).ljust(gs.BUCKET, b'\0')
                    + (struct.pack('<IIQ', 0, len(entries), end) + rows).ljust(gs.BUCKET, b'\0'))

        t1, t2 = table(relocations, '<QQI', 0x300), table(blocks, '<QII', 0x200)
        patch = self.section(key, new + t1 + t2)
        struct.pack_into('<QQ4sII', patch.fs, 0x100, 0x200, len(t1), b'BKTR', 1, 3)
        struct.pack_into('<QQ4sII', patch.fs, 0x120, 0x200 + len(t1), len(t2), b'BKTR', 1, 2)
        nonce = bytes(patch.fs[0x140:0x148][::-1])
        with_gen = lambda g: nonce[:4] + struct.pack('>I', g)   # noqa: E731
        patch.f = io.BytesIO(self.ctr(key, with_gen(7), 0, new[:0x90]) + self.ctr(key, with_gen(9), 0x90, new[0x90:])
                             + self.ctr(key, nonce, 0x200, t1 + t2))
        patch.patch(base)
        want = old[0x300:0x400] + new[0x20:0x190] + old[0:0x90]
        self.assertEqual(patch.read(0, 0x300), want)
        for at, n in ((0, 1), (0xff, 2), (0x101, 0x33), (0x16f, 0x111), (0x2ff, 1)):   # any offset, any size
            self.assertEqual(patch.read(at, n), want[at:at + n])
        with self.assertRaises(ValueError):
            patch.read(0x2ff, 2)


class ContainerTest(unittest.TestCase):
    """Which of the player's files is named when the .nsp files do not fit."""

    def pick(self, programs):
        """programs: [(which, title, is patch)] stand in for the NCAs found in the files."""
        def inventory(f, entries, keys):
            out = []
            for which, title, patch in programs:
                if which == f:
                    header = bytearray(0xC00)
                    header[0x400 + 4] = 4 if patch else 3
                    out.append(({'content_type': 0, 'title_id': title, 'nca_offset': 0}, bytes(header)))
            return out
        with mock.patch.multiple(gs, container_entries=lambda f, s: ('NSP', []), common_tickets=lambda f, e: {},
                                 nca_inventory=inventory, load_keys=lambda p: {'header_key': b''}):
            with self.assertRaises(gs.WrongInput) as e:
                gs.container_copy([(w, w, 0) for w in dict.fromkeys(p[0] for p in programs)], 'k', None, expected())
        return e.exception.which, str(e.exception)

    def test_names_the_wrong_file(self):
        mine = f'{TITLE:016X}'
        self.assertEqual(self.pick([('game', mine, False)])[0], 'update')
        self.assertIn('base game', self.pick([('game', mine, True)])[1])
        self.assertIn('another game', self.pick([('game', '01' * 8, False)])[1])


if __name__ == '__main__':
    unittest.main()
