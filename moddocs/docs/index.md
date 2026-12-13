# Kingpin modern build: modding guide

This guide is for people who make content for the modern build of Kingpin: Life of Crime.
That means textures, models, animation, material properties, effects, high-resolution packs and mods.

It tells you:

- what is supported;
- where files go;
- how precedence works;
- what is ignored;
- what will break online.

## What the modern build is

The modern build is the 1999 game with a new engine and renderer. It keeps the 1999 data formats and adds
industry-standard ones next to them:

| Area | 1999 | Added in the modern build |
|---|---|---|
| Textures | TGA, PCX | PNG and JPEG, any size up to 4096, non-power-of-two |
| Models | MD2, MDX | glTF 2.0 binary (`.glb`), morph-target and skeletal |
| Animation | the frame numbers the game sends | `.frames` text files with states, blends and layers |
| Look | fixed by the engine | `.props` text files with named properties |
| Effects | fixed by the engine | `sprites/effects.props` |
| Packs | `pak0`-`pak9` | loose files, the `hires/` overlay from the community patch |
| Music | the CD | Ogg Vorbis files, `music/TrackNN.ogg` or `music/NN.ogg` |
| Sounds | WAV, mono, 8 or 16 bit | WAV in stereo, 24 / 32 bit and float, any rate to 192 kHz; Ogg Vorbis beside the WAV |

The goal is open modding with standard formats. Nothing in this guide is about speed.

## The faithful-by-default principle

With no extra files in the game directory, the game draws what it drew in 1999.

Content opts in by adding files. A replacement texture, a `.glb` model, a `.props` file, an `.ogg` sound or a music track only
changes the thing it describes. Every stock sound is mixed bit for bit as in 1999. Every property has a default value, and that default is the 1999 behaviour. A `.props` file that repeats the
defaults changes nothing.

!!! note "One deliberate exception"
    Stock textures that are larger than 256 pixels, or not a power of two, are now uploaded at their own size, as the
    community patch does. Thirty-three stock textures are affected. Menu and HUD pictures (`pics/`) keep the 1999 upload.
    See [Textures](textures.md#sizes).

## Online compatibility

!!! info "Online compatibility"
    Servers and 1999 clients are not affected by anything in this guide.

    - Every replacement is **client-side**. Nothing here changes the network protocol, the demo format or the game API.
    - The server still uses the original `.mdx` and `.md2` files for hit boxes and frame counts. A replacement must
      match them (see [Models](models.md)).
    - A client never asks a server for a `.png`, `.glb`, `.props` or `.frames` file, and a server cannot push one. Players
      install replacements themselves.
    - Some properties change what a player can see. See [Online play](online.md#fairness).

Pages mark this kind of note with an "Online compatibility" box.

## How this guide marks things

!!! note "Planned"
    A feature that is on the [roadmap](roadmap.md) but is not in the build. Do not rely on it.

!!! failure "Not supported yet"
    Something that looks like it should work but does not today. The page says what happens instead.

!!! info "Online compatibility"
    What the feature means for servers and other players.

!!! warning "Known issue"
    A bug or a rough edge that is scheduled to be fixed. Some of these change a file format. They will be fixed
    before the formats are frozen.

## Status of the formats

The `.props`, `.frames` and `effects.props` formats are **not frozen yet**. A few breaking changes are planned
before the freeze (they are listed under [Roadmap](roadmap.md)). After the freeze, no new keys are added without
documentation and validator coverage first.

## Requirements

The renderer needs OpenGL 2.1 with GLSL 1.20. A driver below that stops the game at start-up with a message that names
the required and the reported version.

## Where to start

1. [Getting started](getting-started.md): directories, mods, reloading, console messages.
2. [How files are found](lookup.md): what wins when several files could apply.
3. Then the page for what you make: [textures](textures.md), [models](models.md), [animation](animation.md),
   [properties](props.md), [effects](effects.md), [casings](casings.md), [audio](audio.md) (music, sound files and [sound sets](audio.md#sound-sets)).
