# Changelog

What changed for modders and players in the modern build (branch `modern-optimized`), newest first. Each entry links the page with
the details. Dates are when the change was merged. The design log (`docs/model-renderer-design.md`) has the engineering record and proofs.

## 2026-12-05

- Map overlays: **detail maps** (`extras.kingpin.detail`): a small tiling colour tile (centred on mid-grey) and / or detail normal map that modulates
  a material close up, so a wall keeps grain, pinholes and fine chips where its own texture is magnified. It keeps the wall's average brightness and
  fades out with distance (`fade`, default 96 to 256 units). `r_overlay_detail 0` compares. See [Map overlays](environment.md#detail).
- **Bloom**: the glow round lamp bulbs, water glints and bright metal. Map overlays ask for it with `asset.extras.kingpin.bloom`; bulbs glow by their
  emission (`KHR_materials_emissive_strength`), everything else above a screen threshold. It only adds light where something is bright: the darks keep
  their exact pixels, the HUD is never bloomed. `r_bloom 2` turns it on everywhere for tuning. See [Console variables](cvars.md#bloom) and
  [Map overlays](environment.md#bloom).
- Map overlays: **flat films** (silt, sludge, scum, paper lying flat on the floor or the water, at most 1 unit above it, facing up) may reach any width:
  they are exempt from the 8-unit dressing rule. The validator now checks dressing (pieces without `hide_faces`)
  against that rule, per connected part, so a crate with a flat top is not a film. See [Map overlays](environment.md#placement).
- Map overlays: **relief**. A `normalTexture` on a wall, floor or vault material now shows the bricks' relief under your lamps: the baked
  lightmap stays the light and keeps its average, the normal map redistributes it (a flat map draws exactly as none). Optional wet highlights
  (`extras.kingpin.relief.specular`). DirectX (green-down) maps are refused. Ship relief maps at 2048. See [Map overlays](environment.md#relief).
- **Casings at `fov` 75**: a casing now leaves the gun at the gun's scale and blends into the world over 250 ms (`cl_casinghandoff`); before, at
  `fov` 75 it looked 1.3 times too big and left the port 1.3 times too fast. See [Casings](casings.md).
- Map overlays: **drip emitters** (`extras.kingpin.drip` on an empty): water drops fall from a point, splash where they land and leave rings on
  water. See [Map overlays](environment.md#drips).
- **`timescale`** is exact at any frame rate: 0.05 now plays at a twentieth of real time. Before, the fraction of a millisecond was
  dropped every frame, so at 120 fps any value below 0.12 played at 0.12 (and 0.3 at 0.24). See [Console variables](cvars.md).
- **Field of view**: the default `fov` is 75 (was 90; Hor+ makes it 91 x 60 degrees at 16:9). An existing `config.cfg` keeps its own
  `fov`. The view weapon has its own fov, `cl_gunfov` (90), so it looks the same at any `fov`. Demos can be played at another fov with
  `cl_demofov`. See [Console variables](cvars.md).
- Map overlays: repeating surface patterns are authored at about 2x real size. See [Map overlays](environment.md).

## 2026-12-04

- **Fast downloads** from kpded2 servers: larger, compressed download packets (`net_compress`, on by default), downloads paced in KB/s
  that follow packet loss, at most `download_pps` packets a second. Tested on a live server. See
  [Online play](online.md#fast-downloads).
- Textures: a `.glb` with several **8192** maps can fail to decode in the 32-bit engine (out of memory) and the model falls back to its
  original. Keep maps at **4096** or below. See [Textures](textures.md#sizes).

## 2026-12-03

- **Join Server** lists public servers: `servers.txt` (GameSpy query ports) and the live list from the master server (`cl_master`). See
  [Online play](online.md#master).
- **Downloads**: not limited by `rate`, `cl_maxfps` or vsync (`max_download_rate`); PAK files are fetched first; missing files can be
  downloaded again. See [Online play](online.md).
- **Casings**: an `.eject` file and `eject` events in `.frames` throw casings from the first-person weapon, with bounces and impact sounds by
  surface. See [Casings](casings.md).
- **View weapons**: their own near plane (`r_gunnear`), so arms and gun close to the eye are not cut open; `.frames` sound events play on their
  frame; replacement models declare their emitter frames; cross-fades between states (`blend` lines). See [Animation](animation.md).

## 2026-12-02

- **PBR materials**: normal maps and metallic-roughness, opt in per material with `shading = pbr`. See [Models](models.md#pbr).
- **Sound sets**: variations, layers, pitch and volume ranges, distance fades, and sound events in `.frames`. See
  [Audio](audio.md#sound-sets).
- **Audio**: CD music from `music/NN.ogg` or `music/TrackNN.ogg`; stereo, 24-bit, float and 48 kHz WAV; `.ogg` beside `.wav`. See
  [Audio](audio.md).
- **glTF conformance**: material factors, double-sided, samplers, emissive, texture transform, shape-key animation, every mesh node, `.gltf`
  with external files, and glTF-only models with `gltf2mdx.py`. See [Models](models.md) and [New models](models.md#new-models).
- **kpvalidate**, the format validator, and the format version 1 freeze. See [The validator](validate.md).
- Fixes: a Tommy pickup stall, the loading screen's 2D state, the view flipping between commands with `cl_async`, a dedicated-server crash
  with a long base directory, 8-bit sound volume.

## 2026-12-01

- **Community-patch parity**: images of any size and non-power-of-two (`gl_maxtexsize` 4096), the `hires/` overlay, larger client limits,
  downloads of sounds, sky, skins and player extras over the stock protocol, asynchronous render and network (`cl_async`, `r_maxfps`), the patch's
  cvar names. See [Textures](textures.md), [Online play](online.md) and [Console variables](cvars.md).
- **Properties** (`.props`): one property model for models, textures and world surfaces; files named after what they describe
  (`X.mdx.props`, `X.tga.props`). See [Properties](props.md).
- **Effects**: one batcher for sprites, particles, beams and the muzzle flash, `effects.props`, soft effects. See [Effects](effects.md).
- **Animation layer**: view-weapon states, loops, blends and the `.frames` sidecar. See [Animation](animation.md).
- **World lighting** shader with per-pixel dynamic lights.
- Screenshots as PNG by default (JPEG with `screenshot_quality`), mouse buttons 4 and 5 and horizontal wheel. See [Screenshots](screenshots.md).
- This guide.

## Before 2026-12-01

The modern build itself (MSVC 2022, no community-patch DLL needed): glTF models and PNG / JPEG textures beside the originals, display
options, and the measurement tools used to prove each change against the 1999 picture.
