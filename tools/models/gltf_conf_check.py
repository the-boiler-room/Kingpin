"""gltf_conf_check.py: checks the pictures of `r_modeltest LIST PREFIX px gltf` against the cases of mkgltf_conf.py (design doc section 20).

    python tools/models/gltf_conf_check.py CASES.json PREFIX [--tiles plain,lerp,...]

PREFIX_index.txt maps picture numbers to models and lists the configurations (tiles of 256 x 192, five per row). For every case:
  same    at most `maxpx` pixels (default 0) of the compared tiles differ by more than `tol` (default 0) in a channel (the references of
          the wrap tests split the plane: the seam may rasterise, and fog interpolate, slightly differently there)
  differ  the two models' tiles are not identical
The compared tiles are the case's own list, else --tiles, else the lit, unshelled ones whose meaning does not depend on the facing of a
one-sided plane (plain, lerp, trans, dir, dir_same, scale, weapon, weapon_nodir, fullbright, dimlight, passalpha, skinnum, customskin).
Exit code 1 when a case fails. Standard library only.
"""
import json, os, struct, sys

PX_W, PX_H, COLS = 256, 192, 5
DEFAULT_TILES = ["plain", "lerp", "trans", "dir", "dir_same", "scale", "weapon", "weapon_nodir", "fullbright", "dimlight", "passalpha", "skinnum", "customskin"]


def read_tga(path):
    d = open(path, "rb").read()
    idlen, cmtype, itype = d[0], d[1], d[2]
    w, h, bpp, desc = struct.unpack_from("<HHBB", d, 12)
    assert itype == 2 and bpp in (24, 32), (path, itype, bpp)
    n = bpp // 8
    px = d[18 + idlen:18 + idlen + w * h * n]
    top = desc & 0x20
    rows = [px[y * w * n:(y + 1) * w * n] for y in range(h)]
    if not top:
        rows.reverse()
    return w, h, n, rows


def tile(img, k):
    w, h, n, rows = img
    col, row = k % COLS, k // COLS
    out = []
    for y in range(row * PX_H, (row + 1) * PX_H):
        r = rows[y]
        out.append(r[col * PX_W * n:(col + 1) * PX_W * n])
    return out, n


def compare(a, b, tol=0):
    """max channel difference, pixels that differ, pixels that differ by more than tol"""
    (ta, n), (tb, _) = a, b
    worst, npx, nbad = 0, 0, 0
    for ra, rb in zip(ta, tb):
        if ra == rb:
            continue
        for i in range(0, len(ra), n):
            d = max(abs(ra[i + c] - rb[i + c]) for c in range(3))
            if d:
                npx += 1
                worst = max(worst, d)
                if d > tol:
                    nbad += 1
    return worst, npx, nbad


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(2)
    cases = json.load(open(sys.argv[1]))["cases"]
    prefix = sys.argv[2]
    tiles_arg = None
    if "--tiles" in sys.argv:
        tiles_arg = sys.argv[sys.argv.index("--tiles") + 1].split(",")
    idx, cfgs = {}, []
    for line in open(prefix + "_index.txt"):
        line = line.strip()
        if line.startswith("# configurations"):
            cfgs = line.split(":", 1)[1].split()
        elif line:
            num, name = line.split(None, 1)
            idx[os.path.splitext(os.path.basename(name))[0]] = int(num)
            idx[os.path.splitext(name)[0].replace("models/", "", 1)] = int(num)       # "g5/bkeys" when several folders hold one name
    cache = {}

    def pic(m):
        if m not in cache:
            cache[m] = read_tga("%s_%03d.tga" % (prefix, idx[m]))
        return cache[m]
    fails = 0
    for c in cases:
        names = c.get("tiles") or tiles_arg or DEFAULT_TILES
        ks = [cfgs.index(t) for t in names if t in cfgs]
        if c["a"] not in idx or c["b"] not in idx:
            print("FAIL %-6s %s / %s: model missing from the pictures (rejected?)" % (c["kind"], c["a"], c["b"]))
            fails += 1
            continue
        res = [(cfgs[k],) + compare(tile(pic(c["a"]), k), tile(pic(c["b"]), k), c.get("tol", 0)) for k in ks]
        worst = max(r[1] for r in res)
        npx = sum(r[2] for r in res)
        if c["kind"] == "same":
            ok = sum(r[3] for r in res) <= c.get("maxpx", 0)
        else:
            ok = npx > 0
        if not ok:
            fails += 1
        detail = ", ".join("%s %d/%d" % (t, w, n) for t, w, n, b in res if n) or "all identical"
        print("%s %-6s %-22s %-22s max %3d, %6d px over %d tiles  [%s]  (%s)" % ("ok  " if ok else "FAIL", c["kind"], c["a"], c["b"], worst, npx, len(ks), c["spec"], detail[:200]))
    print("%d cases, %d failed" % (len(cases), fails))
    sys.exit(1 if fails else 0)


if __name__ == "__main__":
    main()
