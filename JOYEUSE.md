# Joyeuse Branch (`joyeuse`)

Local feature branch created on top of `origin/modern-optimized` (`b5dea48`), porting the standalone game-compatibility modules and verified bugfixes from `kingpin_decomp`.

**Non-retail layout:** Binaries built with `build-opt.cmd` / `opt.mak` use modern MSVC (SSE2, `/O2`) and do **not** match retail 1.21 addresses. Do not load the community `wsock32.dll` binary patch with these builds.

## What Was Added

1. **Modern MSVC `gamex86.dll` Build (`opt.mak` `game` target + `src/game_compat/` + `tools/retail_save_gen.py`):**
   - Compiles your external Kingpin 1.21 SDK (`SDKZIP=` or `SDKDIR=`) linked against your SDK `NavLib.lib` (`NAVLIB=`) using MSVC 2022 (`/O2 /Oi /GS- /MT /arch:SSE2 /fp:precise /Z7 /Gy`, linked `/OPT:REF /OPT:NOICF /NODEFAULTLIB:LIBC` without LTCG so map symbols remain distinct).
   - Proprietary Kingpin 1.21 SDK source files stay strictly out of Git; staging and patched outputs go under `build-opt/game/`.
   - Includes a compiler-independent retail 1.21 savegame reader (`src/game_compat/retail_save_reader.inc`, `retail_save_bindings.c`, `retail_save_targets.json`, `retail_save_retention.json`) that preflight-validates save/level files, keeps the 16 dormant callback roots linked via `/INCLUDE:`, translates retail 1.21 function/mmove offsets to the modern DLL's linked addresses via sorted binary search, and verifies in two link passes that all 1,050 targets match between seed and final links.
   - Applies `src/game_compat/retail_flame_frames.h` to `P_WEAPON.C` so `Weapon_FlameThrower` carries the explicit retail-effective trailing `{..., 16, 0}` terminator without reading out-of-bounds.

2. **Original Retail Windows Resources (`tools/winres.py`, optional `RESEXE=` on `engine`):**
   - Extracts the 4 numeric PE resources (`RT_ICON`, `RT_DIALOG`, `RT_MENU`, `RT_GROUP_ICON`) from a user-supplied retail 1.21 `kingpin.exe` into `build-opt/engine/original-windows.res` and links them into `build-opt/engine/kingpin.exe`.

3. **Portable Toolchain Auto-Detection (`tools/vc14env.cmd`):**
   - Auto-detects installed VS 2022 editions (`BuildTools`, `Community`, `Professional`, `Enterprise`) and installed Windows 10/11 SDK versions while honoring `VCT`, `WSDK`, and `WV` overrides.

4. **Engine Bugfixes:**
   - `src/engine/client/cl_main.c` (`CL_CheckSystem`): switched `GlobalMemoryStatus` + signed `(int)ms.dwTotalPhys` (which overflowed >2 GiB RAM systems and clamped `gl_maxtexsize` to `128`) to `GlobalMemoryStatusEx` with safe unsigned math and `INT_MAX` clamp.
   - `src/engine/client/cl_ents.c` (`CL_FlameThrowerEffects`, `CL_FlameThrowerEffects2`): always initialize `head` and `forward` before checking `r_sfx_pause->value` so paused flame drawing never dereferences uninitialized stack state.
   - `src/engine/qcommon/common.c` (`Com_Error`), `src/engine/win32/vid_dll.c` (`VID_Error`), `src/engine/win32/sys_win.c` (`Sys_Error`), `src/engine/game/q_shared.c` (`Com_sprintf`): replaced unbounded `vsprintf` calls with bounded `_vsnprintf` + explicit NUL termination.

5. **Unit Test (`tools/validate/retailsave_test.c`):**
   - Offline test suite covering `KP_SaveBindingsInit` validation and `KP_SaveTranslateOffset` binary search edge cases.

## Build & Test Commands

```cmd
rem Renderer + Engine (optional RESEXE embeds original icon/menu/dialog resources)
build-opt.cmd ref_gl
build-opt.cmd engine RESEXE=C:\Games\kingpin\kingpin.exe

rem Game DLL from external Kingpin 1.21 SDK zip or directory
build-opt.cmd game SDKZIP=C:\path\to\Kingpin-SDK-v1.21-master.zip
build-opt.cmd game SDKDIR=C:\path\to\kingpin-sdk

rem Retail save binding unit tests
build-opt.cmd retailsavetest
build-opt\retailsavetest\retailsave_test.exe
```
