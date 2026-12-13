# Effects (`sprites/effects.props`)

Effects are the game's sprites: fire, smoke, explosions, light flares, bullet impacts, rain, beams and the muzzle flash.
They follow the same property model as models. The 1999 look is the default of every key.

## Where effect keys go

| Place | Form | Applies to |
|---|---|---|
| `sprites/effects.props` | blocks `effect N:` ... | the effects you name |
| beside an image, for example `sprites/fire.tga.props` next to `fire.tga` | no blocks | every effect drawn with that image |
| beside a sprite model, `s.sp2.props` next to `s.sp2` | no blocks | that sprite model |

`sprites/effects.props` wins where both it and an image's file set the same key. The effect file is read at every map load.
It has no game-directory check, because it describes no single file.

Blocks:

| Block | Effect |
|---|---|
| `effect N:` | the SFX sprite type `N` (0 to 255). The textured particle types and the muzzle flash types use the same numbers, because they index the same images. |
| `effect particle:` | all particles (0, 50, 51, 52) |
| `effect particle N:` | one of 0, 50, 51, 52 |
| `effect weather:` | the weather (rain) triangles |
| `effect beam:` | beams |
| `effect *:` | everything |

A key written outside a block applies to every effect.

```ini
# sprites/effects.props
effect 8:                 # small smoke
  blend = add
effect 9:                 # flames
  size = 1.5
  lifetime = 0.5
effect *:
  fog = fade
```

Syntax, comments and error reporting are the same as for [model properties](props.md#syntax). A file may not contain model keys,
material keys (except `alpha`), or texture-level keys; `alpha = opaque` is rejected. At map load, an effect that differs prints
`effect N: K .props line(s) apply (differs X)`.

## Keys

| Key | Values | Default | Applies to |
|---|---|---|---|
| `blend` | `auto`, `alpha`, `add`, `modulate` | `auto` | every path |
| `color` | r, g, b, 0 to 1024 | 255, 255, 255 | vertex colours. Above 255 needs the effect shader. |
| `intensity` | 0 to 8 | 1 | brightness, through the effect shader |
| `alpha` | `auto`, `blend F`, `mask C` | `auto` | `blend` multiplies alpha by F. `mask` cuts pixels below C (SFX draws). F and C are 0 to 1. |
| `size` | S, or W, H, 0 to 8 | 1 | SFX width and height, particle scale, textured particle, weather and muzzle quad size, sprite model frame |
| `lifetime` | 0 to 4 | 1 | SFX sprite types only; not the one-frame sprites. Ignored with a message on particles, weather and beams. |
| `fade near` | `auto`, `off`, D0, D1 | `auto` | SFX. `auto` is the 1999 hard cut for close sprites. `off` has no close cut. `D0, D1` ramps alpha from 0 at D0 to full at D1 (0 <= D0 < D1 <= 65536). |
| `fade far` | `off`, D0, D1 | `off` | SFX. Alpha ramps from full at D0 to 0 at D1. |
| `fog` | `auto`, `off`, `fade` | `auto` | `off`: no fog on the effect. `fade`: the fog colour is black for the effect, so an additive sprite fades out in fog instead of turning fog-coloured. |
| `soft` | 0 to 4096 units | 0 (off) | soft effects: fade out within that distance of the surface behind (below) |
| `texture` | PATH | the type's image | replaces the type's image. Sprites spawned afterwards use it. Missing file: `effect N: texture X not found (the original stays)`. |
| `frames` | COLS, ROWS, each 1 to 16 | 4, 4 for types 110, 111 and 116; else 1, 1 | treats the image as a sheet animated over the sprite's life |
| `flip` | `auto`, `off` | `auto` | `off`: no random mirror of the sprite |
| `ramp` | 9 colour values and a threshold, 0 < t < 1 | the game's | particles 50, 51 and 52 only |
| `width` | 0 to 8 | 1 | beams |
| `texture wrap` | `repeat`, `clamp` | `repeat` | only in an image's own `.props` |

A key whose value equals the derived default changes nothing.

### The 1999 quirks under `blend = auto`

In 1999 the blend function of a sprite depends on its type: types 9, 16, 128, 110 and 111 are additive (type 8 on some
renderers); the others use alpha. Particles, weather triangles and beams **inherit** whatever blend function was last set.
The sprite's flags, the sprite at the head of a group, and a colour-modulation state carried between sprites also play a part.
`blend = auto` keeps all of that. An explicit value is the effect's own function, even inside the carried state.

### Programs

`intensity` and a `color` channel above 255 are drawn by a small shader. The console says `fx: program PROPS built` the first
time. An install that does not use them never builds it.

### Soft effects

`soft = D` copies the scene depth once per frame and fades an effect out within `D` units of the wall or floor behind it, so smoke does
not cut into geometry. If the driver cannot do it, the effect draws hard, and the console says so (`soft effects: ... drawn hard`).
It is not used for depth-hacked sprites.

### Trimming (removed)

`trim` and `trim vertices` existed in an earlier build and were removed in format version 1. They are now "unknown key" errors.

## Examples

```ini
# smoke puffs that glow
effect 8:
  blend = add
```

```ini
# sprites/fire.tga.props, beside fire.tga: warmer fire everywhere that image is used
color = 255, 180, 120
```

```ini
# brighter explosions
effect 110:
  intensity = 2.5
```

```ini
# fire fades to black in fog instead of turning fog-coloured
effect 9:
  fog = fade
effect 16:
  fog = fade
```

```ini
# smoke does not cut into the wall behind it
effect 8:
  soft = 16
```

```ini
# all particles twice as big; rain at half alpha
effect particle:
  size = 2
effect 21:
  alpha = blend 0.5
```

!!! info "Online compatibility"
    Effects are drawn by the client. Making smoke thinner (`alpha`, `size`, `lifetime`) or fire dimmer can change what a player sees.
    See [Online play](online.md#fairness).

!!! note "Planned"
    Not built: effect files per map, names instead of numbers, trimming of the fade-quad types.

## Format version 1 { #format-version-1 }

The effect keys are **frozen** at version 1. A new key needs its documentation and its validator coverage first.

| Kind | Names |
|---|---|
| Effect keys (15) | `blend`, `color`, `intensity`, `alpha`, `size`, `lifetime`, `fade near`, `fade far`, `fog`, `soft`, `texture`, `frames`, `flip`, `ramp`, `width` |
| Texture level (in an image's file) | `texture wrap` |
| Blocks | `effect N:`, `effect particle:`, `effect particle N:`, `effect weather:`, `effect beam:`, `effect *:` |
| Removed | `trim`, `trim vertices`: "unknown key" |
