"""roundtrip_test.py: mdx2gltf -> gltf2mdx round trip on synthetic models (design doc section 20.5). No game data.

    python tools/models/roundtrip_test.py WORKDIR

Writes synthetic originals into WORKDIR/install/main (MDX files with several sub-objects, strips and fans, emitters, frames that move; an MD2;
a TGA skin), converts each with tools/models/mdx2gltf.py, bakes it back with tools/models/gltf2mdx.py and compares the two files the way the engine
draws them (gltf2mdx.compare: triangles in draw order with texture coordinates, decoded positions of every frame, normal indices, sub-objects,
emitters, hit boxes). Exit code 1 when a model differs beyond half a quantisation step or anything else differs. Standard library only.
"""
import math, os, random, struct, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import gltf2mdx  # noqa: E402


def tga(w, h):
    hdr = bytearray(18)
    hdr[2] = 2
    hdr[12:14] = struct.pack("<H", w)
    hdr[14:16] = struct.pack("<H", h)
    hdr[16] = 24
    hdr[17] = 0x20
    px = bytearray()
    for y in range(h):
        for x in range(w):
            px += bytes([(x * 7) & 255, (y * 5) & 255, ((x ^ y) * 3) & 255])
    return bytes(hdr) + bytes(px)


def frames_of(rng, nverts, nframes):
    """per frame: scale, translate, bytes (x, y, z, normal index); the vertices move a little every frame"""
    base = [(rng.randrange(20, 235), rng.randrange(20, 235), rng.randrange(20, 235)) for _ in range(nverts)]
    out = []
    for f in range(nframes):
        sc = (0.05 + 0.01 * f, 0.07, 0.04 + 0.005 * f)
        tr = (-6.0 + f, -3.5, -9.0 + 0.5 * f)
        b = []
        for i, (x, y, z) in enumerate(base):
            v = (min(255, max(0, x + int(8 * math.sin(f + i)))), y, min(255, max(0, z + (f * 3) % 11)))
            b.append(v + ((i * 17 + f * 5) % 162,))
        # the extremes so the quantisation range is the stored one (as the 1999 tools write it)
        b[0] = (0, 0, 0, b[0][3])
        b[1] = (255, 255, 255, b[1][3])
        out.append((sc, tr, b))
    return out


def glcmds(rng, nverts, objects, mdx):
    """a strip and a fan per object, plus single triangles; returns the command dwords and the triangles (for the tris section)"""
    words, tris = [], []
    order = list(range(nverts))
    rng.shuffle(order)
    order.remove(0), order.remove(1), order.remove(5)
    order = [0, 1, 5] + order                   # the extremes and the emitter vertex are drawn (mdx2gltf keeps the drawn vertices only)
    per = max(3, len(order) // len(objects))
    for oi, obj in enumerate(objects):
        # a long strip over this object's share of the vertices, so every vertex is drawn
        idx = order[oi * per:(oi + 1) * per] if oi < len(objects) - 1 else order[oi * per:]
        if len(idx) >= 3:
            words.append(len(idx))
            if mdx:
                words.append(obj)
            for k, v in enumerate(idx):
                s, t = (v % 9) / 8.0, ((v * 3) % 7) / 6.0
                words += [struct.unpack("<i", struct.pack("<f", s))[0], struct.unpack("<i", struct.pack("<f", t))[0], v]
            tris.append(idx[:3])
        for kind in ("strip", "fan", "tri"):
            n = 3 if kind == "tri" else rng.randrange(4, 8)
            idx = rng.sample(range(nverts), n)
            words.append(n if kind != "fan" else -n)
            if mdx:
                words.append(obj)
            for k, v in enumerate(idx):
                s, t = (v % 9) / 8.0, ((v * 3) % 7) / 6.0 + 0.5 * k / n
                words += [struct.unpack("<i", struct.pack("<f", s))[0], struct.unpack("<i", struct.pack("<f", t))[0], v]
            tris.append(idx[:3])
    words.append(0)
    return words, tris


def mdx(rng, nverts=40, nframes=6, objects=(0, 1, 2), emitters=True, skin="models/rt/skin.tga"):
    fr = frames_of(rng, nverts, nframes)
    words, tris = glcmds(rng, nverts, objects, True)
    framesize = 40 + 4 * nverts
    frb = b"".join(struct.pack("<3f3f", *sc, *tr) + ("f%02d" % f).encode().ljust(16, b"\0") + b"".join(bytes(v) for v in b) for f, (sc, tr, b) in enumerate(fr))
    trib = b"".join(struct.pack("<6h", *t, *t) for t in tris)
    glb = struct.pack("<%di" % len(words), *words)
    vinfo = [0] * nverts
    i = 0
    while words[i]:
        n = abs(words[i])
        obj = words[i + 1]
        for k in range(n):
            vinfo[words[i + 2 + 3 * k + 2]] |= 1 << obj
        i += 2 + 3 * n
    vib = struct.pack("<%dI" % nverts, *vinfo)
    defs, ents = b"", b""
    if emitters:
        d = bytearray(0x44)
        struct.pack_into("<3i", d, 0, 102, 0, 1)
        struct.pack_into("<2f", d, 12, 3.5, 1.25)
        defs = bytes(d)
        mask = bytearray(128)
        mask[0] = 0xa0
        ents = struct.pack("<3i", 5, 0, 0) + bytes(mask)
    nobj = max(objects) + 1
    bbox = b""
    for o in range(nobj):
        for f, (sc, tr, b) in enumerate(fr):
            vs = [v for v in range(nverts) if vinfo[v] & (1 << o)]
            ps = [tuple(b[v][k] * sc[k] + tr[k] for k in range(3)) for v in vs] or [(0, 0, 0)]
            bbox += struct.pack("<6f", *[min(p[k] for p in ps) for k in range(3)], *[max(p[k] for p in ps) for k in range(3)])
    skinb = skin.encode().ljust(64, b"\0")
    ofs_skins = 92
    ofs_tris = ofs_skins + 64
    ofs_frames = ofs_tris + len(trib)
    ofs_gl = ofs_frames + len(frb)
    ofs_vi = ofs_gl + len(glb)
    ofs_def = ofs_vi + len(vib)
    ofs_ent = ofs_def + len(defs)
    ofs_bb = ofs_ent + len(ents)
    end = ofs_bb + len(bbox)
    hdr = struct.pack("<23i", 0x58504449, 4, 64, 64, framesize, 1, nverts, len(tris), len(words), nframes, 1 if emitters else 0, 1 if emitters else 0, nobj,
                      ofs_skins, ofs_tris, ofs_frames, ofs_gl, ofs_vi, ofs_def, ofs_ent, ofs_bb, end, end)
    return hdr + skinb + trib + frb + glb + vib + defs + ents + bbox


def md2(rng, nverts=30, nframes=4, skin="models/rt/skin.tga"):
    fr = frames_of(rng, nverts, nframes)
    words, tris = glcmds(rng, nverts, (0,), False)
    framesize = 40 + 4 * nverts
    frb = b"".join(struct.pack("<3f3f", *sc, *tr) + ("g%02d" % f).encode().ljust(16, b"\0") + b"".join(bytes(v) for v in b) for f, (sc, tr, b) in enumerate(fr))
    stb = b"".join(struct.pack("<hh", v % 64, (v * 3) % 64) for v in range(nverts))
    trib = b"".join(struct.pack("<6h", *t, *t) for t in tris)
    glb = struct.pack("<%di" % len(words), *words)
    skinb = skin.encode().ljust(64, b"\0")
    ofs_skins = 68
    ofs_st = ofs_skins + 64
    ofs_tris = ofs_st + len(stb)
    ofs_frames = ofs_tris + len(trib)
    ofs_gl = ofs_frames + len(frb)
    end = ofs_gl + len(glb)
    hdr = struct.pack("<17i", 0x32504449, 8, 64, 64, framesize, 1, nverts, nverts, len(tris), len(words), nframes, ofs_skins, ofs_st, ofs_tris, ofs_frames, ofs_gl, end)
    return hdr + skinb + stb + trib + frb + glb


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    work = os.path.abspath(sys.argv[1])
    inst = os.path.join(work, "install")
    mdir = os.path.join(inst, "main", "models", "rt")
    os.makedirs(mdir, exist_ok=True)
    open(os.path.join(mdir, "skin.tga"), "wb").write(tga(64, 64))
    rng = random.Random(1999)
    models = {"three.mdx": mdx(rng), "one.mdx": mdx(rng, objects=(0,), emitters=False), "big.mdx": mdx(rng, nverts=300, nframes=12, objects=(0, 3)),
              "plain.md2": md2(rng)}
    fails = 0
    for name, data in models.items():
        open(os.path.join(mdir, name), "wb").write(data)
        glb = os.path.join(work, name + ".glb")
        out = os.path.join(work, "baked_" + name)
        r = subprocess.run([sys.executable, os.path.join(HERE, "mdx2gltf.py"), inst, glb, "models/rt/" + name], capture_output=True, text=True)
        if r.returncode:
            print(r.stdout, r.stderr)
            fails += 1
            continue
        r = subprocess.run([sys.executable, os.path.join(HERE, "gltf2mdx.py"), glb, out, "--name", "models/rt/" + name, "--skin", "models/rt/skin.tga"],
                           capture_output=True, text=True)
        print(r.stdout.strip())
        if r.returncode:
            print(r.stderr)
            fails += 1
            continue
        worst, bb, probs = gltf2mdx.compare(os.path.join(mdir, name), out)
        # half a quantisation step of the coarsest frame axis
        A = gltf2mdx.read_model(os.path.join(mdir, name))
        if probs or worst > 0.5 * 0.13 + 1e-4:
            fails += 1
            print("  FAIL", name)
        else:
            same = open(os.path.join(mdir, name), "rb").read() == open(out, "rb").read()
            print("  ok   %s: equivalent%s" % (name, " and byte-identical" if same else " (not byte-identical: the strips and fans become one strip per triangle)"))
    print("round trip: %d models, %d failed" % (len(models), fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
