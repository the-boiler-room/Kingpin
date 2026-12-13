# Map overlays (phase 1 built, format draft)

!!! warning "A draft of a format, partly built"
    The engine reads overlays since phase 1 (the modern-optimized renderer): geometry, materials that name a game texture or carry their own
    image, baked lightmaps in 1999 byte units (no HDR values yet), hiding of world faces, the map's [fog](#fog) and lit [water](#water). `kpvalidate` does not check overlays yet; its corpus
    cases are still pending. What the engine confirmed is marked under [Open in this draft](#open-in-this-draft); the rest can still change.

A **map overlay** changes how a map *looks*. The map itself (`maps/NAME.bsp`) stays what it is: the floor plan, the collision, the doors, the
entities, the visibility, the game logic and the network data. An overlay replaces the pictures of some of its walls and floors with a glTF scene you
modelled, lit and textured in Blender.

## What an overlay is, and is not

| It is | It is not |
|---|---|
| a visual replacement of some BSP faces, plus extra things to look at (pipes, trim, rubble, lamps) | a new floor plan: you cannot move a wall the player collides with |
| loaded by every client that has the file, in single player **and** in multiplayer, like a [texture replacement](lookup.md) | something the server sends or checks: no protocol, demo or savegame change |
| optional: a map without the file plays exactly as before, and so do old clients and servers | a cvar switch: it is on when the file is there |
| drawn through the same world pipeline as the BSP faces (the same lights, fog and sorting), so the two cannot show a colour seam | collision: a player, a bullet or a monster never touches overlay geometry |

Doors, lifts and other moving brush models can carry overlay pieces ([Moving parts](#moving-parts)).

## Workflow

1. **Export the map for reference.** A tool (`bsp2gltf`, in `tools/`) reads the map from your Kingpin install and writes a reference `.glb`: the world faces
   grouped per texture, the lightmaps as a second UV set, the light entities as lights, the inline models (doors) as separate nodes. Every piece carries the
   ids of the BSP faces it was made from. The textures are written next to it as PNG. This is *your copy* of game data: keep it on your machine, never publish it.
2. **Model in Blender.** Delete or tag the reference faces you replace, build the new geometry on top of them, add lights, textures and materials.
3. **Export the overlay.** The export script writes `maps/NAME.overlay.glb`. It works out the *hide list* of every piece for you (the reference faces you
   deleted or tagged) and writes the map's hash into the file.
4. **Check it.** Run [`kpvalidate`](validate.md) on the folder. It tells you what the engine will refuse.
5. **Bake the lightmaps** (optional, [Lightmaps](#lightmaps)) and play the map with the files in your mod folder.

## Files

```text
mymod/
  maps/
    pv_h.overlay.glb          the scene: one per map
    pv_h.overlay/             what the scene points at
      lm0.hdr                 a baked lightmap (Radiance .hdr)
      wall_base.png           textures (PNG or JPEG), when not embedded in the .glb
```

- The scene is **`maps/NAME.overlay.glb`**, `NAME` being the map's file name without `.bsp`. There is **one scene per map**. Do not split a map into several
  overlay files.
- Textures and lightmaps may be embedded in the `.glb` or sit beside it as external files (a `.glb` with `uri` images, or a `.gltf` with its `.bin`).
  External files go in `maps/NAME.overlay/`. Textures are PNG or JPEG; use full-size art while you work.
- The file is found like every other replacement: through the game directories, the highest-ranked one wins, and a mod directory ranks above `main`. See
  [How files are found](lookup.md#the-game-directory-rank-rule). The overlay is used only from the same or a higher-ranked game directory than the `maps/NAME.bsp`
  it belongs to (the BSP may be in a pak).
- Overlays load on a server's maps and on a client's alike, in multiplayer too. A server that sends no overlay needs none: each client draws its own, from its own files. Two
  players with different overlays (or one without) see different pictures of the same map and play the same game.

## Units and axes

- **The file is in Kingpin units**, like the weapon models: one glTF unit is one game unit. The BSP's own coordinates and the overlay's coincide, which is
  what makes the [placement rule](#placement) checkable.
- The axes are the ones of [Models](models.md#geometry): the glTF file is Y up and the game is Z up, converted as glTF `x, y, z` = game `x, z, -y`. In Blender,
  use the exporter's "+Y Up" option and model in the game's axes. The reference export is already in them.
- Blender's *unit scale* (metres, centimetres) is for display only: keep it at 1.0 (or read the numbers as units). A file that declares metres is refused.
- **Surface detail scale.** Geometry is at the player's scale: about 0.42 units per cm; the player box is 32 x 32 x 72 units. Repeating surface
  patterns (brick, block, tile) are authored at about **2x their real size**: brick courses about 5 units, bricks about 17.6 units long. The reason is
  the camera: the game's field of view (default `fov` 75, Hor+, see [Console variables](cvars.md)) is wider than the angle the monitor fills, so the
  picture is minified and true-size patterns read as fine grain. The 1999 maps go further (about 3x: 8-unit brick courses), made for small CRTs.
  

## Extras keys

Overlay data goes in the `kingpin` object of `extras`, like [model extras](models.md#extras-keys).

| Key | On | Meaning |
|---|---|---|
| `bloom` | `asset.extras.kingpin`, object | optional: this map asks for bloom ([Bloom](#bloom)). `{"strength": s, "threshold": t, "radius": r, "emissive": e}`, every member optional (absent: the player's `r_bloom_*` value) |
| `fog` | `asset.extras.kingpin`, `"off"` or object | optional: the fog while this map is loaded, in place of the map's own ([Fog](#fog)). `"off"`, or `{"color": [r, g, b], "density": d}`. Absent: the map's own fog |
| `map_sha256` | `asset.extras.kingpin`, string | **required**: the SHA-256 of the `maps/NAME.bsp` the overlay was made for, 64 lowercase hexadecimal digits. The export script writes it |
| `units` | `asset.extras.kingpin`, string | optional: `"kingpin"` (the only value). Anything else, `"metres"` for one, is an error |
| `hide_faces` | mesh node, array of integers | the BSP face ids this piece replaces. Derived by the export script from the reference faces you deleted or tagged, **per piece**. The engine hides the union over all pieces. Empty or absent: the piece hides nothing. Faces of the world (model 0) only |
| `bmodel` | mesh node, integer | the piece belongs to inline model *N* of the map (a door, a lift) and moves with it ([Moving parts](#moving-parts)). **Refused in this version** (the file is not used) |
| `lightmap` | mesh node, string | the baked lightmap of the piece: a `.hdr` name, relative to the game directory (`maps/NAME.overlay/lm0.hdr`). Needs `TEXCOORD_1` ([Lightmaps](#lightmaps)) |
| `lightmap_styles` | mesh node, array of `{"style": integer, "path": string}` | optional: up to four light-style layers of the piece, as the map's own faces have ([Light styles](#light-styles)). Entry 0's `path` is the `lightmap`. Absent: one layer, style 0 |
| `free` | mesh node, boolean | `true`: the piece is out of the player's reach and the [placement rule](#placement) is not checked on it |
| `texture` | material, string | the game texture the material shows, named as the map names it (`bricks/b_rc_v16a`: no folder `textures/`, no extension). The engine then uses the map's own image of that texture (with its [replacements](lookup.md)) and the map's world material for it (its `.props`, its flags), and ignores the material's base colour image. Without it, the base colour image (embedded PNG / JPEG, or a file beside the overlay) is the texture |
| `water` | material, `true` or object | the material is [water](#water): translucent (`alphaMode` `BLEND`, its opacity the `baseColorFactor` alpha), drawn after the solid world and lit by the piece's lightmap. Object members, all optional: `flow` (number, texels per second along the texture's -s, -4096 to 4096; absent: the texture's `flow speed`), `warp` (boolean, the 1999 water's ripple of the texture), and with a `normalTexture` on the material ([ripples and highlights](#ripples)) `specular` (number or `[r, g, b]`, 0 to 10000, default 1) and `ripple` (`{"scroll": [[u, v], [u, v]], "tiling": [a, b]}`). A piece with a water material may hide the map's water and translucent faces |
| `relief` | material, object | optional, on a material with a `normalTexture` ([relief](#relief)): `direct` (number 0 to 4, default 0.6: how strongly the lamps redistribute the lightmap) and `specular` (number or `[r, g, b]`, 0 to 10000, default 0 = none: wet highlights, the page encode's `2^EV` times its light tint, as `water.specular`) |
| `detail` | material, object | optional, on a lit opaque or `MASK` material ([detail](#detail)): `texture` and / or `normal` (glTF textureInfo objects `{"index": n}`, the normal with an optional `"scale"` 0 to 10), `tiling` (number or `[s, t]`, repeats per `TEXCOORD_0` unit, 0.01 to 4096, default 1), `strength` (number or `[colour, normal]`, 0 to 4, default 1), `fade` (`[start, end]` in units from the eye, default `[96, 256]`) |
| `drip` | a node **without** a mesh (an empty), object | the node is a [drip emitter](#drips): water drops fall from its position. The only key such a node takes. All members optional |
| `unlit` | material, boolean | `true`: the material is drawn without lightmap at full intensity (a lamp bulb, a sign), in its base colour. A material whose emission reaches 1 is unlit without the key ([Materials](#materials)). Needs no lightmap and no `TEXCOORD_1` |

An unknown key in `extras.kingpin` or a key of the wrong type refuses the file, as for models.

You normally do not write `map_sha256` or `hide_faces` by hand. A hash that does not match, or a face id that does not exist, is the sign that the overlay was made
for another version of the map.

### The hide list

The hide list says which BSP faces are *not drawn* when the overlay is on. A face that is not in any piece's list stays: that is how you replace only part of a
room. The rules, checked by the validator:

- every id is in range (`0` to the map's face count minus 1; world faces only);
- no id names a **sky** face. Sky faces keep their own pass (see [Known limits](#known-limits));
- an id that names a **water or translucent** face (the map's warped and `trans33` / `trans66` faces) is allowed only in a piece that has a [water](#water) material:
  that piece replaces the water. Any other piece hiding one is refused;
- an id is written once per piece; the same id in two pieces is fine (two pieces can cover one big face).

Hiding changes only what is *drawn*. The lightmap of a hidden face is still part of the map, so models are lit as before ([Lighting](#lighting)).

## Placement { #placement }

The player sees the overlay but collides with the BSP. If the overlay floor were 2 units above the real floor, the player would sink into it up to the knees.
So where the player can reach, an overlay must sit on the BSP:

| Surface | Rule |
|---|---|
| a **floor** (a face whose normal points up) | on the BSP plane of the face it replaces: the same height, within 0.05 units |
| a **wall**, a **chamfer**, a **cove** and a **ceiling the player can touch** (within 72 units of the floor) | on the plane, or up to **8 units behind** it (inside the wall); **never in front** of it. A *cove* (a curved floor edge in place of a straight chamfer) may bow up to **7.99 units** behind the chamfer line. Only a flat face (normal.z above 0.95) is a floor: a 45 degree chamfer is a wall |
| the **jump zone**: 72 to about 126 units over the floor (a jumping player touches it) | the wall rule, as a **warning** only: the map's author decides |
| anything the player **cannot reach** (above about 126 units, vaults, the far side of a rail, a channel) | free. Mark the piece `free = true` to say so, or keep it away from the faces it replaces |
| **dressing**: a piece without `hide_faces` (a pipe, a hose, a lamp, a decal, debris) within reach | at most **8 units** from the nearest map surface that is not a floor (a wall, a chamfer, a ceiling); **12** in an inside corner (a hose saddle where two walls meet) |
| a **flat film** lying on the floor or the water: silt, sludge, scum, paper | **any width**: exempt from the 8-unit dressing rule. Every triangle of it faces up (normal.z above 0.95) and every vertex is at most **1 unit** above the floor or water surface it lies on |

"In front" is the side the room is on (the face's normal). A trim strip, a pipe or a ledge that sticks out of a wall is not a placement violation if it is a separate piece
without `hide_faces`: the placement rule is about the surface that *replaces* a face. Such a piece is **dressing**, and the dressing rule holds instead.

The validator tests each piece against the planes of the faces in its own hide list, by sampling
its triangles that face the same way, and takes the height over the nearest floor face under the sample for "within reach". A surface belongs to a hidden face when it lies
over it, up to 16 units behind its plane and up to 12 in front (an end cap 16 units in front of a recessed panel is another thing, not "in front of the panel"). The numbers
(0.05, 8 and 7.99 units, 72 and 126; the dressing 8 and 12) are the current rules, the flat-film exemption (1 unit, facing up) included, and live in one place for the Blender toolkit and the checker (`tools/blender/kp_overlay_rules.py`);
they are confirmed on the first finished map and may change before the freeze.

**Dressing and flat films.** The player walks into anything that stands in the room, so dressing within reach may stick out at most 8 units from a wall
beyond that the player's box passes through it, which is the clipping the rule exists to stop. A thing that is bigger
needs a collision box (a later tier that needs server support). A **flat film** is the exception: silt banks, sludge, scum or newspaper lying flat on the floor or the water are walked *over*, not through, so they may spread as wide as
the scene wants. How the validator tells a film from a thing:

- It judges each **connected part** of the piece (triangles that share a corner position), never a single face. A crate with a flat top is one part with
  four standing sides: not a film. Build each film layer as its own part.
- A part is a film when **every** triangle faces up (normal.z above 0.95) and **every** corner lies at most **1 unit** above the surface the part rests on
  (and no more than 0.05 below it).
- That surface is the highest flat floor or water surface under the part: the map's floor faces, its water and translucent faces, and your overlay's own
  [water](#water) pieces. It must lie under at least one corner of the part (its outline grown by 16 units, because a cove and
  its water edge may lie behind the map's old water edge) and no higher than the part's lowest corner. One surface for the whole part, so
  the edge of a film tucked under a cove (where there is no floor below it) still counts.
- Stack film layers like water layers to avoid z-fighting (for example scum at +0.5, sludge at +0.6, crust at +0.85, debris at +0.95), all inside the 1 unit.
  Film materials are `MASK` (cut-out); `BLEND` stays water-only.

The checker measures dressing from the nearest map surface that is not a floor, at the corners, the centre and a 4-unit grid of every triangle; a point
inside the map's solid (behind a wall, such as a decal on a recessed vault) is not measured. It cannot see bars, rails or clip brushes, so it counts
everything below the jump height as within reach unless you give it the boxes the player can get to (`kp_overlay_check.py --reach X0 Y0 X1 Y1`), or mark
the unreachable pieces `free`.

Why behind and none in front (the 1-unit draft became 8 on 2026-12-04, so a barrel vault can sit inside the old walls): a bullet mark or a blood sprite is placed on the BSP plane, and so is a burn mark painted into the lightmap. Geometry
behind the plane never covers them; geometry in front of it would.

## Materials

The overlay uses the same glTF material subset as [models](models.md#materials-what-is-read), with the [PBR option](models.md#pbr) as it becomes available for world
surfaces:

- opaque and alpha-tested (`alphaMode` `OPAQUE` or `MASK`, cut at `alphaCutoff`). **`BLEND` only on a [water](#water) material** (`extras.kingpin.water`); on any other
  material it is refused: other translucent surfaces (glass, grates) keep their 1999 pass.
- a material with `extras.kingpin.texture` is the map's own texture: the same image, the same world material (the texture's `.props`) and the
  same surface flags as the map's faces that use it (preferably a face the piece hides). This is how a piece looks exactly like a 1999 face.
- a material without it: its base colour image times `baseColorFactor` is uploaded like a map texture, and its world material comes from the image's own
  `.props`. A material with only a `baseColorFactor` (no image) is that flat colour (no `TEXCOORD_0` needed). The factor is linear, as glTF says; the engine
  multiplies it into the texels in display space (sRGB-encoded first), as it does for models. A factor other than white together with `texture` is refused:
  the game texture is drawn as it is.
- Phase 1 draws base colour times lightmap, as the map's faces are drawn. A `normalTexture` adds [relief](#relief): the lightmap stays the light, the
  normal map redistributes it under your lamps. On a [water](#water) material it draws [ripples and lamp highlights](#ripples). `KHR_texture_transform`
  is not applied yet (listed in the `developer 1` load lines); `metallicRoughnessTexture` and `occlusionTexture` are not read on overlays.
- **Unlit (emissive) materials.** A material with `extras.kingpin.unlit`, or whose emission (`emissiveFactor` times `KHR_materials_emissive_strength`) reaches
  1 in some channel, is drawn with no lightmap at full intensity (a white lightmap; no `TEXCOORD_1`, no lightmap file, no page of its own). Emissive: the
  colour is the emissive texture (or none) times the emissive colour scaled so its largest channel is 1 (the hue is kept), uploaded with gamma only, as
  model emission is. `extras.kingpin.unlit` without emission: the base colour. A weaker emission is not drawn yet (listed). Blender: an Emission
  strength of 1 or more on the bulb's material is enough; a piece of only such materials needs no bake.
- `KHR_texture_transform` (tiling), `KHR_materials_emissive_strength` (a glowing lamp, above 1.0), base colour, normal and emissive maps.
- PNG and JPEG textures. Not read yet: `KHR_materials_clearcoat` and other `KHR_materials_*` (a warning, as for models).

### Lights

Lights in the scene use **`KHR_lights_punctual`** (point, spot, directional; Blender writes it). They add *relief and highlights* to the overlay's own surfaces, per
pixel and without shadows. They do not light the BSP, and they do not light models. For the look of a whole room, bake the lightmap.
They light the [relief](#relief) of normal-mapped materials and the highlights of rippled [water](#ripples) (the `developer 1` load line then says
`5 lights (relief and water highlights)`); an overlay with neither counts them as `5 lights not applied`. `KHR_lights_punctual` may be listed in
`extensionsRequired` (Blender 5.3 does): the overlay still loads. Export the same lamps you bake with: the highlights and the pools then come from one
light.

### Water { #water }

The map's own water (`[trans33]` warped faces) is drawn without light: a flat veil over the channel whatever your lamps do (on pv_h it adds about 0.05 to
the lower third of the frame). A **water piece** replaces it with water your bake lights:

- a mesh at the water's height (a floor: on the plane of the water faces it replaces, [placement](#placement)), facing up, whose material has
  `extras.kingpin.water` and `alphaMode` `BLEND`. The opacity is the `baseColorFactor` alpha (the 1999 water is 0.33) times the texture's alpha. The colour is
  the base colour image, or the map's own water texture with `extras.kingpin.texture` (then the factor's colour stays white; only its alpha is read);
- the piece has a lightmap (`TEXCOORD_1` and `extras.kingpin.lightmap`) baked like any other piece: the surface of the water is lit by your lamps, pools and
  shadows included. The engine draws `texture x lightmap` with that opacity over what is behind it, as a lit wall is `texture x lightmap`, with the fog on
  top. Without a lightmap the water is drawn at full intensity;
- its `hide_faces` name the map's water faces it replaces (the faces facing up; the faces under the surface, seen only from below, may stay);
- it is drawn after the solid world and the models, before the map's own translucent faces of the view (see [Layers](#water-layers) for the order
  among water pieces);
- `flow` scrolls the texture (texels per second; absent: the texture's `flow speed` from its `.props`, see [Props](props.md)), `warp: true` adds the 1999 water's
  ripple of the texture coordinates. The texture's `lighting rgb` (`.props`) tints it as it does a wall;
- not applied to water in this version: animated and switchable light styles (the water shows the styles' values at load) and dynamic lights (muzzle flashes):
  the 1999 water takes neither. Water cannot be `unlit` or emissive.

Bake the water piece like a floor, with one care: the reference's own water faces lie in the same plane. Leave them out of the bake (hide them from render), or
every ray from the new surface hits them and the water bakes nearly black.

#### Layers { #water-layers }

Water can be built from several pieces stacked on top of each other: a flowing body, foam lines that flow at their own speed, a static scum or debris layer.
The rule:

- **Stack them by height.** Put each layer a little above the one below it (0.15 units is enough; at least 1/32 unit). The order of the meshes in the file
  does not matter.
- Every frame the engine draws the visible water surfaces **back to front by their distance from the eye to the surface's plane**: for layers seen from
  above, the lowest first, the top one last, so each layer is laid over the ones below it. Surfaces at the same height (within 1/64 unit) are drawn in the
  file's order, the first one underneath.
- Water does **not hide** the water below it: a transparent part of an upper layer (alpha 0) shows the layers under it. After all the water is drawn, its
  depth is written once, so the map's own translucent faces, sprites and particles below the surface stay hidden under it, as under the 1999 water.
- Layers composite with their opacity (`baseColorFactor` alpha x texel alpha). Before 2026-12-05 the engine drew the last mesh in the file first and each
  water surface hid everything drawn after it behind it, so an upper layer drawn first hid the layers below it completely; files written for that rule
  (top layer first in the file) draw the same now.

#### Ripples and highlights { #ripples }

Give the water material a **`normalTexture`** (glTF's own slot: a tangent-space ripple normal map, OpenGL / +Y up, saved as linear data) and the surface
behaves like water: the ripples catch your lamps as glints, which stretch into long streaks toward the player when the lamp is far down the channel and
stay a small sparkle when it is overhead, and they move with the player. Nothing changes for a water material without one.

- **Lights.** The overlay's `KHR_lights_punctual` lights (point, spot, directional; their colour, intensity, `range` and cone) light the highlights, and
  only them: the pools on the water are the lightmap's. Each water surface takes up to 8 lights, the nearest first, that are above it and that the map's
  walls do not hide (tested at load against the BSP; a lamp less than 24 units inside an old wall still counts). No shadows beyond that.
- **The lobe.** The specular lobe of the [PBR models](models.md#pbr) (GGX) with water's Fresnel (index 1.333: 2 % head-on, 35 % at 80 degrees), roughness
  `pbrMetallicRoughness.roughnessFactor` (0.08 a dark mirror, 0.25 dull and oily; glTF's default 1 is a matt surface: set it), the map's slopes times
  `normalTexture.scale`.
- **Two layers.** The normal map is read twice, at `ripple.tiling` `[a, b]` repeats per `TEXCOORD_0` unit (default `[1, 1.7]`), each layer scrolling by
  `ripple.scroll` (`TEXCOORD_0` units per second; default: the first with the colour's `flow`, the second at 0.55 of it and a little across). The two
  slopes are averaged. Make the map seamless, stretched along the flow (the texture's s), with gentle slopes (rms 2 to 5 degrees).
- **Brightness.** `specular` scales the lamps into your bake's exposure: set it to the page encode's `2^EV` times its light tint (option C of pv_h: EV 4,
  tint (1, 1.5, 3) gives `[16, 24, 48]`). The lamps' intensity is read as Blender writes it (candela = watts x 683 / 4 pi, distances in game units). The
  highlight is added to the water's colour through the encode's Reinhard curve, so it brightens toward white and does not clip on its own (with a page
  encoded without that curve the sum is close, not exact).
- **Opacity.** With a normal map the opacity rises with the viewing angle (Fresnel of the flat surface): `baseColorFactor` alpha times the texel alpha
  at your feet, toward 1 far down the channel, where water is a dark mirror. The highlight is added on top of whatever is behind.
- **No sparkle.** The normal map's mip levels average the ripples that are finer than a pixel, and the engine widens the lobe by what that averaging
  lost (the length of the averaged normals, Toksvig), so far water keeps a soft sheen instead of glitter. Very fine ripples with steep slopes (a tile
  repeated many times, slopes beyond about 6 degrees) still show grain at mid distance: that is the map, scale it up or soften it.
- **Requirements.** `normalTexture` on `TEXCOORD_0`, no `KHR_texture_transform` on it (use `ripple.tiling`), `scale` 0 to 100, the image embedded or a file
  beside the overlay, and a real normal map (not a height map: the same image check as [models](models.md#pbr)). `specular` or `ripple` without a
  `normalTexture` is an error. A water normal map with no light in the file loads, and the validator warns: no highlights.
- **Not in this version:** flickering or switched lights (the highlight shows the light as exported), dynamic lights (muzzle flashes), a reflection
  of the room (bricks, the lamp's cage): the highlight is the lamp's only. Without the GLSL program (a very old driver) the water draws as above,
  without ripples, and a `developer 1` line says so.

## Relief: normal maps on walls, floors and vaults { #relief }

Give an opaque (or `MASK`) lit material a **`normalTexture`** (glTF's own slot: a tangent-space normal map, OpenGL / +Y up, saved as linear data, on
`TEXCOORD_0` like the base colour) and its surface shows its relief under your lamps: the side of a brick, the lip of a mortar joint and the pits catch the
light of the lamp they face and fall dark on the side away from it, and the pattern moves as you walk past a lamp. Nothing changes for a material without
one, so old overlays draw exactly as before.

- **The lightmap stays the light.** The bake holds the look (pools, shadows, bounce, your encode); the normal map only **redistributes** it within the
  texture's detail: what one side of a brick gains, the other loses. The average brightness of a wall is the lightmap's, under any lamp, at any distance,
  so the [lighting predictor](#lightmaps) and your encode keep their meaning. A flat normal map draws pixel for pixel as no normal map.
- **The lamps.** The overlay's `KHR_lights_punctual` lights (the ones you baked with: export them), as for water: each surface takes up to 8, the
  strongest at it, that are in front of it. A lamp behind a surface never lights it. There are **no shadows** in the relief: a lamp on the other side
  of a wall of your own geometry (another tube) still gives the bumps their direction there (the lightmap is dark there, so the change is small, but
  keep that in mind when a lamp sits just behind a thin wall). At most 32 lights of the file are used for relief.
- **Strength.** `normalTexture.scale` scales the slopes (glTF's meaning, 0 to 10). `extras.kingpin.relief.direct` (default 0.6) is the share of the
  lightmap that is the lamps' direct light as you see it (after the encode's curve): raise it for a hard raking look, lower it where the light is mostly
  bounce. A lamp grazing a wall shows the relief more strongly than one in front of it, as in life (up to 4 times).
- **Wet surfaces (optional).** `extras.kingpin.relief.specular` (number or `[r, g, b]`; option C of pv_h: `[16, 24, 48]`) adds the lamps' highlights on the
  bumps with the material's `roughnessFactor` (glTF's default 1 is matt: set 0.3 to 0.6 for wet brick), added through the encode's curve like the
  [water's](#ripples). Without it nothing is added: dry brick is the lightmap redistributed, nothing brighter.
- **No shimmer.** The normal map's mip levels are plain averages, so a far wall's relief fades into its lightmap instead of sparkling: the lighting of a
  bump is linear in its normal, so the average of the lit bumps is the lit average.
- **Tangents.** The primitive's `TANGENT` when it has one (export it from Blender for exact agreement with your bake), else MikkTSpace from `NORMAL` and
  `TEXCOORD_0` (Blender's own default), as for [models](models.md#pbr). A triangle with area but no `TEXCOORD_0` area (a sliver whose texture is a line)
  has no tangent space: it draws without relief, and the validator counts them.
- **Requirements.** `normalTexture` on `TEXCOORD_0`, no `KHR_texture_transform` on it, `scale` 0 to 10, `roughnessFactor` 0 to 1, the image embedded or a file
  beside the overlay, and a real tangent-space normal map: a height map, a map with blue below 128 or an sRGB-converted map is refused as for models, and
  so is a **DirectX** map (green down): the engine tests that the map's slopes are a height field read with +Y up. `relief` without a `normalTexture` is an
  error. A relief material with no light in the file loads; the validator warns (no relief is drawn).
- **Size.** Ship relief maps at **2048** on a side or less: the engine uploads them at most at `r_overlay_reliefmax` (2048) and halves a larger one at load
  (the memory of the 32-bit engine: a 2048 x 1280 map is 13 MB on the graphics card with its mip levels, a 4096 x 2560 one 53 MB, and a 4096 file
  costs 40 MB of decoding at load even when it is halved). Materials that use the same image share one upload: give the wall, soot and rust variants of one brick tile
  the same normal map.
- **Off.** `r_overlay_relief 0` draws the overlay without relief (to compare).

## Detail: grain and pits close up { #detail }

A wall tile has a fixed number of texels per unit. Walk up to a brick and its texels grow on screen: at 64 units a 16-texel-per-unit brick tile is
already magnified at 4K, and the face goes smooth. A **detail map** is a small tile (512 or 1024 texels) that repeats many times over the material and
carries what the big tile cannot: sand grain, pinholes, small pits, micro-chips and hairline cracks, at their real size. It **modulates** the surface:

- **Colour** (`detail.texture`): each texel multiplies the lit surface by `texel / mean`, per channel, so a texel at the tile's mean leaves the surface
  as it is. Author it **centred on mid-grey** (mean 0.5 in every channel; the engine refuses a tile whose channel mean lies outside 0.35 to 0.65: that is
  a base colour or a normal map by mistake). Since the mean is the neutral value, the wall's average brightness, your lightmap encode and the
  [lighting predictor](#lightmaps) are unchanged. A pinhole at 64 of 255 darkens the surface to half; a chip at 150 lightens it by 17 %.
- **Normal** (`detail.normal`): a tangent-space normal map (OpenGL / +Y up, linear data, the same checks as the [relief](#relief) map). Its slopes are
  added to the relief map's (the deviations from each map's mean add: a linear "whiteout" blend), so the grain catches your lamps exactly as the
  relief does, and like the relief it redistributes the light without changing its average. It needs the overlay's `KHR_lights_punctual` lamps (the
  validator warns without them). A material without a `normalTexture` can still take a detail normal map; `relief.direct` then sets its strength.
- **Scale** (`tiling`): repeats per `TEXCOORD_0` unit, a number or `[s, t]`. Work it out from the material's mapping: `kp_overlay_check` prints, per
  material, how many units one detail tile spans on the surface (a `note:` line). Choose a value that is not a whole multiple of the base tile's
  pattern (a brick or course length), so the repeat does not line up with the bricks. The detail is drawn at its true size: the
  [2x rule](#units-and-axes) is for the big repeating patterns, not for grain.
- **Strength** (`strength`): `1` draws the tile as authored; a number scales both, `[colour, normal]` each. 0 to 4.
- **Fade** (`fade`, `[start, end]` in units from the eye): full detail nearer than `start`, none beyond `end` (default `[96, 256]`). Far walls show the
  material alone: no shimmer, no visible repeat. The tile's mip levels are plain averages too, so a minified tile fades to neutral by itself before
  that.
- **Draw.** The detail is applied in the relief pass, a second pass that multiplies the finished surface: a material without `detail` draws exactly as
  before. Very dark surfaces (a few levels of 255) get the detail in coarse steps, since it multiplies the 8-bit frame.
- **Requirements.** On a lit opaque or `MASK` material (not water, not unlit or emissive); at least one of `texture` and `normal`; images embedded or
  beside the overlay, PNG or JPEG; `TEXCOORD_0` with area (a sliver without it draws without detail, as for relief). Unknown members are refused.
- **Memory.** Ship detail tiles at 512 or 1024. A 1024 tile is 5.6 MB on the graphics card with its mip levels, so a colour + normal pair is 11 MB; one
  pair shared by every brick material of a map (as in the pv_h test) costs that once. Larger tiles are halved at load to `r_overlay_reliefmax`.
- **Off.** `r_overlay_detail 0` draws the overlay without detail (the relief stays), to compare.

Example (one 240 mm tile, about 10 units, on a brick material whose `TEXCOORD_0` spans 256 x 160 units per unit):

```json
"extras": {"kingpin": {"relief": {"direct": 0.9},
  "detail": {"texture": {"index": 37}, "normal": {"index": 38}, "tiling": [25.4, 15.9], "strength": 1, "fade": [96, 256]}}}
```

## Fog { #fog }

The map's fog comes from its worldspawn (`fogval`, `fogdensity`: on pv_h a green-grey (0.16, 0.16, 0.04) at 0.001 per unit) and is a large part of a dark room's
picture. `asset.extras.kingpin.fog` sets it for as long as the map is loaded:

| Value | Effect |
|---|---|
| absent | the map's own fog, as in 1999 |
| `"off"` | no fog on this map |
| `{"color": [r, g, b], "density": d}` | this fog: the colour in the worldspawn's units (display values 0 to 1), the density per unit of distance (0 to 1; the fog factor is `exp(-d x distance)`) |

The player's own setting wins: with `gl_fog 0` (the video menu's fog switch) there is no fog on any map. The fog follows the overlay: where the renderer draws the
map as 1999 (the fallback paths of [Fail early](#fail-early)), the map's own fog is used. Other maps keep theirs.

## Bloom { #bloom }

`asset.extras.kingpin.bloom` asks for the glow round bright lights on this map. Players get it with the default `r_bloom 1`; `r_bloom 0` turns it off,
`r_bloom 2` puts it on every map with the player's own values ([Console variables](cvars.md#bloom)).

| Member | Range | Default (the cvar's) | Meaning |
|---|---|---|---|
| `strength` | 0 to 4 | 1 | how much of the bright light is spread as glow |
| `threshold` | 0 to 1 | 0.65 | the screen value (largest channel) above which a pixel glows |
| `radius` | 0.5 to 25 | 4 | the glow's reach in % of the view's height |
| `emissive` | 0 to 16 | 1 | the glow of this overlay's emissive materials per unit of emission |

- The glow is added on top of the picture: where no glow arrives the picture is unchanged, so the darks of a noir scene stay dark.
- Bulbs glow by their **emission**: a material with `emissiveFactor` and `KHR_materials_emissive_strength` (the pv_h bulb: (1, 0.42, 0.1) x 3) feeds the
  glow by that emission times `emissive`, dimmed by the fog with distance and hidden by what stands in front of it. Its pixels alone would not: the screen
  caps them at white and the fog darkens them below the threshold.
- Everything else glows by its pixels above `threshold`: water and relief highlights, metal on the view weapon, muzzle flashes and sparks. Keep surfaces
  that must not glow (the hose, lit brick) under the threshold; on pv_h they sit under 0.6.
- Tune with `r_bloom 2` and the cvars, then copy the numbers here. A member out of range or an unknown member refuses the overlay; an engine older than
  this key refuses an overlay that has it.

## Drips { #drips }

A **drip emitter** is an empty (a node without a mesh) whose `extras.kingpin.drip` makes water drops fall from it: a leaking pipe, a wet vault, a
dripping grating. Each drop falls from the empty's position, is traced straight down to the first surface below, and on impact throws a small splash;
on water (the map's own water, or an overlay [water](#water) piece) it also leaves two expanding rings. Visual only, like the rest of the overlay: no
sound, nothing for the server or the game, the same for every player. The drops follow the game clock, so they slow down with `timescale`, stop with
pause and replay identically in a demo.

In Blender: add an Empty where the water leaves the pipe (a little under its lowest point), and give it the custom property `kingpin` with the value
below (the exporter writes custom properties into `extras`). Example (the node of a hose leak in pv_h R2, game coordinates (950.6, 1530.4, -215.4)):

```json
{
  "name": "hose_leak",
  "translation": [950.6, -215.4, -1530.4],
  "extras": { "kingpin": { "drip": {
    "rate": 1.5, "jitter": 0.6, "size": 0.5, "streak": 5,
    "color": [0.55, 0.6, 0.6], "alpha": 0.6, "splash": 6
  } } }
}
```

| Member | Default | Meaning |
|---|---|---|
| `rate` | 1 | drops per second, 0.01 to 20 |
| `jitter` | 0.5 | 0 to 1: 0 = a drop exactly every 1 / `rate` seconds, 1 = each drop anywhere in its interval (the average rate stays `rate`) |
| `size` | 0.5 | the drop's width in units, 0.05 to 8 (0.5 units is 1.2 cm). Splash droplets are a little smaller |
| `streak` | 4 | the drop's length in units at impact, 0 to 64: a falling drop is drawn stretched along its fall, the stretch growing with its speed (motion blur). 0 = a round drop |
| `color` | [0.55, 0.6, 0.6] | display colour, 0 to 1 per channel |
| `alpha` | 0.6 | 0 to 1 |
| `lit` | true | the colour is multiplied by the light at the landing point, read from the lightmap you see there (your overlay's bake where the drop lands on the overlay, the map's lightmap elsewhere; light styles included), so a drip in a lamp's pool shows and one in the dark hardly does. `false`: the colour as it is |
| `brightness` | 4 | with `lit`: the factor on that light, 0 to 16. A drop is a small lens that catches the lamps, so it shows brighter than the diffuse light of the floor (on pv_h at 1, drops under the R2 lamp could not be seen in a 4K still) |
| `gravity` | the world's `sv_gravity` (800) | units per second squared, 1 to 10000 |
| `fall` | absent | a fixed fall height in units (1 to 4096) instead of the trace: for a drop that should end in mid-air or on something the trace does not see |
| `splash` | 6 | droplets per impact, 0 to 32 |
| `splash_speed` | 1 | 0 to 4: a factor on how high and far the droplets fly (at 1: up to 14 % of the impact speed up, 10 % out) |
| `ring` | true | on water: two rings spreading from the impact (about 33 cm/s, 0.8 s) |

What the drop lands on is found when the map loads: the highest of the map's solid, the map's water (its leaf contents) and the overlay's own surfaces
straight below the emitter (a water material counts as water). Where your overlay surface lies up to 8 units behind the map's surface it replaces (the
[placement](#placement) rule), the drop lands on your surface, not on the hidden old one. With `developer 1` the load prints one line per emitter:
`map overlay: maps/pv_h.overlay.glb: drip 'hose_leak' at (950.6 1530.4 -215.4): 1.5 drops/s, falls 18.5 units in 0.22 s onto overlay piece 'R2_cove_far'`.

**How it is drawn.** Drops, droplets and rings are drawn additively after the particles: a drop only ever brightens what is behind it, as water catching
the light does. They are depth-tested, so they are hidden behind walls and under the water's surface, and culled with the map's visibility (the
emitter's or the landing point's leaf must be in view).

**Cost and limit.** A drop costs nothing while it is not drawn: what is in the air is computed from the time, nothing is stored per drop. At most
**256 drops** (in the air or splashing, all emitters together) are drawn in a frame; more are skipped. At most **64 emitters** per overlay.
A few emitters at a few drops per second are 10 to 20 drops: negligible. `r_dripstats 1` prints the counts every frame (development).

**Refused** (the whole overlay, one console line, see [Fail early](#fail-early)): a member out of range or of the wrong type, an unknown member, `drip` on
a node with a mesh, any other key on a node without a mesh, more than 64 emitters, an emitter inside the map's solid or under its water, nothing below
an emitter within 4096 units (give it `fall`), an emitter less than 1 unit above what it lands on.

An overlay may consist of drip emitters only (no pieces): the map then draws as 1999 with the drips.

### Repeated pieces

`EXT_mesh_gpu_instancing` (the same pipe or lamp a hundred times) is planned for a later version and is not accepted yet.

## Lightmaps { #lightmaps }

A piece may carry baked light, made in Blender (Cycles) from your scene:

- the piece has a second UV set, `TEXCOORD_1`, laid out as you baked it;
- its `extras.kingpin.lightmap` names a **Radiance `.hdr`** file (RGBE). Keep Blender's EXR as your master and convert it to `.hdr` for the game; the engine reads `.hdr` only;
- every piece with `TEXCOORD_1` needs the key and the file, and every `lightmap` needs `TEXCOORD_1`. Else the file is refused. Pieces without a lightmap are not lit by one
  (they draw full bright, plus dynamic lights).
- **The value scale is the 1999 lightmap byte**: 255.0 is what the byte 255 of the map's own lightmap gives, so a lightmap copied from the map
  (`bsp2gltf`, the neutral overlay) holds the raw samples. The engine reads a pixel as its mantissa times 2^(exponent - 136), without the half step
  Radiance's own reader adds (the integers 0 to 255 come back exactly), and rounds to bytes. **A value above 255 (baked HDR light) refuses the file
  in this version**; float lightmap pages come later.
- Sizes: up to 2048 x 2048 per file. A lightmap page is one distinct set of files (a piece's slot 0 file and, with `lightmap_styles`, the others);
  pieces with the same files share a page. The map's lightmap pages and the overlay's together may not exceed 128.
- **Names are short.** Every path in the file (`lightmap`, `lightmap_styles`, a material's `texture`, an external image) is at most **63 characters** (the engine's
  `MAX_QPATH`); a longer one refuses the file. The export script cuts piece names to fit and appends a short hash when it must.
- **Share pages.** Many small pieces go on one page: the Blender script `kp.bake_all(scene, atlas=True)` packs the pieces of one material group (or of one custom
  property `kp_page`) into shared pages, each piece in its own square of the page (`TEXCOORD_1` inside 0 to 1), with a gap so the bake margin cannot reach its neighbour.
  The texel density is per piece (custom property `kp_texel`, units per texel; the map itself has 16, a wall can use 2 to 4). The pieces then name the same `.hdr`.
- **Bake guards.** The bake refuses an all-black result and names the probable cause (an image not on disk or black, a light enclosed by a closed mesh, no light, a
  metallic or black material); it reports the highest value of each page and how many texels pass 255 (they are clipped). `kp_overlay_check` warns about an
  all-black page and refuses a value above 255. Material images are written to disk before the bake (a generated image is regenerated black when packed).
- **Denoise.** `bake_all(..., denoise=True)` runs Intel Open Image Denoise (the copy inside Blender) on each page, guided by the face normals and masked to the UV
  islands, so the empty page background cannot bleed in, and the margin ring is refilled from the denoised texels. Use enough samples anyway; the master EXR holds the
  denoised page.
- **Re-baked neighbours.** A network spec may carry `"rebake": {"floors": true, "radius": 40}`: exact copies of the 1999 floor faces under the replaced elements (and of the
  other visible solid faces within `radius` units) become pieces with `extras.kingpin.texture`, their originals are hidden, and the bake gives them new lightmaps from
  the same lamps. New and old surfaces then share one light, with no hard colour seam. Water, alpha sprites and sky are never copied or hidden.
- **Unlit pieces.** A piece of only unlit or emissive materials (a bulb) is not baked and has no page: custom property `kp_unlit` in Blender (the material carries
  `extras.kingpin.unlit` in the file; give such a piece its own material). While the other pieces bake it is drawn as an emission, so it lights them like the real bulb.

### Light styles { #light-styles }

`lightmap_styles` gives a piece the layers a map face has: entry *k* is style slot *k*, `style` the light style number (0 to 254: 0 is the constant
light, 1 to 31 animated, 32 and up switchable), `path` the `.hdr` with that slot's light, laid out like the `lightmap`. The engine sums the layers with
the styles' current values exactly as for the map's faces, so flickering and switchable lights work on the piece. Pieces that use the same lightmap
file must not share texels with different styles.

The map's own 1999 lightmaps are not touched. The BSP faces that stay keep their lightmap, the light styles (flicker, switchable lights) keep working on them,
and the **game's idea of the light at a point** (what monsters see, what the status bar light level reports to the server) keeps reading the 1999 data, whatever you bake.

## Moving parts

A piece with `extras.kingpin.bmodel = N` is attached to inline model *N* of the map (the numbers `*1`, `*2` ... of the map's brush entities: doors, lifts,
func_wall). It moves, rotates and is hidden with that entity. Its coordinates are in world space as the map was compiled (the entity at rest); the engine
moves it by the entity's offset. The placement rule applies at rest.

## Fail early { #fail-early }

An overlay is accepted completely or not at all. It never half-loads.

| Situation | What happens |
|---|---|
| `map_sha256` is missing, or differs from the loaded map | the overlay is **refused**, with one console line naming the map and the file. The map draws as in 1999 |
| the file is in a lower-ranked game directory than the map (the map in a mod, the overlay in `main`) | the overlay is ignored, with one console line |
| a [drip emitter](#drips) out of range, inside the map's solid or water, or with nothing below it | the overlay is refused, with one console line naming the emitter |
| a lightmap value above 255, a lightmap that is not a Radiance `.hdr`, an unknown key, `bmodel`, a `BLEND` material that is not water, a water material that is not `BLEND` (or is unlit), a water `flow` outside -4096..4096 texels per second, a water `normalTexture` that breaks its [rules](#ripples) or is not a normal map, `specular` or `ripple` without a `normalTexture`, a relief
`normalTexture` that breaks its [rules](#relief) or is not an OpenGL normal map, `relief` without a `normalTexture` (or a `detail.normal`), a `detail` that breaks its [rules](#detail) (a colour tile not centred on mid-grey, a detail normal map that is not an OpenGL normal map, a missing image, a bad `tiling`, `strength` or `fade`, detail on water or an unlit material), a `TANGENT` that is not unit length
with w +-1 or changes handedness within a triangle, a `fog` that is not `"off"` or a complete `{color, density}`, `EXT_mesh_gpu_instancing`, an `extensionsRequired` other than `KHR_lights_punctual` and `KHR_materials_emissive_strength` | the overlay is refused, with one console line naming the first problem |
| a face id is out of range, names a sky face, or names a water or translucent face in a piece without a water material; a placement or material rule is broken; a lightmap is missing | the overlay is refused, with one console line naming the first problem |
| the renderer cannot draw overlays (an old GL or a fixed-function fallback path, the options `gl_dynamic`, `gl_lightmap` and similar that turn the shader path off) | **the whole map draws as 1999**, with one console line. It never draws half an overlay: the hidden faces would be holes |
| no overlay file | nothing changes |

**Where you see the line.** Every refusal (and the "ignored" and "draws as 1999" lines above) is one console line that starts with `map overlay:`, in normal
play, not only with `developer 1`. It is printed at the first frame the map is drawn, so it also shows on screen in the notify area at the top for the
first seconds (the game clears the notify lines once a map has loaded, so a line printed during the load was only in the console). If the map looks like
1999, look there, or in `qconsole.log`. Example:
`map overlay: maps/pv_h.overlay.glb refused for maps/pv_h.bsp: material 'kp_foam_mid': water.flow is not a number -4096..4096 (texels per second); the map draws as 1999`.

Run `kp_overlay_check` (tools/blender) first: it finds every one of these without starting the game. `kpvalidate` does not check overlays yet.

## Known limits

- **Scorch marks.** Burn marks from explosions are painted into the BSP faces' lightmaps. They do not show on overlay geometry yet (blood and bullet
  marks, which are sprites on the plane, do show). Keep heavily fought-over floors and walls close to the BSP (so the mark of the face shows through where it is not hidden), or
  wait: this is planned before combat-heavy maps.
- **Sky and translucent surfaces** (glass, grates with alpha) stay 1999 passes. Sky cannot be hidden; water and translucent faces only by a [water](#water) piece,
  and `BLEND` is accepted only on water materials.
- **Collision, entities and game logic are the BSP's.** Make a wall look different, never be somewhere else.
- **The lighting of models and monsters** reads the 1999 lightmap and the light entities. A room baked darker looks dark; characters in it are lit by the old values until the
  lighting work for models lands.
- **Limits of size.** The engine is a 32-bit program with 2 GB of memory. A whole-map scene with large textures and lightmaps has to fit with the rest of the game. The
  validator will report sizes.
- **One map at a time.** An overlay is for one exact map file. A new compile of the map (a different hash) needs a new export.
- **Dynamic lights measure distance in lightmap units.** On the map's faces a muzzle flash falls off over texture units (16 per lightmap texel). On an
  overlay surface it falls off over 16 units per texel of the piece's own lightmap: at the map's density (one texel per 16 units) that is the same
  size; a denser bake makes the light smaller. A surface that lies on a face it hides takes that face's dynamic lights and burn marks.
- **What is drawn when.** A surface lying on a face it hides is drawn in that face's place. Any other surface is drawn when one of its leaves is
  visible: the leaves its box touches, plus the leaves of the hidden faces of its piece near it (the nearest one and those within 64 units of it), and, for a
  surface inside solid of a piece without a hide list (a lamp or pipe sunk into a replaced wall), the leaves of the overlay's hidden faces near it. Geometry
  behind the old planes is seen through the holes the hidden faces leave, so it is visible exactly when those faces would be. A surface inside solid with
  no hidden face in the whole overlay is covered by the map and never drawn. The load line with `developer 1` and `verbose 1` gives the counts.
- **Copies are the faces.** Triangles of a piece that are a hidden face's whole polygon, vertex for vertex, are drawn as that face (its fan, its place
  in the draw order); the neutral overlay therefore draws exactly as the map. Any other geometry is drawn as its triangles.

## Open in this draft { #open-in-this-draft }

Choices made on this page that the design did not settle. Engine author, please confirm or change them (then the page, the corpus cases and the validator wording change together).

1. `extras.kingpin.hide_faces` as the name of the per-piece hide list. **Confirmed by the engine (phase 1).**
2. `asset.extras.kingpin.units = "kingpin"`: the declaration whose other values are refused. **Confirmed.**
3. `extras.kingpin.lightmap` (a game-relative `.hdr` path) as the per-piece lightmap key, and `maps/NAME.overlay/` as the folder of external files.
   **Confirmed**, with `lightmap_styles` and the byte value scale ([Lightmaps](#lightmaps)).
4. `extras.kingpin.free = true` as the out-of-reach marker (the design says "out of reach free" without saying how the validator knows).
5. The placement check: against the planes of the faces in the piece's own hide list; floors within 0.05 units (the design says "exactly"), walls up to 1 unit behind. Ceilings are treated like walls, by their normal.
6. `maps/NAME.overlay.glb` only. **Confirmed** (a `.gltf` is not looked for).
7. The mapping `glTF (x, y, z) = game (x, z, -y)`. **Confirmed.**
8. `alphaMode` `MASK` accepted, `BLEND` refused except on water materials (2026-12-04); `KHR_materials_clearcoat` read later; `EXT_mesh_gpu_instancing` refused until built. **Confirmed.**
9. Hash in lowercase hexadecimal, 64 digits. **Confirmed.**
10. Messages: the validator wording in the corpus cases (`tools/validate/corpus.py`, the `overlay-*` cases) is the draft of the text; the exact words follow the engine.
11. Today `kpvalidate` treats `maps/X.overlay.glb` as a glTF-only model and rejects the unknown `extras.kingpin.hide_faces` key; overlay support has to claim the `maps/*.overlay.glb` name before that check.
12. `extras.kingpin.texture` on a material (new in phase 1): the game texture it shows. The export script writes it for the neutral overlay; the
    validator needs the key and a case.
13. `asset.extras.kingpin.fog` (`"off"` or `{color, density}`, the worldspawn's units) and `extras.kingpin.water` on a material (`true` or `{flow, warp}`; `BLEND`
    only there; a water piece may hide the map's water and translucent faces). **Built in the engine (2026-12-04)**; the validator cases are the `overlay-fog-*`,
    `overlay-water-*` and `overlay-hide-water` corpus cases (pending for `kpvalidate`, checked by `kp_overlay_check`).
14. Rippled water: the water material's `normalTexture`, `extras.kingpin.water.specular` and `.ripple`, the overlay's lights for the highlights
    ([Ripples and highlights](#ripples)). **Built in the engine (2026-12-04)**; validator cases `overlay-water-ripple-*`, `overlay-water-specular-*`,
    `overlay-water-normal-*`, `overlay-water-roughness-range` (pending for `kpvalidate`, checked by `kp_overlay_check`).
15. Relief: a `normalTexture` on an opaque lit material, `extras.kingpin.relief` (`direct`, `specular`), the DirectX-green refusal, triangles without
    `TEXCOORD_0` area drawn without relief ([Relief](#relief)). **Built in the engine (2026-12-05)**; validator cases `overlay-relief-*` (pending for
    `kpvalidate`, checked by `kp_overlay_check`).
16. Detail maps: `extras.kingpin.detail` (`texture`, `normal`, `tiling`, `strength`, `fade`) on a lit opaque material ([Detail](#detail)). **Built in the
    engine (2026-12-05)**; validator cases `overlay-detail-*` (pending for `kpvalidate`, checked by `kp_overlay_check`). Open: `KHR_texture_transform`
    instead of `tiling`, a per-texel mask (detail only on the brick faces, not the joints).
