"""Read the player's copy of the game and write the exefs/ and romfs/ folders ringfit.exe is built from and reads.

A copy is one of

    .nup          an unencrypted package (https://github.com/a55uka/nup, SPEC.md) holding the game and its update; no keys
    .xci / .nsp   the base game and the update, in one file or two, with prod.keys (and title.keys for an update without
                  a ticket). .xcz and .nsz are unpacked first (tools/ncz.py)
    a folder      exefs/ and romfs/ of the updated game, as a dumping tool extracts them

Nothing big is written but the result: the update's RomFS is read through its patch table (BKTR), and every file goes
straight into romfs/romfs.bin, laid out as tools/pack_romfs.py does. That makes the image the same for every kind of
copy, so its SHA-256 in tools/data/expected-v<version>.json tells whether the copy is the right game, whole and
undamaged.

    .venv-py314\\Scripts\\python tools\\game_source.py --game game.nup --out build\\extracted\\rfa120
    .venv-py314\\Scripts\\python tools\\game_source.py --game base.nsp --update update.nsp --prod-keys prod.keys --out DIR

The BKTR layout (relocation and subsection tables, the counter of a patched block) is as SciresM's hactool reads it
(bktr.c, nca.c; ISC); this is our own code. Key values are read from the keys files and never printed or stored. Needs
Python 3.14 (compression.zstd) and cryptography.
"""
import argparse
import bisect
import hashlib
import json
import os
import struct
import sys
from pathlib import Path

from cryptography.hazmat.primitives.ciphers import modes

sys.path.insert(0, str(Path(__file__).resolve().parent / 'vendor' / 'macnativegames'))
from extract_exefs import (common_tickets, container_entries, decrypt, load_keys, nca_ctr_key,  # noqa: E402
                           nca_inventory, partition_entries, require)

DATA = Path(__file__).resolve().parent / 'data'
CODE = ('main', 'sdk', 'subsdk0', 'rtld')   # must match byte for byte; main.npdm differs in dumps a tool signed again
NEEDED = (*CODE, 'main.npdm')
ALIGN = 16             # tools/pack_romfs.py
BLOCK = 8 << 20
KEPT_NCA_TYPE = 0      # Program: the game's code and data
BUCKET = 0x4000        # one bucket of a BKTR table
NONE = 0xffffffff


class WrongInput(Exception):
    """A file of the player's that cannot be used. which: game, update, prod or title; the text tells them what to do."""

    def __init__(self, which, reason):
        super().__init__(reason)
        self.which = which


def load_expected(version='1.2.0'):
    return json.loads((DATA / f'expected-v{version}.json').read_text(encoding='utf-8'))


# ---- the parts of a copy: exefs {name: bytes} and romfs [(path, size, read(offset, size))]

class Copy:
    def __init__(self, exefs, files):
        self.exefs, self.files = exefs, sorted(files, key=lambda e: e[0].encode())

    @property
    def size(self):
        total = 0
        for _, size, _ in self.files:
            total += -total % ALIGN + size
        return total


def folder_copy(root):
    def reader(path):
        def read(offset, size):
            with path.open('rb') as f:
                f.seek(offset)
                return f.read(size)
        return read

    exefs, romfs = root / 'exefs', root / 'romfs'
    if not exefs.is_dir() or not romfs.is_dir():
        raise WrongInput('game', 'That folder has no exefs and romfs folders in it. Choose the folder that holds both.')
    return Copy({p.name: p.read_bytes() for p in exefs.iterdir() if p.is_file()},
                [(p.relative_to(romfs).as_posix(), p.stat().st_size, reader(p)) for p in romfs.rglob('*') if p.is_file()])


# ---- .nup

class Nup:
    """The packages of a .nup file (SPEC.md 1.0-draft, format 1). Every offset is checked before it is used."""
    MAGIC = b'NUP\x01'

    def __init__(self, f, size):
        from compression import zstd
        self.f, self.size, self.zstd = f, size, zstd
        head = self.at(0, 0x80)
        toc_off, toc_size, toc_sha, _blob, file_size, count, flags = struct.unpack_from('<QQ32sQQII', head, 8)
        require(head[:4] == self.MAGIC, 'not a .nup file')
        require(flags == 0, 'the .nup uses a newer version of the format')
        require(file_size == size, 'the .nup is cut short')
        require(toc_size <= 256 << 20, 'the .nup has an oversized table of contents')
        toc = self.at(toc_off, toc_size)
        require(hashlib.sha256(toc).digest() == toc_sha, 'the .nup has a damaged table of contents')
        magic, toc_count, dirs, files, pool, pool_size = struct.unpack_from('<4sIQQQQ', toc, 0)
        require(magic == b'TOC\x01' and toc_count == count, 'the .nup has an unreadable table of contents')
        d0 = 0x30 + count * 0x40
        f0 = d0 + dirs * 0x18
        c0 = f0 + files * 0x50
        require(c0 <= pool and pool + pool_size <= toc_size, 'the .nup has an unreadable table of contents')
        self.toc, self.dirs, self.files, self.pool, self.pool_size = toc, dirs, files, pool, pool_size
        self.d0, self.f0, self.c0 = d0, f0, c0
        self.packages = []
        for i in range(count):
            title, _root, exefs, romfs, version, kind = struct.unpack_from('<QIIIIB', toc, 0x30 + i * 0x40)
            self.packages.append({'title': title, 'exefs': exefs, 'romfs': romfs, 'version': version, 'kind': kind})

    def at(self, offset, size):
        require(0 <= offset and offset + size <= self.size, 'the .nup is cut short')
        self.f.seek(offset)
        data = self.f.read(size)
        require(len(data) == size, 'the .nup is cut short')
        return data

    def name(self, offset, length):
        require(offset + length <= self.pool_size, 'the .nup has an unreadable file name')
        text = self.toc[self.pool + offset:self.pool + offset + length].decode('utf-8')
        require(text not in ('', '.', '..') and not set(text) & set('/\\\0'), 'the .nup has an unsafe file name')
        return text

    def tree(self, index):
        """[(path, file index)] below directory index."""
        out, todo, seen = [], [(index, '')], set()
        while todo:
            d, prefix = todo.pop()
            require(d < self.dirs and d not in seen, 'the .nup has an unreadable folder')
            seen.add(d)
            _, _, first, count = struct.unpack_from('<4I', self.toc, self.d0 + d * 0x18)
            require(self.c0 + (first + count) * 4 <= self.pool, 'the .nup has an unreadable folder')
            for node in struct.unpack_from(f'<{count}I', self.toc, self.c0 + first * 4):
                if node < self.dirs:
                    off, n = struct.unpack_from('<II', self.toc, self.d0 + node * 0x18)
                    todo.append((node, prefix + self.name(off, n) + '/'))
                else:
                    require(node - self.dirs < self.files, 'the .nup has an unreadable folder')
                    off, n = struct.unpack_from('<II', self.toc, self.f0 + (node - self.dirs) * 0x50)
                    out.append((prefix + self.name(off, n), node - self.dirs))
        return out

    def entry(self, index):
        """(size, data offset, stored size, sha256, codec)"""
        return struct.unpack_from('<QQQ32sB', self.toc, self.f0 + index * 0x50 + 8)

    def read_file(self, index, path):
        size, offset, stored, sha, codec = self.entry(index)
        require(codec in (0, 1), 'the .nup uses a newer version of the format')
        require(size <= 4 << 30, 'the .nup has an oversized file')
        data = self.at(offset, stored)
        if codec == 1:
            try:
                data = self.zstd.decompress(data)
            except self.zstd.ZstdError:
                data = b''
        if len(data) != size or hashlib.sha256(data).digest() != sha:
            raise WrongInput('game', f'The .nup is damaged ({path}). Make or copy it again.')
        return data


def nup_copy(f, size, expected):
    nup = Nup(f, size)
    title = int(expected['title_id'], 16)
    mine = [p for p in nup.packages if p['title'] in (title, title | 0x800) and p['kind'] in (0, 1)]
    if not mine:
        raise WrongInput('game', 'That .nup holds another game. Choose Ring Fit Adventure.')
    want = [p for p in mine if p['version'] == expected['version'] and p['exefs'] != NONE]
    if not want:
        raise WrongInput('game', f'That .nup does not hold the update {expected["display_version"]}. Make one from the '
                                 f'game and its {expected["display_version"]} update.')
    pack = want[0]
    base = next((p for p in mine if p['kind'] == 0), pack)
    romfs = pack['romfs'] if pack['romfs'] != NONE else base['romfs']
    if romfs == NONE:
        raise WrongInput('game', 'That .nup holds no game data (romfs). Make it again from the game and its update.')
    cache = {}

    def reader(index, path):
        def read(offset, length):
            if cache.get('index') != index:
                cache.clear()   # the last file goes before the next is unpacked
                cache.update(index=index, data=nup.read_file(index, path))
            return cache['data'][offset:offset + length]
        return read

    return Copy({n: nup.read_file(i, n) for n, i in nup.tree(pack['exefs'])},
                [(n, nup.entry(i)[0], reader(i, n)) for n, i in nup.tree(romfs)])


# ---- .xci and .nsp

class Section:
    """One encrypted section of an NCA: plain AES-CTR, or a patch (BKTR) over the same section of the base game."""

    def __init__(self, f, nca_offset, header, index, key):
        start, end = struct.unpack_from('<II', header, 0x240 + index * 16)
        self.f, self.nca, self.key = f, nca_offset, key
        self.start, self.size = start * 512, (end - start) * 512
        self.fs = header[0x400 + 512 * index:0x600 + 512 * index]
        require(hashlib.sha256(self.fs).digest() == header[0x280 + 32 * index:0x2a0 + 32 * index], 'section header hash')
        self.kind, self.hash_kind, self.crypto = self.fs[2], self.fs[3], self.fs[4]
        self.base = None

    def raw(self, offset, size, generation=None):
        """size bytes at offset, decrypted; generation replaces the counter's for a patched block."""
        require(0 <= offset and offset + size <= self.size, 'read past the end of a section')
        absolute = self.start + offset
        aligned = absolute & ~15
        nonce = self.fs[0x140:0x148][::-1]
        if generation is not None:
            nonce = nonce[:4] + struct.pack('>I', generation)
        self.f.seek(self.nca + aligned)
        want = absolute + size - aligned
        data = self.f.read(want)
        require(len(data) == want, 'the file is cut short')
        return decrypt(self.key, modes.CTR(nonce + (aligned >> 4).to_bytes(8, 'big')), data)[absolute - aligned:]

    def table(self, at):
        """The (offset, ...) entries of the BKTR table whose header is at `at` of the section header, and their end."""
        offset, size, magic, _, _count = struct.unpack_from('<QQ4sII', self.fs, at)
        require(magic == b'BKTR' and size <= 64 << 20, 'patch table header')
        blob = self.raw(offset, size)
        _, buckets, end = struct.unpack_from('<IIQ', blob, 0)
        entries = []
        fmt, step = ('<QQI', 20) if at == 0x100 else ('<QII', 16)
        for b in range(buckets):
            base = BUCKET * (1 + b)
            require(base + BUCKET <= len(blob), 'patch table size')
            _, n, _ = struct.unpack_from('<IIQ', blob, base)
            require(16 + n * step <= BUCKET, 'patch table bucket')
            entries += [struct.unpack_from(fmt, blob, base + 16 + i * step) for i in range(n)]
        require(entries and entries == sorted(entries), 'patch table order')
        return entries, end, offset

    def patch(self, base):
        """This BKTR section over base, the same section of the base game."""
        self.base = base
        self.relocations, self.virtual_size, _ = self.table(0x100)
        self.blocks, _, self.data_end = self.table(0x120)
        self.data_end = min(self.data_end, struct.unpack_from('<Q', self.fs, 0x100)[0])
        self.relocation_at = [e[0] for e in self.relocations]
        self.block_at = [e[0] for e in self.blocks]

    def read(self, offset, size):
        if self.base is None:
            return self.raw(offset, size)
        out = bytearray()
        while size:
            i = bisect.bisect_right(self.relocation_at, offset) - 1
            require(i >= 0 and offset < self.virtual_size, 'read past the end of the patched data')
            virtual, physical, patched = self.relocations[i]
            end = self.relocation_at[i + 1] if i + 1 < len(self.relocations) else self.virtual_size
            n = min(size, end - offset)
            at = offset - virtual + physical
            out += self.patched(at, n) if patched else self.base.raw(at, n)
            offset += n
            size -= n
        return bytes(out)

    def patched(self, offset, size):
        out = bytearray()
        while size:
            i = bisect.bisect_right(self.block_at, offset) - 1
            require(i >= 0, 'patch block')
            end = self.block_at[i + 1] if i + 1 < len(self.blocks) else self.data_end
            n = min(size, end - offset)
            require(n > 0, 'patch block')
            out += self.raw(offset, n, self.blocks[i][2])
            offset += n
            size -= n
        return bytes(out)


def sections(f, record, header, key):
    return [Section(f, record['nca_offset'], header, i, key) for i in range(4)
            if struct.unpack_from('<I', header, 0x240 + i * 16)[0]]


def read_exefs(found):
    for s in found:
        if (s.kind, s.hash_kind, s.crypto) != (1, 2, 3):
            continue
        block, _ = struct.unpack_from('<II', s.fs, 0x28)
        hash_off, hash_size, data_off, data_size = struct.unpack_from('<QQQQ', s.fs, 0x30)
        require(block and data_size <= 512 << 20, 'code section size')
        hashes = s.raw(hash_off, hash_size)
        require(hashlib.sha256(hashes).digest() == s.fs[8:40], 'code section hash')
        data = s.raw(data_off, data_size)
        for i, pos in enumerate(range(0, data_size, block)):
            require(hashlib.sha256(data[pos:pos + block]).digest() == hashes[i * 32:i * 32 + 32], 'code block hash')
        import io
        files = {n: data[off:off + size] for n, off, size in partition_entries(io.BytesIO(data), 0, len(data))}
        if 'main.npdm' in files:
            return files
    return None


def romfs_section(found, crypto):
    return next((s for s in found if s.kind == 0 and s.hash_kind == 3 and s.crypto == crypto), None)


def romfs_files(section):
    """[(path, size, read)] of a RomFS section: the last IVFC level is the image, its tables name the files."""
    require(section.fs[8:12] == b'IVFC', 'game data header')
    image, image_size = struct.unpack_from('<QQ', section.fs, 0x18 + 5 * 24)
    head = struct.unpack('<10Q', section.read(image, 80))
    require(head[0] == 80 and max(head[4], head[8]) <= 256 << 20 and head[9] <= image_size, 'game data header')
    dirs, entries = section.read(image + head[3], head[4]), section.read(image + head[7], head[8])

    def name(table, off, n):
        require(off + n <= len(table), 'game data names')
        text = table[off:off + n].decode('utf-8')
        require(text not in ('.', '..') and not set(text) & set('/\\\0'), 'game data names')
        return text

    def reader(at):
        return lambda offset, size: section.read(at + offset, size)

    out, todo, seen = [], [(0, '')], set()
    while todo:
        off, parent = todo.pop()
        require(off not in seen and off + 24 <= len(dirs), 'game data folders')
        seen.add(off)
        _, sibling, child, file, _, n = struct.unpack_from('<6I', dirs, off)
        prefix = parent + name(dirs, off + 24, n) + '/' if off else ''
        if sibling != NONE:
            todo.append((sibling, parent))
        if child != NONE:
            todo.append((child, prefix))
        while file != NONE:
            require(('f', file) not in seen and file + 32 <= len(entries), 'game data files')
            seen.add(('f', file))
            _, following, data, size, _, n = struct.unpack_from('<IIQQII', entries, file)
            require(head[9] + data + size <= image_size, 'game data files')
            out.append((prefix + name(entries, file + 32, n), size, reader(image + head[9] + data)))
            file = following
    return out


def title_keys(path):
    """{rights id: encrypted title key} of a title.keys file (rights id = key, both 32 hex digits)."""
    out = {}
    for line in Path(path).read_text(encoding='utf-8', errors='replace').splitlines():
        left, eq, right = line.split('#', 1)[0].partition('=')
        try:
            rights, key = bytes.fromhex(left.strip()), bytes.fromhex(right.strip())
        except ValueError:
            continue
        if eq and len(rights) == len(key) == 16:
            out[rights] = key
    return out


def read_keys(path, which):
    if not path:
        raise WrongInput('prod', 'An .xci or .nsp is encrypted: choose the prod.keys of your own Switch.')
    try:
        return load_keys(Path(path)) if which == 'prod' else title_keys(path)
    except (OSError, ValueError, UnicodeDecodeError):
        raise WrongInput(which, f'That {which}.keys cannot be read. Dump it from your Switch again.') from None


def container_copy(inputs, prod_keys, title_keys_path, expected):
    """inputs: [(which, file, size)] of the .xci and .nsp files. Whatever file they sit in, the Program NCA with a patch
    section is the update and the one without is the base game."""
    keys = read_keys(prod_keys, 'prod')
    if 'header_key' not in keys:
        raise WrongInput('prod', 'That file has no header_key: it is not the prod.keys of a Switch.')
    title = expected['title_id'].upper()
    tickets, programs, other = {}, [], None
    if title_keys_path:
        tickets.update(read_keys(title_keys_path, 'title'))
    for which, f, size in inputs:
        try:
            _, entries = container_entries(f, size)
        except (ValueError, struct.error):
            raise WrongInput(which, 'That is not a Switch game file, or it is cut short.') from None
        try:
            tickets.update(common_tickets(f, entries))
        except ValueError as e:
            if 'ersonalized' in str(e):   # a personalized ticket: only title.keys can open the content
                pass
            else:
                raise WrongInput(which, 'The ticket in that file cannot be read. Dump the file again.') from None
        try:
            records = nca_inventory(f, entries, keys)
        except ValueError as e:
            if 'NCA3' in str(e):
                raise WrongInput('prod', 'That prod.keys does not open the game. Use the one from your own Switch.') \
                    from None
            raise WrongInput(which, 'That file is damaged or cut short. Copy or dump it again.') from None
        for record, header in records:
            if record['content_type'] != KEPT_NCA_TYPE:
                continue
            if record['title_id'] != title:
                other = which
                continue
            patch = any(header[0x400 + i * 512 + 4] == 4 for i in range(4))
            programs.append((which, f, record, header, patch))
    bases, updates = [p for p in programs if not p[4]], [p for p in programs if p[4]]
    if not programs and other:
        raise WrongInput(other, 'That file is another game. Choose Ring Fit Adventure.')
    if not bases:
        raise WrongInput('game', 'That file has no base game in it, only an update. Choose the game itself.')
    if not updates:
        raise WrongInput('update', f'The game needs its {expected["display_version"]} update. Choose the update file.')

    def open_program(p):
        which, f, record, header, _ = p
        try:
            key = nca_ctr_key(header, keys, tickets)
        except ValueError as e:
            if 'ticket' in str(e):
                raise WrongInput('title', 'That file has no usable ticket: choose the title.keys of your own Switch '
                                          'too.') from None
            raise WrongInput('prod', 'That prod.keys is too old for this file. Dump it again from an updated '
                                     'Switch.') from None
        return sections(f, record, header, key)

    base = romfs_section(open_program(bases[0]), 3)
    problems = None
    for p in updates:   # a file may hold more than one update: the one whose code is the expected version's
        found = open_program(p)
        try:
            exefs = read_exefs(found)
        except ValueError:
            exefs, problems = None, 'damaged'
        if not exefs:
            continue
        if hashlib.sha256(exefs.get('main', b'')).hexdigest() != expected['exefs_sha256']['main']:
            problems = 'version'
            continue
        patch = romfs_section(found, 4)
        require(base and patch, 'game data section')
        patch.patch(base)
        return Copy(exefs, romfs_files(patch))
    if problems == 'version':
        raise WrongInput(updates[0][0], f'That is another version of the update. Choose {expected["display_version"]}.')
    raise WrongInput(updates[0][0], 'The update is damaged, or the keys do not open it. Dump both again.')


# ---- writing

def exefs_current(out, expected):
    for name in CODE:
        path = out / 'exefs' / name
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != expected['exefs_sha256'][name]:
            return False
    return (out / 'exefs' / 'main.npdm').is_file()


def romfs_current(out, expected):
    """romfs/ holds an image that was written whole and matched its hash (index.json is written after that)."""
    try:
        index = json.loads((out / 'romfs' / 'index.json').read_text(encoding='utf-8'))
        size = (out / 'romfs' / 'romfs.bin').stat().st_size
    except (OSError, ValueError):
        return False
    want = expected['romfs']
    return index.get('romfs_sha256') == want['sha256'] and size == index.get('romfs_size') == want['size']


def write_exefs(copy, out, expected):
    for name in NEEDED:
        if name not in copy.exefs:
            raise WrongInput('game', f'That copy has no {name} in its code. Dump it again.')
    for name in CODE:
        if hashlib.sha256(copy.exefs[name]).hexdigest() != expected['exefs_sha256'][name]:
            raise WrongInput('game', f'That copy is not version {expected["display_version"]}. Use the game with its '
                                     f'{expected["display_version"]} update.')
    folder = out / 'exefs'
    folder.mkdir(parents=True, exist_ok=True)
    for name in NEEDED:
        tmp = folder / (name + '.part')
        tmp.write_bytes(copy.exefs[name])
        os.replace(tmp, folder / name)


def write_romfs(copy, out, expected, progress=lambda done, total: None):
    folder = out / 'romfs'
    folder.mkdir(parents=True, exist_ok=True)
    index, image, part = folder / 'index.json', folder / 'romfs.bin', folder / 'romfs.bin.part'
    want, total = expected['romfs'], copy.size
    if total != want['size']:
        raise WrongInput('game', f'The game data is not version {expected["display_version"]}: files are missing or '
                                 'were changed. Use an unmodified copy.')
    index.unlink(missing_ok=True)
    digest, entries, offset = hashlib.sha256(), [], 0
    try:
        with part.open('wb') as f:
            def put(data):
                nonlocal offset
                f.write(data)
                digest.update(data)
                offset += len(data)
            for path, size, read in copy.files:
                put(b'\0' * (-offset % ALIGN))
                entries.append({'path': path, 'offset': offset, 'size': size})
                for at in range(0, size, BLOCK):
                    n = min(BLOCK, size - at)
                    data = read(at, n)
                    require(len(data) == n, 'the file is cut short')
                    put(data)
                progress(offset, total)
        if digest.hexdigest() != want['sha256']:
            raise WrongInput('game', f'The game data does not match version {expected["display_version"]}: the copy is '
                                     'damaged or was changed. Dump or copy it again.')
    except BaseException:
        part.unlink(missing_ok=True)
        raise
    os.replace(part, image)
    tmp = folder / 'index.json.part'
    tmp.write_text(json.dumps({'status': 'pass', 'romfs_size': offset, 'romfs_sha256': digest.hexdigest(),
                               'files': entries}, indent=1), encoding='utf-8')
    os.replace(tmp, index)


def extract(out, game, update=None, prod_keys=None, title_keys=None, expected=None, temp=None,
            progress=lambda done, total: None):
    """Write out/exefs and out/romfs from the player's files. Raises WrongInput for a file that cannot be used."""
    expected = expected or load_expected()
    out, game = Path(out), Path(game)
    opened, unpacked = [], []
    try:
        if game.is_dir():
            copy = folder_copy(game)
        else:
            inputs = []
            for which, path in (('game', game), ('update', Path(update) if update else None)):
                if path is None:
                    continue
                if not path.is_file():
                    raise WrongInput(which, 'That file is not there any more. Choose it again.')
                if path.suffix.lower() in ('.nsz', '.xcz'):
                    path = unpack(which, path, Path(temp or out))
                    unpacked.append(path)
                f = path.open('rb')
                opened.append(f)
                inputs.append((which, f, path.stat().st_size))
            head = inputs[0][1].read(4)
            if head == Nup.MAGIC:
                try:
                    copy = nup_copy(inputs[0][1], inputs[0][2], expected)
                except (ValueError, struct.error) as e:
                    raise WrongInput('game', f'That .nup cannot be read: {e}. Make or copy it again.') from None
            else:
                copy = container_copy(inputs, prod_keys, title_keys, expected)
        write_exefs(copy, out, expected)
        write_romfs(copy, out, expected, progress)
    except (ValueError, struct.error) as e:   # require() of a reader: the bytes do not make sense
        raise WrongInput('game', f'The copy is damaged or incomplete ({e}). Copy or dump it again.') from None
    finally:
        for f in opened:
            f.close()
        for path in unpacked:
            path.unlink(missing_ok=True)


def unpack(which, path, temp):
    import ncz
    temp.mkdir(parents=True, exist_ok=True)
    target = temp / f'unpacked-{which}.part'
    try:
        ncz.unpack(path, target)
    except (ValueError, struct.error):
        target.unlink(missing_ok=True)
        raise WrongInput(which, 'That compressed file is damaged or cut short. Copy it again.') from None
    return target


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--game', type=Path, required=True)
    ap.add_argument('--update', type=Path)
    ap.add_argument('--prod-keys', type=Path)
    ap.add_argument('--title-keys', type=Path)
    ap.add_argument('--out', type=Path, required=True)
    args = ap.parse_args()
    shown = [-1]

    def progress(done, total):
        percent = done * 100 // total
        if percent // 5 != shown[0] // 5:
            shown[0] = percent
            print(f'{percent}%', flush=True)

    try:
        extract(args.out, args.game, args.update, args.prod_keys, args.title_keys, progress=progress)
    except WrongInput as e:
        sys.exit(f'{e.which}: {e}')
    print(f'{args.out}: exefs and romfs match')


if __name__ == '__main__':
    main()
