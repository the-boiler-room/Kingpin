# Online play and compatibility

!!! info "Online compatibility"
    The modern build does not change the network protocol, the demo format or the game API. 1999 servers and clients, and
    community servers such as kpded2, see the same bytes as before.

## What stays client-side

All replacement content is local to the player who installed it: PNG and JPEG textures, `hires/` files, `.glb` models, `.props`,
`.frames`, `.eject` ([casings](casings.md): your own weapon only) and `effects.props`, and [sound sets](audio.md#sound-sets) and animation sound events. Other players do not see or hear it, and the server does not
know about it.

What a replacement must keep, so that online play stays fair and consistent:

- **Frame counts.** A replacement model must have the original's frame count. The server sends frame numbers.
- **Hit boxes.** They come from the original files on the server. A bigger or smaller replacement mesh does not change who gets hit.
- **Skin names.** The server and the player-setup menu choose skins by name.

## What the client downloads

The client asks a server for files it is missing, using the stock `download` request. Nothing new is sent on the wire. It now asks for:

- **maps and models** the map lists (as before);
- **sounds**, under `sound/` (the 1999 client built the wrong name, so it never downloaded sounds). Per-model player sounds (names starting `*`) are skipped;
- **the skins named inside every model** of the map (`.md2` and `.mdx`);
- **the sky**: the six `env/<sky>` faces and the `winrefl` image;
- **player models** the client lacks: the three body parts, the eight weapon models and the three skins, plus that model's
  `skinfolder.txt` and `extras.txt`, and the extras models the player's variant selects.

Also:

- Names with spaces are sent in quotes, so models such as `w_grenade launcher.mdx` are found. The 1999 client sent them unquoted and the server read only the first word.
- A file the server says it does not have is not asked for again in the same connection.
- No directory is made until data arrives.
- Downloads are not written into a recorded demo.
- `download_main 1` (the default): `maps/` downloads go to `main`.
- `skinfolder.txt` and `extras.txt` are read through the file system, so player models inside a pak work. The extras parser keeps the 1999 grammar
  and drops groups above 4.

A client **never requests** `.png`, `.jpg`, `.glb`, `.props`, `.frames` or `.ogg` files, nor anything under `music/`. Replacements are not distributed by servers.

## Async render and network

With `cl_async 1` (the default) the frame rate is `r_maxfps`, and the command rate stays `cl_maxfps` (default 90). A command is also sent at
once when you press fire, and only every 100 ms while nothing is pressed, moved or turned. The server sees the same movement as with
`cl_async 0` at the same `cl_maxfps`. The predicted position still updates at the command rate. Timedemos and connecting always use the
synchronous path.

## Entity limits

| Limit | 1999 | Now |
|---|---|---|
| Entities per frame the client can show (`MAX_ENTITIES`) | 128 | 256 |
| History of entity states for delta frames (`MAX_PARSE_ENTITIES`) | 1024 | 2048 |
| Default `rate` | 4000 | 25000 |

More history means fewer "Delta parse_entities too old" errors on busy servers.

## Fairness { #fairness }

Replacements are client-side, so the rule is simple: nothing may show a player more than the community patch already does.

!!! warning "Be careful with these"
    These properties can change visibility. The engine does not switch them off online (no check exists in the property code).
    Use them in single-player, in demos, or on servers that allow them.

    - `alpha = blend` or `mask` on world textures and models (see-through walls or props)
    - `lighting rgb`, `lighting min`, `lighting fullbright`, `lighting dim` (brighter models in the dark)
    - effect `alpha`, `size`, `lifetime`, `fade near`, `fade far` (thinner smoke, less fire)
    - `dlight` on world surfaces

Sound sets cannot extend hearing: every layer keeps the original sound's distance attenuation, so a set is never audible further away than the
1999 sound (a `fade in` / `fade out` only shapes the sound inside that range). Louder files were always possible by replacing a WAV, and are no
different now. A `mute sound` line silences only a sound from your own player while your own view weapon declares events that replace it.

Server owners can refuse a client that they cannot trust the usual way. A visible client id is planned.

## Public server list (servers.txt) { #servers-txt }

The Join Server menu also lists the servers named in `servers.txt`, a text file in the game's base directory (next to `kingpin.exe`; the cvar
`cl_serverlist` names another file, and an empty value turns the list off).

**The addresses in servers.txt are GameSpy query ports, not game ports** (observed on the wire, 2026-12-03). These servers ignore the Quake II
`info` and `status` packets. They answer a plain UDP datagram `\status\` (no `0xffffffff` header) with a key/value string. The client sends
that to each address, and lists the server at its **game** address: the reply's `hostport`, or, only when `hostport` is missing, the query port plus 10.
A reply may come in several datagrams (`queryid` N.M, the last one ends with `\final\`) and may carry player lists. The client merges the parts and shows
the server from the first datagram on. Measured on 2026-12-03: 36 of the 37 addresses in the file answered, one datagram each, and each reply carried `hostport`.

```text
// public servers (query ports)
203.0.113.7:31500      # a comment after the address is fine
play.example.com:31500
198.51.100.2           # no port: 31510 is queried
```

- One `host[:port]` per line. An IPv4 address or a host name. Blank lines, whole-line `//` and `#` comments and spaces around an entry are ignored.
- A line that is not an address is reported on the console once, with its line number (`servers.txt:12: ...`), and skipped. The same line is not
  reported again until the file changes. A repeated entry is reported and ignored. Up to 256 entries are used; more are reported.
- An address listed twice is queried once. A server reached by two routes (broadcast or address book, and servers.txt) appears once, by its game address.
  The file is read again at every refresh, so edit it while the game runs and press "refresh server list".
- The menu keeps up to 128 servers and shows as many rows as fit the screen (up to 40). A row shows the name, the map, the players, the game type
  (GameSpy replies only) and the ping. Servers are ordered by ping; one without a measured ping comes last, in arrival order. Servers that do not answer are not listed.
  The ping is the time from sending the query to the first reply datagram of that address. A very low ping can be true: several of the public servers answer from close by.
  Up, down, Page Up, Page Down and the mouse wheel scroll; Enter connects, as before.
- The address book menu is unchanged.

Parser unit test (servers.txt lines and GameSpy replies, including split replies and a missing `hostport`): `build-opt.cmd srvlisttest`, then `build-opt\srvlisttest\srvlist_test.exe`.

## Faster downloads { #fast-downloads }

Behaviour sources: the community patch's user-facing readme (`patch.txt`, "Faster downloading"), and, for the request pacing, the packet rate and
the kpded2 forms below, **the patch's client code itself**: on 2026-12-03 the patch's author said he is happy for us to look at
how the patch does download performance. That permission covers the download / file-transfer path only (download speed, the request pacing, the
kpded2 larger and compressed forms, and how the client tells kpded2 it is patched); nothing else of the patch was studied or taken. The patch DLL
(`wsock32.dll` v1.21p12) was only read (static disassembly), never run; the code here is our own. Each behaviour taken from it names its patch site
(retail `kingpin.exe` address, the patch handler's address) in [Provenance](#fast-downloads-provenance).

The 1999 client was slow for three reasons, all in the client:

1. It asked for **one** 1 KB chunk per rendered frame. At 60 frames per second (vertical sync) that is 60 KB/s at best.
2. While downloading it rendered at most at `rate * 0.005` frames a second, and at `cl_maxfps`.
3. It allowed only `rate * 0.00125` chunks in flight (33 at the default `rate`, 7 at the old default of 4000), so on a link with a long round trip the window was the limit.

Now a download is served on **every pass of the main loop**, before any frame limit: the client reads the server's packets as soon as they arrive.
It **sends** at most `download_pps` packets a second (60 by default) and no more: kpded2 servers kick a client that persistently sends more than their
`sv_maxpps` (its readme suggests 120). Every packet of the client goes through the download loop while a download runs (requests, queued commands and
the keep-alive), so that number is the whole client's rate. Each packet carries up to four `nextdl2 N` requests (1 KB chunks), or on a kpded2 server
one `nextdl2 a b c` (three chunks of 1366 bytes): a batch of about 4 KB.

How often a batch goes is paced in KB/s, as the patch's client does: it starts at 100 KB/s, is held to the server's cap (250 KB/s unless a kpded2 server
says otherwise) and to `max_download_rate`, and follows the loss (requests asked for again / requests): it grows while the loss is low (by half until the first
loss) and is cut by up to a fifth when it is 10% or more, never below 60 KB/s. A chunk that has not arrived after the last measured round trip plus 50 ms
(2 s before the first) is asked for again. A late or repeated packet that carries a download chunk is used instead of thrown away.
While a download runs the main loop is not paced to `cl_maxfps` or vertical sync, and the screen is drawn every 50 ms (the progress display).
The receive buffer of the UDP socket is 256 KB, so a slow frame does not drop packets. The `rate` cvar does not limit the download.

| Cvar | Default | Saved | Meaning |
|---|---|---|---|
| `max_download_rate` | 0 | yes | bytes per second the client may request, 0 = no limit of its own (the pacing above still applies). It limits only download traffic. |
| `download_pps` | 60 | yes | packets per second the client sends while downloading, 10 to 250 (other values are clamped, and the console says so). Keep it well under the server's `sv_maxpps`. |
| `net_compress` | 1 | no | (community patch name and default) 1 = tell kpded2 servers that this client takes compressed packets and the kpded2 download form (`cmp=1`, see below); 0 = do not, so the server sends the 1999 forms. |

Measured in the unit tests (the link and server are simulated in memory, the client side is the engine's own code): 2 MB over a 4 MB/s link with a 40 ms
round trip takes **34.9 s** with the 1999 loop at 60 fps (59 KB/s), **22.6 s** at 90 fps (91 KB/s) and **9.8 s** (209 KB/s) with the paced loop, sending
at most 59 packets a second (`build-opt.cmd dlschedtest`). The same over the kpded2 form: 9.8 s, 10.2 s with 4% of the chunks lost, 10.3 s with a 300 ms
round trip; with `download_pps 30`, 17.7 s at 30 packets a second (`build-opt.cmd xdltest`). The pacing (not the link) is the limit at 60 packets a second:
at most about 240 KB/s. How fast a real download is also depends on the server (kpded2's `sv_bandwidth`).

Servers that use the old one-block-at-a-time `download` / `nextdl` protocol (not Kingpin 1.21) are served as fast as each block arrives; `max_download_rate` applies there too.

### kpded2: larger and compressed downloads, compressed packets { #kpded2 }

**The handshake.** When `net_compress` is not 0 the client adds ` cmp=1` after the userinfo of its connect request:
`connect 32 <qport> <challenge> "<userinfo>" cmp=1`. That is the only signal (no userinfo key, no other protocol number). The 1999 server reads only
the first four arguments, so any server accepts it. A kpded2 server may also stuff `\x7Fp cmp` (the client then answers with the command
`\x7Fp cmp <net_compress>`) and `\x7Fp dlr <KB/s> <flags>` (its download rate cap; flags bit 0: the last chunk may be asked for while others are
outstanding). These `\x7Fp ...` texts never reach the console's command buffer (an unknown command would be sent back to the server); `\x7Fp error <text>`
is printed; the others the patch knows (`fps`, `upd`, `snp`) are not download features and are ignored here.

**What kpded2 then sends differently** (as read from the patch's client; we have not captured a kpded2 server):

- **svc_xdownload (26)** instead of `svc_pushdownload` (24): `[short len] [long id] [long blk]`, and in the first packet of a file (`blk <= 0`) also
  `[long size] [long usize]`, then `len` bytes. `id` is the `download5` id. The file goes in chunks of **1366 bytes** (1024 before); the first packet
  carries chunk 0, `-blk` is the resume point in KB. With `usize != 0` the chunks are a **raw DEFLATE stream** (RFC 1951, no zlib header; the server's
  `sv_compress_downloads` level) of `size` bytes whose output is the file from the resume point on, `usize` being the whole file's size; with `usize == 0`
  they are the file's bytes. The client asks for chunks with `nextdl2 a b c` (three per packet), keeps them in order, decodes the stream as it arrives and
  writes the file as it goes (so an interrupted download resumes from what was written).
- **svc_cpacket (25)**: `[short len]` and `len` bytes of raw DEFLATE whose output (the patch allows 8 KB; this client 64 KB) is a run of ordinary server
  messages, parsed as if they had come in the packet (the gamestate, `sv_compress`). A demo recorded on such a server keeps these packets as they came, as the
  patch's demos do: the 1999 client cannot play it; this one and the patched one can.

**The in-game check.** On a kpded2 server with `net_compress 1` the console shows, when a file starts:
`kpded2 download: maps/xyz.bsp, 1234 KB, compressed to 567 KB` (or `uncompressed` when the server's `sv_compress_downloads` is 0), and when it ends:
`kpded2 download: maps/xyz.bsp complete, 1234 KB in 6.1 s (567 KB sent, 93 KB/s)`. When the server compresses the gamestate:
`kpded2: the server sends compressed packets (net_compress)`. A 1999 server or `net_compress 0` gives none of these lines (the download then runs in 1 KB chunks).
`developer 1` adds `kpded2: download rate cap ...` when the server sends its cap.

**Errors fail loudly.** A chunk of the wrong size, a stream that does not decode or decodes to another size, or a file that cannot be written stop that file
with `Download of <file> failed: <why>` (its partial file is removed, as it may be wrong) and the next file is asked for. A compressed packet that does not decode
drops the connection with `Packet decompression error ... Set net_compress 0 and connect again to play without compression.`

**Small fixes on the way** (also from the patch's client): a partial download file whose length is not a whole number of KB is cut back to the last whole KB
before it is resumed (the server resumes by KB; the patch starts such a file again); a 1 KB chunk is taken even when its request time was cleared; a failed
temp-file open no longer loses the parser's place in the packet; a lost reliable message is sent again one packet sooner; a send error (such as WSAENOBUFS)
no longer drops the connection.

### Provenance { #fast-downloads-provenance }

Read with the patch author's permission (2026-12-03), download path only; static disassembly of `wsock32.dll` v1.21p12 (SHA-256
`27c7c1ace305d2fb8b90e50fc7938fae1cd27f9079e530a5c9316919b86f7b12`), mapped to retail `kingpin.exe` 1.21 functions with the reconstruction's tools (`tools/research/patch`)
and its function names. Ours is our own code. Sites (retail VA, the function it is in, the patch's handler or the bytes it writes):

| Retail site | Function | Patch | What this client does with it |
|---|---|---|---|
| 0x40D3A0 (+0x70), 0x40D3B1 | CL_SendConnectPacket | handler 0x11014886, connect format copied to 0x11061BA8 | ` cmp=1` after the userinfo when `net_compress` is not 0 |
| 0x412255 (+0xB5), 0x41225C (+0xBC) | CL_ParseServerMessage | switch bound 0x17 -> 0x19; handler 0x1101615C -> 0x11015B47 | svc 25 `svc_cpacket`, svc 26 `svc_xdownload` (names from `svc_strings` 0x44F9B0 / 0x44F9B4) |
| 0x412460 (+0x2C0) | CL_ParseServerMessage | handler 0x11016177 | netgraph and demo writing once, for the outer packet |
| 0x412331 (+0x191) | CL_ParseServerMessage (svc_stufftext) | handler 0x11015094 | `\x7Fp dlr / cmp / error`; never into the command buffer |
| 0x40C70F (+0xDF), 0x40C719..0x40C725 | CL_SendCmd | handler 0x1100DE53; requests appended to the packet | batched `nextdl2`, KB/s pacing with loss control, window, re-request time |
| 0x433547 (+0xE6), 0x43354C, 0x43358F | Netchan_Process | handler 0x1100CFDD -> 0x1100CF8B | a late unreliable packet whose first message is a download chunk is used |
| 0x43337E (+0x1A1) | Netchan_Transmit | handler 0x11015B3F | `last_reliable_sequence` = the packet that carried it |
| 0x434299 (+0x13C) | NET_SendPacket | 2 bytes nopped | the client continues after a send error |
| 0x410634 (+0x284), 0x4105ED (+0x23D) | CL_ParsePushDownload | `jne` -> `jmp`; jump over a second skip | chunk taken without a request time; no double skip on open failure |
| 0x40FF4E (+0x1DE) | CL_CheckOrDownloadFile | handler 0x1100DE17 | a partial file not on a KB boundary (this client cuts it back; the patch restarts it) |
| 0x434396 (+0x95) | NET_IPSocket | handler 0x11011305 (64 KB receive buffer) | already 256 KB here |

Not taken: the patch's frame pacing (`r_maxfps`, `cl_updaterate`, `\x7Fp fps` / `upd`), its request of updates per second, menus, rendering and the rest.

## PAK files and `redownload` { #pak-files }

Behaviour source: the community patch's user-facing readme ("PAK downloading tweaks", "PAK update downloading", "Map redownloading"). **The wire format
of a PAK offer is not known** (the 1999 protocol has none, and we have not captured a server that offers PAK files), so what is built is the client side:

- **PAK files first.** At the start of the precache the client looks at every configstring of the server; each name ending in `.pak` is downloaded **before** any
  other file (models, sounds, textures), so files that are inside the PAK are not requested one by one.
- **Only the mod's directory is checked** for an existing PAK, and for any other file in the root of the mod directory (a name without a `/`). A copy of
  `pak1.pak` in `main` does not stop the mod's `pak1.pak` from being downloaded. Files with a path (`maps/...`) are found as before, anywhere in the search path.
- **`redownload`**: after being kicked for a different map version or for old files. It reconnects to the last server and downloads again.
  - `redownload` alone: the map whose version differed (the engine remembers its name when it raises that error) is moved to a backup, and **every PAK the server offers** is downloaded again.
  - `redownload <file>`: also moves `<file>` (a path below the game directory, such as `maps/kpdm2.bsp`) to a backup first.
  - **Nothing is deleted and nothing is silent.** A stale file becomes `<file>.bak` (`.bak1`, `.bak2` ... when that is taken) and the console says so.
    A map that is inside a PAK cannot be replaced by a download (the console says that).
  - A PAK that is **in use** cannot be moved while the game runs. The new one is downloaded as `pakN.pak.new`, and the next start of the game moves the old one to
    `pakN.pak.bak` and puts the new one in place (said on the console). Restart Kingpin to use it.
  - The server's own wording of the kick is not read, so `redownload` cannot tell which PAK was old; it refreshes all the server offers.

## Server list from the master server { #master }

Behaviour source: the patch readme ("Internet server browsing": a live list from the master server, a copy written to `SERVERS.TXT` and used when the master is
unavailable) and **the master's replies, observed on the wire on 2026-12-03** with a small Python probe and with the engine's own code
(`build-opt.cmd masterprobe`). The master is `master.kingpin.info` (45.94.58.60). The protocol is the public GameSpy list protocol:

1. TCP to **port 28900** (nothing answered on UDP 27900, TCP 28910, 31510 or 27910; 80 and 443 accept connections and say nothing).
2. The master speaks first: `\basic\\secure\XXXXXX` (6 letters, a new challenge each time).
3. The client answers `\gamename\kingpin\gamever\1.21\location\0\validate\<8 characters>\final\` and
   `\list\\gamename\kingpin\final\`.
4. **The validate string is required.** With a wrong one (or none) the master closes the connection without a word (tested). It is the GameSpy "secure" answer: the
   challenge encrypted with the game's key, in the public algorithm (the "gsmsalg" / `gsseckey` function with enctype 0, as published by Luigi Auriemma). The game
   key for `kingpin` is `QFWxY2`, from the public list `gslist.cfg` on aluigi.org. For the challenge `TXKOAT` the answer is `wwke+FSs`; the master accepted it
   (the unit test checks that vector).
5. The reply is `\ip\a.b.c.d:port\ip\...\final\`: plain text, one entry per server, 861 bytes for 36 servers, then the master closes the connection.
   The addresses are the servers' **query ports**, the same kind as in `servers.txt` (a `\status\` query to them answers with `hostport`, the game port).

What the game does when "refresh server list" is used (and when the Join Server menu opens):

1. The servers of `servers.txt` are queried **at once**, so the menu fills while the master is asked.
2. The master is asked in a background thread (the game does not wait; 6 s to connect, 12 s in all). When the list arrives, the servers not queried yet are queried.
3. A complete list (one that ended with `\final\`) is saved to `servers.txt`: written to `servers.txt.tmp`, the old file moved to **`servers.txt.bak`** (the one before it is dropped), the
   new one renamed in place. An unchanged list is not written again. A cut-off list is used for this refresh but **not saved**, so a bad answer never replaces a good file.
4. When the master cannot be reached (no connection, no answer, an empty or refused reply) the console says why, and `servers.txt` stays as it is and is used.

`servers.txt` is rewritten by the game, so put servers you want to keep in a second file and point `cl_serverlist` at it, or keep a copy of your own: the
previous version is in `servers.txt.bak` only until the next change.

| Cvar | Default | Saved | Meaning |
|---|---|---|---|
| `cl_master` | `master.kingpin.info` | yes | the master server, `host` or `host:port` (default port 28900). Empty = no master; only `servers.txt` is used. |

Parser unit test: the master's greeting, the validate string (with the observed vector), the requests, the list reply (repeats, bad entries, a cut-off reply, more than the maximum)
and the `servers.txt` text round trip, all in `build-opt.cmd srvlisttest`.

## Capture plan: larger and compressed downloads { #capture-plan }

Superseded: the kpded2 forms were read from the patch's client with its author's permission ([kpded2](#kpded2)). A capture of a real kpded2 session is still
the best check of them: the log lines in [The in-game check](#kpded2) say whether they are in use.

## What the community patch has that the modern build does not yet

| Feature | State |
|---|---|
| How a server announces PAK files | not known without a capture ([PAK files](#pak-files)); the client side is built |
| 16-bit MDX and MD2 | not built, waiting on the patch author's answers |
| A server tick rate (`sv_fps`) | not built, only if a public server uses it |
| HUD picture downloads | not built |
| `screenshot nomsg`, `nohud`, `nogun` | not built |
| Demo controls | not built |

Built and compatible: the `hires/` overlay, images of any size and non-power-of-two, the cvar names (`showfps`, `cl_adjustfov`, `r_hires`,
`gl_maxtexsize`, `gl_pow2`, `cl_async`, `r_maxfps`, `download_main`, `screenshot_quality`, `screenshot_name`), mouse buttons 4 and 5 and the horizontal
wheel, JPEG screenshots, and the entity limits.

!!! note "Untested"
    Real community servers, a published `hires/` pack from the community, and the new menu entries on screen are not yet tested. Report what you find.

## Builds are not interchangeable with the 1999 modules

The modern engine and renderer carry a newer API version. The 1999 `ref_gl.dll` and the modern engine refuse each other
(`incompatible api_version`). Use matching modules.
