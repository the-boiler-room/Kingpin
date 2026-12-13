# Audio

The modern build plays music from Ogg Vorbis files instead of the CD, and sound effects in stereo, at any sample rate, from 24-bit, float and Ogg Vorbis files. Everything here is client-only: nothing changes on the network, so 1999 servers,
1999 clients and community servers are unaffected. Without your files the game sounds exactly as in 1999.

## Music { #music }

A map (or the server) asks for **CD track N**. The game plays the first of these that exists:

| Step | File | Condition |
|---|---|---|
| 1 | `music/TrackNN.ogg` | `ogg_enable 1` (the default) |
| 2 | `music/NN.ogg` | `ogg_enable 1` |
| 3 | the CD in the drive | as in 1999 |

- `NN` is the track number with two digits: track 2 is `music/Track02.ogg` or `music/02.ogg`. Both names are common in Quake II ports; use either.
  Letter case does not matter.
- `music/` is a folder of a game directory, beside `maps/` and `sound/`: `main/music/` for everyone, `mymod/music/` for a mod. A file inside a `.pak`
  counts too.
- **Rank:** a file in a higher-priority game directory wins, whatever its name. A mod's `music/05.ogg` beats `main/music/Track05.ogg`. In the same game
  directory `TrackNN.ogg` wins.
- **Track 0** means no music, as with the CD.
- **Missing track:** when you have some music installed but not the track the map asks for, the console says
  `music: no music/Track06.ogg or music/06.ogg for CD track 6` once, and the game goes on to the CD (which usually plays nothing). With no `.ogg` in
  any `music/` folder the game stays silent about it, as in 1999.
- **Looping** follows the CD rules: a looping track plays `cd_loopcount` times (4), then `cd_looptrack` (6) loops for ever. The loop is gapless.
- A map change stops the music, as it stopped the CD; the next map starts its own track from the beginning.

### Files { #music-files }

| Property | Accepted |
|---|---|
| Format | Ogg Vorbis (`.ogg`). Not Opus, FLAC, MP3 or WAV. |
| Channels | mono or stereo |
| Sample rate | any from 1 kHz to 192 kHz. The game resamples to its mixer rate with a band-limited filter; 44.1 kHz is a good choice. |
| Length | up to 64 million sample frames (25 minutes at 44.1 kHz) |
| Stream | one logical stream: not chained, not multiplexed; every page complete and with a correct checksum |

A file that breaks a rule is **rejected when the track starts**, with one console line that names the file and the problem, for example
`music/Track02.ogg: rejected: truncated: page 3 is incomplete (1953 of 4227 bytes)`. Then the game goes on to the next step (the CD).
Check your files with the [validator](validate.md) before you ship them.

### Console { #music-console }

| Name | Default | Archived | Meaning |
|---|---|---|---|
| `ogg_enable` | 1 | yes | 0: never play `.ogg` music (the CD only, as in 1999). Switching it back to 1 starts the requested track again. |
| `ogg_volume` | 0.7 | yes | music volume, 0 to 1. Separate from `s_volume` (sound effects), as the CD's volume was. |
| `ogg_pausewithgame` | 0 | yes | 1: the music pauses while the game is paused |
| `cd_loopcount` | 4 | no | (1999) how many times a looping track plays before `cd_looptrack` |
| `cd_looptrack` | 6 | no | (1999) the track that loops after that |

The names are the ones Yamagi Quake II uses, so players who know that port find them.

Commands: `ogg play N` (once), `ogg loop N`, `ogg stop`, `ogg pause`, `ogg resume`, `ogg info`. The 1999 `cd` command does the same when the track has a
file or music is playing: `cd play 2`, `cd loop 2`, `cd stop`, `cd pause`, `cd resume`, `cd info`. `cd` exists only when a CD drive was found;
`ogg` always exists.

## Sound effects { #sounds }

The game asks for a sound by its 1999 name, for example `sound/weapons/tommygun/fire.wav`. It plays the first of these that exists:

| Step | File | Condition |
|---|---|---|
| 1 | `sound/weapons/tommygun/fire.ogg` | beside the original, from the same or a higher-ranked game directory |
| 2 | `sound/weapons/tommygun/fire.wav` | the original, or your WAV at the original's name |

- The sound keeps its `.wav` name everywhere (servers, demos, downloads): only your client plays the `.ogg`. Other players hear their own files.
- The [rank rule](lookup.md#the-game-directory-rank-rule) of images applies: a mod's own `fire.wav` beats `main/sound/.../fire.ogg`.
- A refused `.ogg` falls back to the `.wav`, with one console line.
- An `.ogg` has no loop point of its own. A replacement takes the original's loop point (converted by time). Entity loop sounds (machines, fires) loop
  the whole sound anyway.
- There is no `hires/sound/`: the community patch's `hires/` convention has no sounds, so files go beside the original.
- A sound asked for by an `.ogg` name directly (`play x.ogg`, or a mod's game code) is played as it is.

### Files { #sound-files }

| Property | Accepted |
|---|---|
| Formats | WAV: PCM 8, 16, 24 or 32 bit, IEEE float 32 bit, also as `WAVE_FORMAT_EXTENSIBLE`. Ogg Vorbis. Not ADPCM, mu-law, A-law, MP3 inside WAV. |
| Channels | mono or stereo |
| Sample rate | 1 kHz to 192 kHz |
| Loop | the WAV `cue` chunk's first point (as in 1999); a `LIST` "mark" length ends the sound there (Cool Edit's layout, as in 1999) |
| Length | up to 64 million sample frames |

**How each file is played**

| File | Played |
|---|---|
| mono, 8 or 16 bit PCM, up to 44.1 kHz | exactly as in 1999 (this is every stock sound). The 1999 mixer resamples by picking samples: deliver these at 22050 Hz. |
| anything else: stereo, 24 / 32 bit, float, above 44.1 kHz (48 kHz), Ogg Vorbis | decoded and resampled to the mixer rate with a band-limited filter, kept as 16 bit |

!!! note "Stereo sounds"
    A stereo sound plays in stereo when it is **your own** sound (your weapon, your footsteps, menu and HUD sounds) or has no distance attenuation.
    Every **positional** sound (another player, a door, a machine) is mixed down to mono first and placed in the world like any other sound.
    With `developer 1` and `verbose 1` the console says so when a stereo sound loads.

A file that breaks a rule is **refused when it loads**, with one console line that names the file and the problem, for example
`sound/weapons/x.wav: rejected: truncated: the data chunk says 4410 bytes, only 162 follow`. A refused `.ogg` replacement falls back to the original;
a refused `.wav` stays silent (as a missing one). The line appears once, not every time the sound would play.

### Mixer rate { #mixer-rate }

The mixer runs at **22050 Hz** by default (`s_khz 22`), as in 1999: stock sounds are 22050 Hz, and Kingpin's room echo works only at that rate. Your
48 kHz or Ogg files are resampled to it properly. For the full frequency range set `s_khz 44` or `s_khz 48` and `snd_restart`; the room echo is then off
(as it was in 1999 at any rate but 22). In 1999 `s_khz 44` gave 11 kHz by mistake; that is fixed.

| Name | Default | Archived | Meaning |
|---|---|---|---|
| `s_khz` | 22 | yes | (1999) mixer rate: 11, 22, 44 or 48 (48 is new; 44 works now). `snd_restart`. |
| `s_volume` | 0.7 | yes | (1999) sound effect volume |
| `s_loadas8bit` | 0 | yes | (1999) keeps 1999-format sounds as 8 bit; files on the new path stay 16 bit |

The impact sounds of [casings](casings.md) are ordinary sound names (and may have sound sets): `sound`, `sound wood` and so on in an `X.eject`.

## Sound sets { #sound-sets }

A **set** turns one 1999 sound into several files: variations that change from shot to shot, and layers that play together. It is a text file
beside the sound it describes, named after the sound's full name plus `.props`:

    sound/weapons/machinegun/machgf1b.wav          the 1999 sound (servers, demos and 1999 clients know only this name)
    sound/weapons/machinegun/machgf1b.wav.props    its set

    # machgf1b.wav.props: five shots, never the same one twice in a row
    files = weapons/tommy/shot1.wav, weapons/tommy/shot2.wav, weapons/tommy/shot3.wav, weapons/tommy/shot4.wav, weapons/tommy/shot5.wav
    volume = -2, 0

- Only your client reads the set: the server still sends the 1999 sound, and other players hear their own files. Nothing changes online.
- The original must exist: it is what 1999 clients hear, and what plays when your set is rejected.
- The [rank rule](lookup.md#the-game-directory-rank-rule) applies: a `.props` in a lower-ranked game directory than the sound is ignored, with one line.
- File names in a set are ordinary sound names below `sound/`, written without `sound/`, ending in `.wav` or `.ogg`. They are found like any sound
  (an `X.ogg` beside an `X.wav` name plays instead). A file played as a layer never expands a set of its own.
- A set that breaks a rule is **rejected whole**: each error is printed once with its line, then `sound/x.wav.props rejected: N error(s), none of the file
  is applied`, and the original sound plays. Nothing is clamped or half applied.
- `s_sets 0` reads no set at all (an A / B switch); it takes effect at the next map or `snd_restart`.

### Groups: `use` { #sound-sets-use }

The 1999 client picks one of five names for each Tommy gun shot (`machgf1b.wav` to `machgf5b.wav`). A set on one of them would play one shot in five.
Give the other four one line each:

    # machgf2b.wav.props, machgf3b.wav.props, machgf4b.wav.props, machgf5b.wav.props
    use = weapons/machinegun/machgf1b.wav

Sounds joined by `use` share one set: one shuffle order. `use` must be the only line of its file, and the sound it names must hold a set itself (no chains).

### A worked example: the Tommy gun { #sound-sets-example }

A shot heard from your own gun is different from one heard down the street, and a gun fired outside rings on where a room swallows the tail. One set
says all of that. `tools/validate/mksndset.py OUTDIR --events` writes this example as a mod folder, with synthetic tones and clicks in place of
recordings (replace them with yours):

    # sound/weapons/machinegun/machgf1b.wav.props          (machgf2b..5b.wav.props: use = weapons/machinegun/machgf1b.wav)
    variation = shuffle

    # your own gun: a stereo body and a mechanism click, cut by the next shot as in 1999
    layer body:
    files = example/tommy/body1.wav, example/tommy/body2.wav, example/tommy/body3.wav, example/tommy/body4.wav, example/tommy/body5.wav
    listener = own
    volume = -1, 0
    pitch = -30, 30

    layer mech:
    files = example/tommy/mech1.wav, example/tommy/mech2.wav, example/tommy/mech3.wav, example/tommy/mech4.wav, example/tommy/mech5.wav
    listener = own
    volume = -8
    pick = own

    # someone else's gun: a close and a distant recording, crossfaded by distance (inside the 1999 range)
    layer near:
    files = example/tommy/near1.wav, ...        # five, as above
    listener = other
    fade out = 300, 900

    layer far:
    files = example/tommy/far1.wav, ...
    listener = other
    fade in = 300, 900

    # a tail that is not cut by the next shot: two voices per gun, released over 30 ms; one for rooms, one for the open
    layer tail_in:
    files = example/tommy/tail_in.wav
    channel = free
    voices = 2
    cut fade = 30
    environment = indoor
    volume = -6
    pick = own

    layer tail_out:
    files = example/tommy/tail_out.wav
    channel = free
    voices = 2
    cut fade = 30
    environment = outdoor
    volume = -4
    pick = own

- `body`, `mech`, `near` and `far` have five files each; `body`, `near` and `far` are `pick = together` (the default), so shot 3 of the body goes
  with shot 3 of the near and far versions. `mech` and the tails pick on their own.
- Your own stereo files stay stereo (`listener = own`); a file in a `listener = other` layer should be mono (it is mixed down, and the validator
  warns).
- Check it: `kpvalidate --report --game INSTALL OUTDIR` (errors, warnings and the loudness figures), and listen in the game with `s_setplay`
  (below) or on a map.

### Console { #sound-sets-console }

| Command | Meaning |
|---|---|
| `s_setlist` | the loaded sets: layers (listener, channel, environment), files, memory of the decoded files, how often each was triggered |
| `s_setplay NAME [own\|other] [DISTANCE] [indoor\|outdoor]` | plays a set without a firefight: `own` as your own sound; `other` DISTANCE units in front of you (default 200); `indoor` / `outdoor` forces the environment for that one play |
| `s_sets 0` / `1` | no sets / sets, from the next map or `snd_restart` |

A set's memory is its files decoded at the mixer rate: 16 bit, mono or stereo. Three layers of five 0.5 s mono files take about 340 KB at `s_khz 22` and
720 KB at `s_khz 48`: the files, plus about 16 KB for the set itself (`s_setlist` shows the figure). The client's own weapon sounds that have a set (the Tommy gun, the pistol, the shotgun ...) are
loaded with the map, not at the first shot.

### Limits { #sound-sets-limits }

- Entity loop sounds (machines, fires: the server's looping sounds) play their plain file; a set on one is reported once and not used.
- A set can never make a sound audible further away than in 1999 (see [Online](online.md#fairness)).
- Kingpin's room echo (`s_khz 22`, the player's own sounds under a ceiling) does not apply to set voices; give the set an `environment = indoor` tail
  instead.
- `pitch` is applied at mix time with a 4-point interpolation: fine for small jitter; bright material pitched far up or down shows images
  (about -27 dB for a 5 kHz tone at `s_khz 22`).
- 8-bit PCM files play in a set exactly as the same file plays without one (design log 21.2, corrected in 22.8).

### Keys { #sound-sets-keys }

Set keys (outside a block):

| Key | Values | Default | Meaning |
|---|---|---|---|
| `use` | a sound name | none | This sound plays the set of that sound. It must be the only key; the target must hold a set itself. |
| `variation` | `shuffle` / `random` / `sequence` | `shuffle` | `shuffle`: every file once per round in a random order, never the same file twice in a row (across rounds too). `random`: any file each time. `sequence`: in the order written. |

Layer keys. A file without `layer NAME:` blocks is one layer. Written outside a block (above the first block), a layer key is the default of every layer.

| Key | Values | Default | Meaning |
|---|---|---|---|
| `files` | 1 to 16 sound names | required | The variations. The same name twice makes it twice as likely. |
| `volume` | DB, or DB_MIN, DB_MAX | 0 | -60 to +6 dB. Two values: a random value per shot. |
| `pick` | `together` / `own` | `together` | `together`: the layer plays the same file number as the other `together` layers (they must have the same file count), so matching recordings stay matched. `own`: its own shuffle. |
| `pitch` | CENTS, or CENTS_MIN, CENTS_MAX | 0 | -1200 to +1200 cents (100 cents = a semitone), a random value per shot; one value for all `together` layers of a shot. Played at mix time (no copy of the file); the game's own pitch requests multiply it. |
| `listener` | `any` / `own` / `other` | `any` | `own`: only when the sound is your own (it comes from your player: your weapon, footsteps, menu sounds). `other`: only when someone or something else makes it. |
| `channel` | `original` / `free` | `original` | `original`: the layer holds the sound's entity channel and is cut by the next sound on it, as in 1999 (a Tommy gun shot cuts the one before after 0.1 s). `free`: it plays out (a tail). |
| `voices` | 1 to 8 | 2 | `free` layers: voices of this layer per entity; one more releases the oldest. |
| `cut fade` | 0 to 500 ms | 5 | How a cut or released voice of this layer ends: a linear fade over this time. 0 is the 1999 hard cut (a click on modern full-band files). |
| `delay` | 0 to 2000 ms | 0 | Start this long after the sound (sample-exact). |
| `fade in` | D0, D1 | none | World units from you (1 unit is about 3 cm): silent up to D0, full from D1. Your own sounds are at distance 0. |
| `fade out` | D0, D1 | none | Full up to D0, silent from D1. Equal-power curves: a `fade out` and a `fade in` over the same distances keep the loudness constant. Updated every frame as you or the source move. A fade never makes a sound audible further than the 1999 sound (layers keep its distance attenuation). |
| `environment` | `any` / `indoor` / `outdoor` | `any` | The layer plays only indoors or only outdoors: an outdoor tail and an indoor one. Your own sounds use where you stand (the trace Kingpin's room echo uses: open sky or nothing within 2048 units above, or a ceiling within 64 units, is outdoors; with the echo's hysteresis, so a doorway does not flap); another entity's sound uses one trace up from where it starts. A crude test: an awning is indoors. |
| `layer NAME:` | a block | | Starts a layer (up to 8). NAME: up to 31 characters, no spaces. |

### Rules { #sound-sets-rules }

Each of these rejects the set (the validator reports the same, with the line):

| Rule | Message (shortened) |
|---|---|
| a key that does not exist | `unknown key 'x'` |
| a value out of range or of the wrong kind | `'volume': out of range: expected decibels from -60 to 6` |
| a key written twice in one scope | `'volume' is written twice` |
| `use` or `variation` inside a block | `'variation' is a key of the whole set` |
| more than 8 layers, more than 16 files | `more than 8 layers`, `more than 16 files` |
| a file name that is not a sound name (`..`, a drive, a leading slash, `*`, `#`, not `.wav` / `.ogg`, 64 characters or more) | `'x' is not a sound name` |
| a layer without `files` | `layer 'a' has no 'files'` |
| a file that does not exist, or that the sound loader refuses | `sound/x.wav does not exist`, `sound/x.wav is refused by the sound loader: REASON` |
| a file with a loop point (a WAV cue chunk) | `has a loop point: a layer file must end` |
| a file longer than 30 s (effects are decoded whole) | `is 31.0 s long, a layer file may be at most 30 s` |
| `together` layers with different file counts | `'pick = together' layers must have the same number of files` |
| `fade in` and `fade out` that leave a layer silent everywhere | `leave it silent at every distance` |
| `use` beside other keys, `use` of itself, of a sound without a set, of a `use` | `'use' must be the only key`, `names this sound itself`, `has no set`, `is itself a 'use'` |
| more than 256 lines, more than 64 KB | |
| the engine's sound table is full while the set registers its files | `the sound table is full`: the set is rejected (the game goes on) |

Warnings (the set still plays): no layer can play for your own sound, or none for another entity's (the sound is then silent there on purpose); a stereo
file in a `listener = other` layer (it is mixed down; an error under `kpvalidate --strict`).

## Format version 1 { #format-version-1 }

| Kind | Names |
|---|---|
| Music files | `music/TrackNN.ogg`, `music/NN.ogg` (NN = 01 to 99) |
| Music format | Ogg Vorbis, 1 or 2 channels, 1 to 192 kHz, one logical stream |
| Sound replacements | `sound/X.ogg` beside `sound/X.wav` (Ogg Vorbis) |
| Sound formats | WAV PCM 8 / 16 / 24 / 32 bit, float 32, `WAVE_FORMAT_EXTENSIBLE`; Ogg Vorbis; 1 or 2 channels; 1 to 192 kHz; loop = WAV cue point (+ LIST "mark" length) |
| Cvars | `ogg_enable`, `ogg_volume`, `ogg_pausewithgame`; `s_khz` takes 48; `s_sets` |
| Sound sets | `sound/X.wav.props` (`X.ogg.props` for a sound asked for by an `.ogg` name): set keys `use`, `variation`; layer blocks; layer keys `files`, `volume`, `pick`, `pitch`, `listener`, `channel`, `voices`, `cut fade`, `delay`, `fade in`, `fade out`, `environment` |
