"""mkcasing.py OUTDIR [--frames-from FILE] [--variant NAME]: write a complete synthetic casing ejector example (design log 23; moddocs casings.md).

Everything is generated here (a brass-coloured box as the casing model, one sine tone per surface as the impact sounds: nothing from game data, nothing
recorded). OUTDIR becomes a mod folder:

    OUTDIR/models/weapons/v_tomgun/tomgun.eject          the Tommy gun's ejector (the numbers of design log 23.2)
    OUTDIR/models/weapons/v_tomgun/tomgun.frames         with --frames-from FILE: a copy of the Tommy gun's declaration with the two eject events appended
    OUTDIR/models/weapons/test_casing/casing.glb         the casing: a 1.6 x 0.5 x 0.5 unit box (exaggerated, to be seen), +x the long axis
    OUTDIR/sound/weapons/test_casing/casing_SURFACE.wav  one impact per surface (default, concrete, wood, metal, tile, gravel, fabric, snow, water): a decaying
                                                         sine of a distinct frequency each (the in-game check finds the surface by the tone), and
    OUTDIR/sound/weapons/test_casing/casing_SURFACE.wav.props   its sound set (channel = free, voices = 4)

--variant NAME writes a different .eject: handoff (speed 0, gravity scale 0, no spin, no inheritance, an 8 unit casing so that it shows beside the gun: it sits at the port; the weapon is drawn over the world, so a small one would hide inside it), and the four
rejections of the rejection gate: bad-key (an unknown key), bad-range (a number out of range), bad-model (a model that does not exist), bad-sound
(a sound that does not exist). Play it with `+set game NAME` (OUTDIR = the install's NAME folder), check it with `kpvalidate --game INSTALL OUTDIR`.
Standard library only.
"""
import json
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import synthaudio  # noqa: E402

RATE = 22050
SURFACES = {"default": 800, "concrete": 1000, "wood": 600, "metal": 1400, "tile": 1800, "gravel": 500, "fabric": 400, "snow": 300, "water": 700}
EJECT_DIR = "models/weapons/v_tomgun/"
CASING = "models/weapons/test_casing/casing.glb"
SOUND_DIR = "weapons/test_casing/"


def box_glb(lx=1.6, ly=0.5, lz=0.5, rgb=(0.85, 0.62, 0.18)):
    """a glTF binary of one box (positions, normals, indices, a metallic material), centred on the origin, +x long"""
    hx, hy, hz = lx / 2, ly / 2, lz / 2
    faces = [((1, 0, 0), [(hx, -hy, -hz), (hx, hy, -hz), (hx, hy, hz), (hx, -hy, hz)]),
             ((-1, 0, 0), [(-hx, hy, -hz), (-hx, -hy, -hz), (-hx, -hy, hz), (-hx, hy, hz)]),
             ((0, 1, 0), [(hx, hy, -hz), (-hx, hy, -hz), (-hx, hy, hz), (hx, hy, hz)]),
             ((0, -1, 0), [(-hx, -hy, -hz), (hx, -hy, -hz), (hx, -hy, hz), (-hx, -hy, hz)]),
             ((0, 0, 1), [(-hx, -hy, hz), (hx, -hy, hz), (hx, hy, hz), (-hx, hy, hz)]),
             ((0, 0, -1), [(-hx, hy, -hz), (hx, hy, -hz), (hx, -hy, -hz), (-hx, -hy, -hz)])]
    pos, nor, idx = b"", b"", b""
    for i, (n, vs) in enumerate(faces):
        for v in vs:
            pos += struct.pack("<3f", *v)
            nor += struct.pack("<3f", *n)
        b = i * 4
        idx += struct.pack("<6H", b, b + 1, b + 2, b, b + 2, b + 3)
    blob = pos + nor + idx
    blob += b"\0" * (-len(blob) % 4)
    j = {
        "asset": {"version": "2.0", "generator": "mkcasing.py"},
        "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": "casing"}],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "NORMAL": 1}, "indices": 2, "material": 0}]}],
        "materials": [{"name": "brass", "pbrMetallicRoughness": {"baseColorFactor": list(rgb) + [1.0], "metallicFactor": 0.8, "roughnessFactor": 0.35}}],
        "buffers": [{"byteLength": len(blob)}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": len(pos), "target": 34962}, {"buffer": 0, "byteOffset": len(pos), "byteLength": len(nor), "target": 34962},
                        {"buffer": 0, "byteOffset": len(pos) + len(nor), "byteLength": len(idx), "target": 34963}],
        "accessors": [{"bufferView": 0, "componentType": 5126, "count": 24, "type": "VEC3", "min": [-hx, -hy, -hz], "max": [hx, hy, hz]},
                      {"bufferView": 1, "componentType": 5126, "count": 24, "type": "VEC3"},
                      {"bufferView": 2, "componentType": 5123, "count": 36, "type": "SCALAR"}],
    }
    js = json.dumps(j, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    total = 12 + 8 + len(js) + 8 + len(blob)
    return (b"glTF" + struct.pack("<II", 2, total) + struct.pack("<I", len(js)) + b"JSON" + js + struct.pack("<I", len(blob)) + b"BIN\0" + blob)


def impact(freq, seconds=0.18, level=0.8, decay=22.0):
    """one impact: the onset at sample 0, a decaying sine (the tone the in-game check measures), mono, at its loudest"""
    n = int(seconds * RATE)
    return [level * math.exp(-decay * i / RATE) * math.sin(2 * math.pi * freq * i / RATE + 1.5707963) for i in range(n)]


def eject_text(variant):
    lines = ["# the Tommy gun's casing ejector (synthetic test numbers; design log 23.2, moddocs casings.md)",
             "model = " + CASING, "port = 10.4, -8.95, -6.0", "speed = 160, 25", "yaw = -130, 12", "pitch = 14, 8",
             "spin pitch = 7200, 1500", "spin yaw = 0, 400", "spin roll = 900, 600", "inherit = 1", "gravity scale = 0.4", "restitution = 0.45",
             "friction = 0.35", "scatter = 0.25", "radius = 0.4", "life = 8", "fade = 1", "max = 32",
             "sound = %scasing_default.wav" % SOUND_DIR]
    lines += ["sound %s = %scasing_%s.wav" % (s, SOUND_DIR, s) for s in SURFACES if s != "default"]
    lines += ["sound speed = 25, 200", "sound volume = 0", "sound bounces = 4"]
    t = "\n".join(lines) + "\n"
    if variant == "handoff":
        t = t.replace("speed = 160, 25", "speed = 0").replace("inherit = 1", "inherit = 0").replace("gravity scale = 0.4", "gravity scale = 0")
        t = t.replace("spin pitch = 7200, 1500", "spin pitch = 0").replace("spin yaw = 0, 400", "spin yaw = 0").replace("spin roll = 900, 600", "spin roll = 0")
        t = t.replace("yaw = -130, 12", "yaw = 0").replace("pitch = 14, 8", "pitch = 0").replace("life = 8", "life = 30").replace("fade = 1", "fade = 0")
    elif variant == "bad-key":
        t += "bogus = 1\n"
    elif variant == "bad-range":
        t = t.replace("restitution = 0.45", "restitution = 2")
    elif variant == "bad-model":
        t = t.replace(CASING, "models/weapons/test_casing/nothere.glb")
    elif variant == "bad-sound":
        t = t.replace("casing_wood.wav", "casing_nothere.wav")
    elif variant:
        raise SystemExit("unknown variant " + variant)
    return t


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(data if isinstance(data, bytes) else data.encode())


def main():
    args = sys.argv[1:]
    if not args or args[0].startswith("-"):
        print(__doc__)
        return 2
    out = args[0]
    frames, variant = None, ""
    i = 1
    while i < len(args):
        if args[i] == "--frames-from" and i + 1 < len(args):
            frames = args[i + 1]
            i += 2
        elif args[i] == "--variant" and i + 1 < len(args):
            variant = args[i + 1]
            i += 2
        else:
            print("unknown argument " + args[i])
            return 2
    write(os.path.join(out, EJECT_DIR + "tomgun.eject"), eject_text(variant))
    write(os.path.join(out, CASING), box_glb(8, 2.5, 2.5) if variant == "handoff" else box_glb())
    for s, f in SURFACES.items():
        write(os.path.join(out, "sound", SOUND_DIR + "casing_%s.wav" % s), synthaudio.wav(impact(f)))
        write(os.path.join(out, "sound", SOUND_DIR + "casing_%s.wav.props" % s),
              "# the set of the %s impact: one variation, played on a voice of its own\nfiles = %scasing_%s.wav\nchannel = free\nvoices = 4\ncut fade = 5\n" % (s, SOUND_DIR, s))
    if frames:
        text = open(frames, encoding="utf-8", errors="replace").read().replace("\r\n", "\n")
        text += "\n# casings: one per shot, one clip frame (1/60 s) after the shot (fire state: free 0.2 s, range 4 2 fire 0 0.1)\nevent frame 4.17 eject\nevent frame 5.17 eject\n"
        write(os.path.join(out, EJECT_DIR + "tomgun.frames"), text)
    print("wrote the casing example (variant '%s') to %s" % (variant or "default", out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
