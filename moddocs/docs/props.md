# Properties (`.props`)

Every behaviour of the model renderer is a **property** with a value. The 1999 look is the default value of each property,
worked out from the original files. A `.props` text file sets other values. Nothing needs a mode switch.

## Where a `.props` file goes { #where-a-props-file-goes }


| File | Describes | Holds |
|---|---|---|
| `models/x/y.mdx.props` or `y.md2.props` | the model `y.mdx` or `y.md2` | model keys, material keys, `material` blocks |
| `textures/a/b.tga.props` (`b.pcx.props`, `b.png.props` or `b.jpg.props` for those names) | the image `b.tga`, `b.pcx`, `b.png` or `b.jpg` | [texture keys](textures.md#world), material keys, effect keys |
| `sprites/effects.props` | effects | [effect keys](effects.md) |
| `models/x/s.sp2.props` | the sprite model `s.sp2` | effect keys |

The file name is **the full name of the file it describes, plus `.props`**: the extension is kept, so a model `foo.mdx` and an image
`foo.tga` never share a file. For an image, `b.tga.props` also describes a requested `b.tga` that is replaced by `b.png` or `b.jpg`, and so
does `b.png.props`; if more than one of these exists for one image, none is read and the console says so. A `.props` is honoured only from the
same or a higher-ranked [game directory](lookup.md#the-game-directory-rank-rule) than the file it describes.

!!! warning "The bare name `foo.props` is deprecated"
    The earlier format used `foo.props` (the extension replaced). It is still read for one more release **when it is unambiguous**, with
    a deprecation line that names the new file. If a model and an image of the same base name both exist (`foo.mdx` and `foo.tga`), the bare
    `foo.props` is **not read**, and the console tells you to rename it `foo.mdx.props` or `foo.tga.props`. If the full-name file exists too,
    the bare one is ignored, with a warning. Rename your files now; the bare name stops working in the next format version.

## Syntax

```ini
# a comment
key = value[, value ...]

material 0:              # a block: an MDX sub-object number ...
  roughness = 0.3
material body:           # ... or a glTF material's name (not case sensitive)
  skin = embedded
material *:              # every material
  specular = 1
```

- One `key = value` per line. `#` starts a comment.
- Keys are not case sensitive. Words are separated by single spaces (extra spaces and tabs are ignored).
- Values are numbers, words or paths. Lists are separated by commas or spaces.
- Colours are 0 to 255 per channel. Above 255 brightens, at most 1024.
- `material NAME:` or `material N:` starts a block. `N` is an MDX sub-object number or a glTF material index (0 to 999);
  `NAME` is a glTF material name; `*` is every material. Outside a block, material keys apply to every material.
  Model keys are not allowed inside a block.
- File names (paths in values) are game-relative: no `..`, no drive letter, no leading slash, under 64 characters,
  printable characters only, none of `" * ? < > |`.
- At most **256 lines** and **64 KB** per file. More than 256 lines is an error (the file is rejected), and a file over 64 KB is rejected.

### Error reporting

**One error policy** (the same as for [`.frames`](animation.md#syntax)): a file with any error is **rejected whole**. Every error is reported
once with its line, then one line says that none of the file is applied, so a typo can never leave a half-applied file:

```text
models/x/y.mdx.props line 4: number out of range
models/x/y.mdx.props rejected: 1 error(s), none of the file is applied
```

A `material NAME:` or `material N:` block that names a material the model does not have is an error too.

Messages you may see: `unknown key`, `unknown value`, `no value`, `expected numbers`, `expected one number`, `number out of range`,
`expected 'key = value'`, `a model key inside a material block`, `a model key in a texture's .props`,
`a texture's .props cannot name a skin`, `an effect key: it belongs in sprites/effects.props ...`, `not an effect key`, and
`no material 'X' in this model`. Texture-level keys in a model's file (`texture scale`, `texture max size`, `texture wrap`, `flow speed`, `dlight`, `normal texture`, `normal scale`, `relief direct`, `relief specular`, `ripple tiling`, `ripple scroll`) are
rejected with "belong in the image's own .props".

## Model keys

Set these once for the whole model.

| Key | Values | Default | Notes |
|---|---|---|---|
| `lighting` | `table`, `directional`, `flat` | `table` | `table` uses the 1999 shading table. The entity's own directional flag still selects directional lighting. `directional` asks for the 12-light model for any entity. `flat` draws the spot's light without shading by normals. |
| `lighting directional` | `lights`, `vertex3`, `retail` | MD2 `vertex3`, MDX `lights` | `retail` means what 1999 did for the format |
| `lighting rgb` | r, g, b, 0 to 1024 | 255, 255, 255 | scales the light colour, the directional lights and the ambient. Not shells. |
| `lighting ambient` | 0 to 1 | 0.05 | ambient for directional lighting |
| `lighting min` | 0 to 1 | 0.1 | minimum light for entities with the minlight flag |
| `lighting point scale` | 0 to 4 | 0.4 | scale of the light-point sample under directional lighting |
| `lighting lights` | N [, S], N 0 to 12, S 0 to 3 | 12, 3 | how many lights, and how many of them static |
| `lighting fullbright` | 0 to 4 | 1 | brightness for fullbright entities |
| `lighting dim` | 0 to 4 | 0.8 | brightness for dim-light entities |
| `glow` | amplitude, speed, floor, each 0 to 100 | 0.02, 7, 0.2 | the pulse of glowing entities |
| `dlight response` | `origin [linear] [N]`, `vertex`, `world` | `origin linear 256` | how dynamic lights fall off across the model (below) |
| `normals` | `table`, `file`, `smooth` | `table`. A replacement with its own normals: `file`. | `smooth` smooths the normals of an original model at load. Skeletal models always use `file`. |
| `shadow` | `none`, `md2`, `mdx`, `retail` | MD2 `md2`, MDX `mdx` | the shadow style. `retail` is the format's own. |
| `shell normals` | `retail`, `own` | original `retail`, replacement `own` | which normals a powerup shell uses |
| `shell offset` | 0 to 64 | 4 | how far a shell stands off the surface |
| `reflection los` | units, 0 to 100000 | 196 | per-vertex line of sight nearer than this counts for reflection |

`dlight response`: the default adds a dynamic light to the **whole model** from the entity's origin. `origin linear N` changes
only the divisor (1 to 65536). `vertex` evaluates the light at every vertex, in the shader. `world` uses the world's own light
formula at every vertex. With `vertex` or `world`, the first 8 dynamic lights are used, and the entity's `scale` and rigid layer offsets are not
applied to the light positions.

## Material keys

These apply to a material (a sub-object of an MDX, a glTF material), or to all of them outside a block. They are also valid in an image's `.props`.

| Key | Values | Default | Notes |
|---|---|---|---|
| `skin` | `engine`, `embedded`, `PATH` | `engine` | `engine`: the 1999 skin rules. `embedded`: the glTF material's own base-colour image. `PATH`: an image file. |
| `skin N` | `PATH`, N 0 to 63 | none | the image to use where the engine would choose skin number N (skin number, part skin or pain skin slot). Up to 8 per material. |
| `alpha` | `auto`, `opaque`, `mask [CUTOFF]`, `blend [FACTOR]` | `auto` | glTF `alphaMode` becomes the value here. `mask` default cutoff 0.5. Numbers 0 to 1. |
| `reflection` | `auto`, `none`, `PATH` [`, alpha`] | `auto` | `auto`: the skin's alpha channel decides the two-pass reflection (see [alpha rules](lookup.md#alpha-rules)). `none` turns reflection off. `PATH` names the reflection image. |
| `reflection strength` | 0 to 4 | 1 | |
| `specular` | 0, 1 | 0; a glTF material with metallic above 0.01: 1 | |
| `metallic` | 0 to 1 | 0 | from glTF `metallicFactor` |
| `roughness` | 0 to 1 | 1 | from glTF `roughnessFactor` |
| `specular floor` | 0 to 1 | 0.35 | the highlight colour is at least this bright at its strongest component |
| `env` | `none`, `engine`, `PATH` | `engine` | the environment map (the engine's reflection map). `PATH` for your own. |
| `env strength` | 0 to 1 | 0.4 | how much environment is mixed in (times metallic) |
| `env gain` | 0 to 8 | 1.4 | |
| `mr texture` | `none`, `embedded`, `PATH` | the glTF's embedded image, else `none` | PNG or JPEG data image: green roughness, blue metallic. Not colour. |
| `shading` | `retail`, `pbr` | `retail` (or the glTF material's `extras.kingpin.shading`) | `pbr`: the glTF metallic-roughness shading with normal and occlusion maps, glTF models only. Changes the defaults and rules of several keys: see [PBR materials](models.md#pbr). Added in format version 1 on 2026-12-02. |
| `texture scale` | `auto`, `intensity`, `gamma`, `raw` | `auto` | image's own `.props` only. See [Textures](textures.md#colour). |
| `texture max size` | 16 to 16384 | the image's cap | image's own `.props` only |

`alpha = blend` and `alpha = mask` move the entity into the translucent pass, or cut pixels, for the model as decided by its
first material (`mask` works per run). `alpha = opaque`, `mask` or `blend` turns `reflection = auto` off, because the alpha then means something else.

Specular highlights follow the light the 1999 lighting already uses. They are not drawn for shells, shadows or the reflection pass.

## Rules that are not obvious

- **The default is derived, not fixed.** A key that you do not write has the value the engine derived from the data (the table's "Default" column).
  Writing the default value changes nothing.
- **Reflection (opt-in).** `reflection = auto` follows the model's own skin when its first material has one. Stock content is not affected.
- **Pain skins and per-entity skin numbers.** With `skin = embedded` or `skin = PATH`, skin numbers, part skins and pain skins are ignored for that
  model: one model, one image. To keep the variants, leave `skin` alone and replace the original's skin images by name, or use `skin N = PATH`.
- **Texture layer.** The image's `.props` is read for the image a material shows by default (its own skin, else the model's first skin). Part skins
  and pain skins chosen at draw time do not re-select layer-4 values.
- **The `props` digest.** The `r_modeldigest` command prints a `props` line per model with the resolved values, which is the quickest way to check what the engine made of your file.

## Precedence

Lowest first: engine defaults, derived values, the glTF material, the image's `.props`, the model's `.props`. See
[How files are found](lookup.md#properties-the-layers).

## Examples

A shiny original Tommy gun, no Blender, no glTF:

```ini
# models/weapons/v_tomgun/tomgun.mdx.props
specular = 1
metallic = 1
roughness = 0.25
specular floor = 0.6
env strength = 0.8
env gain = 2.2
normals = smooth
```

The same gun with a separate skin by file name:

```ini
skin = models/weapons/v_tomgun/tgskin_gold.png
```

A see-through gun:

```ini
alpha = blend 0.45
reflection = none
```

Warmer characters, in each part's file (head, body, legs):

```ini
lighting rgb = 420, 320, 200
```

Chrome gloves for every view weapon that uses one skin, in the **image's** file:

```ini
# models/weapons/v_colt/handskin.tga.props, beside handskin.tga
texture scale = intensity
specular = 1
metallic = 1
roughness = 0.2
```

Dynamic lights that fall off across a model:

```ini
lighting = table
dlight response = vertex
```

Per-material control of a glTF model:

```ini
material body:
  skin = embedded
material glass:
  alpha = blend 0.4
  reflection = none
```

!!! info "Online compatibility"
    `.props` files are client-side. Keys that brighten a model (`lighting rgb`, `lighting min`, `lighting fullbright`) or make it
    see-through (`alpha`) can show a player more than the 1999 look does. See [Online play](online.md#fairness).

## Removed { #deprecated }

!!! failure "`skin own` and `kingpin_skin` no longer exist"
    `skin own [PATH]` and `skin original` in a `.frames` file, and `extras.kingpin_skin` in a glTF file, were aliases of
    `skin = embedded | PATH | engine`. They are **removed** (format version 1). A `.frames` file with a `skin` line is rejected with
    `the 'skin' line was removed ...: write 'skin = embedded' (or 'skin = PATH', 'skin = engine') in the model's X.mdx.props`;
    a glTF file with `extras.kingpin_skin` is rejected with the same advice. Write `skin = ...` in the model's `.props` file.

## Not built

- Standalone glTF models, so emitters, frame counts and sub-object hiding are data capabilities, not keys.
- A per-skin table of embedded textures beyond `skin N = PATH`.
- Model `.props` keys for glTF PBR normal and occlusion textures (`occlusion strength`): on glTF models those maps come from the glTF material ([PBR materials](models.md#pbr)). For plain BSP world textures, `normal texture`, `normal scale`, `relief direct`, `relief specular`, `ripple tiling`, and `ripple scroll` are supported in the texture's own `.props` ([World surface keys](textures.md#world)).

## Format version 1 { #format-version-1 }

The property format is **frozen** at version 1. From now on a new key needs its documentation and its validator coverage first (see [The validator](validate.md)).
Everything not in these tables is an "unknown key" error. The key names are not case sensitive; Lines are `KEY = VALUE`.

| Group | Keys | Where |
|---|---|---|
| Model keys (16) | `lighting`, `lighting directional`, `lighting rgb`, `lighting ambient`, `lighting min`, `lighting point scale`, `lighting lights`, `lighting fullbright`, `lighting dim`, `glow`, `dlight response`, `normals`, `shadow`, `shell normals`, `shell offset`, `reflection los` | `X.mdx.props`, `X.md2.props` |
| Material keys (16) | `skin`, `skin N`, `alpha`, `reflection`, `reflection strength`, `specular`, `metallic`, `roughness`, `specular floor`, `env`, `env strength`, `env gain`, `mr texture`, `texture scale`, `texture max size`; `shading` (added 2026-12-02, [PBR materials](models.md#pbr)) | model files (outside or inside a block), image files |
| World surface keys (9) | `lighting rgb`, `flow speed`, `dlight`, `normal texture`, `normal scale`, `relief direct`, `relief specular`, `ripple tiling`, `ripple scroll` | image files |
| Texture keys (3) | `texture scale`, `texture max size`, `texture wrap` | image files |
| Effect keys (15) | see [Effects](effects.md#format-version-1) | `sprites/effects.props`, image files, `X.sp2.props` |
| Blocks (2 + effect blocks) | `material NAME:`, `material N:` (model files); `effect ...:` blocks (effect files) | |
| Removed | `trim`, `trim vertices` (effects), `skin own` (`.frames`), `extras.kingpin_skin` (glTF) | errors |
| Deprecated, read for one more release | the bare file name `X.props`; the flat extras keys of [Models](models.md#format-version-1) | warnings |

A `.props` file may start with a UTF-8 byte order mark (an editor's); it is skipped. Value types: a word from the listed set, numbers within the listed range, or a game-relative path (no `..`, no drive, no leading slash, under 64 characters). One error
in a file rejects the whole file, and the console or the validator names the line.
