# Ring Fit Recomp

**Ring Fit Recomp** is a static recompilation of *Ring Fit Adventure* (Nintendo Switch, 2019) into a native x86-64 application for Windows with a Vulkan renderer ([docs/architecture.md](docs/architecture.md)). It plays with the real Ring-Con and Joy-Cons over Bluetooth, or with a gamepad, keyboard and mouse.

The port grew out of a *Tears of the Kingdom* recompilation. The lifter, the host runtime and the graphics front end come from it, and parts of the documentation and the installer still carry that name and are being reworked ([Not yet adapted](#not-yet-adapted)).

> [!IMPORTANT]
> **No game files are included.** You need your own legally obtained copy of *Ring Fit Adventure*, dumped from your own console: the base game and the 1.2.0 update. Instructions for obtaining those files will not be provided.
>
> The game is built from your files on your machine, so the result contains the game. It is for your own use. Do not share it.

## Status

Early development: the game is playable on Windows, but visual bugs and crashes are still expected. Only game version **1.2.0** (title `01002FF008C24000`, update `01002FF008C24800`) is supported; its patch set is `recomp/patches-rfa120.txt`.

No release is published yet. For now you build it from source ([Building](#building-from-source)).

Report problems as issues, following [CONTRIBUTING.md](CONTRIBUTING.md).

## Features

Made for Ring Fit Adventure:

- Real **Ring-Con and Joy-Con** support over Bluetooth (`runtime/joycon.c`): the right Joy-Con is read with the ring on its rail (squeeze, pull, tilt and aim), the left one is the leg strap (jogging, squats, leg poses), both with HD rumble ([docs/controls.md](docs/controls.md), "Joy-Cons and the Ring-Con")
- Heart-rate measurement through the right Joy-Con's IR camera (`ir`, [docs/settings.md](docs/settings.md)); experimental, and `docs/controls.md` still says it is not read
- Without Joy-Cons the ring and leg strap are emulated: ZR squeezes the ring, ZL pulls it, the right stick tilts it, and the left stick or L jogs
- A themed launcher, `HealthyRPG-Launcher.exe`, for resolution, aspect ratio, controls and key bindings ([docs/launcher.md](docs/launcher.md))
- Native code, not emulation
- 60 fps by default; the game's frame rate follows the emulated display's rate, up to the monitor's refresh rate (experimental)

Graphics and platform, from the shared port:

- Custom game resolutions up to 8K, supersampling and AMD FSR 1 upscaling
- 16:10 (handhelds), 3:2, 21:9 and 32:9 game resolutions, with the camera and the interface in that shape
- HDR10 output with peak, game and HUD brightness settings
- Anisotropic texture filtering up to 16x
- In-game settings menu (F1) and performance overlay (F10)
- Keyboard, mouse and gamepad with remapping, rumble and gyro; Xbox and PlayStation button prompts
- Stereo or 5.1 surround sound output
- Shaders prepared ahead instead of during play
- Discord Rich Presence, off by default

## Not yet adapted

These come from the *Tears of the Kingdom* port. They are not checked against Ring Fit Adventure, and some may not work:

- **The installer and release scripts.** The setup (`installer/`, `tools/make_release.py`, the `TotK-Setup` names) still expects TotK's base game and its 1.1.0, 1.2.1 or 1.4.3 updates. Build from source instead.
- **NVIDIA DLSS / DLAA.** Its G-buffer and motion-vector patches were written for TotK.
- **Mods, Atmosphère cheats and quick save** ([docs/mods.md](docs/mods.md), [docs/cheats.md](docs/cheats.md)). Quick save is written for TotK 1.4.3.
- **Linux.** The release scripts exist from the TotK port; Ring Fit has not been verified there, and the Joy-Con reader is written for Windows.
- Parts of [docs/building.md](docs/building.md), [docs/installer.md](docs/installer.md) and [docs/architecture.md](docs/architecture.md) still describe TotK.

## Languages

The game keeps the text and voices of every language it shipped with. The port's own in-game menu (F1) comes in the languages below and follows the Windows display language; the menu has its own choice on its Menu tab. The setup's texts are for the installer described above.

| Language | Setup | In-game menu |
|---|:---:|:---:|
| English | ✅ | ✅ |
| Русский | ✅ | ✅ |
| Português (Brasil) | ✅ | ✅ |
| 简体中文 | ✅ | ✅ |
| Deutsch | ✅ | English |
| Français | ✅ | English |
| Español | ✅ | English |
| Italiano | ✅ | English |
| Nederlands | ✅ | English |
| 日本語 | ✅ | English |
| 한국어 | ✅ | English |

Spotted a clumsy phrase, or want your language added? The setup texts are in `installer/text/<language>.json`, the menu texts in `runtime/ui_text.c`; open an issue or a pull request ([CONTRIBUTING.md](CONTRIBUTING.md)). Fixes from native speakers are welcome.

## Planned

- VRR
- A setup that builds Ring Fit Adventure 1.2.0 on the player's machine, and a first release
- Documentation and installer reworked for Ring Fit

## Playing

Requirements: Windows 10 or later, an x86-64 CPU with SSE4.2 (AVX2/FMA machines get a faster build), a GPU with Vulkan 1.3 and `VK_EXT_external_memory_host`, and a lot of free disk space while building (about 60 GB for the work folder, [docs/building.md](docs/building.md)). For the real Ring-Con you need the Joy-Cons paired over Bluetooth.

1. Build the game from source ([Building](#building-from-source)).
2. Build the launcher with `build-launcher.bat` and put `HealthyRPG-Launcher.exe` next to `ringfit.exe`, or run `ringfit.exe` directly.
3. In the launcher, pick the aspect ratio, resolution and controls, and press *Begin Adventure*. It writes `ringfit.ini`, which you can also edit by hand ([ringfit.ini.example](ringfit.ini.example) lists every key; [docs/settings.md](docs/settings.md) covers the rest).

Controls and Joy-Con pairing: [docs/controls.md](docs/controls.md).

## Credits

Ring Fit Recomp builds on the projects below. What was taken from each, with its license, is listed in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). The repository's commit history was squashed for this release; the upstream contributors' work is credited here and in `LICENSE` and `THIRD_PARTY_NOTICES.md`.

- [LAS Recomp](https://github.com/peiikai/LASRecomp)
- [MacNativeGames](https://github.com/ly05010419/MacNativeGames)
- [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile) and [nxnative](https://github.com/seedds/nxnative)
- [SavageWindRecomp](https://github.com/Revivedx/SavageWindRecomp)
- [Ryujinx](https://github.com/Ryujinx/Ryujinx)
- [deko3d](https://github.com/devkitPro/deko3d)
- [hactool](https://github.com/SciresM/hactool)
- [SDL 3](https://libsdl.org), [Dear ImGui](https://github.com/ocornut/imgui), [AMD FSR 1](https://github.com/GPUOpen-Effects/FidelityFX-FSR), [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator), [libopus](https://opus-codec.org), [libvpx](https://chromium.googlesource.com/webm/libvpx), [Zstandard](https://github.com/facebook/zstd)
- [Switchbrew](https://switchbrew.org) and the Switch homebrew community

## License

The project's own code is under the [MIT License](LICENSE); third-party code keeps its own license ([THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)). The license grants nothing for Nintendo's game.

Ring Fit Recomp is an independent, non-commercial fan project, not affiliated with or endorsed by Nintendo. *Ring Fit Adventure*, *Ring-Con*, *Joy-Con* and *Nintendo Switch* are trademarks of Nintendo.

## Building from source

[docs/building.md](docs/building.md) lists the toolchain and the steps; the build version is `rfa120`, which the tools use by default. Everything the build writes stays under `build\` and `generated\`, which git ignores; run `tools/check_content.py` before a commit. Testers: [docs/tester-guide.md](docs/tester-guide.md). The launcher and its build: [docs/launcher.md](docs/launcher.md).

The repository is on Radicle as `rad:z4FRkA5XddnK9joFuV57c6Akua4po` (`rad clone rad:z4FRkA5XddnK9joFuV57c6Akua4po`).

Most of the code and documentation is written by AI coding agents (Claude Code) under the maintainer's direction; the maintainer plays every build and decides what is merged. [AGENTS.md](AGENTS.md) holds the rules they work under.
