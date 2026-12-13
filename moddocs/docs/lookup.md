# How files are found

When the game wants an image or a model, several files could answer. This page gives the order.

## Images

The game asks for an image by its original name, for example `textures/a/b.tga` or `pics/c.pcx`. The renderer then
looks for the first of these that exists:

| Step | File | Condition |
|---|---|---|
| 1 | `textures/a/b.png` | beside the original |
| 2 | `textures/a/b.jpg` | beside the original |
| 3 | `hires/textures/a/b.tga` | `r_hires 1` (the default) |
| 4 | `hires/textures/a/b.png` | `r_hires 1` |
| 5 | `hires/textures/a/b.jpg` | `r_hires 1` |
| 6 | `textures/a/b.tga` | the original |

Details:

- The same order applies to a request for a `.pcx`. The extension is swapped: `pics/c.pcx` is replaced by `pics/c.png`
  or `hires/pics/c.tga`.
- A candidate that exists but cannot be decoded is skipped, with a message, and the search goes on. A corrupt PNG
  falls back to the next step.
- The image is registered under the **requested** name. Anything that works by name keeps working: the image cache, pain
  skins, `.props` files (they are keyed on the original name, `X.tga.props`; there is no `hires/X.props`).
- A request for a `.png` or `.jpg` name directly (a glTF material, or `skin = PATH` in a `.props` file) is decoded as it
  is. There is no further substitution. `.jpeg` is not recognised.
- Nothing in `hires/` is ever requested from a server.

### Hi-res packs

The `hires/` folder follows the community patch's convention. Files in `<gamedir>/hires/` mirror the tree
(`hires/textures`, `hires/env`, `hires/models`, `hires/players`, `hires/pics`). They override the original without
replacing it, and TGA is looked at before PNG. Turn the overlay off with `r_hires 0` and `vid_restart`.

!!! info "Our own tools write beside the original"
    The tools in this guide write `X.png` beside the original. `hires/` is a read-only compatibility overlay for packs
    made for the community patch. A `X.png` beside the original wins over `hires/`.

## Models

The original `.mdx` or `.md2` always loads first. The game still needs it for the frame count, the effect emitters
(muzzle flash and similar) and the sub-object structure. Then:

| Step | File | Condition |
|---|---|---|
| 1 | `models/x/y.glb` or `models/x/y.gltf` | `r_gltf 1` (the default); with both, the higher-priority game folder's (both in one folder: neither) |
| 2 | `hires/models/x/y.mdx` or `.md2` | `r_hires 1`, same format as the original, same frame count |
| 3 | `models/x/y.mdx` or `.md2` | the original |

If the `.glb` is rejected (the console says why), the game goes on to step 2, then step 3.
A `hires/` model whose frame count differs from the original is rejected with a message.

Sprite models (`.sp2`) have no replacement lookup. They can have a `.props` file with effect keys.

When there is **no** `models/x/y.mdx` (or `.md2`) at all, `models/x/y.glb` or `y.gltf` is loaded stand-alone (modern clients only):
see [Models: new models](models.md#new-models).

## Music

CD track N is played from `music/TrackNN.ogg`, else `music/NN.ogg`, else the CD. The file from the higher-ranked game directory wins whatever its name
(the rank rule below); at the same rank `TrackNN.ogg` wins. See [Audio](audio.md#music).

## Sounds

A requested `sound/X.wav` is played from `sound/X.ogg` beside it when that exists in the same or a higher-ranked game directory, else from `X.wav`. A refused
`.ogg` falls back to the `.wav`. See [Audio](audio.md#sounds).

A [sound set](audio.md#sound-sets) is `sound/X.wav.props` beside the sound (keyed on the requested name, so a set on `X.wav` also applies when `X.ogg`
plays). It is honoured only from the same or a higher-ranked game directory than the sound itself; a lower-ranked one is ignored with one console line.
The files a set names are found like any sound. A `use` line names another sound's set by its sound name.

## The game-directory rank rule

Every game directory has a rank. `main` is lowest. Directories added later (a mod) rank higher.
The loose files and the pak files of one directory share one rank.

A replacement is used only if it comes from the **same or a higher** rank than the file it replaces. This applies to
`X.png` and `X.jpg`, to the `hires/` files, to `X.glb`, to `X.props`, to `sound/X.ogg` and to the music files.

Examples:

| Situation | Result |
|---|---|
| `main` has `b.tga`, `main` has `b.png` | the PNG is used (same rank) |
| `main` has `b.tga`, the mod has `b.png` | the PNG is used (higher rank) |
| the mod has `b.tga`, `main` has `b.png` | the PNG is **ignored**: the mod's own texture wins |
| the mod has `b.tga`, `main/hires/b.png` exists | ignored for the same reason |
| the original does not exist in any directory | the replacement is used from wherever it is |

Rejected candidates are reported at developer level: `... ignored, ... comes from a higher-priority game directory`.

!!! tip "Rule of thumb"
    Put replacements in the game directory that owns the original, or in a directory that ranks higher.

!!! note "`.eject` files"
    An `X.eject` is found like the `.frames` it sits beside: through the file system, the highest-ranked folder wins, and the eject events need the `.eject` beside the
    `.frames` file they are written in.

!!! note "`.frames` files"
    `.frames` files are found through the file system like any other file. The engine does not apply the rank check to
    them.

Inside one game directory, a file in a pak wins over a loose file **of the same name**. A replacement has a different
name (`b.png` against `b.tga`), so this rarely matters. It matters when you want to override another `b.png` that is
inside a pak: put yours in a higher-ranked directory.

## The logical size rule

World texture coordinates, HUD pictures and sprites are laid out by an image's size. A replacement keeps the
**original's** size for layout, and uses its own pixels only for what is drawn.

- A 1024 by 1024 PNG for a 256 by 256 wall texture aligns exactly like the original, only sharper.
- If no original exists, the decoded size is the logical size.
- Pictures from the `hires/` overlay follow the same rule.

## Alpha rules

An image "has alpha" when at least one pixel has an alpha value other than 255. The renderer decides some things from
that.

**JPEG never replaces an image that has alpha.** JPEG has no alpha channel. If the original has alpha, `X.jpg` is
skipped (developer message: `JPEG cannot replace ..., which has alpha`) and the search goes on. This also applies to
`hires/X.jpg`.

**A PNG that changes whether an image has alpha changes how it is drawn.** With `developer 1`, the engine reads the
original too, and prints `warning: X has alpha, the original Y has none` (or the reverse).

**Model skins and the 1999 reflection path.** In the 1999 renderer, a model whose first skin has alpha is drawn twice:
once with the environment (reflection) map, and once with its skin. A model whose skin is a plain RGB image (every
pixel opaque) is drawn once. So:

- If you replace a skin that has alpha, keep an alpha channel in the replacement.
- If you replace a plain RGB skin, save the PNG without alpha, or with every pixel at 255.
- The `reflection` property can change this decision on purpose. See [Properties](props.md).

A model with its own skin (`skin = embedded` or `skin = PATH`) follows its **own** skin's alpha for the reflection
decision when `reflection = auto`. Stock content is not affected.

## Properties: the layers

Property values come from layers. A later layer wins over an earlier one, key by key.

| Layer | Source | Notes |
|---|---|---|
| 1 | Engine defaults | the 1999 values |
| 2 | Derived from the data | MD2 against MDX, sub-objects, replacement or not, real normals. For world surfaces: the surface flags. |
| 3 | The glTF material | metallic, roughness, alpha mode, embedded images |
| 4 | The image's own `.props` | beside the image a material shows |
| 5 | The model's `X.props` | wins over everything |

Run-time state (a flashing entity, a translucent entity, a shell, the skin number) is not a layer. It decides *which*
value applies, as in 1999. The property says what the value is.

If both layers 4 and 5 set the same key, layer 5 (the model's `.props`) wins, whichever file loads first.

World surfaces use layers 2 and 4 only. Effects use layers 1, 2, 4 and 5; see [Effects](effects.md).

!!! note "File names"
    A `.props` file is named after the full name of the file it describes: `y.mdx.props`, `b.tga.props`. The bare `foo.props` of
    the earlier format is read only when no model and image of that base name could both claim it, with a deprecation line.
    See [Properties](props.md#where-a-props-file-goes).
