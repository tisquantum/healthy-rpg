"""What the launcher program runs: the window, or one of the windowless modes RecompLauncher uses.

    HealthyRPG-Launcher                  the window: settings, the Ring-Con check, the setup, Begin Adventure
    HealthyRPG-Launcher --prepare ...    build the game from the player's own copy (prepare.py)
    HealthyRPG-Launcher --play [ARGS]    start the game at once; ARGS go to ringfit.exe, whose exit code comes back

Imports are absolute because the PyInstaller exe (tools/build_launcher.py) runs this file outside the package.
"""
import os
import signal
import subprocess
import sys


def play(args):
    from launcher import paths, settings
    game = paths.game_dir()
    exe = game / settings.GAME_EXE
    if not exe.is_file():
        print('The game is not built yet. Run the setup first.', flush=True)
        return 1
    # The game keeps its log in logs/ only while its stderr is no file (runtime/main.c log_open); a launcher that
    # collects our output in one must not cost the player that log.
    process = subprocess.Popen([str(exe), *args], cwd=game, stderr=subprocess.DEVNULL)
    if os.name != 'nt':   # asked to end: the game gets the same request and closes itself
        signal.signal(signal.SIGTERM, lambda *_: process.terminate())
    code = process.wait()
    return 128 - code if code < 0 else code   # ended by a signal: the number a shell reports


def main(argv=None):
    args = sys.argv[1:] if argv is None else argv
    if args[:1] == ['--prepare']:
        from launcher import prepare
        return prepare.main(args[1:])
    if args[:1] == ['--play']:
        return play(args[1:])
    from launcher.app import main as window
    return window(args)


if __name__ == '__main__':
    sys.exit(main())
