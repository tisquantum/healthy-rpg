"""Build the launcher exe: python tools/build_launcher.py [--out DIR] [--install-to GAME_DIR]

Packs launcher/ into one windowed exe with PyInstaller (installed on demand with pip) as
build/launcher/HealthyRPG-Launcher.exe. Put the exe next to ringfit.exe, or pass --install-to to copy it there. It also
finds a source tree's newest build/<version>/ringfit.exe by itself. The one-click wrapper is build-launcher.bat.
"""
import argparse
import importlib.util
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
NAME = 'HealthyRPG-Launcher'


def ensure_pyinstaller():
    if importlib.util.find_spec('PyInstaller'):
        return
    print('build_launcher: installing PyInstaller')
    subprocess.run([sys.executable, '-m', 'pip', 'install', 'pyinstaller'], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument('--out', default=str(ROOT / 'build' / 'launcher'), help='output folder')
    ap.add_argument('--install-to', help='also copy the exe into this game folder')
    args = ap.parse_args()
    out = Path(args.out).resolve()
    work = out / 'work'
    ensure_pyinstaller()
    cmd = [sys.executable, '-m', 'PyInstaller', '--noconfirm', '--clean', '--onefile', '--windowed', '--name', NAME,
           '--distpath', str(out), '--workpath', str(work), '--specpath', str(work),
           '--paths', str(ROOT), '--add-data', f'{ROOT / "ringfit.ini.example"};.',
           '--icon', str(ROOT / 'runtime' / 'ringfit.ico'), '--add-data', f'{ROOT / "runtime" / "ringfit.ico"};.',
           str(ROOT / 'launcher' / 'start.py')]
    subprocess.run(cmd, check=True, cwd=ROOT)
    exe = out / f'{NAME}.exe'
    if not exe.is_file():
        sys.exit(f'build_launcher: {exe} was not produced')
    if args.install_to:
        dest = Path(args.install_to)
        dest.mkdir(parents=True, exist_ok=True)
        shutil.copy2(exe, dest / exe.name)
        print(f'build_launcher: copied to {dest / exe.name}')
    print(f'build_launcher: {exe}')


if __name__ == '__main__':
    main()
