# Textures

This page covers every image the game draws: world textures, model skins, sprites, sky boxes, HUD and menu pictures.
They all go through one loader, so everything here applies to all of them unless it says otherwise.

## Formats

| Format | Use | Notes |
|---|---|---|
| TGA | original, and `hires/` | the 1999 loader: true-colour, 24 or 32 bit, uncompressed or RLE |
| PCX | original | 8-bit paletted, the 1999 loader. Replace it with a PNG or a `hires/` TGA. |
| PNG | replacement | 8 or 16 bit; 16 bit is reduced to 8. With or without alpha. |
| JPEG | replacement | no alpha. Never replaces an image that has alpha. |

How PNG and JPEG are read:

- Pixels are taken **as stored**. PNG gamma chunks and colour profiles are ignored, as they are for TGA.
- An image without alpha is treated as fully opaque, the same as a 24-bit TGA.
- The original TGA and PCX files are still read by the 1999 code. They are never routed through the new decoder.
- Decoding is from memory, so replacements inside a pak file work.
- A file that does not decode is reported (`GL_FindImage: can't decode ...: REASON`) and skipped. The next candidate is
  tried, and in the end the original.

Where replacements go and in which order they win is on [How files are found](lookup.md).

## Sizes { #sizes }

- A replacement can be **any size**, up to **4096** on a side. It does not have to be a power of two.
- Decoding stops at 8192 on a side. A larger file is refused with a message.
- Memory is the practical limit: the engine is 32-bit. A `.glb` carrying several 8192 maps failed to decode (out of memory) and the
  model fell back to its original (2026-12-04, the Tommy's arms). Keep maps at 4096 or below; the upload is capped at 4096 anyway.
- The upload size is the smaller of 4096 and the driver's own maximum texture size. A larger image is scaled down to fit.
- The picture keeps the original's [logical size](lookup.md#the-logical-size-rule), so layout does not change.
- `gl_picmip` still lowers the size of mipmapped images, as in 1999.

Developer mode (`developer 1`) prints the size an image was uploaded at, so you can check:
`GL_FindImage: textures/a/b.tga uploaded at 1024x1024, has_alpha 0`.

Two cvars control sizes:

| Cvar | Default | Meaning |
|---|---|---|
| `gl_maxtexsize` | `4096` | Upper limit for **original-format** images (TGA, PCX). PNG, JPEG and `hires/` images are limited by the 4096 cap and the driver only. |
| `gl_pow2` | `0` | `1` rescales every upload to a power of two, as in 1999. Needs `vid_restart`. |

An old `config.cfg` that saved `gl_maxtexsize 128` or `256` (the 1999 defaults) is overridden once, with the console
line `gl_maxtexsize 256 from config.cfg ignored once`. The `cfg_version` cvar remembers that this happened, so a value you
set afterwards is kept. The video menu's texture quality slider offers 128 up to 4096.

### The stock-texture full-size change { #stock }

The 1999 game cut every image to 256 by 256 at most and rescaled it to a power of two. The modern build no longer does
that to stock textures, as the community patch does not either.

- Thirty-three stock textures are affected: five larger than 256 pixels and 28 that are not a power of two (world
  textures, item skins, one sprite).
- Menu and HUD pictures (`pics/`) keep the 1999 upload, so the stock menus and HUD look the same. A **community** HUD
  picture above 256 pixels stays capped at its original name. A `hires/` or PNG version of it is not capped.
- This is a deliberate step away from "identical to 1999". With `gl_pow2 1` only the size cap is lifted, and the
  rescale to a power of two still happens.

!!! info "Online compatibility"
    Texture size does not change anything on the network.

## Colour handling { #colour }

The engine does not show the pixels of a file as they are. It runs two tables over most images as they are uploaded:

- the **intensity** table multiplies each channel by the `intensity` cvar (default `2`) and clamps at 255;
- the **gamma** table applies `vid_gamma`.

Which images get which table (the `texture scale = auto` rule, which is the 1999 rule):

| Image | Tables |
|---|---|
| World textures | intensity, then gamma |
| MD2 model skins | intensity, then gamma |
| MDX model skins | gamma only |
| Sprites | gamma only |
| Pictures and sky images (not mipmapped) | gamma only |

### Why a texture from Blender can look brighter

The game's art was painted dark on purpose. The intensity table doubles it, and the game's lighting is tuned for that.
A texture painted to look right in Blender (or in an image editor) goes through the same doubling, so it comes out
brighter in the game than you expected.

The `texture scale` key in the image's `.props` file chooses what is done:

| Value | What happens |
|---|---|
| `auto` | the table above (the default; the 1999 behaviour) |
| `intensity` | intensity, then gamma |
| `gamma` | gamma only |
| `raw` | nothing: the pixels are used as stored |

```ini
# textures/a/b.tga.props, beside textures/a/b.tga
texture scale = gamma
```

Use `gamma` or `raw` for a texture that was painted to its final brightness. Use `raw` for data textures (a
metallic-roughness map is always uploaded raw by the engine).

### PBR materials { #pbr }

A glTF material with [`shading = pbr`](models.md#pbr) is the one exception to these tables. Its images are uploaded by a fixed rule, whatever
their `.props` say:

| Image | Upload |
|---|---|
| base colour (the glTF texture, `skin = PATH`, `skin N = PATH`), emissive | `vid_gamma` only (no intensity), then stored as **sRGB** (`GL_SRGB8_ALPHA8`): the GPU decodes it to linear light before filtering; the mip levels are made in linear light |
| normal map | raw; each mip level's vectors renormalised |
| metallic-roughness, occlusion | raw |
| the environment image (`env = engine` or `PATH`) | sRGB, no `vid_gamma`; its mean linear brightness is measured at load |

Ship the **authored** albedo as the base colour, not an image brightened or darkened for the 1999 tables. `texture scale` in the `.props`
of an image a pbr material uses as its base colour is an error. The same file used by a pbr material and by a 1999 material is uploaded
twice, once by each rule. Every other material, world texture and stock image keeps the tables above: the renderer still works on the stored
values for them, as the 1999 game did.

## Texture properties

An image can have its own `.props` file next to it: `textures/a/b.tga` has `textures/a/b.tga.props`; a skin
`models/x/skin.tga` has `models/x/skin.tga.props`. It also applies when the image is replaced by a PNG or JPEG (`b.png.props`
works too; the bare `b.props` is [deprecated](props.md#where-a-props-file-goes)).

What a texture-level `.props` file may contain:

- the **upload keys**: `texture scale`, `texture max size`, `texture wrap`;
- the **material keys** (see [Properties](props.md)): `alpha`, `reflection strength`, `specular`, `metallic`, `roughness`,
  `specular floor`, `env`, `env strength`, `env gain`, `mr texture`, `lighting rgb`;
- the **world-surface keys**: `flow speed`, `dlight`, `normal texture`, `normal scale`, `relief direct`, `relief specular`, `ripple tiling`, `ripple scroll` (below);
- the **effect keys** (see [Effects](effects.md)), for an image that an effect draws.

It may **not** contain model keys (except `lighting rgb`), `skin` or `skin N`, or `material` blocks. Those lines are
reported and ignored.

| Key | Values | Default | Meaning |
|---|---|---|---|
| `texture scale` | `auto`, `intensity`, `gamma`, `raw` | `auto` | the colour tables above |
| `texture max size` | whole number, 16 to 16384 | the cap of the image's kind | upload cap for this image. It replaces the default cap and `gl_maxtexsize` for this image (the code skips `gl_maxtexsize` when it is set). Below 256 it shrinks an original. The driver's own texture size limit still applies. |
| `texture wrap` | `repeat`, `clamp` | `repeat` | `clamp` stops filtering from bleeding across the opposite edges. Useful for sprites. |

## World surface keys { #world }

Every texture that a map uses becomes a **material** when the map loads. Its defaults come from the surface flags in the
map and the 1999 rules (layer 2). The texture's own `.props` (layer 4) changes them. A map whose textures have `.props`
files prints one line per changed texture at load: `textures/x.tga: material from its .props`.

| Key | Values | Default | Effect |
|---|---|---|---|
| `alpha` | `opaque`, `mask CUTOFF`, `blend FACTOR` | from the flags: alpha-flagged surfaces `mask` (alpha test above 0.666); 33 % translucent `blend 0.33`; 66 % `blend 0.66`; else `opaque` | `mask` cuts pixels below the cutoff. `blend` draws the surface translucent. An opaque surface with `blend` moves to the translucent pass. |
| `reflection strength` | 0 to 4 | 0.1 for one reflective flag, 0.3 for the other, else 0 | how strongly the surface reflects. Applies to the 1999 reflection pass. |
| `flow speed` | 0 to 4096 (units per second) | 32 for flowing surfaces, else 0 | speed of a surface that scrolls. A non-flowing water surface can be made to flow. |
| `dlight` | `auto`, `on`, `off` | `auto`: none on a specular surface while `gl_specular` is on | whether dynamic lights (muzzle flashes, explosions) light the surface |
| `specular` | `0`, `1` | the surface's specular flag | marks a surface specular |
| `roughness` | 0 to 1 | 1 | sharpness of highlights from dynamic lights |
| `env` | `none`, `engine`, `PATH` | `engine` | environment map for the sphere-mapped shine. Only used where the `.props` asks for it. |
| `env strength` | 0 to 1 | 0.4 | how much environment is mixed in |
| `lighting rgb` | three numbers, 0 to 1024 | 255, 255, 255 | tints the lightmap of the surface. Above 255 brightens. |
| `normal texture` | `none`, `PATH` | `none` | OpenGL (+Y up) tangent-space normal map (PNG, JPEG, or TGA) for BSP surface relief, specular/env perturbation, flashlight bump, and animated `SURF_WARP` water ripples. Controlled live by `r_world_normals` (default `1` in Full KPX). |
| `normal scale` | 0 to 10 | 1 | normal-map slope multiplier (0 = flat). Baked into the linear mip pyramid at load. |
| `relief direct` | 0 to 4 | 0.6 | share of the surface's static lightmap redistributed by the map's static lights (entities and emissive `SURF_LIGHT` faces). Higher values deepen directional relief; 0 keeps flat diffuse while keeping specular, env, and flashlight bump. |
| `relief specular` | one or three numbers, 0 to 10000 | 0 on matte walls; 1 when `specular = 1` or on `SURF_WARP` water | strength (scalar or RGB) of GGX highlights from the map's static lights on normal-mapped surfaces and rippled water. |
| `ripple tiling` | one or two numbers, 0.01 to 64 | 1.0, 1.7 | UV tiling scale for the two animated normal-map layers on `SURF_WARP` water surfaces. |
| `ripple scroll` | two or four numbers, -64 to 64 | derived from `flow speed` (or gentle crossed drift on still water) | UV scroll speed (`u1, v1` or `u1, v1, u2, v2` in UV cycles per second) for the two animated ripple layers on `SURF_WARP` water. |

Notes:

- Plain world surfaces without a normal map have no static light direction, so `specular = 1` alone only adds highlights from **dynamic lights** and the projected flashlight. Adding `normal texture = PATH` extracts unobstructed static lights from the BSP's entities and bright `SURF_LIGHT` faces to drive both mean-preserving diffuse relief and GGX specular highlights (as well as perturbed environment reflections and flashlight bump/specular).
- Normal maps must use the **OpenGL (+Y up)** tangent-space convention (`R` = right, `G` = up, `B` = out). DirectX (-Y) normal maps and greyscale height maps are rejected with a console message (and by `kpvalidate`) and drawn flat.
- On `SURF_WARP` water textures (both translucent and opaque), `normal texture = PATH` enables dual scrolling Toksvig-filtered ripples with Schlick Fresnel reflection and GGX highlights from BSP lights, dynamic lights, and the projected flashlight.
- A surface takes the world shader automatically whenever its `.props` changes a shader value (`lighting rgb`, `specular`/`roughness`, `env`/`env strength`, `alpha = mask` on an opaque surface, or `normal texture`), including under `r_worldfast 1`.
- Doors, trains, and lifts (brush entities) read the same per-texture material and transform normals into world space as they move or rotate.
- Model-only material keys (`metallic`, `skin` ...) in a texture file do nothing on a world surface.
- If the shader path is not available or `r_world_normals 0` is set, normal maps fall back cleanly to flat lighting without re-loading the map. Values that do not need a shader (`alpha`, `flow speed`, `reflection strength`, `dlight`) still apply.

Example: a bumped hull panel, a rippled sea texture, and a reflective window.

```ini
# textures/mymod/hull_panel.tga.props
normal texture = textures/mymod/hull_panel_n.png
normal scale = 1.2
relief direct = 0.7
specular = 1
roughness = 0.35
env strength = 0.35
```

```ini
# textures/mymod/sea_water.tga.props (SURF_WARP)
normal texture = textures/mymod/sea_water_n.png
normal scale = 1.0
roughness = 0.08
relief specular = 1.2
ripple tiling = 1.5, 2.6
ripple scroll = 0.03, 0.01, -0.02, 0.025
```

```ini
# textures/mymod/window.tga.props
reflection strength = 0.6
```

!!! info "Online compatibility"
    World properties are client-side. They can change what a player sees. Keep them for single-player or agreed
    servers; see [Online play](online.md#fairness).
