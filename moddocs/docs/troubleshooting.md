# Troubleshooting

Turn on `developer 1` first. Many messages print only then.

## Images

| Message | Meaning and fix |
|---|---|
| `GL_FindImage: can't decode PATH: REASON` | the PNG or JPEG is damaged, unsupported, or larger than 8192 pixels on a side. The next candidate (and finally the original) is used. |
| `GL_FindImage: can't load NAME` | no file for that name exists. |
| `GL_FindImage: X ignored, Y comes from a higher-priority game directory` | the [rank rule](lookup.md#the-game-directory-rank-rule). Move the replacement to the original's directory or a higher one. |
| `GL_FindImage: X ignored: JPEG cannot replace Y, which has alpha` | save a PNG with alpha instead. |
| `GL_FindImage: warning: X has alpha, the original Y has none` (or the reverse) | the replacement changes how the model or surface is drawn. See [alpha rules](lookup.md#alpha-rules). |
| `gl_maxtexsize 256 from config.cfg ignored once` | your old config saved the 1999 limit. It is overridden once. |
| `GL_Upload32: too big` (fatal) | an image above the upload cap reached an upload path that does not allow it. Keep images at or below 4096. |

My texture does not change: check the name and extension (`b.png` beside `b.tga`, lower case), the directory rank, and run `vid_restart`.

## Models

| Message | Meaning and fix |
|---|---|
| `Mod_ForName: replacement for X rejected: REASON (using the original)` | the `.glb` was refused. The reason is one of the lists on [Models](models.md) and [Animation](animation.md#skeletal-limits). |
| `... the replacement has N frames, the original M (one morph target per frame is required)` | the shape key or target count must equal the original's frame count. |
| `... too many vertices (limit 32768)` | reduce the mesh. |
| `... required extension X is not supported` | export without that extension, or without compression. |
| `... the original has N sub-objects but M part(s) of the replacement have no sub-object number (...)` | give each part a number: `extras.kingpin.subobject` on the primitive or its material, or end the material name in `.sub<N>`. See [Extras keys](models.md#extras-keys). |
| `... the file has N materials, the limit is 64` / `... N animation clips, the limit is 64` | reduce the count. Nothing is dropped silently any more. |
| `... image 'X' (...): models/x/y.png not found` / `... is image/webp: only PNG and JPEG are supported` | put the image file beside the model (a relative `uri`), or embed PNG or JPEG data in the `.glb` (Blender: Format glTF Binary, images Automatic). |
| `... unknown key extras.kingpin.X` / `... must be a whole number` | fix the key in the extras. The known keys are on [Models](models.md#extras-keys). |
| `... material 'X': its normalTexture needs shading = pbr: set extras.kingpin.shading to "pbr" on the material (or shading = pbr in X.mdx.props), or remove the map` (or `occlusionTexture`) | normal and occlusion maps are drawn only by [PBR materials](models.md#pbr). Opt the material in, or export without the map. |
| `... morph target N has TANGENT deltas but the primitive has no TANGENT` | export the tangents too (Blender: *Data > Mesh > Tangents*), or export the shape keys without tangent deltas. |
| `pbr materials: not available (REASON): drawn with retail shading` (at start-up) | the graphics driver lacks what the pbr shader needs (the reason names it). Pbr materials are drawn as if they had no `shading = pbr`. Nothing to fix in the model. |
| The dents of a normal map look like bumps (lit from the wrong side) | the map is DirectX / -Y. glTF and the engine read OpenGL / +Y up. Invert the map's green channel, or re-bake with Blender's default swizzle. |
| A pbr metal is almost black on an actor (directional lighting) | between its lights it only has the ambient highlight, whose level is `lighting ambient` (0.05). Raise `lighting ambient` in the model's `.props`, or lower `metallic`. |
| A pbr model looks like its 1999 self, flat | `r_pbr` is 0, or the start-up line says pbr is not available. `developer 1` and `verbose 1` name each model drawn with retail shading. |
| `FILE.glb: deprecated: extras key "kingpin_subobject" is deprecated ...` | the old flat key still works for one more release. Move it into `extras.kingpin`. |
| `... frame mapping names the clip 'X', which the file does not have` | the clip name in a `range` line is wrong. Names are matched without case. A file with more than 64 clips is rejected. |
| `... frame mapping: 'X' ends at T s, the clip is S s long` | the `END` time is longer than the clip. |
| `... frame mapping: frame N is in two ranges` | ranges overlap. |
| `... sfx entry N dropped, no vertex to attach it to` | an emitter could not be placed. |
| `... warning: sfx entry N attached D units from the original attachment point` | the nearest vertex is far from the original point. Add an `emitter_N` empty. |
| `Mod_ForName: hires/X rejected: its frame count differs from the original's` | a `hires/` model must match the original's frames. |
| `Mod_ForName: animation declaration for X rejected: X.frames line N: REASON` | fix the `.frames` line. The model loads without the states. |
| `X: skin = embedded / PATH, but no material has a base-colour image` | the glTF has no embedded colour image and the path did not load. The original's skin is used. |
| `Mod_ForName: X: skin PATH: no such image (the embedded image is used)` | wrong path in `skin = PATH`. |
| `Mod_ForName: X: env PATH: no such image` / `reflection PATH: ...` / `mr texture PATH: ...` | the named image is missing. The engine default is used. |
| `RMG_Upload: model too large for the GPU path (N MB), not drawn` | a model larger than 256 MB of positions is not drawn. |

## Properties and effects

| Message | Meaning and fix |
|---|---|
| `FILE line N: REASON (line ignored)` | see the list on [Properties](props.md#error-reporting). |
| `FILE ignored: MODEL comes from a higher-priority game directory` | the `.props` is in a lower-ranked directory than the file it describes. |
| `FILE is larger than 64 KB (ignored)` | split or shorten the file. |
| `FILE line N: more than 256 lines (the rest is ignored)` | too many lines. |
| `effect N: texture PATH not found (the original stays)` | wrong path in an effect's `texture`. |
| `FILE line N: lifetime applies to SFX sprite types only` | `lifetime` only works for types 0 to 255. |
| `FILE line N: ramp applies to particle 50, 51 and 52 only` | |
| `fx: program PROPS built (an effect's .props asks for it)` | normal: the effect shader was built. |
| `soft effects: ... drawn hard` | the driver could not make the depth copy. |
| `world lighting: CPU lightmap path (REASON)` | the world shader is not available. `.props` shader values do not show for world surfaces. |
| `world lighting: the PROPS program did not build: texture .props are not drawn` | same, for the texture program. |

## Start-up

| Message | Meaning |
|---|---|
| `OpenGL 2.1 with GLSL 1.20 is required; driver reports OpenGL X.Y, GLSL Z` | update the graphics driver. |
| `incompatible api_version` | the engine and renderer are from different builds. Use matching files. |
| `model buffers: N models, X MB ...` | normal: printed at every map load. |
| `basedir is too long: "..." has N characters, the limit is M` (also `cddir`, `game directory path`) | the engine keeps a game directory path in a 128-character buffer, and adds `/main` and `/pak0.pak`. Move the game to a shorter folder. Before this check a long path overflowed the buffer. |
| `command line argument N is too long (... the limit is 127)` | a single command line word (a `+set basedir` path, for example) must be shorter than 128 characters. The 1999 engine replaced it by an empty word without saying so. |
| `basedir is too long for the game DLL: "..." has N characters` (when a map starts) | the game DLL (stock or a mod's) builds `BASEDIR/main/navdata/MAP.nav` and `BASEDIR/main/teammaps.lst` in 64-character buffers. Together, `basedir`, the game directory and the map name may have about 48 characters. Start the server from the game folder without `+set basedir`, or use a shorter folder. Before this check a longer `basedir` crashed a dedicated server at the first map. |
