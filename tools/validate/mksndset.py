"""mksndset.py OUTDIR [--events]: write a complete synthetic example sound set (design log 21; moddocs audio.md "Sound sets").

Everything is generated here (sine tones, noise bursts and clicks: nothing from game data, nothing recorded). OUTDIR becomes a mod folder:

    OUTDIR/sound/weapons/machinegun/machgf1b.wav.props   the Tommy gun set: own and other layers, a free tail, indoor / outdoor tails
    OUTDIR/sound/weapons/machinegun/machgf2b..5b.wav.props   `use = weapons/machinegun/machgf1b.wav`
    OUTDIR/sound/example/tommy/*.wav                       the layer files
    with --events: OUTDIR/models/weapons/v_tomgun/tomgun.frames   reload foley as animation events on the original MDX Tommy gun, and
                   OUTDIR/sound/example/tommy/foley_*.wav        `mute sound weapons/machinegun/machgcock.wav` (the server's own reload sound)

Play it with `+set game NAME` (OUTDIR = the install's NAME folder), audition with `s_setplay weapons/machinegun/machgf1b.wav own` and check it with
`kpvalidate --game INSTALL OUTDIR`. Standard library only.
"""
import math
import os
import random
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import synthaudio  # noqa: E402

RATE = 22050


def shot(freq, seconds=0.25, level=0.45, decay=18.0, noise=0.25, seed=1, stereo=False, spread=0.0):
    """a percussive tone: a sine with an exponential decay plus a decaying noise burst; stereo: the noise differs per side"""
    rnd = random.Random(seed)
    n = int(seconds * RATE)
    out = []
    for i in range(n):
        t = i / RATE
        env = math.exp(-decay * t)
        s = level * env * math.sin(2 * math.pi * freq * t)
        if stereo:
            a = s + noise * env * env * (rnd.random() * 2 - 1)
            b = s * (1 - spread) + noise * env * env * (rnd.random() * 2 - 1)
            out += [a, b]
        else:
            out.append(s + noise * env * env * (rnd.random() * 2 - 1))
    return out


def click(seconds=0.06, level=0.6, freq=3000.0):
    """a click: a short decaying burst; its first sample is the peak (the in-game timing check finds it)"""
    n = int(seconds * RATE)
    return [level * math.exp(-120.0 * i / RATE) * math.cos(2 * math.pi * freq * i / RATE) for i in range(n)]


def tail(freq, seconds=1.2, level=0.25):
    n = int(seconds * RATE)
    return [level * math.exp(-3.0 * i / RATE) * math.sin(2 * math.pi * freq * i / RATE) * (1 - math.exp(-200.0 * i / RATE)) for i in range(n)]


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    out = sys.argv[1]
    events = "--events" in sys.argv
    snd = os.path.join(out, "sound")
    ex = "example/tommy/"
    files = {}
    for i in range(5):
        files[ex + "body%d.wav" % (i + 1)] = synthaudio.wav(shot(180 + 15 * i, seconds=0.4, level=0.6, decay=3.0, noise=0.05, stereo=True, spread=0.2, seed=10 + i), 2, RATE)      # own: stereo
        files[ex + "mech%d.wav" % (i + 1)] = synthaudio.wav(click(level=0.3, freq=2500 + 200 * i), 1, RATE)
        files[ex + "far%d.wav" % (i + 1)] = synthaudio.wav(shot(120 + 10 * i, seconds=0.4, level=0.5, decay=3.0, noise=0.05, seed=20 + i), 1, RATE)
        files[ex + "near%d.wav" % (i + 1)] = synthaudio.wav(shot(200 + 15 * i, seconds=0.4, level=0.5, decay=3.0, noise=0.05, seed=30 + i), 1, RATE)
    files[ex + "tail_in.wav"] = synthaudio.wav(tail(90.0, 0.8), 1, RATE)
    files[ex + "tail_out.wav"] = synthaudio.wav(tail(60.0, 1.6), 1, RATE)
    for name, data in files.items():
        write(os.path.join(snd, name.replace("/", os.sep)), data)
    five = lambda p: ", ".join(ex + "%s%d.wav" % (p, i + 1) for i in range(5))
    props = """# The Tommy gun shot as a set (a synthetic example: tones and clicks, written by tools/validate/mksndset.py).
# The 1999 client picks machgf1b..5b at random; the other four names say `use = weapons/machinegun/machgf1b.wav`, so all five share this set.
variation = shuffle

# what you hear from your own gun: a stereo body and a mechanism click, cut by the next shot as in 1999
layer body:
files = %s
listener = own
volume = -1, 0
pitch = -30, 30

layer mech:
files = %s
listener = own
volume = -8
pick = own

# another player's gun: a close and a distant version, crossfaded by distance (inside the 1999 audible range)
layer near:
files = %s
listener = other
fade out = 300, 900

layer far:
files = %s
listener = other
fade in = 300, 900

# a tail that plays out (not cut by the next shot): two voices per entity, released with a 30 ms fade
layer tail_in:
files = %s
channel = free
voices = 2
cut fade = 30
environment = indoor
volume = -6
pick = own

layer tail_out:
files = %s
channel = free
voices = 2
cut fade = 30
environment = outdoor
volume = -4
pick = own
""" % (five("body"), five("mech"), five("near"), five("far"), ex + "tail_in.wav", ex + "tail_out.wav")
    mg = os.path.join(snd, "weapons", "machinegun")
    write(os.path.join(mg, "machgf1b.wav.props"), props.encode())
    for i in range(2, 6):
        write(os.path.join(mg, "machgf%db.wav.props" % i), b"use = weapons/machinegun/machgf1b.wav\n")
    if events:
        write(os.path.join(snd, "example", "tommy", "foley_out.wav"), synthaudio.wav(click(level=0.5, freq=1800.0), 1, RATE))
        write(os.path.join(snd, "example", "tommy", "foley_in.wav"), synthaudio.wav(click(level=0.5, freq=2400.0), 1, RATE))
        write(os.path.join(snd, "example", "tommy", "foley_cock.wav"), synthaudio.wav(click(level=0.5, freq=3000.0), 1, RATE))
        frames = """# The original MDX Tommy gun (models/weapons/v_tomgun/tomgun.mdx): reload foley as animation events (a synthetic example).
# Weapon_Generic (ent, 3, 29, 40, 46): reload frames 6-29. The server's own reload sound (machgcock.wav) is muted while this model is the view weapon.
event frame 12 sound example/tommy/foley_out.wav
event frame 20.5 sound example/tommy/foley_in.wav volume -3
event frame 27 sound example/tommy/foley_cock.wav
mute sound weapons/machinegun/machgcock.wav
"""
        write(os.path.join(out, "models", "weapons", "v_tomgun", "tomgun.frames"), frames.encode())
    print("wrote the example set to", out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
