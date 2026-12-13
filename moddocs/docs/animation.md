# Animation (`.frames`)

The server sends model frame numbers at 10 Hz. The game DLL decides which frame plays, for example "draw is 0 to 3".
The renderer cannot change that. A `.frames` file tells the renderer **how to show** those frame numbers.

A `.frames` file sits beside the model: `models/x/y.frames` for `y.mdx`, `y.md2` or `y.glb`. It is plain text. It has two jobs:

1. For a **skeletal** `.glb`: map game frames to animation clips (`range` lines).
2. For **any** model: describe states, blends and layers (`state`, `blend`, `layer` lines).
3. For the **view weapon**: play [sounds at points of the animation](#sound-events) (`event`, `mute` lines).

A model with no `.frames` file behaves as in 1999. A `.frames` file that has no state, blend or layer lines changes nothing for original models.

## Syntax

- One item per line. `;` can also end an item.
- `#` starts a comment that runs to the end of the line.
- Words are separated by spaces or tabs. Keywords are not case sensitive.
- Names (states, layers, clips) are matched without regard to case.

A bad line rejects the **whole declaration** with one console line, `Mod_ForName: animation declaration for X rejected: X.frames line N: REASON`. The model then loads as if the new lines
were not there. (A skeletal `range` error rejects the replacement model itself.)

## Mapping game frames to clips { #skeletal-mapping }

The `range` lines are read for skeletal files and for morph-target files that use their `weights` animation ([Models: morph frames](models.md#morph-frames)).

For a skeletal replacement, a `range` line says which part of an animation clip a run of game frames plays:

```text
range FIRST COUNT CLIP START [END]
```

| Field | Meaning |
|---|---|
| `FIRST COUNT` | game frames `FIRST` to `FIRST + COUNT - 1` |
| `CLIP` | the animation's name in the glTF file (not case sensitive, up to 31 characters) |
| `START`, `END` | seconds inside the clip |

Frame `FIRST + i` plays the clip at `START + (END - START) * i / (COUNT - 1)`. If `END` is missing, or is `-`, it is
`START + (COUNT - 1) / 10`: the game's 10 Hz.

Rules:

- Ranges must not overlap. A frame in no range plays the first clip at time 0.
- Times beyond the clip are an error, as are a clip name the file does not have and frames beyond the original's frame count.
- The mapping is checked when the model loads. A problem rejects the replacement (`Mod_ForName: replacement for ... rejected`).
- The text may come from `X.frames` or, if there is no file, from the string property `extras.kingpin.frames` of the mesh node. Without either, frame *k* plays the first clip at *k* / 10 seconds.
- Between two game frames of the same range, the clip is sampled at the in-between time, along its own curve. A clip keyed at 30 or 60 Hz plays smoothly at any frame rate.
- When two neighbouring frames are in different ranges, or frames jump, the two poses are blended.

The **game DLL fixes the frame numbers**. The renderer does not check them. For a weapon they come from
`Weapon_Generic (ent, activate_last, fire_last, idle_last, deactivate_last, ...)`: draw is `0..a`, fire `a+1..f`,
idle `f+1..i`, putaway `i+1..d`.

| Weapon | Call | Ranges |
|---|---|---|
| Tommy gun | `(3, 29, 40, 46)` | draw 0-3, fire 4-5, reload 6-29, idle 30-40, putaway 41-46 |
| Shotgun | `(5, 32, 40, 45)` | draw 0-5, fire, cock and reload cycle 6-32 (the code jumps back to frame 17 for the reload loop), idle 33-40, putaway 41-45 |

### Example: a Tommy gun set

The gun and the two hands are three models, drawn together. They get the same frame numbers, so each needs the same
mapping. Write the table once and let the hands use it:

```text
# models/weapons/v_tomgun/tomgun.frames
range 0  4  draw    0 0.3
range 4  2  fire    0 0.1
range 6  24 reload  0 2.3
range 30 11 idle    0 1.0
range 41 6  putaway 0 0.5

state draw    0  4
state fire    4  2  loop free 0.2
state reload  6  24
state idle    30 11 loop
state putaway 41 6
```

```text
# lhand.frames and rhand.frames: the same table, written once
use tomgun.frames
```

For a skeletal hand, add its own `range` lines too. A used file's `range` lines are **not** taken, only its state, blend and layer lines.

Tips: a fire frame is 0.1 s of game time. Key the last pose of a looping clip equal to its first. Idle goes from game frame 40 back
to 30, which is a jump in frame numbers, so the engine blends two poses.

## States

```text
state NAME FIRST COUNT [loop] [free SECONDS]
states auto [loop]
```

A **state** names a run of frames, so that blends and layers can refer to it.

- States must not overlap and must fit the original's frame count. State names cannot hold a comma, and `*` is reserved.
- `loop`: the step from the last frame to the first counts as an ordinary neighbour step. For a skeletal model, a loop
  state must lie inside one `range`, and the clip must run one more frame step past the last frame and end on its first pose. The loader checks the length.
  (An idle of 11 frames therefore needs a clip 1.1 s long.)
- `free SECONDS`: while the game stays in the state, the pose runs on its own clock, forwards, with that period. For
  a skeletal fire clip, `free 0.1` plays the clip once per shot, forwards every time.
- `states auto [loop]`: makes one state per run of frames whose stored frame names agree once trailing digits are removed
  (`stand01`, `stand02` become `stand`). Explicit `state` lines written before it win. It needs frame names, which only
  **original** MD2 and MDX models have. For a replacement it is an error.

!!! warning "`free` on a vertex model"
    On an MDX or morph model, `free` turns the fire frames' back-and-forth blend into a sawtooth. Use it for skeletal clips.

Limits: 128 states, 128 blend lines, 16 layers.

## Blends

```text
blend FROM TO SECONDS [linear|smooth]
blendmode local|linear
```

`FROM` and `TO` are state names or `*` for any. When the game moves from one state to another, the renderer cross-fades
for `SECONDS` (0 to 10). The most specific line wins; between equal lines, the later one. The default is **0.1 s, linear**,
which is the 1999 behaviour.

```text
blend * * 0.2 smooth
blend idle fire 0.05
blend fire idle 0.25 smooth
```

`blendmode` is for skeletal models. `local` (the default) blends in joint space. `linear` blends the finished matrices. A set that mixes
skeletal parts with MDX parts should say `blendmode linear`.

A blend line applies when the game **jumps** between states (idle to fire, fire to idle, anything to reload). A step from a state's last
frame to the next state's first frame (the Tommy gun's reload 29 to idle 30) is not a jump: the animation runs on without a fade, so key the
two poses to meet. `blend` lines in a file that the hands `use` apply to the hands as well (one table for the whole gun).

The renderer holds up to 3 frame streams for a vertex model and 4 poses for a skeletal one. When transitions chain faster than the
fades, the lightest pose is dropped.

## Layers (rigid offsets)

A layer adds a small rigid movement of the whole model on top of the animation: the gun settling back, a judder per shot.

```text
layer NAME rigid [offset X Y Z] [angles PITCH YAW ROLL] CONTROL
CONTROL = hold STATE[,STATE..] [in S] [out S] [linear|smooth]
        | shot TRIGGER [in S] [out S] [jitter J] [max N] [while STATE[,STATE..]] [linear|smooth]
TRIGGER = enter STATE | frame N [N ...]
```

| Part | Meaning and limits |
|---|---|
| `offset X Y Z` | game units: +X forward, +Y left, +Z up. Each at most 64 in size. |
| `angles P Y R` | degrees, each at most 45. Positive pitch is nose down. |
| `hold` | the layer eases to full while the current state is in the list, and back out when it leaves. `in`/`out` default 0.1 s. |
| `shot` | every trigger starts a short instance. `in` default 0.02 s, `out` 0.1 s. |
| `jitter J` | random variation of each instance, 0 to 1, seeded from the server frame so it is repeatable |
| `max N` | instances alive at once, 1 to 8 (default 4) |
| `while` | only trigger while the state is in the list |
| `enter STATE` | trigger when the state is entered |
| `frame N ...` | trigger when the frame becomes one of up to 8 numbers |

Rigid layers are visual only. They do not move hit boxes, the light sample point, or `r_lightlevel`. The muzzle flash follows the moved model.
View-weapon parts all get identical offsets, so they cannot drift apart. The flamethrower is excluded for now.

```text
layer settle rigid offset -1 0 0                          hold fire in 0.08 out 0.30 smooth
layer judder rigid offset -0.12 0 0.03 angles -0.35 0 0   shot frame 4 5 in 0.015 out 0.085 jitter 0.35 while fire
```

!!! failure "Not supported yet"
    - `layer NAME add CLIP ...` (additive clips on skeletal models): rejected with "not supported in this build".
    - The `muzzleflash` trigger: rejected the same way.
    - The `kp_anim_export.py` helper that would write a `.frames` file from custom properties in Blender. Write the file by hand.
    - Procedural sway or bob layers: decided against.

!!! note "Timedemo shows `settle`, not `judder`"
    In a `timedemo`, each frame is drawn at the end of its 0.1 s interval, so a kick shorter than 0.1 s has already finished.
    Normal play shows it.

!!! info "Online compatibility"
    `.frames` files are client-side. The server still sends the same frame numbers. A lost packet gives the layer one catch-up
    kick, so the rhythm may be one beat short.

## Skinned replacement: the Blender recipe { #skeletal-recipe }

1. Model in the game's axes. The mesh is in its bind pose, which does not have to be frame 0 of any clip. One armature,
   vertex groups named like the deform bones, an Armature modifier, at most 4 weights per vertex. Remove shape keys.
2. Make **one action per game frame range**. The names are free; they become the clip names. Any scene frame rate (30 or 60 is typical).
   Key every pose you want. **Every action starts at Blender frame 0**, because the exporter writes `time = frame / fps`.
3. If actions sit on NLA tracks, create the tracks after keying. Tracks evaluated while keying overwrite the posed bones.
4. Export `.glb`: Selected Objects (the mesh and its armature), Skinning on, Animation on, mode **Actions**, **Always sample
   animations** on, step 1, Shape Keys off, +Y Up, Normals and UVs on. Turn on custom properties only if you use `extras.kingpin.frames`.
5. Write the `.frames` file. An action keyed from frame 0 to frame 60 at 30 fps is 2.0 s long. `END` is the time of the last frame of the range.
6. Put `y.glb` and `y.frames` beside the original `y.mdx`.
7. Check the console with `developer 1`.

For a gun and two hands, export three times with the same settings (one mesh and the armature each time).

**How near the eye.** A view weapon (gun and hands) is drawn with a near plane of its own, [`r_gunnear`](cvars.md) (default 1 unit, about 3 cm):
arms and parts may come that close to the eye without being cut open. The world keeps the 1999 near plane of 4 units, and the gun is never
hidden by a wall the player can reach.

## Skeletal limits and rejections { #skeletal-limits }

| Limit | Value |
|---|---|
| Joints | 255 |
| Influences per vertex | 4 (`JOINTS_1` is rejected) |
| Clips | 64. A file with more is **rejected**. |
| Vertices | 32768 |
| Animation keys | about 2 million |
| Joint palettes | 256 |

Joints per draw are limited by the GPU (128 on typical hardware). A mesh that needs more joints is split into runs at load; this is automatic.

Also required: every joint is a TRS node (a joint placed by a matrix is rejected); the skin has `inverseBindMatrices`; weights
are non-negative, and sum to 1 within 1 percent; a joint index is inside the skin; keyframe times increase and values are finite.
Animation channels of nodes that are not joints, and `weights` channels, are ignored. A joint without a channel keeps its rest value.
`LINEAR`, `STEP` and `CUBICSPLINE` samplers are implemented; only `LINEAR` (what Blender writes) is covered by tests.

## Sound events { #sound-events }

A `.frames` file can also play sounds at points of the animation: reload foley, a bolt, a holster. Events play for the **view weapon** (your own
gun) only, once per gun (not once per part), as your own sounds. Positions are on the game's frame line, the same numbers as `state` lines:

    # models/weapons/v_tomgun/tomgun.frames: reload foley (the Tommy gun's reload is frames 6 to 29)
    event frame 12 sound weapons/tommy/mag_out.wav
    event frame 20.5 sound weapons/tommy/mag_in.wav volume -3
    event clip reload 2.15 sound weapons/tommy/bolt.wav     # seconds in a glTF clip, converted through the `range` lines
    mute sound weapons/machinegun/machgcock.wav             # the server's own reload sound, replaced by the events

- `event frame POS sound NAME [volume DB]`: POS is a position on the frame line; decimals place it between two frames (20.5 is halfway from 20 to 21).
  It must lie inside the model's frames (0 to below the frame count).
- `event clip CLIP SECONDS sound NAME [volume DB]`: a time in a glTF animation clip. It is converted to a frame position at load through the `range`
  lines (only for a skeletal replacement; an original MD2 / MDX has no clips). A time that no `range` line maps is an error.
- NAME is an ordinary sound name below `sound/` (`.wav` or `.ogg`, it must exist), so it can have a [sound set](audio.md#sound-sets) of its own: variations
  and layers come for free. `volume` is -60 to +6 dB (default 0).
- `mute sound NAME`: while this model is your view weapon, the sound NAME **from your own player** is not played. Use it for the sounds the server
  sends itself (the Tommy gun's `machgcock.wav`, the pistol's `clip_out.wav` / `clip_in.wav`, the shotgun's `shotgload.wav`), so they do not play twice.
  Other players still hear the server's sound. A `mute` line needs at least one `event` in the same declaration (the events are what replaces the
  sound), so a sound can never go missing by itself. When you switch weapons, the mute goes with the model.
- A declaration with only `event` and `mute` lines leaves the pose exactly as in 1999 (no states needed).
- `event frame POS eject` and `event clip CLIP SECONDS eject` fire a **casing** from the view weapon's ejection port instead of a sound (see [Casings](casings.md)). They take no `sound` and no `volume`, count among the 64 events, and are rejected when the `X.eject` file beside the `X.frames` they are written in does not exist. A `mute` line still needs a *sound* event.
- Limits: 64 events, 8 mute lines. Every rule above is an error that rejects the declaration (one console line), like the other lines.

**When an event fires.** The server sends a new frame ten times a second. When the gun's frame advances from A to B, the events between A and B (A
excluded, B included) belong to that step, each at its place in it: an event at 20.5 on the step 20 to 21 belongs 50 ms after the step starts, when the
picture is halfway there. Holding a frame or stepping backwards fires nothing; a loop fires at its wrap; a jump to frame F fires only events in (F - 1, F]
of F's state (a cancelled reload does not clunk); a `free` state fires on its own clock; lost packets: an event more than 100 ms in the past is dropped,
the rest play.

**On time.** The mixer works ahead of the speakers by `s_mixahead` (0.2 s by default, 0.1 to 0.12 in many configs), so a sound started at the moment
it is asked for is heard that much later. For your own gun the engine knows what comes next, so it starts each event that much **early**, and its
first sample is heard when its frame is on screen (measured: exact to the sample in a capture, against 0.2 s late before; see the design log, 24.2):

- once the animation is seen moving forwards inside a declared `state`, the rest of that state is known: its events are started early, up to the
  state's last frame (a loop state: round and round);
- in a `free` state, its own clock is known while the state lasts;
- the first step of a state (a jump into it), frames outside any `state`, and an event after a state's last frame (between 29 and 30 for the Tommy
  gun's reload) cannot be known early: those play as soon as they are seen, up to `s_mixahead` late. **Declare `state` lines** for the frames your
  events are on.
- `eject` events ([casings](casings.md)) are pictures, not sounds: they are never started early. The frame that fires one arrives before its
  pose is shown, so the casing leaves the port on the shot's own frame.

If the game does something else than the animation promised (a hold on a pause frame, a jump to another state, a weapon switch, a cancelled reload),
the events started early that have not begun to sound are taken back. One whose frame was due within `s_mixahead` of that change has already begun and
plays: keep events that must not sound on an interrupted animation more than `s_mixahead` after the points where it can be interrupted. Events
stay exact to the sample relative to each other. The server's own sounds (shots, the stock reload) are not changed: they are still heard
`s_mixahead` after their frame, so an event now sounds that much before a server sound of the same frame.

## Format version 1 { #format-version-1 }

The `.frames` format is **frozen** at version 1. A new keyword needs its documentation and its validator coverage first.

| Keyword | Form |
|---|---|
| `range` | `range FIRST COUNT CLIP START [END]` (skeletal replacements) |
| `use` | `use FILE` (include another declaration) |
| `state` | `state NAME FIRST COUNT [loop] [free SECONDS]` |
| `states` | `states auto [loop]` |
| `blend` | `blend FROM TO SECONDS [linear\|smooth]` |
| `blendmode` | `blendmode local\|linear` |
| `layer` | `layer NAME rigid [offset X Y Z] [angles P Y R] hold STATE[,STATE..] [in S] [out S] [linear\|smooth]`, or `... shot enter STATE\|frame N [N ...] [in S] [out S] [jitter J] [max N] [while STATE[,STATE..]] [linear\|smooth]` |
| `event` | `event frame POS sound NAME [volume DB]`, `event clip CLIP SECONDS sound NAME [volume DB]` ([sound events](#sound-events)); `event frame POS eject`, `event clip CLIP SECONDS eject` ([casings](casings.md)) |
| `mute` | `mute sound NAME` |
| Removed | `skin` (an error naming `skin = ...` in the model's `.props`) |

One error rejects the whole declaration. The file may start with a UTF-8 byte order mark. Limits: 128 states, 128 blend lines, 16 layers, 64 events, 8 mute lines, 64 KB.
