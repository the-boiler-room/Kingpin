# KPX Engine & Renderer (Kingpin Extended)

GPL v2 fork of [`kp-community/Kingpin`](https://github.com/kp-community/Kingpin) powering **KPX (Kingpin Extended)** (`kingpin_kpx.exe`, `ref_kpx.dll`, `kpx_launcher.exe`, and side-by-side `gamex86_kpx.dll`).

Built on the public Community Kingpin engine and OpenGL renderer (derived from id Software's GPL v2 Quake II 3.19 source — see [LICENSE](LICENSE), [gnu.txt](gnu.txt), and [CREDITS.md](CREDITS.md)).

## Overview

- **Superproject & Releases:** [`the-boiler-room/kpx`](https://github.com/the-boiler-room/kpx) ([Latest Release](https://github.com/the-boiler-room/kpx/releases/latest))
- **Modular Ragdoll Plugin:** [`the-boiler-room/Ragdoll`](https://github.com/the-boiler-room/Ragdoll)
- **KPX Server Forks:** [`the-boiler-room/kpded2`](https://github.com/the-boiler-room/kpded2) · [`the-boiler-room/monkey-mod`](https://github.com/the-boiler-room/monkey-mod)
- **Download & Player Guide:** [theboilerroom.party/kpx](https://theboilerroom.party/kpx)

### Key KPX Additions
- **Launcher & Presets (`src/launcher/`):** Native Win32 launcher with **Vanilla**, **Patched**, and **Full KPX** presets, individual feature toggles, and SHA-256 verified auto-updates (`kpx_updater.c`).
- **Extended Engine & Protocol (`src/engine/`):** Protocol 33 extended limits (QBSP, larger maps/models/entities/strings) with automatic per-map fallback to stock Protocol 32 servers and classic mods, F4 on-demand voting & server transfer HUD, `\info\` GameSpy server browser with populated-first sorting, MP3/OGG mapper music & speakers, and modular ragdoll plugin bridge (`#ifdef KP_OPTIONAL_RAGDOLL`).
- **Renderer (`src/ref_gl/`):** Chunked VBO/EBO + 2D texture-array world renderer, smooth projected spotlight flashlight with dynamic shadows, R2-A item cooldown timer wheels, monochrome HUD icons, and matching multiplayer first-person weapon hands.
- **Game Compatibility Layer (`src/game_compat/`, `tools/kpx_game_overlay.py`, `tools/retail_save_gen.py`):** Patches your own external Kingpin 1.21 SDK + `NavLib.lib` at build time to produce side-by-side `gamex86_kpx.dll` with retail 1.21 savegame compatibility. No retail game binaries, assets, or SDK sources are included in this repository.

## Building (Windows / MSVC)

Requires Visual Studio (x86 MSVC toolset) and Python 3:

```powershell
# Engine, OpenGL renderer, launcher, and offline validation tests:
.\build-opt.cmd ref_gl engine launcher timescaletest animtest logtest crashtest sndsettest casingtest srvlisttest dlschedtest xdltest feattest qbsptest kpxnettest kpxvertest updatertest hudvotetest

# Optional side-by-side gamex86_kpx.dll (requires your own Kingpin 1.21 SDK + NavLib.lib and the-boiler-room/Ragdoll):
.\build-opt.cmd game_ragdoll retailsavetest "SDKDIR=C:\path\to\kingpin-sdk" "NAVLIB=C:\path\to\NavLib.lib" "RAGDOLL_DIR=..\ragdoll"
```

See [JOYEUSE.md](JOYEUSE.md) for architecture notes and build target details.
