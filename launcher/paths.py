"""Where the launcher finds the release it belongs to and where the player's data goes.

    root()       the release folder (python/, llvm/, recomp/, ...) or a repository checkout
    data_dir()   everything written after the install: RECOMPLAUNCHER_DATA when RecompLauncher runs the port, else
                 `userdata` in the release folder; for the AppImage run by itself, which cannot write into its own mount,
                 $XDG_DATA_HOME/healthy-rpg
    game_dir()   the built game in it: ringfit.exe, exefs/, romfs/, ringfit.ini, profile/ (the saves), logs/, mods/
    build_dir()  the setup's generated C and objects, deleted once the game is built
"""
import os
import sys
from pathlib import Path


def root():
    """The folder the launcher's own files sit in: the exe's folder when frozen, else the one above launcher/."""
    if getattr(sys, 'frozen', False):
        return Path(sys.executable).resolve().parent
    return Path(__file__).resolve().parent.parent


def is_release():
    """The release folder, which can build the game: it brings its own Python and compiler."""
    return any((root() / 'python' / p).is_file() for p in ('python.exe', 'bin/python3'))


def release():
    """The release's version, as the setup records it in the game folder it builds (installer/layout.py release_layout)."""
    version = root() / 'VERSION'
    return version.read_text(encoding='utf-8').strip() if version.is_file() else 'unknown'


def managed():
    """RecompLauncher runs the port: it keeps the files, the settings and the updates."""
    return os.environ.get('RECOMPLAUNCHER') == '1'


def data_dir():
    given = os.environ.get('RECOMPLAUNCHER_DATA')
    if given:
        return Path(given)
    if os.name != 'nt' and os.environ.get('APPIMAGE'):
        base = os.environ.get('XDG_DATA_HOME') or str(Path.home() / '.local' / 'share')
        return Path(base) / 'healthy-rpg'
    # A checkout keeps everything made from the game below build/, which git ignores
    return root() / 'userdata' if is_release() else root() / 'build' / 'userdata'


def game_dir():
    return data_dir() / 'game'


def build_dir():
    return data_dir() / 'cache' / 'build'
