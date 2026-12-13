"""mkreplace.py: make PNG / JPEG replacement textures from a Kingpin install's own TGA / PCX files (phase T of the modern-optimized branch).

Standard library only. Reads the originals from the install (loose files or .pak), writes the replacement next to
nothing in the repo: the output goes to --dest (default: <install>/<game>, i.e. loose files in the install, where
the renderer finds them). Never commits data: run it, test, and delete what it wrote (`clean` removes everything `make` wrote, `remove` the .png / .jpg of the given names).

    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon list "textures/pv_*"
    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon bsp pv_h
    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon make textures/pv_h/wall1.tga pics/foo.pcx
    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon make --tint 1,0.3,0.3 --scale 4 textures/pv_h/wall1.tga
    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon make --format jpg --quality 92 models/x/skin.tga
    python tools/textures/mkreplace.py --install D:/Games/Kingpin-recon remove textures/pv_h/wall1.tga   (deletes the .png/.jpg made)

`make` modes (combinable): default lossless (same RGBA the renderer's own TGA / PCX loader produces, written as PNG);
--tint R,G,B multiplies the channels; --solid R,G,B flattens the colour; --scale N upsamples N times (bilinear) and overlays a 1 px grid every 4*N pixels,
detail that only exists at the full size; --format jpg writes a baseline JPEG instead (alpha is dropped).
Every file written is listed in <dest>/.mkreplace.lst so `clean` can remove them all.
"""
import argparse
import fnmatch
import math
import os
import struct
import sys
import zlib


# ---------------------------------------------------------------- install file access

def read_pak(path):
    with open(path, "rb") as f:
        data = f.read()
    ident, dirofs, dirlen = struct.unpack_from("<4sii", data, 0)
    if ident != b"PACK":
        raise ValueError(path + ": not a pak")
    files = {}
    for i in range(dirlen // 64):
        name, pos, ln = struct.unpack_from("<56sii", data, dirofs + i * 64)
        name = name.split(b"\0")[0].decode("latin-1").lower()
        files[name] = (pos, ln)
    return data, files


class Install:
    def __init__(self, root, game):
        self.root = root
        self.dir = os.path.join(root, game)
        self.paks = []
        for i in range(10):
            p = os.path.join(self.dir, "pak%d.pak" % i)
            if os.path.exists(p):
                self.paks.append(read_pak(p))

    def names(self):
        seen = set()
        for _, files in self.paks:
            seen.update(files)
        for base, _, fs in os.walk(self.dir):
            for fn in fs:
                rel = os.path.relpath(os.path.join(base, fn), self.dir).replace("\\", "/").lower()
                seen.add(rel)
        return sorted(seen)

    def read(self, name):
        name = name.lower()
        for data, files in reversed(self.paks):      # the engine searches the later pak first
            if name in files:
                pos, ln = files[name]
                return data[pos:pos + ln]
        p = os.path.join(self.dir, name)
        if os.path.exists(p):
            with open(p, "rb") as f:
                return f.read()
        raise FileNotFoundError(name)


# ---------------------------------------------------------------- image readers (same results as LoadTGA / LoadPCX)

def load_tga(buf):
    idlen, cmtype, imtype = buf[0], buf[1], buf[2]
    w, h = struct.unpack_from("<HH", buf, 12)
    bpp = buf[16]
    if imtype not in (2, 10) or cmtype != 0 or bpp not in (24, 32):
        raise ValueError("unsupported TGA type %d / %d bit" % (imtype, bpp))
    p = 18 + idlen
    px = bytearray(w * h * 4)
    bytes_pp = bpp // 8

    def pixel(q):
        b, g, r = buf[q], buf[q + 1], buf[q + 2]
        a = buf[q + 3] if bpp == 32 else 255
        return bytes((r, g, b, a))

    for row in range(h - 1, -1, -1):          # LoadTGA flips: the file is bottom-up
        o = row * w * 4
        if imtype == 2:
            for col in range(w):
                px[o:o + 4] = pixel(p)
                p += bytes_pp
                o += 4
        else:
            col = 0
            while col < w:
                hdr = buf[p]
                p += 1
                n = 1 + (hdr & 0x7F)
                if hdr & 0x80:
                    v = pixel(p)
                    p += bytes_pp
                    for _ in range(n):
                        px[o:o + 4] = v
                        o += 4
                else:
                    for _ in range(n):
                        px[o:o + 4] = pixel(p)
                        p += bytes_pp
                        o += 4
                col += n
    return w, h, bytes(px)


def load_pcx(buf):
    xmin, ymin, xmax, ymax = struct.unpack_from("<HHHH", buf, 4)
    w, h = xmax - xmin + 1, ymax - ymin + 1
    pal = buf[len(buf) - 768:]
    idx = bytearray(w * h)
    p, o = 128, 0
    for _ in range(h):
        x = 0
        while x < w:
            d = buf[p]
            p += 1
            run = 1
            if d & 0xC0 == 0xC0:
                run = d & 0x3F
                d = buf[p]
                p += 1
            for _ in range(run):
                if x < w:
                    idx[o + x] = d
                x += 1
        o += w
    # what GL_Upload8Palette builds: palette colour, index 255 transparent with the colour of a neighbour
    s = w * h
    out = bytearray(s * 4)
    for i in range(s):
        p = idx[i]
        a = 255
        if p == 255:
            a = 0
            if i > w and idx[i - w] != 255:
                p = idx[i - w]
            elif i < s - w and idx[i + w] != 255:
                p = idx[i + w]
            elif i > 0 and idx[i - 1] != 255:
                p = idx[i - 1]
            elif i < s - 1 and idx[i + 1] != 255:
                p = idx[i + 1]
            else:
                p = 0
        out[i * 4:i * 4 + 4] = bytes((pal[p * 3], pal[p * 3 + 1], pal[p * 3 + 2], a))
    return w, h, bytes(out)


def load_image(inst, name):
    buf = inst.read(name)
    if name.endswith(".tga"):
        return load_tga(buf)
    if name.endswith(".pcx"):
        return load_pcx(buf)
    raise ValueError("only .tga and .pcx originals: " + name)


# ---------------------------------------------------------------- transforms

def tint(w, h, px, mul):
    out = bytearray(px)
    for i in range(0, len(out), 4):
        for c in range(3):
            out[i + c] = min(255, int(out[i + c] * mul[c] + 0.5))
    return bytes(out)


def solid(w, h, px, rgb):
    out = bytearray(px)
    for i in range(0, len(out), 4):
        out[i:i + 3] = bytes(rgb)
    return bytes(out)


def scale_up(w, h, px, n):
    """Bilinear n-times upsample, then a 1 px dark grid every 4*n pixels (detail that exists only at full size)."""
    W, H = w * n, h * n
    out = bytearray(W * H * 4)
    for y in range(H):
        fy = (y + 0.5) / n - 0.5
        y0 = math.floor(fy)
        ty = fy - y0
        y1 = min(max(y0 + 1, 0), h - 1)
        y0 = min(max(y0, 0), h - 1)
        for x in range(W):
            fx = (x + 0.5) / n - 0.5
            x0 = math.floor(fx)
            tx = fx - x0
            x1 = min(max(x0 + 1, 0), w - 1)
            x0 = min(max(x0, 0), w - 1)
            o = (y * W + x) * 4
            for c in range(4):
                a = px[(y0 * w + x0) * 4 + c] * (1 - tx) + px[(y0 * w + x1) * 4 + c] * tx
                b = px[(y1 * w + x0) * 4 + c] * (1 - tx) + px[(y1 * w + x1) * 4 + c] * tx
                out[o + c] = int(a * (1 - ty) + b * ty + 0.5)
            if x % (4 * n) == 0 or y % (4 * n) == 0:
                for c in range(3):
                    out[o + c] = out[o + c] // 3
    return W, H, bytes(out)


def opaque(w, h, px):
    out = bytearray(px)
    out[3::4] = bytes([255]) * (len(out) // 4)
    return bytes(out)


# ---------------------------------------------------------------- TGA writer (uncompressed, bottom-up; 24 bit when opaque, else 32 bit)

def write_tga(path, w, h, px):
    opq = all(px[i] == 255 for i in range(3, len(px), 4))
    bpp = 24 if opq else 32
    out = bytearray(struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, w, h, bpp, 0 if opq else 8))
    for y in range(h - 1, -1, -1):
        for x in range(w):
            i = (y * w + x) * 4
            out += bytes((px[i + 2], px[i + 1], px[i]))
            if not opq:
                out.append(px[i + 3])
    with open(path, "wb") as f:
        f.write(out)


# ---------------------------------------------------------------- PNG writer

def write_png(path, w, h, px):
    opaque = all(px[i] == 255 for i in range(3, len(px), 4))
    if opaque:
        ctype, bpp = 2, 3
        rows = [bytes(px[(y * w + x) * 4 + c] for x in range(w) for c in range(3)) for y in range(h)]
    else:
        ctype, bpp = 6, 4
        rows = [bytes(px[y * w * 4:(y + 1) * w * 4]) for y in range(h)]
    raw = b"".join(b"\0" + r for r in rows)

    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, ctype, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


# ---------------------------------------------------------------- baseline JPEG writer (4:4:4, Annex K luminance tables for all components)

ZIGZAG = [0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21,
          28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54,
          47, 55, 62, 63]
QLUM = [16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87,
        80, 62, 18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72,
        92, 95, 98, 112, 100, 103, 99]
DC_BITS = [0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0]
DC_VALS = list(range(12))
AC_BITS = [0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7D]
AC_VALS = ([0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71,
            0x14, 0x32, 0x81, 0x91, 0xA1, 0x08, 0x23, 0x42, 0xB1, 0xC1, 0x15, 0x52, 0xD1, 0xF0, 0x24, 0x33, 0x62, 0x72,
            0x82, 0x09, 0x0A, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A]
           + list(range(0x34, 0x3B)) + list(range(0x43, 0x4B)) + list(range(0x53, 0x5B)) + list(range(0x63, 0x6B))
           + list(range(0x73, 0x7B)) + list(range(0x83, 0x8B)) + list(range(0x92, 0x9B)) + list(range(0xA2, 0xAB))
           + list(range(0xB2, 0xBB)) + list(range(0xC2, 0xCB)) + list(range(0xD2, 0xDB)) + list(range(0xE1, 0xEB))
           + list(range(0xF1, 0xFB)))
assert len(AC_VALS) == 162 and sum(AC_BITS) == 162 and sum(DC_BITS) == 12


def huff_codes(bits, vals):
    codes, code, k = {}, 0, 0
    for ln in range(1, 17):
        for _ in range(bits[ln - 1]):
            codes[vals[k]] = (code, ln)
            code += 1
            k += 1
        code <<= 1
    return codes


class BitWriter:
    def __init__(self):
        self.out = bytearray()
        self.acc = 0
        self.n = 0

    def put(self, code, ln):
        self.acc = (self.acc << ln) | code
        self.n += ln
        while self.n >= 8:
            b = (self.acc >> (self.n - 8)) & 0xFF
            self.out.append(b)
            if b == 0xFF:
                self.out.append(0)
            self.n -= 8
        self.acc &= (1 << self.n) - 1

    def flush(self):
        if self.n:
            self.put((1 << (8 - self.n)) - 1, 8 - self.n)


def _cat(v):
    a = abs(v)
    n = 0
    while a:
        n += 1
        a >>= 1
    return n


def _bitsof(v, n):
    return v if v >= 0 else v + (1 << n) - 1


COS = [[math.cos((2 * x + 1) * u * math.pi / 16) * (math.sqrt(0.125) if u == 0 else 0.5) for x in range(8)] for u in range(8)]


def dct8(block):
    tmp = [0.0] * 64
    for y in range(8):
        for u in range(8):
            tmp[y * 8 + u] = sum(block[y * 8 + x] * COS[u][x] for x in range(8))
    out = [0.0] * 64
    for u in range(8):
        for v in range(8):
            out[v * 8 + u] = sum(tmp[y * 8 + u] * COS[v][y] for y in range(8))
    return out


def write_jpeg(path, w, h, px, quality=92):
    scale = 5000 // quality if quality < 50 else 200 - quality * 2
    q = [min(255, max(1, (t * scale + 50) // 100)) for t in QLUM]
    # YCbCr planes
    planes = [[0.0] * (w * h) for _ in range(3)]
    for i in range(w * h):
        r, g, b = px[i * 4], px[i * 4 + 1], px[i * 4 + 2]
        planes[0][i] = 0.299 * r + 0.587 * g + 0.114 * b - 128
        planes[1][i] = -0.168736 * r - 0.331264 * g + 0.5 * b
        planes[2][i] = 0.5 * r - 0.418688 * g - 0.081312 * b
    dcc, acc = huff_codes(DC_BITS, DC_VALS), huff_codes(AC_BITS, AC_VALS)
    bw = BitWriter()
    pred = [0, 0, 0]
    for by in range(0, h, 8):
        for bx in range(0, w, 8):
            for c in range(3):
                pl = planes[c]
                blk = [pl[min(by + y, h - 1) * w + min(bx + x, w - 1)] for y in range(8) for x in range(8)]
                d = dct8(blk)
                co = [int(round(d[ZIGZAG[k]] / q[ZIGZAG[k]])) for k in range(64)]
                diff = co[0] - pred[c]
                pred[c] = co[0]
                n = _cat(diff)
                bw.put(*dcc[n])
                if n:
                    bw.put(_bitsof(diff, n), n)
                run = 0
                for k in range(1, 64):
                    if co[k] == 0:
                        run += 1
                        continue
                    while run > 15:
                        bw.put(*acc[0xF0])
                        run -= 16
                    n = _cat(co[k])
                    bw.put(*acc[(run << 4) | n])
                    bw.put(_bitsof(co[k], n), n)
                    run = 0
                if run:
                    bw.put(*acc[0x00])
    bw.flush()

    def seg(marker, data):
        return b"\xff" + bytes((marker,)) + struct.pack(">H", len(data) + 2) + data

    out = bytearray(b"\xff\xd8")
    out += seg(0xE0, b"JFIF\0\x01\x01\0\0\x01\0\x01\0\0")
    out += seg(0xDB, b"\0" + bytes(q[ZIGZAG[k]] for k in range(64)))
    out += seg(0xC0, struct.pack(">BHHB", 8, h, w, 3) + b"\x01\x11\x00\x02\x11\x00\x03\x11\x00")
    out += seg(0xC4, b"\x00" + bytes(DC_BITS) + bytes(DC_VALS))
    out += seg(0xC4, b"\x10" + bytes(AC_BITS) + bytes(AC_VALS))
    out += seg(0xDA, b"\x03\x01\x00\x02\x00\x03\x00\x00\x3f\x00")
    out += bw.out
    out += b"\xff\xd9"
    with open(path, "wb") as f:
        f.write(out)


# ---------------------------------------------------------------- BSP texture names

def bsp_textures(inst, mapname):
    b = inst.read("maps/%s.bsp" % mapname)
    ident, ver = struct.unpack_from("<4si", b, 0)
    lumps = [struct.unpack_from("<ii", b, 8 + 8 * i) for i in range(19)]
    ofs, ln = lumps[5]                # LUMP_TEXINFO in the Quake II layout; Kingpin keeps 76 byte texinfo
    names = set()
    for stride in (76, 80, 84):
        if ln % stride == 0:
            names = set()
            for i in range(ln // stride):
                raw = b[ofs + i * stride + 40:ofs + i * stride + 72]
                s = raw.split(b"\0")[0].decode("latin-1")
                if s and all(32 < ord(ch) < 127 for ch in s):
                    names.add(s)
            if names:
                break
    return sorted(names)


# ---------------------------------------------------------------- commands

def out_name(name, fmt):
    return os.path.splitext(name)[0] + "." + fmt


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--install", required=True, help="the Kingpin install (the directory holding main/)")
    ap.add_argument("--game", default="main", help="game directory the originals come from (default main)")
    ap.add_argument("--dest", help="where to write (default: <install>/<game>); same relative paths as the originals")
    sub = ap.add_subparsers(dest="cmd", required=True)
    p = sub.add_parser("list")
    p.add_argument("pattern")
    p = sub.add_parser("bsp")
    p.add_argument("map")
    p = sub.add_parser("make")
    p.add_argument("--tint", help="R,G,B multipliers, e.g. 1,0.3,0.3")
    p.add_argument("--solid", help="R,G,B 0-255: replace every colour by this flat colour (to find which surface uses a texture)")
    p.add_argument("--opaque", action="store_true", help="set every alpha to 255 (a replacement that differs in has_alpha)")
    p.add_argument("--scale", type=int, default=1)
    p.add_argument("--format", choices=("png", "jpg", "tga"), default="png")
    p.add_argument("--quality", type=int, default=92)
    p.add_argument("names", nargs="+", help="original names relative to the game directory, e.g. textures/x/y.tga")
    p = sub.add_parser("remove")
    p.add_argument("names", nargs="+")
    sub.add_parser("clean")
    a = ap.parse_args()

    inst = Install(a.install, a.game)
    dest = a.dest or inst.dir
    lst = os.path.join(dest, ".mkreplace.lst")

    if a.cmd == "list":
        for n in inst.names():
            if fnmatch.fnmatch(n, a.pattern.lower()):
                print(n)
    elif a.cmd == "bsp":
        for n in bsp_textures(inst, a.map):
            print(n)
    elif a.cmd == "make":
        for name in a.names:
            name = name.lower()
            w, h, px = load_image(inst, name)
            if a.solid:
                px = solid(w, h, px, [int(v) for v in a.solid.split(",")])
            if a.opaque:
                px = opaque(w, h, px)
            if a.tint:
                px = tint(w, h, px, [float(v) for v in a.tint.split(",")])
            if a.scale > 1:
                w, h, px = scale_up(w, h, px, a.scale)
            target = os.path.join(dest, out_name(name, a.format))
            os.makedirs(os.path.dirname(target), exist_ok=True)
            if os.path.exists(target):
                sys.exit("refusing to overwrite " + target)
            if a.format == "png":
                write_png(target, w, h, px)
            elif a.format == "tga":
                write_tga(target, w, h, px)
            else:
                write_jpeg(target, w, h, px, a.quality)
            with open(lst, "a") as f:
                f.write(target + "\n")
            print("wrote %s (%dx%d)" % (target, w, h))
    elif a.cmd == "remove":
        for name in a.names:
            for fmt in ("png", "jpg"):   # never .tga: that could be an original
                t = os.path.join(dest, out_name(name.lower(), fmt))
                if os.path.exists(t):
                    os.remove(t)
                    print("removed", t)
    elif a.cmd == "clean":
        if os.path.exists(lst):
            for line in open(lst).read().split("\n"):
                if line and os.path.exists(line):
                    os.remove(line)
                    print("removed", line)
            os.remove(lst)


if __name__ == "__main__":
    main()
