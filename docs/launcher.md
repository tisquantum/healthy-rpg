# Launcher

`HealthyRPG-Launcher.exe` is a themed window that edits `ringfit.ini` and starts `ringfit.exe`. Tabs:

- **Screen**: aspect ratio and resolution (the shapes and sizes the installer prepares HUD layouts for, or a typed `WxH`), fullscreen, picture and movie shape, HUD width, frame-rate limit, presentation mode, render scale and field of view.
- **Controls**: button layout and prompts, motion, vibration, stick dead zone, camera speed, mouse camera.
- **Key Bindings**: click Set, then press the key or mouse button; Reset returns a button to its default. Writes `bind_<button> = key:<name>, pad:default` (`docs/controls.md`, "Remapping").
- **Ring-Con**: `ringcon`, `joycon`, `ringcon_invert` and `ir`.

Choosing a resolution writes `output_res` and `window_size`. Other lines and comments in `ringfit.ini` stay as they are, and a new file starts from `ringfit.ini.example`.

## Build

```powershell
.\build-launcher.bat                      # or: python tools\build_launcher.py [--install-to GAME_DIR]
```

This writes `build\launcher\HealthyRPG-Launcher.exe` (PyInstaller is installed with pip when missing). Put the exe next to `ringfit.exe`; it also finds the newest `build\<version>\ringfit.exe` of a source tree, or takes `--game DIR`. From source: `python -m launcher`. `python -m launcher --selftest` opens every tab and closes; `python tests\launcher_test.py` runs the ini and option tests.
