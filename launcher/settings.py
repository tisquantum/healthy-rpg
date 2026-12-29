"""ringfit.ini access for the launcher: read, change and remove single keys without disturbing the rest of the file.

The syntax is the one runtime/cfg.c reads: `key = value` lines, '#' or ';' at the start of a line begins a comment,
[sections] only group, keys are case-insensitive. A new file starts from ringfit.ini.example, whose lines are all
commented defaults. Setting a key rewrites its active line in place, else turns the first commented `# key = ...` line
of the example into the active one, else appends the line. Other lines and their order stay as they are.
"""
import os
import re
from pathlib import Path

GAME_EXE = 'ringfit.exe' if os.name == 'nt' else 'ringfit'
INI_NAME = 'ringfit.ini'
EXAMPLE_NAME = 'ringfit.ini.example'


def _active(key):
    return re.compile(rf'^(\s*)(?:rfa_)?{re.escape(key)}(\s*=\s*)(.*?)(\s*)$', re.IGNORECASE)


def _commented(key):
    return re.compile(rf'^\s*[#;]\s*(?:rfa_)?{re.escape(key)}\s*=.*$', re.IGNORECASE)


def _unquote(value):
    value = value.strip()
    if len(value) >= 2 and value[0] == value[-1] == '"':
        return value[1:-1]
    return value


class Ini:
    """The lines of one ringfit.ini; nothing reaches the disk before save()."""

    def __init__(self, path, text=''):
        self.path = Path(path)
        self.lines = text.splitlines()
        self.dirty = False

    @classmethod
    def load(cls, game_dir, example_dirs=()):
        """dir/ringfit.ini, or a copy of the first ringfit.ini.example found when the file does not exist yet."""
        path = Path(game_dir) / INI_NAME
        if path.is_file():
            return cls(path, path.read_text(encoding='utf-8-sig'))
        for d in (game_dir, *example_dirs):
            example = Path(d) / EXAMPLE_NAME
            if example.is_file():
                ini = cls(path, example.read_text(encoding='utf-8'))
                ini.dirty = True
                return ini
        ini = cls(path, '')
        ini.dirty = True
        return ini

    def get(self, key, default=None):
        """The value of the active line of key (the last one wins, as in cfg.c), or default; an empty value is unset."""
        pattern = _active(key)
        found = default
        for line in self.lines:
            if line.lstrip()[:1] in ('#', ';'):
                continue
            m = pattern.match(line)
            if m:
                value = _unquote(m.group(3))
                found = value if value else default
        return found

    def has(self, key):
        return self.get(key) is not None

    def set(self, key, value):
        value = str(value)
        if self.get(key) == value:
            return
        pattern = _active(key)
        hit = None
        for i, line in enumerate(self.lines):
            if line.lstrip()[:1] not in ('#', ';') and pattern.match(line):
                hit = i                      # the last active line is the one cfg.c uses
        if hit is not None:
            m = pattern.match(self.lines[hit])
            self.lines[hit] = f'{m.group(1)}{key}{m.group(2)}{value}'
        else:
            pattern = _commented(key)
            for i, line in enumerate(self.lines):
                if pattern.match(line):
                    self.lines[i] = f'{key} = {value}'
                    break
            else:
                self.insert(f'{key} = {value}', 'input' if key.startswith('bind_') else None)
        self.dirty = True

    def insert(self, line, section):
        """Add line below the last one of [section]; at the file's end without a section, or when the file has none of
        that name. RecompLauncher looks for a key only in the section recomplauncher.json names."""
        head = next((i for i, text in enumerate(self.lines) if text.strip().lower() == f'[{section}]'), None)
        if head is None:
            if self.lines and self.lines[-1].strip():
                self.lines.append('')
            self.lines.append(line)
            return
        end = next((i for i in range(head + 1, len(self.lines)) if self.lines[i].startswith('[')), len(self.lines))
        while end > head + 1 and not self.lines[end - 1].strip():
            end -= 1
        self.lines.insert(end, line)

    def unset(self, key):
        """Back to the game's default: every active line of key is commented out, so the file still names the key."""
        pattern = _active(key)
        for i, line in enumerate(self.lines):
            if line.lstrip()[:1] not in ('#', ';') and pattern.match(line):
                self.lines[i] = '# ' + line.strip()
                self.dirty = True

    def text(self):
        return '\n'.join(self.lines) + '\n'

    def save(self):
        tmp = self.path.with_name(self.path.name + '.tmp')
        tmp.write_text(self.text(), encoding='utf-8', newline='\n')
        os.replace(tmp, self.path)
        self.dirty = False


def find_game_dir(hint=None, here=None):
    """The folder with ringfit.exe: hint, the launcher's own folder, the working directory, then a source tree's
    build/<version> folders (the newest ringfit.exe)."""
    candidates = []
    if hint:
        candidates.append(Path(hint))
    for base in (here, Path.cwd()):
        if base:
            candidates.append(Path(base))
    for d in candidates:
        if (d / GAME_EXE).is_file():
            return d
    for base in candidates:
        for root in (base, *base.parents[:2]):
            builds = sorted((p.parent for p in (root / 'build').glob(f'*/{GAME_EXE}')),
                            key=lambda p: (p / GAME_EXE).stat().st_mtime, reverse=True)
            if builds:
                return builds[0]
    return None
