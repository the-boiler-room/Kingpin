# Roadmap

A short public version. No dates. Items can change.

## Next: the format freeze

- **This guide**, one page per format.
- **A validator**: a command-line checker that says what the engine will accept, ignore or reject for `.glb`, `.props`, `.frames` and `effects.props`.
- **The last breaking changes**, before the freeze:
    - fix the `foo.props` name collision between a model and a same-named texture (done: `foo.mdx.props`, `foo.tga.props`);
    - remove the `skin own` and `kingpin_skin` aliases (done: they are errors that name `skin = ...`);
    - remove `trim` and `trim vertices` (done: they are unknown keys).
- After the freeze, new keys need documentation and validator coverage first.

## Audio (done)

- Music from `music/NN.ogg` and `music/TrackNN.ogg`, so music plays without the CD (done).
- Stereo, 24-bit, float and 48 kHz WAV, and `.ogg` beside `.wav` for sound effects (done).
- Client-only, with no protocol change. See [Audio](audio.md).
- Not planned yet: Opus and FLAC; loop points inside `.ogg` files.
- [Sound sets](audio.md#sound-sets) (done): variations, layers (own / other, distance, indoor / outdoor), free tails with a voice limit and a fade, pitch
  and volume ranges; and [sound events](animation.md#sound-events) in `.frames` with `mute sound` for the server's own handling sounds.
- [Casings](casings.md) (done, own first-person view): an `.eject` file and `eject` events in `.frames`; normal-distributed launch, bounce physics and
  impact sounds by surface. Later: casings for other players' weapons (a port per third-person model and a shot signal), a second softer cue for the last bounces.
- Later for sound sets: events on other players' models; sets for entity loop sounds; per-layer range (needs a fairness decision); occlusion and room
  reverb; streaming for long layers; HRTF; `KHR_audio_emitter` once it is ratified with a link to animation.

## glTF conformance (done)

1. A console warning for every ignored feature; all mesh nodes; the sub-object number from the material as well; one `extras.kingpin` object (done).
2. `baseColorFactor`, `doubleSided`, sampler wrap and filter, emissive (with `KHR_materials_emissive_strength`),
   `KHR_texture_transform`, shape-key (`weights`) animation, and `.gltf` files with external files (done: [Models](models.md)).
3. **New models**: glTF-only models, and `gltf2mdx.py` that bakes the `.mdx` that servers and 1999 clients need (done: [New models](models.md#new-models)).
4. Normal maps and the glTF metallic-roughness model, opt-in per material with `shading = pbr` (done: [PBR materials](models.md#pbr)). Later: a
   reflection of the room (Kingpin has no environment data; the ambient highlight uses the 1999 reflection map), clearcoat and other
   `KHR_materials_*` extensions, pbr on the world.

## Map overlays (planned)

A visual replacement for the walls and floors of a map, made in Blender and drawn on top of the unchanged BSP: collision, game logic and network stay the 1999 map. The
format is documented first as a draft: [Map overlays](environment.md). Not built; the validator cases are written and marked pending.

## Packaging

`.pkz`, `.zip`, `.pk3` and named `.pak` files, so a mod ships as one file. The stock `pak0` to `pak9` order does not change.

## Map toolchain

Document TrenchBroom and a map compiler that keeps Kingpin's surface flags and texture sizes. Later, read decoupled lightmaps when present.
No extended-limit maps for online play.

## Deferred

- TrueType or MSDF fonts (a high-resolution PNG console font should already work).
- KTX2 and DDS compressed textures.
- A linear-colour pipeline for opted-in materials.
- Gamepad (XInput).

## Not planned

Protocol, demo-format or game-API changes; extended BSPs online; USD, FBX or Effekseer; a second hi-res convention next to the community patch's.
