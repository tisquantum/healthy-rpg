# RecompLauncher

[RecompLauncher](https://recomplauncher.com) installs the port, sets it up and starts it. `recomplauncher.json` in the repository root tells it how; the release scripts copy it next to `HealthyRPG-Launcher.exe` and to the AppImage's root. Its format is described in RecompLauncher's `docs/DEVELOPERS.md`.

- **Setup** runs `HealthyRPG-Launcher --prepare` (`launcher/prepare.py`) with the player's files. It prints `progress <0-1> <text>` lines, and `wrong-input <id> <reason>` for a file it cannot use; the ids are those of `inputs`, and `tools/game_source.py` words the reasons.
- **Play** runs `HealthyRPG-Launcher --play`, which starts the game directly and returns its exit code.
- **Files**: everything is written below `RECOMPLAUNCHER_DATA` (`launcher/paths.py`): `game/` is the built game with its settings and saves, `cache/` the build's working files. The port downloads nothing and does not update itself.
- **Settings** go to `game/ringfit.ini`. RecompLauncher looks for a key only in the section it is told, so each key is written as `section/key`, with the section `runtime/cfg.c` and `ringfit.ini.example` use.
- **Key bindings** use key names alone (`bind_a = e, space`), which leaves the controller's buttons as they are.

`tests/recomplauncher_test.py` checks every key, section, value and default against `runtime/cfg.c`. Settings of the port that have no effect in *Ring Fit Adventure* yet (field of view, render scale, the frame limit, DLSS and others whose code patches exist only for the game the port grew out of) are left out on purpose: add one when its patch exists.
