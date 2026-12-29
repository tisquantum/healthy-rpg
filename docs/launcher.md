# Launcher

`HealthyRPG-Launcher.exe` (on Linux the AppImage) edits `ringfit.ini`, shows your Ring-Con and Joy-Cons live, builds the game from your own copy and starts it.

## The window

- **Screen**: aspect ratio and resolution (listed sizes or a typed `WxH`), fullscreen, picture and movie shape, HUD width, frame-rate limit, presentation mode, render scale and field of view. A resolution writes `output_res`, `window_size` and `patch_output`; without the last one the game keeps drawing at 1920x1080.
- **Controls**: button layout and prompts, motion, vibration, stick dead zone, camera speed, mouse camera.
- **Key Bindings**: click Set, then press the key or mouse button; Reset returns a button to its default. Writes `bind_<button> = <key>` ([controls.md](controls.md), "Remapping").
- **Ring-Con**: a live picture of the ring, the right Joy-Con and the leg strap, and the switches `ringcon`, `joycon`, `ringcon_invert` and `ir`.

Other lines and comments in `ringfit.ini` stay as they are, and a new file starts from `ringfit.ini.example`.

### The live Ring-Con picture

Pair both Joy-Cons in the system's Bluetooth settings and slide the right one into the ring. What is connected is in colour, what is missing is a grey outline with the reason beside it, and the ring bends and turns with yours. The small lamps at the foot of the window show the same on every tab.

The picture comes from `ringfit.exe --joycon-status` (`runtime/joycon.c`, `joycon_status_main`): the game's own code reads the controllers, so what is green there is what the game gets. It prints about 20 lines a second until its standard input closes. The launcher stops it before the game starts, because only one program can hold a Joy-Con. It needs a built game of this version or later.

## Setting the game up

A release holds no game code and no game files. *Set up game* builds the game on your PC from your own dump of *Ring Fit Adventure*: a `.nup` that holds the 1.2.0 update, or the game and its 1.2.0 update as `.xci`, `.nsp`, `.xcz` or `.nsz` with your `prod.keys`. It needs about 5 GB of free space. Your files are only read.

The result goes to `userdata/game` in the release folder, for the AppImage to `~/.local/share/healthy-rpg/game`, and with RecompLauncher to its data folder. It holds `ringfit.ini`, your saves (`profile/`) and `logs/`. After an update of the release, *Set up game* builds the game again from the data it kept, without your files.

The same without a window:

```
HealthyRPG-Launcher.exe --prepare --game=FILE [--update=FILE] [--prod-keys=FILE] [--title-keys=FILE]
HealthyRPG-Launcher.exe --play
```

The game follows your system's language. Its Chinese and Korean draw with fonts of the Switch's own firmware, which a copy of the game does not hold, so on a system in one of those languages the setup chooses English. With the fonts from your own console in `shared-fonts/` beside the built game ([settings.md](settings.md), `shared_fonts`), set `lang` in `ringfit.ini`.

### When the setup stops

The last line says why. It is safe to start it again: it carries on from the game data it already unpacked. The details of a failed translation or compile are in `userdata/cache/build/logs`. An antivirus that removes a file of the bundled compiler is a common cause of "The compiler in this folder does not start"; unpack the release again and allow the folder.

## Build

Releases, which bring the compiler and can build the game: `tools/make_release.py` (Windows zip) and `tools/make_release_linux.py` (AppImage); each explains itself at its top.

```powershell
.\build-launcher.bat                      # or: python tools\build_launcher.py [--install-to GAME_DIR]
```

This writes `build\launcher\HealthyRPG-Launcher.exe`, the window alone, for a game built from source (PyInstaller is installed with pip when missing). Put the exe next to `ringfit.exe`; it also finds the newest `build\<version>\ringfit.exe` of a source tree, or takes `--game DIR`. From source: `python -m launcher`.

`python -m launcher --selftest` opens every tab and closes; `python tests\launcher_test.py` runs the tests.
