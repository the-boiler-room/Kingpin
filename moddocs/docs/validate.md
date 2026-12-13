# The validator

`kpvalidate` checks your files (models, textures, properties, effects, music and sounds) without starting the game. It is built from the engine's own loaders, so it accepts and rejects exactly what the game does,
and it says it in the engine's words.

```text
kpvalidate [--strict] [--game DIR] PATH...
```

| Argument | Meaning |
|---|---|
| `PATH` | a file, or a folder (a mod directory, searched recursively) |
| `--game DIR` | the retail install (`DIR` or `DIR\main`). Originals of models and images are read from it, read-only. `--base` is the same. |
| `--strict` | the glTF features the loader ignores become errors, and a warning gives exit code 1 |

Build it with `build-opt.cmd validate` (it writes `build-opt\validate\kpvalidate.exe`).

## Output

One line per finding, the same finding once:

```text
models/weapons/v_tomgun/lhand.props:0: warning: deprecated: the bare name is deprecated (removed in the next format version): rename it ...
models/t/one.md2.props:2: error: unknown key
```

`file:line: error|warning|note: message`. Line 0 means the finding is about the file, not one line of a text file. A **note** is information
(for example how a glTF colour is drawn, see [Models](models.md#colour)) and never changes the exit code. A summary goes to the error stream.

| Exit code | Meaning |
|---|---|
| 0 | no errors (warnings are allowed) |
| 1 | warnings, under `--strict` |
| 2 | at least one error |

## What it checks

- **`.glb` and `.gltf`** replacement models against their original (a `.gltf` with its buffer and image files; both names in one folder is an error), or,
  without an original, as a [glTF-only model](models.md#new-models) (a warning that says what servers and 1999 clients need): every rejection of [Models](models.md) (more than 64 materials or clips, a missing sub-object number,
  an image that is not embedded, unknown extras keys, texture coordinate sets, factor ranges) and every announcement of a feature that is ignored. Then the model's
  `.props` and `.frames`, and how the glTF colours are drawn under those properties: a warning for a `baseColorFactor` that is not drawn, a note for the colour path.
  [PBR materials](models.md#pbr): the `shading` key in the file and in the `.props`, every pbr rejection (normal or occlusion maps without the key, key
  conflicts, normals, the normal map's content, the files the `.props` names), the warnings (a single-channel metallic-roughness image, triangles with zero
  texture area under a normal map) and the notes (which image is the base colour; the +Y convention). A model's `.props` beside a glTF replacement is
  judged with the replacement (as the engine reads it), not against the original. It is not the Khronos glTF-Validator: it checks what the
  engine reads and rejects. The synthetic pbr test files pass the Khronos validator with no errors (its warnings: normal maps without
  `TANGENT`, on purpose).
- **`X.mdx.props`, `X.md2.props`, `X.sp2.props`, `X.tga.props`, `X.png.props`, `sprites/effects.props`**: every key, value and range, and blocks that name no material of the model.
  A bare `X.props` is reported as deprecated, or as an error when a model and an image could both claim it.
- **`.frames`** against the replacement, or the original when there is no `.glb`.
- **Images**: PNG and JPEG replacements next to an original, and `hires/`: they decode; size, alpha and aspect against the original; a JPEG over an original with alpha
  is an error (the engine ignores it).
- **Music** (`music/`): the names the game plays (`TrackNN.ogg`, `NN.ogg`; other names, other formats, sub-folders and track 0 are warnings, unused); each `.ogg` is
  decoded whole with the engine's own reader (page structure and checksums, Ogg Vorbis only, mono or stereo, 1 to 192 kHz); `NN.ogg` beside `TrackNN.ogg` is unused.
  See [Audio](audio.md#music).
- **Sounds** (`sound/`): every `.wav` with the engine's whole-file check (codec, channels, sample size, block align, rate, truncation, loop points: errors), a warning
  for a mono 8 / 16 bit file above 22050 Hz (played as in 1999, which aliases); every `.ogg` decoded whole, and a warning when it has no original `.wav`.
  See [Audio](audio.md#sounds).
- **Sound sets** (`sound/X.wav.props`): the engine's own parser (every key, value and range, blocks, the line and size limits), then every layer file with the
  engine's readers (exists, loads, no loop point, at most 30 s; a stereo file in a `listener = other` layer is a warning, an error under `--strict`), `use`
  (the target exists and holds a set, no chains), and the original sound beside it. Then a **loudness report**: for each way the set can sound (your
  own sound or another's, indoors or outdoors), the layers that can play there are mixed at their loudest (each layer's loudest file at its highest
  `volume`, after its `delay`, at the distance where the fades add up to the most). A summed peak above 0 dBFS is a warning (the mixer clamps, it does
  not limit), and so is a loudness more than 6 dB from the original's. Loudness here is the largest RMS over 400 ms windows of the mono mix, in dBFS,
  unweighted (not the K-weighted, gated LUFS of ITU-R BS.1770). `--report` prints the figures as a note for every set. Nothing is normalised at run time.
  See [Sound sets](audio.md#sound-sets).
- **Casings** (`X.eject`, `event ... eject` in `.frames`): the file against the engine's own parser (every key, range and path rule, one line each), the model and
  sounds it names, the `X.frames` beside it (it must have an eject event, or nothing triggers the file), and in `.frames` the eject lines and the `X.eject` they need.
  See [Casings](casings.md).
- **Sound events** in `.frames` (`event`, `mute sound`): the positions against the model's frames, the clip times against the `range` lines, the sound
  names and that the sounds exist. See [Animation](animation.md#sound-events).

Files are judged inside the folder that holds `models/`, `textures/`, `sprites/`, `pics/`, `hires/`, `env/`, `players/`, `maps/`, `music/` or `sound/`. Without `--game`, a file whose
original is not in your folder reports "no original".

## The rule for the format

The formats are frozen at **format version 1** (see [Properties](props.md#format-version-1)). A new key is added only with documentation and validator coverage first.
