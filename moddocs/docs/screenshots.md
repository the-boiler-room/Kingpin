# Screenshots and capture

The `screenshot` console command (or the key bound to it) writes the screen to `<gamedir>/scrnshot/`.

## Format

| Cvar | Default | Result |
|---|---|---|
| `screenshot_quality 0` | default | lossless. PNG, or TGA with `screenshot_format tga`. |
| `screenshot_quality 1`...`100` | | JPEG at that quality |
| `screenshot_format` | `png` | the lossless format: `png` or `tga` |
| `screenshot_name 1` | `0` | file names start with the map's name |

The 1999 game wrote TGA. The community patch's readme defines quality 0 as TGA. Here 0 means PNG unless you set `screenshot_format tga`.

## Names

Files are named `kingpin000.png` ... `kingpin999.png`, or `<map>000.png` with `screenshot_name 1` (for example `kpdm1000.png`).

- The number is the first one that is not taken. **Any** of the three extensions counts as taken, so numbers keep going up when you switch format.
- After 1000 files, `SCR_ScreenShot_f: Couldn't create a file` is printed.
- A successful screenshot prints `Wrote kingpin005.png`. A failure prints `Couldn't write ...`.
- The folder `scrnshot` is created if it does not exist.

!!! note "Planned"
    `screenshot nomsg`, `nohud` and `nogun` (the community patch's variants) are not built.
