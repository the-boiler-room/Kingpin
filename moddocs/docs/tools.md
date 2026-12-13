# Tools

Python scripts and a validator come with the engine source, in `tools/`. The scripts use only the Python standard library. The validator is a small C program: see [The validator](validate.md).
`mdx2gltf.py` and `mkreplace.py` take the path of **your own installed copy** of the game as an argument; `gltf2mdx.py` reads only your own model.

!!! warning "Their output is derived from game data"
    Both tools read the game's own files and write converted copies. Those copies are the game's data in another format. Use them to test,
    to look at conventions, or as a starting point for your own work. **Do not redistribute them.**

## `tools/models/mdx2gltf.py`

Converts `.mdx` and `.md2` models to one `.glb` with every animation frame as a morph target.

```text
python tools/models/mdx2gltf.py GAMEDIR OUT.glb MODEL [MODEL ...] [--game main] [--fps 10]
```

| Argument | Meaning |
|---|---|
| `GAMEDIR` | the install directory (the one that holds `main/`) |
| `OUT.glb` | the file to write. Several models go into one file. |
| `MODEL` | model paths inside the game, for example `models/x/y.mdx` |
| `--game` | the game directory the models come from (default `main`) |
| `--fps` | frame rate of the stepping animation (default 10) |

What it writes, per model:

- one node and one mesh; MDX sub-objects become primitives with `extras.kingpin.subobject`;
- the base shape is frame 0; morph target *k* is frame *k*;
- the first skin as an embedded PNG, with a material;
- MDX emitters in the node's extras, and an empty child node per emitter named `emitter_<k>_type_<t>`;
- `extras.kingpin.model` (the model path) and `extras.kingpin.winding_reversed`.

The axes are converted from the game's to glTF's, and Blender's importer turns them back. Open the result in Blender to learn the conventions.
Put a converted, unchanged `.glb` back beside its original, and the model draws the same as the original, within float rounding.

## `tools/models/gltf2mdx.py` { #gltf2mdx }

Bakes the `.mdx` (or `.md2`) that servers and 1999 clients need from your glTF model. It reads only your file: its output is yours.

```text
python tools/models/gltf2mdx.py IN.glb|IN.gltf OUT.mdx|OUT.md2 [--name models/x/y.mdx] [--frames FILE] [--skin NAME ...] [--write-skin]
                               [--emitters FILE.json] [--compare ORIG.mdx]
```

| Argument | Meaning |
|---|---|
| `--name` | the model's game path: selects its mesh nodes by `extras.kingpin.model` (default: the output path) |
| `--frames` | the frame mapping (default: `IN.frames` beside the input, else `extras.kingpin.frames`) |
| `--skin` | the skin names written into the file (repeatable; default: the output name with `.tga`) |
| `--write-skin` | writes the first material's base colour (texture times factor, PNG only) as that `.tga` beside the output, for 1999 clients |
| `--emitters` | a JSON list of emitters: `{"node": NAME, "type": T, "flags": F, "mode": M, "speed": S, "frames": "all" or [n, ...]}`; each is attached to the vertex nearest to the node in frame 0 |
| `--compare` | decodes `ORIG.mdx` and the output and compares what the engine draws (used by the round-trip test) |

It samples the frames by the engine's own rules ([morph frames](models.md#morph-frames), skeletal clips, [mesh nodes](models.md#mesh-nodes)),
converts to the game's axes, quantises every frame to 8 bits (scale = range / 255), welds vertices that move together, writes one triangle strip
per triangle in the order the engine draws the glTF, the sub-object numbers, the per-frame hit boxes of every sub-object, and the emitters that
`mdx2gltf.py` stored in the extras. Limits of the 1999 formats: 2048 vertices after welding; one skin for the whole model (a second material's
image is not carried over: paint one atlas); an `.md2` has no sub-objects and no emitters.

## `tools/textures/mkreplace.py`

Makes PNG or JPEG replacements from the install's own TGA and PCX files.

```text
python tools/textures/mkreplace.py --install GAMEDIR [--game main] [--dest DIR] COMMAND ...
```

| Command | What it does |
|---|---|
| `list PATTERN` | lists installed images that match, for example `"textures/pv_*"` |
| `bsp MAP` | lists the textures a map uses |
| `make NAMES...` | writes replacements next to the originals (or into `--dest`) |
| `remove NAMES...` | deletes the `.png` or `.jpg` made for those names |
| `clean` | removes everything `make` wrote |

`make` options (combinable):

| Option | Meaning |
|---|---|
| (none) | lossless: the same pixels the renderer's own loader produces, written as PNG |
| `--tint R,G,B` | multiplies the channels |
| `--solid R,G,B` | flattens the colour (to find which surface uses a texture) |
| `--opaque` | sets every alpha to 255 (to test a replacement that differs in alpha) |
| `--scale N` | upsamples N times and overlays a grid, which shows detail that exists only at full size |
| `--format` | `png`, `jpg` or `tga` (default png) |
| `--quality Q` | JPEG quality (default 92) |

Every file written is listed in `.mkreplace.lst` in the destination, so `clean` can remove them.

A good start for a texture mod: `mkreplace.py ... make --scale 4 textures/a/b.tga`, then edit the result.

!!! note "Planned"
    A validator that checks `.glb`, `.props`, `.frames` and `effects.props` files and says what the engine will accept, ignore or reject. See [Roadmap](roadmap.md).

## `tools/validate/mkcasing.py` { #mkcasing }

Writes a complete synthetic [casing ejector](casings.md) as a mod folder: a brass box as the casing model (a stand-alone `.glb`), one decaying sine per surface as
the impact sound with its sound set, the Tommy gun's `tomgun.eject`, and with `--frames-from FILE` a copy of the Tommy gun's `tomgun.frames` with the two `eject`
events appended. `--variant handoff` writes a casing that stays at the port (speed 0, no gravity, a large box), and `bad-key`, `bad-range`, `bad-model`, `bad-sound` write
the four ways an `.eject` is rejected.

```text
python tools/validate/mkcasing.py OUTDIR [--frames-from tomgun.frames] [--variant NAME]
kpvalidate --game INSTALL OUTDIR
```

The example has one validator warning, by design: a stand-alone `.glb` casing has no `.mdx`, so only modern clients draw it.

## `tools/validate/mksndset.py` { #mksndset }

Writes a complete example [sound set](audio.md#sound-sets) as a mod folder: the Tommy gun set of the [worked example](audio.md#sound-sets-example)
(own and other layers, a distance crossfade, free indoor and outdoor tails, the four `use` files), made of synthetic tones, noise bursts and clicks.
With `--events` it adds a `tomgun.frames` with reload [sound events](animation.md#sound-events) and `mute sound` for the server's reload sound.

```text
python tools/validate/mksndset.py OUTDIR [--events]
kpvalidate --report --game INSTALL OUTDIR
```

Copy OUTDIR into the install as a mod folder and start with `+set game NAME`; replace the tones with your recordings, keeping the names or editing the
`.props`.
