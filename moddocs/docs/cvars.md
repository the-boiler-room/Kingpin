# Console variables

Names shared with the community patch use the **patch's** name. "Archived" means saved to `config.cfg`. An archived value in your
`config.cfg` overrides a changed default.

## Display and interface

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `vid_size` | empty | yes | `"WxH"`: a custom resolution. When valid it overrides `gl_mode`. |
| `vid_nativefs` | 0 | yes | fullscreen: use the desktop resolution. Windowed: a resizable window. |
| `vid_borderless` | 1 | yes | with `vid_fullscreen 1`: a borderless desktop-sized window, so alt-tab works. `0` restores exclusive fullscreen. No effect windowed. |
| `gl_swapinterval` | 1 | yes | vertical sync |
| `gl_anisotropy` | 1 | yes | 0 or 1 = off, 2 to 16 anisotropic filtering |
| `gl_multisample` | 0 | yes | 0 or 1 = off, 2 to 8 MSAA. Needs `vid_restart`. |
| `hudsize` | 0 | yes | HUD scale. 0 = automatic, 1 = original size, otherwise that factor. |
| `menusize` | 0 | yes | the same for the menus |
| `con_scale` | 0 | yes | the same for the console |
| `showfps` | 0 | yes | 1 shows frames per second and the longest frame of the last second |
| `cl_adjustfov` | 1 | yes | wide screens widen the horizontal angle (Hor+). `fov` is the 4:3 angle. Menu label "fov scaling". |
| `fov` | 75 | yes | the horizontal angle of a 4:3 screen (1 to 160; the game library clamps it). With `cl_adjustfov 1` at 16:9 that is 91 x 60 degrees. 75 since 2026-12-05 (1999: 90): at 90 the picture is minified about 2.7x against the angle a monitor fills. **An existing `config.cfg` keeps its archived value** (usually `fov 90`): set `fov 75` once. The game still forces 90 with the deathmatch flag "fixed FOV", at the intermission and after a single player cut scene, until `fov` is set again |
| `cl_gunanyfov` | 1 | yes | the view weapon keeps its own projection (`cl_gunfov`) at any `fov`. 0 draws it with the world's projection and hides it above `fov` 90, as in 1999 |
| `cl_gunfov` | 90 | yes | the view weapon's own field of view (4:3 basis, like `fov`). The weapon looks the same at any `fov`; 90 is the projection the weapons were made for. 1 to 179; any other value is refused with a console line |
| `cl_demofov` | 0 | yes | demo playback: 0 = the fov the demo was recorded with; 1 to 179 = play demos at this fov. A zoom in the demo keeps its ratio (computed in tangent space). Live play is not affected. Any other value is refused with a console line |
| `cl_demofov_base` | 90 | no | the recording player's own `fov`, which `cl_demofov` replaces (1 to 179) |
| `r_gunnear` | 1 | yes | the view weapon's near plane in units (0.1 to 4): arms and parts of a first-person model nearer than this to the eye are cut. 4 is the 1999 value; the world keeps 4. Any other value is refused with a console line |

## Textures and files

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `r_hires` | 1 | yes | use the `hires/` overlay for images and models. `vid_restart`. |
| `r_gltf` | 1 | no | 0 ignores `.glb` replacement models. Read when a model loads. |
| `r_pbr` | 1 | yes | 0 draws [PBR materials](models.md#pbr) with the 1999 shading, as if the files had no `shading = pbr` (their normal and occlusion maps are not loaded). Read when a model loads. |
| `gl_maxtexsize` | 4096 | yes | limit for original-format images. See [Textures](textures.md#sizes). |
| `gl_pow2` | 0 | yes | 1 rescales to powers of two, as in 1999. `vid_restart`. |
| `cfg_version` | 0 to 1 | yes | records the one-time `gl_maxtexsize` check |
| `intensity` | 2 | no | the intensity table's factor (1999 cvar). See [colour handling](textures.md#colour). |
| `gl_picmip` | 0 | no | 1999: shrinks mipmapped images |
| `gl_round_down` | 1 | no | 1999: round non-power-of-two sizes down (when rescaling) |

## Bloom and the post-frame pipeline { #bloom }

The glow round bright lights: lamp bulbs, glints on water and metal, muzzle flashes. It adds light only where something is bright; the dark parts of the
picture keep their exact bytes. The HUD and console are never bloomed. Each value is checked: a bad one is refused with a console line and the last good
value is kept. Background and the overlay key: [Map overlays, Bloom](environment.md#bloom).

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `r_bloom` | 1 | yes | 0 = off. 1 = on the maps whose [overlay asks for it](environment.md#bloom), with the overlay's values (no other map changes). 2 = on every map, with the `r_bloom_*` values below: the switch for tuning a look (then write the numbers into the overlay) or a player's own preference |
| `r_bloom_strength` | 1 | yes | 0 to 4: how much of the bright light is spread as glow |
| `r_bloom_threshold` | 0.65 | yes | 0 to 1: the screen value (largest of red, green, blue) above which a pixel feeds the glow. Below `threshold - 0.05` nothing contributes. On pv_h 0.65 catches the bulbs, the water glints and the gun's highlights, not the hose (under 0.6) or the walls |
| `r_bloom_radius` | 4 | yes | 0.5 to 25: how far the glow reaches, in % of the view's height (the same at any resolution). A wider glow is fainter at the same strength |
| `r_bloom_emissive` | 1 | yes | 0 to 16: the glow of an overlay's emissive surfaces (bulbs), per unit of their emission (`emissiveFactor` x `KHR_materials_emissive_strength`). A bulb seen through fog is darker on screen than the threshold, so its glow comes from its emission, not from its pixels |
| `r_post` | 1 | no | development: 0 = never use the post pipeline (no bloom); 1 = when an effect needs it; 2 = always (with no effect the picture must not change: the identity test) |
| `r_post_frame` | 0 | no | development: 0 = the view is drawn into the window as always and the glow is added on top (exact where there is no glow). 1 = the view is drawn into an offscreen frame and composited (the base of the later HDR frame; on NVIDIA it differs from the window by +-1 to 3 on edges and filtered textures, design 26.10) |
| `r_post_resolve` | 1 | no | development, with `r_post_frame 1` and multisampling: 1 = average the samples in linear light, as the driver's gamma-correct antialiasing does; 0 = as stored |

Cost at 4K (RTX 5070): about 32 MB for the copy of the view plus 22 MB for the glow levels, and a few tenths of a millisecond a frame. Without OpenGL 3.0
framebuffer objects the console says so once and the picture is drawn as before, without bloom.

## Rendering (1999 cvars that still matter)

`gl_specular` (1), `gl_test_specular` (0), `gl_reflections` (1), `gl_fog` (1), `r_painskins` (1),
`r_directional_lighting` (1), `gl_dynamic` (1), `gl_modulate` (1), `gl_shadows` (2). The world values derived from `gl_specular`,
`gl_test_specular` and `gl_reflections` follow them as in 1999.

## Audio

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `ogg_enable` | 1 | yes | play CD tracks from `music/TrackNN.ogg` or `music/NN.ogg`. 0 = the CD only. See [Audio](audio.md#music). |
| `ogg_volume` | 0.7 | yes | music volume, 0 to 1 (separate from `s_volume`) |
| `ogg_pausewithgame` | 0 | yes | 1 pauses the music while the game is paused |
| `s_khz` | 22 | yes | (1999) mixer rate: 11, 22, 44 or 48 (44 works now, 48 is new). Room echo only at 22. See [Audio](audio.md#mixer-rate). |
| `s_sets` | 1 | yes | read [sound sets](audio.md#sound-sets) (`sound/X.wav.props`). 0 = none (the 1999 sounds). Takes effect at the next map or `snd_restart`. |

Command `ogg play N | loop N | stop | pause | resume | info`; the 1999 `cd` command acts on the music too. Names as Yamagi Quake II.

## Network and frame rate

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `cl_async` | 1 | yes | render and network rates apart. 0 is the 1999 loop: one command per frame. |
| `r_maxfps` | 0 | yes | frame rate limit with `cl_async 1`. 0 = none (vertical sync still applies). |
| `cl_maxfps` | 90 | no | command rate. With `cl_async 0` it is also the frame rate. |
| `rate` | 25000 | yes | network rate. 1999 default was 4000. |
| `download_main` | 1 | yes | `maps/` downloads go to `main`, not to the mod directory |
| `sys_precisetiming` | 1 | yes | frame loop paced with the performance counter |
| `cl_serverlist` | `servers.txt` | no | file in the base directory whose servers (GameSpy query ports) the Join Server menu queries and lists (see [Online play](online.md#servers-txt)). Empty = off. |
| `max_download_rate` | 0 | yes | bytes per second the client may request while downloading, 0 = no limit of its own. Downloads are not limited by `rate`, `cl_maxfps` or vsync; they are paced in KB/s (see [Online play](online.md#fast-downloads)). |
| `download_pps` | 60 | yes | packets per second the client sends while downloading (10 to 250). Keep it under kpded2's `sv_maxpps`, which kicks clients above it. |
| `net_compress` | 1 | no | 1 = announce `cmp=1` to kpded2 servers: compressed packets and the 1366-byte, usually compressed download form (see [Online play](online.md#kpded2)). 0 = the 1999 forms. |
| `cl_master` | `master.kingpin.info` | yes | master server (`host` or `host:port`, port 28900) the Join Server menu asks for the live list, which is saved to `servers.txt` (see [Online play](online.md#master)). Empty = none. |

## Screenshots and input

| Cvar | Default | Archived | Meaning |
|---|---|---|---|
| `screenshot_quality` | 0 | yes | 0 = lossless; 1 to 100 = JPEG at that quality |
| `screenshot_format` | `png` | yes | the lossless format: `png` or `tga` |
| `screenshot_name` | 0 | yes | 1 = use the map's name instead of `kingpin` in file names |
| `m_interpolate` | 1 | no | averages float mouse deltas; every raw mouse count is kept |

Keys `MOUSE4`, `MOUSE5`, `MWHEEL_L` and `MWHEEL_R` can be bound.

## Renamed cvars

| Old | New |
|---|---|
| `cl_showfps` | `showfps` |
| `fov_auto` | `cl_adjustfov` |

There are **no aliases**. A config line that sets an old name creates an unused plain cvar, and the new name keeps its default.

## Development cvars and commands

These are for people debugging the engine. They are not archived, and they may change.

| Name | Meaning |
|---|---|
| `developer` | 1 prints the replacement and rank messages |
| `timescale` | game speed: 0.05 plays a demo or the game at a twentieth of real time (slow-motion capture), 2 at double speed. Exact at any frame rate (since 2026-12-05: before, the fraction of a millisecond was dropped every frame, so at 120 fps anything below 0.12 ran at 0.12 and 0.3 ran at 0.24). The game clock counts whole milliseconds, so the frame rate is at most 1000 x `timescale` (50 frames a second at 0.05: a frame that would advance the game by less than a millisecond is not drawn); below 0.01 the game runs at 0.01. Connecting and loading are slowed too. A cheat on a multiplayer server (reset to 1) |
| `r_sfx_gametime` | sprite age from game time (deterministic timedemo shots) |
| `r_profile`, `r_profreport` | per-stage profile of the renderer |
| `r_framecap N`, `r_framecap_pics`, `r_framecap_gap`, `r_framecap_from` | the next N frames (at most 32) as shown, copied on the GPU without slowing the game, then written to `framecap/RUN/` with a log of frame times, view and changed pixels; `r_framecap_pics -1` logs up to 20000 frames without pictures; `r_framecap_from T` starts at the game time T (seconds) |
| `r_frametrace`, `cl_lagtrace`, `r_lagdump`, `cl_lagdump` | frame trace files |
| `cl_animdebug`, `cl_animlog`, `r_animdebug`, `cl_animstats` | animation tracker logs and counters |
| `cl_casings` | 1 (archived): read `X.eject` files and eject casings; 0 = none, takes effect at the next map. See [Casings](casings.md) |
| `cl_casingmax` | 64 (archived): upper limit on live casings, 1 to 64, on top of each file's `max` |
| `cl_casinghandoff` | 250 (archived): milliseconds over which a casing goes from the gun's projection (`cl_gunfov`) to the world's (`fov`); 0 = world-true from the ejection (before 2026-12-05). See [Casings](casings.md) |
| `cl_casingseed`, `cl_casingdebug`, `cl_casinglog`, `cl_casingeject [N]`, `cl_casinglist` | development: a fixed seed for the generator; one console line per ejection and impact; the same lines into a file; N ejections now; the loaded ejectors with their values and counters |
| `r_dripstats` | 1: one console line per frame with the [drip emitters](environment.md#drips) drawn, culled and over the cap; 2: also each emitter's lit colour |
| `r_overlay_relief` | 1 (default): map overlay materials with a normal map draw their [relief](environment.md#relief); 0: they draw without it (the lightmap alone), to compare. Takes effect at once |
| `r_overlay_reliefmax` | 2048 (default): the largest side, in texels, of an overlay relief normal map's upload (16 to 4096); a larger map is halved at load (memory of the 32-bit engine). Read when the map loads |
| `r_overlay_detail` | 1 (default): map overlay materials with a detail map draw their [detail](environment.md#detail); 0: they draw without it (their relief stays), to compare. Takes effect at once |
| `r_testdl`, `r_testdl2`, `r_testlp` | scripted dynamic light and lightpaint |
| `r_fxdigest`, `r_fxdigest_range`, `r_fxtest` | effect digest and test tiles |
| `r_modeldigest`, `r_modeltest` | a digest of every model, and model draw tests |
| `in_statsframes`, `in_stats` | raw mouse statistics |
| `gl_selftest` | self test of the GL layer |
| `s_setlist` | the loaded [sound sets](audio.md#sound-sets): layers, files, memory, triggers |
| `s_setplay NAME [own\|other] [DISTANCE] [indoor\|outdoor]` | audition a set without a firefight: `own` as your own sound, `other` DISTANCE units (default 200) in front of you |
| `s_setenv` | [sound sets](audio.md#sound-sets): -1 (default) classifies indoor / outdoor; 0 forces indoor, 1 outdoor (for testing a set's `environment` layers) |
| `s_capture` | `s_capture FILE` writes the mixer's output to `FILE` (a WAV file in the game directory) and the sounds started to `FILE.log`; the mixer clock then follows the frame time, so a timedemo with `fixedtime` gives the same file on every run. `""` closes it. `tools/bench/capture.py` compares two captures. While your gun's `.frames` has events, the log also gets `event`, `evcancel`, `evanchor` lines and one `frame` line per frame (`cl.time`, `soundtime`), from which an event's timing can be measured. |
