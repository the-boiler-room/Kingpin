"""pbr_envstats.py GAMEDIR [NAME]: the two numbers of an environment image that design 22.6 reports, read-only (nothing of the image is written
anywhere): its mean linear luminance (Rec. 709 weights over the exact sRGB decode, as the engine's RM_MeanLinearLuminance) and its contrast
(the 95th percentile of the linear luminance over that mean). NAME defaults to textures/reflmap.tga (the engine's reflection map), looked up
loose under GAMEDIR/main, then in GAMEDIR/main/*.pak. Standard library only."""
import glob, os, struct, sys


def find(game, name):
    p = os.path.join(game, "main", *name.split("/"))
    if os.path.exists(p):
        return open(p, "rb").read()
    for pak in sorted(glob.glob(os.path.join(game, "main", "*.pak"))):
        d = open(pak, "rb").read()
        if d[:4] != b"PACK":
            continue
        ofs, ln = struct.unpack_from("<ii", d, 4)
        for k in range(ln // 64):
            n, fp, fl = struct.unpack_from("<56sii", d, ofs + k * 64)
            if n.split(b"\0")[0].decode("latin-1").lower() == name.lower():
                return d[fp:fp + fl]
    return None


def tga(d):
    idlen, cmtype, itype = d[0], d[1], d[2]
    w, h, bpp, desc = struct.unpack_from("<HHBB", d, 12)
    n = bpp // 8
    p = 18 + idlen
    px = bytearray()
    if itype == 2:
        px = d[p:p + w * h * n]
    elif itype == 10:
        while len(px) < w * h * n:
            c = d[p]
            p += 1
            if c & 0x80:
                px += d[p:p + n] * ((c & 0x7F) + 1)
                p += n
            else:
                px += d[p:p + n * (c + 1)]
                p += n * (c + 1)
    else:
        raise SystemExit("TGA type %d not read" % itype)
    return w, h, n, bytes(px)


def lin(c):
    c /= 255.0
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def main():
    game = sys.argv[1]
    name = sys.argv[2] if len(sys.argv) > 2 else "textures/reflmap.tga"
    d = find(game, name)
    if d is None:
        raise SystemExit("%s not found" % name)
    w, h, n, px = tga(d)
    table = [lin(float(i)) for i in range(256)]
    lum = sorted(0.2126 * table[px[i + 2]] + 0.7152 * table[px[i + 1]] + 0.0722 * table[px[i]] for i in range(0, w * h * n, n))   # BGR(A)
    mean = sum(lum) / len(lum)
    p95 = lum[int(0.95 * (len(lum) - 1))]
    print("%s (%dx%d): mean linear luminance %.4f, contrast (95th percentile / mean) %.2f" % (name, w, h, mean, p95 / mean))


if __name__ == "__main__":
    main()
