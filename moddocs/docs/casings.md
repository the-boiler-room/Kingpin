# Casings (.eject)

A weapon can throw a spent casing out of its ejection port on every shot, each one a little different. The direction, the speed and the spin of every casing are
drawn from **normal distributions** (a mean and a standard deviation per number), then simple physics takes over: gravity, bouncing off the world with a
restitution and a friction, coming to rest. Each impact can play a **sound** chosen by the surface it hits and made louder or softer by how hard it hit.

Casings are **client-only**: nothing is sent over the network, the game library is not involved, and a casing is seen by the player whose weapon threw it
(the own first-person view). Without an `.eject` file nothing changes.

## The two parts

**When** is animation: an `eject` event in the weapon's [`.frames`](animation.md#sound-events) file, at a position of the fire animation.

    # models/weapons/v_tomgun/tomgun.frames
    event frame 4.17 eject
    event frame 5.17 eject

**What** is a block of numbers in `X.eject`, beside the `X.frames` (same name, `.eject` instead of `.frames`; looked up like `.frames`). The `eject` events of a
`.frames` file need the `X.eject` beside *the file they are written in*: the hands, which `use tomgun.frames`, take `tomgun.eject`. A declaration whose `X.eject`
does not exist is rejected.

An `eject` event fires when the frame it belongs to arrives from the server, which is before that frame is on screen: the casing appears on the
frame its position names (4.17: just after the shot's pose). Unlike sound events it is not started early, and a casing once fired is not taken back
(a weapon switch before it leaves only drops it when no view weapon is drawn at that moment).

## The file (format version 1)

`key = value` lines, `#` comments, keys case-insensitive with single spaces, at most 256 lines and 64 KB, an optional UTF-8 byte order mark. There are no blocks.
A pair `MEAN, SD` is a normal distribution clamped to `MEAN` plus or minus `3 SD`; one value means `SD = 0`. **Every default is a starting value, the author's to
tune.**

| key | values | default | meaning |
|---|---|---|---|
| `model` | PATH | required | the casing model: a name the engine loads (`.mdx`, `.md2`, `.glb`, `.gltf`); its +x is the long axis. It must exist |
| `port` | X, Y, Z each -64 to 64 | required | the ejection port in the weapon's model space (+x forward, +y left, +z up, in units) |
| `speed` | MEAN, SD; 0 to 2000 units/s | 160, 25 | launch speed. `MEAN - 3 SD` must be 0 or more, `MEAN + 3 SD` at most 2000 |
| `yaw` | MEAN -180 to 180, SD 0 to 60 degrees | -130, 12 | launch direction about the model's up axis, 0 = forward, positive = left (-130 = right and back) |
| `pitch` | MEAN -90 to 90, SD 0 to 30 degrees | 14, 8 | elevation of the launch direction, positive = up |
| `spin pitch`, `spin yaw`, `spin roll` | MEAN -20000 to 20000, SD 0 to 20000 degrees/s | 7200, 1500 / 0, 400 / 900, 600 | rates of the casing's angles: end over end, flat, about its long axis |
| `inherit` | 0 to 1 | 1 | how much of the player's velocity the casing starts with |
| `gravity scale` | 0 to 4 | 0.4 | times the game's gravity (800) |
| `restitution` | 0 to 0.95 | 0.45 | speed along the surface normal kept by a bounce |
| `friction` | 0 to 1 | 0.35 | speed along the surface lost by a bounce |
| `scatter` | 0 to 1 | 0.25 | a bounce adds a random velocity along the surface, normal with sd `scatter` times the incoming normal speed |
| `radius` | 0.1 to 4 units | 0.4 | half size of the box that is traced |
| `life` | 0.5 to 60 s | 8 | from the ejection to the removal |
| `fade` | 0 to `life` s | 1 | the last seconds, drawn with falling alpha |
| `max` | 1 to 64 | 32 | live casings of this weapon; a new one removes the oldest |
| `sound` | NAME | none | the impact sound (a name below `sound/`; it may have a [sound set](audio.md)). Without any `sound` key the casings are silent |
| `sound concrete`, `wood`, `metal`, `tile`, `gravel`, `fabric`, `snow`, `water` | NAME | the `sound` key's | the sound on a surface with that material flag (`metal` is `SURF_METAL` and `SURF_METAL_L`), first match in the footstep order of the game |
| `sound speed` | MIN, FULL; 0 to 2000, MIN below FULL | 25, 200 | incoming normal speed: below MIN no sound; gain = speed / FULL, at most 1 |
| `sound volume` | -60 to 6 dB | 0 | on top of that |
| `sound bounces` | 1 to 16 | 4 | only a casing's first N audible impacts make a sound |
| `hide model` | PATH | none | while this weapon is the view weapon, packet entities with this model are not drawn (the game's own single-player shell) |

Errors, one console line each (`FILE line N: REASON`), then `FILE rejected: N error(s), none of the file is applied`, and the weapon behaves as without the
file: an unknown key, a wrong number of values, a number out of range (nothing is clamped), `MEAN - 3 SD` or `MEAN + 3 SD` out of range for `speed`, `fade`
above `life`, `MIN` not below `FULL`, a missing `model` or `port`, a name that breaks the path rules, a model or sound that does not exist, a block line.
A `.glb` that the model loader refuses is an error the game stops on when the map loads (as for every model): run `kpvalidate` first.

## Worked example (the Tommy gun)

    # models/weapons/v_tomgun/tomgun.eject
    model = models/weapons/shell_tommy/casing45.glb
    port = 9.0, -9.0, -2.75
    speed = 160, 25
    sound = weapons/tommy/casing_concrete.wav
    sound wood = weapons/tommy/casing_wood.wav
    hide model = models/weapons/shell_md2/tris.md2

The port is where the gun is **drawn** when it fires: measure it on the posed model (the fire clip, with the placement the export
really has; a rig that moves the whole weapon, such as a view anchor, moves the port with it), at the middle of the opening and just outside the
receiver's face. A hand-keyed casing is not always a good marker: the Tommy's keyed casings first show forward of the port.

## Sounds

An impact plays the named sound from where it landed (positional, so it pans), at the gain above. One name per surface; each file is **one impact** (its onset
at sample 0, mono, at its loudest: the engine only turns it down). A name may have a sound set (`X.wav.props`) for variation, pitch and volume jitter and the
voice limit; give it `channel = free` and no `listener = own`. The landing time and the bounce rhythm come from the physics.

## Limits

The port does not follow the small motion of the gun during the fire animation; the casing is a world object (lit like one, not drawn over the gun); water,
slopes and casings hitting each other are not modelled; only your own view throws casings; the game's own shell (single player) is hidden only with `hide model`.

**Field of view.** The gun is drawn with its own field of view (`cl_gunfov`, 90) and the world with yours (`fov`, 75 by default). A casing therefore
starts in the gun's picture and ends in the world's: for its first `cl_casinghandoff` milliseconds (250) it is drawn as the gun's projection would draw
it (the size and the path you see at `fov` 90, so it looks like part of the gun when it leaves the port), then it blends smoothly into the world object
it is (true size, where it lands). With `fov` equal to `cl_gunfov` nothing changes. Tune the port, speed and angles at any `fov`: what you see near
the gun is the same.

## Console

`cl_casings` (0 turns casings off, effective at the next map), `cl_casingmax`, `cl_casinghandoff` (milliseconds from the gun's picture to the world's, 250;
0 = drawn as a world object from the start), `cl_casinglist` (the loaded files with their values), and for development
`cl_casingeject [N]`, `cl_casingdebug`, `cl_casinglog`, `cl_casingseed` (see [Console variables](cvars.md)).
