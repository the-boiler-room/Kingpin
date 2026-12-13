# Models (glTF)

The modern build loads glTF 2.0 files, binary (`.glb`) or JSON (`.gltf` with its `.bin` and image files), as **replacements** for `.mdx`
and `.md2` models.

They can also be **new models** with no original: see [New models](#new-models).

A replacement `models/x/y.glb` sits next to `models/x/y.mdx` (or `y.md2`). If it is rejected, the console says why and
the original is used. Set `r_gltf 0` to ignore all `.glb` and `.gltf` files (read when a model loads).

### `.glb` or `.gltf` { #gltf-files }

`models/x/y.gltf` works like `y.glb`. Its buffers and images can be:

- in the file (`data:` URIs, base64);
- files beside it, by a **relative** path: `"uri": "y.bin"`, `"uri": "textures/y_color.png"` (percent-encoded characters such as `%20` are
  decoded). They are read through the game's file system, so they can sit in a mod folder or a `.pak` like any other file.

Refused (the file is rejected with a message naming the path): an absolute path, a drive letter, a scheme (`http://`), a backslash, a path that
leaves the game folder with `..`, a file that does not exist, an image that is not PNG or JPEG. A `.glb` may also use image files by `uri` the
same way. When both `y.glb` and `y.gltf` exist, the one from the higher-priority game folder is used; both in one folder is an error and
**neither** is used.

## New models (glTF only, or with a baked `.mdx`) { #new-models }

The game names a model by path, `models/x/y.mdx` (game code: `gi.modelindex`). Servers read the `.mdx` for **hit boxes**
(`gi.GetObjectBounds`) and 1999 clients draw it; nothing else. So a new model has two ways to ship, both under the name `models/x/y.mdx`:

| Ship | Modern clients | Servers, 1999 clients |
|---|---|---|
| `y.glb` (or `y.gltf`) **and** the `y.mdx` baked from it with [`gltf2mdx.py`](tools.md#gltf2mdx) (recommended) | draw `y.glb` as a replacement of `y.mdx` | use `y.mdx`: hit boxes, frames, skin, emitters |
| `y.glb` alone (glTF-only) | draw `y.glb` stand-alone | **nothing to read**: a 1999 client drops with "not found", a server uses simple collision |

A **glTF-only** model (no `y.mdx` or `y.md2` in any game folder) is loaded as if it had an original made from itself:

- MDX rules: sub-object hiding and part skins by number, the 12-light directional lighting, MDX shadows;
- the **frame count** of the file: one morph target per frame, or the end of the last `range` line of `y.frames` (or `extras.kingpin.frames`),
  else the first clip (for a morph file the first with a `weights` channel) at 10 frames a second: a 1-second clip is 11 frames (0 to 10);
- no skin names: the material's own base colour is drawn; no emitters; no hit boxes.

A configstring may also name `models/x/y.glb` (or `.gltf`) itself: modern clients load it the same way; 1999 clients cannot.

The [validator](validate.md) reports a glTF-only model as a warning that says what servers and 1999 clients need.

## The supported profile

### What the original still supplies

- the **frame count** and frame numbering the game uses;
- the **emitter definitions** (muzzle flash and similar): types and timing. Their attachment point is moved onto
  your mesh, and your file may set the frames they play on ([Emitters](#emitters-muzzle-flash));
- the **sub-object structure** (part hiding, part skins);
- the skin names, through the engine's skin rules (see below).

### Two kinds of replacement

| Kind | How it is recognised | Frames |
|---|---|---|
| Morph-target | the mesh node has no `skin` | one target per frame (frame *k* = base shape + morph target *k*), **or** the `weights` animation sampled at the game frames: see [Morph frames](#morph-frames) |
| Skeletal | the mesh node has a `skin` | frames come from clips through a [frame mapping](animation.md#skeletal-mapping) |

A mesh with both a skin and morph targets is rejected.

### Morph frames { #morph-frames }

A morph-target file uses one of two conventions:

| Convention | Game frame *k* | Typical source |
|---|---|---|
| `frames` | base shape + morph target *k* (weight 1). The number of targets (1 if there are none) must equal the original's frame count. | `mdx2gltf.py`, one shape key per game frame |
| `animation` | base shape + the sum of every target times its weight, the weights sampled from the node's `weights` animation (LINEAR, STEP or CUBICSPLINE) at the frame's time | ordinary shape-key animation from Blender |

The frame's time comes from the same [frame mapping](animation.md#skeletal-mapping) as a skeletal file: the `range` lines of `X.frames`
(or `extras.kingpin.frames`), else the first animation that has a `weights` channel, at *k* / 10 seconds. A frame in no range, or a clip
without a `weights` channel for the node, uses the node's `weights`, else the mesh's `weights`, else zeros (glTF 2.0 3.7.4).

**Which convention**: `extras.kingpin.morph` on the mesh node (`"frames"` or `"animation"`) says it. Without it:

- no `weights` animation: `frames`;
- a `weights` animation that gives exactly target *k* at frame *k* (what `mdx2gltf.py` writes: its `frames` clip steps through the targets):
  both agree, `frames` is used;
- as many targets as the original has frames, and an animation that is **not** one target per frame: **rejected** as ambiguous; set
  `extras.kingpin.morph`;
- otherwise: `animation`.

Other animation channels (translation, rotation, scale of nodes) are not read for a morph-target file.

### Geometry

- Only triangle lists. `POSITION` and `NORMAL` (both vec3) are required. `TEXCOORD_0` (vec2) is used.
- Every vertex is kept as it is (no welding). Limit: **32768 vertices** per model.
- Axes: the engine uses +X forward, +Y left, +Z up. The glTF axes are Y up. Positions are converted
  (glTF x, y, z = game x, z, -y). Units are **not** scaled: one glTF unit is one game unit. In Blender, with the exporter's
  "+Y Up" option, a model built in the game's axes imports and exports unrotated.
- Every mesh node's own transform is applied (static and morph-target nodes; a negative determinant, a mirroring scale, reverses the
  winding as the glTF specification says). For a skinned node it is ignored, as the specification says: it follows its skeleton.
- Winding: glTF is counter-clockwise. The engine flips it. If your file is already clockwise, put `"winding_reversed": false`
  in the mesh node's extras.
- Normals: if every normal is one of the engine's 162 table normals, the model is lit exactly like an original. Otherwise it
  is lit smoothly from its own normals.
- **Every mesh node** is drawn ([Mesh nodes](#mesh-nodes)).

### Mesh nodes { #mesh-nodes }

All mesh nodes of the file are drawn, each with its node transform, except:

- a node with `extras.kingpin.draw` = `false` (a helper or reference mesh you keep in the file);
- in a file whose mesh nodes name models (`extras.kingpin.model`, one file holding several models): the nodes that name **this** model are drawn;
  if none does, the nodes that name no model are drawn; if there are none, the file is **rejected** and the message lists the models it holds.

In a **skeletal** file every skinned node must use the **same skin** (one skeleton per model; else rejected). A mesh node without a skin is
drawn too: parented to a bone (a joint node), it follows that bone rigidly; parented to nothing that moves, it stays where it is (the engine gives
it an extra joint that never moves, which counts toward the 255-joint limit).

In a **morph** file each node has its own morph targets (or none: a static node) and its own `weights` animation; every node that has targets
follows the rules of [Morph frames](#morph-frames). A file in which no node has targets or a weights animation is one frame.

### Materials: what is read

Up to **64 materials** are read. A file with more is **rejected**.

| glTF field | Use |
|---|---|
| material `name` | selects a `material NAME:` block in a `.props` file |
| `pbrMetallicRoughness.baseColorTexture` | embedded PNG or JPEG: the material's own base colour. Shown when the original has no skin, or with `skin = embedded` (see [Which skin is shown](#which-skin-is-shown)). |
| `pbrMetallicRoughness.baseColorFactor` | multiplied with the base colour texture; a material with only a factor (no texture) is drawn in that colour. 0 to 1, else rejected. See [Colour](#colour). |
| `pbrMetallicRoughness.metallicFactor` | 0 to 1. Above 0.01 the model gets specular highlights. A value outside 0..1 is read as 0. |
| `pbrMetallicRoughness.roughnessFactor` | 0 to 1. A value outside 0..1 is read as 1. |
| `metallicRoughnessTexture` | embedded PNG or JPEG. Green = roughness, blue = metallic. Uploaded raw. Needs multitexture. |
| `emissiveTexture`, `emissiveFactor` | emitted light, **added** to the lit colour after the lighting (not dimmed by it, fogged like the model). The factor alone (no texture) is a flat glow. Factor 0 to 1, else rejected. Needs multitexture. |
| `KHR_materials_emissive_strength` | multiplies the emission (0 or more, else rejected). The result is clamped like any colour: a strength of 3 on a factor of 1 is as bright as the screen can show. |
| `doubleSided` | no back-face culling for the material's triangles; back faces are lit with the normal reversed (glTF 2.0 3.9.5). Not applied to the model's shadow. |
| sampler `wrapS`, `wrapT` | REPEAT (default), CLAMP_TO_EDGE, MIRRORED_REPEAT, per texture. |
| sampler `magFilter`, `minFilter` | NEAREST, NEAREST_MIPMAP_NEAREST and NEAREST_MIPMAP_LINEAR are applied (pixel-art textures stay sharp). The LINEAR family uses the player's `gl_texturemode`, as every other texture of the game. |
| `texCoord` (and `TEXCOORD_1`) | each material reads one set, `TEXCOORD_0` or `TEXCOORD_1`, for all its textures. Textures of one material on different sets, a set above 1, or a set the primitive does not have: rejected. |
| `KHR_texture_transform` | `offset`, `rotation`, `scale` and the `texCoord` override, on the base colour, metallic-roughness and emissive textures (and the normal and occlusion textures of a [pbr material](#pbr)). Can be listed in `extensionsRequired`. |
| `normalTexture`, `occlusionTexture`, `TANGENT` | read with [`shading = pbr`](#pbr) only; without it a normal or occlusion texture rejects the file. |
| `extras.kingpin.shading` | `"pbr"`: the material is a [pbr material](#pbr); `"retail"` (the default): the 1999 colour path. |
| `alphaMode` `MASK` + `alphaCutoff` | alpha mask |
| `alphaMode` `BLEND` | alpha blend (factor 1) |

### Which skin is shown { #which-skin-is-shown }

The engine's skin rules win by default: skin number, part skins, pain skins and custom player skins choose among the
**original's** skin names. Your image is picked up by [replacing a skin by name](lookup.md#images), not by embedding it.
To draw the glTF material's own base colour (texture and factor), set `skin = embedded` in the model's `.props`; `skin = PATH`
draws that image **instead** of the glTF base colour (the factor is not applied to it).

A `baseColorFactor` other than white that is not drawn (the original's skin or a `skin = PATH` image is shown) gives **one warning**
when the model loads, naming the material. The emission, the sampler, the texture transform of the emissive and metallic-roughness
textures and `doubleSided` apply whatever skin is shown.

### Colour { #colour }

The modern build keeps the 1999 colour pipeline (linear lighting comes later, see the [roadmap](roadmap.md)). glTF colour values go
through it like this:

| glTF value | Encoding in glTF | What the engine does |
|---|---|---|
| base colour texture | sRGB | the texels are used as they are (display values), then brightened like every model skin: `vid_gamma`, then `gl_intensity` |
| `baseColorFactor` | linear | encoded with the sRGB curve, multiplied into the texels before that brightening (alpha: linear, multiplied as it is) |
| emissive texture | sRGB | texels as they are, `vid_gamma` only (no `gl_intensity`: emitted light is not lit) |
| `emissiveFactor` x strength | linear | encoded with the sRGB curve and multiplied into the emissive texels (each texel clamped at 255) |
| metallic-roughness texture | linear data | uploaded raw |
| the lighting | | the 1999 lighting (light levels, the shade table, `lighting rgb`), in display values |

**To match Blender's colours:** the colour you see in Blender for a texture texel or a factor is what the engine starts from: a factor
of 0.5 is drawn as sRGB 0.735, as Blender shows it. What differs is the brightening of skins and the lighting:

- a model skin is brightened by `gl_intensity` (Kingpin's default makes skins about twice as bright) and by `vid_gamma`. Paint and export
  the base colour as it should look **in the game**, or check the replacement next to the original in the same light;
- the lighting is the 1999 lighting, not Blender's: a model in a dark corner is dark;
- emission is not brightened by `gl_intensity`: an emissive colour looks in the game as it does in Blender's Material Preview.

The [validator](validate.md) prints a **note** for every model whose glTF base colour is drawn, and a **warning** for a base colour factor that is not drawn.

## PBR materials (normal maps, metallic-roughness) { #pbr }

A material can opt in to the glTF metallic-roughness model with **one key**, `shading = pbr`. Such a material is drawn the way glTF
specifies: the base colour and emission decoded from sRGB, the BRDF of glTF 2.0 appendix B evaluated per pixel in linear light, with the
normal map and the occlusion map, the result encoded back to sRGB and written into the same 1999 frame as everything else. Every other
material, and every file that exists today, keeps the 1999 colour path of [Colour](#colour): `shading = retail` is the default, and nothing
is inferred from the presence of a map.

A pbr material falls back to the 1999 shading in two cases: `r_pbr 0` (a player's choice, read when the model loads), and a graphics driver
that cannot run the pbr shader (the console says so at start-up: `pbr materials: not available (REASON): drawn with retail shading`). The model
is then drawn exactly as the same file without `shading = pbr` and without its normal and occlusion maps, so give a pbr material a base colour
that also reads well that way. With `developer 1` and `verbose 1` the console names each model it happens to.

### How the 1999 light is read { #pbr-light }

Kingpin's light is 1999 data: one light value under the model (the light point), the shading table's fixed light, and up to 12 lights
for actors with directional lighting. A pbr material reads exactly these, decoded to linear light, so that a white rough material looks
like the 1999 model where the 1999 look is clear:

- **Table lighting** (most entities): the light point `s` (after the entity flags, `lighting rgb` and so on) gives a peak `min (2 s, 1)`.
  The ambient light is `0.5 peak` (less on the side away from the table light), and one light, from the table's direction (fixed in the
  world, turned with the model's exact angles), brings a surface that faces it up to `peak`. Where the 1999 model is not clipped, a white
  rough pbr surface shows the 1999 brightness facing the light, across it and facing away (within 1 to 3 levels, measured); where the 1999
  model clips to white, the pbr model keeps the table's proportions (half as bright across, 0.35 facing away), so it keeps its form and is
  never brighter than its 1999 neighbour.
- **Directional lighting**: the ambient is `lighting ambient` (0.05) and each light brings a surface facing it to the 1999 value of that
  light. Several lights add in linear light.
- **`lighting = flat`**: the light point as ambient light, no light direction.
- **Dynamic lights** (muzzle flashes, explosions): per pixel, up to 8, from their real positions, with the falloff `dlight response` names
  (default: the model's 1999 formula, `(intensity - distance) / 256`; `origin linear N`: that divisor; `world`: the world's formula). They
  are not added to the light point as in 1999, so a flash lights the side of the model that faces it. The light value the server is told
  (`r_lightlevel`) stays the 1999 one.
- **The ambient highlight**: the ambient light is reflected too, so a metal is not black between its highlights. Its level is the
  ambient at the table light's terminator (`0.5 peak`; under directional lighting `lighting ambient`; flat: the light point), its strength
  per angle and roughness is the split-sum of the BRDF (a fit to glTF's own BRDF), and its shape is the environment of `env`: `engine` (the
  default) the engine's reflection map (`textures/reflmap.tga`, the map of the 1999 chrome), divided by its own average brightness so that
  on average it neither adds nor removes light, looked up along the reflected view direction as the 1999 reflection pass does and blurred
  more the rougher the surface; `none` a uniform environment (the highlight's level only); `PATH` your image. `env strength` (default 1)
  scales it. It is not a reflection of the room: Kingpin has no such data.
- **The occlusion map** (`occlusionTexture`, red; `strength`) darkens the ambient light and the ambient highlight only. Direct light, from
  the table light, the 12 lights and the dynamic lights, is not occluded, as glTF specifies.
- The summed diffuse light is limited to the 1999 maximum (as the 1999 vertex colour was); highlights are not, so a fully lit model still
  glints.

Colours are then encoded for the screen exactly (sRGB), and fog and blending apply as for every other surface. There is no tone mapping.
A metal under directional lighting gets little ambient (0.05): raise `lighting ambient` if it looks too dark.

**Where the key goes** (the usual [precedence](props.md#precedence), lowest first):

| Where | Spelling |
|---|---|
| the glTF material (Blender: a custom property `kingpin` of the material, holding `{"shading": "pbr"}`, or the exporter's material extras) | `extras.kingpin.shading`: `"retail"` or `"pbr"` |
| the `.props` of the image the material shows | `shading = retail` or `pbr` |
| `X.mdx.props` (also `X.md2.props` of a replaced MD2, and the `.props` of a glTF-only model), in a `material` block or for all materials | `shading = retail` or `pbr` |

**What `shading = pbr` reads from the glTF material** (all as the glTF 2.0 specification says; nothing of our own):

| glTF | Use |
|---|---|
| `baseColorTexture`, `baseColorFactor` | the texture is sRGB, decoded by the GPU; the factor is a linear multiplier (not baked into the texels). Alpha as before (`alphaMode`). |
| `metallicRoughnessTexture`, `metallicFactor`, `roughnessFactor` | green = roughness, blue = metallic, times the factors. Red and alpha are not read. |
| `normalTexture`, `.scale` | tangent space, **OpenGL / +Y up** (green = up the texture's V); `n = normalize ((texel * 2 - 1) * (scale, scale, 1))` |
| `occlusionTexture`, `.strength` | red; `ao = 1 + strength * (red - 1)`, on the ambient light only (direct light is not occluded, as glTF says). The same image as the metallic-roughness texture (an ORM image) is read once. |
| `emissiveTexture`, `emissiveFactor`, `KHR_materials_emissive_strength` | decoded, added in linear light before the encode |
| `TANGENT` | used when the file has it (VEC4); otherwise the engine generates MikkTSpace tangents at load, as glTF asks |
| `doubleSided` | back faces: normal, tangent and bitangent reversed |
| `KHR_texture_transform` | on all five textures; on the normal texture only offset and a positive scale |

**What the author ships.** The base colour is the **authored albedo** (for texgen: `base_colour.png`), not a skin pushed through the inverse
of the 1999 brightening (`tgskin.png`): a pbr base colour passes `vid_gamma` and nothing else (no `intensity`), and is lit by the light
mapping of the pbr shading. Normal maps are tangent space, OpenGL convention (+Y up), baked in the MikkTSpace frame (Blender's default);
export tangents (Blender: *Tangents* on) for exact agreement with the bake.

**How the existing keys behave under `shading = pbr`.**

| Key | Under `shading = pbr` |
|---|---|
| `skin` | the default becomes `embedded` (the material's glTF base colour). `skin = PATH` and `skin N = PATH`: that image is the base colour, uploaded as sRGB with `vid_gamma` only. `skin = engine` written explicitly: **error** (the original's skins are 1999 art with the brightening in them). |
| `metallic`, `roughness`, `mr texture` | as before: they override the glTF factors and image |
| `env` | `engine` (default): the engine's reflection map shapes the ambient highlight; `none`: a uniform environment; `PATH`: that image |
| `env strength` | multiplies the ambient highlight; default **1** under pbr (0.4 stays the default of retail shading) |
| `alpha` | as before |
| `reflection` | default `none`; any other value written: **error** |
| `specular`, `specular floor`, `env gain` | **error** (they belong to the retail highlight) |
| `texture scale` in the `.props` of an image a pbr material uses as its base colour | **error** (the upload rule is fixed) |
| model keys (`lighting`, `lighting rgb`, `lighting ambient`, `lighting min`, `lighting lights`, `lighting fullbright` / `dim`, `glow`, `dlight response`, `normals`, `shadow`, `shell ...`) | as before: they make the 1999 light values that the pbr shading reads. `lighting directional = vertex3` with a pbr material: **error**; the derived `vertex3` of a replaced MD2 becomes `lights` when a material is pbr. |

**Rejected** (one message naming the file and the way out; a rejected replacement draws the original, a rejected glTF-only model stops the map load):

- an unknown `shading` value; `extras.kingpin.shading` that is not a string, or that is not on a material;
- `shading = pbr` on a model that is not glTF (an original MD2 / MDX / sprite), and in the `.props` of a 1999 skin (`skin = engine`);
- a material with `normalTexture` or `occlusionTexture` and no `shading = pbr`: *set extras.kingpin.shading to "pbr" on the material (or
  `shading = pbr` in X.mdx.props), or remove the map*;
- the key conflicts of the table above;
- on a model with a pbr material: a `NORMAL` that is zero, not finite or not of unit length (1 +- 0.01) (a retail material keeps the
  documented silent normalisation);
- a normal texture without the primitive's UV set, on another set than the material's other textures, not PNG or JPEG, missing, or that
  does not decode; `KHR_texture_transform` with a rotation or a negative scale on it; a `normalTexture.scale` that is not finite;
  `occlusionTexture.strength` outside 0..1;
- the normal map's content: every texel grey (R = G = B: a height map); more than 1 % of the texels with blue below 128 (not a
  tangent-space map); more than 10 % of the texels whose vector length is outside 1 +- 0.25 (an sRGB-converted or two-channel map);
- a skin, `skin N`, `mr texture` or `env` file of a pbr material that does not exist or does not decode;
- on a model with a normal map: a `TANGENT` that is not VEC4 float, has another count than `POSITION`, a value that is not finite, an xyz
  length outside 1 +- 0.01, a w that is not +1 or -1, or two signs within one triangle (glTF: the tangent space is undefined); a morph
  target's `TANGENT` that is not VEC3 float with one value per vertex, or `TANGENT` deltas on a primitive without its own `TANGENT` (a target
  attribute adds to the primitive's: export the tangents with the shape keys); more than 32768 vertices after the tangent split (the vertex limit of a
  replacement; a vertex whose generated tangents differ between its triangles, at a UV seam or a mirrored island, becomes two). A retail
  model never reads `TANGENT`.

**Tangents.** The file's `TANGENT` is used where a primitive has it. Without it the engine generates MikkTSpace tangents at load (as glTF
asks), per mesh node, over the triangles of all its primitives, from the positions, the normals and the material's UV set, with the UV `v`
read upwards as the baker (Blender) reads it, so the generated tangents agree with the ones Blender exports. A mirrored node (negative
scale) flips the handedness. A skinned mesh's tangents follow its joints like its normals. A morph model's tangents follow the targets'
`TANGENT` deltas (the primitive then has its own `TANGENT`); without them the tangents of the base pose are kept (re-orthogonalised against each frame's normal), which is right for parts
that bend about an axis across the tangent and wrong for parts that twist.

**Warnings** (errors under `kpvalidate --strict`): a metallic-roughness image with green = blue in every texel ("a single-channel map?");
triangles with zero texture-coordinate area under a normal map (their tangent space is undefined); morph targets that move the normals but
carry no `TANGENT` deltas ("the tangents of the base pose are kept, glTF 3.7.2.2: parts that rotate will be lit wrongly; use a skeleton or
export tangent deltas"). **Notes** (never change the exit code): for every pbr material, which image is its base colour and that `vid_gamma`
but not `intensity` applies; "the normal map is read as OpenGL / +Y up, as glTF specifies"; "tangents generated with MikkTSpace (export
TANGENT for exact agreement with the bake)", with the number of split vertices.

The tolerances above (0.01, 1 %, 10 %, 0.25) are our own starting values (INFERRED), not the Khronos glTF-Validator's.

### Worked example: a pbr material from Blender { #pbr-example }

A crate side, `models/props/crate/tris.md2`, replaced by `tris.glb` with one pbr material. The five maps (all optional except what you
want to see; sizes are free, powers of two are not required):

| Map | glTF slot | Colour space in Blender (Image Texture node) | Content |
|---|---|---|---|
| `crate_base.png` | Base Color | sRGB | the albedo: the colour of the surface, no light or shadow painted in |
| `crate_orm.png` | Metallic and Roughness (Separate Color: green to Roughness, blue to Metallic) | Non-Color | green roughness, blue metallic; red may hold the occlusion |
| `crate_normal.png` | Normal Map node (Tangent Space) to Normal | Non-Color | tangent space, OpenGL / +Y up (Blender's bake writes this) |
| `crate_orm.png` (red) | the glTF Material Output group's Occlusion input | Non-Color | ambient occlusion: white open, dark in creases |
| `crate_glow.png` | Emission Color, Emission Strength 1 | sRGB | only where the surface gives off light; black elsewhere |

In Blender (4.2 or later; the glTF exporter ships with it):

1. Build the material with the Principled BSDF as above. For the occlusion: *Add > Group > glTF Material Output* (the exporter adds this
   group to the menu; older versions call it *glTF Settings*), then connect the red channel of `crate_orm.png` (Separate Color, Red) to its
   *Occlusion* input. The exporter writes the same image for both slots, and the engine reads it once.
2. Opt the material in. Either a **custom property** on the material, named `kingpin`: in the Python console,
   `bpy.context.object.active_material["kingpin"] = {"shading": "pbr"}`; or, without touching the file, a line in the model's `.props`
   (below). Either is enough.
3. Bake normal maps in tangent space with the default swizzle (+X, +Y, +Z). Do not invert green.
4. *File > Export > glTF 2.0*: Format *glTF Binary (.glb)*; *Include > Custom Properties* on (only needed for the custom property);
   *Data > Mesh > Tangents* on, so the engine uses the same tangents as the bake (without them it generates MikkTSpace tangents, which
   agree with Blender's in our tests, but the file's own are exact); *Data > Mesh > Apply Modifiers* on; images *Automatic*.

`models/props/crate/tris.md2.props` (optional; the defaults are shown in [PBR materials](#pbr)):

```
shading = pbr               # if the material has no custom property
env = engine                # the ambient highlight's shape (the default): engine, none, or an image path
env strength = 1            # the default under pbr
lighting directional = lights
```

Check it with the [validator](validate.md) (`kpvalidate --strict` turns the warnings into errors), then load a map: the console notes
which image is the base colour, that the normal map is read as +Y up, and whether the tangents came from the file. A script that builds
such a set from nothing, bakes it and exports it with and without tangents is `tools/models/mkblender_pbr.py` (run it with
`blender --background --factory-startup --python tools/models/mkblender_pbr.py -- OUTDIR`).

If the dents of the normal map look like bumps, the map is DirectX / -Y (invert its green channel). If a dark metal goes nearly black on an
actor with directional lighting, raise `lighting ambient` in the `.props` (the ambient highlight is all the light it has between the 12
lights). See [Troubleshooting](troubleshooting.md).

### What is ignored today

!!! warning "Announced, not drawn"
    These glTF features are not drawn. A file that uses them **loads**, and the console prints **one line per feature** (always, not only
    in developer mode):

    - `COLOR_0` (vertex colours): glTF multiplies the base colour by them; this engine does not. One line with the number of primitives.
    - an extension in `extensionsUsed` that the engine does not implement (anything but `KHR_texture_transform` and `KHR_materials_emissive_strength`)

    The [validator](validate.md) prints each of these as a warning, and as an **error** under `--strict`. Normal and occlusion maps are drawn
    with [`shading = pbr`](#pbr); without it they are rejected. Not announced, because nothing in a model file can ask for them: cameras, lights.

### Rejected with a message

The replacement is refused, and the original is used (the console says why, naming the file), for:

- a file that is not a valid GLB, a **required** extension other than `KHR_texture_transform` and `KHR_materials_emissive_strength`, meshopt or
  Draco compression;
- a texture on `TEXCOORD_2` or above, the textures of one material on different sets, or a set the primitive does not have;
- a `baseColorFactor` or `emissiveFactor` outside 0..1, a negative emissive strength, a texture transform that is not finite;
- a primitive that is not a triangle list; a missing `POSITION` or `NORMAL`;
- a frame count that differs from the original; non-finite or absurd coordinates; more than 32768 vertices;
- **more than 64 materials**, or (skeletal) **more than 64 animation clips**;
- an **image** (base colour, metallic-roughness, emissive, normal or occlusion) without data, or not PNG or JPEG (WebP, KTX2 and other sources); an image or
  buffer file that does not exist or whose path is refused ([.glb or .gltf](#gltf-files));
- a **multi-part original** (two or more sub-objects) whose replacement has parts without a sub-object number: the message names
  the parts. Give the number in the file ([extras keys](#extras-keys));
- a sub-object number outside 0 to 31;
- an unknown key in `extras.kingpin`, a key of the wrong type, or `extras.kingpin` that is not an object.
- the rules of [PBR materials](#pbr): a normal or occlusion map without `shading = pbr`, and the pbr rejections listed there.

Skeletal-only rejections are on the [animation page](animation.md#skeletal-limits).

## Extras keys

Custom data goes in `extras`, in **one object** named `kingpin`. The extras are read with a real JSON parser (nested objects,
escapes and whitespace are fine). Keys:

| Key in `extras.kingpin` | On | Meaning |
|---|---|---|
| `model` | mesh node, string | the model path (`models/x/y.mdx`). In a file that holds several models, marks the nodes of each model ([Mesh nodes](#mesh-nodes)). |
| `draw` | mesh node, boolean | `false`: the node is not drawn (a helper). Added in format version 1 on 2026-12-02. |
| `subobject` | primitive, **material** | the sub-object number (0 to 31) of an MDX part. Part hiding and part skins work by number. Also see below. |
| `emitter` | any node, integer | the node marks the attachment point of emitter entry *n* |
| `emitter_frames` | emitter node, string | the game frames emitter entry *n* plays on, instead of the original's: `"4 5"`, `"0-3 30"`, `"all"` ([Emitters](#emitters-muzzle-flash)). Added in format version 1 on 2026-12-03. |
| `winding_reversed` | mesh node, boolean | `false` stops the winding flip |
| `frames` | mesh node, string | the same text as a `.frames` file (skeletal, and morph files that use their `weights` animation) |
| `morph` | mesh node, string | `"frames"` or `"animation"`: how a morph-target file's frames are made ([Morph frames](#morph-frames)). Added in format version 1 on 2026-12-02. |
| `shading` | **material**, string | `"retail"` (default) or `"pbr"`: the material's shading ([PBR materials](#pbr)). Added in format version 1 on 2026-12-02. |

An unknown key in `extras.kingpin`, or a key of the wrong type, **rejects the file** with a message naming the node. Other
top-level extras (anything Blender or another tool writes) are ignored.

**Sub-object numbers** come from the first of these that exists:

1. `extras.kingpin.subobject` on the primitive;
2. `extras.kingpin.subobject` on the primitive's material (in Blender: a custom property on the material, which the exporter writes
   as material extras);
3. the material's name ending in `.sub<N>`, for example `arm.sub1` (Blender's own duplicate suffix may follow: `arm.sub1.001`).

If the original has two or more sub-objects, every part of the replacement needs a number from one of these, else the file is
rejected and the message names the parts. A single-part original needs nothing (the number is 0).

!!! warning "Deprecated flat keys (read for one more release)"
    The earlier names `kingpin_model`, `kingpin_subobject`, `kingpin_emitter`, `kingpin_frames` and a top-level `winding_reversed`
    are still read when the key is not in `extras.kingpin`. Each prints one deprecation line per file. They are removed in the
    next format version. `kingpin_skin` is **removed**: a file that has it is rejected, see [Properties](props.md#deprecated).

### Emitters (muzzle flash)

An emitter is attached to a vertex of your mesh:

1. If a node is named `emitter_<n>` (for example `emitter_0` or `emitter_0_type_102`) or has `extras.kingpin_emitter = n`, the
   mesh vertex nearest to that node, in frame 0, carries the effect through every frame.
2. Otherwise the vertex nearest to the **original's** attachment point is used.
3. If no vertex can be found, the entry is dropped with a warning.

A warning appears when the chosen vertex is more than 1 unit from the intended point. For a skeletal model, place the empty
in the pose that the mapping gives game frame 0.

**Frames.** An entry plays on the frames the original's file sets for it (the stock Tommy gun's flash: frame 4 only, so it flashes on every
other shot). Your animation may need others: give the emitter node `extras.kingpin.emitter_frames` (in Blender: a string custom property
`emitter_frames` inside a `kingpin` group, or written by your export script), for example `"4 5"` to flash on both fire frames. Frame numbers
and ranges (`"0-3 30"`) separated by spaces, or `"all"`. It replaces the original's frames for this entry; type, size and timing stay the
original's. Servers and 1999 clients are not affected. With `developer 1` (and in `kpvalidate`) a note shows the new frames and the
original's. The file is **rejected** when the value is not a string, names no frame, has a word that is not a number or a range `FIRST-LAST`,
a backwards range, `all` mixed with numbers, a frame at or beyond the original's frame count, when the key is on a node that is not an
emitter node, when the original has no entry *n*, or when another node marks entry *n* before it (the first one counts).

## Limits

| Limit | Value |
|---|---|
| Vertices per model | 32768 |
| Frames | 1024 |
| File size | 256 MB |
| Joints in a skin | 255 |
| Influences per vertex | 4 |
| Animation clips | 64 (more is rejected) |
| Animation keys | about 2 million |
| Materials | 64 (more is rejected) |
| Skins (images) per model | 64 |

The renderer also has a global limit of 1024 loaded images. Embedded glTF images count against it.

**When replacements load.** A model loads with the map that lists it. A view weapon's other parts (the hands `lhand.mdx` and `rhand.mdx`
beside the gun in `models/weapons/v_NAME/`) are named by the game only when the weapon is first picked up; when that folder holds `.glb`
replacements, every `X.glb` there is loaded with the map as well, so the first pickup does not stop the game for the decoding of large
images. An image that several replacements embed with the same bytes is uploaded once.

## Export from Blender, step by step

This recipe was made and tested with Blender 5.3's glTF exporter.

**Static or morph-target model**

1. Build the model in the game's axes (+X forward, +Y left, +Z up), one Blender unit per game unit.
2. For a model with animation frames, either give the mesh **one shape key per game frame** (the first is the Basis = frame 0;
   the count must equal the original's frame count), or **animate the shape keys** (any number of keys) in actions and export them with
   Shape Keys and Animation on; the game samples the animation at 10 frames a second, or by the `range` lines of `y.frames`
   ([Morph frames](#morph-frames)). A model with one frame needs no shape keys.
3. Apply smooth shading as you want it lit. Give it one UV map.
4. Name an empty `emitter_0` (or the right entry number) where the muzzle flash should be, if the original has emitters.
5. `File > Export > glTF 2.0 (.glb)`:
    - Format: **glTF Binary (.glb)**
    - Include: **Selected Objects** (the mesh and its empties)
    - Transform: **+Y Up**
    - Data > Mesh: UVs on, Normals on, Apply Modifiers as you need; Shape Keys **on**
    - Data > Material: Export
    - Include > Custom Properties: on, if you use `kingpin` extras
6. Save it as `y.glb` next to the original `y.mdx`.
7. Start the game with `developer 1` and look for `Mod_ForName: ... replaced by ... .glb`.

**Skeletal model** (full detail on the [animation page](animation.md#skeletal-recipe))

- One armature, the mesh bound with an Armature modifier, at most 4 weights per vertex, no shape keys.
- One action per game frame range, each starting at Blender frame 0.
- Export options: Format `.glb`, Selected Objects, **Skinning** on, Animation on with mode **Actions**, **Always sample
  animations** on, Shape Keys **off**, +Y Up, Normals and UVs on.
- Write the `y.frames` file with the `range` lines.

!!! tip "Convert an original first"
    `tools/models/mdx2gltf.py` converts an installed `.mdx` or `.md2` to a `.glb` with one morph target per frame. Open it in
    Blender to see the exact conventions the engine expects. See [Tools](tools.md). Its output is derived from game data
    and must not be redistributed.

## Format version 1 { #format-version-1 }

The glTF profile is **frozen** at version 1. A new extras key or a newly supported glTF feature needs its documentation and its validator coverage first.

| Kind | Names |
|---|---|
| `extras.kingpin` keys (9) | `model`, `subobject`, `emitter`, `frames`, `winding_reversed`; `morph`, `draw`, `shading` (added 2026-12-02); `emitter_frames` (added 2026-12-03) |
| Sub-object number from | the primitive's extras, the material's extras, a material name ending in `.sub<N>` |
| Limits | 64 materials, 64 clips |
| Supported glTF features added in version 1 (2026-12-02, [Materials](#materials-what-is-read)) | `baseColorFactor`; `doubleSided`; sampler wrap modes and NEAREST filters; `emissiveTexture` and `emissiveFactor`; `TEXCOORD_1`; the extensions `KHR_materials_emissive_strength` and `KHR_texture_transform`; the `weights` animation of morph targets ([Morph frames](#morph-frames)); every mesh node ([Mesh nodes](#mesh-nodes)); `.gltf` files with external buffers and images ([.glb or .gltf](#gltf-files)) |
| Added in version 1 with [PBR materials](#pbr) (2026-12-02) | the `shading` key (glTF material extras, `.props`); `normalTexture`, `occlusionTexture`, `TANGENT` and the morph-target `TANGENT` deltas, read with `shading = pbr`; `KHR_texture_transform` on those textures |
| Ignored with one console line (warnings; errors under `kpvalidate --strict`) | `COLOR_0`; any other extension in `extensionsUsed` |
| Rejected since the PBR additions | a normal or occlusion map without `shading = pbr` (it was announced as ignored before) |
| Deprecated flat extras keys (read for one more release) | `kingpin_model`, `kingpin_subobject`, `kingpin_emitter`, `kingpin_frames`, top-level `winding_reversed` |
| Removed | `kingpin_skin` and `extras.kingpin.skin` (rejected) |
