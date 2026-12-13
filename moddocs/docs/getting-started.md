# Getting started

## Game directories

The game reads files from game directories. The stock one is `main`. A mod has its own directory, started with
`+set game <mod>`. A mod directory has higher priority than `main`.

```text
Kingpin/
  main/                      the stock game (pak files and loose files)
    hires/                   optional overlay, see below
    textures/                loose files go in the same tree as the originals
    models/
    sprites/
  mymod/                     your mod: +set game mymod
    textures/
    models/
    sprites/effects.props
```

Put your files in your own mod directory when you can. A mod directory is searched first, and it keeps `main` clean.
The [rank rule](lookup.md#the-game-directory-rank-rule) explains what happens when `main` and a mod both have a file.

## Where each kind of file goes

Paths are relative to a game directory, and they mirror the original file's path.

| You make | File | Goes next to |
|---|---|---|
| Replacement texture | `textures/a/b.png` or `b.jpg` | the original `textures/a/b.tga` |
| Replacement skin or pic | `.png` or `.jpg` | the original `.tga` or `.pcx` |
| Hi-res pack | `hires/textures/a/b.tga` (or `.png`, `.jpg`) | the `hires/` folder of the game directory |
| Replacement model | `models/x/y.glb` | the original `models/x/y.mdx` or `y.md2` |
| Animation states | `models/x/y.frames` | the original model |
| Model properties | `models/x/y.mdx.props` | the original model |
| Texture properties | `textures/a/b.tga.props` | the image `b.tga` (or its replacement) |
| Effect properties | `sprites/effects.props` | the `sprites` folder |

!!! warning "Use lower-case names"
    The engine lower-cases a requested image name before it looks for files. Name your files in lower case so that
    they are found on every file system.

## Reloading

Most files are read when something loads, not every frame.

| What changed | When it is read again |
|---|---|
| A texture, skin or hi-res image | when the image loads: a new map, or `vid_restart` |
| A model (`.glb`, `.frames`, `.props`) | when the model loads: a new map, or `vid_restart` |
| `sprites/effects.props` | at every registration, which means every map load |
| `r_gltf`, `r_pbr`, `r_hires`, `gl_pow2` | the next load, or `vid_restart` |

When in doubt, type `vid_restart`. It reloads every image and model. If a map still looks unchanged, check the console
(next section).

## Console messages to watch

Open the console with the key you have bound to it (the tilde key by default).

Problems are always printed. Successes are printed only in developer mode, so turn it on while you work:

```text
developer 1
vid_restart
```

What you see:

| Message | Meaning |
|---|---|
| `GL_FindImage: X replaces Y (decoded WxH, reported WxH)` | a replacement image was taken (developer mode) |
| `GL_FindImage: X uploaded at WxH, has_alpha N` | the size the image was uploaded at (developer mode) |
| `Mod_ForName: X replaced by Y.glb` | a `.glb` was accepted (developer mode) |
| `Mod_ForName: replacement for X rejected: REASON (using the original)` | the `.glb` was refused. Always printed. |
| `FILE line N: REASON` then `FILE rejected: N error(s), none of the file is applied` | a bad line in a `.props` file rejects the file. Always printed. |
| `FILE: deprecated: the bare name is deprecated ...` | a `foo.props` that is still read; rename it as the line says. |
| `Mod_ForName: animation declaration for X rejected: REASON` | a bad `.frames` file. Always printed. |
| `... ignored, ... comes from a higher-priority game directory` | the rank rule skipped your file (developer mode) |
| `textures/x.tga: material from its .props` | a map texture has a `.props` that changes a value. Printed at map load. |
| `effect N: K .props line(s) apply` | an effect has `.props` lines. Printed at map load. |

The [Troubleshooting](troubleshooting.md) page lists more messages.

## A first replacement

1. Copy `textures/a/b.tga` out of the game and edit it, or paint a new image of any size.
2. Save it as `b.png` in your mod directory, in `textures/a/`.
3. Start the game with `+set game mymod +set developer 1` and load a map that uses the texture.
4. Look for `GL_FindImage: textures/a/b.png replaces textures/a/b.tga` in the console.

The texture keeps the **logical size** of the original, so a 1024 by 1024 replacement of a 256 by 256 texture lines up
on the wall the same way, only sharper. See [How files are found](lookup.md#the-logical-size-rule).
