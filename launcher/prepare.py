"""Build the game from the player's own copy, without a window: HealthyRPG-Launcher --prepare --game=FILE ...

    --game=FILE        a .nup (the game with its update), an .xci or .nsp (or .xcz, .nsz), or a folder with exefs and romfs
    --update=FILE      the 1.2.0 update, when the game file does not hold it
    --prod-keys=FILE   prod.keys, for an .xci or .nsp
    --title-keys=FILE  title.keys, for an update without a ticket of its own

It reads the game (tools/game_source.py), translates its code to C (recomp/gen.py), compiles and links it with the
release's own compiler (tools/build_game.py) and leaves a game folder that needs none of the files again
(paths.game_dir). Run again it does nothing when that folder is from this release, builds from the kept exefs/ and
romfs/ when it is from another one, and carries on after a cancelled run.

What it prints is the protocol RecompLauncher reads (docs/recomplauncher.md): `progress <0-1> <text>` lines, and for a
file of the player's that cannot be used `wrong-input <id> <reason>`. The exit code is 0 only when the game is ready;
else the last line says why.
"""
import argparse
import json
import os
import shutil
import signal
import sys
import time
from pathlib import Path
from types import SimpleNamespace

from . import paths

VERSION = '1.2.0'
STATE = 'setup.json'
GiB = 1 << 30
SPACE_GAME = 5 * GiB    # the game data (3.5 GB), the generated C, its objects and the game
SPACE_BUILD = 2 * GiB   # the same without the game data
# Where each part starts and ends on the progress bar, by the time it takes.
READ, CHECK, LIFT, COMPILE, LAST = (0.01, 0.12), 0.12, (0.13, 0.30), (0.30, 0.97), 0.98
WHAT_NEXT = 'See docs/launcher.md, "When the setup stops".'
# installer/text/en.json words these for another game; the rest of its messages fit.
TEXTS = {
    'check.toolchain_broken': 'The compiler in this folder does not start: {detail}. An antivirus may have removed a '
                              'part of it: unpack the release again.',
    'lift.failed': 'Translating the game code failed (code {code}). Details: {log}',
    'compile.failed': 'Compiling the game failed (code {code}). Details: {log}',
}


class SetupError(Exception):
    """A failure in words the player can act on."""


class Lines:
    """The progress lines. The number never goes back, and a line is printed when its percent or its text changed, or
    after a minute, so a reader knows the setup is alive."""

    def __init__(self, out=None):
        self.out = out or sys.stdout
        self.value, self.shown, self.at = 0.0, None, 0.0

    def __call__(self, value, text):
        self.value = max(self.value, min(value, 1.0))
        shown = (f'{self.value:.2f}', text)
        if shown == self.shown and time.monotonic() - self.at < 60:
            return
        self.shown, self.at = shown, time.monotonic()
        print(f'progress {shown[0]} {text}', file=self.out, flush=True)


def span(part, done, total):
    return part[0] + (part[1] - part[0]) * (done / total if total else 0)


def make_reporter(lines, log_path):
    """What the installer's steps report to: their log file, and our progress lines for what they do."""
    from installer.events import Reporter

    class SetupReporter(Reporter):
        def emit(self, type, **fields):
            if type == 'progress':
                done, total = fields.get('done') or 0, fields.get('total') or 0
                if fields['step'] == 'lift':
                    lines(span(LIFT, done, total), 'Translating the game code')
                elif fields['step'] == 'compile':
                    linking = fields['phase'] == 'link'
                    lines(COMPILE[1] if linking else span(COMPILE, done, total),
                          'Linking the game' if linking else 'Compiling the game')
            elif type == 'warning':
                print('note: ' + self.describe({'type': type, **fields}).removeprefix('warning: '), flush=True)
            event = {'type': type, **fields}
            self.log(self.describe(event))
            return event

    return SetupReporter(log_path=log_path)


def message(error):
    from installer.events import load_catalog, render
    return render({**load_catalog(), **TEXTS}, error.id, error.params)


def read_state(game):
    try:
        state = json.loads((game / STATE).read_text(encoding='utf-8'))
        return state if isinstance(state, dict) else {}
    except (OSError, ValueError):
        return {}


def game_exe(game):
    return game / ('ringfit.exe' if os.name == 'nt' else 'ringfit')


def built(game, release):
    """The game folder is complete and this release made it. A checkout builds again every time: its sources change
    without its version changing."""
    state, exe = read_state(game), game_exe(game)
    return (state.get('release') == release and '-dev+' not in release and exe.is_file()
            and exe.stat().st_size == state.get('exe_size') and (game / 'romfs-index.bin').is_file())


def clear_leftovers(game, build, release):
    """What a cancelled run left: half-written files, and another release's generated C. This release's own stays, so
    the build carries on where it stopped."""
    for folder in (game, game / 'exefs', game / 'romfs', build):
        if folder.is_dir():
            for p in folder.iterdir():
                if p.is_file() and p.suffix in ('.part', '.tmp'):
                    p.unlink()
    stamp = build / 'release.txt'
    if build.is_dir() and (not stamp.is_file() or stamp.read_text(encoding='utf-8') != release):
        shutil.rmtree(build)
    build.mkdir(parents=True, exist_ok=True)
    stamp.write_text(release, encoding='utf-8')


def check_space(folder, need):
    free = shutil.disk_usage(folder).free
    if free < need:
        raise SetupError(f'Not enough free space: the setup needs {need / 1e9:.0f} GB and {folder} has '
                         f'{free / 1e9:.1f} GB. Free some space and try again.')


def system_locale():
    """The user's locale name (de-DE, ko_KR.UTF-8), as the game reads it when `lang` is not set."""
    if os.name == 'nt':
        import ctypes
        name = ctypes.create_unicode_buffer(85)
        return name.value if ctypes.windll.kernel32.GetUserDefaultLocaleName(name, 85) else ''
    return next((os.environ[k] for k in ('LC_ALL', 'LC_MESSAGES', 'LANG') if os.environ.get(k)), '')


def first_settings(ini, example, locale, have_fonts):
    """A new ringfit.ini from the example. The game's Chinese and Korean draw with fonts of the console's firmware
    (shared-fonts/, tools/extract.py) and it stops at start without them, so a system in one of those languages starts
    in English."""
    from .settings import Ini
    text = Ini(ini, example.read_text(encoding='utf-8') if example and example.is_file() else '')
    if locale[:2].lower() in ('zh', 'ko') and not have_fonts:
        text.set('lang', 'en-US')
        print('note: the game starts in English: its Chinese and Korean need font files from a Switch.', flush=True)
    text.save()


def prepare(args, lines):
    from installer import layout as layouts
    from installer import steps
    from installer.runner import InstallError
    import game_source

    layout = layouts.find(paths.root())
    game, build = paths.game_dir().resolve(), paths.build_dir().resolve()
    if built(game, layout.release):
        lines(1, 'Already built')
        return
    for folder in (game, build):
        folder.mkdir(parents=True, exist_ok=True)
    clear_leftovers(game, build, layout.release)
    expected = game_source.load_expected(VERSION)

    have = game_source.romfs_current(game, expected) and game_source.exefs_current(game, expected)
    if not have and not args.game:
        raise SetupError('Your copy of the game is needed: choose the .nup, or the .xci or .nsp with its update and '
                         'prod.keys.')
    check_space(build, SPACE_BUILD if have else SPACE_GAME)
    if not have:
        lines(READ[0], 'Reading your copy of the game')
        game_source.extract(game, args.game, args.update, args.prod_keys, args.title_keys, expected, build,
                            lambda done, total: lines(span(READ, done, total), 'Unpacking the game data'))

    lines(CHECK, 'Checking this PC')
    rep = make_reporter(lines, build / 'logs' / 'setup.log')
    ctx = SimpleNamespace(layout=layout, dest=game, temp=build, reporter=rep, options=args, host=None, own_session=False,
                          state={'version': VERSION, 'steps': {}}, keys={'extract': expected['romfs']['sha256']})
    try:
        try:
            steps.Check().host(ctx)
        except InstallError as e:
            # The compiler has to work, and the processor to run what it makes. A graphics driver can be updated after
            # the build, so it only gets a note here; the game checks it again when it starts.
            if e.id == 'check.toolchain_broken' or e.id == 'check.glibc_old' or e.id == 'check.cpu_too_old':
                raise
            print('note: ' + message(e), flush=True)
        for step in (steps.Lift(), steps.Compile()):
            ctx.keys[step.id] = step.key(ctx)
            if step.id == 'lift' and step.current(ctx, {}):
                continue
            step.run(ctx)
    except InstallError as e:
        raise SetupError(message(e)) from None
    finally:
        rep.close()

    lines(LAST, 'Finishing')
    for f in (layout.xlate, layout.xlate.with_suffix('.id')):
        if f.is_file():
            steps.replace_file(f, game / f.name)
    ini = game / 'ringfit.ini'
    if not ini.is_file():
        first_settings(ini, layout.ini_example, system_locale(), (game / 'shared-fonts').is_dir())
    for folder in ('profile', 'mods', 'logs'):
        (game / folder).mkdir(exist_ok=True)
    tmp = game / (STATE + '.tmp')
    tmp.write_text(json.dumps({'release': layout.release, 'game': VERSION, 'cpu': getattr(ctx, 'cpu', 'v3'),
                               'exe_size': game_exe(game).stat().st_size}, indent=1), encoding='utf-8')
    os.replace(tmp, game / STATE)
    shutil.rmtree(build, ignore_errors=True)   # 1 GB the game does not need
    lines(1, 'Ready to play')


def main(argv):
    ap = argparse.ArgumentParser(prog='HealthyRPG-Launcher --prepare', description='Build the game from your own copy.')
    for name in ('game', 'update', 'prod-keys', 'title-keys'):
        ap.add_argument('--' + name, type=Path)
    args = ap.parse_args(argv)
    for name in ('SIGBREAK', 'SIGTERM'):   # cancelled: stop the tools too (steps.run_tool ends them on the way out)
        if hasattr(signal, name):
            signal.signal(getattr(signal, name), lambda *_: sys.exit('Cancelled'))
    for stream in (sys.stdout, sys.stderr):
        stream.reconfigure(encoding='utf-8', errors='replace', line_buffering=True)
    root = paths.root()
    for folder in (root, root / 'tools', root / 'recomp'):
        if str(folder) not in sys.path:
            sys.path.append(str(folder))
    try:
        import game_source
        prepare(args, Lines())
        return 0
    except game_source.WrongInput as e:
        print(f'wrong-input {e.which} {e}', flush=True)
    except SetupError as e:
        print(e, flush=True)
    except PermissionError as e:
        print(f'{e.filename} cannot be written. Close the game, or an antivirus that holds the file, and try again.',
              flush=True)
    except OSError as e:
        print(f'{e.strerror or e}: {e.filename or ""}. Free some space or choose another folder. {WHAT_NEXT}', flush=True)
    return 1
